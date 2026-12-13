#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/DiscardSnapshot.h"
#include "lifecycle/PsiMemoryMonitor.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <cmath>
#include <iostream>
#include <unistd.h>

using Ravel::CgroupFreezer;
using Ravel::DiscardSnapshot;
using Ravel::PsiMemoryMonitor;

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

    expect(CgroupFreezer::expectedScopeName(shellPid, childPid) == QStringLiteral("ravel-tab-4242-9001.scope"),
        QStringLiteral("expectedScopeName formats shellPid-targetPid"));
    expect(CgroupFreezer::expectedScopeName(shellPid, shellPid).isEmpty(),
        QStringLiteral("expectedScopeName rejects self pid"));
    expect(CgroupFreezer::expectedScopeName(shellPid, 1).isEmpty(),
        QStringLiteral("expectedScopeName rejects pid 1"));
    expect(CgroupFreezer::expectedScopeName(shellPid, 0).isEmpty(),
        QStringLiteral("expectedScopeName rejects pid 0"));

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

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-lifecycle-tests"));

    testCgroupPathAndEventsParsing();
    testPidRefcounting();
    testPsiTriggerFormattingAndCooldown();
    testDiscardSnapshotFilteringAndSizeCap();

    if (g_failures > 0) {
        std::cerr << g_failures << " lifecycle test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-lifecycle-tests passed!\n";
    return 0;
}
