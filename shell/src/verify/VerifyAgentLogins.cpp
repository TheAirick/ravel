#include "automation/AuthReadPolicy.h"
#include "automation/AutomationServer.h"
#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "model/AgentSessionFile.h"
#include "model/AgentSessionStore.h"
#include "model/TabManager.h"
#include "verify/FakeSecretService.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVector>

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

// RAV-130: the Automation Space's own logins, end to end. The parent runs a local site with a login
// and a pretend keyring on a private D-Bus, and starts real shells in throwaway folders. A child
// prints only yes/no answers; the parent compares them with what the site and the disk saw.
// RAVEL_AGENT_LOGINS_SHOT_DIR=<dir> also saves pictures of Settings, dark and light.

namespace Ravel {

namespace {

// What the site hands out. Neither may turn up on disk (the agent's) or in any output (both).
QByteArray const kAgentSecret = QByteArrayLiteral("AGENTSECRET7f3a91");
QByteArray const kPersonSecret = QByteArrayLiteral("PERSONSECRET52bd08");
QByteArray const kAgentCookieName = QByteArrayLiteral("agentsid");
QByteArray const kReadyMarker = QByteArrayLiteral("RAV130-READY");
QString const kAutomation = QStringLiteral("automation");

QString agentLoginPath() { return QStringLiteral("/login?as=agent"); }
QString personLoginPath() { return QStringLiteral("/login?as=person"); }
QString agentPath() { return QStringLiteral("/who?as=agent"); }
QString personPath() { return QStringLiteral("/who?as=person"); }

class LoginSite final {
public:
    struct Request {
        QString target;
        QByteArray cookies;
    };

    ~LoginSite() { stop(); }

    bool start()
    {
        int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return false;
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(addr);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0 || ::listen(fd, 32) != 0
            || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            ::close(fd);
            return false;
        }
        m_port = ntohs(addr.sin_port);
        m_fd = fd;
        m_thread = std::thread([this]() { run(); });
        return true;
    }

    void stop()
    {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
        if (m_fd >= 0)
            ::close(std::exchange(m_fd, -1));
    }

    QString base() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_port); }

    void forget()
    {
        std::lock_guard lock(m_mutex);
        m_requests.clear();
    }

    QVector<Request> requests(QString const& target) const
    {
        std::lock_guard lock(m_mutex);
        QVector<Request> found;
        for (Request const& request : m_requests) {
            if (request.target == target)
                found.append(request);
        }
        return found;
    }

private:
    void run()
    {
        while (!m_stop) {
            pollfd waiting { m_fd, POLLIN, 0 };
            if (::poll(&waiting, 1, 100) <= 0)
                continue;
            int const client = ::accept4(m_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (client < 0)
                continue;
            answer(client);
            ::close(client);
        }
    }

    void answer(int client)
    {
        QByteArray raw;
        char buffer[4096];
        while (!raw.contains("\r\n\r\n")) {
            pollfd waiting { client, POLLIN, 0 };
            if (::poll(&waiting, 1, 500) <= 0)
                return;
            ssize_t const got = ::recv(client, buffer, sizeof(buffer), 0);
            if (got <= 0)
                return;
            raw.append(buffer, got);
        }
        QList<QByteArray> const lines = raw.split('\n');
        QString const target = QString::fromUtf8(lines.first().split(' ').value(1));
        QByteArray cookies;
        for (QByteArray const& line : lines) {
            if (line.toLower().startsWith("cookie:"))
                cookies += line.mid(7).trimmed() + ';';
        }
        {
            std::lock_guard lock(m_mutex);
            m_requests.append({ target, cookies });
        }
        bool const agent = target.contains(QStringLiteral("as=agent"));
        QByteArray const secret = agent ? kAgentSecret : kPersonSecret;
        QByteArray headers;
        QByteArray body;
        if (target.startsWith(QStringLiteral("/login"))) {
            QByteArray const name = agent ? kAgentCookieName : QByteArrayLiteral("personsid");
            // One cookie that ends with the session and one with a date: sites use either.
            headers = "Set-Cookie: " + name + "=" + secret + "; Path=/; HttpOnly; SameSite=Lax\r\n"
                + "Set-Cookie: " + name + "-long=" + secret + "; Path=/; Max-Age=86400; SameSite=Lax\r\n";
            body = "<title>Welcome</title><p>signed in<script>localStorage.setItem('token','" + secret + "')</script>";
        } else {
            // Compared here, in the page, so no value has to leave it. The page is in the person's disk
            // cache too, so it holds the values backwards: a search for them only finds real leaks.
            auto const has = [&](QByteArray const& value) { return cookies.contains(value) ? "1" : "0"; };
            auto const backwards = [](QByteArray value) {
                std::reverse(value.begin(), value.end());
                return value;
            };
            body = "<title>Who</title><p>hello<script>const t=[...(localStorage.getItem('token')||'')].reverse().join('');window.__who="
                   + QByteArrayLiteral("'agentCookie=") + has(kAgentCookieName + "=" + kAgentSecret)
                + " agentLongCookie=" + has(kAgentCookieName + "-long=" + kAgentSecret)
                + " agentStorage='+(t==='" + backwards(kAgentSecret) + "'?1:0)+' personCookie=" + has(kPersonSecret)
                + " personStorage='+(t==='" + backwards(kPersonSecret) + "'?1:0);</script>";
        }
        QByteArray response = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n"
                              "Cache-Control: max-age=0\r\n"
            + headers + "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
        for (qsizetype sent = 0; sent < response.size();) {
            ssize_t const wrote = ::send(client, response.constData() + sent, response.size() - sent, MSG_NOSIGNAL);
            if (wrote <= 0)
                break;
            sent += wrote;
        }
    }

    int m_fd { -1 };
    int m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
    mutable std::mutex m_mutex;
    QVector<Request> m_requests;
};

bool pumpUntil(auto&& done, int timeoutMs)
{
    return verifyWaitUntil(done, timeoutMs, 5, 20);
}

void pump(int ms)
{
    verifyWaitMs(ms, 5, 20);
}

// ---- Child shell ----

QString const kSignedOut = QStringLiteral("agentCookie=0 agentLongCookie=0 agentStorage=0 personCookie=0 personStorage=0");
QString const kAgentSignedIn = QStringLiteral("agentCookie=1 agentLongCookie=1 agentStorage=1 personCookie=0 personStorage=0");
QString const kPersonSignedIn = QStringLiteral("agentCookie=0 agentLongCookie=0 agentStorage=0 personCookie=1 personStorage=1");

QQuickItem* findItem(QQuickItem* root, QString const& name)
{
    return findVisualItem(root, name);
}

// Settings shows two lines of help at most, unless a row asks for more; what is cut off isn't said.
bool showsAll(QQuickItem* item, QString const& wanted)
{
    if (item->isVisible() && item->property("text").toString() == wanted && item->property("truncated").isValid())
        return !item->property("truncated").toBool();
    auto const children = item->childItems();
    return std::any_of(children.cbegin(), children.cend(), [&](QQuickItem* child) { return showsAll(child, wanted); });
}

// The text is shown and doesn't run out of `box` sideways.
bool fitsIn(QQuickItem* box, QQuickItem* item, QString const& wanted)
{
    if (!item || !item->isVisible())
        return false;
    if (item->property("text").toString() == wanted) {
        QRectF const area = item->mapRectToItem(box, QRectF(0, 0, std::max(item->width(), item->property("contentWidth").toReal()), item->height()));
        return area.left() >= -0.5 && area.right() <= box->width() + 0.5;
    }
    auto const children = item->childItems();
    return std::any_of(children.cbegin(), children.cend(), [&](QQuickItem* child) { return fitsIn(box, child, wanted); });
}

struct Child {
    TabManager* tabs;
    RavelConfig* config;
    AgentSessionStore* store;
    QString site;
    QString phase;
    QString personSpace;
    QQuickWindow* window { nullptr };
    int failures { 0 };

    void check(QString const& name, bool ok, QString const& detail = {})
    {
        std::cout << "agent-logins-" << phase.toStdString() << " [" << name.toStdString() << "] " << (ok ? "PASS" : "FAIL")
                  << (detail.isEmpty() ? "" : " — " + detail.toStdString()) << '\n'
                  << std::flush;
        if (!ok)
            ++failures;
    }

    void say(QString const& name, QString const& value)
    {
        std::cout << "SAY " << name.toStdString() << "=" << value.toStdString() << '\n'
                  << std::flush;
    }

    // Waits until the tab shows the page; -1 if it doesn't.
    RavelWebViewItem* loaded(int tabId, QString const& path, int timeoutMs = 20000)
    {
        RavelWebViewItem* view = nullptr;
        bool const ok = pumpUntil([&]() {
            view = tabs->webViewForTab(tabId);
            return view && view->hasLivePageView() && !view->isLoading() && view->committedUrl().endsWith(path);
        }, timeoutMs);
        return ok ? view : nullptr;
    }

    int open(QString const& space, QString const& path)
    {
        tabs->switchWorkspace(space);
        int const tab = tabs->createTabInWorkspace(space, site + path, true);
        auto const* entry = tabs->tabById(tab);
        if (!entry || entry->workspaceId != space)
            check(QStringLiteral("opened-in-its-space"), false, space);
        return tab;
    }

    QString who(int tabId, QString const& path) { return whoIn(loaded(tabId, path)); }

    QString whoIn(RavelWebViewItem* view)
    {
        if (!view)
            return QStringLiteral("not loaded");
        QString answer;
        bool done = false;
        view->evaluateJavaScript(QStringLiteral("window.__who || 'no answer'"), [&](QString const& result) {
            answer = result;
            done = true;
        });
        pumpUntil([&]() { return done; }, 5000);
        return answer.remove(QLatin1Char('"'));
    }

    QString look(QString const& space, QString const& path)
    {
        int const tab = open(space, path);
        QString const answer = who(tab, path);
        return answer;
    }

    // The first link has its own view. Further links have a tab-backed window.
    RavelWebViewItem* miniRavelPage(QString const& path, int timeoutMs = 20000)
    {
        RavelWebViewItem* found = nullptr;
        pumpUntil([&]() {
            found = nullptr;
            for (auto* view : RavelWebViewRegistry::instance()->views()) {
                if ((tabs->isPeekWebView(view) || tabs->isTabInMiniRavel(view->tabId()))
                    && view->hasLivePageView() && !view->isLoading() && view->committedUrl().endsWith(path))
                    found = view;
            }
            return found != nullptr;
        }, timeoutMs);
        return found;
    }

