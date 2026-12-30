#include "config/RavelConfig.h"
#include "model/HistoryStore.h"
#include "model/TabManager.h"
#include "model/TextMatch.h"
#include "palette/LauncherDiscovery.h"
#include "palette/PaletteProvider.h"
#include "palette/PaletteServer.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

using Ravel::DetectedLauncher;
using Ravel::LauncherDiscovery;
using Ravel::PaletteItemResult;
using Ravel::PaletteProvider;
using Ravel::PaletteServer;
using Ravel::RavelConfig;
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

void writeFile(QString const& path, QByteArray const& bytes, bool executable = false)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(bytes);
        f.flush();
        f.close();
        if (executable)
            ::chmod(QFile::encodeName(path).constData(), 0755);
    }
}

mode_t pathMode(QString const& path)
{
    struct stat st {};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0)
        return 0;
    return st.st_mode & 07777;
}

void testLauncherDiscoveryAllNineAndSymlinkPreservation()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const binDir = tmp.filePath(QStringLiteral("bin"));
    QString const storeDir = tmp.filePath(QStringLiteral("nix-store"));
    QDir().mkpath(binDir);
    QDir().mkpath(storeDir);

    QStringList const binaries = {
        QStringLiteral("anyrun"),
        QStringLiteral("tofi"),
        QStringLiteral("krunner"),
        QStringLiteral("wofi"),
        QStringLiteral("rofi"),
        QStringLiteral("vicinae"),
        QStringLiteral("walker"),
        QStringLiteral("runic"),
    };
    for (QString const& bin : binaries)
        writeFile(binDir + QLatin1Char('/') + bin, "#!/bin/sh\nexit 0\n", true);

    // Symlink fuzzel to a store path and verify non-canonical path is preserved!
    QString const realFuzzel = storeDir + QStringLiteral("/fuzzel-wrapped");
    writeFile(realFuzzel, "#!/bin/sh\nexit 0\n", true);
    QString const linkFuzzel = binDir + QStringLiteral("/fuzzel");
    expect(QFile::link(realFuzzel, linkFuzzel), QStringLiteral("symlink fuzzel"));

    // Non-executable file should be ignored in a separate test dir.
    QString const nonExecDir = tmp.filePath(QStringLiteral("nonexec"));
    writeFile(nonExecDir + QStringLiteral("/rofi"), "not executable", false);
    expect(LauncherDiscovery::discover({ nonExecDir }).isEmpty(),
        QStringLiteral("non-executable files are ignored"));

    QVector<DetectedLauncher> const found = LauncherDiscovery::discover({ binDir });
    expect(found.size() == 9, QStringLiteral("discovered all 9 launchers (got %1)").arg(found.size()));

    QStringList const expectedOrder = {
        QStringLiteral("runic"),
        QStringLiteral("walker"),
        QStringLiteral("vicinae"),
        QStringLiteral("fuzzel"),
        QStringLiteral("rofi"),
        QStringLiteral("wofi"),
        QStringLiteral("krunner"),
        QStringLiteral("tofi"),
        QStringLiteral("anyrun"),
    };
    for (int i = 0; i < std::min(static_cast<int>(found.size()), static_cast<int>(expectedOrder.size())); ++i) {
        expect(found.at(i).id == expectedOrder.at(i),
            QStringLiteral("priority[%1] == %2 (got %3)").arg(i).arg(expectedOrder.at(i), found.at(i).id));
        expect(!found.at(i).name.isEmpty(), QStringLiteral("launcher %1 has display name").arg(found.at(i).id));
        expect(!found.at(i).commandSnippet.isEmpty(), QStringLiteral("launcher %1 has command snippet").arg(found.at(i).id));
    }

    // Verify fuzzel preserves clean non-canonical symlink path.
    expect(found.at(3).id == QStringLiteral("fuzzel") && found.at(3).program == QDir::cleanPath(linkFuzzel),
        QStringLiteral("fuzzel keeps non-canonical path: got '%1'").arg(found.at(3).program));

    // Verify runic-palette alternate binary works too.
    QString const altDir = tmp.filePath(QStringLiteral("alt"));
    writeFile(altDir + QStringLiteral("/runic-palette"), "#!/bin/sh\nexit 0\n", true);
    QVector<DetectedLauncher> const altFound = LauncherDiscovery::discover({ altDir });
    expect(altFound.size() == 1 && altFound.first().id == QStringLiteral("runic"),
        QStringLiteral("runic-palette alternate binary detected as runic"));
}

void testFuzzyRankingAndKindFiltering()
{
    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const workId = mgr.createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
    int const t1 = mgr.createTab(QStringLiteral("https://github.com/ravel-browser/ravel"), true, -1, true);
    int const t2 = mgr.createTab(QStringLiteral("https://docs.rs/serde/latest/serde/"), false, -1, true);
    mgr.setTabPinned(t2, true);
    int const t3 = mgr.createTabInWorkspace(workId, QStringLiteral("https://news.ycombinator.com/"), false);
    int const t4 = mgr.createTab(QStringLiteral("https://example.org/archive-me"), false, -1, true);
    mgr.setTabLastActiveMsForTesting(t4, 1); // very old -> archived on pass
    int const archivedCount = mgr.runAutoArchivePass(1000LL * 60 * 60 * 48);
    expect(archivedCount >= 1, QStringLiteral("archived old tab for palette archive test"));

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    // Fuzzy ranking: exact prefix > word-boundary > substring > subsequence
    int const sExact = PaletteProvider::scoreFuzzyMatch(QStringLiteral("github"), QStringLiteral("GitHub"));
    int const sPrefix = PaletteProvider::scoreFuzzyMatch(QStringLiteral("git"), QStringLiteral("GitHub Repository"));
    int const sWord = PaletteProvider::scoreFuzzyMatch(QStringLiteral("repo"), QStringLiteral("GitHub Repository"));
    int const sSubstr = PaletteProvider::scoreFuzzyMatch(QStringLiteral("thub"), QStringLiteral("GitHub Repository"));
    int const sFuzzy = PaletteProvider::scoreFuzzyMatch(QStringLiteral("ghr"), QStringLiteral("GitHub Repository"));
    expect(sExact > sPrefix && sPrefix > sWord && sWord > sSubstr && sSubstr > sFuzzy && sFuzzy > 0,
        QStringLiteral("fuzzy score hierarchy exact(%1)>prefix(%2)>word(%3)>substr(%4)>fuzzy(%5)>0")
            .arg(sExact)
            .arg(sPrefix)
            .arg(sWord)
            .arg(sSubstr)
            .arg(sFuzzy));

    // Search tabs across all Spaces
    int const tEss = mgr.createTab(QStringLiteral("https://nullbee.com/"), false, -1, true);
    mgr.setTabEssential(tEss, true);
    int const tFrozen = mgr.createTab(QStringLiteral("https://frozen.example/"), false, -1, true);
    mgr.setTabPinned(tFrozen, true);
    mgr.setTabLifecycleState(tFrozen, Ravel::LifecycleState::Frozen);
    int const tUnloaded = mgr.createTab(QStringLiteral("https://unloaded.example/"), false, -1, true);
    mgr.unloadTab(tUnloaded);
    mgr.activateTab(t1);

    auto const allTabs = provider.searchItems(QString(), QStringLiteral("tabs"), 40);
    expect(allTabs.size() == 6, QStringLiteral("6 open tabs across all Spaces (got %1)").arg(allTabs.size()));
    bool sawWorkTab = false;
    bool sawPinnedBadge = false;
    bool sawActiveBadge = false;
    bool sawPinnedRole = false;
    bool sawActiveRole = false;
    bool sawEssentialRole = false;
    bool sawFrozenAsleepRole = false;
    bool sawUnloadedAsleepRole = false;
    bool sawAwakeNotAsleepRole = false;
    for (PaletteItemResult const& item : allTabs) {
        expect(item.kind == QStringLiteral("tab"), QStringLiteral("tabs filter only returns tabs"));
        QVariantMap const vm = item.toVariantMap();
        if (item.id == QStringLiteral("tab:%1").arg(t3) && item.workspace == QStringLiteral("Work"))
            sawWorkTab = true;
        if (item.id == QStringLiteral("tab:%1").arg(t2)) {
            if (item.badges.contains(QStringLiteral("Pinned")))
                sawPinnedBadge = true;
            if (item.isPinned && !item.isEssential && !item.isActive
                && vm.value(QStringLiteral("isPinned")).toBool()
                && !vm.value(QStringLiteral("isEssential")).toBool()
                && !vm.value(QStringLiteral("isActive")).toBool())
                sawPinnedRole = true;
        }
        if (item.id == QStringLiteral("tab:%1").arg(t1)) {
            if (item.badges.contains(QStringLiteral("Active")))
                sawActiveBadge = true;
            if (item.isActive && !item.isAsleep
                && vm.value(QStringLiteral("isActive")).toBool()
                && !vm.value(QStringLiteral("isAsleep")).toBool()) {
                sawActiveRole = true;
                sawAwakeNotAsleepRole = true;
            }
        }
        if (item.id == QStringLiteral("tab:%1").arg(tEss)) {
            if (item.isEssential && !item.isAsleep
                && vm.value(QStringLiteral("isEssential")).toBool()
                && !vm.value(QStringLiteral("isAsleep")).toBool())
                sawEssentialRole = true;
        }
        if (item.id == QStringLiteral("tab:%1").arg(tFrozen)) {
            if (item.isPinned && item.isAsleep
                && vm.value(QStringLiteral("isPinned")).toBool()
                && vm.value(QStringLiteral("isAsleep")).toBool())
                sawFrozenAsleepRole = true;
        }
        if (item.id == QStringLiteral("tab:%1").arg(tUnloaded)) {
            if (!item.isPinned && !item.isEssential && item.isAsleep
                && !vm.value(QStringLiteral("isPinned")).toBool()
                && !vm.value(QStringLiteral("isEssential")).toBool()
                && vm.value(QStringLiteral("isAsleep")).toBool())
                sawUnloadedAsleepRole = true;
        }
    }
    expect(sawWorkTab, QStringLiteral("search finds tabs in non-active Spaces"));
    expect(sawPinnedBadge, QStringLiteral("pinned tab carries Pinned badge"));
    expect(sawActiveBadge, QStringLiteral("active tab carries Active badge"));
    expect(sawPinnedRole && sawActiveRole && sawEssentialRole
            && sawFrozenAsleepRole && sawUnloadedAsleepRole && sawAwakeNotAsleepRole,
        QStringLiteral("RAV-136: PaletteItemResult boolean roles accurate (pin=%1 act=%2 ess=%3 frz=%4 unl=%5 awake=%6)")
            .arg(sawPinnedRole).arg(sawActiveRole).arg(sawEssentialRole)
            .arg(sawFrozenAsleepRole).arg(sawUnloadedAsleepRole).arg(sawAwakeNotAsleepRole));

    // Kind filters: spaces, actions, archive
    auto const spaces = provider.searchItems(QString(), QStringLiteral("spaces"), 40);
    expect(spaces.size() == 2, QStringLiteral("2 spaces returned (got %1)").arg(spaces.size()));

    auto const actions = provider.searchItems(QStringLiteral("set"), QStringLiteral("actions"), 40);
    expect(!actions.isEmpty() && actions.first().id == QStringLiteral("action:settings"),
        QStringLiteral("query 'set' ranks action:settings first"));

    auto const archives = provider.searchItems(QStringLiteral("example.org"), QStringLiteral("archive"), 40);
    expect(archives.size() == 1 && archives.first().kind == QStringLiteral("archive"),
        QStringLiteral("archived tab searchable by URL/host"));

    // Limit clamping
    auto const limited = provider.searchItems(QString(), QStringLiteral("all"), 3);
    expect(limited.size() == 3, QStringLiteral("limit=3 caps output to 3 items"));

    // Invalid kind returns empty
    expect(provider.searchItems(QString(), QStringLiteral("bogus"), 40).isEmpty(),
        QStringLiteral("invalid kind returns empty"));

    // History integration with stable SHA-256 URL IDs (RAV-35 Must-Fix #2)
    Ravel::HistoryStore history(/*standaloneForTesting=*/true);
    history.recordVisit(QStringLiteral("https://wiki.nixos.org/wiki/Wayland"), QStringLiteral("NixOS Wayland Wiki"), {}, QStringLiteral("default"), 1700000001000LL);
    provider.setHistoryStoreForTesting(&history);
    auto const histOnly = provider.searchItems(QStringLiteral("wayland"), QStringLiteral("history"), 20);
    QString const expectedStableId = QStringLiteral("history:%1")
        .arg(Ravel::HistoryStore::stableIdForUrl(QStringLiteral("https://wiki.nixos.org/wiki/Wayland")));
    expect(histOnly.size() == 1
            && histOnly.first().id == expectedStableId
            && histOnly.first().kind == QStringLiteral("history")
            && histOnly.first().badges.contains(QStringLiteral("History")),
        QStringLiteral("history kind surfaces stable history:<16-hex> items with History badge"));

    // Record a brand-new visit (shifting the front of the history list!) and execute the previously listed ID:
    // MUST still open the exact original Wayland URL, never the newly shifted entry!
    history.recordVisit(QStringLiteral("https://brand-new.example/shifted"), QStringLiteral("Brand New Visit"), {}, QStringLiteral("default"), 1700000009000LL);
    int const tabsBeforeHist = mgr.rowCount();
    QVariantMap const resHist = provider.execute(histOnly.first().id);
    expect(resHist.value(QStringLiteral("ok")).toBool()
            && mgr.rowCount() == tabsBeforeHist + 1
            && mgr.activeUrl() == QStringLiteral("https://wiki.nixos.org/wiki/Wayland"),
        QStringLiteral("executing previously listed stable history ID after list shift still opens the exact original URL"));
    expect(!provider.execute(QStringLiteral("history:0")).value(QStringLiteral("ok")).toBool()
            && !provider.execute(QStringLiteral("history:-1")).value(QStringLiteral("ok")).toBool()
            && !provider.execute(QStringLiteral("history:deadbeefdeadbeef")).value(QStringLiteral("ok")).toBool(),
        QStringLiteral("positional and unknown history IDs are rejected"));
    provider.setHistoryStoreForTesting(nullptr);
}

