#include "model/DownloadsManager.h"
#include "model/HistoryStore.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <cmath>
#include <iostream>

namespace {

int g_failures = 0;

void check(bool condition, char const* message)
{
    if (condition) {
        std::cout << "PASS: " << message << '\n';
    } else {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

void test_history_store()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "HistoryStore: created isolated temp directory");
    QString const histPath = tempDir.filePath(QStringLiteral("ravel/history.json"));

    // 1. URL filtering
    check(Ravel::HistoryStore::isRecordableUrl(QStringLiteral("https://ravelbrowser.com/docs")),
        "HistoryStore: accepts https:// URL");
    check(Ravel::HistoryStore::isRecordableUrl(QStringLiteral("http://127.0.0.1:8080/page")),
        "HistoryStore: accepts http:// loopback URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("ravel://settings")),
        "HistoryStore: rejects ravel:// internal URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("about:blank")),
        "HistoryStore: rejects about: URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("data:text/html,hi")),
        "HistoryStore: rejects data: URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("file:///etc/passwd")),
        "HistoryStore: rejects file:// URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("javascript:alert(1)")),
        "HistoryStore: rejects javascript: URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QString()),
        "HistoryStore: rejects empty URL");

    // 2. Disabled persistence MUST NOT write to disk
    {
        Ravel::HistoryStore disabled(/*standaloneForTesting=*/true);
        disabled.setPersistenceEnabled(false);
        disabled.recordVisit(QStringLiteral("https://no-write.example/a"), QStringLiteral("No Write"), {}, {}, 10000);
        check(!disabled.saveNow(), "HistoryStore: suppresses disk writes when persistenceEnabled is false");
    }

    // 3. Record visits, rapid-reload dedup, search ranking, remove, clear, and atomic 0700/0600 persistence
    {
        Ravel::HistoryStore store(/*standaloneForTesting=*/true);
        store.setHistoryPathForTesting(histPath);
        store.setPersistenceEnabled(true);

        qint64 const t0 = 1700000000000LL;
        store.recordVisit(QStringLiteral("https://nixos.org/manual"), QStringLiteral("NixOS Manual"), {}, QStringLiteral("default"), t0);
        store.recordVisit(QStringLiteral("https://nixos.org/manual"), QStringLiteral("NixOS Manual Updated"), {}, QStringLiteral("default"), t0 + 2000);
        check(store.count() == 1
                && store.entries().at(0).visitCount == 1
                && store.entries().at(0).title == QStringLiteral("NixOS Manual Updated"),
            "HistoryStore: deduplicates rapid reload within 5s without bumping visitCount");

        store.recordVisit(QStringLiteral("https://nixos.org/manual"), QStringLiteral("NixOS Manual"), {}, QStringLiteral("default"), t0 + 10000);
        check(store.count() == 1 && store.entries().at(0).visitCount == 2,
            "HistoryStore: increments visitCount on revisit after dedup window");

        store.recordVisit(QStringLiteral("https://ladybird.org/"), QStringLiteral("Ladybird Browser"), {}, QStringLiteral("default"), t0 + 20000);
        store.recordVisit(QStringLiteral("ravel://settings"), QStringLiteral("Settings"), {}, QStringLiteral("default"), t0 + 25000);
        check(store.count() == 2, "HistoryStore: ignores internal URLs during recordVisit");

        QVariantList const searchRes = store.search(QStringLiteral("nixos"), 20);
        check(searchRes.size() == 1
                && searchRes.at(0).toMap().value(QStringLiteral("url")).toString() == QStringLiteral("https://nixos.org/manual")
                && searchRes.at(0).toMap().value(QStringLiteral("host")).toString() == QStringLiteral("nixos.org"),
            "HistoryStore: search finds matching entry with host metadata");

        check(Ravel::HistoryStore::formatRelativeTime(t0, t0 + 15000) == QStringLiteral("Just now")
                && Ravel::HistoryStore::formatRelativeTime(t0, t0 + 125000) == QStringLiteral("2m ago")
                && Ravel::HistoryStore::formatRelativeTime(t0, t0 + 7300000) == QStringLiteral("2h ago"),
            "HistoryStore: formats relative timestamps cleanly");

        check(store.saveNow(), "HistoryStore: writes history.json atomically");

        QFileInfo const fileInfo(histPath);
        QFile::Permissions const fPerms = fileInfo.permissions();
        QFile::Permissions const dPerms = QFileInfo(fileInfo.absolutePath()).permissions();
        check((fPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                && (dPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                               | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0,
            "HistoryStore: enforces 0700 state directory and 0600 JSON file permissions");

        Ravel::HistoryStore reloaded(/*standaloneForTesting=*/true);
        reloaded.setHistoryPathForTesting(histPath);
        reloaded.setPersistenceEnabled(true);
        check(reloaded.load() && reloaded.count() == 2
                && reloaded.urlAt(0) == QStringLiteral("https://ladybird.org/")
                && reloaded.urlAt(1) == QStringLiteral("https://nixos.org/manual"),
            "HistoryStore: reloads persisted history in MRU order");

        check(reloaded.removeEntry(QStringLiteral("https://nixos.org/manual")) && reloaded.count() == 1,
            "HistoryStore: removeEntry deletes matching URL");
        reloaded.clearHistory();
        check(reloaded.count() == 0, "HistoryStore: clearHistory empties all entries");
    }

    // 4. Cap at kMaxEntries (2,000)
    {
        Ravel::HistoryStore capped(/*standaloneForTesting=*/true);
        for (int i = 0; i < Ravel::HistoryStore::kMaxEntries + 25; ++i) {
            capped.recordVisit(
                QStringLiteral("https://cap.example/page/%1").arg(i),
                QStringLiteral("Page %1").arg(i),
                {},
                QStringLiteral("default"),
                1700000000000LL + i * 10000LL);
        }
        check(capped.count() == Ravel::HistoryStore::kMaxEntries
                && capped.urlAt(0) == QStringLiteral("https://cap.example/page/%1").arg(Ravel::HistoryStore::kMaxEntries + 24),
            "HistoryStore: enforces 2,000 entry cap preserving newest visits");
    }
}

void test_downloads_manager()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "DownloadsManager: created isolated temp directory");
    QString const dlDir = tempDir.filePath(QStringLiteral("downloads"));
    QDir().mkpath(dlDir);

    // 1. Filename sanitization against path traversal & control characters
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("../../etc/passwd")) == QStringLiteral("passwd"),
        "DownloadsManager: sanitizeFilename strips POSIX directory traversal");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("..\\..\\Windows\\system.ini")) == QStringLiteral("system.ini"),
        "DownloadsManager: sanitizeFilename strips Windows backslash traversal");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("/etc/shadow")) == QStringLiteral("shadow"),
        "DownloadsManager: sanitizeFilename strips leading absolute paths");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral(".bashrc")) == QStringLiteral("bashrc"),
        "DownloadsManager: sanitizeFilename strips leading dotfiles");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("..")) == QStringLiteral("download")
            && Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("   ")) == QStringLiteral("download"),
        "DownloadsManager: sanitizeFilename falls back safely on empty or dot-only names");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("bad\x01\nname.txt")) == QStringLiteral("badname.txt"),
        "DownloadsManager: sanitizeFilename strips ASCII control characters");

    // 2. Collision deduplication & strict directory containment
    QString const p0 = Ravel::DownloadsManager::resolveUniqueDestinationPath(dlDir, QStringLiteral("report.pdf"));
    check(p0 == QDir(dlDir).filePath(QStringLiteral("report.pdf"))
            && Ravel::DownloadsManager::isPathInsideDirectory(p0, dlDir),
        "DownloadsManager: resolves clean unique filename inside downloads dir");
    {
        QFile f(p0);
        check(f.open(QIODevice::WriteOnly), "DownloadsManager: created first collision fixture");
        f.write("one");
        f.close();
    }
    QString const p1 = Ravel::DownloadsManager::resolveUniqueDestinationPath(dlDir, QStringLiteral("report.pdf"));
    check(p1 == QDir(dlDir).filePath(QStringLiteral("report (1).pdf")),
        "DownloadsManager: deduplicates first collision as 'report (1).pdf'");
    {
        QFile f(p1);
        check(f.open(QIODevice::WriteOnly), "DownloadsManager: created second collision fixture");
        f.write("two");
        f.close();
    }
    QString const p2 = Ravel::DownloadsManager::resolveUniqueDestinationPath(dlDir, QStringLiteral("report.pdf"));
    check(p2 == QDir(dlDir).filePath(QStringLiteral("report (2).pdf")),
        "DownloadsManager: deduplicates second collision as 'report (2).pdf'");

    QString const siblingDir = tempDir.filePath(QStringLiteral("downloads-evil"));
    QDir().mkpath(siblingDir);
    QString const outsideFile = QDir(siblingDir).filePath(QStringLiteral("payload.sh"));
    {
        QFile f(outsideFile);
        check(f.open(QIODevice::WriteOnly), "DownloadsManager: created outside sibling file fixture");
        f.write("nope");
        f.close();
    }
    check(!Ravel::DownloadsManager::isPathInsideDirectory(outsideFile, dlDir),
        "DownloadsManager: rejects sibling prefix path outside downloads directory");
    check(!Ravel::DownloadsManager::isPathInsideDirectory(dlDir + QStringLiteral("/../downloads-evil/payload.sh"), dlDir),
        "DownloadsManager: rejects '..' path traversal outside downloads directory");

    // 3. State machine, untouched flag, open/reveal containment, cancel, clearCompleted
    Ravel::DownloadsManager mgr(/*standaloneForTesting=*/true);
    mgr.setDownloadsDirectoryForTesting(dlDir);
    QStringList openedPaths;
    mgr.setOpenUrlHandlerForTesting([&](QString const& path) {
        openedPaths.append(path);
        return true;
    });

    check(!mgr.hasUntouched() && mgr.activeCount() == 0 && mgr.items().isEmpty(),
        "DownloadsManager: starts clean with no active or untouched items");

    QString const id1 = mgr.upsertDownloadForTesting(
        QStringLiteral("dl-1"),
        QStringLiteral("report.pdf"),
        QStringLiteral("https://example.com/report.pdf"),
        p0,
        50,
        100,
        QStringLiteral("downloading"));
    check(mgr.activeCount() == 1 && mgr.hasUntouched(),
        "DownloadsManager: active download increments activeCount and sets hasUntouched");

    mgr.markAllTouched();
    check(!mgr.hasUntouched() && mgr.activeCount() == 1,
        "DownloadsManager: markAllTouched clears hasUntouched while keeping activeCount");

    check(!mgr.openDownload(id1), "DownloadsManager: refuses to open incomplete download");

    mgr.upsertDownloadForTesting(
        id1,
        QStringLiteral("report.pdf"),
        QStringLiteral("https://example.com/report.pdf"),
        p0,
        100,
        100,
        QStringLiteral("completed"));
    check(mgr.activeCount() == 0 && mgr.openDownload(id1) && openedPaths.size() == 1,
        "DownloadsManager: opens completed download strictly inside downloads dir");
    check(mgr.revealDownload(id1) && openedPaths.size() == 2,
        "DownloadsManager: reveals containing folder strictly inside downloads dir");

    // Escaped path must NEVER be opened or revealed!
    QString const evilId = mgr.upsertDownloadForTesting(
        QStringLiteral("dl-evil"),
        QStringLiteral("payload.sh"),
        QStringLiteral("https://evil.example/payload.sh"),
        outsideFile,
        4,
        4,
        QStringLiteral("completed"));
    check(!mgr.openDownload(evilId) && !mgr.revealDownload(evilId),
        "DownloadsManager: refuses to open or reveal files outside downloads directory");

    QString const idActive = mgr.upsertDownloadForTesting(
        QStringLiteral("dl-2"),
        QStringLiteral("iso.img"),
        QStringLiteral("https://example.com/iso.img"),
        QDir(dlDir).filePath(QStringLiteral("iso.img")),
        10,
        100,
        QStringLiteral("downloading"));
    check(mgr.activeCount() == 1 && mgr.cancelDownload(idActive) && mgr.activeCount() == 0,
        "DownloadsManager: cancelDownload transitions active item to cancelled");

    mgr.clearCompleted();
    check(mgr.items().isEmpty(), "DownloadsManager: clearCompleted prunes all inactive items");
}

