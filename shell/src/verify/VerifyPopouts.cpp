#include "actions/ContextActionParser.h"
#include "actions/ContextActionsManager.h"
#include "boosts/BoostsManager.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadGuard.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIODevice>
#include <QImage>
#include <QKeyEvent>
#include <QList>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>

#include <algorithm>
#include <functional>
#include <iostream>
#include <unistd.h>

namespace Ravel {

// End-to-end RAV-40 offscreen pop-outs verification (`--verify-popouts`):
// 21-step gate covering URL pill hover reveal, Site Controls frosted card, concentric
// geometry & right-sidebar mirroring, real C++ API wiring, and TabHoverPopover dwell/glide/grace/bridge/tiles.
bool runVerifyPopouts(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto* rootWindow = engine.rootObjects().first();
                int popFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    reportVerifyStep("verify-popouts", name, ok, detail, popFailures);
                };
                auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
                    return verifyWaitUntil(pred, timeoutMs, 10, 15);
                };
                auto waitMs = [](int ms) { verifyWaitMs(ms, 8, 10); };

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* chromeHost = rootWindow->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
                auto* sidebar = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                auto* urlPill = rootWindow->findChild<QQuickItem*>(QStringLiteral("urlPill"));
                auto* siteControls = rootWindow->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
                auto* tabHoverCard = rootWindow->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                auto* clipboard = QGuiApplication::clipboard();
                auto* boostsMgr = Ravel::BoostsManager::instance();
                auto* actionsMgr = Ravel::ContextActionsManager::instance();
                if (!quickWin || !tabMgr || !webCanvas || !chromeHost || !sidebar || !urlPill
                    || !siteControls || !tabHoverCard || !clipboard || !boostsMgr || !actionsMgr
                    || !verifyConfigSandboxDir) {
                    std::cerr << "ravel-shell: verify-popouts FAILED: missing core shell components\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // Ensure windowActive=true under offscreen QPA so tab hover cards are not suppressed.
                chromeHost->setProperty("windowActiveOverride", true);
                quickWin->requestActivate();
                QCoreApplication::processEvents();

                // Configure sandboxed Boosts + Send-To Actions hooks (zero touches to live ~/.config/ravel).
                QString const sandboxRoot = verifyConfigSandboxDir->path();
                QString const boostsDir = sandboxRoot + QStringLiteral("/boosts");
                QString const actionsDir = sandboxRoot + QStringLiteral("/actions");
                QDir().mkpath(boostsDir);
                QDir().mkpath(actionsDir);
                QStringList openedBoostPaths;
                boostsMgr->setBoostsDirForTesting(boostsDir, /*watchDir=*/false);
                boostsMgr->setOpenFolderHookForTesting([&](QString const& path) {
                    openedBoostPaths.append(path);
                    return true;
                });
                {
                    QFile f(actionsDir + QStringLiteral("/copy-title.toml"));
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(
                            "id = \"copy-title\"\n"
                            "label = \"Copy Page Title\"\n"
                            "scopes = [\"page\"]\n"
                            "template = \"{title}\"\n"
                            "enabled = true\n");
                        f.close();
                    }
                }
                ContextActionParser::allowLoopbackForTesting = true; // Only this gate’s local page.
                actionsMgr->setActionsDirForTesting(actionsDir, /*watchDir=*/false);
                QString lastActionSucceededId;
                QString lastActionError;
                QObject actionGuard;
                QObject::connect(actionsMgr, &Ravel::ContextActionsManager::actionFailed, &actionGuard,
                    [&](QString const&, QString const&, QString const& message) { lastActionError = message; });
                QObject::connect(actionsMgr, &Ravel::ContextActionsManager::actionSucceeded, &actionGuard,
                    [&](QString const& actionId, QString const&, QString const&) {
                        lastActionSucceededId = actionId;
                    });
                actionsMgr->setClipboardHookForTesting([&](QString const&) { return true; });

                config->setSidebarSide(QStringLiteral("left"));
                config->setSidebarCollapsed(false);
                config->setMotionMode(QStringLiteral("full"));
                config->setAutomationEnabled(false);
                config->setActionsEnabled(true);
                config->setBoostsEnabled(true);
                config->setTabHoverCards(true);

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-popouts FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const pageUrl = baseUrl + QStringLiteral("/popouts-page");
                QString const otherUrl = baseUrl + QStringLiteral("/popouts-other");

                // Helper to find items inside Popup contentItem or window tree
                auto findVisual = [](QQuickItem* node, QString const& name) -> QQuickItem* {
                    return findVisualItem(node, name);
                };
                auto popupItem = [](QObject* popup) -> QQuickItem* {
                    return qobject_cast<QQuickItem*>(popup->property("contentItem").value<QObject*>());
                };

                // Step 1: Load /popouts-page -> verify two-tone URL pill at rest
                int const pageTabId = tabMgr->createTab(pageUrl, true);
                bool const pageLoaded = waitUntil([&]() {
                    auto* v = tabMgr->activeWebView();
                    return v && v->hasLivePageView() && v->committedUrl() == pageUrl && !v->isLoading()
                        && v->title() == QStringLiteral("Popouts page title that is long enough to fade");
                }, 12000);
                waitMs(60);

                auto* idleText = findVisual(urlPill, QStringLiteral("urlPillIdleText"));
                auto* pathText = findVisual(urlPill, QStringLiteral("urlPillPathText"));
                auto* pillMore = findVisual(urlPill, QStringLiteral("urlPillMore"));
                auto* pillActions = findVisual(urlPill, QStringLiteral("urlPillActions"));
                auto* pillCopyBtn = findVisual(urlPill, QStringLiteral("urlPillCopyButton"));
                auto* pillSiteBtn = findVisual(urlPill, QStringLiteral("urlPillSiteControlsButton"));
                auto* urlInput = findVisual(urlPill, QStringLiteral("urlInput"));

                waitUntil([&]() {
                    return pillMore && qAbs(pillMore->opacity() - 1.0) < 0.05;
                }, 600);

                qreal const step1IdleX = idleText ? idleText->mapToItem(urlPill, QPointF(0, 0)).x() : -1.0;
                bool const step1Ok = pageLoaded && idleText && pathText && pillMore && pillActions
                    && idleText->property("textFormat").toInt() == Qt::PlainText
                    && idleText->property("text").toString() == QStringLiteral("127.0.0.1")
                    && pathText->property("text").toString() == QStringLiteral("/popouts-page")
                    && qAbs(pillMore->opacity() - 1.0) < 0.05
                    && pillActions->opacity() < 0.05;
                reportStep(QStringLiteral("1.pill-rest-two-tone"), step1Ok,
                    QStringLiteral("host='%1' path='%2' moreOp=%3 actOp=%4")
                        .arg(idleText ? idleText->property("text").toString() : QString())
                        .arg(pathText ? pathText->property("text").toString() : QString())
                        .arg(pillMore ? pillMore->opacity() : -1.0)
                        .arg(pillActions ? pillActions->opacity() : -1.0));

                // Step 2: Hovering URL text or Reader Mode badge MUST NOT expand tray or shift Reader Mode badge X;
                // hovering trailing "..." reveals actions right-to-left without moving host text, and gliding onto
                // Copy URL holds the tray open with zero flicker!
                auto* pillReaderBadge = findVisual(urlPill, QStringLiteral("urlPillReaderBadge"));
                auto* pillReaderBtn = findVisual(urlPill, QStringLiteral("urlPillReaderBadgeButton"));
                urlPill->setProperty("readerState", QStringLiteral("on"));
                waitUntil([&]() {
                    return pillReaderBadge && pillReaderBadge->isVisible()
                        && pillReaderBadge->opacity() > 0.95
                        && pillReaderBadge->scale() > 0.99;
                }, 800);
                qreal const badgeRestX = pillReaderBadge ? pillReaderBadge->x() : -1.0;

                // Hover URL text -> stays collapsed & Reader Mode badge stationary
                QPointF const urlTextScene = urlPill->mapToScene(QPointF(40.0, urlPill->height() * 0.5));
                {
                    QHoverEvent hvText(QEvent::HoverMove, urlTextScene, urlTextScene, urlTextScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvText);
                    waitMs(60);
                }
                qreal const badgeXOnText = pillReaderBadge ? pillReaderBadge->x() : -2.0;
                bool const textHoverCollapsed = !urlPill->property("revealed").toBool()
                    && pillActions && pillActions->opacity() < 0.05
                    && qAbs(badgeXOnText - badgeRestX) < 0.1;

                // Hover directly over Reader Mode badge -> stays collapsed & Reader Mode badge 100% stationary
                bool badgeHoverStationary = false;
                if (pillReaderBtn) {
                    QPointF const badgeScene = pillReaderBtn->mapToScene(QPointF(pillReaderBtn->width() * 0.5, pillReaderBtn->height() * 0.5));
                    QHoverEvent hvBadge(QEvent::HoverMove, badgeScene, badgeScene, urlTextScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvBadge);
                    waitMs(60);
                    qreal const badgeXOnSelf = pillReaderBadge ? pillReaderBadge->x() : -3.0;
                    badgeHoverStationary = !urlPill->property("revealed").toBool()
                        && pillActions && pillActions->opacity() < 0.05
                        && qAbs(badgeXOnSelf - badgeRestX) < 0.1;
                }

                // Hover trailing "..." trigger -> expands right-to-left cleanly without shifting host text
                QPointF const moreScene = pillMore
                    ? pillMore->mapToScene(QPointF(pillMore->width() * 0.5, pillMore->height() * 0.5))
                    : urlPill->mapToScene(QPointF(urlPill->width() - 16.0, urlPill->height() * 0.5));
                {
                    QHoverEvent hvMore(QEvent::HoverMove, moreScene, moreScene, urlTextScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvMore);
                }
                bool const revealSettled = waitUntil([&]() {
                    return pillActions && pillMore
                        && qAbs(pillActions->opacity() - 1.0) < 0.05
                        && pillMore->opacity() < 0.05;
                }, 1500);
                qreal const step2IdleX = idleText ? idleText->mapToItem(urlPill, QPointF(0, 0)).x() : -2.0;
                qreal const siteBtnX = pillSiteBtn ? pillSiteBtn->mapToItem(urlPill, QPointF(0, 0)).x() : -1.0;
                qreal const copyBtnX = pillCopyBtn ? pillCopyBtn->mapToItem(urlPill, QPointF(0, 0)).x() : -1.0;

                // Glide left from "..." onto Copy URL button -> tray stays open past 120ms collapse delay
                bool glideHeldOpen = false;
                if (pillCopyBtn) {
                    QPointF const copyScene = pillCopyBtn->mapToScene(QPointF(pillCopyBtn->width() * 0.5, pillCopyBtn->height() * 0.5));
                    QHoverEvent hvCopy(QEvent::HoverMove, copyScene, copyScene, moreScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvCopy);
                    waitMs(180);
                    glideHeldOpen = urlPill->property("revealed").toBool()
                        && pillActions && pillActions->opacity() > 0.95;
                }

                // Restore readerState off and hold tray revealed for subsequent action steps (3..13)
                urlPill->setProperty("readerState", QStringLiteral("off"));
                urlPill->setProperty("forceRevealForTesting", true);
                waitMs(40);

                bool const step2Ok = textHoverCollapsed && badgeHoverStationary
                    && revealSettled && glideHeldOpen && pillSiteBtn && pillCopyBtn
                    && pillSiteBtn->isVisible() && pillCopyBtn->isVisible()
                    && siteBtnX > copyBtnX
                    && qAbs(step2IdleX - step1IdleX) < 0.5;
                reportStep(QStringLiteral("2.pill-hover-reveal"), step2Ok,
                    QStringLiteral("textColl=%1 badgeStat=%2 glide=%3 siteX=%4 copyX=%5 idleX=%6->%7")
                        .arg(textHoverCollapsed).arg(badgeHoverStationary).arg(glideHeldOpen)
                        .arg(siteBtnX).arg(copyBtnX).arg(step1IdleX).arg(step2IdleX));

                // Step 3: Invoke urlPillCopyButton.clicked() -> clipboard + copy morph + no edit focus
                clipboard->setText(QStringLiteral("STALE"), QClipboard::Clipboard);
                if (pillCopyBtn)
                    QMetaObject::invokeMethod(pillCopyBtn, "clicked");
                auto* copyIcon = findVisual(urlPill, QStringLiteral("urlPillCopyIcon"));
                bool const step3Ok = waitUntil([&]() {
                    return clipboard->text(QClipboard::Clipboard) == pageUrl;
                }, 1000) && copyIcon && copyIcon->property("copied").toBool()
                    && urlInput && !urlInput->hasActiveFocus();
                reportStep(QStringLiteral("3.pill-copy-action"), step3Ok,
                    QStringLiteral("clip='%1' copied=%2 editFocus=%3")
                        .arg(clipboard->text(QClipboard::Clipboard))
                        .arg(copyIcon ? copyIcon->property("copied").toBool() : false)
                        .arg(urlInput ? urlInput->hasActiveFocus() : true));

                // Step 4: Open Site Controls -> verify concentric geometry, sidebar clearance, overlayCovered, active button
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                bool const scOpen = waitUntil([&]() {
                    return siteControls->property("visible").toBool()
                        && siteControls->property("opacity").toDouble() > 0.9;
                }, 1500);
                qreal const gap = 8.0; // default density sidebarPadX
                qreal const scX = siteControls->property("x").toDouble();
                qreal const scY = siteControls->property("y").toDouble();
                int const scRadius = siteControls->property("radius").toInt();
                int const expectedRadius = std::min(18, std::max(10, config->windowRadius() - static_cast<int>(gap)));
                QPointF const canvasPos = webCanvas->mapToScene(QPointF(0, 0));
                qreal const sidebarRightEdge = sidebar->mapToScene(QPointF(sidebar->width(), 0)).x();
                auto* activeView = tabMgr->activeWebView();
                bool const subsurfaceCoveredOk = (!activeView || !activeView->usesWaylandSubsurface())
                    || activeView->overlayCovered();
                bool const step4Ok = scOpen
                    && qAbs(scX - (canvasPos.x() + gap)) <= 0.5
                    && qAbs(scY - (canvasPos.y() + gap)) <= 0.5
                    && scX >= sidebarRightEdge + gap - 0.5
                    && scRadius == expectedRadius
                    && webCanvas->property("sidebarHasOpenOverlay").toBool()
                    && subsurfaceCoveredOk
                    && pillSiteBtn && pillSiteBtn->property("active").toBool();
                reportStep(QStringLiteral("4.site-controls-geometry"), step4Ok,
                    QStringLiteral("pos=(%1,%2) canvas=(%3,%4) r=%5/%6 overlay=%7")
                        .arg(scX).arg(scY).arg(canvasPos.x()).arg(canvasPos.y())
                        .arg(scRadius).arg(expectedRadius)
                        .arg(webCanvas->property("sidebarHasOpenOverlay").toBool()));

                // Step 5: Real mouse click on sliders button again -> closes and stays closed after 300ms (toggle guard)
                if (pillSiteBtn) {
                    QPointF const btnCenter = pillSiteBtn->mapToScene(QPointF(pillSiteBtn->width() / 2.0, pillSiteBtn->height() / 2.0));
                    QMouseEvent press(QEvent::MouseButtonPress, btnCenter, btnCenter, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, btnCenter, btnCenter, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &press);
                    QCoreApplication::sendEvent(quickWin, &release);
                }
                bool const closedAfterClick = waitUntil([&]() {
                    return !siteControls->property("visible").toBool();
                }, 1000);
                waitMs(320);
                bool const step5Ok = closedAfterClick && !siteControls->property("visible").toBool();
                reportStep(QStringLiteral("5.site-controls-toggle-guard"), step5Ok,
                    QStringLiteral("visible=%1").arg(siteControls->property("visible").toBool()));

                // Step 6: Reopen; Zoom tile wheel +1 -> 110%, stepper open, reset -> 1.0 + zoom-in icon
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                QQuickItem* scRoot = popupItem(siteControls);
                auto* zoomTile = findVisual(scRoot, QStringLiteral("siteControlsTile_zoom"));
                auto* zoomStepper = findVisual(scRoot, QStringLiteral("siteControlsZoomStepper"));
                auto* zoomResetBtn = findVisual(scRoot, QStringLiteral("siteControlsZoomReset"));
                if (zoomTile)
                    QMetaObject::invokeMethod(zoomTile, "wheel", Q_ARG(int, 1));
                waitMs(60);
                double const zoomedLvl = tabMgr->activeZoomLevel();
                QString const zoomedText = zoomTile ? zoomTile->property("valueText").toString() : QString();
                if (zoomTile)
                    QMetaObject::invokeMethod(zoomTile, "clicked");
                waitUntil([&]() { return zoomStepper && zoomStepper->height() > 20.0; }, 800);
                if (zoomResetBtn)
                    QMetaObject::invokeMethod(zoomResetBtn, "triggerReset");
                waitMs(60);
                double const resetLvl = tabMgr->activeZoomLevel();
                QString const resetIcon = zoomTile ? zoomTile->property("iconName").toString() : QString();
                bool const step6Ok = qAbs(zoomedLvl - 1.1) < 0.02
                    && zoomedText == QStringLiteral("110%")
                    && qAbs(resetLvl - 1.0) < 0.02
                    && resetIcon == QStringLiteral("zoom-in");
                reportStep(QStringLiteral("6.site-controls-zoom"), step6Ok,
                    QStringLiteral("zoom=%1 text='%2' reset=%3 icon='%4'").arg(zoomedLvl).arg(zoomedText).arg(resetLvl).arg(resetIcon));

                // Step 7: Always Open in Fallback toggle on -> config contains 127.0.0.1, subtitle starts with "On", toggle off -> removed
                auto* fallbackRow = findVisual(scRoot, QStringLiteral("siteControlRow_fallback"));
                auto* fallbackToggle = findVisual(scRoot, QStringLiteral("siteControlsFallbackToggle"));
                if (fallbackToggle)
                    QMetaObject::invokeMethod(fallbackToggle, "flip");
                waitMs(50);
                bool const fbAdded = config->fallbackDomains().contains(QStringLiteral("127.0.0.1"));
                QString const fbSubOn = fallbackRow ? fallbackRow->property("subtitle").toString() : QString();
                if (fallbackToggle)
                    QMetaObject::invokeMethod(fallbackToggle, "flip");
                waitMs(50);
                bool const fbRemoved = !config->fallbackDomains().contains(QStringLiteral("127.0.0.1"));
                bool const step7Ok = fbAdded && fbSubOn.startsWith(QStringLiteral("On")) && fbRemoved;
                reportStep(QStringLiteral("7.site-controls-fallback"), step7Ok,
                    QStringLiteral("added=%1 sub='%2' removed=%3")
                        .arg(fbAdded).arg(fbSubOn).arg(fbRemoved));

                // Step 8: Boost row "Create" -> file exists, subtitle "On · 127.0.0.1.css", toggle off -> disabled, Tools Boost tile -> open hook
                auto* boostRow = findVisual(scRoot, QStringLiteral("siteControlRow_boost"));
                auto* boostCreateBtn = findVisual(scRoot, QStringLiteral("siteControlsBoostCreateButton"));
                auto* boostToggle = findVisual(scRoot, QStringLiteral("siteControlsBoostToggle"));
                auto* boostTool = findVisual(scRoot, QStringLiteral("siteControlsTool_boost"));
                if (boostCreateBtn)
                    QMetaObject::invokeMethod(boostCreateBtn, "createNow");
                waitMs(60);
                bool const cssFileExists = QFileInfo::exists(boostsDir + QStringLiteral("/127.0.0.1.css"));
                QString const boostSubOn = boostRow ? boostRow->property("subtitle").toString() : QString();
                if (boostToggle)
                    QMetaObject::invokeMethod(boostToggle, "flip");
                waitMs(50);
                bool const boostDisabled = config->isBoostDomainDisabled(QStringLiteral("127.0.0.1"));
                if (boostTool)
                    QMetaObject::invokeMethod(boostTool, "clicked");
                waitMs(40);
                bool const openHookHit = !openedBoostPaths.isEmpty()
                    && openedBoostPaths.last().endsWith(QStringLiteral("/127.0.0.1.css"));
                bool const step8Ok = cssFileExists
                    && boostSubOn == QStringLiteral("On \u00B7 127.0.0.1.css")
                    && boostDisabled && openHookHit;
                reportStep(QStringLiteral("8.site-controls-boost"), step8Ok,
                    QStringLiteral("exists=%1 sub='%2' disabled=%3 hook='%4'")
                        .arg(cssFileExists).arg(boostSubOn).arg(boostDisabled)
                        .arg(openedBoostPaths.isEmpty() ? QString() : openedBoostPaths.last()));

                // Step 9: Automation Background Reads row
                auto* readsRow = findVisual(scRoot, QStringLiteral("siteControlRow_backgroundReads"));
                bool const readsHiddenWhenOff = !readsRow || !readsRow->isVisible();
                config->setAutomationEnabled(true);
                QString const activeSpaceId = tabMgr->activeWorkspaceId();
                config->setSpaceAutomationTrust(activeSpaceId, QStringLiteral("read-only"));
                waitMs(60);
                bool const readsVisibleWhenOn = readsRow && readsRow->isVisible();
                QString const readsSubBlocked = readsRow ? readsRow->property("subtitle").toString() : QString();
                auto* readsToggle = findVisual(scRoot, QStringLiteral("siteControlsReadsToggle"));
                if (readsToggle)
                    QMetaObject::invokeMethod(readsToggle, "flip");
                waitMs(50);
                bool const readsDomainAdded = config->spaceAutomationAllowedDomains(activeSpaceId).contains(QStringLiteral("127.0.0.1"));
                if (readsToggle)
                    QMetaObject::invokeMethod(readsToggle, "flip");
                waitMs(50);
                bool const readsDomainRemoved = !config->spaceAutomationAllowedDomains(activeSpaceId).contains(QStringLiteral("127.0.0.1"));
                config->setAutomationEnabled(false);
                bool const step9Ok = readsHiddenWhenOff && readsVisibleWhenOn
                    && readsSubBlocked.startsWith(QStringLiteral("Blocked in "))
                    && readsDomainAdded && readsDomainRemoved;
                reportStep(QStringLiteral("9.site-controls-reads"), step9Ok,
                    QStringLiteral("hiddenOff=%1 visOn=%2 sub='%3' added=%4 removed=%5")
                        .arg(readsHiddenWhenOff).arg(readsVisibleWhenOn)
                        .arg(readsSubBlocked)
                        .arg(readsDomainAdded).arg(readsDomainRemoved));

                // Step 10: Send To flyout -> trigger copy-title -> actionSucceeded + card closed
                auto* sendToTile = findVisual(scRoot, QStringLiteral("siteControlsTool_sendTo"));
                auto* sendToFlyout = siteControls->findChild<QObject*>(QStringLiteral("siteControlsSendToFlyout"));
                lastActionSucceededId.clear();
                if (sendToTile)
                    QMetaObject::invokeMethod(sendToTile, "clicked");
                waitUntil([&]() { return sendToFlyout && sendToFlyout->property("visible").toBool(); }, 800);
                if (sendToFlyout)
                    QMetaObject::invokeMethod(sendToFlyout, "menuItemTriggered", Q_ARG(QString, QStringLiteral("copy-title")));
                bool const step10Ok = waitUntil([&]() {
                    return lastActionSucceededId == QStringLiteral("copy-title")
                        && !siteControls->property("visible").toBool();
                }, 1500);
                reportStep(QStringLiteral("10.site-controls-send-to"), step10Ok,
                    QStringLiteral("action='%1' cardVisible=%2 error='%3' actions=%4 loaded=%5")
                        .arg(lastActionSucceededId).arg(siteControls->property("visible").toBool())
                        .arg(lastActionError).arg(actionsMgr->customActions().size())
                        .arg(actionsMgr->loadErrors().join(QLatin1Char(' '))));

                // Step 11: Status pill ("Not Secure" on http, "Ravel Page" on ravel://settings with Zoom/Fallback disabled & Tools hidden)
                waitMs(240);
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("visible").toBool(); }, 1000);
                auto* statusText = findVisual(scRoot, QStringLiteral("siteControlsStatusText"));
                QString const httpStatus = statusText ? statusText->property("text").toString() : QString();
                int const settingsTabId = tabMgr->createTab(QStringLiteral("ravel://settings"), true);
                waitUntil([&]() { return tabMgr->activeTabId() == settingsTabId; }, 2000);
                waitMs(260);
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("visible").toBool(); }, 1000);
                QString const internalStatus = statusText ? statusText->property("text").toString() : QString();
                auto* fallbackTile = findVisual(scRoot, QStringLiteral("siteControlsTile_fallback"));
                auto* toolsSection = findVisual(scRoot, QStringLiteral("siteControlsToolsSection"));
                bool const step11Ok = httpStatus == QStringLiteral("Not Secure")
                    && internalStatus == QStringLiteral("Ravel Page")
                    && zoomTile && !zoomTile->isEnabled()
                    && fallbackTile && !fallbackTile->isEnabled()
                    && toolsSection && !toolsSection->isVisible();
                reportStep(QStringLiteral("11.site-controls-status-internal"), step11Ok,
                    QStringLiteral("http='%1' internal='%2' zoomEn=%3 fbEn=%4 toolsVis=%5")
                        .arg(httpStatus).arg(internalStatus)
                        .arg(zoomTile ? zoomTile->isEnabled() : true)
                        .arg(fallbackTile ? fallbackTile->isEnabled() : true)
                        .arg(toolsSection ? toolsSection->isVisible() : true));

                // Close settings tab and return to pageTabId
                tabMgr->closeTab(settingsTabId);
                tabMgr->activateTab(pageTabId);
                waitUntil([&]() { return tabMgr->activeTabId() == pageTabId; }, 1500);

                // Step 12: Right sidebar mirroring
                config->setSidebarSide(QStringLiteral("right"));
                waitMs(260);
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("visible").toBool(); }, 1000);
                QPointF const rightCanvasPos = webCanvas->mapToScene(QPointF(0, 0));
                qreal const rScX = siteControls->property("x").toDouble();
                qreal const rScW = siteControls->property("width").toDouble();
                int const rOrigin = siteControls->property("transformOrigin").toInt();
                bool const step12Ok = qAbs((rScX + rScW) - (rightCanvasPos.x() + webCanvas->width() - gap)) <= 0.5
                    && rOrigin == static_cast<int>(QQuickItem::TopRight);
                reportStep(QStringLiteral("12.site-controls-right-mirror"), step12Ok,
                    QStringLiteral("rightEdge=%1 expected=%2 origin=%3")
                        .arg(rScX + rScW).arg(rightCanvasPos.x() + webCanvas->width() - gap).arg(rOrigin));
                config->setSidebarSide(QStringLiteral("left"));
                waitMs(260);

                // Step 13: Dismissals (Esc, tab switch, collapse sidebar, command palette)
                int const otherTabId = tabMgr->createTab(otherUrl, false);
                int const thirdTabId = tabMgr->createTab(otherUrl + QStringLiteral("?n=3"), false);
                waitUntil([&]() {
                    auto* list = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                    QVariant r1, r2;
                    if (list) {
                        QMetaObject::invokeMethod(list, "rowItemForTab", Q_RETURN_ARG(QVariant, r1), Q_ARG(QVariant, pageTabId));
                        QMetaObject::invokeMethod(list, "rowItemForTab", Q_RETURN_ARG(QVariant, r2), Q_ARG(QVariant, otherTabId));
                    }
                    return r1.value<QQuickItem*>() != nullptr && r2.value<QQuickItem*>() != nullptr;
                }, 4000);

                auto openSc = [&]() -> bool {
                    waitMs(240);
                    QMetaObject::invokeMethod(sidebar, "openSiteControls");
                    return waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                };
                bool dEsc = false, dTab = false, dCollapse = false, dPalette = false;
                if (openSc()) {
                    QKeyEvent escP(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                    QKeyEvent escR(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &escP);
                    QCoreApplication::sendEvent(quickWin, &escR);
                    dEsc = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                }
                if (openSc()) {
                    tabMgr->activateTab(otherTabId);
                    dTab = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                    tabMgr->activateTab(pageTabId);
                    waitUntil([&]() { return tabMgr->activeTabId() == pageTabId; }, 1000);
                }
                if (openSc()) {
                    QMetaObject::invokeMethod(rootWindow, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                    dCollapse = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                    QMetaObject::invokeMethod(rootWindow, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                    waitMs(320);
                }
                if (openSc()) {
                    QMetaObject::invokeMethod(rootWindow, "toggleCommandPalette");
                    dPalette = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                    QMetaObject::invokeMethod(rootWindow, "closeCommandPalette");
                    waitMs(150);
                }
                bool const step13Ok = dEsc && dTab && dCollapse && dPalette;
                reportStep(QStringLiteral("13.site-controls-dismissals"), step13Ok,
                    QStringLiteral("esc=%1 tab=%2 collapse=%3 palette=%4").arg(dEsc).arg(dTab).arg(dCollapse).arg(dPalette));

                // Clear urlPill test force reveal now that Part A/B tests finished.
                urlPill->setProperty("forceRevealForTesting", false);
                waitMs(200);

                // Step 14: Tab hover dwell (420ms: hidden at 300ms, visible at 500ms, title aligned to row center)
                auto* sidebarList = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                auto getRowItem = [&](int tid) -> QQuickItem* {
                    QVariant res;
                    if (sidebarList)
                        QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, res), Q_ARG(QVariant, tid));
                    return res.value<QQuickItem*>();
                };
                QQuickItem* row1 = getRowItem(pageTabId);
                QQuickItem* row2 = getRowItem(otherTabId);

                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                waitMs(300);
                bool const notYetAt300 = !tabHoverCard->property("visible").toBool();
                waitMs(220);
                bool const openAt520 = tabHoverCard->property("visible").toBool();
                qreal const row1CenterY = row1 ? row1->mapToScene(QPointF(0, row1->height() / 2.0)).y() : -100.0;
                qreal const cardTitleCenterY = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                qreal const hcX = tabHoverCard->property("x").toDouble();
                QPointF const hcCanvasPos = webCanvas->mapToScene(QPointF(0, 0));
                bool const step14Ok = row1 && row2 && notYetAt300 && openAt520
                    && qAbs(cardTitleCenterY - row1CenterY) <= 1.0
                    && qAbs(hcX - (hcCanvasPos.x() + gap)) <= 0.5;
                reportStep(QStringLiteral("14.tab-hover-dwell-align"), step14Ok,
                    QStringLiteral("notAt300=%1 open520=%2 dY=%3 x=%4/%5")
                        .arg(notYetAt300).arg(openAt520).arg(qAbs(cardTitleCenterY - row1CenterY))
                        .arg(hcX).arg(hcCanvasPos.x() + gap));

                // Step 15: Instant retarget glide while open (openCount unchanged, y glides to row2, title updates)
                int const openCountBefore = tabHoverCard->property("openCount").toInt();
                if (row2)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row2)));
                waitMs(180);
                int const openCountAfter = tabHoverCard->property("openCount").toInt();
                qreal const row2CenterY = row2 ? row2->mapToScene(QPointF(0, row2->height() / 2.0)).y() : -100.0;
                qreal const cardTitleCenterY2 = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                QQuickItem* hcRoot = popupItem(tabHoverCard);
                auto* hcTitle = findVisual(hcRoot, QStringLiteral("tabHoverTitle"));
                QString const hcTitle2 = hcTitle ? hcTitle->property("text").toString() : QString();
                QString const expectedTitle2 = row2 ? row2->property("title").toString() : QString();
                bool const step15Ok = tabHoverCard->property("visible").toBool()
                    && openCountAfter == openCountBefore
                    && qAbs(cardTitleCenterY2 - row2CenterY) <= 1.5
                    && !hcTitle2.isEmpty()
                    && hcTitle2 == expectedTitle2;
                reportStep(QStringLiteral("15.tab-hover-glide"), step15Ok,
                    QStringLiteral("openCount=%1->%2 dY=%3 title='%4'")
                        .arg(openCountBefore).arg(openCountAfter)
                        .arg(qAbs(cardTitleCenterY2 - row2CenterY)).arg(hcTitle2));

                // Step 16: Grace (180ms) + Warm re-open (< 50ms within 320ms)
                // Put pointer far away (outside bridge triangle) before leaveRow.
                {
                    QMouseEvent farMove(QEvent::MouseMove, QPointF(10, 10), QPointF(10, 10), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &farMove);
                }
                if (row2)
                    QMetaObject::invokeMethod(tabHoverCard, "leaveRow", Q_ARG(QVariant, QVariant::fromValue(row2)));
                waitMs(110);
                bool const stillOpenAt110 = tabHoverCard->property("visible").toBool();
                bool const closedBy260 = waitUntil([&]() {
                    return !tabHoverCard->property("visible").toBool();
                }, 300);
                // Warm re-open within 320ms -> immediate (< 50ms)
                QElapsedTimer warmElapsed;
                warmElapsed.start();
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                QCoreApplication::processEvents();
                bool const warmImmediate = tabHoverCard->property("visible").toBool() && warmElapsed.elapsed() < 80;
                bool const step16Ok = stillOpenAt110 && closedBy260 && warmImmediate;
                reportStep(QStringLiteral("16.tab-hover-grace-warm"), step16Ok,
                    QStringLiteral("open110=%1 closed260=%2 warmImm=%3").arg(stillOpenAt110).arg(closedBy260).arg(warmImmediate));

                // Step 17: Bridge triangle keeps grace alive while moving diagonally toward card, and entering card holds open
                qreal const cardX = tabHoverCard->property("x").toDouble();
                qreal const cardY = tabHoverCard->property("y").toDouble();
                qreal const startX = std::max(4.0, cardX - 44.0);
                qreal const startY = cardY + 17.0; // aligned to row1's title line (never straying onto row2)
                {
                    QMouseEvent startMove(QEvent::MouseMove, QPointF(startX, startY), QPointF(startX, startY), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &startMove);
                }
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "leaveRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                // Feed pointer samples every ~38ms moving steadily toward the card inside the triangle (~380-400ms total < 450ms cap)
                QElapsedTimer bridgeClock;
                bridgeClock.start();
                bool stillOpenAt400 = true;
                for (int s = 1; s <= 10; ++s) {
                    int const targetMs = s * 38;
                    while (bridgeClock.elapsed() < targetMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
                        QThread::msleep(4);
                    }
                    qreal const px = startX + s * 4.0;
                    qreal const py = startY + (s % 2 == 0 ? 1.0 : -1.0);
                    QMouseEvent mv(QEvent::MouseMove, QPointF(px, py), QPointF(px, py), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &mv);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
                    if (!tabHoverCard->property("visible").toBool())
                        stillOpenAt400 = false;
                }
                while (bridgeClock.elapsed() < 405) {
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
                    QThread::msleep(4);
                }
                stillOpenAt400 = stillOpenAt400 && tabHoverCard->property("visible").toBool();
                // Enter live card bounds before the 450ms bridge cap expires
                {
                    qreal const liveX = tabHoverCard->property("x").toDouble();
                    qreal const liveY = tabHoverCard->property("y").toDouble();
                    QPointF const insideCard(liveX + 20.0, liveY + 20.0);
                    QMouseEvent enterMv(QEvent::MouseMove, insideCard, insideCard, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &enterMv);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                }
                waitMs(260);
                bool const staysOpenInCard = tabHoverCard->property("visible").toBool();
                bool const step17Ok = stillOpenAt400 && staysOpenInCard;
                reportStep(QStringLiteral("17.tab-hover-bridge"), step17Ok,
                    QStringLiteral("open400=%1 staysInCard=%2").arg(stillOpenAt400).arg(staysOpenInCard));

                // Step 18: Suppression (tabContextMenu, tabHoverCards=false)
                if (sidebarList && row1) {
                    QMetaObject::invokeMethod(sidebarList, "openTabContextMenu",
                        Q_ARG(QVariant, pageTabId), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, QVariant::fromValue(row1)));
                }
                waitMs(60);
                bool const closedOnCtxMenu = !tabHoverCard->property("visible").toBool();
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                waitMs(480);
                bool const suppressedWhileCtxOpen = !tabHoverCard->property("visible").toBool();
                if (auto* tabCtx = sidebarList ? sidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu")) : nullptr)
                    QMetaObject::invokeMethod(tabCtx, "close");
                waitMs(160);
                config->setTabHoverCards(false);
                waitMs(40);
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                waitMs(480);
                bool const suppressedWhenConfigOff = !tabHoverCard->property("visible").toBool() && !config->tabHoverCards();
                config->setTabHoverCards(true);
                waitMs(40);
                bool const step18Ok = closedOnCtxMenu && suppressedWhileCtxOpen && suppressedWhenConfigOff;
                reportStep(QStringLiteral("18.tab-hover-suppression"), step18Ok,
                    QStringLiteral("ctxClosed=%1 ctxSupp=%2 cfgOff=%3")
                        .arg(closedOnCtxMenu).arg(suppressedWhileCtxOpen).arg(suppressedWhenConfigOff));

                // Step 19: Hover card tiles (Pin, Essential, Split)
                QQuickItem* pinTile = findVisual(hcRoot, QStringLiteral("tabHoverTile_pin"));
                QQuickItem* essTile = findVisual(hcRoot, QStringLiteral("tabHoverTile_essential"));
                QQuickItem* splitTile = findVisual(hcRoot, QStringLiteral("tabHoverTile_split"));

                auto openHoverForTab = [&](int tid) -> bool {
                    QQuickItem* r = getRowItem(tid);
                    if (!r)
                        return false;
                    QMetaObject::invokeMethod(tabHoverCard, "openForRow", Q_ARG(QVariant, QVariant::fromValue(r)));
                    return waitUntil([&]() { return tabHoverCard->property("visible").toBool(); }, 800);
                };

                bool pinOk = false, essOk = false, splitOk = false;
                if (openHoverForTab(otherTabId) && pinTile) {
                    QMetaObject::invokeMethod(pinTile, "clicked");
                    waitUntil([&]() { return !tabHoverCard->property("visible").toBool(); }, 800);
                    QQuickItem* rPinned = getRowItem(otherTabId);
                    pinOk = rPinned && rPinned->property("isPinned").toBool();
                }
                if (openHoverForTab(thirdTabId) && essTile) {
                    QMetaObject::invokeMethod(essTile, "clicked");
                    waitUntil([&]() { return !tabHoverCard->property("visible").toBool(); }, 800);
                    essOk = tabMgr->isTabEssential(thirdTabId);
                }
                // Split hovered (otherTabId, non-active) with active (pageTabId)
                tabMgr->activateTab(pageTabId);
                waitUntil([&]() { return tabMgr->activeTabId() == pageTabId; }, 800);
                if (openHoverForTab(otherTabId) && splitTile) {
                    QMetaObject::invokeMethod(splitTile, "clicked");
                    waitUntil([&]() { return !tabHoverCard->property("visible").toBool(); }, 800);
                    splitOk = tabMgr->activeTabIsSplit() && tabMgr->activeSplitPanes().size() == 2;
                }
                bool const step19Ok = pinOk && essOk && splitOk;
                reportStep(QStringLiteral("19.tab-hover-tiles"), step19Ok,
                    QStringLiteral("pin=%1 essential=%2 split=%3").arg(pinOk).arg(essOk).arg(splitOk));

                // Step 20: Reduced motion -> pill reveal and card open settle immediately (<= 1 turn)
                config->setMotionMode(QStringLiteral("reduced"));
                QCoreApplication::processEvents();
                urlPill->setProperty("forceRevealForTesting", true);
                QCoreApplication::processEvents();
                bool const rmPillOk = pillActions && qAbs(pillActions->opacity() - 1.0) < 0.01;
                waitMs(240);
                QMetaObject::invokeMethod(sidebar, "openSiteControls");
                QCoreApplication::processEvents();
                bool const rmCardOk = siteControls->property("visible").toBool()
                    && qAbs(siteControls->property("opacity").toDouble() - 1.0) < 0.01;
                QMetaObject::invokeMethod(siteControls, "close");
                urlPill->setProperty("forceRevealForTesting", false);
                bool const step20Ok = rmPillOk && rmCardOk;
                reportStep(QStringLiteral("20.reduced-motion-instant"), step20Ok,
                    QStringLiteral("pillOp=%1 cardOp=%2")
                        .arg(pillActions ? pillActions->opacity() : -1.0)
                        .arg(siteControls->property("opacity").toDouble()));

                // Step 21: Security regressions (IDN homograph renders pure ASCII punycode, backslash authority, ravel:// spoof)
                urlPill->setProperty("url", QStringLiteral("https://xn--80ak6aa92e.com/"));
                QCoreApplication::processEvents();
                QString const idnPillText = idleText ? idleText->property("text").toString() : QString();
                bool idnIsAscii = !idnPillText.isEmpty();
                for (QChar ch : idnPillText) {
                    if (ch.unicode() >= 0x80)
                        idnIsAscii = false;
                }
                QVariantMap const bsParts = Ravel::RavelConfig::urlDisplayParts(QStringLiteral("https://evil.com\\@bank.com/"));
                QVariantMap const spoofParts = Ravel::RavelConfig::urlDisplayParts(QStringLiteral("ravel://bank.com"));
                QVariantMap const spoofUserinfoParts = Ravel::RavelConfig::urlDisplayParts(QStringLiteral("ravel://settings@evil.com"));
                bool const step21SecOk = idnPillText == QStringLiteral("xn--80ak6aa92e.com")
                    && idnIsAscii
                    && bsParts.value(QStringLiteral("host")).toString() == QStringLiteral("evil.com")
                    && spoofParts.value(QStringLiteral("host")).toString() == QStringLiteral("ravel://")
                    && spoofParts.value(QStringLiteral("kind")).toString() == QStringLiteral("unknown")
                    && !spoofParts.value(QStringLiteral("showMore")).toBool()
                    && spoofUserinfoParts.value(QStringLiteral("host")).toString() == QStringLiteral("ravel://")
                    && spoofUserinfoParts.value(QStringLiteral("kind")).toString() == QStringLiteral("unknown");
                reportStep(QStringLiteral("21.url-security-guards"), step21SecOk,
                    QStringLiteral("idn='%1' ascii=%2 bs='%3' spoof='%4'(%5)")
                        .arg(idnPillText).arg(idnIsAscii)
                        .arg(bsParts.value(QStringLiteral("host")).toString())
                        .arg(spoofParts.value(QStringLiteral("host")).toString())
                        .arg(spoofParts.value(QStringLiteral("kind")).toString()));

                // Step 22: Tooltip triggered inside SiteControlPopover stacks strictly above SiteControlPopover
                // (both z-order in Overlay.overlay AND offscreen grabWindow pixel check over the overlap region!)
                {
                    waitMs(240);
                    QMetaObject::invokeMethod(sidebar, "openSiteControls");
                    bool const scReadyForTip = waitUntil([&]() {
                        return siteControls->property("opened").toBool()
                            && siteControls->property("opacity").toDouble() > 0.95;
                    }, 1000);
                    QImage const beforeTipGrab = quickWin->grabWindow();
                    auto* tipHost = rootWindow->findChild<QObject*>(QStringLiteral("ravelToolTipHost"));
                    QObject* sharedTip = tipHost ? tipHost->property("sharedToolTip").value<QObject*>() : nullptr;
                    auto* fbTileTip = findVisual(popupItem(siteControls), QStringLiteral("siteControlsTile_fallback"));
                    bool tipShown = false;
                    if (scReadyForTip && fbTileTip && sharedTip) {
                        QPointF const fbPt = fbTileTip->mapToScene(QPointF(fbTileTip->width() * 0.5, fbTileTip->height() * 0.5));
                        QHoverEvent hvFb(QEvent::HoverMove, fbPt, fbPt, fbPt, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &hvFb);
                        tipShown = waitUntil([&]() {
                            return sharedTip->property("visible").toBool()
                                && sharedTip->property("opacity").toDouble() > 0.95;
                        }, 1000);
                        waitMs(40);
                    }
                    auto* scBgTip = qobject_cast<QQuickItem*>(siteControls->property("background").value<QObject*>());
                    auto* scPopupItemTip = scBgTip ? scBgTip->parentItem() : nullptr;
                    auto* tipBgItem = sharedTip ? qobject_cast<QQuickItem*>(sharedTip->property("background").value<QObject*>()) : nullptr;
                    auto* tipPopupItem = tipBgItem ? tipBgItem->parentItem() : nullptr;
                    auto* tipSurfItem = tipBgItem ? findVisual(tipBgItem, QStringLiteral("ravelToolTipSurface")) : nullptr;
                    qreal const scZVal = siteControls->property("z").toDouble();
                    qreal const scItemZVal = scPopupItemTip ? scPopupItemTip->z() : -1.0;
                    qreal const tipZVal = sharedTip ? sharedTip->property("z").toDouble() : -1.0;
                    qreal const tipItemZVal = tipPopupItem ? tipPopupItem->z() : -1.0;
                    bool const sameOverlay = scPopupItemTip && tipPopupItem
                        && scPopupItemTip->parentItem() != nullptr
                        && scPopupItemTip->parentItem() == tipPopupItem->parentItem();
                    QImage const afterTipGrab = quickWin->grabWindow();
                    int overlapChanged = 0;
                    QRect overlapTipRect;
                    if (scPopupItemTip && tipSurfItem && !beforeTipGrab.isNull() && !afterTipGrab.isNull()) {
                        qreal const dpr = quickWin->devicePixelRatio();
                        QPointF const scTL = scPopupItemTip->mapToScene(QPointF(0, 0));
                        QRect const scPx(qRound(scTL.x() * dpr), qRound(scTL.y() * dpr),
                            qRound(scPopupItemTip->width() * dpr), qRound(scPopupItemTip->height() * dpr));
                        QPointF const tipTL = tipSurfItem->mapToScene(QPointF(0, 0));
                        QRect const tipPx(qRound(tipTL.x() * dpr), qRound(tipTL.y() * dpr),
                            qRound(tipSurfItem->width() * dpr), qRound(tipSurfItem->height() * dpr));
                        overlapTipRect = scPx.intersected(tipPx).intersected(afterTipGrab.rect());
                        for (int y = overlapTipRect.top(); y <= overlapTipRect.bottom(); ++y) {
                            for (int x = overlapTipRect.left(); x <= overlapTipRect.right(); ++x) {
                                QColor const c0 = beforeTipGrab.pixelColor(x, y);
                                QColor const c1 = afterTipGrab.pixelColor(x, y);
                                if (qAbs(c0.red() - c1.red()) + qAbs(c0.green() - c1.green()) + qAbs(c0.blue() - c1.blue()) >= 12)
                                    ++overlapChanged;
                            }
                        }
                    }
                    bool const step22TipOk = tipShown && sameOverlay
                        && tipBgItem && tipBgItem->objectName() == QStringLiteral("ravelToolTipBackground")
                        && tipZVal >= 2000000.0 && tipItemZVal >= 2000000.0
                        && tipZVal > scZVal && tipItemZVal > scItemZVal
                        && overlapTipRect.width() >= 20 && overlapTipRect.height() >= 15
                        && overlapChanged >= 150;
                    reportStep(QStringLiteral("22.site-controls-tooltip-z"), step22TipOk,
                        QStringLiteral("shown=%1 sameOverlay=%2 tipZ=%3/%4 scZ=%5/%6 overlap=%7x%8 changedPx=%9")
                            .arg(tipShown).arg(sameOverlay).arg(tipZVal).arg(tipItemZVal)
                            .arg(scZVal).arg(scItemZVal)
                            .arg(overlapTipRect.width()).arg(overlapTipRect.height()).arg(overlapChanged));
                    if (sharedTip)
                        QMetaObject::invokeMethod(sharedTip, "hide");
                    QMetaObject::invokeMethod(siteControls, "close");
                    waitMs(60);
                }

                // Steps 23-28 (RAV-133): Hosted flyout coordination inside Site Controls
                // (one open at a time, toggle on own row/arrow, outside click, Esc order,
                // keyboard open/close + focus return, and picking an option).
                {
                    auto clickScenePt = [&](QPointF const& scenePt) {
                        QPointF const globalPt = quickWin->mapToGlobal(scenePt);
                        QMouseEvent press(QEvent::MouseButtonPress, scenePt, globalPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent release(QEvent::MouseButtonRelease, scenePt, globalPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &press);
                        QCoreApplication::sendEvent(quickWin, &release);
                    };
                    auto clickVisual = [&](QQuickItem* item, qreal rx = 0.5, qreal ry = 0.5) {
                        if (!item)
                            return;
                        clickScenePt(item->mapToScene(QPointF(item->width() * rx, item->height() * ry)));
                    };
                    auto sendKey = [&](Qt::Key key) {
                        QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
                        QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &press);
                        QCoreApplication::sendEvent(quickWin, &release);
                    };
                    auto isPopupOpen = [](QObject* p) -> bool {
                        return p && p->property("visible").toBool() && p->property("isOpen").toBool();
                    };
                    auto isPopupClosed = [](QObject* p) -> bool {
                        return p && !p->property("visible").toBool() && !p->property("isOpen").toBool();
                    };
                    auto findFlyout = [&](QQuickItem* scContent, QString const& name) -> QObject* {
                        QObject* f = siteControls->findChild<QObject*>(name);
                        if (!f && scContent)
                            f = scContent->findChild<QObject*>(name);
                        if (!f)
                            f = rootWindow->findChild<QObject*>(name);
                        return f;
                    };
                    auto openScAtBottom = [&]() -> bool {
                        waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                        waitMs(260);
                        QMetaObject::invokeMethod(siteControls, "openNear",
                            Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, true));
                        bool const ok = waitUntil([&]() {
                            return siteControls->property("opened").toBool()
                                && siteControls->property("opacity").toDouble() > 0.95;
                        }, 1200);
                        waitMs(120);
                        return ok;
                    };

                    bool const prevPeekEnabled = config->peekEnabled();
                    config->setPeekEnabled(true);
                    tabMgr->activateTab(pageTabId);
                    waitUntil([&]() { return tabMgr->activeTabId() == pageTabId; }, 1500);
                    auto* dlGuard = Ravel::DownloadGuard::instance();
                    QString const dlSiteKey = dlGuard ? Ravel::DownloadGuard::siteKeyForUrl(pageUrl) : QString();
                    if (dlGuard && !dlSiteKey.isEmpty())
                        dlGuard->resetSitePermissions(dlSiteKey, false);
                    config->setPeekSiteOverrideForUrl(pageUrl, QStringLiteral("default"));

                    bool const scSubReady = openScAtBottom();
                    QQuickItem* scSubContent = popupItem(siteControls);
                    auto* downloadsRow = findVisual(scSubContent, QStringLiteral("siteControlRow_automaticDownloads"));
                    auto* downloadsBtn = findVisual(scSubContent, QStringLiteral("siteControlsDownloadsMenuButton"));
                    auto* peekLinksRow = findVisual(scSubContent, QStringLiteral("siteControlPeekLinksRow"));
                    auto* peekLinksBtn = findVisual(scSubContent, QStringLiteral("siteControlsPeekLinksMenuButton"));
                    auto* moreBtn = findVisual(scSubContent, QStringLiteral("siteControlsMoreButton"));
                    auto* statusPill = findVisual(scSubContent, QStringLiteral("siteControlsStatusPill"));
                    auto* downloadsFlyout = findFlyout(scSubContent, QStringLiteral("siteControlsDownloadsFlyout"));
                    auto* peekLinksFlyout = findFlyout(scSubContent, QStringLiteral("siteControlPeekLinksFlyout"));
                    auto* moreFlyout = findFlyout(scSubContent, QStringLiteral("siteControlsMoreFlyout"));
                    auto* sendToFlyoutSub = findFlyout(scSubContent, QStringLiteral("siteControlsSendToFlyout"));

                    // Step 23: One side menu open at a time
                    bool dlOnly = false, peekOnly = false, moreOnly = false;
                    if (scSubReady && downloadsBtn && peekLinksBtn && moreBtn
                        && downloadsFlyout && peekLinksFlyout && moreFlyout && sendToFlyoutSub) {
                        clickVisual(downloadsBtn);
                        dlOnly = waitUntil([&]() { return downloadsFlyout->property("opened").toBool(); }, 1000)
                            && isPopupOpen(downloadsFlyout)
                            && !peekLinksFlyout->property("visible").toBool()
                            && !moreFlyout->property("visible").toBool()
                            && !sendToFlyoutSub->property("visible").toBool();

                        clickVisual(peekLinksBtn);
                        peekOnly = waitUntil([&]() {
                                return peekLinksFlyout->property("opened").toBool()
                                    && !downloadsFlyout->property("visible").toBool();
                            }, 1000)
                            && isPopupOpen(peekLinksFlyout)
                            && isPopupClosed(downloadsFlyout)
                            && !moreFlyout->property("visible").toBool()
                            && siteControls->property("visible").toBool();

                        clickVisual(moreBtn);
                        moreOnly = waitUntil([&]() {
                                return moreFlyout->property("opened").toBool()
                                    && !peekLinksFlyout->property("visible").toBool();
                            }, 1000)
                            && isPopupOpen(moreFlyout)
                            && isPopupClosed(peekLinksFlyout)
                            && isPopupClosed(downloadsFlyout)
                            && siteControls->property("visible").toBool();
                    }
                    reportStep(QStringLiteral("23.submenu-one-at-a-time"),
                        dlOnly && peekOnly && moreOnly,
                        QStringLiteral("ready=%1 dl=%2 peek=%3 more=%4 dlVis=%5 peekVis=%6 moreVis=%7")
                            .arg(scSubReady).arg(dlOnly).arg(peekOnly).arg(moreOnly)
                            .arg(downloadsFlyout ? downloadsFlyout->property("visible").toBool() : false)
                            .arg(peekLinksFlyout ? peekLinksFlyout->property("visible").toBool() : false)
                            .arg(moreFlyout ? moreFlyout->property("visible").toBool() : false));

                    // Close any stacked menus before step 24 so a failing step 23 doesn't hide step 24.
                    auto forceCloseAllFlyouts = [&]() {
                        for (QObject* f : { downloadsFlyout, peekLinksFlyout, moreFlyout, sendToFlyoutSub }) {
                            if (f && f->property("visible").toBool())
                                QMetaObject::invokeMethod(f, "closeInternally");
                        }
                        waitMs(40);
                    };

                    // Step 24: Toggle on own arrow and own row body
                    bool tMore = false, tDlBtn = false, tDlRow = false, tPeekBtn = false;
                    if (scSubReady && downloadsRow && downloadsBtn && peekLinksBtn && moreBtn
                        && downloadsFlyout && peekLinksFlyout && moreFlyout) {
                        if (!moreFlyout->property("visible").toBool()) {
                            forceCloseAllFlyouts();
                            clickVisual(moreBtn);
                            waitUntil([&]() { return moreFlyout->property("opened").toBool(); }, 1000);
                        }
                        clickVisual(moreBtn);
                        tMore = waitUntil([&]() { return !moreFlyout->property("visible").toBool(); }, 1000);
                        waitMs(180);
                        tMore = tMore && isPopupClosed(moreFlyout) && siteControls->property("visible").toBool();

                        forceCloseAllFlyouts();
                        clickVisual(downloadsBtn);
                        waitUntil([&]() { return downloadsFlyout->property("opened").toBool(); }, 1000);
                        clickVisual(downloadsBtn);
                        tDlBtn = waitUntil([&]() { return !downloadsFlyout->property("visible").toBool(); }, 1000);
                        waitMs(180);
                        tDlBtn = tDlBtn && isPopupClosed(downloadsFlyout) && siteControls->property("visible").toBool();

                        forceCloseAllFlyouts();
                        clickVisual(downloadsRow, 0.25, 0.5);
                        waitUntil([&]() { return downloadsFlyout->property("opened").toBool(); }, 1000);
                        clickVisual(downloadsRow, 0.25, 0.5);
                        tDlRow = waitUntil([&]() { return !downloadsFlyout->property("visible").toBool(); }, 1000);
                        waitMs(180);
                        tDlRow = tDlRow && isPopupClosed(downloadsFlyout) && siteControls->property("visible").toBool();

                        forceCloseAllFlyouts();
                        clickVisual(peekLinksBtn);
                        waitUntil([&]() { return peekLinksFlyout->property("opened").toBool(); }, 1000);
                        clickVisual(peekLinksBtn);
                        tPeekBtn = waitUntil([&]() { return !peekLinksFlyout->property("visible").toBool(); }, 1000);
                        waitMs(180);
                        tPeekBtn = tPeekBtn && isPopupClosed(peekLinksFlyout) && siteControls->property("visible").toBool();
                    }
                    reportStep(QStringLiteral("24.submenu-toggle-own-arrow"),
                        tMore && tDlBtn && tDlRow && tPeekBtn,
                        QStringLiteral("more=%1 dlBtn=%2 dlRow=%3 peekBtn=%4")
                            .arg(tMore).arg(tDlBtn).arg(tDlRow).arg(tPeekBtn));

                    // Step 25: Outside click (inside card keeps card, page/sidebar closes both)
                    bool outInCard = false, outPage = false, outSidebar = false;
                    if (downloadsBtn && peekLinksBtn && statusPill && downloadsFlyout && peekLinksFlyout) {
                        forceCloseAllFlyouts();
                        if (!siteControls->property("visible").toBool())
                            openScAtBottom();
                        clickVisual(downloadsBtn);
                        waitUntil([&]() { return downloadsFlyout->property("opened").toBool(); }, 1000);
                        clickVisual(statusPill);
                        outInCard = waitUntil([&]() { return !downloadsFlyout->property("visible").toBool(); }, 1000)
                            && siteControls->property("visible").toBool();

                        forceCloseAllFlyouts();
                        clickVisual(downloadsBtn);
                        waitUntil([&]() { return downloadsFlyout->property("opened").toBool(); }, 1000);
                        QPointF const pagePt = webCanvas->mapToScene(QPointF(webCanvas->width() - 32.0, webCanvas->height() * 0.5));
                        clickScenePt(pagePt);
                        outPage = waitUntil([&]() {
                            return !downloadsFlyout->property("visible").toBool()
                                && !siteControls->property("visible").toBool();
                        }, 1000);

                        forceCloseAllFlyouts();
                        if (openScAtBottom()) {
                            clickVisual(peekLinksBtn);
                            waitUntil([&]() { return peekLinksFlyout->property("opened").toBool(); }, 1000);
                            QPointF const sbPt = sidebar->mapToScene(QPointF(16.0, sidebar->height() - 80.0));
                            clickScenePt(sbPt);
                            outSidebar = waitUntil([&]() {
                                return !peekLinksFlyout->property("visible").toBool()
                                    && !siteControls->property("visible").toBool();
                            }, 1000);
                        }
                    }
                    reportStep(QStringLiteral("25.submenu-outside-click"),
                        outInCard && outPage && outSidebar,
                        QStringLiteral("inCard=%1 page=%2 sidebar=%3")
                            .arg(outInCard).arg(outPage).arg(outSidebar));

                    // Step 26: Esc order (both handleEscapeAction shortcut path and direct Key_Escape)
                    bool escShortcut1 = false, escShortcut2 = false, escShortcutFocus = false;
                    bool escDirect1 = false, escDirect2 = false, escDirectFocus = false;
                    if (downloadsRow && downloadsBtn && peekLinksRow && peekLinksBtn && downloadsFlyout && peekLinksFlyout) {
                        forceCloseAllFlyouts();
                        if (openScAtBottom()) {
                            clickVisual(downloadsBtn);
                            waitUntil([&]() { return downloadsFlyout->property("opened").toBool(); }, 1000);
                            QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                            escShortcut1 = waitUntil([&]() {
                                return isPopupClosed(downloadsFlyout) && siteControls->property("visible").toBool();
                            }, 1000);
                            escShortcutFocus = downloadsRow->hasActiveFocus();
                            QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                            escShortcut2 = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                        }

                        forceCloseAllFlyouts();
                        if (openScAtBottom()) {
                            clickVisual(peekLinksBtn);
                            waitUntil([&]() { return peekLinksFlyout->property("opened").toBool(); }, 1000);
                            sendKey(Qt::Key_Escape);
                            escDirect1 = waitUntil([&]() {
                                return isPopupClosed(peekLinksFlyout) && siteControls->property("visible").toBool();
                            }, 1000);
                            escDirectFocus = peekLinksRow->hasActiveFocus();
                            sendKey(Qt::Key_Escape);
                            escDirect2 = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                        }
                    }
                    reportStep(QStringLiteral("26.submenu-esc-order"),
                        escShortcut1 && escShortcutFocus && escShortcut2
                            && escDirect1 && escDirectFocus && escDirect2,
                        QStringLiteral("shortcut=%1/focus=%2/card=%3 direct=%4/focus=%5/card=%6")
                            .arg(escShortcut1).arg(escShortcutFocus).arg(escShortcut2)
                            .arg(escDirect1).arg(escDirectFocus).arg(escDirect2));

                    // Step 27: Keyboard open (Right / Enter) and close (Left / Esc) with focus return
                    bool kbDlFocus0 = false, kbDlRight = false, kbDlLeft = false, kbDlLeftFocus = false;
                    bool kbDlEnter = false, kbDlEsc = false, kbDlEscFocus = false;
                    bool kbPeekRight = false, kbPeekLeft = false, kbPeekLeftFocus = false;
                    if (downloadsRow && peekLinksRow && downloadsFlyout && peekLinksFlyout) {
                        forceCloseAllFlyouts();
                        if (openScAtBottom()) {
                            downloadsRow->forceActiveFocus();
                            waitMs(30);
                            kbDlFocus0 = downloadsRow->hasActiveFocus();
                            sendKey(Qt::Key_Right);
                            kbDlRight = waitUntil([&]() {
                                return downloadsFlyout->property("opened").toBool()
                                    && downloadsFlyout->property("isOpen").toBool();
                            }, 1000) && !downloadsRow->hasActiveFocus();
                            sendKey(Qt::Key_Left);
                            kbDlLeft = waitUntil([&]() { return !downloadsFlyout->property("visible").toBool(); }, 1000)
                                && siteControls->property("visible").toBool();
                            kbDlLeftFocus = downloadsRow->hasActiveFocus();

                            sendKey(Qt::Key_Return);
                            kbDlEnter = waitUntil([&]() {
                                return downloadsFlyout->property("opened").toBool()
                                    && downloadsFlyout->property("isOpen").toBool();
                            }, 1000);
                            sendKey(Qt::Key_Escape);
                            kbDlEsc = waitUntil([&]() { return !downloadsFlyout->property("visible").toBool(); }, 1000)
                                && siteControls->property("visible").toBool();
                            kbDlEscFocus = downloadsRow->hasActiveFocus();

                            peekLinksRow->forceActiveFocus();
                            waitMs(30);
                            sendKey(Qt::Key_Right);
                            kbPeekRight = waitUntil([&]() {
                                return peekLinksFlyout->property("opened").toBool()
                                    && peekLinksFlyout->property("isOpen").toBool();
                            }, 1000);
                            sendKey(Qt::Key_Left);
                            kbPeekLeft = waitUntil([&]() { return !peekLinksFlyout->property("visible").toBool(); }, 1000)
                                && siteControls->property("visible").toBool();
                            kbPeekLeftFocus = peekLinksRow->hasActiveFocus();
                        }
                    }
                    reportStep(QStringLiteral("27.submenu-keyboard-nav"),
                        kbDlFocus0 && kbDlRight && kbDlLeft && kbDlLeftFocus
                            && kbDlEnter && kbDlEsc && kbDlEscFocus
                            && kbPeekRight && kbPeekLeft && kbPeekLeftFocus,
                        QStringLiteral("dlF0=%1 dlR=%2 dlL=%3/f=%4 dlEnt=%5 dlEsc=%6/f=%7 pkR=%8 pkL=%9/f=%10")
                            .arg(kbDlFocus0).arg(kbDlRight).arg(kbDlLeft).arg(kbDlLeftFocus)
                            .arg(kbDlEnter).arg(kbDlEsc).arg(kbDlEscFocus)
                            .arg(kbPeekRight).arg(kbPeekLeft).arg(kbPeekLeftFocus));

                    // Step 28: Picking an option applies it and closes the side menu (card stays open)
                    bool pickDl = false, pickPeek = false;
                    if (downloadsRow && downloadsBtn && peekLinksRow && peekLinksBtn && downloadsFlyout && peekLinksFlyout) {
                        forceCloseAllFlyouts();
                        if (!siteControls->property("visible").toBool())
                            openScAtBottom();
                        clickVisual(downloadsBtn);
                        waitUntil([&]() { return downloadsFlyout->property("opened").toBool(); }, 1000);
                        QVariant allowVar;
                        QMetaObject::invokeMethod(downloadsFlyout, "findRowById",
                            Q_RETURN_ARG(QVariant, allowVar), Q_ARG(QVariant, QStringLiteral("allow")));
                        if (auto* allowRow = qobject_cast<QQuickItem*>(allowVar.value<QObject*>())) {
                            clickVisual(allowRow);
                            pickDl = waitUntil([&]() {
                                return !downloadsFlyout->property("visible").toBool()
                                    && downloadsRow->property("subtitle").toString() == QStringLiteral("Allowed");
                            }, 1000)
                                && siteControls->property("visible").toBool()
                                && dlGuard && dlGuard->sitePermission(dlSiteKey, false) == QStringLiteral("allow");
                        }

                        forceCloseAllFlyouts();
                        clickVisual(peekLinksBtn);
                        waitUntil([&]() { return peekLinksFlyout->property("opened").toBool(); }, 1000);
                        QVariant peekVar;
                        QMetaObject::invokeMethod(peekLinksFlyout, "findRowById",
                            Q_RETURN_ARG(QVariant, peekVar), Q_ARG(QVariant, QStringLiteral("peek")));
                        if (auto* peekRow = qobject_cast<QQuickItem*>(peekVar.value<QObject*>())) {
                            clickVisual(peekRow);
                            pickPeek = waitUntil([&]() {
                                return !peekLinksFlyout->property("visible").toBool()
                                    && peekLinksRow->property("subtitle").toString() == QStringLiteral("Mini Ravel");
                            }, 1000)
                                && siteControls->property("visible").toBool()
                                && config->peekSiteOverrideForUrl(pageUrl) == QStringLiteral("peek");
                        }
                    }
                    reportStep(QStringLiteral("28.submenu-pick-option"),
                        pickDl && pickPeek,
                        QStringLiteral("dl=%1 peek=%2").arg(pickDl).arg(pickPeek));

                    // Clean up state
                    if (dlGuard && !dlSiteKey.isEmpty())
                        dlGuard->resetSitePermissions(dlSiteKey, false);
                    config->setPeekSiteOverrideForUrl(pageUrl, QStringLiteral("default"));
                    config->setPeekEnabled(prevPeekEnabled);
                    forceCloseAllFlyouts();
                    QMetaObject::invokeMethod(siteControls, "close");
                    waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                }

                // Step 29: RAV-580 H9 (ToastBanner keyboard & Escape a11y) & H10 (isRowHovered duck-type)
                {
                    auto* toast = quickWin ? findVisualItem(quickWin->contentItem(), QStringLiteral("actionToastBanner")) : nullptr;
                    bool toastPrimaryKb = false;
                    bool toastCloseKb = false;
                    bool toastEscDismiss = false;
                    if (toast) {
                        auto* primaryBtn = findVisualItem(toast, QStringLiteral("toastPrimaryActionButton"));
                        auto* closeBtn = findVisualItem(toast, QStringLiteral("chromeToastCloseButton"));
                        QMetaObject::invokeMethod(toast, "showToast",
                            Q_ARG(QVariant, QStringLiteral("Three picks ready")),
                            Q_ARG(QVariant, true),
                            Q_ARG(QVariant, QStringLiteral("Show")),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, QStringLiteral("sparkle")),
                            Q_ARG(QVariant, 8000));
                        waitUntil([&]() { return toast->property("showing").toBool(); }, 500);
                        bool const focusable = primaryBtn && primaryBtn->property("activeFocusOnTab").toBool()
                            && closeBtn && closeBtn->property("activeFocusOnTab").toBool();
                        if (primaryBtn) {
                            primaryBtn->forceActiveFocus();
                            waitMs(30);
                            QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                            QKeyEvent release(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
                            QCoreApplication::sendEvent(rootWindow, &press);
                            QCoreApplication::sendEvent(rootWindow, &release);
                            toastPrimaryKb = focusable && waitUntil([&]() { return !toast->property("showing").toBool(); }, 500);
                        }

                        QMetaObject::invokeMethod(toast, "showToast",
                            Q_ARG(QVariant, QStringLiteral("Three picks ready")),
                            Q_ARG(QVariant, true),
                            Q_ARG(QVariant, QStringLiteral("Show")),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, QStringLiteral("sparkle")),
                            Q_ARG(QVariant, 8000));
                        waitUntil([&]() { return toast->property("showing").toBool(); }, 500);
                        if (closeBtn) {
                            closeBtn->forceActiveFocus();
                            waitMs(30);
                            QKeyEvent press(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
                            QKeyEvent release(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
                            QCoreApplication::sendEvent(rootWindow, &press);
                            QCoreApplication::sendEvent(rootWindow, &release);
                            toastCloseKb = waitUntil([&]() { return !toast->property("showing").toBool(); }, 500);
                        }

                        tabMgr->focusActiveWebView();
                        waitMs(20);
                        QMetaObject::invokeMethod(toast, "showToast",
                            Q_ARG(QVariant, QStringLiteral("Three picks ready")),
                            Q_ARG(QVariant, true),
                            Q_ARG(QVariant, QStringLiteral("Show")),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, QStringLiteral("sparkle")),
                            Q_ARG(QVariant, 8000));
                        waitUntil([&]() { return toast->property("showing").toBool(); }, 500);
                        // Blocker 1 regression: while a foreground overlay (tabHoverCard) is open,
                        // Main.qml hasEscapeAction() must NOT swallow Escape for the background toast.
                        bool escYieldsToOverlay = false;
                        if (tabHoverCard && row1) {
                            QMetaObject::invokeMethod(tabHoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(row1)));
                            waitUntil([&]() { return tabHoverCard->property("visible").toBool(); }, 500);
                            QVariant hasEscOverlay;
                            QMetaObject::invokeMethod(rootWindow, "hasEscapeAction", Q_RETURN_ARG(QVariant, hasEscOverlay));
                            bool focusInToastAllowsEsc = false;
                            if (primaryBtn) {
                                primaryBtn->forceActiveFocus();
                                waitMs(20);
                                QVariant hasEscToastFocused;
                                QMetaObject::invokeMethod(rootWindow, "hasEscapeAction", Q_RETURN_ARG(QVariant, hasEscToastFocused));
                                focusInToastAllowsEsc = hasEscToastFocused.toBool();
                                tabMgr->focusActiveWebView();
                                waitMs(20);
                            }
                            escYieldsToOverlay = !hasEscOverlay.toBool() && focusInToastAllowsEsc && toast->property("showing").toBool();
                            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
                            waitUntil([&]() { return !tabHoverCard->property("visible").toBool(); }, 500);
                        }
                        QVariant hasEscVar;
                        QMetaObject::invokeMethod(rootWindow, "hasEscapeAction", Q_RETURN_ARG(QVariant, hasEscVar));
                        QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                        toastEscDismiss = escYieldsToOverlay && hasEscVar.toBool()
                            && waitUntil([&]() { return !toast->property("showing").toBool(); }, 500);
                    }

                    // H10: tabHoverCard.isRowHovered works for both rowHovered (TabRow) and isHovered (EssentialTile)
                    bool hoverHelperOk = false;
                    if (tabHoverCard) {
                        QVariantMap rowLike { { QStringLiteral("rowHovered"), true } };
                        QVariantMap tileLike { { QStringLiteral("isHovered"), true } };
                        QVariantMap neither { { QStringLiteral("rowHovered"), false }, { QStringLiteral("isHovered"), false } };
                        QVariant r1, r2, r3;
                        QMetaObject::invokeMethod(tabHoverCard, "isRowHovered", Q_RETURN_ARG(QVariant, r1), Q_ARG(QVariant, QVariant(rowLike)));
                        QMetaObject::invokeMethod(tabHoverCard, "isRowHovered", Q_RETURN_ARG(QVariant, r2), Q_ARG(QVariant, QVariant(tileLike)));
                        QMetaObject::invokeMethod(tabHoverCard, "isRowHovered", Q_RETURN_ARG(QVariant, r3), Q_ARG(QVariant, QVariant(neither)));
                        hoverHelperOk = r1.toBool() && r2.toBool() && !r3.toBool();
                    }
                    reportStep(QStringLiteral("29.rav580-toast-a11y-and-hover-helper"),
                        toastPrimaryKb && toastCloseKb && toastEscDismiss && hoverHelperOk,
                        QStringLiteral("primaryKb=%1 closeKb=%2 esc=%3 hoverHelper=%4")
                            .arg(toastPrimaryKb).arg(toastCloseKb).arg(toastEscDismiss).arg(hoverHelperOk));
                }

                // Step 30: Hygiene (0 QML warnings + sandboxed config only + styled tooltip host active)
                boostsMgr->clearTestingOverrides();
                actionsMgr->clearTestingOverrides();
                bool const tooltipHostActive = rootWindow->findChild<QObject*>(QStringLiteral("ravelToolTipHost")) != nullptr;
                bool const step30Ok = qmlWarnings.isEmpty()
                    && config->configFilePath().startsWith(sandboxRoot)
                    && tooltipHostActive;
                reportStep(QStringLiteral("30.hygiene-warnings-sandbox"), step30Ok,
                    QStringLiteral("warnings=%1 tooltipHost=%2 cfg='%3'")
                        .arg(qmlWarnings.size())
                        .arg(tooltipHostActive)
                        .arg(config->configFilePath()));

                if (popFailures > 0) {
                    std::cerr << "ravel-shell: verify-popouts FAILED (" << popFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-popouts OK (30/30 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