void testExecuteAndAllowListSecurity()
{
    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const workId = mgr.createWorkspace(QStringLiteral("Work"));
    int const t1 = mgr.createTab(QStringLiteral("https://one.example"), true, -1, true);
    int const t2 = mgr.createTabInWorkspace(workId, QStringLiteral("https://two.example"), false);
    int const t3 = mgr.createTab(QStringLiteral("https://arch.example"), false, -1, true);
    mgr.setTabLastActiveMsForTesting(t3, 1);
    mgr.runAutoArchivePass(1000LL * 60 * 60 * 48);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    // 1. Switch tab across Spaces
    QVariantMap const resTab = provider.execute(QStringLiteral("tab:%1").arg(t2));
    expect(resTab.value(QStringLiteral("ok")).toBool(), QStringLiteral("execute tab:<id> succeeds"));
    expect(mgr.activeTabId() == t2 && mgr.activeWorkspaceId() == workId,
        QStringLiteral("tab:<id> activates tab and switches to its Space"));

    // 2. Switch Space back to default
    QVariantMap const resSpace = provider.execute(QStringLiteral("space:default"));
    expect(resSpace.value(QStringLiteral("ok")).toBool(), QStringLiteral("execute space:default succeeds"));
    expect(mgr.activeWorkspaceId() == QStringLiteral("default"), QStringLiteral("space:default switched workspace"));

    // 3. Restore archived tab
    auto const archived = provider.searchItems(QString(), QStringLiteral("archive"), 10);
    expect(!archived.isEmpty(), QStringLiteral("archived tab present"));
    int const countBeforeRestore = mgr.rowCount();
    QVariantMap const resArch = provider.execute(archived.first().id);
    expect(resArch.value(QStringLiteral("ok")).toBool() && mgr.rowCount() == countBeforeRestore + 1,
        QStringLiteral("archive:<id> restores archived tab"));

    // 4. Actions: toggle-theme, new-tab, open-archive signal, settings signal
    QString const themeBefore = cfg.themeMode();
    QVariantMap const resTheme = provider.execute(QStringLiteral("action:toggle-theme"));
    expect(resTheme.value(QStringLiteral("ok")).toBool() && cfg.themeMode() != themeBefore,
        QStringLiteral("action:toggle-theme cycles theme mode"));

    int const countBeforeNew = mgr.rowCount();
    QVariantMap const resNewDirect = provider.execute(QStringLiteral("action:new-tab"));
    expect(resNewDirect.value(QStringLiteral("ok")).toBool()
            && mgr.rowCount() == countBeforeNew
            && mgr.startPageState() == QStringLiteral("draft"),
        QStringLiteral("RAV-67: action:new-tab opens draft without creating an empty tab row"));
    mgr.cancelDraft();

    int newTabSignals = 0;
    QObject::connect(&provider, &PaletteProvider::newTabRequested, [&]() { ++newTabSignals; });
    QVariantMap const resNew = provider.execute(QStringLiteral("action:new-tab"));
    expect(resNew.value(QStringLiteral("ok")).toBool()
            && newTabSignals == 1
            && mgr.rowCount() == countBeforeNew,
        QStringLiteral("RAV-67: action:new-tab emits newTabRequested when connected"));

    int archiveSignals = 0;
    QObject::connect(&provider, &PaletteProvider::openArchiveRequested, [&]() { ++archiveSignals; });
    expect(provider.execute(QStringLiteral("action:open-archive")).value(QStringLiteral("ok")).toBool()
            && archiveSignals == 1,
        QStringLiteral("action:open-archive emits openArchiveRequested"));

    int settingsSignals = 0;
    QObject::connect(&provider, &PaletteProvider::openSettingsRequested, [&](QString const&) { ++settingsSignals; });
    expect(provider.execute(QStringLiteral("action:settings")).value(QStringLiteral("ok")).toBool()
            && settingsSignals == 1,
        QStringLiteral("action:settings emits openSettingsRequested"));

    // 4b. RAV-45: reader-mode appears in action list and reports "No active tab" when no tabs exist
    {
        auto const readerItems = provider.searchItems(QStringLiteral("reader"), QStringLiteral("actions"), 20);
        bool hasReaderAction = false;
        for (auto const& item : readerItems) {
            if (item.id == QStringLiteral("action:reader-mode"))
                hasReaderAction = true;
        }
        expect(hasReaderAction, QStringLiteral("action:reader-mode appears in palette actions"));

        TabManager emptyMgr;
        emptyMgr.setConfigForTesting(&cfg);
        PaletteProvider emptyProvider(/*standaloneForTesting=*/true);
        emptyProvider.bind(&emptyMgr, &cfg);
        QVariantMap const noTabRes = emptyProvider.execute(QStringLiteral("action:reader-mode"));
        expect(!noTabRes.value(QStringLiteral("ok")).toBool()
                && noTabRes.value(QStringLiteral("message")).toString() == QStringLiteral("No active tab"),
            QStringLiteral("action:reader-mode returns 'No active tab' when there is no active tab"));
    }

    // 5. Security: disallow unknown, malformed, shell-injection, or arbitrary URL IDs
    QStringList const badIds = {
        QString(),
        QStringLiteral("tab:0"),
        QStringLiteral("tab:-1"),
        QStringLiteral("tab:99999"),
        QStringLiteral("tab:1;rm -rf /"),
        QStringLiteral("space:does-not-exist"),
        QStringLiteral("archive:does-not-exist"),
        QStringLiteral("action:shell-exec"),
        QStringLiteral("action:open-url"),
        QStringLiteral("ravel://settings"),
        QStringLiteral("javascript:alert(1)"),
        QStringLiteral("file:///etc/passwd"),
        QStringLiteral("tab:%1\n").arg(t1),
    };
    for (QString const& bad : badIds) {
        QVariantMap const r = provider.execute(bad);
        expect(!r.value(QStringLiteral("ok")).toBool(),
            QStringLiteral("disallowed itemId '%1' rejected").arg(bad));
    }
}

void testAutoDisableExternalLauncherLogic()
{
    QTemporaryDir tmp;
    QString const binDir = tmp.filePath(QStringLiteral("bin"));
    writeFile(binDir + QStringLiteral("/walker"), "#!/bin/sh\nexit 0\n", true);
    writeFile(binDir + QStringLiteral("/fuzzel"), "#!/bin/sh\nexit 0\n", true);

    RavelConfig cfg(false);
    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(nullptr, &cfg);
    provider.setLauncherSearchDirsForTesting({ binDir });

    expect(provider.topDetectedLauncherId() == QStringLiteral("walker"),
        QStringLiteral("top detected launcher is walker"));
    expect(provider.effectivePaletteProvider() == QStringLiteral("builtin"),
        QStringLiteral("default provider stays builtin"));
    expect(provider.builtinPaletteActive(), QStringLiteral("builtin active by default"));

    cfg.setPaletteProvider(QStringLiteral("auto"));
    // RAV-57 M5: palette.sock doesn't depend on automation (off here), so the launcher takes over.
    expect(!cfg.automationEnabled(), QStringLiteral("automation is off"));
    expect(provider.effectivePaletteProvider() == QStringLiteral("walker"),
        QStringLiteral("auto resolves to walker"));
    expect(!provider.builtinPaletteActive(),
        QStringLiteral("auto->walker disables builtin when disable_builtin_when_external=true"));
    expect(provider.activeLauncherCommand() == QStringLiteral("ravel launchers connect -- walker"),
        QStringLiteral("activeLauncherCommand returns walker snippet"));

    cfg.setPaletteDisableBuiltinWhenExternal(false);
    expect(provider.builtinPaletteActive(),
        QStringLiteral("builtin stays active when disable_builtin_when_external=false"));

    cfg.setPaletteProvider(QStringLiteral("none"));
    expect(!provider.builtinPaletteActive(), QStringLiteral("provider=none disables builtin"));
}

