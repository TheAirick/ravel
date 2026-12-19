#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QWheelEvent>

#include <cmath>
#include <iostream>

namespace Ravel {

namespace {

bool waitUntil(auto&& pred, int timeoutMs)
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

void waitMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(8);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

QQuickItem* popupItem(QObject* popupObj)
{
    return popupObj ? popupObj->property("contentItem").value<QQuickItem*>() : nullptr;
}

QQuickItem* findVisual(QObject* root, QString const& name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name) {
        if (auto* qi = qobject_cast<QQuickItem*>(root))
            return qi;
    }
    if (auto* qi = qobject_cast<QQuickItem*>(root)) {
        for (QQuickItem* child : qi->childItems()) {
            if (auto* found = findVisual(child, name))
                return found;
        }
    }
    for (QObject* child : root->children()) {
        if (auto* found = findVisual(child, name))
            return found;
    }
    return nullptr;
}

QByteArray buildSampleHtml(QString const& title, QString const& accentHex)
{
    QString const html = QStringLiteral(
        "<!doctype html><html><head><meta charset='utf-8'><title>%1</title>"
        "<style>"
        "html,body{margin:0;padding:28px 36px;font-family:system-ui,-apple-system,sans-serif;"
        "background:linear-gradient(135deg,#f8fafc 0%,#e2e8f0 45%,%2 100%);color:#0f172a;min-height:100vh;}"
        ".hero{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:16px;margin-top:20px;}"
        ".card{background:rgba(255,255,255,0.78);border:1px solid rgba(15,23,42,0.12);border-radius:14px;padding:18px;}"
        "@media (prefers-color-scheme: dark){"
        "html,body{background:linear-gradient(135deg,#0f172a 0%,#1e293b 55%,#172554 100%);color:#e2e8f0;}"
        ".card{background:rgba(15,23,42,0.58);border-color:rgba(148,163,184,0.22);}}"
        "h1{margin:0 0 10px 0;font-size:28px;line-height:1.2;}"
        "p{margin:0 0 12px 0;font-size:15px;line-height:1.5;}"
        ".swatch{height:10px;border-radius:99px;background:%2;margin-bottom:12px;width:72px;}"
        "</style></head><body>"
        "<div class='swatch'></div>"
        "<h1>%1</h1>"
        "<p>Readable sample article page used to verify shared zoom levels, frosted glass blur, and tab previews.</p>"
        "<div class='hero'>"
        "<div class='card'><h3>Consistent zoom</h3><p>Ctrl+wheel, shortcuts, site controls, and tab previews always match.</p></div>"
        "<div class='card'><h3>Quick reset</h3><p>Press Ctrl+0 or click Reset on the indicator or hover pop-out.</p></div>"
        "<div class='card'><h3>Private tabs</h3><p>Changes in a private Space stay in memory until the session clears.</p></div>"
        "</div>"
        "<div style='height:900px;margin-top:28px;' class='card'><h3>Scroll spacer</h3><p>Extra content below the fold.</p></div>"
        "</body></html>")
        .arg(title, accentHex);
    return html.toUtf8();
}

void sendCtrlWheel(RavelWebViewItem* view, int angleDeltaY)
{
    if (!view)
        return;
    QPointF const localPt(std::max<qreal>(40.0, view->width() * 0.5), std::max<qreal>(40.0, view->height() * 0.4));
    QPointF const globalPt = view->mapToGlobal(localPt);
    QWheelEvent ev(
        localPt,
        globalPt,
        QPoint(0, 0),
        QPoint(0, angleDeltaY),
        Qt::NoButton,
        Qt::ControlModifier,
        Qt::NoScrollPhase,
        false,
        Qt::MouseEventNotSynthesized);
    QCoreApplication::sendEvent(view, &ev);
}

void sendWindowCtrlKey(QQuickWindow* win, Qt::Key key, QString const& text)
{
    if (!win)
        return;
    QKeyEvent press(QEvent::KeyPress, key, Qt::ControlModifier, text);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::ControlModifier, text);
    QCoreApplication::sendEvent(win, &press);
    QCoreApplication::sendEvent(win, &release);
}

bool waitForLoadedTab(TabManager* tabs, int tabId, QString const& expectedSubstr, int timeoutMs = 15000)
{
    return waitUntil([&]() {
        auto* view = tabs->webViewForTab(tabId);
        return view && view->hasLivePageView()
            && view->url().contains(expectedSubstr)
            && !view->isLoading();
    }, timeoutMs);
}

bool zoomNearly(double a, double b, double eps = 0.015)
{
    return std::abs(a - b) <= eps;
}

QProcessEnvironment buildZoomSandboxEnv(QString const& dir)
{
    QDir root(dir);
    for (QString const& sub : { QStringLiteral("home"), QStringLiteral("config/ravel"), QStringLiteral("state"),
             QStringLiteral("data"), QStringLiteral("cache"), QStringLiteral("run") }) {
        root.mkpath(sub);
    }
    QFile::setPermissions(root.filePath(QStringLiteral("run")),
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
    penv.remove(QStringLiteral("RAVEL_NO_SESSION"));
    penv.remove(QStringLiteral("RAVEL_TEST_SANDBOX"));
    penv.insert(QStringLiteral("RAVEL_VERIFY_ZOOM_SANDBOX"), dir);
    penv.insert(QStringLiteral("HOME"), root.filePath(QStringLiteral("home")));
    penv.insert(QStringLiteral("XDG_CONFIG_HOME"), root.filePath(QStringLiteral("config")));
    penv.insert(QStringLiteral("XDG_STATE_HOME"), root.filePath(QStringLiteral("state")));
    penv.insert(QStringLiteral("XDG_DATA_HOME"), root.filePath(QStringLiteral("data")));
    penv.insert(QStringLiteral("XDG_CACHE_HOME"), root.filePath(QStringLiteral("cache")));
    penv.insert(QStringLiteral("XDG_RUNTIME_DIR"), root.filePath(QStringLiteral("run")));
    penv.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    return penv;
}

} // namespace

