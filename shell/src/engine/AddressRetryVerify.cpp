#include "engine/AddressRetryVerify.h"

#include "automation/AuthReadPolicy.h"
#include "config/RavelConfig.h"
#include "engine/EngineSettings.h"
#include "engine/FailedHostLookups.h"
#include "engine/RavelWebViewItem.h"
#include "model/HistoryStore.h"
#include "model/TabManager.h"

#include <LibWebView/Application.h>
#include <LibWebView/Settings.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJSValue>
#include <QJsonObject>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickWindow>
#include <QThread>

#include <algorithm>
#include <arpa/inet.h>
#include <functional>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace Ravel {

namespace {

constexpr uint32_t kWebAddress = 0x7f000001u;     // 127.0.0.1
constexpr uint32_t kRefusedAddress = 0x7f000009u; // 127.0.0.9: nothing listens
constexpr uint32_t kSilentAddress = 0x7f00000au;  // 127.0.0.10: listens, never answers

int boundSocket(int type, uint32_t address, uint16_t port, uint16_t* actualPort)
{
    int const fd = ::socket(AF_INET, type | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(address);
    addr.sin_port = htons(port);
    socklen_t len = sizeof(addr);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0
        || (type == SOCK_STREAM && ::listen(fd, 64) != 0)
        || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        return -1;
    }
    if (actualPort)
        *actualPort = ntohs(addr.sin_port);
    return fd;
}

struct Harness {
    int failures { 0 };

    void step(QString const& name, bool ok, QString const& detail)
    {
        std::string const line = QStringLiteral("ravel-shell: verify-address-retry [%1] %2 (%3)")
                                     .arg(name, ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), detail)
                                     .toStdString();
        failures += ok ? 0 : 1;
        (ok ? std::cout : std::cerr) << line << "\n" << std::flush;
    }

    static bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
    {
        QElapsedTimer t;
        t.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
            if (pred())
                return true;
            QThread::msleep(5);
        } while (t.elapsed() < timeoutMs);
        return false;
    }

    static void pumpMs(int ms)
    {
        pumpUntil([] { return false; }, ms);
    }
};

bool showsPage(RavelWebViewItem const* view, QString const& host)
{
    return view && !view->isLoading() && view->url().contains(host) && view->title() == QStringLiteral("Page at ") + host;
}

bool showsError(RavelWebViewItem const* view, QString const& host)
{
    return view && !view->isLoading() && view->title().contains(QStringLiteral("reach")) && view->title().contains(host);
}