void testPaletteServerSecurityPermissionsAndSub10msLatency()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    RavelConfig cfg(false);
    cfg.setPaletteEnabled(true);
    // palette.sock follows only the launcher switch (RAV-57 M5): automation stays off here.
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const workId = mgr.createWorkspace(QStringLiteral("Work"));
    int const t1 = mgr.createTab(QStringLiteral("https://ravelbrowser.com"), true, -1, true);
    int const t2 = mgr.createTabInWorkspace(workId, QStringLiteral("https://nixos.org"), false);
    for (int i = 0; i < 20; ++i)
        mgr.createTab(QStringLiteral("https://tab-%1.example.com/page").arg(i), false, -1, true);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    PaletteServer server;
    server.setProvider(&provider);
    server.setConfig(&cfg);

    // 1. Refuse pre-existing insecure directory (0755) without mutating its permissions.
    QString const insecureDir = tmp.filePath(QStringLiteral("insecure"));
    QDir().mkpath(insecureDir);
    ::chmod(QFile::encodeName(insecureDir).constData(), 0755);
    QString err;
    expect(!server.startListening(insecureDir + QStringLiteral("/palette.sock"), &err),
        QStringLiteral("refuses pre-existing 0755 socket dir"));
    expect(pathMode(insecureDir) == 0755,
        QStringLiteral("does not chmod pre-existing insecure dir"));

    // 2. Clean new 0700 dir & 0600 socket perms.
    QString const sockPath = tmp.filePath(QStringLiteral("priv/palette.sock"));
    expect(server.startListening(sockPath, &err),
        QStringLiteral("starts listening cleanly: %1").arg(err));
    expect(pathMode(tmp.filePath(QStringLiteral("priv"))) == 0700,
        QStringLiteral("created socket dir has 0700 perms"));
    expect(pathMode(sockPath) == 0600,
        QStringLiteral("socket file has 0600 perms"));

    // 3. Stale socket recovery after crash (unbind without unlink).
    server.stop();
    expect(!QFileInfo::exists(sockPath), QStringLiteral("stop unlinks owned socket"));
    {
        int const staleFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        QByteArray const utf8 = QFile::encodeName(sockPath);
        std::memcpy(addr.sun_path, utf8.constData(), static_cast<size_t>(utf8.size()));
        expect(::bind(staleFd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) == 0,
            QStringLiteral("create stale socket"));
        ::close(staleFd);
    }
    expect(server.startListening(sockPath, &err),
        QStringLiteral("recovers stale socket cleanly: %1").arg(err));

    // 3b. Live-peer refusal: a second PaletteServer on the same socket path refuses cleanly
    // without unlinking or clobbering the active listener!
    {
        PaletteServer secondServer;
        secondServer.setProvider(&provider);
        secondServer.setConfig(&cfg);
        QString err2;
        bool alreadyRunning = false;
        expect(!secondServer.startListening(sockPath, &err2, &alreadyRunning),
            QStringLiteral("second PaletteServer refuses active socket path"));
        expect(alreadyRunning, QStringLiteral("second PaletteServer reports alreadyRunning=true"));
        expect(server.isListening() && QFileInfo::exists(sockPath),
            QStringLiteral("first PaletteServer socket remains intact after live-peer refusal"));
    }

    // 4. 25 consecutive palette_list queries + exec + security error checks from worker thread.
    std::atomic<bool> workerDone { false };
    bool workerOk = true;
    QString workerDiag;
    std::vector<double> latenciesMs;

    std::thread clientThread([&]() {
        // 25 latency-measured list queries
        QByteArray const listReq = R"({"version":1,"id":1,"command":{"type":"palette_list","query":"nix","kind":"all","limit":20}})";
        for (int i = 0; i < 25; ++i) {
            auto const t0 = std::chrono::steady_clock::now();
            QByteArray resp;
            QString reqErr;
            bool const sent = PaletteServer::sendRawRequest(sockPath, listReq, resp, &reqErr, 2000);
            auto const t1c = std::chrono::steady_clock::now();
            double const ms = std::chrono::duration<double, std::milli>(t1c - t0).count();
            latenciesMs.push_back(ms);
            if (!sent) {
                workerOk = false;
                workerDiag = QStringLiteral("list query %1 failed: %2").arg(i).arg(reqErr);
                break;
            }
            QJsonObject const doc = QJsonDocument::fromJson(resp).object();
            QJsonObject const res = doc.value(QStringLiteral("result")).toObject();
            QJsonArray const items = res.value(QStringLiteral("payload")).toObject().value(QStringLiteral("items")).toArray();
            if (res.value(QStringLiteral("status")).toString() != QStringLiteral("ok") || items.isEmpty()) {
                workerOk = false;
                workerDiag = QStringLiteral("unexpected list response: %1").arg(QString::fromUtf8(resp));
                break;
            }
        }

        // palette_exec valid tab switch
        if (workerOk) {
            QByteArray const execReq = QStringLiteral(R"({"version":1,"id":2,"command":{"type":"palette_exec","item_id":"tab:%1"}})")
                                           .arg(t2)
                                           .toUtf8();
            QByteArray resp;
            QString reqErr;
            if (!PaletteServer::sendRawRequest(sockPath, execReq, resp, &reqErr, 2000)) {
                workerOk = false;
                workerDiag = QStringLiteral("exec failed: %1").arg(reqErr);
            } else {
                QJsonObject const res = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
                if (res.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                    workerOk = false;
                    workerDiag = QStringLiteral("exec rejected: %1").arg(QString::fromUtf8(resp));
                }
            }
        }

        // palette_launchers
        if (workerOk) {
            QByteArray const launchReq = R"({"version":1,"id":3,"command":{"type":"palette_launchers"}})";
            QByteArray resp;
            if (!PaletteServer::sendRawRequest(sockPath, launchReq, resp, nullptr, 2000)) {
                workerOk = false;
                workerDiag = QStringLiteral("launchers query failed");
            } else {
                QJsonObject const res = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
                if (res.value(QStringLiteral("status")).toString() != QStringLiteral("ok")
                    || res.value(QStringLiteral("payload")).toObject().value(QStringLiteral("type")).toString() != QStringLiteral("palette_launchers")) {
                    workerOk = false;
                    workerDiag = QStringLiteral("unexpected launchers payload: %1").arg(QString::fromUtf8(resp));
                }
            }
        }

        // Security: protocol mismatch & disallowed exec ID rejected
        if (workerOk) {
            QByteArray resp;
            bool const sentMismatch = PaletteServer::sendRawRequest(
                sockPath, R"({"version":99,"id":4,"command":{"type":"palette_list"}})", resp, nullptr, 2000);
            QJsonObject const resM = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
            if (!sentMismatch || resM.value(QStringLiteral("code")).toString() != QStringLiteral("protocol_mismatch")) {
                workerOk = false;
                workerDiag = QStringLiteral("expected protocol_mismatch, got: %1").arg(QString::fromUtf8(resp));
            }
        }
        if (workerOk) {
            QByteArray resp;
            bool const sentBadExec = PaletteServer::sendRawRequest(
                sockPath, R"({"version":1,"id":5,"command":{"type":"palette_exec","item_id":"action:rm-rf"}})", resp, nullptr, 2000);
            QJsonObject const resB = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
            if (!sentBadExec || resB.value(QStringLiteral("status")).toString() != QStringLiteral("error")) {
                workerOk = false;
                workerDiag = QStringLiteral("expected error for disallowed action, got: %1").arg(QString::fromUtf8(resp));
            }
        }
        // Oversized (> 64 KiB) frame must be rejected cleanly with frame_too_large.
        if (workerOk) {
            QByteArray hugePayload = R"({"version":1,"id":6,"command":{"type":"palette_list","query":")";
            hugePayload.append(QByteArray(70 * 1024, 'x'));
            hugePayload.append(R"("}})");
            QByteArray resp;
            bool const sentHuge = PaletteServer::sendRawRequest(sockPath, hugePayload, resp, nullptr, 2000);
            QJsonObject const resH = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
            if (!sentHuge
                || resH.value(QStringLiteral("status")).toString() != QStringLiteral("error")
                || resH.value(QStringLiteral("code")).toString() != QStringLiteral("frame_too_large")) {
                workerOk = false;
                workerDiag = QStringLiteral("expected frame_too_large for >64KiB payload, got: %1").arg(QString::fromUtf8(resp));
            }
        }
        workerDone.store(true);
    });

    QElapsedTimer deadline;
    deadline.start();
    while (!workerDone.load() && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    clientThread.join();

    expect(workerOk, QStringLiteral("socket client checks passed: %1").arg(workerDiag));
    expect(mgr.activeTabId() == t2 && mgr.activeWorkspaceId() == workId,
        QStringLiteral("palette_exec over socket switched active tab to %1 (actual %2)").arg(t2).arg(mgr.activeTabId()));
    Q_UNUSED(t1);

    if (!latenciesMs.empty()) {
        std::sort(latenciesMs.begin(), latenciesMs.end());
        double const medianMs = latenciesMs[latenciesMs.size() / 2];
        double const p95Ms = latenciesMs[(latenciesMs.size() * 95) / 100];
        std::cout << "palette.sock latency (25 queries): median=" << medianMs
                  << "ms p95=" << p95Ms << "ms\n";
        expect(medianMs < 10.0 && p95Ms < 10.0,
            QStringLiteral("palette_list latency < 10ms (median=%1ms p95=%2ms)").arg(medianMs).arg(p95Ms));
    }

    // 5. Dynamic config binding toggles listening cleanly.
    server.stop();
    QString const dynSock = tmp.filePath(QStringLiteral("dyn/palette.sock"));
    server.bindDynamicConfig(dynSock, &cfg);
    expect(server.isListening() && QFileInfo::exists(dynSock),
        QStringLiteral("dynamic config starts listening when paletteEnabled=true"));
    cfg.setPaletteEnabled(false);
    expect(!server.isListening() && !QFileInfo::exists(dynSock),
        QStringLiteral("dynamic config stops listening and unlinks socket when paletteEnabled=false"));
    cfg.setPaletteEnabled(true);
    expect(server.isListening() && QFileInfo::exists(dynSock),
        QStringLiteral("dynamic config restarts listening when paletteEnabled=true"));
    // RAV-57 M5: the automation switch doesn't touch palette.sock.
    cfg.setAutomationEnabled(true);
    cfg.setAutomationEnabled(false);
    expect(server.isListening() && QFileInfo::exists(dynSock),
        QStringLiteral("palette.sock stays up when automation is switched off"));
    server.stop();
}

QJsonObject socketRequest(QString const& sockPath, QByteArray const& req)
{
    // The server runs on this thread's event loop, so the client goes on a worker thread.
    QByteArray resp;
    std::atomic<bool> done { false };
    std::thread client([&]() {
        PaletteServer::sendRawRequest(sockPath, req, resp, nullptr, 2000);
        done.store(true);
    });
    QElapsedTimer deadline;
    deadline.start();
    while (!done.load() && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    client.join();
    return QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
}

// RAV-423: the drawer is newest first, but restored sessions can be in any order.
void testArchivePaletteLookup()
{
    RavelConfig cfg(false);
    cfg.setPaletteEnabled(true);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);
    QString const bank = mgr.createWorkspace(QStringLiteral("Bank"));
    QString const gone = mgr.createWorkspace(QStringLiteral("Temporary"));
    auto session = mgr.serializeSessionToJson();
    auto row = [](QString id, QString title, QString host, int stamp, QString space = QStringLiteral("default"), bool hidden = false) {
        return QJsonObject {
            { QStringLiteral("archiveId"), id }, { QStringLiteral("title"), title },
            { QStringLiteral("url"), QStringLiteral("https://%1/page").arg(host) },
            { QStringLiteral("archivedAtMs"), stamp }, { QStringLiteral("workspaceId"), space },
            { QStringLiteral("sandboxed"), hidden },
        };
    };
    session.insert(QStringLiteral("archivedTabs"), QJsonArray {
        row("old", "Topic", "old.example", 1),
        row("first", "topic", "first.example", 3),
        row("next", "TOPIC", "next.example", 3),
        row("middle", "Topic", "middle.example", 2),
        row("deleted", "Moved", "moved.example", 6, gone),
        row("orphan", "Zebra", "fallback.example", 5, "missing-space"),
        row("bank", "Vault", "bank.example", 7, bank),
        row("private", "Vault", "private.example", 8, "default", true),
        row("private", "Public", "public.example", 9),
        row({}, "  ", "www.münchen.de", 10),
    });
    expect(mgr.restoreSessionFromJson(session), QStringLiteral("restore unsorted archive"));
    PaletteProvider provider(true);
    provider.bind(&mgr, &cfg);
    auto ids = [&](QString query, int limit = 40) {
        QStringList result;
        for (auto const& item : provider.searchJson(query, QStringLiteral("archive"), limit))
            result.append(item.toObject().value(QStringLiteral("id")).toString());
        return result;
    };
    QStringList const ties { "archive:first", "archive:next", "archive:middle", "archive:old" };
    expect(ids("ToPiC") == ties && ids("topic", 2) == ties.mid(0, 2) && ids({}).mid(2, 4) == ties,
        QStringLiteral("archive ties use newest first, then saved order, before limiting"));
    expect(ids("xn--mnchen-3ya") == QStringList { "archive:archive-2" }
            && ids("first.example/page").value(0) == "archive:first",
        QStringLiteral("missing ID, empty title, international host and typed address"));
    expect(ids("Temporary").contains("archive:deleted") && ids("Vault") == QStringList { "archive:bank" },
        QStringLiteral("Space name matches and remembered private entries stay hidden"));

    auto run = [&](QString id) { return provider.executeFromSocket(id).value(QStringLiteral("ok")).toBool(); };
    auto activeUrl = [&] {
        auto const* tab = mgr.tabById(mgr.activeTabId());
        return tab ? tab->url : QString();
    };
    cfg.setSpaceLoginsMode(bank, QStringLiteral("sandboxed"));
    // Deleting a Space removes its archive. A missing Space in a saved session is
    // different: session restore has already reassigned that row to the fallback Space.
    expect(mgr.deleteWorkspace(gone) && mgr.switchWorkspace(bank) && mgr.isWorkspaceSandboxed(bank),
        QStringLiteral("remove a Space and activate a private one"));
    int const before = mgr.archivedCount();
    expect(ids("Vault").isEmpty() && provider.search("Vault", "archive").isEmpty()
            && !run("archive:bank") && !run("archive:private"),
        QStringLiteral("the socket refuses both current and remembered private matches"));
    expect(ids("Moved").isEmpty() && !run("archive:deleted")
            && !run("archive:") && !run("archive:missing") && !run("archive:old\n")
            && mgr.archivedCount() == before && mgr.activeWorkspaceId() == bank,
        QStringLiteral("deleted and invalid IDs leave the archive and private Space alone"));
    expect(!run("archive:orphan") && mgr.activeWorkspaceId() == bank && mgr.archivedCount() == before,
        QStringLiteral("restoring a shared archive cannot cross a Sandboxed boundary"));
    expect(mgr.switchWorkspace("default") && run("archive:orphan") && activeUrl() == "https://fallback.example/page"
            && mgr.activeWorkspaceId() == "default",
        QStringLiteral("a repaired orphan opens in its assigned shared Space"));
    expect(run("archive:archive-1") && activeUrl() == "https://public.example/page"
            && mgr.activeWorkspaceId() == "default" && !run("archive:private"),
        QStringLiteral("repaired duplicate restores only its public row"));
    expect(mgr.forgetArchivedTab("first") && !run(ties.first()) && run(ties.at(1))
            && activeUrl() == "https://next.example/page" && !run(ties.at(1)) && ids("topic") == ties.mid(2),
        QStringLiteral("stale IDs fail and a shifted match still restores the selected tab"));
}

