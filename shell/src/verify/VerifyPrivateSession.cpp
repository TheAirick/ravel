#include "automation/AuthReadService.h"
#include "config/RavelConfig.h"
#include "engine/PrivateSessionKeeper.h"
#include "engine/PrivateSessionOwner.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "model/AgentSessionStore.h"
#include "model/DownloadsManager.h"
#include "model/TabManager.h"
#include "verify/AgentModeBenchmark.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonObject>
#include <QLatin1Char>
#include <QList>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVector>

#include <iostream>
#include <unistd.h>

namespace Ravel {

// RAV-54 Step A (`--verify-private-session`): a Sandboxed login survives unloading every
// Sandboxed tab, and Ravel holds no private session when no Sandboxed Space could use one.
// Merge gate for later RAV-54 steps (AGENTS.md §4).
bool runVerifyPrivateSession(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& authReadService = *ctx.authReadService;
        auto& privateSessionKeeper = *ctx.privateSessionKeeper;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto* rootWindow = engine.rootObjects().first();
                int keeperFailures = 0;
                int keeperChecks = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    ++keeperChecks;
                    reportVerifyStep("verify-private-session", name, ok, detail, keeperFailures);
                };
                auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
                    return verifyWaitUntil(pred, timeoutMs, 10, 20);
                };
                auto settle = [&](int ms) { waitUntil([]() { return false; }, ms); };
                auto applyConfig = [&]() {
                    config->flushPendingWrites();
                    settle(60);
                };
                auto yesNo = [](bool b) { return b ? QStringLiteral("true") : QStringLiteral("false"); };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                if (!tabMgr || !verifyConfigSandboxDir) {
                    std::cerr << "ravel-shell: verify-private-session FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }
                if (qEnvironmentVariableIsSet("RAVEL_BENCH_PORT")) {
                    auto const space = tabMgr->activeWorkspaceId();
                    config->setAutomationEnabled(true);
                    config->setSpaceAutomationTrust(space, "full-control");
                    config->setSpaceAutomationAllowAuth(space, true);
                    config->addSpaceAutomationDomain(space, "127.0.0.1");
                    applyConfig();
                    bool const ok = benchmarkAgentPages(*tabMgr, qEnvironmentVariableIntValue("RAVEL_BENCH_PORT"));
                    std::cout << (ok ? "BENCH OK" : "BENCH FAILED") << std::endl;
                    QCoreApplication::exit(ok && qmlWarnings.isEmpty() ? 0 : 1);
                    return;
                }
                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-private-session FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }
                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const setUrl = baseUrl + QStringLiteral("/rav54-set");
                QString const whoUrl = baseUrl + QStringLiteral("/rav54-who");

                auto authRead = [&](QString const& space, QString const& url) -> QJsonObject {
                    QJsonObject result;
                    bool done = false;
                    Ravel::AuthReadRequestParams params;
                    params.space = space;
                    params.url = url;
                    params.timeoutMs = 15000;
                    authReadService.startAuthRead(params, [&](QJsonObject const& res) {
                        result = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 20000);
                    // Each read closes its offscreen view on a later tick; let that happen.
                    waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 5000);
                    return result;
                };
                auto readState = [](QJsonObject const& res) -> QString {
                    QString const text = res.value(QStringLiteral("text")).toString() + res.value(QStringLiteral("markdown")).toString();
                    if (text.contains(QStringLiteral("RAV54-STATE: member-page")))
                        return QStringLiteral("member");
                    if (text.contains(QStringLiteral("RAV54-STATE: guest-page")))
                        return QStringLiteral("guest");
                    return QStringLiteral("error:") + res.value(QStringLiteral("status")).toString() + QLatin1Char('/')
                        + res.value(QStringLiteral("reason")).toString();
                };
                auto sandboxedTabIds = [&]() {
                    QVector<int> ids;
                    for (int row = 0; row < tabMgr->rowCount(); ++row) {
                        int const tid = tabMgr->data(tabMgr->index(row, 0), Ravel::TabManager::TabIdRole).toInt();
                        if (tabMgr->isTabInSandboxedSpace(tid))
                            ids.append(tid);
                    }
                    return ids;
                };
                QString const personalId = tabMgr->activeWorkspaceId();

                // 1. No Sandboxed Space (automation on, Automation Space shared): nothing is held and
                //    no private session exists at all.
                config->setAutomationEnabled(true);
                config->setAutomationSpaceEnabled(true);
                applyConfig();
                QString const autoId = tabMgr->ensureAutomationSpace();
                config->setSpaceAutomationTrust(autoId, QStringLiteral("read-only"));
                config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                // RAV-130: the Automation Space only uses the person's logins when it may.
                config->setSpaceAutomationAllowAuth(autoId, true);
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                applyConfig();
                bool const noSandboxNothingHeld = !tabMgr->hasAnySandboxedSpace() && !privateSessionKeeper.isHolding()
                    && !Ravel::PrivateSessionKeeper::privateSessionExists();
                reportStep(QStringLiteral("1.no-sandboxed-space-no-session"), noSandboxNothingHeld,
                    QStringLiteral("sandboxedSpace=%1 held=%2 privateSession=%3 autoSpace=%4")
                        .arg(yesNo(tabMgr->hasAnySandboxedSpace()))
                        .arg(yesNo(privateSessionKeeper.isHolding()))
                        .arg(yesNo(Ravel::PrivateSessionKeeper::privateSessionExists()))
                        .arg(autoId));

                // 2. Held only while needed, and upstream destroys it once released (no view used it yet).
                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                applyConfig();
                bool const emptySandboxReleased = !privateSessionKeeper.isHolding();
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                applyConfig();
                bool const releasedWhenShared = waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000)
                    && !Ravel::PrivateSessionKeeper::privateSessionExists();
                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                applyConfig();
                bool const emptyAgainReleased = !privateSessionKeeper.isHolding();
                // Automation Space turned off: it no longer counts, so nothing is held.
                config->setAutomationSpaceEnabled(false);
                applyConfig();
                bool const releasedWhenAutoSpaceOff = waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                config->setAutomationSpaceEnabled(true);
                applyConfig();
                bool const emptyAutomationReleased = !privateSessionKeeper.isHolding();
                // Automation off: a Sandboxed user Space with no tabs needs nothing; one of its tabs does.
                config->setAutomationEnabled(false);
                applyConfig();
                QString const userSbId = tabMgr->createWorkspace(QStringLiteral("Keeper Sandbox"));
                config->setSpaceLoginsMode(userSbId, QStringLiteral("sandboxed"));
                applyConfig();
                tabMgr->switchWorkspace(personalId);
                settle(60);
                bool const offNoTabsReleased = tabMgr->hasAnySandboxedSpace()
                    && waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                int const userSbTab = tabMgr->createTabInWorkspace(userSbId, whoUrl, false);
                bool const offWithTabHeld = userSbTab >= 0 && waitUntil([&]() { return privateSessionKeeper.isHolding(); }, 2000);
                tabMgr->closeTab(userSbTab);
                bool const offTabClosedReleased = waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                tabMgr->switchWorkspace(personalId);
                tabMgr->deleteWorkspace(userSbId);
                config->setAutomationEnabled(true);
                applyConfig();
                bool const onReleased = !privateSessionKeeper.isHolding();
                bool const step2Ok = emptySandboxReleased && releasedWhenShared && emptyAgainReleased && releasedWhenAutoSpaceOff
                    && emptyAutomationReleased && offNoTabsReleased && offWithTabHeld && offTabClosedReleased && onReleased;
                reportStep(QStringLiteral("2.held-only-while-needed"), step2Ok,
                    QStringLiteral("sandboxed=%1 sharedReleased=%2 again=%3 autoSpaceOff=%4 autoSpaceOn=%5 automationOffNoTabs=%6 automationOffWithTab=%7 tabClosed=%8 automationOn=%9")
                        .arg(yesNo(emptySandboxReleased), yesNo(releasedWhenShared), yesNo(emptyAgainReleased), yesNo(releasedWhenAutoSpaceOff),
                            yesNo(emptyAutomationReleased), yesNo(offNoTabsReleased), yesNo(offWithTabHeld), yesNo(offTabClosedReleased), yesNo(onReleased)));

                {
                    auto const privateId = tabMgr->createWorkspace("Private sharing check");
                    config->setSpaceLoginsMode(privateId, "sandboxed");
                    config->setSpaceSharedOnly(privateId, true);
                    config->setSpaceAutomationTrust(privateId, "full-control");
                    config->setSpaceAutomationAllowAuth(privateId, true);
                    config->addSpaceAutomationDomain(privateId, "127.0.0.1");
                    // Simulate a read before the store has published the reservation.
                    // Hold the same fresh jar across denial and the person's claim.
                    {
                        RavelWebApplication::the().reset_private_browsing_session();
                        auto session = WebView::Application::session_for_new_view(WebView::IsPrivate::Yes);
                        PrivateSessionOwner::reserveForPerson(false);
                        int const requests = verifyPeekHttpServer.requestCount();
                        auto const result = authRead(autoId, whoUrl);
                        PrivateSessionOwner::reserveForPerson(true);
                        auto const owner = PrivateSessionOwner::claim(privateId);
                        reportStep("2.denied-read-leaves-owner-free", result.value("reason") == "session_unavailable"
                                && owner.ptr() == session.ptr() && requests == verifyPeekHttpServer.requestCount(),
                            QString("denied=%1 sameSession=%2").arg(result.value("reason").toString()).arg(owner.ptr() == session.ptr()));
                    }
                    int const id = tabMgr->createTabInWorkspace(privateId, whoUrl, false);
                    auto const group = tabMgr->addTabToNewGroup(id, "Private");
                    reportStep("2.private-sharing-refused", !group.isEmpty() && tabMgr->isWorkspaceSandboxed(privateId)
                            && !tabMgr->grantAutomation("folder:" + group, "read-only", "5m")
                            && tabMgr->effectiveTabAutomationPolicy(id) == TabManager::AutomationAccess::Denied,
                        QStringLiteral("private=%1").arg(tabMgr->isWorkspaceSandboxed(privateId)));
                    int const login = tabMgr->createTabInWorkspace(privateId, setUrl, true);
                    bool const signedIn = waitUntil([&] {
                        auto* view = tabMgr->webViewForTab(login);
                        return view && view->privateSession() && !view->isLoading() && view->committedUrl().contains("/rav54-set");
                    }, 8000);
                    settle(200);
                    int const before = verifyPeekHttpServer.requestCount();
                    auto const blocked = authRead(autoId, whoUrl);
                    int const probe = tabMgr->createTabInWorkspace(autoId, whoUrl, true);
                    settle(400);
                    auto const* page = tabMgr->webViewForTab(probe);
                    reportStep("2.no-cross-space-private-cookie", signedIn && probe > 0
                            && (!page || !page->hasLivePageView()) && blocked.value("reason") == "session_unavailable"
                            && before == verifyPeekHttpServer.requestCount(),
                        QString("privateLogin=%1 denied=%2 requests=%3").arg(signedIn).arg(blocked.value("reason").toString())
                            .arg(verifyPeekHttpServer.requestCount() - before));
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->closeTab(probe);
                    tabMgr->closeTab(login);
                    tabMgr->closeTab(id);
                    tabMgr->deleteWorkspace(privateId);
                }

                // 3. Sign in by fixture in a Sandboxed (Automation Space) tab, unload every Sandboxed tab,
                //    then read --auth: the login cookie is still sent. RAV-130: AgentSessionStore owns the
                //    session too, so it stops here; from now on this is about the keeper alone.
                AgentSessionStore::instance()->shutdown();
                int const signInTab = tabMgr->createTabInWorkspace(autoId, setUrl, true);
                bool const signedInTab = waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(signInTab);
                    return v && v->hasLivePageView() && !v->isLoading() && v->committedUrl().contains(QStringLiteral("/rav54-set"))
                        && v->privateSession();
                }, 8000);
                QJsonObject const readBefore = authRead(autoId, whoUrl);
                QString const stateBefore = readState(readBefore);
                bool const sandboxedRead = readBefore.value(QStringLiteral("logins")).toString() == QStringLiteral("sandboxed");
                auto const sessionBefore = privateSessionKeeper.heldSessionId();

                tabMgr->switchWorkspace(personalId);
                settle(100);
                QVector<int> const sbTabs = sandboxedTabIds();
                for (int tid : sbTabs)
                    tabMgr->unloadTab(tid);
                bool const allUnloaded = !sbTabs.isEmpty() && waitUntil([&]() {
                    for (int tid : sbTabs) {
                        auto* v = tabMgr->webViewForTab(tid);
                        if (!tabMgr->isTabUnloaded(tid) || (v && v->hasLivePageView()))
                            return false;
                    }
                    return authReadService.activeJobCount() == 0;
                }, 8000);
                settle(500);
                // Diagnostic only: references besides the keeper's. With 1 the keeper is the only thing
                // keeping the jar alive; more means something upstream still holds it too.
                unsigned const refsWhileUnloaded = privateSessionKeeper.heldSessionRefCount();
                // References held by upstream alone. Before pin a50b56e4 a private RequestServer kept one
                // for good, so the jar outlived its tabs even without the keeper and the cookie check
                // below couldn't fail on its own. Now upstream holds none, so the check is live and a
                // negative control (keeper released -> signed out) proves the keeper is what keeps the login.
                unsigned const upstreamRefs = refsWhileUnloaded > 0 ? refsWhileUnloaded - 1 : 0;
                bool const cookieCheckLive = refsWhileUnloaded > 0 && upstreamRefs == 0;
                QJsonObject const readAfter = authRead(autoId, whoUrl);
                QString const stateAfter = readState(readAfter);
                bool const sameSession = privateSessionKeeper.isHolding() && privateSessionKeeper.heldSessionId() == sessionBefore
                    && privateSessionKeeper.holdsCurrentPrivateSession();
                QString controlDetail = QStringLiteral("skipped (upstream still holds the session)");
                bool controlOk = true;
                if (cookieCheckLive) {
                    privateSessionKeeper.setTabManager(nullptr);
                    privateSessionKeeper.setConfig(nullptr);
                    privateSessionKeeper.refresh();
                    bool const goneWithoutKeeper = !privateSessionKeeper.isHolding()
                        && waitUntil([&]() { return !Ravel::PrivateSessionKeeper::privateSessionExists(); }, 2000);
                    QString const stateWithoutKeeper = readState(authRead(autoId, whoUrl));
                    privateSessionKeeper.setConfig(config);
                    privateSessionKeeper.setTabManager(tabMgr);
                    privateSessionKeeper.refresh();
                    controlOk = goneWithoutKeeper && stateWithoutKeeper == QStringLiteral("guest")
                        && privateSessionKeeper.holdsCurrentPrivateSession();
                    controlDetail = QStringLiteral("sessionGone=%1 readWithoutKeeper=%2")
                                        .arg(yesNo(goneWithoutKeeper), stateWithoutKeeper);
                }
                bool const step3Ok = signedInTab && sandboxedRead && stateBefore == QStringLiteral("member") && allUnloaded
                    && stateAfter == QStringLiteral("member") && sameSession && controlOk;
                reportStep(QStringLiteral("3.login-survives-full-unload"), step3Ok,
                    QStringLiteral("signedInTab=%1 logins=%2 before=%3 sandboxedTabs=%4 allUnloaded=%5 after=%6 sameSessionAndCurrent=%7 sessionRefs=%8 upstreamRefs=%9 cookieCheck=%10 control=%11")
                        .arg(yesNo(signedInTab))
                        .arg(readBefore.value(QStringLiteral("logins")).toString())
                        .arg(stateBefore)
                        .arg(sbTabs.size())
                        .arg(yesNo(allUnloaded))
                        .arg(stateAfter)
                        .arg(yesNo(sameSession))
                        .arg(refsWhileUnloaded)
                        .arg(upstreamRefs)
                        .arg(cookieCheckLive ? QStringLiteral("live") : QStringLiteral("not-live (upstream keeps the jar alive on this pin; keeper checks still apply)"))
                        .arg(controlDetail));

                // 4. Clear Sandbox wipes it: the keeper drops the old jar and the next read is signed out.
                tabMgr->clearSandbox();
                settle(100);
                bool const renewed = privateSessionKeeper.isHolding() && privateSessionKeeper.heldSessionId() != sessionBefore
                    && privateSessionKeeper.holdsCurrentPrivateSession();
                QString const stateAfterClear = readState(authRead(autoId, whoUrl));
                reportStep(QStringLiteral("4.clear-sandbox-drops-old-jar"), renewed && stateAfterClear == QStringLiteral("guest"),
                    QStringLiteral("renewed=%1 afterClear=%2").arg(yesNo(renewed)).arg(stateAfterClear));

                // 5. No Sandboxed Space left: nothing is held.
                tabMgr->closeTab(signInTab);
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                applyConfig();
                bool const finalReleased = !tabMgr->hasAnySandboxedSpace()
                    && waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                reportStep(QStringLiteral("5.released-without-sandboxed-space"), finalReleased,
                    QStringLiteral("sandboxedSpace=%1 held=%2 upstreamStillHasOne=%3 (informational)")
                        .arg(yesNo(tabMgr->hasAnySandboxedSpace()))
                        .arg(yesNo(privateSessionKeeper.isHolding()))
                        .arg(yesNo(Ravel::PrivateSessionKeeper::privateSessionExists())));

                // 6. Closing the last Sandboxed tab ends the private session at once, but a download it
                //    started stays in the Downloads list: it can finish, or be cancelled, and
                //    Clear Sandbox takes it off the list.
                config->setAutomationEnabled(false);
                applyConfig();
                QString const dlSpace = tabMgr->createWorkspace(QStringLiteral("Download Sandbox"));
                config->setSpaceLoginsMode(dlSpace, QStringLiteral("sandboxed"));
                applyConfig();
                tabMgr->switchWorkspace(personalId);
                auto* downloads = Ravel::DownloadsManager::instance();
                QString const slowUrl = baseUrl + QStringLiteral("/slow-download");
                auto slowItems = [&]() {
                    QList<QVariantMap> found;
                    for (QVariant const& item : downloads->items()) {
                        if (item.toMap().value(QStringLiteral("url")).toString().startsWith(slowUrl))
                            found.append(item.toMap());
                    }
                    return found;
                };
                auto newestState = [&]() {
                    auto const found = slowItems();
                    return found.isEmpty() ? QStringLiteral("none") : found.first().value(QStringLiteral("state")).toString();
                };
                // Starts a slow Sandboxed download, closes its tab and waits for the session to end.
                auto downloadOutlivesTab = [&](QString const& query, qsizetype expectedItems) {
                    int const tab = tabMgr->createTabInWorkspace(dlSpace, slowUrl + query, true);
                    bool const started = waitUntil([&]() {
                        return slowItems().size() == expectedItems && newestState() == QStringLiteral("downloading")
                            && slowItems().first().value(QStringLiteral("receivedBytes")).toLongLong() > 0;
                    }, 8000);
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->closeTab(tab);
                    bool const ended = waitUntil([&]() { return !Ravel::PrivateSessionKeeper::privateSessionExists(); }, 8000);
                    settle(300);
                    return started && ended;
                };
                bool const firstOutlives = downloadOutlivesTab(QStringLiteral("?first"), 1);
                QString const stateAfterClose = newestState();
                verifyPeekHttpServer.finishSlowDownloads();
                bool const finished = waitUntil([&]() { return newestState() == QStringLiteral("completed"); }, 8000);
                QString const savedPath = slowItems().isEmpty() ? QString() : slowItems().first().value(QStringLiteral("destinationPath")).toString();
                qint64 const savedBytes = QFileInfo(savedPath).size();
                reportStep(QStringLiteral("6.download-outlives-last-sandboxed-tab"),
                    firstOutlives && stateAfterClose == QStringLiteral("downloading") && finished
                        && savedBytes == Ravel::LoopbackVerifyHttpServer::kSlowDownloadBytes,
                    QStringLiteral("sessionEnded=%1 afterClose=%2 finished=%3 savedBytes=%4")
                        .arg(yesNo(firstOutlives), stateAfterClose, yesNo(finished)).arg(savedBytes));

                bool const secondOutlives = downloadOutlivesTab(QStringLiteral("?second"), 2);
                QString const cancelPath = slowItems().isEmpty() ? QString() : slowItems().first().value(QStringLiteral("destinationPath")).toString();
                bool const cancelled = !slowItems().isEmpty() && downloads->cancelDownload(slowItems().first().value(QStringLiteral("id")).toString());
                verifyPeekHttpServer.finishSlowDownloads();
                settle(700);
                QString const stateAfterCancel = newestState();
                qsizetype const filesLeft = QFileInfo(cancelPath).dir().entryList({ QStringLiteral("*slow-download*") }, QDir::Files | QDir::Hidden).size();
                tabMgr->clearSandbox();
                settle(100);
                reportStep(QStringLiteral("7.outliving-download-cancel-and-clear"),
                    secondOutlives && cancelled && stateAfterCancel == QStringLiteral("cancelled") && filesLeft == 1 && slowItems().isEmpty(),
                    QStringLiteral("sessionEnded=%1 cancelled=%2 state=%3 filesLeft=%4 (only the finished one) listedAfterClear=%5")
                        .arg(yesNo(secondOutlives), yesNo(cancelled), stateAfterCancel).arg(filesLeft).arg(slowItems().size()));

                // A download that is done leaves the list with the session; its file stays.
                int const doneTab = tabMgr->createTabInWorkspace(dlSpace, slowUrl + QStringLiteral("?third"), true);
                bool const doneStarted = waitUntil([&]() { return newestState() == QStringLiteral("downloading"); }, 8000);
                verifyPeekHttpServer.finishSlowDownloads();
                bool const done = doneStarted && waitUntil([&]() { return newestState() == QStringLiteral("completed"); }, 8000);
                QString const donePath = slowItems().isEmpty() ? QString() : slowItems().first().value(QStringLiteral("destinationPath")).toString();
                tabMgr->switchWorkspace(personalId);
                tabMgr->closeTab(doneTab);
                bool const doneGone = waitUntil([&]() { return !Ravel::PrivateSessionKeeper::privateSessionExists() && slowItems().isEmpty(); }, 8000);
                reportStep(QStringLiteral("8.finished-download-leaves-list-with-last-tab"),
                    done && doneGone && QFileInfo(donePath).size() == Ravel::LoopbackVerifyHttpServer::kSlowDownloadBytes,
                    QStringLiteral("completed=%1 offTheList=%2 fileBytes=%3").arg(yesNo(done), yesNo(doneGone)).arg(QFileInfo(donePath).size()));
                tabMgr->deleteWorkspace(dlSpace);

                reportStep(QStringLiteral("9.qml-warnings"), qmlWarnings.isEmpty(),
                    QStringLiteral("warnings=%1").arg(qmlWarnings.size()));

                if (keeperFailures > 0) {
                    std::cerr << "ravel-shell: verify-private-session FAILED (" << keeperFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-private-session OK (" << keeperChecks << "/" << keeperChecks
                              << " checks passed)\n"
                              << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
