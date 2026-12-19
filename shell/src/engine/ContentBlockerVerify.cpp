#include "engine/ContentBlockerVerify.h"

#include "config/RavelConfig.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <LibWebView/Application.h>
#include <LibWebView/Settings.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMetaObject>
#include <QProcess>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThread>

#include <arpa/inet.h>
#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Ravel {

namespace {

QByteArray httpResponse(QByteArray const& contentType, QByteArray const& body)
{
    return QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: ") + contentType
        + QByteArrayLiteral("\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: ")
        + QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body;
}

struct VerifyHarness {
    int failures { 0 };

    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("ravel-shell: verify-content-blocker [%1] %2%3")
                                 .arg(name, ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"),
                                     detail.isEmpty() ? QString() : QStringLiteral(" — %1").arg(detail));
        if (ok) {
            std::cout << line.toStdString() << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << line.toStdString() << "\n" << std::flush;
        }
    }

    static bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < timeoutMs) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
            if (pred())
                return true;
            QThread::msleep(10);
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        return pred();
    }

    static void pumpMs(int ms)
    {
        pumpUntil([]() { return false; }, ms);
    }

    static QString evalJs(RavelWebViewItem* view, QString const& script, int timeoutMs = 3000)
    {
        if (!view)
            return {};
        auto done = std::make_shared<bool>(false);
        auto out = std::make_shared<QString>();
        view->evaluateJavaScript(script, [done, out](QString const& res) {
            *out = res;
            *done = true;
        });
        pumpUntil([done]() { return *done; }, timeoutMs);
        return *out;
    }
};

struct PageProbeState {
    bool valid { false };
    bool app { false };
    bool ad { false };
    bool tracker { false };
    bool cookieHidden { false };
};

PageProbeState parseProbeJson(QString const& raw)
{
    PageProbeState state;
    QJsonParseError err;
    QJsonDocument const doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return state;
    QJsonObject const obj = doc.object();
    if (!obj.contains(QStringLiteral("app")))
        return state;
    state.valid = true;
    state.app = obj.value(QStringLiteral("app")).toBool();
    state.ad = obj.value(QStringLiteral("ad")).toBool();
    state.tracker = obj.value(QStringLiteral("tracker")).toBool();
    state.cookieHidden = obj.value(QStringLiteral("cookieHidden")).toBool();
    return state;
}

QQuickItem* findVisibleItem(QQuickItem* root, QString const& objectName)
{
    if (!root || !root->isVisible())
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* hit = findVisibleItem(child, objectName))
            return hit;
    }
    return nullptr;
}

}

ContentBlockerFixtureServer::~ContentBlockerFixtureServer()
{
    stop();
}

bool ContentBlockerFixtureServer::start(uint32_t ipv4HostOrder)
{
    stop();
    int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(ipv4HostOrder);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(fd, 64) != 0) {
        ::close(fd);
        return false;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        return false;
    }
    m_listenFd = fd;
    m_port = ntohs(addr.sin_port);
    uint32_t const hostOrder = ntohl(addr.sin_addr.s_addr);
    m_baseUrl = QStringLiteral("http://%1.%2.%3.%4:%5")
                    .arg((hostOrder >> 24) & 0xff)
                    .arg((hostOrder >> 16) & 0xff)
                    .arg((hostOrder >> 8) & 0xff)
                    .arg(hostOrder & 0xff)
                    .arg(m_port);
    m_stop.store(false);
    m_thread = std::thread([this]() { acceptLoop(); });
    return true;
}

void ContentBlockerFixtureServer::stop()
{
    m_stop.store(true);
    if (m_listenFd >= 0) {
        ::shutdown(m_listenFd, SHUT_RDWR);
        ::close(m_listenFd);
        m_listenFd = -1;
    }
    if (m_thread.joinable())
        m_thread.join();
}

void ContentBlockerFixtureServer::resetCounters()
{
    m_appHits.store(0, std::memory_order_release);
    m_adHits.store(0, std::memory_order_release);
    m_trackerHits.store(0, std::memory_order_release);
}

