#include "config/RavelConfig.h"
#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/DiscardSnapshot.h"
#include "lifecycle/PsiMemoryMonitor.h"
#include "lifecycle/TabLifecycleManager.h"
#include "media/MediaController.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>

#include <cmath>
#include <iostream>
#include <unistd.h>

using Ravel::CgroupFreezer;
using Ravel::DiscardReason;
using Ravel::DiscardSnapshot;
namespace DiscardBlocker = Ravel::DiscardBlocker;
using Ravel::LifecycleState;
using Ravel::MediaController;
using Ravel::PsiMemoryMonitor;
using Ravel::RavelConfig;
using Ravel::TabLifecycleManager;
using Ravel::TabManager;

namespace {

int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

void testCgroupPathAndEventsParsing()
{
    pid_t const shellPid = 4242;
    pid_t const childPid = 9001;

    // RAV-48: one scope per TAB (ravel-tab-<shellPid>-<tabId>.scope), holding every process of the tab.
    expect(CgroupFreezer::expectedScopeName(shellPid, childPid) == QStringLiteral("ravel-tab-4242-9001.scope"),
        QStringLiteral("expectedScopeName formats shellPid-tabId"));
    expect(CgroupFreezer::expectedScopeName(shellPid, 0) == QStringLiteral("ravel-tab-4242-0.scope"),
        QStringLiteral("expectedScopeName accepts tab id 0"));
    expect(CgroupFreezer::expectedScopeName(shellPid, -1).isEmpty(),
        QStringLiteral("expectedScopeName rejects negative tab ids"));
    expect(CgroupFreezer::expectedScopeName(1, 5).isEmpty(),
        QStringLiteral("expectedScopeName rejects shell pid 1"));
    expect(CgroupFreezer::expectedScopeName(0, 5).isEmpty(),
        QStringLiteral("expectedScopeName rejects shell pid 0"));

    QByteArray const procCgroup = "0::/user.slice/user-1000.slice/user@1000.service/app.slice/ravel-tab-4242-9001.scope\n";
    QString const relPath = CgroupFreezer::parseCgroupV2RelativePath(procCgroup);
    expect(relPath == QStringLiteral("/user.slice/user-1000.slice/user@1000.service/app.slice/ravel-tab-4242-9001.scope"),
        QStringLiteral("parseCgroupV2RelativePath extracts unified hierarchy path"));
    expect(CgroupFreezer::validateScopeCgroupPath(relPath, shellPid, childPid),
        QStringLiteral("valid scope path accepted"));

    // Reject path traversal, root, parent, wrong PIDs, trailing slash, control chars.
    QStringList const badPaths = {
        QString(),
        QStringLiteral("/"),
        QStringLiteral("/user.slice/user-1000.slice/user@1000.service"),
        QStringLiteral("/user.slice/../ravel-tab-4242-9001.scope"),
        QStringLiteral("/user.slice/ravel-tab-4242-9001.scope/"),
        QStringLiteral("/user.slice//ravel-tab-4242-9001.scope"),
        QStringLiteral("user.slice/ravel-tab-4242-9001.scope"),
        QStringLiteral("/user.slice/ravel-tab-4242-9002.scope"),
        QStringLiteral("/user.slice/ravel-tab-9999-9001.scope"),
        QStringLiteral("/user.slice/ravel-tab-4242-9001.scope/sub"),
        QStringLiteral("/user.slice/ravel-tab-4242-9001.scope\n"),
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
    expect(!mgr.canFreezeTab(pinnedTab), QStringLiteral("canFreezeTab false for pinned tab"));
    expect(!mgr.canFreezeTab(essentialTab), QStringLiteral("canFreezeTab false for essential tab"));
    expect(!mgr.canFreezeTab(folderTab), QStringLiteral("canFreezeTab false for folder tab"));
    expect(!mgr.canFreezeTab(audioTab), QStringLiteral("canFreezeTab false for audible tab"));
    expect(!mgr.canFreezeTab(agentTab), QStringLiteral("canFreezeTab false for agentActive tab"));
    expect(!mgr.canFreezeTab(settingsTab), QStringLiteral("canFreezeTab false for internal settings tab"));

    for (int exemptId : { activeTab, splitPartner, pinnedTab, essentialTab, folderTab, audioTab, agentTab, settingsTab }) {
        expect(!mgr.freezeTabNow(exemptId),
            QStringLiteral("freezeTabNow refuses exempt tab %1 cleanly").arg(exemptId));
        expect(tabs.tabLifecycleState(exemptId) != QStringLiteral("frozen"),
            QStringLiteral("exempt tab %1 never enters Frozen state").arg(exemptId));
    }
    expect(frozenPids.isEmpty(), QStringLiteral("no exempt tab PID was ever frozen"));

    // Make all background tabs appear idle for 5 minutes (> 2m freeze, < 30m discard)
    qint64 const fiveMinAgo = fakeNow - 5LL * 60LL * 1000LL;
    qint64 const tenMinAgo = fakeNow - 10LL * 60LL * 1000LL;
    for (int tid : { splitPartner, pinnedTab, essentialTab, folderTab, audioTab, agentTab, settingsTab })
        tabs.setTabLastActivatedMsForTesting(tid, tenMinAgo);
    tabs.setTabLastActivatedMsForTesting(idleBg1, tenMinAgo); // older
    tabs.setTabLastActivatedMsForTesting(idleBg2, fiveMinAgo); // newer

    mgr.runLifecycleSweepNow(fakeNow);

    expect(tabs.tabLifecycleState(idleBg1) == QStringLiteral("frozen"), QStringLiteral("idleBg1 frozen after 5m+"));
    expect(tabs.tabLifecycleState(idleBg2) == QStringLiteral("frozen"), QStringLiteral("idleBg2 frozen after 5m"));
    expect(mgr.frozenTabCount() == 2, QStringLiteral("frozenTabCount == 2 (got %1)").arg(mgr.frozenTabCount()));

    // Verify every single exemption!
    expect(tabs.tabLifecycleState(activeTab) == QStringLiteral("active"), QStringLiteral("active tab exempt"));
    expect(tabs.tabLifecycleState(splitPartner) != QStringLiteral("frozen"), QStringLiteral("visible Split View pane exempt"));
    expect(tabs.tabLifecycleState(pinnedTab) != QStringLiteral("frozen"), QStringLiteral("pinned tab exempt"));
    expect(tabs.tabLifecycleState(essentialTab) != QStringLiteral("frozen"), QStringLiteral("essential tab exempt"));
    expect(tabs.tabLifecycleState(folderTab) != QStringLiteral("frozen"), QStringLiteral("folder tab exempt when exempt_pinned=true"));
    expect(tabs.tabLifecycleState(audioTab) != QStringLiteral("frozen"), QStringLiteral("audible tab exempt"));
    expect(tabs.tabLifecycleState(agentTab) != QStringLiteral("frozen"), QStringLiteral("agentActive tab exempt"));
    expect(tabs.tabLifecycleState(settingsTab) != QStringLiteral("frozen"), QStringLiteral("internal ravel://settings tab exempt"));

    // Verify PSI pressure picks oldest frozen tab first (idleBg1 before idleBg2)
    expect(mgr.selectPsiDiscardCandidate() == idleBg1, QStringLiteral("PSI selects oldest frozen tab first"));
    expect(mgr.psiMonitor().simulateMemoryPressureForTesting(30.0), QStringLiteral("PSI pulse fires"));
    expect(tabs.tabLifecycleState(idleBg1) == QStringLiteral("discarded") && tabs.isTabUnloaded(idleBg1),
        QStringLiteral("PSI discarded oldest frozen tab idleBg1"));
    expect(tabs.tabLifecycleState(idleBg2) == QStringLiteral("frozen"),
        QStringLiteral("PSI sheds only 1 tab per pressure pulse (idleBg2 still frozen)"));
    expect(mgr.discardedTabCount() == 1 && mgr.frozenTabCount() == 1,
        QStringLiteral("counts updated to 1 frozen, 1 discarded"));

    // Activating frozen tab synchronously thaws it!
    tabs.activateTab(idleBg2);
    expect(!frozenPids.contains(61004) && tabs.tabLifecycleState(idleBg2) == QStringLiteral("active"),
        QStringLiteral("activating frozen tab immediately thaws its PID and marks active"));

    // Verify Stage-2 snapshot is NEVER written into serializeSessionToJson()!
    tabs.activateTab(activeTab);
    DiscardSnapshot secretCheck;
    secretCheck.url = QStringLiteral("https://bg2.example");
    secretCheck.scrollY = 420.0;
    secretCheck.valid = true;
    tabs.discardTabWithSnapshot(idleBg2, secretCheck);
    QByteArray const sessionBytes = QJsonDocument(tabs.serializeSessionToJson()).toJson(QJsonDocument::Compact);
    expect(!sessionBytes.contains("discardSnapshot") && !sessionBytes.contains("420"),
        QStringLiteral("Stage-2 snapshot is strictly in memory and NEVER serialized into session.json"));

    // Verify Polish 1: becoming exempt clears freeze eligibility, and disabling lifecycle clears all eligibility!
    int const bg3 = tabs.createTab(QStringLiteral("https://bg3.example"), false);
    int const bg4 = tabs.createTab(QStringLiteral("https://bg4.example"), false);
    mgr.freezer().associateTabWithPid(bg3, 61020);
    mgr.freezer().associateTabWithPid(bg4, 61020); // shared PID
    mgr.freezer().setTabFreezeEligible(bg3, true);
    expect(mgr.freezer().isTabFreezeEligible(bg3), QStringLiteral("bg3 marked freeze-eligible"));
    // Pinning bg3 makes it exempt -> enforceExemptionsNow must clear its freeze eligibility!
    tabs.setTabPinned(bg3, true);
    expect(!mgr.freezer().isTabFreezeEligible(bg3),
        QStringLiteral("enforceExemptionsNow clears freeze eligibility when tab becomes pinned/exempt"));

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

QString fakeScopeDir(QTemporaryDir const& root, CgroupFreezer const& freezer, int tabId)
{
    return QDir(root.path()).canonicalPath() + QStringLiteral("/app.slice/")
        + CgroupFreezer::expectedScopeName(freezer.shellPid(), tabId);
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

    QString const dir = fakeScopeDir(root, freezer, tab);
    QSet<pid_t> const procs = readProcsFile(dir + QStringLiteral("/cgroup.procs"));
    expect(procs == QSet<pid_t>({ mainPid, iframeA, iframeB }),
        QStringLiteral("all three processes of the hidden tab are in its scope's cgroup.procs (got %1)").arg(procs.size()));
    expect(freezer.cgroupDirForTab(tab) == dir, QStringLiteral("scope dir is ravel-tab-<shell>-<tab>.scope"));
    expect(readFileTrimmed(dir + QStringLiteral("/cgroup.freeze")) == "1",
        QStringLiteral("the tab's scope has cgroup.freeze = 1"));
    expect(freezer.isTabFrozen(tab) && freezer.isPidFrozen(iframeA) && freezer.isPidFrozen(iframeB),
        QStringLiteral("main renderer and both iframe renderers report frozen"));

    // A new iframe process appearing while frozen joins the same (frozen) scope.
    pid_t const iframeC = 71004;
    freezer.setTabPids(tab, { mainPid, iframeA, iframeB, iframeC }, mainPid);
    expect(readProcsFile(dir + QStringLiteral("/cgroup.procs")).contains(iframeC),
        QStringLiteral("a new iframe process is added to the tab's scope"));

    // Thawing the tab writes 0 synchronously.
    expect(freezer.thawTab(tab), QStringLiteral("thawTab succeeds"));
    expect(readFileTrimmed(dir + QStringLiteral("/cgroup.freeze")) == "0" && !freezer.isTabFrozen(tab),
        QStringLiteral("thawTab writes cgroup.freeze = 0 synchronously"));

    // Containment: nothing outside <root>/app.slice/ravel-tab-<shell>-<tab>.scope was created.
    QStringList const slices = QDir(root.path() + QStringLiteral("/app.slice")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    expect(slices == QStringList { CgroupFreezer::expectedScopeName(freezer.shellPid(), tab) },
        QStringLiteral("only the tab's own scope exists in the fake tree"));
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
    QString const hiddenDir = fakeScopeDir(root, freezer, hiddenTab);
    expect(!readProcsFile(hiddenDir + QStringLiteral("/cgroup.procs")).contains(shared),
        QStringLiteral("the shared renderer is not placed in the hidden tab's scope"));
    expect(freezer.isPidFreezeRequested(hiddenIframe),
        QStringLiteral("the hidden tab's own iframe renderer still freezes"));

    // Now the other way round: a hidden, frozen tab's iframe process starts hosting part of a tab
    // the user sees. Its scope thaws at once, the process moves to the visible tab's own unfrozen
    // scope, and the rest of the hidden tab freezes again.
    int const frozenTab = 23;
    int const shownTab = 24;
    pid_t const frozenMain = 73001;
    pid_t const embed = 73002;
    freezer.setTabPids(frozenTab, { frozenMain, embed }, frozenMain);
    freezer.setTabFreezeEligible(frozenTab, true);
    QString const frozenDir = fakeScopeDir(root, freezer, frozenTab);
    expect(freezer.isPidFreezeRequested(embed) && readProcsFile(frozenDir + QStringLiteral("/cgroup.procs")).contains(embed),
        QStringLiteral("embed process frozen inside the hidden tab's scope"));

    bool sawEmbedFrozenWhileShown = false;
    QObject::connect(&freezer, &CgroupFreezer::pidFrozenChanged, &freezer, [&](qint64 pid, bool frozen) {
        if (pid == embed && frozen && freezer.isTabVisible(shownTab))
            sawEmbedFrozenWhileShown = true;
    });
    freezer.setVisibleTabs({ visibleTab, shownTab });
    freezer.setTabPids(shownTab, { 74001, embed }, 74001);
    expect(!freezer.isPidFreezeRequested(embed) && !sawEmbedFrozenWhileShown,
        QStringLiteral("embed process thawed as soon as a visible tab hosts it, and never re-frozen"));
    QString const shownDir = fakeScopeDir(root, freezer, shownTab);
    expect(readProcsFile(shownDir + QStringLiteral("/cgroup.procs")).contains(embed)
            && !readProcsFile(frozenDir + QStringLiteral("/cgroup.procs")).contains(embed),
        QStringLiteral("embed process moved to the visible tab's own (unfrozen) scope"));
    expect(readFileTrimmed(shownDir + QStringLiteral("/cgroup.freeze")) == "0",
        QStringLiteral("the visible tab's scope stays thawed"));
    expect(freezer.isTabFrozen(frozenTab) && readFileTrimmed(frozenDir + QStringLiteral("/cgroup.freeze")) == "1",
        QStringLiteral("the hidden tab refreezes without the shared process"));
}

struct LifecycleFixture {
    RavelConfig cfg { false };
    TabManager tabs;
    MediaController media;
    qint64 now { 50'000'000 };
    QSet<pid_t> frozenPids;
    TabLifecycleManager mgr { true };

    explicit LifecycleFixture(QString const& toml)
    {
        cfg.loadFromTomlStrings(toml);
        tabs.setConfigForTesting(&cfg);
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabs);
        mgr.setClockForTesting([this]() { return now; });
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

}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-lifecycle-tests"));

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
    testActivationThawsEveryProcessBeforeShowing();

    if (g_failures > 0) {
        std::cerr << g_failures << " lifecycle test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-lifecycle-tests passed!\n";
    return 0;
}