    RavelWebViewItem* openInMiniRavel(QString const& path)
    {
        QMetaObject::invokeMethod(window, "openPeekWindowForSpace", Q_ARG(QVariant, site + path), Q_ARG(QVariant, false),
            Q_ARG(QVariant, kAutomation), Q_ARG(QVariant, true));
        return miniRavelPage(path);
    }

    bool waitForState(QString const& state, int timeoutMs = 15000)
    {
        return pumpUntil([&]() { return store->state() == state; }, timeoutMs);
    }

    bool signIn(QString const& space, QString const& loginPath)
    {
        int const tab = open(space, loginPath);
        bool const ok = loaded(tab, loginPath) != nullptr;
        pump(100); // the page's script stores its token
        // Reloading this page would sign in again, unlike a real sign-in form.
        tabs->closeTab(tab);
        return ok;
    }

    void finish()
    {
        std::cout << "agent-logins-" << phase.toStdString() << ": DONE failures=" << failures << '\n'
                  << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
    }
};

void childSignIn(Child& c, bool crash)
{
    QString const wanted = qEnvironmentVariable("RAVEL_AGENT_LOGINS_EXPECT_STATE", QStringLiteral("kept"));
    c.check(QStringLiteral("state"), c.waitForState(wanted), c.store->state());
    c.check(QStringLiteral("person-signs-in"), c.signIn(c.personSpace, personLoginPath()));
    c.check(QStringLiteral("agent-signs-in"), c.signIn(kAutomation, agentLoginPath()));
    QString const person = c.look(c.personSpace, personPath());
    c.check(QStringLiteral("person-sees-only-theirs"), person == kPersonSignedIn, person);
    QString const agent = c.look(kAutomation, agentPath());
    c.check(QStringLiteral("agent-sees-only-its-own"), agent == kAgentSignedIn, agent);
    if (crash) {
        // Nobody asks for a save here: this is what the store does by itself.
        pump(AgentSessionStore::kDebounceMs + 700);
        c.check(QStringLiteral("saved-by-itself"), c.store->waitForIdle(5000));
        c.tabs->saveSessionNow();
        std::cout << kReadyMarker.constData() << '\n'
                  << std::flush;
        QTimer::singleShot(25000, qApp, []() { QCoreApplication::exit(2); });
        return;
    }
    c.finish();
}

// Says who is signed in where. With `patient`, waits for the parent to open the keyring and tries again.
void childLook(Child& c, bool patient)
{
    QElapsedTimer waited;
    waited.start();
    QString const person = c.look(c.personSpace, personPath());
    c.say(QStringLiteral("person"), person);
    c.say(QStringLiteral("personMs"), QString::number(waited.elapsed()));
    if (c.config->automationEnabled()) {
        c.say(QStringLiteral("agent"), c.look(kAutomation, agentPath()));
        c.say(QStringLiteral("agentMs"), QString::number(waited.elapsed()));
    }
    c.say(QStringLiteral("state"), c.store->state());
    c.say(QStringLiteral("unreadable"), QString::number(c.store->previousUnreadable()));
    c.say(QStringLiteral("canTryAgain"), QString::number(c.store->canTryAgain()));
    if (patient) {
        std::cout << kReadyMarker.constData() << '\n'
                  << std::flush;
        // The parent opens the keyring when it sees the marker.
        bool const kept = pumpUntil([&]() {
            c.store->tryAgain();
            pump(300);
            return c.store->state() == QStringLiteral("kept");
        }, 10000);
        c.check(QStringLiteral("try-again"), kept, c.store->state());
        QString const agent = c.look(kAutomation, agentPath());
        c.check(QStringLiteral("signed-in-after-try-again"), agent == kAgentSignedIn, agent);
    }
    c.finish();
}

void childSignOut(Child& c)
{
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    c.check(QStringLiteral("agent-signs-in"), c.signIn(kAutomation, agentLoginPath()));
    int const personTab = c.open(c.personSpace, personPath());
    c.check(QStringLiteral("person-before"), c.who(personTab, personPath()) == kPersonSignedIn);
    int const first = c.open(kAutomation, agentPath());
    c.check(QStringLiteral("agent-before"), c.who(first, agentPath()) == kAgentSignedIn);
    int const second = c.open(kAutomation, agentPath());
    c.check(QStringLiteral("agent-before-second-tab"), c.who(second, agentPath()) == kAgentSignedIn);
    c.store->saveNow(5000);
    c.check(QStringLiteral("file-before"), QFileInfo::exists(AgentSessionStore::defaultFilePath()));

    // Leave a save half way too: it must not bring the file back.
    c.store->saveSoon();
    c.check(QStringLiteral("sign-out"), c.store->signOutAgents());
    c.check(QStringLiteral("file-gone-at-once"), !QFileInfo::exists(AgentSessionStore::defaultFilePath()));
    // The open pages reload by themselves, signed out.
    QString last;
    bool const reloaded = pumpUntil([&]() {
        last = c.who(second, agentPath());
        return last == kSignedOut;
    }, 15000);
    c.check(QStringLiteral("open-page-signed-out"), reloaded, last);
    c.tabs->activateTab(first);
    bool const other = pumpUntil([&]() {
        last = c.who(first, agentPath());
        return last == kSignedOut;
    }, 15000);
    c.check(QStringLiteral("other-open-page-signed-out"), other, last);
    QString const person = c.look(c.personSpace, personPath());
    c.check(QStringLiteral("person-still-signed-in"), person == kPersonSignedIn, person);
    c.store->saveNow(5000);
    c.finish();
}

void childPrivate(Child& c)
{
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    c.check(QStringLiteral("file-before"), QFileInfo::exists(AgentSessionStore::defaultFilePath()));
    c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("sandboxed"));
    c.check(QStringLiteral("private"), c.waitForState(QStringLiteral("private"), 3000), c.store->state());
    c.check(QStringLiteral("file-gone-at-once"), !QFileInfo::exists(AgentSessionStore::defaultFilePath()));
    c.check(QStringLiteral("agent-signs-in"), c.signIn(kAutomation, agentLoginPath()));
    QString const agent = c.look(kAutomation, agentPath());
    c.check(QStringLiteral("signed-in-until-exit"), agent == kAgentSignedIn, agent);
    pump(AgentSessionStore::kDebounceMs + 500);
    c.config->flushPendingWrites();
    c.finish();
}

QString giftPath(int n) { return QStringLiteral("/who?as=agent&gift=%1").arg(n); }

QString describeTabs(Child& c, QList<int> const& ids)
{
    QStringList lines;
    for (int id : ids) {
        auto const* tab = c.tabs->tabById(id);
        auto const* view = c.tabs->webViewForTab(id);
        lines += QStringLiteral("%1: open=%2 page=%3 refused=%4 loading=%5 at=%6").arg(id).arg(tab && tab->isLoaded)
                     .arg(view && view->hasLivePageView()).arg(view && view->openRefused()).arg(view && view->isLoading())
                     .arg(view ? view->committedUrl() : QString());
    }
    return lines.join(QStringLiteral(" | "));
}

// RAV-599: an assistant is still at work in its folder when Ravel quits (or is killed).
void childGiftFolder(Child& c, bool crash)
{
    c.config->addSpaceAutomationDomain(kAutomation, QStringLiteral("127.0.0.1"));
    c.config->flushPendingWrites();
    AuthReadPolicy::sharedFixtureOrigin = AuthReadPolicy::originFromUrl(c.site);
    c.tabs->switchWorkspace(c.personSpace);
    auto* job = automationJobForTesting(qApp);
    QString const folder = c.tabs->createResearchFolder(kAutomation, QStringLiteral("Gift ideas"), job, QStringLiteral("Rune"));
    QString const handle = c.tabs->automationFolderHandle(folder, job);
    QList<int> ids;
    for (int n = 1; n <= 4; ++n) {
        ids.append(c.tabs->createAgentFolderTab(folder, handle, job, c.site + giftPath(n), {}, AgentMode::Lightweight));
        if (n <= 2)
            c.tabs->advanceAgentPage(ids.last(), job, AgentPage::Signal::ScriptShell);
    }
    c.check(QStringLiteral("two-open-two-asleep"), c.loaded(ids.at(0), giftPath(1)) && c.loaded(ids.at(1), giftPath(2))
            && c.tabs->isTabUnloaded(ids.at(2)) && c.tabs->isTabUnloaded(ids.at(3)),
        describeTabs(c, ids));
    // The person was shown one of each.
    bool shown = true;
    for (int id : { ids.at(1), ids.at(3) }) {
        shown &= c.tabs->advanceAgentPage(id, job, AgentPage::Signal::Present) == AgentPage::Decision::ShowVisual
            && c.loaded(id, giftPath(static_cast<int>(ids.indexOf(id)) + 1));
        auto const* tab = c.tabs->tabById(id);
        shown &= tab && c.tabs->handOffResearchTab(id, job, tab->automationGeneration, tab->automationDocument);
    }
    c.check(QStringLiteral("two-shown"), shown, describeTabs(c, ids));
    if (crash) {
        c.tabs->saveSessionNow();
        // Nobody is killed, and the crash check fails, unless the folder was really set up.
        if (c.failures == 0)
            std::cout << kReadyMarker.constData() << '\n'
                      << std::flush;
        QTimer::singleShot(25000, qApp, []() { QCoreApplication::exit(2); });
        return;
    }
    c.finish();
}

void childGiftsAfterRestart(Child& c)
{
    AuthReadPolicy::sharedFixtureOrigin = AuthReadPolicy::originFromUrl(c.site);
    QObject job;
    for (int n = 1; n <= 4; ++n) {
        TabEntry const* gift = nullptr;
        for (auto const& tab : c.tabs->tabs()) {
            if (tab.url.endsWith(giftPath(n)))
                gift = &tab;
        }
        int const id = gift ? gift->id : -1;
        auto const* folder = gift ? c.tabs->groupById(gift->groupId) : nullptr;
        bool const theirs = gift && folder && folder->name == QStringLiteral("Gift ideas") && !gift->agentOpened && !gift->researchJob
            && gift->automationUserOnly && !c.tabs->ownsResearchFolder(gift->groupId, &job);
        bool shut = theirs && c.tabs->effectiveTabAutomationPolicy(id, &job) == TabManager::AutomationAccess::Denied;
        if (gift) {
            c.tabs->switchWorkspace(kAutomation);
            c.tabs->activateTab(id);
        }
        QString const said = c.who(id, giftPath(n));
        shut = shut && c.tabs->effectiveTabAutomationPolicy(id, &job) == TabManager::AutomationAccess::Denied
            && c.tabs->effectiveTabAutomationPolicy(id) == TabManager::AutomationAccess::Denied;
        c.check(QStringLiteral("gift-%1-opens-for-the-person-only").arg(n), theirs && shut && said.startsWith(QStringLiteral("agentCookie=")),
            QStringLiteral("found=%1 theirs=%2 shut=%3 said=%4").arg(gift != nullptr).arg(theirs).arg(shut).arg(said));
    }
    c.finish();
}

