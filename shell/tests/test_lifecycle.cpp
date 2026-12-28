#include "config/RavelConfig.h"
#include "engine/HelperLauncherDir.h"
#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/DiscardSnapshot.h"
#include "lifecycle/PsiMemoryMonitor.h"
#include "lifecycle/TabLifecycleManager.h"
#include "lifecycle/TabMemorySampler.h"
#include "media/MediaController.h"
#include "media/MprisService.h"
#include "model/TabManager.h"

#include <QColor>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <array>
#include <functional>
#include <cmath>
#include <iostream>
#include <mutex>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/xattr.h>
#include <sys/wait.h>
#include <spawn.h>
#include <sys/file.h>
#include <fcntl.h>
#include <QElapsedTimer>
#include <QProcess>
#include <QStandardPaths>
#include <cstring>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusConnection>
#    include <QDBusConnectionInterface>
#    include <QDBusMessage>
#    include <QDBusObjectPath>
#    include <QDBusVirtualObject>
#endif

using Ravel::CgroupFreezer;
using Ravel::DiscardReason;
using Ravel::DiscardSnapshot;
namespace DiscardBlocker = Ravel::DiscardBlocker;
using Ravel::LifecycleState;
using Ravel::MediaController;
using Ravel::PsiMemoryMonitor;
using Ravel::RavelConfig;
using Ravel::SleepPolicy;
using Ravel::TabLifecycleManager;
using Ravel::TabManager;
using Ravel::TabMemorySampler;

namespace {

constexpr qint64 kMin = 60LL * 1000LL;
constexpr qint64 kHour = 60LL * kMin;

int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

// A PC with plenty of free memory. The sweeps look at the system's memory and unload tabs when it is
// short, so no test may use the memory this PC happens to have (RAV-211). Tests about low memory set
// their own numbers after this.
void useMadeUpMemory(TabLifecycleManager& mgr)
{
    constexpr quint64 kGiB = 1024ULL * 1024ULL * 1024ULL;
    mgr.psiMonitor().setSampleProviderForTesting([]() {
        return Ravel::PressureSample {
            .someAvg10 = 0.0, .fullAvg10 = 0.0,
            .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
            .swapFreeBytes = 8 * kGiB, .swapTotalBytes = 8 * kGiB,
        };
    });
}

void testCgroupPathAndEventsParsing()
{
    pid_t const shellPid = 4242;
    pid_t const childPid = 9001;

    // RAV-48 soak fix: one scope per PROCESS (ravel-tab-process-<shellPid>-<n>.scope), for its life.
    expect(CgroupFreezer::expectedScopeName(shellPid, childPid) == QStringLiteral("ravel-tab-process-4242-9001.scope"),
        QStringLiteral("expectedScopeName formats shellPid-scopeId"));
    expect(CgroupFreezer::expectedScopeName(shellPid, 0) == QStringLiteral("ravel-tab-process-4242-0.scope"),
        QStringLiteral("expectedScopeName accepts scope id 0"));
    expect(CgroupFreezer::expectedScopeName(shellPid, -1).isEmpty(),
        QStringLiteral("expectedScopeName rejects negative scope ids"));
    expect(CgroupFreezer::expectedScopeName(1, 5).isEmpty(),
        QStringLiteral("expectedScopeName rejects shell pid 1"));
    expect(CgroupFreezer::expectedScopeName(0, 5).isEmpty(),
        QStringLiteral("expectedScopeName rejects shell pid 0"));

    QByteArray const procCgroup = "0::/user.slice/user-1000.slice/user@1000.service/app.slice/ravel-tab-process-4242-9001.scope\n";
    QString const relPath = CgroupFreezer::parseCgroupV2RelativePath(procCgroup);
    expect(relPath == QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/ravel-tab-process-4242-9001.scope"),
        QStringLiteral("parseCgroupV2RelativePath extracts unified hierarchy path"));
    expect(CgroupFreezer::validateScopeCgroupPath(relPath, shellPid, childPid),
        QStringLiteral("valid scope path accepted"));

    // Reject path traversal, root, parent, wrong PIDs, trailing slash, control chars.
    QStringList const badPaths = {
        QString(),
        QStringLiteral("/"),
        QStringLiteral("/user.slice/user-1000.slice/user@1000.service"),
        QStringLiteral("/user.slice/../ravel-tab-process-4242-9001.scope"),
        QStringLiteral("/user.slice/ravel-tab-process-4242-9001.scope/"),
        QStringLiteral("/user.slice//ravel-tab-process-4242-9001.scope"),
        QStringLiteral("user.slice/ravel-tab-process-4242-9001.scope"),
        QStringLiteral("/user.slice/ravel-tab-process-4242-9002.scope"),
        QStringLiteral("/user.slice/ravel-tab-process-9999-9001.scope"),
        QStringLiteral("/user.slice/ravel-tab-process-4242-9001.scope/sub"),
        QStringLiteral("/user.slice/ravel-tab-process-4242-9001.scope\n"),
        QStringLiteral("/user.slice/ravel-tab-4242-9001.scope"), // an older shell's per-tab scope name
    };
    for (QString const& bad : badPaths) {
        expect(!CgroupFreezer::validateScopeCgroupPath(bad, shellPid, childPid),
            QStringLiteral("must reject unsafe cgroup path '%1'").arg(bad));
    }

    expect(CgroupFreezer::parseCgroupEventsFrozen("populated 1\nfrozen 1\n"),
        QStringLiteral("parseCgroupEventsFrozen detects frozen 1"));
    expect(!CgroupFreezer::parseCgroupEventsFrozen("populated 1\nfrozen 0\n"),
        QStringLiteral("parseCgroupEventsFrozen detects frozen 0"));
    expect(!CgroupFreezer::parseCgroupEventsFrozen("populated 0\n"),
        QStringLiteral("parseCgroupEventsFrozen defaults false when missing"));

    // /proc/<pid>/stat parsing with spaces and parentheses in comm
    QByteArray const trickyStat = "9001 (Web Content (1)) S 4242 4242 1000 0 -1 4194304 1 0 0 0 12 3 0 0 20 0 1 0 0 0 0";
    expect(CgroupFreezer::parsePpidFromProcStat(trickyStat) == 4242,
        QStringLiteral("parsePpidFromProcStat handles parens and spaces in comm"));
    expect(!CgroupFreezer::isProcessOwnedByShell(::getpid(), ::getpid()),
        QStringLiteral("isProcessOwnedByShell rejects shellPid itself"));
    expect(!CgroupFreezer::isProcessOwnedByShell(1, ::getpid()),
        QStringLiteral("isProcessOwnedByShell rejects PID 1"));
}

void testPidRefcounting()
{
    CgroupFreezer freezer;
    QSet<pid_t> frozenPids;
    int freezeCalls = 0;
    int thawCalls = 0;

    freezer.setTestBackendHooks(CgroupFreezer::TestBackendHooks {
        .freezePid = [&](pid_t pid) {
            ++freezeCalls;
            frozenPids.insert(pid);
            return true;
        },
        .thawPid = [&](pid_t pid) {
            ++thawCalls;
            frozenPids.remove(pid);
            return true;
        },
        .isPidFrozen = [&](pid_t pid) {
            return frozenPids.contains(pid);
        },
    });

    // Two tabs sharing one WebContent PID (e.g. window.open opener pair).
    pid_t const sharedPid = 55001;
    pid_t const soloPid = 55002;
    freezer.associateTabWithPid(10, sharedPid);
    freezer.associateTabWithPid(11, sharedPid);
    freezer.associateTabWithPid(12, soloPid);

    // Making only tab 10 eligible MUST NOT freeze sharedPid!
    freezer.setTabFreezeEligible(10, true);
    expect(!freezer.isPidFrozen(sharedPid) && freezeCalls == 0,
        QStringLiteral("shared PID must NOT freeze when only 1 of 2 tabs is eligible"));

    // Making tab 11 also eligible freezes sharedPid!
    freezer.setTabFreezeEligible(11, true);
    expect(freezer.isPidFrozen(sharedPid) && freezeCalls == 1,
        QStringLiteral("shared PID freezes once ALL associated tabs are eligible"));

    // Waking tab 10 immediately thaws sharedPid!
    freezer.setTabFreezeEligible(10, false);
    expect(!freezer.isPidFrozen(sharedPid) && thawCalls == 1,
        QStringLiteral("waking ANY tab on a shared PID immediately thaws it"));

    // Solo tab freezes independently.
    freezer.setTabFreezeEligible(12, true);
    expect(freezer.isPidFrozen(soloPid) && freezeCalls == 2,
        QStringLiteral("solo tab PID freezes when eligible"));

    // Re-freeze sharedPid, then add a brand-new awake tab 13 to sharedPid -> must thaw immediately!
    freezer.setTabFreezeEligible(10, true);
    expect(freezer.isPidFrozen(sharedPid), QStringLiteral("sharedPid re-freezes when both tabs eligible"));
    freezer.associateTabWithPid(13, sharedPid);
    expect(!freezer.isPidFrozen(sharedPid), QStringLiteral("attaching awake tab to frozen PID immediately thaws it"));

    // thawAll() thaws soloPid as well.
    freezer.thawAll();
    expect(!freezer.isPidFrozen(soloPid) && frozenPids.isEmpty(),
        QStringLiteral("thawAll synchronously thaws every tracked PID"));
}

void testPsiTriggerFormattingAndCooldown()
{
    QByteArray const pSome = PsiMemoryMonitor::formatTriggerPayload(QStringLiteral("some"), 100, 1000);
    expect(pSome == QByteArray("some 100000 1000000\0", 20),
        QStringLiteral("PSI trigger payload matches 'some 100000 1000000\\0'"));

    QByteArray const pFull = PsiMemoryMonitor::formatTriggerPayload(QStringLiteral("full"), 250, 1000);
    expect(pFull == QByteArray("full 250000 1000000\0", 20),
        QStringLiteral("PSI trigger payload matches 'full 250000 1000000\\0'"));

    QByteArray const pClampedLow = PsiMemoryMonitor::formatTriggerPayload(QStringLiteral("bogus"), 5, 1000);
    expect(pClampedLow == QByteArray("some 20000 1000000\0", 19),
        QStringLiteral("PSI trigger clamps low stallMs to 20ms and falls back to 'some'"));

    QByteArray const pClampedHigh = PsiMemoryMonitor::formatTriggerPayload(QStringLiteral("full"), 9999, 1000);
    expect(pClampedHigh == QByteArray("full 500000 1000000\0", 20),
        QStringLiteral("PSI trigger clamps high stallMs to 500ms"));

    QByteArray const samplePsi =
        "some avg10=12.34 avg60=4.56 avg300=1.23 total=99999\n"
        "full avg10=0.50 avg60=0.10 avg300=0.00 total=1234\n";
    expect(std::abs(PsiMemoryMonitor::parseSomeAvg10(samplePsi) - 12.34) < 0.001,
        QStringLiteral("parseSomeAvg10 extracts some avg10 value"));
    expect(std::abs(PsiMemoryMonitor::parseFullAvg10(samplePsi) - 0.50) < 0.001,
        QStringLiteral("parseFullAvg10 extracts full avg10 value"));
    quint64 availBytes = 0;
    quint64 totalBytes = 0;
    expect(PsiMemoryMonitor::parseMemInfo(
               "MemTotal:       32768000 kB\nMemFree:          100000 kB\nMemAvailable:    1638400 kB\n", availBytes, totalBytes)
            && totalBytes == 32768000ULL * 1024ULL && availBytes == 1638400ULL * 1024ULL,
        QStringLiteral("parseMemInfo reads MemTotal and MemAvailable"));
    Ravel::PressureSample const fivePercent { .memAvailableBytes = availBytes, .memTotalBytes = totalBytes };
    expect(std::abs(fivePercent.availableFraction() - 0.05) < 0.0001, QStringLiteral("availableFraction is MemAvailable / MemTotal"));

    PsiMemoryMonitor monitor;
    qint64 fakeNow = 100000;
    monitor.setClockForTesting([&]() { return fakeNow; });
    monitor.setCooldownMs(5000);

    int triggerCount = 0;
    QString lastLevel;
    double lastAvg = 0.0;
    QObject::connect(&monitor, &PsiMemoryMonitor::memoryPressureTriggered, [&](QString const& lvl, double avg) {
        ++triggerCount;
        lastLevel = lvl;
        lastAvg = avg;
    });

    expect(monitor.simulateMemoryPressureForTesting(18.5), QStringLiteral("first PSI pulse fires"));
    expect(triggerCount == 1 && lastLevel == QStringLiteral("some") && std::abs(lastAvg - 18.5) < 0.01,
        QStringLiteral("first PSI pulse emits expected level and avg10"));

    fakeNow += 2000;
    expect(!monitor.simulateMemoryPressureForTesting(22.0), QStringLiteral("second PSI pulse within 5s cooldown is suppressed"));
    expect(triggerCount == 1, QStringLiteral("triggerCount stayed 1 during cooldown"));

    fakeNow += 3000; // total +5000ms
    expect(monitor.simulateMemoryPressureForTesting(31.0), QStringLiteral("PSI pulse after 5s cooldown fires"));
    expect(triggerCount == 2 && std::abs(lastAvg - 31.0) < 0.01, QStringLiteral("triggerCount incremented after cooldown"));

    // Verify monotonic QElapsedTimer default clock enforces cooldown without injected clock
    PsiMemoryMonitor monoMonitor;
    monoMonitor.setCooldownMs(5000);
    expect(monoMonitor.simulateMemoryPressureForTesting(15.0),
        QStringLiteral("monotonic PSI monitor fires first pulse"));
    expect(!monoMonitor.simulateMemoryPressureForTesting(20.0),
        QStringLiteral("monotonic PSI monitor suppresses immediate second pulse within cooldown"));

    // Verify real kernel /proc/pressure/memory arming when readable/writable on host.
    if (monitor.psiAvailable()) {
        monitor.configure(true, QStringLiteral("some"), 100);
        expect(monitor.isArmed(), QStringLiteral("real /proc/pressure/memory trigger armed cleanly"));
        monitor.configure(true, QStringLiteral("full"), 200);
        expect(monitor.isArmed() && monitor.level() == QStringLiteral("full") && monitor.stallMs() == 200,
            QStringLiteral("real /proc/pressure/memory trigger re-arms on config change"));
        monitor.configure(false, QStringLiteral("some"), 100);
        expect(!monitor.isArmed(), QStringLiteral("disabling PSI disarms trigger cleanly"));
    }
}

void testDiscardSnapshotFilteringAndSizeCap()
{
    expect(DiscardSnapshot::isSensitiveField(QStringLiteral("password"), {}, QStringLiteral("u"), QStringLiteral("u")),
        QStringLiteral("type=password is sensitive"));
    expect(DiscardSnapshot::isSensitiveField(QStringLiteral("hidden"), {}, QStringLiteral("x"), QStringLiteral("x")),
        QStringLiteral("type=hidden is sensitive"));
    expect(DiscardSnapshot::isSensitiveField(QStringLiteral("file"), {}, QStringLiteral("f"), QStringLiteral("f")),
        QStringLiteral("type=file is sensitive"));
    expect(DiscardSnapshot::isSensitiveField(QStringLiteral("text"), QStringLiteral("cc-number"), QStringLiteral("n"), QStringLiteral("n")),
        QStringLiteral("autocomplete=cc-number is sensitive"));
    expect(DiscardSnapshot::isSensitiveField(QStringLiteral("text"), QStringLiteral("current-password"), QStringLiteral("n"), QStringLiteral("n")),
        QStringLiteral("autocomplete=current-password is sensitive"));
    expect(DiscardSnapshot::isSensitiveField(QStringLiteral("text"), QStringLiteral("one-time-code"), QStringLiteral("n"), QStringLiteral("n")),
        QStringLiteral("autocomplete=one-time-code is sensitive"));

    for (QString const& badName : {
             QStringLiteral("user_password"),
             QStringLiteral("pwd"),
             QStringLiteral("api_secret"),
             QStringLiteral("authToken"),
             QStringLiteral("_csrf"),
             QStringLiteral("creditCard"),
             QStringLiteral("cvvCode"),
             QStringLiteral("ssn_last4"),
         }) {
        expect(DiscardSnapshot::isSensitiveField(QStringLiteral("text"), {}, badName, QString()),
            QStringLiteral("sensitive name '%1' rejected").arg(badName));
        expect(DiscardSnapshot::isSensitiveField(QStringLiteral("text"), {}, QString(), badName),
            QStringLiteral("sensitive id '%1' rejected").arg(badName));
    }

    expect(!DiscardSnapshot::isSensitiveField(QStringLiteral("text"), QStringLiteral("username"), QStringLiteral("draft_title"), QStringLiteral("title")),
        QStringLiteral("normal text field is safe"));

    // Parse mixed JSON payload containing sensitive and safe inputs
    QJsonArray fields;
    auto addField = [&](QString const& tag, QString const& type, QString const& ac, QString const& name, QString const& id, QString const& value) {
        QJsonObject o;
        o.insert(QStringLiteral("tag"), tag);
        o.insert(QStringLiteral("type"), type);
        o.insert(QStringLiteral("autocomplete"), ac);
        o.insert(QStringLiteral("name"), name);
        o.insert(QStringLiteral("id"), id);
        o.insert(QStringLiteral("value"), value);
        fields.append(o);
    };
    addField(QStringLiteral("input"), QStringLiteral("text"), {}, QStringLiteral("notes"), QStringLiteral("notes"), QStringLiteral("hello world"));
    addField(QStringLiteral("input"), QStringLiteral("password"), {}, QStringLiteral("pw"), QStringLiteral("pw"), QStringLiteral("s3cr3t"));
    addField(QStringLiteral("input"), QStringLiteral("hidden"), {}, QStringLiteral("csrf_token"), QStringLiteral("csrf"), QStringLiteral("tok123"));
    addField(QStringLiteral("input"), QStringLiteral("text"), QStringLiteral("cc-csc"), QStringLiteral("code"), QStringLiteral("code"), QStringLiteral("999"));
    addField(QStringLiteral("textarea"), {}, {}, QStringLiteral("comment"), QStringLiteral("comment"), QStringLiteral("draft text"));

    QJsonObject root;
    root.insert(QStringLiteral("scrollX"), 12);
    root.insert(QStringLiteral("scrollY"), 640);
    root.insert(QStringLiteral("fields"), fields);

    QString const rawJson = QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
    DiscardSnapshot const snap = DiscardSnapshot::fromCapturedJson(rawJson, QStringLiteral("https://example.com/article?ref=1#top"));
    expect(snap.valid, QStringLiteral("snapshot parsed validly"));
    expect(snap.scrollX == 12.0 && snap.scrollY == 640.0, QStringLiteral("scroll offsets captured"));
    expect(snap.fields.size() == 2, QStringLiteral("only 2 safe fields kept (got %1)").arg(snap.fields.size()));
    expect(snap.fields.at(0).id == QStringLiteral("notes") && snap.fields.at(0).value == QStringLiteral("hello world"),
        QStringLiteral("safe text input preserved"));
    expect(snap.fields.at(1).id == QStringLiteral("comment") && snap.fields.at(1).value == QStringLiteral("draft text"),
        QStringLiteral("safe textarea preserved"));

    QString const restoreJs = DiscardSnapshot::buildRestoreScript(snap);
    expect(!restoreJs.contains(QStringLiteral("s3cr3t")) && !restoreJs.contains(QStringLiteral("tok123")) && !restoreJs.contains(QStringLiteral("999")),
        QStringLiteral("restore script never contains sensitive values"));
    expect(restoreJs.contains(QStringLiteral("hello world")) && restoreJs.contains(QStringLiteral("640")),
        QStringLiteral("restore script contains safe values and scrollY"));

    // Origin + path matching
    expect(snap.matchesUrl(QStringLiteral("https://example.com/article")),
        QStringLiteral("snapshot matches same origin+path without query/fragment"));
    expect(snap.matchesUrl(QStringLiteral("https://example.com/article?other=2")),
        QStringLiteral("snapshot matches same origin+path with different query"));
    expect(!snap.matchesUrl(QStringLiteral("https://example.com/other")),
        QStringLiteral("snapshot rejects different path"));
    expect(!snap.matchesUrl(QStringLiteral("https://evil.com/article")),
        QStringLiteral("snapshot rejects different origin"));

    // 16 KiB size cap test
    QJsonArray hugeFields;
    QString const bigChunk(1024, QLatin1Char('A'));
    for (int i = 0; i < 40; ++i) {
        QJsonObject o;
        o.insert(QStringLiteral("tag"), QStringLiteral("textarea"));
        o.insert(QStringLiteral("id"), QStringLiteral("f%1").arg(i));
        o.insert(QStringLiteral("name"), QStringLiteral("f%1").arg(i));
        o.insert(QStringLiteral("value"), bigChunk);
        hugeFields.append(o);
    }
    QJsonObject hugeRoot;
    hugeRoot.insert(QStringLiteral("scrollX"), 0);
    hugeRoot.insert(QStringLiteral("scrollY"), 100);
    hugeRoot.insert(QStringLiteral("fields"), hugeFields);
    DiscardSnapshot const capped = DiscardSnapshot::fromCapturedJson(
        QString::fromUtf8(QJsonDocument(hugeRoot).toJson(QJsonDocument::Compact)),
        QStringLiteral("https://example.com/big"));
    expect(capped.fields.size() > 0 && capped.fields.size() <= 16,
        QStringLiteral("16 KiB cap bounds captured fields (kept %1 of 40)").arg(capped.fields.size()));
}

void testLifecycleManagerExemptionsSweepAndPsiSelection()
{
    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"
        "psi_discard = true\n"
        "exempt_pinned = true\n"
        "exempt_audio = true\n"));

    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    MediaController media;
    media.setConfigForTesting(&cfg);
    media.setTabManager(&tabs);

    TabLifecycleManager mgr(true);
    useMadeUpMemory(mgr);
    qint64 fakeNow = 10'000'000;
    mgr.setClockForTesting([&]() { return fakeNow; });

    QSet<pid_t> frozenPids;
    mgr.freezer().setTestBackendHooks(CgroupFreezer::TestBackendHooks {
        .freezePid = [&](pid_t pid) {
            frozenPids.insert(pid);
            return true;
        },
        .thawPid = [&](pid_t pid) {
            frozenPids.remove(pid);
            return true;
        },
        .isPidFrozen = [&](pid_t pid) {
            return frozenPids.contains(pid);
        },
    });
    mgr.bind(&tabs, &media, &cfg);

    int const activeTab = tabs.createTab(QStringLiteral("https://active.example"), true);
    int const splitPartner = tabs.createTab(QStringLiteral("https://split.example"), false);
    tabs.splitTabs(activeTab, splitPartner);

    int const idleBg1 = tabs.createTab(QStringLiteral("https://bg1.example"), false);
    int const idleBg2 = tabs.createTab(QStringLiteral("https://bg2.example"), false);
    int const pinnedTab = tabs.createTab(QStringLiteral("https://pinned.example"), false);
    tabs.setTabPinned(pinnedTab, true);
    int const essentialTab = tabs.createTab(QStringLiteral("https://essential.example"), false);
    tabs.setTabEssential(essentialTab, true);
    QString const folderId = tabs.createGroup(QStringLiteral("Docs"), false);
    int const folderTab = tabs.createTabInGroup(folderId, QStringLiteral("https://folder.example"), false);
    int const audioTab = tabs.createTab(QStringLiteral("https://audio.example"), false);
    tabs.setTabAudibleForTesting(audioTab, true);
    int const agentTab = tabs.createTab(QStringLiteral("https://agent.example"), false);
    tabs.setTabAgentActive(agentTab, true);
    int const settingsTab = tabs.openSettings();
    tabs.activateTab(activeTab);

    // Associate distinct fake WebContent PIDs
    mgr.freezer().associateTabWithPid(activeTab, 61001);
    mgr.freezer().associateTabWithPid(splitPartner, 61002);
    mgr.freezer().associateTabWithPid(idleBg1, 61003);
    mgr.freezer().associateTabWithPid(idleBg2, 61004);
    mgr.freezer().associateTabWithPid(pinnedTab, 61005);
    mgr.freezer().associateTabWithPid(essentialTab, 61006);
    mgr.freezer().associateTabWithPid(folderTab, 61007);
    mgr.freezer().associateTabWithPid(audioTab, 61008);
    mgr.freezer().associateTabWithPid(agentTab, 61009);

    // Verify canFreezeTab & freezeTabNow refuse all exempt tabs cleanly (MUST-FIX 1)
    expect(mgr.canFreezeTab(idleBg1), QStringLiteral("canFreezeTab true for eligible background tab"));
    expect(!mgr.canFreezeTab(activeTab), QStringLiteral("canFreezeTab false for active tab"));
    expect(!mgr.canFreezeTab(splitPartner), QStringLiteral("canFreezeTab false for visible Split View pane"));
    // RAV-48: pinned, Essentials and folder tabs follow their sleep level instead of being exempt.
    expect(mgr.canFreezeTab(pinnedTab), QStringLiteral("canFreezeTab true for pinned tab (sleep levels)"));
    expect(mgr.canFreezeTab(essentialTab), QStringLiteral("canFreezeTab true for Essential tab (sleep levels)"));
    expect(mgr.canFreezeTab(folderTab), QStringLiteral("canFreezeTab true for folder tab (sleep levels)"));
    expect(!mgr.canFreezeTab(audioTab), QStringLiteral("canFreezeTab false for audible tab"));
    expect(!mgr.canFreezeTab(agentTab), QStringLiteral("canFreezeTab false for agentActive tab"));
    expect(!mgr.canFreezeTab(settingsTab), QStringLiteral("canFreezeTab false for internal settings tab"));

    for (int exemptId : { activeTab, splitPartner, audioTab, agentTab, settingsTab }) {
        expect(!mgr.freezeTabNow(exemptId),
            QStringLiteral("freezeTabNow refuses exempt tab %1 cleanly").arg(exemptId));
        expect(tabs.tabLifecycleState(exemptId) != QStringLiteral("frozen"),
            QStringLiteral("exempt tab %1 never enters Frozen state").arg(exemptId));
    }
    expect(frozenPids.isEmpty(), QStringLiteral("no exempt tab PID was ever frozen"));

    // Make all background tabs appear idle for 5-15 minutes (> 2m freeze, < 30m discard)
    qint64 const fiveMinAgo = fakeNow - 5LL * 60LL * 1000LL;
    qint64 const tenMinAgo = fakeNow - 10LL * 60LL * 1000LL;
    qint64 const fifteenMinAgo = fakeNow - 15LL * 60LL * 1000LL;
    for (int tid : { splitPartner, pinnedTab, essentialTab, folderTab, audioTab, agentTab, settingsTab })
        tabs.setTabLastActivatedMsForTesting(tid, tenMinAgo);
    tabs.setTabLastActivatedMsForTesting(idleBg1, fifteenMinAgo); // older
    tabs.setTabLastActivatedMsForTesting(idleBg2, fiveMinAgo); // newer

    mgr.runLifecycleSweepNow(fakeNow);

    expect(tabs.tabLifecycleState(idleBg1) == QStringLiteral("frozen"), QStringLiteral("idleBg1 frozen after 5m+"));
    expect(tabs.tabLifecycleState(idleBg2) == QStringLiteral("frozen"), QStringLiteral("idleBg2 frozen after 5m"));
    expect(tabs.tabLifecycleState(pinnedTab) == QStringLiteral("frozen"), QStringLiteral("pinned tab frozen after 10m"));
    expect(tabs.tabLifecycleState(essentialTab) == QStringLiteral("frozen"), QStringLiteral("Essential tab frozen after 10m"));
    expect(tabs.tabLifecycleState(folderTab) == QStringLiteral("frozen"), QStringLiteral("folder tab frozen after 10m"));
    expect(mgr.frozenTabCount() == 5, QStringLiteral("frozenTabCount == 5 (got %1)").arg(mgr.frozenTabCount()));

    // Verify every single exemption!
    expect(tabs.tabLifecycleState(activeTab) == QStringLiteral("active"), QStringLiteral("active tab exempt"));
    expect(tabs.tabLifecycleState(splitPartner) != QStringLiteral("frozen"), QStringLiteral("visible Split View pane exempt"));
    expect(tabs.tabLifecycleState(audioTab) != QStringLiteral("frozen"), QStringLiteral("audible tab exempt"));
    expect(tabs.tabLifecycleState(agentTab) != QStringLiteral("frozen"), QStringLiteral("agentActive tab exempt"));
    expect(tabs.tabLifecycleState(settingsTab) != QStringLiteral("frozen"), QStringLiteral("internal ravel://settings tab exempt"));

    // Verify PSI pressure picks oldest frozen tab first (idleBg1 before idleBg2); the system
    // must really be short of memory (here: 8% available).
    mgr.psiMonitor().setSampleProviderForTesting([]() {
        return Ravel::PressureSample { .someAvg10 = 30.0, .fullAvg10 = 1.0, .memAvailableBytes = 8, .memTotalBytes = 100 };
    });
    expect(mgr.selectPsiDiscardCandidate() == idleBg1, QStringLiteral("PSI selects oldest frozen tab first"));
    expect(mgr.psiMonitor().simulateMemoryPressureForTesting(30.0), QStringLiteral("PSI pulse fires"));
    expect(tabs.tabLifecycleState(idleBg1) == QStringLiteral("discarded") && tabs.isTabUnloaded(idleBg1),
        QStringLiteral("PSI discarded oldest frozen tab idleBg1"));
    expect(tabs.tabLifecycleState(idleBg2) == QStringLiteral("frozen"),
        QStringLiteral("PSI sheds only 1 tab per pressure pulse (idleBg2 still frozen)"));
    expect(mgr.discardedTabCount() == 1 && mgr.frozenTabCount() == 4,
        QStringLiteral("counts updated to 4 frozen, 1 discarded"));
    useMadeUpMemory(mgr);

    // Activating frozen tab synchronously thaws it!
    tabs.activateTab(idleBg2);
    expect(!frozenPids.contains(61004) && tabs.tabLifecycleState(idleBg2) == QStringLiteral("active"),
        QStringLiteral("activating frozen tab immediately thaws its PID and marks active"));

    // RAV-48 step 3 (Q4 b): an unloaded tab's scroll survives a restart in session.json, but
    // its form text never goes to disk.
    tabs.activateTab(activeTab);
    DiscardSnapshot secretCheck;
    secretCheck.url = QStringLiteral("https://bg2.example");
    secretCheck.scrollY = 420.0;
    secretCheck.valid = true;
    Ravel::CapturedFormField draft;
    draft.tag = QStringLiteral("textarea");
    draft.id = QStringLiteral("draft");
    draft.value = QStringLiteral("my-unsent-draft-text");
    secretCheck.fields.append(draft);
    tabs.discardTabWithSnapshot(idleBg2, secretCheck);
    QByteArray const sessionBytes = QJsonDocument(tabs.serializeSessionToJson()).toJson(QJsonDocument::Compact);
    expect(!sessionBytes.contains("discardSnapshot") && !sessionBytes.contains("my-unsent-draft-text") && !sessionBytes.contains("fields"),
        QStringLiteral("form text of an unloaded tab is never serialized into session.json"));
    expect(sessionBytes.contains("\"resume\"") && sessionBytes.contains("420"),
        QStringLiteral("the scroll position of an unloaded tab is saved in session.json"));

    // Verify Polish 1: becoming exempt clears freeze eligibility, and disabling lifecycle clears all eligibility!
    int const bg3 = tabs.createTab(QStringLiteral("https://bg3.example"), false);
    int const bg4 = tabs.createTab(QStringLiteral("https://bg4.example"), false);
    mgr.freezer().associateTabWithPid(bg3, 61020);
    mgr.freezer().associateTabWithPid(bg4, 61020); // shared PID
    mgr.freezer().setTabFreezeEligible(bg3, true);
    expect(mgr.freezer().isTabFreezeEligible(bg3), QStringLiteral("bg3 marked freeze-eligible"));
    // RAV-48: pinning no longer exempts a tab (it follows the pinned sleep level).
    tabs.setTabPinned(bg3, true);
    expect(mgr.freezer().isTabFreezeEligible(bg3),
        QStringLiteral("pinning keeps a tab freeze-eligible (pinned tabs sleep too)"));
    // The assistant starting to use bg3 makes it exempt -> its freeze eligibility is cleared.
    tabs.setTabAgentActive(bg3, true);
    expect(!mgr.freezer().isTabFreezeEligible(bg3),
        QStringLiteral("becoming exempt clears freeze eligibility"));

    // Freezing bg4 alone (solo PID) then disabling lifecycle clears eligibility and thaws it.
    int const bg5 = tabs.createTab(QStringLiteral("https://bg5.example"), false);
    mgr.freezer().associateTabWithPid(bg5, 61021);
    expect(mgr.freezeTabNow(bg5), QStringLiteral("bg5 freezes cleanly via freezeTabNow"));
    expect(tabs.tabLifecycleState(bg5) == QStringLiteral("frozen") && mgr.freezer().isTabFreezeEligible(bg5),
        QStringLiteral("bg5 is frozen and eligible"));
    cfg.setLifecycleEnabled(false);
    expect(!mgr.freezer().isTabFreezeEligible(bg5)
            && !frozenPids.contains(61021)
            && tabs.tabLifecycleState(bg5) == QStringLiteral("awake"),
        QStringLiteral("disabling lifecycle clears freeze eligibility and thaws bg5"));
    cfg.setLifecycleEnabled(true);

    // Verify Polish 1 (handlePidFrozenChanged nested thaw):
    // If a sibling tab triggers a synchronous thaw during handlePidFrozenChanged iteration,
    // neither sibling is left stuck in Frozen state.
    int const sharedA = tabs.createTab(QStringLiteral("https://shared-a.example"), false);
    int const sharedB = tabs.createTab(QStringLiteral("https://shared-b.example"), false);
    mgr.freezer().associateTabWithPid(sharedA, 61022);
    mgr.freezer().associateTabWithPid(sharedB, 61022);
    bool nestedThawFired = false;
    QMetaObject::Connection nestedConn = QObject::connect(
        &tabs, &TabManager::tabLifecycleStateChanged, &tabs,
        [&](int tid, QString const& state) {
            if (!nestedThawFired && state == QStringLiteral("frozen") && (tid == sharedA || tid == sharedB)) {
                nestedThawFired = true;
                mgr.thawTabNow(tid == sharedA ? sharedB : sharedA);
            }
        });
    mgr.freezer().setTabFreezeEligible(sharedA, true);
    mgr.freezer().setTabFreezeEligible(sharedB, true);
    QObject::disconnect(nestedConn);
    expect(nestedThawFired, QStringLiteral("nested thaw listener fired during shared-PID freeze"));
    expect(!frozenPids.contains(61022)
            && tabs.tabLifecycleState(sharedA) == QStringLiteral("awake")
            && tabs.tabLifecycleState(sharedB) == QStringLiteral("awake"),
        QStringLiteral("nested thaw during handlePidFrozenChanged leaves neither shared-PID sibling Frozen"));
}

void testAsyncCgroupEventsLagAndNestedThaw()
{
    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"));

    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    MediaController media;
    media.setConfigForTesting(&cfg);
    media.setTabManager(&tabs);

    TabLifecycleManager mgr(true);
    useMadeUpMemory(mgr);
    QSet<pid_t> kernelObservedFrozen;
    // Simulate Linux multi-threaded WebContent where cgroup.freeze="1" succeeds synchronously
    // (freezePid returns true) while cgroup.events (isPidFrozen) still reports frozen=0!
    mgr.freezer().setTestBackendHooks(CgroupFreezer::TestBackendHooks {
        .freezePid = [&](pid_t) {
            // Deliberately do NOT insert into kernelObservedFrozen yet.
            return true;
        },
        .thawPid = [&](pid_t pid) {
            kernelObservedFrozen.remove(pid);
            return true;
        },
        .isPidFrozen = [&](pid_t pid) {
            return kernelObservedFrozen.contains(pid);
        },
    });
    mgr.bind(&tabs, &media, &cfg);

    (void)tabs.createTab(QStringLiteral("https://active-async.example"), true);
    int const bgTab = tabs.createTab(QStringLiteral("https://bg-async.example"), false);
    mgr.freezer().associateTabWithPid(bgTab, 62001);

    expect(mgr.freezeTabNow(bgTab), QStringLiteral("freezeTabNow succeeds when cgroup.events lags"));
    expect(!mgr.freezer().isPidFrozen(62001),
        QStringLiteral("simulated cgroup.events still reports frozen=0 immediately after write"));
    expect(mgr.freezer().isPidFreezeRequested(62001),
        QStringLiteral("isPidFreezeRequested is synchronously true after freeze write"));
    expect(tabs.tabLifecycleState(bgTab) == QStringLiteral("frozen"),
        QStringLiteral("handlePidFrozenChanged marks tab Frozen even before cgroup.events flips to 1"));

    // Thawing synchronously clears isPidFreezeRequested and transitions tab back to Awake.
    expect(mgr.thawTabNow(bgTab), QStringLiteral("thawTabNow succeeds while cgroup.events still lags"));
    expect(!mgr.freezer().isPidFreezeRequested(62001)
            && tabs.tabLifecycleState(bgTab) == QStringLiteral("awake"),
        QStringLiteral("thawTabNow clears isPidFreezeRequested and restores Awake"));

    // Now test shared PID with lagging cgroup.events AND nested thaw during handlePidFrozenChanged:
    // the nested thaw clears isPidFreezeRequested synchronously, so neither sibling stays Frozen.
    int const sharedA = tabs.createTab(QStringLiteral("https://lag-shared-a.example"), false);
    int const sharedB = tabs.createTab(QStringLiteral("https://lag-shared-b.example"), false);
    mgr.freezer().associateTabWithPid(sharedA, 62002);
    mgr.freezer().associateTabWithPid(sharedB, 62002);
    bool nestedThawFired = false;
    QMetaObject::Connection conn = QObject::connect(
        &tabs, &TabManager::tabLifecycleStateChanged, &tabs,
        [&](int tid, QString const& state) {
            if (!nestedThawFired && state == QStringLiteral("frozen") && (tid == sharedA || tid == sharedB)) {
                nestedThawFired = true;
                mgr.thawTabNow(tid == sharedA ? sharedB : sharedA);
            }
        });
    mgr.freezer().setTabFreezeEligible(sharedA, true);
    mgr.freezer().setTabFreezeEligible(sharedB, true);
    QObject::disconnect(conn);
    expect(nestedThawFired, QStringLiteral("nested thaw fired while cgroup.events lagged"));
    expect(!mgr.freezer().isPidFreezeRequested(62002)
            && tabs.tabLifecycleState(sharedA) == QStringLiteral("awake")
            && tabs.tabLifecycleState(sharedB) == QStringLiteral("awake"),
        QStringLiteral("nested thaw clears isPidFreezeRequested and leaves neither sibling Frozen"));
}

void testRav42AgentBusyExemptionAndBackgroundWake()
{
    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"30s\"\n"
        "discard_after = \"5m\"\n"));

    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    MediaController media;
    media.setConfigForTesting(&cfg);
    media.setTabManager(&tabs);

    TabLifecycleManager mgr(true);
    useMadeUpMemory(mgr);
    mgr.bind(&tabs, &media, &cfg);

    QString const personalId = tabs.activeWorkspaceId();
    int const userTab = tabs.createTab(QStringLiteral("https://user.example"), true);
    QString const autoId = tabs.ensureAutomationSpace();
    int const agentTab = tabs.createAgentTab(autoId, QStringLiteral("https://agent.example"));

    expect(!mgr.isTabExempt(agentTab, true),
        QStringLiteral("idle non-active agent tab is not exempt"));

    // Busy tab (e.g. mid snapshot/screenshot/wait) must be exempt from freeze and discard.
    tabs.setTabAgentBusy(agentTab, true);
    expect(mgr.isTabExempt(agentTab, true) && mgr.isTabExempt(agentTab, false),
        QStringLiteral("agentBusy tab is exempt from both freeze and discard"));
    tabs.setTabAgentBusy(agentTab, false);
    expect(!mgr.isTabExempt(agentTab, true),
        QStringLiteral("clearing agentBusy restores normal lifecycle eligibility"));

    // Discarded agentOpened tab wakes via setTabLoaded(true) WITHOUT switching Space or activating.
    tabs.setTabLoaded(agentTab, false);
    expect(!tabs.tabById(agentTab)->isLoaded
            && tabs.tabLifecycleState(agentTab) == QStringLiteral("discarded"),
        QStringLiteral("agentTab transitions to discarded"));
    tabs.setTabLoaded(agentTab, true);
    expect(tabs.tabById(agentTab)->isLoaded
            && tabs.tabLifecycleState(agentTab) == QStringLiteral("awake")
            && tabs.activeWorkspaceId() == personalId
            && tabs.activeTabId() == userTab,
        QStringLiteral("waking discarded agentOpened tab never activates it or switches Space"));
}

// ---------------------------------------------------------------------------------------------
// RAV-48 step 1: whole-tab freezing (fake cgroup tree) and upstream discard signals
// ---------------------------------------------------------------------------------------------

QSet<pid_t> readProcsFile(QString const& path)
{
    QSet<pid_t> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return out;
    for (QByteArray const& line : f.readAll().split('\n')) {
        bool ok = false;
        qint64 const v = line.trimmed().toLongLong(&ok);
        if (ok)
            out.insert(static_cast<pid_t>(v));
    }
    return out;
}

QByteArray readFileTrimmed(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll().trimmed();
}

// The scope directory a process sits in, under the fake tree's app.slice ("" when not placed).
QString fakeScopeDir(QTemporaryDir const& root, CgroupFreezer const& freezer, pid_t pid)
{
    QString const dir = freezer.cgroupDirForPid(pid);
    if (dir.isEmpty() || !dir.startsWith(QDir(root.path()).canonicalPath() + QStringLiteral("/app.slice/")))
        return {};
    return dir;
}

QByteArray readTabsXattr(QString const& dir)
{
    char buf[256];
    ssize_t const n = ::getxattr(QFile::encodeName(dir).constData(), "user.ravel.tabs", buf, sizeof(buf));
    return n >= 0 ? QByteArray(buf, static_cast<qsizetype>(n)) : QByteArray("?");
}

void testWholeTabFreezeInFakeCgroupTree()
{
    QTemporaryDir root;
    expect(root.isValid(), QStringLiteral("temp cgroup root created"));
    CgroupFreezer freezer;
    freezer.setFakeCgroupRootForTesting(root.path());
    expect(freezer.isAvailable() && freezer.backend() == QStringLiteral("fake-cgroup-tree"),
        QStringLiteral("fake cgroup tree backend is available"));

    // A hidden tab whose top-level renderer embeds two cross-site iframes (two more renderers).
    int const tab = 7;
    pid_t const mainPid = 71001;
    pid_t const iframeA = 71002;
    pid_t const iframeB = 71003;
    freezer.setTabPids(tab, { mainPid, iframeA, iframeB }, mainPid);
    freezer.setTabFreezeEligible(tab, true);

    // One scope per process: three scopes, each holding exactly its process, each frozen.
    QStringList dirs;
    for (pid_t pid : { mainPid, iframeA, iframeB }) {
        QString const dir = fakeScopeDir(root, freezer, pid);
        expect(!dir.isEmpty() && QFileInfo(dir).fileName().startsWith(QStringLiteral("ravel-tab-process-%1-").arg(freezer.shellPid())),
            QStringLiteral("process %1 has a ravel-tab-process-<shell>-<n>.scope of its own").arg(pid));
        expect(readProcsFile(dir + QStringLiteral("/cgroup.procs")) == QSet<pid_t> { pid },
            QStringLiteral("process %1's scope holds just it").arg(pid));
        expect(readFileTrimmed(dir + QStringLiteral("/cgroup.freeze")) == "1",
            QStringLiteral("process %1's scope has cgroup.freeze = 1").arg(pid));
        QByteArray const label = readTabsXattr(dir);
        expect(label == "7" || label == "?", QStringLiteral("its user.ravel.tabs names the tab (got %1)").arg(QString::fromLatin1(label)));
        if (!dirs.contains(dir))
            dirs.append(dir);
    }
    expect(dirs.size() == 3, QStringLiteral("three distinct scopes"));
    expect(freezer.cgroupDirForTab(tab) == fakeScopeDir(root, freezer, mainPid) && freezer.cgroupDirsForTab(tab).size() == 3,
        QStringLiteral("the tab's scope is its main process's; it has three"));
    expect(freezer.isTabFrozen(tab) && freezer.isTabScopeFrozen(tab) && freezer.isPidFrozen(iframeA) && freezer.isPidFrozen(iframeB),
        QStringLiteral("main renderer and both iframe renderers report frozen"));

    // A new iframe process appearing while frozen gets a (frozen) scope of its own.
    pid_t const iframeC = 71004;
    freezer.setTabPids(tab, { mainPid, iframeA, iframeB, iframeC }, mainPid);
    QString const dirC = fakeScopeDir(root, freezer, iframeC);
    expect(!dirC.isEmpty() && !dirs.contains(dirC) && readProcsFile(dirC + QStringLiteral("/cgroup.procs")).contains(iframeC)
            && readFileTrimmed(dirC + QStringLiteral("/cgroup.freeze")) == "1",
        QStringLiteral("a new iframe process gets its own frozen scope"));

    // Thawing the tab writes 0 synchronously, everywhere.
    expect(freezer.thawTab(tab), QStringLiteral("thawTab succeeds"));
    bool allThawed = true;
    for (QString const& dir : freezer.cgroupDirsForTab(tab))
        allThawed = allThawed && readFileTrimmed(dir + QStringLiteral("/cgroup.freeze")) == "0";
    expect(allThawed && !freezer.isTabFrozen(tab), QStringLiteral("thawTab writes cgroup.freeze = 0 synchronously"));

    // Containment: nothing but ravel-tab-process-<shell>-<n>.scope directories was created.
    QStringList const slices = QDir(root.path() + QStringLiteral("/app.slice")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    bool onlyOurs = slices.size() == 4;
    for (QString const& name : slices) {
        pid_t shell = 0;
        int id = -1;
        onlyOurs = onlyOurs && name.startsWith(QStringLiteral("ravel-tab-process-")) && CgroupFreezer::parseScopeUnitName(name, shell, id) && shell == freezer.shellPid();
    }
    expect(onlyOurs, QStringLiteral("only the four processes' scopes exist in the fake tree (got %1)").arg(slices.join(QLatin1Char(','))));
}

void testSharedRendererNeverFrozenWhileVisible()
{
    QTemporaryDir root;
    CgroupFreezer freezer;
    freezer.setFakeCgroupRootForTesting(root.path());

    // Two tabs share one renderer (same site). Tab 21 is visible, tab 22 hidden with its own iframe.
    int const visibleTab = 21;
    int const hiddenTab = 22;
    pid_t const shared = 72001;
    pid_t const hiddenIframe = 72002;
    freezer.setVisibleTabs({ visibleTab });
    freezer.setTabPids(visibleTab, { shared }, shared);
    freezer.setTabPids(hiddenTab, { shared, hiddenIframe }, shared);
    freezer.setTabFreezeEligible(hiddenTab, true);
    // Even a stray "eligible" flag on the visible tab must not freeze it (visible guard).
    freezer.setTabFreezeEligible(visibleTab, true);

    expect(!freezer.isPidFreezeRequested(shared) && !freezer.isPidFrozen(shared),
        QStringLiteral("the shared renderer of a visible tab is never frozen"));
    expect(freezer.hostsPartOfVisibleTab(shared) && !freezer.isPidFreezable(shared),
        QStringLiteral("shared renderer is flagged as hosting part of a visible tab"));
    expect(readFileTrimmed(fakeScopeDir(root, freezer, shared) + QStringLiteral("/cgroup.freeze")) != "1",
        QStringLiteral("the shared renderer's scope stays thawed"));
    expect(freezer.isPidFreezeRequested(hiddenIframe),
        QStringLiteral("the hidden tab's own iframe renderer still freezes"));

    // Now the other way round: a hidden, frozen tab's iframe process starts hosting part of a tab
    // the user sees. Its scope thaws at once; the process stays where it is (its memory is charged
    // there), and the rest of the hidden tab stays frozen.
    int const frozenTab = 23;
    int const shownTab = 24;
    pid_t const frozenMain = 73001;
    pid_t const embed = 73002;
    freezer.setTabPids(frozenTab, { frozenMain, embed }, frozenMain);
    freezer.setTabFreezeEligible(frozenTab, true);
    QString const embedDir = fakeScopeDir(root, freezer, embed);
    QString const frozenDir = fakeScopeDir(root, freezer, frozenMain);
    expect(freezer.isPidFreezeRequested(embed) && readProcsFile(embedDir + QStringLiteral("/cgroup.procs")).contains(embed)
            && readFileTrimmed(embedDir + QStringLiteral("/cgroup.freeze")) == "1",
        QStringLiteral("embed process frozen in its scope"));

    bool sawEmbedFrozenWhileShown = false;
    QObject::connect(&freezer, &CgroupFreezer::pidFrozenChanged, &freezer, [&](qint64 pid, bool frozen) {
        if (pid == embed && frozen && freezer.isTabVisible(shownTab))
            sawEmbedFrozenWhileShown = true;
    });
    freezer.setVisibleTabs({ visibleTab, shownTab });
    freezer.setTabPids(shownTab, { 74001, embed }, 74001);
    expect(!freezer.isPidFreezeRequested(embed) && !sawEmbedFrozenWhileShown,
        QStringLiteral("embed process thawed as soon as a visible tab hosts it, and never re-frozen"));
    expect(fakeScopeDir(root, freezer, embed) == embedDir && readProcsFile(embedDir + QStringLiteral("/cgroup.procs")) == QSet<pid_t> { embed },
        QStringLiteral("embed process stays in its own scope (never moved)"));
    expect(readFileTrimmed(embedDir + QStringLiteral("/cgroup.freeze")) == "0",
        QStringLiteral("and that scope is thawed"));
    QByteArray const label = readTabsXattr(embedDir);
    expect(label == "23,24" || label == "?", QStringLiteral("its user.ravel.tabs names both tabs (got %1)").arg(QString::fromLatin1(label)));
    expect(freezer.isTabFrozen(frozenTab) && readFileTrimmed(frozenDir + QStringLiteral("/cgroup.freeze")) == "1",
        QStringLiteral("the hidden tab's own renderer stays frozen"));
}

struct LifecycleFixture {
    RavelConfig cfg { false };
    TabManager tabs;
    MediaController media;
    qint64 now { 50'000'000 };
    QSet<pid_t> frozenPids;
    QTemporaryDir fakeRoot; // only used with a fake cgroup tree
    std::mutex reclaimMutex;
    QSet<QThread*> reclaimThreads; // threads memory.reclaim was written from
    TabLifecycleManager mgr { true };

    explicit LifecycleFixture(QString const& toml, bool fakeCgroupTree = false)
    {
        cfg.loadFromTomlStrings(toml);
        tabs.setConfigForTesting(&cfg);
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabs);
        useMadeUpMemory(mgr);
        mgr.setClockForTesting([this]() { return now; });
        mgr.psiMonitor().setClockForTesting([this]() { return now; });
        if (fakeCgroupTree) {
            mgr.freezer().setFakeCgroupRootForTesting(fakeRoot.path());
            // Same file write as the real backend would do, plus which thread did it.
            mgr.freezer().setReclaimWriterForTesting([this](QString const& path, QByteArray const& payload) {
                {
                    std::lock_guard<std::mutex> lock(reclaimMutex);
                    reclaimThreads.insert(QThread::currentThread());
                }
                QFile f(path);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                    return false;
                return f.write(payload) == payload.size();
            });
            mgr.bind(&tabs, &media, &cfg);
            return;
        }
        mgr.freezer().setTestBackendHooks(CgroupFreezer::TestBackendHooks {
            .freezePid = [this](pid_t pid) {
                frozenPids.insert(pid);
                return true;
            },
            .thawPid = [this](pid_t pid) {
                frozenPids.remove(pid);
                return true;
            },
            .isPidFrozen = [this](pid_t pid) {
                return frozenPids.contains(pid);
            },
        });
        mgr.bind(&tabs, &media, &cfg);
    }

    ~LifecycleFixture()
    {
        mgr.thawAllAndShutdown();
    }

    // A sweep, then the memory.reclaim writes it started (they run on a worker thread).
    void sweep()
    {
        mgr.runLifecycleSweepNow(now);
        mgr.freezer().waitForReclaimsForTesting();
    }

    bool reclaimNeverOnThisThread()
    {
        std::lock_guard<std::mutex> lock(reclaimMutex);
        return !reclaimThreads.contains(QThread::currentThread());
    }
};

void testUpstreamBlockersKeepTabsLoaded()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"
        "psi_discard = true\n"));

    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const editing = fx.tabs.createTab(QStringLiteral("https://editor.example"), false);
    int const prompting = fx.tabs.createTab(QStringLiteral("https://prompt.example"), false);
    int const recentAudio = fx.tabs.createTab(QStringLiteral("https://music.example"), false);
    int const plain = fx.tabs.createTab(QStringLiteral("https://plain.example"), false);
    int const policyOnly = fx.tabs.createTab(QStringLiteral("https://policy.example"), false);
    fx.tabs.activateTab(active);

    QHash<int, quint32> blockers {
        { editing, DiscardBlocker::UserEdits },
        { prompting, DiscardBlocker::AwaitingPermissionPrompt },
        { recentAudio, DiscardBlocker::RecentlyPlayedAudio },
        // Ravel-policy blockers (visibility, pinning, session-history reporting) never count.
        { policyOnly, DiscardBlocker::NotRestorable | DiscardBlocker::Pinned | DiscardBlocker::CurrentTabOfWindow },
    };
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason reason) -> quint32 {
            // A user's own unload is never even asked about.
            expect(reason != DiscardReason::UserRequest, QStringLiteral("manual unload does not consult blockers"));
            return blockers.value(tabId, DiscardBlocker::None);
        },
        [](int) { return true; });

    int pid = 75001;
    for (int tid : { active, editing, prompting, recentAudio, plain, policyOnly })
        fx.mgr.freezer().associateTabWithPid(tid, pid++);

    qint64 const twoHoursAgo = fx.now - 2LL * 60LL * 60LL * 1000LL;
    for (int tid : { editing, prompting, recentAudio, plain, policyOnly })
        fx.tabs.setTabLastActivatedMsForTesting(tid, twoHoursAgo);

    fx.mgr.runLifecycleSweepNow(fx.now);
    // The sweep's first pass freezes; tabs idle past discard_after unload in the same pass.
    expect(fx.tabs.isTabUnloaded(plain), QStringLiteral("unblocked idle tab unloads"));
    expect(fx.tabs.isTabUnloaded(policyOnly), QStringLiteral("tab with only Ravel-policy blockers unloads"));
    for (int tid : { editing, prompting, recentAudio }) {
        expect(!fx.tabs.isTabUnloaded(tid),
            QStringLiteral("tab %1 with an upstream blocker is never unloaded by the sweep").arg(tid));
    }
    expect(fx.mgr.lastDiscardBlockers(editing) == DiscardBlocker::UserEdits,
        QStringLiteral("the blocker that kept the tab loaded is remembered"));

    // Blocked tabs still freeze (they just don't unload), and repeated sweeps keep them loaded.
    fx.mgr.runLifecycleSweepNow(fx.now);
    fx.now += 15'000;
    fx.mgr.runLifecycleSweepNow(fx.now);
    for (int tid : { editing, prompting, recentAudio }) {
        expect(fx.tabs.tabLifecycleState(tid) == QStringLiteral("frozen"),
            QStringLiteral("blocked tab %1 stays frozen across sweeps").arg(tid));
    }

    // Memory pressure respects the same blockers.
    expect(fx.mgr.selectPsiDiscardCandidate() < 0,
        QStringLiteral("PSI finds no candidate when every hidden tab has a blocker"));

    // A manual "Unload tab" always works.
    fx.mgr.discardTabNow(editing);
    expect(fx.tabs.isTabUnloaded(editing), QStringLiteral("manual unload of a tab with UserEdits works"));
}

void testPsiPrefersTabsWhoseDiscardEndsAProcess()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"2h\"\n"
        "psi_discard = true\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const olderShared = fx.tabs.createTab(QStringLiteral("https://shared.example/a"), false);
    int const newerOwn = fx.tabs.createTab(QStringLiteral("https://own.example"), false);
    fx.tabs.activateTab(active);
    fx.mgr.setDiscardSignalsForTesting(
        [](int, DiscardReason) -> quint32 { return DiscardBlocker::None; },
        [&](int tabId) { return tabId == newerOwn; });
    fx.mgr.freezer().associateTabWithPid(olderShared, 76001);
    fx.mgr.freezer().associateTabWithPid(newerOwn, 76002);
    fx.tabs.setTabLastActivatedMsForTesting(olderShared, fx.now - 40LL * 60LL * 1000LL);
    fx.tabs.setTabLastActivatedMsForTesting(newerOwn, fx.now - 20LL * 60LL * 1000LL);
    fx.mgr.runLifecycleSweepNow(fx.now);
    expect(fx.tabs.tabLifecycleState(olderShared) == QStringLiteral("frozen")
            && fx.tabs.tabLifecycleState(newerOwn) == QStringLiteral("frozen"),
        QStringLiteral("both hidden tabs frozen"));
    expect(fx.mgr.selectPsiDiscardCandidate() == newerOwn,
        QStringLiteral("PSI prefers the tab whose unload lets a process exit over an older shared one"));
}

// RAV-48 soak: the cloud soak's 1.9 GB Stack Overflow tab froze half-loaded and stayed frozen all
// hour: "Loading" kept it from unloading, and a frozen page can never finish loading. Loading
// alone no longer keeps a tab due to unload; and under memory pressure the biggest tab goes first.
void testStuckLoadingTabStillUnloadsAndBigTabsGoFirst()
{
    // Declared before the fixture: its hooks use them until the fixture is gone.
    QHash<int, quint32> blockers;
    int big = -1;
    int small = -1;
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"
        "psi_discard = true\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const stuck = fx.tabs.createTab(QStringLiteral("https://stuck.example"), false);
    int const editing = fx.tabs.createTab(QStringLiteral("https://editing.example"), false);
    fx.tabs.activateTab(active);
    blockers = {
        { stuck, DiscardBlocker::Loading },
        { editing, DiscardBlocker::Loading | DiscardBlocker::UserEdits },
    };
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason) -> quint32 { return blockers.value(tabId, DiscardBlocker::None); },
        [](int) { return true; });
    fx.mgr.freezer().associateTabWithPid(stuck, 77001);
    fx.mgr.freezer().associateTabWithPid(editing, 77002);
    // Hidden 10 minutes: frozen (still loading), not due to unload yet.
    fx.tabs.setTabLastActivatedMsForTesting(stuck, fx.now - 10LL * 60LL * 1000LL);
    fx.tabs.setTabLastActivatedMsForTesting(editing, fx.now - 10LL * 60LL * 1000LL);
    fx.sweep();
    expect(fx.tabs.tabLifecycleState(stuck) == QStringLiteral("frozen") && !fx.tabs.isTabUnloaded(stuck),
        QStringLiteral("a hidden tab that is still loading freezes like any other"));
    // Its Unload-after time (30 min) passes, still "loading".
    fx.now += 25LL * 60LL * 1000LL;
    fx.sweep();
    expect(fx.tabs.isTabUnloaded(stuck), QStringLiteral("a tab still loading when due to unload unloads anyway"));
    expect(!fx.tabs.isTabUnloaded(editing) && fx.mgr.lastDiscardBlockers(editing) == (DiscardBlocker::Loading | DiscardBlocker::UserEdits),
        QStringLiteral("loading plus a real blocker (typed text) still keeps a tab loaded"));
    // ... and says why, where it can be found (hover meter data, palette socket, `ravel status`).
    QVariantMap const editingInfo = fx.mgr.tabSleepInfo(editing);
    expect(fx.mgr.keptLoadedReason(editing) == QStringLiteral("unsaved text")
            && editingInfo.value(QStringLiteral("keptLoaded")).toString() == QStringLiteral("unsaved text")
            && editingInfo.value(QStringLiteral("keptLoadedBlockers")).toStringList().contains(QStringLiteral("user-edits"))
            && editingInfo.value(QStringLiteral("nextStep")).toString() == QStringLiteral("Kept loaded: unsaved text"),
        QStringLiteral("the reason a due tab stays loaded is in its sleep info (got '%1' / '%2')")
            .arg(editingInfo.value(QStringLiteral("keptLoaded")).toString(), editingInfo.value(QStringLiteral("nextStep")).toString()));
    expect(fx.mgr.keptLoadedReason(stuck).isEmpty(), QStringLiteral("an unloaded tab has no such reason"));

    // Memory pressure: of two frozen "Unload after" tabs, the biggest goes first, even if it was
    // hidden for less time.
    small = fx.tabs.createTab(QStringLiteral("https://small.example"), false);
    big = fx.tabs.createTab(QStringLiteral("https://big.example"), false);
    fx.tabs.activateTab(active);
    fx.mgr.freezer().associateTabWithPid(small, 77003);
    fx.mgr.freezer().associateTabWithPid(big, 77004);
    fx.tabs.setTabLastActivatedMsForTesting(small, fx.now - 28LL * 60LL * 1000LL);
    fx.tabs.setTabLastActivatedMsForTesting(big, fx.now - 12LL * 60LL * 1000LL);
    fx.sweep();
    expect(fx.tabs.tabLifecycleState(small) == QStringLiteral("frozen") && fx.tabs.tabLifecycleState(big) == QStringLiteral("frozen"),
        QStringLiteral("both frozen, neither due to unload yet"));
    expect(fx.mgr.selectPsiDiscardCandidate() == small, QStringLiteral("sizes unknown: the longest hidden goes first"));
    fx.mgr.setTabMemoryProviderForTesting([&](int tabId) -> quint64 {
        return tabId == big ? 1900ULL << 20 : tabId == small ? 12ULL << 20 : 0;
    });
    expect(fx.mgr.selectPsiDiscardCandidate() == big, QStringLiteral("the 1.9 GB tab goes before the 12 MB one"));
    blockers.insert(big, DiscardBlocker::Loading);
    expect(fx.mgr.selectPsiDiscardCandidate() == big, QStringLiteral("even when it is stuck loading"));
}

// Erik's form-result rule: under memory pressure, a big tab held only by "form result" unloads
// (after the ordinary tabs, biggest first) and comes back by its address; the unload-after timer
// still keeps it loaded, and a form result with typed text stays loaded as before.
void testFormResultUnloadsOnlyUnderMemoryPressure()
{
    QHash<int, quint32> blockers;
    QHash<int, quint64> sizes;
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"
        "psi_discard = true\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const plain = fx.tabs.createTab(QStringLiteral("https://plain.example"), false);
    int const formSmall = fx.tabs.createTab(QStringLiteral("https://shop.example/ordered"), false);
    int const formBig = fx.tabs.createTab(QStringLiteral("https://bank.example/paid"), false);
    int const formTyped = fx.tabs.createTab(QStringLiteral("https://forum.example/posted"), false);
    fx.tabs.activateTab(active);
    blockers = {
        { formSmall, DiscardBlocker::PostResult },
        { formBig, DiscardBlocker::PostResult },
        { formTyped, DiscardBlocker::PostResult | DiscardBlocker::UserEdits },
    };
    // Like RavelWebViewItem: the Ravel-side blockers are never reported for the user's own unload.
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason reason) -> quint32 {
            return reason == DiscardReason::UserRequest ? DiscardBlocker::None : blockers.value(tabId, DiscardBlocker::None);
        },
        [](int) { return true; });
    sizes = { { plain, 10ULL << 20 }, { formSmall, 100ULL << 20 }, { formBig, 2000ULL << 20 }, { formTyped, 3000ULL << 20 } };
    fx.mgr.setTabMemoryProviderForTesting([&](int tabId) -> quint64 { return sizes.value(tabId, 0); });
    pid_t pid = 77101;
    for (int t : { plain, formSmall, formBig, formTyped }) {
        fx.mgr.freezer().associateTabWithPid(t, pid++);
        fx.tabs.setTabLastActivatedMsForTesting(t, fx.now - 15LL * 60LL * 1000LL);
    }
    fx.sweep();
    expect(fx.tabs.tabLifecycleState(formBig) == QStringLiteral("frozen") && fx.tabs.tabLifecycleState(plain) == QStringLiteral("frozen"),
        QStringLiteral("form results freeze like any hidden tab"));

    fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
        return Ravel::PressureSample { .someAvg10 = 30.0, .fullAvg10 = 1.0, .memAvailableBytes = 6, .memTotalBytes = 100 };
    });
    expect(fx.mgr.selectPsiDiscardCandidate() == plain,
        QStringLiteral("under memory pressure the ordinary tab goes before the bigger form results"));
    expect(fx.mgr.psiMonitor().simulateMemoryPressureForTesting(30.0, /*bypassCooldown=*/true) && fx.tabs.isTabUnloaded(plain),
        QStringLiteral("the ordinary tab unloads first"));
    expect(fx.mgr.unloadedReason(plain).isEmpty(), QStringLiteral("an ordinary unload needs no explaining"));

    expect(fx.mgr.selectPsiDiscardCandidate() == formBig,
        QStringLiteral("then the biggest form result (the bigger one with typed text is never picked)"));
    fx.now += TabLifecycleManager::kPsiDiscardCooldownMs + 1000;
    expect(fx.mgr.psiMonitor().simulateMemoryPressureForTesting(30.0, /*bypassCooldown=*/true) && fx.tabs.isTabUnloaded(formBig),
        QStringLiteral("memory pressure unloads the big form result"));
    QString const why = fx.mgr.unloadedReason(formBig);
    expect(why == QString::fromLatin1(TabLifecycleManager::kFormResultUnloadedReason)
            && fx.mgr.tabSleepInfo(formBig).value(QStringLiteral("unloadedReason")).toString() == why,
        QStringLiteral("its unload says why, for the meter and `ravel status --verbose` (got '%1')").arg(why));
    expect(!fx.tabs.isTabUnloaded(formSmall) && !fx.tabs.isTabUnloaded(formTyped), QStringLiteral("one tab per pressure pulse"));

    // The unload-after timer (30 min) passes: Erik's Dec 16 rule (RAV-70) lets stale form results
    // unload for inactivity too (reopening by plain GET); typed-but-unsent form text stays protected.
    fx.now += 20LL * 60LL * 1000LL;
    fx.sweep();
    expect(fx.tabs.isTabUnloaded(formSmall)
            && fx.mgr.unloadedReason(formSmall) == QString::fromLatin1(TabLifecycleManager::kFormResultInactivityUnloadedReason),
        QStringLiteral("stale form result unloads after inactivity with plain-GET reason (got unloaded=%1 reason='%2')")
            .arg(fx.tabs.isTabUnloaded(formSmall))
            .arg(fx.mgr.unloadedReason(formSmall)));
    expect(!fx.tabs.isTabUnloaded(formTyped) && fx.mgr.keptLoadedReason(formTyped) == QStringLiteral("unsaved text"),
        QStringLiteral("a form result with typed text stays loaded and says so"));

    fx.now += TabLifecycleManager::kPsiDiscardCooldownMs + 1000;
    expect(fx.mgr.selectPsiDiscardCandidate() < 0, QStringLiteral("typed text keeps the last form result loaded even under pressure"));

    // Back again: loaded, so the reason is gone.
    fx.tabs.activateTab(formBig);
    expect(!fx.tabs.isTabUnloaded(formBig) && fx.mgr.unloadedReason(formBig).isEmpty(),
        QStringLiteral("a form result brought back no longer carries the unload reason"));
}

// Review must-fix 2: a tab that still says "loading" after its load was stopped is frozen again, waits
// out a back-off without being thawed, and then unloads.
void testStoppedButStillLoadingTabRefreezesBacksOffAndUnloads()
{
    QHash<int, quint32> blockers;
    int stops = 0;
    bool stopClearsLoading = false;
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const stuck = fx.tabs.createTab(QStringLiteral("https://long-poll.example"), false);
    int const slow = fx.tabs.createTab(QStringLiteral("https://slow.example"), false);
    fx.tabs.activateTab(active);
    blockers = { { stuck, DiscardBlocker::Loading }, { slow, DiscardBlocker::Loading } };
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason) -> quint32 { return blockers.value(tabId, DiscardBlocker::None); },
        [](int) { return true; });
    fx.mgr.setStopLoadingForTesting([&](int tabId) {
        ++stops;
        if (tabId == slow && stopClearsLoading)
            blockers.remove(slow);
    });
    fx.mgr.freezer().associateTabWithPid(stuck, 78001);
    fx.mgr.freezer().associateTabWithPid(slow, 78002);
    fx.tabs.setTabLastActivatedMsForTesting(stuck, fx.now - 10LL * 60LL * 1000LL);
    fx.tabs.setTabLastActivatedMsForTesting(slow, fx.now - 10LL * 60LL * 1000LL);
    fx.sweep();
    expect(fx.tabs.tabLifecycleState(stuck) == QStringLiteral("frozen"), QStringLiteral("hidden and loading: frozen"));

    // Due to unload; "stop" doesn't take at once for either.
    fx.now += 25LL * 60LL * 1000LL;
    fx.sweep();
    expect(stops == 2, QStringLiteral("both loads were stopped (%1)").arg(stops));
    expect(!fx.tabs.isTabUnloaded(stuck) && fx.tabs.tabLifecycleState(stuck) == QStringLiteral("frozen"),
        QStringLiteral("still loading after the stop: frozen again, not left awake (state %1)").arg(fx.tabs.tabLifecycleState(stuck)));
    expect(fx.mgr.discardRetryAfterMs(stuck) == fx.now + TabLifecycleManager::kStuckLoadingRetryMs,
        QStringLiteral("and backs off for %1 ms").arg(TabLifecycleManager::kStuckLoadingRetryMs));
    expect(fx.mgr.lastDiscardBlockers(stuck) == DiscardBlocker::Loading, QStringLiteral("the reason says loading"));

    // The next sweeps during the back-off neither thaw it nor stop it again.
    fx.now += 15LL * 1000LL;
    fx.sweep();
    expect(stops == 2 && fx.tabs.tabLifecycleState(stuck) == QStringLiteral("frozen") && !fx.tabs.isTabUnloaded(stuck),
        QStringLiteral("during the back-off it stays frozen (stops %1)").arg(stops));

    // The slow one's stop has taken effect by now; the stuck one still says "loading". Both unload.
    stopClearsLoading = true;
    blockers.remove(slow);
    fx.now += TabLifecycleManager::kStuckLoadingRetryMs;
    fx.sweep();
    expect(fx.tabs.isTabUnloaded(slow), QStringLiteral("a tab whose stop took effect unloads on the retry"));
    expect(fx.tabs.isTabUnloaded(stuck) && stops == 2,
        QStringLiteral("a tab still loading after its stop unloads on the retry, without another stop (stops %1)").arg(stops));
}

void testDeclinedCanStopLoadingRefreezesAndBacksOff()
{
    QHash<int, quint32> blockers;
    int stopCalls = 0;
    int canStopCalls = 0;
    bool allowStop = false;
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const loading = fx.tabs.createTab(QStringLiteral("https://blocked-loading.example"), false);
    fx.tabs.activateTab(active);
    blockers = { { loading, DiscardBlocker::Loading } };
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason) -> quint32 { return blockers.value(tabId, DiscardBlocker::None); },
        [](int) { return true; });
    fx.mgr.setStopLoadingForTesting([&](int tabId) {
        ++stopCalls;
        blockers.remove(tabId);
    });
    fx.mgr.setCanStopLoadingForTesting([&](int, DiscardReason) {
        ++canStopCalls;
        return allowStop;
    });
    fx.mgr.freezer().associateTabWithPid(loading, 78011);
    fx.tabs.setTabLastActivatedMsForTesting(loading, fx.now - 10LL * 60LL * 1000LL);
    fx.sweep();
    expect(fx.tabs.tabLifecycleState(loading) == QStringLiteral("frozen"),
        QStringLiteral("RAV-464: hidden loading tab starts frozen before unload attempt"));

    // Due to unload, but upstream refuses canStopLoading(): must decline through the full path
    // (no stopLoading call, tab refreezes, retry back-off set, StateNotKept recorded).
    fx.now += 25LL * 60LL * 1000LL;
    fx.sweep();
    expect(canStopCalls == 1 && stopCalls == 0,
        QStringLiteral("RAV-464: refused canStopLoading does not invoke stopLoading (canStop=%1 stop=%2)").arg(canStopCalls).arg(stopCalls));
    expect(!fx.tabs.isTabUnloaded(loading) && fx.tabs.tabLifecycleState(loading) == QStringLiteral("frozen"),
        QStringLiteral("RAV-464: refused canStopLoading refreezes the thawed tab (state %1)").arg(fx.tabs.tabLifecycleState(loading)));
    expect(fx.mgr.discardRetryAfterMs(loading) == fx.now + TabLifecycleManager::kDiscardDeclinedRetryMs,
        QStringLiteral("RAV-464: refused canStopLoading sets declined retry back-off (%1)").arg(fx.mgr.discardRetryAfterMs(loading)));
    expect((fx.mgr.lastDiscardBlockers(loading) & DiscardBlocker::StateNotKept) != 0,
        QStringLiteral("RAV-464: refused canStopLoading records StateNotKept blocker"));

    // Next sweep inside back-off must not thaw or re-enter the retry loop.
    fx.now += 15LL * 1000LL;
    fx.sweep();
    expect(canStopCalls == 1 && stopCalls == 0 && fx.tabs.tabLifecycleState(loading) == QStringLiteral("frozen")
            && !fx.tabs.isTabUnloaded(loading),
        QStringLiteral("RAV-464: tab stays frozen and does not retry during back-off (canStop=%1)").arg(canStopCalls));

    // Once back-off expires and upstream permits stopping the load, the tab unloads cleanly.
    allowStop = true;
    fx.now += TabLifecycleManager::kDiscardDeclinedRetryMs;
    fx.sweep();
    expect(canStopCalls == 2 && stopCalls == 1 && fx.tabs.isTabUnloaded(loading),
        QStringLiteral("RAV-464: tab retries and unloads once back-off expires and canStopLoading succeeds"));
}

void testActivationThawsEveryProcessBeforeShowing()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"2h\"\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const hidden = fx.tabs.createTab(QStringLiteral("https://iframes.example"), false);
    fx.tabs.activateTab(active);
    QSet<pid_t> const procs { 77001, 77002, 77003 };
    fx.mgr.freezer().setTabPids(hidden, procs, 77001);
    expect(fx.mgr.freezeTabNow(hidden), QStringLiteral("freezeTabNow freezes the whole tab"));
    expect(fx.frozenPids.contains(procs), QStringLiteral("main + both iframe processes frozen"));

    bool anyFrozenWhenShown = true;
    QMetaObject::Connection conn = QObject::connect(&fx.tabs, &TabManager::activeTabChanged, &fx.tabs, [&]() {
        if (fx.tabs.activeTabId() == hidden)
            anyFrozenWhenShown = fx.frozenPids.intersects(procs);
    });
    fx.tabs.activateTab(hidden);
    QObject::disconnect(conn);
    expect(!anyFrozenWhenShown, QStringLiteral("every process of the tab is thawed before it becomes the active tab"));
    expect(!fx.frozenPids.intersects(procs) && fx.tabs.tabLifecycleState(hidden) == QStringLiteral("active"),
        QStringLiteral("activated tab is fully thawed and active"));
}


// RAV-48 review #1: upstream says nothing when a visible page gains a frame after it loaded. The
// guard must not rely on the cached process sets.
void testVisibleGuardUsesFreshProcessSets()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"));
    auto& tabs = fx.tabs;
    int const shown = tabs.createTab(QStringLiteral("https://news.example"), true);
    int const video = tabs.createTab(QStringLiteral("https://video.example"), false);
    int const other = tabs.createTab(QStringLiteral("https://other.example"), false);
    tabs.activateTab(shown);
    tabs.setTabSleepLevel(video, QStringLiteral("freeze"));
    tabs.setTabSleepLevel(other, QStringLiteral("freeze"));

    // "What upstream reports right now", changed below without any signal.
    QHash<int, QSet<pid_t>> live {
        { shown, { 91000 } },
        { video, { 91001, 91002 } },
        { other, { 91003 } },
    };
    QHash<int, pid_t> mainOf { { shown, 91000 }, { video, 91001 }, { other, 91003 } };
    fx.mgr.setProcessSetProviderForTesting([&](int id, QSet<pid_t>& pids, pid_t& mainPid) {
        if (!live.contains(id))
            return false;
        pids = live.value(id);
        mainPid = mainOf.value(id, 0);
        return true;
    });
    bool frozenWhileShown = false;
    QObject::connect(&fx.mgr.freezer(), &CgroupFreezer::pidFrozenChanged, &fx.mgr, [&](qint64 pid, bool frozen) {
        if (frozen && live.value(tabs.activeTabId()).contains(static_cast<pid_t>(pid)))
            frozenWhileShown = true;
    });

    fx.mgr.runVisibleGuardPollNow();
    expect(fx.mgr.freezeTabNow(video), QStringLiteral("the hidden video tab freezes"));
    expect(fx.frozenPids.contains(QSet<pid_t> { 91001, 91002 }), QStringLiteral("its main and embed processes are frozen"));
    expect(fx.mgr.visibleGuardPollActive(), QStringLiteral("the visible-guard poll runs while anything is frozen"));

    // A lazy YouTube-style embed on the visible page lands in the frozen tab's process 91002. No
    // loading-state change, no signal: one poll later it must be awake again.
    live[shown] = { 91000, 91002 };
    fx.mgr.runVisibleGuardPollNow();
    expect(!fx.frozenPids.contains(91002) && !fx.mgr.freezer().isPidFreezeRequested(91002),
        QStringLiteral("the visible page's new embed process is thawed within one poll"));
    expect(fx.frozenPids.contains(91001), QStringLiteral("the rest of the hidden tab stays frozen"));

    // Before any freeze the guard re-collects: the visible page started using 91003 (no signal);
    // freezing the other tab must leave 91003 running.
    live[shown] = { 91000, 91002, 91003 };
    fx.mgr.freezeTabNow(other);
    expect(!fx.frozenPids.contains(91003) && !fx.mgr.freezer().isPidFreezeRequested(91003),
        QStringLiteral("a process the visible page uses is never frozen, even before any poll"));
    expect(!frozenWhileShown, QStringLiteral("no process of the visible page was frozen at any point"));

    // Waking a tab re-collects fresh too: video gained an iframe process (91005) that sits in a
    // frozen tab's scope. Activation must thaw it before the tab shows.
    int const third = tabs.createTab(QStringLiteral("https://third.example"), false);
    tabs.activateTab(shown);
    tabs.setTabSleepLevel(third, QStringLiteral("freeze"));
    live[third] = { 91005 };
    mainOf[third] = 91005;
    expect(fx.mgr.freezeTabNow(third) && fx.frozenPids.contains(91005), QStringLiteral("third tab frozen"));
    live[video] = { 91001, 91002, 91005 };
    bool staleWhenShown = true;
    QMetaObject::Connection conn = QObject::connect(&tabs, &TabManager::activeTabChanged, &tabs, [&]() {
        if (tabs.activeTabId() == video)
            staleWhenShown = fx.frozenPids.intersects(live.value(video));
    });
    tabs.activateTab(video);
    QObject::disconnect(conn);
    expect(!staleWhenShown, QStringLiteral("activation thaws processes the tab gained while frozen (never from the cache)"));
}

// RAV-48 review #2: a web view that isn't a tab (Peek) may be put in a hidden tab's renderer.
void testNonTabViewsKeepTheirProcessesAwake()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"));
    auto& tabs = fx.tabs;
    int const shown = tabs.createTab(QStringLiteral("https://shown.example"), true);
    int const hidden = tabs.createTab(QStringLiteral("https://site.example/a"), false);
    tabs.activateTab(shown);
    tabs.setTabSleepLevel(hidden, QStringLiteral("freeze"));
    fx.mgr.freezer().associateTabWithPid(shown, 92000);
    fx.mgr.freezer().associateTabWithPid(hidden, 92001);
    expect(fx.mgr.freezeTabNow(hidden) && fx.frozenPids.contains(92001), QStringLiteral("hidden same-site tab frozen"));

    // Peek opens a link on the same site; upstream puts it in the frozen renderer 92001.
    int const peek = CgroupFreezer::kFirstNonTabViewId + 7;
    QHash<int, QSet<pid_t>> views { { peek, { 92001 } } };
    fx.mgr.setNonTabViewsForTesting([&]() { return views; });
    expect(fx.mgr.nonTabViewIds().contains(peek) && fx.mgr.visibleTabIds().contains(peek),
        QStringLiteral("the Peek view counts as visible"));
    expect(!fx.frozenPids.contains(92001) && !fx.mgr.freezer().isPidFreezeRequested(92001),
        QStringLiteral("the renderer the Peek view uses is thawed at once"));
    fx.mgr.freezeTabNow(hidden);
    fx.mgr.runLifecycleSweepNow(fx.now + 10 * kMin);
    expect(!fx.frozenPids.contains(92001), QStringLiteral("and stays awake while Peek shows it"));

    // Peek closes: the hidden tab may sleep again.
    views.clear();
    fx.mgr.runVisibleGuardPollNow();
    expect(fx.mgr.nonTabViewIds().isEmpty(), QStringLiteral("a closed Peek view is forgotten"));
    fx.mgr.freezeTabNow(hidden);
    expect(fx.frozenPids.contains(92001), QStringLiteral("the hidden tab freezes again once Peek is gone"));
}

// RAV-48 review #3: Ravel-side reasons an automatic unload would lose something.
void testRavelSideBlockersKeepTabsLoaded()
{
    expect(DiscardBlocker::ravelSide(true, false, DiscardReason::Inactivity) == DiscardBlocker::FileSelected
            && DiscardBlocker::ravelSide(false, true, DiscardReason::MemoryPressure) == DiscardBlocker::PostResult
            && DiscardBlocker::ravelSide(true, true, DiscardReason::UserRequest) == DiscardBlocker::None,
        QStringLiteral("file and POST blockers apply to automatic unloads only"));
    expect(DiscardBlocker::relevant(DiscardBlocker::FileSelected | DiscardBlocker::PostResult)
            == (DiscardBlocker::FileSelected | DiscardBlocker::PostResult),
        QStringLiteral("both are real reasons, not Ravel policy"));
    expect(DiscardBlocker::names(DiscardBlocker::FileSelected | DiscardBlocker::PostResult)
            == QStringList({ QStringLiteral("file-selected"), QStringLiteral("post-result") }),
        QStringLiteral("both have names for the step-4 meter"));

    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "discard_after = \"30m\"\n"
        "psi_discard = true\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const upload = fx.tabs.createTab(QStringLiteral("https://upload.example"), false);
    int const receipt = fx.tabs.createTab(QStringLiteral("https://shop.example/checkout"), false);
    int const plain = fx.tabs.createTab(QStringLiteral("https://plain.example"), false);
    fx.tabs.activateTab(active);
    // What RavelWebViewItem::discardBlockers reports for such pages.
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason reason) -> quint32 {
            return DiscardBlocker::ravelSide(tabId == upload, tabId == receipt, reason);
        },
        [](int) { return true; });
    int pid = 93001;
    for (int tid : { active, upload, receipt, plain })
        fx.mgr.freezer().associateTabWithPid(tid, pid++);
    for (int tid : { upload, receipt, plain })
        fx.tabs.setTabLastActivatedMsForTesting(tid, fx.now - 2 * kHour);

    fx.mgr.runLifecycleSweepNow(fx.now);
    expect(fx.tabs.isTabUnloaded(plain), QStringLiteral("a plain idle tab unloads"));
    expect(!fx.tabs.isTabUnloaded(upload) && fx.mgr.lastDiscardBlockers(upload) == DiscardBlocker::FileSelected,
        QStringLiteral("a tab with chosen files is not unloaded automatically"));
    expect(fx.tabs.isTabUnloaded(receipt)
            && fx.mgr.unloadedReason(receipt) == QString::fromLatin1(TabLifecycleManager::kFormResultInactivityUnloadedReason),
        QStringLiteral("a stale POST result page unloads after inactivity (reopens by plain GET)"));
    expect(fx.tabs.tabLifecycleState(upload) == QStringLiteral("frozen"),
        QStringLiteral("the upload tab still freezes"));
    // Files to upload keep a tab loaded under memory pressure too.
    expect(fx.mgr.selectPsiDiscardCandidate(/*allowFreezeLastResort=*/true) < 0,
        QStringLiteral("memory pressure skips the tab with files to upload"));
    fx.mgr.discardTabNow(upload);
    expect(fx.tabs.isTabUnloaded(upload), QStringLiteral("the user's own unload still works"));
}

// RAV-48 review #4a, soak fix: a process gets a scope of its own as soon as it is known (cgroup v2
// charges memory where it was allocated), and is never moved again, whatever its tabs do.
void testEarlyPlacementAndNoMoves()
{
    QTemporaryDir root;
    QSet<pid_t> dead; // before the freezer: its hook uses it until the freezer is gone
    CgroupFreezer freezer;
    freezer.setFakeCgroupRootForTesting(root.path());
    freezer.setPidAliveForTesting([&](pid_t pid) { return !dead.contains(pid); });
    auto dirOf = [&](pid_t pid) { return fakeScopeDir(root, freezer, pid); };
    auto procsIn = [&](pid_t pid) { return readProcsFile(dirOf(pid) + QStringLiteral("/cgroup.procs")); };

    // An awake tab's renderer goes into its scope as soon as it is known.
    freezer.setTabPids(1, { 94001 }, 94001);
    expect(freezer.tabScopeMode(1) == CgroupFreezer::ScopeMode::None && procsIn(94001) == QSet<pid_t> { 94001 },
        QStringLiteral("an awake tab's process is placed at once"));
    expect(readFileTrimmed(dirOf(94001) + QStringLiteral("/cgroup.freeze")) != "1", QStringLiteral("and runs there"));

    // Visible tabs too: they are the hidden tabs of later.
    freezer.setVisibleTabs({ 2 });
    freezer.setTabPids(2, { 94002 }, 94002);
    expect(procsIn(94002).contains(94002), QStringLiteral("a visible tab's process is placed"));

    // A renderer the shell just started gets its scope before it hosts anything; the tab that
    // later uses it finds it there.
    freezer.adoptProcess(94020);
    QString const spareDir = dirOf(94020);
    expect(!spareDir.isEmpty() && procsIn(94020) == QSet<pid_t> { 94020 }, QStringLiteral("a new renderer is placed at spawn"));
    freezer.setTabPids(12, { 94020 }, 94020);
    expect(dirOf(94020) == spareDir, QStringLiteral("the tab that uses it later leaves it where it is"));

    // The old behaviour, for comparison: placement only when the tab sleeps.
    freezer.setEarlyPlacementEnabled(false);
    freezer.setTabPids(3, { 94003 }, 94003);
    freezer.adoptProcess(94004);
    expect(!freezer.isPidPlaced(94003) && !freezer.isPidPlaced(94004),
        QStringLiteral("without early placement an awake tab's process (or a new renderer) stays put"));
    freezer.setEarlyPlacementEnabled(true);
    expect(procsIn(94003).contains(94003) && procsIn(94004).contains(94004), QStringLiteral("turning early placement on places them"));

    // The cloud soak's Wikipedia tabs: one renderer serves two same-site tabs that sleep and wake
    // in turn. It used to move to whichever tab was awake, leaving its memory charged behind.
    freezer.setTabPids(10, { 94010 }, 94010);
    freezer.setTabPids(11, { 94011, 94010 }, 94011);
    QString const sharedDir = dirOf(94010);
    freezer.setTabScopeMode(10, CgroupFreezer::ScopeMode::Scoped);
    expect(dirOf(94010) == sharedDir && freezer.appliedCpuWeight(10) == CgroupFreezer::kDefaultCpuWeight,
        QStringLiteral("tab 10 dozes while tab 11 is awake: the shared renderer stays put, at full CPU weight"));
    freezer.setTabScopeMode(11, CgroupFreezer::ScopeMode::Scoped);
    expect(dirOf(94010) == sharedDir && readFileTrimmed(sharedDir + QStringLiteral("/cpu.weight")) == "25",
        QStringLiteral("both doze: it gets the low CPU weight, still where it was"));
    freezer.setTabScopeMode(10, CgroupFreezer::ScopeMode::None);
    freezer.dissociateTab(10);
    expect(dirOf(94010) == sharedDir && procsIn(94010) == QSet<pid_t> { 94010 },
        QStringLiteral("tab 10 wakes, then closes: still where it was"));
    freezer.setTabFreezeEligible(11, true);
    expect(freezer.isPidFreezeRequested(94010) && freezer.isPidFreezeRequested(94011)
            && readFileTrimmed(sharedDir + QStringLiteral("/cgroup.freeze")) == "1",
        QStringLiteral("tab 11's freeze covers it"));
    expect(freezer.sleepingScopeIdsForTab(11).size() == 2, QStringLiteral("tab 11 has two sleeping scopes to reclaim from"));

    // Reclaim never runs on the caller's thread, and covers each sleeping scope of the tab.
    QThread* writerThread = nullptr;
    QStringList paths;
    freezer.setReclaimWriterForTesting([&](QString const& path, QByteArray const&) {
        writerThread = QThread::currentThread();
        paths.append(path);
        return true;
    });
    QThread* const callerThread = QThread::currentThread();
    bool doneOnCaller = false;
    int doneCalls = 0;
    bool reported = false;
    expect(freezer.startReclaim(11, 1 << 20, [&](bool ok) {
        reported = ok;
        ++doneCalls;
        doneOnCaller = QThread::currentThread() == callerThread;
    }),
        QStringLiteral("a reclaim starts for a sleeping tab"));
    expect(!freezer.startReclaim(999, 4096), QStringLiteral("no reclaim without a scope"));
    expect(!freezer.startReclaim(1, 4096), QStringLiteral("no reclaim from an awake tab's scope"));
    expect(freezer.waitForReclaimsForTesting() && reported && doneCalls == 1, QStringLiteral("the reclaim reports back, once"));
    paths.sort();
    expect(paths.size() == 2 && paths.first().endsWith(QStringLiteral("/memory.reclaim")),
        QStringLiteral("memory.reclaim is written in both of the tab's scopes (got %1)").arg(paths.join(QLatin1Char(','))));
    expect(writerThread && writerThread != callerThread && doneOnCaller,
        QStringLiteral("memory.reclaim is written on a worker thread and reported on the caller's"));

    // A process that exits: its scope is handed back.
    dead.insert(94001);
    freezer.setTabPids(1, {}, 0);
    expect(!freezer.isPidPlaced(94001) && QDir(root.path() + QStringLiteral("/app.slice")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size() == 7,
        QStringLiteral("an exited process's emptied scope is forgotten, not left behind"));
}

// RAV-48 soak bug 3: a renderer's media decoding process (80-100 MB) stayed in the shell's cgroup,
// never frozen or compressed with its tab. It now shares its renderer's scope from its start.
void testMediaHelperSharesItsRenderersScope()
{
    QTemporaryDir root;
    QSet<pid_t> dead; // before the freezer: its hook uses it until the freezer is gone
    CgroupFreezer freezer;
    freezer.setFakeCgroupRootForTesting(root.path());
    freezer.setPidAliveForTesting([&](pid_t pid) { return !dead.contains(pid); });
    auto dirOf = [&](pid_t pid) { return fakeScopeDir(root, freezer, pid); };
    auto procsIn = [&](pid_t pid) { return readProcsFile(dirOf(pid) + QStringLiteral("/cgroup.procs")); };

    freezer.adoptProcess(95001);
    freezer.adoptHelperProcess(95002, 95001);
    QString const dir = dirOf(95001);
    expect(!dir.isEmpty() && dirOf(95002) == dir && procsIn(95001) == QSet<pid_t>({ 95001, 95002 }),
        QStringLiteral("the media helper joins its renderer's scope at its start"));
    expect(freezer.helperOwner(95002) == 95001, QStringLiteral("and is known as that renderer's helper"));

    freezer.adoptHelperProcess(95003, 95999);
    expect(!freezer.isPidPlaced(95003), QStringLiteral("a helper whose renderer has no scope waits, without a scope of its own"));

    // The tab's process set (RavelWebViewItem::collectHostingPids) has both.
    freezer.setTabPids(5, { 95001, 95002 }, 95001);
    expect(readTabsXattr(dir) == "5" || readTabsXattr(dir) == "?", QStringLiteral("the scope serves tab 5"));
    freezer.setTabFreezeEligible(5, true);
    expect(readFileTrimmed(dir + QStringLiteral("/cgroup.freeze")) == "1" && freezer.isPidFreezeRequested(95002),
        QStringLiteral("the tab's freeze freezes the renderer and its helper together"));
    expect(freezer.sleepingScopeIdsForTab(5).size() == 1, QStringLiteral("one scope to compress, holding both"));

    // A process set that lags behind (helper missing for a moment) changes nothing.
    freezer.setTabPids(5, { 95001 }, 95001);
    expect(freezer.isPidPlaced(95002) && dirOf(95002) == dir && freezer.isPidFreezeRequested(95002),
        QStringLiteral("the helper stays with its renderer, frozen with it, while the tab's set catches up"));

    freezer.setVisibleTabs({ 5 });
    expect(readFileTrimmed(dir + QStringLiteral("/cgroup.freeze")) != "1" && !freezer.isPidFreezeRequested(95002),
        QStringLiteral("shown again: both thaw (the helper is never frozen while its renderer runs)"));

    // The renderer exits first: the scope stays for the helper; then the helper exits too.
    dead.insert(95001);
    freezer.setTabPids(5, { 95002 }, 95002);
    expect(freezer.isPidPlaced(95002) && dirOf(95002) == dir, QStringLiteral("the helper keeps the scope after its renderer exits"));
    dead.insert(95002);
    freezer.setTabPids(5, {}, 0);
    expect(!freezer.isPidPlaced(95002) && freezer.helperOwner(95002) == 0, QStringLiteral("and the scope is forgotten once it exits"));
}

// ---------------------------------------------------------------------------------------------
// RAV-48 step 2: sleep levels, Doze, compression and calmer memory pressure
// ---------------------------------------------------------------------------------------------


void writeFileBytes(QString const& path, QByteArray const& bytes)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(bytes);
}

void testSleepPolicyResolverTable()
{
    using Ravel::ResolvedSleep;
    using Ravel::SleepDefaults;
    using Ravel::SleepFacts;
    using Ravel::SleepLevel;
    using Ravel::SleepPolicy;
    using Ravel::SleepSetting;
    using Ravel::SleepSource;
    using Ravel::TabKind;

    SleepDefaults const d;
    auto facts = [](TabKind kind) {
        SleepFacts f;
        f.kind = kind;
        return f;
    };

    SleepFacts notifToday = facts(TabKind::Today);
    notifToday.mayShowNotifications = true;
    SleepFacts notifEssential = facts(TabKind::Essential);
    notifEssential.mayShowNotifications = true;
    SleepFacts outerFolder = facts(TabKind::Pinned);
    outerFolder.folderChain = { SleepSetting {}, SleepSetting::of(SleepLevel::Freeze) };
    outerFolder.folderNames = { QStringLiteral("Inner"), QStringLiteral("Outer") };
    SleepFacts nearestFolder = outerFolder;
    nearestFolder.folderChain[0] = SleepSetting::of(SleepLevel::AlwaysAwake);
    SleepFacts folderBeatsNotif = outerFolder;
    folderBeatsNotif.mayShowNotifications = true;
    SleepFacts folderUnloadTime = facts(TabKind::Pinned);
    folderUnloadTime.folderChain = { SleepSetting::of(SleepLevel::Unload, 4 * kHour) };
    folderUnloadTime.folderNames = { QStringLiteral("Work") };
    SleepFacts ruleBeatsFolder = outerFolder;
    ruleBeatsFolder.rule = SleepSetting::of(SleepLevel::Doze);
    SleepFacts tabBeatsAll = ruleBeatsFolder;
    tabBeatsAll.mayShowNotifications = true;
    tabBeatsAll.tab = SleepSetting::of(SleepLevel::Unload, 45 * kMin);
    SleepFacts tabUnloadKindTime = facts(TabKind::Pinned);
    tabUnloadKindTime.tab = SleepSetting::of(SleepLevel::Unload);
    SleepFacts essentialUnload = facts(TabKind::Essential);
    essentialUnload.tab = SleepSetting::of(SleepLevel::Unload);
    SleepFacts clampLow = facts(TabKind::Today);
    clampLow.tab = SleepSetting::of(SleepLevel::Unload, 10'000);
    SleepFacts clampHigh = facts(TabKind::Today);
    clampHigh.tab = SleepSetting::of(SleepLevel::Unload, 30LL * 24LL * kHour);

    SleepDefaults noNotif;
    noNotif.notificationsDoze = false;
    SleepDefaults noKinds;
    noKinds.today = SleepSetting {};
    SleepDefaults frozenGlobal = noKinds;
    frozenGlobal.global = SleepSetting::of(SleepLevel::Freeze);
    SleepDefaults custom;
    custom.pinned = SleepSetting::of(SleepLevel::Freeze);
    custom.today = SleepSetting::of(SleepLevel::Unload, kHour);

    struct Row {
        char const* name;
        SleepFacts facts;
        SleepDefaults defaults;
        ResolvedSleep want;
    };
    Row const rows[] = {
        // Erik's defaults, one per tab kind.
        { "Essential default: freeze", facts(TabKind::Essential), d, { SleepLevel::Freeze, 0, SleepSource::Essentials, {} } },
        { "pinned/folder default: unload after 2h", facts(TabKind::Pinned), d, { SleepLevel::Unload, 2 * kHour, SleepSource::Pinned, {} } },
        { "Today default: unload after 15m", facts(TabKind::Today), d, { SleepLevel::Unload, 15 * kMin, SleepSource::Today, {} } },
        // Notifications rank above the tab-kind defaults (Q2).
        { "notifications: Today tab dozes", notifToday, d, { SleepLevel::Doze, 0, SleepSource::Notifications, {} } },
        { "notifications: Essential dozes", notifEssential, d, { SleepLevel::Doze, 0, SleepSource::Notifications, {} } },
        { "notifications_doze off", notifToday, noNotif, { SleepLevel::Unload, 15 * kMin, SleepSource::Today, {} } },
        // Folders: nearest set folder wins and outranks notifications.
        { "outer folder level", outerFolder, d, { SleepLevel::Freeze, 0, SleepSource::Folder, QStringLiteral("Outer") } },
        { "nearest folder wins", nearestFolder, d, { SleepLevel::AlwaysAwake, 0, SleepSource::Folder, QStringLiteral("Inner") } },
        { "folder beats notifications", folderBeatsNotif, d, { SleepLevel::Freeze, 0, SleepSource::Folder, QStringLiteral("Outer") } },
        { "folder unload time", folderUnloadTime, d, { SleepLevel::Unload, 4 * kHour, SleepSource::Folder, QStringLiteral("Work") } },
        // Rules beat folders; the tab beats everything.
        { "rule beats folder", ruleBeatsFolder, d, { SleepLevel::Doze, 0, SleepSource::Rule, {} } },
        { "tab beats rule, folder, notifications", tabBeatsAll, d, { SleepLevel::Unload, 45 * kMin, SleepSource::Tab, {} } },
        { "tab unload without time uses kind time", tabUnloadKindTime, d, { SleepLevel::Unload, 2 * kHour, SleepSource::Tab, {} } },
        { "Essential set to unload uses 2h", essentialUnload, d, { SleepLevel::Unload, 2 * kHour, SleepSource::Tab, {} } },
        { "unload time clamps to 1m", clampLow, d, { SleepLevel::Unload, kMin, SleepSource::Tab, {} } },
        { "unload time clamps to 7d", clampHigh, d, { SleepLevel::Unload, 7LL * 24LL * kHour, SleepSource::Tab, {} } },
        // Global fallback and custom kind defaults.
        { "global fallback", facts(TabKind::Today), noKinds, { SleepLevel::Unload, 15 * kMin, SleepSource::Global, {} } },
        { "global set to freeze", facts(TabKind::Today), frozenGlobal, { SleepLevel::Freeze, 0, SleepSource::Global, {} } },
        { "custom pinned default", facts(TabKind::Pinned), custom, { SleepLevel::Freeze, 0, SleepSource::Pinned, {} } },
        { "custom Today unload time", facts(TabKind::Today), custom, { SleepLevel::Unload, kHour, SleepSource::Today, {} } },
    };
    for (Row const& row : rows) {
        ResolvedSleep const got = SleepPolicy::resolve(row.facts, row.defaults);
        expect(got == row.want,
            QStringLiteral("resolver: %1 (got %2/%3ms/%4/%5)")
                .arg(QString::fromLatin1(row.name), SleepPolicy::levelToString(got.level))
                .arg(got.unloadAfterMs)
                .arg(SleepPolicy::sourceToString(got.source), got.sourceDetail));
    }
    expect(SleepPolicy::sourceToString(SleepSource::Global) == QStringLiteral("default"),
        QStringLiteral("the global source is shown as 'default'"));

    for (SleepLevel lvl : { SleepLevel::AlwaysAwake, SleepLevel::Doze, SleepLevel::Freeze, SleepLevel::Unload })
        expect(SleepPolicy::levelFromString(SleepPolicy::levelToString(lvl)) == lvl, QStringLiteral("level string round-trips"));
    expect(SleepPolicy::levelFromString(QStringLiteral(" Always-Awake ")) == SleepLevel::AlwaysAwake,
        QStringLiteral("level strings are case- and space-insensitive"));
    expect(!SleepPolicy::levelFromString(QStringLiteral("paused")).has_value(), QStringLiteral("unknown level rejected"));

    expect(SleepPolicy::parseDuration(QStringLiteral("1m")) == kMin, QStringLiteral("parse 1m"));
    expect(SleepPolicy::parseDuration(QStringLiteral("30m")) == 30 * kMin, QStringLiteral("parse 30m"));
    expect(SleepPolicy::parseDuration(QStringLiteral("2h")) == 2 * kHour, QStringLiteral("parse 2h"));
    expect(SleepPolicy::parseDuration(QStringLiteral("7d")) == 7LL * 24LL * kHour, QStringLiteral("parse 7d"));
    for (char const* bad : { "0m", "8d", "90s", "", "h", "-5m", "1.5h" })
        expect(SleepPolicy::parseDuration(QString::fromLatin1(bad)) < 0, QStringLiteral("reject duration '%1'").arg(QString::fromLatin1(bad)));
    expect(SleepPolicy::formatDuration(2 * kHour) == QStringLiteral("2h") && SleepPolicy::formatDuration(45 * kMin) == QStringLiteral("45m")
            && SleepPolicy::formatDuration(24 * kHour) == QStringLiteral("1d"),
        QStringLiteral("durations format back to the short form"));
    expect(SleepPolicy::settingFromStrings(QStringLiteral("unload"), QStringLiteral("45m")) == SleepSetting::of(SleepLevel::Unload, 45 * kMin)
            && !SleepPolicy::settingFromStrings(QString(), QString()).isSet(),
        QStringLiteral("settingFromStrings parses session.json values"));
}

void testSleepLevelsOnSimulatedClock()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "psi_discard = true\n"));
    auto& tabs = fx.tabs;
    int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
    int const today = tabs.createTab(QStringLiteral("https://today.example"), false);
    int const pinned = tabs.createTab(QStringLiteral("https://pinned.example"), false);
    tabs.setTabPinned(pinned, true);
    QString const reading = tabs.createGroup(QStringLiteral("Reading"), false);
    int const inFolder = tabs.createTabInGroup(reading, QStringLiteral("https://folder.example"), false);
    int const essential = tabs.createTab(QStringLiteral("https://essential.example"), false);
    tabs.setTabEssential(essential, true);
    int const notifier = tabs.createTab(QStringLiteral("https://chat.example"), false);
    int const awake = tabs.createTab(QStringLiteral("https://awake.example"), false);
    expect(tabs.setTabSleepLevel(awake, QStringLiteral("always-awake")), QStringLiteral("set a tab to Always awake"));
    QString const keep = tabs.createGroup(QStringLiteral("Keep"), false);
    expect(tabs.setGroupSleepLevel(keep, QStringLiteral("freeze")), QStringLiteral("set a folder to Freeze"));
    int const keepTab = tabs.createTabInGroup(keep, QStringLiteral("https://keep.example"), false);
    tabs.activateTab(active);

    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason reason) -> quint32 {
            return (tabId == notifier && reason == DiscardReason::Inactivity) ? quint32(DiscardBlocker::MayShowNotifications) : quint32(DiscardBlocker::None);
        },
        [](int) { return true; });

    int pid = 80001;
    for (int tid : { active, today, pinned, inFolder, essential, notifier, awake, keepTab })
        fx.mgr.freezer().associateTabWithPid(tid, pid++);
    qint64 const t0 = fx.now;
    for (int tid : { today, pinned, inFolder, essential, notifier, awake, keepTab })
        tabs.setTabLastActivatedMsForTesting(tid, t0);

    auto source = [&](int t) { return fx.mgr.tabSleepSource(t); };
    expect(source(today) == QStringLiteral("today") && source(pinned) == QStringLiteral("pinned")
            && source(inFolder) == QStringLiteral("pinned") && source(essential) == QStringLiteral("essentials")
            && source(notifier) == QStringLiteral("notifications") && source(awake) == QStringLiteral("tab")
            && source(keepTab) == QStringLiteral("folder"),
        QStringLiteral("each tab's level comes from the expected place"));
    expect(fx.mgr.tabSleepLevel(notifier) == QStringLiteral("doze") && fx.mgr.tabSleepLevel(essential) == QStringLiteral("freeze"),
        QStringLiteral("notification site dozes, Essential freezes"));
    expect(fx.mgr.tabUnloadAfterMs(today) == 15 * kMin && fx.mgr.tabUnloadAfterMs(pinned) == 2 * kHour,
        QStringLiteral("unload times: Today 15m, pinned 2h"));

    auto state = [&](int t) { return tabs.tabLifecycleState(t); };
    auto sweepAt = [&](qint64 offset) {
        fx.now = t0 + offset;
        fx.mgr.runLifecycleSweepNow(fx.now);
    };

    sweepAt(1 * kMin);
    expect(fx.mgr.frozenTabCount() == 0 && fx.mgr.dozingTabCount() == 0, QStringLiteral("nothing sleeps within the 2m grace"));

    sweepAt(3 * kMin);
    for (int tid : { today, pinned, inFolder, essential, keepTab })
        expect(state(tid) == QStringLiteral("frozen"), QStringLiteral("tab %1 frozen after the grace period (got %2)").arg(tid).arg(state(tid)));
    expect(state(notifier) == QStringLiteral("dozing"), QStringLiteral("notification site dozes instead of freezing (got %1)").arg(state(notifier)));
    expect(!fx.frozenPids.contains(80006), QStringLiteral("a dozing tab's process is not frozen"));
    expect(state(awake) == QStringLiteral("awake"), QStringLiteral("Always awake tab stays awake"));

    sweepAt(14 * kMin);
    expect(!tabs.isTabUnloaded(today), QStringLiteral("Today tab still loaded at 14m"));
    sweepAt(16 * kMin);
    expect(tabs.isTabUnloaded(today), QStringLiteral("Today tab unloaded at 15m"));
    expect(!tabs.isTabUnloaded(pinned) && !tabs.isTabUnloaded(inFolder), QStringLiteral("pinned/folder tabs still loaded at 16m"));

    sweepAt(119 * kMin);
    expect(!tabs.isTabUnloaded(pinned) && !tabs.isTabUnloaded(inFolder), QStringLiteral("pinned/folder tabs still loaded at 1h59m"));
    sweepAt(121 * kMin);
    expect(tabs.isTabUnloaded(pinned) && tabs.isTabUnloaded(inFolder), QStringLiteral("pinned and folder tabs unloaded at 2h"));

    sweepAt(8 * kHour);
    expect(!tabs.isTabUnloaded(essential) && state(essential) == QStringLiteral("frozen"), QStringLiteral("Essential never unloads (8h)"));
    expect(!tabs.isTabUnloaded(keepTab) && state(keepTab) == QStringLiteral("frozen"), QStringLiteral("Freeze folder tab never unloads (8h)"));
    expect(!tabs.isTabUnloaded(notifier) && state(notifier) == QStringLiteral("dozing"), QStringLiteral("Doze never unloads (8h)"));
    expect(state(awake) == QStringLiteral("awake"), QStringLiteral("Always awake still awake (8h)"));
    expect(fx.mgr.frozenTabCount() == 2 && fx.mgr.dozingTabCount() == 1,
        QStringLiteral("stats: 2 frozen, 1 dozing (got %1, %2)").arg(fx.mgr.frozenTabCount()).arg(fx.mgr.dozingTabCount()));

    // A looser level applies at once.
    expect(tabs.setTabSleepLevel(essential, QStringLiteral("always-awake")), QStringLiteral("set Essential to Always awake"));
    expect(state(essential) == QStringLiteral("awake") && !fx.frozenPids.contains(80005),
        QStringLiteral("a frozen tab set to Always awake wakes immediately"));
    expect(tabs.setGroupSleepLevel(keep, QStringLiteral("doze")), QStringLiteral("set the Keep folder to Doze"));
    expect(state(keepTab) == QStringLiteral("dozing") && !fx.frozenPids.contains(80008),
        QStringLiteral("a frozen tab whose folder is set to Doze starts dozing immediately"));
    // A stricter one waits for the timers: saving never unloads tabs at once.
    expect(tabs.setTabSleepLevel(awake, QStringLiteral("unload"), QStringLiteral("1m")), QStringLiteral("set a tab to unload after 1m"));
    expect(!tabs.isTabUnloaded(awake), QStringLiteral("saving a stricter level does not unload at once"));
    sweepAt(8 * kHour + 15'000);
    expect(tabs.isTabUnloaded(awake), QStringLiteral("the next sweep applies the stricter level"));
}

// RAV-48 step 5: a rules-file level sits between the tab's own level and its folder's. A looser
// rule wakes a sleeping tab when the rules change; a stricter one never unloads a tab at once.
void testRuleLevelsFromTheRulesFile()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "psi_discard = true\n"));
    auto& tabs = fx.tabs;
    int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
    int const chat = tabs.createTab(QStringLiteral("https://chat.example"), false);
    QString const folder = tabs.createGroup(QStringLiteral("Reading"), false);
    expect(tabs.setGroupSleepLevel(folder, QStringLiteral("freeze")), QStringLiteral("rules: set a folder to Freeze"));
    int const inFolder = tabs.createTabInGroup(folder, QStringLiteral("https://chat.example/room"), false);
    tabs.activateTab(active);
    fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) -> quint32 { return quint32(DiscardBlocker::None); }, [](int) { return true; });
    fx.mgr.freezer().associateTabWithPid(active, 81001);
    fx.mgr.freezer().associateTabWithPid(chat, 81002);
    fx.mgr.freezer().associateTabWithPid(inFolder, 81003);
    qint64 const t0 = fx.now;
    tabs.setTabLastActivatedMsForTesting(chat, t0);
    tabs.setTabLastActivatedMsForTesting(inFolder, t0);
    auto state = [&](int t) { return tabs.tabLifecycleState(t); };
    auto sweepAt = [&](qint64 offset) {
        fx.now = t0 + offset;
        fx.mgr.runLifecycleSweepNow(fx.now);
    };

    sweepAt(3 * kMin);
    expect(state(chat) == QStringLiteral("frozen") && state(inFolder) == QStringLiteral("frozen"),
        QStringLiteral("rules: both tabs freeze before any rule exists"));

    // A rule says "always awake" for chat.example (the provider stands in for RulesManager).
    Ravel::SleepSetting ruleLevel = Ravel::SleepSetting::of(Ravel::SleepLevel::AlwaysAwake);
    fx.mgr.setSleepRuleProvider([&](int tabId) -> Ravel::SleepSetting {
        auto const* tab = tabs.tabById(tabId);
        if (tab && tab->url.startsWith(QStringLiteral("https://chat.example")))
            return ruleLevel;
        return {};
    });
    fx.mgr.rulesChanged();
    expect(state(chat) == QStringLiteral("awake") && !fx.frozenPids.contains(81002),
        QStringLiteral("rules: a looser rule wakes a frozen tab as soon as the rules change"));
    expect(fx.mgr.tabSleepSource(chat) == QStringLiteral("rule"), QStringLiteral("rules: the level comes from the rule"));
    expect(fx.mgr.tabSleepSource(inFolder) == QStringLiteral("rule") && state(inFolder) == QStringLiteral("awake"),
        QStringLiteral("rules: a rule beats the tab's folder"));

    // The Sleep menus, the hover meter and Settings → Performance show the rule (tabSleepInfo).
    QString const ruleLabel = QStringLiteral("rule \"Chat\" (rules.toml:3)");
    fx.mgr.setSleepRuleLabelProvider([&](int tabId) {
        auto const* tab = tabs.tabById(tabId);
        return tab && tab->url.startsWith(QStringLiteral("https://chat.example")) ? ruleLabel : QString();
    });
    QVariantMap const chatInfo = fx.mgr.tabSleepInfo(chat);
    expect(chatInfo.value(QStringLiteral("level")).toString() == QStringLiteral("always-awake")
            && chatInfo.value(QStringLiteral("source")).toString() == QStringLiteral("rule")
            && chatInfo.value(QStringLiteral("sourceLabel")).toString() == ruleLabel
            && chatInfo.value(QStringLiteral("defaultSourceLabel")).toString() == ruleLabel,
        QStringLiteral("rules: tabSleepInfo shows the rule's level and names it: %1 / %2")
            .arg(chatInfo.value(QStringLiteral("level")).toString(), chatInfo.value(QStringLiteral("sourceLabel")).toString()));
    expect(chatInfo.value(QStringLiteral("nextStep")).toString() == QStringLiteral("Never sleeps"),
        QStringLiteral("rules: the hover meter follows the rule (%1)").arg(chatInfo.value(QStringLiteral("nextStep")).toString()));
    bool perfRowShowsRule = false;
    for (QVariant const& v : fx.mgr.performanceRows()) {
        QVariantMap const row = v.toMap();
        if (row.value(QStringLiteral("tabId")).toInt() == chat)
            perfRowShowsRule = row.value(QStringLiteral("short")).toString() == QStringLiteral("Always awake")
                && row.value(QStringLiteral("sourceLabel")).toString() == ruleLabel;
    }
    expect(perfRowShowsRule, QStringLiteral("rules: the Performance table shows the rule's level and name"));

    // The tab's own level beats the rule.
    expect(tabs.setTabSleepLevel(inFolder, QStringLiteral("freeze")), QStringLiteral("rules: set the folder tab's own level"));
    expect(fx.mgr.tabSleepSource(inFolder) == QStringLiteral("tab"), QStringLiteral("rules: the tab's own level beats a rule"));
    QVariantMap const ownInfo = fx.mgr.tabSleepInfo(inFolder);
    expect(ownInfo.value(QStringLiteral("sourceLabel")).toString() == QStringLiteral("this tab")
            && ownInfo.value(QStringLiteral("defaultLevel")).toString() == QStringLiteral("always-awake")
            && ownInfo.value(QStringLiteral("defaultSourceLabel")).toString() == ruleLabel,
        QStringLiteral("rules: \"Use default\" names the rule a tab with its own level would fall back to (%1)")
            .arg(ownInfo.value(QStringLiteral("defaultSourceLabel")).toString()));

    // A stricter rule waits for the timers.
    ruleLevel = Ravel::SleepSetting::of(Ravel::SleepLevel::Unload, 1 * kMin);
    fx.mgr.rulesChanged();
    expect(!tabs.isTabUnloaded(chat), QStringLiteral("rules: a stricter rule never unloads a tab at once"));
    expect(fx.mgr.tabUnloadAfterMs(chat) == 1 * kMin, QStringLiteral("rules: the rule's unload_after is used"));
    sweepAt(10 * kMin);
    expect(tabs.isTabUnloaded(chat), QStringLiteral("rules: the next sweep applies the stricter rule"));

    // No rule: back to the defaults.
    fx.mgr.setSleepRuleProvider({});
    fx.mgr.setSleepRuleLabelProvider({});
    fx.mgr.rulesChanged();
    expect(fx.mgr.tabSleepSource(active) == QStringLiteral("today"), QStringLiteral("rules: without rules the defaults apply"));
}

void testLegacyDiscardAfterStillApplies()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "discard_after = \"1h\"\n"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const today = fx.tabs.createTab(QStringLiteral("https://today.example"), false);
    fx.tabs.activateTab(active);
    expect(fx.mgr.tabUnloadAfterMs(today) == kHour && fx.mgr.tabSleepLevel(today) == QStringLiteral("unload"),
        QStringLiteral("discard_after = 1h becomes the Today tabs' unload time"));
    fx.cfg.setLifecycleDiscardAfter(QStringLiteral("never"));
    expect(fx.mgr.tabSleepLevel(today) == QStringLiteral("freeze"),
        QStringLiteral("discard_after = never keeps Today tabs frozen, never unloaded"));
}

void testConfigSleepTablesAndMigration()
{
    auto kindTabs = [](LifecycleFixture& fx) {
        int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
        int const essential = fx.tabs.createTab(QStringLiteral("https://mail.example"), false);
        fx.tabs.setTabEssential(essential, true);
        int const pinned = fx.tabs.createTab(QStringLiteral("https://docs.example"), false);
        fx.tabs.setTabPinned(pinned, true);
        int const today = fx.tabs.createTab(QStringLiteral("https://news.example"), false);
        int const notifier = fx.tabs.createTab(QStringLiteral("https://chat.example"), false);
        fx.tabs.activateTab(active);
        fx.mgr.setDiscardSignalsForTesting(
            [notifier](int tabId, DiscardReason reason) -> quint32 {
                return (tabId == notifier && reason == DiscardReason::Inactivity) ? quint32(DiscardBlocker::MayShowNotifications) : quint32(DiscardBlocker::None);
            },
            [](int) { return true; });
        return std::array<int, 4> { essential, pinned, today, notifier };
    };

    {
        // The new tables and notifications_doze.
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "notifications_doze = false\n"
            "[lifecycle.essentials]\n"
            "sleep = \"doze\"\n"
            "[lifecycle.pinned]\n"
            "unload_after = \"4h\"\n"
            "[lifecycle.today]\n"
            "sleep = \"freeze\"\n"
            "unload_after = \"1h\"\n"));
        expect(fx.cfg.lastConfigValid() && fx.cfg.configWarnings().isEmpty(), QStringLiteral("the new tables load without warnings"));
        auto const [essential, pinned, today, notifier] = kindTabs(fx);
        expect(fx.mgr.tabSleepLevel(essential) == QStringLiteral("doze") && fx.mgr.tabSleepSource(essential) == QStringLiteral("essentials"),
            QStringLiteral("[lifecycle.essentials] sleep applies"));
        expect(fx.mgr.tabSleepLevel(pinned) == QStringLiteral("unload") && fx.mgr.tabUnloadAfterMs(pinned) == 4 * kHour,
            QStringLiteral("unload_after alone changes only the pinned time"));
        expect(fx.mgr.tabSleepLevel(today) == QStringLiteral("freeze") && fx.mgr.tabUnloadAfterMs(today) == 0,
            QStringLiteral("[lifecycle.today] sleep = freeze ignores unload_after"));
        expect(fx.mgr.tabSleepLevel(notifier) == QStringLiteral("freeze"),
            QStringLiteral("notifications_doze = false: a notifying site follows its kind"));
        expect(!fx.cfg.lifecycleExemptPinnedMigrated(), QStringLiteral("no migration without exempt_pinned"));
    }
    {
        // Explicit legacy keys migrate; the new tables win where both are set.
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "exempt_pinned = true\n"
            "discard_after = \"1h\"\n"
            "[lifecycle.pinned]\n"
            "sleep = \"unload\"\n"
            "[lifecycle.today]\n"
            "sleep = \"unload\"\n"));
        auto const [essential, pinned, today, notifier] = kindTabs(fx);
        Q_UNUSED(notifier);
        expect(fx.mgr.tabSleepLevel(essential) == QStringLiteral("freeze"), QStringLiteral("explicit exempt_pinned = true: Essentials freeze"));
        expect(fx.mgr.tabSleepLevel(pinned) == QStringLiteral("unload") && fx.mgr.tabUnloadAfterMs(pinned) == 2 * kHour,
            QStringLiteral("[lifecycle.pinned] wins over exempt_pinned"));
        expect(fx.mgr.tabUnloadAfterMs(today) == kHour, QStringLiteral("explicit discard_after stays the Today time under sleep = unload"));
        expect(fx.cfg.lifecycleExemptPinnedMigrated(), QStringLiteral("migration flag set while exempt_pinned still changes something"));
    }
    {
        // Defaults: exempt_pinned not written means the new defaults, not the old exemption.
        LifecycleFixture fx(QStringLiteral("[lifecycle]\nenabled = true\n"));
        auto const [essential, pinned, today, notifier] = kindTabs(fx);
        expect(fx.mgr.tabSleepLevel(essential) == QStringLiteral("freeze") && fx.mgr.tabSleepLevel(pinned) == QStringLiteral("unload")
                && fx.mgr.tabUnloadAfterMs(pinned) == 2 * kHour && fx.mgr.tabUnloadAfterMs(today) == 15 * kMin
                && fx.mgr.tabSleepLevel(notifier) == QStringLiteral("doze"),
            QStringLiteral("without lifecycle keys Erik's defaults apply"));
    }
    {
        // A newer Ravel's level or field is skipped with a warning; the rest still loads.
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "freeze_after = \"5m\"\n"
            "[lifecycle.today]\n"
            "sleep = \"hibernate\"\n"
            "cpu_cap = 10\n"));
        expect(fx.cfg.lastConfigValid() && fx.cfg.lifecycleFreezeAfter() == QStringLiteral("5m"),
            QStringLiteral("unknown sleep settings never invalidate config.toml"));
        expect(fx.cfg.configWarnings().contains(QStringLiteral("lifecycle.today.sleep"))
                && fx.cfg.configWarnings().contains(QStringLiteral("lifecycle.today.cpu_cap")),
            QStringLiteral("unknown level and field are listed as warnings (got %1)").arg(fx.cfg.configWarnings().join(QLatin1Char(','))));
        auto const [essential, pinned, today, notifier] = kindTabs(fx);
        Q_UNUSED(essential);
        Q_UNUSED(pinned);
        Q_UNUSED(notifier);
        expect(fx.mgr.tabSleepLevel(today) == QStringLiteral("unload") && fx.mgr.tabUnloadAfterMs(today) == 15 * kMin,
            QStringLiteral("an unknown level keeps the Today default"));
    }
    {
        // An unload_after this Ravel doesn't understand (over 7 days, or a newer form) is a
        // warning, and the kind keeps its default: config.toml stays valid.
        LifecycleFixture fx(QStringLiteral("[lifecycle.pinned]\nsleep = \"unload\"\nunload_after = \"9d\"\n"
                                           "[lifecycle.today]\nunload_after = \"never\"\n"));
        expect(fx.cfg.lastConfigValid() && fx.cfg.configWarnings().contains(QStringLiteral("lifecycle.pinned.unload_after"))
                && fx.cfg.configWarnings().contains(QStringLiteral("lifecycle.today.unload_after")),
            QStringLiteral("unknown unload_after values are warnings (got %1)").arg(fx.cfg.configWarnings().join(QLatin1Char(','))));
        auto const [essential, pinned, today, notifier] = kindTabs(fx);
        Q_UNUSED(essential);
        Q_UNUSED(notifier);
        expect(fx.mgr.tabUnloadAfterMs(pinned) == 2 * kHour && fx.mgr.tabUnloadAfterMs(today) == 15 * kMin,
            QStringLiteral("unknown unload_after values keep the defaults"));
        RavelConfig bad(false);
        expect(!bad.loadFromTomlStrings(QStringLiteral("[lifecycle.pinned]\nunload_after = 120\n")),
            QStringLiteral("a non-string unload_after is still an error"));
        // One grammar in RavelConfig, SleepPolicy and ravel_ipc: 1-6 digits then m|h|d, no spaces.
        expect(RavelConfig::isValidSleepDuration(QStringLiteral("7d")) && RavelConfig::isValidSleepDuration(QStringLiteral("000120m"))
                && !RavelConfig::isValidSleepDuration(QStringLiteral("0m"))
                && !RavelConfig::isValidSleepDuration(QStringLiteral("90s")) && !RavelConfig::isValidSleepDuration(QStringLiteral("-5m")),
            QStringLiteral("sleep durations validate"));
        for (char const* bad : { " 2h", "2 h", "2h ", "0000120m", "2H" }) {
            expect(!RavelConfig::isValidSleepDuration(QString::fromLatin1(bad)) && SleepPolicy::parseDuration(QString::fromLatin1(bad)) < 0,
                QStringLiteral("'%1' is rejected by both C++ checks").arg(QString::fromLatin1(bad)));
        }
        expect(SleepPolicy::parseDuration(QStringLiteral("000120m")) == 2 * kHour, QStringLiteral("six digits are allowed"));
    }
}

void testFrozenTabsCompressAfterAMinute()
{
    LifecycleFixture fx(QStringLiteral(
                            "[lifecycle]\n"
                            "enabled = true\n"
                            "freeze_after = \"2m\"\n"),
        /*fakeCgroupTree=*/true);
    expect(fx.mgr.freezer().backend() == QStringLiteral("fake-cgroup-tree"), QStringLiteral("compression test uses the fake cgroup tree"));
    auto& tabs = fx.tabs;
    int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
    int const a = tabs.createTab(QStringLiteral("https://a.example"), false);
    int const b = tabs.createTab(QStringLiteral("https://b.example"), false);
    tabs.activateTab(active);
    fx.mgr.freezer().associateTabWithPid(active, 81000);
    fx.mgr.freezer().associateTabWithPid(a, 81001);
    fx.mgr.freezer().associateTabWithPid(b, 81002);
    qint64 const t0 = fx.now;
    tabs.setTabLastActivatedMsForTesting(a, t0);
    tabs.setTabLastActivatedMsForTesting(b, t0);
    auto sweepAt = [&](qint64 offset) {
        fx.now = t0 + offset;
        fx.sweep();
    };

    // Keep tabs at Freeze level here so the 15m Today unload doesn't unload a/b mid-test.
    tabs.setTabSleepLevel(a, QStringLiteral("freeze"));
    tabs.setTabSleepLevel(b, QStringLiteral("freeze"));
    sweepAt(3 * kMin);
    expect(tabs.tabLifecycleState(a) == QStringLiteral("frozen") && tabs.tabLifecycleState(b) == QStringLiteral("frozen"),
        QStringLiteral("both hidden tabs frozen"));
    QString const dirA = fx.mgr.freezer().cgroupDirForTab(a);
    QString dirB = fx.mgr.freezer().cgroupDirForTab(b);
    expect(!dirA.isEmpty() && !dirB.isEmpty(), QStringLiteral("frozen tabs have scope directories"));
    writeFileBytes(dirA + QStringLiteral("/memory.current"), "52428800\n");
    writeFileBytes(dirB + QStringLiteral("/memory.current"), "31457280\n");
    auto reclaimOf = [](QString const& dir) { return readFileTrimmed(dir + QStringLiteral("/memory.reclaim")); };
    auto clearReclaim = [](QString const& dir) { writeFileBytes(dir + QStringLiteral("/memory.reclaim"), QByteArray()); };

    // Wake b briefly (the user looked at it), then hide it again.
    fx.now = t0 + 3 * kMin + 5'000;
    tabs.activateTab(b);
    tabs.activateTab(active);
    qint64 const bHiddenAgain = fx.now;
    tabs.setTabLastActivatedMsForTesting(b, bHiddenAgain);

    sweepAt(3 * kMin + 10'000);
    expect(reclaimOf(dirA).isEmpty(), QStringLiteral("not compressed 10s after freezing"));
    sweepAt(3 * kMin + 21'000);
    expect(reclaimOf(dirA) == "52428800", QStringLiteral("frozen tab compressed 20s after freezing (memory.reclaim = memory.current, got '%1')").arg(QString::fromLatin1(reclaimOf(dirA))));
    expect(fx.mgr.sleepRuntime(a).compressed, QStringLiteral("compression remembered"));
    clearReclaim(dirA);

    // b refreezes 2 minutes after it was hidden again.
    sweepAt(5 * kMin + 20'000);
    expect(tabs.tabLifecycleState(b) == QStringLiteral("frozen"), QStringLiteral("b frozen again after its grace period"));
    dirB = fx.mgr.freezer().cgroupDirForTab(b);
    writeFileBytes(dirB + QStringLiteral("/memory.current"), "31457280\n");
    clearReclaim(dirB);
    sweepAt(6 * kMin + 30'000);
    expect(reclaimOf(dirB).isEmpty(), QStringLiteral("a tab woken in the last 5 minutes is not compressed"));
    expect(reclaimOf(dirA).isEmpty(), QStringLiteral("a tab is compressed only once per freeze"));
    sweepAt(8 * kMin + 30'000);
    expect(reclaimOf(dirB) == "31457280", QStringLiteral("compressed once its last wake is over 5 minutes ago"));
    expect(fx.reclaimNeverOnThisThread() && !fx.reclaimThreads.isEmpty(),
        QStringLiteral("memory.reclaim is written on a worker thread, never the sweep's (GUI) thread"));

    // Soak bug 6: memory drifts back into a long-frozen scope. Every 10 min while still frozen,
    // the tab is compressed again if at least 4 MB is charged to it again.
    fx.mgr.freezer().waitForReclaimsForTesting();
    clearReclaim(dirA);
    clearReclaim(dirB);
    writeFileBytes(dirA + QStringLiteral("/memory.current"), "2097152\n");
    writeFileBytes(dirB + QStringLiteral("/memory.current"), "1048576\n");
    writeFileBytes(dirA + QStringLiteral("/memory.stat"), "anon 2097152\nfile 0\n");
    writeFileBytes(dirB + QStringLiteral("/memory.stat"), "anon 1048576\nfile 0\n");
    sweepAt(14 * kMin + 2'000);
    expect(reclaimOf(dirA).isEmpty() && reclaimOf(dirB).isEmpty(),
        QStringLiteral("10 min on, under 4 MB came back: nothing to compress again"));
    writeFileBytes(dirA + QStringLiteral("/memory.current"), "178257920\n");
    writeFileBytes(dirA + QStringLiteral("/memory.stat"), "anon 170000000\nfile 8257920\n");
    sweepAt(20 * kMin);
    expect(reclaimOf(dirA).isEmpty(), QStringLiteral("not again before another 10 min"));
    sweepAt(24 * kMin + 3'000);
    fx.mgr.freezer().waitForReclaimsForTesting();
    expect(reclaimOf(dirA) == "178257920" && fx.mgr.sleepRuntime(a).compressCount == 2,
        QStringLiteral("170 MB crept back into the frozen tab's scope: compressed again (got '%1', count %2)")
            .arg(QString::fromLatin1(reclaimOf(dirA)))
            .arg(fx.mgr.sleepRuntime(a).compressCount));
    expect(tabs.tabLifecycleState(a) == QStringLiteral("frozen"), QStringLiteral("still frozen throughout"));

    // RAV-48 review: memory.current includes kernel memory reclaim never frees. 50 MB charged, of
    // which only 2 MB is anon + file: nothing to compress again. (Level Freeze: it never unloads.)
    tabs.setTabSleepLevel(a, QStringLiteral("freeze"));
    fx.mgr.freezer().waitForReclaimsForTesting();
    clearReclaim(dirA);
    writeFileBytes(dirA + QStringLiteral("/memory.current"), "52428800\n");
    writeFileBytes(dirA + QStringLiteral("/memory.stat"), "anon 1048576\nfile 1048576\nkernel 50331648\n");
    sweepAt(34 * kMin + 4'000);
    fx.mgr.freezer().waitForReclaimsForTesting();
    expect(reclaimOf(dirA).isEmpty(), QStringLiteral("only unreclaimable kernel memory: not compressed again (got '%1')").arg(QString::fromLatin1(reclaimOf(dirA))));
    // 60 MB of anon that never goes down (reclaim keeps failing): tried, then given up after
    // kMaxFutileRecompress tries that found the same amount.
    writeFileBytes(dirA + QStringLiteral("/memory.stat"), "anon 62914560\nfile 0\nkernel 1048576\n");
    int const countBefore = fx.mgr.sleepRuntime(a).compressCount;
    for (int i = 0; i < 6; ++i) {
        sweepAt((44 + 10 * i) * kMin + 5'000 + i);
        fx.mgr.freezer().waitForReclaimsForTesting();
    }
    int const tries = fx.mgr.sleepRuntime(a).compressCount - countBefore;
    expect(tries == TabLifecycleManager::kMaxFutileRecompress,
        QStringLiteral("a re-compress that frees nothing stops after %1 tries (tried %2 times in an hour; state %3, sleep %4)").arg(TabLifecycleManager::kMaxFutileRecompress).arg(tries).arg(tabs.tabLifecycleState(a), fx.mgr.tabSleepInfo(a).value(QStringLiteral("nextStep")).toString()));
}

void testOneReclaimPerSweep()
{
    LifecycleFixture fx(QStringLiteral(
                            "[lifecycle]\n"
                            "enabled = true\n"
                            "freeze_after = \"2m\"\n"),
        /*fakeCgroupTree=*/true);
    auto& tabs = fx.tabs;
    int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
    tabs.activateTab(active);
    fx.mgr.freezer().associateTabWithPid(active, 83000);
    QList<int> hidden;
    for (int i = 0; i < 4; ++i) {
        int const tid = tabs.createTab(QStringLiteral("https://h%1.example").arg(i), false);
        tabs.activateTab(active);
        fx.mgr.freezer().associateTabWithPid(tid, 83001 + i);
        hidden.append(tid);
    }
    qint64 const t0 = fx.now;
    for (int tid : hidden)
        tabs.setTabLastActivatedMsForTesting(tid, t0);
    fx.now = t0 + 3 * kMin;
    fx.sweep();
    for (int tid : hidden) {
        expect(tabs.tabLifecycleState(tid) == QStringLiteral("frozen"), QStringLiteral("hidden tab %1 frozen").arg(tid));
        writeFileBytes(fx.mgr.freezer().cgroupDirForTab(tid) + QStringLiteral("/memory.current"), "1048576\n");
    }

    // Four tabs are due for compression in the same sweep: RAV-70 fast squeeze queue runs one
    // reclaim at a time on the worker thread, then chains the next eligible frozen tab immediately
    // when each reclaim finishes instead of waiting 15 s between tabs.
    fx.now = t0 + 5 * kMin;
    fx.mgr.runLifecycleSweepNow(fx.now);
    expect(fx.mgr.freezer().reclaimsInFlight() <= 1, QStringLiteral("at most one reclaim in flight at a time"));
    // Drain the chained queue (each completion queues the next tab via singleShot(0)).
    for (int step = 0; step < 8; ++step) {
        fx.mgr.freezer().waitForReclaimsForTesting();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    int compressed = 0;
    for (int tid : hidden)
        compressed += fx.mgr.sleepRuntime(tid).compressed ? 1 : 0;
    expect(compressed == 4, QStringLiteral("fast squeeze queue chains all 4 due frozen tabs without waiting for 4 sweeps (got %1)").arg(compressed));

    // While a reclaim is still running, a sweep starts none concurrently; once it finishes, the
    // queued due tab chains automatically.
    fx.mgr.freezer().setReclaimWriterForTesting([](QString const&, QByteArray const&) {
        QThread::msleep(120);
        return true;
    });
    int const slept = tabs.createTab(QStringLiteral("https://slept.example"), false);
    int const due = tabs.createTab(QStringLiteral("https://due.example"), false);
    tabs.activateTab(active);
    tabs.setTabSleepLevel(slept, QStringLiteral("freeze"));
    tabs.setTabSleepLevel(due, QStringLiteral("freeze"));
    fx.mgr.freezer().associateTabWithPid(slept, 83010);
    fx.mgr.freezer().associateTabWithPid(due, 83011);
    qint64 const t1 = fx.now;
    tabs.setTabLastActivatedMsForTesting(slept, t1);
    tabs.setTabLastActivatedMsForTesting(due, t1);
    fx.now = t1 + 3 * kMin;
    fx.sweep();
    for (int tid : { slept, due }) {
        expect(tabs.tabLifecycleState(tid) == QStringLiteral("frozen"), QStringLiteral("tab %1 frozen").arg(tid));
        writeFileBytes(fx.mgr.freezer().cgroupDirForTab(tid) + QStringLiteral("/memory.current"), "1048576\n");
    }
    fx.now = t1 + 5 * kMin;
    expect(fx.mgr.sleepTabNow(slept), QStringLiteral("Sleep now compresses at once"));
    expect(fx.mgr.freezer().reclaimsInFlight() == 1, QStringLiteral("the compress runs in the background"));
    fx.mgr.runLifecycleSweepNow(fx.now);
    expect(fx.mgr.freezer().reclaimsInFlight() == 1 && !fx.mgr.sleepRuntime(due).compressed,
        QStringLiteral("no new reclaim starts concurrently while one is running"));
    for (int step = 0; step < 6; ++step) {
        fx.mgr.freezer().waitForReclaimsForTesting();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    expect(fx.mgr.sleepRuntime(due).compressed, QStringLiteral("the due tab chains automatically as soon as the running reclaim finishes"));
}

void testDozeSqueezesMemoryAndBacksOff()
{
    LifecycleFixture fx(QStringLiteral(
                            "[lifecycle]\n"
                            "enabled = true\n"
                            "freeze_after = \"2m\"\n"
                            "psi_discard = true\n"),
        /*fakeCgroupTree=*/true);
    auto& tabs = fx.tabs;
    int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
    int const chat = tabs.createTab(QStringLiteral("https://chat.example"), false);
    tabs.activateTab(active);
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason reason) -> quint32 {
            return (tabId == chat && reason == DiscardReason::Inactivity) ? quint32(DiscardBlocker::MayShowNotifications) : quint32(DiscardBlocker::None);
        },
        [](int) { return true; });
    fx.mgr.freezer().associateTabWithPid(active, 82000);
    fx.mgr.freezer().associateTabWithPid(chat, 82001);
    qint64 const t0 = fx.now;
    tabs.setTabLastActivatedMsForTesting(chat, t0);
    auto sweepAt = [&](qint64 offset) {
        fx.now = t0 + offset;
        fx.sweep();
    };

    sweepAt(3 * kMin);
    expect(tabs.tabLifecycleState(chat) == QStringLiteral("dozing"), QStringLiteral("notification site dozes"));
    QString const dir = fx.mgr.freezer().cgroupDirForTab(chat);
    expect(!dir.isEmpty(), QStringLiteral("dozing tab has its own scope"));
    expect(readFileTrimmed(dir + QStringLiteral("/cpu.weight")) == "25" && fx.mgr.freezer().appliedCpuWeight(chat) == 25,
        QStringLiteral("dozing tab's scope gets cpu.weight 25 (got '%1')").arg(QString::fromLatin1(readFileTrimmed(dir + QStringLiteral("/cpu.weight")))));
    expect(readFileTrimmed(dir + QStringLiteral("/cgroup.freeze")) != "1" && !fx.mgr.freezer().isTabFrozen(chat),
        QStringLiteral("a dozing tab keeps running (not frozen)"));

    quint64 const anon = 100ULL * 1024ULL * 1024ULL;
    quint64 const pageSize = static_cast<quint64>(::sysconf(_SC_PAGESIZE));
    auto writeStat = [&](quint64 refaultPages) {
        writeFileBytes(dir + QStringLiteral("/memory.stat"),
            QStringLiteral("anon %1\nfile 0\nworkingset_refault_anon %2\n").arg(anon).arg(refaultPages).toLatin1());
    };
    auto reclaim = [&]() { return readFileTrimmed(dir + QStringLiteral("/memory.reclaim")); };
    auto clearReclaim = [&]() { writeFileBytes(dir + QStringLiteral("/memory.reclaim"), QByteArray()); };
    writeStat(0);
    clearReclaim();
    qint64 const dozeStart = 3 * kMin;

    sweepAt(dozeStart + 1 * kMin);
    expect(reclaim().isEmpty(), QStringLiteral("no squeeze in the first 2 minutes of dozing"));
    sweepAt(dozeStart + 2 * kMin);
    expect(reclaim() == QByteArray::number(anon / 2), QStringLiteral("first squeeze writes half of anon memory to memory.reclaim (got '%1')").arg(QString::fromLatin1(reclaim())));
    expect(fx.mgr.sleepRuntime(chat).squeezeIntervalMs == 10 * kMin, QStringLiteral("squeezes every 10 minutes at first"));

    // Half of what was pushed out came straight back: squeeze half as much, half as often.
    clearReclaim();
    quint64 refault = (anon / 2 / 2) / pageSize;
    writeStat(refault);
    sweepAt(dozeStart + 12 * kMin);
    expect(reclaim() == QByteArray::number(anon / 4), QStringLiteral("after heavy refaults the squeeze halves (got '%1')").arg(QString::fromLatin1(reclaim())));
    expect(fx.mgr.sleepRuntime(chat).squeezeIntervalMs == 20 * kMin, QStringLiteral("after heavy refaults the interval doubles to 20m"));
    clearReclaim();
    sweepAt(dozeStart + 22 * kMin);
    expect(reclaim().isEmpty(), QStringLiteral("no squeeze before the doubled interval is up"));
    sweepAt(dozeStart + 32 * kMin);
    expect(reclaim() == QByteArray::number(anon / 4) && fx.mgr.sleepRuntime(chat).squeezeIntervalMs == 20 * kMin,
        QStringLiteral("without new refaults the squeeze keeps its size and interval"));

    // Repeated heavy refaults: the interval stops at 40 minutes.
    clearReclaim();
    refault += (anon / 4) / pageSize;
    writeStat(refault);
    sweepAt(dozeStart + 52 * kMin);
    expect(fx.mgr.sleepRuntime(chat).squeezeIntervalMs == 40 * kMin && reclaim() == QByteArray::number(anon / 8),
        QStringLiteral("second back-off: 40m interval, an eighth of anon"));
    refault += (anon / 8) / pageSize;
    writeStat(refault);
    sweepAt(dozeStart + 92 * kMin);
    expect(fx.mgr.sleepRuntime(chat).squeezeIntervalMs == 40 * kMin, QStringLiteral("the squeeze interval is capped at 40 minutes"));
    expect(fx.mgr.sleepRuntime(chat).squeezeCount == 5, QStringLiteral("five squeezes so far (got %1)").arg(fx.mgr.sleepRuntime(chat).squeezeCount));
    expect(fx.reclaimNeverOnThisThread(), QStringLiteral("Doze squeezes run on a worker thread"));

    // Doze never unloads, not even for memory pressure.
    sweepAt(5 * kHour);
    expect(tabs.tabLifecycleState(chat) == QStringLiteral("dozing") && !tabs.isTabUnloaded(chat), QStringLiteral("a dozing tab is never unloaded (5h)"));
    expect(fx.mgr.selectPsiDiscardCandidate(/*allowFreezeLastResort=*/true) != chat, QStringLiteral("memory pressure never picks a dozing tab"));

    // Waking restores full CPU priority.
    tabs.activateTab(chat);
    expect(tabs.tabLifecycleState(chat) == QStringLiteral("active") && fx.mgr.freezer().appliedCpuWeight(chat) != 25
            && readFileTrimmed(dir + QStringLiteral("/cpu.weight")) == "100",
        QStringLiteral("a woken dozing tab gets cpu.weight 100 again"));
}

void testPsiStormUnloadsCalmly()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "psi_discard = true\n"));
    Ravel::SleepDefaults defaults;
    defaults.today.unloadAfterMs = 4 * kHour; // keep the sweep out of it
    fx.mgr.setSleepDefaultsForTesting(defaults);
    fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) -> quint32 { return DiscardBlocker::None; }, [](int) { return true; });
    fx.mgr.psiMonitor().setCooldownMs(0); // let every trigger through to the manager's own gate

    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    QVector<int> oldTabs;
    QVector<int> recentTabs;
    for (int i = 0; i < 10; ++i)
        oldTabs.append(fx.tabs.createTab(QStringLiteral("https://old%1.example").arg(i), false));
    for (int i = 0; i < 3; ++i)
        recentTabs.append(fx.tabs.createTab(QStringLiteral("https://recent%1.example").arg(i), false));
    fx.tabs.activateTab(active);
    int pid = 83001;
    for (int tid : oldTabs) {
        fx.mgr.freezer().associateTabWithPid(tid, pid++);
        fx.tabs.setTabLastActivatedMsForTesting(tid, fx.now - (15 + 5 * (pid % 10)) * kMin);
    }
    qint64 const recentAges[] = { 10'000, 30'000, 50'000 };
    for (int i = 0; i < 3; ++i) {
        fx.mgr.freezer().associateTabWithPid(recentTabs[i], pid++);
        fx.tabs.setTabLastActivatedMsForTesting(recentTabs[i], fx.now - recentAges[i]);
    }
    auto unloadedCount = [&](QVector<int> const& ids) {
        int n = 0;
        for (int tid : ids)
            n += fx.tabs.isTabUnloaded(tid) ? 1 : 0;
        return n;
    };

    // Busy system but plenty of memory (a build storm): no unloads at all.
    fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
        return Ravel::PressureSample { .someAvg10 = 60.0, .fullAvg10 = 2.0, .memAvailableBytes = 40, .memTotalBytes = 100 };
    });
    qint64 const t0 = fx.now;
    for (int i = 0; i < 20; ++i) {
        fx.now = t0 + i * 3'000;
        fx.mgr.psiMonitor().simulateMemoryPressureForTesting(60.0);
    }
    expect(unloadedCount(oldTabs) == 0, QStringLiteral("PSI triggers alone (40% RAM free, low full pressure) unload nothing"));

    // Really short of memory: RAV-70 burst cooldown (2.5 s) sheds tabs calmly faster than opening
    // rate, never touching tabs hidden under kMinPressureHiddenMs (2m 30s).
    fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
        return Ravel::PressureSample { .someAvg10 = 60.0, .fullAvg10 = 8.0, .memAvailableBytes = 7, .memTotalBytes = 100 };
    });
    qint64 const t1 = t0 + 2 * kMin;
    // Rapid 1-second triggers over 10 seconds: 2.5 s cooldown allows ~4 unloads, not all 10 at once.
    for (int i = 0; i < 10; ++i) {
        fx.now = t1 + i * 1'000;
        fx.mgr.psiMonitor().simulateMemoryPressureForTesting(60.0);
    }
    int const unloaded = unloadedCount(oldTabs);
    expect(unloaded >= 3 && unloaded <= 5, QStringLiteral("PSI storm with 2.5s cooldown unloads 3-5 tabs in 10s (got %1)").arg(unloaded));
    expect(unloadedCount(recentTabs) == 0, QStringLiteral("no tab hidden under 2m 30s is unloaded"));
}

void testFreezeTabsUnloadOnlyAsLastResort()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "psi_discard = true\n"));
    Ravel::SleepDefaults defaults;
    defaults.today.unloadAfterMs = 4 * kHour;
    fx.mgr.setSleepDefaultsForTesting(defaults);
    fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) -> quint32 { return DiscardBlocker::None; }, [](int) { return true; });
    fx.mgr.psiMonitor().setCooldownMs(0);

    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const essential = fx.tabs.createTab(QStringLiteral("https://mail.example"), false);
    fx.tabs.setTabEssential(essential, true);
    int const today = fx.tabs.createTab(QStringLiteral("https://news.example"), false);
    int const dozer = fx.tabs.createTab(QStringLiteral("https://doze.example"), false);
    fx.tabs.setTabSleepLevel(dozer, QStringLiteral("doze"));
    int const awake = fx.tabs.createTab(QStringLiteral("https://awake.example"), false);
    fx.tabs.setTabSleepLevel(awake, QStringLiteral("always-awake"));
    fx.tabs.activateTab(active);
    int pid = 84001;
    for (int tid : { essential, today, dozer, awake }) {
        fx.mgr.freezer().associateTabWithPid(tid, pid++);
        fx.tabs.setTabLastActivatedMsForTesting(tid, fx.now - kHour);
    }
    fx.tabs.setTabLastActivatedMsForTesting(today, fx.now - 20 * kMin);
    fx.mgr.runLifecycleSweepNow(fx.now);
    expect(fx.tabs.tabLifecycleState(essential) == QStringLiteral("frozen") && fx.tabs.tabLifecycleState(today) == QStringLiteral("frozen")
            && fx.tabs.tabLifecycleState(dozer) == QStringLiteral("dozing") && fx.tabs.tabLifecycleState(awake) == QStringLiteral("awake"),
        QStringLiteral("setup: freeze, freeze, doze, awake"));

    expect(fx.mgr.selectPsiDiscardCandidate(/*allowFreezeLastResort=*/true) == today,
        QStringLiteral("even as a last resort, every Unload-after tab goes before a Freeze tab"));

    auto pulse = [&](double full, quint64 availablePercent) {
        fx.now += 31'000; // past the manager's 30 s gate
        fx.mgr.psiMonitor().setSampleProviderForTesting([=]() {
            return Ravel::PressureSample { .someAvg10 = 50.0, .fullAvg10 = full, .memAvailableBytes = availablePercent, .memTotalBytes = 100 };
        });
        fx.mgr.psiMonitor().simulateMemoryPressureForTesting(50.0);
    };
    pulse(1.0, 8); // short, not critical
    expect(fx.tabs.isTabUnloaded(today), QStringLiteral("short of memory: the Unload-after tab goes first"));
    pulse(1.0, 8);
    expect(!fx.tabs.isTabUnloaded(essential), QStringLiteral("short but not critical: a Freeze tab stays loaded"));
    pulse(12.0, 3); // high full pressure and < 5% available
    expect(fx.tabs.isTabUnloaded(essential), QStringLiteral("critical: the Freeze tab is unloaded as a last resort"));
    pulse(12.0, 3);
    pulse(12.0, 3);
    expect(!fx.tabs.isTabUnloaded(dozer) && !fx.tabs.isTabUnloaded(awake), QStringLiteral("Doze and Always awake never unload, even when critical"));
}

void testSessionRoundTripOfSleepLevels()
{
    RavelConfig cfg(false);
    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    int const a = tabs.createTab(QStringLiteral("https://a.example"), true);
    int const b = tabs.createTab(QStringLiteral("https://b.example"), false);
    int const plain = tabs.createTab(QStringLiteral("https://plain.example"), false);
    QString const group = tabs.createGroup(QStringLiteral("Reading"), false);
    int const c = tabs.createTabInGroup(group, QStringLiteral("https://c.example"), false);
    Q_UNUSED(c);

    expect(tabs.setTabSleepLevel(a, QStringLiteral("freeze")), QStringLiteral("set tab level freeze"));
    expect(tabs.setTabSleepLevel(b, QStringLiteral("unload"), QStringLiteral("45m")), QStringLiteral("set tab level unload 45m"));
    expect(!tabs.setTabSleepLevel(b, QStringLiteral("paused")), QStringLiteral("unknown level rejected"));
    expect(!tabs.setTabSleepLevel(b, QStringLiteral("unload"), QStringLiteral("9d")), QStringLiteral("unload time over 7 days rejected"));
    expect(tabs.tabSleepLevel(b) == QStringLiteral("unload") && tabs.tabSleepUnloadAfter(b) == QStringLiteral("45m"),
        QStringLiteral("a rejected change leaves the old level"));
    expect(tabs.setGroupSleepLevel(group, QStringLiteral("always-awake")), QStringLiteral("set folder level"));
    expect(tabs.setTabSleepLevel(plain, QStringLiteral("doze")) && tabs.setTabSleepLevel(plain, QString()) && tabs.tabSleepLevel(plain).isEmpty(),
        QStringLiteral("an empty level clears the tab's own level"));

    QJsonObject const json = tabs.serializeSessionToJson();
    TabManager restored;
    restored.setConfigForTesting(&cfg);
    expect(restored.restoreSessionFromJson(json), QStringLiteral("session restores"));
    QHash<QString, int> byUrl;
    QString restoredGroup;
    for (auto const& tab : restored.tabs()) {
        byUrl.insert(tab.url, tab.id);
        if (tab.url == QStringLiteral("https://c.example"))
            restoredGroup = tab.groupId;
    }
    int const ra = byUrl.value(QStringLiteral("https://a.example"), -1);
    int const rb = byUrl.value(QStringLiteral("https://b.example"), -1);
    int const rp = byUrl.value(QStringLiteral("https://plain.example"), -1);
    expect(ra >= 0 && restored.tabSleepLevel(ra) == QStringLiteral("freeze"), QStringLiteral("tab level survives a restart"));
    expect(rb >= 0 && restored.tabSleepLevel(rb) == QStringLiteral("unload") && restored.tabSleepUnloadAfter(rb) == QStringLiteral("45m"),
        QStringLiteral("tab unload time survives a restart"));
    expect(rp >= 0 && restored.tabSleepLevel(rp).isEmpty(), QStringLiteral("a tab without its own level restores without one"));
    expect(!restoredGroup.isEmpty() && restored.groupSleepLevel(restoredGroup) == QStringLiteral("always-awake"),
        QStringLiteral("folder level survives a restart"));
}

void testStaleScopeUnitsAreFoundSafely()
{
    pid_t shellPid = 0;
    int tabId = -1;
    expect(CgroupFreezer::parseScopeUnitName(QStringLiteral("ravel-tab-4242-17.scope"), shellPid, tabId) && shellPid == 4242 && tabId == 17,
        QStringLiteral("an older shell's per-tab scope unit names parse"));
    expect(CgroupFreezer::parseScopeUnitName(QStringLiteral("ravel-tab-process-4243-18.scope"), shellPid, tabId) && shellPid == 4243 && tabId == 18,
        QStringLiteral("per-process scope unit names parse"));
    for (char const* bad : { "ravel-tab-4242.scope", "ravel-tab-1-3.scope", "ravel-tab-x-3.scope", "app-ravel-tab-4242-1.scope", "ravel-tab-4242-1.service",
             "ravel-tab-process-4242.scope", "ravel-tab-process-1-3.scope", "ravel-tab-processes-4242-1.scope" })
        expect(!CgroupFreezer::parseScopeUnitName(QString::fromLatin1(bad), shellPid, tabId), QStringLiteral("reject unit name %1").arg(QString::fromLatin1(bad)));
    expect(!CgroupFreezer::parseCgroupEventsPopulated("populated 0\nfrozen 0\n") && CgroupFreezer::parseCgroupEventsPopulated("populated 1\nfrozen 1\n"),
        QStringLiteral("cgroup.events populated parses"));

    expect(!CgroupFreezer::isNestedPidNamespace("Name:\tx\nNSpid:\t4242\n")
            && CgroupFreezer::isNestedPidNamespace("Name:\tx\nNSpid:\t4242\t7\n")
            && CgroupFreezer::isNestedPidNamespace("Name:\tx\n"),
        QStringLiteral("NSpid: one field is the host namespace; two, or none at all, is not"));
    expect(CgroupFreezer::looksLikeRavelShellComm("ravel-shell\n") && CgroupFreezer::looksLikeRavelShellComm(".ravel-shell-wr")
            && !CgroupFreezer::looksLikeRavelShellComm("ravel") && !CgroupFreezer::looksLikeRavelShellComm("bash"),
        QStringLiteral("Ravel shell names"));
    expect(CgroupFreezer::looksLikeLadybirdHelperComm(".ladybird-rende\n") && CgroupFreezer::looksLikeLadybirdHelperComm("ladybird-net")
            && CgroupFreezer::looksLikeLadybirdHelperComm("WebContent") && !CgroupFreezer::looksLikeLadybirdHelperComm("sleep")
            && !CgroupFreezer::looksLikeLadybirdHelperComm("ladybird"),
        QStringLiteral("Ladybird helper names"));

    QTemporaryDir slice;
    QTemporaryDir proc;
    auto makeProc = [&](pid_t pid, QByteArray const& comm, pid_t ppid) {
        QString const dir = proc.path() + QLatin1Char('/') + QString::number(pid);
        QDir().mkpath(dir);
        writeFileBytes(dir + QStringLiteral("/comm"), comm + "\n");
        writeFileBytes(dir + QStringLiteral("/stat"), QByteArray::number(pid) + " (" + comm + ") S " + QByteArray::number(ppid) + " 1 1 0 -1\n");
    };
    auto makeScope = [&](QString const& root, QString const& name, bool populated, bool frozen, QByteArray const& procs = {}) {
        QDir(root).mkpath(name);
        QString const dir = root + QLatin1Char('/') + name;
        writeFileBytes(dir + QStringLiteral("/cgroup.events"),
            QByteArray("populated ") + (populated ? "1" : "0") + "\nfrozen " + (frozen ? "1" : "0") + "\n");
        writeFileBytes(dir + QStringLiteral("/cgroup.freeze"), frozen ? QByteArray("1\n") : QByteArray("0\n"));
        if (!procs.isNull())
            writeFileBytes(dir + QStringLiteral("/cgroup.procs"), procs);
    };
    makeProc(4001, ".ladybird-rende", 1); // orphaned renderer, re-parented to init
    makeProc(4003, "systemd", 1);
    makeProc(4002, ".ladybird-net-w", 4003); // orphaned helper, re-parented to the user's systemd
    makeProc(4011, "ravel-shell", 1);
    makeProc(4010, "ladybird-render", 4011); // its shell is alive
    makeProc(4021, ".ravel-shell-wr", 1);
    makeProc(4020, "ladybird-render", 4021);
    makeProc(4022, "ladybird-image", 4020); // its grandparent is a live shell
    makeProc(4030, "bash", 1); // not a Ladybird helper
    makeProc(4050, "ladybird-render", 1000); // a child of this shell
    makeProc(4061, "ravel-shell", 1);
    makeProc(4060, "ladybird-render", 4061); // its shell is dead (a zombie we may still see)
    makeScope(slice.path(), QStringLiteral("ravel-tab-1000-1.scope"), true, true, "4050\n"); // this shell
    makeScope(slice.path(), QStringLiteral("ravel-tab-2000-4.scope"), true, true, "4001\n"); // another running shell (the user's browser)
    makeScope(slice.path(), QStringLiteral("ravel-tab-3000-7.scope"), false, false, ""); // dead shell, empty
    makeScope(slice.path(), QStringLiteral("ravel-tab-3000-8.scope"), true, true, "4001\n"); // dead shell, frozen renderer left
    makeScope(slice.path(), QStringLiteral("ravel-tab-3001-2.scope"), true, false, "4002\n4001\n"); // dead shell, awake helpers left
    makeScope(slice.path(), QStringLiteral("ravel-tab-3004-1.scope"), true, true, "0\n"); // a process outside our PID namespace
    makeScope(slice.path(), QStringLiteral("ravel-tab-3005-1.scope"), true, true, "4010\n"); // "dead" name, live ravel-shell parent
    makeScope(slice.path(), QStringLiteral("ravel-tab-3006-1.scope"), true, true, "4022\n"); // live shell up the chain
    makeScope(slice.path(), QStringLiteral("ravel-tab-3007-1.scope"), true, false, "4030\n"); // not a Ladybird helper
    makeScope(slice.path(), QStringLiteral("ravel-tab-3008-1.scope"), true, true); // populated, cgroup.procs unreadable
    makeScope(slice.path(), QStringLiteral("ravel-tab-3009-1.scope"), true, true, "4050\n"); // "dead" name, child of this shell
    makeScope(slice.path(), QStringLiteral("ravel-tab-3010-1.scope"), true, true, "4777\n"); // process gone from /proc
    makeScope(slice.path(), QStringLiteral("ravel-tab-3011-1.scope"), true, true, "4060\n"); // shell process exists but is dead
    makeScope(slice.path(), QStringLiteral("app-something.scope"), true, false); // not ours
    QDir(slice.path()).mkpath(QStringLiteral("ravel-tab-3002-1.scope")); // not a cgroup (no cgroup.events)
    QTemporaryDir elsewhere;
    makeScope(elsewhere.path(), QStringLiteral("target"), true, true, "4001\n");
    QFile::link(elsewhere.path() + QStringLiteral("/target"), slice.path() + QStringLiteral("/ravel-tab-3003-1.scope")); // a symlink out of the slice
    QSet<pid_t> const alive { 1000, 2000, 4003, 4011, 4021, 4001, 4002, 4010, 4020, 4022, 4030, 4050, 4060 };
    auto isAlive = [&](pid_t pid) { return alive.contains(pid); };
    auto const found = CgroupFreezer::crashedShellScopes(slice.path(), 1000, ::getuid(), isAlive, proc.path());
    QStringList names;
    for (auto const& scope : found)
        names.append(scope.name + (scope.populated ? QStringLiteral("+procs") : QString()) + (scope.frozen ? QStringLiteral("+frozen") : QString()));
    expect(names == QStringList { QStringLiteral("ravel-tab-3000-7.scope"), QStringLiteral("ravel-tab-3000-8.scope+procs+frozen"), QStringLiteral("ravel-tab-3001-2.scope+procs"), QStringLiteral("ravel-tab-3011-1.scope+procs+frozen") },
        QStringLiteral("only proven orphans of shells that are gone are listed (got %1)").arg(names.join(QLatin1Char(','))));
    expect(CgroupFreezer::crashedShellScopes(slice.path(), 1000, ::getuid() + 1, isAlive, proc.path()).isEmpty(),
        QStringLiteral("scopes owned by another user are never listed"));
}

void testCrashedShellScopesAreThawedThenStopped()
{
    // RAV-48 #8: a crashed shell's frozen tabs can never be woken again. At start-up their scopes
    // are thawed, then stopped, so what is left inside exits.
    QTemporaryDir root;
    QTemporaryDir proc;
    CgroupFreezer freezer;
    freezer.setFakeCgroupRootForTesting(root.path());
    QString const slice = QDir(root.path()).canonicalPath() + QStringLiteral("/app.slice");
    auto makeProc = [&](pid_t pid, QByteArray const& comm, pid_t ppid) {
        QString const dir = proc.path() + QLatin1Char('/') + QString::number(pid);
        QDir().mkpath(dir);
        writeFileBytes(dir + QStringLiteral("/comm"), comm + "\n");
        writeFileBytes(dir + QStringLiteral("/stat"), QByteArray::number(pid) + " (" + comm + ") S " + QByteArray::number(ppid) + " 1 1 0 -1\n");
    };
    QDir().mkpath(proc.path() + QStringLiteral("/self"));
    writeFileBytes(proc.path() + QStringLiteral("/self/status"), "Name:\travel-shell\nNSpid:\t" + QByteArray::number(::getpid()) + "\n");
    makeProc(5001, ".ladybird-rende", 1);
    makeProc(5002, ".ladybird-net-w", 1);
    makeProc(5003, ".ladybird-rende", 1);
    auto makeScope = [&](QString const& name, bool populated, bool frozen, QByteArray const& procs) {
        QDir(slice).mkpath(name);
        writeFileBytes(slice + QLatin1Char('/') + name + QStringLiteral("/cgroup.events"),
            QByteArray("populated ") + (populated ? "1" : "0") + "\nfrozen " + (frozen ? "1" : "0") + "\n");
        writeFileBytes(slice + QLatin1Char('/') + name + QStringLiteral("/cgroup.freeze"), frozen ? QByteArray("1") : QByteArray("0"));
        writeFileBytes(slice + QLatin1Char('/') + name + QStringLiteral("/cgroup.procs"), procs);
    };
    auto freezeOf = [&](QString const& name) {
        QFile f(slice + QLatin1Char('/') + name + QStringLiteral("/cgroup.freeze"));
        return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray("?");
    };
    QString const own = CgroupFreezer::expectedScopeName(::getpid(), 3);
    makeScope(own, true, true, "5003\n");
    makeScope(QStringLiteral("ravel-tab-2000-4.scope"), true, true, "5003\n"); // the user's running browser
    makeScope(QStringLiteral("ravel-tab-3000-8.scope"), true, true, "5001\n"); // crashed shell, frozen tab
    makeScope(QStringLiteral("ravel-tab-3000-9.scope"), true, false, "5002\n"); // crashed shell, awake tab
    makeScope(QStringLiteral("ravel-tab-3000-10.scope"), false, false, ""); // crashed shell, empty
    QSet<pid_t> const alive { ::getpid(), 2000, 5001, 5002, 5003 };
    QStringList stopOrder;
    QHash<QString, QByteArray> freezeWhenStopped;
    freezer.setCrashedScopeHooksForTesting([&](pid_t pid) { return alive.contains(pid); },
        [&](QString const& name) {
            stopOrder.append(name);
            freezeWhenStopped.insert(name, freezeOf(name));
        },
        proc.path());

    // In a nested PID namespace (bwrap --unshare-pid, Flatpak) nothing is judged, let alone stopped.
    writeFileBytes(proc.path() + QStringLiteral("/self/status"), "Name:\travel-shell\nNSpid:\t" + QByteArray::number(::getpid()) + "\t2\n");
    expect(freezer.cleanUpCrashedShellScopes().isEmpty() && stopOrder.isEmpty() && freezeOf(QStringLiteral("ravel-tab-3000-8.scope")) == "1",
        QStringLiteral("no clean-up from inside a nested PID namespace"));
    writeFileBytes(proc.path() + QStringLiteral("/self/status"), "Name:\travel-shell\nNSpid:\t" + QByteArray::number(::getpid()) + "\n");

    freezer.cleanUpCrashedShellScopesOnce();
    QStringList sorted = stopOrder;
    sorted.sort();
    expect(sorted == QStringList { QStringLiteral("ravel-tab-3000-10.scope"), QStringLiteral("ravel-tab-3000-8.scope"), QStringLiteral("ravel-tab-3000-9.scope") },
        QStringLiteral("every scope of the crashed shell is stopped, empty or not (got %1)").arg(stopOrder.join(QLatin1Char(','))));
    expect(freezeWhenStopped.value(QStringLiteral("ravel-tab-3000-8.scope")) == "0",
        QStringLiteral("a frozen scope is thawed before it is stopped"));
    expect(freezeOf(own) == "1" && freezeOf(QStringLiteral("ravel-tab-2000-4.scope")) == "1",
        QStringLiteral("this shell's and other running shells' scopes are never thawed or stopped"));

    stopOrder.clear();
    freezer.cleanUpCrashedShellScopesOnce();
    expect(stopOrder.isEmpty(), QStringLiteral("the start-up clean-up runs once"));
}

void testEarlyPlacementFollowsLifecycleSwitch()
{
    // Review: [lifecycle] enabled = false means Ravel leaves the processes alone, so renderers stay
    // in the shell's own cgroup. Hot reload turns placement on and off again.
    LifecycleFixture fx(QStringLiteral("[lifecycle]\nenabled = false\n"), /*fakeCgroupTree=*/true);
    auto& fz = fx.mgr.freezer();
    expect(!fz.earlyPlacementEnabled(), QStringLiteral("lifecycle off: no early placement"));
    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const hidden = fx.tabs.createTab(QStringLiteral("https://hidden.example"), false);
    fx.tabs.activateTab(active);
    fz.associateTabWithPid(active, 95001);
    fz.associateTabWithPid(hidden, 95002);
    fx.sweep();
    expect(!fz.isPidPlaced(95001) && !fz.isPidPlaced(95002),
        QStringLiteral("with the lifecycle off, no renderer leaves the shell's cgroup"));

    fx.cfg.loadFromTomlStrings(QStringLiteral("[lifecycle]\nenabled = true\n"));
    expect(fz.earlyPlacementEnabled() && fz.isPidPlaced(95001) && fz.isPidPlaced(95002),
        QStringLiteral("turning it on (hot reload) places them"));

    fx.cfg.loadFromTomlStrings(QStringLiteral("[lifecycle]\nenabled = false\n"));
    int const later = fx.tabs.createTab(QStringLiteral("https://later.example"), false);
    fx.tabs.activateTab(active);
    fz.associateTabWithPid(later, 95003);
    fx.sweep();
    expect(!fz.earlyPlacementEnabled() && !fz.isPidPlaced(95003),
        QStringLiteral("turning it off again (hot reload) stops placing new renderers"));
    expect(!fz.isPidFreezeRequested(95002) && fz.appliedCpuWeight(hidden) == CgroupFreezer::kDefaultCpuWeight,
        QStringLiteral("ones already placed stay put, awake, at the default CPU weight"));
}

void testQueuedReclaimIsSkippedWhenTheTabWakes()
{
    QTemporaryDir root;
    CgroupFreezer freezer;
    freezer.setFakeCgroupRootForTesting(root.path());
    freezer.setTabPids(1, { 96001 }, 96001);
    freezer.setTabPids(2, { 96002 }, 96002);
    freezer.setTabFreezeEligible(1, true);
    freezer.setTabFreezeEligible(2, true);
    std::mutex mutex;
    QStringList written;
    freezer.setReclaimWriterForTesting([&](QString const& path, QByteArray const&) {
        QThread::msleep(200); // keeps the one worker busy so the next job waits in the queue
        std::lock_guard<std::mutex> lock(mutex);
        written.append(path);
        return true;
    });
    QString const dir1 = freezer.cgroupDirForTab(1);
    QString const dir2 = freezer.cgroupDirForTab(2);
    bool done1 = false;
    bool ok1 = true;
    expect(freezer.startReclaim(2, 1 << 20) && freezer.startReclaim(1, 1 << 20, [&](bool ok) { done1 = true; ok1 = ok; }),
        QStringLiteral("two reclaims queued"));
    freezer.setTabVisible(1, true); // the user opens tab 1 while its reclaim still waits
    freezer.waitForReclaimsForTesting();
    std::lock_guard<std::mutex> lock(mutex);
    expect(written == QStringList { dir2 + QStringLiteral("/memory.reclaim") } && done1 && !ok1,
        QStringLiteral("a queued reclaim is skipped once its tab wakes (written: %1)").arg(written.join(QLatin1Char(','))));
}

// RAV-48 step 3: smart resume, schema v2.
void testSmartResumeSnapshotV2()
{
    QJsonArray media;
    auto addMedia = [&](QString const& tag, int index, QString const& src, double time, double duration, bool paused, double rate, double volume, bool muted) {
        QJsonObject o;
        o.insert(QStringLiteral("tag"), tag);
        o.insert(QStringLiteral("index"), index);
        o.insert(QStringLiteral("src"), src);
        o.insert(QStringLiteral("time"), time);
        o.insert(QStringLiteral("duration"), duration);
        o.insert(QStringLiteral("paused"), paused);
        o.insert(QStringLiteral("rate"), rate);
        o.insert(QStringLiteral("volume"), volume);
        o.insert(QStringLiteral("muted"), muted);
        media.append(o);
    };
    addMedia(QStringLiteral("audio"), 0, QStringLiteral("https://cdn.example/jingle.mp3?sig=SECRET-SIG"), 4.5, 30.0, true, 1.0, 1.0, false);
    addMedia(QStringLiteral("video"), 1, QStringLiteral("https://cdn.example/talk.webm?sig=SECRET-SIG"), 83.25, 100.0, false, 1.5, 0.4, true);
    addMedia(QStringLiteral("video"), 2, QString(), std::nan(""), 0.0, true, 99.0, 7.0, false);
    addMedia(QStringLiteral("iframe"), 3, QString(), 10.0, 0.0, true, 1.0, 1.0, false);

    QJsonArray fields;
    QJsonObject note;
    note.insert(QStringLiteral("tag"), QStringLiteral("textarea"));
    note.insert(QStringLiteral("id"), QStringLiteral("note"));
    note.insert(QStringLiteral("value"), QStringLiteral("typed-note-text"));
    fields.append(note);
    QJsonObject pw;
    pw.insert(QStringLiteral("tag"), QStringLiteral("input"));
    pw.insert(QStringLiteral("type"), QStringLiteral("password"));
    pw.insert(QStringLiteral("id"), QStringLiteral("pw"));
    pw.insert(QStringLiteral("value"), QStringLiteral("hunter2"));
    fields.append(pw);

    QJsonObject root;
    root.insert(QStringLiteral("v"), 2);
    root.insert(QStringLiteral("scrollX"), 0);
    root.insert(QStringLiteral("scrollY"), 2400);
    root.insert(QStringLiteral("fields"), fields);
    root.insert(QStringLiteral("media"), media);
    root.insert(QStringLiteral("filesPending"), true);

    QString const url = QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=10s");
    DiscardSnapshot const snap = DiscardSnapshot::fromCapturedJson(
        QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)), url);
    expect(snap.valid && snap.scrollY == 2400.0, QStringLiteral("v2 snapshot parses with scroll"));
    expect(snap.filesPending, QStringLiteral("files waiting to be uploaded are reported"));
    expect(snap.media.size() == 3, QStringLiteral("video and audio entries kept, other tags dropped (got %1)").arg(snap.media.size()));
    expect(snap.fields.size() == 1 && snap.fields.at(0).id == QStringLiteral("note"), QStringLiteral("password field never in the snapshot"));
    if (snap.media.size() == 3) {
        auto const& v = snap.media.at(1);
        expect(v.tag == QStringLiteral("video") && v.index == 1 && v.currentTime == 83.25 && !v.paused
                && v.playbackRate == 1.5 && v.volume == 0.4 && v.muted,
            QStringLiteral("video entry keeps time, rate, volume and muted"));
        auto const& bad = snap.media.at(2);
        expect(bad.currentTime == 0.0 && bad.playbackRate == 1.0 && bad.volume == 1.0,
            QStringLiteral("NaN time and out-of-range rate/volume are sanitized"));
    }
    expect(snap.primaryMediaSeconds() == 83.25, QStringLiteral("the first video wins over earlier audio"));
    expect(snap.resumeUrl() == QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=83s"),
        QStringLiteral("YouTube resume URL replaces t (got %1)").arg(snap.resumeUrl()));

    QString const restoreJs = DiscardSnapshot::buildRestoreScript(snap);
    expect(restoreJs.contains(QStringLiteral("83.25")) && restoreJs.contains(QStringLiteral("typed-note-text"))
            && !restoreJs.contains(QStringLiteral("hunter2")),
        QStringLiteral("restore script carries media time and safe text, never the password"));
    expect(restoreJs.contains(QStringLiteral("pause()")) && restoreJs.contains(QStringLiteral("loadedmetadata")),
        QStringLiteral("restore script pauses and waits for metadata"));
    QString const captureJs = DiscardSnapshot::buildCaptureScript();
    expect(captureJs.contains(QStringLiteral("video, audio")) && captureJs.contains(QStringLiteral("filesPending"))
            && captureJs.contains(QStringLiteral("input[type=file]")),
        QStringLiteral("capture script reads media and pending files"));

    // On disk: scroll and media positions only.
    QJsonObject const resume = snap.toResumeJson();
    QByteArray const resumeBytes = QJsonDocument(resume).toJson(QJsonDocument::Compact);
    expect(resume.value(QStringLiteral("v")).toInt() == 2 && resume.value(QStringLiteral("scrollY")).toDouble() == 2400.0,
        QStringLiteral("resume JSON is schema v2 with scroll"));
    expect(!resumeBytes.contains("typed-note-text") && !resumeBytes.contains("hunter2") && !resumeBytes.contains("SECRET-SIG")
            && !resumeBytes.contains("fields") && !resumeBytes.contains("src"),
        QStringLiteral("resume JSON never holds form text or media URLs (%1)").arg(QString::fromUtf8(resumeBytes)));
    expect(resume.value(QStringLiteral("media")).toArray().size() == 2,
        QStringLiteral("media under a second aren't saved"));

    DiscardSnapshot const back = DiscardSnapshot::fromResumeJson(resume, url);
    expect(back.valid && back.fromDisk && back.scrollY == 2400.0 && back.fields.isEmpty() && back.primaryMediaSeconds() == 83.25,
        QStringLiteral("resume JSON round-trips"));
    if (back.media.size() == 2) {
        expect(back.media.at(1).playbackRate == 1.5 && back.media.at(1).volume == 0.4 && back.media.at(1).muted && back.media.at(1).src.isEmpty(),
            QStringLiteral("round-tripped video keeps rate/volume/muted and no URL"));
    } else {
        expect(false, QStringLiteral("round-tripped media count (got %1)").arg(back.media.size()));
    }
    QJsonObject wrongVersion = resume;
    wrongVersion.insert(QStringLiteral("v"), 3);
    expect(!DiscardSnapshot::fromResumeJson(wrongVersion, url).valid, QStringLiteral("another schema version is ignored"));
    DiscardSnapshot nothing;
    nothing.valid = true;
    nothing.url = url;
    expect(nothing.toResumeJson().isEmpty() && !nothing.hasResumePoint(), QStringLiteral("no scroll and no media: nothing saved"));
}

void testResumeTimeUrls()
{
    auto check = [](QString const& in, double secs, QString const& want) {
        QString const got = DiscardSnapshot::urlWithResumeTime(in, secs);
        expect(got == want, QStringLiteral("time URL for %1 @%2: got %3, want %4").arg(in).arg(secs).arg(got, want));
    };
    check(QStringLiteral("https://www.youtube.com/watch?v=abc123"), 761.9, QStringLiteral("https://www.youtube.com/watch?v=abc123&t=761s"));
    check(QStringLiteral("https://m.youtube.com/watch?v=abc&start=5&t=9"), 83, QStringLiteral("https://m.youtube.com/watch?v=abc&t=83s"));
    check(QStringLiteral("https://music.youtube.com/watch?v=abc&list=L1"), 83, QStringLiteral("https://music.youtube.com/watch?v=abc&list=L1&t=83s"));
    check(QStringLiteral("https://youtu.be/abc123"), 83, QStringLiteral("https://youtu.be/abc123?t=83"));
    check(QStringLiteral("https://vimeo.com/76979871"), 83, QStringLiteral("https://vimeo.com/76979871#t=83s"));
    check(QStringLiteral("https://player.vimeo.com/video/76979871#t=5s"), 83, QStringLiteral("https://player.vimeo.com/video/76979871#t=83s"));
    check(QStringLiteral("https://www.twitch.tv/videos/123456789"), 3723, QStringLiteral("https://www.twitch.tv/videos/123456789?t=1h2m3s"));
    check(QStringLiteral("https://www.twitch.tv/videos/123456789?t=5s"), 83, QStringLiteral("https://www.twitch.tv/videos/123456789?t=1m23s"));
    check(QStringLiteral("https://www.twitch.tv/videos/1"), 7, QStringLiteral("https://www.twitch.tv/videos/1?t=7s"));
    // Unchanged: other sites, live channels, the YouTube home page, under a second.
    check(QStringLiteral("https://www.twitch.tv/somechannel"), 83, QStringLiteral("https://www.twitch.tv/somechannel"));
    check(QStringLiteral("https://www.youtube.com/"), 83, QStringLiteral("https://www.youtube.com/"));
    check(QStringLiteral("https://example.com/watch?v=abc"), 83, QStringLiteral("https://example.com/watch?v=abc"));
    check(QStringLiteral("https://notyoutube.com/watch?v=abc"), 83, QStringLiteral("https://notyoutube.com/watch?v=abc"));
    check(QStringLiteral("https://www.youtube.com/watch?v=abc"), 0.6, QStringLiteral("https://www.youtube.com/watch?v=abc"));
    check(QStringLiteral("https://www.youtube.com/watch?v=abc"), std::nan(""), QStringLiteral("https://www.youtube.com/watch?v=abc"));
}

// Review of RAV-48 step 3: a tab in a sandboxed (private) Space never writes a resume point.
void testSandboxedSpaceSavesNoResumePoint()
{
    RavelConfig cfg(false);
    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    tabs.createTab(QStringLiteral("https://active.example"), true);
    QString const ws = tabs.createWorkspace(QStringLiteral("Private"), QStringLiteral("P"), QColor(QStringLiteral("#F7768E")));
    cfg.setSpaceLoginsMode(ws, QStringLiteral("sandboxed"));
    expect(!ws.isEmpty() && tabs.isWorkspaceSandboxed(ws), QStringLiteral("the Space is sandboxed"));
    QString const url = QStringLiteral("https://www.youtube.com/watch?v=private42");
    int const tab = tabs.createTabInWorkspace(ws, url, false);
    DiscardSnapshot snap;
    snap.url = url;
    snap.valid = true;
    snap.scrollY = 1800.0;
    Ravel::CapturedMedia m;
    m.tag = QStringLiteral("video");
    m.index = 0;
    m.currentTime = 312.0;
    snap.media.append(m);
    expect(tabs.discardTabWithSnapshot(tab, snap), QStringLiteral("the private tab unloads with a snapshot"));
    // Look at the saved fields themselves, not the raw text: the text also holds timestamps and
    // ids, and any of them can contain the digits 312 (RAV-58 bug 3: epoch ...399312 failed this).
    // No object anywhere may carry a "resume" key (or the string "resume"), and no number anywhere
    // may be the media position (312 s) or the scroll offset (1800) of the snapshot.
    QStringList leaks;
    std::function<void(QJsonValue const&, QString const&)> walk = [&](QJsonValue const& v, QString const& at) {
        if (v.isObject()) {
            QJsonObject const o = v.toObject();
            for (auto it = o.begin(); it != o.end(); ++it) {
                if (it.key() == QStringLiteral("resume"))
                    leaks.append(at + QStringLiteral(".resume"));
                walk(it.value(), at + QLatin1Char('.') + it.key());
            }
        } else if (v.isArray()) {
            QJsonArray const a = v.toArray();
            for (qsizetype i = 0; i < a.size(); ++i)
                walk(a.at(i), at + QStringLiteral("[%1]").arg(i));
        } else if (v.isDouble() && (v.toDouble() == 312.0 || v.toDouble() == 1800.0)) {
            leaks.append(at + QStringLiteral(" = ") + QString::number(v.toDouble()));
        } else if (v.isString() && v.toString() == QStringLiteral("resume")) {
            leaks.append(at + QStringLiteral(" = \"resume\""));
        }
    };
    walk(QJsonValue(tabs.serializeSessionToJson()), QStringLiteral("session"));
    expect(leaks.isEmpty(),
        QStringLiteral("a tab in a sandboxed Space saves no resume point in session.json")
            + (leaks.isEmpty() ? QString() : QStringLiteral(" (found ") + leaks.join(QStringLiteral(", ")) + QLatin1Char(')')));

    // Switching across the sandboxed -> shared boundary clears the private snapshot.
    cfg.setSpaceLoginsMode(ws, QStringLiteral("shared"));
    leaks.clear();
    walk(QJsonValue(tabs.serializeSessionToJson()), QStringLiteral("session"));
    expect(!tabs.isWorkspaceSandboxed(ws) && leaks.isEmpty(),
        QStringLiteral("switching a Space from sandboxed to shared clears the private resume snapshot")
            + (leaks.isEmpty() ? QString() : QStringLiteral(" (found ") + leaks.join(QStringLiteral(", ")) + QLatin1Char(')')));

    // Control: reloading and re-discarding the same tab in a shared Space does save its resume point, and the walk finds it.
    tabs.setTabLoaded(tab, true);
    expect(tabs.discardTabWithSnapshot(tab, snap), QStringLiteral("control: re-discard in shared Space saves snapshot"));
    leaks.clear();
    walk(QJsonValue(tabs.serializeSessionToJson()), QStringLiteral("session"));
    bool const foundResume = std::any_of(leaks.cbegin(), leaks.cend(), [](QString const& l) { return l.endsWith(QStringLiteral(".resume")); });
    bool const foundTime = std::any_of(leaks.cbegin(), leaks.cend(), [](QString const& l) { return l.endsWith(QStringLiteral(" = 312")); });
    expect(!tabs.isWorkspaceSandboxed(ws) && foundResume && foundTime,
        QStringLiteral("control: the same tab in a shared Space saves a resume point the check above would catch (found ")
            + leaks.join(QStringLiteral(", ")) + QLatin1Char(')'));
}

// Review of RAV-48 step 3: one-time codes, PINs, card and bank fields are never captured, and
// restoring a field never sends its form.
void testSensitiveFieldsAndRestoreGuard()
{
    for (QString const& name : { QStringLiteral("otp"), QStringLiteral("otp_code"), QStringLiteral("otpCode"), QStringLiteral("totp"),
             QStringLiteral("user_pin"), QStringLiteral("userPin"), QStringLiteral("pin"), QStringLiteral("cvc"),
             QStringLiteral("card_csc"), QStringLiteral("iban"), QStringLiteral("verification_code"), QStringLiteral("verificationCode"),
             QStringLiteral("security-code"), QStringLiteral("mfa-code"), QStringLiteral("2fa"), QStringLiteral("g-recaptcha-response") }) {
        expect(DiscardSnapshot::isSensitiveField(QStringLiteral("text"), QString(), name, QString()),
            QStringLiteral("field named %1 is sensitive").arg(name));
    }
    for (QString const& name : { QStringLiteral("shipping"), QStringLiteral("footprint"), QStringLiteral("spinner"),
             QStringLiteral("opinion"), QStringLiteral("note"), QStringLiteral("pick"), QStringLiteral("comment") }) {
        expect(!DiscardSnapshot::isSensitiveField(QStringLiteral("text"), QString(), name, QString()),
            QStringLiteral("field named %1 is ordinary").arg(name));
    }
    QString const capture = DiscardSnapshot::buildCaptureScript();
    expect(!capture.contains(QStringLiteral("__RAVEL_SENSITIVE_RE__")) && capture.contains(QStringLiteral("otp|pin|csc"))
            && capture.contains(QStringLiteral("inputmode")),
        QStringLiteral("the capture script uses the same sensitive pattern and skips short numeric code boxes"));

    DiscardSnapshot snap;
    snap.valid = true;
    Ravel::CapturedFormField f;
    f.tag = QStringLiteral("select");
    f.id = QStringLiteral("sort");
    f.value = QStringLiteral("__RAVEL_SENSITIVE_RE__ price");
    snap.fields.append(f);
    QString const restore = DiscardSnapshot::buildRestoreScript(snap);
    expect(restore.contains(QStringLiteral("HTMLFormElement.prototype")) && restore.contains(QStringLiteral("if (!changed) continue;"))
            && restore.contains(QStringLiteral("addEventListener('submit'")),
        QStringLiteral("the restore script announces only changed fields and holds form submission meanwhile"));
    expect(restore.contains(QStringLiteral("__RAVEL_SENSITIVE_RE__ price")),
        QStringLiteral("page data in the restore payload is never rewritten"));
}

void testResumePointSurvivesSessionRestart()
{
    RavelConfig cfg(false);
    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
    QString const videoUrl = QStringLiteral("https://www.youtube.com/watch?v=abc123");
    int const video = tabs.createTab(videoUrl, false);
    Q_UNUSED(active);

    DiscardSnapshot snap;
    snap.url = videoUrl;
    snap.valid = true;
    snap.scrollY = 2400.0;
    Ravel::CapturedMedia m;
    m.tag = QStringLiteral("video");
    m.index = 0;
    m.src = QStringLiteral("blob:https://www.youtube.com/0000-SECRET");
    m.currentTime = 761.4;
    snap.media.append(m);
    Ravel::CapturedFormField f;
    f.tag = QStringLiteral("textarea");
    f.id = QStringLiteral("comment");
    f.value = QStringLiteral("half-written comment");
    snap.fields.append(f);
    expect(tabs.discardTabWithSnapshot(video, snap), QStringLiteral("video tab unloads with a snapshot"));
    auto const* unloaded = tabs.tabById(video);
    expect(unloaded && unloaded->initialUrl == QStringLiteral("https://www.youtube.com/watch?v=abc123&t=761s"),
        QStringLiteral("without upstream history the tab reloads with the time URL (got %1)").arg(unloaded ? unloaded->initialUrl : QString()));

    QJsonObject const json = tabs.serializeSessionToJson();
    QByteArray const bytes = QJsonDocument(json).toJson(QJsonDocument::Compact);
    expect(!bytes.contains("half-written comment") && !bytes.contains("SECRET"),
        QStringLiteral("session.json has no form text and no media URL"));

    TabManager restored;
    restored.setConfigForTesting(&cfg);
    expect(restored.restoreSessionFromJson(json), QStringLiteral("session restores"));
    Ravel::TabEntry const* rt = nullptr;
    for (auto const& tab : restored.tabs()) {
        if (tab.url == videoUrl)
            rt = &tab;
    }
    expect(rt && rt->discardSnapshot.has_value() && rt->discardSnapshot->fromDisk
            && rt->discardSnapshot->scrollY == 2400.0 && rt->discardSnapshot->primaryMediaSeconds() > 761.0
            && rt->discardSnapshot->fields.isEmpty(),
        QStringLiteral("video and scroll position come back after a restart, form text doesn't"));
    expect(rt && rt->initialUrl == QStringLiteral("https://www.youtube.com/watch?v=abc123&t=761s") && rt->url == videoUrl,
        QStringLiteral("a restored video tab loads at its time URL; its saved URL is unchanged"));

    // A second restart before the tab is ever opened keeps the resume point.
    QJsonObject const json2 = restored.serializeSessionToJson();
    expect(QJsonDocument(json2).toJson(QJsonDocument::Compact).contains("\"resume\""),
        QStringLiteral("a resume point not used yet survives another restart"));

    // Once the tab is loaded again, it saves no resume point.
    restored.activateTab(rt ? rt->id : -1);
    QJsonObject const json3 = restored.serializeSessionToJson();
    expect(!QJsonDocument(json3).toJson(QJsonDocument::Compact).contains("\"resume\""),
        QStringLiteral("a loaded tab has no resume point in session.json"));
}

// ---- RAV-48 step 4: menu / meter words and the honest memory sampler ----

void testSleepWordsAndMeterTable()
{
    using Ravel::SleepLevel;
    using Ravel::SleepSource;
    using Ravel::SleepMeterFacts;
    expect(SleepPolicy::levelShort(SleepLevel::Unload, 30 * kMin) == QStringLiteral("Unload 30m")
            && SleepPolicy::levelShort(SleepLevel::Unload, 2 * kHour) == QStringLiteral("Unload 2h")
            && SleepPolicy::levelShort(SleepLevel::Freeze, 0) == QStringLiteral("Freeze")
            && SleepPolicy::levelShort(SleepLevel::AlwaysAwake, 0) == QStringLiteral("Always awake"),
        QStringLiteral("short level words"));
    expect(SleepPolicy::levelLong(SleepLevel::Unload, 30 * kMin) == QStringLiteral("Unload after 30 min")
            && SleepPolicy::levelLong(SleepLevel::Doze, 0) == QStringLiteral("Doze when hidden")
            && SleepPolicy::levelLong(SleepLevel::AlwaysAwake, 0) == QStringLiteral("Never sleeps"),
        QStringLiteral("long level words: %1").arg(SleepPolicy::levelLong(SleepLevel::Unload, 30 * kMin)));
    expect(SleepPolicy::sourceLabel(SleepSource::Folder, QStringLiteral("Work")) == QStringLiteral("Work folder")
            && SleepPolicy::sourceLabel(SleepSource::Global) == QStringLiteral("Ravel default")
            && SleepPolicy::sourceLabel(SleepSource::Tab) == QStringLiteral("this tab"),
        QStringLiteral("source words"));
    expect(SleepPolicy::stateWord(QStringLiteral("frozen")) == QStringLiteral("Frozen")
            && SleepPolicy::stateWord(QStringLiteral("dozing")) == QStringLiteral("Dozing")
            && SleepPolicy::stateWord(QStringLiteral("unloaded")) == QStringLiteral("Unloaded"),
        QStringLiteral("state words"));
    expect(SleepPolicy::formatRemaining(80 * 1000) == QStringLiteral("1 min")
            && SleepPolicy::formatRemaining(2 * kMin) == QStringLiteral("2 min")
            && SleepPolicy::formatRemaining(kHour + 12 * kMin) == QStringLiteral("1 h 12 m"),
        QStringLiteral("remaining time rounds to whole minutes: '%1' '%2' '%3'")
            .arg(SleepPolicy::formatRemaining(80 * 1000), SleepPolicy::formatRemaining(2 * kMin), SleepPolicy::formatRemaining(kHour + 12 * kMin)));
    expect(SleepPolicy::formatMediaTime(761) == QStringLiteral("12:41") && SleepPolicy::formatMediaTime(3723) == QStringLiteral("1:02:03"),
        QStringLiteral("media times"));

    auto facts = [](QString state, SleepLevel level, qint64 unloadMs, SleepSource source = SleepSource::Today) {
        SleepMeterFacts f;
        f.state = std::move(state);
        f.sleep.level = level;
        f.sleep.unloadAfterMs = level == SleepLevel::Unload ? unloadMs : 0;
        f.sleep.source = source;
        return f;
    };
    // The §2.5 table, row by row.
    SleepMeterFacts f = facts(QStringLiteral("awake"), SleepLevel::Unload, 30 * kMin);
    f.visible = true;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Unload after 30 min"), QStringLiteral("visible tab shows its level"));
    f = facts(QStringLiteral("awake"), SleepLevel::Freeze, 0);
    f.hiddenMs = 30 * 1000;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Freezes in 2 min"), QStringLiteral("grace period: %1").arg(SleepPolicy::meterNextStep(f)));
    f = facts(QStringLiteral("awake"), SleepLevel::Doze, 0);
    f.hiddenMs = 90 * 1000;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Dozes in 1 min"), QStringLiteral("doze grace: %1").arg(SleepPolicy::meterNextStep(f)));
    f = facts(QStringLiteral("awake"), SleepLevel::Freeze, 0);
    f.hiddenMs = 10 * kMin;
    f.keptAwake = QStringLiteral("playing sound");
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Kept awake: playing sound"), QStringLiteral("kept awake"));
    f = facts(QStringLiteral("dozing"), SleepLevel::Doze, 0, SleepSource::Notifications);
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Notifications on"), QStringLiteral("auto-doze"));
    f = facts(QStringLiteral("dozing"), SleepLevel::Doze, 0, SleepSource::Tab);
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Never unloads"), QStringLiteral("doze never unloads"));
    f = facts(QStringLiteral("frozen"), SleepLevel::Unload, 30 * kMin);
    f.hiddenMs = 6 * kMin;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Unloads in 24 min"), QStringLiteral("frozen, will unload: %1").arg(SleepPolicy::meterNextStep(f)));
    f.hiddenMs = 40 * kMin;
    f.unloadBlockers = DiscardBlocker::UserEdits;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Kept loaded: unsaved text"), QStringLiteral("frozen, unload waits: %1").arg(SleepPolicy::meterNextStep(f)));
    f = facts(QStringLiteral("frozen"), SleepLevel::Freeze, 0);
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Never unloads"), QStringLiteral("frozen, never unloads"));
    f = facts(QStringLiteral("unloaded"), SleepLevel::Unload, 30 * kMin);
    f.resumeSeconds = 761;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Resumes at 12:41"), QStringLiteral("unloaded with a video"));
    f.resumeSeconds = -1;
    f.hasResumePoint = true;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Your spot is saved"), QStringLiteral("unloaded with a spot"));
    f.hasResumePoint = false;
    expect(SleepPolicy::meterNextStep(f).isEmpty(), QStringLiteral("unloaded with nothing saved"));
    f = facts(QStringLiteral("awake"), SleepLevel::Freeze, 0);
    f.lifecycleEnabled = false;
    expect(SleepPolicy::meterNextStep(f) == QStringLiteral("Sleeping is off"), QStringLiteral("sleeping off"));

    expect(TabMemorySampler::formatBytes(142LL * 1024 * 1024) == QStringLiteral("142 MB")
            && TabMemorySampler::formatBytes(0) == QStringLiteral("0 MB")
            && TabMemorySampler::formatBytes(1536LL * 1024 * 1024) == QStringLiteral("1.5 GB"),
        QStringLiteral("byte formatting"));
}

QByteArray fakeStat(pid_t pid, QByteArray const& comm, pid_t ppid, int utime)
{
    return QByteArray::number(pid) + " (" + comm + ") S " + QByteArray::number(ppid)
        + " 1 1 0 -1 4194560 0 0 0 0 " + QByteArray::number(utime) + " 0 0 0 20 0 1 0 1 0 0\n";
}

QByteArray fakeRollup(quint64 cleanKb, quint64 dirtyKb, quint64 swapPssKb, quint64 sharedKb = 50000)
{
    return "00400000-7fffffffffff ---p 00000000 00:00 0  [rollup]\n"
           "Rss:            " + QByteArray::number(cleanKb + dirtyKb + sharedKb) + " kB\n"
           "Pss:            " + QByteArray::number(cleanKb + dirtyKb + sharedKb / 4) + " kB\n"
           "Shared_Clean:   " + QByteArray::number(sharedKb) + " kB\n"
           "Shared_Dirty:          0 kB\n"
           "Private_Clean:  " + QByteArray::number(cleanKb) + " kB\n"
           "Private_Dirty:  " + QByteArray::number(dirtyKb) + " kB\n"
           "Referenced:     1000 kB\n"
           "Anonymous:      " + QByteArray::number(dirtyKb) + " kB\n"
           "Swap:           " + QByteArray::number(swapPssKb) + " kB\n"
           "SwapPss:        " + QByteArray::number(swapPssKb) + " kB\n"
           "Locked:                0 kB\n";
}

void testMemorySamplerFairSplitOnFakeProc()
{
    QTemporaryDir root;
    QString const proc = root.filePath(QStringLiteral("proc"));
    auto addProc = [&](pid_t pid, QByteArray const& comm, pid_t ppid, quint64 cleanKb, quint64 dirtyKb, quint64 swapKb) {
        QString const dir = proc + QLatin1Char('/') + QString::number(pid);
        QDir().mkpath(dir);
        writeFileBytes(dir + QStringLiteral("/stat"), fakeStat(pid, comm, ppid, 10));
        writeFileBytes(dir + QStringLiteral("/smaps_rollup"), fakeRollup(cleanKb, dirtyKb, swapKb));
    };
    addProc(100, "ravel-shell", 1, 10000, 50000, 0);       // Ravel itself: 60000 kB
    addProc(101, "WebContent", 100, 20000, 100000, 3000);  // shared by tabs 1 and 2: 120000 kB
    addProc(102, "WebContent", 100, 4000, 30000, 0);       // tab 3: 34000 kB
    addProc(103, "WebContent", 100, 1000, 2000, 0);        // spare renderer: 3000 kB
    addProc(104, "RequestServer", 100, 500, 7500, 100);    // helper: 8000 kB
    addProc(105, "ImageDecoder", 104, 100, 900, 0);        // nested helper: 1000 kB
    addProc(106, "WebContent", 100, 0, 6000, 0);           // Peek (not a tab): 6000 kB
    addProc(200, "unrelated", 1, 900000, 900000, 0);       // never counted
    QDir().mkpath(root.filePath(QStringLiteral("sys/zram0")));
    writeFileBytes(root.filePath(QStringLiteral("sys/zram0/mm_stat")), "4000000 1000000 1200000 0 1200000 0 0 0 0\n");
    writeFileBytes(root.filePath(QStringLiteral("swaps")),
        "Filename\tType\tSize\tUsed\tPriority\n/dev/zram0 partition 8000000 3100 100\n");

    TabMemorySampler::Request req;
    req.procRoot = proc;
    req.sysBlockRoot = root.filePath(QStringLiteral("sys"));
    req.swapsPath = root.filePath(QStringLiteral("swaps"));
    req.shellPid = 100;
    req.firstNonTabViewId = CgroupFreezer::kFirstNonTabViewId;
    req.viewPids.insert(1, { 101 });
    req.viewPids.insert(2, { 101 });
    req.viewPids.insert(3, { 102 });
    req.viewPids.insert(CgroupFreezer::kFirstNonTabViewId + 1, { 106 });
    TabMemorySampler::Result const r = TabMemorySampler::sample(req);
    quint64 const kb = 1024;
    expect(r.tabs.value(1).privateBytes == 60000 * kb && r.tabs.value(2).privateBytes == 60000 * kb,
        QStringLiteral("a shared renderer is split evenly: %1 / %2").arg(r.tabs.value(1).privateBytes).arg(r.tabs.value(2).privateBytes));
    expect(r.tabs.value(1).swapBytes == 1500 * kb, QStringLiteral("SwapPss is split the same way"));
    expect(r.tabs.value(3).privateBytes == 34000 * kb, QStringLiteral("an own renderer counts whole"));
    expect(r.shellBytes == 60000 * kb && r.spareBytes == 3000 * kb, QStringLiteral("shell and spare rows: %1 %2").arg(r.shellBytes).arg(r.spareBytes));
    expect(r.helpersBytes == (8000 + 1000 + 6000) * kb, QStringLiteral("helpers (incl. nested and Peek): %1").arg(r.helpersBytes));
    quint64 const rowsSum = r.tabs.value(1).privateBytes + r.tabs.value(2).privateBytes + r.tabs.value(3).privateBytes
        + r.shellBytes + r.spareBytes + r.helpersBytes;
    expect(rowsSum == r.totalBytes && r.totalBytes == (60000 + 120000 + 34000 + 3000 + 8000 + 1000 + 6000) * kb,
        QStringLiteral("rows add up to the total: %1 vs %2").arg(rowsSum).arg(r.totalBytes));
    expect(!r.tabs.contains(CgroupFreezer::kFirstNonTabViewId + 1), QStringLiteral("non-tab views are not tab rows"));
    expect(std::abs(r.zramRatio - 0.25) < 1e-9 && !r.swapOnDisk, QStringLiteral("zram ratio and no disk swap"));
    expect(r.totalSwapBytes == (3000 + 100) * kb, QStringLiteral("all compressed memory is counted once: %1").arg(r.totalSwapBytes));

    // CPU: a second sample with more ticks on the renderer gives a percentage per tab.
    writeFileBytes(proc + QStringLiteral("/102/stat"), fakeStat(102, "WebContent", 100, 10 + 50));
    TabMemorySampler::Request req2 = req;
    req2.previousCpuTicks = r.cpuTicks;
    req2.previousMonotonicNs = r.monotonicNs - 1'000'000'000LL; // pretend one second passed
    req2.clockTicksPerSecond = 100;
    TabMemorySampler::Result const r2 = TabMemorySampler::sample(req2);
    expect(r2.tabs.value(3).cpuPercent > 40.0 && r2.tabs.value(1).cpuPercent >= 0.0 && r2.tabs.value(1).cpuPercent < 1.0,
        QStringLiteral("CPU per tab: %1 / %2").arg(r2.tabs.value(3).cpuPercent).arg(r2.tabs.value(1).cpuPercent));

    // Parsing tolerates a comm with spaces and parentheses.
    pid_t ppid = 0;
    quint64 ticks = 0;
    QByteArray comm;
    expect(TabMemorySampler::parseStat("77 (Web (Content) x) S 5 1 1 0 -1 0 0 0 0 0 7 8 0 0 20 0 1 0", ppid, ticks, comm)
            && ppid == 5 && ticks == 15 && comm == "Web (Content) x",
        QStringLiteral("stat parsing with odd comm names"));

    // Visibility gating: no viewers, no samples.
    TabMemorySampler sampler(true);
    sampler.setSynchronousForTesting(true);
    sampler.setSourceForTesting(proc, [&]() { return req.viewPids; }, 100);
    sampler.requestSample();
    expect(sampler.sampleCount() == 0, QStringLiteral("nothing is sampled while no one is looking"));
    sampler.addViewer(QStringLiteral("hover-card"));
    expect(sampler.sampleCount() == 1 && sampler.active(), QStringLiteral("a viewer starts sampling"));
    sampler.requestSample();
    expect(sampler.sampleCount() == 1, QStringLiteral("results are cached for 2 s"));
    QVariantMap const m1 = sampler.tabMemory(1);
    expect(m1.value(QStringLiteral("known")).toBool() && m1.value(QStringLiteral("text")).toString() == QStringLiteral("59 MB"),
        QStringLiteral("tabMemory text: %1").arg(m1.value(QStringLiteral("text")).toString()));
    sampler.removeViewer(QStringLiteral("hover-card"));
    expect(!sampler.active(), QStringLiteral("sampling stops with the last viewer"));

    // Two Performance pages (two windows, or Peek): each has its own viewer name, so closing one
    // keeps the other sampling.
    QString const pageA = sampler.newViewerKey(QStringLiteral("performance"));
    QString const pageB = sampler.newViewerKey(QStringLiteral("performance"));
    expect(pageA != pageB && pageA.startsWith(QStringLiteral("performance:")), QStringLiteral("viewer keys are unique: %1 %2").arg(pageA, pageB));
    sampler.addViewer(pageA);
    sampler.addViewer(pageB);
    sampler.removeViewer(pageA);
    expect(sampler.active() && sampler.hasViewer(pageB), QStringLiteral("closing one page keeps the other sampling"));
    sampler.removeViewer(pageB);
    expect(!sampler.active(), QStringLiteral("sampling stops when both pages are gone"));
}

// Review must-fix 1: each direct-placement placeholder shares the shell's memory (CLONE_VM), so /proc
// shows it with the shell's whole private memory. The totals must not change with N of them alive.
void testMemorySamplerLeavesOutPlaceholders()
{
    QTemporaryDir root;
    QString const proc = root.filePath(QStringLiteral("proc"));
    auto addProc = [&](pid_t pid, QByteArray const& comm, pid_t ppid, quint64 cleanKb, quint64 dirtyKb) {
        QString const dir = proc + QLatin1Char('/') + QString::number(pid);
        QDir().mkpath(dir);
        writeFileBytes(dir + QStringLiteral("/stat"), fakeStat(pid, comm, ppid, 10));
        writeFileBytes(dir + QStringLiteral("/smaps_rollup"), fakeRollup(cleanKb, dirtyKb, 0));
    };
    addProc(100, "ravel-shell", 1, 10000, 367000); // the soak's 377 MB shell
    addProc(101, "WebContent", 100, 1000, 99000);
    addProc(104, "RequestServer", 100, 500, 7500);
    TabMemorySampler::Request req;
    req.procRoot = proc;
    req.sysBlockRoot = root.filePath(QStringLiteral("sys"));
    req.swapsPath = root.filePath(QStringLiteral("swaps"));
    req.shellPid = 100;
    req.viewPids.insert(1, { 101 });
    TabMemorySampler::Result const before = TabMemorySampler::sample(req);
    for (int i = 0; i < 4; ++i) {
        addProc(300 + i, CgroupFreezer::kPlaceholderComm, 100, 10000, 367000); // the shell's figures again
        req.excludePids.insert(300 + i);
    }
    TabMemorySampler::Result const after = TabMemorySampler::sample(req);
    expect(after.totalBytes == before.totalBytes && after.helpersBytes == before.helpersBytes
            && after.shellBytes == before.shellBytes && after.spareBytes == before.spareBytes,
        QStringLiteral("4 placeholders change nothing: total %1 -> %2, helpers %3 -> %4")
            .arg(before.totalBytes).arg(after.totalBytes).arg(before.helpersBytes).arg(after.helpersBytes));
    req.excludePids.clear();
    TabMemorySampler::Result const unguarded = TabMemorySampler::sample(req);
    expect(unguarded.helpersBytes == before.helpersBytes + 4ULL * 377000 * 1024,
        QStringLiteral("(control) without the pid set they would count the shell 4 more times: %1").arg(unguarded.helpersBytes));

    // The real thing: placeholders on the real /proc, left out by the kernel's kcmp even when the pid
    // set is empty (one started after the request was built), and named so pgrep finds only the shell.
    QVector<QPair<pid_t, void*>> holders;
    for (int i = 0; i < 3; ++i) {
        void* stack = nullptr;
        pid_t const pid = CgroupFreezer::spawnPlaceholder(&stack);
        expect(pid > 1, QStringLiteral("a placeholder starts"));
        if (pid > 1)
            holders.append({ pid, stack });
    }
    bool named = !holders.isEmpty();
    for (auto const& h : holders) {
        QByteArray comm;
        for (int tries = 0; tries < 200; ++tries) { // it names itself right after it starts
            QFile f(QStringLiteral("/proc/%1/comm").arg(h.first));
            if (f.open(QIODevice::ReadOnly))
                comm = f.readAll().trimmed();
            if (comm == CgroupFreezer::kPlaceholderComm)
                break;
            QThread::msleep(5);
        }
        named = named && comm == CgroupFreezer::kPlaceholderComm;
        expect(TabMemorySampler::sharesMemoryWith(getpid(), h.first), QStringLiteral("kcmp sees the shared memory of %1").arg(h.first));
    }
    expect(named, QStringLiteral("placeholders are named %1").arg(QLatin1String(CgroupFreezer::kPlaceholderComm)));
    TabMemorySampler::Request realReq;
    realReq.shellPid = getpid();
    TabMemorySampler::Result const real = TabMemorySampler::sample(realReq);
    quint64 const shellPrivate = real.shellBytes;
    expect(shellPrivate > 0 && real.helpersBytes < shellPrivate,
        QStringLiteral("real /proc: %1 live placeholders add nothing (helpers %2 B, shell %3 B)")
            .arg(holders.size()).arg(real.helpersBytes).arg(shellPrivate));
    for (auto const& h : holders)
        CgroupFreezer::killPlaceholder(h.first, h.second);
}

// RAV-48 review: the helper launcher and its directory. A helper replaced on disk after the shell
// started (an in-place package upgrade) must not be what new tabs run; the launcher waits only while
// asked to, stops waiting when told to, and refuses a bad argv[0]; cleanup removes only what it made.
extern "C" char** environ;

void testHelperLauncherPinsWaitsAndCleansUp()
{
    QString const appDir = QCoreApplication::applicationDirPath();
    QString launcher;
    for (QString const& c : { appDir + QStringLiteral("/ravel-helper-launcher"),
             QDir::cleanPath(appDir + QStringLiteral("/../../lib/ravel/ravel-helper-launcher")),
             QDir::cleanPath(appDir + QStringLiteral("/../lib/ravel/ravel-helper-launcher")) }) {
        if (QFileInfo(c).isExecutable()) {
            launcher = c;
            break;
        }
    }
    expect(!launcher.isEmpty(), QStringLiteral("ravel-helper-launcher is installed next to the tests (%1)").arg(appDir));
    if (launcher.isEmpty())
        return;
    QString const sh = QStringLiteral("/bin/sh");
    QTemporaryDir tmp;
    QString const prefix = tmp.filePath(QStringLiteral("prefix"));
    QString const realLibexec = prefix + QStringLiteral("/libexec");
    QDir().mkpath(realLibexec);
    QDir().mkpath(prefix + QStringLiteral("/share/Lagom"));
    auto writeHelper = [&](QString const& name, QByteArray const& version) {
        QString const path = realLibexec + QLatin1Char('/') + name;
        QString const tmpPath = path + QStringLiteral(".new");
        writeFileBytes(tmpPath, "#!" + sh.toLocal8Bit() + "\necho " + version + " > \"$1\"\n");
        QFile::setPermissions(tmpPath, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        ::rename(QFile::encodeName(tmpPath).constData(), QFile::encodeName(path).constData()); // a new file, as a package upgrade does
    };
    for (QString const& n : { QStringLiteral("ladybird-render"), QStringLiteral("ladybird-media"), QStringLiteral("ladybird-video"), QStringLiteral("ladybird-net") })
        writeHelper(n, "v1");

    QString const base = tmp.filePath(QStringLiteral("run/ravel"));
    QDir().mkpath(base);
    // A gone shell's directory whose libexec was replaced by a symlink to a directory of someone
    // else's links: removed, but nothing behind the symlink.
    QString const victim = tmp.filePath(QStringLiteral("victim"));
    QDir().mkpath(victim);
    QFile::link(sh, victim + QStringLiteral("/keep-me"));
    QString const gone = base + QStringLiteral("/helpers-999999");
    QDir().mkpath(gone);
    writeFileBytes(gone + QStringLiteral("/lock"), QByteArray());
    QFile::link(victim, gone + QStringLiteral("/libexec"));
    // A running shell in another PID namespace: its pid means nothing here, but it holds its lock.
    QString const elsewhere = base + QStringLiteral("/helpers-999998");
    QDir().mkpath(elsewhere);
    writeFileBytes(elsewhere + QStringLiteral("/lock"), QByteArray());
    int const heldLock = ::open(QFile::encodeName(elsewhere + QStringLiteral("/lock")).constData(), O_RDONLY | O_CLOEXEC);
    expect(heldLock >= 0 && ::flock(heldLock, LOCK_EX | LOCK_NB) == 0, QStringLiteral("the other shell's lock is held"));

    QString const libexec = Ravel::prepareHelperLauncherDir(realLibexec, base, launcher);
    QString const dir = Ravel::helperLauncherDir();
    expect(libexec == dir + QStringLiteral("/libexec") && dir == base + QStringLiteral("/helpers-%1").arg(::getpid()),
        QStringLiteral("the launcher directory is made (%1)").arg(libexec));
    expect(QFileInfo(libexec + QStringLiteral("/ladybird-render")).symLinkTarget() == QFileInfo(launcher).canonicalFilePath()
            && QFileInfo(libexec + QStringLiteral("/ladybird-net")).symLinkTarget() == QFileInfo(realLibexec + QStringLiteral("/ladybird-net")).canonicalFilePath()
            && QFileInfo(dir + QStringLiteral("/share")).isSymLink(),
        QStringLiteral("renderer, media and video go through the launcher; the rest and the resources are the real ones"));
    char linkBuf[256] = {};
    ssize_t const linkLen = ::readlink(QFile::encodeName(dir + QStringLiteral("/real-libexec/ladybird-render")).constData(), linkBuf, sizeof(linkBuf) - 1);
    QString const pinned = linkLen > 0 ? QString::fromLocal8Bit(linkBuf, linkLen) : QString();
    expect(pinned.startsWith(QStringLiteral("/proc/%1/fd/").arg(::getpid())) && QDir(dir).exists(QStringLiteral("go")),
        QStringLiteral("the real renderer is linked through the shell's pinned fd (%1)").arg(pinned));
    QFileInfo const victimLink(victim + QStringLiteral("/keep-me"));
    expect(!QFileInfo::exists(gone) && victimLink.isSymLink(),
        QStringLiteral("a gone shell's directory is removed, and nothing a symlink in it points to"));
    expect(QFileInfo::exists(elsewhere), QStringLiteral("a directory whose shell holds its lock is kept, whatever its pid says"));
    ::close(heldLock);

    // Runs <libexec>/<name> the way Ladybird does (argv[0] = the full path); returns the exit status,
    // what the helper wrote, and how long it took.
    auto run = [&](QString const& argv0, QString const& out, bool releaseAtOnce, qint64& ms) -> int {
        QByteArray const a0 = QFile::encodeName(argv0);
        QByteArray const a1 = QFile::encodeName(out);
        QByteArray const prog = QFile::encodeName(libexec + QStringLiteral("/ladybird-render"));
        char* argv[] = { const_cast<char*>(a0.constData()), const_cast<char*>(a1.constData()), nullptr };
        QElapsedTimer t;
        t.start();
        pid_t pid = 0;
        if (::posix_spawn(&pid, prog.constData(), nullptr, nullptr, argv, environ) != 0)
            return -1;
        if (releaseAtOnce)
            Ravel::releaseHelperLauncher(pid);
        int status = 0;
        ::waitpid(pid, &status, 0);
        ms = t.elapsed();
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    };
    QString const argv0 = libexec + QStringLiteral("/ladybird-render");
    QString const out = tmp.filePath(QStringLiteral("out"));

    // The package is upgraded in place after the shell started.
    writeHelper(QStringLiteral("ladybird-render"), "v2");
    qint64 ms = 0;
    int rc = run(argv0, out, false, ms);
    expect(rc == 0 && readFileTrimmed(out) == "v1",
        QStringLiteral("after the helper file is replaced, new tabs still run the one the shell started with (rc %1, ran '%2')").arg(rc).arg(QString::fromLatin1(readFileTrimmed(out))));
    expect(ms < 200, QStringLiteral("without wait-for-placement it starts at once (%1 ms)").arg(ms));

    Ravel::setHelperLauncherWaits(true);
    rc = run(argv0, out, false, ms);
    expect(rc == 0 && ms >= 240, QStringLiteral("while the shell places directly, an unplaced helper waits about 250 ms, then runs (rc %1, %2 ms)").arg(rc).arg(ms));
    rc = run(argv0, out, true, ms);
    expect(rc == 0 && ms < 200, QStringLiteral("a helper the shell won't place (go/<pid>) stops waiting (rc %1, %2 ms)").arg(rc).arg(ms));
    Ravel::setHelperLauncherWaits(false);

    rc = run(QStringLiteral("ladybird-render"), out, false, ms);
    expect(rc == 127, QStringLiteral("a bare argv[0] is refused with 127, not run as something else (rc %1)").arg(rc));

    Ravel::removeHelperLauncherDir();
    expect(!QFileInfo::exists(dir) && QFileInfo::exists(realLibexec + QStringLiteral("/ladybird-render")) && QFileInfo(launcher).exists(),
        QStringLiteral("at exit the directory goes, and nothing it pointed to"));
}

void testMemorySamplerMatchesSmapsRollup()
{
    // A real child process with 48 MB of touched private memory, measured by the sampler and by a
    // direct read of /proc/<pid>/smaps_rollup. They must agree within 1%.
    if (!QFile::exists(QStringLiteral("/proc/self/smaps_rollup"))) {
        std::cout << "  (skipped: no smaps_rollup here)\n";
        return;
    }
    int ready[2];
    int done[2];
    if (pipe(ready) != 0 || pipe(done) != 0) {
        expect(false, QStringLiteral("pipe() failed"));
        return;
    }
    size_t const size = 48u * 1024u * 1024u;
    pid_t const child = fork();
    if (child == 0) {
        void* mem = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem != MAP_FAILED)
            std::memset(mem, 0x5a, size);
        char c = 1;
        (void)!write(ready[1], &c, 1);
        (void)!read(done[0], &c, 1);
        _exit(0);
    }
    char c = 0;
    (void)!read(ready[0], &c, 1);

    TabMemorySampler::Request req;
    req.shellPid = getpid();
    req.viewPids.insert(7, { child });
    TabMemorySampler::Result const r = TabMemorySampler::sample(req);
    auto const direct = TabMemorySampler::readSmapsRollup(QStringLiteral("/proc/%1/smaps_rollup").arg(child));
    c = 1;
    (void)!write(done[1], &c, 1);
    int status = 0;
    waitpid(child, &status, 0);
    for (int fd : { ready[0], ready[1], done[0], done[1] })
        close(fd);

    expect(direct.has_value(), QStringLiteral("direct smaps_rollup read"));
    if (!direct)
        return;
    double const sampled = static_cast<double>(r.tabs.value(7).privateBytes);
    double const truth = static_cast<double>(direct->privateBytes());
    expect(truth >= static_cast<double>(size) && std::abs(sampled - truth) <= truth * 0.01,
        QStringLiteral("sampler %1 vs smaps_rollup %2 (within 1%)").arg(sampled).arg(truth));
    expect(direct->rss >= direct->privateBytes(), QStringLiteral("RSS is never smaller than private memory"));
    std::cout << "  sampler " << static_cast<qint64>(sampled) << " B vs smaps_rollup " << static_cast<qint64>(truth) << " B\n";
}

void testMenuInfoAndKindDefaults()
{
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"));
    auto& tabs = fx.tabs;
    int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
    int const today = tabs.createTab(QStringLiteral("https://today.example"), false);
    QString const work = tabs.createGroup(QStringLiteral("Work"), false);
    int const inFolder = tabs.createTabInGroup(work, QStringLiteral("https://folder.example"), false);
    int const own = tabs.createTabInGroup(work, QStringLiteral("https://own.example"), false);
    expect(tabs.setGroupSleepLevel(work, QStringLiteral("doze")), QStringLiteral("folder level"));
    expect(tabs.setTabSleepLevel(own, QStringLiteral("unload"), QStringLiteral("15m")), QStringLiteral("own tab level"));
    tabs.activateTab(active);

    QVariantMap const a = fx.mgr.tabSleepInfo(today);
    expect(a.value(QStringLiteral("short")).toString() == QStringLiteral("Unload 15m")
            && a.value(QStringLiteral("sourceLabel")).toString() == QStringLiteral("Today")
            && !a.value(QStringLiteral("hasOverride")).toBool(),
        QStringLiteral("a Today tab inherits Unload 15m from Today: %1 / %2")
            .arg(a.value(QStringLiteral("short")).toString(), a.value(QStringLiteral("sourceLabel")).toString()));
    QVariantMap const b = fx.mgr.tabSleepInfo(inFolder);
    expect(b.value(QStringLiteral("level")).toString() == QStringLiteral("doze")
            && b.value(QStringLiteral("sourceLabel")).toString() == QStringLiteral("Work folder")
            && b.value(QStringLiteral("defaultSourceLabel")).toString() == QStringLiteral("Work folder"),
        QStringLiteral("a folder tab shows its folder as the default: %1").arg(b.value(QStringLiteral("defaultSourceLabel")).toString()));
    QVariantMap const c = fx.mgr.tabSleepInfo(own);
    expect(c.value(QStringLiteral("hasOverride")).toBool() && c.value(QStringLiteral("unloadAfter")).toString() == QStringLiteral("15m")
            && c.value(QStringLiteral("sourceLabel")).toString() == QStringLiteral("this tab"),
        QStringLiteral("a tab's own level is checked, not inherited"));
    QVariantMap const g = fx.mgr.groupSleepInfo(work);
    expect(g.value(QStringLiteral("ownLevelCount")).toInt() == 1 && g.value(QStringLiteral("hiddenCount")).toInt() == 2,
        QStringLiteral("folder counts: own %1 hidden %2").arg(g.value(QStringLiteral("ownLevelCount")).toInt()).arg(g.value(QStringLiteral("hiddenCount")).toInt()));
    QVariantMap const ess = fx.mgr.kindSleepInfo(QStringLiteral("essentials"));
    expect(ess.value(QStringLiteral("defaultSourceLabel")).toString() == QStringLiteral("Ravel default")
            && !ess.value(QStringLiteral("hasOverride")).toBool(),
        QStringLiteral("Essentials use Ravel's default"));
    QVariantMap const act = fx.mgr.tabSleepInfo(active);
    expect(!act.value(QStringLiteral("canSleepNow")).toBool() && !act.value(QStringLiteral("sleepNowHint")).toString().isEmpty(),
        QStringLiteral("the visible tab can't sleep now and says why"));

    QVariantList const rows = fx.mgr.performanceRows();
    expect(rows.size() == 4, QStringLiteral("one Performance row per web tab: %1").arg(rows.size()));
    QVariantMap const sum = fx.mgr.sleepingSummary();
    expect(sum.value(QStringLiteral("total")).toInt() == 4 && sum.value(QStringLiteral("sleeping")).toInt() == 0,
        QStringLiteral("sleeping summary"));

    // Review: bulk "Sleep … now" never unloads what an unload would lose (a form result, chosen
    // files, a permission prompt, unsaved text), and the folder's count leaves those tabs out.
    QHash<int, quint32> blockers {
        { own, DiscardBlocker::PostResult },
        { today, DiscardBlocker::FileSelected },
    };
    fx.mgr.setDiscardSignalsForTesting(
        [&](int tabId, DiscardReason) -> quint32 { return blockers.value(tabId, DiscardBlocker::None); },
        [](int) { return true; });
    expect(fx.mgr.groupSleepInfo(work).value(QStringLiteral("hiddenCount")).toInt() == 1,
        QStringLiteral("a form-result tab isn't counted in \"Sleep N tabs now\": %1")
            .arg(fx.mgr.groupSleepInfo(work).value(QStringLiteral("hiddenCount")).toInt()));
    fx.mgr.sleepGroupNow(work);
    fx.mgr.sleepKindNow(QStringLiteral("today"));
    fx.mgr.sleepHiddenTabsNow();
    expect(!fx.mgr.isDiscardInFlight(own) && !tabs.isTabUnloaded(own), QStringLiteral("bulk sleep keeps a form-result page loaded"));
    expect(!fx.mgr.isDiscardInFlight(today) && !tabs.isTabUnloaded(today), QStringLiteral("bulk sleep keeps a page with chosen files loaded"));
    blockers.clear();
    expect(fx.mgr.sleepKindNow(QStringLiteral("today")) == 1 && (fx.mgr.isDiscardInFlight(today) || tabs.isTabUnloaded(today)),
        QStringLiteral("once nothing would be lost, Sleep Today tabs now unloads it"));

    // RAV-99: Single-tab Unload-level "Sleep now" runs the beforeunload preflight check while keeping
    // smart-resume discardTabAsync; bulk sleep skips UserEdits and never triggers preflight prompts.
    int const dirtyUnload = tabs.createTab(QStringLiteral("https://dirty-unload.example"), false);
    int const beforeUnloadNoEdits = tabs.createTab(QStringLiteral("https://beforeunload-clean.example"), false);
    int const cleanUnload = tabs.createTab(QStringLiteral("https://clean-unload.example"), false);
    expect(tabs.setTabSleepLevel(dirtyUnload, QStringLiteral("unload"), QStringLiteral("15m")),
        QStringLiteral("dirtyUnload set to unload"));
    expect(tabs.setTabSleepLevel(beforeUnloadNoEdits, QStringLiteral("unload"), QStringLiteral("15m")),
        QStringLiteral("beforeUnloadNoEdits set to unload"));
    expect(tabs.setTabSleepLevel(cleanUnload, QStringLiteral("unload"), QStringLiteral("15m")),
        QStringLiteral("cleanUnload set to unload"));
    tabs.activateTab(active);
    blockers = { { dirtyUnload, DiscardBlocker::UserEdits } };
    QVector<int> preflightIds;
    TabManager::CloseHooksForTesting closeHooks;
    closeHooks.isLiveWebTab = [](int) { return true; };
    closeHooks.needsBeforeUnloadCheck = [&](int tabId) { return tabId == dirtyUnload || tabId == beforeUnloadNoEdits; };
    closeHooks.requestClosePreflight = [&](int tabId) { preflightIds.append(tabId); };
    tabs.setCloseHooksForTesting(closeHooks);
    expect(fx.mgr.sleepKindNow(QStringLiteral("today")) == 2
            && preflightIds.isEmpty()
            && tabs.isTabUnloaded(beforeUnloadNoEdits)
            && tabs.isTabUnloaded(cleanUnload)
            && !tabs.isTabUnloaded(dirtyUnload),
        QStringLiteral("RAV-99: bulk sleep skips UserEdits and unloads clean/beforeunload-only tabs without prompting"));
    tabs.closeTab(beforeUnloadNoEdits);
    tabs.closeTab(cleanUnload);

    int const cleanUnload2 = tabs.createTab(QStringLiteral("https://clean-unload-2.example"), false);
    expect(tabs.setTabSleepLevel(cleanUnload2, QStringLiteral("unload"), QStringLiteral("15m")),
        QStringLiteral("cleanUnload2 set to unload"));
    tabs.activateTab(active);
    expect(fx.mgr.sleepTabNow(dirtyUnload) && preflightIds == QVector<int> { dirtyUnload } && !tabs.isTabUnloaded(dirtyUnload),
        QStringLiteral("RAV-99: Sleep now runs preflight before unloading a dirty unload-level tab"));
    tabs.notifyPreflightCompletedForTesting(dirtyUnload, false);
    QCoreApplication::processEvents();
    expect(!tabs.isTabUnloaded(dirtyUnload),
        QStringLiteral("RAV-99: Stay on Sleep now preflight keeps the tab loaded"));
    expect(fx.mgr.sleepTabNow(dirtyUnload) && preflightIds == (QVector<int> { dirtyUnload, dirtyUnload }) && !tabs.isTabUnloaded(dirtyUnload),
        QStringLiteral("RAV-99: second Sleep now runs preflight again"));
    tabs.notifyPreflightCompletedForTesting(dirtyUnload, true);
    QCoreApplication::processEvents();
    expect(tabs.isTabUnloaded(dirtyUnload),
        QStringLiteral("RAV-99: Leave on Sleep now preflight unloads via smart-resume discard path"));
    expect(fx.mgr.sleepTabNow(cleanUnload2) && preflightIds == (QVector<int> { dirtyUnload, dirtyUnload }) && tabs.isTabUnloaded(cleanUnload2),
        QStringLiteral("RAV-99: Sleep now unloads a clean unload-level tab immediately"));
    tabs.setCloseHooksForTesting({});
    tabs.closeTab(dirtyUnload);
    tabs.closeTab(cleanUnload2);
    fx.mgr.setDiscardSignalsForTesting({}, {});
}
}


// ---- RAV-30: Play and PiP wake a sleeping media tab in another Space ----

struct Rav30Probe {
    int tabId { -1 };
    quint64 seq { 0 };
    std::function<void(QString const&)> cb;
};

QString rav30ProbeJson(quint64 seq, bool found, bool playing, double pos, quint64 playSeq = 0, QString const& playState = QString())
{
    QJsonObject obj;
    obj.insert(QStringLiteral("__ravelMediaProbe"), static_cast<double>(seq));
    obj.insert(QStringLiteral("found"), found);
    if (found) {
        obj.insert(QStringLiteral("isPlaying"), playing);
        obj.insert(QStringLiteral("isMuted"), false);
        obj.insert(QStringLiteral("volume"), 1.0);
        obj.insert(QStringLiteral("positionSec"), pos);
        obj.insert(QStringLiteral("durationSec"), 600.0);
        obj.insert(QStringLiteral("hasVideo"), true);
        obj.insert(QStringLiteral("canSeek"), true);
        obj.insert(QStringLiteral("videoWidth"), 1280);
        obj.insert(QStringLiteral("videoHeight"), 720);
        obj.insert(QStringLiteral("title"), QStringLiteral("Test Space video"));
    }
    if (playSeq != 0) {
        QJsonObject pr;
        pr.insert(QStringLiteral("seq"), static_cast<double>(playSeq));
        pr.insert(QStringLiteral("state"), playState);
        obj.insert(QStringLiteral("playResult"), pr);
    }
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

DiscardSnapshot rav30Snapshot(QString const& url, double seconds)
{
    DiscardSnapshot snap;
    snap.url = url;
    snap.valid = true;
    Ravel::CapturedMedia m;
    m.tag = QStringLiteral("video");
    m.index = 0;
    m.currentTime = seconds;
    m.duration = 600.0;
    snap.media.append(m);
    return snap;
}

void testRav30MediaWakeFromAnotherSpace()
{
    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "exempt_audio = true\n"));
    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    MediaController media;
    media.setConfigForTesting(&cfg);
    media.setTabManager(&tabs);
    media.setPollTreatsTabsAsLiveForTesting(true);
    QVector<Rav30Probe> probes;
    media.setProbeTransportForTesting([&probes](int tabId, quint64 seq, std::function<void(QString const&)> cb) {
        probes.append(Rav30Probe { tabId, seq, std::move(cb) });
    });
    QVector<QPair<int, QString>> commands;
    media.setCommandTransportForTesting([&commands](int tabId, QString const& js) { commands.append({ tabId, js }); });
    int raised = 0;
    QObject::connect(&media, &MediaController::raiseWindowRequested, [&]() { ++raised; });

    TabLifecycleManager mgr(true);
    useMadeUpMemory(mgr);
    qint64 fakeNow = 50'000'000;
    mgr.setClockForTesting([&]() { return fakeNow; });
    QSet<pid_t> frozenPids;
    mgr.freezer().setTestBackendHooks(CgroupFreezer::TestBackendHooks {
        .freezePid = [&](pid_t pid) { frozenPids.insert(pid); return true; },
        .thawPid = [&](pid_t pid) { frozenPids.remove(pid); return true; },
        .isPidFrozen = [&](pid_t pid) { return frozenPids.contains(pid); },
    });
    mgr.bind(&tabs, &media, &cfg);

    // Erik's setup: he is in his Personal Space; the video plays in a tab of his Test Space.
    int const home = tabs.createTab(QStringLiteral("https://home.example/"), true);
    QString const personal = tabs.currentWorkspaceId();
    QString const testSpace = tabs.createWorkspace(QStringLiteral("Test"), QStringLiteral("T"), QColor(QStringLiteral("#7AA2F7")));
    QString const url = QStringLiteral("https://www.youtube.com/watch?v=rav30wake");
    int const video = tabs.createTabInWorkspace(testSpace, url, false);
    tabs.switchWorkspace(personal);
    tabs.activateTab(home);
    mgr.freezer().associateTabWithPid(video, 63001);
    expect(tabs.currentWorkspaceId() == personal && tabs.activeTabId() == home, QStringLiteral("RAV-30 setup: Personal Space is shown"));

    int answerTab = video; // the tab with the video; probes of other tabs find nothing
    auto answer = [&](bool found, bool playing, double pos, quint64 playSeq = 0, QString const& state = QString()) {
        while (!probes.isEmpty()) {
            auto p = probes.takeFirst();
            if (p.tabId == answerTab)
                p.cb(rav30ProbeJson(p.seq, found, playing, pos, playSeq, state));
            else
                p.cb(rav30ProbeJson(p.seq, false, false, 0.0));
        }
    };
    auto lastCommandHas = [&](int tabId, QString const& needle) {
        for (auto it = commands.crbegin(); it != commands.crend(); ++it) {
            if (it->first == tabId)
                return it->second.contains(needle);
        }
        return false;
    };
    auto stillInPersonal = [&]() { return tabs.currentWorkspaceId() == personal && tabs.activeTabId() == home; };
    auto ageAndSweep = [&]() {
        tabs.setTabLastActivatedMsForTesting(video, fakeNow - 10 * kMin);
        mgr.runLifecycleSweepNow(fakeNow);
    };

    // It played, then was paused.
    media.simulateAudioPlayStateForTesting(video, true);
    answer(true, true, 40.0);
    media.advanceClockForTesting(MediaController::kMinPlayedMs);
    media.simulateAudioPlayStateForTesting(video, false);
    answer(true, false, 42.0);
    expect(media.hasMedia() && media.mediaTabId() == video && !media.isPlaying() && media.resumeState().isEmpty(),
        QStringLiteral("RAV-30: the paused video shows in the mini player"));

    // ---- 1. Frozen ----
    ageAndSweep();
    expect(tabs.tabLifecycleState(video) == QStringLiteral("frozen") && frozenPids.contains(63001),
        QStringLiteral("RAV-30 frozen: the paused video tab freezes under the normal rules"));
    expect(media.hasMedia() && media.mediaTabId() == video && media.resumeState() == QStringLiteral("asleep")
            && !media.resumeHint().isEmpty(),
        QStringLiteral("RAV-30 frozen: the player shows it as asleep, with a plain hint"));
    commands.clear();
    media.play();
    expect(tabs.tabLifecycleState(video) != QStringLiteral("frozen") && !frozenPids.contains(63001),
        QStringLiteral("RAV-30 frozen: Play thaws the tab"));
    expect(stillInPersonal(), QStringLiteral("RAV-30 frozen: Play stays in the current Space (no tab or Space switch)"));
    quint64 const thawSeq = media.lastPlaySeqForTesting(video);
    expect(thawSeq != 0 && lastCommandHas(video, QStringLiteral("el.play()"))
            && lastCommandHas(video, QStringLiteral("const seq = %1;").arg(thawSeq)),
        QStringLiteral("RAV-30 frozen: Play sends a play command that reports back under its own sequence"));
    expect(media.isPlaying() && media.resumeState() == QStringLiteral("waking") && media.keepsTabAwake(video)
            && mgr.isTabExempt(video, true) && mgr.keptAwakeReason(video) == QStringLiteral("playing"),
        QStringLiteral("RAV-30 frozen: while it wakes the lifecycle keeps it awake"));
    ageAndSweep();
    expect(tabs.tabLifecycleState(video) != QStringLiteral("frozen"), QStringLiteral("RAV-30 frozen: a sweep doesn't refreeze a waking tab"));
    media.runPollTickForTesting();
    answer(true, true, 42.6, thawSeq, QStringLiteral("playing"));
    expect(media.isPlaying() && media.resumeState().isEmpty() && media.keepsTabAwake(video)
            && std::abs(media.positionSec() - 42.6) < 1.0,
        QStringLiteral("RAV-30 frozen: it plays on from where it froze (within 1 s)"));
    ageAndSweep();
    expect(tabs.tabLifecycleState(video) != QStringLiteral("frozen") && !frozenPids.contains(63001),
        QStringLiteral("RAV-30 frozen: a woken tab that plays is never put back to sleep"));
    media.pause();
    expect(!media.keepsTabAwake(video) && !mgr.isTabExempt(video, true),
        QStringLiteral("RAV-30 frozen: once paused again, the exemption ends"));
    ageAndSweep();
    expect(tabs.tabLifecycleState(video) == QStringLiteral("frozen"),
        QStringLiteral("RAV-30 frozen: and normal rules freeze it again"));

    // Frozen + a page that refuses to play (no click yet): "Tap to resume", never a dead button.
    media.play();
    quint64 const refusedSeq = media.lastPlaySeqForTesting(video);
    media.runPollTickForTesting();
    answer(true, false, 42.6, refusedSeq, QStringLiteral("refused"));
    expect(!media.isPlaying() && media.resumeState() == QStringLiteral("tap-to-resume")
            && media.resumeHint().contains(QStringLiteral("click")) && !media.keepsTabAwake(video),
        QStringLiteral("RAV-30 refused: the player says Tap to resume, and why, in plain words"));
    raised = 0;
    media.togglePlayPause();
    expect(tabs.activeTabId() == video && tabs.currentWorkspaceId() == testSpace && raised == 1,
        QStringLiteral("RAV-30 refused: Play then takes the user to the tab (where a click plays it): active=%1/%2 raised=%3 state=%4")
            .arg(tabs.activeTabId()).arg(video).arg(raised).arg(media.resumeState()));
    // Review must-fix 2: the page still holds the old refusal; once on the tab it is ignored, so
    // "Tap to resume" doesn't come back by itself.
    probes.clear();
    media.probeTabNow(video);
    answer(true, false, 42.6, refusedSeq, QStringLiteral("refused"));
    expect(media.lastPlaySeqForTesting(video) != refusedSeq && media.resumeState() != QStringLiteral("tap-to-resume"),
        QStringLiteral("RAV-30 refused: on the tab, the stale refusal doesn't bring Tap to resume back (state='%1')").arg(media.resumeState()));
    // Play from the player while on the tab: the page refuses again (still no click in the page).
    media.play();
    quint64 const onTabSeq = media.lastPlaySeqForTesting(video);
    probes.clear();
    media.probeTabNow(video);
    answer(true, false, 42.6, onTabSeq, QStringLiteral("refused"));
    expect(media.resumeState() == QStringLiteral("tap-to-resume") && media.resumeHint().contains(QStringLiteral("Click the video")),
        QStringLiteral("RAV-30 refused: on the tab, the hint says to click in the page: '%1'").arg(media.resumeHint()));
    {
        int keepAwakeSignals = 0;
        auto const conn = QObject::connect(&media, &MediaController::keepAwakeChanged, [&]() { ++keepAwakeSignals; });
        probes.clear();
        media.probeTabNow(video);
        answer(true, false, 42.6, onTabSeq, QStringLiteral("refused"));
        QObject::disconnect(conn);
        expect(keepAwakeSignals == 0 && media.resumeState() == QStringLiteral("tap-to-resume"),
            QStringLiteral("RAV-30 refused: a refusal already shown isn't handled again on every probe (signals=%1)").arg(keepAwakeSignals));
    }
    media.pause();
    tabs.switchWorkspace(personal);
    tabs.activateTab(home);
    media.play();
    answer(true, true, 43.0, media.lastPlaySeqForTesting(video), QStringLiteral("playing"));
    media.pause();
    answer(true, false, 43.0);

    // Frozen + the page never answers: after the thaw timeout it says Tap to resume too.
    ageAndSweep();
    expect(tabs.tabLifecycleState(video) == QStringLiteral("frozen"), QStringLiteral("RAV-30 timeout: frozen again: %1 exempt=%2 reason=%3 playing=%4 state=%5")
        .arg(tabs.tabLifecycleState(video) + QStringLiteral(" active=%1 home=%2 ws=%3/%4").arg(tabs.activeTabId()).arg(home).arg(tabs.currentWorkspaceId(), personal)).arg(mgr.isTabExempt(video, true)).arg(mgr.keptAwakeReason(video)).arg(media.isPlaying()).arg(media.resumeState()));
    media.play();
    probes.clear();
    media.advanceClockForTesting(MediaController::kThawWakeTimeoutMs + 600);
    media.runWakeTickForTesting();
    expect(media.resumeState() == QStringLiteral("tap-to-resume") && !media.isPlaying() && !media.keepsTabAwake(video)
            && !media.wakeTimerActiveForTesting(),
        QStringLiteral("RAV-30 timeout: a wake that never plays ends as Tap to resume, not a dead button"));
    media.pause();

    // ---- 2. Unloaded with a resume point (smart resume) ----
    ageAndSweep();
    expect(tabs.discardTabWithSnapshot(video, rav30Snapshot(url, 83.0)) && tabs.isTabUnloaded(video),
        QStringLiteral("RAV-30 unloaded: the tab unloads with a resume point at 83 s"));
    expect(media.hasMedia() && media.mediaTabId() == video && media.resumeState() == QStringLiteral("asleep")
            && std::abs(media.positionSec() - 83.0) < 0.01 && !media.canSeek() && !media.canGoNext(),
        QStringLiteral("RAV-30 unloaded: the player keeps it, at its saved time, with no seek it can't do"));
    media.play();
    auto const* entry = tabs.tabById(video);
    quint64 const reloadSeq = media.lastPlaySeqForTesting(video);
    expect(entry && entry->isLoaded && entry->discardSnapshot.has_value() && entry->discardSnapshot->resumePlayback
            && entry->discardSnapshot->resumePlaybackSeq == reloadSeq,
        QStringLiteral("RAV-30 unloaded: Play loads it again in the background and asks smart resume to play"));
    expect(stillInPersonal() && media.resumeState() == QStringLiteral("waking") && media.isPlaying()
            && media.keepsTabAwake(video) && mgr.isTabExempt(video, false),
        QStringLiteral("RAV-30 unloaded: it stays in the current Space and is kept awake while it loads"));
    if (entry && entry->discardSnapshot) { // a tab without one failed just above
        QString const restore = DiscardSnapshot::buildRestoreScript(*entry->discardSnapshot);
        expect(restore.contains(QStringLiteral("\"play\":{")) && restore.contains(QStringLiteral("\"slot\":0"))
                && restore.contains(QStringLiteral("__ravelPlayResult")) && restore.contains(QStringLiteral("__ravelPlayCancelled")),
            QStringLiteral("RAV-30 unloaded: the restore script plays the saved video and reports how it went"));
        DiscardSnapshot plain = *entry->discardSnapshot;
        plain.resumePlayback = false;
        expect(!DiscardSnapshot::buildRestoreScript(plain).contains(QStringLiteral("\"play\":{")),
            QStringLiteral("RAV-30 unloaded: a normal smart resume still keeps media paused"));
        expect(!QString::fromUtf8(QJsonDocument(plain.toResumeJson()).toJson()).contains(QStringLiteral("play")),
            QStringLiteral("RAV-30 unloaded: the play request never goes to session.json"));
    }
    // The page loads; at first the player script hasn't added the video yet.
    media.notifyWakeLoadFinishedForTesting(video);
    answer(false, false, 0.0, reloadSeq, QStringLiteral("pending"));
    expect(media.hasMedia() && media.mediaTabId() == video && media.resumeState() == QStringLiteral("waking"),
        QStringLiteral("RAV-30 unloaded: an empty probe while the page loads doesn't drop it from the player"));
    media.runPollTickForTesting();
    answer(true, true, 83.4, reloadSeq, QStringLiteral("playing"));
    expect(media.isPlaying() && media.resumeState().isEmpty() && std::abs(media.positionSec() - 83.0) < 1.0
            && media.keepsTabAwake(video) && stillInPersonal(),
        QStringLiteral("RAV-30 unloaded: it plays from the saved time (within 1 s), in the background"));
    media.pause();
    answer(true, false, 84.0);

    // Unloaded + the restore didn't start it (its player came late): the controller's own play, with a seek.
    tabs.setTabLastActivatedMsForTesting(video, fakeNow - 10 * kMin);
    expect(tabs.discardTabWithSnapshot(video, rav30Snapshot(url, 120.0)), QStringLiteral("RAV-30 fallback: unloaded at 120 s"));
    media.play();
    media.notifyWakeLoadFinishedForTesting(video);
    answer(true, false, 0.0);
    commands.clear();
    media.advanceClockForTesting(MediaController::kReloadWakeFallbackMs + 600);
    media.runWakeTickForTesting();
    expect(lastCommandHas(video, QStringLiteral("const at = 120.000;")) && lastCommandHas(video, QStringLiteral("el.play()")),
        QStringLiteral("RAV-30 fallback: without smart resume's play, Ravel seeks to the saved time and plays"));
    media.runPollTickForTesting();
    answer(true, true, 120.2, media.lastPlaySeqForTesting(video), QStringLiteral("playing"));
    expect(media.isPlaying() && media.resumeState().isEmpty(), QStringLiteral("RAV-30 fallback: then it plays"));
    media.pause();
    answer(true, false, 121.0);

    // Unloaded + refused after the reload (a fresh page has no click yet).
    expect(tabs.discardTabWithSnapshot(video, rav30Snapshot(url, 200.0)), QStringLiteral("RAV-30 reload refused: unloaded"));
    media.play();
    media.notifyWakeLoadFinishedForTesting(video);
    answer(true, false, 200.0, media.lastPlaySeqForTesting(video), QStringLiteral("refused"));
    expect(media.resumeState() == QStringLiteral("tap-to-resume") && !media.isPlaying() && !media.keepsTabAwake(video)
            && stillInPersonal(),
        QStringLiteral("RAV-30 reload refused: Tap to resume, kept in the current Space until the user taps"));
    media.pause();

    // Unloaded + the reload landed on another address (a sign-in or consent page): no fallback play
    // of that page's media at the old time; it says so instead.
    expect(tabs.discardTabWithSnapshot(video, rav30Snapshot(url, 150.0)), QStringLiteral("RAV-30 moved: unloaded"));
    media.play();
    media.notifyWakeLoadFinishedForTesting(video, QStringLiteral("https://accounts.example/consent?continue=watch"));
    answer(true, false, 0.0);
    commands.clear();
    media.advanceClockForTesting(MediaController::kReloadWakeFallbackMs + 600);
    media.runWakeTickForTesting();
    expect(!lastCommandHas(video, QStringLiteral("el.play()")) && media.resumeState() == QStringLiteral("tap-to-resume")
            && !media.keepsTabAwake(video) && !media.isPlaying(),
        QStringLiteral("RAV-30 moved: a reload that lands elsewhere gets no fallback play, and ends as Tap to resume (state='%1')")
            .arg(media.resumeState()));
    media.pause();

    // Unloaded + the woken page has nothing to play: it says so at once, not after the 25 s timeout.
    expect(tabs.discardTabWithSnapshot(video, rav30Snapshot(url, 160.0)), QStringLiteral("RAV-30 no media: unloaded"));
    media.play();
    media.notifyWakeLoadFinishedForTesting(video, url);
    answer(true, false, 0.0);
    media.advanceClockForTesting(MediaController::kReloadWakeFallbackMs + 600);
    media.runWakeTickForTesting(); // the fallback goes out
    media.runPollTickForTesting();
    answer(false, false, 0.0, media.lastPlaySeqForTesting(video), QStringLiteral("no-media"));
    expect(media.resumeState() == QStringLiteral("tap-to-resume") && !media.keepsTabAwake(video) && !media.wakeTimerActiveForTesting(),
        QStringLiteral("RAV-30 no media: the wake ends at once with Tap to resume (state='%1')").arg(media.resumeState()));
    media.pause();

    // ---- 3. PiP on a sleeping tab: wakes it the same way and plays inside PiP ----
    mgr.freezer().associateTabWithPid(video, 63001); // the reloaded page's renderer
    ageAndSweep();
    expect(tabs.tabLifecycleState(video) == QStringLiteral("frozen"), QStringLiteral("RAV-30 PiP: frozen first"));
    commands.clear();
    expect(media.togglePip() && media.pipActive() && media.pipTabId() == video,
        QStringLiteral("RAV-30 PiP frozen: PiP opens for the sleeping video"));
    expect(!frozenPids.contains(63001) && lastCommandHas(video, QStringLiteral("el.play()"))
            && media.pipResumeState() == QStringLiteral("waking") && stillInPersonal(),
        QStringLiteral("RAV-30 PiP frozen: it thaws and starts playing inside PiP, without a Space switch"));
    media.runPollTickForTesting();
    answer(true, true, 200.5, media.lastPlaySeqForTesting(video), QStringLiteral("playing"));
    expect(media.pipIsPlaying() && media.pipResumeState().isEmpty(), QStringLiteral("RAV-30 PiP frozen: plays in PiP"));
    media.pipTogglePlayPause();
    answer(true, false, 201.0);
    media.exitPip(false);

    expect(tabs.discardTabWithSnapshot(video, rav30Snapshot(url, 300.0)), QStringLiteral("RAV-30 PiP unloaded: unloaded at 300 s"));
    expect(media.togglePip() && media.pipActive() && media.pipTabId() == video && !tabs.isTabUnloaded(video)
            && tabs.tabById(video)->discardSnapshot.has_value() && tabs.tabById(video)->discardSnapshot->resumePlayback,
        QStringLiteral("RAV-30 PiP unloaded: PiP loads it again and asks smart resume to play there"));
    media.notifyWakeLoadFinishedForTesting(video);
    answer(true, true, 300.3, media.lastPlaySeqForTesting(video), QStringLiteral("playing"));
    expect(media.pipIsPlaying() && std::abs(media.pipPositionSec() - 300.0) < 1.0 && stillInPersonal(),
        QStringLiteral("RAV-30 PiP unloaded: plays inside PiP from the saved time (within 1 s)"));
    media.pipTogglePlayPause();
    answer(true, false, 301.0);
    media.exitPip(false);

    // ---- 4. Back to tab keeps working ----
    ageAndSweep();
    raised = 0;
    media.focusMediaTab();
    expect(tabs.activeTabId() == video && tabs.currentWorkspaceId() == testSpace && raised == 1
            && tabs.tabLifecycleState(video) != QStringLiteral("frozen"),
        QStringLiteral("RAV-30: Back to tab still switches to the video's Space and wakes it"));
    tabs.switchWorkspace(personal);
    tabs.activateTab(home);

    // ---- 5. Unloaded without a resume point: no controls that can't work ----
    tabs.setTabLastActivatedMsForTesting(video, fakeNow - 10 * kMin);
    tabs.unloadTab(video);
    expect(!media.hasMedia() || media.mediaTabId() != video,
        QStringLiteral("RAV-30 no resume point: the player drops an unloaded tab it couldn't resume"));

    // ---- 6. The tab closed (also in the middle of a wake) ----
    int const video2 = tabs.createTabInWorkspace(testSpace, url + QStringLiteral("2"), false);
    tabs.switchWorkspace(personal);
    tabs.activateTab(home);
    answerTab = video2;
    media.simulateAudioPlayStateForTesting(video2, true);
    answer(true, true, 10.0);
    media.advanceClockForTesting(MediaController::kMinPlayedMs);
    media.simulateAudioPlayStateForTesting(video2, false);
    answer(true, false, 12.0);
    expect(tabs.discardTabWithSnapshot(video2, rav30Snapshot(url + QStringLiteral("2"), 12.0)), QStringLiteral("RAV-30 closed: unloaded"));
    media.play();
    expect(media.keepsTabAwake(video2) && media.wakeTimerActiveForTesting(), QStringLiteral("RAV-30 closed: waking"));
    tabs.closeTab(video2);
    expect(!media.hasMedia() && !media.keepsTabAwake(video2) && !media.wakeTimerActiveForTesting(),
        QStringLiteral("RAV-30 closed: closing the tab clears the player and the wake"));
    media.play();
    media.togglePip();
    expect(!media.pipActive() && !media.hasMedia(), QStringLiteral("RAV-30 closed: Play and PiP do nothing harmful afterwards"));

    // ---- 7. A Sandboxed Space: woken only in its own view and session ----
    QString const sandboxed = tabs.createWorkspace(QStringLiteral("Private"), QStringLiteral("P"), QColor(QStringLiteral("#F7768E")));
    cfg.setSpaceLoginsMode(sandboxed, QStringLiteral("sandboxed"));
    QString const privUrl = QStringLiteral("https://www.youtube.com/watch?v=rav30private");
    int const priv = tabs.createTabInWorkspace(sandboxed, privUrl, false);
    tabs.switchWorkspace(personal);
    tabs.activateTab(home);
    answerTab = priv;
    media.simulateAudioPlayStateForTesting(priv, true);
    answer(true, true, 60.0);
    media.advanceClockForTesting(MediaController::kMinPlayedMs);
    media.simulateAudioPlayStateForTesting(priv, false);
    answer(true, false, 61.0);
    expect(tabs.discardTabWithSnapshot(priv, rav30Snapshot(privUrl, 61.0)), QStringLiteral("RAV-30 sandboxed: unloaded"));
    {
        // Review must-fix 1: Sandboxed media stays in Ravel's window. MPRIS (desktop widgets,
        // Dynamic Island, media keys over D-Bus) sees no track and can't wake or reload the tab.
        cfg.setMediaMpris(false); // the service's snapshot helpers only; nothing goes on the bus
        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&cfg);
        mpris.setMediaController(&media);
        QVariantMap const meta = mpris.metadata();
        expect(media.mediaTabId() == priv && media.primaryIsPrivate() && !mpris.exposesMedia()
                && !meta.contains(QStringLiteral("xesam:title")) && !meta.contains(QStringLiteral("mpris:artUrl"))
                && !meta.contains(QStringLiteral("mpris:length")) && mpris.playbackStatus() == QStringLiteral("Stopped")
                && !mpris.canPlay() && !mpris.canPause() && !mpris.canSeek() && !mpris.canGoNext() && !mpris.canGoPrevious()
                && mpris.positionMicroseconds() == 0,
            QStringLiteral("RAV-30 sandboxed: MPRIS shows no track and no controls for Sandboxed media (title=%1 status=%2)")
                .arg(meta.value(QStringLiteral("xesam:title")).toString(), mpris.playbackStatus()));
        mpris.handlePlay();
        mpris.handlePlayPause();
        mpris.handleSeek(5000000);
        mpris.handleSetPosition(QStringLiteral("/org/ravel/track/%1").arg(priv), 1000000);
        mpris.handleRaise();
        expect(tabs.isTabUnloaded(priv) && !media.keepsTabAwake(priv) && media.resumeState() == QStringLiteral("asleep")
                && stillInPersonal(),
            QStringLiteral("RAV-30 sandboxed: MPRIS Play, PlayPause, Seek and Raise never wake or reload a Sandboxed tab"));
        // The same rule for the Automation Space and for an assistant tab.
        QString const automation = tabs.ensureAutomationSpace();
        int const autoTab = automation.isEmpty() ? -1
                                                 : tabs.createTabInWorkspace(automation, QStringLiteral("https://media.example/auto"), false);
        expect(autoTab >= 0 && media.isPrivateMediaTab(autoTab),
            QStringLiteral("RAV-30: media in the Automation Space is private (space='%1' tab=%2)").arg(automation).arg(autoTab));
        expect(!media.isPrivateMediaTab(home), QStringLiteral("RAV-30: media in the Personal Space is not private"));
        tabs.setTabAgentActive(home, true);
        expect(media.isPrivateMediaTab(home), QStringLiteral("RAV-30: media in an assistant tab is private"));
        tabs.setTabAgentActive(home, false);
        if (autoTab >= 0)
            tabs.closeTab(autoTab);
        tabs.switchWorkspace(personal);
        tabs.activateTab(home);
    }
    media.play();
    expect(!tabs.isTabUnloaded(priv) && tabs.tabById(priv)->workspaceId == sandboxed && tabs.isTabInSandboxedSpace(priv)
            && tabs.sessionJarForWorkspace(tabs.tabById(priv)->workspaceId) == QStringLiteral("sandbox")
            && stillInPersonal(),
        QStringLiteral("RAV-30 sandboxed: Play reloads it in its own Sandboxed Space and session, from the Personal Space: unloaded=%1 sb=%2 personal=%3 mediaTab=%4/%5 state=%6")
            .arg(tabs.isTabUnloaded(priv)).arg(tabs.isTabInSandboxedSpace(priv)).arg(stillInPersonal()).arg(media.mediaTabId()).arg(priv).arg(media.resumeState()));
    {
        QString const session = QString::fromUtf8(QJsonDocument(tabs.serializeSessionToJson()).toJson(QJsonDocument::Compact));
        expect(!session.contains(QStringLiteral("\"play\"")),
            QStringLiteral("RAV-30 sandboxed: no play request or resume point reaches session.json"));
    }
    media.notifyWakeLoadFinishedForTesting(priv);
    answer(true, true, 61.2, media.lastPlaySeqForTesting(priv), QStringLiteral("playing"));
    expect(media.isPlaying() && media.mediaTabId() == priv && std::abs(media.positionSec() - 61.0) < 1.0,
        QStringLiteral("RAV-30 sandboxed: plays on from its saved time"));
    media.pause();
}

// RAV-70: memory budget, swap guard, cgroup footprint measurement, candidate selection,
// exemptions (active, Split View, playing media, UserEdits, Loading < 10m, Always awake, Doze,
// notification-permitted, Essentials/Freeze unless RAM < 5%), largest-first, 2.5 s cooldown,
// and existing user Today unload_after override winning over the 15m default.
void testRav70MemoryBudgetAndSwapGuard()
{
    constexpr quint64 kMiB = 1024ULL * 1024ULL;
    constexpr quint64 kGiB = 1024ULL * kMiB;

    // 1. Auto budget formula: 15% of RAM clamped to 2-4 GiB, 3 GiB fallback when MemTotal == 0.
    expect(RavelConfig::autoMemoryBudgetBytes(8 * kGiB) == 2 * kGiB, QStringLiteral("8 GB RAM -> clamped to 2 GB auto budget"));
    expect(RavelConfig::autoMemoryBudgetBytes(16 * kGiB) == static_cast<quint64>(static_cast<double>(16 * kGiB) * 0.15),
        QStringLiteral("16 GB RAM -> 15% (~2.4 GB) auto budget"));
    expect(RavelConfig::autoMemoryBudgetBytes(30 * kGiB) == 4 * kGiB, QStringLiteral("30 GB RAM -> clamped to 4 GB auto budget"));
    expect(RavelConfig::autoMemoryBudgetBytes(64 * kGiB) == 4 * kGiB, QStringLiteral("64 GB RAM -> clamped to 4 GB auto budget"));
    expect(RavelConfig::autoMemoryBudgetBytes(0) == 3 * kGiB, QStringLiteral("unknown RAM -> 3 GB fallback"));

    // 2. Config grammar validation & existing user Today setting winning over 15m default.
    expect(RavelConfig::isValidMemoryBudget(QStringLiteral("auto"))
            && RavelConfig::isValidMemoryBudget(QStringLiteral("off"))
            && RavelConfig::isValidMemoryBudget(QStringLiteral("512mb"))
            && RavelConfig::isValidMemoryBudget(QStringLiteral("3gb"))
            && RavelConfig::isValidMemoryBudget(QStringLiteral("128gb"))
            && !RavelConfig::isValidMemoryBudget(QStringLiteral("256mb"))
            && !RavelConfig::isValidMemoryBudget(QStringLiteral("256gb"))
            && !RavelConfig::isValidMemoryBudget(QStringLiteral("4GB"))
            && !RavelConfig::isValidMemoryBudget(QStringLiteral("4 gb")),
        QStringLiteral("memory_budget validation matches Rust grammar"));

    {
        LifecycleFixture userToday(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "[lifecycle.today]\n"
            "sleep = \"unload\"\n"
            "unload_after = \"30m\"\n"));
        int const t = userToday.tabs.createTab(QStringLiteral("https://user.example"), false);
        expect(userToday.mgr.tabUnloadAfterMs(t) == 30 * kMin,
            QStringLiteral("existing [lifecycle.today] unload_after = 30m wins over 15m default"));
    }

    // 3. PsiMemoryMonitor::parseMemInfo parses SwapTotal and SwapFree.
    {
        QByteArray const meminfo = "MemTotal:       31457280 kB\n"
                                   "MemAvailable:   12582912 kB\n"
                                   "SwapTotal:       8388608 kB\n"
                                   "SwapFree:        1048576 kB\n";
        quint64 avail = 0, total = 0, swapFree = 0, swapTotal = 0;
        expect(Ravel::PsiMemoryMonitor::parseMemInfo(meminfo, avail, total, swapFree, swapTotal)
                && total == 30 * kGiB && avail == 12 * kGiB && swapTotal == 8 * kGiB && swapFree == 1 * kGiB,
            QStringLiteral("parseMemInfo reads MemTotal, MemAvailable, SwapTotal and SwapFree"));
    }

    // 4. Real FakeTree cgroup footprint measurement (shell scope + tab scopes + swap, no double counting).
    {
        LifecycleFixture fx(QStringLiteral(
                                "[lifecycle]\n"
                                "enabled = true\n"
                                "freeze_after = \"2m\"\n"
                                "memory_budget = \"2gb\"\n"),
            /*fakeCgroupTree=*/true);
        int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
        int const small = fx.tabs.createTab(QStringLiteral("https://small.example"), false);
        int const big = fx.tabs.createTab(QStringLiteral("https://big.example"), false);
        fx.tabs.activateTab(active);
        fx.mgr.freezer().associateTabWithPid(active, 97001);
        fx.mgr.freezer().associateTabWithPid(small, 97002);
        fx.mgr.freezer().associateTabWithPid(big, 97003);
        qint64 const t0 = fx.now;
        fx.tabs.setTabLastActivatedMsForTesting(small, t0);
        fx.tabs.setTabLastActivatedMsForTesting(big, t0);
        fx.now = t0 + 3 * kMin;
        fx.sweep();

        // Populate fake shell scope + tab scopes (resident + swap).
        QString const shellScopeDir = fx.mgr.freezer().cgroupRoot()
            + QStringLiteral("/app.slice/ravel-shell-%1.scope").arg(static_cast<qint64>(fx.mgr.freezer().shellPid()));
        QDir().mkpath(shellScopeDir);
        writeFileBytes(shellScopeDir + QStringLiteral("/memory.current"), QByteArray::number(600 * kMiB) + "\n");
        writeFileBytes(shellScopeDir + QStringLiteral("/memory.swap.current"), QByteArray::number(100 * kMiB) + "\n");

        QString const dirSmall = fx.mgr.freezer().cgroupDirForTab(small);
        QString const dirBig = fx.mgr.freezer().cgroupDirForTab(big);
        writeFileBytes(dirSmall + QStringLiteral("/memory.current"), QByteArray::number(200 * kMiB) + "\n");
        writeFileBytes(dirSmall + QStringLiteral("/memory.swap.current"), QByteArray::number(100 * kMiB) + "\n");
        writeFileBytes(dirBig + QStringLiteral("/memory.current"), QByteArray::number(800 * kMiB) + "\n");
        writeFileBytes(dirBig + QStringLiteral("/memory.swap.current"), QByteArray::number(700 * kMiB) + "\n");

        auto const fp = fx.mgr.readBrowserMemoryFootprint();
        expect(fp.valid && fp.residentBytes == 1600 * kMiB && fp.swapBytes == 900 * kMiB && fp.totalBytes() == 2500 * kMiB,
            QStringLiteral("cgroup footprint sums shell + tab scopes including swap (got valid=%1 res=%2M swap=%3M)")
                .arg(fp.valid).arg(fp.residentBytes / kMiB).arg(fp.swapBytes / kMiB));
        expect(fx.mgr.tabMemoryBytes(big) == 1500 * kMiB && fx.mgr.tabMemoryBytes(small) == 300 * kMiB,
            QStringLiteral("tabMemoryBytes reads tab cgroup memory.current + memory.swap.current"));

        // Over 2 GB budget (2500 MB > 2048 MB) -> unloads big (1500 MB) first, leaves small and active!
        fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
            return Ravel::PressureSample {
                .someAvg10 = 0.0, .fullAvg10 = 0.0,
                .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
                .swapFreeBytes = 8 * kGiB, .swapTotalBytes = 8 * kGiB,
            };
        });
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && fx.tabs.isTabUnloaded(big) && !fx.tabs.isTabUnloaded(small),
            QStringLiteral("over budget unloads largest frozen tab from cgroup sizes"));
        expect(!fx.tabs.isTabUnloaded(active), QStringLiteral("active tab untouched"));
    }

    // 5. Full exemption matrix, swap guard, frozen vs awake Loading, largest-first, and 2.5 s cooldown.
    {
        QHash<int, quint32> blockers;
        QSet<int> stoppedTabs;
        QHash<int, quint64> sizes;
        Ravel::PressureSample sample {
            .someAvg10 = 0.0, .fullAvg10 = 0.0,
            .memAvailableBytes = 15 * kGiB, .memTotalBytes = 30 * kGiB,
            .swapFreeBytes = 800 * kMiB, .swapTotalBytes = 8 * kGiB,
        };
        Ravel::CgroupFreezer::CgroupMemoryFootprint fp { .residentBytes = 1500 * kMiB, .swapBytes = 500 * kMiB, .valid = true };

        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "freeze_after = \"2m\"\n"
            "psi_discard = true\n"
            "memory_budget = \"4gb\"\n"));
        Ravel::SleepDefaults defaults;
        defaults.today.unloadAfterMs = 2 * kHour; // isolate budget/swap triggers from inactivity timer
        fx.mgr.setSleepDefaultsForTesting(defaults);

        auto& tabs = fx.tabs;
        int const active = tabs.createTab(QStringLiteral("https://active.example"), true);
        int const splitPartner = tabs.createTab(QStringLiteral("https://split.example"), false);
        int const audioTab = tabs.createTab(QStringLiteral("https://music.example"), false);
        int const formEdit = tabs.createTab(QStringLiteral("https://form.example"), false);
        int const loadingFrozen = tabs.createTab(QStringLiteral("https://loading-frozen.example"), false);
        int const loadingAwake = tabs.createTab(QStringLiteral("https://loading-awake.example"), false);
        int const loadingStuck = tabs.createTab(QStringLiteral("https://loading-stuck.example"), false);
        int const alwaysAwake = tabs.createTab(QStringLiteral("https://awake-level.example"), false);
        int const notifDoze = tabs.createTab(QStringLiteral("https://gmail.example"), false);
        int const essential = tabs.createTab(QStringLiteral("https://essential.example"), false);
        int const recentHidden = tabs.createTab(QStringLiteral("https://recent.example"), false);
        int const awakeUnfrozen = tabs.createTab(QStringLiteral("https://unfrozen.example"), false);
        int const candSmall = tabs.createTab(QStringLiteral("https://small.example"), false);
        int const candLarge = tabs.createTab(QStringLiteral("https://large.example"), false);

        tabs.activateTab(active);
        tabs.splitTabs(active, splitPartner);
        tabs.setTabAudibleForTesting(audioTab, true);
        tabs.setTabSleepLevel(alwaysAwake, QStringLiteral("always-awake"));
        tabs.setTabEssential(essential, true);

        blockers = {
            { formEdit, DiscardBlocker::UserEdits },
            { loadingFrozen, DiscardBlocker::Loading },
            { loadingAwake, DiscardBlocker::Loading },
            { loadingStuck, DiscardBlocker::Loading },
            { notifDoze, DiscardBlocker::MayShowNotifications },
        };
        fx.mgr.setDiscardSignalsForTesting(
            [&](int tabId, DiscardReason reason) -> quint32 {
                if (reason == DiscardReason::UserRequest)
                    return DiscardBlocker::None;
                return blockers.value(tabId, DiscardBlocker::None);
            },
            [](int) { return true; });
        fx.mgr.setStopLoadingForTesting([&](int tabId) {
            stoppedTabs.insert(tabId);
            blockers.remove(tabId);
        });

        sizes = {
            { active, 5000 * kMiB },
            { splitPartner, 5000 * kMiB },
            { audioTab, 5000 * kMiB },
            { formEdit, 4000 * kMiB },
            { loadingAwake, 3600 * kMiB },
            { alwaysAwake, 4500 * kMiB },
            { notifDoze, 4500 * kMiB },
            { essential, 4500 * kMiB },
            { recentHidden, 3800 * kMiB },
            { awakeUnfrozen, 3700 * kMiB },
            { candLarge, 1800 * kMiB },
            { loadingFrozen, 900 * kMiB },
            { candSmall, 400 * kMiB },
            { loadingStuck, 300 * kMiB },
        };
        fx.mgr.setTabMemoryProviderForTesting([&](int tabId) -> quint64 { return sizes.value(tabId, 0); });

        pid_t pid = 98001;
        for (int tid : { active, splitPartner, audioTab, formEdit, loadingFrozen, loadingAwake, loadingStuck, alwaysAwake, notifDoze, essential, recentHidden, awakeUnfrozen, candSmall, candLarge })
            fx.mgr.freezer().associateTabWithPid(tid, pid++);

        // Age tabs: most hidden 5 min (frozen), loadingStuck hidden 12 min, recentHidden hidden 90 s.
        for (int tid : { splitPartner, audioTab, formEdit, loadingFrozen, loadingAwake, alwaysAwake, notifDoze, essential, candSmall, candLarge })
            tabs.setTabLastActivatedMsForTesting(tid, fx.now - 5 * kMin);
        tabs.setTabLastActivatedMsForTesting(loadingStuck, fx.now - 12 * kMin);
        tabs.setTabLastActivatedMsForTesting(recentHidden, fx.now - 90'000);
        // awakeUnfrozen: hidden 5 min, but explicitly kept Awake (not frozen yet) to test frozenOnly!
        tabs.setTabLastActivatedMsForTesting(awakeUnfrozen, fx.now - 5 * kMin);

        fx.sweep();
        // Thaw awakeUnfrozen and loadingAwake without changing their hidden timestamp so they simulate
        // unfrozen tabs hidden 5m (testing frozenOnly and the awake-Loading 10m exemption).
        fx.mgr.thawTabNow(awakeUnfrozen);
        fx.mgr.thawTabNow(loadingAwake);
        expect(tabs.tabLifecycleState(candLarge) == QStringLiteral("frozen")
                && tabs.tabLifecycleState(candSmall) == QStringLiteral("frozen")
                && tabs.tabLifecycleState(loadingFrozen) == QStringLiteral("frozen")
                && tabs.tabLifecycleState(loadingAwake) == QStringLiteral("awake")
                && tabs.tabLifecycleState(loadingStuck) == QStringLiteral("frozen")
                && tabs.tabLifecycleState(essential) == QStringLiteral("frozen")
                && tabs.tabLifecycleState(notifDoze) == QStringLiteral("dozing")
                && tabs.tabLifecycleState(awakeUnfrozen) == QStringLiteral("awake"),
            QStringLiteral("initial sleep states set up"));

        // Case A: SwapFree < 20% (10% free), BUT Ravel only holds 500 MB swap (<= 1 GB) and is under 4 GB budget -> NO unload!
        fx.mgr.psiMonitor().setSampleProviderForTesting([&]() { return sample; });
        fx.mgr.setBrowserFootprintProviderForTesting([&]() { return fp; });
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now),
            QStringLiteral("tight swap with Ravel swap <= 1 GB and under budget does NOT trigger unload"));

        // Case B: SwapFree < 20% AND Ravel holds 1.5 GB swap (> 1 GB), even though total (3 GB) is under 4 GB budget -> TRIGGERS!
        fp = { .residentBytes = 1500 * kMiB, .swapBytes = 1536 * kMiB, .valid = true };
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("swap guard triggers when SwapFree < 20% and Ravel swap > 1 GB"));
        expect(tabs.isTabUnloaded(candLarge), QStringLiteral("largest eligible frozen tab (candLarge) unloaded first"));

        // Burst cooldown: 1 s later must NOT unload another tab; 2.5 s later unloads loadingFrozen (900 MiB) via stopLoading!
        fx.now += 1000;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now) && !tabs.isTabUnloaded(loadingFrozen),
            QStringLiteral("2.5s burst cooldown suppresses unload at +1s"));
        fx.now += 1500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && tabs.isTabUnloaded(loadingFrozen) && stoppedTabs.contains(loadingFrozen),
            QStringLiteral("frozen Loading tab hidden 5m unloads via stopLoading once 2.5s cooldown passes"));

        // Next at +2.5s: candSmall (400 MiB) unloads; then +2.5s: loadingStuck (300 MiB) unloads.
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && tabs.isTabUnloaded(candSmall),
            QStringLiteral("next largest frozen tab (candSmall) unloads"));
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && tabs.isTabUnloaded(loadingStuck),
            QStringLiteral("stuck Loading tab hidden >= 10m unloads"));

        // Now NO eligible Unload-level frozen tabs remain: every protected tab must stay loaded!
        fx.now += 2500;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("no further unload when only protected tabs remain"));
        for (int protectedTab : { active, splitPartner, audioTab, formEdit, loadingAwake, alwaysAwake, notifDoze, essential, recentHidden, awakeUnfrozen }) {
            expect(!tabs.isTabUnloaded(protectedTab),
                QStringLiteral("protected tab %1 stays loaded under budget/swap guard").arg(protectedTab));
        }

        // Case C: RAM critically low (< 5%): Freeze-level Essential may unload as last resort;
        // Always awake, Doze, active, Split View, playing media, awake Loading (< 10m), and UserEdits STILL stay loaded!
        sample.memAvailableBytes = 1 * kGiB; // 3.3% < 5%
        fx.now += 2500;
        // First awakeUnfrozen (Unload-level, 5m hidden) goes because low RAM isn't frozen-only;
        // then Essential (Freeze-level) goes as last resort!
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && tabs.isTabUnloaded(awakeUnfrozen),
            QStringLiteral("critical RAM unloads remaining Unload-level tab before Essential"));
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && tabs.isTabUnloaded(essential),
            QStringLiteral("critical RAM (< 5%) unloads Freeze-level Essential as last resort"));
        fx.now += 2500;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("nothing left to unload after Essential"));
        for (int untouchable : { active, splitPartner, audioTab, formEdit, loadingAwake, alwaysAwake, notifDoze, recentHidden }) {
            expect(!tabs.isTabUnloaded(untouchable),
                QStringLiteral("untouchable tab %1 stays loaded even at critical RAM").arg(untouchable));
        }
        expect(!stoppedTabs.contains(loadingAwake), QStringLiteral("awake Loading tab (< 10m) was never stopped"));
    }
}

void testRav70RealTimerBurstUnloadsWithoutSweep()
{
    constexpr quint64 kMiB = 1024ULL * 1024ULL;
    constexpr quint64 kGiB = 1024ULL * kMiB;

    // Declare state before LifecycleFixture so captured lambdas outlive ~TabLifecycleManager().
    QVector<int> targets;
    LifecycleFixture fx(QStringLiteral(
        "[lifecycle]\n"
        "enabled = true\n"
        "freeze_after = \"2m\"\n"
        "psi_discard = true\n"
        "memory_budget = \"2gb\"\n"));

    // Use real wall clock (no fake clock) so Qt::PreciseTimer + cooldown re-arm are exercised for real.
    fx.mgr.setClockForTesting(nullptr);
    qint64 const realNow = QDateTime::currentMSecsSinceEpoch();

    Ravel::SleepDefaults defaults;
    defaults.today.unloadAfterMs = 2 * kHour;
    fx.mgr.setSleepDefaultsForTesting(defaults);

    int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
    int const t1 = fx.tabs.createTab(QStringLiteral("https://burst1.example"), false);
    int const t2 = fx.tabs.createTab(QStringLiteral("https://burst2.example"), false);
    int const t3 = fx.tabs.createTab(QStringLiteral("https://burst3.example"), false);
    targets = { t1, t2, t3 };
    fx.tabs.activateTab(active);

    fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) { return quint32(DiscardBlocker::None); }, [](int) { return true; });
    pid_t pid = 98201;
    for (int tid : { active, t1, t2, t3 })
        fx.mgr.freezer().associateTabWithPid(tid, pid++);
    for (int tid : targets)
        fx.tabs.setTabLastActivatedMsForTesting(tid, realNow - 5 * kMin);

    // Freeze the three tabs via one initial sweep, then NEVER call sweep again.
    fx.mgr.runLifecycleSweepNow(realNow);
    expect(fx.tabs.tabLifecycleState(t1) == QStringLiteral("frozen")
            && fx.tabs.tabLifecycleState(t2) == QStringLiteral("frozen")
            && fx.tabs.tabLifecycleState(t3) == QStringLiteral("frozen"),
        QStringLiteral("real-timer burst: all three tabs start frozen"));

    fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
        return Ravel::PressureSample {
            .someAvg10 = 0.0, .fullAvg10 = 0.0,
            .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
            .swapFreeBytes = 8 * kGiB, .swapTotalBytes = 8 * kGiB,
        };
    });
    // Stay over 2 GB budget while any of the 3 targets is still loaded; drop by 1 GiB per unload
    // so no-progress backoff never interferes.
    fx.mgr.setBrowserFootprintProviderForTesting([&]() {
        int remaining = 0;
        for (int tid : targets) {
            if (!fx.tabs.isTabUnloaded(tid))
                ++remaining;
        }
        quint64 const tabBytes = static_cast<quint64>(remaining) * 1000 * kMiB;
        return Ravel::CgroupFreezer::CgroupMemoryFootprint {
            .residentBytes = 1500 * kMiB + tabBytes,
            .swapBytes = 0,
            .shellResidentBytes = 1500 * kMiB,
            .shellSwapBytes = 0,
            .valid = true,
        };
    });
    fx.mgr.setTabMemoryProviderForTesting([](int) { return 1000 * kMiB; });

    // Trigger ONCE, then pump the Qt event loop for up to 7.5 s without calling sweep.
    expect(fx.mgr.runMemoryPressureCheckNow(), QStringLiteral("real-timer burst: first unload fires immediately"));
    QElapsedTimer wall;
    wall.start();
    while (wall.elapsed() < 7500) {
        if (fx.tabs.isTabUnloaded(t1) && fx.tabs.isTabUnloaded(t2) && fx.tabs.isTabUnloaded(t3))
            break;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(20);
    }
    expect(fx.tabs.isTabUnloaded(t1) && fx.tabs.isTabUnloaded(t2) && fx.tabs.isTabUnloaded(t3),
        QStringLiteral("real-timer burst: all 3 frozen tabs unloaded via PreciseTimer within 7.5s without calling sweep (elapsed=%1ms)")
            .arg(wall.elapsed()));
    expect(!fx.tabs.isTabUnloaded(active), QStringLiteral("real-timer burst: active tab untouched"));
}

void testRav70PageCacheExcludedAndNoProgressBackoff()
{
    constexpr quint64 kMiB = 1024ULL * 1024ULL;
    constexpr quint64 kGiB = 1024ULL * kMiB;

    // A. Disk page cache (active_file + inactive_file) in shell cgroup is subtracted from memory.current.
    {
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "freeze_after = \"2m\"\n"
            "psi_discard = true\n"
            "memory_budget = \"2gb\"\n"),
            /*fakeCgroupTree=*/true);
        Ravel::SleepDefaults defaults;
        defaults.today.unloadAfterMs = 2 * kHour;
        fx.mgr.setSleepDefaultsForTesting(defaults);

        int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
        int const t1 = fx.tabs.createTab(QStringLiteral("https://cache1.example"), false);
        int const t2 = fx.tabs.createTab(QStringLiteral("https://cache2.example"), false);
        fx.tabs.activateTab(active);
        fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) { return quint32(DiscardBlocker::None); }, [](int) { return true; });

        fx.mgr.freezer().adoptProcess(98301);
        fx.mgr.freezer().adoptProcess(98302);
        fx.mgr.freezer().adoptProcess(98303);
        fx.mgr.freezer().setTabPids(active, { 98301 }, 98301);
        fx.mgr.freezer().setTabPids(t1, { 98302 }, 98302);
        fx.mgr.freezer().setTabPids(t2, { 98303 }, 98303);
        fx.tabs.setTabLastActivatedMsForTesting(t1, fx.now - 5 * kMin);
        fx.tabs.setTabLastActivatedMsForTesting(t2, fx.now - 5 * kMin);
        fx.sweep();
        expect(fx.tabs.tabLifecycleState(t1) == QStringLiteral("frozen")
                && fx.tabs.tabLifecycleState(t2) == QStringLiteral("frozen"),
            QStringLiteral("page-cache test: tabs frozen"));

        // Shell cgroup has 5 GiB memory.current, of which 4 GiB inactive_file + 256 MiB active_file is
        // reclaimable disk cache (e.g. a 4 GB ISO download). Real anon+shmem = 768 MiB.
        QString const shellDir = fx.mgr.freezer().cgroupRoot()
            + QStringLiteral("/app.slice/ravel-shell-%1.scope").arg(static_cast<qint64>(fx.mgr.freezer().shellPid()));
        QDir().mkpath(shellDir);
        writeFileBytes(shellDir + QStringLiteral("/memory.current"), QByteArray::number(5 * kGiB) + "\n");
        writeFileBytes(shellDir + QStringLiteral("/memory.swap.current"), "0\n");
        writeFileBytes(shellDir + QStringLiteral("/memory.stat"),
            "anon " + QByteArray::number(768 * kMiB) + "\n"
            "active_file " + QByteArray::number(256 * kMiB) + "\n"
            "inactive_file " + QByteArray::number(4 * kGiB) + "\n");

        QString const dirActive = fakeScopeDir(fx.fakeRoot, fx.mgr.freezer(), 98301);
        QString const dir1 = fakeScopeDir(fx.fakeRoot, fx.mgr.freezer(), 98302);
        QString const dir2 = fakeScopeDir(fx.fakeRoot, fx.mgr.freezer(), 98303);
        writeFileBytes(dirActive + QStringLiteral("/memory.current"), QByteArray::number(200 * kMiB) + "\n");
        writeFileBytes(dir1 + QStringLiteral("/memory.current"), QByteArray::number(300 * kMiB) + "\n");
        writeFileBytes(dir1 + QStringLiteral("/memory.stat"), "inactive_file " + QByteArray::number(100 * kMiB) + "\n");
        writeFileBytes(dir2 + QStringLiteral("/memory.current"), QByteArray::number(200 * kMiB) + "\n");

        auto const fp = fx.mgr.readBrowserMemoryFootprint();
        // Shell: 5 GiB - 4.25 GiB = 768 MiB. Tabs: 200 + (300 - 100) + 200 = 600 MiB. Total = 1368 MiB < 2048 MiB.
        expect(fp.valid && fp.shellResidentBytes == 768 * kMiB && fp.residentBytes == (768 + 600) * kMiB,
            QStringLiteral("page-cache subtracted from shell and tab scopes (shell=%1M total=%2M)")
                .arg(fp.shellResidentBytes / kMiB).arg(fp.residentBytes / kMiB));
        expect(fx.mgr.tabMemoryBytes(t1) == 200 * kMiB,
            QStringLiteral("tabMemoryBytes also subtracts inactive_file (got %1M)").arg(fx.mgr.tabMemoryBytes(t1) / kMiB));

        fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
            return Ravel::PressureSample {
                .someAvg10 = 0.0, .fullAvg10 = 0.0,
                .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
                .swapFreeBytes = 8 * kGiB, .swapTotalBytes = 8 * kGiB,
            };
        });
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now) && !fx.tabs.isTabUnloaded(t1) && !fx.tabs.isTabUnloaded(t2),
            QStringLiteral("4 GB download page cache does NOT trigger false budget unloads"));
    }

    // B. Shell-only over budget (tabs hold < 25% of budget) and no-progress backoff.
    {
        Ravel::CgroupFreezer::CgroupMemoryFootprint fp;
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "freeze_after = \"2m\"\n"
            "psi_discard = true\n"
            "memory_budget = \"2gb\"\n"));
        Ravel::SleepDefaults defaults;
        defaults.today.unloadAfterMs = 2 * kHour;
        fx.mgr.setSleepDefaultsForTesting(defaults);

        int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
        int const t1 = fx.tabs.createTab(QStringLiteral("https://np1.example"), false);
        int const t2 = fx.tabs.createTab(QStringLiteral("https://np2.example"), false);
        int const t3 = fx.tabs.createTab(QStringLiteral("https://np3.example"), false);
        int const t4 = fx.tabs.createTab(QStringLiteral("https://np4.example"), false);
        fx.tabs.activateTab(active);
        fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) { return quint32(DiscardBlocker::None); }, [](int) { return true; });
        pid_t pid = 98350;
        for (int tid : { active, t1, t2, t3, t4 })
            fx.mgr.freezer().associateTabWithPid(tid, pid++);
        for (int tid : { t1, t2, t3, t4 })
            fx.tabs.setTabLastActivatedMsForTesting(tid, fx.now - 5 * kMin);
        fx.sweep();

        fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
            return Ravel::PressureSample {
                .someAvg10 = 0.0, .fullAvg10 = 0.0,
                .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
                .swapFreeBytes = 8 * kGiB, .swapTotalBytes = 8 * kGiB,
            };
        });
        fx.mgr.setBrowserFootprintProviderForTesting([&]() { return fp; });
        fx.mgr.setTabMemoryProviderForTesting([](int) { return 400 * kMiB; });

        // Shell alone holds 2.5 GiB while tabs hold only 200 MiB (< 512 MiB) -> skip budget-only unloads.
        fp = { .residentBytes = 2700 * kMiB, .swapBytes = 0, .shellResidentBytes = 2500 * kMiB, .shellSwapBytes = 0, .valid = true };
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now) && !fx.tabs.isTabUnloaded(t1),
            QStringLiteral("shell-only over budget skips unloading tiny sleeping tabs"));

        // Now tabs appear large (3 GiB total, shell 500 MiB), but footprint NEVER decreases after unloads ->
        // unloads 2 tabs, then backs off for 5 minutes leaving the rest untouched.
        fp = { .residentBytes = 3500 * kMiB, .swapBytes = 0, .shellResidentBytes = 500 * kMiB, .shellSwapBytes = 0, .valid = true };
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("no-progress: 1st unload runs"));
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("no-progress: 2nd unload runs"));
        fx.now += 2500;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now),
            QStringLiteral("no-progress: 3rd check backs off after 2 unloads without lowering footprint"));
        int unloadedCount = 0;
        for (int tid : { t1, t2, t3, t4 })
            unloadedCount += fx.tabs.isTabUnloaded(tid) ? 1 : 0;
        expect(unloadedCount == 2, QStringLiteral("no-progress backoff spared remaining 2 tabs (unloaded=%1)").arg(unloadedCount));

        // Still backed off 1 minute later; once footprint drops below budget and rises again, backoff resets.
        fx.now += 60 * 1000;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("no-progress backoff holds during 5m window"));
        fp.residentBytes = 1500 * kMiB;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("under budget clears backoff"));
        fp.residentBytes = 3500 * kMiB;
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now), QStringLiteral("budget unloads resume after backoff cleared"));

        // Opening-burst check: while a newly opened background tab is still awake and allocating,
        // a rising total footprint must NOT falsely trigger no-progress backoff!
        int const freshBurstTab = fx.tabs.createTab(QStringLiteral("https://fresh-burst.example"), false);
        int const t5 = fx.tabs.createTab(QStringLiteral("https://np5.example"), false);
        int const t6 = fx.tabs.createTab(QStringLiteral("https://np6.example"), false);
        fx.mgr.freezer().associateTabWithPid(freshBurstTab, 98360);
        fx.mgr.freezer().associateTabWithPid(t5, 98361);
        fx.mgr.freezer().associateTabWithPid(t6, 98362);
        fx.tabs.setTabLastActivatedMsForTesting(t5, fx.now - 5 * kMin);
        fx.tabs.setTabLastActivatedMsForTesting(t6, fx.now - 5 * kMin);
        fx.tabs.setTabLastActivatedMsForTesting(freshBurstTab, fx.now - 10 * 1000);
        fx.sweep();
        expect(fx.tabs.tabLifecycleState(freshBurstTab) == QStringLiteral("awake")
                && fx.tabs.tabLifecycleState(t5) == QStringLiteral("frozen")
                && fx.tabs.tabLifecycleState(t6) == QStringLiteral("frozen"),
            QStringLiteral("burst no-progress test: fresh tab awake, older tabs frozen"));
        // Footprint rises on every check as freshBurstTab allocates; all 3 remaining frozen tabs (t4/t5/t6) still unload!
        for (int step = 0; step < 3; ++step) {
            fx.now += 2500;
            fp.residentBytes += 200 * kMiB;
            expect(fx.mgr.runMemoryPressureCheckNow(fx.now),
                QStringLiteral("opening burst with awake background tab does not falsely back off (step %1)").arg(step));
        }
        expect(fx.tabs.isTabUnloaded(t5) && fx.tabs.isTabUnloaded(t6),
            QStringLiteral("burst no-progress test: frozen tabs unloaded despite rising footprint from awake tab"));
    }
}

void testRav70FrozenLoadingTieringAndEdgeCases()
{
    constexpr quint64 kMiB = 1024ULL * 1024ULL;
    constexpr quint64 kGiB = 1024ULL * kMiB;

    // A. Frozen+Loading stubborn stop-load backoff (60s) vs awake+Loading (< 10m).
    {
        QHash<int, quint32> blockers;
        int stopCalls = 0;
        Ravel::PressureSample sample {
            .someAvg10 = 0.0, .fullAvg10 = 0.0,
            .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
            .swapFreeBytes = 8 * kGiB, .swapTotalBytes = 8 * kGiB,
        };
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "freeze_after = \"2m\"\n"
            "psi_discard = true\n"
            "memory_budget = \"2gb\"\n"));
        Ravel::SleepDefaults defaults;
        defaults.today.unloadAfterMs = 2 * kHour;
        fx.mgr.setSleepDefaultsForTesting(defaults);

        int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
        int const frozenStubborn = fx.tabs.createTab(QStringLiteral("https://apnews-stuck.example"), false);
        int const awakeLoading = fx.tabs.createTab(QStringLiteral("https://fresh-load.example"), false);
        fx.tabs.activateTab(active);
        blockers = {
            { frozenStubborn, DiscardBlocker::Loading },
            { awakeLoading, DiscardBlocker::Loading },
        };
        fx.mgr.setDiscardSignalsForTesting(
            [&](int tabId, DiscardReason) { return blockers.value(tabId, DiscardBlocker::None); },
            [](int) { return true; });
        // Simulate async IPC where stopLoading does NOT immediately clear Loading.
        fx.mgr.setStopLoadingForTesting([&](int) { ++stopCalls; });

        fx.mgr.freezer().associateTabWithPid(active, 98401);
        fx.mgr.freezer().associateTabWithPid(frozenStubborn, 98402);
        fx.mgr.freezer().associateTabWithPid(awakeLoading, 98403);
        fx.tabs.setTabLastActivatedMsForTesting(frozenStubborn, fx.now - 3 * kMin);
        fx.tabs.setTabLastActivatedMsForTesting(awakeLoading, fx.now - 3 * kMin);
        fx.sweep();
        fx.mgr.thawTabNow(awakeLoading);

        fx.mgr.psiMonitor().setSampleProviderForTesting([&]() { return sample; });
        fx.mgr.setBrowserFootprintProviderForTesting([]() {
            return Ravel::CgroupFreezer::CgroupMemoryFootprint { .residentBytes = 3 * kGiB, .swapBytes = 0, .valid = true };
        });
        fx.mgr.setTabMemoryProviderForTesting([](int) { return 1500 * kMiB; });

        // First check: picks frozenStubborn, calls stopLoading, refreezes with 60s retry backoff.
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && stopCalls == 1 && !fx.tabs.isTabUnloaded(frozenStubborn)
                && fx.tabs.tabLifecycleState(frozenStubborn) == QStringLiteral("frozen"),
            QStringLiteral("frozen stubborn Loading tab gets stopLoading and refreezes on first attempt"));
        // 30s later: still in 60s retry backoff -> skipped.
        fx.now += 30 * 1000;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now) && !fx.tabs.isTabUnloaded(frozenStubborn),
            QStringLiteral("frozen stubborn Loading tab respects 60s retry backoff"));
        // 35s later (65s total): retry fires and unloads even though Loading stayed set!
        fx.now += 35 * 1000;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && fx.tabs.isTabUnloaded(frozenStubborn),
            QStringLiteral("frozen stubborn Loading tab unloads after 60s retry backoff"));
        // Even under low RAM (< 10%), awakeLoading (hidden ~4m < 10m) stays loaded.
        sample.memAvailableBytes = 2 * kGiB; // 6.7% < 10%
        fx.now += 2500;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now) && !fx.tabs.isTabUnloaded(awakeLoading),
            QStringLiteral("awake Loading tab hidden < 10m stays protected even under low RAM"));
    }

    // B. Tiering under soft budget (Today before Pinned/Folder/Tab-rule) vs low RAM (single pool by size).
    {
        QHash<int, quint64> sizes;
        Ravel::PressureSample sample {
            .someAvg10 = 0.0, .fullAvg10 = 0.0,
            .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
            .swapFreeBytes = 8 * kGiB, .swapTotalBytes = 8 * kGiB,
        };
        quint64 fpBytes = 5 * kGiB;
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "freeze_after = \"2m\"\n"
            "psi_discard = true\n"
            "memory_budget = \"2gb\"\n"));
        Ravel::SleepDefaults defaults;
        defaults.today.unloadAfterMs = 2 * kHour;
        fx.mgr.setSleepDefaultsForTesting(defaults);

        int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
        int const todaySmall = fx.tabs.createTab(QStringLiteral("https://today-small.example"), false);
        int const todayTiny = fx.tabs.createTab(QStringLiteral("https://today-tiny.example"), false);
        int const pinnedBig = fx.tabs.createTab(QStringLiteral("https://pinned-big.example"), false);
        fx.tabs.setTabPinned(pinnedBig, true);
        QString const folder = fx.tabs.createGroup(QStringLiteral("Work"), false);
        int const folderBig = fx.tabs.createTabInGroup(folder, QStringLiteral("https://folder-big.example"), false);
        int const tabOverrideBig = fx.tabs.createTab(QStringLiteral("https://override-big.example"), false);
        fx.tabs.setTabSleepLevel(tabOverrideBig, QStringLiteral("unload"), QStringLiteral("4h"));
        fx.tabs.activateTab(active);

        fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) { return quint32(DiscardBlocker::None); }, [](int) { return true; });
        sizes = {
            { todaySmall, 400 * kMiB },
            { todayTiny, 200 * kMiB },
            { pinnedBig, 2000 * kMiB },
            { folderBig, 2200 * kMiB },
            { tabOverrideBig, 2400 * kMiB },
        };
        fx.mgr.setTabMemoryProviderForTesting([&](int tid) { return sizes.value(tid, 0); });
        pid_t pid = 98450;
        for (int tid : { active, todaySmall, todayTiny, pinnedBig, folderBig, tabOverrideBig })
            fx.mgr.freezer().associateTabWithPid(tid, pid++);
        for (int tid : { todaySmall, todayTiny, pinnedBig, folderBig, tabOverrideBig })
            fx.tabs.setTabLastActivatedMsForTesting(tid, fx.now - 5 * kMin);
        fx.sweep();

        fx.mgr.psiMonitor().setSampleProviderForTesting([&]() { return sample; });
        fx.mgr.setBrowserFootprintProviderForTesting([&]() {
            return Ravel::CgroupFreezer::CgroupMemoryFootprint { .residentBytes = fpBytes, .swapBytes = 0, .valid = true };
        });

        // Under soft budget: todaySmall (400 MiB) goes BEFORE 2+ GiB Pinned/Folder/Tab-override tabs!
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && fx.tabs.isTabUnloaded(todaySmall) && !fx.tabs.isTabUnloaded(tabOverrideBig),
            QStringLiteral("soft budget tiering unloads Today tab before larger Pinned/Folder/Override tabs"));
        fpBytes -= 400 * kMiB;
        // Under real low RAM (< 10%): single pool largest-first, so tabOverrideBig (2400 MiB) beats todayTiny (200 MiB)!
        sample.memAvailableBytes = 2 * kGiB; // 6.7% < 10%
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && fx.tabs.isTabUnloaded(tabOverrideBig) && !fx.tabs.isTabUnloaded(todayTiny),
            QStringLiteral("low RAM uses single largest-first pool across Today and Pinned/Override tabs"));
        // Back to soft budget: remaining Today tab (todayTiny) goes before folderBig/pinnedBig, then folderBig (2200M) before pinnedBig (2000M).
        sample.memAvailableBytes = 20 * kGiB;
        fpBytes -= 1000 * kMiB;
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && fx.tabs.isTabUnloaded(todayTiny),
            QStringLiteral("soft budget clears last Today tab before retained tier"));
        fpBytes -= 200 * kMiB;
        fx.now += 2500;
        expect(fx.mgr.runMemoryPressureCheckNow(fx.now) && fx.tabs.isTabUnloaded(folderBig) && !fx.tabs.isTabUnloaded(pinnedBig),
            QStringLiteral("within retained tier, largest frozen tab unloads first"));
    }

    // C. Edge cases: footprint.valid == false, and memory_budget = "off" (with psi_discard = false skips footprint read).
    {
        int footprintCalls = 0;
        Ravel::CgroupFreezer::CgroupMemoryFootprint fp { .residentBytes = 10 * kGiB, .swapBytes = 4 * kGiB, .valid = false };
        LifecycleFixture fx(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "freeze_after = \"2m\"\n"
            "psi_discard = true\n"
            "memory_budget = \"2gb\"\n"));
        int const active = fx.tabs.createTab(QStringLiteral("https://active.example"), true);
        int const t1 = fx.tabs.createTab(QStringLiteral("https://edge1.example"), false);
        fx.tabs.activateTab(active);
        fx.mgr.setDiscardSignalsForTesting([](int, DiscardReason) { return quint32(DiscardBlocker::None); }, [](int) { return true; });
        fx.mgr.freezer().associateTabWithPid(active, 98501);
        fx.mgr.freezer().associateTabWithPid(t1, 98502);
        fx.tabs.setTabLastActivatedMsForTesting(t1, fx.now - 5 * kMin);
        fx.sweep();
        fx.mgr.psiMonitor().setSampleProviderForTesting([]() {
            return Ravel::PressureSample {
                .someAvg10 = 0.0, .fullAvg10 = 0.0,
                .memAvailableBytes = 20 * kGiB, .memTotalBytes = 30 * kGiB,
                .swapFreeBytes = 500 * kMiB, .swapTotalBytes = 8 * kGiB, // low swap
            };
        });
        fx.mgr.setBrowserFootprintProviderForTesting([&]() {
            ++footprintCalls;
            return fp;
        });

        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now) && !fx.tabs.isTabUnloaded(t1),
            QStringLiteral("footprint.valid == false triggers neither budget nor swap guard"));

        // memory_budget = "off" with valid 10 GiB footprint and healthy swap -> no unload.
        fx.cfg.loadFromTomlStrings(QStringLiteral(
            "[lifecycle]\n"
            "enabled = true\n"
            "freeze_after = \"2m\"\n"
            "psi_discard = false\n"
            "memory_budget = \"off\"\n"));
        fp.valid = true;
        int const callsBefore = footprintCalls;
        expect(!fx.mgr.runMemoryPressureCheckNow(fx.now) && !fx.tabs.isTabUnloaded(t1) && footprintCalls == callsBefore,
            QStringLiteral("memory_budget = 'off' with psi_discard = false skips footprint read and unloads nothing"));
    }
}

void testRav161MediaWakeRestoreScript()
{
    QString const ytUrl = QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ");
    QString const plainUrl = QStringLiteral("https://example.com/video");

    auto makeSnap = [](QString const& url, double sec, bool paused, bool fromDisk, bool resumePlayback) {
        DiscardSnapshot snap;
        snap.url = url;
        snap.valid = true;
        snap.fromDisk = fromDisk;
        snap.resumePlayback = resumePlayback;
        snap.resumePlaybackSeq = resumePlayback ? 77 : 0;
        Ravel::CapturedMedia m;
        m.tag = QStringLiteral("video");
        m.index = 0;
        m.currentTime = sec;
        m.paused = paused;
        snap.media.append(m);
        return snap;
    };

    // No media >= 1s: early guard is empty.
    {
        DiscardSnapshot empty;
        empty.valid = true;
        empty.url = ytUrl;
        expect(DiscardSnapshot::buildEarlyMediaGuardScript(empty).isEmpty(),
            QStringLiteral("RAV-161: early media guard is empty when snapshot has no media"));
    }

    // Discarded while PAUSED on YouTube: early guard blocks autoplay before loadFinished,
    // restores muted state only for the primary media element, and restore script has timeInUrl=true and no wasPlaying.
    {
        DiscardSnapshot const snap = makeSnap(ytUrl, 83.7, /*paused=*/true, /*fromDisk=*/false, /*resumePlayback=*/false);
        QString const guard = DiscardSnapshot::buildEarlyMediaGuardScript(snap, /*allowAutoResumePlaying=*/true);
        QString const restore = DiscardSnapshot::buildRestoreScript(snap, /*userAlreadyActed=*/false, /*allowAutoResumePlaying=*/true);
        expect(guard.contains(QStringLiteral("\"blockAutoplay\":true"))
                && guard.contains(QStringLiteral("\"muted\":false"))
                && guard.contains(QStringLiteral("isPrimary(this)"))
                && guard.contains(QStringLiteral("__ravelReleaseMediaGuard")),
            QStringLiteral("RAV-161: paused YouTube snapshot arms early autoplay guard scoped to primary media element"));
        expect(restore.contains(QStringLiteral("\"timeInUrl\":true"))
                && restore.contains(QStringLiteral("\"isPrimary\":true"))
                && !restore.contains(QStringLiteral("\"wasPlaying\":true")),
            QStringLiteral("RAV-161: paused YouTube restore marks timeInUrl and does not auto-resume playback"));
    }

    // Discarded while PLAYING in-session on YouTube, woken ON SCREEN by the user:
    // early guard does not block play, restore script carries wasPlaying=true (never saved to disk).
    {
        DiscardSnapshot const snap = makeSnap(ytUrl, 83.7, /*paused=*/false, /*fromDisk=*/false, /*resumePlayback=*/false);
        QString const guard = DiscardSnapshot::buildEarlyMediaGuardScript(snap, /*allowAutoResumePlaying=*/true);
        QString const restore = DiscardSnapshot::buildRestoreScript(snap, /*userAlreadyActed=*/false, /*allowAutoResumePlaying=*/true);
        QByteArray const diskJson = QJsonDocument(snap.toResumeJson()).toJson(QJsonDocument::Compact);
        expect(guard.contains(QStringLiteral("\"blockAutoplay\":false")),
            QStringLiteral("RAV-161: playing YouTube snapshot woken on screen does not block autoplay in early guard"));
        expect(restore.contains(QStringLiteral("\"timeInUrl\":true")) && restore.contains(QStringLiteral("\"wasPlaying\":true"))
                && !restore.contains(QStringLiteral("\"play\":{")),
            QStringLiteral("RAV-161: playing YouTube restore on screen resumes playback without fake RAV-30 play request"));
        expect(!diskJson.contains("wasPlaying") && !diskJson.contains("paused"),
            QStringLiteral("RAV-161: playing state is never persisted to session.json"));
    }

    // Discarded while PLAYING in-session on YouTube, woken in BACKGROUND / by agent (default allowAutoResumePlaying=false):
    // early guard MUST block autoplay and restore MUST stay paused (no background sound).
    {
        DiscardSnapshot const snap = makeSnap(ytUrl, 83.7, /*paused=*/false, /*fromDisk=*/false, /*resumePlayback=*/false);
        QString const guard = DiscardSnapshot::buildEarlyMediaGuardScript(snap, /*allowAutoResumePlaying=*/false);
        QString const restore = DiscardSnapshot::buildRestoreScript(snap, /*userAlreadyActed=*/false, /*allowAutoResumePlaying=*/false);
        expect(guard.contains(QStringLiteral("\"blockAutoplay\":true")),
            QStringLiteral("RAV-161: playing tab woken in background/by agent arms early autoplay guard"));
        expect(!restore.contains(QStringLiteral("\"wasPlaying\":true")),
            QStringLiteral("RAV-161: playing tab woken in background/by agent stays paused"));
    }

    // RAV-30 explicit Play request (resumePlayback=true) still allows playing even when woken in another Space.
    {
        DiscardSnapshot const snap = makeSnap(ytUrl, 83.7, /*paused=*/true, /*fromDisk=*/false, /*resumePlayback=*/true);
        QString const guard = DiscardSnapshot::buildEarlyMediaGuardScript(snap, /*allowAutoResumePlaying=*/false);
        QString const restore = DiscardSnapshot::buildRestoreScript(snap, /*userAlreadyActed=*/false, /*allowAutoResumePlaying=*/false);
        expect(guard.contains(QStringLiteral("\"blockAutoplay\":false")) && restore.contains(QStringLiteral("\"play\":{")),
            QStringLiteral("RAV-161: RAV-30 explicit Play wake still allows playback"));
    }

    // Restored from disk (session restart): never auto-resumes playback even if woken on screen.
    {
        DiscardSnapshot const snap = makeSnap(ytUrl, 83.7, /*paused=*/false, /*fromDisk=*/true, /*resumePlayback=*/false);
        QString const guard = DiscardSnapshot::buildEarlyMediaGuardScript(snap, /*allowAutoResumePlaying=*/true);
        QString const restore = DiscardSnapshot::buildRestoreScript(snap, /*userAlreadyActed=*/false, /*allowAutoResumePlaying=*/true);
        expect(guard.contains(QStringLiteral("\"blockAutoplay\":true")),
            QStringLiteral("RAV-161: session-restored snapshot keeps early autoplay guard armed"));
        expect(!restore.contains(QStringLiteral("\"wasPlaying\":true")),
            QStringLiteral("RAV-161: session-restored snapshot stays paused"));
    }

    // Pre-load user interaction sets mediaUserActed ONLY — never seeds post-restore userActed
    // (form-submit guard stays armed during field restore and for 1s after).
    {
        DiscardSnapshot const snap = makeSnap(plainUrl, 83.7, /*paused=*/true, /*fromDisk=*/false, /*resumePlayback=*/false);
        QString const restore = DiscardSnapshot::buildRestoreScript(snap, /*userAlreadyActed=*/true, /*allowAutoResumePlaying=*/true);
        expect(restore.contains(QStringLiteral("\"timeInUrl\":false"))
                && restore.contains(QStringLiteral("\"mediaUserActed\":true"))
                && !restore.contains(QStringLiteral("\"userActed\":true"))
                && restore.contains(QStringLiteral("let userActed = false;"))
                && restore.contains(QStringLiteral("let restoringFields = false;")),
            QStringLiteral("RAV-161: pre-load interaction sets mediaUserActed without disabling post-restore form submit guard"));
    }
}

// ---------------------------------------------------------------------------------------------
// RAV-75: Ravel started before the session's service manager (or the session bus itself) was there.
// Qt keeps one session bus per process, so each case runs in a child of its own, on a private bus.
// ---------------------------------------------------------------------------------------------

#if defined(RAVEL_HAS_QT_DBUS)
bool waitFor(std::function<bool()> const& done, int timeoutMs = 60000)
{
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return true;
}

QString findDbusDaemon()
{
    QString daemon = QStandardPaths::findExecutable(QStringLiteral("dbus-daemon"));
#    if defined(RAVEL_TEST_DBUS_DAEMON)
    if (daemon.isEmpty() && QFileInfo::exists(QString::fromUtf8(RAVEL_TEST_DBUS_DAEMON)))
        daemon = QString::fromUtf8(RAVEL_TEST_DBUS_DAEMON);
#    endif
    if (daemon.isEmpty()) {
        daemon = QStandardPaths::findExecutable(QStringLiteral("dbus-daemon"),
            { QStringLiteral("/run/current-system/sw/bin"), QStringLiteral("/usr/bin"), QStringLiteral("/bin") });
    }
    return daemon;
}

// Stands in for the user's systemd: remembers which scopes it was asked for, and can be busy.
class FakeServiceManager : public QDBusVirtualObject {
public:
    int ignoreNext { 0 }; // calls left without an answer
    int ignored { 0 };
    QStringList scopesAsked;

    QString introspect(QString const&) const override { return {}; }
    bool handleMessage(QDBusMessage const& message, QDBusConnection const& connection) override
    {
        if (message.member() != QStringLiteral("StartTransientUnit"))
            return false;
        if (ignoreNext > 0) {
            --ignoreNext;
            ++ignored;
            return true;
        }
        scopesAsked.append(message.arguments().value(0).toString());
        return connection.send(message.createReply(QVariant::fromValue(QDBusObjectPath(QStringLiteral("/job/1")))));
    }
};

bool startPrivateBus(QProcess& bus, QString const& socket)
{
    QString const config = socket + QStringLiteral(".conf");
    QFile file(config);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QStringLiteral(
        "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
        "<busconfig><type>session</type><listen>unix:path=%1</listen><auth>EXTERNAL</auth>"
        "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n")
                   .arg(socket).toUtf8());
    file.close();
    bus.setProgram(findDbusDaemon());
    bus.setArguments({ QStringLiteral("--config-file=") + config, QStringLiteral("--nofork"), QStringLiteral("--nopidfile") });
    bus.start();
    return bus.waitForStarted(30000);
}

int rav75Child(QString const& kind, QString const& busDir, QString const& realBus)
{
    // Read by D-Bus on first use, so before anything touches it.
    QString const socket = busDir + QStringLiteral("/bus");
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=" + QFile::encodeName(socket));
    QProcess bus;
    QProcess renderer;
    QProcess spare;
    renderer.start(QStringLiteral("sleep"), { QStringLiteral("600") });
    spare.start(QStringLiteral("sleep"), { QStringLiteral("600") });
    expect(renderer.waitForStarted(30000) && spare.waitForStarted(30000), QStringLiteral("RAV-75: stand-in renderers start"));

    auto connectFake = [&](FakeServiceManager& manager) {
        QString const address = QStringLiteral("unix:path=") + socket;
        QString const name = QStringLiteral("rav75-fake-manager");
        bool const connected = waitFor([&]() {
            if (QDBusConnection::connectToBus(address, name).isConnected())
                return true;
            QDBusConnection::disconnectFromBus(name);
            return false;
        });
        QDBusConnection fake(name);
        expect(connected && fake.registerVirtualObject(QStringLiteral("/org/freedesktop/systemd1"), &manager),
            QStringLiteral("RAV-75: the stand-in service manager is on the bus"));
        return fake;
    };
    auto freezeWithRealManager = [&](CgroupFreezer& freezer) {
        pid_t const pid = static_cast<pid_t>(renderer.processId());
        expect(waitFor([&]() { return freezer.isPidPlaced(pid) && freezer.isPidPlaced(static_cast<pid_t>(spare.processId())); }),
            QStringLiteral("RAV-75: processes that were already running get their scopes"));
        freezer.setTabFreezeEligible(1, true);
        expect(waitFor([&]() { return freezer.isTabFrozen(1); }), QStringLiteral("RAV-75: and the tab really freezes"));
        freezer.thawTab(1);
    };

    if (kind != QStringLiteral("late-bus") && kind != QStringLiteral("late-real-bus"))
        expect(startPrivateBus(bus, socket) && waitFor([&]() { return QFileInfo::exists(socket); }), QStringLiteral("RAV-75: private bus starts"));

    FakeServiceManager manager;
    int changes = 0;
    if (kind == QStringLiteral("late-manager") || kind == QStringLiteral("busy-manager")) {
        QDBusConnection fake = connectFake(manager);
        bool const busy = kind == QStringLiteral("busy-manager");
        if (busy) {
            manager.ignoreNext = 1;
            fake.registerService(QStringLiteral("org.freedesktop.systemd1"));
        }
        CgroupFreezer freezer;
        QObject::connect(&freezer, &CgroupFreezer::backendChanged, &freezer, [&]() { ++changes; });
        expect(freezer.isAvailable() == busy, QStringLiteral("RAV-75: freezing is on at the start only if the manager is there"));
        freezer.setTabPids(1, { static_cast<pid_t>(renderer.processId()) }, static_cast<pid_t>(renderer.processId()));
        if (busy) {
            expect(waitFor([&]() { return changes >= 2; }) && manager.ignored == 1,
                QStringLiteral("RAV-75: a manager too busy to answer in time turns freezing off, and its next answer turns it back on"));
        } else {
            expect(freezer.support() == CgroupFreezer::Support::WaitingForSession, QStringLiteral("RAV-75: without a manager yet, Ravel waits for it"));
            freezer.adoptProcess(static_cast<pid_t>(spare.processId()));
            fake.registerService(QStringLiteral("org.freedesktop.systemd1"));
        }
        expect(waitFor([&]() { return freezer.isAvailable(); }) && changes >= 1 && freezer.support() == CgroupFreezer::Support::Working,
            QStringLiteral("RAV-75: freezing turns on once the service manager is there"));
        expect(waitFor([&]() { return manager.scopesAsked.size() >= (busy ? 1 : 2); }),
            QStringLiteral("RAV-75: every process that was already running gets a scope then (asked for %1)").arg(manager.scopesAsked.size()));
    } else {
        CgroupFreezer freezer;
        expect(!freezer.isAvailable() && freezer.support() == CgroupFreezer::Support::WaitingForSession,
            QStringLiteral("RAV-75: without a session bus yet, Ravel waits for it"));
        freezer.setTabPids(1, { static_cast<pid_t>(renderer.processId()) }, static_cast<pid_t>(renderer.processId()));
        freezer.adoptProcess(static_cast<pid_t>(spare.processId()));
        if (kind == QStringLiteral("late-real-bus")) {
            expect(QFile::link(realBus, socket), QStringLiteral("RAV-75: the real session bus appears"));
            expect(waitFor([&]() { return freezer.isAvailable(); }), QStringLiteral("RAV-75: freezing turns on once the real bus is there"));
            freezeWithRealManager(freezer);
        } else {
            expect(startPrivateBus(bus, socket), QStringLiteral("RAV-75: private bus starts late"));
            QDBusConnection fake = connectFake(manager);
            fake.registerService(QStringLiteral("org.freedesktop.systemd1"));
            expect(waitFor([&]() { return freezer.isAvailable(); }), QStringLiteral("RAV-75: freezing turns on when the bus and then the manager arrive"));
            expect(waitFor([&]() { return manager.scopesAsked.size() >= 2; }), QStringLiteral("RAV-75: processes already running get their scopes"));
        }
        freezer.releaseAllScopes();
    }

    for (QProcess* p : { &renderer, &spare, &bus }) {
        p->kill();
        p->waitForFinished(30000);
    }
    return g_failures == 0 ? 0 : 1;
}

void testFreezingTurnsOnWhenTheSessionArrivesLate()
{
    if (!QFileInfo::exists(QStringLiteral("/sys/fs/cgroup/cgroup.controllers")) || !QFileInfo::exists(QStringLiteral("/run/systemd/system"))
        || CgroupFreezer::isNestedPidNamespace([]() { QFile f(QStringLiteral("/proc/self/status")); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }())) {
        std::cout << "SKIP: RAV-75 late session tests: this computer can't freeze tabs at all\n";
        return;
    }
    expect(!findDbusDaemon().isEmpty(), QStringLiteral("RAV-75: dbus-daemon found for the private bus"));
    QStringList kinds { QStringLiteral("late-manager"), QStringLiteral("late-bus"), QStringLiteral("busy-manager") };
    // With a real user session here, one case ends in a really frozen process.
    QString const realBus = QStringLiteral("/run/user/%1/bus").arg(::getuid());
    bool const realManager = QFileInfo::exists(realBus)
        && QFileInfo::exists(QStringLiteral("/run/user/%1/systemd/private").arg(::getuid()));
    if (realManager)
        kinds.append(QStringLiteral("late-real-bus"));
    else
        std::cout << "SKIP: RAV-75 late-real-bus: no user session here\n";

    // Each waits on its own events, so they run side by side.
    struct Child {
        QString kind;
        QTemporaryDir dir;
        QProcess process;
    };
    std::vector<std::unique_ptr<Child>> children;
    for (QString const& kind : kinds) {
        auto child = std::make_unique<Child>();
        child->kind = kind;
        child->process.setProcessChannelMode(QProcess::ForwardedChannels);
        child->process.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--rav75-child"), kind, child->dir.path(), realBus });
        children.push_back(std::move(child));
    }
    for (auto& child : children) {
        bool const finished = child->process.waitForFinished(300000);
        expect(finished && child->process.exitStatus() == QProcess::NormalExit && child->process.exitCode() == 0,
            QStringLiteral("RAV-75: %1 (exit %2)").arg(child->kind).arg(child->process.exitCode()));
    }
}
#endif

void testFreezeNoteSaysWhyInPlainWords()
{
    TabLifecycleManager lifecycle(true);
    auto noteFor = [&](CgroupFreezer::Support support) {
        lifecycle.freezer().setSupportForTesting(support);
        return lifecycle.freezeNote();
    };
    QString const waiting = noteFor(CgroupFreezer::Support::WaitingForSession);
    QString const cant = noteFor(CgroupFreezer::Support::CantWork);
    QString const stopped = noteFor(CgroupFreezer::Support::Stopped);
    expect(noteFor(CgroupFreezer::Support::Working).isEmpty(), QStringLiteral("RAV-75: no note while freezing works"));
    expect(waiting.contains(QStringLiteral("turns on by itself")) && cant.contains(QStringLiteral("on this computer"))
            && stopped.contains(QStringLiteral("Restart Ravel")),
        QStringLiteral("RAV-75: each reason has its own note"));
    for (QString const& note : { waiting, cant, stopped }) {
        for (QString const& jargon : { QStringLiteral("cgroup"), QStringLiteral("systemd"), QStringLiteral("D-Bus"), QStringLiteral("backend") })
            expect(!note.contains(jargon, Qt::CaseInsensitive), QStringLiteral("RAV-75: plain words only: %1").arg(note));
    }
}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-lifecycle-tests"));

#if defined(RAVEL_HAS_QT_DBUS)
    if (argc >= 5 && QByteArray(argv[1]) == "--rav75-child")
        return rav75Child(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]));
    testFreezingTurnsOnWhenTheSessionArrivesLate();
#endif
    testFreezeNoteSaysWhyInPlainWords();
    testCgroupPathAndEventsParsing();
    testPidRefcounting();
    testPsiTriggerFormattingAndCooldown();
    testDiscardSnapshotFilteringAndSizeCap();
    testLifecycleManagerExemptionsSweepAndPsiSelection();
    testAsyncCgroupEventsLagAndNestedThaw();
    testRav42AgentBusyExemptionAndBackgroundWake();
    testWholeTabFreezeInFakeCgroupTree();
    testSharedRendererNeverFrozenWhileVisible();
    testUpstreamBlockersKeepTabsLoaded();
    testPsiPrefersTabsWhoseDiscardEndsAProcess();
    testStuckLoadingTabStillUnloadsAndBigTabsGoFirst();
    testStoppedButStillLoadingTabRefreezesBacksOffAndUnloads();
    testDeclinedCanStopLoadingRefreezesAndBacksOff();
    testFormResultUnloadsOnlyUnderMemoryPressure();
    testActivationThawsEveryProcessBeforeShowing();
    testVisibleGuardUsesFreshProcessSets();
    testNonTabViewsKeepTheirProcessesAwake();
    testRavelSideBlockersKeepTabsLoaded();
    testEarlyPlacementAndNoMoves();
    testMediaHelperSharesItsRenderersScope();
    testSleepPolicyResolverTable();
    testSleepLevelsOnSimulatedClock();
    testRuleLevelsFromTheRulesFile();
    testLegacyDiscardAfterStillApplies();
    testConfigSleepTablesAndMigration();
    testFrozenTabsCompressAfterAMinute();
    testOneReclaimPerSweep();
    testDozeSqueezesMemoryAndBacksOff();
    testPsiStormUnloadsCalmly();
    testFreezeTabsUnloadOnlyAsLastResort();
    testSessionRoundTripOfSleepLevels();
    testStaleScopeUnitsAreFoundSafely();
    testCrashedShellScopesAreThawedThenStopped();
    testEarlyPlacementFollowsLifecycleSwitch();
    testQueuedReclaimIsSkippedWhenTheTabWakes();
    testSmartResumeSnapshotV2();
    testResumeTimeUrls();
    testResumePointSurvivesSessionRestart();
    testSandboxedSpaceSavesNoResumePoint();
    testSensitiveFieldsAndRestoreGuard();
    testSleepWordsAndMeterTable();
    testMemorySamplerFairSplitOnFakeProc();
    testMemorySamplerMatchesSmapsRollup();
    testMemorySamplerLeavesOutPlaceholders();
    testHelperLauncherPinsWaitsAndCleansUp();
    testMenuInfoAndKindDefaults();
    testRav30MediaWakeFromAnotherSpace();
    testRav70MemoryBudgetAndSwapGuard();
    testRav70RealTimerBurstUnloadsWithoutSweep();
    testRav70PageCacheExcludedAndNoProgressBackoff();
    testRav70FrozenLoadingTieringAndEdgeCases();
    testRav161MediaWakeRestoreScript();

    if (g_failures > 0) {
        std::cerr << g_failures << " lifecycle test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-lifecycle-tests passed!\n";
    return 0;
}