// RAV-239: a visit that failed adds nothing to History, and no good name or icon gives way to an error page's.
void checkFailedVisitsChangeNothing(Harness& h, TabManager& tabs, AddressRetryFixtureServer& server)
{
    using Answer = AddressRetryFixtureServer::Answer;
    auto* history = HistoryStore::instance();
    auto active = [&] { return tabs.webViewForTab(tabs.activeTabId()); };
    auto saved = [&](QString const& url) -> std::optional<HistoryEntry> {
        for (auto const& entry : history->entries()) {
            if (entry.url == url)
                return entry;
        }
        return {};
    };
    auto nameOf = [&](int tabId) {
        auto const* tab = tabs.tabById(tabId);
        return tab ? tab->title : QString();
    };
    auto iconOf = [&](int tabId) {
        auto const* tab = tabs.tabById(tabId);
        return tab ? tab->faviconSource : QString();
    };
    auto fails = [&](QString const& site) { return Harness::pumpUntil([&] { return showsError(active(), site); }, 15000); };
    auto works = [&](QString const& site) { return Harness::pumpUntil([&] { return showsPage(active(), site); }, 15000); };
    // A page with an icon, loaded in a tab of its own.
    auto openWithIcon = [&](QString const& site) {
        server.setAnswer(site, Answer::Right);
        tabs.createTab(server.url(site, QStringLiteral("/icon")), true);
        int const tab = tabs.activeTabId();
        works(site);
        Harness::pumpUntil([&] { return !iconOf(tab).isEmpty(); }, 5000);
        return tab;
    };
    auto errorsInHistory = [&] {
        QStringList names;
        for (auto const& entry : history->entries()) {
            if (entry.title.contains(QStringLiteral("reach ")))
                names.append(entry.title);
        }
        return names;
    };
    QString const other = QStringLiteral("names-other.example");
    server.setAnswer(other, Answer::Right);

    // Everything the steps before this one failed to load. Real pages of theirs are there.
    h.step(QStringLiteral("9.history-has-no-error-pages"), history->count() > 0 && errorsInHistory().isEmpty(),
        QStringLiteral("entries=%1 errorPages=%2").arg(history->count()).arg(errorsInHistory().join(QStringLiteral(", "))));

    // A page that worked, then didn't on a reload, then does again.
    {
        QString const site = QStringLiteral("names-reload.example");
        QString const url = server.url(site, QStringLiteral("/icon"));
        QString const name = QStringLiteral("Page at ") + site;
        int const tab = openWithIcon(site);
        QString const icon = iconOf(tab);
        auto const before = saved(url);
        server.setDown(site, true);
        tabs.reload();
        bool const failed = fails(site);
        Harness::pumpMs(200);
        auto const after = saved(url);
        h.step(QStringLiteral("9a.failed-reload-keeps-history"),
            failed && before && after && before->title == name && after->title == name && !icon.isEmpty()
                && after->faviconSource == icon && after->visitCount == before->visitCount && after->visitedAtMs == before->visitedAtMs,
            QStringLiteral("errorShown=%1 before=%2 after=%3 visits=%4").arg(failed).arg(before ? before->title : QString(), after ? after->title : QString()).arg(after ? after->visitCount : 0));
        h.step(QStringLiteral("9a.failed-reload-keeps-tab-name-and-icon"), failed && nameOf(tab) == name && !icon.isEmpty() && iconOf(tab) == icon,
            QStringLiteral("name=%1 iconKept=%2").arg(nameOf(tab)).arg(iconOf(tab) == icon));

        // Closed while the error shows: the recently closed list has the page's own name and icon.
        tabs.createTab(server.url(other), true);
        works(other);
        tabs.closeTab(tab);
        Harness::pumpMs(200);
        QVariantMap const closed = tabs.closedTabsForWorkspace({}, 1).value(0).toMap();
        h.step(QStringLiteral("9b.recently-closed-keeps-name"),
            closed.value(QStringLiteral("title")).toString() == name && closed.value(QStringLiteral("faviconSource")).toString() == icon,
            QStringLiteral("name=%1").arg(closed.value(QStringLiteral("title")).toString()));

        server.setDown(site, false);
        tabs.createTab(url, true);
        bool const again = works(site);
        Harness::pumpMs(200);
        auto const visited = saved(url);
        h.step(QStringLiteral("9c.next-good-visit-counts"), again && visited && visited->title == name && before && visited->visitedAtMs > before->visitedAtMs,
            QStringLiteral("loaded=%1 name=%2").arg(again).arg(visited ? visited->title : QString()));
    }

    // From a good page to one that fails, by a link: neither changes the good page's entry, and the tab is
    // called after the site that failed, not after the page it left.
    {
        QString const site = QStringLiteral("names-from.example");
        QString const dead = QStringLiteral("names-dead.example");
        server.setAnswer(site, Answer::Right);
        QString const from = server.url(site, QStringLiteral("/link?") + server.url(dead));
        tabs.createTab(from, true);
        bool const loaded = works(site);
        Harness::pumpMs(200);
        active()->sendSyntheticClickForTesting(active()->width() / 2, active()->height() / 2, Qt::LeftButton, Qt::NoModifier);
        bool const failed = fails(dead);
        Harness::pumpMs(200);
        auto const entry = saved(from);
        h.step(QStringLiteral("9d.failed-link-leaves-the-page-alone"),
            loaded && failed && entry && entry->title == QStringLiteral("Page at ") + site && !saved(server.url(dead)) && nameOf(tabs.activeTabId()) == dead,
            QStringLiteral("errorShown=%1 page=%2 failedSaved=%3 tab=%4").arg(failed).arg(entry ? entry->title : QString()).arg(saved(server.url(dead)).has_value()).arg(nameOf(tabs.activeTabId())));
    }

    // Back from a page that failed to reload, and forward to it again: both pages keep their own names.
    {
        QString const first = QStringLiteral("names-first.example");
        QString const second = QStringLiteral("names-second.example");
        server.setAnswer(first, Answer::Right);
        server.setAnswer(second, Answer::Right);
        tabs.createTab(server.url(first), true);
        bool ok = works(first);
        tabs.navigateActive(server.url(second));
        ok = ok && works(second);
        server.setDown(second, true);
        tabs.reload();
        ok = ok && fails(second);
        QStringList names;
        auto note = [&] {
            Harness::pumpMs(200);
            for (QString const& site : { first, second }) {
                auto const entry = saved(server.url(site));
                names.append(entry ? entry->title : QStringLiteral("none"));
            }
        };
        active()->goBack();
        ok = ok && works(first);
        note();
        active()->goForward();
        ok = ok && fails(second);
        note();
        server.setDown(second, false);
        QString const one = QStringLiteral("Page at ") + first, two = QStringLiteral("Page at ") + second;
        h.step(QStringLiteral("9g.back-and-forward-keep-names"), ok && names == QStringList { one, two, one, two } && nameOf(tabs.activeTabId()) == second,
            QStringLiteral("pagesShown=%1 saved=%2 tab=%3").arg(ok).arg(names.join(QStringLiteral(", ")), nameOf(tabs.activeTabId())));
    }

    // An Essential and a Pinned tab that were asleep and don't load when picked; the next try works.
    for (bool essential : { true, false }) {
        QString const site = essential ? QStringLiteral("names-essential.example") : QStringLiteral("names-pinned.example");
        QString const name = QStringLiteral("Page at ") + site;
        int const tab = openWithIcon(site);
        QString const icon = iconOf(tab);
        if (essential)
            tabs.setTabEssential(tab, true);
        else
            tabs.setTabPinned(tab, true);
        tabs.createTab(server.url(other), true);
        works(other);
        bool const unloaded = tabs.unloadTab(tab);
        Harness::pumpMs(300);
        server.setDown(site, true);
        tabs.activateTab(tab);
        bool const failed = fails(site);
        Harness::pumpMs(200);
        QString const nameWhileDown = nameOf(tab);
        bool const iconWhileDown = !icon.isEmpty() && iconOf(tab) == icon;
        server.setDown(site, false);
        tabs.reload();
        bool const again = works(site);
        h.step(essential ? QStringLiteral("9e.essential-keeps-name-and-icon") : QStringLiteral("9e.pinned-keeps-name-and-icon"),
            unloaded && failed && nameWhileDown == name && iconWhileDown && again && nameOf(tab) == name,
            QStringLiteral("unloaded=%1 errorShown=%2 name=%3 iconKept=%4 worksAgain=%5").arg(unloaded).arg(failed).arg(nameWhileDown).arg(iconWhileDown).arg(again));
    }

    // RAV-250: a page visited before that hasn't given its name yet, only its address, and is left again.
    {
        QString const site = QStringLiteral("names-late.example");
        QString const url = server.url(site, QStringLiteral("/nameless"));
        QString const known = QStringLiteral("Known name");
        server.setAnswer(site, Answer::Right);
        auto run = [&](QString const& script) {
            bool done = false;
            active()->evaluateJavaScript(script, [&done](QString const&) { done = true; });
            return Harness::pumpUntil([&] { return done; }, 5000);
        };
        auto entryName = [&] { auto const entry = saved(url); return entry ? entry->title : QStringLiteral("none"); };
        tabs.createTab(server.url(other), true);
        bool ok = works(other);
        tabs.navigateActive(url);
        ok = ok && Harness::pumpUntil([&] { return !active()->isLoading() && saved(url).has_value(); }, 15000);
        QString const before = entryName();
        run(QStringLiteral("document.title='%1'").arg(known));
        ok = ok && Harness::pumpUntil([&] { return entryName() == known; }, 5000);
        auto const visitedBefore = saved(url);

        // Again, by a link: first only the address has come, then the page has loaded and still has no name.
        active()->goBack();
        ok = ok && works(other);
        QStringList names { entryName() };
        QStringList titles;
        auto const watch = QObject::connect(active(), &RavelWebViewItem::titleChanged, active(), [&] {
            titles.append(active()->title());
            names.append(entryName());
        });
        run(QStringLiteral("location.href='%1'").arg(url));
        ok = ok && Harness::pumpUntil([&] { return !active()->isLoading() && active()->url() == url && saved(url) && saved(url)->visitedAtMs > visitedBefore->visitedAtMs; }, 15000);
        names.append(entryName());
        // It moves on to another address of its own, still without a name, and is left.
        run(QStringLiteral("history.replaceState({},'','?view=2')"));
        names.append(entryName());
        active()->goBack();
        ok = ok && works(other);
        QObject::disconnect(watch);
        names.append(entryName());
        h.step(QStringLiteral("9h.known-name-stays-until-the-page-gives-one"),
            ok && titles.contains(url) && names.count(known) == names.size() && names.size() >= 5,
            QStringLiteral("shown=%1 firstName=%2 addressAsTitle=%3 saved=%4").arg(ok).arg(before).arg(titles.contains(url)).arg(names.join(QStringLiteral(", "))));

        tabs.navigateActive(url);
        ok = Harness::pumpUntil([&] { return !active()->isLoading() && active()->url() == url && active()->title() == url; }, 15000);
        run(QStringLiteral("document.title='New name'"));
        bool const renamed = Harness::pumpUntil([&] { return entryName() == QStringLiteral("New name"); }, 5000);
        h.step(QStringLiteral("9h.new-name-wins"), ok && renamed, QStringLiteral("loaded=%1 name=%2").arg(ok).arg(entryName()));
    }

    // RAV-251: a web app with one name for all its pages, moved to another of them, then a reload that fails.
    for (QString const& kind : { QStringLiteral("tab"), QStringLiteral("pinned"), QStringLiteral("essential") }) {
        QString const site = QStringLiteral("names-app-%1.example").arg(kind);
        QString const dead = QStringLiteral("names-app-dead-%1.example").arg(kind);
        QString const name = QStringLiteral("Page at ") + site;
        int const tab = openWithIcon(site);
        if (kind == QStringLiteral("pinned"))
            tabs.setTabPinned(tab, true);
        else if (kind == QStringLiteral("essential"))
            tabs.setTabEssential(tab, true);
        auto move = [&](QString const& view) {
            active()->evaluateJavaScript(QStringLiteral("history.pushState({},'','?view=%1')").arg(view), nullptr);
            return Harness::pumpUntil([&] { return tabs.tabById(tab)->url.endsWith(QStringLiteral("?view=") + view); }, 5000);
        };
        bool const moved = move(QStringLiteral("2")) && move(QStringLiteral("3"));
        server.setDown(site, true);
        tabs.reload();
        bool const failed = fails(site);
        Harness::pumpMs(200);
        QString const whileDown = nameOf(tab);
        server.setDown(site, false);
        tabs.reload();
        bool const again = works(site) && nameOf(tab) == name;
        // Another site's failure is never called by the app's name, also right after the app moved.
        bool const movedAgain = move(QStringLiteral("4"));
        tabs.navigateActive(server.url(dead));
        bool const otherFailed = fails(dead);
        Harness::pumpMs(200);
        h.step(QStringLiteral("9i.web-app-%1-keeps-its-name").arg(kind),
            moved && failed && whileDown == name && again && movedAgain && otherFailed && nameOf(tab) == dead,
            QStringLiteral("moved=%1 errorShown=%2 name=%3 worksAgain=%4 otherSite=%5").arg(moved && movedAgain).arg(failed && otherFailed).arg(whileDown).arg(again).arg(nameOf(tab)));
    }

    // Quit while an error shows, start again with the site still down.
    {
        QString const site = QStringLiteral("names-restart.example");
        QString const name = QStringLiteral("Page at ") + site;
        int const tab = openWithIcon(site);
        QString const icon = iconOf(tab);
        server.setDown(site, true);
        tabs.reload();
        bool const failed = fails(site);
        Harness::pumpMs(200);
        QJsonObject const session = tabs.serializeSessionToJson();
        bool const restored = tabs.restoreSessionFromJson(session, /*deferAllTabs=*/true);
        int again = -1;
        for (auto const& entry : tabs.tabs()) {
            if (entry.url.contains(site))
                again = entry.id;
        }
        QString const nameAfterRestart = nameOf(again);
        tabs.activateTab(again);
        bool const failedAgain = fails(site);
        Harness::pumpMs(200);
        h.step(QStringLiteral("9f.restart-keeps-name-and-icon"),
            failed && restored && nameAfterRestart == name && failedAgain && nameOf(again) == name && !icon.isEmpty() && iconOf(again) == icon,
            QStringLiteral("errorShown=%1 restored=%2 name=%3 afterFailingAgain=%4 iconKept=%5")
                .arg(failed).arg(restored).arg(nameAfterRestart, nameOf(again)).arg(iconOf(again) == icon));
    }
}

}