// RAV-57 M5/L2: palette.sock follows only the launcher switch ([palette] enabled), never shows or
// targets Sandboxed Spaces, and cleans page titles before handing them to a launcher.
void testPaletteSocketTrustAndTitles()
{
    QTemporaryDir tmp;
    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const bankId = mgr.createWorkspace(QStringLiteral("Bank"));
    QString const privateId = mgr.createWorkspace(QStringLiteral("Private"));
    QString const workId = mgr.createWorkspace(QStringLiteral("Work"));
    cfg.setSpaceLoginsMode(bankId, QStringLiteral("sandboxed"));
    cfg.setSpaceAutomationTrust(privateId, QStringLiteral("off"));
    int const bankTab = mgr.createTabInWorkspace(bankId, QStringLiteral("https://bank.example/secret57"), false);
    int const privateTab = mgr.createTabInWorkspace(privateId, QStringLiteral("https://private.example/secret57"), false);
    int const workTab = mgr.createTabInWorkspace(workId, QStringLiteral("https://work.example/secret57"), false);
    expect(mgr.isWorkspaceSandboxed(bankId), QStringLiteral("Bank Space is Sandboxed"));
    expect(!cfg.automationEnabled() && !cfg.paletteEnabled(),
        QStringLiteral("defaults: automation and desktop launcher search off"));
    cfg.setPaletteEnabled(true);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);
    int fallbackRequests = 0;
    QObject::connect(&provider, &PaletteProvider::openFallbackRequested, [&]() { ++fallbackRequests; });

    auto listedUrls = [&](QJsonArray const& items) {
        QString all;
        for (QJsonValue const& v : items)
            all += QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
        return all;
    };

    // Automation off, launcher switch on: the launcher works; agent trust doesn't matter.
    QString const listed = listedUrls(provider.searchJson(QStringLiteral("example"), QStringLiteral("all"), 50));
    expect(listed.contains(QStringLiteral("work.example")),
        QStringLiteral("socket lists tabs with automation off: %1").arg(listed));
    expect(listed.contains(QStringLiteral("private.example")),
        QStringLiteral("socket lists a Space whose agent trust is off (a launcher isn't an agent): %1").arg(listed));
    expect(!listed.contains(QStringLiteral("bank.example")) && !listed.contains(QStringLiteral("Bank")),
        QStringLiteral("socket never lists the Sandboxed Space or its tabs: %1").arg(listed));
    QString const spaces = listedUrls(provider.searchJson(QString(), QStringLiteral("space"), 50));
    expect(spaces.contains(QStringLiteral("Work")) && spaces.contains(QStringLiteral("Private"))
            && !spaces.contains(QStringLiteral("Bank")),
        QStringLiteral("socket Space list holds Work and Private, not Bank: %1").arg(spaces));
    // The built-in palette (in-process, the user's own UI) still sees every Space.
    expect(provider.search(QStringLiteral(".example"), QStringLiteral("tab"), 20).size() == 3,
        QStringLiteral("built-in palette still lists all three tabs"));

    int const before = mgr.activeTabId();
    for (QString const& id : { QStringLiteral("tab:%1").arg(bankTab), QStringLiteral("space:%1").arg(bankId) }) {
        QVariantMap const res = provider.executeFromSocket(id);
        expect(!res.value(QStringLiteral("ok")).toBool(), QStringLiteral("executeFromSocket refuses %1").arg(id));
    }
    expect(mgr.activeTabId() == before, QStringLiteral("refused socket execs changed nothing"));
    QVariantMap const missing = provider.executeFromSocket(QStringLiteral("tab:999999"));
    QVariantMap const hidden = provider.executeFromSocket(QStringLiteral("tab:%1").arg(bankTab));
    expect(missing.value(QStringLiteral("message")) == hidden.value(QStringLiteral("message")),
        QStringLiteral("a hidden tab answers like a missing one (%1 vs %2)")
            .arg(hidden.value(QStringLiteral("message")).toString(), missing.value(QStringLiteral("message")).toString()));
    QVariantMap const privExec = provider.executeFromSocket(QStringLiteral("tab:%1").arg(privateTab));
    expect(privExec.value(QStringLiteral("ok")).toBool() && mgr.activeTabId() == privateTab,
        QStringLiteral("executeFromSocket switches to a tab in a trust-off Space"));
    QVariantMap const okExec = provider.executeFromSocket(QStringLiteral("tab:%1").arg(workTab));
    expect(okExec.value(QStringLiteral("ok")).toBool() && mgr.activeTabId() == workTab,
        QStringLiteral("executeFromSocket switches to a tab in a visible Space"));

    // A Sandboxed tab's address never leaves through "Open Current Page in Fallback Browser".
    mgr.switchWorkspace(bankId);
    mgr.activateTab(bankTab);
    expect(mgr.activeTabId() == bankTab, QStringLiteral("the Sandboxed tab is active (set by the user)"));
    for (auto const* action : { "reader-mode", "move-tab-to-space", "split-new-tab", "site-controls", "open-peek", "new-space" }) {
        auto const denied = provider.executeFromSocket(QStringLiteral("action:") + QLatin1String(action));
        expect(!denied.value("ok").toBool() && denied.value("message") == QStringLiteral("error")
                && denied.value("itemId").toString().isEmpty() && denied.value("action").toString().isEmpty()
                && mgr.activeTabId() == bankTab,
            QStringLiteral("Sandboxed socket action returns a generic error: ") + QLatin1String(action));
    }
    QVariantMap const fbHidden = provider.executeFromSocket(QStringLiteral("action:open-fallback"));
    expect(!fbHidden.value(QStringLiteral("ok")).toBool() && fallbackRequests == 0,
        QStringLiteral("socket open-fallback refused while a Sandboxed tab is active"));
    mgr.switchWorkspace(workId);
    mgr.activateTab(workTab);
    QVariantMap const fbOk = provider.executeFromSocket(QStringLiteral("action:open-fallback"));
    expect(fbOk.value(QStringLiteral("ok")).toBool() && fallbackRequests == 1,
        QStringLiteral("socket open-fallback works for an ordinary tab"));

    // history: opens in the active Space: never into a Sandboxed one from the socket.
    Ravel::HistoryStore history(/*standaloneForTesting=*/true);
    history.recordVisit(QStringLiteral("https://shared.example/visited"), QStringLiteral("Shared visit"), {}, workId, 1700000001000LL);
    provider.setHistoryStoreForTesting(&history);
    QString const histId = QStringLiteral("history:%1")
        .arg(Ravel::HistoryStore::stableIdForUrl(QStringLiteral("https://shared.example/visited")));
    mgr.switchWorkspace(bankId);
    mgr.activateTab(bankTab);
    int const tabsBeforeHist = mgr.rowCount();
    QVariantMap const histHidden = provider.executeFromSocket(histId);
    expect(!histHidden.value(QStringLiteral("ok")).toBool() && mgr.rowCount() == tabsBeforeHist
            && mgr.activeTabId() == bankTab
            && histHidden.value(QStringLiteral("message")).toString() == QStringLiteral("History entry not found"),
        QStringLiteral("socket history: is refused while a Sandboxed Space is active, and opens no tab"));
    mgr.switchWorkspace(workId);
    mgr.activateTab(workTab);
    QVariantMap const histOk = provider.executeFromSocket(histId);
    expect(histOk.value(QStringLiteral("ok")).toBool() && mgr.activeUrl() == QStringLiteral("https://shared.example/visited")
            && !mgr.isWorkspaceSandboxed(mgr.activeWorkspaceId()),
        QStringLiteral("socket history: opens in an ordinary active Space"));
    provider.setHistoryStoreForTesting(nullptr);

    // Sandboxed browsing never enters the archive, even for a long-idle tab.
    int const bankOld = mgr.createTabInWorkspace(bankId, QStringLiteral("https://bank.example/archived57"), false);
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVector<int> allIds;
    for (Ravel::TabEntry const& t : mgr.tabs())
        allIds.append(t.id);
    for (int id : allIds)
        mgr.setTabLastActiveMsForTesting(id, id == bankOld ? 1 : nowMs);
    int const beforeArchive = mgr.archivedCount();
    expect(mgr.runAutoArchivePass(nowMs) == 0 && mgr.tabById(bankOld) && mgr.archivedCount() == beforeArchive,
        QStringLiteral("the old Sandboxed tab is excluded from the archive"));
    cfg.setSpaceLoginsMode(bankId, QStringLiteral("shared"));
    QString const archListed = listedUrls(provider.searchJson(QString(), QStringLiteral("archive"), 50));
    expect(!archListed.contains(QStringLiteral("archived57"))
            && provider.search(QStringLiteral("archived57"), QStringLiteral("archive"), 20).isEmpty(),
        QStringLiteral("neither palette exposes private history after its Space becomes shared"));
    cfg.setSpaceLoginsMode(bankId, QStringLiteral("sandboxed"));

    // Launcher switch off: nothing over the socket path, every exec refused.
    cfg.setPaletteEnabled(false);
    expect(provider.searchJson(QString(), QStringLiteral("all"), 50).isEmpty(),
        QStringLiteral("searchJson lists nothing while desktop launcher search is off"));
    QVariantMap const offExec = provider.executeFromSocket(QStringLiteral("tab:%1").arg(workTab));
    expect(!offExec.value(QStringLiteral("ok")).toBool(),
        QStringLiteral("executeFromSocket refuses everything while desktop launcher search is off"));
    cfg.setPaletteEnabled(true);

    // L2: hostile titles are cleaned and capped.
    QString hostile = QStringLiteral("Pay");
    hostile += QChar(0x07);
    hostile += QStringLiteral("pal");
    hostile += QChar(0x202E); // right-to-left override
    hostile += QStringLiteral("gnp.exe");
    hostile += QChar(0x2066); // left-to-right isolate
    hostile += QChar(0x1B);
    hostile += QStringLiteral("[31m");
    hostile += QChar(0x200B); // zero-width space
    hostile += QChar('\n');
    hostile += QStringLiteral("Login");
    hostile += QChar(0x0085); // C1 next line
    hostile += QChar(0x00AD); // soft hyphen
    hostile += QChar(0xFFF9); // interlinear annotation anchor
    hostile += QStringLiteral("!");
    QString const clean = PaletteProvider::sanitizeSocketText(hostile);
    expect(clean == QStringLiteral("Paypalgnp.exe[31m Login!"),
        QStringLiteral("sanitizeSocketText strips C0/C1, bidi and zero-width characters: '%1'").arg(clean));
    QString const emoji = QString::fromUtf8("caf\xc3\xa9 \xf0\x9f\x98\x80");
    expect(PaletteProvider::sanitizeSocketText(emoji) == emoji, QStringLiteral("sanitizeSocketText keeps normal text and emoji"));
    // Family emoji: man ZWJ woman ZWJ girl stays one emoji.
    QString const family = QString::fromUtf8("\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7 photos");
    expect(PaletteProvider::sanitizeSocketText(family) == family,
        QStringLiteral("sanitizeSocketText keeps the zero-width joiner in emoji sequences"));
    QString const longTitle(5000, QLatin1Char('a'));
    expect(PaletteProvider::sanitizeSocketText(longTitle).size() == PaletteProvider::kMaxSocketTextChars,
        QStringLiteral("sanitizeSocketText caps length"));
    QString lone;
    lone.append(QChar(0xD800));
    lone.append(QStringLiteral("x"));
    expect(PaletteProvider::sanitizeSocketText(lone) == QStringLiteral("x"), QStringLiteral("sanitizeSocketText drops lone surrogates"));

    // Over the real socket: bound with automation off; titles arrive clean; Sandboxed hidden.
    PaletteServer server;
    server.setProvider(&provider);
    server.setConfig(&cfg);
    QString const sockPath = tmp.filePath(QStringLiteral("run/palette.sock"));
    server.bindDynamicConfig(sockPath, &cfg);
    expect(server.isListening() && QFileInfo::exists(sockPath),
        QStringLiteral("palette.sock is bound with automation off"));
    QJsonObject const listRes = socketRequest(sockPath,
        R"({"version":1,"id":1,"command":{"type":"palette_list","query":".example","kind":"tab","limit":50}})");
    QJsonArray const items = listRes.value(QStringLiteral("payload")).toObject().value(QStringLiteral("items")).toArray();
    QString const socketListed = listedUrls(items);
    expect(listRes.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
            && socketListed.contains(QStringLiteral("work.example")) && socketListed.contains(QStringLiteral("private.example"))
            && !socketListed.contains(QStringLiteral("bank.example")),
        QStringLiteral("palette_list over the socket returns the Work and Private tabs, not Bank: %1").arg(socketListed));
    QJsonObject const execRes = socketRequest(sockPath,
        QStringLiteral(R"({"version":1,"id":2,"command":{"type":"palette_exec","item_id":"space:%1"}})").arg(bankId).toUtf8());
    expect(execRes.value(QStringLiteral("status")).toString() == QStringLiteral("error"),
        QStringLiteral("palette_exec space:<sandboxed> over the socket is refused"));
    mgr.switchWorkspace(bankId);
    QJsonObject reference;
    bool uniform = true;
    for (auto const* action : { "reader-mode", "move-tab-to-space", "split-new-tab", "site-controls", "open-peek", "new-space" }) {
        auto const reply = socketRequest(sockPath, QStringLiteral(R"({"version":1,"id":4,"command":{"type":"palette_exec","item_id":"action:%1"}})")
                .arg(QLatin1String(action)).toUtf8());
        if (reference.isEmpty())
            reference = reply;
        uniform &= reply == reference && reply.value("status").toString() == "error" && !reply.contains("payload");
    }
    expect(uniform, QStringLiteral("all six actions return the same error over palette.sock"));
    mgr.switchWorkspace(workId);
    auto const create = QStringLiteral("action:new-space");
    expect(provider.executeFromSocket(create).value("ok").toBool()
            && !provider.executeFromSocket(create).value("ok").toBool(),
        QStringLiteral("the socket cannot create two Spaces in a burst"));
    cfg.setPaletteEnabled(false);
    expect(!server.isListening() && !QFileInfo::exists(sockPath),
        QStringLiteral("palette.sock is unbound when desktop launcher search is switched off"));
    server.stop();

    // A request that races the switch (a socket still bound) is refused too.
    PaletteServer fixed;
    fixed.setProvider(&provider);
    fixed.setConfig(&cfg);
    QString const fixedSock = tmp.filePath(QStringLiteral("fixed/palette.sock"));
    expect(fixed.startListening(fixedSock), QStringLiteral("fixed palette.sock listens"));
    QJsonObject const refused = socketRequest(fixedSock,
        R"({"version":1,"id":3,"command":{"type":"palette_list","query":"","kind":"all","limit":50}})");
    expect(refused.value(QStringLiteral("status")).toString() == QStringLiteral("error")
            && refused.value(QStringLiteral("code")).toString() == QStringLiteral("palette_disabled"),
        QStringLiteral("palette.sock refuses requests while desktop launcher search is off: %1")
            .arg(QString::fromUtf8(QJsonDocument(refused).toJson(QJsonDocument::Compact))));
    fixed.stop();
    cfg.setPaletteEnabled(true);
}