void childOtherSpace(Child& c)
{
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    QString agent = c.look(kAutomation, agentPath());
    c.check(QStringLiteral("agent-before"), agent == kAgentSignedIn, agent);
    QString const sandboxed = c.tabs->createWorkspace(QStringLiteral("Research"));
    c.config->setSpaceLoginsMode(sandboxed, QStringLiteral("sandboxed"));
    c.check(QStringLiteral("other-space"), c.waitForState(QStringLiteral("other-space"), 5000), c.store->state());
    QString const theirs = c.look(sandboxed, QStringLiteral("/who?as=sandboxed"));
    c.check(QStringLiteral("sandboxed-space-sees-nothing"), theirs == kSignedOut, theirs);
    // The person signs in there; agents must not find that later.
    c.check(QStringLiteral("person-signs-in-sandboxed"), c.signIn(sandboxed, personLoginPath()));
    c.config->setSpaceLoginsMode(sandboxed, QStringLiteral("shared"));
    c.check(QStringLiteral("kept-again"), c.waitForState(QStringLiteral("kept")), c.store->state());
    agent = c.look(kAutomation, agentPath());
    c.check(QStringLiteral("agent-signed-in-again"), agent == kAgentSignedIn, agent);
    c.config->flushPendingWrites();
    c.finish();
}

// The agents' logins never reach the person's own Space, however the Automation Space stops using them.
void childLeavesNothing(Child& c)
{
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    c.check(QStringLiteral("agent-signs-in"), c.signIn(kAutomation, agentLoginPath()));
    QString agent = c.look(kAutomation, agentPath());
    c.check(QStringLiteral("agent-before"), agent == kAgentSignedIn, agent);
    QString const research = c.tabs->createWorkspace(QStringLiteral("Research"));
    c.config->flushPendingWrites();
    bool const share = c.phase == QStringLiteral("share-then-sandboxed");
    // The engine ends a private session with its last user. A page or download that is still finishing
    // keeps it going, so the switch itself must put it away.
    auto const agentSession = WebView::Application::private_session_if_open();
    if (agentSession)
        agentSession->add_browsing_owner();
    if (c.phase == QStringLiteral("ai-off-and-sandboxed-at-once")) {
        // One edit of the settings file changes both.
        QFile file(c.config->configFilePath());
        QByteArray text = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        file.close();
        text.replace("enabled = true", "enabled = false");
        text += "\n[automation.spaces." + research.toUtf8() + "]\nlogins = \"sandboxed\"\n";
        if (file.open(QIODevice::WriteOnly))
            file.write(text);
        file.close();
        c.config->reload();
    } else {
        if (share) {
            c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("shared"));
            c.config->setSpaceAutomationAllowAuth(kAutomation, true);
        } else {
            c.config->setAutomationEnabled(false);
        }
        pump(300);
        c.config->setSpaceLoginsMode(research, QStringLiteral("sandboxed"));
    }
    c.check(QStringLiteral("switched"), c.waitForState(share ? QStringLiteral("shared") : QStringLiteral("off"), 5000)
            && c.tabs->isWorkspaceSandboxed(research),
        c.store->state());
    QString const theirs = c.look(research, QStringLiteral("/who?as=space"));
    c.check(QStringLiteral("own-space-has-no-agent-login"), theirs == kSignedOut, theirs);
    if (agentSession)
        agentSession->remove_browsing_owner();

    // The simultaneous edit came from disk. Verify isolation before accepting
    // it, then restore from the reviewed policy. Otherwise a delayed file watch
    // can revoke the new session while its first page is loading.
    if (c.phase == QStringLiteral("ai-off-and-sandboxed-at-once")) {
        for (auto const& review : c.config->localReviews()) {
            auto const row = review.toMap();
            if (row.value("group").toString() == "automation")
                c.check(QStringLiteral("review-edited-settings"), c.config->approveLocalChange(row.value("token").toString()));
        }
    }

    // The agents' logins were only put away.
    c.config->setSpaceLoginsMode(research, QStringLiteral("shared"));
    if (share) {
        c.config->setSpaceAutomationAllowAuth(kAutomation, false);
        c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("own"));
    } else {
        c.config->setAutomationEnabled(true);
        c.tabs->ensureAutomationSpace();
    }
    c.check(QStringLiteral("kept-again"), c.waitForState(QStringLiteral("kept")), c.store->state());
    agent = c.look(kAutomation, agentPath());
    c.check(QStringLiteral("agent-signed-in-again"), agent == kAgentSignedIn, agent);
    c.finish();
}

// Both kinds of Mini Ravel window follow the agents' session.
void childMiniRavel(Child& c)
{
    AuthReadPolicy::sharedFixtureOrigin = AuthReadPolicy::originFromUrl(c.site);
    QString const path = QStringLiteral("/who?as=agent&in=mini");
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    c.check(QStringLiteral("agent-signs-in"), c.signIn(kAutomation, agentLoginPath()));
    int const member = c.open(kAutomation, agentPath());
    auto const folder = c.tabs->addTabToNewGroup(member, "Agent logins");
    auto const target = "folder:" + folder;
    c.config->addSpaceAutomationDomain(kAutomation, QUrl(c.site).host());
    c.check("share-with-separate-logins", c.tabs->grantAutomation(target, "read-only", "5m"));
    QString last = c.whoIn(c.openInMiniRavel(path));
    c.check(QStringLiteral("mini-ravel-before"), last == kAgentSignedIn, last);

    c.check(QStringLiteral("sign-out"), c.store->signOutAgents());
    bool const signedOut = pumpUntil([&]() {
        last = c.whoIn(c.miniRavelPage(path));
        return last == kSignedOut;
    }, 10000);
    c.check(QStringLiteral("mini-ravel-signed-out"), signedOut, last);
    c.check("sign-out-revokes-sharing", !c.tabs->automationSummary(target).value("shared").toBool());

    // A page of a session that was replaced can't become a tab in a Sandboxed Space.
    QString const research = c.tabs->createWorkspace(QStringLiteral("Research"));
    c.check(QStringLiteral("agent-signs-in-again"), c.signIn(kAutomation, agentLoginPath()));
    QPointer<RavelWebViewItem> old = c.openInMiniRavel(QStringLiteral("/who?as=agent&in=old"));
    last = c.whoIn(old);
    c.check(QStringLiteral("old-page-before"), last == kAgentSignedIn, last);
    RavelWebApplication::the().reset_private_browsing_session();
    c.config->setSpaceLoginsMode(research, QStringLiteral("sandboxed"));
    c.check(QStringLiteral("other-space"), c.waitForState(QStringLiteral("other-space"), 5000), c.store->state());
    c.check(QStringLiteral("old-page-stays-out-of-the-space"), (!old || c.tabs->adoptMiniRavelPage(old, research) == -1));
    c.check(QStringLiteral("private-address-released"), pumpUntil([&]() {
        return c.tabs->miniRavelWithAddress(c.site + path, kAutomation, true) < 0;
    }, 3000));

    // With the AI switch off there is no Automation Space, so none of its pages either.
    c.config->setSpaceLoginsMode(research, QStringLiteral("shared"));
    c.check(QStringLiteral("kept-again"), c.waitForState(QStringLiteral("kept")), c.store->state());
    c.check(QStringLiteral("page-before-ai-off"), c.openInMiniRavel(path) != nullptr);
    c.config->setAutomationEnabled(false);
    bool const gone = pumpUntil([&]() {
        auto const views = RavelWebViewRegistry::instance()->views();
        return std::none_of(views.cbegin(), views.cend(), [](auto const* view) { return view->hasLivePageView() && view->isPageViewPrivate(); });
    }, 5000);
    c.check(QStringLiteral("no-agent-page-with-ai-off"), gone);
    c.finish();
}

// Settings is honest about what isn't kept, and about who shares the logins.
void childSettingsText(Child& c)
{
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    if (!c.window) {
        c.check(QStringLiteral("window"), false);
        c.finish();
        return;
    }
    c.window->resize(1180, 900);
    c.tabs->createTab(QStringLiteral("ravel://settings/automation#space-sign-out-automation"), true);
    auto row = [&]() { return findItem(c.window->contentItem(), QStringLiteral("settingsRow_space_logins_") + kAutomation); };
    auto text = [&]() { return row() ? row()->property("subtitle").toString() : QString(); };
    pumpUntil([&]() { return row() && row()->isVisible(); }, 5000);
    c.check(QStringLiteral("says-some-logins-cant-be-kept"), text().contains(QStringLiteral("can't save yet")), text());
    c.check(QStringLiteral("and-shows-all-of-it"), row() && pumpUntil([&]() { return showsAll(row(), text()); }, 2000));

    QString const research = c.tabs->createWorkspace(QStringLiteral("Research"));
    c.config->setSpaceLoginsMode(research, QStringLiteral("sandboxed"));
    auto honest = [&]() { return text().contains(QStringLiteral("cannot use private logins")) && !text().contains(QStringLiteral("never yours")); };
    c.check(QStringLiteral("says-private-logins-are-unavailable"), pumpUntil(honest, 3000), text());
    c.check(QStringLiteral("shows-all-of-that-too"), row() && pumpUntil([&]() { return showsAll(row(), text()); }, 2000));
    c.config->setSpaceAutomationTrust(research, QStringLiteral("read-only"));
    auto* const theirRow = findItem(c.window->contentItem(), QStringLiteral("settingsRow_space_logins_") + research);
    c.check(QStringLiteral("also-on-the-sandboxed-space"), theirRow && theirRow->property("subtitle").toString().contains(QStringLiteral("cannot use private logins"))
            && pumpUntil([&]() { return showsAll(theirRow, theirRow->property("subtitle").toString()); }, 2000));
    if (QString const shots = qEnvironmentVariable("RAVEL_AGENT_LOGINS_SHOT_DIR"); !shots.isEmpty()) {
        QDir().mkpath(shots);
        pump(1500);
        for (QString const& mode : { QStringLiteral("dark"), QStringLiteral("light") }) {
            c.config->setThemeMode(mode);
            pump(500);
            c.window->grabWindow().save(QDir(shots).filePath(QStringLiteral("shared-with-a-space-%1.png").arg(mode)));
        }
    }
    c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("sandboxed"));
    c.check(QStringLiteral("also-when-private"), pumpUntil(honest, 3000), text());
    c.config->setSpaceLoginsMode(research, QStringLiteral("shared"));
    c.check(QStringLiteral("back-to-their-own"), pumpUntil([&]() { return text().contains(QStringLiteral("never yours")); }, 3000), text());
    c.finish();
}