AddressRetryFixtureServer::~AddressRetryFixtureServer()
{
    stop();
}

bool AddressRetryFixtureServer::start()
{
    m_lookupFd = boundSocket(SOCK_DGRAM, kWebAddress, 0, &m_lookupPort);
    m_webFd = boundSocket(SOCK_STREAM, kWebAddress, 0, &m_webPort);
    m_silentFd = boundSocket(SOCK_STREAM, kSilentAddress, m_webPort, nullptr);
    if (m_lookupFd < 0 || m_webFd < 0 || m_silentFd < 0) {
        stop();
        return false;
    }
    m_stop = false;
    m_lookupThread = std::thread([this] { lookupLoop(); });
    m_webThread = std::thread([this] { webLoop(); });
    return true;
}

void AddressRetryFixtureServer::stop()
{
    m_stop = true;
    for (auto* thread : { &m_lookupThread, &m_webThread }) {
        if (thread->joinable())
            thread->join();
    }
    for (int* fd : { &m_lookupFd, &m_webFd, &m_silentFd }) {
        if (*fd >= 0)
            ::close(*fd);
        *fd = -1;
    }
}

QString AddressRetryFixtureServer::url(QString const& host, QString const& path) const
{
    return QStringLiteral("http://%1:%2%3").arg(host).arg(m_webPort).arg(path);
}

