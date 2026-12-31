#include "automation/AuthReadPolicy.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/SidebarListModel.h"
#include "model/TabManager.h"
#include "lifecycle/TabMemorySampler.h"
#include "palette/PaletteProvider.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <QAccessible>
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QList>
#include <QMessageLogContext>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringLiteral>
#include <QStyleHints>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>
#include <iostream>

namespace Ravel {

// End-to-end RAV-47 offscreen Space Organizer & cross-Space move gate (`--verify-space-organizer`):
bool runVerifySpaceOrganizer(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto const& verifySandboxSessionPath = ctx.verifySandboxSessionPath;
        auto* rootWindow = engine.rootObjects().first();
                int soFailures = 0;
                static int soQtWarnings = 0;
                static int soBindingLoops = 0;
                soQtWarnings = 0;
                soBindingLoops = 0;
                static QtMessageHandler prevSoHandler = nullptr;
                prevSoHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (msg.contains(QStringLiteral("Binding loop detected")))
                        ++soBindingLoops;
                    if (msg.contains(QStringLiteral("Binding loop detected"))
                        || msg.contains(QStringLiteral("TypeError"))
                        || msg.contains(QStringLiteral("ReferenceError"))
                        || (type == QtWarningMsg && msg.contains(QStringLiteral(".qml")))) {
                        ++soQtWarnings;
                    }
                    if (prevSoHandler)
                        prevSoHandler(type, ctx, msg);
                });

                int soChecks = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    ++soChecks;
                    reportVerifyStep("verify-space-organizer", name, ok, detail, soFailures);
                };
                auto waitMs = [](int ms) { verifyWaitMs(ms, 8, 16); };
                auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
                    return verifyWaitUntil(pred, timeoutMs, 10, 20);
                };

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* sidebar = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                auto* sidebarList = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                auto* spaceSwitcher = rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceSwitcher"));
                auto* actionToast = rootWindow->findChild<QQuickItem*>(QStringLiteral("actionToastBanner"));
                auto* confirmCard = rootWindow->findChild<QObject*>(QStringLiteral("spaceMoveConfirmCard"));
                auto* tabContextMenu = sidebarList ? sidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu")) : nullptr;

                if (!quickWin || !tabMgr || !sidebar || !sidebarList || !spaceSwitcher || !actionToast || !confirmCard || !tabContextMenu) {
                    qInstallMessageHandler(prevSoHandler);
                    std::cerr << "ravel-shell: verify-space-organizer FAILED: missing core shell components\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    qInstallMessageHandler(prevSoHandler);
                    std::cerr << "ravel-shell: verify-space-organizer FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->setAutoSaveEnabled(false);

                auto dotCenterGlobal = [&](QString const& wsId) -> QPointF {
                    QVariant itemVar;
                    QMetaObject::invokeMethod(spaceSwitcher, "dotItemFor", Q_RETURN_ARG(QVariant, itemVar), Q_ARG(QVariant, wsId));
                    auto* dotItem = qobject_cast<QQuickItem*>(itemVar.value<QObject*>());
                    if (!dotItem)
                        return QPointF(-100, -100);
                    return dotItem->mapToGlobal(QPointF(dotItem->width() * 0.5, dotItem->height() * 0.5));
                };

                auto readCookiesViaJs = [&](int tid) -> QString {
                    auto* v = tabMgr->webViewForTab(tid);
                    if (!v)
                        return {};
                    bool done = false;
                    QString out;
                    v->evaluateJavaScript(QStringLiteral("document.cookie || ''"), [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 5000);
                    return out;
                };

                auto waitTabLoadedUrl = [&](int tid, QString const& needle) -> bool {
                    return waitUntil([&]() {
                        auto const* e = tabMgr->tabById(tid);
                        return e && e->isLoaded && !e->isLoading && e->url.contains(needle);
                    }, 10000);
                };

                // Check A: With 1 Space, tab context menu has no move-space item; dots report no drop target.
                QString const personalWs = QStringLiteral("default");
                int const pTabA = tabMgr->createTab(QStringLiteral("https://personal-a.example.com"), true);
                waitMs(60);
                QMetaObject::invokeMethod(sidebarList, "openTabContextMenu",
                    Q_ARG(QVariant, pTabA), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                QCoreApplication::processEvents();
                QVariantList const menuItems1 = tabContextMenu->property("menuItems").toList();
                bool hasMoveInSingleSpace = false;
                for (QVariant const& itemVar : menuItems1) {
                    if (itemVar.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("move-space"))
                        hasMoveInSingleSpace = true;
                }
                QMetaObject::invokeMethod(tabContextMenu, "close");
                QPointF const personalDotCenter = dotCenterGlobal(personalWs);
                QVariant hitSingle;
                QMetaObject::invokeMethod(spaceSwitcher, "hitTestDot", Q_RETURN_ARG(QVariant, hitSingle),
                    Q_ARG(QVariant, personalDotCenter.x()), Q_ARG(QVariant, personalDotCenter.y()));
                bool const checkA = !hasMoveInSingleSpace && hitSingle.toMap().value(QStringLiteral("workspaceId")).toString().isEmpty();
                reportStep(QStringLiteral("A.single-space-hides-move"), checkA,
                    QStringLiteral("hasMove=%1 hitWs='%2'")
                        .arg(hasMoveInSingleSpace)
                        .arg(hitSingle.toMap().value(QStringLiteral("workspaceId")).toString()));

                // Check B: 3 Spaces (Personal, Work, Research=sandboxed) + Automation Space.
                QString const workWs = tabMgr->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
                QString const researchWs = tabMgr->createWorkspace(QStringLiteral("Research"), QString(), QColor(QStringLiteral("#F7768E")));
                config->setSpaceLoginsMode(researchWs, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QString const autoWs = tabMgr->ensureAutomationSpace();
                waitMs(80);
                QVariantList const destsB = tabMgr->moveDestinationsFor(QStringLiteral("tab"), QString::number(pTabA));
                bool sawWorkB = false, sawResearchSbB = false, sawPersonalOrAutoB = false;
                for (QVariant const& dv : destsB) {
                    QVariantMap const dm = dv.toMap();
                    QString const wid = dm.value(QStringLiteral("workspaceId")).toString();
                    if (wid == workWs && !dm.value(QStringLiteral("isSandboxed")).toBool())
                        sawWorkB = true;
                    else if (wid == researchWs && dm.value(QStringLiteral("isSandboxed")).toBool())
                        sawResearchSbB = true;
                    else if (wid == personalWs || wid == autoWs)
                        sawPersonalOrAutoB = true;
                }
                bool const checkB = (destsB.size() == 2) && sawWorkB && sawResearchSbB && !sawPersonalOrAutoB;
                reportStep(QStringLiteral("B.move-destinations-filter"), checkB,
                    QStringLiteral("count=%1 work=%2 researchSb=%3 bad=%4").arg(destsB.size()).arg(sawWorkB).arg(sawResearchSbB).arg(sawPersonalOrAutoB));

                // Check C: Menu move Personal->Work via requestMove; toast visible with Undo; Undo restores row index.
                int const pTabC = tabMgr->createTab(QStringLiteral("https://personal-c.example.com"), false);
                waitMs(40);
                int const rowBeforeC = tabMgr->indexOfTab(pTabC);
                QMetaObject::invokeMethod(sidebarList, "requestMove",
                    Q_ARG(QVariant, QStringLiteral("tab")),
                    Q_ARG(QVariant, QString::number(pTabC)),
                    Q_ARG(QVariant, workWs),
                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))),
                    Q_ARG(QVariant, QVariantMap {}));
                waitMs(60);
                bool const movedC = tabMgr->tabById(pTabC)->workspaceId == workWs;
                bool const toastVisibleC = actionToast->property("showing").toBool()
                    && actionToast->property("primaryActionLabel").toString() == QStringLiteral("Undo");
                QMetaObject::invokeMethod(actionToast, "primaryActionClicked");
                waitMs(40);
                bool const undoneC = tabMgr->tabById(pTabC)->workspaceId == personalWs
                    && tabMgr->indexOfTab(pTabC) == rowBeforeC;
                reportStep(QStringLiteral("C.menu-move-toast-undo"), movedC && toastVisibleC && undoneC,
                    QStringLiteral("moved=%1 toast=%2 undone=%3").arg(movedC).arg(toastVisibleC).arg(undoneC));

                auto startSidebarDrag = [&](int tabId, QString const& label, QPointF const& pt,
                                            bool pinned = false, QString const& kind = QStringLiteral("row"), int essIndex = -1) {
                    QMetaObject::invokeMethod(sidebar, "beginDrag",
                        Q_ARG(QVariant, kind), Q_ARG(QVariant, essIndex), Q_ARG(QVariant, tabId),
                        Q_ARG(QVariant, pinned), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, label), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, pt.x()), Q_ARG(QVariant, pt.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, pt.x()), Q_ARG(QVariant, pt.y()));
                };

                // Check D: Dot drag onto Work dot -> accept, activeWorkspace stays Personal after 600ms hover (no spring-load), drop moves tab without switching.
                QPointF const workDotCenter = dotCenterGlobal(workWs);
                startSidebarDrag(pTabC, QStringLiteral("Personal C"), workDotCenter);
                waitMs(620);
                bool const dotAcceptD = spaceSwitcher->property("dropTargetWorkspaceId").toString() == workWs
                    && spaceSwitcher->property("dropState").toString() == QStringLiteral("accept")
                    && tabMgr->activeWorkspaceId() == personalWs;
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                waitMs(60);
                bool const dotDroppedD = tabMgr->tabById(pTabC)->workspaceId == workWs
                    && tabMgr->activeWorkspaceId() == personalWs;
                reportStep(QStringLiteral("D.dot-drag-accept-no-springload"), dotAcceptD && dotDroppedD,
                    QStringLiteral("accept600ms=%1 dropped=%2 activeWs='%3'").arg(dotAcceptD).arg(dotDroppedD).arg(tabMgr->activeWorkspaceId()));

                // Check E: Drag over active Space's dot -> no target; dropping is a no-op.
                int const pTabE = tabMgr->createTab(QStringLiteral("https://personal-e.example.com"), false);
                waitMs(40);
                QPointF const activeDotCenter = dotCenterGlobal(personalWs);
                startSidebarDrag(pTabE, QStringLiteral("Personal E"), activeDotCenter);
                bool const activeNoTarget = spaceSwitcher->property("dropTargetWorkspaceId").toString().isEmpty();
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, activeDotCenter.x()), Q_ARG(QVariant, activeDotCenter.y()));
                bool const stayedE = tabMgr->tabById(pTabE)->workspaceId == personalWs;
                reportStep(QStringLiteral("E.active-dot-noop"), activeNoTarget && stayedE,
                    QStringLiteral("noTarget=%1 stayed=%2").arg(activeNoTarget).arg(stayedE));

                // Check F: Folder header drag (grid, collapsed) onto Work dot -> folder + tabs in Work, grid & collapsed preserved.
                QString const gridFolder = tabMgr->createGroup(QStringLiteral("GridPack"), true, QColor(QStringLiteral("#7AA2F7")));
                tabMgr->setGroupViewMode(gridFolder, QStringLiteral("grid"));
                int const gf1 = tabMgr->createTabInGroup(gridFolder, QStringLiteral("https://gf1.example.com"), false);
                int const gf2 = tabMgr->createTabInGroup(gridFolder, QStringLiteral("https://gf2.example.com"), false);
                tabMgr->setGroupExpanded(gridFolder, false);
                waitMs(60);
                QMetaObject::invokeMethod(sidebar, "beginGroupDrag",
                    Q_ARG(QVariant, QStringLiteral("main")), Q_ARG(QVariant, gridFolder),
                    Q_ARG(QVariant, true), Q_ARG(QVariant, QStringLiteral("GridPack")),
                    Q_ARG(QVariant, QColor(QStringLiteral("#7AA2F7"))), Q_ARG(QVariant, 2),
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                waitMs(60);
                auto const* movedGrpF = tabMgr->groupById(gridFolder);
                bool const checkF = movedGrpF != nullptr
                    && movedGrpF->workspaceId == workWs
                    && movedGrpF->viewMode == QStringLiteral("grid")
                    && !movedGrpF->isExpanded
                    && tabMgr->tabById(gf1)->workspaceId == workWs
                    && tabMgr->tabById(gf2)->workspaceId == workWs;
                reportStep(QStringLiteral("F.folder-dot-drag-preserves-grid-collapsed"), checkF,
                    QStringLiteral("ws='%1' mode='%2' exp=%3")
                        .arg(movedGrpF ? movedGrpF->workspaceId : QString())
                        .arg(movedGrpF ? movedGrpF->viewMode : QString())
                        .arg(movedGrpF ? movedGrpF->isExpanded : true));

                // Check G: Sandbox boundary e2e (cookie isolation + zero auto-replay + reverse direction).
                int const cookieTab = tabMgr->createTab(baseUrl + QStringLiteral("/set-cookie?val=shared"), true);
                bool const setSharedOk = waitTabLoadedUrl(cookieTab, QStringLiteral("/set-cookie"));
                tabMgr->navigateActive(baseUrl + QStringLiteral("/echo-cookie"));
                bool const echoSharedOk = waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const sharedCookies = readCookiesViaJs(cookieTab);
                bool const hadSharedCookie = setSharedOk && echoSharedOk && sharedCookies.contains(QStringLiteral("ravel42=shared"));

                QPointF const researchDotCenter = dotCenterGlobal(researchWs);
                startSidebarDrag(cookieTab, QStringLiteral("Echo Cookie"), researchDotCenter);
                bool const dotConfirmState = spaceSwitcher->property("dropState").toString() == QStringLiteral("confirm");
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, researchDotCenter.x()), Q_ARG(QVariant, researchDotCenter.y()));
                waitMs(60);
                bool const cardOpenedNoMut = confirmCard->property("visible").toBool()
                    && tabMgr->tabById(cookieTab)->workspaceId == personalWs;

                QMetaObject::invokeMethod(confirmCard, "confirmMove");
                QCoreApplication::processEvents();
                auto* cookieView = tabMgr->webViewForTab(cookieTab);
                bool const unloadedImmediately = tabMgr->tabById(cookieTab)->workspaceId == researchWs
                    && !tabMgr->tabById(cookieTab)->isLoaded
                    && (!cookieView || !cookieView->hasLivePageView());
                quint64 const navGenAfterConfirm = cookieView ? cookieView->navigationGeneration() : 0;
                waitMs(1050);
                cookieView = tabMgr->webViewForTab(cookieTab);
                bool const unloadedNoReplay = unloadedImmediately
                    && !tabMgr->tabById(cookieTab)->isLoaded
                    && (!cookieView || (!cookieView->hasLivePageView() && cookieView->navigationGeneration() == navGenAfterConfirm));

                tabMgr->openTabInSpace(cookieTab);
                bool const wokeInResearch = waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const researchCookies = readCookiesViaJs(cookieTab);
                bool const noSharedLeak = wokeInResearch && !researchCookies.contains(QStringLiteral("ravel42=shared"));

                // Reverse direction: set sandbox cookie in Research -> move to Personal -> reopen -> no sandbox cookie.
                tabMgr->navigateActive(baseUrl + QStringLiteral("/set-cookie?val=sandbox"));
                waitTabLoadedUrl(cookieTab, QStringLiteral("val=sandbox"));
                tabMgr->navigateActive(baseUrl + QStringLiteral("/echo-cookie"));
                waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const sbSetCookies = readCookiesViaJs(cookieTab);
                bool const hadSandboxCookie = sbSetCookies.contains(QStringLiteral("ravel42=sandbox"));
                QVariantMap const revMove = tabMgr->moveTabToWorkspace(cookieTab, personalWs, { { QStringLiteral("confirmBoundary"), true } });
                waitMs(60);
                tabMgr->openTabInSpace(cookieTab);
                bool const wokeInPersonal = waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const personalCookiesAfter = readCookiesViaJs(cookieTab);
                bool const noSandboxLeak = revMove.value(QStringLiteral("ok")).toBool()
                    && hadSandboxCookie && wokeInPersonal
                    && !personalCookiesAfter.contains(QStringLiteral("sandbox"));

                bool const checkG = hadSharedCookie && dotConfirmState && cardOpenedNoMut
                    && unloadedNoReplay && noSharedLeak && noSandboxLeak;
                reportStep(QStringLiteral("G.sandbox-boundary-e2e"), checkG,
                    QStringLiteral("hadShared=%1 dotConfirm=%2 cardNoMut=%3 noReplay=%4 noSharedLeak=%5 noSandboxLeak=%6")
                        .arg(hadSharedCookie).arg(dotConfirmState).arg(cardOpenedNoMut)
                        .arg(unloadedNoReplay).arg(noSharedLeak).arg(noSandboxLeak));

                // Check H: Assistant-active tab dropped on a dot is blocked, produces toast, does not move.
                config->setAutomationEnabled(true);
                int const agentTabH = tabMgr->createTab(QStringLiteral("https://agent-h.example.com"), false);
                tabMgr->setTabAgentActive(agentTabH, true);
                waitMs(40);
                startSidebarDrag(agentTabH, QStringLiteral("Agent H"), workDotCenter);
                bool const blockedStateH = spaceSwitcher->property("dropState").toString() == QStringLiteral("blocked");
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                waitMs(40);
                bool const checkH = blockedStateH
                    && actionToast->property("showing").toBool()
                    && tabMgr->tabById(agentTabH)->workspaceId == personalWs;
                tabMgr->setTabAgentActive(agentTabH, false);
                config->setAutomationEnabled(false);
                reportStep(QStringLiteral("H.assistant-active-dot-blocked"), checkH,
                    QStringLiteral("blocked=%1 toast=%2 ws='%3'")
                        .arg(blockedStateH)
                        .arg(actionToast->property("showing").toBool())
                        .arg(tabMgr->tabById(agentTabH)->workspaceId));

                // RAV-492. Include a real, visible Automation Space for the board tests.
                config->setAutomationEnabled(true);
                config->setAutomationSpaceEnabled(true);
                auto sendSceneMouse = [&](QEvent::Type type, QPointF const& scenePt, Qt::MouseButton btn, Qt::MouseButtons btns) {
                    QMouseEvent ev(type, scenePt, quickWin->mapToGlobal(scenePt), btn, btns, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &ev);
                };

                auto* chromeHost = rootWindow->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                if (chromeHost)
                    quickWin->resize(1280, 800);
                waitMs(60);

                // Check I: Closed baseline (no spaceOrganizerBoard, baseline SidebarListModel count & canvas geometry)
                auto* colBeforeI = rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerBoard"));
                int const baselineListModelCount = static_cast<int>(rootWindow->findChildren<Ravel::SidebarListModel*>().size());
                double const baseCanvasX = chromeHost ? chromeHost->property("canvasTargetX").toDouble() : -1.0;
                double const baseCanvasW = chromeHost ? chromeHost->property("canvasTargetWidth").toDouble() : -1.0;
                bool const checkI = chromeHost != nullptr && webCanvas != nullptr && colBeforeI == nullptr
                    && baselineListModelCount >= 1 && baseCanvasX > 0 && baseCanvasW > 0;
                reportStep(QStringLiteral("I.closed-baseline-zero-overhead"), checkI,
                    QStringLiteral("col=%1 models=%2 canvasX=%3 canvasW=%4")
                        .arg(colBeforeI != nullptr).arg(baselineListModelCount).arg(baseCanvasX).arg(baseCanvasW));

                // Opening the board must not move the canvas by a single pixel.
                QVariantMap const palExecJ = Ravel::PaletteProvider::instance()->execute(QStringLiteral("action:organize-spaces"));
                waitMs(180);
                auto* board = rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerBoard"));
                auto cardFor = [&](QString const& ws) -> QQuickItem* {
                    QVariant card;
                    if (board)
                        QMetaObject::invokeMethod(board, "cardFor", Q_RETURN_ARG(QVariant, card), Q_ARG(QVariant, ws));
                    return qobject_cast<QQuickItem*>(card.value<QObject*>());
                };
                auto listFor = [&](QString const& ws) -> QQuickItem* {
                    auto* card = cardFor(ws);
                    return card ? card->findChild<QQuickItem*>(QStringLiteral("organizerList_") + ws) : nullptr;
                };
                auto* orgList = listFor(workWs);
                auto fitsCanvas = [&]() {
                    return webCanvas && board && board->mapRectToScene(board->boundingRect()) == webCanvas->mapRectToScene(webCanvas->boundingRect());
                };
                bool const checkJ = palExecJ.value(QStringLiteral("ok")).toBool() && fitsCanvas()
                    && orgList && !cardFor(personalWs) && cardFor(researchWs) && cardFor(autoWs)
                    && board->property("cardCount").toInt() == 3
                    && std::abs(webCanvas->x() - baseCanvasX) < 0.5 && std::abs(webCanvas->width() - baseCanvasW) < 0.5
                    && board->mapToScene({}).x() >= sidebar->mapToScene({ sidebar->width(), 0 }).x();
                reportStep(QStringLiteral("J.palette-opens-board-over-canvas"), checkJ,
                    QStringLiteral("board=%1 fits=%2 list=%3").arg(board != nullptr).arg(fitsCanvas()).arg(orgList != nullptr));
                if (!board || !orgList) {
                    qInstallMessageHandler(prevSoHandler);
                    QCoreApplication::exit(1);
                    return;
                }
                auto* filter = board->findChild<QQuickItem*>(QStringLiteral("organizerFilter"));
                if (filter)
                    filter->setProperty("text", QStringLiteral("GF1.example"));
                waitMs(250);
                QVariant match;
                QMetaObject::invokeMethod(orgList, "rowItemForTab", Q_RETURN_ARG(QVariant, match), Q_ARG(QVariant, gf1));
                auto* matchRow = match.value<QObject*>();
                bool const found = matchRow && matchRow->property("filterMatch").toBool()
                    && orgList->property("rowCount").toInt() == 2
                    && sidebarList->property("tabFilter").toString() == QStringLiteral("GF1.example")
                    && !tabMgr->groupById(gridFolder)->isExpanded;
                if (filter)
                    filter->setProperty("text", QString());
                reportStep(QStringLiteral("J.filter-in-collapsed-folder"), found,
                    QStringLiteral("match=%1").arg(matchRow != nullptr));

                auto* track = board->findChild<QQuickItem*>(QStringLiteral("organizerTrack"));
                bool panned = false;
                if (track) {
                    QPointF const start = track->mapToScene({ track->width() * 0.6, 5 });
                    QPointF const end = start - QPointF(60, 0);
                    sendSceneMouse(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
                    sendSceneMouse(QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
                    panned = board->property("panning").toBool() && board->property("scrollOffset").toDouble() > 0;
                    sendSceneMouse(QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
                    track->setProperty("contentX", 0.0);
                }
                reportStep(QStringLiteral("J.pan-empty-board"), panned && !board->property("panning").toBool(),
                    QStringLiteral("overflow=%1").arg(board->property("maxScroll").toDouble()));

                // Check K: Organizer shows Work's rows including expanded grid folder with visible tiles.
                tabMgr->setGroupExpanded(gridFolder, true);
                waitMs(120);
                if (orgList) {
                    if (auto* orgLv = orgList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                        QMetaObject::invokeMethod(orgLv, "forceLayout");
                }
                waitMs(60);
                QQuickItem* orgGridItem = nullptr;
                if (orgList) {
                    QVariant gv;
                    QMetaObject::invokeMethod(orgList, "rowItemForTileGrid", Q_RETURN_ARG(QVariant, gv), Q_ARG(QVariant, gridFolder));
                    orgGridItem = qobject_cast<QQuickItem*>(gv.value<QObject*>());
                }
                int const orgGridCount = orgGridItem ? orgGridItem->property("count").toInt() : 0;
                QQuickItem* orgTile0 = nullptr;
                if (orgGridItem) {
                    QVariant tv;
                    QMetaObject::invokeMethod(orgGridItem, "tileItemForTab", Q_RETURN_ARG(QVariant, tv), Q_ARG(QVariant, gf1));
                    orgTile0 = qobject_cast<QQuickItem*>(tv.value<QObject*>());
                }
                bool const checkK = orgGridItem != nullptr && orgGridCount == 2 && orgTile0 != nullptr
                    && orgTile0->isVisible() && orgTile0->objectName() == QStringLiteral("folderTile_%1").arg(gf1);
                reportStep(QStringLiteral("K.organizer-grid-folder-visible-tiles"), checkK,
                    QStringLiteral("gridItem=%1 count=%2 tile0Vis=%3")
                        .arg(orgGridItem != nullptr).arg(orgGridCount).arg(orgTile0 && orgTile0->isVisible()));

                // Check L: Cross-sidebar drag main->organizer onto a row edge -> lands in Work at anchor;
                //          dropTargetRowKey set on organizerSidebarList and NOT on main sidebarList.
                int const mainDragL = tabMgr->createTab(QStringLiteral("https://drag-l.example.com"), false);
                waitMs(60);
                if (orgList) {
                    if (auto* orgLv = orgList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                        QMetaObject::invokeMethod(orgLv, "forceLayout");
                }
                waitMs(40);
                QQuickItem* workAnchorRowL = nullptr;
                if (orgList) {
                    QVariant rv;
                    QMetaObject::invokeMethod(orgList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, pTabC));
                    workAnchorRowL = qobject_cast<QQuickItem*>(rv.value<QObject*>());
                }
                bool checkL = false;
                QString orgDropKeyL, mainDropKeyL;
                if (workAnchorRowL && orgList) {
                    QPointF const edgeG = workAnchorRowL->mapToGlobal(QPointF(workAnchorRowL->width() * 0.5, workAnchorRowL->height() * 0.85));
                    startSidebarDrag(mainDragL, QStringLiteral("Drag L"), edgeG);
                    QCoreApplication::processEvents();
                    orgDropKeyL = orgList->property("dropTargetRowKey").toString();
                    mainDropKeyL = sidebarList->property("dropTargetRowKey").toString();
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, edgeG.x()), Q_ARG(QVariant, edgeG.y()));
                    waitMs(60);
                    checkL = !orgDropKeyL.isEmpty() && mainDropKeyL.isEmpty()
                        && tabMgr->tabById(mainDragL)->workspaceId == workWs
                        && tabMgr->indexOfTab(mainDragL) == tabMgr->indexOfTab(pTabC) + 1;
                }
                reportStep(QStringLiteral("L.cross-sidebar-drag-row-edge"), checkL,
                    QStringLiteral("orgKey='%1' mainKey='%2' ws='%3'")
                        .arg(orgDropKeyL, mainDropKeyL, tabMgr->tabById(mainDragL)->workspaceId));

                // Check M: Drag main->organizer into an expanded folder (halo dragTargetFolderId set on organizer list).
                int const mainDragM = tabMgr->createTab(QStringLiteral("https://drag-m.example.com"), false);
                waitMs(60);
                QQuickItem* orgFolderHdr = nullptr;
                if (orgList) {
                    QVariant fv;
                    QMetaObject::invokeMethod(orgList, "rowItemForGroup", Q_RETURN_ARG(QVariant, fv), Q_ARG(QVariant, gridFolder));
                    orgFolderHdr = qobject_cast<QQuickItem*>(fv.value<QObject*>());
                }
                bool checkM = false;
                QString haloFolderM;
                if (orgFolderHdr && orgList) {
                    QPointF const bodyG = orgFolderHdr->mapToGlobal(QPointF(orgFolderHdr->width() * 0.5, orgFolderHdr->height() * 0.65));
                    startSidebarDrag(mainDragM, QStringLiteral("Drag M"), bodyG);
                    QCoreApplication::processEvents();
                    haloFolderM = orgList->property("dragTargetFolderId").toString();
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, bodyG.x()), Q_ARG(QVariant, bodyG.y()));
                    waitMs(60);
                    checkM = (haloFolderM == gridFolder)
                        && tabMgr->tabById(mainDragM)->workspaceId == workWs
                        && tabMgr->tabById(mainDragM)->groupId == gridFolder;
                }
                reportStep(QStringLiteral("M.cross-sidebar-drag-into-folder"), checkM,
                    QStringLiteral("halo='%1' ws='%2' grp='%3'")
                        .arg(haloFolderM, tabMgr->tabById(mainDragM)->workspaceId, tabMgr->tabById(mainDragM)->groupId));

                // Check N: Folder drag organizer->main: folder moves back to Personal at anchor; grid & collapsed preserved.
                tabMgr->setGroupExpanded(gridFolder, false);
                waitMs(60);
                if (auto* mainLv = sidebarList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                    QMetaObject::invokeMethod(mainLv, "forceLayout");
                waitMs(40);
                QQuickItem* mainAnchorN = nullptr;
                {
                    QVariant mv;
                    QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, mv), Q_ARG(QVariant, pTabE));
                    mainAnchorN = qobject_cast<QQuickItem*>(mv.value<QObject*>());
                }
                bool checkN = false;
                if (mainAnchorN) {
                    QPointF const mainEdgeG = mainAnchorN->mapToGlobal(QPointF(mainAnchorN->width() * 0.5, mainAnchorN->height() * 0.85));
                    QMetaObject::invokeMethod(sidebar, "beginGroupDrag",
                        Q_ARG(QVariant, QStringLiteral("board:") + workWs), Q_ARG(QVariant, gridFolder),
                        Q_ARG(QVariant, true), Q_ARG(QVariant, QStringLiteral("GridPack")),
                        Q_ARG(QVariant, QColor(QStringLiteral("#7AA2F7"))), Q_ARG(QVariant, 3),
                        Q_ARG(QVariant, mainEdgeG.x()), Q_ARG(QVariant, mainEdgeG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, mainEdgeG.x()), Q_ARG(QVariant, mainEdgeG.y()));
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, mainEdgeG.x()), Q_ARG(QVariant, mainEdgeG.y()));
                    waitMs(60);
                    auto const* grpN = tabMgr->groupById(gridFolder);
                    checkN = grpN != nullptr
                        && grpN->workspaceId == personalWs
                        && grpN->viewMode == QStringLiteral("grid")
                        && !grpN->isExpanded;
                }
                reportStep(QStringLiteral("N.folder-drag-organizer-to-main"), checkN,
                    QStringLiteral("ws='%1' mode='%2' exp=%3")
                        .arg(tabMgr->groupById(gridFolder)->workspaceId)
                        .arg(tabMgr->groupById(gridFolder)->viewMode)
                        .arg(tabMgr->groupById(gridFolder)->isExpanded));

                // Check O: Cross-Space stack/split dwell is disabled (400ms center hover leaves dwellKind != pinnedStack/splitTab).
                int const pPinO = tabMgr->createTab(QStringLiteral("https://pin-o.example.com"), false);
                tabMgr->setTabPinned(pPinO, true);
                tabMgr->setTabPinned(pTabC, true);
                waitMs(60);
                if (orgList) {
                    if (auto* orgLv = orgList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                        QMetaObject::invokeMethod(orgLv, "forceLayout");
                }
                waitMs(40);
                QQuickItem* workPinRowO = nullptr;
                if (orgList) {
                    QVariant rv;
                    QMetaObject::invokeMethod(orgList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, pTabC));
                    workPinRowO = qobject_cast<QQuickItem*>(rv.value<QObject*>());
                }
                bool checkO = false;
                QString dwellKindO;
                if (workPinRowO) {
                    QPointF const centerG = workPinRowO->mapToGlobal(QPointF(workPinRowO->width() * 0.5, workPinRowO->height() * 0.5));
                    startSidebarDrag(pPinO, QStringLiteral("Pin O"), centerG, /*pinned=*/true);
                    waitMs(420);
                    QObject* dmObj = sidebar->property("dragModel").value<QObject*>();
                    dwellKindO = dmObj ? dmObj->property("dwellKind").toString() : QString();
                    QMetaObject::invokeMethod(sidebar, "cancelActiveDrag");
                    checkO = (dwellKindO != QStringLiteral("pinnedStack") && dwellKindO != QStringLiteral("splitTab"));
                }
                reportStep(QStringLiteral("O.cross-space-stack-split-dwell-disabled"), checkO,
                    QStringLiteral("dwellKind='%1'").arg(dwellKindO));

                auto* bar = board->findChild<QQuickItem*>(QStringLiteral("organizerConfirmBar"));
                auto* cancel = board->findChild<QQuickItem*>(QStringLiteral("organizerCancel"));
                auto* approve = board->findChild<QQuickItem*>(QStringLiteral("organizerApprove"));
                auto dropOn = [&](int id, QString const& ws) {
                    auto* list = listFor(ws);
                    if (!list)
                        return false;
                    QPointF const g = list->mapToGlobal(list->boundingRect().center());
                    startSidebarDrag(id, QStringLiteral("Move test"), g);
                    auto* drag = sidebar->property("dragModel").value<QObject*>();
                    bool const warning = drag && drag->property("crossState").toString() == QStringLiteral("confirm")
                        && cardFor(ws)->property("warning").toBool();
                    QMetaObject::invokeMethod(sidebar, "finishDrag", Q_ARG(QVariant, g.x()), Q_ARG(QVariant, g.y()));
                    waitMs(60);
                    return warning && bar && bar->isVisible() && tabMgr->workspaceIdForTab(id) == personalWs;
                };
                int const reversible = tabMgr->createTab(QStringLiteral("https://undo.example.com"), false);
                dropOn(reversible, workWs);
                bool const offered = tabMgr->workspaceIdForTab(reversible) == workWs
                    && actionToast->property("showing").toBool()
                    && actionToast->property("primaryActionLabel").toString() == QStringLiteral("Undo");
                QMetaObject::invokeMethod(actionToast, "primaryActionClicked");
                waitMs(60);
                reportStep(QStringLiteral("P.undo-board-move"), offered && tabMgr->workspaceIdForTab(reversible) == personalWs,
                    QStringLiteral("offered=%1").arg(offered));

                auto clickItem = [&](QQuickItem* item) {
                    if (!item || !item->isVisible())
                        return;
                    QPointF const pt = item->mapToScene(item->boundingRect().center());
                    sendSceneMouse(QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
                    sendSceneMouse(QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
                    waitMs(60);
                };
                auto checkBoundary = [&](QString const& ws, QString const& badge) {
                    int const id = tabMgr->createTab(QStringLiteral("https://move.example.com"), false);
                    waitMs(60);
                    auto* card = cardFor(ws);
                    auto* header = card ? card->findChild<QQuickItem*>(QStringLiteral("organizerHeader_") + ws) : nullptr;
                    bool const labelled = header && header->property("badge").toString() == badge;
                    bool const asked = dropOn(id, ws);
                    clickItem(cancel);
                    bool const cancelled = bar && !bar->isVisible() && tabMgr->workspaceIdForTab(id) == personalWs;
                    bool const askedAgain = dropOn(id, ws);
                    QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                    waitMs(40);
                    bool const escaped = chromeHost->property("organizerOpen").toBool()
                        && bar && !bar->isVisible() && tabMgr->workspaceIdForTab(id) == personalWs;
                    tabMgr->setTabAgentActive(id, true);
                    dropOn(id, ws);
                    bool const blocked = bar && !bar->isVisible() && actionToast->property("showing").toBool()
                        && tabMgr->workspaceIdForTab(id) == personalWs;
                    tabMgr->setTabAgentActive(id, false);
                    tabMgr->setTabAgentActive(agentTabH, true);
                    bool const ready = dropOn(id, ws);
                    clickItem(approve);
                    tabMgr->setTabAgentActive(agentTabH, false);
                    bool const moved = tabMgr->workspaceIdForTab(id) == ws && !tabMgr->tabById(id)->isLoaded
                        && bar && !bar->isVisible();
                    reportStep(QStringLiteral("P.boundary-") + ws, labelled && asked && cancelled && askedAgain && escaped && blocked && ready && moved,
                        QStringLiteral("badge=%1 ask=%2 cancel=%3 escape=%4 blocked=%5 ready=%6 moved=%7")
                            .arg(labelled).arg(asked).arg(cancelled).arg(escaped).arg(blocked).arg(ready).arg(moved));
                };
                checkBoundary(researchWs, QStringLiteral("Sandboxed"));
                checkBoundary(autoWs, QStringLiteral("Own logins"));

                auto dragHeader = [&](QString const& from, QString const& to) {
                    auto headerFor = [&](QString const& ws) {
                        auto* parent = ws == personalWs ? sidebar : cardFor(ws);
                        return parent ? parent->findChild<QQuickItem*>(QStringLiteral("organizerHeader_") + ws) : nullptr;
                    };
                    auto* src = headerFor(from);
                    auto* dst = headerFor(to);
                    if (!src || !dst)
                        return false;
                    QPointF const a = src->mapToScene(src->boundingRect().center());
                    QPointF const b = dst->mapToScene(dst->boundingRect().center());
                    int const index = tabMgr->workspaceVisibleIndex(to);
                    sendSceneMouse(QEvent::MouseButtonPress, a, Qt::LeftButton, Qt::LeftButton);
                    sendSceneMouse(QEvent::MouseMove, b, Qt::NoButton, Qt::LeftButton);
                    sendSceneMouse(QEvent::MouseButtonRelease, b, Qt::LeftButton, Qt::NoButton);
                    waitMs(220);
                    return tabMgr->workspaceVisibleIndex(from) == index && tabMgr->activeWorkspaceId() == personalWs
                        && (dotCenterGlobal(from).x() < dotCenterGlobal(to).x()) == (index < tabMgr->workspaceVisibleIndex(to));
                };
                bool const reorderedCard = dragHeader(researchWs, workWs);
                bool const reorderedLive = dragHeader(personalWs, workWs);
                reportStep(QStringLiteral("P.drag-card-and-live-headers"), reorderedCard && reorderedLive,
                    QStringLiteral("card=%1 live=%2").arg(reorderedCard).arg(reorderedLive));
                tabMgr->moveWorkspace(personalWs, 0);
                tabMgr->moveWorkspace(workWs, 1);
                waitMs(80);
                QMetaObject::invokeMethod(chromeHost, "setSidebarCollapsedTransient", Q_ARG(QVariant, true));
                waitMs(100);
                bool const allShown = fitsCanvas() && board->property("cardCount").toInt() == 4
                    && cardFor(personalWs) && cardFor(workWs)
                    && cardFor(personalWs)->mapToScene({}).x() < cardFor(workWs)->mapToScene({}).x();
                QMetaObject::invokeMethod(chromeHost, "setSidebarCollapsedTransient", Q_ARG(QVariant, false));
                waitMs(100);
                reportStep(QStringLiteral("P.hidden-sidebar-first-card"), allShown && !cardFor(personalWs) && fitsCanvas(),
                    QStringLiteral("all=%1").arg(allShown));

                // Activating a card row transfers the active Space to the live sidebar.
                orgList = listFor(workWs);
                if (orgList)
                    QMetaObject::invokeMethod(orgList, "activateFromRow", Q_ARG(QVariant, pTabC));
                waitMs(80);
                orgList = listFor(personalWs);
                bool const checkQ = tabMgr->activeWorkspaceId() == workWs && tabMgr->activeTabId() == pTabC
                    && orgList && !listFor(workWs);
                reportStep(QStringLiteral("Q.click-organizer-row-swaps-spaces"), checkQ,
                    QStringLiteral("activeWs='%1' activeTab=%2").arg(tabMgr->activeWorkspaceId()).arg(tabMgr->activeTabId()));

                // Check R: Essential tile -> organizer list demotes into organizer Space (Personal, NOT active Work).
                int const essTabR = tabMgr->createTab(QStringLiteral("https://ess-r.example.com"), false);
                tabMgr->setTabEssential(essTabR, true);
                waitMs(60);
                bool checkR = false;
                if (orgList) {
                    QPointF const orgCenterG = orgList->mapToGlobal(QPointF(orgList->width() * 0.5, orgList->height() * 0.5));
                    startSidebarDrag(essTabR, QStringLiteral("Ess R"), orgCenterG, /*pinned=*/false, QStringLiteral("essential"), 0);
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, orgCenterG.x()), Q_ARG(QVariant, orgCenterG.y()));
                    waitMs(60);
                    checkR = !tabMgr->tabById(essTabR)->isEssential
                        && tabMgr->tabById(essTabR)->workspaceId == personalWs;
                }
                reportStep(QStringLiteral("R.essential-tile-to-organizer-demote"), checkR,
                    QStringLiteral("isEss=%1 ws='%2'").arg(tabMgr->tabById(essTabR)->isEssential).arg(tabMgr->tabById(essTabR)->workspaceId));

                // Escape unmounts every card and restores the baseline model count.
                tabMgr->switchWorkspace(personalWs);
                waitMs(40);
                QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                // processEvents alone does not deliver the Loader's deferred deletes in this nested gate.
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                bool const settledCloseS = waitUntil([&]() {
                    return chromeHost && !chromeHost->property("organizerOpen").toBool()
                        && !chromeHost->property("canvasAnimating").toBool()
                        && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerBoard")) == nullptr;
                }, 1500);
                waitMs(40);
                int const afterCloseListModelCount = static_cast<int>(rootWindow->findChildren<Ravel::SidebarListModel*>().size());
                double const closeCanvasX = chromeHost ? chromeHost->property("canvasTargetX").toDouble() : -1.0;
                double const closeCanvasW = chromeHost ? chromeHost->property("canvasTargetWidth").toDouble() : -1.0;
                bool const checkS = settledCloseS
                    && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerBoard")) == nullptr
                    && afterCloseListModelCount >= 1
                    && afterCloseListModelCount <= baselineListModelCount
                    && std::abs(closeCanvasX - baseCanvasX) < 0.5
                    && std::abs(closeCanvasW - baseCanvasW) < 0.5
                    && !chromeHost->property("canvasAnimating").toBool();
                reportStep(QStringLiteral("S.escape-closes-and-tears-down"), checkS,
                    QStringLiteral("settled=%1 models=%2/%3 dX=%4 dW=%5 open=%6 animating=%7")
                        .arg(settledCloseS).arg(afterCloseListModelCount).arg(baselineListModelCount)
                        .arg(closeCanvasX - baseCanvasX).arg(closeCanvasW - baseCanvasW)
                        .arg(chromeHost->property("organizerOpen").toBool()).arg(chromeHost->property("canvasAnimating").toBool()));

                config->setAutomationEnabled(false);

                // Check U (RAV-88): Switching from a scrolled Ardia-imported Space back to Personal
                // after moving folders & tabs must render every row (never blank with "+ New Tab" at y=0).
                {
                    QString const impWs = tabMgr->createWorkspace(
                        QStringLiteral("Imported Ardia"), QStringLiteral("A"), QColor(QStringLiteral("#BB9AF7")));
                    QString const homeWs = tabMgr->createWorkspace(
                        QStringLiteral("Personal Check"), QStringLiteral("P"), QColor(QStringLiteral("#7AA2F7")));
                    QVector<Ravel::ImportPlanFolder> impFolders;
                    Ravel::ImportPlanFolder moveF;
                    moveF.key = QStringLiteral("u_move");
                    moveF.name = QStringLiteral("Moved Folder");
                    moveF.forcePinned = true;
                    impFolders.append(moveF);
                    for (int f = 0; f < 8; ++f) {
                        Ravel::ImportPlanFolder pf;
                        pf.key = QStringLiteral("u_f%1").arg(f);
                        pf.name = QStringLiteral("Ardia Folder %1").arg(f + 1);
                        pf.forcePinned = true;
                        impFolders.append(pf);
                    }
                    QVector<Ravel::ImportPlanItem> impItems;
                    for (int i = 0; i < 5; ++i) {
                        Ravel::ImportPlanItem it;
                        it.url = QStringLiteral("https://moved-%1.example.test/").arg(i);
                        it.title = QStringLiteral("Moved %1").arg(i + 1);
                        it.folderKey = QStringLiteral("u_move");
                        it.forcePinned = true;
                        impItems.append(it);
                    }
                    for (int f = 0; f < 8; ++f) {
                        for (int i = 0; i < 3; ++i) {
                            Ravel::ImportPlanItem it;
                            it.url = QStringLiteral("https://ardia-%1-%2.example.test/").arg(f).arg(i);
                            it.title = QStringLiteral("Ardia %1-%2").arg(f + 1).arg(i + 1);
                            it.folderKey = QStringLiteral("u_f%1").arg(f);
                            it.forcePinned = true;
                            impItems.append(it);
                        }
                    }
                    for (int i = 0; i < 15; ++i) {
                        Ravel::ImportPlanItem it;
                        it.url = QStringLiteral("https://ardia-today-%1.example.test/").arg(i);
                        it.title = QStringLiteral("Ardia Today %1").arg(i + 1);
                        it.forceToday = true;
                        impItems.append(it);
                    }
                    tabMgr->applyImportPlan(impWs, true, impFolders, impItems);

                    QString movedGid;
                    int movedTid = -1;
                    for (auto const& g : tabMgr->groups()) {
                        if (g.workspaceId == impWs && g.name == QStringLiteral("Moved Folder")) {
                            movedGid = g.id;
                            break;
                        }
                    }
                    for (auto const& t : tabMgr->tabs()) {
                        if (t.workspaceId == impWs && !t.isPinned && !t.isEssential) {
                            movedTid = t.id;
                            break;
                        }
                    }
                    tabMgr->moveGroupToWorkspace(movedGid, homeWs);
                    tabMgr->moveTabToWorkspace(movedTid, homeWs);
                    tabMgr->setGroupExpanded(movedGid, true);

                    tabMgr->switchWorkspace(homeWs);
                    int const homeActive = tabMgr->createTab(
                        QStringLiteral("data:text/html,<title>Home Active</title><body>Home</body>"), true);
                    int const homeToday2 = tabMgr->createTab(
                        QStringLiteral("data:text/html,<title>Home Today 2</title><body>Today</body>"), false);
                    tabMgr->activateTab(homeActive);
                    auto parkPtrU = [&]() {
                        QPointF const p(quickWin->width() - 4.0, quickWin->height() - 4.0);
                        QMouseEvent mv(QEvent::MouseMove, p, quickWin->mapToGlobal(p), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &mv);
                        QCoreApplication::processEvents();
                    };
                    // Wait for both live data: tabs to finish loading so their spinner/title settle
                    // before capturing the baseline image (avoids timing flake under CPU load).
                    waitUntil([&]() {
                        auto const* t1 = tabMgr->tabById(homeActive);
                        auto const* t2 = tabMgr->tabById(homeToday2);
                        return t1 && !t1->isLoading && t2 && !t2->isLoading;
                    }, 5000);
                    parkPtrU();
                    waitMs(350);

                    auto* tabList = sidebarList->findChild<QQuickItem*>(QStringLiteral("tabList"));
                    auto* listModel = static_cast<Ravel::SidebarListModel*>(
                        sidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                    auto grabListArea = [&]() -> QImage {
                        QImage const w = quickWin->grabWindow();
                        if (w.isNull() || !tabList)
                            return {};
                        qreal const dpr = w.devicePixelRatio();
                        QPointF const tl = tabList->mapToScene(QPointF(0.0, 0.0));
                        QRect const rect(
                            qRound(tl.x() * dpr),
                            qRound(tl.y() * dpr),
                            qRound(tabList->width() * dpr),
                            qRound(tabList->height() * dpr));
                        return w.copy(rect.intersected(w.rect()));
                    };
                    QImage const homeBaseline = grabListArea();

                    tabMgr->switchWorkspace(impWs);
                    for (auto const& g : tabMgr->groups()) {
                        if (g.workspaceId == impWs)
                            tabMgr->setGroupExpanded(g.id, true);
                    }
                    waitMs(250);

                    // Scroll the imported Space down so its divider is on screen while top pinned rows are above viewport.
                    double const origBefore = tabList ? tabList->property("originY").toDouble() : 0.0;
                    double const contentHBefore = tabList ? tabList->property("contentHeight").toDouble() : 0.0;
                    double const listH = tabList ? tabList->height() : 0.0;
                    double const maxScroll = std::max(0.0, contentHBefore - listH);
                    if (tabList && maxScroll > 50.0)
                        tabList->setProperty("contentY", origBefore + std::min(maxScroll, std::max(100.0, maxScroll * 0.65)));
                    waitMs(120);

                    // Click the home Space dot in SpaceSwitcher (works on both main and RAV-76 SpaceStrip pager).
                    QVariant dotVar;
                    QMetaObject::invokeMethod(spaceSwitcher, "dotItemFor", Q_RETURN_ARG(QVariant, dotVar), Q_ARG(QVariant, homeWs));
                    auto* homeDot = qobject_cast<QQuickItem*>(dotVar.value<QObject*>());
                    bool dotClicked = false;
                    if (homeDot && homeDot->width() > 0.0 && homeDot->height() > 0.0) {
                        QPointF const pt = homeDot->mapToScene(QPointF(homeDot->width() * 0.5, homeDot->height() * 0.5));
                        QMouseEvent mv(QEvent::MouseMove, pt, quickWin->mapToGlobal(pt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                        QMouseEvent lp(QEvent::MouseButtonPress, pt, quickWin->mapToGlobal(pt), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent lr(QEvent::MouseButtonRelease, pt, quickWin->mapToGlobal(pt), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &mv);
                        QCoreApplication::sendEvent(quickWin, &lp);
                        QCoreApplication::sendEvent(quickWin, &lr);
                        dotClicked = waitUntil([&]() { return tabMgr->activeWorkspaceId() == homeWs; }, 1000);
                    }
                    parkPtrU();
                    // Let any Space-switch transition / pager settle naturally (NO forceLayout before checking!).
                    waitMs(450);

                    int const rowCount = listModel ? listModel->rowCount() : 0;
                    double const afterOrigY = tabList ? tabList->property("originY").toDouble() : -999.0;
                    double const afterContentY = tabList ? tabList->property("contentY").toDouble() : -999.0;
                    auto* footerItem = tabList ? tabList->property("footerItem").value<QQuickItem*>() : nullptr;
                    double const footerY = footerItem ? footerItem->y() : -999.0;

                    int visibleRows = 0;
                    double lastBottom = -1.0;
                    bool rowsOk = (rowCount >= 10);
                    for (int i = 0; i < rowCount; ++i) {
                        QQuickItem* rowItem = nullptr;
                        if (tabList) {
                            QMetaObject::invokeMethod(tabList, "itemAtIndex",
                                Q_RETURN_ARG(QQuickItem*, rowItem), Q_ARG(int, i));
                        }
                        if (!rowItem) {
                            rowsOk = false;
                            break;
                        }
                        double const sy = rowItem->y() - afterContentY;
                        if (!rowItem->isVisible() || rowItem->property("pooled").toBool()
                            || rowItem->opacity() <= 0.99 || rowItem->height() <= 0.0
                            || sy < -1.0 || sy >= listH) {
                            rowsOk = false;
                            break;
                        }
                        ++visibleRows;
                        lastBottom = std::max(lastBottom, rowItem->y() + rowItem->height());
                    }
                    bool const footerOk = footerItem && (footerY >= lastBottom - 1.0);
                    QImage const homeAfter = grabListArea();
                    qint64 diffPx = -1;
                    if (!homeBaseline.isNull() && homeBaseline.size() == homeAfter.size()) {
                        diffPx = 0;
                        for (int py = 0; py < homeBaseline.height(); ++py) {
                            for (int px = 0; px < homeBaseline.width(); ++px) {
                                if (homeBaseline.pixel(px, py) != homeAfter.pixel(px, py))
                                    ++diffPx;
                            }
                        }
                    }
                    bool const checkU = dotClicked
                        && std::abs(afterOrigY) < 0.5
                        && std::abs(afterContentY) < 0.5
                        && rowsOk
                        && visibleRows == rowCount
                        && footerOk
                        && diffPx == 0;
                    reportStep(QStringLiteral("U.imported-space-switch-draws-rows"), checkU,
                        QStringLiteral("dot=%1 rows=%2/%3 origY=%4 contentY=%5 footerY=%6 lastBottom=%7 diffPx=%8")
                            .arg(dotClicked).arg(visibleRows).arg(rowCount)
                            .arg(afterOrigY).arg(afterContentY).arg(footerY).arg(lastBottom).arg(diffPx));

                    tabMgr->switchWorkspace(personalWs);
                    tabMgr->deleteWorkspace(homeWs);
                    tabMgr->deleteWorkspace(impWs);
                    waitMs(80);
                }

                // Check V (RAV-87): Drag last Space dot (researchWs) to first position (personalWs).
                auto sendKey = [&](QObject* target, int key) {
                    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
                    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
                    QCoreApplication::sendEvent(target, &press);
                    QCoreApplication::sendEvent(target, &release);
                };
                auto dotItemById = [&](QString const& wsId) -> QQuickItem* {
                    QVariant itemVar;
                    QMetaObject::invokeMethod(spaceSwitcher, "dotItemFor", Q_RETURN_ARG(QVariant, itemVar), Q_ARG(QVariant, wsId));
                    return qobject_cast<QQuickItem*>(itemVar.value<QObject*>());
                };
                auto dotSceneCenter = [&](QQuickItem* it) -> QPointF {
                    return it ? it->mapToScene(QPointF(it->width() * 0.5, it->height() * 0.5)) : QPointF(-100, -100);
                };
                auto visibleOrder = [&]() -> QStringList {
                    QStringList out;
                    int const n = tabMgr->visibleWorkspaceCount();
                    out.reserve(n);
                    for (int i = 0; i < n; ++i) {
                        for (auto const& ws : tabMgr->workspaces()) {
                            if (tabMgr->workspaceVisibleIndex(ws.id) == i) {
                                out.append(ws.id);
                                break;
                            }
                        }
                    }
                    return out;
                };

                waitMs(80);
                QQuickItem* dot0U = dotItemById(personalWs);
                QQuickItem* dot1U = dotItemById(workWs);
                QQuickItem* dot2U = dotItemById(researchWs);
                double const initX0 = dot0U ? dot0U->x() : -1.0;
                double const initX1 = dot1U ? dot1U->x() : -1.0;
                QPointF const startPtU = dotSceneCenter(dot2U);
                QPointF const endPtU = dot0U ? dot0U->mapToScene(QPointF(2.0, dot0U->height() * 0.5)) : QPointF(-100, -100);
                bool midReorderingU = false;
                int midSlotU = -1;
                bool midDropSlotVisU = false;
                bool midProxyVisU = false;
                double midX0 = -1.0;
                double midX1 = -1.0;
                if (dot0U && dot1U && dot2U) {
                    sendSceneMouse(QEvent::MouseButtonPress, startPtU, Qt::LeftButton, Qt::LeftButton);
                    int const steps = 10;
                    for (int s = 1; s <= steps; ++s) {
                        double const t = static_cast<double>(s) / static_cast<double>(steps);
                        QPointF const p(startPtU.x() + (endPtU.x() - startPtU.x()) * t, startPtU.y());
                        sendSceneMouse(QEvent::MouseMove, p, Qt::NoButton, Qt::LeftButton);
                        waitMs(16);
                    }
                    waitMs(220);
                    midReorderingU = spaceSwitcher->property("reordering").toBool();
                    midSlotU = spaceSwitcher->property("dropSlotIndex").toInt();
                    auto* dropSlotU = spaceSwitcher->findChild<QQuickItem*>(QStringLiteral("spaceDropSlot"));
                    auto* dragProxyU = spaceSwitcher->findChild<QQuickItem*>(QStringLiteral("spaceDragProxy"));
                    midDropSlotVisU = dropSlotU && dropSlotU->isVisible() && dropSlotU->opacity() > 0.5;
                    midProxyVisU = dragProxyU && dragProxyU->isVisible() && dragProxyU->opacity() > 0.5;
                    midX0 = dot0U->x();
                    midX1 = dot1U->x();

                    QString const shotDir = qEnvironmentVariable("RAVEL_SPACE_REORDER_SHOT_DIR");
                    if (!shotDir.isEmpty()) {
                        QDir().mkpath(shotDir);
                        quickWin->grabWindow().save(shotDir + QStringLiteral("/space-dot-drag-mid-move.png"));
                    }

                    sendSceneMouse(QEvent::MouseButtonRelease, endPtU, Qt::LeftButton, Qt::NoButton);
                }
                bool const settledDragU = waitUntil([&]() {
                    return !spaceSwitcher->property("reordering").toBool()
                        && !spaceSwitcher->property("landing").toBool();
                }, 1200);
                waitMs(60);
                auto* dropSlotAfterU = spaceSwitcher->findChild<QQuickItem*>(QStringLiteral("spaceDropSlot"));
                auto* dragProxyAfterU = spaceSwitcher->findChild<QQuickItem*>(QStringLiteral("spaceDragProxy"));
                QStringList const orderAfterU = visibleOrder();
                bool const shiftedU = (midX0 > initX0 + 10.0) && (midX1 > initX1 + 10.0);
                bool const hiddenAfterU = (!dropSlotAfterU || dropSlotAfterU->opacity() < 0.05)
                    && (!dragProxyAfterU || !dragProxyAfterU->isVisible());
                bool const checkU = midReorderingU && midSlotU == 0 && midDropSlotVisU && midProxyVisU
                    && shiftedU && settledDragU && hiddenAfterU
                    && orderAfterU == QStringList({ researchWs, personalWs, workWs })
                    && tabMgr->activeWorkspaceId() == personalWs;
                reportStep(QStringLiteral("V.drag-space-dot-last-to-first"), checkU,
                    QStringLiteral("reord=%1 slot=%2 dropVis=%3 proxyVis=%4 x0=%5->%6 x1=%7->%8 settled=%9 hidden=%10 active='%11' order=[%12]")
                        .arg(midReorderingU).arg(midSlotU).arg(midDropSlotVisU).arg(midProxyVisU)
                        .arg(initX0, 0, 'f', 1).arg(midX0, 0, 'f', 1)
                        .arg(initX1, 0, 'f', 1).arg(midX1, 0, 'f', 1)
                        .arg(settledDragU).arg(hiddenAfterU)
                        .arg(tabMgr->activeWorkspaceId())
                        .arg(orderAfterU.join(QLatin1Char(','))));

                // Check W (RAV-87): Click + tiny jitter under startDragDistance switches Space without reordering.
                int const dragDist = QGuiApplication::styleHints() ? QGuiApplication::styleHints()->startDragDistance() : 10;
                double const jitterDx = std::min(2.0, std::max(0.5, static_cast<double>(dragDist) - 2.0));
                QQuickItem* dotResearchV = dotItemById(researchWs);
                QPointF const clickPtV = dotSceneCenter(dotResearchV);
                bool sawReorderV = false;
                if (dotResearchV) {
                    sendSceneMouse(QEvent::MouseButtonPress, clickPtV, Qt::LeftButton, Qt::LeftButton);
                    sendSceneMouse(QEvent::MouseMove, clickPtV + QPointF(jitterDx, 0.0), Qt::NoButton, Qt::LeftButton);
                    QCoreApplication::processEvents();
                    sawReorderV = spaceSwitcher->property("reordering").toBool();
                    sendSceneMouse(QEvent::MouseButtonRelease, clickPtV + QPointF(jitterDx, 0.0), Qt::LeftButton, Qt::NoButton);
                }
                waitMs(260);
                QStringList const orderAfterV = visibleOrder();
                bool const checkV = !sawReorderV
                    && orderAfterV == QStringList({ researchWs, personalWs, workWs })
                    && tabMgr->activeWorkspaceId() == researchWs;
                reportStep(QStringLiteral("W.click-under-threshold-switches-space"), checkV,
                    QStringLiteral("sawReorder=%1 active='%2' order=[%3] jitter=%4/%5")
                        .arg(sawReorderV).arg(tabMgr->activeWorkspaceId()).arg(orderAfterV.join(QLatin1Char(',')))
                        .arg(jitterDx, 0, 'f', 1).arg(dragDist));

                // Check X (RAV-87): Right-click Edit Space Move left / Move right buttons (disabled at ends, keyboard).
                QQuickItem* dotResearchW = dotItemById(researchWs);
                QPointF const rightClickPtW = dotSceneCenter(dotResearchW);
                auto* wsEditorW = rootWindow->findChild<QObject*>(QStringLiteral("workspaceEditorPopover"));
                bool editorOpenedW = false;
                bool startStateOkW = false;
                bool tabFocusedRight = false;
                bool midStateOkW = false;
                bool endStateOkW = false;
                bool closedByEscW = false;
                if (dotResearchW && wsEditorW) {
                    sendSceneMouse(QEvent::MouseButtonPress, rightClickPtW, Qt::RightButton, Qt::RightButton);
                    sendSceneMouse(QEvent::MouseButtonRelease, rightClickPtW, Qt::RightButton, Qt::NoButton);
                    editorOpenedW = waitUntil([&]() { return wsEditorW->property("visible").toBool(); }, 800);
                    waitMs(60);
                    auto* moveLeftW = wsEditorW->findChild<QQuickItem*>(QStringLiteral("workspaceMoveLeftButton"));
                    if (!moveLeftW)
                        moveLeftW = rootWindow->findChild<QQuickItem*>(QStringLiteral("workspaceMoveLeftButton"));
                    auto* moveRightW = wsEditorW->findChild<QQuickItem*>(QStringLiteral("workspaceMoveRightButton"));
                    if (!moveRightW)
                        moveRightW = rootWindow->findChild<QQuickItem*>(QStringLiteral("workspaceMoveRightButton"));

                    if (moveLeftW && moveRightW) {
                        QString const shotDir = qEnvironmentVariable("RAVEL_SPACE_REORDER_SHOT_DIR");
                        if (!shotDir.isEmpty()) {
                            QDir().mkpath(shotDir);
                            quickWin->grabWindow().save(shotDir + QStringLiteral("/space-editor-move-buttons.png"));
                        }
                        startStateOkW = !moveLeftW->isEnabled()
                            && moveRightW->isEnabled()
                            && moveRightW->property("activeFocusOnTab").toBool();

                        sendKey(quickWin, Qt::Key_Tab);
                        QCoreApplication::processEvents();
                        tabFocusedRight = moveRightW->hasActiveFocus();
                        sendKey(moveRightW, Qt::Key_Return);
                        waitMs(80);
                        midStateOkW = tabFocusedRight
                            && wsEditorW->property("visible").toBool()
                            && visibleOrder() == QStringList({ personalWs, researchWs, workWs })
                            && moveLeftW->isEnabled()
                            && moveRightW->isEnabled();

                        sendKey(moveRightW, Qt::Key_Space);
                        waitMs(80);
                        endStateOkW = wsEditorW->property("visible").toBool()
                            && visibleOrder() == QStringList({ personalWs, workWs, researchWs })
                            && moveLeftW->isEnabled()
                            && !moveRightW->isEnabled();
                    }
                    sendKey(quickWin, Qt::Key_Escape);
                    closedByEscW = waitUntil([&]() { return !wsEditorW->property("visible").toBool(); }, 800);
                }
                tabMgr->switchWorkspace(personalWs);
                waitMs(60);
                bool const checkX = editorOpenedW && startStateOkW && midStateOkW && endStateOkW && closedByEscW;
                reportStep(QStringLiteral("X.edit-space-move-left-right-keyboard"), checkX,
                    QStringLiteral("opened=%1 start=%2 tab=%3 mid=%4 end=%5 escClosed=%6 order=[%7]")
                        .arg(editorOpenedW).arg(startStateOkW).arg(tabFocusedRight).arg(midStateOkW).arg(endStateOkW).arg(closedByEscW)
                        .arg(visibleOrder().join(QLatin1Char(','))));

                // Check T: Reduced motion open/close are instant (present/absent on next processEvents) and 0 warnings/binding loops.
                config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"reduced\"\n"));
                QCoreApplication::processEvents();
                QMetaObject::invokeMethod(rootWindow, "toggleOrganizer");
                QCoreApplication::processEvents();
                bool const rmOpenInstant = chromeHost->property("organizerOpen").toBool()
                    && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerBoard")) != nullptr;
                auto* currentBoard = rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerBoard"));
                clickItem(currentBoard ? currentBoard->findChild<QQuickItem*>(QStringLiteral("organizerDone")) : nullptr);
                QCoreApplication::processEvents();
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                bool const rmCloseInstant = !chromeHost->property("organizerOpen").toBool()
                    && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerBoard")) == nullptr;

                // RAV-547. Drive the same in-window menus, delayed confirmation,
                // hover buttons and release path as the sidebar. Nothing from
                // a page or an assistant can invoke a grant.
                {
                    config->setMotionMode("off");
                    config->setTabHoverCards(true);
                    config->setAutomationEnabled(true);
                    AuthReadPolicy::sharedFixtureOrigin = AuthReadPolicy::originFromUrl(baseUrl);
                    config->setAutomationSpaceEnabled(true);
                    QString const space = tabMgr->createWorkspace("Sharing checks", {}, QColor());
                    tabMgr->switchWorkspace(space);
                    config->setSpaceAutomationTrust(space, "full-control");
                    config->setSpaceAutomationAllowAuth(space, true);
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1" });
                    config->setSpaceSharedOnly(space, true);
                    QString const url = baseUrl + "/echo-cookie?sharing=";
                    auto const folder = tabMgr->createGroup("Desk setup", true);
                    auto const target = "folder:" + folder;
                    int const first = tabMgr->createTabInGroup(folder, url + "first", false);
                    int const other = tabMgr->createTab(url + "other", false);
                    int const excluded = tabMgr->createTabInGroup(folder, "ravel://settings", false);
                    tabMgr->setGroupExpanded(folder, true);
                    waitMs(150);
                    auto* hover = sidebar->findChild<QObject*>("tabHoverPopover");
                    auto* consent = sidebar->findChild<QObject*>("sharingConsent");
                    auto* grid = sidebar->findChild<QQuickItem*>("essentialsGrid");
                    auto* groupMenu = sidebarList->findChild<QObject*>("groupContextMenu");
                    auto summary = [&] { return tabMgr->automationSummary(target); };
                    auto capture = [&](QString const& name) {
                        auto const dir = qEnvironmentVariable("RAVEL_SHARING_SHOT_DIR", qEnvironmentVariable("RAVEL_SPACE_REORDER_SHOT_DIR"));
                        if (!dir.isEmpty() && QDir().mkpath(dir))
                            quickWin->grabWindow().save(dir + "/sharing-" + name + ".png");
                    };
                    auto capturePolish = [&](QString const& name) {
                        auto const dir = qEnvironmentVariable("RAVEL_POLISH_SHOT_DIR");
                        if (!dir.isEmpty() && QDir().mkpath(dir))
                            quickWin->grabWindow().save(dir + "/" + name + ".png");
                    };
                    auto visual = [&](QString const& name) { return findVisualItem(quickWin->contentItem(), name); };
                    auto itemFor = [&](QObject* obj, char const* method, QVariant const& key) -> QQuickItem* {
                        QVariant result;
                        if (obj)
                            QMetaObject::invokeMethod(obj, method, Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, key));
                        return qobject_cast<QQuickItem*>(result.value<QObject*>());
                    };
                    auto header = [&] { return itemFor(sidebarList, "rowItemForGroup", folder); };
                    auto wash = [&] { return findVisualItem(header(), "sharingWash"); };
                    auto painted = [](QQuickItem* item) {
                        return item && item->isVisible() && item->opacity() > 0 && item->property("active").toBool();
                    };
                    auto menuRow = [&](QString const& id, QString const& text, QString const& detail) {
                        auto* item = visual("menuRow_" + id);
                        auto* parent = item ? item->parentItem() : nullptr;
                        return parent && item->isVisible() && parent->property("labelText") == text
                            && parent->property("detailText").toString() == detail && parent->property("hasSubmenu").toBool();
                    };
                    auto show = [&](QQuickItem* row) {
                        if (hover && row)
                            QMetaObject::invokeMethod(hover, "openForRow", Q_ARG(QVariant, QVariant::fromValue(row)));
                        waitMs(60);
                        return hover && hover->property("visible").toBool();
                    };
                    auto dismiss = [&] {
                        if (hover)
                            QMetaObject::invokeMethod(hover, "dismiss", Q_ARG(bool, true));
                        waitMs(40);
                    };
                    auto rightClick = [&](QQuickItem* row) {
                        if (!row)
                            return;
                        auto const point = row->mapToScene(row->boundingRect().center());
                        sendSceneMouse(QEvent::MouseButtonPress, point, Qt::RightButton, Qt::RightButton);
                        sendSceneMouse(QEvent::MouseButtonRelease, point, Qt::RightButton, Qt::NoButton);
                        waitMs(60);
                    };
                    auto label = [&](QString const& name) {
                        auto* item = visual(name);
                        return item && item->isVisible() ? item->property("text").toString() : QString();
                    };
                    auto pressed = [&](QString const& name) {
                        auto* item = visual(name);
                        bool const available = item && item->isVisible() && item->isEnabled();
                        clickItem(item);
                        return available;
                    };
                    auto inside = [&] {
                        if (!hover || !webCanvas || !hover->property("visible").toBool())
                            return false;
                        QRectF const rect(hover->property("x").toReal(), hover->property("y").toReal(),
                            hover->property("width").toReal(), hover->property("height").toReal());
                        return webCanvas->mapRectToScene(webCanvas->boundingRect()).contains(rect)
                            && !sidebar->mapRectToScene(sidebar->boundingRect()).intersects(rect);
                    };
                    QMetaObject::invokeMethod(actionToast, "dismiss");
                    config->setMotionMode("full");
                    waitMs(120);
                    rightClick(header());
                    waitMs(300);
                    auto* flyout = groupMenu ? groupMenu->property("submenuPopupItem").value<QObject*>() : nullptr;
                    auto hoverGap = [&](QString const& id, QString const& name) {
                        auto* item = visual("menuRow_" + id);
                        if (!item || !flyout)
                            return -1.;
                        sendSceneMouse(QEvent::MouseMove, item->mapToScene(item->boundingRect().center()), Qt::NoButton, Qt::NoButton);
                        waitMs(500);
                        capture(name);
                        if (groupMenu->property("activeSubmenuId") != id || !flyout->property("visible").toBool())
                            return -1.;
                        return flyout->property("x").toReal() + flyout->property("slideOffsetX").toReal()
                            - groupMenu->property("width").toReal();
                    };
                    auto const sleepGap = hoverGap("sleep-menu-group", "sleep");
                    auto const shareGap = hoverGap("sharing", "share");
                    auto const moveGap = hoverGap("move-space", "move");
                    reportStep("sharing.submenu-gap", sleepGap > 0 && sleepGap == shareGap && shareGap == moveGap
                            && !visual("menuRow_share-move"),
                        QString("sleep=%1 share=%2 move=%3").arg(sleepGap).arg(shareGap).arg(moveGap));
                    QMetaObject::invokeMethod(sidebarList, "openTabContextMenu",
                        Q_ARG(QVariant, other), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                    bool const onlyTab = tabContextMenu->property("visible").toBool() && groupMenu && !groupMenu->property("visible").toBool()
                        && flyout && !flyout->property("visible").toBool();
                    QMetaObject::invokeMethod(sidebarList, "openGroupContextMenu", Q_ARG(QVariant, folder),
                        Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                    bool const onlyFolder = groupMenu && groupMenu->property("visible").toBool() && !tabContextMenu->property("visible").toBool();
                    reportStep("sharing.exclusive-menus", onlyTab && onlyFolder, QString("tab=%1 folder=%2").arg(onlyTab).arg(onlyFolder));
                    config->setMotionMode("off");
                    if (groupMenu)
                        QMetaObject::invokeMethod(groupMenu, "closeImmediately");
                    waitMs(120);
                    rightClick(header());
                    bool const blank = menuRow("sharing", "Agents", "");
                    bool const openedMenu = pressed("menuRow_sharing");
                    bool const asked = pressed("submenuRow_share-confirm");
                    bool const guarded = consent && consent->property("visible").toBool()
                        && !consent->property("ready").toBool() && visual("sharingCancel") && visual("sharingCancel")->hasActiveFocus()
                        && consent->property("body").toString().contains("personal logins");
                    pressed("sharingAccept");
                    bool const early = !summary().value("shared").toBool();
                    waitMs(560);
                    bool const ready = consent && consent->property("ready").toBool();
                    capture("consent");
                    pressed("sharingAccept");
                    bool const granted = summary().value("shared").toBool();
                    reportStep("sharing.consent", openedMenu && asked && guarded && early && ready && granted
                            && summary().value("level") == "read-only" && summary().value("remainingMs").toInt() <= 300000,
                        QString("menu=%1 ask=%2 guarded=%3 early=%4 ready=%5 shared=%6 block=%7")
                            .arg(openedMenu).arg(asked).arg(guarded).arg(early).arg(ready).arg(granted).arg(summary().value("blocked").toString()));
                    if (consent && consent->property("visible").toBool())
                        QMetaObject::invokeMethod(consent, "close");
                    if (groupMenu && groupMenu->property("visible").toBool())
                        QMetaObject::invokeMethod(groupMenu, "close");
                    if (!granted)
                        tabMgr->grantAutomation(target, "read-only", "5m");

                    auto* row = itemFor(sidebarList, "rowItemForTab", first);
                    auto* dot = visual("tabAgentDot_" + QString::number(first));
                    bool const quiet = row && dot && dot->isVisible() && header() && !header()->property("glowing").toBool()
                        && !findVisualItem(header(), "sharingPause") && !findVisualItem(row, "sharingTime");
                    bool const strip = show(row) && !label("sharingTime").isEmpty() && label("sharingReply").isEmpty();
                    tabMgr->setCommentSummaryProvider([=](QString const&, QString const& ws, QString const& group, int id) {
                        return ws == space && group == folder && (id < 0 || id == first)
                            ? QVariantMap { { "preview", "<b>Review</b>" }, { "count", 2 }, { "unread", true },
                                { "threadId", "one" }, { "tabId", first } } : QVariantMap {};
                    });
                    waitMs(40);
                    bool const preview = label("sharingReply") == "<b>Review</b>"
                        && visual("sharingReply")->property("textFormat").toInt() == Qt::PlainText;
                    capture("tab");
                    dismiss();
                    tabMgr->setGroupViewMode(folder, "grid");
                    waitMs(100);
                    auto* admittedDot = visual("folderTileAgentDot_" + QString::number(first));
                    auto* ignoredDot = visual("folderTileAgentDot_" + QString::number(excluded));
                    bool const dots = admittedDot && admittedDot->isVisible() && ignoredDot && !ignoredDot->isVisible();
                    bool const tileReply = show(visual("folderTile_" + QString::number(first))) && label("sharingReply") == "<b>Review</b>";
                    reportStep("sharing.mixed-folder-grid", dots && tileReply && summary().value("excluded").toInt() == 1,
                        QString("dots=%1 reply=%2 excluded=%3").arg(dots).arg(tileReply).arg(summary().value("excluded").toInt()));
                    dismiss();
                    tabMgr->setGroupViewMode(folder, "list");
                    tabMgr->setGroupExpanded(folder, false);
                    waitMs(60);
                    bool const folded = header() && header()->property("alert").toBool() && show(header())
                        && label("sharingReply") == "<b>Review</b>" && inside();
                    capture("folder");
                    tabMgr->setCommentSummaryProvider({});
                    waitMs(60);
                    reportStep("sharing.quiet-tab-and-collapsed-comments", quiet && strip && preview && folded && label("sharingReply").isEmpty(),
                        QString("quiet=%1 strip=%2 preview=%3 folded=%4").arg(quiet).arg(strip).arg(preview).arg(folded));
                    show(header());
                    auto const originalSize = quickWin->size();
                    int const originalMinimum = quickWin->minimumWidth();
                    quickWin->setMinimumWidth(500);
                    quickWin->resize(500, 580);
                    waitMs(100);
                    bool const narrow = inside() && label("sharingTitle") == "Desk setup" && label("sharingTime").contains("5m");
                    capture("narrow");
                    quickWin->setMinimumWidth(originalMinimum);
                    quickWin->resize(originalSize);
                    waitMs(80);
                    show(header());
                    qreal const previousScale = sidebar->scale();
                    sidebar->setScale(0.875);
                    show(header());
                    bool const fractional = inside() && !quickWin->grabWindow().isNull();
                    sidebar->setScale(previousScale);
                    show(header());
                    bool const extended = pressed("sharingExtend") && summary().value("remainingMs").toInt() > 1100000;
                    tabMgr->noteSharedActivity(first);
                    bool const fallback = painted(wash()) && wash()->property("tint") == header()->property("effectiveAccent");
                    bool const paused = pressed("sharingPause") && summary().value("paused").toBool()
                        && label("sharingTime").startsWith("Paused") && !painted(wash());
                    bool const resumed = pressed("sharingPause") && !summary().value("paused").toBool() && !painted(wash());
                    reportStep("sharing.card-fit-and-actions", narrow && fractional && extended && paused && resumed,
                        QString("fit=%1 extend=%2 pause=%3 resume=%4 fractional=%5").arg(narrow).arg(extended).arg(paused).arg(resumed).arg(fractional));
                    dismiss();
                    auto const dropPoint = header() ? header()->mapToGlobal(header()->boundingRect().center()) : QPointF(-1, -1);
                    startSidebarDrag(other, "Other", dropPoint);
                    waitMs(600);
                    bool const privateUntilRelease = !tabMgr->tabAutomationSummary(other).value("shared").toBool();
                    QMetaObject::invokeMethod(sidebar, "finishDrag", Q_ARG(QVariant, dropPoint.x()), Q_ARG(QVariant, dropPoint.y()));
                    waitMs(80);
                    bool const enrolled = tabMgr->tabAutomationSummary(other).value("shared").toBool();
                    tabMgr->setTabGroup(other, "");
                    bool const revoked = !tabMgr->tabAutomationSummary(other).value("shared").toBool();
                    reportStep("sharing.deliberate-drop-only", privateUntilRelease && enrolled && revoked,
                        QString("before=%1 enrolled=%2 removed=%3").arg(privateUntilRelease).arg(enrolled).arg(revoked));
                    // Let the list rebuild after moving the tab back out, before
                    // resolving the header and the waiting member by their IDs.
                    waitMs(100);
                    tabMgr->setGroupExpanded(folder, false); // A drag dwell can have opened it.
                    tabMgr->setTabPresentationForTesting(first, "Design notes", {});
                    tabMgr->activateTab(other);
                    tabMgr->setTabAttention(first, "login");
                    waitMs(60);
                    auto folderDot = [&] { return findVisualItem(header(), "sharingFolderDot_" + folder); };
                    bool const collapsed = header() && !header()->property("isExpanded").toBool()
                        && header()->property("alert").toBool() && folderDot() && folderDot()->isVisible();
                    auto const amber = folderDot() ? folderDot()->property("color") : QVariant();
                    capture("needs-you-collapsed");
                    bool const foldedCard = show(header()) && label("sharingAttention") == "Sign in to continue.";
                    dismiss();
                    tabMgr->setGroupExpanded(folder, true);
                    waitMs(160);
                    auto* waitingRow = itemFor(sidebarList, "rowItemForTab", first);
                    auto* waitingDot = findVisualItem(waitingRow, "tabAgentDot_" + QString::number(first));
                    bool const expanded = header() && !header()->property("alert").toBool()
                        && folderDot() && folderDot()->isVisible() && folderDot()->property("color") != amber
                        && waitingDot && waitingDot->isVisible() && waitingDot->property("color") == amber
                        && tabMgr->tabAutomationSummary(excluded).value("waitingTabId").toInt() == -1;
                    capture("needs-you-expanded");
                    capturePolish("same-space-needs-you");
                    bool const memberCard = show(waitingRow) && label("sharingAttention") == "Sign in to continue.";
                    dismiss();
                    reportStep("sharing.attention-placement", collapsed && expanded && foldedCard && memberCard,
                        QString("collapsed=%1 expanded=%2 folder=%3 member=%4").arg(collapsed).arg(expanded).arg(foldedCard).arg(memberCard));
                    int const waiting = summary().value("waitingTabId").toInt();
                    bool const opened = show(header());
                    auto const reason = label("sharingAttention");
                    bool const needsYou = opened && waiting == first && reason == "Sign in to continue.";
                    capture("waiting");
                    bool const jumped = tabMgr->activeTabId() == other && pressed("sharingJump") && tabMgr->activeTabId() == first
                        && summary().value("waitingTabId") == -1;
                    tabMgr->clearSpaceAttention(space);
                    reportStep("sharing.jump-to-waiting-tab", needsYou && jumped,
                        QString("alert=%1 jumped=%2 open=%3 correctId=%4 reason=%5").arg(needsYou).arg(jumped)
                            .arg(opened).arg(waiting == first).arg(reason));
                    dismiss();
                    tabMgr->setTabAgentBusy(first, true);
                    auto const blocked = tabMgr->checkMoveToWorkspace("group", folder, autoWs);
                    rightClick(header());
                    auto const moveRow = "submenuRow_move-group-space:" + autoWs;
                    bool const refused = pressed("menuRow_move-space") && visual(moveRow)
                        && !visual(moveRow)->parentItem()->property("isEnabled").toBool() && !confirmCard->property("visible").toBool();
                    if (groupMenu)
                        QMetaObject::invokeMethod(groupMenu, "close");
                    waitMs(80);
                    tabMgr->setTabAgentBusy(first, false);
                    rightClick(header());
                    bool const pending = pressed("menuRow_move-space") && pressed(moveRow) && confirmCard->property("visible").toBool();
                    waitMs(560);
                    bool const settled = confirmCard->property("settled").toBool();
                    tabMgr->setTabAgentBusy(first, true);
                    QMetaObject::invokeMethod(confirmCard, "confirmMove");
                    tabMgr->setTabAgentBusy(first, false);
                    reportStep("sharing.busy-before-and-after-confirm", refused && pending && settled && tabMgr->groupWorkspaceId(folder) == space
                            && blocked.value("message") == "Pause agents before moving this folder.",
                        QString("refused=%1 pending=%2 settled=%3").arg(refused).arg(pending).arg(settled));
                    show(header());
                    bool const stopped = pressed("sharingStop") && !summary().value("shared").toBool() && !painted(wash());
                    reportStep("sharing.stop", stopped, {});
                    dismiss();

                    auto manage = [&](QString const& action) {
                        return tabMgr->manageAutomation(target, action, summary().value("generation").toULongLong());
                    };
                    QColor const green("#9ECE6A");
                    tabMgr->setGroupColor(folder, green);
                    tabMgr->setGroupSleepLevel(folder, "unload", "2h");
                    bool const timed = tabMgr->grantAutomation(target, "full-control", "1h") && manage("extend");
                    QMetaObject::invokeMethod(actionToast, "dismiss");
                    waitMs(200);
                    rightClick(header());
                    bool const compact = menuRow("sleep-menu-group", "Sleep", "Unload 2h")
                        && menuRow("sharing", "Agents", "Control · 75m");
                    capture("agents-menu-row");
                    if (groupMenu)
                        QMetaObject::invokeMethod(groupMenu, "closeImmediately");
                    manage("pause");
                    rightClick(header());
                    bool const pauseLabel = menuRow("sharing", "Agents", "Paused");
                    if (groupMenu)
                        QMetaObject::invokeMethod(groupMenu, "closeImmediately");
                    manage("resume");
                    reportStep("sharing.agents-menu", blank && timed && compact && pauseLabel,
                        QString("blank=%1 timed=%2 compact=%3 paused=%4").arg(blank).arg(timed).arg(compact).arg(pauseLabel));

                    tabMgr->setGroupExpanded(folder, false);
                    waitMs(180);
                    bool const card = show(header());
                    waitMs(250);
                    auto* icon = visual("sharingIcon");
                    auto* memory = visual("sharingMemory");
                    auto* timeLabel = visual("sharingTime");
                    auto* control = visual("sharingLevel_full-control");
                    auto const usage = tabMgr->folderUsage(folder);
                    auto const memoryText = label("sharingMemory");
                    bool const anatomy = card && inside() && icon && icon->property("color").value<QColor>() == green
                        && label("sharingSubtitle").startsWith("2 tabs") && usage.value("count") == 2
                        && memory && timeLabel && control && control->property("active").toBool()
                        && control->property("label") == "Control site" && visual("sharingLevel_read-only") && visual("sharingLevel_browse_site")
                        && memoryText == TabMemorySampler::formatBytes(usage.value("bytes").toLongLong()) + " · " + usage.value("states").toString()
                        && memory->mapToScene({}).y() > control->mapToScene({}).y()
                        && timeLabel->mapToScene({}).y() > memory->mapToScene({}).y()
                        && label("sharingTime").startsWith("Control site") && timeLabel->x() == 0;
                    reportStep("sharing.folder-card", anatomy, label("sharingSubtitle") + " / " + memoryText + " / " + label("sharingTime"));
                    capturePolish("folder-hover-card");
                    dismiss();

                    config->setMotionMode("full");
                    QElapsedTimer elapsed;
                    elapsed.start();
                    tabMgr->noteSharedActivity(first);
                    waitMs(160);
                    bool const tinted = painted(wash()) && wash()->property("tint").value<QColor>() == green
                        && wash()->width() == header()->property("pillWidth").toReal() && wash()->height() == header()->height()
                        && !tabMgr->tabById(first)->agentBusy;
                    capture("silk-breath-active-folder");
                    tabMgr->setGroupExpanded(folder, true);
                    waitMs(360);
                    auto tabWash = [&](int id) { return findVisualItem(itemFor(sidebarList, "rowItemForTab", id), "sharingWash"); };
                    bool const exactGlow = !painted(wash()) && painted(tabWash(first)) && !painted(tabWash(excluded))
                        && tabWash(first)->property("tint").value<QColor>() == green;
                    capturePolish("silk-breath-expanded-active-tab");
                    bool const immediate = tabMgr->finishSharedActivity({ first }, nullptr) == 1 && !painted(tabWash(first));
                    reportStep("sharing.exact-tab-and-finish", exactGlow && immediate,
                        QString("expanded=%1 finish=%2").arg(exactGlow).arg(immediate));
                    tabMgr->setGroupExpanded(folder, false);
                    waitMs(240);
                    elapsed.restart();
                    tabMgr->noteSharedActivity(first);
                    waitMs(24000);
                    bool const linger = painted(wash()) && summary().value("working").toBool();
                    bool const faded = waitUntil([&] { return !painted(wash()); }, 2500)
                        && !summary().value("working").toBool() && elapsed.elapsed() >= 24990;
                    config->setMotionMode("reduced");
                    tabMgr->noteSharedActivity(first);
                    waitMs(80);
                    auto* shape = wash() ? qobject_cast<QQuickItem*>(wash()->property("item").value<QObject*>()) : nullptr;
                    bool const calm = shape && qAbs(shape->opacity() - 0.7) < 0.01;
                    bool const clear = manage("stop") && !painted(wash());
                    reportStep("sharing.silk-breath", fallback && tinted && linger && faded && calm && clear,
                        QString("accent=%1 tint=%2 linger=%3 faded=%4 reduced=%5 clear=%6 elapsed=%7")
                            .arg(fallback).arg(tinted).arg(linger).arg(faded).arg(calm).arg(clear).arg(elapsed.elapsed()));
                    config->setMotionMode("off");

                    // Background model pages stay unloaded. No public network is
                    // needed to exercise human consent, placement or revocation.
                    int const individual = tabMgr->createTab("about:blank", false);
                    tabMgr->setTabLoaded(individual, false);
                    tabMgr->setTabUrlForTesting(individual, "https://example.com/guide");
                    tabMgr->setTabPresentationForTesting(individual, "Travel guide", {});
                    auto const singleKey = "tab:" + QString::number(individual);
                    auto singleRow = [&] { return itemFor(sidebarList, "rowItemForTab", individual); };
                    waitMs(120);
                    rightClick(singleRow());
                    waitMs(300);
                    bool const options = pressed("menuRow_sharing") && pressed("menuChip_share-1h")
                        && pressed("submenuRow_share-full-control");
                    capture("tab-menu");
                    bool const chose = pressed("submenuRow_share-confirm");
                    waitMs(560);
                    pressed("sharingAccept");
                    auto const individualInfo = tabMgr->automationSummary(singleKey);
                    bool const singleShared = individualInfo.value("shared").toBool()
                        && individualInfo.value("level") == "full-control" && individualInfo.value("remainingMs").toLongLong() > 3500000
                        && config->spaceAutomationMatchingDomain(space, "https://example.com/guide").isEmpty();
                    tabMgr->noteSharedActivity(individual);
                    bool const singleCue = painted(findVisualItem(singleRow(), "sharingWash"));
                    bool const cardShown = show(singleRow()) && label("sharingTime").contains("Control site");
                    capture("tab-card");
                    dismiss();
                    rightClick(singleRow());
                    bool const hour = menuRow("sharing", "Agents", "Control · 1h");
                    bool const managing = pressed("menuRow_sharing");
                    waitMs(120);
                    capture("manage");
                    auto* controlRow = visual("submenuRow_share-full-control");
                    auto* checkMark = controlRow ? findVisualItem(controlRow, "submenuCheckMark") : nullptr;
                    bool const checkedControl = checkMark && checkMark->isVisible();
                    bool const changed = pressed("submenuRow_share-browse_site");
                    auto const adjusted = tabMgr->automationSummary(singleKey);
                    reportStep("sharing.live-level", managing && checkedControl && changed && adjusted.value("shared").toBool()
                        && adjusted.value("level") == "browse_site" && adjusted.value("remainingMs").toLongLong() > 3500000
                        && adjusted.value("remainingMs").toLongLong() <= individualInfo.value("remainingMs").toLongLong(),
                        QString("menu=%1 checked=%2 changed=%3 level=%4").arg(managing).arg(checkedControl).arg(changed).arg(adjusted.value("level").toString()));
                    bool const ended = tabMgr->manageAutomation(singleKey, "stop", adjusted.value("generation").toULongLong());
                    reportStep("sharing.single-tab", options && chose && singleShared && cardShown && ended
                            && singleCue && hour && !painted(findVisualItem(singleRow(), "sharingWash")),
                        QString("options=%1 chose=%2 shared=%3 card=%4 ended=%5").arg(options).arg(chose).arg(singleShared).arg(cardShown).arg(ended));
                    auto const empty = tabMgr->createGroup("Travel plans", true);
                    auto const emptyKey = "folder:" + empty;
                    auto emptyRow = [&] { return itemFor(sidebarList, "rowItemForGroup", empty); };
                    waitMs(120);
                    rightClick(emptyRow());
                    bool const emptyMenu = pressed("menuRow_sharing");
                    capture("empty");
                    bool const emptyChose = pressed("submenuRow_share-confirm");
                    waitMs(560);
                    pressed("sharingAccept");
                    bool const emptyGranted = tabMgr->automationSummary(emptyKey).value("shared").toBool();
                    auto const point = emptyRow() ? emptyRow()->mapToGlobal(emptyRow()->boundingRect().center()) : QPointF(-1, -1);
                    startSidebarDrag(individual, "Travel guide", point);
                    waitMs(600);
                    QMetaObject::invokeMethod(sidebar, "finishDrag", Q_ARG(QVariant, point.x()), Q_ARG(QVariant, point.y()));
                    waitMs(120);
                    bool const added = tabMgr->tabAutomationSummary(individual).value("shared").toBool();
                    show(emptyRow());
                    capture("drop-in");
                    dismiss();
                    tabMgr->setTabGroup(individual, "");
                    bool const gone = !tabMgr->tabAutomationSummary(individual).value("shared").toBool();
                    waitMs(120);
                    show(emptyRow());
                    capture("drop-out");
                    dismiss();
                    reportStep("sharing.empty-folder", emptyMenu && emptyChose && emptyGranted && added && gone,
                        QString("menu=%1 chose=%2 granted=%3 added=%4 gone=%5").arg(emptyMenu).arg(emptyChose).arg(emptyGranted).arg(added).arg(gone));
                    tabMgr->closeTab(individual);
                    tabMgr->closeGroup(empty);
                    waitMs(100);

                    int const named = tabMgr->createTab(url + "named", false);
                    int const front = tabMgr->createTab(url + "front", false);
                    tabMgr->setTabEssential(named, true);
                    tabMgr->setTabEssential(front, true);
                    auto const stack = tabMgr->stackTabs(named, front);
                    tabMgr->activateTab(named);
                    bool const loaded = waitTabLoadedUrl(named, "sharing=named");
                    tabMgr->setTabPresentationForTesting(named, "Named member", {});
                    waitMs(80);
                    auto tile = [&] { return itemFor(grid, "tileForStack", stack); };
                    rightClick(tile());
                    bool const picked = menuRow("sharing", "Agents", "") && pressed("menuRow_sharing")
                        && pressed("submenuRow_share-member:" + QString::number(named))
                        && pressed("submenuRow_share-browse_site");
                    capture("essential-menu");
                    bool const confirmed = pressed("submenuRow_share-confirm");
                    waitMs(560);
                    pressed("sharingAccept");
                    tabMgr->activateTab(front);
                    waitMs(120);
                    auto const namedKey = "essential:" + QString::number(named);
                    bool const one = confirmed && tabMgr->automationSummary(namedKey).value("level") == "browse_site"
                        && !tabMgr->automationSummary("essential:" + QString::number(front)).value("shared").toBool();
                    bool const exact = loaded && tabMgr->activeTabId() == front && show(tile()) && hover->property("detailKey") == namedKey && label("sharingTitle") == "Named member";
                    capture("stack");
                    reportStep("sharing.stack-named-member", picked && one && exact,
                        QString("picked=%1 one=%2 exact=%3 title=%4 loaded=%5").arg(picked).arg(one).arg(exact).arg(label("sharingTitle")).arg(loaded));
                    dismiss();
                    config->setSpaceSharedOnly(space, false);
                    QObject job;
                    auto const research = tabMgr->createResearchFolder(space, "Research", &job, "Rune");
                    int const saved = tabMgr->createTabInGroup(research, url + "saved", false);
                    waitMs(100);
                    int const count = tabMgr->archivedCount();
                    bool const archive = show(itemFor(sidebarList, "rowItemForGroup", research)) && pressed("sharingArchive");
                    waitMs(560);
                    pressed("sharingAccept");
                    reportStep("sharing.research-archive", archive && !tabMgr->tabById(saved) && !tabMgr->groupById(research)
                            && tabMgr->archivedCount() == count + 1,
                        QString("archive=%1 added=%2").arg(archive).arg(tabMgr->archivedCount() - count));
                    dismiss();
                    config->setSpaceLoginsMode(space, "sandboxed");
                    waitMs(120);
                    auto hidden = [&] {
                        rightClick(header());
                        bool const absent = !visual("menuRow_sharing") && !visual("menuRow_share-move")
                            && !sidebar->property("sharingUi").value<QObject*>() && !visual("sharingPause");
                        auto* accessible = header() ? QAccessible::queryAccessibleInterface(header()) : nullptr;
                        bool const clean = accessible && accessible->text(QAccessible::Description).isEmpty();
                        if (groupMenu)
                            QMetaObject::invokeMethod(groupMenu, "close");
                        return absent && clean;
                    };
                    bool const sandbox = hidden();
                    config->setSpaceLoginsMode(space, "shared");
                    config->setAutomationEnabled(false);
                    waitMs(100);
                    bool const off = hidden();
                    reportStep("sharing.private-and-off", sandbox && off, QString("private=%1 off=%2").arg(sandbox).arg(off));
                }

                qInstallMessageHandler(prevSoHandler);
                int const totalWarnings = static_cast<int>(qmlWarnings.size()) + soQtWarnings + soBindingLoops;
                bool const checkT = rmOpenInstant && rmCloseInstant && totalWarnings == 0 && soBindingLoops == 0;
                reportStep(QStringLiteral("T.reduced-motion-instant-zero-warnings"), checkT,
                    QStringLiteral("open=%1 close=%2 warnings=%3 bindingLoops=%4")
                        .arg(rmOpenInstant).arg(rmCloseInstant).arg(totalWarnings).arg(soBindingLoops));

                if (soFailures > 0 || totalWarnings > 0) {
                    std::cerr << "ravel-shell: verify-space-organizer FAILED (" << soFailures
                              << " check(s) failed, warnings=" << totalWarnings
                              << ", bindingLoops=" << soBindingLoops << ")\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-space-organizer OK (" << soChecks << "/" << soChecks << " checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