// The welcome's AI step says the same (RAV-182).
void childWelcomeText(Child& c)
{
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    if (!c.window) {
        c.check(QStringLiteral("window"), false);
        c.finish();
        return;
    }
    c.window->resize(1180, 900);
    OnboardingManager::instance()->show();
    auto welcome = [&]() {
        auto* const loader = c.window->findChild<QObject*>(QStringLiteral("welcomeLoader"));
        return loader ? loader->property("item").value<QObject*>() : nullptr;
    };
    bool const opened = pumpUntil([&]() { return welcome() != nullptr; }, 5000)
        && QMetaObject::invokeMethod(welcome(), "arrive", Q_ARG(QVariant, 4)) && QMetaObject::invokeMethod(welcome(), "pickAi", Q_ARG(QVariant, QStringLiteral("look")));
    c.check(QStringLiteral("opened"), opened);
    auto text = [&]() {
        auto* const content = opened ? welcome()->property("contentItem").value<QQuickItem*>() : nullptr;
        auto* const note = content ? findItem(content, QStringLiteral("welcomeAiNote")) : nullptr;
        return note && note->isVisible() ? note->property("text").toString() : QString();
    };
    auto says = [&](QString const& words) { return !words.isEmpty() && pumpUntil([&]() { return text().contains(words); }, 3000); };
    QString const kept = AgentSessionStore::ownLoginsText(QStringLiteral("own"), QStringLiteral("kept"));
    c.check(QStringLiteral("their-own-and-kept"), says(kept) && text().contains(QStringLiteral("never sees your tabs")) && !text().contains(QStringLiteral("signed out")), text());

    QString const research = c.tabs->createWorkspace(QStringLiteral("Research"));
    c.config->setSpaceLoginsMode(research, QStringLiteral("sandboxed"));
    c.check(QStringLiteral("other-space"), c.waitForState(QStringLiteral("other-space"), 5000), c.store->state());
    c.check(QStringLiteral("shared-with-a-sandboxed-space"), says(c.store->sharedLoginsText()) && !text().contains(QStringLiteral("never yours")), text());
    c.check(QStringLiteral("and-what-switching-off-does"), says(QStringLiteral("also signs you out in your Sandboxed Spaces")), text());
    c.config->setSpaceLoginsMode(research, QStringLiteral("shared"));
    c.check(QStringLiteral("back-to-their-own"), says(kept) && !text().contains(QStringLiteral("signs you out")), text());

    c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("shared"));
    c.config->setSpaceAutomationAllowAuth(kAutomation, true);
    c.check(QStringLiteral("the-persons-when-they-chose-so"), says(QStringLiteral("use your logins")) && !text().contains(QStringLiteral("never yours")), text());
    c.config->setSpaceAutomationAllowAuth(kAutomation, false);
    c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("sandboxed"));
    c.check(QStringLiteral("wiped-when-private"), says(QStringLiteral("wiped when Ravel closes")), text());

    // RAV-248: with Private, picking a helper signs the person out in a Sandboxed Space, and the welcome says so
    // first, in the words of Settings.
    QString const warning = QStringLiteral("Turning this on also signs you out in your Sandboxed Spaces.");
    auto pick = [&](QString const& level) {
        QMetaObject::invokeMethod(welcome(), "pickAi", Q_ARG(QVariant, level));
        pump(200);
    };
    auto personSignedIn = [&]() { return c.look(research, personPath()) == kPersonSignedIn; };
    pick(QStringLiteral("off"));
    c.check(QStringLiteral("off-says-nothing-without-a-sandboxed-space"), text().isEmpty(), text());
    c.config->setSpaceLoginsMode(research, QStringLiteral("sandboxed"));
    for (bool const spaceShown : { true, false }) {
        QString const suffix = spaceShown ? QString() : QStringLiteral("-and-the-space-hidden");
        pick(QStringLiteral("off"));
        c.config->setAutomationSpaceEnabled(spaceShown);
        pump(200);
        c.check(QStringLiteral("warns-before-a-pick") + suffix, says(warning), text());
        c.check(QStringLiteral("person-before-a-pick") + suffix, c.signIn(research, personLoginPath()) && personSignedIn());
        pick(QStringLiteral("look"));
        c.check(QStringLiteral("a-pick-does-sign-the-person-out") + suffix, c.waitForState(QStringLiteral("private"), 5000) && !personSignedIn(), c.store->state());
        c.check(QStringLiteral("no-such-words-after-it") + suffix, !text().isEmpty() && !text().contains(QStringLiteral("Turning this on")), text());
    }
    c.config->setAutomationSpaceEnabled(false);
    c.check(QStringLiteral("warns-with-only-the-space-hidden"), says(warning), text());

    // Its own logins leave that Space alone, so nothing is said.
    pick(QStringLiteral("off"));
    c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("own"));
    pump(200);
    c.check(QStringLiteral("nothing-with-its-own-logins"), text().isEmpty(), text());
    c.check(QStringLiteral("person-before-its-own"), c.signIn(research, personLoginPath()) && personSignedIn());
    pick(QStringLiteral("look"));
    c.check(QStringLiteral("and-the-person-stays-signed-in"), c.waitForState(QStringLiteral("other-space"), 5000) && personSignedIn(), c.store->state());
    c.finish();
}