void AddressRetryFixtureServer::setAnswer(QString const& host, Answer answer)
{
    std::lock_guard const lock(m_mutex);
    m_answers.insert(host.toUtf8(), answer);
}

QByteArrayList AddressRetryFixtureServer::takeLog()
{
    std::lock_guard const lock(m_mutex);
    return std::exchange(m_log, {});
}

void AddressRetryFixtureServer::setDown(QString const& host, bool down)
{
    std::lock_guard const lock(m_mutex);
    if (down)
        m_down.insert(host.toUtf8());
    else
        m_down.remove(host.toUtf8());
}

int AddressRetryFixtureServer::lookups(QString const& host) const
{
    std::lock_guard const lock(m_mutex);
    return m_lookups.value(host.toUtf8());
}

bool AddressRetryFixtureServer::silentSiteContacted() const
{
    pollfd pfd { m_silentFd, POLLIN, 0 }; // connections wait here; nobody accepts them
    return ::poll(&pfd, 1, 0) > 0;
}

void AddressRetryFixtureServer::lookupLoop()
{
    while (!m_stop) {
        pollfd pfd { m_lookupFd, POLLIN, 0 };
        if (::poll(&pfd, 1, 100) <= 0)
            continue;
        char buf[1500];
        sockaddr_in from {};
        socklen_t fromLen = sizeof(from);
        ssize_t const n = ::recvfrom(m_lookupFd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n < 17)
            continue;
        QByteArray const query(buf, n);

        // The question: length-prefixed labels up to an empty one, then type and class.
        QByteArray name;
        qsizetype at = 12;
        while (at < query.size() && query[at] != 0) {
            auto const length = static_cast<quint8>(query[at]);
            if (!name.isEmpty())
                name += '.';
            name += query.mid(at + 1, length);
            at += 1 + length;
        }
        if (at + 5 > query.size())
            continue;
        QByteArray const question = query.mid(12, at + 5 - 12);
        bool const asksIpv4 = query[at + 1] == 0 && query[at + 2] == 1;
        name = name.toLower();

        Answer answer = Answer::Missing;
        {
            std::lock_guard const lock(m_mutex);
            answer = m_answers.value(name, Answer::Missing);
            if (asksIpv4)
                ++m_lookups[name];
        }
        bool const missing = answer == Answer::Missing;
        bool const hasAddress = asksIpv4 && !missing;

        QByteArray reply = query.left(2);
        reply += '\x81';
        reply += missing ? '\x83' : '\x80';
        reply += QByteArray::fromHex("0001");
        reply += QByteArray::fromHex(hasAddress ? "00010000" : "00000001");
        reply += QByteArray::fromHex("0000");
        reply += question;
        if (hasAddress) {
            uint32_t const address = htonl(answer == Answer::Right ? kWebAddress
                    : answer == Answer::Refused                    ? kRefusedAddress
                                                                   : kSilentAddress);
            reply += QByteArray::fromHex("c00c00010001" "00000e10" "0004");
            reply += QByteArray(reinterpret_cast<char const*>(&address), 4);
        } else {
            // SOA of the root: "no such name" may be remembered for 60 s, "no IPv6 address" for an hour.
            QByteArray const seconds = QByteArray::fromHex(missing ? "0000003c" : "00000e10");
            reply += QByteArray::fromHex("0000060001") + seconds + QByteArray::fromHex("0016" "0000" "00000001")
                + seconds + seconds + seconds + seconds;
        }
        ::sendto(m_lookupFd, reply.constData(), static_cast<size_t>(reply.size()), 0, reinterpret_cast<sockaddr*>(&from), fromLen);
    }
}

void AddressRetryFixtureServer::webLoop()
{
    while (!m_stop) {
        pollfd pfd { m_webFd, POLLIN, 0 };
        if (::poll(&pfd, 1, 100) <= 0)
            continue;
        int const fd = ::accept4(m_webFd, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd >= 0) {
            serveWeb(fd);
            ::close(fd);
        }
    }
}

void AddressRetryFixtureServer::serveWeb(int fd)
{
    QByteArray request;
    while (!request.contains("\r\n\r\n")) {
        pollfd pfd { fd, POLLIN, 0 };
        char buf[2048];
        if (::poll(&pfd, 1, 500) <= 0)
            return;
        ssize_t const n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            return;
        request.append(buf, n);
    }
    {
        qsizetype const at = request.toLower().indexOf("\r\nhost:");
        QByteArray const site = request.mid(at + 7, request.indexOf('\r', at + 7) - at - 7).trimmed();
        std::lock_guard const lock(m_mutex);
        if (m_down.contains(site.left(site.lastIndexOf(':'))))
            return;
    }
    QByteArray const target = request.left(request.indexOf('\r')).split(' ').value(1);
    QByteArray const path = target.left(target.indexOf('?') < 0 ? target.size() : target.indexOf('?'));
    QByteArray const argument = target.mid(path.size() + 1);

    QByteArray body = "<!doctype html><meta charset=utf-8>";
    if (path != "/nameless")
        body += "<script>document.title='Page at '+location.hostname</script>";
    QByteArray const linkAllOver = "href='" + argument + "' style='position:fixed;inset:50px 0 0;background:#dbeafe'>link</a>";
    if (path == "/log") {
        std::lock_guard const lock(m_mutex);
        m_log.append(argument);
    } else if (path == "/link")
        body += "<a " + linkAllOver;
    else if (path == "/newtab")
        body += "<a target=_blank rel=opener " + linkAllOver;
    else if (path == "/popup")
        body += "<script>onclick=()=>window.open('" + argument + "','_blank','width=500,height=400')</script>";
    else if (path == "/unsaved")
        body += "<script>addEventListener('beforeunload',e=>{e.preventDefault();e.returnValue='x'})</script><a " + linkAllOver;
    else if (path == "/watch")
        body += "<script>let n=0;const log=m=>navigator.sendBeacon('/log?'+(++n)+m);"
                "addEventListener('beforeunload',()=>log('beforeunload'));addEventListener('pagehide',()=>log('pagehide'));"
                "if(window.navigation){navigation.addEventListener('navigate',e=>{log('navigate');e.signal.addEventListener('abort',()=>log('abort'))});"
                "navigation.addEventListener('navigateerror',()=>log('navigateerror'))}</script><a " + linkAllOver;
    else if (path == "/icon")
        body += "<link rel=icon href='data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAIAAACQkWg2AAAAFklEQVR42mO4oOBAEmIY1TCqYfhqAAAuXjAQh7nDggAAAABJRU5ErkJggg=='><h1>A page with an icon</h1>";
    else if (path == "/jump")
        body += "<script>setTimeout(()=>{location.href='" + argument + "'},50)</script>";
    else
        body += "<h1>A page</h1>";
    QByteArray const reply = "HTTP/1.1 " + QByteArray(path == "/favicon.ico" ? "404 Not Found" : "200 OK")
        + "\r\nContent-Type: text/html\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: "
        + QByteArray::number(body.size()) + "\r\n\r\n" + body;
    (void)::send(fd, reply.constData(), static_cast<size_t>(reply.size()), MSG_NOSIGNAL);
}