void testOrganizeSpacesAndMoveTabActions()
{
    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    // Search discovers action:organize-spaces with Ctrl+Shift+O shortcut.
    QVariantList const orgSearch = provider.search(QStringLiteral("organize"), QStringLiteral("action"), 20);
    bool foundOrganize = false;
    for (QVariant const& v : orgSearch) {
        QVariantMap const m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == QStringLiteral("action:organize-spaces")) {
            foundOrganize = true;
            expect(m.value(QStringLiteral("shortcut")).toString() == QStringLiteral("Ctrl+Shift+O"),
                QStringLiteral("organize-spaces reports Ctrl+Shift+O shortcut"));
        }
    }
    expect(foundOrganize, QStringLiteral("search('organize') finds action:organize-spaces"));

    // Without a receiver connected, organize-spaces returns ok:false "Organizer unavailable".
    QVariantMap const noRecv = provider.execute(QStringLiteral("action:organize-spaces"));
    expect(!noRecv.value(QStringLiteral("ok")).toBool()
            && noRecv.value(QStringLiteral("message")).toString() == QStringLiteral("Organizer unavailable"),
        QStringLiteral("organize-spaces returns Organizer unavailable when no receiver is connected"));

    // With a receiver connected, organize-spaces emits signal and succeeds.
    int organizeHits = 0;
    QObject::connect(&provider, &PaletteProvider::organizeSpacesRequested, &provider, [&]() {
        ++organizeHits;
    });
    QVariantMap const withRecv = provider.execute(QStringLiteral("action:organize-spaces"));
    expect(withRecv.value(QStringLiteral("ok")).toBool() && organizeHits == 1,
        QStringLiteral("organize-spaces emits organizeSpacesRequested and returns ok:true"));

    // move-tab-to-space without active tab fails cleanly.
    QVariantMap const noTabMove = provider.execute(QStringLiteral("action:move-tab-to-space"));
    expect(!noTabMove.value(QStringLiteral("ok")).toBool()
            && noTabMove.value(QStringLiteral("message")).toString() == QStringLiteral("No active tab to move"),
        QStringLiteral("move-tab-to-space returns No active tab to move when no tab exists"));

    // With active tab in single Space, move-tab-to-space reports no other Space available.
    mgr.createTab(QStringLiteral("https://example.com"), true, -1, true);
    QVariantMap const singleSpaceMove = provider.execute(QStringLiteral("action:move-tab-to-space"));
    expect(!singleSpaceMove.value(QStringLiteral("ok")).toBool()
            && singleSpaceMove.value(QStringLiteral("message")).toString() == QStringLiteral("No other Space available"),
        QStringLiteral("move-tab-to-space returns No other Space available with 1 Space"));

    // Add a second Space: without receiver returns Organizer unavailable; with receiver succeeds.
    mgr.createWorkspace(QStringLiteral("Work"));
    QVariantMap const moveNoRecv = provider.execute(QStringLiteral("action:move-tab-to-space"));
    expect(!moveNoRecv.value(QStringLiteral("ok")).toBool()
            && moveNoRecv.value(QStringLiteral("message")).toString() == QStringLiteral("Organizer unavailable"),
        QStringLiteral("move-tab-to-space returns Organizer unavailable when no receiver is connected"));

    int moveHits = 0;
    QObject::connect(&provider, &PaletteProvider::moveActiveTabToSpaceRequested, &provider, [&]() {
        ++moveHits;
    });
    QVariantMap const moveOk = provider.execute(QStringLiteral("action:move-tab-to-space"));
    expect(moveOk.value(QStringLiteral("ok")).toBool() && moveHits == 1,
        QStringLiteral("move-tab-to-space emits moveActiveTabToSpaceRequested and returns ok:true"));
}

void testSpaceOrderInPaletteMatchesTabManager()
{
    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const zeta = QStringLiteral("default");
    mgr.updateWorkspace(zeta, QStringLiteral("Zeta"), QString(), QColor(QStringLiteral("#7AA2F7")));
    QString const alpha = mgr.createWorkspace(QStringLiteral("Alpha"), QString(), QColor(QStringLiteral("#9ECE6A")));
    QString const beta = mgr.createWorkspace(QStringLiteral("Beta"), QString(), QColor(QStringLiteral("#E0AF68")));

    // Make a non-first Space active so the test also confirms the Active badge does not float it above order.
    mgr.switchWorkspace(alpha);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    auto spaceIds = [&]() {
        QStringList out;
        for (PaletteItemResult const& item : provider.searchItems(QString(), QStringLiteral("spaces"), 40))
            out.append(item.id);
        return out;
    };

    expect(spaceIds() == QStringList({ QStringLiteral("space:%1").arg(zeta),
               QStringLiteral("space:%1").arg(alpha), QStringLiteral("space:%1").arg(beta) }),
        QStringLiteral("RAV-87: palette Space list preserves non-alphabetical order even when middle Space is active"));

    expect(mgr.moveWorkspace(beta, 0), QStringLiteral("RAV-87: move Beta to first"));
    expect(spaceIds() == QStringList({ QStringLiteral("space:%1").arg(beta),
               QStringLiteral("space:%1").arg(zeta), QStringLiteral("space:%1").arg(alpha) }),
        QStringLiteral("RAV-87: palette Space list updates immediately after reorder"));

    auto const spacesAfter = provider.searchItems(QString(), QStringLiteral("spaces"), 40);
    expect(spacesAfter.size() == 3 && spacesAfter.at(2).badges.contains(QStringLiteral("Active")),
        QStringLiteral("RAV-87: active Space keeps its Active badge at its reordered position"));
}

void testCommandPaletteWebSearchRow()
{
    RavelConfig cfg(false);
    cfg.setSearchEngine(QStringLiteral("kagi"));
    cfg.setPeekEnabled(true);

    TabManager mgr;
    mgr.setConfigForTesting(&cfg);
    mgr.createTab(QStringLiteral("https://alpha.example.com"), true, -1, true);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    // Empty / whitespace-only queries have no search row.
    expect(provider.buildWebSearchItem(QString()).isEmpty()
            && provider.buildWebSearchItem(QStringLiteral("   \n\t ")).isEmpty(),
        QStringLiteral("RAV-123: empty or whitespace query produces no web search row"));
    for (QVariant const& v : provider.searchCommandPalette(QString(), QStringLiteral("all"), 40)) {
        expect(v.toMap().value(QStringLiteral("id")).toString() != QStringLiteral("search:web"),
            QStringLiteral("RAV-123: empty query palette results omit search:web"));
    }

    // No matching tabs/Spaces/actions -> search row is row 0!
    QVariantList const unmatched = provider.searchCommandPalette(QStringLiteral("Three Fingers Lookout"), QStringLiteral("all"), 40);
    expect(unmatched.size() == 1,
        QStringLiteral("RAV-123: unmatched query returns single search row (got %1)").arg(unmatched.size()));
    if (!unmatched.isEmpty()) {
        QVariantMap const row = unmatched.first().toMap();
        expect(row.value(QStringLiteral("id")).toString() == QStringLiteral("search:web")
                && row.value(QStringLiteral("kind")).toString() == QStringLiteral("search")
                && row.value(QStringLiteral("title")).toString() == QStringLiteral("Search Kagi for \u201CThree Fingers Lookout\u201D")
                && row.value(QStringLiteral("subtitle")).toString() == QStringLiteral("Open in Mini Ravel \u00B7 Ctrl+Enter for new tab")
                && row.value(QStringLiteral("searchQuery")).toString() == QStringLiteral("Three Fingers Lookout"),
            QStringLiteral("RAV-123: unmatched search row matches Kagi title and Mini Ravel hint"));
    }

    // Matching query still includes search row at the end, and respects limit=1.
    QVariantList const matched = provider.searchCommandPalette(QStringLiteral("alpha"), QStringLiteral("all"), 40);
    expect(matched.size() >= 2
            && matched.first().toMap().value(QStringLiteral("kind")).toString() == QStringLiteral("tab")
            && matched.last().toMap().value(QStringLiteral("id")).toString() == QStringLiteral("search:web"),
        QStringLiteral("RAV-123: matching query keeps tab first and appends search:web"));
    QVariantList const capped = provider.searchCommandPalette(QStringLiteral("alpha"), QStringLiteral("all"), 1);
    expect(capped.size() == 1 && capped.first().toMap().value(QStringLiteral("id")).toString() == QStringLiteral("search:web"),
        QStringLiteral("RAV-123: search:web is preserved even when limit=1"));

    // No "find on this page" row is ever emitted (ignore the web search row echoing the query).
    for (QVariant const& v : provider.searchCommandPalette(QStringLiteral("find on this page"), QStringLiteral("all"), 40)) {
        QVariantMap const m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == QStringLiteral("search:web"))
            continue;
        QString const title = m.value(QStringLiteral("title")).toString().toLower();
        expect(!title.contains(QStringLiteral("find on this page")),
            QStringLiteral("RAV-123: palette never adds a find-on-this-page row"));
    }

    // Engine & peekEnabled changes reflect immediately.
    cfg.setSearchEngine(QStringLiteral("google"));
    cfg.setPeekEnabled(false);
    QVariantMap const googleRow = provider.buildWebSearchItem(QStringLiteral("linux"));
    expect(googleRow.value(QStringLiteral("title")).toString() == QStringLiteral("Search Google for \u201Clinux\u201D")
            && googleRow.value(QStringLiteral("subtitle")).toString() == QStringLiteral("Open in new tab"),
        QStringLiteral("RAV-123: search row follows engine name and peekEnabled=false subtitle"));

    // palette.sock never lists or executes search:web.
    expect(provider.searchJson(QStringLiteral("Three Fingers Lookout"), QStringLiteral("all"), 40).isEmpty(),
        QStringLiteral("RAV-123: searchJson never exposes search:web over palette.sock"));
    expect(!provider.executeFromSocket(QStringLiteral("search:web")).value(QStringLiteral("ok")).toBool(),
        QStringLiteral("RAV-123: executeFromSocket rejects search:web"));
    expect(!provider.execute(QStringLiteral("search:web")).value(QStringLiteral("ok")).toBool(),
        QStringLiteral("RAV-123: PaletteProvider::execute rejects search:web directly"));
}