// Settings says when a switch also signs the person out in a Sandboxed Space, and only then.
void childSettingsSandboxed(Child& c)
{
    c.check(QStringLiteral("state"), c.waitForState(QStringLiteral("kept")), c.store->state());
    c.check(QStringLiteral("agent-signs-in"), c.signIn(kAutomation, agentLoginPath()));
    c.check(QStringLiteral("saved"), c.store->saveNow(5000));
    if (!c.window) {
        c.check(QStringLiteral("window"), false);
        c.finish();
        return;
    }
    c.window->resize(1180, 900);
    c.tabs->switchWorkspace(c.personSpace);
    int const settings = c.tabs->createTab(QStringLiteral("ravel://settings/automation"), true);
    QString const research = c.tabs->createWorkspace(QStringLiteral("Research"));
    auto row = [&](char const* name) {
        c.tabs->switchWorkspace(c.personSpace);
        c.tabs->activateTab(settings);
        QQuickItem* found = nullptr;
        pumpUntil([&]() {
            // This tab's page: another Settings tab may have come back from the last run.
            auto* const page = findItem(c.window->contentItem(), QStringLiteral("settingsPage_%1").arg(settings));
            found = page ? findItem(page, QString::fromLatin1(name)) : nullptr;
            return found && found->isVisible();
        }, 3000);
        pump(100);
        return found;
    };
    auto text = [&](char const* name) {
        auto* const found = row(name);
        return found ? found->property("subtitle").toString() : QString();
    };
    char const* const aiSwitch = "settingsRow_automation_enabled";
    char const* const signOut = "settingsRow_space_sign_out_automation";
    char const* const spaceSwitch = "settingsRow_automation_space_enabled";
    char const* const loginsRow = "settingsRow_space_logins_automation";
    QString const warning = QStringLiteral("also signs you out");
    auto personSignedIn = [&]() { return c.look(research, personPath()) == kPersonSignedIn; };
    // Reads the row once, for the check and for its message: every read opens the tab again and waits.
    auto checkText = [&](QString const& check, char const* name, auto const& ok) {
        QString const said = text(name);
        c.check(check, ok(said), said);
    };
    auto quiet = [&](QString const& said) { return !said.contains(warning); };
    auto saysOther = [&](QString const& said) { return !said.isEmpty() && quiet(said); };

    checkText(QStringLiteral("ai-switch-says-nothing-extra"), aiSwitch, saysOther);
    c.config->setSpaceLoginsMode(research, QStringLiteral("sandboxed"));
    c.check(QStringLiteral("other-space"), c.waitForState(QStringLiteral("other-space"), 5000), c.store->state());
    checkText(QStringLiteral("ai-switch-warns"), aiSwitch, [&](QString const& said) { return said.contains(warning); });
    auto* const aiRow = row(aiSwitch);
    c.check(QStringLiteral("ai-switch-warning-shown-in-full"), aiRow && showsAll(aiRow, aiRow->property("subtitle").toString()));
    c.check(QStringLiteral("person-signs-in"), c.signIn(research, personLoginPath()) && personSignedIn());
    c.config->setAutomationEnabled(false);
    c.check(QStringLiteral("ai-off-does-sign-the-person-out"), c.waitForState(QStringLiteral("off"), 5000) && !personSignedIn());
    checkText(QStringLiteral("no-warning-while-off"), aiSwitch, quiet);

    // Under Share the agents have left that session, so the AI switch leaves it alone.
    c.config->setAutomationEnabled(true);
    c.config->setSpaceLoginsMode(kAutomation, QStringLiteral("shared"));
    c.config->setSpaceAutomationAllowAuth(kAutomation, true);
    c.check(QStringLiteral("shared"), c.waitForState(QStringLiteral("shared"), 5000), c.store->state());
    c.check(QStringLiteral("person-signs-in-again"), c.signIn(research, personLoginPath()) && personSignedIn());
    checkText(QStringLiteral("no-warning-under-share"), aiSwitch, quiet);
    c.config->setAutomationEnabled(false);
    c.check(QStringLiteral("still-signed-in-after-ai-off"), personSignedIn());
    c.config->setAutomationEnabled(true);

    // Sign out agents does end it, and says so.
    auto* const signOutRow = row(signOut);
    c.check(QStringLiteral("sign-out-row-under-share"), signOutRow && signOutRow->isVisible());
    QString const says = text(signOut);
    c.check(QStringLiteral("sign-out-tells-the-truth"),
        says.contains(QStringLiteral("Sandboxed Spaces are signed out too")) && !says.contains(QStringLiteral("stay as they are"))
            && signOutRow && showsAll(signOutRow, says),
        says);
    // The question it asks (RAV-282): the agents share your logins here, so only their saved ones go.
    auto question = [&]() {
        if (auto* const asking = row(signOut))
            QMetaObject::invokeMethod(asking, "captionActionClicked");
        pump(100);
        auto* const banner = row("settingsBanner_space_sign_out_automation");
        QString const words = banner && banner->isVisible() ? banner->property("text").toString() : QString();
        if (banner)
            QMetaObject::invokeMethod(banner, "secondaryActionClicked");
        pump(100);
        return words;
    };
    QString const both = QStringLiteral("signs out all Sandboxed Spaces. Their open tabs reload and their archived tabs are forgotten.");
    QString const underShare = question();
    c.check(QStringLiteral("sign-out-question-under-share"), underShare == QStringLiteral("This deletes the agents' own logins and ") + both, underShare);
    c.check(QStringLiteral("person-before-sign-out"), personSignedIn());
    c.check(QStringLiteral("sign-out"), c.store->signOutAgents());
    c.check(QStringLiteral("and-that-is-what-happens"), !personSignedIn());

    // RAV-243: the other settings that end it say so first. Each does what it says, and nothing is said
    // where nothing happens.
    auto shownInFull = [&](char const* name) {
        auto* const found = row(name);
        return found && pumpUntil([&]() { return showsAll(found, found->property("subtitle").toString()); }, 2000);
    };
    auto checkWarns = [&](QString const& check, char const* name) {
        checkText(check, name, [&](QString const& said) { return said.contains(warning) && shownInFull(name); });
    };
    auto useAgentLogins = [&](QString const& mode) {
        c.config->setSpaceAutomationAllowAuth(kAutomation, mode == QStringLiteral("shared"));
        c.config->setSpaceLoginsMode(kAutomation, mode);
        pump(100);
    };
    auto pickLogins = [&](QString const& mode) { // as a click on it does, and on the question that may follow
        auto* const control = row("settingsControl_space_logins_automation");
        if (!control)
            return;
        QMetaObject::invokeMethod(control, "activate", Q_ARG(QVariant, mode));
        pump(100);
        if (auto* const question = control->isVisible() ? row("settingsBanner_space_logins_reload_automation") : nullptr; question && question->isVisible())
            QMetaObject::invokeMethod(question, "actionClicked");
        pump(100);
    };
    auto signsPersonIn = [&]() { return c.signIn(research, personLoginPath()) && personSignedIn(); };

    checkWarns(QStringLiteral("picking-private-warns"), loginsRow);
    c.check(QStringLiteral("person-before-private"), signsPersonIn());
    pickLogins(QStringLiteral("sandboxed"));
    c.check(QStringLiteral("private-does-sign-the-person-out"), c.waitForState(QStringLiteral("private"), 5000) && !personSignedIn(), c.store->state());

    checkWarns(QStringLiteral("picking-share-warns"), loginsRow);
    c.check(QStringLiteral("person-before-share"), signsPersonIn());
    pickLogins(QStringLiteral("shared"));
    c.check(QStringLiteral("share-does-sign-the-person-out"), c.waitForState(QStringLiteral("shared"), 5000) && !personSignedIn(), c.store->state());

    checkText(QStringLiteral("hiding-under-share-says-nothing"), spaceSwitch, saysOther);
    useAgentLogins(QStringLiteral("own"));
    bool const sharing = c.waitForState(QStringLiteral("other-space"), 5000);
    checkText(QStringLiteral("hiding-the-space-warns"), spaceSwitch, [&](QString const& said) { return sharing && said.contains(warning) && shownInFull(spaceSwitch); });
    c.check(QStringLiteral("person-before-hiding"), signsPersonIn());
    c.config->setAutomationSpaceEnabled(false);
    c.check(QStringLiteral("hiding-does-sign-the-person-out"), c.waitForState(QStringLiteral("off"), 5000) && !personSignedIn(), c.store->state());
    checkText(QStringLiteral("showing-it-again-says-nothing"), spaceSwitch, [&](QString const& said) { return quiet(said) && signsPersonIn(); });
    c.config->setAutomationSpaceEnabled(true);
    c.check(QStringLiteral("and-leaves-the-person-signed-in"), c.waitForState(QStringLiteral("other-space"), 5000) && personSignedIn(), c.store->state());

    useAgentLogins(QStringLiteral("sandboxed"));
    c.check(QStringLiteral("private"), c.waitForState(QStringLiteral("private"), 5000), c.store->state());
    c.config->setAutomationSpaceEnabled(false);
    pump(100);
    checkWarns(QStringLiteral("showing-the-space-with-private-warns"), spaceSwitch);
    c.check(QStringLiteral("person-before-showing"), signsPersonIn());
    c.config->setAutomationSpaceEnabled(true);
    c.check(QStringLiteral("showing-with-private-does-sign-the-person-out"), c.waitForState(QStringLiteral("private"), 5000) && !personSignedIn(), c.store->state());

    c.config->setAutomationEnabled(false);
    pump(100);
    checkWarns(QStringLiteral("ai-on-with-private-warns"), aiSwitch);
    c.check(QStringLiteral("person-before-ai-on"), signsPersonIn());
    c.config->setAutomationEnabled(true);
    c.check(QStringLiteral("ai-on-with-private-does-sign-the-person-out"), c.waitForState(QStringLiteral("private"), 5000) && !personSignedIn(), c.store->state());
    QString const withPrivate = question();
    c.check(QStringLiteral("sign-out-question-with-private"),
        withPrivate == QStringLiteral("This signs out agents and all Sandboxed Spaces. Their open tabs reload and their archived tabs are forgotten."), withPrivate);

    // Clear Sandbox says that it covers every Sandboxed Space, in full, also in a narrow window.
    c.config->setSpaceAutomationTrust(research, QStringLiteral("read-only"));
    QByteArray const researchLogins = "settingsRow_space_logins_" + research.toUtf8();
    c.window->resize(560, 900);
    if (auto* const clearRow = row(researchLogins.constData()))
        QMetaObject::invokeMethod(clearRow, "captionActionClicked");
    auto* const clearRow = row(researchLogins.constData());
    QString const again = clearRow ? clearRow->property("captionActionLabel").toString() : QString();
    c.check(QStringLiteral("clear-sandbox-question"),
        again == QStringLiteral("Click again to sign out all Sandboxed Spaces and forget their archived tabs") && fitsIn(clearRow, clearRow, again), again);
    c.window->resize(1180, 900);
    c.config->setSpaceAutomationTrust(research, QStringLiteral("off"));
    pump(100);
    c.config->setAutomationEnabled(false);
    c.config->setAutomationSpaceEnabled(false);
    pump(100);
    checkText(QStringLiteral("ai-on-with-the-space-hidden-says-nothing"), aiSwitch, quiet);
    c.config->setAutomationSpaceEnabled(true);
    c.config->setAutomationEnabled(true);
    c.config->setSpaceLoginsMode(research, QStringLiteral("shared"));
    pump(200);
    checkText(QStringLiteral("nothing-extra-without-a-sandboxed-space"), loginsRow,
        [&](QString const& said) { return quiet(text(aiSwitch)) && quiet(text(spaceSwitch)) && quiet(said); });
    c.config->setAutomationEnabled(false);
    pump(100);
    checkText(QStringLiteral("nor-for-ai-on"), aiSwitch, quiet);
    c.config->setAutomationEnabled(true);
    useAgentLogins(QStringLiteral("own"));
    checkText(QStringLiteral("own-logins-stay-without-a-sandboxed-space"), signOut, [](QString const& said) { return said.contains(QStringLiteral("Your own logins stay as they are")); });
    c.finish();
}

// What Settings says and does, on the real page, with whatever keyring the parent set up.
void childSettings(Child& c)
{
    QString const wanted = qEnvironmentVariable("RAVEL_AGENT_LOGINS_EXPECT_STATE", QStringLiteral("kept"));
    c.check(QStringLiteral("state"), c.waitForState(wanted), c.store->state());
    c.check(QStringLiteral("agent-signs-in"), c.signIn(kAutomation, agentLoginPath()));
    int const agentTab = c.open(kAutomation, agentPath());
    c.check(QStringLiteral("agent-before"), c.who(agentTab, agentPath()) == kAgentSignedIn);
    if (!c.window) {
        c.check(QStringLiteral("window"), false);
        c.finish();
        return;
    }
    c.window->resize(1180, 900);
    c.tabs->switchWorkspace(c.personSpace);
    auto item = [&](char const* name) { return findItem(c.window->contentItem(), QString::fromLatin1(name) + kAutomation); };
    auto shows = [](QQuickItem* i) { return i && i->isVisible(); };
    // The deep link scrolls there.
    c.tabs->createTab(QStringLiteral("ravel://settings/automation#space-sign-out-automation"), true);
    c.check(QStringLiteral("page"), pumpUntil([&]() { return shows(item("settingsRow_space_sign_out_")); }, 5000));
    pump(1500); // scrolled, and the "you landed here" glow is gone
    if (QQuickItem* focused = c.window->activeFocusItem())
        focused->setFocus(false); // the link focuses the row; the pictures show it at rest

    QString const shots = qEnvironmentVariable("RAVEL_AGENT_LOGINS_SHOT_DIR");
    auto picture = [&](QString const& name) {
        if (shots.isEmpty())
            return;
        QDir().mkpath(shots);
        for (QString const& mode : { QStringLiteral("dark"), QStringLiteral("light") }) {
            c.config->setThemeMode(mode);
            pump(500);
            c.window->grabWindow().save(QDir(shots).filePath(QStringLiteral("%1-%2.png").arg(name, mode)));
        }
    };
    picture(wanted);

    QQuickItem* const notKept = item("settingsBanner_agent_logins_not_kept_");
    if (wanted == QStringLiteral("kept"))
        c.check(QStringLiteral("no-warning-while-kept"), notKept && !notKept->isVisible());
    else
        c.check(QStringLiteral("says-plainly-it-is-not-kept"),
            shows(notKept) && notKept->property("text").toString().startsWith(QStringLiteral("Not kept right now"))
                && !notKept->property("actionLabel").toString().isEmpty());

    QQuickItem* const signOut = item("settingsRow_space_sign_out_");
    QQuickItem* const confirm = item("settingsBanner_space_sign_out_");
    if (!signOut || !confirm) {
        c.check(QStringLiteral("sign-out-row"), false);
        c.finish();
        return;
    }
    QMetaObject::invokeMethod(signOut, "captionActionClicked");
    pump(200);
    c.check(QStringLiteral("asks-once"), confirm->isVisible() && c.store->state() == wanted);
    picture(QStringLiteral("sign-out-question"));
    QMetaObject::invokeMethod(confirm, "actionClicked");
    pump(200);
    c.check(QStringLiteral("says-signed-out"), confirm->property("text").toString() == QStringLiteral("Agents are signed out everywhere."),
        confirm->property("text").toString());
    c.tabs->switchWorkspace(kAutomation);
    c.tabs->activateTab(agentTab);
    QString agent;
    c.check(QStringLiteral("agent-signed-out"), pumpUntil([&]() {
        agent = c.who(agentTab, agentPath());
        return agent == kSignedOut;
    }, 10000), agent);
    c.finish();
}

// ---- Parent ----

struct Answer {
    int exitFailures { -1 };
    bool killed { false };
    qint64 ms { 0 };
    QHash<QString, QString> said;
};