void test_reopen_closed_tab()
{
    Ravel::TabManager tm;
    QString const wsWork = tm.createWorkspace(QStringLiteral("Work"), QStringLiteral("W"));
    tm.switchWorkspace(wsWork);
    QString const folderId = tm.createGroup(QStringLiteral("Docs"), /*isPinned=*/true);

    int const t1 = tm.createTabInGroup(folderId, QStringLiteral("https://docs.example/a"), true);
    int const t2 = tm.createTabInWorkspace(wsWork, QStringLiteral("https://news.example/b"), true);
    int const tSettings = tm.openSettings();
    int const tBlank = tm.createTab(QString(), true);

    check(tm.closedTabCount() == 0, "TabManager: closedTabCount starts at 0");

    // Closing internal or blank tabs MUST NOT pollute closed-tab stack
    tm.closeTab(tSettings);
    tm.closeTab(tBlank);
    check(tm.closedTabCount() == 0, "TabManager: closing internal and blank tabs does not push onto closed stack");

    tm.closeTab(t1);
    tm.closeTab(t2);
    check(tm.closedTabCount() == 2, "TabManager: closing two web tabs pushes both onto closed stack");

    // Reopen MRU (t2 first)
    int const reopened2 = tm.reopenLastClosedTab();
    check(reopened2 >= 0
            && tm.activeTabId() == reopened2
            && tm.activeUrl() == QStringLiteral("https://news.example/b")
            && tm.closedTabCount() == 1,
        "TabManager: reopenLastClosedTab restores most recently closed tab and activates it");

    // Switch back to default workspace and reopen t1 -> restores into Work Space + Docs pinned folder!
    tm.switchWorkspace(QStringLiteral("default"));
    int const reopened1 = tm.reopenLastClosedTab();
    auto const* restoredTab1 = tm.tabById(reopened1);
    check(restoredTab1 != nullptr
            && restoredTab1->url == QStringLiteral("https://docs.example/a")
            && restoredTab1->workspaceId == wsWork
            && restoredTab1->groupId == folderId
            && restoredTab1->isPinned
            && tm.activeWorkspaceId() == wsWork,
        "TabManager: reopenLastClosedTab restores Space, pinned state, and folder cleanly");

    // Deleted Space fallback: close a tab in a temporary Space, delete that Space, reopen -> lands in active Space!
    QString const wsTemp = tm.createWorkspace(QStringLiteral("Temp"), QStringLiteral("T"));
    tm.switchWorkspace(wsTemp);
    int const tTemp = tm.createTabInWorkspace(wsTemp, QStringLiteral("https://temp.example/x"), true);
    tm.closeTab(tTemp);
    tm.switchWorkspace(QStringLiteral("default"));
    tm.deleteWorkspace(wsTemp);
    int const reopenedTemp = tm.reopenLastClosedTab();
    auto const* restoredTemp = tm.tabById(reopenedTemp);
    check(restoredTemp != nullptr
            && restoredTemp->url == QStringLiteral("https://temp.example/x")
            && restoredTemp->workspaceId == QStringLiteral("default"),
        "TabManager: reopenLastClosedTab falls back to active Space when original Space was deleted");

    // Cap at kMaxClosedTabs (25)
    for (int i = 0; i < Ravel::TabManager::kMaxClosedTabs + 5; ++i) {
        int const id = tm.createTab(QStringLiteral("https://stack.example/%1").arg(i), true);
        tm.closeTab(id);
    }
    check(tm.closedTabCount() == Ravel::TabManager::kMaxClosedTabs,
        "TabManager: caps closed tab stack at 25 entries");
}