bool zoomRestartSandboxOk(QString* why)
{
    QString const sandbox = qEnvironmentVariable("RAVEL_VERIFY_ZOOM_SANDBOX").trimmed();
    QFileInfo const info(sandbox);
    if (sandbox.isEmpty() || !info.isDir() || !info.isAbsolute()) {
        if (why)
            *why = QStringLiteral("RAVEL_VERIFY_ZOOM_SANDBOX is not a directory; this mode only runs as a child of --verify-zoom");
        return false;
    }
    QString const root = info.canonicalFilePath() + QLatin1Char('/');
    for (char const* var : { "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "HOME" }) {
        QString const value = QFileInfo(qEnvironmentVariable(var)).canonicalFilePath();
        if (value.isEmpty() || !(value + QLatin1Char('/')).startsWith(root)) {
            if (why)
                *why = QStringLiteral("%1 is not inside RAVEL_VERIFY_ZOOM_SANDBOX").arg(QString::fromLatin1(var));
            return false;
        }
    }
    return true;
}

void runVerifyZoomPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase)
{
    auto* rootObj = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* tabs = rootObj ? rootObj->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* sitePrefs = rootObj ? rootObj->findChild<SitePrefsStore*>(QStringLiteral("sitePrefsStore")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!tabs || !sitePrefs || !config) {
        std::cout << "zoom-phase-" << phase.toStdString() << ": DONE failures=1 (missing components)\n" << std::flush;
        QCoreApplication::exit(1);
        return;
    }

    QStringList const bases = fixtureBase.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    QString const siteA = bases.value(0);
    QString const siteB = bases.value(1);
    int failures = 0;
    auto check = [&](QString const& label, bool ok, QString const& detail = {}) {
        std::cout << "zoom-phase-" << phase.toStdString() << " [" << label.toStdString() << "] "
                  << (ok ? "PASS" : "FAIL")
                  << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << "\n"
                  << std::flush;
        if (!ok)
            ++failures;
    };

    if (siteA.isEmpty() || siteB.isEmpty()) {
        check(QStringLiteral("fixture-urls"), false, fixtureBase);
        std::cout << "zoom-phase-" << phase.toStdString() << ": DONE failures=" << failures << "\n" << std::flush;
        QCoreApplication::exit(1);
        return;
    }

    if (phase == QStringLiteral("save")) {
        QString const personalId = tabs->activeWorkspaceId();
        QString const sbId = tabs->createWorkspace(QStringLiteral("Private"));
        config->setSpaceLoginsMode(sbId, QStringLiteral("sandboxed"));
        config->flushPendingWrites();
        waitMs(80);

        tabs->switchWorkspace(personalId);
        int const normTab = tabs->createTabInWorkspace(personalId, siteA + QStringLiteral("/context-actions"), true);
        bool const normLoaded = waitForLoadedTab(tabs, normTab, QStringLiteral("/context-actions"));
        auto* normView = tabs->webViewForTab(normTab);
        waitMs(180);
        sendCtrlWheel(normView, 120);
        waitUntil([&]() { return normView && zoomNearly(normView->zoomLevel(), 1.10); }, 3000);
        sendCtrlWheel(normView, 120);
        bool const normZoomed = waitUntil([&]() { return normView && zoomNearly(normView->zoomLevel(), 1.20); }, 3000);
        double const storedA = sitePrefs->zoomForUrl(siteA);
        check(QStringLiteral("normal-zoom-120"),
            normLoaded && normZoomed && zoomNearly(storedA, 1.20),
            QStringLiteral("view=%1 stored=%2").arg(normView ? normView->zoomLevel() : 0.0).arg(storedA));

        tabs->switchWorkspace(sbId);
        int const privTab = tabs->createTabInWorkspace(sbId, siteB + QStringLiteral("/context-actions"), true);
        bool const privLoaded = waitForLoadedTab(tabs, privTab, QStringLiteral("/context-actions"));
        auto* privView = tabs->webViewForTab(privTab);
        waitMs(180);
        bool const isPriv = privView && privView->privateSession();
        sendCtrlWheel(privView, 120);
        waitUntil([&]() { return privView && zoomNearly(privView->zoomLevel(), 1.10); }, 3000);
        sendCtrlWheel(privView, 120);
        waitUntil([&]() { return privView && zoomNearly(privView->zoomLevel(), 1.20); }, 3000);
        sendCtrlWheel(privView, 120);
        bool const privZoomed = waitUntil([&]() { return privView && zoomNearly(privView->zoomLevel(), 1.30); }, 3000);
        double const storedBNormal = sitePrefs->zoomForUrl(siteB);
        double const storedBPriv = sitePrefs->zoomForUrlInSession(siteB, true);
        check(QStringLiteral("private-zoom-130-in-memory-only"),
            privLoaded && isPriv && privZoomed && zoomNearly(storedBNormal, 1.00) && zoomNearly(storedBPriv, 1.30),
            QStringLiteral("priv=%1 view=%2 normalStored=%3 privMem=%4")
                .arg(isPriv).arg(privView ? privView->zoomLevel() : 0.0).arg(storedBNormal).arg(storedBPriv));

        bool const savedPrefs = sitePrefs->saveNow();
        bool const savedSession = tabs->saveSessionNow();
        check(QStringLiteral("save-now"), savedPrefs && savedSession);

        std::cout << "zoom-phase-save: DONE failures=" << failures << "\n" << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
        return;
    }

    if (phase == QStringLiteral("load")) {
        QString const personalId = tabs->activeWorkspaceId();
        int const normTabA = tabs->createTabInWorkspace(personalId, siteA + QStringLiteral("/context-actions"), true);
        bool const loadedA = waitForLoadedTab(tabs, normTabA, QStringLiteral("/context-actions"));
        auto* viewA = tabs->webViewForTab(normTabA);
        bool const restoredA = waitUntil([&]() { return viewA && zoomNearly(viewA->zoomLevel(), 1.20); }, 4000);
        check(QStringLiteral("normal-restored-120"),
            loadedA && restoredA && zoomNearly(tabs->activeZoomLevel(), 1.20),
            QStringLiteral("view=%1 active=%2 stored=%3")
                .arg(viewA ? viewA->zoomLevel() : 0.0)
                .arg(tabs->activeZoomLevel())
                .arg(sitePrefs->zoomForUrl(siteA)));

        QString sbId;
        for (auto const& ws : tabs->workspaces()) {
            if (tabs->isWorkspaceSandboxed(ws.id)) {
                sbId = ws.id;
                break;
            }
        }
        if (sbId.isEmpty()) {
            sbId = tabs->createWorkspace(QStringLiteral("Private"));
            config->setSpaceLoginsMode(sbId, QStringLiteral("sandboxed"));
            config->flushPendingWrites();
            waitMs(80);
        }
        tabs->switchWorkspace(sbId);
        int const privTabB = tabs->createTabInWorkspace(sbId, siteB + QStringLiteral("/context-actions"), true);
        bool const loadedPrivB = waitForLoadedTab(tabs, privTabB, QStringLiteral("/context-actions"));
        auto* viewPrivB = tabs->webViewForTab(privTabB);
        waitMs(250);
        double const privBZoom = viewPrivB ? viewPrivB->zoomLevel() : 0.0;

        tabs->switchWorkspace(personalId);
        int const normTabB = tabs->createTabInWorkspace(personalId, siteB + QStringLiteral("/context-actions"), true);
        bool const loadedNormB = waitForLoadedTab(tabs, normTabB, QStringLiteral("/context-actions"));
        auto* viewNormB = tabs->webViewForTab(normTabB);
        waitMs(250);
        double const normBZoom = viewNormB ? viewNormB->zoomLevel() : 0.0;

        check(QStringLiteral("private-not-persisted"),
            loadedPrivB && loadedNormB && zoomNearly(privBZoom, 1.00) && zoomNearly(normBZoom, 1.00),
            QStringLiteral("privB=%1 normB=%2 storedB=%3")
                .arg(privBZoom).arg(normBZoom).arg(sitePrefs->zoomForUrl(siteB)));

        std::cout << "zoom-phase-load: DONE failures=" << failures << "\n" << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
        return;
    }

    std::cout << "zoom-phase-unknown: DONE failures=1\n" << std::flush;
    QCoreApplication::exit(2);
}