struct Sandbox {
    explicit Sandbox(QString const& name)
        : dir(QStringLiteral("/tmp/rav130-%1-XXXXXX").arg(name))
    {
        QDir const root(dir.path());
        for (char const* sub : { "home", "config/ravel", "state", "data", "cache", "run", "bus" })
            root.mkpath(QString::fromLatin1(sub));
        ::chmod(QFile::encodeName(root.filePath(QStringLiteral("run"))).constData(), 0700);
        ready = dir.isValid() && keyring.start(root.filePath(QStringLiteral("bus")), &error);
        writeConfig(true);
    }

    void writeConfig(bool automation, QByteArray const& more = {}) const
    {
        QFile file(QDir(dir.path()).filePath(QStringLiteral("config/ravel/config.toml")));
        if (file.open(QIODevice::WriteOnly))
            file.write((automation ? "[automation]\nenabled = true\n" : "[automation]\nenabled = false\n") + more);
    }

    QProcessEnvironment environment() const
    {
        QDir const root(dir.path());
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (char const* name : { "RAVEL_NO_SESSION", "RAVEL_TEST_SANDBOX", "DISPLAY", "WAYLAND_DISPLAY" })
            env.remove(QString::fromLatin1(name));
        env.insert(QStringLiteral("RAVEL_VERIFY_AGENT_LOGINS_SANDBOX"), dir.path());
        env.insert(QStringLiteral("HOME"), root.filePath(QStringLiteral("home")));
        env.insert(QStringLiteral("XDG_CONFIG_HOME"), root.filePath(QStringLiteral("config")));
        env.insert(QStringLiteral("XDG_STATE_HOME"), root.filePath(QStringLiteral("state")));
        env.insert(QStringLiteral("XDG_DATA_HOME"), root.filePath(QStringLiteral("data")));
        env.insert(QStringLiteral("XDG_CACHE_HOME"), root.filePath(QStringLiteral("cache")));
        env.insert(QStringLiteral("XDG_RUNTIME_DIR"), root.filePath(QStringLiteral("run")));
        env.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), QString::fromLatin1(keyring.address()));
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        return env;
    }

    QString profile() const { return QDir(dir.path()).filePath(QStringLiteral("data/ravel/profile/data")); }
    QString file() const { return QDir(profile()).filePath(QStringLiteral("agent-session.bin")); }
    QStringList setAside() const
    {
        return QDir(profile()).entryList({ QStringLiteral("agent-session.unreadable-*") }, QDir::Files);
    }
    bool hasSetAside(QByteArray const& bytes) const
    {
        QStringList const names = setAside();
        return std::any_of(names.cbegin(), names.cend(), [&](QString const& name) {
            QFile aside(QDir(profile()).filePath(name));
            return aside.open(QIODevice::ReadOnly) && aside.readAll() == bytes;
        });
    }
    void setKeys(QVector<FakeSecretService::Item> const& items)
    {
        keyring.removeAllItems();
        for (auto const& item : items)
            keyring.addItem(item);
    }
    QByteArray fileBytes() const
    {
        QFile saved(file());
        return saved.open(QIODevice::ReadOnly) ? saved.readAll() : QByteArray();
    }

    // Files anywhere in the sandbox (profile, caches, state, logs) that hold the text.
    QStringList filesWith(QByteArray const& text) const
    {
        QStringList found;
        QDirIterator files(dir.path(), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            QFile candidate(files.next());
            if (candidate.open(QIODevice::ReadOnly) && candidate.readAll().contains(text))
                found.append(QDir(dir.path()).relativeFilePath(candidate.fileName()));
        }
        return found;
    }

    QTemporaryDir dir;
    FakeSecretService keyring;
    QString error;
    bool ready { false };
};

// One throwaway profile with its own site and keyring. The scenarios don't share anything, so they run
// side by side.
struct Scenario {
    explicit Scenario(QString const& name)
        : sandbox(name)
    {
        report(QStringLiteral("setup-%1").arg(name), site.start() && sandbox.ready, sandbox.error);
    }

    void report(QString const& name, bool ok, QString const& detail = {})
    {
        static std::mutex s_outputMutex;
        std::lock_guard lock(s_outputMutex);
        ++checks;
        if (!ok)
            ++failures;
        std::cout << "ravel-shell: verify-agent-logins [" << name.toStdString() << "] " << (ok ? "PASS" : "FAIL")
                  << (detail.isEmpty() ? "" : " — " + detail.toStdString()) << '\n'
                  << std::flush;
    }

    Answer run(QString const& phase, std::function<void(QProcess&)> onReady = {}, QString const& expectState = {})
    {
        Answer answer;
        QProcess child;
        QProcessEnvironment env = sandbox.environment();
        if (!expectState.isEmpty())
            env.insert(QStringLiteral("RAVEL_AGENT_LOGINS_EXPECT_STATE"), expectState);
        child.setProcessEnvironment(env);
        child.setProcessChannelMode(QProcess::MergedChannels);
        QElapsedTimer waited;
        waited.start();
        child.start(QCoreApplication::applicationFilePath(),
            { QStringLiteral("--verify-agent-logins-phase=") + phase, QStringLiteral("--verify-agent-logins-fixture=") + site.base() });
        QByteArray output;
        bool ready = false;
        pumpUntil([&]() {
            output += child.readAll();
            if (!ready && onReady && output.contains(kReadyMarker)) {
                ready = true;
                onReady(child);
            }
            return child.state() == QProcess::NotRunning;
        }, 70000);
        if (child.state() != QProcess::NotRunning) {
            std::cerr << "  [" << phase.toStdString() << "] timed out\n";
            child.kill();
            child.waitForFinished(5000);
        }
        output += child.readAll();
        allOutput += output;
        answer.ms = waited.elapsed();
        answer.killed = child.exitStatus() == QProcess::CrashExit;
        for (QByteArray const& line : output.split('\n')) {
            if (line.startsWith("SAY ")) {
                qsizetype const equals = line.indexOf('=');
                answer.said.insert(QString::fromUtf8(line.mid(4, equals - 4)), QString::fromUtf8(line.mid(equals + 1)));
            }
        }
        QByteArray const marker = "agent-logins-" + phase.toUtf8() + ": DONE failures=";
        if (qsizetype const at = output.lastIndexOf(marker); at >= 0 && child.exitStatus() == QProcess::NormalExit)
            answer.exitFailures = output.mid(at + marker.size()).split('\n').first().trimmed().toInt();
        if (answer.exitFailures != 0 && !(ready && answer.killed)) {
            auto const lines = output.split('\n');
            for (qsizetype i = 0; i < lines.size(); ++i)
                if (i >= lines.size() - 40 || lines.at(i).contains("] FAIL"))
                    std::cerr << "  [" << phase.toStdString() << "] | " << lines.at(i).toStdString() << '\n';
        }
        return answer;
    }

    LoginSite site;
    Sandbox sandbox;
    QByteArray allOutput;
    int checks { 0 };
    int failures { 0 };
};

QString describe(Answer const& answer)
{
    return QStringLiteral("agent {%1} person {%2} state=%3 unreadable=%4 child=%5 ms=%6")
        .arg(answer.said.value(QStringLiteral("agent")), answer.said.value(QStringLiteral("person")),
            answer.said.value(QStringLiteral("state")), answer.said.value(QStringLiteral("unreadable")))
        .arg(answer.exitFailures)
        .arg(answer.ms);
}

bool saw(Answer const& answer, QString const& agent, QString const& state, bool unreadable = false)
{
    return answer.exitFailures == 0 && answer.said.value(QStringLiteral("agent")) == agent
        && answer.said.value(QStringLiteral("person")) == kPersonSignedIn
        && answer.said.value(QStringLiteral("state")) == state
        && answer.said.value(QStringLiteral("unreadable")) == (unreadable ? QStringLiteral("1") : QStringLiteral("0"));
}

void restartAndKeyringTrouble(Scenario& s)
{
    s.report(QStringLiteral("1.sign-in"), s.run(QStringLiteral("sign-in")).exitFailures == 0);
    struct stat info {};
    bool const ownerOnly = ::stat(QFile::encodeName(s.sandbox.file()).constData(), &info) == 0 && (info.st_mode & 0777) == 0600;
    s.report(QStringLiteral("2.file-is-private"), ownerOnly);
    {
        QStringList const leaks = s.sandbox.filesWith(kAgentSecret) + s.sandbox.filesWith(kAgentCookieName);
        s.report(QStringLiteral("2.agent-login-nowhere-on-disk"), leaks.isEmpty(), leaks.join(QStringLiteral(", ")));
        // The same search does find the person's cookie, so it works.
        s.report(QStringLiteral("2.search-works"), !s.sandbox.filesWith(kPersonSecret).isEmpty());
        QStringList const keyFiles = s.sandbox.keyring.items().isEmpty() ? QStringList { QStringLiteral("no key") } : s.sandbox.filesWith(s.sandbox.keyring.items().first().secret);
        s.report(QStringLiteral("2.key-nowhere-on-disk"), keyFiles.isEmpty(), keyFiles.join(QStringLiteral(", ")));
        QByteArray opened;
        if (!s.sandbox.keyring.items().isEmpty())
            opened = AgentSessionFile::open(s.sandbox.fileBytes(), QByteArray::fromBase64(s.sandbox.keyring.items().first().secret), s.sandbox.file().toUtf8()).value_or(QByteArray());
        AgentSessionFile::Contents contents;
        bool const decoded = AgentSessionFile::decodeContents(opened, contents);
        bool onlyAgents = decoded && contents.cookies.size() == 2 && contents.localStorage.size() == 1;
        for (auto const& cookie : contents.cookies)
            onlyAgents = onlyAgents && cookie.value.toUtf8() == kAgentSecret;
        s.report(QStringLiteral("2.file-holds-only-the-agents-logins"), onlyAgents,
            QStringLiteral("cookies=%1 sites=%2").arg(contents.cookies.size()).arg(contents.localStorage.size()));
    }
    s.site.forget();
    Answer answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("3.signed-in-after-restart"), saw(answer, kAgentSignedIn, QStringLiteral("kept")), describe(answer));
    auto const first = s.site.requests(agentPath());
    s.report(QStringLiteral("3.first-request-was-signed-in"),
        !first.isEmpty() && first.first().cookies.contains(kAgentSecret) && !first.first().cookies.contains(kPersonSecret),
        QStringLiteral("requests=%1").arg(first.size()));
    bool mixed = false;
    for (auto const& request : s.site.requests(personPath()))
        mixed = mixed || request.cookies.contains(kAgentSecret);
    s.report(QStringLiteral("3.person-never-sent-the-agents-login"), !mixed);

    // ---- Keyring trouble. The file must survive all of it. ----
    QByteArray const saved = s.sandbox.fileBytes();
    s.sandbox.keyring.setMode(FakeSecretService::Mode::Locked);
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("4.locked-keyring"),
        saw(answer, kSignedOut, QStringLiteral("locked")) && s.sandbox.fileBytes() == saved, describe(answer));
    s.sandbox.keyring.setMode(FakeSecretService::Mode::Hangs);
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("5.silent-keyring"),
        saw(answer, kSignedOut, QStringLiteral("no-answer")) && s.sandbox.fileBytes() == saved, describe(answer));
    // The person's page doesn't wait for the keyring; the agents' page waits, but not forever.
    s.report(QStringLiteral("5.no-hang-at-start"),
        answer.said.value(QStringLiteral("personMs"), QStringLiteral("99999")).toInt() < 5000
            && answer.said.value(QStringLiteral("agentMs"), QStringLiteral("99999")).toInt() < AgentSessionStore::kLoadDeadlineMs + 5000,
        QStringLiteral("person=%1ms agent=%2ms").arg(answer.said.value(QStringLiteral("personMs")), answer.said.value(QStringLiteral("agentMs"))));
    s.sandbox.keyring.setMode(FakeSecretService::Mode::Absent);
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("6.keyring-gone"),
        saw(answer, kSignedOut, QStringLiteral("no-keyring")) && s.sandbox.fileBytes() == saved, describe(answer));
    s.sandbox.keyring.setMode(FakeSecretService::Mode::Locked);
    answer = s.run(QStringLiteral("look-and-try-again"), [&](QProcess&) { s.sandbox.keyring.setMode(FakeSecretService::Mode::Open); });
    s.report(QStringLiteral("7.try-again-after-unlocking"), answer.exitFailures == 0, describe(answer));

    // ---- AI switch off ----
    QByteArray const beforeOff = s.sandbox.fileBytes();
    s.sandbox.writeConfig(false);
    (void)s.sandbox.keyring.takeCalls();
    s.site.forget();
    answer = s.run(QStringLiteral("look"));
    QStringList const calls = s.sandbox.keyring.takeCalls();
    s.report(QStringLiteral("8.switch-off-loads-and-unlocks-nothing"),
        answer.exitFailures == 0 && answer.said.value(QStringLiteral("state")) == QStringLiteral("off") && calls.isEmpty()
            && s.sandbox.fileBytes() == beforeOff && s.site.requests(agentPath()).isEmpty(),
        QStringLiteral("state=%1 keyringCalls=%2 sameFile=%3 agentRequests=%4")
            .arg(answer.said.value(QStringLiteral("state")))
            .arg(calls.size())
            .arg(s.sandbox.fileBytes() == beforeOff)
            .arg(s.site.requests(agentPath()).size()));
    s.sandbox.writeConfig(true);
    s.report(QStringLiteral("8.settings-while-kept"), s.run(QStringLiteral("settings")).exitFailures == 0);
}