void testOpenPeekPreservesSandboxedSpace()
{
    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const sharedWs = mgr.activeWorkspaceId();
    QString const sbWs = mgr.createWorkspace(QStringLiteral("Sandbox"), QString(), QColor(QStringLiteral("#F7768E")));
    cfg.setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    int hits = 0;
    QString gotUrl;
    bool gotFocus = false;
    QString gotSpace;
    bool gotPrivate = false;
    QObject::connect(&mgr, &TabManager::openInPeekForSpaceRequested, &mgr,
        [&](QString const& url, bool focusUrl, QString const& wsId, bool isPrivate) {
            ++hits;
            gotUrl = url;
            gotFocus = focusUrl;
            gotSpace = wsId;
            gotPrivate = isPrivate;
        });

    mgr.switchWorkspace(sharedWs);
    QVariantMap const sharedRes = provider.execute(QStringLiteral("action:open-peek"));
    expect(sharedRes.value(QStringLiteral("ok")).toBool()
            && hits == 1
            && gotUrl.isEmpty()
            && gotFocus
            && gotSpace == sharedWs
            && !gotPrivate,
        QStringLiteral("RAV-120: action:open-peek fallback emits shared Space with isPrivate=false"));

    mgr.switchWorkspace(sbWs);
    QVariantMap const sbRes = provider.execute(QStringLiteral("action:open-peek"));
    expect(sbRes.value(QStringLiteral("ok")).toBool()
            && hits == 2
            && gotUrl.isEmpty()
            && gotFocus
            && gotSpace == sbWs
            && gotPrivate,
        QStringLiteral("RAV-120: action:open-peek fallback emits Sandboxed Space with isPrivate=true"));
}

void testEmptyQueryMruOrderAndRestartPersistence()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("RAV-135: temp dir valid for session restart test"));

    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const workId = mgr.createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));

    // Never-used imported tabs (alphabetically early) and never-used background tab in another Space.
    QVector<Ravel::ImportPlanItem> importItems;
    Ravel::ImportPlanItem impA;
    impA.url = QStringLiteral("https://aaa-imported-1.example");
    impA.title = QStringLiteral("AAA Imported 1");
    impA.forceToday = true;
    importItems.append(impA);
    Ravel::ImportPlanItem impB;
    impB.url = QStringLiteral("https://aab-imported-2.example");
    impB.title = QStringLiteral("AAB Imported 2");
    impB.forceToday = true;
    importItems.append(impB);
    auto const impRes = mgr.applyImportPlan(QStringLiteral("default"), false, {}, importItems);
    int const imp1 = impRes.createdTabIds.value(0, -1);
    int const imp2 = impRes.createdTabIds.value(1, -1);
    int const bgNever = mgr.createTabInWorkspace(workId, QStringLiteral("https://aac-bg.example"), false);

    // Activate 4 tabs across both Spaces in deliberate order (newest = u4 in Work, second = u3 in default,
    // third = u2 in Work, fourth = u1 in default) so a +8 active-Space bonus would reorder u2 above u3.
    int const u1 = mgr.createTab(QStringLiteral("https://zzz.example"), false, -1, true);
    int const u2 = mgr.createTabInWorkspace(workId, QStringLiteral("https://mmm.example"), false);
    int const u3 = mgr.createTab(QStringLiteral("https://ttt.example"), false, -1, true);
    int const u4 = mgr.createTabInWorkspace(workId, QStringLiteral("https://nnn.example"), false);
    mgr.activateTab(u1);
    mgr.activateTab(u2);
    mgr.activateTab(u3);
    mgr.activateTab(u4);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    auto tabIdsOf = [](PaletteProvider const& p, int limit = 80) {
        QStringList ids;
        for (PaletteItemResult const& item : p.searchItems(QString(), QStringLiteral("tabs"), limit))
            ids.append(item.id);
        return ids;
    };

    QStringList const wantOrder = {
        QStringLiteral("tab:%1").arg(u4),
        QStringLiteral("tab:%1").arg(u3),
        QStringLiteral("tab:%1").arg(u2),
        QStringLiteral("tab:%1").arg(u1),
        QStringLiteral("tab:%1").arg(imp1),
        QStringLiteral("tab:%1").arg(imp2),
        QStringLiteral("tab:%1").arg(bgNever),
    };
    QStringList const got1 = tabIdsOf(provider);
    QStringList const got2 = tabIdsOf(provider);
    expect(got1 == wantOrder,
        QStringLiteral("RAV-135: empty-query order is newest-used across Spaces then never-used in sidebar order (got=%1 want=%2)")
            .arg(got1.join(QLatin1Char(',')), wantOrder.join(QLatin1Char(','))));
    expect(got2 == got1, QStringLiteral("RAV-135: empty-query order is identical across repeated searches"));

    // Save & reload into a fresh TabManager (simulated restart).
    QString const sessPath = tmp.filePath(QStringLiteral("session.json"));
    mgr.setSessionPathForTesting(sessPath);
    expect(mgr.saveSessionNow(), QStringLiteral("RAV-135: save session succeeds"));

    TabManager mgr2;
    mgr2.setConfigForTesting(&cfg);
    mgr2.setSessionPathForTesting(sessPath);
    expect(mgr2.loadSession(/*deferAllTabs=*/true), QStringLiteral("RAV-135: reload session succeeds"));
    PaletteProvider provider2(/*standaloneForTesting=*/true);
    provider2.bind(&mgr2, &cfg);
    QStringList const gotReload = tabIdsOf(provider2);
    expect(gotReload == wantOrder,
        QStringLiteral("RAV-135: empty-query order survives simulated restart verbatim (got=%1 want=%2)")
            .arg(gotReload.join(QLatin1Char(',')), wantOrder.join(QLatin1Char(','))));

    // Activating u1 after reload immediately moves it to the top (monotonic stamp seeded above restored stamps).
    mgr2.activateTab(u1);
    QStringList const afterAct = tabIdsOf(provider2);
    expect(!afterAct.isEmpty() && afterAct.first() == QStringLiteral("tab:%1").arg(u1),
        QStringLiteral("RAV-135: activating u1 after restart moves it to index 0 (got=%1)")
            .arg(afterAct.isEmpty() ? QStringLiteral("<empty>") : afterAct.first()));

    // >45 used tabs with non-alphabetical URLs: no 41-bucket quantization or alphabetical inversion.
    TabManager mgrMany;
    mgrMany.setConfigForTesting(&cfg);
    QVector<int> createdMany;
    createdMany.reserve(48);
    for (int i = 0; i < 48; ++i) {
        // Assign alphabetically reversed hosts: newest (i=47) starts with "z" / oldest (i=0) starts with "a".
        QChar const letter = QChar(QLatin1Char('a').unicode() + (i % 26));
        QString const host = QStringLiteral("https://%1-%2.example").arg(letter).arg(i, 2, 10, QLatin1Char('0'));
        int const id = mgrMany.createTab(host, false, -1, true);
        createdMany.append(id);
    }
    for (int id : createdMany)
        mgrMany.activateTab(id);
    PaletteProvider provMany(/*standaloneForTesting=*/true);
    provMany.bind(&mgrMany, &cfg);
    QStringList const gotMany = tabIdsOf(provMany, 80);
    bool exact48 = (gotMany.size() == 48);
    for (int i = 0; exact48 && i < 48; ++i) {
        QString const want = QStringLiteral("tab:%1").arg(createdMany.at(47 - i));
        if (gotMany.at(i) != want)
            exact48 = false;
    }
    expect(exact48, QStringLiteral("RAV-135: 48 used tabs stay strictly newest-first without bucket ties"));
}

QStringList rowIds(QVariantList const& rows)
{
    QStringList out;
    for (QVariant const& row : rows)
        out.append(row.toMap().value(QStringLiteral("id")).toString());
    return out;
}

QString rowText(QVariantList const& rows, int index, char const* field)
{
    return index < rows.size() ? rows.at(index).toMap().value(QLatin1StringView(field)).toString() : QString();
}

