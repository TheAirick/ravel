#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/AgentSessionFile.h"
#include "model/AgentSessionStore.h"
#include "model/TabManager.h"
#include "verify/FakeSecretService.h"
#include "verify/VerifyGates.h"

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
#include <QUrl>
#include <QUrlQuery>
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
    QElapsedTimer waited;
    waited.start();
    while (!done()) {
        if (waited.elapsed() >= timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return true;
}

void pump(int ms)
{
    pumpUntil([]() { return false; }, ms);
}

// ---- Child shell ----

QString const kSignedOut = QStringLiteral("agentCookie=0 agentLongCookie=0 agentStorage=0 personCookie=0 personStorage=0");
QString const kAgentSignedIn = QStringLiteral("agentCookie=1 agentLongCookie=1 agentStorage=1 personCookie=0 personStorage=0");
QString const kPersonSignedIn = QStringLiteral("agentCookie=0 agentLongCookie=0 agentStorage=0 personCookie=1 personStorage=1");

QQuickItem* findItem(QQuickItem* root, QString const& name)
{
    if (!root || root->objectName() == name)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* found = findItem(child, name))
            return found;
    }
    return nullptr;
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
            return view && view->hasLivePageView() && !view->isLoading() && view->url().endsWith(path);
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

    QString who(int tabId, QString const& path)
    {
        RavelWebViewItem* view = loaded(tabId, path);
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

    void writeConfig(bool automation) const
    {
        QFile file(QDir(dir.path()).filePath(QStringLiteral("config/ravel/config.toml")));
        if (file.open(QIODevice::WriteOnly))
            file.write(automation ? "[automation]\nenabled = true\n" : "[automation]\nenabled = false\n");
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
            for (qsizetype i = std::max<qsizetype>(0, lines.size() - 40); i < lines.size(); ++i)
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
            opened = AgentSessionFile::open(s.sandbox.fileBytes(), QByteArray::fromBase64(s.sandbox.keyring.items().first().secret)).value_or(QByteArray());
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

void crash(Scenario& s)
{
    Answer answer = s.run(QStringLiteral("sign-in-then-crash"), [](QProcess& child) { ::kill(static_cast<pid_t>(child.processId()), SIGKILL); });
    s.report(QStringLiteral("13.killed"), s.sandbox.ready && answer.killed);
    answer = s.run(QStringLiteral("look"));
    // The person's own login after a crash is another gate's subject (--verify-session-cookies).
    s.report(QStringLiteral("13.signed-in-after-a-crash"),
        answer.exitFailures == 0 && answer.said.value(QStringLiteral("agent")) == kAgentSignedIn, describe(answer));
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
        // Before there is an Automation Space, an agent's background page can come and go. The engine ends
        // a private session with its last owner; the store must own the one it watches, or what agents
        // sign in to from here on lands in another session and is never saved.
        auto const session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
        session->add_browsing_owner();
        session->remove_browsing_owner();
        child.check(QStringLiteral("session-outlives-an-early-page"),
            !session->browsing_has_ended() && WebView::Application::private_session_if_open() == session);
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
    else if (phase == QStringLiteral("other-space"))
        childOtherSpace(child);
    else if (phase == QStringLiteral("settings"))
        childSettings(child);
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
