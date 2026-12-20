#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"
#include "palette/PaletteServer.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QList>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <ratio>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace Ravel {

bool runVerifyPalette(VerifyContext& ctx)
{
    QTimer::singleShot(0, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& paletteServer = *ctx.paletteServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxConfigPath = ctx.verifySandboxConfigPath;
        auto const& activePaletteSocketPath = ctx.activePaletteSocketPath;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelRuntimeDir = ctx.snapshots.realUserRavelRuntimeDir;
        auto const& realRuntimeExistedBefore = ctx.snapshots.realRuntimeExistedBefore;
        auto const& realRuntimeMtimeBefore = ctx.snapshots.realRuntimeMtimeBefore;
                auto* rootObj = engine.rootObjects().first();
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* paletteObj = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
                auto* provider = Ravel::PaletteProvider::instance();

                int palPassed = 0;
                int palFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        ++palPassed;
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++palFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                auto writeTempFile = [](QString const& path, QByteArray const& data, bool executable = false) {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(data);
                        f.flush();
                        f.close();
                        if (executable)
                            ::chmod(QFile::encodeName(path).constData(), 0755);
                    }
                };

                if (!tabMgr || !paletteObj || !provider || !paletteServer.isListening()) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing tabManager/commandPalette/paletteServer"));
                    QCoreApplication::exit(1);
                    return;
                }

                // Seed tabs across two Spaces for deterministic search & exec tests.
                QString const workWsId = tabMgr->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
                int const tabAlpha = tabMgr->createTab(QStringLiteral("https://alpha.ravel.test"), true, -1, true);
                int const tabBeta = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://beta.ravel.test"), false);
                int const tabGamma = tabMgr->createTab(QStringLiteral("https://gamma.ravel.test"), false, -1, true);
                for (int i = 0; i < 12; ++i)
                    tabMgr->createTab(QStringLiteral("https://extra-%1.ravel.test").arg(i), false, -1, true);
                tabMgr->activateTab(tabGamma);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                // ---- Step 1: Built-in Ctrl+K CommandPalette opens, filters, executes tab switch, and closes on Esc ----
                {
                    QMetaObject::invokeMethod(rootObj, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const opened1 = paletteObj->property("isOpen").toBool();

                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("alpha")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QVariantList const filtered = paletteObj->property("results").toList();
                    bool const topIsAlpha = !filtered.isEmpty()
                        && filtered.first().toMap().value(QStringLiteral("id")).toString() == QStringLiteral("tab:%1").arg(tabAlpha);

                    QVariant execOk;
                    QMetaObject::invokeMethod(paletteObj, "executeSelected", Q_RETURN_ARG(QVariant, execOk));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const switched = execOk.toBool()
                        && tabMgr->activeTabId() == tabAlpha
                        && !paletteObj->property("isOpen").toBool();

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const reopened = paletteObj->property("isOpen").toBool();
                    QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const closedEsc = !paletteObj->property("isOpen").toBool();

                    reportStep(
                        QStringLiteral("1.builtin-palette-ui"),
                        opened1 && topIsAlpha && switched && reopened && closedEsc,
                        QStringLiteral("opened=%1 topIsAlpha=%2 switched=%3 escClosed=%4")
                            .arg(opened1 ? "true" : "false")
                            .arg(topIsAlpha ? "true" : "false")
                            .arg(switched ? "true" : "false")
                            .arg(closedEsc ? "true" : "false"));
                }

                // ---- Step 2: Launcher auto-detection & external launcher auto-disable ----
                {
                    QString const binFixture = verifyConfigSandboxDir->filePath(QStringLiteral("launcher-bin"));
                    writeTempFile(binFixture + QStringLiteral("/runic"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(binFixture + QStringLiteral("/walker"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(binFixture + QStringLiteral("/fuzzel"), "#!/bin/sh\nexit 0\n", true);

                    provider->setLauncherSearchDirsForTesting({ binFixture });
                    bool const detectedOk = (provider->detectedLauncherList().size() == 3)
                        && (provider->topDetectedLauncherId() == QStringLiteral("runic"));

                    config->setPaletteProvider(QStringLiteral("runic"));
                    config->setPaletteDisableBuiltinWhenExternal(true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const disabledProp = !provider->builtinPaletteActive();
                    QMetaObject::invokeMethod(rootObj, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const stayedClosed = !paletteObj->property("isOpen").toBool();

                    config->setPaletteProvider(QStringLiteral("builtin"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    reportStep(
                        QStringLiteral("2.auto-disable-external"),
                        detectedOk && disabledProp && stayedClosed && provider->builtinPaletteActive(),
                        QStringLiteral("detected=%1 top=%2 disabled=%3 stayedClosed=%4")
                            .arg(provider->detectedLauncherList().size())
                            .arg(provider->topDetectedLauncherId())
                            .arg(disabledProp ? "true" : "false")
                            .arg(stayedClosed ? "true" : "false"));
                }

                // ---- Step 3: Live temp palette.sock (<10ms latency across 20 queries, exec, & security) ----
                double medianMs = 999.0;
                double maxMs = 999.0;
                {
                    struct stat dirSt {};
                    struct stat sockSt {};
                    QString const sockDir = QFileInfo(activePaletteSocketPath).absolutePath();
                    bool const permsOk = (::lstat(QFile::encodeName(sockDir).constData(), &dirSt) == 0)
                        && ((dirSt.st_mode & 0777) == 0700)
                        && (::lstat(QFile::encodeName(activePaletteSocketPath).constData(), &sockSt) == 0)
                        && S_ISSOCK(sockSt.st_mode)
                        && ((sockSt.st_mode & 0777) == 0600);

                    QString const themeBefore = config->themeMode();
                    std::atomic<bool> done { false };
                    bool sockOk = true;
                    QString sockErr;
                    std::vector<double> latencies;
                    latencies.reserve(20);

                    QEventLoop waitLoop;
                    QTimer waitTimeout;
                    waitTimeout.setSingleShot(true);
                    QObject::connect(&waitTimeout, &QTimer::timeout, &waitLoop, &QEventLoop::quit);
                    waitTimeout.start(5000);

                    std::thread worker([&]() {
                        QByteArray const listReq = R"({"version":1,"id":1,"command":{"type":"palette_list","query":"beta","kind":"all","limit":20}})";
                        for (int i = 0; i < 20; ++i) {
                            auto const t0 = std::chrono::steady_clock::now();
                            QByteArray resp;
                            QString err;
                            bool const ok = Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, listReq, resp, &err, 2000);
                            auto const t1 = std::chrono::steady_clock::now();
                            latencies.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
                            if (!ok) {
                                sockOk = false;
                                sockErr = QStringLiteral("query %1 failed: %2").arg(i).arg(err);
                                break;
                            }
                            QJsonObject const res = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
                            if (res.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("query %1 non-ok").arg(i);
                                break;
                            }
                        }

                        // Switch tab across Spaces via palette_exec
                        if (sockOk) {
                            QByteArray resp;
                            QByteArray const req = QStringLiteral(R"({"version":1,"id":2,"command":{"type":"palette_exec","item_id":"tab:%1"}})")
                                                       .arg(tabBeta)
                                                       .toUtf8();
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, req, resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec tab failed");
                            }
                        }

                        // Switch Space via palette_exec
                        if (sockOk) {
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath,
                                    R"({"version":1,"id":3,"command":{"type":"palette_exec","item_id":"space:default"}})", resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec space failed");
                            }
                        }

                        // Execute allow-listed action
                        if (sockOk) {
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath,
                                    R"({"version":1,"id":4,"command":{"type":"palette_exec","item_id":"action:toggle-theme"}})", resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec action failed");
                            }
                        }

                        // Reject unknown & malicious IDs
                        for (char const* badReq : {
                                 R"json({"version":1,"id":5,"command":{"type":"palette_exec","item_id":"action:rm-rf"}})json",
                                 R"json({"version":1,"id":6,"command":{"type":"palette_exec","item_id":"javascript:alert(1)"}})json" }) {
                            if (!sockOk)
                                break;
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, QByteArray(badReq), resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("error")) {
                                sockOk = false;
                                sockErr = QStringLiteral("malicious ID was not rejected");
                            }
                        }
                        done.store(true);
                        QMetaObject::invokeMethod(&waitLoop, &QEventLoop::quit, Qt::QueuedConnection);
                    });

                    if (!done.load())
                        waitLoop.exec();
                    waitTimeout.stop();
                    worker.join();

                    if (!latencies.empty()) {
                        std::sort(latencies.begin(), latencies.end());
                        medianMs = latencies[latencies.size() / 2];
                        maxMs = latencies.back();
                    }
                    bool const themeChanged = (config->themeMode() != themeBefore);
                    bool const spaceSwitched = (tabMgr->activeWorkspaceId() == QStringLiteral("default"));
                    // Two checks, so a slow machine (3b) is never confused with a broken socket,
                    // wrong permissions or a failed exec (3): scripts/cloud-test.sh retries a gate
                    // once when only timing checks failed.
                    bool const step3Ok = permsOk && sockOk && themeChanged && spaceSwitched;
                    reportStep(
                        QStringLiteral("3.socket-exec"),
                        step3Ok,
                        QStringLiteral("perms=%1 themeChanged=%2 spaceSwitched=%3 err=%4")
                            .arg(permsOk ? "0700/0600" : "bad")
                            .arg(themeChanged ? "true" : "false")
                            .arg(spaceSwitched ? "true" : "false")
                            .arg(sockErr.isEmpty() ? QStringLiteral("none") : sockErr));
                    // RAV-101: median is the hard limit (< 10 ms); max (over 20 samples) is
                    // reported as information so a single OS scheduling stall on a busy machine
                    // does not cause a false fail.
                    bool const step3bOk = !latencies.empty() && medianMs < 10.0;
                    reportStep(
                        QStringLiteral("3b.socket-latency"),
                        step3bOk,
                        QStringLiteral("median=%1ms (limit 10ms) max=%2ms (info) samples=%3")
                            .arg(QString::number(medianMs, 'f', 3))
                            .arg(QString::number(maxMs, 'f', 3))
                            .arg(static_cast<int>(latencies.size())));
                }

                // ---- Step 4: Live Rust `ravel` CLI E2E against running ravel-shell palette.sock ----
                {
                    QString cliBin = qEnvironmentVariable("RAVEL_CLI_BIN").trimmed();
                    if (cliBin.isEmpty()) {
                        QStringList const candidates = {
                            QDir::current().filePath(QStringLiteral("target/debug/ravel")),
                            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../../target/debug/ravel")),
                            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../target/debug/ravel")),
                        };
                        for (QString const& cand : candidates) {
                            QFileInfo const fi(cand);
                            if (fi.exists() && fi.isExecutable()) {
                                cliBin = fi.absoluteFilePath();
                                break;
                            }
                        }
                    }

                    bool cliOk = false;
                    QString cliDetail;
                    if (cliBin.isEmpty()) {
                        cliDetail = QStringLiteral("target/debug/ravel not found (build with cargo build -p ravel-cli)");
                    } else {
                        std::atomic<bool> cliDone { false };
                        std::thread cliThread([&]() {
                            auto runCli = [&](QStringList const& args, QByteArray& outStdout, QByteArray& outStderr) -> bool {
                                QProcess proc;
                                QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
                                proc.setProcessEnvironment(penv);
                                proc.start(cliBin, args);
                                if (!proc.waitForFinished(4000)) {
                                    proc.kill();
                                    return false;
                                }
                                outStdout = proc.readAllStandardOutput();
                                outStderr = proc.readAllStandardError();
                                return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
                            };

                            QByteArray jsonOut, jsonErr;
                            bool const okJson = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath, QStringLiteral("--json"),
                                    QStringLiteral("palette"), QStringLiteral("list"),
                                    QStringLiteral("--query"), QStringLiteral("beta"),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                jsonOut, jsonErr);
                            QJsonObject const jsonDoc = QJsonDocument::fromJson(jsonOut).object();
                            bool const hasBetaJson = okJson
                                && jsonDoc.value(QStringLiteral("type")).toString() == QStringLiteral("palette_items")
                                && !jsonDoc.value(QStringLiteral("items")).toArray().isEmpty();

                            QByteArray dmenuOut, dmenuErr;
                            bool const okDmenu = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath,
                                    QStringLiteral("palette"), QStringLiteral("list"),
                                    QStringLiteral("--dmenu"),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                dmenuOut, dmenuErr);
                            bool const hasBetaDmenu = okDmenu
                                && dmenuOut.contains(QStringLiteral("tab:%1\ttab").arg(tabBeta).toUtf8());

                            QByteArray execOut, execErr;
                            bool const okExec = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath,
                                    QStringLiteral("palette"), QStringLiteral("exec"),
                                    QStringLiteral("tab:%1").arg(tabBeta),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                execOut, execErr);

                            cliOk = hasBetaJson && hasBetaDmenu && okExec;
                            cliDetail = QStringLiteral("json=%1 dmenu=%2 exec=%3")
                                            .arg(hasBetaJson ? "ok" : QString::fromUtf8(jsonErr).trimmed())
                                            .arg(hasBetaDmenu ? "ok" : QString::fromUtf8(dmenuErr).trimmed())
                                            .arg(okExec ? "ok" : QString::fromUtf8(execErr).trimmed());
                            cliDone.store(true);
                        });

                        QElapsedTimer deadline;
                        deadline.start();
                        while (!cliDone.load() && deadline.elapsed() < 8000) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                            QThread::msleep(1);
                        }
                        cliThread.join();
                    }
                    bool const switchedByCli = (tabMgr->activeTabId() == tabBeta && tabMgr->activeWorkspaceId() == workWsId);
                    reportStep(
                        QStringLiteral("4.rust-cli-e2e"),
                        cliOk && switchedByCli,
                        cliDetail + QStringLiteral(" liveTabSwitched=%1").arg(switchedByCli ? "true" : "false"));
                }

                // ---- Step 5 (RAV-123): Palette web search row, Enter -> Mini Ravel, Ctrl+Enter -> new tab, live DOM selection pre-fill, Sandboxed privacy ----
                {
                    auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
                        QElapsedTimer t;
                        t.start();
                        while (t.elapsed() < timeoutMs) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            if (pred())
                                return true;
                            QThread::msleep(5);
                        }
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        return pred();
                    };

                    QString const prevEngine = config->searchEngine();
                    QString const prevCustomUrl = config->searchCustomUrl();
                    bool const prevPeekEnabled = config->peekEnabled();
                    config->setSearchEngine(QStringLiteral("kagi"));
                    config->setPeekEnabled(true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    auto& httpServer = *ctx.verifyPeekHttpServer;
                    httpServer.setContextActionsHtml(QByteArrayLiteral(
                        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Selection Prefill Fixture</title></head>"
                        "<body><p id=\"target\">Three Fingers Lookout</p>"
                        "<script>"
                        "window.__selectTarget = function() {"
                        "  var el = document.getElementById('target');"
                        "  var range = document.createRange();"
                        "  range.selectNodeContents(el);"
                        "  var sel = window.getSelection();"
                        "  sel.removeAllRanges();"
                        "  sel.addRange(range);"
                        "  return sel.toString();"
                        "};"
                        "</script></body></html>"));
                    bool const serverStarted = httpServer.start();
                    QString const fixtureUrl = QStringLiteral("http://127.0.0.1:%1/context-actions").arg(httpServer.port());

                    // 5a. Unmatched query shows Search Kagi row at index 0, no find-on-page row, zero HTTP requests before Enter.
                    int const reqsBefore = httpServer.requestCount();
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("Three Fingers Lookout")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QVariantList const kagiRows = paletteObj->property("results").toList();
                    bool const row0IsKagi = kagiRows.size() == 1
                        && kagiRows.first().toMap().value(QStringLiteral("id")).toString() == QStringLiteral("search:web")
                        && kagiRows.first().toMap().value(QStringLiteral("title")).toString() == QStringLiteral("Search Kagi for \u201CThree Fingers Lookout\u201D");
                    bool hasFindOnPage = false;
                    for (QVariant const& v : provider->searchCommandPalette(QStringLiteral("find on this page"), QStringLiteral("all"), 40)) {
                        QVariantMap const m = v.toMap();
                        if (m.value(QStringLiteral("id")).toString() == QStringLiteral("search:web"))
                            continue;
                        if (m.value(QStringLiteral("title")).toString().toLower().contains(QStringLiteral("find on this page")))
                            hasFindOnPage = true;
                    }
                    bool const nothingSentYet = (httpServer.requestCount() == reqsBefore);
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    // 5b. Switch to Sandboxed Space and load real DOM page with highlighted selection.
                    QString const sbWs = tabMgr->createWorkspace(QStringLiteral("RAV123 Private"));
                    config->setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));
                    config->setSearchEngine(QStringLiteral("custom"));
                    config->setSearchCustomUrl(QStringLiteral("http://127.0.0.1:%1/context-actions?q=%s").arg(httpServer.port()));
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(sbWs);
                    int const sbSrcTab = tabMgr->createTabInWorkspace(sbWs, fixtureUrl, true);
                    auto* sbView = tabMgr->webViewForTab(sbSrcTab);
                    bool loadedFixture = false;
                    QObject connGuard;
                    if (serverStarted && sbView) {
                        QObject::connect(sbView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                            if (u.contains(QStringLiteral("/context-actions")))
                                loadedFixture = true;
                        });
                        waitUntil([&]() { return loadedFixture && sbView->title() == QStringLiteral("Selection Prefill Fixture"); }, 8000);
                    }
                    if (loadedFixture && sbView) {
                        sbView->runJavaScript(QStringLiteral("window.__selectTarget();"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                        QThread::msleep(60);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    }

                    // 5c. Open Command Palette with real highlighted DOM text -> pre-filled and selected; typing replaces it.
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const prefilledOk = waitUntil([&]() {
                        auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                        return palInput != nullptr
                            && paletteObj->property("query").toString() == QStringLiteral("Three Fingers Lookout")
                            && palInput->property("selectedText").toString() == QStringLiteral("Three Fingers Lookout");
                    }, 2000);

                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    if (palInput) {
                        QKeyEvent typeKey(QEvent::KeyPress, Qt::Key_Q, Qt::NoModifier, QStringLiteral("q"));
                        QCoreApplication::sendEvent(palInput, &typeKey);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    }
                    bool const replacedOnType = (paletteObj->property("query").toString() == QStringLiteral("q"));

                    // 5d. Real QKeyEvent Enter opens search in Mini Ravel (stays in Sandboxed private session, no new tab).
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("qqqq-peek")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    int const tabsBeforeEnter = tabMgr->rowCount();
                    if (palInput) {
                        QKeyEvent enterEvt(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                        QCoreApplication::sendEvent(palInput, &enterEvt);
                    }
                    auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
                    bool const peekOpened = peekWinObj != nullptr
                        && waitUntil([&]() {
                            return peekWinObj->property("visible").toBool()
                                && peekWinObj->property("peekPrivateSession").toBool()
                                && peekWinObj->property("sourceWorkspaceId").toString() == sbWs;
                        }, 3000);
                    auto* peekView = peekWinObj ? peekWinObj->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) : nullptr;
                    bool const enterOk = peekOpened
                        && tabMgr->rowCount() == tabsBeforeEnter
                        && waitUntil([&]() { return peekView != nullptr && peekView->privateSession() && peekView->url().contains(QStringLiteral("q=qqqq-peek")); }, 5000)
                        && peekView != nullptr
                        && peekView->isPageViewPrivate();
                    if (peekWinObj)
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // 5e. Real QKeyEvent Ctrl+Enter opens search in a new Sandboxed tab (Mini Ravel stays closed).
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("zzzz-newtab")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    int const tabsBeforeCtrlEnter = tabMgr->rowCount();
                    if (palInput) {
                        QKeyEvent ctrlEnterEvt(QEvent::KeyPress, Qt::Key_Return, Qt::ControlModifier, QStringLiteral("\r"));
                        QCoreApplication::sendEvent(palInput, &ctrlEnterEvt);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    auto const* createdTab = tabMgr->tabById(tabMgr->activeTabId());
                    bool const ctrlEnterOk = tabMgr->rowCount() == tabsBeforeCtrlEnter + 1
                        && createdTab != nullptr
                        && createdTab->id != sbSrcTab
                        && createdTab->workspaceId == sbWs
                        && tabMgr->isTabSandboxedSession(*createdTab)
                        && createdTab->url.contains(QStringLiteral("q=zzzz-newtab"))
                        && (peekWinObj == nullptr || !peekWinObj->property("visible").toBool());

                    // Restore config/workspace cleanly before step 6.
                    config->setSpaceLoginsMode(sbWs, QStringLiteral("shared"));
                    tabMgr->switchWorkspace(QStringLiteral("default"));
                    config->setSearchEngine(prevEngine);
                    config->setSearchCustomUrl(prevCustomUrl);
                    config->setPeekEnabled(prevPeekEnabled);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    reportStep(
                        QStringLiteral("5.selection-search-and-sandbox"),
                        serverStarted && loadedFixture && row0IsKagi && !hasFindOnPage && nothingSentYet
                            && prefilledOk && replacedOnType && enterOk && ctrlEnterOk,
                        QStringLiteral("loaded=%1 row0Kagi=%2 noFind=%3 noSend=%4 prefill=%5 replace=%6 enterPeekPriv=%7 ctrlEnterTabPriv=%8")
                            .arg(loadedFixture ? "true" : "false",
                                 row0IsKagi ? "true" : "false",
                                 !hasFindOnPage ? "true" : "false",
                                 nothingSentYet ? "true" : "false",
                                 prefilledOk ? "true" : "false",
                                 replacedOnType ? "true" : "false",
                                 enterOk ? "true" : "false",
                                 ctrlEnterOk ? "true" : "false"));
                }

                // ---- Step 5b (RAV-123 follow-up): Palette close restores page focus while Mini Ravel is already open,
                //      but skips restoring main-page focus when this palette run itself opened Mini Ravel ----
                {
                    auto waitUntil = [](auto&& pred, int timeoutMs) {
                        QElapsedTimer t;
                        t.start();
                        while (t.elapsed() < timeoutMs) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            if (pred())
                                return true;
                            QThread::msleep(10);
                        }
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        return pred();
                    };

                    QString const prevEngine = config->searchEngine();
                    QString const prevCustomUrl = config->searchCustomUrl();
                    bool const prevPeekEnabled = config->peekEnabled();
                    auto& httpServer = *ctx.verifyPeekHttpServer;
                    bool const serverReady = httpServer.port() > 0 || httpServer.start();
                    QString const fixtureUrl = QStringLiteral("http://127.0.0.1:%1/context-actions").arg(httpServer.port());

                    config->setSearchEngine(QStringLiteral("custom"));
                    config->setSearchCustomUrl(QStringLiteral("http://127.0.0.1:%1/context-actions?q=%s").arg(httpServer.port()));
                    config->setPeekEnabled(true);
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(QStringLiteral("default"));

                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));

                    // Case A1: Mini Ravel already visible -> palette tab switch restores focus to active web view.
                    QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                        Q_ARG(QVariant, fixtureUrl), Q_ARG(QVariant, false));
                    bool const peekReady = serverReady && peekWinObj != nullptr
                        && waitUntil([&]() { return peekWinObj->property("visible").toBool(); }, 3000);
                    if (quickWin)
                        quickWin->requestActivate();
                    tabMgr->activateTab(tabGamma);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const palFocusedA1 = palInput != nullptr
                        && waitUntil([&]() {
                            auto* gv = tabMgr->activeWebView();
                            return palInput->hasActiveFocus() && (!gv || !gv->hasActiveFocus());
                        }, 1500);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("alpha")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "executeSelected");
                    bool const palClosedA1 = waitUntil([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    auto* alphaView = tabMgr->webViewForTab(tabAlpha);
                    bool const caseA1Ok = peekReady && palFocusedA1 && palClosedA1
                        && peekWinObj->property("visible").toBool()
                        && tabMgr->activeTabId() == tabAlpha
                        && alphaView != nullptr
                        && alphaView->hasActiveFocus()
                        && quickWin != nullptr
                        && quickWin->activeFocusItem() == alphaView;

                    // Case A2: Mini Ravel already visible -> Escape closing palette restores focus to active web view.
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const palFocusedA2 = palInput != nullptr
                        && waitUntil([&]() { return palInput->hasActiveFocus(); }, 1500);
                    QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                    bool const palClosedA2 = waitUntil([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const caseA2Ok = peekWinObj != nullptr && peekWinObj->property("visible").toBool()
                        && palFocusedA2 && palClosedA2
                        && alphaView != nullptr
                        && alphaView->hasActiveFocus()
                        && quickWin != nullptr
                        && quickWin->activeFocusItem() == alphaView;

                    // Case B: This palette run opens Mini Ravel -> onClosed must not steal focus back to alphaView.
                    if (peekWinObj)
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                    bool const peekDismissed = peekWinObj == nullptr
                        || waitUntil([&]() { return !peekWinObj->property("visible").toBool(); }, 1500);
                    if (quickWin)
                        quickWin->requestActivate();
                    tabMgr->focusActiveWebView();
                    bool const pageFocusedB = waitUntil([&]() { return alphaView != nullptr && alphaView->hasActiveFocus(); }, 1500);
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const palFocusedB = palInput != nullptr
                        && waitUntil([&]() { return palInput->hasActiveFocus(); }, 1500);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("qqqq-focus-peek")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "executeSelected");
                    bool const peekOpenedB = peekWinObj != nullptr
                        && waitUntil([&]() {
                            return peekWinObj->property("visible").toBool()
                                && !paletteObj->property("visible").toBool();
                        }, 3000);
                    QThread::msleep(120);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const afIsAlphaB = quickWin != nullptr && quickWin->activeFocusItem() == alphaView;
                    bool const caseBOk = peekDismissed && pageFocusedB && palFocusedB && peekOpenedB
                        && peekWinObj->property("visible").toBool()
                        && alphaView != nullptr
                        && !alphaView->hasActiveFocus()
                        && quickWin != nullptr
                        && !afIsAlphaB;

                    if (peekWinObj)
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                    config->setSearchEngine(prevEngine);
                    config->setSearchCustomUrl(prevCustomUrl);
                    config->setPeekEnabled(prevPeekEnabled);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    reportStep(
                        QStringLiteral("5b.palette-close-focus-with-peek"),
                        caseA1Ok && caseA2Ok && caseBOk,
                        QStringLiteral("tabSwitchFocus=%1 escFocus=%2 openPeekNoSteal=%3 (peekReady=%4 palA1=%5 closedA1=%6 alphaFocusA1=%7 palA2=%8 closedA2=%9 alphaFocusA2=%10 peekDisp=%11 pageB=%12 palB=%13 peekB=%14 afIsAlpha=%15)")
                            .arg(caseA1Ok ? "true" : "false",
                                 caseA2Ok ? "true" : "false",
                                 caseBOk ? "true" : "false",
                                 peekReady ? "true" : "false",
                                 palFocusedA1 ? "true" : "false",
                                 palClosedA1 ? "true" : "false",
                                 (alphaView && alphaView->hasActiveFocus()) ? "true" : "false",
                                 palFocusedA2 ? "true" : "false",
                                 palClosedA2 ? "true" : "false",
                                 caseA2Ok ? "true" : "false",
                                 peekDismissed ? "true" : "false",
                                 pageFocusedB ? "true" : "false",
                                 palFocusedB ? "true" : "false",
                                 peekOpenedB ? "true" : "false",
                                 afIsAlphaB ? "true" : "false"));
                }

                // ---- RAV-135 shared helpers for Steps 7-10 ----
                auto pumpFor = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                };
                auto waitFor = [](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(5);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    return pred();
                };
                auto sendKeyTo = [](QObject* receiver, Qt::Key key, Qt::KeyboardModifiers mods = Qt::NoModifier, QString const& text = QString()) {
                    if (!receiver)
                        return;
                    QKeyEvent press(QEvent::KeyPress, key, mods, text);
                    QKeyEvent release(QEvent::KeyRelease, key, mods, text);
                    QCoreApplication::sendEvent(receiver, &press);
                    QCoreApplication::sendEvent(receiver, &release);
                };
                auto findHighlightItem = [&](QQuickItem* list) -> QQuickItem* {
                    if (list) {
                        if (auto* hi = list->property("highlightItem").value<QQuickItem*>()) {
                            if (hi->property("isGlassHighlight").toBool())
                                return hi;
                        }
                    }
                    return paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteHighlight"));
                };
                auto highlightMatchesSelected = [&](QQuickItem* list, QString* diag) -> bool {
                    int const sel = paletteObj->property("selectedIndex").toInt();
                    QVariantList const res = paletteObj->property("results").toList();
                    if (!list || sel < 0 || sel >= res.size()) {
                        if (diag)
                            *diag = QStringLiteral("invalid list=%1 sel=%2 count=%3").arg(list != nullptr).arg(sel).arg(res.size());
                        return false;
                    }
                    auto* hl = findHighlightItem(list);
                    QQuickItem* row = nullptr;
                    QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, sel));
                    if (!hl || !row) {
                        if (diag)
                            *diag = QStringLiteral("sel=%1 hl=%2 row=%3 originY=%4 contentY=%5")
                                .arg(sel)
                                .arg(hl != nullptr)
                                .arg(row != nullptr)
                                .arg(list->property("originY").toDouble())
                                .arg(list->property("contentY").toDouble());
                        return false;
                    }
                    QPointF const hlPt = hl->mapToScene(QPointF(0, 0));
                    QPointF const rowPt = row->mapToScene(QPointF(0, 0));
                    bool const visOk = hl->isVisible() && hl->opacity() > 0.9;
                    bool const geomOk = std::abs(hlPt.x() - rowPt.x()) < 0.5
                        && std::abs(hlPt.y() - rowPt.y()) < 0.5
                        && std::abs(hl->width() - row->width()) < 0.5
                        && std::abs(hl->height() - row->height()) < 0.5;
                    if (!visOk || !geomOk) {
                        if (diag)
                            *diag = QStringLiteral("sel=%1 vis=%2 op=%3 hl=(%4,%5 %6x%7) row=(%8,%9 %10x%11) originY=%12 contentY=%13")
                                .arg(sel)
                                .arg(hl->isVisible())
                                .arg(hl->opacity(), 0, 'f', 2)
                                .arg(hlPt.x(), 0, 'f', 1)
                                .arg(hlPt.y(), 0, 'f', 1)
                                .arg(hl->width(), 0, 'f', 1)
                                .arg(hl->height(), 0, 'f', 1)
                                .arg(rowPt.x(), 0, 'f', 1)
                                .arg(rowPt.y(), 0, 'f', 1)
                                .arg(row->width(), 0, 'f', 1)
                                .arg(row->height(), 0, 'f', 1)
                                .arg(list->property("originY").toDouble(), 0, 'f', 1)
                                .arg(list->property("contentY").toDouble(), 0, 'f', 1);
                        return false;
                    }
                    return true;
                };

                // ---- Step 7 (RAV-135): Highlight geometry stays locked to selected row & wrap has no hidden stop ----
                {
                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    if (quickWin)
                        quickWin->requestActivate();
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    auto* palList = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteList"));
                    QStringList fails;
                    QString diag;

                    // Scroll down 11 rows on a first open, close, then reopen (reproduces stale contentY / originY).
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const openedPre = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    pumpFor(260);
                    for (int i = 0; i < 11; ++i)
                        sendKeyTo(palInput, Qt::Key_Down);
                    pumpFor(260);
                    // Also trigger a model refresh while scrolled (simulating active tab / order change between opens).
                    tabMgr->activateTab(tabBeta);
                    pumpFor(120);
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    pumpFor(140);

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const reopened = openedPre && waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    pumpFor(260);
                    if (!reopened)
                        fails << QStringLiteral("reopen-failed");
                    if (paletteObj->property("selectedIndex").toInt() != 0 || !palInput || !palInput->hasActiveFocus())
                        fails << QStringLiteral("open-sel-or-focus");
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("open[%1]").arg(diag);

                    // 1, 2, 3 Down presses
                    for (int step = 1; step <= 3; ++step) {
                        sendKeyTo(palInput, Qt::Key_Down);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != step || !palInput || !palInput->hasActiveFocus())
                            fails << QStringLiteral("down%1-sel=%2").arg(step).arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("down%1[%2]").arg(step).arg(diag);
                    }

                    // 3 Up presses back to 0
                    for (int step = 2; step >= 0; --step) {
                        sendKeyTo(palInput, Qt::Key_Up);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != step)
                            fails << QStringLiteral("up-to-%1-sel=%2").arg(step).arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("up-to-%1[%2]").arg(step).arg(diag);
                    }

                    // Up-wrap: one press from 0 goes straight to count - 1 (no hidden search-field stop)
                    int const totalCount = paletteObj->property("results").toList().size();
                    sendKeyTo(palInput, Qt::Key_Up);
                    pumpFor(260);
                    if (totalCount <= 0 || paletteObj->property("selectedIndex").toInt() != totalCount - 1
                        || !palInput || !palInput->hasActiveFocus())
                        fails << QStringLiteral("up-wrap-sel=%1/%2").arg(paletteObj->property("selectedIndex").toInt()).arg(totalCount - 1);
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("up-wrap[%1]").arg(diag);

                    // Down-wrap: one press from count - 1 goes straight to 0 (no hidden search-field stop)
                    sendKeyTo(palInput, Qt::Key_Down);
                    pumpFor(260);
                    if (paletteObj->property("selectedIndex").toInt() != 0 || !palInput || !palInput->hasActiveFocus())
                        fails << QStringLiteral("down-wrap-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("down-wrap[%1]").arg(diag);

                    // Typing while scrolled down
                    for (int i = 0; i < 10; ++i)
                        sendKeyTo(palInput, Qt::Key_Down);
                    pumpFor(260);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("beta")));
                    pumpFor(260);
                    int const typedCount = paletteObj->property("results").toList().size();
                    if (paletteObj->property("selectedIndex").toInt() != 0 || typedCount <= 0 || typedCount >= totalCount)
                        fails << QStringLiteral("typed-sel=%1 count=%2/%3").arg(paletteObj->property("selectedIndex").toInt()).arg(typedCount).arg(totalCount);
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("typed[%1]").arg(diag);

                    // Tab view switches ("tab", then shorter "space")
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QString()));
                    pumpFor(260);
                    sendKeyTo(palInput, Qt::Key_Tab);
                    pumpFor(260);
                    if (paletteObj->property("activeScope").toString() != QStringLiteral("tab")
                        || paletteObj->property("selectedIndex").toInt() != 0)
                        fails << QStringLiteral("scope-tab=%1").arg(paletteObj->property("activeScope").toString());
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("scope-tab[%1]").arg(diag);

                    sendKeyTo(palInput, Qt::Key_Tab);
                    pumpFor(260);
                    if (paletteObj->property("activeScope").toString() != QStringLiteral("space")
                        || paletteObj->property("selectedIndex").toInt() != 0)
                        fails << QStringLiteral("scope-space=%1").arg(paletteObj->property("activeScope").toString());
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("scope-space[%1]").arg(diag);

                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    pumpFor(120);

                    // Resting pointer: a cursor parked where the palette opens or scrolls must not steal selection.
                    // Only genuine pointer movement (>= 2 px) transfers selection to the hovered row.
                    auto moveMouse = [&](QPointF p) {
                        if (!quickWin)
                            return;
                        QMouseEvent mv(QEvent::MouseMove, p, p, quickWin->mapToGlobal(p), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &mv);
                    };
                    auto rowSceneCenter = [&](int idx) -> QPointF {
                        if (!palList)
                            return QPointF(0, 0);
                        QQuickItem* r = nullptr;
                        QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, r), Q_ARG(int, idx));
                        if (r)
                            return r->mapToScene(QPointF(r->width() / 2.0, r->height() / 2.0));
                        return palList->mapToScene(QPointF(palList->width() / 2.0, 44.0 * idx + 22.0));
                    };

                    if (quickWin && palList) {
                        moveMouse(QPointF(3.0, quickWin->height() - 3.0));
                        pumpFor(60);
                        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                        waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                        pumpFor(260);
                        QPointF const row3Pt = rowSceneCenter(3);
                        QPointF const row2Pt = rowSceneCenter(2);
                        int const restTotal = paletteObj->property("results").toList().size();
                        int const downTarget = std::min(12, std::max(0, restTotal - 1));
                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                        pumpFor(120);

                        // Open over resting pointer at row 3 -> must stay on row 0.
                        moveMouse(row3Pt);
                        pumpFor(60);
                        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                        waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                        pumpFor(300);
                        if (paletteObj->property("selectedIndex").toInt() != 0)
                            fails << QStringLiteral("rest-open-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-open[%1]").arg(diag);

                        // Press Down 12 times with pointer resting -> scrolling rows under cursor must not hijack selection.
                        for (int i = 0; i < downTarget; ++i) {
                            sendKeyTo(palInput, Qt::Key_Down);
                            pumpFor(40);
                        }
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != downTarget)
                            fails << QStringLiteral("rest-down%1-sel=%2").arg(downTarget).arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-down%1[%2]").arg(downTarget).arg(diag);

                        // Close and reopen over the same resting pointer, then Up-wrap and Down-wrap.
                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                        pumpFor(120);
                        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                        waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                        pumpFor(300);
                        if (paletteObj->property("selectedIndex").toInt() != 0)
                            fails << QStringLiteral("rest-reopen-sel=%1").arg(paletteObj->property("selectedIndex").toInt());

                        sendKeyTo(palInput, Qt::Key_Up);
                        pumpFor(260);
                        if (restTotal <= 0 || paletteObj->property("selectedIndex").toInt() != restTotal - 1)
                            fails << QStringLiteral("rest-up-wrap-sel=%1/%2").arg(paletteObj->property("selectedIndex").toInt()).arg(restTotal - 1);
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-up-wrap[%1]").arg(diag);

                        sendKeyTo(palInput, Qt::Key_Down);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 0)
                            fails << QStringLiteral("rest-down-wrap-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-down-wrap[%1]").arg(diag);

                        // Real pointer move to row 2 must select row 2.
                        moveMouse(row2Pt);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 2)
                            fails << QStringLiteral("rest-move-row2-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-move-row2[%1]").arg(diag);

                        // Keyboard regains control over parked pointer.
                        sendKeyTo(palInput, Qt::Key_Down);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 3)
                            fails << QStringLiteral("rest-key-after-hover-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-key-after-hover[%1]").arg(diag);

                        // Real pointer nudge >= 2 px inside row 2 re-selects row 2.
                        moveMouse(QPointF(row2Pt.x() + 6.0, row2Pt.y()));
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 2)
                            fails << QStringLiteral("rest-nudge-row2-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-nudge-row2[%1]").arg(diag);

                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                        moveMouse(QPointF(3.0, quickWin->height() - 3.0));
                        pumpFor(120);
                    } else {
                        fails << QStringLiteral("rest-missing-win-or-list");
                    }

                    reportStep(
                        QStringLiteral("7.highlight-geometry-and-wrap"),
                        fails.isEmpty(),
                        fails.isEmpty() ? QStringLiteral("open/down1-3/up-wrap/down-wrap/type/tab-switch/resting-pointer aligned") : fails.join(QStringLiteral("; ")));
                }

                // ---- Step 8 (RAV-135): Empty-query order is newest-used first across Spaces & persists across restart ----
                {
                    QVector<Ravel::ImportPlanItem> importItems;
                    Ravel::ImportPlanItem impA;
                    impA.url = QStringLiteral("https://aaa-imported-1.ravel.test");
                    impA.title = QStringLiteral("AAA Imported First");
                    impA.forceToday = true;
                    importItems.append(impA);
                    Ravel::ImportPlanItem impB;
                    impB.url = QStringLiteral("https://aab-imported-2.ravel.test");
                    impB.title = QStringLiteral("AAB Imported Second");
                    impB.forceToday = true;
                    importItems.append(impB);
                    auto const impRes = tabMgr->applyImportPlan(QStringLiteral("default"), false, {}, importItems);
                    int const imp1 = impRes.createdTabIds.value(0, -1);
                    int const imp2 = impRes.createdTabIds.value(1, -1);
                    int const bgNeverUsed = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://aac-bg.ravel.test"), false);

                    int const used1 = tabMgr->createTab(QStringLiteral("https://zzz-oldest.ravel.test"), false, -1, true);
                    int const used2 = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://mmm-middle.ravel.test"), false);
                    int const used3 = tabMgr->createTab(QStringLiteral("https://ttt-second.ravel.test"), false, -1, true);
                    int const used4 = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://nnn-newest.ravel.test"), false);

                    tabMgr->activateTab(used1);
                    tabMgr->activateTab(used2);
                    tabMgr->activateTab(used3);
                    tabMgr->activateTab(used4);
                    pumpFor(60);

                    auto extractTabIds = [](QVariantList const& list) {
                        QStringList out;
                        for (QVariant const& v : list) {
                            QVariantMap const m = v.toMap();
                            if (m.value(QStringLiteral("kind")).toString() == QStringLiteral("tab"))
                                out.append(m.value(QStringLiteral("id")).toString());
                        }
                        return out;
                    };
                    auto extractTabIdsFromItems = [](QVector<Ravel::PaletteItemResult> const& items) {
                        QStringList out;
                        for (Ravel::PaletteItemResult const& it : items) {
                            if (it.kind == QStringLiteral("tab"))
                                out.append(it.id);
                        }
                        return out;
                    };

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    pumpFor(120);
                    QStringList const order1 = extractTabIds(paletteObj->property("results").toList());
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    pumpFor(120);
                    QStringList const order2 = extractTabIds(paletteObj->property("results").toList());
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);

                    QString const sessPath = verifyConfigSandboxDir->filePath(QStringLiteral("palette-restart-session.json"));
                    tabMgr->setSessionPathForTesting(sessPath);
                    bool const savedOk = tabMgr->saveSessionNow();
                    tabMgr->setSessionPathForTesting(QString());

                    Ravel::TabManager reloadedMgr;
                    reloadedMgr.setConfigForTesting(config);
                    reloadedMgr.setSessionPathForTesting(sessPath);
                    bool const loadedOk = reloadedMgr.loadSession(/*deferAllTabs=*/true);
                    Ravel::PaletteProvider reloadedProv(/*standaloneForTesting=*/true);
                    reloadedProv.bind(&reloadedMgr, config);
                    QStringList const orderReload = extractTabIdsFromItems(reloadedProv.searchItems(QString(), QStringLiteral("tabs"), 40));

                    QStringList const wantTop4 = {
                        QStringLiteral("tab:%1").arg(used4),
                        QStringLiteral("tab:%1").arg(used3),
                        QStringLiteral("tab:%1").arg(used2),
                        QStringLiteral("tab:%1").arg(used1),
                    };
                    auto checkOrder = [&](QStringList const& ids) -> bool {
                        if (ids.size() < 7)
                            return false;
                        if (ids.mid(0, 4) != wantTop4)
                            return false;
                        int const iImp1 = ids.indexOf(QStringLiteral("tab:%1").arg(imp1));
                        int const iImp2 = ids.indexOf(QStringLiteral("tab:%1").arg(imp2));
                        int const iBg = ids.indexOf(QStringLiteral("tab:%1").arg(bgNeverUsed));
                        int const iUsedAlpha = ids.indexOf(QStringLiteral("tab:%1").arg(tabAlpha));
                        int const iUsedBeta = ids.indexOf(QStringLiteral("tab:%1").arg(tabBeta));
                        int const iUsedGamma = ids.indexOf(QStringLiteral("tab:%1").arg(tabGamma));
                        int const maxUsedIdx = std::max({ iUsedAlpha, iUsedBeta, iUsedGamma, 3 });
                        return iImp1 > maxUsedIdx && iImp2 > iImp1 && iBg > iImp2;
                    };

                    bool const topOk1 = checkOrder(order1);
                    bool const sameOpen2 = (order2 == order1);
                    bool const sameReload = (orderReload == order1) && checkOrder(orderReload);
                    reportStep(
                        QStringLiteral("8.empty-query-order-and-restart"),
                        savedOk && loadedOk && topOk1 && sameOpen2 && sameReload,
                        QStringLiteral("saved=%1 loaded=%2 topOk=%3 sameOpen2=%4 sameReload=%5 open1=[%6] reload=[%7]")
                            .arg(savedOk).arg(loadedOk).arg(topOk1).arg(sameOpen2).arg(sameReload)
                            .arg(order1.mid(0, 8).join(QLatin1Char(',')))
                            .arg(orderReload.mid(0, 8).join(QLatin1Char(','))));
                }

                // ---- Step 9 (RAV-135): Ctrl+K (and rebound shortcut) and Ctrl+H toggle closed as well as open; Esc still closes ----
                {
                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    auto* histPop = rootObj->findChild<QObject*>(QStringLiteral("historyPopover"));
                    auto* histInput = histPop ? histPop->findChild<QQuickItem*>(QStringLiteral("historySearchInput")) : nullptr;
                    QString const prevPalShortcut = config->paletteShortcut();

                    if (quickWin)
                        quickWin->requestActivate();
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    if (histPop)
                        QMetaObject::invokeMethod(histPop, "closeHistory");
                    config->setPaletteProvider(QStringLiteral("builtin"));
                    config->setPaletteShortcut(QStringLiteral("Ctrl+K"));
                    config->flushPendingWrites();
                    pumpFor(80);

                    sendKeyTo(quickWin, Qt::Key_K, Qt::ControlModifier, QStringLiteral("k"));
                    bool const kOpened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_K, Qt::ControlModifier, QStringLiteral("k"));
                    bool const kClosed = waitFor([&]() {
                        return !paletteObj->property("isOpen").toBool() && !paletteObj->property("visible").toBool();
                    }, 1500);

                    config->setPaletteShortcut(QStringLiteral("Ctrl+Space"));
                    config->flushPendingWrites();
                    pumpFor(80);
                    sendKeyTo(quickWin, Qt::Key_Space, Qt::ControlModifier, QStringLiteral(" "));
                    bool const spOpened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Space, Qt::ControlModifier, QStringLiteral(" "));
                    bool const spClosed = waitFor([&]() {
                        return !paletteObj->property("isOpen").toBool() && !paletteObj->property("visible").toBool();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Space, Qt::ControlModifier, QStringLiteral(" "));
                    bool const spReopened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Escape);
                    bool const palEscClosed = waitFor([&]() {
                        return !paletteObj->property("isOpen").toBool() && !paletteObj->property("visible").toBool();
                    }, 1500);

                    config->setPaletteShortcut(prevPalShortcut);
                    config->flushPendingWrites();
                    pumpFor(80);

                    sendKeyTo(quickWin, Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hOpened = histPop && waitFor([&]() {
                        return histPop->property("isOpen").toBool() && histInput && histInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hClosed = histPop && waitFor([&]() {
                        return !histPop->property("isOpen").toBool() && !histPop->property("visible").toBool();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hReopened = histPop && waitFor([&]() {
                        return histPop->property("isOpen").toBool() && histInput && histInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Escape);
                    bool const hEscClosed = histPop && waitFor([&]() {
                        return !histPop->property("isOpen").toBool() && !histPop->property("visible").toBool();
                    }, 1500);

                    bool const step9Ok = kOpened && kClosed && spOpened && spClosed && spReopened
                        && palEscClosed && hOpened && hClosed && hReopened && hEscClosed;
                    reportStep(
                        QStringLiteral("9.shortcut-toggle-palette-and-history"),
                        step9Ok,
                        QStringLiteral("ctrlK=%1/%2 ctrlSpace=%3/%4 palEsc=%5/%6 ctrlH=%7/%8 histEsc=%9/%10")
                            .arg(kOpened).arg(kClosed).arg(spOpened).arg(spClosed)
                            .arg(spReopened).arg(palEscClosed)
                            .arg(hOpened).arg(hClosed).arg(hReopened).arg(hEscClosed));
                }

                // ---- Step 10 (RAV-135): Search box y stays fixed across all 6 views and 0 / 1 / full results ----
                {
                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    if (quickWin)
                        quickWin->requestActivate();
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    QStringList fails;

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const opened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    pumpFor(260);

                    double const baseY = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                    int const fullCount = paletteObj->property("results").toList().size();
                    if (!opened || !palInput || fullCount < 8)
                        fails << QStringLiteral("init(opened=%1,fullCount=%2)").arg(opened).arg(fullCount);

                    // Cycle through all 6 views via Tab: all -> tab -> space -> action -> history -> archive -> all
                    QStringList const wantScopes = {
                        QStringLiteral("tab"),
                        QStringLiteral("space"),
                        QStringLiteral("action"),
                        QStringLiteral("history"),
                        QStringLiteral("archive"),
                        QStringLiteral("all"),
                    };
                    int archiveCount = -1;
                    for (QString const& wantScope : wantScopes) {
                        sendKeyTo(palInput, Qt::Key_Tab);
                        pumpFor(220);
                        QString const gotScope = paletteObj->property("activeScope").toString();
                        double const y = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                        int const cnt = paletteObj->property("results").toList().size();
                        if (wantScope == QStringLiteral("archive"))
                            archiveCount = cnt;
                        if (gotScope != wantScope || std::abs(y - baseY) >= 0.5)
                            fails << QStringLiteral("scope=%1(got=%2,count=%3,y=%4,base=%5)")
                                .arg(wantScope, gotScope).arg(cnt).arg(y, 0, 'f', 1).arg(baseY, 0, 'f', 1);
                    }
                    if (archiveCount != 0)
                        fails << QStringLiteral("expected-0-archive-results(got=%1)").arg(archiveCount);

                    // Explicit 1-result check (web search fallback row)
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("zzzz-no-match-rav135")));
                    pumpFor(220);
                    int const oneCount = paletteObj->property("results").toList().size();
                    double const oneY = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                    if (oneCount != 1 || std::abs(oneY - baseY) >= 0.5)
                        fails << QStringLiteral("one-result(count=%1,y=%2,base=%3)").arg(oneCount).arg(oneY, 0, 'f', 1).arg(baseY, 0, 'f', 1);

                    // Explicit back-to-full-results check
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QString()));
                    pumpFor(220);
                    int const backFullCount = paletteObj->property("results").toList().size();
                    double const backFullY = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                    if (backFullCount < 8 || std::abs(backFullY - baseY) >= 0.5)
                        fails << QStringLiteral("full-result(count=%1,y=%2,base=%3)").arg(backFullCount).arg(backFullY, 0, 'f', 1).arg(baseY, 0, 'f', 1);

                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    pumpFor(120);

                    reportStep(
                        QStringLiteral("10.search-box-fixed-y"),
                        fails.isEmpty(),
                        fails.isEmpty()
                            ? QStringLiteral("baseY=%1 fixed across 6 views + 0/1/%2 results").arg(baseY, 0, 'f', 1).arg(fullCount)
                            : fails.join(QStringLiteral("; ")));
                }

                // ---- Step 6: Zero QML warnings & zero touches to live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel ----
                {
                    provider->clearTestingOverrides();
                    QFileInfo const cfgAfter(realUserRavelConfigDir);
                    bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                        && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);

                    bool runtimeUntouched = true;
                    if (!realUserRavelRuntimeDir.isEmpty()) {
                        QFileInfo const rtAfter(realUserRavelRuntimeDir);
                        runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                            && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                    }
                    bool const step6Ok = qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                    reportStep(
                        QStringLiteral("6.warnings-and-isolation"),
                        step6Ok,
                        QStringLiteral("qmlWarnings=%1 configUntouched=%2 runtimeUntouched=%3")
                            .arg(qmlWarnings.size())
                            .arg(cfgUntouched ? "true" : "false")
                            .arg(runtimeUntouched ? "true" : "false"));
                }

                if (palFailures > 0) {
                    std::cerr << "ravel-shell: verify-palette FAILED (" << palFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-palette OK ("
                              << palPassed << "/" << (palPassed + palFailures)
                              << " checks passed, median="
                              << QString::number(medianMs, 'f', 3).toStdString()
                              << "ms, max="
                              << QString::number(maxMs, 'f', 3).toStdString()
                              << "ms, warnings=0)\n"
                              << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