bool runVerifyZoom(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto* rootWindow = engine.rootObjects().first();

        int failures = 0;
        auto reportStep = [&](QString const& name, bool ok, QString const& detail = {}) {
            std::cout << "ravel-shell: verify-zoom [" << name.toStdString() << "] "
                      << (ok ? "PASS" : "FAIL")
                      << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                      << std::flush;
            if (!ok)
                ++failures;
        };

        auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
        auto* tabMgr = rootWindow->findChild<TabManager*>(QStringLiteral("tabManager"));
        auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
        auto* chromeHost = rootWindow->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
        auto* sidebar = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
        auto* sidebarList = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
        auto* urlPill = rootWindow->findChild<QQuickItem*>(QStringLiteral("urlPill"));
        auto* siteControls = rootWindow->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
        auto* tabHoverCard = rootWindow->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
        auto* zoomIndicator = rootWindow->findChild<QObject*>(QStringLiteral("zoomIndicator"));
        auto* theme = engine.singletonInstance<QObject*>("Ravel.Shell", "Theme");

        if (!quickWin || !tabMgr || !webCanvas || !chromeHost || !sidebar || !sidebarList || !urlPill
            || !siteControls || !tabHoverCard || !zoomIndicator || !theme) {
            reportStep(QStringLiteral("0.components"), false, QStringLiteral("missing core shell components"));
            QCoreApplication::exit(1);
            return;
        }

        LoopbackVerifyHttpServer serverA;
        LoopbackVerifyHttpServer serverB;
        serverA.setContextActionsHtml(buildSampleHtml(QStringLiteral("Site A · Zoom Check"), QStringLiteral("#3b82f6")));
        serverB.setContextActionsHtml(buildSampleHtml(QStringLiteral("Site B · Other Host"), QStringLiteral("#10b981")));
        if (!serverA.start(0x7f000001u) || !serverB.start(0x7f000002u)) {
            reportStep(QStringLiteral("0.servers"), false, QStringLiteral("failed to bind loopback servers"));
            QCoreApplication::exit(1);
            return;
        }

        QString const siteABase = QStringLiteral("http://127.0.0.1:%1").arg(serverA.port());
        QString const siteBBase = QStringLiteral("http://127.0.0.2:%1").arg(serverB.port());
        QString const urlA1 = siteABase + QStringLiteral("/context-actions?page=1");
        QString const urlA2 = siteABase + QStringLiteral("/context-actions?page=2");
        QString const urlB1 = siteBBase + QStringLiteral("/context-actions?page=1");

        chromeHost->setProperty("windowActiveOverride", true);
        quickWin->requestActivate();
        QCoreApplication::processEvents();

        auto getRowItem = [&](int tid) -> QQuickItem* {
            QVariant res;
            QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, res), Q_ARG(QVariant, tid));
            auto* item = qobject_cast<QQuickItem*>(res.value<QObject*>());
            if (!item && tid == tabMgr->activeTabId()) {
                QVariant activeRes;
                QMetaObject::invokeMethod(sidebarList, "activeRowItem", Q_RETURN_ARG(QVariant, activeRes));
                item = qobject_cast<QQuickItem*>(activeRes.value<QObject*>());
            }
            return item;
        };
        auto openSiteControls = [&]() -> bool {
            QMetaObject::invokeMethod(siteControls, "openNear",
                Q_ARG(QQuickItem*, urlPill),
                Q_ARG(bool, false));
            bool const shown = waitUntil([&]() {
                return siteControls->property("visible").toBool()
                    && siteControls->property("opacity").toDouble() > 0.9;
            }, 1500);
            waitMs(80);
            return shown;
        };
        auto closeSiteControls = [&]() {
            QMetaObject::invokeMethod(siteControls, "close");
            waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
            waitMs(80);
        };
        auto openHoverForTab = [&](int tid) -> bool {
            QQuickItem* row = getRowItem(tid);
            if (!row)
                return false;
            QMetaObject::invokeMethod(tabHoverCard, "openForRow", Q_ARG(QVariant, QVariant::fromValue(row)));
            bool const shown = waitUntil([&]() { return tabHoverCard->property("visible").toBool(); }, 1000);
            waitMs(80);
            return shown;
        };

        int const tab1 = tabMgr->createTab(urlA1, true);
        bool const tab1Ready = waitForLoadedTab(tabMgr, tab1, QStringLiteral("/context-actions?page=1"));
        auto* view1 = tabMgr->webViewForTab(tab1);
        waitMs(200);

        // ---- Step 1: Ctrl+wheel updates live zoom, SiteControlPopover, and TabHoverPopover ----
        {
            if (view1) {
                view1->forceActiveFocus();
                sendCtrlWheel(view1, 120);
                waitUntil([&]() { return zoomNearly(view1->zoomLevel(), 1.10); }, 3000);
                sendCtrlWheel(view1, 120);
                waitUntil([&]() { return zoomNearly(view1->zoomLevel(), 1.20); }, 3000);
            }
            double const vZoom = view1 ? view1->zoomLevel() : 0.0;
            double const aZoom = tabMgr->activeZoomLevel();

            bool const scOpened = openSiteControls();
            QQuickItem* scRoot = popupItem(siteControls);
            auto* zoomTile = findVisual(scRoot, QStringLiteral("siteControlsTile_zoom"));
            auto* zoomStepper = findVisual(scRoot, QStringLiteral("siteControlsZoomStepper"));
            auto* zoomResetLabelParent = findVisual(scRoot, QStringLiteral("siteControlsZoomReset"));
            if (zoomTile)
                QMetaObject::invokeMethod(zoomTile, "clicked");
            waitUntil([&]() { return zoomStepper && zoomStepper->height() > 20.0; }, 1000);
            QString const tileText = zoomTile ? zoomTile->property("valueText").toString() : QString();
            int const scPct = siteControls->property("zoomPercent").toInt();
            bool const stepperOpen = zoomStepper && zoomStepper->height() > 20.0 && zoomResetLabelParent != nullptr;
            closeSiteControls();

            bool const hoverShown = openHoverForTab(tab1);
            QQuickItem* hcRoot = popupItem(tabHoverCard);
            auto* hcZoomRow = findVisual(hcRoot, QStringLiteral("tabHoverZoomRow"));
            auto* hcZoomPct = findVisual(hcRoot, QStringLiteral("tabHoverZoomPercent"));
            auto* hcZoomReset = findVisual(hcRoot, QStringLiteral("tabHoverZoomReset"));
            bool const hoverZoomOk = hoverShown && hcZoomRow && hcZoomRow->isVisible()
                && hcZoomPct && hcZoomPct->property("text").toString() == QStringLiteral("120%")
                && hcZoomReset && hcZoomReset->isVisible();
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            waitMs(80);

            bool const ok = tab1Ready && scOpened && zoomNearly(vZoom, 1.20) && zoomNearly(aZoom, 1.20)
                && tileText == QStringLiteral("120%") && scPct == 120 && stepperOpen && hoverZoomOk;
            reportStep(QStringLiteral("1.ctrl-wheel-syncs-panel-and-hover"), ok,
                QStringLiteral("ready=%1 scOpen=%2 view=%3 active=%4 tile='%5' scPct=%6 stepper=%7 hover=%8")
                    .arg(tab1Ready).arg(scOpened).arg(vZoom).arg(aZoom).arg(tileText).arg(scPct).arg(stepperOpen).arg(hoverZoomOk));
        }

        // ---- Step 2: Site controls panel steps from real level and does not open ZoomIndicator ----
        {
            QMetaObject::invokeMethod(zoomIndicator, "dismissNow");
            waitMs(60);
            bool const scOpened = openSiteControls();
            QQuickItem* scRoot = popupItem(siteControls);
            auto* zoomTile = findVisual(scRoot, QStringLiteral("siteControlsTile_zoom"));
            auto* zoomStepper = findVisual(scRoot, QStringLiteral("siteControlsZoomStepper"));
            auto* zoomInBtn = findVisual(scRoot, QStringLiteral("siteControlsZoomIn"));
            auto* zoomOutBtn = findVisual(scRoot, QStringLiteral("siteControlsZoomOut"));
            if (zoomTile)
                QMetaObject::invokeMethod(zoomTile, "clicked");
            waitUntil([&]() { return zoomStepper && zoomStepper->height() > 20.0; }, 1000);
            if (zoomInBtn)
                QMetaObject::invokeMethod(zoomInBtn, "clicked");
            waitMs(80);
            double const afterPlus = view1 ? view1->zoomLevel() : 0.0;
            bool const indHiddenAfterPlus = !zoomIndicator->property("visible").toBool();
            if (zoomOutBtn)
                QMetaObject::invokeMethod(zoomOutBtn, "clicked");
            waitMs(80);
            double const afterMinus = view1 ? view1->zoomLevel() : 0.0;
            bool const indHiddenAfterMinus = !zoomIndicator->property("visible").toBool();
            closeSiteControls();

            bool const ok = scOpened && zoomNearly(afterPlus, 1.30) && zoomNearly(afterMinus, 1.20)
                && indHiddenAfterPlus && indHiddenAfterMinus;
            reportStep(QStringLiteral("2.panel-steps-from-real-level-no-indicator"), ok,
                QStringLiteral("scOpen=%1 plus=%2 minus=%3 indHidden=%4/%5")
                    .arg(scOpened).arg(afterPlus).arg(afterMinus).arg(indHiddenAfterPlus).arg(indHiddenAfterMinus));
        }

        // ---- Step 3: Ctrl+0 resets to 100%, catalog has Reset zoom, hover Reset works on inactive tab ----
        {
            if (view1)
                view1->forceActiveFocus();
            waitMs(40);
            sendWindowCtrlKey(quickWin, Qt::Key_0, QStringLiteral("0"));
            bool const resetOk = waitUntil([&]() { return view1 && zoomNearly(view1->zoomLevel(), 1.00); }, 2000);

            bool const scOpened = openSiteControls();
            QQuickItem* scRoot = popupItem(siteControls);
            auto* zoomTile = findVisual(scRoot, QStringLiteral("siteControlsTile_zoom"));
            QString const resetIcon = zoomTile ? zoomTile->property("iconName").toString() : QString();
            int const scPct = siteControls->property("zoomPercent").toInt();
            closeSiteControls();

            bool const hoverShown100 = openHoverForTab(tab1);
            QQuickItem* hcRoot = popupItem(tabHoverCard);
            auto* hcZoomRow = findVisual(hcRoot, QStringLiteral("tabHoverZoomRow"));
            bool const hiddenAt100 = hoverShown100 && hcZoomRow && !hcZoomRow->isVisible();
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            waitMs(80);

            // Check SettingsShortcutCatalog.js contains plain "Reset zoom" -> "Ctrl+0".
            QFile catFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/SettingsShortcutCatalog.js"));
            bool catalogOk = false;
            if (catFile.open(QIODevice::ReadOnly)) {
                QString const catText = QString::fromUtf8(catFile.readAll());
                catalogOk = catText.contains(QStringLiteral("label: \"Reset zoom\""))
                    && catText.contains(QStringLiteral("sequences: [\"Ctrl+0\"]"));
            }

            // Zoom an inactive tab on Site B via direct view zoom, then reset from TabHoverPopover.
            int const tabB = tabMgr->createTab(urlB1, true);
            bool const bReady = waitForLoadedTab(tabMgr, tabB, QStringLiteral("127.0.0.2"));
            auto* viewB = tabMgr->webViewForTab(tabB);
            if (viewB)
                viewB->setZoomLevel(1.20, QStringLiteral("shortcut"));
            tabMgr->activateTab(tab1);
            waitMs(80);
            bool const hoverBShown = openHoverForTab(tabB);
            QQuickItem* hcRootB = popupItem(tabHoverCard);
            auto* hcResetB = findVisual(hcRootB, QStringLiteral("tabHoverZoomReset"));
            auto* hcRowB = findVisual(hcRootB, QStringLiteral("tabHoverZoomRow"));
            if (hcResetB)
                QMetaObject::invokeMethod(hcResetB, "triggerReset");
            waitMs(100);
            bool const bResetOk = bReady && hoverBShown && viewB && zoomNearly(viewB->zoomLevel(), 1.00)
                && hcRowB && !hcRowB->isVisible();
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            tabMgr->closeTab(tabB);
            waitMs(60);

            bool const ok = scOpened && resetOk && scPct == 100 && resetIcon == QStringLiteral("zoom-in")
                && hiddenAt100 && catalogOk && bResetOk;
            reportStep(QStringLiteral("3.ctrl-zero-and-hover-reset"), ok,
                QStringLiteral("scOpen=%1 reset=%2 scPct=%3 icon='%4' hidden100=%5 catalog=%6 hoverReset=%7")
                    .arg(scOpened).arg(resetOk).arg(scPct).arg(resetIcon).arg(hiddenAt100).arg(catalogOk).arg(bResetOk));
        }

        // ---- Step 4: Two tabs of one site stay in sync; another site is unaffected ----
        {
            int const tab2 = tabMgr->createTab(urlA2, true);
            bool const t2Ready = waitForLoadedTab(tabMgr, tab2, QStringLiteral("/context-actions?page=2"));
            auto* view2 = tabMgr->webViewForTab(tab2);
            int const tab3 = tabMgr->createTab(urlB1, true);
            bool const t3Ready = waitForLoadedTab(tabMgr, tab3, QStringLiteral("127.0.0.2"));
            auto* view3 = tabMgr->webViewForTab(tab3);

            tabMgr->activateTab(tab1);
            waitMs(120);
            sendCtrlWheel(view1, 120);
            waitUntil([&]() { return view1 && zoomNearly(view1->zoomLevel(), 1.10); }, 3000);
            sendCtrlWheel(view1, 120);
            bool const stepA = waitUntil([&]() {
                return view1 && view2 && view3
                    && zoomNearly(view1->zoomLevel(), 1.20)
                    && zoomNearly(view2->zoomLevel(), 1.20)
                    && zoomNearly(view3->zoomLevel(), 1.00);
            }, 3000);

            tabMgr->activateTab(tab2);
            waitMs(100);
            if (view2)
                view2->zoomIn(QStringLiteral("shortcut"));
            bool const stepB = waitUntil([&]() {
                return view1 && view2 && view3
                    && zoomNearly(view1->zoomLevel(), 1.30)
                    && zoomNearly(view2->zoomLevel(), 1.30)
                    && zoomNearly(view3->zoomLevel(), 1.00);
            }, 2000);

            tabMgr->activateTab(tab1);
            waitMs(80);
            if (view1)
                view1->forceActiveFocus();
            sendWindowCtrlKey(quickWin, Qt::Key_0, QStringLiteral("0"));
            bool const stepC = waitUntil([&]() {
                return view1 && view2 && view3
                    && zoomNearly(view1->zoomLevel(), 1.00)
                    && zoomNearly(view2->zoomLevel(), 1.00)
                    && zoomNearly(view3->zoomLevel(), 1.00);
            }, 2000);

            tabMgr->closeTab(tab2);
            tabMgr->closeTab(tab3);
            tabMgr->activateTab(tab1);
            waitMs(80);

            bool const ok = t2Ready && t3Ready && stepA && stepB && stepC;
            reportStep(QStringLiteral("4.same-site-tabs-sync-other-site-isolated"), ok,
                QStringLiteral("t2=%1 t3=%2 stepA=%3 stepB=%4 stepC=%5")
                    .arg(t2Ready).arg(t3Ready).arg(stepA).arg(stepB).arg(stepC));
        }

        // ---- Optional screenshots at 125% (light & dark) captured before Step 5 reloads Sidebar via Zero-Chrome ----
        QString const shotDir = qEnvironmentVariable("RAVEL_ZOOM_SHOT_DIR").trimmed();
        if (!shotDir.isEmpty() && view1) {
            QDir().mkpath(shotDir);
            config->setChromeMode(QStringLiteral("sidebar"));
            config->setSidebarCollapsed(false);
            config->setSidebarSide(QStringLiteral("left"));
            view1->setZoomLevel(1.25, QStringLiteral("shortcut"));
            waitMs(350);
            QMetaObject::invokeMethod(zoomIndicator, "dismissNow");
            waitMs(120);

            bool allShotsVisible = true;
            auto shootPair = [&](QString const& stem, QObject* surface) {
                config->setThemeMode(QStringLiteral("dark"));
                config->flushPendingWrites();
                waitMs(350);
                bool const darkVis = surface && surface->property("visible").toBool();
                std::cout << "ravel-shell: verify-zoom shot " << stem.toStdString() << "-dark"
                          << " vis=" << darkVis
                          << " op=" << (surface ? surface->property("opacity").toDouble() : -1.0)
                          << " pos=(" << (surface ? surface->property("x").toDouble() : -1.0)
                          << "," << (surface ? surface->property("y").toDouble() : -1.0)
                          << ") sz=(" << (surface ? surface->property("width").toDouble() : -1.0)
                          << "," << (surface ? surface->property("height").toDouble() : -1.0)
                          << ")\n" << std::flush;
                if (!darkVis)
                    allShotsVisible = false;
                quickWin->grabWindow().save(QDir(shotDir).filePath(stem + QStringLiteral("-dark.png")));
                config->setThemeMode(QStringLiteral("light"));
                config->flushPendingWrites();
                waitMs(350);
                bool const lightVis = surface && surface->property("visible").toBool();
                std::cout << "ravel-shell: verify-zoom shot " << stem.toStdString() << "-light"
                          << " vis=" << lightVis
                          << " op=" << (surface ? surface->property("opacity").toDouble() : -1.0)
                          << " pos=(" << (surface ? surface->property("x").toDouble() : -1.0)
                          << "," << (surface ? surface->property("y").toDouble() : -1.0)
                          << ") sz=(" << (surface ? surface->property("width").toDouble() : -1.0)
                          << "," << (surface ? surface->property("height").toDouble() : -1.0)
                          << ")\n" << std::flush;
                if (!lightVis)
                    allShotsVisible = false;
                quickWin->grabWindow().save(QDir(shotDir).filePath(stem + QStringLiteral("-light.png")));
                config->setThemeMode(QStringLiteral("dark"));
                config->flushPendingWrites();
                waitMs(150);
            };

            // 1. Tab hover pop-out at 125% (captured first, matching VerifyGlass.cpp, before any themeMode toggles)
            bool const rowReady = waitUntil([&]() {
                return getRowItem(tab1) != nullptr && !tabHoverCard->property("suppressed").toBool();
            }, 2000);
            bool const hcOpened = rowReady && openHoverForTab(tab1);
            waitUntil([&]() {
                return tabHoverCard->property("visible").toBool()
                    && tabHoverCard->property("opacity").toDouble() > 0.9;
            }, 1500);
            std::cout << "ravel-shell: verify-zoom shot tab-hover-125 prep"
                      << " rowReady=" << rowReady
                      << " suppressed=" << tabHoverCard->property("suppressed").toBool()
                      << " hcOpened=" << hcOpened << "\n" << std::flush;
            waitMs(220);
            shootPair(QStringLiteral("tab-hover-125"), tabHoverCard);
            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
            waitMs(120);

            // 2. Zoom indicator at 125%
            QMetaObject::invokeMethod(zoomIndicator, "showForTab",
                Q_ARG(int, tab1), Q_ARG(double, 1.25));
            waitUntil([&]() {
                return zoomIndicator->property("visible").toBool()
                    && zoomIndicator->property("opacity").toDouble() > 0.9;
            }, 1500);
            // Park pointer strictly inside indicator corner padding (outside buttons) so timer holds without hover highlight.
            {
                QPointF const pt(
                    zoomIndicator->property("x").toDouble() + 3.0,
                    zoomIndicator->property("y").toDouble() + 3.0);
                QMouseEvent mv(QEvent::MouseMove, pt, pt, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(quickWin, &mv);
            }
            waitMs(120);
            shootPair(QStringLiteral("zoom-indicator-125"), zoomIndicator);
            {
                QMouseEvent mvAway(QEvent::MouseMove, QPointF(800, 600), QPointF(800, 600), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(quickWin, &mvAway);
            }
            QMetaObject::invokeMethod(zoomIndicator, "dismissNow");
            waitMs(120);

            // 3. Site controls panel at 125% (with stepper expanded)
            openSiteControls();
            QQuickItem* scRoot = popupItem(siteControls);
            auto* zoomTile = findVisual(scRoot, QStringLiteral("siteControlsTile_zoom"));
            auto* zoomStepper = findVisual(scRoot, QStringLiteral("siteControlsZoomStepper"));
            if (zoomTile)
                QMetaObject::invokeMethod(zoomTile, "clicked");
            waitUntil([&]() { return zoomStepper && zoomStepper->height() > 20.0; }, 1000);
            waitMs(220);
            shootPair(QStringLiteral("site-controls-125"), siteControls);
            closeSiteControls();

            reportStep(QStringLiteral("4b.screenshots-visible"), allShotsVisible);

            // Restore clean 100% zoom state before Step 5.
            view1->setZoomLevel(1.00, QStringLiteral("panel"));
            QMetaObject::invokeMethod(zoomIndicator, "dismissNow");
            waitMs(120);
        }

        // ---- Step 5: ZoomIndicator appear, no focus steal, placement (L/R/collapsed/Zero-Chrome), +/-/Reset, hover hold & auto-hide ----
        {
            double const gap = theme->property("popoutGap").toDouble();
            int const expectedRadius = theme->property("glassRadius").toInt();
            config->setSidebarSide(QStringLiteral("left"));
            config->setSidebarCollapsed(false);
            config->setChromeMode(QStringLiteral("sidebar"));
            waitMs(300);

            if (view1)
                view1->forceActiveFocus();
            waitMs(40);
            sendCtrlWheel(view1, 120);
            bool const appeared = waitUntil([&]() {
                return zoomIndicator->property("visible").toBool()
                    && zoomIndicator->property("zoomPercent").toInt() == 110;
            }, 3000);
            bool const focusKept = view1 && view1->hasActiveFocus();
            QQuickItem* indBody = popupItem(zoomIndicator);
            auto* indLevel = findVisual(indBody, QStringLiteral("zoomIndicatorLevel"));
            auto* indIn = findVisual(indBody, QStringLiteral("zoomIndicatorIn"));
            auto* indOut = findVisual(indBody, QStringLiteral("zoomIndicatorOut"));
            auto* indReset = findVisual(indBody, QStringLiteral("zoomIndicatorReset"));
            bool const partsOk = indLevel && indLevel->property("text").toString() == QStringLiteral("110%")
                && indIn && indIn->isVisible() && indOut && indOut->isVisible()
                && indReset && indReset->isVisible();
            int const indRadius = zoomIndicator->property("radius").toInt();

            // Left docked geometry
            QPointF const lCanvas = webCanvas->mapToScene(QPointF(0, 0));
            qreal const lSbRight = sidebar->mapToScene(QPointF(sidebar->width(), 0)).x();
            qreal const lX = zoomIndicator->property("x").toDouble();
            qreal const lY = zoomIndicator->property("y").toDouble();
            bool const leftGeoOk = std::abs(lX - (lCanvas.x() + gap)) <= 1.0
                && std::abs(lY - (lCanvas.y() + gap)) <= 1.0
                && lX >= (lSbRight + gap - 1.0)
                && indRadius == expectedRadius;

            // Refresh indicator dwell before layout checks so slow CPU scheduling never races 1500 ms auto-hide.
            QMetaObject::invokeMethod(zoomIndicator, "showForTab",
                Q_ARG(int, tab1), Q_ARG(double, 1.10));
            waitMs(60);

            // Right docked geometry
            config->setSidebarSide(QStringLiteral("right"));
            waitMs(400);
            QPointF const rCanvas = webCanvas->mapToScene(QPointF(0, 0));
            qreal const rSbLeft = sidebar->mapToScene(QPointF(0, 0)).x();
            qreal const rX = zoomIndicator->property("x").toDouble();
            qreal const rW = zoomIndicator->property("width").toDouble();
            bool const rightGeoOk = zoomIndicator->property("visible").toBool()
                && std::abs((rX + rW) - (rCanvas.x() + webCanvas->width() - gap)) <= 1.0
                && (rX + rW) <= (rSbLeft - gap + 1.0);

            // Collapsed sidebar -> top-left of content area
            QMetaObject::invokeMethod(zoomIndicator, "showForTab",
                Q_ARG(int, tab1), Q_ARG(double, 1.10));
            config->setSidebarSide(QStringLiteral("left"));
            config->setSidebarCollapsed(true);
            waitMs(400);
            QPointF const cCanvas = webCanvas->mapToScene(QPointF(0, 0));
            qreal const cX = zoomIndicator->property("x").toDouble();
            qreal const cY = zoomIndicator->property("y").toDouble();
            bool const collapsedGeoOk = zoomIndicator->property("visible").toBool()
                && std::abs(cX - (cCanvas.x() + gap)) <= 1.0
                && std::abs(cY - (cCanvas.y() + gap)) <= 1.0;

            // Zero-Chrome -> top-left of content area
            QMetaObject::invokeMethod(zoomIndicator, "showForTab",
                Q_ARG(int, tab1), Q_ARG(double, 1.10));
            config->setChromeMode(QStringLiteral("none"));
            waitMs(400);
            QPointF const zCanvas = webCanvas->mapToScene(QPointF(0, 0));
            qreal const zX = zoomIndicator->property("x").toDouble();
            qreal const zY = zoomIndicator->property("y").toDouble();
            bool const zeroGeoOk = zoomIndicator->property("visible").toBool()
                && std::abs(zX - (zCanvas.x() + gap)) <= 1.0
                && std::abs(zY - (zCanvas.y() + gap)) <= 1.0;

            // Restore normal sidebar chrome and re-resolve live sidebar-owned pointers (Loader recreated Sidebar).
            auto resolveLiveSidebarObjects = [&]() -> bool {
                QQuickItem* liveSb = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                if (!liveSb)
                    return false;
                QQuickItem* liveList = liveSb->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                QQuickItem* livePill = liveSb->findChild<QQuickItem*>(QStringLiteral("urlPill"));
                auto findLivePopup = [&](QString const& objName) -> QObject* {
                    auto const list = rootWindow->findChildren<QObject*>(objName);
                    for (QObject* obj : list) {
                        if (obj->property("tabManager").value<QObject*>() != nullptr
                            && obj->property("sidebarItem").value<QObject*>() == liveSb) {
                            return obj;
                        }
                    }
                    for (QObject* obj : list) {
                        if (obj->property("tabManager").value<QObject*>() != nullptr)
                            return obj;
                    }
                    return nullptr;
                };
                QObject* liveSc = findLivePopup(QStringLiteral("siteControlsPopover"));
                QObject* liveHc = findLivePopup(QStringLiteral("tabHoverPopover"));
                if (!liveList || !livePill || !liveSc || !liveHc)
                    return false;
                sidebar = liveSb;
                sidebarList = liveList;
                urlPill = livePill;
                siteControls = liveSc;
                tabHoverCard = liveHc;
                return true;
            };
            config->setChromeMode(QStringLiteral("sidebar"));
            config->setSidebarCollapsed(false);
            waitUntil(resolveLiveSidebarObjects, 3000);
            waitMs(300);

            // Click + and Reset inside indicator without stealing focus
            if (view1)
                view1->forceActiveFocus();
            QMetaObject::invokeMethod(zoomIndicator, "showForTab",
                Q_ARG(int, tab1), Q_ARG(double, 1.10));
            waitMs(60);
            if (indIn)
                QMetaObject::invokeMethod(indIn, "clicked");
            waitMs(80);
            bool const plusOk = view1 && zoomNearly(view1->zoomLevel(), 1.20) && view1->hasActiveFocus();
            if (indReset)
                QMetaObject::invokeMethod(indReset, "triggerReset");
            waitMs(80);
            bool const resetBtnOk = view1 && zoomNearly(view1->zoomLevel(), 1.00) && view1->hasActiveFocus();

            // Hover keeps open past 1500 ms; leaving auto-hides
            QMetaObject::invokeMethod(zoomIndicator, "showForTab",
                Q_ARG(int, tab1), Q_ARG(double, 1.10));
            waitUntil([&]() { return zoomIndicator->property("visible").toBool(); }, 1000);
            qreal const ix = zoomIndicator->property("x").toDouble();
            qreal const iy = zoomIndicator->property("y").toDouble();
            qreal const iw = zoomIndicator->property("width").toDouble();
            qreal const ih = zoomIndicator->property("height").toDouble();
            QPointF const overInd(ix + iw * 0.5, iy + ih * 0.5);
            QPointF const awayPt(ix + iw + 120.0, iy + ih + 120.0);
            {
                QMouseEvent mvIn(QEvent::MouseMove, overInd, overInd, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(quickWin, &mvIn);
            }
            waitMs(1750);
            bool const heldWhileHovered = zoomIndicator->property("visible").toBool()
                && zoomIndicator->property("hovered").toBool();
            {
                QMouseEvent mvOut(QEvent::MouseMove, awayPt, awayPt, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(quickWin, &mvOut);
            }
            bool const autoHidAfterLeave = waitUntil([&]() {
                return !zoomIndicator->property("visible").toBool();
            }, 2400);

            bool const ok = appeared && focusKept && partsOk && leftGeoOk && rightGeoOk
                && collapsedGeoOk && zeroGeoOk && plusOk && resetBtnOk
                && heldWhileHovered && autoHidAfterLeave;
            reportStep(QStringLiteral("5.indicator-appear-hover-autohide-placement-focus"), ok,
                QStringLiteral("app=%1 focus=%2 parts=%3 L=%4(%5,%6 c=%7 sb=%8) R=%9(%10+%11 c=%12 sb=%13) C=%14(%15,%16 c=%17) Z=%18(%19,%20 c=%21) +=%22 rst=%23 hold=%24 hide=%25")
                    .arg(appeared).arg(focusKept).arg(partsOk)
                    .arg(leftGeoOk).arg(lX).arg(lY).arg(lCanvas.x()).arg(lSbRight)
                    .arg(rightGeoOk).arg(rX).arg(rW).arg(rCanvas.x() + webCanvas->width()).arg(rSbLeft)
                    .arg(collapsedGeoOk).arg(cX).arg(cY).arg(cCanvas.x())
                    .arg(zeroGeoOk).arg(zX).arg(zY).arg(zCanvas.x())
                    .arg(plusOk).arg(resetBtnOk).arg(heldWhileHovered).arg(autoHidAfterLeave));
        }

        // ---- Step 6: Two-phase restart persistence (normal persists 1.20; Private does not persist 1.30) ----
        {
            QTemporaryDir sandboxDir(QDir::tempPath() + QStringLiteral("/rav-zoom-restart-XXXXXX"));
            bool step6Ok = false;
            QString detail;
            if (sandboxDir.isValid()) {
                QProcessEnvironment const penv = buildZoomSandboxEnv(sandboxDir.path());
                QString const fixtureArg = siteABase + QLatin1Char('|') + siteBBase;
                auto runChild = [&](QString const& phase) -> int {
                    QProcess child;
                    child.setProcessEnvironment(penv);
                    child.setProcessChannelMode(QProcess::MergedChannels);
                    child.start(QCoreApplication::applicationFilePath(), {
                        QStringLiteral("--verify-zoom-phase=%1").arg(phase),
                        QStringLiteral("--verify-zoom-fixture=%1").arg(fixtureArg),
                    });
                    if (!child.waitForStarted(10000))
                        return -2;
                    waitUntil([&]() { return child.state() == QProcess::NotRunning; }, 60000);
                    if (child.state() != QProcess::NotRunning) {
                        child.kill();
                        child.waitForFinished(5000);
                        return -3;
                    }
                    QByteArray const out = child.readAll();
                    QByteArray const marker = QByteArrayLiteral("zoom-phase-") + phase.toUtf8() + QByteArrayLiteral(": DONE failures=");
                    int rc = -1;
                    if (qsizetype const at = out.lastIndexOf(marker); at >= 0) {
                        bool okNum = false;
                        int const n = out.mid(at + marker.size()).split('\n').value(0).trimmed().toInt(&okNum);
                        if (okNum)
                            rc = n;
                    }
                    if (rc != 0)
                        std::cerr << "--- zoom-phase-" << phase.toStdString() << " output ---\n"
                                  << out.toStdString() << "---\n";
                    return rc;
                };
                int const saveRc = runChild(QStringLiteral("save"));
                int const loadRc = (saveRc == 0) ? runChild(QStringLiteral("load")) : -9;
                step6Ok = (saveRc == 0 && loadRc == 0);
                detail = QStringLiteral("saveFailures=%1 loadFailures=%2").arg(saveRc).arg(loadRc);
            } else {
                detail = QStringLiteral("failed to create temp dir");
            }
            reportStep(QStringLiteral("6.restart-persistence-and-private-non-persistence"), step6Ok, detail);
        }

        // ---- Step 7: Zero QML warnings ----
        reportStep(QStringLiteral("7.zero-qml-warnings"), qmlWarnings.isEmpty(),
            QStringLiteral("warnings=%1").arg(qmlWarnings.size()));

        serverA.stop();
        serverB.stop();
        if (failures > 0) {
            std::cerr << "ravel-shell: verify-zoom FAILED (" << failures << " step(s) failed)\n";
            QCoreApplication::exit(1);
        } else {
            std::cout << "ravel-shell: verify-zoom OK\n";
            QCoreApplication::exit(0);
        }
    });
    return true;
}

} // namespace Ravel
