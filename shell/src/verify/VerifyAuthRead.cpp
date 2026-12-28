#include "automation/AuthReadPolicy.h"
#include "automation/AuthReadService.h"
#include "automation/AutomationServer.h"
#include "config/RavelConfig.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <iostream>
#include <sys/stat.h>
#include <thread>

namespace Ravel {

// End-to-end RAV-37 offscreen verification (`--verify-auth-read`):
// 1. Kill switch (automation.enabled=false -> no socket bound, automation_disabled)
// 2. Policy & read-only guard (auth_not_allowed, read_only_violation, domain_not_allowed + cross-domain 302)
// 3. Live signed-in cookie sharing in Automation Space + immediate teardown + 0 focus steal
// 4. Login redirect & CAPTCHA -> needs_attention (surfaced=false default, surfaced=true with surface_on_auth)
// 5. Embedded YouTube captionTracks zero-click extraction + open_visible reconnect tab
// 6. Zero QML warnings, zero touches to real ~/.config/ravel, ~/.local/state/ravel, /run/user/1000/ravel
bool runVerifyAuthRead(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& automationServer = *ctx.automationServer;
        auto& authReadService = *ctx.authReadService;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxDownloadsDir = ctx.verifySandboxDownloadsDir;
        auto const& activeAutomationSocketPath = ctx.activeAutomationSocketPath;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelStateDir = ctx.snapshots.realUserRavelStateDir;
        auto const& realUserStateExistedBefore = ctx.snapshots.realUserStateExistedBefore;
        auto const& realUserStateMtimeBefore = ctx.snapshots.realUserStateMtimeBefore;
        auto const& realUserDownloadsDir = ctx.snapshots.realUserDownloadsDir;
        auto const& realUserDownloadsExistedBefore = ctx.snapshots.realUserDownloadsExistedBefore;
        auto const& realUserDownloadsMtimeBefore = ctx.snapshots.realUserDownloadsMtimeBefore;
        auto const& realUserRavelRuntimeDir = ctx.snapshots.realUserRavelRuntimeDir;
        auto const& realRuntimeExistedBefore = ctx.snapshots.realRuntimeExistedBefore;
        auto const& realRuntimeMtimeBefore = ctx.snapshots.realRuntimeMtimeBefore;
        auto* rootWindow = engine.rootObjects().first();
                int authPassed = 0;
                int authFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-auth-read [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (ok)
                        ++authPassed;
                    else
                        ++authFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };
                qint64 nextReqId = 1;
                auto sendAutomationJson = [&](QJsonObject const& cmdObj, int timeoutMs = 15000) -> QJsonObject {
                    QJsonObject env;
                    env.insert(QStringLiteral("version"), 1);
                    env.insert(QStringLiteral("id"), nextReqId++);
                    env.insert(QStringLiteral("command"), cmdObj);
                    QByteArray const line = QJsonDocument(env).toJson(QJsonDocument::Compact);
                    std::atomic<bool> done { false };
                    QByteArray respBytes;
                    QString err;
                    QString const sockCopy = activeAutomationSocketPath;
                    std::thread worker([&, sockCopy, line, timeoutMs]() {
                        Ravel::AutomationServer::sendRawRequest(sockCopy, line, respBytes, &err, timeoutMs);
                        done.store(true, std::memory_order_release);
                    });
                    waitUntil([&]() { return done.load(std::memory_order_acquire); }, timeoutMs + 2000);
                    if (worker.joinable())
                        worker.join();
                    QJsonParseError pe {};
                    QJsonDocument const doc = QJsonDocument::fromJson(respBytes, &pe);
                    if (pe.error != QJsonParseError::NoError || !doc.isObject())
                        return QJsonObject { { QStringLiteral("_transport_error"), err } };
                    QJsonObject const res = doc.object().value(QStringLiteral("result")).toObject();
                    if (res.value(QStringLiteral("payload")).isObject())
                        return res.value(QStringLiteral("payload")).toObject();
                    return res;
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                if (!tabMgr || !verifyConfigSandboxDir || activeAutomationSocketPath.isEmpty()) {
                    std::cerr << "ravel-shell: verify-auth-read FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-auth-read FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }
                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const localhostUrl = QStringLiteral("http://localhost:%1/foreign-secret").arg(verifyPeekHttpServer.port());

                // Step 1: Kill switch (automation.enabled = false by default -> no socket bound, automation_disabled)
                bool const initiallyDisabled = !config->automationEnabled();
                bool const noSocketInitially = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                QJsonObject disabledDirectResp;
                bool disabledDirectDone = false;
                Ravel::AuthReadRequestParams disabledParams;
                disabledParams.space = QStringLiteral("default");
                disabledParams.url = baseUrl + QStringLiteral("/auth-dashboard");
                authReadService.startAuthRead(disabledParams, [&](QJsonObject const& res) {
                    disabledDirectResp = res;
                    disabledDirectDone = true;
                });
                waitUntil([&]() { return disabledDirectDone; }, 2000);
                bool const step1Ok = initiallyDisabled
                    && noSocketInitially
                    && disabledDirectDone
                    && !disabledDirectResp.value(QStringLiteral("ok")).toBool(true)
                    && disabledDirectResp.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledDirectResp.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_disabled");
                reportStep(
                    QStringLiteral("1.kill-switch"),
                    step1Ok,
                    QStringLiteral("enabled=%1 socketListening=%2 socketExists=%3 reason=%4")
                        .arg(config->automationEnabled() ? "true" : "false")
                        .arg(automationServer.isListening() ? "true" : "false")
                        .arg(QFileInfo::exists(activeAutomationSocketPath) ? "true" : "false")
                        .arg(disabledDirectResp.value(QStringLiteral("reason")).toString()));

                // Step 2: Settings UI Automation section + 1-click Automation Space + Policy & Read-Only Guard
                int const settingsTabId = tabMgr->createTab(QStringLiteral("ravel://settings#automation"), true);
                bool const settingsReady = waitUntil([&]() {
                    return settingsTabId >= 0 && tabMgr->activeTabId() == settingsTabId
                        && tabMgr->activeInternalPage() == QStringLiteral("settings")
                        && tabMgr->activeUrl() == QStringLiteral("ravel://settings/automation");
                }, 2000);
                QString const autoSpaceId = tabMgr->ensureAutomationSpace();
                config->setAutomationEnabled(true);
                config->addSpaceAutomationDomain(autoSpaceId, QStringLiteral("127.0.0.1"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

                // RAV-127: A fresh Automation Space never uses the person's logins. RAV-130: it has its own, so
                // the read runs there and finds nobody signed in.
                bool const freshAutoAuthOff = !config->spaceAutomationAllowAuth(autoSpaceId);
                QJsonObject const freshAutoRead = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const freshAutoReadOk = freshAutoAuthOff
                    && freshAutoRead.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && freshAutoRead.value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                    && config->spaceEffectiveLoginsMode(autoSpaceId) == QStringLiteral("own");

                // Explicitly opt in for the signed-in read assertions in Steps 2–6b.
                config->setSpaceAutomationAllowAuth(autoSpaceId, true);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                struct stat sockSt {};
                bool const sockExists0600 = automationServer.isListening()
                    && ::lstat(QFile::encodeName(activeAutomationSocketPath).constData(), &sockSt) == 0
                    && S_ISSOCK(sockSt.st_mode)
                    && ((sockSt.st_mode & 0777) == 0600);

                // Default Space has allow_agent_auth=false -> auth_not_allowed
                QJsonObject const defaultDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("default") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const authNotAllowedOk = defaultDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && defaultDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed");

                // Mutating action on read-only Automation Space -> read_only_violation
                QJsonObject const roDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("space_action") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("action"), QStringLiteral("click") },
                });
                bool const readOnlyOk = roDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && roDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation");

                // Non-allowlisted host (localhost when only 127.0.0.1 is allowlisted) -> domain_not_allowed
                QJsonObject const hostDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), localhostUrl },
                });
                bool const hostDeniedOk = hostDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && hostDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                // Cross-domain 302 redirect (127.0.0.1 -> localhost) -> domain_not_allowed with zero body leak
                QJsonObject const redirDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-foreign") },
                });
                bool const redirDeniedOk = redirDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && redirDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && !redirDenied.contains(QStringLiteral("markdown"))
                    && !redirDenied.contains(QStringLiteral("text"));

                // M1: Cross-domain 302 redirect to foreign /login?evil=1 with surface_on_auth=true MUST return
                // denied/domain_not_allowed and NEVER surface the foreign URL!
                int const tabsBeforeForeignLogin = tabMgr->rowCount();
                QJsonObject const foreignLoginDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-foreign-login") },
                    { QStringLiteral("surface_on_auth"), true },
                });
                bool const foreignLoginOk = foreignLoginDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && foreignLoginDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && !foreignLoginDenied.value(QStringLiteral("surfaced")).toBool(false)
                    && tabMgr->rowCount() == tabsBeforeForeignLogin;

                // M3: Attachment download response MUST fail immediately (download_blocked) with ZERO files on disk!
                QElapsedTimer attachTimer;
                attachTimer.start();
                QJsonObject const attachResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-attachment") },
                    { QStringLiteral("timeout_ms"), 10000 },
                });
                qint64 const attachElapsedMs = attachTimer.elapsed();
                QStringList const sandboxDlEntries = QDir(verifySandboxDownloadsDir).entryList(QDir::Files | QDir::NoDotAndDotDot);
                bool const attachmentBlockedOk = attachResp.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && attachResp.value(QStringLiteral("reason")).toString() == QStringLiteral("download_blocked")
                    && attachElapsedMs < 4000
                    && sandboxDlEntries.isEmpty();

                // S3: Page with alert('hi') MUST auto-dismiss and extract cleanly without hanging!
                QElapsedTimer alertTimer;
                alertTimer.start();
                QJsonObject const alertResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-alert") },
                    { QStringLiteral("timeout_ms"), 10000 },
                });
                bool const alertDismissedOk = alertResp.value(QStringLiteral("ok")).toBool(false)
                    && alertResp.value(QStringLiteral("text")).toString().contains(QStringLiteral("After Alert"))
                    && alertTimer.elapsed() < 5000;

                bool const step2Ok = settingsReady && !autoSpaceId.isEmpty() && freshAutoReadOk && sockExists0600 && authNotAllowedOk && readOnlyOk
                    && hostDeniedOk && redirDeniedOk && foreignLoginOk && attachmentBlockedOk && alertDismissedOk;
                reportStep(
                    QStringLiteral("2.policy-and-read-only-guard"),
                    step2Ok,
                    QStringLiteral("spaceId=%1 freshAutoSignedOut=%2 sock0600=%3 authDenied=%4 roViolation=%5 hostDenied=%6 redirDenied=%7 foreignLogin=%8 attachBlocked=%9(%10ms,dlFiles=%11) alertOk=%12 settings=%13")
                        .arg(autoSpaceId)
                        .arg(freshAutoReadOk ? "true" : "false")
                        .arg(sockExists0600 ? "true" : "false")
                        .arg(authNotAllowedOk ? "true" : "false")
                        .arg(readOnlyOk ? "true" : "false")
                        .arg(hostDeniedOk ? "true" : "false")
                        .arg(redirDeniedOk ? "true" : "false")
                        .arg(foreignLoginOk ? "true" : "false")
                        .arg(attachmentBlockedOk ? "true" : "false")
                        .arg(attachElapsedMs)
                        .arg(sandboxDlEntries.size())
                        .arg(alertDismissedOk ? "true" : "false")
                        .arg(settingsReady ? "true" : "false"));

                // Step 3: Live signed-in cookie sharing in Automation Space + immediate teardown + 0 focus steal
                tabMgr->switchWorkspace(autoSpaceId);
                int const seedTabId = tabMgr->createTab(baseUrl + QStringLiteral("/auth-set-cookie"), true);
                bool const cookieSeeded = waitUntil([&]() {
                    auto* v = tabMgr->activeWebView();
                    return v != nullptr && !v->isLoading() && v->title() == QStringLiteral("Auth Session Ready");
                }, 10000);
                // Switch back to default Space so we also prove background read never switches Space or steals focus
                tabMgr->switchWorkspace(QStringLiteral("default"));
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                int const tabCountBeforeRead = tabMgr->rowCount();
                QString const activeWsBeforeRead = tabMgr->activeWorkspaceId();

                QJsonObject const authOkResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const teardownDone = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);
                QString const authMd = authOkResp.value(QStringLiteral("markdown")).toString();
                QString const authText = authOkResp.value(QStringLiteral("text")).toString();
                bool const step3Ok = cookieSeeded
                    && authOkResp.value(QStringLiteral("ok")).toBool(false)
                    && authOkResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && authMd.contains(QStringLiteral("Severance Episode 4"))
                    && authText.contains(QStringLiteral("Severance Episode 4"))
                    && teardownDone
                    && tabMgr->rowCount() == tabCountBeforeRead
                    && tabMgr->activeWorkspaceId() == activeWsBeforeRead;
                reportStep(
                    QStringLiteral("3.live-cookie-sharing-and-teardown"),
                    step3Ok,
                    QStringLiteral("seeded=%1 ok=%2 status=%3 hasContent=%4 activeJobs=%5 wsUnchanged=%6 tabsUnchanged=%7")
                        .arg(cookieSeeded ? "true" : "false")
                        .arg(authOkResp.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(authOkResp.value(QStringLiteral("status")).toString())
                        .arg(authMd.contains(QStringLiteral("Severance Episode 4")) ? "true" : "false")
                        .arg(authReadService.activeJobCount())
                        .arg(tabMgr->activeWorkspaceId() == activeWsBeforeRead ? "true" : "false")
                        .arg(tabMgr->rowCount() == tabCountBeforeRead ? "true" : "false"));

                // Step 3b: Netflix-style React SPA with hanging subresource (/never-finishes) + 400ms hydration,
                // plus near-empty SPA shell whose window.onload fires before React mounts!
                QElapsedTimer spaTimer;
                spaTimer.start();
                QJsonObject const spaResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-spa-netflix") },
                    { QStringLiteral("timeout_ms"), 12000 },
                });
                qint64 const spaElapsedMs = spaTimer.elapsed();
                bool const spaTeardownDone = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);
                QString const spaText = spaResp.value(QStringLiteral("text")).toString();
                bool const spaHangingOk = spaResp.value(QStringLiteral("ok")).toBool(false)
                    && spaResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && spaText.contains(QStringLiteral("Dark: Season 1 Episode 3"))
                    && spaText.contains(QStringLiteral("Andor: Season 1 Episode 10"))
                    && spaElapsedMs < 6000
                    && spaTeardownDone;

                QElapsedTimer emptyShellTimer;
                emptyShellTimer.start();
                QJsonObject const emptyShellResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-spa-empty-shell") },
                    { QStringLiteral("timeout_ms"), 10000 },
                });
                qint64 const emptyShellElapsedMs = emptyShellTimer.elapsed();
                bool const emptyShellTeardownDone = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);
                QString const emptyShellText = emptyShellResp.value(QStringLiteral("text")).toString();
                bool const emptyShellOk = emptyShellResp.value(QStringLiteral("ok")).toBool(false)
                    && emptyShellResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && emptyShellText.contains(QStringLiteral("Hydrated Watchlist: Fallout Episode 2"))
                    && emptyShellElapsedMs < 5000
                    && emptyShellTeardownDone;

                reportStep(
                    QStringLiteral("4.spa-hydration-and-hanging-subresource"),
                    spaHangingOk && emptyShellOk,
                    QStringLiteral("netflixSpaOk=%1(%2ms) emptyShellOk=%3(%4ms) activeJobs=%5")
                        .arg(spaHangingOk ? "true" : "false")
                        .arg(spaElapsedMs)
                        .arg(emptyShellOk ? "true" : "false")
                        .arg(emptyShellElapsedMs)
                        .arg(authReadService.activeJobCount()));

                // Step 4b (RAV-291): a page built like X's draws everything by script seconds after the load, under a
                // strict policy: it is waited for. One that never draws is an error, never an empty success.
                auto readUrl = [&](QString const& path) {
                    return sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("auth"), true },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), baseUrl + path },
                        { QStringLiteral("timeout_ms"), 12000 },
                    });
                };
                QJsonObject const lateResp = readUrl(QStringLiteral("/xlike-home"));
                QJsonObject const neverResp = readUrl(QStringLiteral("/xlike-empty"));
                bool const lateOk = lateResp.value(QStringLiteral("ok")).toBool(false)
                    && lateResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && lateResp.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("Post number 3"));
                bool const neverOk = !neverResp.value(QStringLiteral("ok")).toBool(true)
                    && neverResp.value(QStringLiteral("reason")).toString() == QStringLiteral("page_empty")
                    && !neverResp.value(QStringLiteral("message")).toString().isEmpty();
                reportStep(
                    QStringLiteral("4b.late-page-is-waited-for-and-empty-is-an-error"),
                    lateOk && neverOk,
                    QStringLiteral("late=%1/%2 never=%3/%4")
                        .arg(lateResp.value(QStringLiteral("status")).toString(), lateResp.value(QStringLiteral("reason")).toString(),
                            neverResp.value(QStringLiteral("status")).toString(), neverResp.value(QStringLiteral("reason")).toString()));

                // Step 5: Login redirect & CAPTCHA -> needs_attention (silent by default, surfaced when requested)
                int const tabsBeforeAttention = tabMgr->rowCount();
                QJsonObject const loginSilent = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-login") },
                    { QStringLiteral("surface_on_auth"), false },
                });
                bool const loginSilentOk = !loginSilent.value(QStringLiteral("ok")).toBool(true)
                    && loginSilent.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && loginSilent.value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                    && !loginSilent.value(QStringLiteral("surfaced")).toBool(true)
                    && tabMgr->rowCount() == tabsBeforeAttention;

                QJsonObject const captchaSilent = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-captcha") },
                    { QStringLiteral("surface_on_auth"), false },
                });
                bool const captchaSilentOk = !captchaSilent.value(QStringLiteral("ok")).toBool(true)
                    && captchaSilent.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && captchaSilent.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                    && !captchaSilent.value(QStringLiteral("surfaced")).toBool(true)
                    && tabMgr->rowCount() == tabsBeforeAttention;

                QJsonObject const loginSurfaced = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-login") },
                    { QStringLiteral("surface_on_auth"), true },
                });
                // RAV-42 §1.4 G3: surface_on_auth opens the login tab in Automation without switching
                // the user's active Space, and flags attention_requested + Space attention indicator.
                bool const stayedInDefaultBeforeSwitch = (tabMgr->activeWorkspaceId() == QStringLiteral("default"));
                bool const attentionFlagged = loginSurfaced.value(QStringLiteral("attention_requested")).toBool(false)
                    && tabMgr->spaceNeedsAttention(autoSpaceId);
                tabMgr->switchWorkspace(autoSpaceId);
                bool const loginTabQueuedInAuto = tabMgr->activeUrl().contains(QStringLiteral("/login"))
                    && !tabMgr->spaceNeedsAttention(autoSpaceId);
                bool const loginSurfacedOk = !loginSurfaced.value(QStringLiteral("ok")).toBool(true)
                    && loginSurfaced.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && loginSurfaced.value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                    && loginSurfaced.value(QStringLiteral("surfaced")).toBool(false)
                    && tabMgr->rowCount() == (tabsBeforeAttention + 1)
                    && stayedInDefaultBeforeSwitch
                    && attentionFlagged
                    && loginTabQueuedInAuto;

                bool const step5Ok = loginSilentOk && captchaSilentOk && loginSurfacedOk;
                reportStep(
                    QStringLiteral("5.login-captcha-silent-and-surface"),
                    step5Ok,
                    QStringLiteral("loginSilent=%1 captchaSilent=%2(reason=%3) loginSurfaced=%4")
                        .arg(loginSilentOk ? "true" : "false")
                        .arg(captchaSilentOk ? "true" : "false")
                        .arg(captchaSilent.value(QStringLiteral("reason")).toString())
                        .arg(loginSurfacedOk ? "true" : "false"));

                // Step 6: --include-embedded YouTube captionTracks zero-click extraction + open_visible reconnect tab
                QJsonObject const embeddedResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-video") },
                    { QStringLiteral("include_embedded"), true },
                });
                QJsonObject const emb = embeddedResp.value(QStringLiteral("embedded")).toObject();
                QJsonArray const tracks = emb.value(QStringLiteral("caption_tracks")).toArray();
                QJsonObject const track0 = tracks.isEmpty() ? QJsonObject {} : tracks.first().toObject();
                bool const captionsOk = embeddedResp.value(QStringLiteral("ok")).toBool(false)
                    && !tracks.isEmpty()
                    && track0.value(QStringLiteral("language_code")).toString() == QStringLiteral("en")
                    && track0.value(QStringLiteral("transcript")).toString().contains(QStringLiteral("Welcome to Ravel signed-in captions"))
                    && !emb.value(QStringLiteral("json_ld")).toArray().isEmpty()
                    && emb.value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:title")).toString() == QStringLiteral("Ravel Demo Video");

                // M2: Caption URL on allowlisted origin that 302-redirects to foreign host MUST be blocked (0 foreign bytes)!
                QJsonObject const capRedirResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-video-redirect-caption") },
                    { QStringLiteral("include_embedded"), true },
                });
                QJsonArray const capRedirTracks = capRedirResp.value(QStringLiteral("embedded")).toObject().value(QStringLiteral("caption_tracks")).toArray();
                QString const capRedirTranscript = capRedirTracks.isEmpty()
                    ? QString()
                    : capRedirTracks.first().toObject().value(QStringLiteral("transcript")).toString();
                bool const capRedirectBlockedOk = capRedirResp.value(QStringLiteral("ok")).toBool(false)
                    && capRedirTranscript.isEmpty()
                    && !capRedirTranscript.contains(QStringLiteral("FOREIGN-HOST-SECRET"));

                // M4: open_visible MUST enforce Space trust/allow_agent_auth AND allowed_domains!
                tabMgr->switchWorkspace(QStringLiteral("default"));
                QJsonObject const openVisDeniedSpace = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_visible") },
                    { QStringLiteral("space"), QStringLiteral("default") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const openVisDeniedSpaceOk = !openVisDeniedSpace.value(QStringLiteral("ok")).toBool(true)
                    && openVisDeniedSpace.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && openVisDeniedSpace.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed");

                QJsonObject const openVisDeniedDomain = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_visible") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), localhostUrl },
                });
                bool const openVisDeniedDomainOk = !openVisDeniedDomain.value(QStringLiteral("ok")).toBool(true)
                    && openVisDeniedDomain.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && openVisDeniedDomain.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                QJsonObject const openVisResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_visible") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const openVisStayedInDefault = (tabMgr->activeWorkspaceId() == QStringLiteral("default"))
                    && openVisResp.value(QStringLiteral("attention_requested")).toBool(false)
                    && tabMgr->spaceNeedsAttention(autoSpaceId);
                tabMgr->switchWorkspace(autoSpaceId);
                bool const openVisOk = openVisResp.value(QStringLiteral("ok")).toBool(false)
                    && openVisResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && openVisStayedInDefault
                    && tabMgr->activeWorkspaceId() == autoSpaceId
                    && tabMgr->activeUrl() == (baseUrl + QStringLiteral("/auth-dashboard"));

                bool const step6Ok = captionsOk && capRedirectBlockedOk && openVisDeniedSpaceOk && openVisDeniedDomainOk && openVisOk;
                reportStep(
                    QStringLiteral("6.embedded-captions-and-open-visible"),
                    step6Ok,
                    QStringLiteral("tracks=%1 transcriptOk=%2 capRedirBlocked=%3 openVisDeniedSpace=%4 openVisDeniedDom=%5 openVisible=%6")
                        .arg(tracks.size())
                        .arg(track0.value(QStringLiteral("transcript")).toString().contains(QStringLiteral("Welcome to Ravel signed-in captions")) ? "true" : "false")
                        .arg(capRedirectBlockedOk ? "true" : "false")
                        .arg(openVisDeniedSpaceOk ? "true" : "false")
                        .arg(openVisDeniedDomainOk ? "true" : "false")
                        .arg(openVisOk ? "true" : "false"));

                // Step 6b (RAV-103): AuthRead jobs wait while startup content-blocker policy is pending
                // and run automatically once the policy is installed.
                {
                    Ravel::ContentBlockerBridge::setStartupPolicyPending(true);
                    QJsonObject heldResp;
                    bool heldDone = false;
                    Ravel::AuthReadRequestParams heldParams;
                    heldParams.space = QStringLiteral("Automation");
                    heldParams.url = baseUrl + QStringLiteral("/auth-dashboard");
                    authReadService.startAuthRead(heldParams, [&](QJsonObject const& res) {
                        heldResp = res;
                        heldDone = true;
                    });
                    waitUntil([&]() { return heldDone; }, 200);
                    bool const heldWhilePending = !heldDone && authReadService.activeJobCount() >= 1;
                    Ravel::ContentBlockerBridge::setStartupPolicyPending(false);
                    bool const completedAfterRelease = waitUntil([&]() { return heldDone; }, 12000);
                    bool const heldResultOk = completedAfterRelease
                        && heldResp.value(QStringLiteral("ok")).toBool(false)
                        && heldResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                        && heldResp.value(QStringLiteral("text")).toString().contains(QStringLiteral("Severance Episode 4"));
                    reportStep(
                        QStringLiteral("6b.startup-blocker-hold"),
                        heldWhilePending && heldResultOk,
                        QStringLiteral("heldWhilePending=%1 completed=%2 ok=%3 status=%4")
                            .arg(heldWhilePending ? "true" : "false")
                            .arg(completedAfterRelease ? "true" : "false")
                            .arg(heldResp.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(heldResp.value(QStringLiteral("status")).toString()));
                }

                // Step 6c: RAV-49 — no longer sharing ends reads with the person's logins at once. RAV-130: the
                // same read now runs with the agents' own logins, where nobody is signed in.
                {
                    // Its page signs in whoever loads it: reloaded in the agents' session, it would sign them in.
                    tabMgr->closeTab(seedTabId);
                    config->setSpaceAutomationAllowAuth(autoSpaceId, false);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const offReadResp = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("auth"), true },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                    });
                    QJsonObject const statusResp = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("status") },
                    });
                    QString const reportedLogins = statusResp.value(QStringLiteral("spaces")).toObject()
                        .value(autoSpaceId).toObject().value(QStringLiteral("logins")).toString();
                    bool const step6cOk = !offReadResp.value(QStringLiteral("ok")).toBool(true)
                        && offReadResp.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                        && offReadResp.value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                        && reportedLogins == QStringLiteral("own");
                    reportStep(
                        QStringLiteral("6c.rav49-stop-sharing-signs-out"),
                        step6cOk,
                        QStringLiteral("ok=%1 status=%2 reason=%3 error=%4 logins=%5")
                            .arg(offReadResp.value(QStringLiteral("ok")).toBool(false) ? "true" : "false",
                                offReadResp.value(QStringLiteral("status")).toString(),
                                offReadResp.value(QStringLiteral("reason")).toString(),
                                offReadResp.value(QStringLiteral("error")).toString(), reportedLogins));
                    config->setSpaceAutomationAllowAuth(autoSpaceId, true);
                    config->flushPendingWrites();
                }

                // Step 6d: RAV-49 follow-up — open_visible allows public https links when
                // "Let agents browse public websites" is on (async DNS path over automation.sock)
                // without an Allowed websites entry, blocks private DNS rebinds, and names the switch
                // when browse-public is off.
                {
                    Ravel::AuthReadPolicy::setHostResolverForTesting([](QString const& host) -> std::optional<std::vector<Ravel::AuthReadPolicy::ResolvedAddress>> {
                        QThread::msleep(60);
                        Ravel::AuthReadPolicy::ResolvedAddress a;
                        a.v4 = (host == QStringLiteral("rebind.example")) ? 0x7f000001u : 0x5db8d822u;
                        return std::vector<Ravel::AuthReadPolicy::ResolvedAddress> { a };
                    });
                    QString const prevWeb = config->spaceWebMode(autoSpaceId);
                    QString const prevLogins = config->spaceLoginsMode(autoSpaceId);
                    bool const prevAllowAuth = config->spaceAutomationAllowAuth(autoSpaceId);
                    QStringList const prevDomains = config->spaceAutomationAllowedDomains(autoSpaceId);

                    config->setSpaceWebMode(autoSpaceId, QStringLiteral("public"));
                    config->setSpaceLoginsMode(autoSpaceId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoSpaceId, false);
                    config->setSpaceAutomationAllowedDomains(autoSpaceId, { QStringLiteral("netflix.com") });
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(QStringLiteral("default"));

                    QJsonObject const ovPubResp = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/products/ms-a2") },
                    });
                    int const ovPubTabId = ovPubResp.value(QStringLiteral("tab_id")).toInt(-1);
                    auto const* ovPubTab = tabMgr->tabById(ovPubTabId);
                    bool const ovPubOk = ovPubResp.value(QStringLiteral("ok")).toBool(false)
                        && ovPubResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                        && ovPubTab && !ovPubTab->agentOpened
                        && tabMgr->activeWorkspaceId() == QStringLiteral("default");
                    if (ovPubTabId >= 0)
                        tabMgr->closeTab(ovPubTabId);

                    QJsonObject const ovRebindResp = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://rebind.example/") },
                    });
                    bool const ovRebindBlocked = !ovRebindResp.value(QStringLiteral("ok")).toBool(true)
                        && ovRebindResp.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                    config->setSpaceLoginsMode(autoSpaceId, QStringLiteral("sandboxed"));
                    config->setSpaceWebMode(autoSpaceId, QStringLiteral("allowed-only"));
                    config->flushPendingWrites();
                    QJsonObject const ovOffResp = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/") },
                    });
                    bool const ovOffBlocked = !ovOffResp.value(QStringLiteral("ok")).toBool(true)
                        && ovOffResp.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                        && ovOffResp.value(QStringLiteral("message")).toString().contains(QStringLiteral("Let agents browse public websites"));

                    Ravel::AuthReadPolicy::setHostResolverForTesting({});
                    config->setSpaceWebMode(autoSpaceId, prevWeb);
                    config->setSpaceLoginsMode(autoSpaceId, prevLogins);
                    config->setSpaceAutomationAllowAuth(autoSpaceId, prevAllowAuth);
                    config->setSpaceAutomationAllowedDomains(autoSpaceId, prevDomains);
                    config->flushPendingWrites();

                    reportStep(
                        QStringLiteral("6d.open-visible-public-web"),
                        ovPubOk && ovRebindBlocked && ovOffBlocked,
                        QStringLiteral("ovPub=%1 rebindBlocked=%2 webOffBlocked=%3")
                            .arg(ovPubOk ? "true" : "false")
                            .arg(ovRebindBlocked ? "true" : "false")
                            .arg(ovOffBlocked ? "true" : "false"));
                }

                // Step 6e: RAV-49 round-2 fixes — open_visible never activates in the Space you're
                // viewing and enforces 3/minute and 20/hour limits with a plain-English refusal.
                {
                    qint64 fakeNowMs = 1000000;
                    authReadService.setOpenVisibleClockForTesting([&fakeNowMs]() { return fakeNowMs; });
                    authReadService.resetOpenVisibleRateLimitForTesting();
                    Ravel::AuthReadPolicy::setHostResolverForTesting([](QString const&) -> std::optional<std::vector<Ravel::AuthReadPolicy::ResolvedAddress>> {
                        Ravel::AuthReadPolicy::ResolvedAddress a;
                        a.v4 = 0x5db8d822u;
                        return std::vector<Ravel::AuthReadPolicy::ResolvedAddress> { a };
                    });
                    QString const prevWeb = config->spaceWebMode(autoSpaceId);
                    QString const prevLogins = config->spaceLoginsMode(autoSpaceId);
                    bool const prevAllowAuth = config->spaceAutomationAllowAuth(autoSpaceId);
                    QStringList const prevDomains = config->spaceAutomationAllowedDomains(autoSpaceId);

                    config->setSpaceWebMode(autoSpaceId, QStringLiteral("public"));
                    config->setSpaceLoginsMode(autoSpaceId, QStringLiteral("sandboxed"));
                    config->setSpaceAutomationAllowedDomains(autoSpaceId, { QStringLiteral("netflix.com") });
                    config->flushPendingWrites();

                    tabMgr->switchWorkspace(autoSpaceId);
                    int const anchorTabId = tabMgr->createTabInWorkspace(autoSpaceId, baseUrl + QStringLiteral("/auth-dashboard"), true);
                    bool const anchorReady = (tabMgr->activeWorkspaceId() == autoSpaceId) && (tabMgr->activeTabId() == anchorTabId);
                    int const countWithAnchor = tabMgr->workspaceTabCount(autoSpaceId);

                    auto callOv = [&](QString const& url) {
                        return sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("open_visible") },
                            { QStringLiteral("space"), QStringLiteral("Automation") },
                            { QStringLiteral("url"), url },
                        });
                    };
                    QString const expectedRateMsg = QStringLiteral("I have opened several tabs for you already. Wait a moment before I open more.");
                    auto isRateLimited = [&](QJsonObject const& r) {
                        return !r.value(QStringLiteral("ok")).toBool(true)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("rate_limited")
                            && r.value(QStringLiteral("message")).toString() == expectedRateMsg;
                    };

                    // Fix #2: opening a link in the Space the user is viewing stays in the background.
                    QJsonObject const ov1 = callOv(QStringLiteral("https://stay-in-background.example/1"));
                    int const ov1TabId = ov1.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const stayedInBackground = ov1.value(QStringLiteral("ok")).toBool(false)
                        && ov1TabId >= 0 && ov1TabId != anchorTabId
                        && tabMgr->activeWorkspaceId() == autoSpaceId
                        && tabMgr->activeTabId() == anchorTabId;
                    if (ov1TabId >= 0)
                        tabMgr->closeTab(ov1TabId);

                    // Fix #1: 3 per minute limit.
                    QJsonObject const ov2 = callOv(QStringLiteral("https://stay-in-background.example/2"));
                    int const ov2TabId = ov2.value(QStringLiteral("tab_id")).toInt(-1);
                    if (ov2TabId >= 0)
                        tabMgr->closeTab(ov2TabId);
                    QJsonObject const ov3 = callOv(QStringLiteral("https://stay-in-background.example/3"));
                    int const ov3TabId = ov3.value(QStringLiteral("tab_id")).toInt(-1);
                    if (ov3TabId >= 0)
                        tabMgr->closeTab(ov3TabId);
                    QJsonObject const ov4MinBlocked = callOv(QStringLiteral("https://stay-in-background.example/4"));
                    bool const perMinuteOk = ov2.value(QStringLiteral("ok")).toBool(false)
                        && ov3.value(QStringLiteral("ok")).toBool(false)
                        && isRateLimited(ov4MinBlocked)
                        && tabMgr->workspaceTabCount(autoSpaceId) == countWithAnchor;

                    // Fix #1: 20 per hour limit (advance past minute window between bursts of 3).
                    bool hourlyBurstOk = true;
                    int totalOpened = 3;
                    while (totalOpened < 20) {
                        fakeNowMs += 61 * 1000;
                        int const burst = std::min(3, 20 - totalOpened);
                        for (int i = 0; i < burst; ++i) {
                            QJsonObject const r = callOv(QStringLiteral("https://stay-in-background.example/h%1").arg(totalOpened + 1));
                            int const tid = r.value(QStringLiteral("tab_id")).toInt(-1);
                            if (!r.value(QStringLiteral("ok")).toBool(false) || tid < 0)
                                hourlyBurstOk = false;
                            if (tid >= 0)
                                tabMgr->closeTab(tid);
                            ++totalOpened;
                        }
                    }
                    // Clear the 1-minute window while keeping all 20 inside the 1-hour window.
                    fakeNowMs += 61 * 1000;
                    QJsonObject const ov21HourBlocked = callOv(QStringLiteral("https://stay-in-background.example/h21"));
                    bool const perHourOk = hourlyBurstOk
                        && isRateLimited(ov21HourBlocked)
                        && tabMgr->workspaceTabCount(autoSpaceId) == countWithAnchor;

                    // After 1 hour passes, open_visible works again.
                    fakeNowMs += 60 * 60 * 1000;
                    QJsonObject const ovAfterHour = callOv(QStringLiteral("https://stay-in-background.example/after-hour"));
                    int const ovAfterHourTab = ovAfterHour.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const resetAfterHourOk = ovAfterHour.value(QStringLiteral("ok")).toBool(false) && ovAfterHourTab >= 0;
                    if (ovAfterHourTab >= 0)
                        tabMgr->closeTab(ovAfterHourTab);

                    if (anchorTabId >= 0)
                        tabMgr->closeTab(anchorTabId);
                    authReadService.setOpenVisibleClockForTesting({});
                    authReadService.resetOpenVisibleRateLimitForTesting();
                    Ravel::AuthReadPolicy::setHostResolverForTesting({});
                    config->setSpaceWebMode(autoSpaceId, prevWeb);
                    config->setSpaceLoginsMode(autoSpaceId, prevLogins);
                    config->setSpaceAutomationAllowAuth(autoSpaceId, prevAllowAuth);
                    config->setSpaceAutomationAllowedDomains(autoSpaceId, prevDomains);
                    config->flushPendingWrites();

                    reportStep(
                        QStringLiteral("6e.open-visible-no-activate-and-rate-limit"),
                        anchorReady && stayedInBackground && perMinuteOk && perHourOk && resetAfterHourOk,
                        QStringLiteral("anchor=%1 bg=%2 perMin=%3 perHour=%4 afterHour=%5")
                            .arg(anchorReady ? "true" : "false")
                            .arg(stayedInBackground ? "true" : "false")
                            .arg(perMinuteOk ? "true" : "false")
                            .arg(perHourOk ? "true" : "false")
                            .arg(resetAfterHourOk ? "true" : "false"));
                }

                // Step 7: Disable automation -> socket unlinked, 0 active jobs, 0 QML warnings, real XDG/runtime untouched
                config->setAutomationEnabled(false);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const socketCleanedUp = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                bool const zeroActiveJobs = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);

                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const stateAfter(realUserRavelStateDir);
                bool const stateUntouched = (stateAfter.exists() == realUserStateExistedBefore)
                    && ((!stateAfter.exists()) || stateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                bool runtimeUntouched = true;
                if (!realUserRavelRuntimeDir.isEmpty()) {
                    QFileInfo const rtAfter(realUserRavelRuntimeDir);
                    runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                        && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                }

                QFileInfo const dlAfter(realUserDownloadsDir);
                bool const downloadsUntouched = (dlAfter.exists() == realUserDownloadsExistedBefore)
                    && ((!dlAfter.exists()) || dlAfter.lastModified().toMSecsSinceEpoch() == realUserDownloadsMtimeBefore);

                bool const step7Ok = socketCleanedUp && zeroActiveJobs && qmlWarnings.isEmpty() && cfgUntouched && stateUntouched && runtimeUntouched && downloadsUntouched;
                reportStep(
                    QStringLiteral("7.warnings-isolation-and-cleanup"),
                    step7Ok,
                    QStringLiteral("sockUnlinked=%1 activeJobs=%2 qmlWarnings=%3 cfgUntouched=%4 stateUntouched=%5 rtUntouched=%6 dlUntouched=%7")
                        .arg(socketCleanedUp ? "true" : "false")
                        .arg(authReadService.activeJobCount())
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(stateUntouched ? "true" : "false")
                        .arg(runtimeUntouched ? "true" : "false")
                        .arg(downloadsUntouched ? "true" : "false"));

                if (authFailures > 0) {
                    std::cerr << "ravel-shell: verify-auth-read FAILED (" << authFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-auth-read OK ("
                              << authPassed << "/" << (authPassed + authFailures)
                              << " checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
