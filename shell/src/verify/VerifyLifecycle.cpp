#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/HelperLauncherDir.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/TabLifecycleManager.h"
#include "model/OpenFileLimit.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLatin1Char>
#include <QList>
#include <QMap>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QPointF>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickWindow>
#include <QSet>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <memory>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Ravel {

bool runVerifyLifecycle(VerifyContext& ctx)
{
    QTimer::singleShot(0, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& verifyLifecycleServerC = *ctx.verifyLifecycleServerC;
        auto const& peekPage1Url = ctx.peekPage1Url;
        auto const& lifecycleFormUrl = ctx.lifecycleFormUrl;
        auto const& lifecyclePlainUrl = ctx.lifecyclePlainUrl;
        auto const& lifecyclePlainUrlC = ctx.lifecyclePlainUrlC;
        auto const& lifecyclePlainUrlD = ctx.lifecyclePlainUrlD;
        auto const& lifecycleHeavyUrlE = ctx.lifecycleHeavyUrlE;
        auto const& lifecycleHeavyUrlF = ctx.lifecycleHeavyUrlF;
        auto const& lifecycleUploadUrl = ctx.lifecycleUploadUrl;
        auto const& lifecycleSameSiteUrlF = ctx.lifecycleSameSiteUrlF;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
                auto* rootObj = engine.rootObjects().first();
                auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* lifecycle = Ravel::TabLifecycleManager::instance();

                int lcFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++lcFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                auto pumpUntil = [](std::function<bool()> const& pred, int timeoutMs = 6000) -> bool {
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
                };

                auto pumpMs = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                        QThread::msleep(8);
                    }
                };

                auto evalJsSync = [&](Ravel::RavelWebViewItem* view, QString const& script, int timeoutMs = 2000) -> QString {
                    if (!view)
                        return {};
                    // Shared state: a reply that arrives after the timeout must not write to this
                    // (by then gone) stack frame.
                    struct Reply {
                        bool done { false };
                        QString out;
                    };
                    auto reply = std::make_shared<Reply>();
                    view->evaluateJavaScript(script, [reply](QString const& res) {
                        reply->out = res;
                        reply->done = true;
                    });
                    pumpUntil([&]() { return reply->done; }, timeoutMs);
                    return reply->out;
                };

                if (!rootWindow || !tabMgr || !lifecycle) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing rootWindow/tabManager/lifecycle"));
                    QCoreApplication::exit(1);
                    return;
                }

                // Verify real kernel PSI trigger armed cleanly on startup, then disable passive host-noise
                // PSI discard during Steps 1-3 via config so unrelated host activity cannot discard Tab A mid-freeze test.
                bool const realPsiArmedAtStart = lifecycle->psiAvailable() && lifecycle->psiMonitor().isArmed();
                config->setLifecyclePsiDiscard(false);
                config->flushPendingWrites();

                // Wait for Tab A (/lifecycle-spin) to finish loading and expose a live WebContent PID
                int const tabA = tabMgr->activeTabId();
                Ravel::RavelWebViewItem* viewA = nullptr;
                bool const tabAReady = pumpUntil([&]() {
                    viewA = tabMgr->webViewForTab(tabA);
                    return viewA && viewA->webContentPid() > 1 && !viewA->isLoading() && viewA->committedUrl().contains(QStringLiteral("/lifecycle-spin"));
                }, 8000);
                pid_t const pidA = viewA ? static_cast<pid_t>(viewA->webContentPid()) : 0;

                // Scroll Tab A to y=640 and confirm JS loop + CPU ticks are actively spinning while awake
                if (tabAReady) {
                    viewA->runJavaScript(QStringLiteral("window.scrollTo(0, 640);"));
                    pumpMs(150);
                }
                int const ticksAwake1 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();
                pumpMs(120);
                int const ticksAwake2 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();
                double const scrollBeforeFreeze = evalJsSync(viewA, QStringLiteral("String(window.scrollY || 0)")).toDouble();

                // Open and activate Tab B (/lifecycle-form) so Tab A moves to background
                int const tabB = tabMgr->createTab(lifecycleFormUrl, true, -1, true);
                Ravel::RavelWebViewItem* viewB = nullptr;
                bool const tabBReady = pumpUntil([&]() {
                    viewB = tabMgr->webViewForTab(tabB);
                    return viewB && viewB->webContentPid() > 1 && !viewB->isLoading() && viewB->committedUrl().contains(QStringLiteral("/lifecycle-form"));
                }, 8000);
                pid_t const pidB = viewB ? static_cast<pid_t>(viewB->webContentPid()) : 0;

                // ---- Step 1: Real Kernel cgroup v2 Freeze + 0.0% CPU Delta Over 300ms ----
                bool const freezeRequested = tabAReady && lifecycle->freezeAvailable() && lifecycle->freezeTabNow(tabA);
                bool const frozenInKernel = freezeRequested && pumpUntil([&]() {
                    return lifecycle->freezer().isPidFrozen(pidA)
                        && tabMgr->tabLifecycleState(tabA) == QStringLiteral("frozen");
                }, 4000);

                QString const scopeDirA = lifecycle->freezer().cgroupDirForPid(pidA);
                // RAV-48 soak fix: one scope per process (ravel-tab-process-<shell>-<n>.scope), for its whole life.
                QString const expectedScopeSuffix = QStringLiteral("/") + lifecycle->freezer().scopeNameForTab(tabA);
                QString cgroupEventsText;
                if (!scopeDirA.isEmpty()) {
                    QFile ef(scopeDirA + QStringLiteral("/cgroup.events"));
                    if (ef.open(QIODevice::ReadOnly))
                        cgroupEventsText = QString::fromUtf8(ef.readAll());
                }
                bool const eventsFrozen1 = Ravel::CgroupFreezer::parseCgroupEventsFrozen(cgroupEventsText.toUtf8());

                // Allow kernel freeze to settle briefly, then sample /proc/<pidA>/stat over 320ms
                pumpMs(40);
                quint64 cpuStart = 0;
                quint64 cpuEnd = 0;
                bool const readStartOk = Ravel::CgroupFreezer::readProcCpuTicks(pidA, cpuStart);
                pumpMs(320);
                bool const readEndOk = Ravel::CgroupFreezer::readProcCpuTicks(pidA, cpuEnd);
                quint64 const cpuDeltaFrozen = (readStartOk && readEndOk && cpuEnd >= cpuStart) ? (cpuEnd - cpuStart) : 999999;

                bool const step1Ok = tabAReady && tabBReady && (pidA > 1) && (pidB > 1) && (pidA != pidB)
                    && (ticksAwake2 > ticksAwake1)
                    && (scrollBeforeFreeze >= 600.0)
                    && frozenInKernel
                    && scopeDirA.endsWith(expectedScopeSuffix)
                    && QFileInfo(scopeDirA).fileName().startsWith(QStringLiteral("ravel-tab-process-%1-").arg(::getpid()))
                    && eventsFrozen1
                    && readStartOk && readEndOk
                    && (cpuDeltaFrozen == 0);
                reportStep(
                    QStringLiteral("1.kernel-cgroup-freeze"),
                    step1Ok,
                    QStringLiteral("backend=%1 pidA=%2 scope=%3 eventsFrozen=%4 cpuTicksDelta320ms=%5 awakeTicks=%6->%7")
                        .arg(lifecycle->freezeBackend())
                        .arg(static_cast<qint64>(pidA))
                        .arg(QFileInfo(scopeDirA).fileName())
                        .arg(eventsFrozen1 ? "1" : "0")
                        .arg(cpuDeltaFrozen)
                        .arg(ticksAwake1)
                        .arg(ticksAwake2));

                // ---- Step 2: Instant Synchronous Thaw (<50ms) + Exact Scroll & JS Resume ----
                QElapsedTimer thawWall;
                thawWall.start();
                tabMgr->activateTab(tabA);
                double const wallThawMs = static_cast<double>(thawWall.nsecsElapsed()) / 1e6;
                double const sysfsThawMs = lifecycle->lastThawLatencyMs();
                bool const thawedInKernel = !lifecycle->freezer().isPidFrozen(pidA)
                    && tabMgr->tabLifecycleState(tabA) == QStringLiteral("active");

                int const ticksResume1 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();
                double const scrollAfterThaw = evalJsSync(viewA, QStringLiteral("String(window.scrollY || 0)")).toDouble();
                pumpMs(120);
                int const ticksResume2 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();

                bool const step2Ok = thawedInKernel
                    && (sysfsThawMs < 50.0)
                    && (wallThawMs < 50.0)
                    && (scrollAfterThaw >= 600.0)
                    && (ticksResume1 >= ticksAwake2)
                    && (ticksResume2 > ticksResume1);
                reportStep(
                    QStringLiteral("2.instant-thaw-and-resume"),
                    step2Ok,
                    QStringLiteral("sysfsThawMs=%1 wallActivateMs=%2 scrollY=%3 ticks=%4->%5")
                        .arg(QString::number(sysfsThawMs, 'f', 3))
                        .arg(QString::number(wallThawMs, 'f', 3))
                        .arg(scrollAfterThaw)
                        .arg(ticksResume1)
                        .arg(ticksResume2));

                // ---- Step 3: Kept-awake reasons (Split View, Audio, Agent, Settings, Always awake) and
                // RAV-48 sleep levels (Essentials freeze and never unload; pinned tabs unload after 2 h) ----
                int const splitTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->splitTabs(tabA, splitTab);
                int const pinnedTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->setTabPinned(pinnedTab, true);
                int const essentialTab = tabMgr->createTab(lifecyclePlainUrlC, false, -1, true);
                tabMgr->setTabEssential(essentialTab, true);
                int const audioTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->setTabAudibleForTesting(audioTab, true);
                int const agentTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->setTabAgentActive(agentTab, true);
                int const settingsTab = tabMgr->openSettings();
                int const alwaysAwakeTab = tabMgr->createTab(lifecyclePlainUrlD, false, -1, true);
                tabMgr->setTabSleepLevel(alwaysAwakeTab, QStringLiteral("always-awake"));
                tabMgr->activateTab(tabA);

                pumpUntil([&]() {
                    auto hasPid = [&](int tid) {
                        auto* v = tabMgr->webViewForTab(tid);
                        return v && v->webContentPid() > 1 && !v->isLoading();
                    };
                    return hasPid(splitTab) && hasPid(pinnedTab) && hasPid(essentialTab) && hasPid(audioTab) && hasPid(agentTab)
                        && hasPid(alwaysAwakeTab);
                }, 5000);

                qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
                qint64 const twoHoursAgo = nowMs - 2LL * 60LL * 60LL * 1000LL - 60LL * 1000LL;
                for (int tid : { splitTab, pinnedTab, essentialTab, audioTab, agentTab, settingsTab, alwaysAwakeTab })
                    tabMgr->setTabLastActivatedMsForTesting(tid, twoHoursAgo);
                // Keep Tab B recent during Step 3 so only exempt tabs are tested by the sweep
                tabMgr->setTabLastActivatedMsForTesting(tabB, nowMs);

                lifecycle->runLifecycleSweepNow(nowMs);
                pumpUntil([&]() {
                    return tabMgr->isTabUnloaded(pinnedTab) && tabMgr->tabLifecycleState(essentialTab) == QStringLiteral("frozen");
                }, 3000);
                pumpMs(100);

                auto staysAwake = [&](int tid) -> bool {
                    QString const st = tabMgr->tabLifecycleState(tid);
                    return !tabMgr->isTabUnloaded(tid) && st != QStringLiteral("frozen") && st != QStringLiteral("discarded")
                        && st != QStringLiteral("dozing");
                };
                bool const step3Ok = staysAwake(tabA)
                    && staysAwake(splitTab)
                    && staysAwake(audioTab)
                    && staysAwake(agentTab)
                    && staysAwake(settingsTab)
                    && staysAwake(alwaysAwakeTab)
                    && tabMgr->tabLifecycleState(essentialTab) == QStringLiteral("frozen") && !tabMgr->isTabUnloaded(essentialTab)
                    && tabMgr->isTabUnloaded(pinnedTab);
                reportStep(
                    QStringLiteral("3.kept-awake-and-sleep-levels"),
                    step3Ok,
                    QStringLiteral("active=%1 split=%2 pinned=%3 essential=%4 audio=%5 agent=%6 settings=%7 always-awake=%8 pinnedBlockers=%9")
                        .arg(tabMgr->tabLifecycleState(tabA),
                            tabMgr->tabLifecycleState(splitTab),
                            tabMgr->tabLifecycleState(pinnedTab),
                            tabMgr->tabLifecycleState(essentialTab),
                            tabMgr->tabLifecycleState(audioTab),
                            tabMgr->tabLifecycleState(agentTab),
                            tabMgr->tabLifecycleState(settingsTab),
                            tabMgr->tabLifecycleState(alwaysAwakeTab),
                            Ravel::DiscardBlocker::names(lifecycle->lastDiscardBlockers(pinnedTab)).join(QLatin1Char(','))));

                // ---- Step 3b (RAV-48): Doze keeps a tab running in its own scope at low CPU priority ----
                bool const dozeOk = [&]() -> bool {
                    tabMgr->setTabSleepLevel(alwaysAwakeTab, QStringLiteral("doze"));
                    auto* dozeView = tabMgr->webViewForTab(alwaysAwakeTab);
                    pid_t const dozePid = dozeView ? static_cast<pid_t>(dozeView->webContentPid()) : 0;
                    bool const slept = lifecycle->sleepTabNow(alwaysAwakeTab);
                    pumpMs(150);
                    QString const dozeDir = lifecycle->freezer().cgroupDirForTab(alwaysAwakeTab);
                    QString weightText;
                    if (!dozeDir.isEmpty()) {
                        QFile wf(dozeDir + QStringLiteral("/cpu.weight"));
                        if (wf.open(QIODevice::ReadOnly))
                            weightText = QString::fromUtf8(wf.readAll()).trimmed();
                    }
                    bool const ok = slept && dozePid > 1
                        && tabMgr->tabLifecycleState(alwaysAwakeTab) == QStringLiteral("dozing")
                        && !lifecycle->freezer().isPidFrozen(dozePid)
                        && !dozeDir.isEmpty() && lifecycle->freezer().cgroupDirForPid(dozePid) == dozeDir
                        && lifecycle->freezer().appliedCpuWeight(alwaysAwakeTab) == Ravel::CgroupFreezer::kDozeCpuWeight;
                    reportStep(
                        QStringLiteral("3b.doze-low-priority"),
                        ok,
                        QStringLiteral("state=%1 scope=%2 cpu.weight=%3 applied=%4")
                            .arg(tabMgr->tabLifecycleState(alwaysAwakeTab), QFileInfo(dozeDir).fileName(),
                                weightText.isEmpty() ? QStringLiteral("(via systemd)") : weightText)
                            .arg(lifecycle->freezer().appliedCpuWeight(alwaysAwakeTab)));
                    return ok;
                }();
                Q_UNUSED(dozeOk);

                // Clean up extra exemption tabs so Step 4 targets Tab B cleanly
                tabMgr->unsplitTab(splitTab);
                tabMgr->closeTab(splitTab);
                tabMgr->closeTab(pinnedTab);
                tabMgr->closeTab(essentialTab);
                tabMgr->closeTab(audioTab);
                tabMgr->closeTab(agentTab);
                tabMgr->closeTab(settingsTab);
                tabMgr->closeTab(alwaysAwakeTab);

                // ---- Step 4: Stage-2 PSI Discard (0-RAM WebContent teardown + safe snapshot restore) ----
                config->setLifecyclePsiDiscard(true);
                config->flushPendingWrites();
                bool const psiArmedForStep4 = !lifecycle->psiAvailable() || lifecycle->psiMonitor().isArmed();
                tabMgr->activateTab(tabB);
                pumpMs(100);
                viewB->runJavaScript(QStringLiteral(
                    "window.scrollTo(0, 720);"
                    "document.getElementById('draft-note').value = 'saved-before-psi';"
                    "document.getElementById('user-pass').value = 'top-secret-pw';"));
                pumpMs(120);
                QString const preDiscardCheck = evalJsSync(viewB, QStringLiteral(
                    "JSON.stringify({ y: Math.round(window.scrollY), note: document.getElementById('draft-note').value, pw: document.getElementById('user-pass').value })"));

                // Move Tab B to background by activating Tab A
                tabMgr->activateTab(tabA);
                pumpMs(80);
                // RAV-48: memory pressure never unloads a tab seen in the last 10 minutes, and only acts
                // when the system is really short of memory (here: a simulated 6% available).
                tabMgr->setTabLastActivatedMsForTesting(tabB, QDateTime::currentMSecsSinceEpoch() - 11LL * 60LL * 1000LL);
                lifecycle->psiMonitor().setSampleProviderForTesting([]() {
                    return Ravel::PressureSample { .someAvg10 = 42.0, .fullAvg10 = 3.0, .memAvailableBytes = 6, .memTotalBytes = 100 };
                });

                bool const psiTriggered = lifecycle->psiMonitor().simulateMemoryPressureForTesting(42.0, /*bypassCooldown=*/true);
                bool const tabBDiscarded = psiTriggered && pumpUntil([&]() {
                    return tabMgr->tabLifecycleState(tabB) == QStringLiteral("discarded")
                        && tabMgr->isTabUnloaded(tabB)
                        && viewB->webContentPid() == 0;
                }, 4000);

                // Confirm pidB actually terminated (0 MB RAM!)
                bool const pidBTerminated = tabBDiscarded && pumpUntil([&]() {
                    return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(static_cast<qint64>(pidB)));
                }, 3000);

                // Verify in-memory snapshot captured safe field + scrollY and STRICTLY excluded password & csrf
                bool snapshotClean = false;
                if (auto const* tbEntry = tabMgr->tabById(tabB); tbEntry && tbEntry->discardSnapshot.has_value()) {
                    auto const& snap = *tbEntry->discardSnapshot;
                    bool hasSafeNote = false;
                    bool leakedSecret = false;
                    for (auto const& f : snap.fields) {
                        if (f.id == QStringLiteral("draft-note") && f.value == QStringLiteral("saved-before-psi"))
                            hasSafeNote = true;
                        if (f.value.contains(QStringLiteral("top-secret-pw"))
                            || f.value.contains(QStringLiteral("secret-csrf"))
                            || f.type == QStringLiteral("password")
                            || f.type == QStringLiteral("hidden")) {
                            leakedSecret = true;
                        }
                    }
                    snapshotClean = snap.valid && snap.scrollY >= 700.0 && hasSafeNote && !leakedSecret;
                }

                // Reactivate Tab B -> reloads cleanly and restores scrollY + safe input (never password!)
                tabMgr->activateTab(tabB);
                bool const tabBReloaded = pumpUntil([&]() {
                    return viewB && viewB->webContentPid() > 1 && !viewB->isLoading()
                        && viewB->committedUrl().contains(QStringLiteral("/lifecycle-form"));
                }, 8000);
                pumpMs(260); // Wait for restore script + 150ms post-layout retry

                QString const restoredJson = evalJsSync(viewB, QStringLiteral(
                    "JSON.stringify({ y: Math.round(window.scrollY), note: document.getElementById('draft-note').value, pw: document.getElementById('user-pass').value })"));
                QJsonObject const restoredObj = QJsonDocument::fromJson(restoredJson.toUtf8()).object();
                int const restoredY = restoredObj.value(QStringLiteral("y")).toInt(-1);
                QString const restoredNote = restoredObj.value(QStringLiteral("note")).toString();
                QString const restoredPw = restoredObj.value(QStringLiteral("pw")).toString();

                bool const step4Ok = psiArmedForStep4 && tabBDiscarded && pidBTerminated && snapshotClean && tabBReloaded
                    && (restoredY >= 700)
                    && (restoredNote == QStringLiteral("saved-before-psi"))
                    && restoredPw.isEmpty();
                reportStep(
                    QStringLiteral("4.psi-discard-and-restore"),
                    step4Ok,
                    QStringLiteral("psiArmed=%1 pidB=%2 pidBTerminated=%3 snapshotClean=%4 pre=%5 post=%6")
                        .arg(psiArmedForStep4 ? "true" : "false")
                        .arg(static_cast<qint64>(pidB))
                        .arg(pidBTerminated ? "true" : "false")
                        .arg(snapshotClean ? "true" : "false")
                        .arg(preDiscardCheck, restoredJson));

                lifecycle->psiMonitor().setSampleProviderForTesting({});
                // Disable passive PSI discard again for Step 5 so Tab A stays cleanly frozen through exit
                config->setLifecyclePsiDiscard(false);
                config->flushPendingWrites();

                // ---- Step 4b (RAV-48 review #4, soak fix): a frozen tab really gives its memory back ----
                // cgroup v2 charges a page to the cgroup of the process that first touched it and
                // never moves the charge, so a renderer's memory can only be reclaimed through its
                // scope if the renderer allocated it there. Every renderer now has a scope of its
                // own from the moment it starts. For each case below: before sleeping, each of the
                // tab's renderers must have (almost) all its anonymous memory (RssAnon,
                // /proc/<pid>/status) charged to its own scope (memory.stat anon); frozen and
                // compressed, its RssAnon must drop by at least half.
                //   heavy       a tab holding ~160 MB;
                //   shared      two same-site tabs sharing one renderer, put to sleep in turn (the
                //               cloud soak's Wikipedia / GitHub tabs, whose renderer used to move
                //               between the tabs' scopes and leave its memory behind);
                //   cross-site  a tab whose cross-site navigation starts a new renderer;
                //   popup       a window.open() popup tab.
                auto rssAnonKb = [](QList<qint64> const& pids) -> qint64 {
                    qint64 total = 0;
                    for (qint64 pid : pids) {
                        QFile f(QStringLiteral("/proc/%1/status").arg(pid));
                        if (!f.open(QIODevice::ReadOnly))
                            return -1;
                        for (QByteArray const& line : f.readAll().split('\n')) {
                            if (line.startsWith("RssAnon:"))
                                total += line.mid(8).trimmed().split(' ').value(0).toLongLong();
                        }
                    }
                    return total;
                };
                struct MemCase {
                    QString name;
                    bool ok { false };
                    qint64 beforeKb { -1 };
                    qint64 afterKb { -1 };
                    qint64 outsideKb { -1 }; // RssAnon not charged to the processes' own scopes
                    QString detail {};
                };
                QList<MemCase> memCases;
                // Every process of `tabs`, charged where it should be? Per scope the tab's processes
                // sit in: Σ RssAnon of everything in the scope (a renderer and its media helpers)
                // minus the scope's anon, summed over the scopes; -1 when a process has no scope.
                // A renderer starts as ravel-helper-launcher, is moved into a ready scope by writing
                // its pid to cgroup.procs right after the spawn (direct placement), and only then runs
                // the real helper, so all it leaves charged to the shell's cgroup (cgroup v2 never
                // moves charges) is what the launcher touched: about 200-250 KB. The limit: each
                // directly placed process may hold at most kPlacementLimitKb when placed (the shell
                // reads it right after the move, an upper bound for what stays outside), and its scope
                // may leave at most that much outside. Without the launcher a renderer holds 0.9-3 MB
                // when placed on a fast desktop and 16-21 MB on a slow machine (Linux 6.1, the cloud
                // builder), so 4b fails without it; a process placed through systemd may leave nothing.
                constexpr qint64 kPlacementLimitKb = 1024;
                int directPids = 0;
                int scopedPids = 0;
                QStringList placementProblems;
                auto pidRssAnonKb = [&](qint64 pid) -> qint64 { return rssAnonKb({ pid }); };
                auto chargedOutsideKb = [&](QList<int> const& tabs, QStringList& notes, qint64& allowedKb) -> qint64 {
                    QSet<qint64> pids;
                    for (int tid : tabs) {
                        for (qint64 pid : lifecycle->tabProcessIds(tid))
                            pids.insert(pid);
                    }
                    if (pids.isEmpty())
                        return -1;
                    QSet<pid_t> const placeholders = lifecycle->freezer().placeholderPids();
                    QMap<QString, QSet<qint64>> byScope;
                    for (qint64 pid : pids) {
                        QString const dir = lifecycle->freezer().cgroupDirForPid(static_cast<pid_t>(pid));
                        if (dir.isEmpty()) {
                            notes.append(QStringLiteral("pid %1 has no scope").arg(pid));
                            return -1;
                        }
                        byScope[dir].insert(pid);
                    }
                    qint64 outside = 0;
                    allowedKb = 0;
                    for (auto it = byScope.begin(); it != byScope.end(); ++it) {
                        QSet<qint64> members = it.value();
                        QFile procs(it.key() + QStringLiteral("/cgroup.procs"));
                        if (procs.open(QIODevice::ReadOnly)) {
                            for (QByteArray const& line : procs.readAll().split('\n')) {
                                qint64 const p = line.trimmed().toLongLong();
                                if (p > 1 && !placeholders.contains(static_cast<pid_t>(p)))
                                    members.insert(p);
                            }
                        }
                        QFile stat(it.key() + QStringLiteral("/memory.stat"));
                        if (!stat.open(QIODevice::ReadOnly))
                            return -1;
                        qint64 const scopeAnon = static_cast<qint64>(Ravel::CgroupFreezer::parseMemoryStat(stat.readAll()).value(QStringLiteral("anon")) / 1024);
                        qint64 rssSum = 0;
                        for (qint64 pid : members) {
                            qint64 const rss = pidRssAnonKb(pid);
                            if (rss < 0)
                                continue; // gone since the scope was listed
                            rssSum += rss;
                            qint64 const atPlacement = lifecycle->freezer().rssAnonAtPlacementKb(static_cast<pid_t>(pid));
                            bool const direct = lifecycle->freezer().placedDirectly(static_cast<pid_t>(pid));
                            notes.append(QStringLiteral("pid %1 RssAnon %2 MB, %3 KB when placed%4")
                                             .arg(pid)
                                             .arg(rss / 1024)
                                             .arg(atPlacement)
                                             .arg(direct ? QStringLiteral(" (directly)") : QStringLiteral(" (through systemd)")));
                            ++scopedPids;
                            if (direct) {
                                ++directPids;
                                allowedKb += kPlacementLimitKb;
                                if (atPlacement > kPlacementLimitKb)
                                    placementProblems.append(QStringLiteral("pid %1 held %2 KB when placed (limit %3 KB)").arg(pid).arg(atPlacement).arg(kPlacementLimitKb));
                            }
                        }
                        notes.append(QStringLiteral("scope %1: RssAnon %2 MB, charged to it %3 MB")
                                         .arg(QFileInfo(it.key()).fileName())
                                         .arg(rssSum / 1024)
                                         .arg(scopeAnon / 1024));
                        outside += std::max<qint64>(0, rssSum - scopeAnon);
                    }
                    return outside;
                };
                auto waitHeavy = [&](int tid) -> Ravel::RavelWebViewItem* {
                    Ravel::RavelWebViewItem* view = nullptr;
                    bool const loaded = pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->committedUrl().contains(QStringLiteral("/lifecycle-heavy"));
                    }, 8000);
                    bool const filled = loaded && pumpUntil([&]() {
                        return evalJsSync(view, QStringLiteral("String(window.__heavyReady === true)")) == QStringLiteral("true");
                    }, 20000);
                    return filled ? view : nullptr;
                };
                // Freezes and compresses `tabs` (hidden), then fills in the case.
                auto sleepAndMeasure = [&](MemCase& c, QList<int> const& tabs, bool requireBig) {
                    auto& freezer = lifecycle->freezer();
                    tabMgr->activateTab(tabB);
                    pumpMs(200);
                    QSet<qint64> pidSet;
                    for (int tid : tabs) {
                        for (qint64 pid : lifecycle->tabProcessIds(tid))
                            pidSet.insert(pid);
                    }
                    QList<qint64> const pids(pidSet.cbegin(), pidSet.cend());
                    QStringList notes;
                    qint64 startupKb = 0;
                    int const problemsBefore = static_cast<int>(placementProblems.size());
                    c.outsideKb = chargedOutsideKb(tabs, notes, startupKb);
                    bool const placedSmall = placementProblems.size() == problemsBefore;
                    c.beforeKb = rssAnonKb(pids);
                    bool frozen = true;
                    for (int tid : tabs) {
                        tabMgr->setTabSleepLevel(tid, QStringLiteral("freeze"));
                        lifecycle->sleepTabNow(tid);
                    }
                    for (int tid : tabs)
                        frozen = pumpUntil([&]() { return freezer.isTabScopeFrozen(tid); }, 4000) && frozen;
                    bool compressed = frozen;
                    // "Sleep now" again once frozen: freeze + compress (in the background).
                    for (int tid : tabs) {
                        lifecycle->sleepTabNow(tid);
                        compressed = compressed && pumpUntil([&]() {
                            return lifecycle->sleepRuntime(tid).compressed && freezer.reclaimsInFlight() == 0;
                        }, 60000);
                    }
                    pumpMs(300);
                    c.afterKb = rssAnonKb(pids);
                    auto dropPct = [&]() {
                        return c.beforeKb > 0 ? 100.0 * static_cast<double>(c.beforeKb - c.afterKb) / static_cast<double>(c.beforeKb) : 0.0;
                    };
                    // memory.reclaim gives up (EAGAIN) after a few passes that make little progress, which
                    // a busy machine (another run swapping its tabs back in, zram compressing on a loaded
                    // CPU) can cause once. Ravel compresses a frozen tab again later when it is still big
                    // (re-compress); do the same here, on the tab's own scopes, at most twice.
                    int reclaimRetries = 0;
                    while (frozen && compressed && dropPct() < 50.0 && reclaimRetries < 2) {
                        ++reclaimRetries;
                        pumpMs(2000);
                        for (int tid : tabs)
                            freezer.startReclaim(tid, static_cast<quint64>(std::max<qint64>(c.beforeKb, 0)) * 1024);
                        pumpUntil([&]() { return freezer.reclaimsInFlight() == 0; }, 60000);
                        pumpMs(300);
                        c.afterKb = rssAnonKb(pids);
                    }
                    if (reclaimRetries > 0) {
                        qint64 swapFreeKb = -1;
                        QFile meminfo(QStringLiteral("/proc/meminfo"));
                        if (meminfo.open(QIODevice::ReadOnly)) {
                            for (QByteArray const& line : meminfo.readAll().split('\n')) {
                                if (line.startsWith("SwapFree:"))
                                    swapFreeKb = line.mid(9).trimmed().split(' ').value(0).toLongLong();
                            }
                        }
                        notes.append(QStringLiteral("compressed again %1x after a short reclaim (SwapFree %2 MB)").arg(reclaimRetries).arg(swapFreeKb / 1024));
                    }
                    double const drop = dropPct();
                    qint64 const allowedOutside = startupKb;
                    c.ok = frozen && compressed && c.beforeKb > 0 && c.afterKb >= 0
                        && c.outsideKb >= 0 && c.outsideKb <= allowedOutside && placedSmall
                        && (!requireBig || c.beforeKb >= 150 * 1024) && drop >= 50.0;
                    c.detail = QStringLiteral("%1: RssAnon %2 MB -> %3 MB (-%4%), %5 KB charged outside the renderers' own scopes (allowed %6 KB); frozen=%7 compressed=%8; %9")
                                   .arg(c.name)
                                   .arg(c.beforeKb / 1024)
                                   .arg(c.afterKb / 1024)
                                   .arg(QString::number(drop, 'f', 0))
                                   .arg(c.outsideKb)
                                   .arg(allowedOutside)
                                   .arg(frozen ? "true" : "false", compressed ? "true" : "false", notes.join(QStringLiteral("; ")));
                };
                QString const plainUrlD = lifecyclePlainUrlD;
                QString const heavyUrlE = lifecycleHeavyUrlE;
                QString const heavyUrlF = lifecycleHeavyUrlF;

                // heavy
                {
                    MemCase c { QStringLiteral("heavy") };
                    int const tid = tabMgr->createTab(heavyUrlE, true, -1, true);
                    if (waitHeavy(tid))
                        sleepAndMeasure(c, { tid }, /*requireBig=*/true);
                    else
                        c.detail = QStringLiteral("heavy: the page never filled");
                    memCases.append(c);
                    tabMgr->closeTab(tid);
                    pumpMs(150);
                }
                // shared
                {
                    MemCase c { QStringLiteral("shared") };
                    int const t1 = tabMgr->createTab(heavyUrlF, true, -1, true);
                    auto* v1 = waitHeavy(t1);
                    int const t2 = tabMgr->createTab(heavyUrlF + QStringLiteral("?second"), true, -1, true);
                    auto* v2 = waitHeavy(t2);
                    bool const shared = v1 && v2 && v1->webContentPid() == v2->webContentPid();
                    if (v1 && v2) {
                        // Take turns: t1 dozes while t2 is shown, then t2 dozes while t1 is shown
                        // (the old code moved the shared renderer to the awake tab's scope each time).
                        tabMgr->setTabSleepLevel(t1, QStringLiteral("doze"));
                        lifecycle->sleepTabNow(t1);
                        pumpMs(300);
                        tabMgr->activateTab(t1);
                        pumpMs(200);
                        evalJsSync(v1, QStringLiteral("(window.__more = new Uint8Array(96 << 20).fill(7), 'ok')"));
                        tabMgr->setTabSleepLevel(t2, QStringLiteral("doze"));
                        lifecycle->sleepTabNow(t2);
                        pumpMs(300);
                        sleepAndMeasure(c, { t1, t2 }, /*requireBig=*/true);
                        c.detail += QStringLiteral("; one renderer for both tabs=%1").arg(shared ? "true" : "false");
                    } else {
                        c.detail = QStringLiteral("shared: a page never filled");
                    }
                    memCases.append(c);
                    tabMgr->closeTab(t2);
                    tabMgr->closeTab(t1);
                    pumpMs(150);
                }
                // cross-site
                {
                    MemCase c { QStringLiteral("cross-site") };
                    int const tid = tabMgr->createTab(plainUrlD, true, -1, true);
                    Ravel::RavelWebViewItem* view = nullptr;
                    pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->committedUrl().contains(QStringLiteral("/lifecycle-plain"));
                    }, 8000);
                    qint64 const firstPid = view ? view->webContentPid() : 0;
                    if (view)
                        view->loadUrl(heavyUrlE + QStringLiteral("?cross-site"));
                    bool const filled = view && waitHeavy(tid);
                    qint64 const secondPid = view ? view->webContentPid() : 0;
                    if (filled)
                        sleepAndMeasure(c, { tid }, /*requireBig=*/true);
                    else
                        c.detail = QStringLiteral("cross-site: the page never filled");
                    c.detail += QStringLiteral("; new renderer=%1 (%2 -> %3)").arg(firstPid != secondPid ? "true" : "false").arg(firstPid).arg(secondPid);
                    memCases.append(c);
                    tabMgr->closeTab(tid);
                    pumpMs(150);
                }
                // popup
                {
                    MemCase c { QStringLiteral("popup") };
                    int const opener = tabMgr->createTab(plainUrlD + QStringLiteral("?opener"), true, -1, true);
                    Ravel::RavelWebViewItem* openerView = nullptr;
                    pumpUntil([&]() {
                        openerView = tabMgr->webViewForTab(opener);
                        return openerView && openerView->webContentPid() > 1 && !openerView->isLoading();
                    }, 8000);
                    QSet<int> before;
                    for (auto const& t : tabMgr->tabs())
                        before.insert(t.id);
                    // Pop-ups need a user gesture: cover the opener with an element whose click
                    // calls window.open(), then click it (an in-process mouse event on the offscreen
                    // window, as the other verify steps do).
                    if (openerView) {
                        evalJsSync(openerView, QStringLiteral(
                            "(document.body.innerHTML = '<div id=\"pop\" style=\"position:fixed;inset:0;background:#cde\" "
                            "onclick=\"window.open(\\'%1?popup\\', \\'lifecycle_popup\\', \\'width=600,height=400\\')\">open</div>', 'ok')").arg(heavyUrlF));
                        pumpMs(200);
                        QPointF const c = openerView->mapToScene(QPointF(openerView->width() * 0.5, openerView->height() * 0.5));
                        QMouseEvent press(QEvent::MouseButtonPress, c, c, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent release(QEvent::MouseButtonRelease, c, c, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(rootWindow, &press);
                        QCoreApplication::sendEvent(rootWindow, &release);
                    }
                    int popup = -1;
                    pumpUntil([&]() {
                        for (auto const& t : tabMgr->tabs()) {
                            if (!before.contains(t.id))
                                popup = t.id;
                        }
                        return popup >= 0;
                    }, 5000);
                    if (popup >= 0 && waitHeavy(popup))
                        sleepAndMeasure(c, { popup }, /*requireBig=*/true);
                    else
                        c.detail = popup >= 0 ? QStringLiteral("popup: the page never filled") : QStringLiteral("popup: window.open opened no tab");
                    memCases.append(c);
                    if (popup >= 0)
                        tabMgr->closeTab(popup);
                    tabMgr->closeTab(opener);
                    pumpMs(150);
                }
                bool step4bOk = memCases.size() == 4;
                QStringList memDetails;
                qint64 totalOutsideKb = 0;
                for (MemCase const& c : memCases) {
                    step4bOk = step4bOk && c.ok;
                    totalOutsideKb += std::max<qint64>(0, c.outsideKb);
                }
                // The launcher is installed and not turned off, so it must be in use: a fast renderer
                // can stay under the 1 MB placement limit without it, so the limit alone isn't proof.
                bool const launcherExpected = !Ravel::helperLauncherPath().isEmpty() && !qEnvironmentVariableIsSet("RAVEL_NO_HELPER_LAUNCHER");
                bool const launcherMissing = launcherExpected && !Ravel::helperLauncherActive();
                step4bOk = step4bOk && !launcherMissing;
                struct utsname uts {};
                QString const kernel = ::uname(&uts) == 0 ? QString::fromLocal8Bit(uts.release) : QStringLiteral("unknown");
                memDetails.append(QStringLiteral("Linux %1: total charged outside the renderers' own scopes: %2 KB across %3 processes (%4 placed directly, helper launcher %5)%6")
                                      .arg(kernel)
                                      .arg(totalOutsideKb)
                                      .arg(scopedPids)
                                      .arg(directPids)
                                      .arg(Ravel::helperLauncherActive() ? QStringLiteral("on") : QStringLiteral("off"))
                                      .arg((placementProblems.isEmpty() ? QString() : QStringLiteral("; too much before placement: ") + placementProblems.join(QStringLiteral(", ")))
                                          + (launcherMissing ? QStringLiteral("; the helper launcher is installed (%1) but not in use").arg(Ravel::helperLauncherPath()) : QString())));
                for (MemCase const& c : memCases)
                    memDetails.append(c.detail);
                reportStep(QStringLiteral("4b.frozen-tab-gives-memory-back"), step4bOk, memDetails.join(QStringLiteral(" | ")));

                // ---- Step 4g (RAV-48 soak): a big tab frozen half-loaded still unloads on schedule ----
                // The cloud soak's 1.9 GB Stack Overflow tab froze while still loading and stayed
                // frozen for the whole hour: "Loading" kept it from unloading, and a frozen page
                // never finishes loading. Here a ~160 MB page whose image never arrives is frozen
                // mid-load, then made due to unload ("Unload after 5 min", hidden 6 min): the next
                // sweep must stop its load and unload it, and its renderer must exit (0 MB).
                {
                    QString const stuckUrl = QStringLiteral("http://127.0.0.3:%1/lifecycle-heavy-stuck").arg(verifyLifecycleServerC.port());
                    int const stuck = tabMgr->createTab(stuckUrl, true, -1, true);
                    Ravel::RavelWebViewItem* stuckView = nullptr;
                    bool const filled = pumpUntil([&]() {
                        stuckView = tabMgr->webViewForTab(stuck);
                        return stuckView && stuckView->webContentPid() > 1
                            && evalJsSync(stuckView, QStringLiteral("String(window.__heavyReady === true)"), 500) == QStringLiteral("true");
                    }, 20000);
                    bool const stillLoading = filled && stuckView->isLoading();
                    pid_t const stuckPid = stuckView ? static_cast<pid_t>(stuckView->webContentPid()) : 0;
                    qint64 const stuckKb = rssAnonKb({ stuckPid });
                    tabMgr->activateTab(tabB);
                    pumpMs(150);
                    tabMgr->setTabSleepLevel(stuck, QStringLiteral("unload"), QStringLiteral("5m"));
                    bool const frozenLoading = lifecycle->freezeTabNow(stuck)
                        && pumpUntil([&]() { return lifecycle->freezer().isTabScopeFrozen(stuck); }, 4000)
                        && stuckView->isLoading();
                    tabMgr->setTabLastActivatedMsForTesting(stuck, QDateTime::currentMSecsSinceEpoch() - 6LL * 60LL * 1000LL);
                    lifecycle->runLifecycleSweepNow();
                    // RAV-359: come back before the asynchronous history/snapshot replies. The
                    // outstanding image must still be loading, even after those callbacks settle.
                    bool const pending = lifecycle->isDiscardInFlight(stuck);
                    tabMgr->activateTab(stuck);
                    bool const settled = pumpUntil([&]() { return !lifecycle->isDiscardInFlight(stuck); }, 5000);
                    reportStep(QStringLiteral("4g.return-during-unload-preserves-load"),
                        frozenLoading && pending && settled && tabMgr->activeTabId() == stuck
                            && !lifecycle->freezer().isPidFrozen(stuckPid)
                            && tabMgr->webViewForTab(stuck) == stuckView && stuckView->webContentPid() == stuckPid
                            && stuckView->isLoading()
                            && evalJsSync(stuckView, QStringLiteral("String(window.__heavyReady && document.readyState !== 'complete')")) == QStringLiteral("true"));

                    // Leave it hidden this time. The same stuck load must still be reclaimed.
                    tabMgr->activateTab(tabB);
                    lifecycle->freezeTabNow(stuck);
                    tabMgr->setTabLastActivatedMsForTesting(stuck, QDateTime::currentMSecsSinceEpoch() - 6LL * 60LL * 1000LL);
                    lifecycle->runLifecycleSweepNow();
                    bool const unloaded = pumpUntil([&]() { return tabMgr->isTabUnloaded(stuck); }, 10000);
                    bool const exited = unloaded && pumpUntil([&]() {
                        return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(static_cast<qint64>(stuckPid)));
                    }, 5000);
                    bool const step4gOk = filled && stillLoading && frozenLoading && stuckKb >= 150 * 1024 && unloaded && exited;
                    reportStep(QStringLiteral("4g.big-tab-frozen-while-loading-unloads"), step4gOk,
                        QStringLiteral("RssAnon %1 MB, loading when frozen=%2, unloaded=%3, renderer exited=%4, blockers=%5")
                            .arg(stuckKb / 1024)
                            .arg(frozenLoading ? "true" : "false", unloaded ? "true" : "false", exited ? "true" : "false",
                                Ravel::DiscardBlocker::names(lifecycle->lastDiscardBlockers(stuck)).join(QLatin1Char(','))));
                    tabMgr->closeTab(stuck);
                    pumpMs(150);
                }

                // RAV-359: showing a split through its other pane cancels the engine's discard
                // request without activating this tab. Hold both the script and the snapshot
                // response so this tests the exact ordering, independent of machine speed.
                {
                    QPointer<QTcpSocket> script;
                    QPointer<QTcpSocket> capture;
                    QTcpServer server;
                    auto respond = [](QTcpSocket* socket, QByteArray const& type, QByteArray const& body) {
                        if (!socket)
                            return;
                        socket->write("HTTP/1.1 200 OK\r\nContent-Type: " + type + "\r\nConnection: close\r\nContent-Length: "
                            + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                        socket->disconnectFromHost();
                    };
                    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
                        while (auto* socket = server.nextPendingConnection()) {
                            QObject::connect(socket, &QTcpSocket::readyRead, &server, [&, socket]() {
                                if (!socket->canReadLine())
                                    return;
                                QByteArray const line = socket->readLine();
                                socket->disconnect(&server);
                                if (line.startsWith("GET /late.js "))
                                    script = socket;
                                else if (line.startsWith("GET /saving "))
                                    capture = socket;
                                else if (line.startsWith("GET /page "))
                                    respond(socket, "text/html", QByteArrayLiteral(
                                        "<!doctype html><input id=draft><script>"
                                        "const query = document.querySelectorAll.bind(document);"
                                        "document.querySelectorAll = function(s) {"
                                        " if (s === 'iframe, frame') {"
                                        "  document.querySelectorAll = query;"
                                        "  const wait = new XMLHttpRequest(); wait.open('GET','/saving',false); wait.send();"
                                        " } return query(s); };"
                                        "</script><script src='/late.js'></script>"));
                                else
                                    respond(socket, "text/plain", "");
                            });
                        }
                    });
                    bool const listening = server.listen(QHostAddress::LocalHost);
                    int const mate = tabMgr->createTab(lifecycleFormUrl, true, -1, true);
                    int const pane = tabMgr->createTab(QStringLiteral("http://127.0.0.1:%1/page").arg(server.serverPort()), true, -1, true);
                    QPointer<RavelWebViewItem> page;
                    bool const ready = listening && pumpUntil([&]() {
                        page = tabMgr->webViewForTab(pane);
                        return page && script && page->isLoading() && page->hasFrame();
                    });
                    bool const split = ready && !tabMgr->splitTabs(mate, pane).isEmpty();
                    tabMgr->setTabSleepLevel(pane, QStringLiteral("unload"), QStringLiteral("5m"));
                    auto hideAndAge = [&]() {
                        tabMgr->activateTab(tabB);
                        tabMgr->setTabLastActivatedMsForTesting(pane, QDateTime::currentMSecsSinceEpoch() - 360000);
                        lifecycle->runLifecycleSweepNow();
                    };
                    hideAndAge();
                    bool const saving = split && pumpUntil([&]() { return !capture.isNull(); })
                        && lifecycle->isDiscardInFlight(pane);
                    tabMgr->activateTab(mate);
                    bool const shown = page && page->isVisible() && tabMgr->activeTabId() == mate;
                    tabMgr->activateTab(tabB);
                    bool const hiddenAgain = page && !page->isVisible() && lifecycle->isDiscardInFlight(pane);
                    respond(capture, "text/plain", "ok");
                    bool const settled = pumpUntil([&]() { return !lifecycle->isDiscardInFlight(pane); });
                    tabMgr->activateTab(pane);
                    bool const preserved = page && page->isLoading() && !tabMgr->isTabUnloaded(pane);
                    qint64 const pagePid = page ? page->webContentPid() : 0;
                    respond(script, "text/javascript", "window.lateDone = true;");
                    bool const ran = pumpUntil([&]() {
                        return page && !page->isLoading() && evalJsSync(page, QStringLiteral("String(window.lateDone)")) == QStringLiteral("true");
                    });
                    reportStep(QStringLiteral("4g.split-return-finishes-script"), saving && shown && hiddenAgain && settled && preserved && ran,
                        QStringLiteral("saving=%1 shown=%2 hidden=%3 settled=%4 loading=%5 ran=%6")
                            .arg(saving).arg(shown).arg(hiddenAgain).arg(settled).arg(preserved).arg(ran));

                    // A real edit must keep the page loaded across the next idle deadline.
                    if (page) {
                        page->forceActiveFocus();
                        evalJsSync(page, QStringLiteral("document.getElementById('draft').focus()"));
                        QKeyEvent down(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
                        QKeyEvent up(QEvent::KeyRelease, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
                        QCoreApplication::sendEvent(rootWindow, &down);
                        QCoreApplication::sendEvent(rootWindow, &up);
                    }
                    auto hasDraft = [&]() {
                        return page && evalJsSync(page, QStringLiteral("document.getElementById('draft').value")) == QStringLiteral("x");
                    };
                    bool const typed = pumpUntil([&]() {
                        return page && (page->discardBlockers(DiscardReason::Inactivity) & DiscardBlocker::UserEdits)
                            && hasDraft();
                    });
                    hideAndAge();
                    bool const protectedDraft = !lifecycle->isDiscardInFlight(pane) && !tabMgr->isTabUnloaded(pane);
                    tabMgr->activateTab(pane);
                    bool const kept = page && page->webContentPid() == pagePid && hasDraft();
                    reportStep(QStringLiteral("4g.split-draft-survives"), typed && protectedDraft && kept,
                        QStringLiteral("typed=%1 loaded=%2 kept=%3").arg(typed).arg(protectedDraft).arg(kept));
                    tabMgr->activateTab(tabB);
                    tabMgr->closeTab(pane);
                    tabMgr->closeTab(mate);
                }

                // ---- Step 4c (RAV-48 / RAV-70): chosen files keep a tab loaded; stale POST result unloads safely ----
                {
                    using Ravel::DiscardBlocker::FileSelected;
                    using Ravel::DiscardBlocker::PostResult;
                    QTemporaryDir uploadDir;
                    QString const uploadPath = uploadDir.filePath(QStringLiteral("ravel-lifecycle-upload.txt"));
                    {
                        QFile uf(uploadPath);
                        if (uf.open(QIODevice::WriteOnly))
                            uf.write("upload-probe\n");
                    }
                    int const tid = tabMgr->createTab(lifecycleUploadUrl, true, -1, true);
                    Ravel::RavelWebViewItem* view = nullptr;
                    bool const loaded = pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->committedUrl().contains(QStringLiteral("/lifecycle-upload"));
                    }, 8000);
                    auto blockers = [&](Ravel::DiscardReason reason) { return lifecycle->discardBlockersForTab(tid, reason); };
                    quint32 const plainBlockers = loaded ? blockers(Ravel::DiscardReason::Inactivity) : 0xffffffffu;
                    bool picked = false;
                    if (loaded) {
                        view->setFilePickerOverrideForTesting({ uploadPath });
                        view->sendSyntheticClickForTesting(40.0, 30.0, Qt::LeftButton, Qt::NoModifier);
                        picked = pumpUntil([&]() {
                            return evalJsSync(view, QStringLiteral("String(document.getElementById('up').files.length)")) == QStringLiteral("1");
                        }, 6000);
                        view->clearFilePickerOverrideForTesting();
                    }
                    quint32 const fileBlockers = blockers(Ravel::DiscardReason::Inactivity);
                    quint32 const fileUserBlockers = blockers(Ravel::DiscardReason::UserRequest);
                    // Chosen files keep the tab loaded even when hidden past its unload time.
                    tabMgr->activateTab(tabB);
                    pumpMs(100);
                    tabMgr->setTabLastActivatedMsForTesting(tid, QDateTime::currentMSecsSinceEpoch() - 3LL * 60LL * 60LL * 1000LL);
                    lifecycle->runLifecycleSweepNow();
                    pumpMs(400);
                    bool const filesKeptLoaded = !tabMgr->isTabUnloaded(tid) && (lifecycle->lastDiscardBlockers(tid) & FileSelected);

                    // Submit the form: now it shows a POST result, which RAV-70 allows Inactivity to unload (reopens by plain GET).
                    tabMgr->activateTab(tid);
                    pumpMs(100);
                    if (picked)
                        view->runJavaScript(QStringLiteral("document.getElementById('f').submit();"));
                    bool const posted = picked && pumpUntil([&]() {
                        return !view->isLoading() && view->committedUrl().contains(QStringLiteral("/lifecycle-post-result"));
                    }, 8000);
                    quint32 const postBlockers = posted ? blockers(Ravel::DiscardReason::Inactivity) : 0;
                    quint32 const autoPostBlockers = posted ? lifecycle->automaticDiscardBlockers(tid, Ravel::DiscardReason::Inactivity) : 0xffffffffu;
                    tabMgr->activateTab(tabB);
                    pumpMs(100);
                    tabMgr->setTabLastActivatedMsForTesting(tid, QDateTime::currentMSecsSinceEpoch() - 3LL * 60LL * 60LL * 1000LL);
                    lifecycle->runLifecycleSweepNow();
                    bool const postUnloaded = pumpUntil([&]() { return tabMgr->isTabUnloaded(tid); }, 6000);
                    tabMgr->closeTab(tid);
                    pumpMs(100);
                    bool const step4cOk = loaded && !(plainBlockers & (FileSelected | PostResult)) && picked
                        && (fileBlockers & FileSelected) && !(fileUserBlockers & FileSelected) && filesKeptLoaded
                        && posted && (postBlockers & PostResult) && !(postBlockers & FileSelected)
                        && !(autoPostBlockers & PostResult) && postUnloaded;
                    reportStep(
                        QStringLiteral("4c.files-stay-loaded-and-post-results-unload"),
                        step4cOk,
                        QStringLiteral("plain=[%1] afterPicking=[%2] userRequest=[%3] filesKept=%4 postResult=[%5] postUnloaded=%6")
                            .arg(Ravel::DiscardBlocker::names(plainBlockers).join(QLatin1Char(',')),
                                Ravel::DiscardBlocker::names(fileBlockers).join(QLatin1Char(',')),
                                Ravel::DiscardBlocker::names(fileUserBlockers).join(QLatin1Char(',')),
                                filesKeptLoaded ? QStringLiteral("true") : QStringLiteral("false"),
                                Ravel::DiscardBlocker::names(postBlockers).join(QLatin1Char(',')),
                                postUnloaded ? QStringLiteral("true") : QStringLiteral("false")));
                }

                // ---- Step 4d (RAV-48 review #2): Peek on the same site as a frozen tab ----
                // Upstream may put the Peek page in the frozen tab's renderer; the Peek view (not a
                // tab) must count as visible, so that renderer wakes and the page loads.
                {
                    int const tid = tabMgr->createTab(lifecycleSameSiteUrlF, true, -1, true);
                    Ravel::RavelWebViewItem* view = nullptr;
                    bool const loaded = pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->committedUrl().contains(QStringLiteral("/lifecycle-plain"));
                    }, 8000);
                    pid_t const tabPid = view ? static_cast<pid_t>(view->webContentPid()) : 0;
                    tabMgr->activateTab(tabB);
                    pumpMs(100);
                    tabMgr->setTabSleepLevel(tid, QStringLiteral("freeze"));
                    bool const frozen = loaded && lifecycle->freezeTabNow(tid) && pumpUntil([&]() {
                        return lifecycle->freezer().isPidFrozen(tabPid);
                    }, 4000);
                    QMetaObject::invokeMethod(rootWindow, "openPeekWindow",
                        Q_ARG(QVariant, QVariant(lifecycleSameSiteUrlF + QStringLiteral("?peek=1"))), Q_ARG(QVariant, QVariant(false)));
                    Ravel::RavelWebViewItem* peekView = nullptr;
                    bool const peekLoaded = pumpUntil([&]() {
                        peekView = nullptr;
                        for (auto* v : Ravel::RavelWebViewRegistry::instance()->views()) {
                            if (v->tabId() < 0 && v->objectName() == QStringLiteral("peekWebView"))
                                peekView = v;
                        }
                        return peekView && peekView->webContentPid() > 1 && !peekView->isLoading()
                            && peekView->committedUrl().contains(QStringLiteral("peek=1"));
                    }, 8000);
                    pid_t const peekPid = peekView ? static_cast<pid_t>(peekView->webContentPid()) : 0;
                    bool const peekRendererAwake = peekPid > 1 && !lifecycle->freezer().isPidFreezeRequested(peekPid);
                    bool const peekCounted = !lifecycle->nonTabViewIds().isEmpty();
                    QMetaObject::invokeMethod(rootWindow, "dismissPeekWindow");
                    pumpMs(300);
                    tabMgr->closeTab(tid);
                    pumpMs(100);
                    bool const step4dOk = frozen && peekLoaded && peekRendererAwake && peekCounted;
                    reportStep(
                        QStringLiteral("4d.peek-same-site-as-frozen-tab"),
                        step4dOk,
                        QStringLiteral("tabFrozen=%1 peekLoaded=%2 sharedRenderer=%3 peekRendererAwake=%4 peekCountedVisible=%5")
                            .arg(frozen ? "true" : "false", peekLoaded ? "true" : "false",
                                (peekPid > 1 && peekPid == tabPid) ? "true" : "false",
                                peekRendererAwake ? "true" : "false", peekCounted ? "true" : "false"));
                }

                // ---- Step 4e (RAV-48 #8): a crashed shell's frozen tabs are thawed, then stopped ----
                // Stand-in Ladybird helpers ("ladybird-selftest", forked from here) sit frozen in real
                // transient scopes named for a shell PID that has exited. One was orphaned (re-parented
                // away from this shell, as after a crash): it is thawed and stopped. The other is
                // still this shell's child, so whatever its scope's name says, it stays untouched.
                if (lifecycle->freezeBackend() == QStringLiteral("systemd-cgroup-v2") && lifecycle->freezeAvailable()) {
                    auto& fz = lifecycle->freezer();
                    // After fork only async-signal-safe calls: name it, drop our fds, default signals, wait.
                    auto becomeFakeHelper = []() {
                        ::prctl(PR_SET_NAME, "ladybird-selftest", 0, 0, 0);
#if defined(SYS_close_range)
                        ::syscall(SYS_close_range, 3U, ~0U, 0U);
#endif
                        struct sigaction dfl {};
                        dfl.sa_handler = SIG_DFL;
                        for (int sig : { SIGTERM, SIGINT, SIGHUP })
                            ::sigaction(sig, &dfl, nullptr);
                        sigset_t none;
                        ::sigemptyset(&none);
                        ::sigprocmask(SIG_SETMASK, &none, nullptr);
                        for (;;)
                            ::pause();
                    };
                    auto spawnFakeHelper = [&](bool orphaned) -> pid_t {
                        int fds[2];
                        if (::pipe2(fds, O_CLOEXEC) != 0)
                            return -1;
                        pid_t const child = ::fork();
                        if (child == 0) {
                            if (!orphaned)
                                becomeFakeHelper();
                            pid_t const grandchild = ::fork();
                            if (grandchild == 0)
                                becomeFakeHelper();
                            ssize_t const w = ::write(fds[1], &grandchild, sizeof grandchild);
                            ::_exit(w == sizeof grandchild ? 0 : 1);
                        }
                        ::close(fds[1]);
                        pid_t result = child;
                        if (child > 0 && orphaned) {
                            pid_t grandchild = -1;
                            if (::read(fds[0], &grandchild, sizeof grandchild) != sizeof grandchild)
                                grandchild = -1;
                            ::waitpid(child, nullptr, 0);
                            result = grandchild;
                        }
                        ::close(fds[0]);
                        return result;
                    };
                    auto gone = [](pid_t pid) {
                        QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
                        if (!f.open(QIODevice::ReadOnly))
                            return true;
                        QByteArray const stat = f.readAll();
                        qsizetype const closeParen = stat.lastIndexOf(')');
                        return closeParen < 0 || stat.mid(closeParen + 2, 1) == "Z";
                    };
                    QProcess exited;
                    exited.start(QStandardPaths::findExecutable(QStringLiteral("true")), {});
                    exited.waitForStarted(3000);
                    pid_t const deadShell = static_cast<pid_t>(exited.processId());
                    exited.waitForFinished(3000);
                    pid_t const orphanPid = spawnFakeHelper(true);
                    pid_t const childPid = spawnFakeHelper(false);
                    bool const spawned = deadShell > 1 && orphanPid > 1 && childPid > 1 && ::kill(deadShell, 0) != 0 && errno == ESRCH;
                    QString const orphanUnit = Ravel::CgroupFreezer::expectedScopeName(deadShell, 4242);
                    QString const childUnit = Ravel::CgroupFreezer::expectedScopeName(deadShell, 4243);
                    QString const orphanDir = fz.appSliceDir() + QLatin1Char('/') + orphanUnit;
                    QString const childDir = fz.appSliceDir() + QLatin1Char('/') + childUnit;
                    auto readFile = [](QString const& path) {
                        QFile f(path);
                        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
                    };
                    auto writeFreeze = [](QString const& dir, char ch) {
                        QFile f(dir + QStringLiteral("/cgroup.freeze"));
                        return f.open(QIODevice::WriteOnly | QIODevice::Unbuffered) && f.write(&ch, 1) == 1;
                    };
                    auto frozenNow = [&](QString const& dir) { return readFile(dir + QStringLiteral("/cgroup.events")).contains("frozen 1"); };
                    QByteArray const orphanComm = readFile(QStringLiteral("/proc/%1/comm").arg(orphanPid)).trimmed();
                    bool const scoped = spawned && fz.startScopeForTesting(orphanUnit, orphanPid) && fz.startScopeForTesting(childUnit, childPid)
                        && pumpUntil([&]() {
                               return readFile(QStringLiteral("/proc/%1/cgroup").arg(orphanPid)).trimmed().endsWith(("/" + orphanUnit).toUtf8())
                                   && readFile(QStringLiteral("/proc/%1/cgroup").arg(childPid)).trimmed().endsWith(("/" + childUnit).toUtf8());
                           }, 4000);
                    bool const bothFrozen = scoped && writeFreeze(orphanDir, '1') && writeFreeze(childDir, '1')
                        && pumpUntil([&]() { return frozenNow(orphanDir) && frozenNow(childDir); }, 4000);
                    auto ownScopes = [&]() {
                        return QDir(fz.appSliceDir()).entryList({ QStringLiteral("ravel-tab-process-%1-*.scope").arg(::getpid()) }, QDir::Dirs | QDir::NoDotAndDotDot);
                    };
                    QStringList const ownBefore = ownScopes();

                    QStringList const stopped = bothFrozen ? fz.cleanUpCrashedShellScopes() : QStringList {};
                    bool const orphanExited = bothFrozen && pumpUntil([&]() { return gone(orphanPid); }, 10000);
                    bool const orphanUnitGone = pumpUntil([&]() { return !QFileInfo::exists(orphanDir); }, 10000);
                    bool const childUntouched = !gone(childPid) && frozenNow(childDir) && !stopped.contains(childUnit);
                    // This shell's scopes are never in the list (they may still come and go on their own).
                    bool ownUntouched = !ownBefore.isEmpty() && !ownScopes().isEmpty();
                    for (QString const& name : stopped)
                        ownUntouched = ownUntouched && !name.startsWith(QStringLiteral("ravel-tab-process-%1-").arg(::getpid()));

                    // Clean up the stand-ins: thaw and end this shell's child; its empty scope goes away.
                    writeFreeze(childDir, '0');
                    if (childPid > 1) {
                        ::kill(childPid, SIGKILL);
                        ::waitpid(childPid, nullptr, 0);
                    }
                    if (orphanPid > 1 && !gone(orphanPid)) {
                        writeFreeze(orphanDir, '0');
                        ::kill(orphanPid, SIGKILL);
                    }
                    pumpUntil([&]() { return !QFileInfo::exists(childDir) && !QFileInfo::exists(orphanDir); }, 5000);

                    bool const step4eOk = bothFrozen && orphanComm.startsWith("ladybird-") && stopped.contains(orphanUnit)
                        && orphanExited && orphanUnitGone && childUntouched && ownUntouched;
                    reportStep(
                        QStringLiteral("4e.crashed-shell-scopes-cleaned"),
                        step4eOk,
                        QStringLiteral("deadShell=%1 helper=%2 bothFrozen=%3 stopped=[%4] orphanExited=%5 orphanUnitGone=%6 liveShellChildUntouched=%7 ownScopesUntouched=%8")
                            .arg(deadShell)
                            .arg(QString::fromLatin1(orphanComm), bothFrozen ? QStringLiteral("true") : QStringLiteral("false"),
                                stopped.join(QLatin1Char(',')), orphanExited ? QStringLiteral("true") : QStringLiteral("false"),
                                orphanUnitGone ? QStringLiteral("true") : QStringLiteral("false"),
                                childUntouched ? QStringLiteral("true") : QStringLiteral("false"),
                                ownUntouched ? QStringLiteral("true(%1)").arg(ownBefore.size()) : QStringLiteral("false")));
                } else {
                    reportStep(QStringLiteral("4e.crashed-shell-scopes-cleaned"), true,
                        QStringLiteral("skipped: no systemd cgroup v2 backend (%1)").arg(lifecycle->freezeBackend()));
                }

                // ---- Step 4i (RAV-48 soak bug 3): a tab's media helper sleeps with it ----
                // The soak's media decoding processes (80-100 MB each) stayed in the shell's cgroup,
                // never frozen or compressed. A page that loads a short generated WAV gets a
                // MediaServer; it must be in the tab's process set, share its renderer's scope, and
                // freeze with the tab.
                {
                    int const mediaTab = tabMgr->createTab(lifecyclePlainUrlD + QStringLiteral("?media"), true, -1, true);
                    Ravel::RavelWebViewItem* mediaView = nullptr;
                    pumpUntil([&]() {
                        mediaView = tabMgr->webViewForTab(mediaTab);
                        return mediaView && mediaView->webContentPid() > 1 && !mediaView->isLoading();
                    }, 8000);
                    pid_t const rendererPid = mediaView ? static_cast<pid_t>(mediaView->webContentPid()) : 0;
                    if (mediaView) {
                        evalJsSync(mediaView, QStringLiteral(
                            "(() => { const rate = 8000, n = rate * 2; const b = new ArrayBuffer(44 + n * 2); const v = new DataView(b);"
                            " const w = (o, s) => { for (let i = 0; i < s.length; ++i) v.setUint8(o + i, s.charCodeAt(i)); };"
                            " w(0, 'RIFF'); v.setUint32(4, 36 + n * 2, true); w(8, 'WAVE'); w(12, 'fmt '); v.setUint32(16, 16, true);"
                            " v.setUint16(20, 1, true); v.setUint16(22, 1, true); v.setUint32(24, rate, true); v.setUint32(28, rate * 2, true);"
                            " v.setUint16(32, 2, true); v.setUint16(34, 16, true); w(36, 'data'); v.setUint32(40, n * 2, true);"
                            " for (let i = 0; i < n; ++i) v.setInt16(44 + i * 2, Math.round(Math.sin(i / 8) * 8000), true);"
                            " const a = document.createElement('audio'); a.preload = 'auto'; a.muted = true;"
                            " a.src = URL.createObjectURL(new Blob([b], { type: 'audio/wav' })); document.body.appendChild(a); a.load();"
                            " window.__mediaAudio = a; return 'ok'; })()"));
                    }
                    auto mediaHelperOf = [&]() -> pid_t {
                        for (qint64 pid : lifecycle->tabProcessIds(mediaTab)) {
                            if (pid != rendererPid && lifecycle->freezer().helperOwner(static_cast<pid_t>(pid)) == rendererPid)
                                return static_cast<pid_t>(pid);
                        }
                        return 0;
                    };
                    pid_t helperPid = 0;
                    pumpUntil([&]() {
                        helperPid = mediaHelperOf();
                        return helperPid > 1 && lifecycle->freezer().isPidPlaced(helperPid);
                    }, 15000);
                    QString const rendererDir = lifecycle->freezer().cgroupDirForPid(rendererPid);
                    bool const sameScope = helperPid > 1 && !rendererDir.isEmpty() && lifecycle->freezer().cgroupDirForPid(helperPid) == rendererDir;
                    QByteArray comm;
                    {
                        QFile f(QStringLiteral("/proc/%1/comm").arg(helperPid));
                        if (helperPid > 1 && f.open(QIODevice::ReadOnly))
                            comm = f.readAll().trimmed();
                    }
                    tabMgr->activateTab(tabB);
                    pumpMs(150);
                    tabMgr->setTabSleepLevel(mediaTab, QStringLiteral("freeze"));
                    bool const frozenTogether = sameScope && lifecycle->freezeTabNow(mediaTab) && pumpUntil([&]() {
                        return lifecycle->freezer().isPidFrozen(rendererPid) && lifecycle->freezer().isPidFrozen(helperPid);
                    }, 4000);
                    bool const step4iOk = helperPid > 1 && sameScope && frozenTogether;
                    reportStep(QStringLiteral("4i.media-helper-sleeps-with-its-tab"), step4iOk,
                        QStringLiteral("renderer=%1 mediaHelper=%2 (%3) inTabSet=%4 sameScope=%5 frozenTogether=%6")
                            .arg(rendererPid)
                            .arg(helperPid)
                            .arg(QString::fromUtf8(comm))
                            .arg(helperPid > 1 ? "true" : "false", sameScope ? "true" : "false", frozenTogether ? "true" : "false"));
                    tabMgr->closeTab(mediaTab);
                    pumpMs(150);
                }

                // ---- Step 4h (RAV-56): open files at 100 tabs ----
                // Under systemd the soft open-file limit is 1024; the cloud soak ran out at ~25 tabs
                // and crashed at ~32. The shell raises it to the hard limit at startup. Here 100 tabs
                // over five sites are opened (each shown once, as a user would), then closed: the
                // shell's open files per tab are measured, must fit well inside the limit, and must
                // be given back when the tabs close.
                {
                    struct rlimit lim {};
                    ::getrlimit(RLIMIT_NOFILE, &lim);
                    quint64 nrOpen = 1048576;
                    {
                        QFile f(QStringLiteral("/proc/sys/fs/nr_open"));
                        if (f.open(QIODevice::ReadOnly))
                            nrOpen = f.readAll().trimmed().toULongLong();
                    }
                    quint64 const soft = Ravel::OpenFileLimit::softLimit();
                    quint64 const wantSoft = lim.rlim_max == RLIM_INFINITY ? nrOpen : static_cast<quint64>(lim.rlim_max);
                    bool const limitRaised = soft == 0 || soft >= wantSoft;
                    QStringList const sites { lifecyclePlainUrl, lifecyclePlainUrlC, lifecyclePlainUrlD, lifecycleSameSiteUrlF, peekPage1Url };
                    int const fdsBefore = Ravel::OpenFileLimit::openCount();
                    QList<int> many;
                    for (int i = 0; i < 100; ++i) {
                        QString const url = sites.at(i % sites.size()) + QStringLiteral("?tab=%1").arg(i);
                        many.append(tabMgr->createTab(url, true, -1, true));
                        pumpMs(60);
                    }
                    auto loadedCount = [&]() {
                        int n = 0;
                        for (int tid : many) {
                            auto* v = tabMgr->webViewForTab(tid);
                            n += (v && v->webContentPid() > 1 && !v->isLoading()) || tabMgr->tabLifecycleState(tid) == QStringLiteral("frozen") ? 1 : 0;
                        }
                        return n;
                    };
                    pumpUntil([&]() { return loadedCount() == static_cast<int>(many.size()); }, 60000);
                    int const loaded = loadedCount();
                    tabMgr->activateTab(tabB);
                    pumpMs(500);
                    QSet<qint64> renderers;
                    for (int tid : many) {
                        for (qint64 pid : lifecycle->tabProcessIds(tid))
                            renderers.insert(pid);
                    }
                    int const fdsAt100 = Ravel::OpenFileLimit::openCount();
                    double const perTab = (fdsAt100 - fdsBefore) / 100.0;
                    for (int tid : many)
                        tabMgr->closeTab(tid);
                    int fdsAfter = -1;
                    // Closed tabs' processes exit and their connections close over the next moments.
                    pumpUntil([&]() {
                        fdsAfter = Ravel::OpenFileLimit::openCount();
                        return fdsAfter <= fdsBefore + 32;
                    }, 15000);
                    // Well inside the limit (a quarter of it at most), at most 64 per tab (the
                    // soak's worst was ~59), and given back once the tabs close.
                    bool const step4hOk = limitRaised && loaded == 100 && fdsBefore > 0 && fdsAt100 > 0
                        && (soft == 0 || static_cast<quint64>(fdsAt100) <= soft / 4)
                        && perTab <= 64.0 && fdsAfter >= 0 && fdsAfter <= fdsBefore + 32;
                    reportStep(QStringLiteral("4h.open-files-at-100-tabs"), step4hOk,
                        QStringLiteral("softLimit=%1 hard=%2 raised=%3 tabsLoaded=%4 renderers=%5 shellFds %6 -> %7 at 100 tabs (%8 per tab) -> %9 after closing")
                            .arg(soft)
                            .arg(lim.rlim_max == RLIM_INFINITY ? QStringLiteral("unlimited") : QString::number(static_cast<quint64>(lim.rlim_max)))
                            .arg(limitRaised ? "true" : "false")
                            .arg(loaded)
                            .arg(renderers.size())
                            .arg(fdsBefore)
                            .arg(fdsAt100)
                            .arg(QString::number(perTab, 'f', 1))
                            .arg(fdsAfter));
                }

                // ---- Step 4j (RAV-70): memory budget & full-swap guard unload largest frozen tabs, never active/Essentials ----
                {
                    QStringList const sites { lifecyclePlainUrl, lifecyclePlainUrlC, lifecyclePlainUrlD, lifecycleSameSiteUrlF, peekPage1Url };
                    QList<int> hiddenTabs;
                    for (int i = 0; i < 8; ++i) {
                        QString const url = sites.at(i % sites.size()) + QStringLiteral("?budget=%1").arg(i);
                        hiddenTabs.append(tabMgr->createTab(url, true, -1, true));
                        pumpMs(60);
                    }
                    int const essTab = tabMgr->createTab(lifecyclePlainUrl + QStringLiteral("?budget-ess=1"), true, -1, true);
                    tabMgr->setTabEssential(essTab, true);
                    pumpUntil([&]() {
                        for (int tid : hiddenTabs) {
                            auto* v = tabMgr->webViewForTab(tid);
                            if (!v || v->webContentPid() <= 1 || v->isLoading())
                                return false;
                        }
                        auto* ev = tabMgr->webViewForTab(essTab);
                        return ev && ev->webContentPid() > 1 && !ev->isLoading();
                    }, 20000);

                    tabMgr->activateTab(tabB);
                    pumpMs(150);
                    qint64 const fourMinAgo = QDateTime::currentMSecsSinceEpoch() - 4LL * 60LL * 1000LL;
                    QHash<int, quint64> simSizes;
                    for (int i = 0; i < hiddenTabs.size(); ++i) {
                        int const tid = hiddenTabs.at(i);
                        tabMgr->setTabLastActivatedMsForTesting(tid, fourMinAgo);
                        simSizes.insert(tid, static_cast<quint64>(i + 1) * 150ULL * 1024ULL * 1024ULL);
                        lifecycle->freezeTabNow(tid);
                    }
                    tabMgr->setTabLastActivatedMsForTesting(essTab, fourMinAgo);
                    simSizes.insert(essTab, 3000ULL * 1024ULL * 1024ULL); // largest, but Essential (Freeze) -> must stay!
                    lifecycle->freezeTabNow(essTab);
                    pumpUntil([&]() {
                        if (!lifecycle->freezeAvailable())
                            return true;
                        for (int tid : hiddenTabs) {
                            if (tabMgr->tabLifecycleState(tid) != QStringLiteral("frozen"))
                                return false;
                        }
                        return tabMgr->tabLifecycleState(essTab) == QStringLiteral("frozen");
                    }, 6000);

                    // Simulate full swap (3% free, Ravel holds 2 GiB swap) while RAM is comfortable (40% free).
                    lifecycle->setTabMemoryProviderForTesting([&](int tid) -> quint64 { return simSizes.value(tid, 0); });
                    lifecycle->setBrowserFootprintProviderForTesting([]() {
                        return Ravel::CgroupFreezer::CgroupMemoryFootprint {
                            .residentBytes = 3ULL * 1024ULL * 1024ULL * 1024ULL,
                            .swapBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL,
                            .valid = true,
                        };
                    });
                    lifecycle->psiMonitor().setSampleProviderForTesting([]() {
                        return Ravel::PressureSample {
                            .someAvg10 = 1.0,
                            .fullAvg10 = 0.0,
                            .memAvailableBytes = 12ULL * 1024ULL * 1024ULL * 1024ULL,
                            .memTotalBytes = 30ULL * 1024ULL * 1024ULL * 1024ULL,
                            .swapFreeBytes = 256ULL * 1024ULL * 1024ULL,
                            .swapTotalBytes = 8ULL * 1024ULL * 1024ULL * 1024ULL,
                        };
                    });
                    lifecycle->resetPsiCooldownForTesting();

                    int const largestTab = hiddenTabs.last();
                    int const secondLargestTab = hiddenTabs.at(hiddenTabs.size() - 2);
                    bool const firstStarted = lifecycle->runMemoryPressureCheckNow();
                    bool const firstUnloaded = firstStarted && pumpUntil([&]() { return tabMgr->isTabUnloaded(largestTab); }, 8000);
                    // Immediate re-check inside 2.5 s cooldown must not unload a second tab.
                    bool const cooldownHeld = !lifecycle->runMemoryPressureCheckNow();
                    lifecycle->resetPsiCooldownForTesting();
                    bool const secondStarted = lifecycle->runMemoryPressureCheckNow();
                    bool const secondUnloaded = secondStarted && pumpUntil([&]() { return tabMgr->isTabUnloaded(secondLargestTab); }, 8000);

                    bool const activeUntouched = tabMgr->activeTabId() == tabB && !tabMgr->isTabUnloaded(tabB)
                        && tabMgr->tabLifecycleState(tabB) == QStringLiteral("active");
                    bool const essentialUntouched = !tabMgr->isTabUnloaded(essTab);

                    lifecycle->setTabMemoryProviderForTesting({});
                    lifecycle->setBrowserFootprintProviderForTesting({});
                    lifecycle->psiMonitor().setSampleProviderForTesting({});
                    for (int tid : hiddenTabs)
                        tabMgr->closeTab(tid);
                    tabMgr->closeTab(essTab);
                    pumpMs(150);

                    bool const step4jOk = firstUnloaded && cooldownHeld && secondUnloaded && activeUntouched && essentialUntouched;
                    reportStep(
                        QStringLiteral("4j.memory-budget-and-swap-guard"),
                        step4jOk,
                        QStringLiteral("largestUnloaded=%1 cooldownHeld=%2 secondLargestUnloaded=%3 activeUntouched=%4 essentialUntouched=%5")
                            .arg(firstUnloaded ? "true" : "false",
                                cooldownHeld ? "true" : "false",
                                secondUnloaded ? "true" : "false",
                                activeUntouched ? "true" : "false",
                                essentialUntouched ? "true" : "false"));
                }

                // ---- Step 5: Re-freeze Tab A right before exit + zero QML warnings + ~/.config/ravel untouched ----
                // Re-read current WebContent PID of Tab A (it may have been reloaded if real host PSI fired in Step 4).
                pumpUntil([&]() {
                    return viewA && viewA->webContentPid() > 1 && !viewA->isLoading();
                }, 4000);
                pid_t const exitPidA = viewA ? static_cast<pid_t>(viewA->webContentPid()) : 0;
                bool const refrozenForExit = (exitPidA > 1) && lifecycle->freezeTabNow(tabA) && pumpUntil([&]() {
                    return lifecycle->freezer().isPidFrozen(exitPidA)
                        && tabMgr->tabLifecycleState(tabA) == QStringLiteral("frozen");
                }, 4000);

                QFileInfo const afterInfo(realUserRavelConfigDir);
                bool const existedAfter = afterInfo.exists();
                qint64 const mtimeAfter = existedAfter ? afterInfo.lastModified().toMSecsSinceEpoch() : -1;
                bool const userConfigUntouched = (existedAfter == realUserRavelExistedBefore)
                    && (mtimeAfter == realUserRavelMtimeBefore);

                bool const step5Ok = refrozenForExit && qmlWarnings.isEmpty() && userConfigUntouched
                    && (!lifecycle->psiAvailable() || realPsiArmedAtStart);
                reportStep(
                    QStringLiteral("5.exit-while-frozen-and-sandbox"),
                    step5Ok,
                    QStringLiteral("frozenAtExit=%1 qmlWarnings=%2 userConfigUntouched=%3 psiAvailable=%4 realPsiArmed=%5")
                        .arg(refrozenForExit ? "true" : "false")
                        .arg(qmlWarnings.size())
                        .arg(userConfigUntouched ? "true" : "false")
                        .arg(lifecycle->psiAvailable() ? "true" : "false")
                        .arg(realPsiArmedAtStart ? "true" : "false"));

                if (lcFailures > 0) {
                    std::cerr << "ravel-shell: verify-lifecycle FAILED (" << lcFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-lifecycle OK (all steps passed, sysfsThawMs="
                              << QString::number(sysfsThawMs, 'f', 3).toStdString()
                              << ", cpuTicksDeltaFrozen=0, pidBTerminated=true, warnings=0)\n"
                              << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