void signOutAndPrivate(Scenario& s)
{
    s.report(QStringLiteral("9.sign-in"), s.run(QStringLiteral("sign-in")).exitFailures == 0);

    // ---- A Sandboxed Space next to it ----
    s.report(QStringLiteral("9.other-sandboxed-space"), s.run(QStringLiteral("other-space")).exitFailures == 0);

    // ---- Sign out agents ----
    s.report(QStringLiteral("10.sign-out-with-pages-open"), s.run(QStringLiteral("sign-out")).exitFailures == 0);
    Answer answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("10.still-signed-out-after-restart"), saw(answer, kSignedOut, QStringLiteral("kept")), describe(answer));

    // ---- A damaged file ----
    s.report(QStringLiteral("11.sign-in-again"), s.run(QStringLiteral("sign-in")).exitFailures == 0);
    QByteArray damaged = s.sandbox.fileBytes();
    if (damaged.size() > 80)
        damaged[70] = static_cast<char>(damaged[70] ^ 1);
    if (QFile file(s.sandbox.file()); file.open(QIODevice::WriteOnly))
        file.write(damaged);
    answer = s.run(QStringLiteral("look"));
    QStringList const aside = s.sandbox.setAside();
    QByteArray asideBytes;
    if (QFile file(QDir(s.sandbox.profile()).filePath(aside.value(0))); !aside.isEmpty() && file.open(QIODevice::ReadOnly))
        asideBytes = file.readAll();
    s.report(QStringLiteral("11.damaged-file-set-aside"),
        saw(answer, kSignedOut, QStringLiteral("kept"), /*unreadable=*/true) && aside.size() == 1 && asideBytes == damaged,
        QStringLiteral("%1 setAside=%2").arg(describe(answer)).arg(aside.size()));

    // ---- Private ----
    s.report(QStringLiteral("12.sign-in-again"), s.run(QStringLiteral("sign-in")).exitFailures == 0);
    s.report(QStringLiteral("12.change-to-private"), s.run(QStringLiteral("private")).exitFailures == 0);
    s.report(QStringLiteral("12.nothing-left"),
        !QFileInfo::exists(s.sandbox.file()) && s.sandbox.setAside().isEmpty() && s.sandbox.keyring.items().isEmpty(),
        QStringLiteral("file=%1 setAside=%2 keys=%3").arg(QFileInfo::exists(s.sandbox.file())).arg(s.sandbox.setAside().size()).arg(s.sandbox.keyring.items().size()));
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("12.private-is-wiped-at-exit"), saw(answer, kSignedOut, QStringLiteral("private")), describe(answer));
}

void otherSpaces(Scenario& s)
{
    for (char const* phase : { "ai-off-then-sandboxed", "ai-off-and-sandboxed-at-once", "share-then-sandboxed" }) {
        s.site.forget();
        s.sandbox.writeConfig(true);
        s.report(QStringLiteral("15.%1").arg(QLatin1String(phase)), s.run(QString::fromLatin1(phase)).exitFailures == 0);
        auto const requests = s.site.requests(QStringLiteral("/who?as=space"));
        s.report(QStringLiteral("15.%1-request").arg(QLatin1String(phase)),
            !requests.isEmpty() && std::none_of(requests.cbegin(), requests.cend(), [](auto const& r) { return r.cookies.contains(kAgentSecret); }),
            QStringLiteral("requests=%1").arg(requests.size()));
    }
}

void miniRavelAndSettings(Scenario& s)
{
    s.report(QStringLiteral("16.mini-ravel"), s.run(QStringLiteral("mini-ravel")).exitFailures == 0);
    s.sandbox.writeConfig(true);
    s.report(QStringLiteral("17.settings-tells-the-truth"), s.run(QStringLiteral("settings-text")).exitFailures == 0);
    s.sandbox.writeConfig(true);
    s.report(QStringLiteral("17.settings-with-a-sandboxed-space"), s.run(QStringLiteral("settings-sandboxed-space")).exitFailures == 0);
    s.sandbox.writeConfig(true);
    s.report(QStringLiteral("17.the-welcome-says-the-same"), s.run(QStringLiteral("welcome-text")).exitFailures == 0);
}

void setAsideLogins(Scenario& s)
{
    s.report(QStringLiteral("18.sign-in"), s.run(QStringLiteral("sign-in")).exitFailures == 0);
    QByteArray const good = s.sandbox.fileBytes();
    auto const keys = s.sandbox.keyring.items();
    // Newer damaged files must not push the good one out.
    for (int i = 0; i < 3; ++i) {
        QFile damaged(QDir(s.sandbox.profile()).filePath(QStringLiteral("agent-session.unreadable-29990101-00000%1-000.bin").arg(i)));
        if (damaged.open(QIODevice::WriteOnly))
            damaged.write("damaged");
    }
    // Two starts with another keyring, and no new logins.
    s.sandbox.keyring.removeAllItems();
    for (int start = 1; start <= 2; ++start) {
        Answer const answer = s.run(QStringLiteral("look"));
        s.report(QStringLiteral("18.another-keyring-%1").arg(start),
            saw(answer, kSignedOut, QStringLiteral("kept"), /*unreadable=*/true) && s.sandbox.hasSetAside(good) && !QFileInfo::exists(s.sandbox.file()),
            describe(answer));
    }
    s.sandbox.setKeys(keys);
    Answer answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("18.right-keyring-again"), saw(answer, kAgentSignedIn, QStringLiteral("kept")), describe(answer));
    s.report(QStringLiteral("18.back-in-its-place"), QFileInfo::exists(s.sandbox.file()) && !s.sandbox.hasSetAside(good));

    // The same, with new logins saved under the other keyring.
    s.sandbox.keyring.removeAllItems();
    s.report(QStringLiteral("19.sign-in-with-another-keyring"), s.run(QStringLiteral("sign-in")).exitFailures == 0);
    s.sandbox.setKeys(keys);
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("19.right-keyring-again"), saw(answer, kAgentSignedIn, QStringLiteral("kept")), describe(answer));

    // ---- Keys: another profile's stays, and none of this one's is left behind ----
    FakeSecretService::Item const other { QStringLiteral("Another profile"), AgentSessionStore::keyAttributes("another-profile!"), "a2V5" };
    auto onlyTheOther = [&]() {
        auto const items = s.sandbox.keyring.items();
        return items.size() == 1 && items.first().attributes == other.attributes;
    };
    s.sandbox.keyring.addItem(other);
    s.report(QStringLiteral("20.sign-out"), s.run(QStringLiteral("sign-out")).exitFailures == 0);
    s.report(QStringLiteral("20.nothing-set-aside-left"), s.sandbox.setAside().isEmpty());
    auto const left = s.sandbox.keyring.items();
    bool const keptOther = std::any_of(left.cbegin(), left.cend(), [&](auto const& item) { return item.attributes == other.attributes; });
    s.report(QStringLiteral("20.other-profile-keeps-its-key"), keptOther);
    s.sandbox.setKeys({ other });
    s.report(QStringLiteral("21.sign-in-again"), s.run(QStringLiteral("sign-in")).exitFailures == 0 && s.sandbox.keyring.items().size() == 2);
    s.sandbox.writeConfig(true, "[automation.spaces.automation]\ntrust = \"read-only\"\nlogins = \"sandboxed\"\n");
    s.sandbox.keyring.setMode(FakeSecretService::Mode::Hangs);
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("21.private-with-a-silent-keyring"),
        saw(answer, kSignedOut, QStringLiteral("private")) && !QFileInfo::exists(s.sandbox.file()), describe(answer));
    s.sandbox.keyring.setMode(FakeSecretService::Mode::Open);
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("21.key-deleted-at-the-next-start"), answer.exitFailures == 0 && onlyTheOther(),
        QStringLiteral("keys=%1").arg(s.sandbox.keyring.items().size()));
}