void test_site_prefs_zoom()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "SitePrefsStore zoom: created isolated temp directory");
    QString const prefsPath = tempDir.filePath(QStringLiteral("ravel/site-prefs.json"));

    Ravel::SitePrefsStore writer;
    writer.setPrefsPathForTesting(prefsPath);
    writer.setPersistenceEnabled(true);

    check(std::abs(writer.zoomForUrl(QStringLiteral("https://example.com/a")) - 1.0) < 0.001,
        "SitePrefsStore zoom: defaults to 1.0 for unknown host");

    writer.setZoomForUrl(QStringLiteral("https://www.example.com/path"), 1.25);
    check(std::abs(writer.zoomForUrl(QStringLiteral("https://example.com/other")) - 1.25) < 0.001,
        "SitePrefsStore zoom: normalizes www. host and shares per-host zoom across paths");

    writer.setZoomForUrl(QStringLiteral("https://high.example/"), 9.5);
    writer.setZoomForUrl(QStringLiteral("https://low.example/"), 0.1);
    check(std::abs(writer.zoomForUrl(QStringLiteral("https://high.example/")) - 3.0) < 0.001
            && std::abs(writer.zoomForUrl(QStringLiteral("https://low.example/")) - 0.5) < 0.001,
        "SitePrefsStore zoom: clamps persisted zoom strictly to [0.50, 3.00]");

    check(writer.saveNow(), "SitePrefsStore zoom: persists per-host zoom atomically");

    Ravel::SitePrefsStore reader;
    reader.setPrefsPathForTesting(prefsPath);
    reader.setPersistenceEnabled(true);
    check(reader.load()
            && std::abs(reader.zoomForUrl(QStringLiteral("https://example.com/")) - 1.25) < 0.001
            && std::abs(reader.zoomForUrl(QStringLiteral("https://high.example/")) - 3.0) < 0.001
            && std::abs(reader.zoomForUrl(QStringLiteral("https://low.example/")) - 0.5) < 0.001,
        "SitePrefsStore zoom: reloads persisted per-host zoom levels cleanly");

    // Resetting to 1.0 prunes the stored entry
    reader.setZoomForUrl(QStringLiteral("https://example.com/"), 1.0);
    check(std::abs(reader.zoomForUrl(QStringLiteral("https://example.com/")) - 1.0) < 0.001
            && !reader.sitePref(QStringLiteral("example.com"), QStringLiteral("zoom")).isValid(),
        "SitePrefsStore zoom: resetting to 1.0 prunes stored zoom key");
}

}

int main(int argc, char** argv)
{
    qputenv("RAVEL_NO_SESSION", "1");
    qputenv("RAVEL_TEST_SANDBOX", "1");
    QGuiApplication app(argc, argv);

    test_history_store();
    test_downloads_manager();
    test_reopen_closed_tab();
    test_site_prefs_zoom();

    if (g_failures > 0) {
        std::cerr << g_failures << " essentials unit test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all RAV-35 essentials unit tests passed\n";
    return 0;
}