// RAV-223: a typed address is always the first row, whatever History and the open tabs hold.
void testTypedAddressIsFirstRow()
{
    RavelConfig cfg(false);
    cfg.setSearchEngine(QStringLiteral("kagi"));
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);
    int const home = mgr.createTab(QStringLiteral("https://nullbee.com/"), true, -1, true);
    int const tech = mgr.createTab(QStringLiteral("https://www.theverge.com/tech"), false, -1, true);
    mgr.createTab(QStringLiteral("http://localhost:3000/"), false, -1, true);
    mgr.activateTab(home);

    // The row Erik got: an untitled sign-in page whose long address holds every typed letter in order.
    QString const yahoo = QStringLiteral(
        "https://login.yahoo.com/account/challenge/password?.lang=en-US&src=mail&theme=the&done=https%3A%2F%2Fvideo.theverge.com%2F&tge=.com");
    Ravel::HistoryStore history(/*standaloneForTesting=*/true);
    history.recordVisit(QStringLiteral("https://www.theverge.com/"), QStringLiteral("The Verge"), {}, QStringLiteral("default"), 1700000001000LL);
    history.recordVisit(QStringLiteral("https://www.theverge.com/reviews"), QStringLiteral("Reviews"), {}, QStringLiteral("default"), 1700000002000LL);
    history.recordVisit(yahoo, yahoo, {}, QStringLiteral("default"), 1700000009000LL);

    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);
    provider.setHistoryStoreForTesting(&history);
    auto rowsFor = [&](QString const& typed, QString const& scope = QStringLiteral("all")) {
        return provider.searchCommandPalette(typed, scope, 40);
    };
    QString const yahooId = QStringLiteral("history:") + Ravel::HistoryStore::stableIdForUrl(yahoo);
    QString const vergeId = QStringLiteral("history:") + Ravel::HistoryStore::stableIdForUrl(QStringLiteral("https://www.theverge.com/"));

    // 1. Go to first, search right below; the exact site from History next, the Yahoo page nowhere.
    QVariantList const verge = rowsFor(QStringLiteral("theverge.com"));
    expect(rowText(verge, 0, "kind") == QStringLiteral("navigate")
            && rowText(verge, 0, "title") == QStringLiteral("Go to theverge.com")
            && rowText(verge, 0, "url") == QStringLiteral("https://theverge.com"),
        QStringLiteral("RAV-223: theverge.com: first row is Go to theverge.com (got '%1')").arg(rowText(verge, 0, "title")));
    expect(rowText(verge, 1, "id") == QStringLiteral("search:web"),
        QStringLiteral("RAV-223: theverge.com: search is right below (got %1)").arg(rowIds(verge).join(QLatin1Char(' '))));
    expect(rowText(verge, 2, "id") == vergeId,
        QStringLiteral("RAV-223: theverge.com: the exact site from History ranks above other matches (got %1)").arg(rowIds(verge).join(QLatin1Char(' '))));
    expect(!rowIds(verge).contains(yahooId),
        QStringLiteral("RAV-223: theverge.com: letters scattered over a long address are not a match"));

    // Every kind of address, also with other alphabets, and in every scope of the palette.
    struct Typed {
        QString text;
        QString title;
        QString url;
    };
    for (Typed const& t : {
             Typed { QStringLiteral("theverge.com/tech"), QStringLiteral("Go to theverge.com/tech"), QStringLiteral("https://theverge.com/tech") },
             Typed { QStringLiteral("  TheVerge.com "), QStringLiteral("Go to theverge.com"), QStringLiteral("https://TheVerge.com") },
             Typed { QStringLiteral("localhost:3000"), QStringLiteral("Go to localhost:3000"), QStringLiteral("http://localhost:3000") },
             Typed { QStringLiteral("192.168.1.5"), QStringLiteral("Go to 192.168.1.5"), QStringLiteral("https://192.168.1.5") },
             Typed { QStringLiteral("[2001:db8::1]:8080/x"), QStringLiteral("Go to [2001:db8::1]:8080/x"), QStringLiteral("https://[2001:db8::1]:8080/x") },
             Typed { QStringLiteral("2001:db8::1"), QStringLiteral("Go to [2001:db8::1]"), QStringLiteral("https://[2001:db8::1]") },
             Typed { QStringLiteral("https://www.theverge.com/?a=1"), QStringLiteral("Go to theverge.com?a=1"), QStringLiteral("https://www.theverge.com/?a=1") },
             Typed { QStringLiteral("m\u00FCnchen.de"), QStringLiteral("Go to xn--mnchen-3ya.de"), QStringLiteral("https://m\u00FCnchen.de") },
             Typed { QStringLiteral("\u043F\u0440\u0438\u043C\u0435\u0440.\u0440\u0444"),
                 QStringLiteral("Go to xn--e1afmkfd.xn--p1ai"),
                 QStringLiteral("https://\u043F\u0440\u0438\u043C\u0435\u0440.\u0440\u0444") },
         }) {
        for (QString const& scope : { QStringLiteral("all"), QStringLiteral("tab"), QStringLiteral("history") }) {
            QVariantList const rows = rowsFor(t.text, scope);
            expect(rowText(rows, 0, "kind") == QStringLiteral("navigate") && rowText(rows, 0, "title") == t.title
                    && rowText(rows, 0, "url") == t.url,
                QStringLiteral("RAV-223: '%1' in %2: first row goes there (got '%3' -> '%4')")
                    .arg(t.text, scope, rowText(rows, 0, "title"), rowText(rows, 0, "url")));
            expect(rowIds(rows).contains(QStringLiteral("search:web")),
                QStringLiteral("RAV-223: '%1' in %2: search stays available").arg(t.text, scope));
        }
    }

    // An address whose real site isn't what it looks like says so.
    expect(rowText(rowsFor(QStringLiteral("https://bank.com@evil.com/")), 0, "title") == QStringLiteral("Go to evil.com"),
        QStringLiteral("RAV-223: Go to names the real site, not a user name in front of it"));
    expect(rowText(rowsFor(QStringLiteral("https://evil.com\\@bank.com/")), 0, "title").startsWith(QStringLiteral("Go to evil.com")),
        QStringLiteral("RAV-223: Go to reads a backslash as the engine does"));
    expect(rowText(rowsFor(QStringLiteral("\u0430\u0440\u0440\u04CF\u0435.com")), 0, "title").contains(QStringLiteral("xn--")),
        QStringLiteral("RAV-497 (L4-85): an IDN homograph shows ASCII punycode directly in Go to title"));

    // 2. Not an address: search comes first and there is no Go to, as before.
    for (QString const& text : {
             QStringLiteral("what is node.js"), QStringLiteral("3.14"), QStringLiteral("v2.0"), QStringLiteral("std::vector"),
             QStringLiteral("a::b"), QStringLiteral("someone@example.com"), QStringLiteral("theverge"), QStringLiteral("https://"),
             QStringLiteral("?theverge.com"), QStringLiteral("e.g."), QStringLiteral("1.2.3") }) {
        QVariantList const rows = rowsFor(text);
        bool hasGoTo = false;
        for (QVariant const& row : rows)
            hasGoTo = hasGoTo || row.toMap().value(QStringLiteral("kind")).toString() == QStringLiteral("navigate");
        expect(!hasGoTo && rowIds(rows).contains(QStringLiteral("search:web")),
            QStringLiteral("RAV-223: '%1' is a search, with no Go to row (got %2)").arg(text, rowIds(rows).join(QLatin1Char(' '))));
    }
    // RAV-497 (ROUTE-01): Written-out browser, file, local-path, credential, and script inputs
    // MUST NEVER leak to an external web search engine (`search:web`).
    for (QString const& text : {
             QStringLiteral("file:///etc/passwd"), QStringLiteral("data:text/html,<b>hi</b>"), QStringLiteral("ravel://settings"),
             QStringLiteral("about:blank"), QStringLiteral("about:settings"), QStringLiteral("FILE:///etc/passwd"),
             QStringLiteral("chrome://settings") }) {
        QVariantList const rows = rowsFor(text);
        expect(!rowIds(rows).contains(QStringLiteral("search:web"))
                && !provider.buildGoToItem(text).isEmpty(),
            QStringLiteral("RAV-497 (ROUTE-01): '%1' navigates locally and never leaks to search:web (got %2)")
                .arg(text, rowIds(rows).join(QLatin1Char(' '))));
    }
    for (QString const& text : {
             QStringLiteral("javascript:alert(1)"), QStringLiteral("/etc/passwd"),
             QStringLiteral("~/taxes.pdf"), QStringLiteral("./secret.txt"),
             QStringLiteral("admin:hunter2@192.168.1.1/login") }) {
        QVariantList const rows = rowsFor(text);
        expect(!rowIds(rows).contains(QStringLiteral("search:web"))
                && provider.buildGoToItem(text).isEmpty() && provider.openTabItemForAddress(text).isEmpty(),
            QStringLiteral("RAV-497 (ROUTE-01): '%1' never leaks to search:web or navigate (got %2)")
                .arg(text, rowIds(rows).join(QLatin1Char(' '))));
    }
    // RAV-255: the label itself also copes with an address that has no site: it shows all of it and names none.
    for (QString const& url : { QStringLiteral("mailto:someone@example.com"), QStringLiteral("about:blank"), QStringLiteral("data:text/html,hi"),
             QStringLiteral("tel:+15550100") }) {
        QString plainName = QStringLiteral("unset"), site = QStringLiteral("unset");
        QString const label = Ravel::RavelConfig::goToAddressLabel(url, 60, &plainName, &site);
        expect(label == QStringLiteral("Go to ") + url && plainName.isEmpty() && site.isEmpty(),
            QStringLiteral("RAV-255: '%1' has no site (got '%2', site '%3')").arg(url, label, site));
    }
    // A long site name always shows its ending, which says whose site it is.
    QString const fake = QStringLiteral("paypal.com.secure.login.account.verify.session.customer.support.evil.com");
    QString const longPath = QStringLiteral("/a-very-long-page-name-that-does-not-fit-in-the-row-at-all/index");
    for (QString const& text : { fake, fake + longPath, QStringLiteral("https://") + fake + QStringLiteral(":8443/?next=paypal.com") }) {
        QString const title = rowText(rowsFor(text), 0, "title");
        expect(title.startsWith(QStringLiteral("Go to \u2026")) && title.contains(QStringLiteral(".support.evil.com"))
                && !title.contains(QStringLiteral("paypal.com.")) && title.size() <= 66,
            QStringLiteral("RAV-223: a long site name keeps its ending (got '%1')").arg(title));
    }
    // RAV-244: whatever the name contains, the site part still ends the way the engine reads it.
    QString const start = QStringLiteral("paypal.com.secure.login.account.verify.session.customer.");
    QStringList odd;
    for (char const* sign : { "_", "~", "!", "$", "&", "'", "(", ")", "*", "+", ",", ";", "=", "\"", "`", "{", "}", "--", "%2e", "%5F" })
        odd.append(QString::fromUtf8(sign));
    odd.append({ QStringLiteral("\u3002"), QStringLiteral("\u200D"), QStringLiteral("\u200B"), QStringLiteral("\u00AD"), QStringLiteral("\u2044"),
        QStringLiteral("\u2215"), QStringLiteral("\u0338"), QStringLiteral("\uFF0F"), QStringLiteral("\u05D0"), QStringLiteral("\u202E"), QStringLiteral("\U0001F512") });
    for (QString const& sign : std::as_const(odd)) {
        struct Odd {
            QString typed;
            QString ending; // the end of the site, and what follows it
        };
        for (Odd const& name : { Odd { QStringLiteral("https://") + start + QStringLiteral("a") + sign + QStringLiteral("b.evil.com/paypal.com"), QStringLiteral(".evil.com/pay") },
                 Odd { QStringLiteral("http://") + start + sign + QStringLiteral("x.evil.com:8080?paypal.com"), QStringLiteral(".evil.com:8080") },
                 Odd { QStringLiteral("https://paypal.com") + sign + QStringLiteral("@") + start + QStringLiteral("a") + sign + QStringLiteral("b.evil.com/"), QStringLiteral(".evil.com") } }) {
            QString const title = rowText(rowsFor(name.typed), 0, "title");
            expect(title.startsWith(QStringLiteral("Go to \u2026")) && title.contains(name.ending) && title.size() <= 66,
                QStringLiteral("RAV-244: '%1' keeps its ending (got '%2')").arg(name.typed, title));
        }
    }
    expect(rowText(rowsFor(QStringLiteral("https://bank_of.evil.com/x")), 0, "title") == QStringLiteral("Go to bank_of.evil.com/x"),
        QStringLiteral("RAV-244: a short odd name is shown as it is"));
    QString const longPage = rowText(rowsFor(QStringLiteral("theverge.com") + longPath), 0, "title");
    expect(longPage.startsWith(QStringLiteral("Go to theverge.com/a-very")) && longPage.endsWith(QChar(0x2026)) && longPage.size() <= 66,
        QStringLiteral("RAV-223: a long page is cut at its end (got '%1')").arg(longPage));
    QString const longForeign = rowText(rowsFor(QStringLiteral("\u043F\u0440\u0438\u043C\u0435\u0440.").repeated(9) + QStringLiteral("evil.com")), 0, "title");
    expect(longForeign.contains(QStringLiteral(".evil.com")) && longForeign.startsWith(QStringLiteral("Go to \u2026")),
        QStringLiteral("RAV-497 (L4-85): long IDN punycode title keeps its ending (got '%1')").arg(longForeign));
    // RAV-497 (L4-68 / L4-85): BiDi override/ALM/control characters stripped from palette titles,
    // and HistoryStore::displayHostForUrl uses canonical punycode and backslash normalization.
    {
        QString const bidiUrl = QStringLiteral("https://bidi-test.example/");
        QString const bidiId = QStringLiteral("history:") + Ravel::HistoryStore::stableIdForUrl(bidiUrl);
        history.recordVisit(bidiUrl, QStringLiteral("Invoice \u202Efdp.exe\u061C\x1b[31m"));
        auto const bidiRows = provider.searchItems(QStringLiteral("bidi-test.example"), QStringLiteral("all"), 20);
        bool sawCleanTitle = false;
        for (auto const& row : bidiRows) {
            if (row.id == bidiId) {
                sawCleanTitle = !row.title.contains(QChar(0x202E)) && !row.title.contains(QChar(0x061C)) && !row.title.contains(QChar(0x1b));
            }
        }
        expect(sawCleanTitle, QStringLiteral("RAV-497 (L4-68): BiDi/control chars stripped from palette titles"));
        expect(Ravel::HistoryStore::displayHostForUrl(QStringLiteral("https://\u0430pple.com/")) == QStringLiteral("xn--pple-43d.com")
                && Ravel::HistoryStore::displayHostForUrl(QStringLiteral("https://evil.com\\@bank.com/")) == QStringLiteral("evil.com"),
            QStringLiteral("RAV-497 (L4-85): HistoryStore::displayHostForUrl uses canonical punycode and backslash normalization"));
    }
    // Unclear: search first, Go to second.
    for (QString const& text : { QStringLiteral("file.txt"), QStringLiteral("node.js"), QStringLiteral("main.cpp") }) {
        QVariantList const rows = rowsFor(text);
        expect(rows.size() == 2 && rowText(rows, 0, "id") == QStringLiteral("search:web")
                && rowText(rows, 1, "title") == QStringLiteral("Go to ") + text
                && rowText(rows, 1, "url") == QStringLiteral("https://") + text,
            QStringLiteral("RAV-223: '%1' searches first and offers Go to second (got %2)").arg(text, rowIds(rows).join(QLatin1Char(' '))));
    }

    // 3. A tab already on that exact address is second, never first, and listed once.
    QVariantList const open = rowsFor(QStringLiteral("theverge.com/tech"));
    QString const techId = QStringLiteral("tab:%1").arg(tech);
    expect(rowText(open, 0, "kind") == QStringLiteral("navigate") && rowText(open, 1, "id") == techId
            && rowText(open, 1, "title").startsWith(QStringLiteral("Switch to tab"))
            && rowText(open, 2, "id") == QStringLiteral("search:web")
            && rowIds(open).count(techId) == 1,
        QStringLiteral("RAV-223: an open tab on the exact address is offered second (got %1, '%2')")
            .arg(rowIds(open).join(QLatin1Char(' ')), rowText(open, 1, "title")));
    expect(rowText(verge, 1, "id") != techId && rowIds(verge).contains(techId)
            && !rowText(verge, static_cast<int>(rowIds(verge).indexOf(techId)), "title").startsWith(QStringLiteral("Switch to tab")),
        QStringLiteral("RAV-223: a tab on another page of the site is an ordinary match"));
    expect(rowText(rowsFor(QStringLiteral("nullbee.com")), 1, "id") == QStringLiteral("search:web"),
        QStringLiteral("RAV-223: the tab you are on isn't offered as one to switch to"));
    expect(rowIds(provider.searchCommandPalette(QStringLiteral("theverge.com"), QStringLiteral("all"), 1)).size() == 1
            && rowText(provider.searchCommandPalette(QStringLiteral("theverge.com"), QStringLiteral("all"), 1), 0, "kind") == QStringLiteral("navigate"),
        QStringLiteral("RAV-223: limit=1 keeps Go to"));

    // 5. The launcher list (palette.sock) never gets a Go to or search row, nor opens an address.
    for (QJsonValue const& v : provider.searchJson(QStringLiteral("theverge.com"), QStringLiteral("all"), 40)) {
        QString const kind = v.toObject().value(QStringLiteral("kind")).toString();
        expect(kind != QStringLiteral("navigate") && kind != QStringLiteral("search"),
            QStringLiteral("RAV-223: launcher results stay tabs, Spaces, History and actions (got %1)").arg(kind));
    }
    expect(!provider.execute(rowText(verge, 0, "id")).value(QStringLiteral("ok")).toBool(),
        QStringLiteral("RAV-223: a launcher can't open an address through a Go to row"));
    provider.setHistoryStoreForTesting(nullptr);
}

