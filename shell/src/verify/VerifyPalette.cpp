#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"
#include "palette/PaletteServer.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlError>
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

                int palFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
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

                // ---- Step 5: Zero QML warnings & zero touches to live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel ----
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
                    bool const step5Ok = qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                    reportStep(
                        QStringLiteral("5.warnings-and-isolation"),
                        step5Ok,
                        QStringLiteral("qmlWarnings=%1 configUntouched=%2 runtimeUntouched=%3")
                            .arg(qmlWarnings.size())
                            .arg(cfgUntouched ? "true" : "false")
                            .arg(runtimeUntouched ? "true" : "false"));
                }

                if (palFailures > 0) {
                    std::cerr << "ravel-shell: verify-palette FAILED (" << palFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-palette OK (6/6 checks passed, median="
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