void ContentBlockerFixtureServer::acceptLoop()
{
    while (!m_stop.load()) {
        pollfd pfd { m_listenFd, POLLIN, 0 };
        if (::poll(&pfd, 1, 100) <= 0)
            continue;
        int const clientFd = ::accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
        if (clientFd >= 0)
            serveClient(clientFd);
    }
}

void ContentBlockerFixtureServer::serveClient(int clientFd)
{
    QByteArray req;
    req.reserve(2048);
    QElapsedTimer deadline;
    deadline.start();
    while (!req.contains("\r\n\r\n") && !req.contains("\n\n") && deadline.elapsed() < 1500) {
        pollfd pfd { clientFd, POLLIN, 0 };
        if (::poll(&pfd, 1, 100) <= 0)
            break;
        char buf[2048];
        ssize_t const n = ::recv(clientFd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        req.append(buf, n);
    }
    QByteArray target = req.left(req.indexOf('\n')).trimmed().split(' ').value(1);
    if (qsizetype const q = target.indexOf('?'); q >= 0)
        target = target.left(q);

    QByteArray resp;
    if (target == "/") {
        QByteArray const body = QByteArrayLiteral(
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Content Blocker Probe</title>"
            "<style>"
            "body{margin:0;padding:32px;font:16px/1.5 sans-serif;background:#181a20;color:#e5e7eb}"
            "#onetrust-banner-sdk{width:280px;height:64px;margin-bottom:16px;padding:12px;border-radius:8px;background:#b91c1c;color:#fff}"
            "</style></head><body>"
            "<div id=\"onetrust-banner-sdk\">Cookie consent banner</div>"
            "<main id=\"article\"><h1>Clean Headline</h1><p>Readable page body text.</p></main>"
            "<link rel=\"stylesheet\" href=\"/adsmanager.css\">"
            "<script src=\"/app.js\"></script>"
            "<script src=\"/pagead/conversion.js\"></script>"
            "<script src=\"/analytics-tracking.js\"></script>"
            "<script>"
            "window.__cbState=function(){"
            "var b=document.getElementById('onetrust-banner-sdk');"
            "var s=b?getComputedStyle(b):null;"
            "var hidden=!b||s.display==='none'||s.visibility==='hidden'||b.offsetHeight===0;"
            "return JSON.stringify({"
            "app:Boolean(window.__appLoaded),"
            "ad:Boolean(window.__adLoaded),"
            "tracker:Boolean(window.__trackerLoaded),"
            "cookieHidden:hidden"
            "});};"
            "</script></body></html>");
        resp = httpResponse(QByteArrayLiteral("text/html; charset=utf-8"), body);
    } else if (target == "/app.js") {
        m_appHits.fetch_add(1, std::memory_order_acq_rel);
        resp = httpResponse(QByteArrayLiteral("application/javascript; charset=utf-8"),
            QByteArrayLiteral("window.__appLoaded = true;\n"));
    } else if (target == "/adsmanager.css") {
        m_adHits.fetch_add(1, std::memory_order_acq_rel);
        resp = httpResponse(QByteArrayLiteral("text/css; charset=utf-8"),
            QByteArrayLiteral("/* blocked ad stylesheet */\n"));
    } else if (target == "/pagead/conversion.js") {
        m_adHits.fetch_add(1, std::memory_order_acq_rel);
        resp = httpResponse(QByteArrayLiteral("application/javascript; charset=utf-8"),
            QByteArrayLiteral("window.__adLoaded = true;\n"));
    } else if (target == "/analytics-tracking.js") {
        m_trackerHits.fetch_add(1, std::memory_order_acq_rel);
        resp = httpResponse(QByteArrayLiteral("application/javascript; charset=utf-8"),
            QByteArrayLiteral("window.__trackerLoaded = true;\n"));
    } else {
        resp = QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }

    qsizetype sent = 0;
    while (sent < resp.size()) {
        ssize_t const n = ::send(clientFd, resp.constData() + sent, static_cast<size_t>(resp.size() - sent), MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += n;
    }
    ::close(clientFd);
}

void runContentBlockerVerify(
    QQmlApplicationEngine& engine,
    ContentBlockerFixtureServer& server,
    QList<QQmlError> const& qmlWarnings)
{
    VerifyHarness h;
    auto* root = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(root);
    auto* tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!window || !tabs || !config) {
        h.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("missing window, tabManager, or RavelConfig"));
        QCoreApplication::exit(1);
        return;
    }

    QString const shotDir = qEnvironmentVariable("RAVEL_CONTENT_BLOCKER_SHOT_DIR").trimmed();
    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
        window->resize(1280, 820);
        config->setThemeMode(QStringLiteral("dark"));
        VerifyHarness::pumpMs(120);
    }

    QString const baseUrl = server.baseUrl();
    int const mainTab = tabs->activeTabId();

    auto waitReadyProbe = [&](RavelWebViewItem* view, quint64 minNavGen = 0, int timeoutMs = 15000) -> PageProbeState {
        PageProbeState out;
        VerifyHarness::pumpUntil([&]() {
            if (!view || view->isLoading() || view->navigationGeneration() < minNavGen)
                return false;
            PageProbeState const parsed = parseProbeJson(
                VerifyHarness::evalJs(view, QStringLiteral("window.__cbState ? window.__cbState() : ''"), 800));
            if (parsed.valid && parsed.app) {
                out = parsed;
                return true;
            }
            return false;
        }, timeoutMs);
        return out;
    };

    auto reloadAndProbe = [&](RavelWebViewItem* view) -> PageProbeState {
        if (!view)
            return {};
        quint64 const genBefore = view->navigationGeneration();
        tabs->reload();
        return waitReadyProbe(view, genBefore + 1);
    };

    auto shoot = [&](QString const& baseName) {
        if (shotDir.isEmpty())
            return;
        for (QString const& mode : { QStringLiteral("dark"), QStringLiteral("light") }) {
            config->setThemeMode(mode);
            VerifyHarness::pumpMs(450);
            window->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("%1-%2.png").arg(baseName, mode)));
        }
        config->setThemeMode(QStringLiteral("dark"));
        VerifyHarness::pumpMs(150);
    };

    // ---- 1. Default ON: EasyList + EasyPrivacy + EasyList Cookie active ----
    RavelWebViewItem* mainView = tabs->webViewForTab(mainTab);
    PageProbeState const defState = waitReadyProbe(mainView);
    VerifyHarness::pumpMs(150);
    int const initialBlockedCount = mainView ? mainView->blockedResourceCount() : 0;
    int const initialBlockedSites = mainView ? mainView->blockedSiteCount() : 0;
    bool const initialSitesCapped = mainView && mainView->blockedSitesCapped();
    bool const step1Ok = defState.valid && defState.app && !defState.ad && !defState.tracker
        && defState.cookieHidden
        && server.appHits() >= 1 && server.adHits() == 0 && server.trackerHits() == 0
        && initialBlockedCount >= 2 && initialBlockedSites == 1 && !initialSitesCapped;
    h.step(QStringLiteral("1.default-blocked"), step1Ok,
        QStringLiteral("app=%1 ad=%2 tracker=%3 cookieHidden=%4 hits=(%5,%6,%7) blockedSites=%8 pairs=%9 capped=%10")
            .arg(defState.app).arg(defState.ad).arg(defState.tracker).arg(defState.cookieHidden)
            .arg(server.appHits()).arg(server.adHits()).arg(server.trackerHits())
            .arg(initialBlockedSites).arg(initialBlockedCount).arg(initialSitesCapped));

    // ---- 1b. RAV-103: Startup blocker compiled after first frame, yet first page load is filtered ----
    bool const deferredAfterFirstFrame = ContentBlockerBridge::startupPolicyAppliedAfterFirstFrame();
    bool const startupGateCleared = !ContentBlockerBridge::isStartupPolicyPending();
    bool const firstLoadOnlyFiltered = server.appHits() == 1 && server.adHits() == 0 && server.trackerHits() == 0
        && defState.valid && defState.app && !defState.ad && !defState.tracker && defState.cookieHidden;
    h.step(QStringLiteral("1b.first-page-filtered-after-deferred-startup"),
        deferredAfterFirstFrame && startupGateCleared && firstLoadOnlyFiltered,
        QStringLiteral("afterFirstFrame=%1 gateCleared=%2 firstLoadHits=(%3,%4,%5) cookieHidden=%6")
            .arg(deferredAfterFirstFrame).arg(startupGateCleared)
            .arg(server.appHits()).arg(server.adHits()).arg(server.trackerHits())
            .arg(defState.cookieHidden));

    // ---- 2. Zero network updates by default; daily switch is opt-in and never enables engine update checks ----
    auto& engineSettings = WebView::Application::settings();
    bool const autoUpdatesOffByDefault = !config->privacyUpdateListsDaily()
        && !engineSettings.automatic_filter_list_updates_allowed()
        && !engineSettings.automatic_update_checks_allowed();
    config->setPrivacyUpdateListsDaily(true);
    VerifyHarness::pumpMs(40);
    bool const optInDailyAllowed = engineSettings.automatic_filter_list_updates_allowed()
        && !engineSettings.automatic_update_checks_allowed();
    config->setPrivacyUpdateListsDaily(false);
    VerifyHarness::pumpMs(40);
    bool const optInRestoredOff = !engineSettings.automatic_filter_list_updates_allowed()
        && !engineSettings.automatic_update_checks_allowed();
    h.step(QStringLiteral("2.zero-network-defaults"),
        autoUpdatesOffByDefault && optInDailyAllowed && optInRestoredOff,
        QStringLiteral("defaultOff=%1 optIn=%2 restoredOff=%3")
            .arg(autoUpdatesOffByDefault).arg(optInDailyAllowed).arg(optInRestoredOff));

    // ---- 3. Hide cookie pop-ups toggle works independently ----
    config->setPrivacyHideCookiePopups(false);
    VerifyHarness::pumpMs(40);
    PageProbeState const noCookieState = reloadAndProbe(mainView);
    config->setPrivacyHideCookiePopups(true);
    VerifyHarness::pumpMs(40);
    PageProbeState const cookieBackState = reloadAndProbe(mainView);
    h.step(QStringLiteral("3.cookie-popups-independent"),
        noCookieState.valid && noCookieState.app && !noCookieState.ad && !noCookieState.tracker && !noCookieState.cookieHidden
            && cookieBackState.valid && cookieBackState.cookieHidden,
        QStringLiteral("offCookieHidden=%1 restoredCookieHidden=%2")
            .arg(noCookieState.cookieHidden).arg(cookieBackState.cookieHidden));

    // ---- 4. Global blocker OFF loads ads/trackers and reveals cookie banner; ON blocks again ----
    server.resetCounters();
    config->setPrivacyBlockAdsAndTrackers(false);
    config->setPrivacyHideCookiePopups(false);
    VerifyHarness::pumpMs(40);
    PageProbeState const offState = reloadAndProbe(mainView);
    int const offAdHits = server.adHits();
    int const offTrackerHits = server.trackerHits();
    config->setPrivacyBlockAdsAndTrackers(true);
    config->setPrivacyHideCookiePopups(true);
    VerifyHarness::pumpMs(40);
    server.resetCounters();
    PageProbeState const restoredState = reloadAndProbe(mainView);
    h.step(QStringLiteral("4.global-blocker-off-and-on"),
        offState.valid && offState.app && offState.ad && offState.tracker && !offState.cookieHidden
            && offAdHits >= 1 && offTrackerHits >= 1
            && restoredState.valid && !restoredState.ad && !restoredState.tracker && restoredState.cookieHidden
            && server.adHits() == 0 && server.trackerHits() == 0,
        QStringLiteral("off=(ad=%1,trk=%2,cookieH=%3,hits=%4/%5) on=(ad=%6,trk=%7,cookieH=%8)")
            .arg(offState.ad).arg(offState.tracker).arg(offState.cookieHidden)
            .arg(offAdHits).arg(offTrackerHits)
            .arg(restoredState.ad).arg(restoredState.tracker).arg(restoredState.cookieHidden));

    // ---- 5. Site Controls per-site switch toggles blocking, adds/removes site, and reloads ----
    QObject* siteControls = root->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
    QObject* downloadsFlyout = siteControls
        ? siteControls->findChild<QObject*>(QStringLiteral("siteControlsDownloadsFlyout"))
        : root->findChild<QObject*>(QStringLiteral("siteControlsDownloadsFlyout"));
    auto inSiteControls = [&](QString const& js) -> QVariant {
        QQmlContext* context = downloadsFlyout ? qmlContext(downloadsFlyout) : nullptr;
        if (!context)
            return {};
        QQmlExpression expr(context, siteControls, js);
        QVariant const value = expr.evaluate();
        if (expr.hasError())
            std::cerr << "  site controls expr error: " << expr.error().toString().toStdString() << "\n";
        return value;
    };

    inSiteControls(QStringLiteral("siteControls.openNear(null, false)"));
    bool const scOpen = siteControls && VerifyHarness::pumpUntil([&]() {
        return siteControls->property("opened").toBool();
    }, 3000);
    bool const scRowVisible = inSiteControls(QStringLiteral("contentBlockerRow.visible")).toBool();
    QString const scOnSub = inSiteControls(QStringLiteral("contentBlockerRow.subtitle")).toString();
    bool const scOnChecked = inSiteControls(QStringLiteral("contentBlockerToggle.currentValue")).toBool();
    QQuickItem* scInfoBtn = findVisibleItem(window->contentItem(), QStringLiteral("siteControlsContentBlockerInfoButton"));
    bool const scInfoBtnOk = scInfoBtn && scInfoBtn->activeFocusOnTab();
    if (scOpen)
        shoot(QStringLiteral("site-controls"));

    quint64 const genBeforeAllow = mainView ? mainView->navigationGeneration() : 0;
    server.resetCounters();
    inSiteControls(QStringLiteral("contentBlockerToggle.flip()"));
    PageProbeState const siteAllowedState = waitReadyProbe(mainView, genBeforeAllow + 1);
    QString const scOffSub = inSiteControls(QStringLiteral("contentBlockerRow.subtitle")).toString();
    bool const siteAddedToConfig = config->privacyAllowedSites().contains(QStringLiteral("127.0.0.2"));

    quint64 const genBeforeReblock = mainView ? mainView->navigationGeneration() : 0;
    server.resetCounters();
    inSiteControls(QStringLiteral("contentBlockerToggle.flip()"));
    PageProbeState const siteReblockedState = waitReadyProbe(mainView, genBeforeReblock + 1);
    bool const siteRemovedFromConfig = !config->privacyAllowedSites().contains(QStringLiteral("127.0.0.2"));
    inSiteControls(QStringLiteral("siteControls.close()"));
    VerifyHarness::pumpMs(200);

    h.step(QStringLiteral("5.site-controls-allow-and-reload"),
        scOpen && scRowVisible && scOnChecked && scOnSub == QStringLiteral("Blocked from 1 site")
            && scInfoBtnOk
            && siteAddedToConfig
            && siteAllowedState.valid && siteAllowedState.ad && siteAllowedState.tracker && !siteAllowedState.cookieHidden
            && scOffSub == QStringLiteral("Off for 127.0.0.2")
            && siteRemovedFromConfig
            && siteReblockedState.valid && !siteReblockedState.ad && !siteReblockedState.tracker && siteReblockedState.cookieHidden,
        QStringLiteral("open=%1 vis=%2 onSub='%3' infoBtn=%4 added=%5 allowed=(%6,%7) offSub='%8' removed=%9 reblocked=(%10,%11)")
            .arg(scOpen).arg(scRowVisible).arg(scOnSub).arg(scInfoBtnOk).arg(siteAddedToConfig)
            .arg(siteAllowedState.ad).arg(siteAllowedState.tracker)
            .arg(scOffSub).arg(siteRemovedFromConfig)
            .arg(siteReblockedState.ad).arg(siteReblockedState.tracker));

    // ---- 6. Settings Privacy UI rows, (i) tooltip buttons, and allowed-sites chips ----
    int const settingsTab = tabs->createTab(QStringLiteral("ravel://settings/privacy"), true);
    QQuickItem* adsRow = nullptr;
    QQuickItem* cookieRow = nullptr;
    QQuickItem* dailyRow = nullptr;
    QQuickItem* sitesRow = nullptr;
    QQuickItem* infoBtn = nullptr;
    bool const privacyUiLoaded = VerifyHarness::pumpUntil([&]() {
        auto* ci = window->contentItem();
        adsRow = findVisibleItem(ci, QStringLiteral("settingsRow_privacy_block_ads_and_trackers"));
        cookieRow = findVisibleItem(ci, QStringLiteral("settingsRow_privacy_hide_cookie_popups"));
        dailyRow = findVisibleItem(ci, QStringLiteral("settingsRow_privacy_update_lists_daily"));
        sitesRow = findVisibleItem(ci, QStringLiteral("settingsRow_privacy_allowed_sites"));
        infoBtn = findVisibleItem(ci, QStringLiteral("settingsInfoButton_privacy_block_ads_and_trackers"));
        return adsRow && cookieRow && dailyRow && sitesRow && infoBtn;
    }, 3000);
    bool infoBtnKbdOk = false;
    QString kbdDiag;
    if (privacyUiLoaded && infoBtn) {
        auto sendWinKey = [&](Qt::Key key) {
            QKeyEvent kp(QEvent::KeyPress, key, Qt::NoModifier);
            QKeyEvent kr(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &kp);
            QCoreApplication::sendEvent(window, &kr);
            VerifyHarness::pumpMs(40);
        };
        window->requestActivate();
        VerifyHarness::pumpMs(60);
        infoBtn->forceActiveFocus(Qt::TabFocusReason);
        VerifyHarness::pumpMs(40);
        bool const openFocus = infoBtn->activeFocusOnTab() && infoBtn->hasActiveFocus() && infoBtn->property("tipOpen").toBool();
        sendWinKey(Qt::Key_Escape);
        bool const escClosed = !infoBtn->property("tipOpen").toBool();
        sendWinKey(Qt::Key_Space);
        bool const spaceOpened = infoBtn->property("tipOpen").toBool();
        sendWinKey(Qt::Key_Escape);
        bool const escClosedAgain = !infoBtn->property("tipOpen").toBool();
        infoBtn->setFocus(false);
        VerifyHarness::pumpMs(40);
        infoBtnKbdOk = openFocus && escClosed && spaceOpened && escClosedAgain;
        kbdDiag = QStringLiteral("act=%1/%2 openF=%3 esc1=%4 spc=%5 esc2=%6")
                      .arg(window->isActive()).arg(infoBtn->hasActiveFocus())
                      .arg(openFocus).arg(escClosed).arg(spaceOpened).arg(escClosedAgain);
    }
    bool const chipAdded = config->setPrivacySiteAllowed(QStringLiteral("news.example.com"), true);
    VerifyHarness::pumpMs(150);
    if (privacyUiLoaded)
        shoot(QStringLiteral("settings-privacy"));
    bool const chipRemoved = config->setPrivacySiteAllowed(QStringLiteral("news.example.com"), false);
    tabs->closeTab(settingsTab);
    tabs->activateTab(mainTab);
    VerifyHarness::pumpMs(100);
    h.step(QStringLiteral("6.settings-privacy-ui"), privacyUiLoaded && infoBtnKbdOk && chipAdded && chipRemoved,
        QStringLiteral("loaded=%1 kbdTip=%2 (%3) chipAdd=%4 chipRemove=%5")
            .arg(privacyUiLoaded).arg(infoBtnKbdOk).arg(kbdDiag).arg(chipAdded).arg(chipRemoved));

    // ---- 7. Private window / Sandboxed Space enforces the same blocking ----
    QString const origSpaceId = tabs->activeWorkspaceId();
    QString const sbSpaceId = tabs->createWorkspace(QStringLiteral("Private Blocker"));
    config->setSpaceLoginsMode(sbSpaceId, QStringLiteral("sandboxed"));
    config->flushPendingWrites();
    VerifyHarness::pumpMs(50);
    tabs->switchWorkspace(sbSpaceId);
    server.resetCounters();
    int const sbTab = tabs->createTabInWorkspace(sbSpaceId, baseUrl + QStringLiteral("/"), true);
    RavelWebViewItem* sbView = tabs->webViewForTab(sbTab);
    PageProbeState const sbState = waitReadyProbe(sbView);
    bool const sbIsPrivate = sbView && sbView->privateSession();
    tabs->closeTab(sbTab);
    tabs->switchWorkspace(origSpaceId);
    tabs->deleteWorkspace(sbSpaceId);
    VerifyHarness::pumpMs(80);
    h.step(QStringLiteral("7.private-window-blocking"),
        sbIsPrivate && sbState.valid && sbState.app && !sbState.ad && !sbState.tracker && sbState.cookieHidden
            && server.adHits() == 0 && server.trackerHits() == 0,
        QStringLiteral("private=%1 app=%2 ad=%3 tracker=%4 cookieHidden=%5 hits=%6/%7")
            .arg(sbIsPrivate).arg(sbState.app).arg(sbState.ad).arg(sbState.tracker)
            .arg(sbState.cookieHidden).arg(server.adHits()).arg(server.trackerHits()));

    // ---- 8. Config persistence across restart + headless `ravel read` enforcement ----
    auto runHeadlessChild = [&](QString const& targetUrl) -> bool {
        QProcess child;
        child.setProgram(QCoreApplication::applicationFilePath());
        child.setArguments({ QStringLiteral("--headless-read=") + targetUrl });
        child.start();
        if (!child.waitForFinished(25000)) {
            child.kill();
            child.waitForFinished(2000);
            return false;
        }
        if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0)
            return false;
        QByteArray const out = child.readAllStandardOutput().trimmed();
        QJsonParseError perr;
        QJsonDocument const jdoc = QJsonDocument::fromJson(out, &perr);
        return perr.error == QJsonParseError::NoError && jdoc.isObject()
            && jdoc.object().value(QStringLiteral("ok")).toBool();
    };

    config->setPrivacyBlockAdsAndTrackers(true);
    config->setPrivacyHideCookiePopups(true);
    config->flushPendingWrites();
    server.resetCounters();
    bool const childOnOk = runHeadlessChild(baseUrl + QStringLiteral("/"));
    int const childOnApp = server.appHits();
    int const childOnAd = server.adHits();
    int const childOnTracker = server.trackerHits();

    config->setPrivacyBlockAdsAndTrackers(false);
    config->setPrivacyHideCookiePopups(false);
    config->flushPendingWrites();
    server.resetCounters();
    bool const childOffOk = runHeadlessChild(baseUrl + QStringLiteral("/"));
    int const childOffApp = server.appHits();
    int const childOffAd = server.adHits();
    int const childOffTracker = server.trackerHits();

    config->resetCategory(QStringLiteral("page:privacy"));
    config->flushPendingWrites();

    h.step(QStringLiteral("8.persistence-and-headless-read"),
        childOnOk && childOnApp >= 1 && childOnAd == 0 && childOnTracker == 0
            && childOffOk && childOffApp >= 1 && childOffAd >= 1 && childOffTracker >= 1,
        QStringLiteral("on=(ok=%1,hits=%2/%3/%4) off=(ok=%5,hits=%6/%7/%8)")
            .arg(childOnOk).arg(childOnApp).arg(childOnAd).arg(childOnTracker)
            .arg(childOffOk).arg(childOffApp).arg(childOffAd).arg(childOffTracker));

    // ---- 9. Zero QML warnings ----
    h.step(QStringLiteral("9.no-qml-warnings"), qmlWarnings.isEmpty(),
        QStringLiteral("%1 warning(s)").arg(qmlWarnings.size()));
    for (auto const& w : qmlWarnings)
        std::cerr << "  QML warning: " << w.toString().toStdString() << "\n";

    if (h.failures > 0) {
        std::cerr << "ravel-shell: verify-content-blocker FAILED (" << h.failures << " check(s) failed)\n" << std::flush;
        QCoreApplication::exit(1);
        return;
    }
    std::cout << "ravel-shell: verify-content-blocker OK (10/10 checks passed)\n" << std::flush;
    QCoreApplication::exit(0);
}

}