// A keyring that keeps losing its key leaves one more file each time. There is a limit, and the logins
// most likely to open again stay.
void tooManySetAside(Scenario& s)
{
    s.report(QStringLiteral("22.sign-in"), s.run(QStringLiteral("sign-in")).exitFailures == 0);
    QByteArray const good = s.sandbox.fileBytes();
    auto const keys = s.sandbox.keyring.items();
    QDir const profile(s.sandbox.profile());
    // The oldest can't be read now, so nobody knows about it; the keys of the next five are gone.
    QString const unknown = QStringLiteral("agent-session.unreadable-20190101-000000-000.bin");
    auto goneName = [](int i) { return QStringLiteral("agent-session.unreadable-20200101-00000%1-000.bin").arg(i); };
    auto write = [&](QString const& name, QByteArray const& bytes) {
        QFile file(profile.filePath(name));
        if (file.open(QIODevice::WriteOnly))
            file.write(bytes);
    };
    write(unknown, good);
    QFile::setPermissions(profile.filePath(unknown), {});
    for (int i = 0; i < 5; ++i) {
        QByteArray other = good;
        if (other.size() > 9)
            other[9] = static_cast<char>(other[9] ^ (i + 1)); // the first byte of the key's id
        write(goneName(i), other);
    }
    s.sandbox.keyring.removeAllItems();
    Answer answer = s.run(QStringLiteral("look"));
    QStringList const left = s.sandbox.setAside();
    s.report(QStringLiteral("22.keeps-five"), left.size() == 5, QStringLiteral("%1 files, %2").arg(left.size()).arg(describe(answer)));
    s.report(QStringLiteral("22.keeps-the-right-ones"),
        s.sandbox.hasSetAside(good) && left.contains(unknown) && !left.contains(goneName(0)) && !left.contains(goneName(1)) && left.contains(goneName(4)),
        left.join(QStringLiteral(", ")));
    s.sandbox.setKeys(keys);
    answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("22.good-one-still-opens"), saw(answer, kAgentSignedIn, QStringLiteral("kept")), describe(answer));
    for (int start = 1; start <= 2; ++start) {
        s.sandbox.keyring.removeAllItems();
        QByteArray const newest = s.sandbox.fileBytes();
        bool const ok = s.run(QStringLiteral("sign-in")).exitFailures == 0;
        s.report(QStringLiteral("22.key-lost-again-%1").arg(start), ok && s.sandbox.setAside().size() == 5 && s.sandbox.hasSetAside(newest),
            QStringLiteral("%1 files").arg(s.sandbox.setAside().size()));
    }
}

void crash(Scenario& s)
{
    Answer answer = s.run(QStringLiteral("sign-in-then-crash"), [](QProcess& child) { ::kill(static_cast<pid_t>(child.processId()), SIGKILL); });
    s.report(QStringLiteral("13.killed"), s.sandbox.ready && answer.killed);
    answer = s.run(QStringLiteral("look"));
    // The person's own login after a crash is another gate's subject (--verify-session-cookies).
    s.report(QStringLiteral("13.signed-in-after-a-crash"),
        answer.exitFailures == 0 && answer.said.value(QStringLiteral("agent")) == kAgentSignedIn, describe(answer));
}

// RAV-599: what an assistant left in its folder is the person's after a restart.
void giftFolder(Scenario& s)
{
    s.report(QStringLiteral("23.assistant-at-work"), s.run(QStringLiteral("gift-folder")).exitFailures == 0);
    s.report(QStringLiteral("23.every-tab-opens-after-a-restart"), s.run(QStringLiteral("gifts-after-restart")).exitFailures == 0);
}

void giftFolderAfterCrash(Scenario& s)
{
    Answer const answer = s.run(QStringLiteral("gift-folder-then-crash"), [](QProcess& child) { ::kill(static_cast<pid_t>(child.processId()), SIGKILL); });
    s.report(QStringLiteral("24.killed-while-an-assistant-works"), answer.killed);
    s.report(QStringLiteral("24.every-tab-opens-after-a-crash"), s.run(QStringLiteral("gifts-after-restart")).exitFailures == 0);
}

void noKeyring(Scenario& s)
{
    s.sandbox.keyring.setMode(FakeSecretService::Mode::Absent);
    s.report(QStringLiteral("14.works-without-a-keyring"),
        s.sandbox.ready && s.run(QStringLiteral("sign-in"), {}, QStringLiteral("no-keyring")).exitFailures == 0);
    QStringList const leaks = s.sandbox.filesWith(kAgentSecret);
    s.report(QStringLiteral("14.nothing-written-without-a-keyring"), !QFileInfo::exists(s.sandbox.file()) && leaks.isEmpty(), leaks.join(QStringLiteral(", ")));
    Answer const answer = s.run(QStringLiteral("look"));
    s.report(QStringLiteral("14.wiped-at-exit-without-a-keyring"), saw(answer, kSignedOut, QStringLiteral("no-keyring")), describe(answer));
    s.report(QStringLiteral("14.settings-say-so"), s.run(QStringLiteral("settings"), {}, QStringLiteral("no-keyring")).exitFailures == 0);
}

}

bool agentLoginsSandboxOk(QString* why)
{
    auto const refuse = [&](QString const& reason) {
        if (why)
            *why = reason;
        return false;
    };
    QFileInfo const sandbox(qEnvironmentVariable("RAVEL_VERIFY_AGENT_LOGINS_SANDBOX"));
    if (!sandbox.isAbsolute() || !sandbox.isDir())
        return refuse(QStringLiteral("it only runs as a child of --verify-agent-logins"));
    QString const root = sandbox.canonicalFilePath() + QLatin1Char('/');
    for (char const* name : { "HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR" }) {
        if (!QFileInfo(qEnvironmentVariable(name)).canonicalFilePath().startsWith(root))
            return refuse(QStringLiteral("%1 is outside the sandbox").arg(QString::fromLatin1(name)));
    }
    // Never the person's own keyring.
    if (!qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS").startsWith(QStringLiteral("unix:path=") + root))
        return refuse(QStringLiteral("the D-Bus address is outside the sandbox"));
    return true;
}

void runVerifyAgentLoginsPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase)
{
    auto* root = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    Child child {
        .tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr,
        .config = RavelConfig::instance(),
        .store = AgentSessionStore::instance(),
        .site = fixtureBase,
        .phase = phase,
        .personSpace = {},
        .window = qobject_cast<QQuickWindow*>(root),
    };
    if (!child.tabs || !child.config) {
        child.failures = 1;
        child.finish();
        return;
    }
    if (phase == QStringLiteral("sign-in") || phase == QStringLiteral("sign-in-then-crash")) {
        // An early page must not cause the store to retain logins for a nonexistent Space.
        bool const authorized = child.tabs->hasAutomationSpace() && child.config->spaceAutomationTrust(kAutomation) != "off";
        auto const session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        session->add_browsing_owner();
        session->remove_browsing_owner();
        child.check(QStringLiteral("early-session-requires-authorized-space"),
            authorized ? !session->browsing_has_ended() && WebView::Application::private_session_if_open() == session
                       : session->browsing_has_ended() && child.store->state() == "off");
    }
    if (child.config->automationEnabled())
        child.check(QStringLiteral("automation-space"), child.tabs->ensureAutomationSpace() == kAutomation);
    for (auto const& space : child.tabs->workspaces()) {
        if (!RavelConfig::isAutomationSpaceKey(space.id)) {
            child.personSpace = space.id;
            break;
        }
    }
    if (phase == QStringLiteral("sign-in"))
        childSignIn(child, /*crash=*/false);
    else if (phase == QStringLiteral("sign-in-then-crash"))
        childSignIn(child, /*crash=*/true);
    else if (phase == QStringLiteral("look"))
        childLook(child, /*patient=*/false);
    else if (phase == QStringLiteral("look-and-try-again"))
        childLook(child, /*patient=*/true);
    else if (phase == QStringLiteral("sign-out"))
        childSignOut(child);
    else if (phase == QStringLiteral("private"))
        childPrivate(child);
    else if (phase == QStringLiteral("gift-folder") || phase == QStringLiteral("gift-folder-then-crash"))
        childGiftFolder(child, phase != QStringLiteral("gift-folder"));
    else if (phase == QStringLiteral("gifts-after-restart"))
        childGiftsAfterRestart(child);
    else if (phase == QStringLiteral("other-space"))
        childOtherSpace(child);
    else if (phase == QStringLiteral("settings"))
        childSettings(child);
    else if (phase == QStringLiteral("settings-text"))
        childSettingsText(child);
    else if (phase == QStringLiteral("settings-sandboxed-space"))
        childSettingsSandboxed(child);
    else if (phase == QStringLiteral("welcome-text"))
        childWelcomeText(child);
    else if (phase == QStringLiteral("mini-ravel"))
        childMiniRavel(child);
    else if (phase.endsWith(QStringLiteral("-sandboxed")) || phase.endsWith(QStringLiteral("-sandboxed-at-once")))
        childLeavesNothing(child);
    else {
        child.check(QStringLiteral("known-phase"), false);
        child.finish();
    }
}

int runVerifyAgentLogins()
{
    struct Entry {
        QString name;
        void (*body)(Scenario&);
    };
    QVector<Entry> const entries {
        { QStringLiteral("restart"), restartAndKeyringTrouble },
        { QStringLiteral("signout"), signOutAndPrivate },
        { QStringLiteral("crash"), crash },
        { QStringLiteral("bare"), noKeyring },
        { QStringLiteral("spaces"), otherSpaces },
        { QStringLiteral("mini"), miniRavelAndSettings },
        { QStringLiteral("aside"), setAsideLogins },
        { QStringLiteral("limit"), tooManySetAside },
        { QStringLiteral("gifts"), giftFolder },
        { QStringLiteral("gifts-crash"), giftFolderAfterCrash },
    };
    std::atomic<int> checks { 0 };
    std::atomic<int> failures { 0 };
    std::vector<std::thread> threads;
    for (Entry const& entry : entries) {
        threads.emplace_back([&checks, &failures, entry]() {
            QEventLoop loop; // gives this thread an event dispatcher, for its child processes
            Scenario scenario(entry.name);
            if (scenario.failures == 0)
                entry.body(scenario);
            scenario.report(QStringLiteral("nothing-in-the-output-%1").arg(entry.name),
                !scenario.allOutput.contains(kAgentSecret) && !scenario.allOutput.contains(kPersonSecret)
                    && !scenario.allOutput.contains(kAgentCookieName));
            checks += scenario.checks;
            failures += scenario.failures;
        });
    }
    for (std::thread& thread : threads)
        thread.join();
    if (failures > 0) {
        std::cerr << "ravel-shell: verify-agent-logins FAILED (" << failures << " check(s) failed)\n";
        return 1;
    }
    std::cout << "ravel-shell: verify-agent-logins OK (" << checks << "/" << checks << " checks passed)\n";
    return 0;
}

}