void runAddressRetryVerify(QQmlApplicationEngine& engine, AddressRetryFixtureServer& server, QList<QQmlError> const& qmlWarnings)
{
    using Answer = AddressRetryFixtureServer::Answer;
    Harness h;
    auto* root = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* peekWindow = root ? root->findChild<QQuickWindow*>(QStringLiteral("peekWindow")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!tabs || !peekWindow || !config) {
        h.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("missing window, tabManager, peekWindow or config"));
        QCoreApplication::exit(1);
        return;
    }
    EngineSettings::use_dns_server(WebView::Application::settings(),
        WebView::DNSOverUDP { .server_address = "127.0.0.1", .port = server.lookupPort(), .validate_dnssec_locally = false });

    // A name of its own for every case, so that nothing is remembered from another one.
    auto host = [](char const* name) { return QStringLiteral("%1.example").arg(QLatin1String(name)); };
    auto active = [&] { return tabs->webViewForTab(tabs->activeTabId()); };
    auto freshLookups = [] { return FailedHostLookups::lookupsForTesting(); };
    constexpr int kPromptMs = 4000;

    QString const good = host("good");
    server.setAnswer(good, Answer::Right);

    // ---- 1. Normal pages: one lookup, nothing extra on reload or a second visit ----
    tabs->createTab(server.url(good), true);
    bool const firstLoad = Harness::pumpUntil([&] { return showsPage(active(), good); }, 15000);
    quint64 const generation = active() ? active()->navigationGeneration() : 0;
    tabs->reload();
    bool const reloaded = Harness::pumpUntil([&] { return active()->navigationGeneration() > generation && showsPage(active(), good); }, kPromptMs);
    h.step(QStringLiteral("1.normal-pages-no-extra-lookups"),
        firstLoad && reloaded && server.lookups(good) == 1 && freshLookups() == 0,
        QStringLiteral("loaded=%1 reloaded=%2 lookups=%3 fresh=%4").arg(firstLoad).arg(reloaded).arg(server.lookups(good)).arg(freshLookups()));

    // ---- 2. The address turns up after "Can't reach": each way of trying again works at once ----
    // Runs `tryAgain` on a tab showing the error page for the case's host and expects the page in `view()`.
    auto recovers = [&](char const* name, std::function<void(QString const& host)> const& tryAgain, std::function<RavelWebViewItem*()> const& view, Answer before = Answer::Missing) {
        QString const site = host(name);
        server.setAnswer(site, before);
        tabs->createTab(server.url(site), true);
        bool const failed = Harness::pumpUntil([&] { return showsError(active(), site); }, 15000);
        int const lookupsBefore = server.lookups(site);
        quint64 const freshBefore = freshLookups();
        server.setAnswer(site, Answer::Right);
        Harness::pumpMs(100);
        QElapsedTimer took;
        took.start();
        tryAgain(site);
        bool const works = Harness::pumpUntil([&] { return showsPage(view(), site); }, kPromptMs);
        qint64 const ms = took.elapsed();
        int const asked = server.lookups(site) - lookupsBefore;
        h.step(QStringLiteral("2.%1").arg(QLatin1String(name)), failed && works && asked == 1 && freshLookups() - freshBefore == 1,
            QStringLiteral("failedFirst=%1 worksOnNextTry=%2 took=%3ms asked=%4 fresh=%5 title=%6")
                .arg(failed).arg(works).arg(ms).arg(asked).arg(freshLookups() - freshBefore).arg(view() ? view()->title() : QString()));
    };
    auto peekView = [&] { return peekWindow->property("activeWebView").value<RavelWebViewItem*>(); };
    auto open = [&](QString const& path) {
        tabs->createTab(server.url(good, path), true);
        bool const opened = Harness::pumpUntil([&] { return showsPage(active(), good); }, 15000);
        if (!opened)
            std::cerr << "ravel-shell: verify-address-retry didn't open " << path.toStdString() << ": "
                      << (active() ? active()->title() : QStringLiteral("no page")).toStdString() << "\n";
        Harness::pumpMs(200);
        return opened;
    };
    // The error page's own button.
    auto tryAgainButton = [&](RavelWebViewItem* view) {
        QString where;
        if (view)
            view->evaluateJavaScript(QStringLiteral("(()=>{const r=document.getElementById('try-again').getBoundingClientRect();return (r.x+r.width/2)+','+(r.y+r.height/2)})()"),
                [&where](QString const& result) { where = result; });
        Harness::pumpUntil([&] { return !where.isEmpty(); }, 3000);
        QStringList const xy = where.remove(QLatin1Char('"')).split(QLatin1Char(','));
        return xy.size() == 2 ? QPointF(xy[0].toDouble(), xy[1].toDouble()) : QPointF(-1, -1);
    };
    auto clickTryAgain = [&](RavelWebViewItem* view) {
        QPointF const at = tryAgainButton(view);
        if (view && at.x() >= 0)
            view->sendSyntheticClickForTesting(at.x(), at.y(), Qt::LeftButton, Qt::NoModifier);
    };
    auto clickMiddle = [&](RavelWebViewItem* view) {
        if (view)
            view->sendSyntheticClickForTesting(view->width() / 2, view->height() / 2, Qt::LeftButton, Qt::NoModifier);
    };

    recovers("address-bar", [&](QString const& site) { tabs->navigateActive(server.url(site)); }, active);
    recovers("reload", [&](QString const&) { tabs->reload(); }, active);
    recovers("new-tab-address", [&](QString const& site) { tabs->commitDraft(server.url(site)); }, active);
    recovers("try-again-button", [&](QString const&) { clickTryAgain(active()); }, active);
    recovers("mini-ravel-address", [&](QString const& site) {
        tabs->requestOpenInPeekForSpace(server.url(good), false, tabs->activeWorkspaceId(), false);
        Harness::pumpUntil([&] { return showsPage(peekView(), good); }, kPromptMs);
        QMetaObject::invokeMethod(peekWindow, "navigateTo", Q_ARG(QVariant, server.url(site)));
    }, peekView);
    recovers("wrong-address", [&](QString const& site) { tabs->navigateActive(server.url(site)); }, active, Answer::Refused);

    // Searches with the default engine: each one asks again. (Its real address is never contacted: the
    // lookup server first knows no such name, then names this PC, where nothing answers on its port.)
    {
        QString const site = QStringLiteral("duckduckgo.com");
        config->setSearchEngine(QStringLiteral("duckduckgo"));
        auto* palette = root->findChild<QObject*>(QStringLiteral("commandPalette"));
        auto fromPalette = [&](QString const& words, bool newTab) {
            if (!palette)
                return;
            QMetaObject::invokeMethod(palette, "openPalette");
            QMetaObject::invokeMethod(palette, "setQueryText", Q_ARG(QVariant, words));
            int row = -1;
            Harness::pumpUntil([&] {
                QVariant results = palette->property("results");
                if (results.canConvert<QJSValue>())
                    results = results.value<QJSValue>().toVariant();
                auto const list = results.toList();
                for (int i = 0; i < list.size() && row < 0; ++i) {
                    if (list[i].toMap().value(QStringLiteral("id")).toString() == QStringLiteral("search:web"))
                        row = i;
                }
                return row >= 0;
            }, 3000);
            QMetaObject::invokeMethod(palette, "executeIndexWithOptions", Q_ARG(QVariant, row), Q_ARG(QVariant, newTab));
        };
        // The address retry above still has its own window. A palette search opens beside it.
        auto searchWindow = [&]() -> QQuickWindow* {
            for (auto* w : root->findChildren<QQuickWindow*>(QStringLiteral("miniRavelWindow")))
                if (w->isVisible())
                    return w;
            return nullptr;
        };
        auto searchView = [&]() -> RavelWebViewItem* {
            auto* w = searchWindow();
            return w ? w->property("activeWebView").value<RavelWebViewItem*>() : nullptr;
        };
        struct Search {
            char const* from;
            std::function<void(QString const&)> run;
            std::function<RavelWebViewItem*()> view;
        };
        QStringList seen;
        bool allGood = true;
        for (auto const& search : std::initializer_list<Search> {
                 { "start page", [&](QString const& words) { tabs->commitDraft(words); }, active },
                 { "start page", [&](QString const& words) { tabs->commitDraft(words); }, active },
                 { "address bar", [&](QString const& words) { tabs->navigateActive(words); }, active },
                 { "palette, new tab", [&](QString const& words) { fromPalette(words, true); }, active },
                 { "palette, Mini Ravel", [&](QString const& words) { fromPalette(words, false); }, searchView },
             }) {
            QString const words = QStringLiteral("linux browser %1").arg(seen.size());
            int const before = server.lookups(site);
            search.run(words);
            bool const failed = Harness::pumpUntil([&] {
                return search.view() && search.view()->url().contains(QString::number(seen.size())) && showsError(search.view(), site);
            }, kPromptMs);
            Harness::pumpMs(100);
            int const asked = server.lookups(site) - before;
            allGood = allGood && failed && asked == 1;
            seen.append(QStringLiteral("%1: errorShown=%2 asked=%3").arg(QLatin1String(search.from)).arg(failed).arg(asked));
        }
        if (auto* w = searchWindow())
            QMetaObject::invokeMethod(w, "dismissPeek");
        QMetaObject::invokeMethod(peekWindow, "dismissPeek");
        Harness::pumpMs(300);
        h.step(QStringLiteral("2.search"), allGood, seen.join(QStringLiteral("; ")));
    }

    // ---- 2b. Links in pages and Back go ahead as they are, so a page can't tell; Try again then works ----
    auto remembersFailure = [&](QString const& site) {
        tabs->createTab(server.url(site), true);
        bool const failed = Harness::pumpUntil([&] { return showsError(active(), site); }, 15000);
        server.setAnswer(site, Answer::Right);
        return failed;
    };
    auto thenTryAgain = [&](char const* name, std::function<void(QString const& site)> const& go, std::function<RavelWebViewItem*()> const& view) {
        QString const site = host(name);
        bool const failed = remembersFailure(site);
        quint64 const freshBefore = freshLookups();
        go(site);
        bool const failedAgain = Harness::pumpUntil([&] { return showsError(view(), site); }, 9000);
        quint64 const byLink = freshLookups() - freshBefore;
        clickTryAgain(view());
        bool const works = Harness::pumpUntil([&] { return showsPage(view(), site); }, kPromptMs);
        h.step(QStringLiteral("2b.%1").arg(QLatin1String(name)), failed && failedAgain && byLink == 0 && works && freshLookups() - freshBefore == 1,
            QStringLiteral("failedFirst=%1 errorShownAgain=%2 freshByItself=%3 tryAgainWorks=%4 title=%5")
                .arg(failed).arg(failedAgain).arg(byLink).arg(works).arg(view() ? view()->title() : QString()));
    };
    auto followLink = [&](char const* kind) {
        return [&, kind](QString const& site) {
            open(QStringLiteral("/%1?%2").arg(QLatin1String(kind), server.url(site)));
            clickMiddle(active());
        };
    };
    thenTryAgain("link", followLink("link"), active);
    // Choose a normal tab explicitly. With new-tab links routed to Mini Ravel,
    // a failed navigation can occupy its window through the following case.
    bool const newTabInMini = config->peekNewTabLinks();
    config->setPeekNewTabLinks(false);
    thenTryAgain("link-new-tab", followLink("newtab"), active);
    config->setPeekNewTabLinks(newTabInMini);
    thenTryAgain("link-pop-up", followLink("popup"), active);
    config->setPeekTabLinks(QStringLiteral("peek"));
    thenTryAgain("link-mini-ravel", followLink("link"), peekView);
    config->setPeekTabLinks(QStringLiteral("normal"));
    QMetaObject::invokeMethod(peekWindow, "dismissPeek");
    Harness::pumpMs(300);
    thenTryAgain("back", [&](QString const&) {
        tabs->navigateActive(server.url(good));
        Harness::pumpUntil([&] { return showsPage(active(), good); }, kPromptMs);
        tabs->goBack();
    }, active);

    // ---- 2c. The page being left sees the same for a site that failed before as for any other ----
    {
        QStringList saw, questions;
        for (bool failedBefore : { false, true }) {
            QString const site = host(failedBefore ? "seen" : "unseen");
            if (failedBefore)
                remembersFailure(site);
            server.setAnswer(site, Answer::Right);
            open(QStringLiteral("/watch?") + server.url(site));
            server.takeLog();
            clickMiddle(active());
            Harness::pumpUntil([&] { return showsPage(active(), site) || showsError(active(), site); }, kPromptMs);
            Harness::pumpMs(500);
            auto log = server.takeLog();
            std::sort(log.begin(), log.end()); // numbered by the page; they may arrive in another order
            saw.append(QString::fromUtf8(log.join(' ')));

            // "Leave this page?" for a link, then for an address typed over the page.
            for (bool typed : { false, true }) {
                QString const next = host(failedBefore ? (typed ? "seen-typed" : "seen-link") : (typed ? "unseen-typed" : "unseen-link"));
                if (failedBefore)
                    remembersFailure(next);
                server.setAnswer(next, Answer::Right);
                open(QStringLiteral("/unsaved?") + server.url(next));
                auto* view = active();
                if (typed)
                    view->sendSyntheticClickForTesting(5, 5, Qt::LeftButton, Qt::NoModifier); // a page nobody touched doesn't ask
                Harness::pumpMs(200);
                int asked = 0;
                auto const connection = QObject::connect(view, &RavelWebViewItem::beforeUnloadRequested, view, [&] { ++asked; });
                if (typed)
                    tabs->navigateActive(server.url(next));
                else
                    clickMiddle(view);
                Harness::pumpUntil([&] {
                    if (view->beforeUnloadPending())
                        view->answerBeforeUnload(true);
                    return showsPage(view, next) || showsError(view, next);
                }, kPromptMs);
                Harness::pumpMs(300);
                QObject::disconnect(connection);
                questions.append(QString::number(asked));
            }
        }
        h.step(QStringLiteral("2c.page-sees-no-difference"), saw[0] == saw[1] && saw[0].contains(QStringLiteral("beforeunload")),
            QStringLiteral("otherSite=[%1] failedBefore=[%2]").arg(saw[0], saw[1]));
        h.step(QStringLiteral("2c.leave-this-page-asked-once"), questions[0] == QStringLiteral("1") && questions[2] == QStringLiteral("1") && questions[1] == questions[3],
            QStringLiteral("link=%1 typed=%2; failed before: link=%3 typed=%4").arg(questions[0], questions[1], questions[2], questions[3]));
    }

    // ---- 2d. Agents never cause an extra lookup, not even right after the person's own click ----
    {
        QStringList saw;
        bool none = true;
        // `act` starts on the error page of its own site and returns the page it sent there.
        auto agent = [&](char const* what, std::function<RavelWebViewItem*(QString const& site)> const& act) {
            QString const site = host(what);
            bool const failed = remembersFailure(site);
            quint64 const before = freshLookups();
            quint64 const generation = active()->navigationGeneration();
            auto* const errorPage = active();
            auto* const view = act(site);
            bool const failedAgain = Harness::pumpUntil([&] {
                return view && (view != errorPage || view->navigationGeneration() != generation) && showsError(view, site);
            }, kPromptMs);
            quint64 const fresh = freshLookups() - before;
            none = none && failed && failedAgain && fresh == 0;
            saw.append(QStringLiteral("%1: errorShown=%2 fresh=%3").arg(QLatin1String(what)).arg(failedAgain).arg(fresh));
        };
        auto personClicks = [&] {
            active()->sendSyntheticClickForTesting(5, 5, Qt::LeftButton, Qt::NoModifier);
            Harness::pumpMs(100);
        };
        // Exercise an authorized HTTPS navigation. Otherwise policy rejects
        // this synthetic name before the engine reaches its cached DNS error.
        // Only the policy lookup is simulated, just as in VerifyAgentBridge.
        QString const agentSpace = tabs->createWorkspace(QStringLiteral("DNS fixture"));
        QString const agentHost = host("agent-tab");
        config->setSpaceAutomationTrust(agentSpace, QStringLiteral("read-only"));
        config->setSpaceAutomationAllowAuth(agentSpace, true);
        config->addSpaceAutomationDomain(agentSpace, agentHost);
        config->setAutomationEnabled(true);
        AuthReadPolicy::setHostResolverForTesting([agentHost](QString const& name) {
            std::vector<AuthReadPolicy::ResolvedAddress> addresses;
            if (name == agentHost) {
                AuthReadPolicy::ResolvedAddress address;
                address.v4 = 0x5db8d822u;
                addresses.push_back(address);
            }
            return addresses;
        });
        agent("agent-tab", [&](QString const& site) {
            int const tab = tabs->createAgentTab(agentSpace, server.url(site).replace(QStringLiteral("http://"), QStringLiteral("https://")));
            Harness::pumpUntil([&] { return tabs->webViewForTab(tab) != nullptr; }, 3000);
            return tabs->webViewForTab(tab);
        });
        config->setAutomationEnabled(false);
        AuthReadPolicy::setHostResolverForTesting({});
        agent("agent-address", [&](QString const& site) { active()->loadUrlFromAgent(server.url(site)); return active(); });
        agent("agent-address-in-persons-tab", [&](QString const& site) { active()->loadUrl(server.url(site)); return active(); });
        agent("agent-try-again", [&](QString const&) {
            QPointF const button = tryAgainButton(active());
            personClicks();
            active()->sendAgentPointerClickCss(button.x(), button.y());
            return active();
        });
        agent("agent-link", [&](QString const& site) {
            open(QStringLiteral("/link?") + server.url(site));
            personClicks();
            active()->sendAgentPointerClickCss(200, 200);
            return active();
        });
        h.step(QStringLiteral("2d.agents-ask-nothing"), none, saw.join(QStringLiteral("; ")));
    }

    // ---- 3. A wrong address that never answers: no error page yet, but the person tries again ----
    {
        QString const site = host("silent-address");
        server.setAnswer(site, Answer::Unanswered);
        tabs->createTab(server.url(site), true);
        // Ravel counts a site as silent once it has loaded for 5 s, and that starts with the load, not with
        // the tab: on a busy PC the two are far apart (RAV-241). So wait until the browser has reached the
        // silent address, then 5 s from there, or from a load start that is only reported after that.
        bool const contacted = Harness::pumpUntil([&] { return server.silentSiteContacted() && active() && active()->isLoading(); }, 30000);
        QElapsedTimer loading;
        loading.start();
        bool startedNow = false;
        QObject startGuard;
        if (active())
            QObject::connect(active(), &RavelWebViewItem::navigationStarted, &startGuard, [&] { startedNow = true; });
        Harness::pumpUntil([&] {
            if (std::exchange(startedNow, false))
                loading.start();
            return loading.elapsed() >= 5000;
        }, 30000);
        bool const stillLoading = contacted && active() && active()->isLoading();
        server.setAnswer(site, Answer::Right);
        tabs->navigateActive(server.url(site));
        bool const works = Harness::pumpUntil([&] { return showsPage(active(), site); }, kPromptMs);
        h.step(QStringLiteral("3.silent-address"), stillLoading && works && server.lookups(site) == 2,
            QStringLiteral("contacted=%1 stillLoading=%2 worksOnNextTry=%3 lookups=%4").arg(contacted).arg(stillLoading).arg(works).arg(server.lookups(site)));
    }

    // ---- 4. Only the host that failed was looked up again ----
    tabs->createTab(server.url(good), true);
    bool const goodAgain = Harness::pumpUntil([&] { return showsPage(active(), good); }, kPromptMs);
    h.step(QStringLiteral("4.other-sites-keep-their-address"), goodAgain && server.lookups(good) == 1,
        QStringLiteral("loaded=%1 lookups=%2").arg(goodAgain).arg(server.lookups(good)));

    // ---- 5. A site that doesn't exist: the error page comes promptly every time, one question per try ----
    {
        QString const site = host("missing");
        tabs->createTab(server.url(site), true);
        bool failed = Harness::pumpUntil([&] { return showsError(active(), site); }, 15000);
        qint64 slowest = 0;
        int const lookupsBefore = server.lookups(site);
        for (int i = 0; i < 3; ++i) {
            QElapsedTimer took;
            took.start();
            quint64 const before = active()->navigationGeneration();
            tabs->navigateActive(server.url(site, QStringLiteral("/page?%1").arg(i)));
            failed = failed && Harness::pumpUntil([&] { return active()->navigationGeneration() > before && showsError(active(), site); }, kPromptMs);
            slowest = std::max(slowest, took.elapsed());
        }
        int const asked = server.lookups(site) - lookupsBefore;
        h.step(QStringLiteral("5.missing-site-fails-promptly"), failed && asked == 3 && slowest < 2000,
            QStringLiteral("errorShown=%1 asked=%2 slowest=%3ms").arg(failed).arg(asked).arg(slowest));

        // ---- 6. A page going there by itself doesn't have it looked up again ----
        quint64 const freshBefore = freshLookups();
        for (int i = 0; i < 3; ++i) {
            tabs->navigateActive(server.url(good, QStringLiteral("/jump?") + server.url(site)));
            failed = Harness::pumpUntil([&] { return showsPage(active(), good); }, kPromptMs)
                && Harness::pumpUntil([&] { return showsError(active(), site); }, kPromptMs) && failed;
        }
        h.step(QStringLiteral("6.page-alone-asks-nothing"), failed && freshLookups() == freshBefore,
            QStringLiteral("errorShown=%1 fresh=%2").arg(failed).arg(freshLookups() - freshBefore));

        // ---- 7. A Sandboxed Space doesn't know what failed elsewhere ----
        QString const usualSpace = tabs->activeWorkspaceId();
        QString const sandboxed = tabs->createWorkspace(QStringLiteral("Address Retry Sandbox"));
        config->setSpaceLoginsMode(sandboxed, QStringLiteral("sandboxed"));
        Harness::pumpMs(100);
        int const tab = tabs->createTabInWorkspace(sandboxed, server.url(site), true);
        auto sandboxedView = [&] { return tabs->webViewForTab(tab); };
        bool const failedThere = Harness::pumpUntil([&] { return showsError(sandboxedView(), site); }, 15000);
        bool const isPrivate = sandboxedView() && sandboxedView()->privateSession();
        bool const knewNothing = freshLookups() == freshBefore;
        server.setAnswer(site, Answer::Right);
        if (sandboxedView())
            sandboxedView()->reload();
        bool const works = Harness::pumpUntil([&] { return showsPage(sandboxedView(), site); }, kPromptMs);
        h.step(QStringLiteral("7.sandboxed-space-separate"), failedThere && isPrivate && knewNothing && works && freshLookups() == freshBefore + 1,
            QStringLiteral("failedFirst=%1 sandboxed=%2 firstTryAskedNothingExtra=%3 worksOnNextTry=%4").arg(failedThere).arg(isPrivate).arg(knewNothing).arg(works));
        tabs->switchWorkspace(usualSpace); // nothing in a Sandboxed Space is saved in History
    }

    checkFailedVisitsChangeNothing(h, *tabs, server);

    h.step(QStringLiteral("8.no-qml-warnings"), qmlWarnings.isEmpty(), QStringLiteral("%1").arg(qmlWarnings.size()));
    std::cout << "ravel-shell: verify-address-retry " << (h.failures ? "FAILED" : "passed") << " (" << h.failures << " failures)\n" << std::flush;
    QCoreApplication::exit(h.failures ? 1 : 0);
}

}