// RAV-223: whole words, starts of words and unbroken pieces match; scattered letters don't.
// RAV-264: the split actions are listed only for a page in a split, do what the hover card does, and
// can't close anything or touch a Sandboxed Space from the socket.
void testSplitActions()
{
    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);
    PaletteProvider provider(/*standaloneForTesting=*/true);
    provider.bind(&mgr, &cfg);

    auto listed = [&](bool forSocket = false) {
        QStringList out;
        for (PaletteItemResult const& item : provider.searchItems(QString(), QStringLiteral("action"), 200, forSocket)) {
            if (item.id.startsWith(QStringLiteral("action:split-")) && item.id != QStringLiteral("action:split-new-tab"))
                out << item.id.mid(13);
        }
        out.sort();
        return out;
    };
    auto run = [&](char const* what, bool socket = false) {
        QString const id = QStringLiteral("action:split-") + QLatin1String(what);
        return (socket ? provider.executeFromSocket(id) : provider.execute(id)).value(QStringLiteral("ok")).toBool();
    };
    auto order = [&](int id) {
        auto const* t = mgr.tabById(id);
        auto const* sg = t ? mgr.splitGroupById(t->splitGroupId) : nullptr;
        return sg ? sg->paneTabIds : QVector<int>();
    };

    int const a = mgr.createTab(QStringLiteral("https://a.example/"), true);
    int const b = mgr.createTab(QStringLiteral("https://b.example/"), false);
    int const c = mgr.createTab(QStringLiteral("https://c.example/"), false);
    expect(listed().isEmpty(), QStringLiteral("no split actions without a split (got %1)").arg(listed().join(QLatin1Char(' '))));
    expect(!run("swap") && !run("close") && mgr.tabById(a), QStringLiteral("split actions refuse without a split"));

    mgr.splitTabs(a, b, false, false);
    mgr.activateTab(a);
    expect(listed() == QStringList { QStringLiteral("close"), QStringLiteral("out"), QStringLiteral("pin"), QStringLiteral("swap") },
        QStringLiteral("two even pages: close, out, pin, swap (got %1)").arg(listed().join(QLatin1Char(' '))));
    expect(!listed(true).contains(QStringLiteral("close")), QStringLiteral("the socket never lists closing a split"));
    expect(!run("close", true) && mgr.tabById(a) && mgr.tabById(b), QStringLiteral("the socket can't close a split"));
    QVector<int> const before = order(a);
    expect(run("swap") && order(a) == QVector<int> { before.at(1), before.at(0) }, QStringLiteral("Swap Sides swaps"));
    expect(run("pin") && mgr.tabById(a)->isPinned && mgr.tabById(b)->isPinned && listed().contains(QStringLiteral("unpin")),
        QStringLiteral("Pin Split pins both"));
    expect(run("unpin") && !mgr.tabById(a)->isPinned && !mgr.tabById(b)->isPinned, QStringLiteral("Unpin Split unpins both"));

    mgr.splitTabs(a, c, false, false);
    mgr.setSplitPaneOrder(mgr.tabById(a)->splitGroupId, { a, b, c });
    mgr.setSplitPaneRatios(mgr.tabById(a)->splitGroupId, { 0.5, 0.3, 0.2 });
    mgr.activateTab(a);
    expect(listed() == QStringList { QStringLiteral("close"), QStringLiteral("even"), QStringLiteral("move-right"), QStringLiteral("out"), QStringLiteral("pin") },
        QStringLiteral("first of three uneven pages (got %1)").arg(listed().join(QLatin1Char(' '))));
    expect(run("move-right") && order(a) == QVector<int> { b, a, c }, QStringLiteral("Move Right moves one place"));
    expect(run("move-left") && order(a) == QVector<int> { a, b, c }, QStringLiteral("Move Left moves back"));
    expect(run("even") && !listed().contains(QStringLiteral("even")), QStringLiteral("Even Widths evens them"));
    expect(run("out") && mgr.tabById(a)->splitGroupId.isEmpty() && order(b) == QVector<int> { b, c }, QStringLiteral("Take Out leaves the others split"));

    // RAV-309: one page above another, and two by two.
    auto titleOf = [&](char const* what) {
        for (PaletteItemResult const& item : provider.searchItems(QString(), QStringLiteral("action"), 200, false)) {
            if (item.id == QStringLiteral("action:split-") + QLatin1String(what))
                return item.title;
        }
        return QString();
    };
    mgr.placeBesidePage(b, c, QStringLiteral("bottom"));
    mgr.setSplitPaneRatios(mgr.tabById(b)->splitGroupId, { 0.7, 0.3 });
    mgr.activateTab(b);
    expect(listed().contains(QStringLiteral("swap")) && !listed().contains(QStringLiteral("move-down")) && titleOf("swap").contains(QStringLiteral("Swap Places"))
            && titleOf("even").contains(QStringLiteral("Even Heights")),
        QStringLiteral("two stacked pages: Swap Places and Even Heights (got %1, %2)").arg(titleOf("swap"), titleOf("even")));
    int const d = mgr.createTab(QStringLiteral("https://d.example/"), false);
    mgr.layOutTabs({ a, b, c, d });
    expect(listed().contains(QStringLiteral("move-right")) && listed().contains(QStringLiteral("move-down")) && !listed().contains(QStringLiteral("move-left"))
            && !listed().contains(QStringLiteral("move-up")),
        QStringLiteral("top left of four moves right and down only (got %1)").arg(listed().join(QLatin1Char(' '))));
    expect(run("move-down") && order(a) == QVector<int> { c, a, b, d } && run("move-up") && order(a) == QVector<int> { a, c, b, d },
        QStringLiteral("Move Down and Move Up"));
    bool offersAdd = false;
    for (PaletteItemResult const& item : provider.searchItems(QStringLiteral("split"), QStringLiteral("action"), 200, false)) {
        offersAdd = offersAdd || item.id == QStringLiteral("action:split-new-tab");
        expect(!item.title.contains(QStringLiteral("pane"), Qt::CaseInsensitive) && !item.subtitle.contains(QStringLiteral("pane"), Qt::CaseInsensitive),
            QStringLiteral("no split action says \"pane\": %1, %2").arg(item.title, item.subtitle));
    }
    expect(offersAdd, QStringLiteral("typing \"split\" finds adding a tab"));
    mgr.unsplitTab(a);
    mgr.closeTab(d);
    mgr.placeBesidePage(b, c, QStringLiteral("right"));

    cfg.setSpaceLoginsMode(mgr.activeWorkspaceId(), QStringLiteral("sandboxed"));
    mgr.activateTab(b);
    expect(listed().contains(QStringLiteral("swap")) && listed(true).isEmpty(), QStringLiteral("a Sandboxed Space's split isn't listed for the socket"));
    expect(!run("swap", true) && order(b) == QVector<int> { b, c }, QStringLiteral("the socket can't move a Sandboxed Space's pages"));
    cfg.setSpaceLoginsMode(mgr.activeWorkspaceId(), QStringLiteral("shared"));

    mgr.activateTab(b);
    expect(run("close") && !mgr.tabById(b) && !mgr.tabById(c) && mgr.tabById(a), QStringLiteral("Close Split closes its tabs only"));
}

void testTextMatching()
{
    auto score = [](char const* query, QString const& text) {
        return PaletteProvider::scoreFuzzyMatch(QString::fromUtf8(query), text);
    };
    struct Case {
        char const* query;
        char const* text;
    };
    // Normal palette use: half a title, a word, a piece, initials, starts of several words.
    for (Case const& c : {
             Case { "nullb", "NullBee \u00B7 The locked brain" },
             Case { "locked brain", "NullBee \u00B7 The locked brain" },
             Case { "ube", "YouTube" },
             Case { "yt", "Dirt Town - YouTube" },
             Case { "ghr", "GitHub Repository" },
             Case { "nt", "New Tab" },
             Case { "newt", "New Tab" },
             Case { "opset", "Open Settings" },
             Case { "ts", "Toggle Sidebar" },
             Case { "tsi", "Toggle Sidebar" },
             Case { "mtts", "Move tab to Space\u2026" },
             Case { "ocpifb", "Open Current Page in Fallback Browser" },
             Case { "ocfb", "Open Current Page in Fallback Browser" },
             Case { "git rep", "GitHub Repository" },
             Case { "repo git", "GitHub Repository" },
             Case { "hn", "Hacker News" },
             Case { "ycomb", "news.ycombinator.com" },
             Case { "login.yahoo", "https://login.yahoo.com/account/challenge/password?.lang=en-US" },
             Case { "challenge", "https://login.yahoo.com/account/challenge/password?.lang=en-US" },
             Case { "\u4E16\u754C", "\u4F60\u597D\u4E16\u754C" },
         }) {
        expect(score(c.query, QString::fromUtf8(c.text)) > 0,
            QStringLiteral("RAV-223: '%1' still finds '%2'").arg(QString::fromUtf8(c.query), QString::fromUtf8(c.text)));
    }
    for (Case const& c : {
             Case { "theverge.com", "https://login.yahoo.com/account/challenge/password?.lang=en-US&src=the&verge=.com" },
             Case { "lac", "https://login.yahoo.com/account/challenge/password" }, // word starts of an address
             Case { "en-us", "https://login.yahoo.com/account/challenge/password?.lang=en-US" }, // after ?
             Case { "comments", "https://example.com/post#comments" },                          // after #
             Case { "https", "https://login.yahoo.com/account" },
             Case { "stngs", "Open Settings" },
             Case { "heal", "The best albums of 2026 so far" },
         }) {
        expect(score(c.query, QString::fromUtf8(c.text)) == 0,
            QStringLiteral("RAV-223: '%1' is not a match for '%2' (got %3)")
                .arg(QString::fromUtf8(c.query), QString::fromUtf8(c.text)).arg(score(c.query, QString::fromUtf8(c.text))));
    }
    // Letters whose lower case is unusual. The typed text goes in as it was typed.
    for (Case const& c : {
             Case { "\u0130stanbul", "\u0130stanbul" },
             Case { "istanbul", "\u0130stanbul gezi rehberi" },
             Case { "\u0130stanbul", "\u0130stanbul gezi rehberi" },
             Case { "\u0130stanbul", "Hotels in istanbul" },
             Case { "gezi \u0130stanbul", "\u0130stanbul gezi rehberi" },
             Case { "\u0130\u015F", "\u0130\u015F ilanlar\u0131" },
             Case { "ilanlar\u0131", "\u0130\u015F ilanlar\u0131" },
             Case { "stra\u00DFe", "Lange Stra\u00DFe 5" },
             Case { "STRA\u00DFE", "Lange Stra\u00DFe 5" },
             Case { "\u00E9cole", "\u00C9cole de musique" },
             Case { "\u00C9COLE", "\u00E9cole de musique" },
         }) {
        int const got = Ravel::TypedMatcher(QString::fromUtf8(c.query), QString()).scoreText(QString::fromUtf8(c.text));
        expect(got >= 480, QStringLiteral("RAV-223: '%1' finds '%2' (got %3)")
                .arg(QString::fromUtf8(c.query), QString::fromUtf8(c.text)).arg(got));
    }
    expect(score("c#", QStringLiteral("What is C#?")) > 0, QStringLiteral("RAV-223: # in a normal title is kept"));
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-palette-tests"));

    testLauncherDiscoveryAllNineAndSymlinkPreservation();
    testFuzzyRankingAndKindFiltering();
    testExecuteAndAllowListSecurity();
    testAutoDisableExternalLauncherLogic();
    testPaletteServerSecurityPermissionsAndSub10msLatency();
    testOrganizeSpacesAndMoveTabActions();
    testPaletteSocketTrustAndTitles();
    testArchivePaletteLookup();
    testSpaceOrderInPaletteMatchesTabManager();
    testCommandPaletteWebSearchRow();
    testOpenPeekPreservesSandboxedSpace();
    testEmptyQueryMruOrderAndRestartPersistence();
    testTypedAddressIsFirstRow();
    testTextMatching();
    testSplitActions();

    if (g_failures > 0) {
        std::cerr << g_failures << " palette test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-palette-tests passed!\n";
    return 0;
}
