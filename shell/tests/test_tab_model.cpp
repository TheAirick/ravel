#include "config/LocalTrustStore.h"
#include <QScopeGuard>
#include "config/ChromeResolver.h"
#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "config/SystemThemeBridge.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/FaviconPalette.h"
#include "engine/GlassBridge.h"
#include "engine/HoverOverlayRenderer.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "model/DownloadsManager.h"
#include <LibGfx/Bitmap.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include "ipc/ShellHandoff.h"
#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/DiscardSnapshot.h"
#include "media/MediaController.h"
#include "media/MprisService.h"
#include "media/PipGeometryStore.h"
#include "model/DownloadGuard.h"
#include "model/EssentialsModel.h"
#include "model/OpenFileLimit.h"
#include "model/PopupLimits.h"
#include "model/SessionStore.h"
#include "model/SidebarListModel.h"
#include "model/SitePrefsStore.h"
#include "model/StartPageController.h"
#include "model/TabManager.h"
#include "model/WorkspacesModel.h"

#include <QBuffer>
#include <QClipboard>
#include <QMimeData>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QProcess>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVector>

#include <csignal>
#include <sys/stat.h>
#include <sys/resource.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusConnection>
#    include <QDBusInterface>
#    include <QDBusObjectPath>
#    include <QDBusReply>
#endif

#include <atomic>
#include <cmath>
#include <ctime>
#include <functional>
#include <iostream>
#include <utility>

namespace {

int failures = 0;

void check(bool condition, char const* name)
{
    if (!condition) {
        std::cerr << "FAIL: " << name << '\n';
        ++failures;
        return;
    }
    std::cout << "PASS: " << name << '\n';
}

QByteArray read_file_bytes(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

void test_tab_creation_switching_and_closing()
{
    Ravel::TabManager manager;
    check(manager.rowCount() == 0 && manager.activeTabId() == -1,
        "TabManager starts empty with activeTabId == -1");

    int const t1 = manager.createTab(QStringLiteral("https://example.com"), true);
    check(manager.rowCount() == 1 && manager.activeTabId() == t1 && manager.activeIndex() == 0,
        "createTab creates first tab and activates it");
    check(manager.activeUrl() == QStringLiteral("https://example.com"),
        "activeUrl reflects initial URL of first tab");

    int const t2 = manager.createTab(QStringLiteral("https://nixos.org"), false);
    check(manager.rowCount() == 2 && manager.activeTabId() == t1 && manager.indexOfTab(t2) == 1,
        "createTab(..., activate=false) keeps existing tab active");

    int const t3 = manager.createTab(QStringLiteral("https://ladybird.org"), true);
    check(manager.rowCount() == 3 && manager.activeTabId() == t3 && manager.activeIndex() == 2,
        "createTab(..., activate=true) switches active tab to newly created tab");

    // Cycle next wraps from last -> first; cycle previous wraps from first -> last.
    manager.cycleNextTab();
    check(manager.activeTabId() == t1, "cycleNextTab wraps from last tab to first tab");
    manager.cyclePreviousTab();
    check(manager.activeTabId() == t3, "cyclePreviousTab wraps from first tab to last tab");

    // Activate middle tab, then close it -> adjacent next tab becomes active.
    check(manager.activateTab(t2) && manager.activeTabId() == t2, "activateTab switches to tab 2");
    check(manager.closeTab(t2) && manager.rowCount() == 2, "closeTab removes tab 2");
    check(manager.activeTabId() == t3, "closing active middle tab activates adjacent next tab");

    // Closing an inactive tab preserves the active tab.
    check(manager.closeTab(t1) && manager.rowCount() == 1 && manager.activeTabId() == t3,
        "closing inactive tab keeps active tab unchanged");

    // Closing the last remaining tab enters the calm Start Page (zero welcome tabs).
    check(manager.closeTab(t3) && manager.rowCount() == 0 && manager.activeTabId() == -1
            && manager.startPageState() == QStringLiteral("resting"),
        "RAV-67: closing last remaining tab enters resting Start Page with 0 tabs");
}

void test_middle_click_smart_placement()
{
    auto* cfg = Ravel::RavelConfig::instance();
    cfg->loadFromTomlStrings(QStringLiteral(
        "[tabs]\nlink_open_position = \"below-active\"\ninherit_folder = true\n"));

    Ravel::TabManager manager;
    QString const mediaFolder = manager.createGroup(QStringLiteral("Media"), /*isPinned=*/true);
    int const youtube = manager.createTabInGroup(mediaFolder, QStringLiteral("https://youtube.com"), true);
    int const spotify = manager.createTabInGroup(mediaFolder, QStringLiteral("https://spotify.com"), false);
    int const pinnedStandalone = manager.createTab(QStringLiteral("https://mail.example.com"), false);
    manager.setTabPinned(pinnedStandalone, true);

    QString const researchFolder = manager.createGroup(QStringLiteral("Research"), /*isPinned=*/false);
    int const a = manager.createTabInGroup(researchFolder, QStringLiteral("https://news.ycombinator.com"), true);
    int const d = manager.createTab(QStringLiteral("https://tail.example.com"), false);

    // 1. Middle-clicking 3 videos from YouTube inside the Pinned "Media" folder opens directly
    // underneath YouTube inside "Media" in A/B/C reading order and inherits pinned + groupId!
    int const vid1 = manager.openUrlFromSource(QStringLiteral("https://youtube.com/watch?v=1"), false, youtube);
    int const vid2 = manager.openUrlFromSource(QStringLiteral("https://youtube.com/watch?v=2"), false, youtube);
    int const vid3 = manager.openUrlFromSource(QStringLiteral("https://youtube.com/watch?v=3"), false, youtube);
    check(manager.indexOfTab(youtube) == 0
            && manager.indexOfTab(vid1) == 1
            && manager.indexOfTab(vid2) == 2
            && manager.indexOfTab(vid3) == 3
            && manager.indexOfTab(spotify) == 4,
        "RAV-6: middle-click chain from YouTube in Pinned Media folder opens directly underneath in A/B/C order");
    auto const* tVid1 = manager.tabById(vid1);
    auto const* tVid3 = manager.tabById(vid3);
    check(tVid1 && tVid1->groupId == mediaFolder && tVid1->isPinned
            && tVid3 && tVid3->groupId == mediaFolder && tVid3->isPinned,
        "RAV-6: spawned tabs inside Pinned Media folder inherit groupId and isPinned");

    // 2. Three background middle-clicks from tab A in a Today folder insert directly below A
    // in A/B/C reading order, inheriting A's Today folder and staying in background.
    int const b = manager.openUrlFromSource(QStringLiteral("https://b.example.com"), false, a);
    int const c = manager.openUrlFromSource(QStringLiteral("https://c.example.com"), false, a);
    int const e = manager.openUrlFromSource(QStringLiteral("https://e.example.com"), false, a);

    check(manager.activeTabId() == a, "background middle-click leaves source tab active");
    int const idxA = manager.indexOfTab(a);
    check(manager.indexOfTab(b) == idxA + 1
            && manager.indexOfTab(c) == idxA + 2
            && manager.indexOfTab(e) == idxA + 3
            && manager.indexOfTab(d) == idxA + 4,
        "middle-click spawns tabs directly below source in reading order");

    auto const* tabB = manager.tabById(b);
    auto const* tabC = manager.tabById(c);
    check(tabB && tabB->groupId == researchFolder && !tabB->isPinned
            && tabC && tabC->groupId == researchFolder && !tabC->isPinned,
        "middle-click spawned tabs inherit source Today group");

    // 3. Middle-click from a standalone Pinned tab (no folder) goes to top of Today
    // in A/B/C reading order and does not inherit isPinned.
    int const fromPinned1 = manager.openUrlFromSource(QStringLiteral("https://doc1.example.com"), false, pinnedStandalone);
    int const fromPinned2 = manager.openUrlFromSource(QStringLiteral("https://doc2.example.com"), false, pinnedStandalone);
    int const fromPinned3 = manager.openUrlFromSource(QStringLiteral("https://doc3.example.com"), false, pinnedStandalone);
    int const idxFirstToday = manager.indexOfTab(fromPinned1);
    check(manager.indexOfTab(fromPinned2) == idxFirstToday + 1
            && manager.indexOfTab(fromPinned3) == idxFirstToday + 2
            && manager.indexOfTab(a) == idxFirstToday + 3,
        "middle-click chain from standalone pinned tab inserts at top of Today in A/B/C reading order");
    auto const* tabFromPinned1 = manager.tabById(fromPinned1);
    auto const* tabFromPinned3 = manager.tabById(fromPinned3);
    check(tabFromPinned1 && tabFromPinned1->groupId.isEmpty() && !tabFromPinned1->isPinned
            && tabFromPinned3 && tabFromPinned3->groupId.isEmpty() && !tabFromPinned3->isPinned,
        "middle-click from standalone pinned tab opens in Today without pinned flag");

    // 4. link_open_position = "bottom" inside Media folder appends at the bottom of Media folder,
    // and top-level spawns append at the bottom of Today.
    cfg->setLinkOpenPosition(QStringLiteral("bottom"));
    int const mediaBottom = manager.openUrlFromSource(QStringLiteral("https://youtube.com/watch?v=bottom"), false, youtube);
    auto const* tMediaBottom = manager.tabById(mediaBottom);
    check(tMediaBottom && tMediaBottom->groupId == mediaFolder && tMediaBottom->isPinned
            && manager.indexOfTab(mediaBottom) == manager.indexOfTab(spotify) + 1,
        "RAV-6: link_open_position=bottom appends to bottom of inherited folder");
    int const todayBottom = manager.openUrlFromSource(QStringLiteral("https://bottom-today.example.com"), false, pinnedStandalone);
    check(manager.indexOfTab(todayBottom) == manager.rowCount() - 1,
        "RAV-6: link_open_position=bottom appends standalone spawn to bottom of Today");

    // 5. link_open_position = "top" inside Media folder inserts at the top of Media folder,
    // and top-level spawns insert at the top of Today.
    cfg->setLinkOpenPosition(QStringLiteral("top"));
    int const mediaTop = manager.openUrlFromSource(QStringLiteral("https://youtube.com/watch?v=top"), false, spotify);
    auto const* tMediaTop = manager.tabById(mediaTop);
    check(tMediaTop && tMediaTop->groupId == mediaFolder && tMediaTop->isPinned
            && manager.indexOfTab(mediaTop) == 0,
        "RAV-6: link_open_position=top inserts at top of inherited folder");
    int const todayTop = manager.openUrlFromSource(QStringLiteral("https://top-today.example.com"), false, pinnedStandalone);
    auto const* tTodayTop = manager.tabById(todayTop);
    check(tTodayTop && !tTodayTop->isPinned && tTodayTop->groupId.isEmpty()
            && manager.indexOfTab(todayTop) == manager.indexOfTab(fromPinned1) - 1,
        "RAV-6: link_open_position=top inserts standalone spawn at top of Today");

    // 6. inherit_folder = false forces spawns from inside Media folder out into Today (unpinned, no groupId).
    cfg->setLinkOpenPosition(QStringLiteral("below-active"));
    cfg->setInheritFolder(false);
    int const noInherit = manager.openUrlFromSource(QStringLiteral("https://youtube.com/watch?v=escape"), false, youtube);
    auto const* tNoInherit = manager.tabById(noInherit);
    check(tNoInherit && tNoInherit->groupId.isEmpty() && !tNoInherit->isPinned,
        "RAV-6: inherit_folder=false opens link from pinned folder in Today without inheriting folder or pinned flag");

    // Restore defaults and verify background spawn signal fires only for activate=false.
    cfg->setInheritFolder(true);
    QVector<int> spawnedSignals;
    QObject::connect(&manager, &Ravel::TabManager::tabSpawnedInBackground, &manager, [&](int id) {
        spawnedSignals.append(id);
    });
    int const bgTab = manager.openUrlFromSource(QStringLiteral("https://bg.example.com"), false, a);
    int const fgTab = manager.openUrlFromSource(QStringLiteral("https://fg.example.com"), true, a);
    auto const* bgEntry = manager.tabById(bgTab);
    auto const* fgEntry = manager.tabById(fgTab);
    check(spawnedSignals.size() == 1 && spawnedSignals.first() == bgTab
            && bgEntry && bgEntry->recentlySpawned
            && fgEntry && !fgEntry->recentlySpawned && manager.activeTabId() == fgTab,
        "openUrlFromSource emits tabSpawnedInBackground and sets recentlySpawned only for background spawns");
}

void test_tab_groups_crud_and_utilities()
{
    Ravel::TabManager manager;

    // 1. Group creation & max nesting depth 2 guard (§2.6)
    QString const gRoot = manager.createGroup(QStringLiteral("AI"), /*isPinned=*/true, QColor(QStringLiteral("#7AA2F7")));
    check(!gRoot.isEmpty() && manager.groupById(gRoot) != nullptr, "createGroup creates top-level pinned group");
    check(manager.groupById(gRoot)->isPinned && manager.groupById(gRoot)->isExpanded,
        "newly created group starts expanded with requested pinned state");

    QString const gChild = manager.createGroup(QStringLiteral("Models"), /*isPinned=*/false, QColor(), gRoot);
    check(!gChild.isEmpty() && manager.groupById(gChild) != nullptr
            && manager.groupById(gChild)->parentGroupId == gRoot
            && manager.groupById(gChild)->isPinned,
        "createGroup supports depth-2 subgroup inheriting parent pinned state");

    QString const gTooDeep = manager.createGroup(QStringLiteral("TooDeep"), true, QColor(), gChild);
    check(gTooDeep.isEmpty(), "createGroup rejects depth-3 nesting (> max depth 2)");

    QString const gBadParent = manager.createGroup(QStringLiteral("BadParent"), false, QColor(), QStringLiteral("missing-id"));
    check(gBadParent.isEmpty(), "createGroup rejects unknown parentGroupId");

    // 2. Rename, color, expand/collapse
    check(manager.renameGroup(gRoot, QStringLiteral("AI Research"))
            && manager.groupById(gRoot)->name == QStringLiteral("AI Research"),
        "renameGroup updates group name");
    check(!manager.renameGroup(gRoot, QStringLiteral("   ")), "renameGroup rejects blank names");

    check(manager.setGroupColor(gRoot, QColor(QStringLiteral("#9ECE6A")))
            && manager.groupById(gRoot)->color == QColor(QStringLiteral("#9ECE6A")),
        "setGroupColor updates color");
    check(manager.setGroupColor(gRoot, QColor(0, 0, 0, 0))
            && !manager.groupById(gRoot)->color.isValid(),
        "setGroupColor with transparent color resets to invalid default QColor");

    check(manager.toggleGroupExpanded(gRoot) && !manager.groupById(gRoot)->isExpanded,
        "toggleGroupExpanded collapses expanded group");
    check(manager.setGroupExpanded(gRoot, true) && manager.groupById(gRoot)->isExpanded,
        "setGroupExpanded expands collapsed group");

    // 3. Pin/unpin group moves group, child subgroup, and member tabs cleanly
    int const t1 = manager.createTabInGroup(gRoot, QStringLiteral("https://claude.ai"), true);
    int const t2 = manager.createTabInGroup(gChild, QStringLiteral("https://chatgpt.com"), false);
    check(manager.tabById(t1)->isPinned && manager.tabById(t2)->isPinned,
        "createTabInGroup inherits pinned state from group");

    check(manager.setGroupPinned(gRoot, false), "setGroupPinned(false) unpins group tree");
    check(!manager.groupById(gRoot)->isPinned && !manager.groupById(gChild)->isPinned
            && !manager.tabById(t1)->isPinned && !manager.tabById(t2)->isPinned,
        "setGroupPinned updates group, child subgroup, and all member tabs");

    check(manager.setGroupPinned(gRoot, true), "setGroupPinned(true) pins group tree back");
    check(manager.groupById(gRoot)->isPinned && manager.groupById(gChild)->isPinned
            && manager.tabById(t1)->isPinned && manager.tabById(t2)->isPinned,
        "setGroupPinned(true) restores pinned flag across group tree");

    // 4. addTabToNewGroup, duplicateTab, mute/audio, groupsForPicker
    int const todayTab = manager.createTab(QStringLiteral("https://nixos.org"), true);
    QString const pinnedFromTodayGrp = manager.addTabToNewGroup(todayTab, QStringLiteral("Linux"));
    check(!pinnedFromTodayGrp.isEmpty() && manager.groupById(pinnedFromTodayGrp) != nullptr
            && manager.groupById(pinnedFromTodayGrp)->isPinned
            && manager.tabById(todayTab)->isPinned
            && manager.tabById(todayTab)->groupId == pinnedFromTodayGrp,
        "addTabToNewGroup creates a Pinned folder above the divider and pins the tab into it");

    int const dupTab = manager.duplicateTab(todayTab);
    check(dupTab > 0 && dupTab != todayTab
            && manager.tabById(dupTab)->url == QStringLiteral("https://nixos.org")
            && manager.tabById(dupTab)->groupId == pinnedFromTodayGrp
            && manager.activeTabId() == dupTab,
        "duplicateTab clones URL and group and activates the duplicate");

    manager.setTabAudibleForTesting(dupTab, true);
    check(manager.tabById(dupTab)->isAudible && !manager.tabById(dupTab)->isMuted,
        "setTabAudibleForTesting marks tab audible");
    check(manager.toggleTabMuted(dupTab) && manager.tabById(dupTab)->isMuted,
        "toggleTabMuted toggles mute on");
    check(!manager.toggleTabMuted(dupTab) && !manager.tabById(dupTab)->isMuted,
        "toggleTabMuted toggles mute off");

    QVariantList const picker = manager.groupsForPicker();
    check(picker.size() == 3, "groupsForPicker returns all 3 groups in current workspace");

    // 5. closeGroup closes member tabs + child subgroups while preserving remaining tabs
    check(manager.closeGroup(gRoot), "closeGroup closes pinned group tree");
    check(manager.groupById(gRoot) == nullptr && manager.groupById(gChild) == nullptr
            && manager.tabById(t1) == nullptr && manager.tabById(t2) == nullptr,
        "closeGroup removes parent group, child subgroup, and all member tabs");

    // Closing the last remaining group leaves zero tabs and enters the Start Page.
    check(manager.closeGroup(pinnedFromTodayGrp), "closeGroup closes final group");
    check(manager.rowCount() == 0 && manager.activeTabId() == -1
            && manager.startPageState() == QStringLiteral("resting"),
        "RAV-67: closing final group enters resting Start Page instead of creating a welcome tab");
}

void test_today_clear_sort_and_tidy()
{
    Ravel::TabManager manager;
    int modelResets = 0;
    QObject::connect(&manager, &QAbstractItemModel::modelReset, &manager, [&]() { ++modelResets; });

    int const pinned = manager.createTab(QStringLiteral("https://pinned.example.com"), true);
    manager.setTabPinned(pinned, true);

    int const zTab = manager.createTab(QStringLiteral("https://zeta.org/page"), false);
    int const aTab = manager.createTab(QStringLiteral("https://alpha.org/home"), false);
    int const mTab = manager.createTab(QStringLiteral("https://middle.org/docs"), false);

    // Activate in specific order: aTab, then zTab -> recent order should be zTab, aTab, mTab.
    manager.activateTab(aTab);
    manager.activateTab(zTab);

    manager.sortTodayTabs(QStringLiteral("recent"));
    check(modelResets == 0, "sortTodayTabs uses beginMoveRows without resetting TabManager model");
    check(manager.indexOfTab(zTab) < manager.indexOfTab(aTab)
            && manager.indexOfTab(aTab) < manager.indexOfTab(mTab),
        "sortTodayTabs(recent) orders Today tabs by descending lastActivatedMs");

    manager.sortTodayTabs(QStringLiteral("domain"));
    check(manager.indexOfTab(aTab) < manager.indexOfTab(mTab)
            && manager.indexOfTab(mTab) < manager.indexOfTab(zTab),
        "sortTodayTabs(domain) orders Today tabs alphabetically by normalized host");

    // Smart domain-affinity Tidy: stray youtube.com Today tabs move directly into existing Pinned "Media" folder,
    // remaining 2+ github.com tabs create a clean Pinned "GitHub" folder, non-http schemes are ignored, and Undo reverts all!
    QString const mediaFolder = manager.createGroup(QStringLiteral("Media"), /*isPinned=*/true);
    int const existingYt = manager.createTabInGroup(mediaFolder, QStringLiteral("https://www.youtube.com/watch?v=existing"), false);
    check(manager.tabById(existingYt)->isPinned && manager.tabById(existingYt)->groupId == mediaFolder,
        "existing Media folder holds a youtube.com tab above the divider");

    int const gh1 = manager.createTab(QStringLiteral("https://github.com/org/repo1"), false);
    int const gh2 = manager.createTab(QStringLiteral("https://www.github.com/org/repo2"), false);
    int const yt1 = manager.createTab(QStringLiteral("https://youtube.com/watch?v=1"), false);
    int const yt2 = manager.createTab(QStringLiteral("https://youtube.com/watch?v=2"), false);
    int const data1 = manager.createTab(QStringLiteral("data:text/html,<h1>one</h1>"), false);
    int const data2 = manager.createTab(QStringLiteral("data:text/html,<h1>two</h1>"), false);
    int const file1 = manager.createTab(QStringLiteral("file:///tmp/notes.html"), false);
    int const file2 = manager.createTab(QStringLiteral("file:///tmp/notes.html"), false);
    int const about1 = manager.createTab(QStringLiteral("about:blank"), false);
    int const about2 = manager.createTab(QStringLiteral("about:blank"), false);

    int const organized = manager.tidyTodayTabs();
    check(organized >= 4 && manager.hasTidyUndo() && !manager.tidyNoticeText().isEmpty(),
        "tidyTodayTabs reports organized count and populates SidebarTray undo notice");
    check(manager.tabById(yt1)->groupId == mediaFolder && manager.tabById(yt1)->isPinned
            && manager.tabById(yt2)->groupId == mediaFolder && manager.tabById(yt2)->isPinned,
        "smart domain-affinity tidyTodayTabs moves stray youtube.com Today tabs directly into existing Media folder");
    check(!manager.tabById(gh1)->groupId.isEmpty()
            && manager.tabById(gh1)->groupId == manager.tabById(gh2)->groupId
            && manager.tabById(gh1)->isPinned && manager.tabById(gh2)->isPinned,
        "tidyTodayTabs groups 2+ ungrouped github.com tabs into a Pinned folder");
    auto const* ghGroup = manager.groupById(manager.tabById(gh1)->groupId);
    check(ghGroup && ghGroup->name == QStringLiteral("GitHub") && ghGroup->isPinned,
        "tidyTodayTabs names GitHub folder cleanly as a Pinned folder above the divider");
    check(manager.tabById(aTab)->groupId.isEmpty() && !manager.tabById(aTab)->isPinned,
        "tidyTodayTabs leaves singleton-domain tabs ungrouped in Today");
    check(manager.tabById(data1)->groupId.isEmpty() && manager.tabById(data2)->groupId.isEmpty()
            && manager.tabById(file1)->groupId.isEmpty() && manager.tabById(file2)->groupId.isEmpty()
            && manager.tabById(about1)->groupId.isEmpty() && manager.tabById(about2)->groupId.isEmpty()
            && manager.groups().size() == 2,
        "tidyTodayTabs never groups data:, file:, or about: tabs into bogus host groups");

    // 1-click Undo reverts smart Tidy cleanly (puts YouTube & GitHub tabs back into Today and removes empty created GitHub folder)
    int const undoneTidy = manager.undoLastTidy();
    check(undoneTidy >= 4 && !manager.hasTidyUndo()
            && !manager.tabById(yt1)->isPinned && manager.tabById(yt1)->groupId.isEmpty()
            && !manager.tabById(yt2)->isPinned && manager.tabById(yt2)->groupId.isEmpty()
            && !manager.tabById(gh1)->isPinned && manager.tabById(gh1)->groupId.isEmpty()
            && manager.groups().size() == 1 && manager.groupById(mediaFolder) != nullptr,
        "undoLastTidy restores moved tabs to Today, preserves existing Media folder, and removes newly created empty folders");

    // Pure domain-affinity Tidy (only 2 YouTube tabs) produces "Moved 2 tabs to Media" summary
    manager.closeTab(gh1);
    manager.closeTab(gh2);
    manager.closeTab(data1);
    manager.closeTab(data2);
    manager.closeTab(file1);
    manager.closeTab(file2);
    manager.closeTab(about1);
    manager.closeTab(about2);
    int const movedOnly = manager.tidyTodayTabs();
    check(movedOnly == 2 && manager.tidyNoticeText() == QStringLiteral("Moved 2 tabs to Media")
            && manager.tabById(yt1)->groupId == mediaFolder && manager.tabById(yt2)->groupId == mediaFolder,
        "tidyTodayTabs reports exact 'Moved 2 tabs to Media' summary when filing into an existing folder");
    manager.undoLastTidy();

    // Safe Archive-Backed Clear: archives inactive, non-audible Today tabs while preserving active tab, audible tab, Pinned, and Essentials!
    manager.activateTab(aTab);
    manager.setTabAudibleForTesting(mTab, true);
    int const todayBeforeClear = manager.todayCount();
    int const cleared = manager.clearTodayTabs();
    // Active aTab and audible mTab stay alive; zTab, yt1, yt2 (3 tabs) are archived!
    check(cleared == todayBeforeClear - 2
            && manager.tabById(aTab) != nullptr
            && manager.tabById(mTab) != nullptr
            && manager.tabById(pinned) != nullptr
            && manager.tabById(zTab) == nullptr
            && manager.archivedCount() == cleared
            && manager.lastArchivedCount() == cleared
            && manager.lastArchiveReason() == QStringLiteral("cleared"),
        "safe clearTodayTabs archives inactive non-audible Today tabs while keeping active, audible, and Pinned tabs safe");

    // Clicking Undo restores every cleared tab cleanly!
    int const restoredClear = manager.undoLastArchive();
    check(restoredClear == cleared && manager.todayCount() == todayBeforeClear
            && manager.archivedCount() == 0 && manager.lastArchivedCount() == 0,
        "undoLastArchive restores every cleared Today tab cleanly");

    // When only the active Today tab exists (no other Today tabs), clearTodayTabs safely does nothing (returns 0).
    manager.setTabAudibleForTesting(mTab, false);
    QVector<int> otherTodayIds;
    for (auto const& t : manager.tabs()) {
        if (!t.isEssential && !t.isPinned && t.workspaceId == manager.activeWorkspaceId() && t.id != aTab)
            otherTodayIds.append(t.id);
    }
    for (int id : otherTodayIds)
        manager.closeTab(id);
    check(manager.todayCount() == 1 && manager.clearTodayTabs() == 0 && manager.tabById(aTab) != nullptr,
        "clearTodayTabs with only the active Today tab keeps it safe and returns 0");
}

void test_sidebar_list_model_rules_and_diffs()
{
    Ravel::RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral(R"TOML(
[sidebar]
new_tab_position = "bottom"
[tabs]
collapsed_group_shows = "active-and-loaded"
)TOML"));

    Ravel::TabManager manager;
    Ravel::SidebarListModel model;
    model.setConfig(&cfg);
    model.setTabManager(&manager);

    int resets = 0;
    int inserts = 0;
    int removes = 0;
    QObject::connect(&model, &QAbstractItemModel::modelReset, &model, [&]() { ++resets; });
    QObject::connect(&model, &QAbstractItemModel::rowsInserted, &model, [&](QModelIndex const&, int, int) { ++inserts; });
    QObject::connect(&model, &QAbstractItemModel::rowsRemoved, &model, [&](QModelIndex const&, int, int) { ++removes; });

    // Setup: 1 ungrouped pinned tab, 1 pinned group ("AI") with 2 direct tabs + 1 nested subgroup with 1 tab,
    // plus 2 Today tabs.
    int const pSolo = manager.createTab(QStringLiteral("https://mail.example.com"), true);
    manager.setTabPinned(pSolo, true);

    QString const gAI = manager.createGroup(QStringLiteral("AI"), /*isPinned=*/true);
    int const pActive = manager.createTabInGroup(gAI, QStringLiteral("https://claude.ai"), true);
    int const pLoaded = manager.createTabInGroup(gAI, QStringLiteral("https://docs.rs"), false);
    int const pAsleep = manager.createTabInGroup(gAI, QStringLiteral("https://archive.org"), false);
    manager.setTabLoaded(pAsleep, false);

    QString const gSub = manager.createGroup(QStringLiteral("Sub"), /*isPinned=*/true, QColor(), gAI);
    int const pSubLoaded = manager.createTabInGroup(gSub, QStringLiteral("https://sub.example.com"), false);

    int const today1 = manager.createTab(QStringLiteral("https://today1.example.com"), false);
    int const today2 = manager.createTab(QStringLiteral("https://today2.example.com"), false);

    // Verify expanded order:
    // [0] pSolo (tab), [1] gAI (group, d=0), [2] pActive (d=1), [3] pLoaded (d=1),
    // [4] pAsleep (d=1), [5] gSub (group, d=1), [6] pSubLoaded (d=2),
    // [7] divider, [8] today1, [9] today2
    check(model.rowCount() == 10, "SidebarListModel expanded row count matches Pinned + Divider + Today");
    check(model.rowAt(0)->tabId == pSolo && model.rowAt(0)->isPinned && model.rowAt(0)->depth == 0,
        "SidebarListModel places ungrouped pinned tab first at depth 0");
    check(model.rowAt(1)->kind == QStringLiteral("group") && model.rowAt(1)->groupId == gAI
            && model.rowAt(1)->childCount == 4 && model.rowAt(1)->activeInGroup,
        "SidebarListModel computes group childCount (including nested subgroup) and activeInGroup");
    check(model.rowAt(5)->kind == QStringLiteral("group") && model.rowAt(5)->depth == 1
            && model.rowAt(6)->tabId == pSubLoaded && model.rowAt(6)->depth == 2 && !model.rowAt(6)->isPeek,
        "SidebarListModel renders nested depth-2 subgroup and children at depth 2 when expanded");
    check(model.rowAt(7)->kind == QStringLiteral("divider"),
        "SidebarListModel places divider between Pinned and Today");
    check(model.rowAt(8)->tabId == today1 && model.rowAt(9)->tabId == today2,
        "SidebarListModel places Today tabs after divider");
    check(model.rowIndexForTab(today2) == 9, "rowIndexForTab locates Today tab row index accurately");

    // Collapse gAI under default "active-and-loaded" mode (§4.1):
    // Should remove pAsleep and gSub header, keep pActive, pLoaded, and pSubLoaded as peek children (depth=1, isPeek=true),
    // using incremental beginRemoveRows/dataChanged (ZERO modelReset!).
    resets = 0;
    removes = 0;
    manager.setGroupExpanded(gAI, false);
    check(resets == 0 && removes > 0, "collapsing group uses incremental row removal without modelReset");
    // Expected: pSolo(0), gAI(1), pActive(2,peek), pLoaded(3,peek), pSubLoaded(4,peek), divider(5), today1(6), today2(7)
    check(model.rowCount() == 8, "collapsed active-and-loaded shows active + loaded children (including nested)");
    check(model.rowAt(2)->tabId == pActive && model.rowAt(2)->isPeek && model.rowAt(2)->depth == 1
            && model.rowAt(3)->tabId == pLoaded && model.rowAt(3)->isPeek && model.rowAt(3)->depth == 1
            && model.rowAt(4)->tabId == pSubLoaded && model.rowAt(4)->isPeek && model.rowAt(4)->depth == 1,
        "collapsed active-and-loaded marks peek children with isPeek=true at depth=1 and hides asleep tabs");
    check(model.rowIndexForTab(pAsleep) == -1, "asleep tab is hidden under collapsed group");

    // Live-switch config to collapsed_group_shows = "active" (strict Zen):
    resets = 0;
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
    check(resets == 0, "live switching collapsed_group_shows to active diffs incrementally");
    // Expected: pSolo(0), gAI(1), pActive(2,peek), divider(3), today1(4), today2(5)
    check(model.rowCount() == 6 && model.rowAt(2)->tabId == pActive && model.rowAt(2)->isPeek
            && model.rowIndexForTab(pLoaded) == -1 && model.rowIndexForTab(pSubLoaded) == -1,
        "collapsed_group_shows=active shows ONLY the active tab as peek child");

    // RAV-30 regression: collapsed folder ("active") keeps playing audio / Auto-PiP video tabs visible
    // after switching away, and hides them cleanly once audio stops and PiP exits!
    {
        Ravel::MediaController mediaCtrl;
        mediaCtrl.setConfigForTesting(&cfg);
        mediaCtrl.setTabManager(&manager);

        // Start audio + playing video on pActive inside collapsed gAI, then switch away to today1 -> Auto-PiP activates!
        manager.setTabAudibleForTesting(pActive, true);
        mediaCtrl.setMediaStateForTesting(pActive, {
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("videoWidth"), 1280 },
            { QStringLiteral("videoHeight"), 720 },
        });
        resets = 0;
        manager.activateTab(today1);
        check(mediaCtrl.pipActive() && mediaCtrl.pipTabId() == pActive
                && manager.tabById(pActive)->isInPip
                && model.rowIndexForTab(pActive) >= 0
                && model.rowAt(model.rowIndexForTab(pActive))->isPeek
                && model.rowAt(model.rowIndexForTab(pActive))->isInPip
                && resets == 0,
            "RAV-30: switching away from playing video tab in collapsed folder triggers Auto-PiP and keeps tab visible under collapsed folder");

        // Mute / stop audio while still in PiP -> tab MUST STILL stay visible because isInPip == true,
        // even after collapsing the folder again clears kept tabs (RAV-4 + RAV-36)!
        manager.setTabAudibleForTesting(pActive, false);
        manager.setGroupExpanded(gAI, false);
        check(model.rowIndexForTab(pActive) >= 0 && model.rowAt(model.rowIndexForTab(pActive))->isInPip,
            "RAV-30: collapsed folder keeps PiP tab visible even when audio is muted/silent and kept tabs are cleared");

        // Exit PiP while still inactive, silent, and not kept -> tab MUST immediately hide under collapsed folder!
        resets = 0;
        mediaCtrl.exitPip(false);
        check(!manager.tabById(pActive)->isInPip
                && model.rowIndexForTab(pActive) == -1
                && resets == 0,
            "RAV-30: exiting PiP with audio stopped hides inactive tab under collapsed folder incrementally");

        // Audio-only background playback (no PiP) inside collapsed folder also stays visible until audio stops!
        manager.setTabAudibleForTesting(pLoaded, true);
        check(model.rowIndexForTab(pLoaded) >= 0 && model.rowAt(model.rowIndexForTab(pLoaded))->isAudible,
            "RAV-30: audio-playing background tab stays visible under collapsed folder (collapsed_group_shows=active)");

        // Even while playing / in PiP, collapsed_group_shows = "none" hides ALL children strictly!
        cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"none\"\n"));
        check(model.rowIndexForTab(pLoaded) == -1 && model.rowIndexForTab(pActive) == -1,
            "RAV-30: collapsed_group_shows=none hides even playing/PiP tabs strictly");

        // Restore audio=false, active=pActive, collapsed_group_shows="active" for following assertions
        manager.setTabAudibleForTesting(pLoaded, false);
        cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
        manager.activateTab(pActive);
        mediaCtrl.clearMediaStateForTesting();
        mediaCtrl.setTabManager(nullptr);
    }

    // Live-switch config to collapsed_group_shows = "none":
    resets = 0;
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"none\"\n"));
    check(resets == 0, "live switching collapsed_group_shows to none diffs incrementally");
    // Expected: pSolo(0), gAI(1), divider(2), today1(3), today2(4)
    check(model.rowCount() == 5 && model.rowIndexForTab(pActive) == -1,
        "collapsed_group_shows=none hides ALL children under collapsed group including active");

    // Live-switch new_tab_position = "top" -> inserts "newTab" row directly below divider:
    resets = 0;
    inserts = 0;
    cfg.loadFromTomlStrings(QStringLiteral(R"TOML(
[sidebar]
new_tab_position = "top"
[tabs]
collapsed_group_shows = "active-and-loaded"
)TOML"));
    check(resets == 0 && inserts > 0, "live switching new_tab_position=top inserts incrementally");
    int dividerRow = -1;
    for (int i = 0; i < model.rowCount(); ++i) {
        if (model.rowAt(i)->kind == QStringLiteral("divider")) {
            dividerRow = i;
            break;
        }
    }
    check(dividerRow >= 0 && dividerRow + 1 < model.rowCount()
            && model.rowAt(dividerRow + 1)->kind == QStringLiteral("newTab"),
        "new_tab_position=top places newTab row directly below divider");

    // Collapse Pinned section -> hides all Pinned rows, keeps Divider at index 0, newTab at 1, Today after:
    resets = 0;
    removes = 0;
    manager.togglePinnedCollapsed();
    check(resets == 0 && removes > 0 && manager.pinnedCollapsed(),
        "togglePinnedCollapsed hides Pinned rows incrementally");
    check(model.rowCount() == 4
            && model.rowAt(0)->kind == QStringLiteral("divider")
            && model.rowAt(1)->kind == QStringLiteral("newTab")
            && model.rowAt(2)->tabId == today1
            && model.rowAt(3)->tabId == today2,
        "pinnedCollapsed keeps divider at top followed by top newTab and Today rows");

    // Expand Pinned section back -> restores Pinned rows above divider:
    resets = 0;
    inserts = 0;
    manager.togglePinnedCollapsed();
    check(resets == 0 && inserts > 0 && !manager.pinnedCollapsed() && model.rowAt(0)->tabId == pSolo,
        "uncollapsing Pinned restores Pinned section incrementally");

    // RAV-43 §2.5: single-item reorder in main list emits rowsMoved with 0 modelReset.
    int moves = 0;
    QObject::connect(&model, &QAbstractItemModel::rowsMoved, &model,
        [&](QModelIndex const&, int, int, QModelIndex const&, int) { ++moves; });
    resets = 0;
    manager.reorderTabRelative(today2, today1, /*insertAfter=*/false);
    check(moves == 1 && resets == 0
            && model.rowIndexForTab(today2) < model.rowIndexForTab(today1),
        "RAV-43: single-item reorder in SidebarListModel emits rowsMoved with zero modelReset");
}

void test_url_host_helpers()
{
    check(Ravel::TabManager::displayHostForUrl(QStringLiteral("https://www.nullbee.com/example"))
            == QStringLiteral("nullbee.com"),
        "displayHostForUrl strips scheme, path, and www. prefix");
    check(Ravel::TabManager::displayHostForUrl(QStringLiteral("https://news.ycombinator.com/item?id=1"))
            == QStringLiteral("news.ycombinator.com"),
        "displayHostForUrl preserves non-www subdomains");
    check(Ravel::TabManager::displayHostForUrl(QStringLiteral("about:blank")).isEmpty(),
        "displayHostForUrl returns empty string for about:blank");
    check(Ravel::TabManager::isUrlInsecure(QStringLiteral("http://example.com")),
        "isUrlInsecure detects http:// URLs");
    check(!Ravel::TabManager::isUrlInsecure(QStringLiteral("https://example.com")),
        "isUrlInsecure returns false for https:// URLs");
}

bool loadsWithWarning(Ravel::RavelConfig& cfg, QString const& toml, QString const& warning)
{
    return cfg.loadFromTomlStrings(toml) && cfg.configWarnings() == QStringList { warning };
}

void test_ravel_config_defaults_and_toml_loading()
{
    Ravel::RavelConfig cfg(false);
    cfg.setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);

    // Verify Mac-Ardia spec defaults & Erik's 3 locked choices.
    check(cfg.density() == QStringLiteral("default"), "RavelConfig default density is default");
    check(cfg.darkMode(), "RavelConfig defaults to darkMode == true");
    check(cfg.glassMode() == QStringLiteral("auto"), "RavelConfig default glassMode is auto");
    check(cfg.glassAvailable(), "RavelConfig glassAvailable is true when compositor supports blur");
    check(cfg.glassColor() == QColor(QStringLiteral("#1E1D22")), "RavelConfig default glassColor is #1E1D22");
    check(std::abs(cfg.glassOpacity() - 0.78) < 0.001, "RavelConfig default glassOpacity is 0.78");
    check(cfg.accent() == QColor(QStringLiteral("#7AA2F7")), "RavelConfig default accent is #7AA2F7");
    check(cfg.sidebarWidth() == 308, "RavelConfig default sidebarWidth is 308");
    check(!cfg.sidebarCollapsed(), "RavelConfig default sidebarCollapsed is false");
    check(cfg.sidebarSide() == QStringLiteral("left"), "RavelConfig default sidebarSide is left");
    check(cfg.newTabPosition() == QStringLiteral("bottom"),
        "RavelConfig default newTabPosition is bottom (locked choice 1)");
    check(cfg.stackPopoverTrigger() == QStringLiteral("click"),
        "RavelConfig default stackPopoverTrigger is click (locked choice 2)");
    check(cfg.collapsedGroupShows() == QStringLiteral("active"),
        "RavelConfig default collapsedGroupShows is active (Zen collapse mode)");
    check(cfg.windowControls() == QStringLiteral("auto"), "RavelConfig default windowControls is auto");
    check(cfg.effectiveWindowControls() == QStringLiteral("none"),
        "RavelConfig auto windowControls resolves to none on tiling WM");
    check(cfg.windowInset() == 6, "RavelConfig default windowInset is 6");
    check(cfg.windowRadius() == 10, "RavelConfig default windowRadius is 10");
    check(cfg.motionMode() == QStringLiteral("system"), "RavelConfig default motionMode is system (RAV-53)");
    check(cfg.motionBounce() == QStringLiteral("subtle"), "RavelConfig default motionBounce is subtle (RAV-53)");
    check(cfg.mediaAutoPip(), "RavelConfig default mediaAutoPip is true");
    check(cfg.mediaMiniPlayer(), "RavelConfig default mediaMiniPlayer is true");
    check(cfg.mediaMpris(), "RavelConfig default mediaMpris is true");
    check(cfg.peekEnabled(), "RavelConfig default peekEnabled is true");
    check(cfg.peekOpenExternalLinks(), "RavelConfig default peekOpenExternalLinks is true");
    check(cfg.zeroChromeCommandBar(), "RavelConfig default zeroChromeCommandBar is true");

    // Parse full TOML strings including hex colors with '#' inside quotes.
    QString const configToml = QStringLiteral(R"TOML(
# User config comment
[sidebar]
side = "right"
width = 290
collapsed = true
density = "compact"
new_tab_position = "top"
stack_popover_trigger = "hover"

[window]
controls = "left"
glass = "off"
inset = 8
radius = 12

[tabs]
collapsed_group_shows = "active"

[motion]
mode = "reduced"
)TOML");

    QString const themeToml = QStringLiteral(R"TOML(
mode = "light"

[colors]
glass = "#F3F2F5" # inline comment after hex color
glass_opacity = 0.85
accent = "#3D6FE0"

[font]
family = "Inter Variable"
)TOML");

    check(cfg.loadFromTomlStrings(configToml, themeToml) && cfg.lastConfigValid(),
        "valid TOML config parses cleanly");
    check(cfg.sidebarSide() == QStringLiteral("right"), "TOML parses sidebar.side");
    check(cfg.sidebarWidth() == 290, "TOML parses sidebar.width");
    check(cfg.sidebarCollapsed(), "TOML parses sidebar.collapsed");
    check(cfg.density() == QStringLiteral("compact"), "TOML parses sidebar.density");
    check(cfg.newTabPosition() == QStringLiteral("top"), "TOML parses sidebar.new_tab_position");
    check(cfg.stackPopoverTrigger() == QStringLiteral("hover"), "TOML parses sidebar.stack_popover_trigger");
    check(cfg.windowControls() == QStringLiteral("left") && cfg.effectiveWindowControls() == QStringLiteral("left"),
        "TOML parses window.controls override");
    check(cfg.glassMode() == QStringLiteral("off") && !cfg.glassAvailable(),
        "TOML window.glass = off disables glassAvailable");
    check(cfg.windowInset() == 8 && cfg.windowRadius() == 12, "TOML parses window inset and radius");
    check(cfg.collapsedGroupShows() == QStringLiteral("active"), "TOML parses tabs.collapsed_group_shows");
    check(cfg.motionMode() == QStringLiteral("reduced"), "TOML parses motion.mode");
    check(!cfg.darkMode(), "theme.toml mode = light sets darkMode == false");
    check(cfg.glassColor() == QColor(QStringLiteral("#F3F2F5")),
        "theme.toml parses #hex color without stripping as TOML comment");
    check(std::abs(cfg.glassOpacity() - 0.85) < 0.001, "theme.toml parses glass_opacity");
    check(cfg.accent() == QColor(QStringLiteral("#3D6FE0")), "theme.toml parses accent color");
    check(cfg.fontFamily() == QStringLiteral("Inter Variable"), "theme.toml parses font.family");

    // Verify loading from disk with include directive & missing file safety.
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "QTemporaryDir created for file loading test");
    if (tempDir.isValid()) {
        QString const missingCfg = tempDir.filePath(QStringLiteral("missing-config.toml"));
        QString const missingTheme = tempDir.filePath(QStringLiteral("missing-theme.toml"));
        cfg.loadFromPaths(missingCfg, missingTheme, false);
        check(cfg.sidebarWidth() == 308 && cfg.darkMode(),
            "loadFromPaths falls back cleanly to defaults when files are absent");

        auto const configHome = qgetenv("XDG_CONFIG_HOME");
        auto restoreConfigHome = qScopeGuard([&] { qputenv("XDG_CONFIG_HOME", configHome); });
        qputenv("XDG_CONFIG_HOME", tempDir.path().toUtf8());
        QString const includedTheme = tempDir.filePath(QStringLiteral("palette.toml"));
        {
            QFile f(includedTheme);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text))
                f.write("[colors]\naccent = \"#9ECE6A\"\n");
        }
        QString const mainTheme = tempDir.filePath(QStringLiteral("theme.toml"));
        {
            QFile f(mainTheme);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text))
                f.write("include = \"palette.toml\"\n");
        }
        cfg.loadFromPaths(missingCfg, mainTheme, false);
        check(cfg.accent() == QColor(QStringLiteral("#9ECE6A")),
            "theme.toml supports relative include = \"...\" files");
    }

    {
        QTemporaryDir state;
        QTemporaryDir profile;
        auto const session = state.filePath("session.json");
        auto const cookies = profile.filePath("session-cookies.json");
        QStringList const paths { session, session + ".bak", session + ".daily-2026-01-01", session + ".damaged-123", session + ".last-good",
            cookies, cookies + ".old", profile.filePath("agent-session.bin"), profile.filePath("agent-session.bin.set-aside") };
        bool ready = state.isValid() && profile.isValid();
        for (auto const& path : paths) {
            QFile file(path);
            ready &= file.open(QIODevice::WriteOnly);
        }
        QFile other(profile.filePath("other"));
        check(ready && other.open(QIODevice::WriteOnly) && Ravel::SessionStore::resetSession(session, cookies)
                && std::none_of(paths.begin(), paths.end(), [](auto const& file) { return QFile::exists(file); }) && other.exists(),
            "Reset removes every session recovery file and both login snapshots while preserving unrelated files");
    }

    // Verify shared config fixtures match Rust ravel-ipc schema and validation bounds 100%.
    QString const fixturesDir = QStringLiteral(RAVEL_REPO_ROOT_DIR "/tests/fixtures");
    Ravel::LocalTrustStore::approve("commands", "fallback.browser", {}, Ravel::LocalTrustStore::digest("firefox"));
    cfg.loadFromPaths(fixturesDir + QStringLiteral("/config-valid.toml"), QString(), false);
    check(cfg.lastConfigValid(), "shared config-valid.toml passes RavelConfig validation");
    check(cfg.chromeMode() == QStringLiteral("sidebar"), "shared fixture parses [chrome] mode");
    check(!cfg.zeroChromeCommandBar(), "shared fixture parses [zero_chrome] command_bar = false");
    check(cfg.sidebarSide() == QStringLiteral("right"), "shared fixture parses [sidebar] side");
    check(cfg.sidebarWidth() == 290, "shared fixture parses [sidebar] width");
    check(cfg.sidebarCollapsed(), "shared fixture parses [sidebar] collapsed");
    check(cfg.density() == QStringLiteral("compact"), "shared fixture parses [sidebar] density");
    check(cfg.newTabPosition() == QStringLiteral("top"), "shared fixture parses [sidebar] new_tab_position");
    check(cfg.stackPopoverTrigger() == QStringLiteral("hover"), "shared fixture parses [sidebar] stack_popover_trigger");
    check(cfg.windowControls() == QStringLiteral("left"), "shared fixture parses [window] controls");
    check(cfg.glassMode() == QStringLiteral("off") && !cfg.glassAvailable(), "shared fixture parses [window] glass = off");
    check(cfg.windowInset() == 8 && cfg.windowRadius() == 12, "shared fixture parses [window] inset and radius");
    check(cfg.collapsedGroupShows() == QStringLiteral("active"), "shared fixture parses [tabs] collapsed_group_shows");
    check(cfg.archiveAfter() == QStringLiteral("24h"), "shared fixture parses [tabs] archive_after");
    check(cfg.closeButtonBehavior() == QStringLiteral("close"), "shared fixture parses [tabs] close_button_behavior");
    check(cfg.showCloseOnActive(), "shared fixture parses [tabs] show_close_on_active");
    check(cfg.motionMode() == QStringLiteral("reduced"), "shared fixture parses [motion] mode");
    check(!cfg.mediaAutoPip(), "shared fixture parses [media] auto_pip = false");
    check(cfg.mediaMiniPlayer(), "shared fixture parses [media] mini_player = true");
    check(!cfg.mediaMpris(), "shared fixture parses [media] mpris = false");
    check(cfg.peekEnabled(), "shared fixture parses [peek] enabled = true");
    check(!cfg.peekOpenExternalLinks(), "shared fixture parses [peek] open_external_links_in_peek = false");
    check(cfg.themeMode() == QStringLiteral("system")
            && cfg.themeAccent() == QStringLiteral("#7AA2F7")
            && std::abs(cfg.glassOpacity() - 0.82) < 0.001
            && cfg.glassColor() == QColor(QStringLiteral("#181926"))
            && cfg.fontFamily() == QStringLiteral("Inter"),
        "shared fixture parses [theme] mode, accent, glass_opacity, glass_tint, font_family");
    check(cfg.appIcon() == QStringLiteral("indigo") && !cfg.appIconDesktop(),
        "shared fixture parses [appearance] app_icon and app_icon_desktop");
    check(cfg.essentialGlow() == QStringLiteral("os-theme")
            && cfg.linkOpenPosition() == QStringLiteral("below-active")
            && cfg.inheritFolder(),
        "shared fixture parses [tabs] essential_glow, link_open_position, inherit_folder");
    check(cfg.fallbackBrowser() == QStringLiteral("firefox")
            && cfg.fallbackDomains() == QStringList({ QStringLiteral("netflix.com"), QStringLiteral("*.spotify.com") })
            && cfg.fallbackAutoRedirect(),
        "shared fixture parses [fallback] browser, domains, auto_redirect");
    check(cfg.workspacePrevKey() == QStringLiteral("Ctrl+Alt+Left")
            && cfg.workspaceNextKey() == QStringLiteral("Ctrl+Alt+Right"),
        "shared fixture parses [keys] workspace_prev and workspace_next");
    check(!cfg.privacyBlockAdsAndTrackers()
            && cfg.privacyHideCookiePopups()
            && !cfg.privacyUpdateListsDaily()
            && cfg.privacyAllowedSites() == QStringList({ QStringLiteral("news.example.com"), QStringLiteral("192.168.1.20") }),
        "shared fixture parses [privacy]");

    // Shared invalid fixture (top-level chrome key + out-of-range bounds) is rejected and falls back to safe defaults.
    cfg.loadFromPaths(fixturesDir + QStringLiteral("/config-invalid.toml"), QString(), false);
    check(!cfg.lastConfigValid() && !cfg.lastConfigError().isEmpty(),
        "shared config-invalid.toml is rejected by RavelConfig");
    check(cfg.sidebarWidth() == 308 && cfg.windowInset() == 6 && cfg.chromeMode() == QStringLiteral("sidebar"),
        "rejected config-invalid.toml falls back cleanly to safe defaults");

    // Shared invalid-bounds fixture (width=999, inset=64) is rejected and falls back to safe defaults.
    cfg.loadFromPaths(fixturesDir + QStringLiteral("/config-invalid-bounds.toml"), QString(), false);
    check(!cfg.lastConfigValid() && cfg.lastConfigError().contains(QStringLiteral("sidebar.width")),
        "shared config-invalid-bounds.toml rejects out-of-range sidebar.width");
    check(cfg.sidebarWidth() == 308 && cfg.windowInset() == 6,
        "rejected config-invalid-bounds.toml falls back cleanly to safe defaults");

    // Direct checks for top-level chrome key vs [chrome] mode and negative/excessive window.inset.
    // RAV-57: `chrome` is a known section, so a plain value there is a type error (as in Rust:
    // tests/fixtures/config-parity/known-section-as-scalar.toml); an unknown top-level key is
    // still only a warning.
    check(!cfg.loadFromTomlStrings(QStringLiteral("chrome = \"none\"\n")) && cfg.chromeMode() != QStringLiteral("none"),
        "RavelConfig refuses top-level chrome = \"none\" (a section must be a table, as in the Rust loader)");
    check(cfg.loadFromTomlStrings(QStringLiteral("chrome_style = \"none\"\n")) && cfg.chromeMode() != QStringLiteral("none")
            && cfg.configWarnings() == QStringList { QStringLiteral("chrome_style") },
        "RavelConfig ignores an unknown top-level key with a warning (RAV-6: unknown keys never invalidate the config)");
    check(cfg.loadFromTomlStrings(QStringLiteral("[chrome]\nmode = \"none\"\n"))
            && cfg.chromeMode() == QStringLiteral("none"),
        "RavelConfig accepts [chrome] mode = \"none\"");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[window]\ninset = 33\n")),
        "RavelConfig rejects window.inset > 32");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[window]\ninset = -1\n")),
        "RavelConfig rejects negative window.inset");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\nwidth = 219\n")),
        "RavelConfig rejects sidebar.width < 220");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\nwidth = 421\n")),
        "RavelConfig rejects sidebar.width > 420");

    auto reject = [&](QString const& toml, char const* label) {
        check(!cfg.loadFromTomlStrings(toml), label);
    };
    // Strict case-sensitivity parity with Rust ravel-ipc serde parser (RAV-25 nit).
    check(loadsWithWarning(cfg, QStringLiteral("[Sidebar]\nwidth = 280\n"), QStringLiteral("[Sidebar]")) && cfg.sidebarWidth() == 308,
        "RavelConfig ignores (never applies) uppercase section [Sidebar] with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[sidebar]\nDensity = \"compact\"\n"), QStringLiteral("sidebar.Density")) && cfg.density() != QStringLiteral("compact"),
        "RavelConfig ignores (never applies) uppercase key Density with a warning");
    reject(QStringLiteral("[sidebar]\ndensity = \"Compact\"\n"), "RavelConfig rejects uppercase enum value Compact");
    reject(QStringLiteral("[sidebar]\ncollapsed = TRUE\n"), "RavelConfig rejects uppercase boolean TRUE");
    reject(QStringLiteral("[window]\nglass = \"Off\"\n"), "RavelConfig rejects uppercase window.glass enum Off");
    check(loadsWithWarning(cfg, QStringLiteral("[Media]\nauto_pip = false\n"), QStringLiteral("[Media]")) && cfg.mediaAutoPip(),
        "RavelConfig ignores (never applies) uppercase section [Media] with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[media]\nAuto_Pip = false\n"), QStringLiteral("media.Auto_Pip")) && cfg.mediaAutoPip(),
        "RavelConfig ignores (never applies) uppercase key [media] Auto_Pip with a warning");
    reject(QStringLiteral("[media]\nauto_pip = TRUE\n"), "RavelConfig rejects uppercase boolean [media] auto_pip = TRUE");
    check(loadsWithWarning(cfg, QStringLiteral("[media]\nunknown_key = true\n"), QStringLiteral("media.unknown_key")),
        "RavelConfig ignores unknown field in [media] with a warning");
    reject(QStringLiteral("[tabs]\narchive_after = \"2h\"\n"), "RavelConfig rejects unsupported tabs.archive_after value");
    check(cfg.loadFromTomlStrings(QStringLiteral(""))
            && cfg.closeButtonBehavior() == QStringLiteral("unload-then-close")
            && !cfg.showCloseOnActive(),
        "RAV-32: RavelConfig defaults tabs.close_button_behavior to unload-then-close and show_close_on_active to false");
    check(cfg.loadFromTomlStrings(QStringLiteral("[tabs]\nclose_button_behavior = \"close\"\nshow_close_on_active = true\n"))
            && cfg.closeButtonBehavior() == QStringLiteral("close")
            && cfg.showCloseOnActive(),
        "RAV-32: RavelConfig parses valid tabs.close_button_behavior and show_close_on_active");
    reject(QStringLiteral("[tabs]\nclose_button_behavior = \"unload\"\n"), "RAV-32: RavelConfig rejects invalid tabs.close_button_behavior");
    reject(QStringLiteral("[tabs]\nclose_button_behavior = \"Close\"\n"), "RAV-32: RavelConfig rejects uppercase tabs.close_button_behavior");
    reject(QStringLiteral("[tabs]\nshow_close_on_active = TRUE\n"), "RAV-32: RavelConfig rejects uppercase boolean tabs.show_close_on_active");

    // RAV-28: [zero_chrome] command_bar strict lowercase parity with Rust ravel-ipc
    check(cfg.loadFromTomlStrings(QStringLiteral("[chrome]\nmode = \"none\"\n[zero_chrome]\ncommand_bar = false\n"))
            && cfg.chromeMode() == QStringLiteral("none")
            && !cfg.zeroChromeCommandBar(),
        "RavelConfig accepts [zero_chrome] command_bar = false");
    check(cfg.loadFromTomlStrings(QStringLiteral("[zero_chrome]\ncommand_bar = true\n"))
            && cfg.zeroChromeCommandBar(),
        "RavelConfig accepts [zero_chrome] command_bar = true");
    check(loadsWithWarning(cfg, QStringLiteral("[Zero_Chrome]\ncommand_bar = false\n"), QStringLiteral("[Zero_Chrome]")) && cfg.zeroChromeCommandBar(),
        "RavelConfig ignores (never applies) uppercase section [Zero_Chrome] with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[zero_chrome]\nCommand_Bar = false\n"), QStringLiteral("zero_chrome.Command_Bar")) && cfg.zeroChromeCommandBar(),
        "RavelConfig ignores (never applies) uppercase key Command_Bar with a warning");
    reject(QStringLiteral("[zero_chrome]\ncommand_bar = TRUE\n"), "RavelConfig rejects uppercase boolean TRUE in [zero_chrome]");
    check(loadsWithWarning(cfg, QStringLiteral("[zero_chrome]\nunknown_key = true\n"), QStringLiteral("zero_chrome.unknown_key")),
        "RavelConfig ignores unknown key in [zero_chrome] with a warning");

    // RAV-31: [peek] strict lowercase parity with Rust ravel-ipc
    check(cfg.loadFromTomlStrings(QStringLiteral("[peek]\nenabled = false\nopen_external_links_in_peek = false\n"))
            && !cfg.peekEnabled()
            && !cfg.peekOpenExternalLinks(),
        "RAV-31: RavelConfig parses [peek] enabled = false and open_external_links_in_peek = false");
    check(cfg.loadFromTomlStrings(QStringLiteral("[peek]\nenabled = true\nopen_external_links_in_peek = true\n"))
            && cfg.peekEnabled()
            && cfg.peekOpenExternalLinks(),
        "RAV-31: RavelConfig parses [peek] enabled = true and open_external_links_in_peek = true");
    check(loadsWithWarning(cfg, QStringLiteral("[Peek]\nenabled = false\n"), QStringLiteral("[Peek]")) && cfg.peekEnabled(),
        "RAV-31: RavelConfig ignores (never applies) uppercase section [Peek] with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[peek]\nEnabled = false\n"), QStringLiteral("peek.Enabled")) && cfg.peekEnabled(),
        "RAV-31: RavelConfig ignores (never applies) uppercase key [peek] Enabled with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[peek]\nOpen_External_Links_In_Peek = false\n"), QStringLiteral("peek.Open_External_Links_In_Peek")) && cfg.peekOpenExternalLinks(),
        "RAV-31: RavelConfig ignores uppercase key [peek] Open_External_Links_In_Peek with a warning");
    reject(QStringLiteral("[peek]\nenabled = FALSE\n"), "RAV-31: RavelConfig rejects uppercase boolean FALSE in [peek]");
    reject(QStringLiteral("[peek]\nopen_external_links_in_peek = TRUE\n"), "RAV-31: RavelConfig rejects uppercase boolean TRUE in [peek]");
    check(loadsWithWarning(cfg, QStringLiteral("[peek]\nwidth = 960\n"), QStringLiteral("peek.width")),
        "RAV-31: RavelConfig ignores unknown key in [peek] with a warning");
}

void test_glass_bridge_policies()
{
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("Hyprland"), QString(), false, false, false),
        "GlassBridge detects Hyprland as tiling desktop");
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("sway"), QString(), false, false, false),
        "GlassBridge detects sway as tiling desktop");
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("niri"), QString(), false, false, false),
        "GlassBridge detects niri as tiling desktop");
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("GNOME"), QString(), true, false, false),
        "GlassBridge detects HYPRLAND_INSTANCE_SIGNATURE as tiling desktop");
    check(!Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("GNOME"), QStringLiteral("gnome"), false, false, false),
        "GlassBridge detects GNOME as floating desktop");
    check(!Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("KDE"), QStringLiteral("plasma"), false, false, false),
        "GlassBridge detects KDE Plasma as floating desktop");

    check(Ravel::GlassBridge::resolveWindowControls(QStringLiteral("auto"), true) == QStringLiteral("none"),
        "auto window controls resolve to none on tiling desktops");
    check(Ravel::GlassBridge::resolveWindowControls(QStringLiteral("auto"), false) == QStringLiteral("right"),
        "auto window controls resolve to right on floating desktops");
    check(Ravel::GlassBridge::resolveWindowControls(QStringLiteral("left"), true) == QStringLiteral("left"),
        "explicit left window controls override tiling auto");

    check(Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, false, true, false),
        "GlassBridge reports blur supported when ext_background_effect_v1 blur is active on Wayland");
    check(Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, false, false, true),
        "GlassBridge reports blur supported on Hyprland Wayland");
    check(!Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, false, false, false),
        "GlassBridge reports blur unsupported when neither active ext_background_effect_v1 nor Hyprland is present");
    check(!Ravel::GlassBridge::compositorBlurSupportedForCapabilities(false, false, true, true),
        "GlassBridge reports blur unsupported off Wayland");
    check(!Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, true, true, true),
        "GlassBridge reports blur unsupported on offscreen platform");

    check(!Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("auto"), true, true),
        "offscreen platform forces opaque fallback");
    check(!Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("off"), true, false),
        "glass = off forces opaque fallback");
    check(Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("auto"), true, false),
        "glass = auto enables glass when compositor supports blur");
    check(!Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("auto"), false, false),
        "glass = auto falls back to opaque when compositor lacks blur");
    check(Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("on"), false, false),
        "glass = on enables glass on non-offscreen platforms");
}

void test_huge_url_hover_pretruncation()
{
    QString const hugeDataUrl = QStringLiteral("data:text/html,") + QString(100000, QLatin1Char('x'));
    auto const img = Ravel::render_hover_preview_pill(hugeDataUrl, 320, 1.0);
    check(!img.isNull() && img.width() <= 320,
        "hover pill renderer safely pre-truncates huge >512-char URLs");
}

QString encode_test_png_data_url(QImage const& img)
{
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
}

QString const testPng = QStringLiteral("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP438AAAAQBAYDFKhhdAAAAAElFTkSuQmCC");

void test_clipboard_formats()
{
    auto* clipboard = QGuiApplication::clipboard();
    auto write = [](QString const& type, QByteArray const& bytes) {
        Web::Clipboard::SystemClipboardItem item;
        item.system_clipboard_representations.append(Web::Clipboard::SystemClipboardRepresentation {
            .name = Ravel::ak_string_from_qstring(type),
            .data = ByteString(bytes.constData(), static_cast<size_t>(bytes.size())),
        });
        Ravel::RavelWebApplication::write_qt_clipboard_item(item);
    };
    auto const png = QStringLiteral("image/png");
    auto const bytes = QByteArray::fromBase64(testPng.section(',', 1).toLatin1());
    auto bomb = bytes.left(24);
    qToBigEndian<quint32>(16384, bomb.data() + 16);
    qToBigEndian<quint32>(16384, bomb.data() + 20);
    bomb.append(QByteArray(50 * 1024 - 24, '\0'));
    clipboard->setText(QStringLiteral("original"));
    write(png, bomb);
    write(png, bytes.left(23));
    write(png, bytes.mid(1));
    write(png, bytes + QByteArray(16 * 1024 * 1024, '\0'));
    write(QStringLiteral("text/uri-list"), "file:///tmp/test");
    check(clipboard->text() == QStringLiteral("original"),
        "RAV-508 clipboard rejects 16384x16384, truncated, invalid, oversized PNGs and desktop types");
    write(png, bytes);
    check(clipboard->mimeData()->formats() == QStringList { png } && clipboard->mimeData()->data(png) == bytes,
        "RAV-508 clipboard forwards PNG bytes without creating a Qt image");

    auto* mime = new QMimeData();
    mime->setText(QStringLiteral("kept"));
    mime->setHtml(QStringLiteral("<b>kept</b>"));
    mime->setData(png, bytes);
    mime->setData(QStringLiteral("web application/example"), "custom");
    mime->setData(QStringLiteral("text/uri-list"), "file:///tmp/secret");
    mime->setData(QStringLiteral("x-special/gnome-copied-files"), "cut");
    mime->setData(QStringLiteral("x-kde-passwordManagerHint"), "secret");
    mime->setData(QStringLiteral("application/octet-stream"), "bytes");
    clipboard->setMimeData(mime);
    auto const item = Ravel::RavelWebApplication::read_qt_clipboard_item();
    QSet<QString> types;
    for (auto const& rep : item.system_clipboard_representations)
        types.insert(Ravel::qstring_from_ak_string(rep.name));
    check(types == QSet<QString> { QStringLiteral("text/plain"), QStringLiteral("text/html"), png, QStringLiteral("web application/example") },
        "RAV-508 clipboard strips desktop metadata and file URLs before paste");
    auto* files = new QMimeData();
    files->setUrls({ QUrl(QStringLiteral("file:///tmp/secret")) });
    clipboard->setMimeData(files);
    check(Ravel::RavelWebApplication::read_qt_clipboard_item().system_clipboard_representations.is_empty(),
        "RAV-508 a file list cannot synthesize plain text");
    clipboard->clear();
}

void test_favicon_palette()
{
    QImage tooLarge(1024, 1024, QImage::Format_ARGB32);
    tooLarge.fill(Qt::red);
    auto const huge = encode_test_png_data_url(tooLarge);
    auto const oversized = testPng + QString(200 * 1024, QLatin1Char('A'));
    check(Ravel::FaviconPalette::decodeFaviconDataUrl(huge).isNull()
            && Ravel::FaviconPalette::decodeFaviconDataUrl(oversized).isNull()
            && !Ravel::isValidFaviconDataUrl(QStringLiteral("data:image/svg+xml;base64,PHN2Zy8+"))
            && !Ravel::isValidFaviconDataUrl(QStringLiteral("https://example.test/ico"))
            && Ravel::isValidFaviconDataUrl(QStringLiteral("qrc:/icons/icon.svg"))
            && Ravel::FaviconPalette::decodeFaviconDataUrl(testPng).size() == QSize(1, 1),
        "RAV-508 favicon checks format, bytes and dimensions before decoding");
    Ravel::TabManager source;
    int const iconTab = source.createTab(QStringLiteral("https://example.test/icon"));
    source.setTabFaviconForTesting(iconTab, huge);
    auto session = source.serializeSessionToJson();
    auto tabs = session.value(QStringLiteral("tabs")).toArray();
    bool stripped = false;
    for (qsizetype i = 0; i < tabs.size(); ++i) {
        auto entry = tabs.at(i).toObject();
        if (entry.value(QStringLiteral("id")).toInt() != iconTab)
            continue;
        stripped = entry.value(QStringLiteral("faviconSource")).toString().isEmpty();
        entry.insert(QStringLiteral("faviconSource"), oversized);
        tabs[i] = entry;
    }
    session.insert(QStringLiteral("tabs"), tabs);
    Ravel::TabManager restored;
    check(stripped && restored.restoreSessionFromJson(session) && restored.tabById(iconTab)
            && restored.tabById(iconTab)->faviconSource.isEmpty(),
        "RAV-508 session save and restore both reject oversized favicon data");

    // 1. Single-hue chromatic favicon (e.g. NullBee gold / YouTube red) -> translucent frosted tint + refined jewel ring
    QImage goldImg(16, 16, QImage::Format_ARGB32);
    goldImg.fill(QColor(QStringLiteral("#E0A81E")));
    auto const goldRes = Ravel::FaviconPalette::sampleImage(goldImg);
    check(goldRes.mode == Ravel::FaviconPalette::Mode::Solid
            && goldRes.modeString() == QStringLiteral("solid"),
        "FaviconPalette detects single-hue favicon (NullBee gold)");
    check(goldRes.fillA.alphaF() >= 0.16f && goldRes.fillA.alphaF() <= 0.25f
            && goldRes.fillA.hslSaturationF() <= 0.66f
            && !goldRes.lightSilhouette,
        "RAV-32: single-hue Essential fill uses translucent frosted tint (<= 0.25 alpha, never opaque slab) without flattening favicon");
    check(goldRes.ringTL.isValid() && goldRes.ringTR.isValid() && goldRes.ringBR.isValid() && goldRes.ringBL.isValid()
            && goldRes.ringTL.alphaF() >= 0.85f
            && goldRes.ringTL != goldRes.ringBR,
        "RAV-32: single-hue Essential produces refined 4-corner jewel shimmer around extracted hue");

    // 2. 4-color multi-quadrant favicon (Gmail-style red TL / yellow TR / green BR / blue BL) -> 4 distinct jewel corners!
    QImage quadImg(16, 16, QImage::Format_ARGB32);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            if (y < 8 && x < 8)
                quadImg.setPixelColor(x, y, QColor(QStringLiteral("#EA4335"))); // Red TL
            else if (y < 8 && x >= 8)
                quadImg.setPixelColor(x, y, QColor(QStringLiteral("#FBBC05"))); // Yellow TR
            else if (y >= 8 && x >= 8)
                quadImg.setPixelColor(x, y, QColor(QStringLiteral("#34A853"))); // Green BR
            else
                quadImg.setPixelColor(x, y, QColor(QStringLiteral("#4285F4"))); // Blue BL
        }
    }
    auto const quadRes = Ravel::FaviconPalette::sampleImage(quadImg);
    check(quadRes.mode == Ravel::FaviconPalette::Mode::Gradient
            && quadRes.modeString() == QStringLiteral("gradient"),
        "RAV-32: FaviconPalette detects 4-color multi-quadrant favicon as Gradient jewel mode");
    auto hueDist = [](QColor const& a, QColor const& b) {
        int d = std::abs(a.hslHue() - b.hslHue());
        return d > 180 ? (360 - d) : d;
    };
    check(hueDist(quadRes.ringTL, quadRes.ringTR) >= 25
            && hueDist(quadRes.ringTR, quadRes.ringBR) >= 50
            && hueDist(quadRes.ringBR, quadRes.ringBL) >= 50
            && hueDist(quadRes.ringBL, quadRes.ringTL) >= 90,
        "RAV-32: 4-quadrant favicon extracts 4 distinct real hues (red TL, yellow TR, green BR, blue BL)");
    check(std::abs(quadRes.fillA.alphaF() - 0.22f) < 0.03f
            && std::abs(quadRes.fillB.alphaF() - 0.22f) < 0.03f
            && quadRes.ringTL.alphaF() >= 0.88f
            && !quadRes.lightSilhouette,
        "RAV-32: 4-quadrant jewel fill stays translucent (~0.22 alpha) with luminous border ring");

    // 3. Multi-color favicon preserves its 4-quadrant hues even when page supplies a single theme-color,
    // while monochrome favicon uses chromatic <meta name="theme-color">.
    QImage monoImg(16, 16, QImage::Format_ARGB32);
    monoImg.fill(QColor(QStringLiteral("#121212")));
    auto const themeRes = Ravel::FaviconPalette::sampleImage(monoImg, QColor(QStringLiteral("#4C6EF5")));
    check(themeRes.mode == Ravel::FaviconPalette::Mode::Solid
            && themeRes.fillA.hslHue() >= 200 && themeRes.fillA.hslHue() <= 250
            && themeRes.fillA.alphaF() <= 0.25f,
        "RAV-32: monochrome favicon falls back to chromatic theme-color with translucent tint");

    // 4. Low-saturation / near-black / near-white fallback -> None mode with refined workspaceAccent jewel
    QColor const fallbackAccent(QStringLiteral("#9ECE6A"));
    auto const noneRes = Ravel::FaviconPalette::sampleImage(monoImg, QColor(QStringLiteral("#050505")), fallbackAccent);
    check(noneRes.mode == Ravel::FaviconPalette::Mode::None
            && noneRes.modeString() == QStringLiteral("none")
            && noneRes.fillA.alphaF() >= 0.15f && noneRes.fillA.alphaF() <= 0.24f
            && noneRes.ringTL.isValid() && noneRes.ringTL.alphaF() >= 0.84f,
        "RAV-32: monochrome/fallback None mode uses subtle translucent workspaceAccent jewel instead of solid slab");

    // 5. Data-URL decoding & per-origin cache
    QString const encodedGold = encode_test_png_data_url(goldImg);
    QImage const decoded = Ravel::FaviconPalette::decodeFaviconDataUrl(encodedGold);
    check(!decoded.isNull() && decoded.width() == 16 && decoded.height() == 16,
        "FaviconPalette decodes base64 PNG data URLs cleanly");

    Ravel::FaviconPalette cache;
    QString const origin = Ravel::FaviconPalette::originKeyForUrl(QStringLiteral("https://nullbee.com/example"));
    check(origin == QStringLiteral("https://nullbee.com"), "originKeyForUrl normalizes scheme+host");
    auto const r1 = cache.sampleForOrigin(origin, encodedGold, QColor(), fallbackAccent);
    auto const r2 = cache.sampleForOrigin(origin, encodedGold, QColor(), fallbackAccent);
    check(r1 == r2 && cache.cacheSize() == 1 && cache.cacheMissCount() == 1 && cache.cacheHitCount() == 1,
        "FaviconPalette caches per-origin palette results with zero steady-state resampling");
}

void test_essentials_and_stacks()
{
    Ravel::TabManager manager;
    Ravel::EssentialsModel essModel;
    essModel.setTabManager(&manager);
    Ravel::SidebarListModel listModel;
    listModel.setTabManager(&manager);

    int const t1 = manager.createTab(QStringLiteral("https://mail.google.com"), true);
    int const t2 = manager.createTab(QStringLiteral("https://nullbee.com"), false);
    int const t3 = manager.createTab(QStringLiteral("https://linear.app"), false);
    int const tToday = manager.createTab(QStringLiteral("https://nixos.org"), false);

    // Promote to Essentials -> appears in EssentialsModel, excluded from SidebarListModel
    manager.setTabEssential(t1, true);
    manager.setTabEssential(t2, true);
    manager.setTabEssential(t3, true);
    check(essModel.rowCount() == 3 && listModel.rowIndexForTab(t1) == -1 && listModel.rowIndexForTab(tToday) >= 0,
        "Essentials appear in EssentialsModel and are excluded from SidebarListModel");

    // Reorder Essential slots
    check(manager.reorderEssentialSlot(0, 2) && essModel.slotAt(2)->tabId == t1,
        "reorderEssentialSlot moves Essential tile to new slot");
    check(manager.reorderEssentialSlot(2, 0) && essModel.slotAt(0)->tabId == t1,
        "reorderEssentialSlot restores slot order");

    // Promote Today tab directly to a specific Essential slot index
    int const tPromote = manager.createTab(QStringLiteral("https://promote-slot.example.com"), false);
    check(manager.promoteTabToEssentialAt(tPromote, 1) && essModel.rowCount() == 4
            && essModel.slotAt(1)->tabId == tPromote,
        "promoteTabToEssentialAt promotes Today tab and inserts it at target Essential slot index");
    manager.closeTab(tPromote);

    // Stack two Essentials -> collapses into 1 stack slot in EssentialsModel
    check(manager.stackTabs(t1, t1).isEmpty(), "stackTabs rejects stacking a tab onto itself");
    check(manager.stackTabs(t1, tToday).isEmpty(), "stackTabs rejects stacking Today tab onto Essential");
    QString const essStack = manager.stackTabs(t1, t2);
    check(!essStack.isEmpty() && essModel.rowCount() == 2 && essModel.slotAt(0)->isStack
            && essModel.slotAt(0)->memberCount == 2 && essModel.slotAt(0)->stackName == QStringLiteral("Stack"),
        "stackTabs creates Essential stack with default name 'Stack' and 2 members");

    // Add 3rd Essential into stack + test MRU tracking
    check(manager.stackTabs(t1, t3) == essStack && essModel.slotAt(0)->memberCount == 3,
        "stackTabs appends 3rd Essential to existing stack");
    check(manager.renameStack(essStack, QStringLiteral("Inbox"))
            && !manager.renameStack(essStack, QStringLiteral("   "))
            && essModel.slotAt(0)->stackName == QStringLiteral("Inbox"),
        "renameStack updates stack name and rejects blank names");

    QString const fav1 = QStringLiteral("data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16' fill='%23ff5555'/></svg>");
    QString const fav2 = QStringLiteral("data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16' fill='%2350fa7b'/></svg>");
    QString const fav3 = QStringLiteral("data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16' fill='%238be9fd'/></svg>");
    manager.setTabFaviconForTesting(t1, fav1);
    manager.setTabFaviconForTesting(t2, fav2);
    manager.setTabFaviconForTesting(t3, fav3);

    manager.activateTab(t3);
    manager.activateTab(tToday);
    QModelIndex const stackModelIdx = essModel.index(0, 0);
    check(!essModel.slotAt(0)->isActive, "Essential stack becomes inactive (S2) when Today tab activates");
    check(essModel.slotAt(0)->hasLoadedMember
            && essModel.data(stackModelIdx, Ravel::EssentialsModel::HasLoadedMemberRole).toBool()
            && essModel.slotAt(0)->activeFavicon == fav3,
        "RAV-33 Fix 4: inactive Essential stack with loaded member exposes hasLoadedMember=true and front MRU activeFavicon");

    // Unloading MRU member while other members remain loaded falls back to most-recently-active loaded member,
    // and activateStack aligns with the displayed loaded member (Finding 2)!
    manager.activateTab(t2);
    manager.activateTab(t3);
    manager.activateTab(tToday);
    manager.unloadTab(t3);
    check(essModel.slotAt(0)->hasLoadedMember
            && essModel.slotAt(0)->tabId == t2
            && essModel.slotAt(0)->activeFavicon == fav2,
        "RAV-33 Fix 4: unloading MRU member keeps hasLoadedMember=true and resolves activeFavicon to most-recently-active loaded member");
    check(manager.activateStack(essStack) && manager.activeTabId() == t2
            && essModel.slotAt(0)->isActive && essModel.slotAt(0)->activeFavicon == fav2,
        "RAV-33 Finding 2: activateStack activates the displayed loaded member instead of unloaded MRU");

    // Re-set t3 as MRU, switch to Today, then unload ALL members -> hasLoadedMember=false; activateStack wakes MRU t3!
    manager.activateTab(t3);
    manager.activateTab(tToday);
    manager.unloadTab(t3);
    manager.unloadTab(t2);
    manager.unloadTab(t1);
    check(!essModel.slotAt(0)->hasLoadedMember
            && !essModel.data(stackModelIdx, Ravel::EssentialsModel::HasLoadedMemberRole).toBool(),
        "RAV-33 Fix 4: Essential stack exposes hasLoadedMember=false only when ALL members are unloaded");

    check(manager.activateStack(essStack) && manager.activeTabId() == t3
            && essModel.slotAt(0)->isActive && essModel.slotAt(0)->hasLoadedMember
            && essModel.slotAt(0)->activeFavicon == fav3,
        "activateStack activates most recently used (MRU) member tab when all members are unloaded and restores hasLoadedMember=true");

    // Test 12-member stack cap (§3.6)
    QVector<int> extraEss;
    for (int i = 0; i < 9; ++i) {
        int const id = manager.createTab(QStringLiteral("https://ess%1.example.com").arg(i), false);
        manager.setTabEssential(id, true);
        extraEss.append(id);
        check(manager.stackTabs(t1, id) == essStack, "stackTabs accepts members up to 12-member cap");
    }
    int const overCap = manager.createTab(QStringLiteral("https://overcap.example.com"), false);
    manager.setTabEssential(overCap, true);
    check(manager.stackTabs(t1, overCap).isEmpty() && manager.stackMembers(essStack).size() == 12,
        "stackTabs enforces hard 12-member cap");
    manager.closeTab(overCap);
    for (int id : extraEss)
        manager.closeTab(id);
    check(manager.stackMembers(essStack).size() == 3, "closing stack members updates stack count cleanly");

    // Unstack one -> 2 remain; unstack another -> auto-dissolves at 1 remaining member (§3.1)!
    check(manager.unstackTab(t3) && manager.stackById(essStack) != nullptr
            && manager.stackMembers(essStack).size() == 2 && essModel.rowCount() == 2,
        "unstackTab removes one member and places it beside stack");
    check(manager.unstackTab(t2) && manager.stackById(essStack) == nullptr
            && manager.tabById(t1)->stackId.isEmpty() && essModel.rowCount() == 3,
        "unstackTab auto-dissolves stack when dropping to 1 remaining member");

    // Stack again and test unstackAll & closeStack
    QString const s2 = manager.stackTabs(t1, t2);
    check(manager.unstackAll(s2) && manager.stackById(s2) == nullptr && essModel.rowCount() == 3,
        "unstackAll dissolves stack into standalone Essentials");

    QString const s3 = manager.stackTabs(t1, t2);
    check(manager.closeStack(s3) && manager.tabById(t1) == nullptr && manager.tabById(t2) == nullptr
            && manager.stackById(s3) == nullptr && manager.rowCount() >= 1,
        "closeStack closes all members and preserves active tab invariant");

    // Stacked Pinned Tabs in SidebarListModel (§3.5)
    int const p1 = manager.createTab(QStringLiteral("https://docs.rs"), false);
    int const p2 = manager.createTab(QStringLiteral("https://crates.io"), false);
    int const p3 = manager.createTab(QStringLiteral("https://rust-lang.org"), false);
    manager.setTabPinned(p1, true);
    manager.setTabPinned(p2, true);
    manager.setTabPinned(p3, true);
    QString const pinnedStack = manager.stackTabs(p1, p2);
    manager.stackTabs(p1, p3);
    int const stackRowIdx = listModel.rowIndexForStack(pinnedStack);
    check(stackRowIdx >= 0 && listModel.rowAt(stackRowIdx)->isStack
            && listModel.rowAt(stackRowIdx)->stackCount == 3
            && listModel.rowAt(stackRowIdx)->stackFavicons.size() == 3,
        "SidebarListModel collapses Pinned Stack into a single row with 3 favicons and stackCount=3");

    // Drag helpers: M3 reorderStackRelative & moveStackIntoGroup keep Pinned stack intact as a unit
    int const pSolo = manager.createTab(QStringLiteral("https://solo-pinned.example.com"), false);
    manager.setTabPinned(pSolo, true);
    QString const pGrp = manager.createGroup(QStringLiteral("PinnedFolder"), /*isPinned=*/true);
    QString const tGrp = manager.createGroup(QStringLiteral("TodayFolder"), /*isPinned=*/false);
    check(manager.reorderStackRelative(pinnedStack, pSolo, /*insertAfter=*/true)
            && manager.stackMembers(pinnedStack).size() == 3
            && manager.indexOfTab(pSolo) < manager.indexOfTab(p1)
            && manager.indexOfTab(p1) < manager.indexOfTab(p2)
            && manager.indexOfTab(p2) < manager.indexOfTab(p3),
        "M3: reorderStackRelative moves whole Pinned stack together without splitting");
    check(!manager.moveStackIntoGroup(pinnedStack, tGrp)
            && manager.stackMembers(pinnedStack).size() == 3,
        "M3: moveStackIntoGroup rejects moving Pinned stack into Today group without splitting");
    check(manager.moveStackIntoGroup(pinnedStack, pGrp)
            && manager.tabById(p1)->groupId == pGrp
            && manager.tabById(p2)->groupId == pGrp
            && manager.tabById(p3)->groupId == pGrp
            && manager.stackMembers(pinnedStack).size() == 3,
        "M3: moveStackIntoGroup moves all Pinned stack members together into Pinned group");
    manager.closeGroup(tGrp);
    manager.closeTab(pSolo);

    // Drag helpers: moveTabToToday unstacks a pinned stack member cleanly
    check(manager.moveTabToToday(p3) && !manager.tabById(p3)->isPinned && manager.tabById(p3)->stackId.isEmpty()
            && manager.stackMembers(pinnedStack).size() == 2,
        "moveTabToToday demotes pinned tab to Today and removes it from its stack");

    // Closing the last stack when it holds all remaining tabs enters the resting Start Page.
    manager.closeTab(t3);
    manager.closeTab(tToday);
    manager.closeTab(p3);
    check(manager.closeStack(pinnedStack) && manager.rowCount() == 0 && manager.activeTabId() == -1
            && manager.startPageState() == QStringLiteral("resting"),
        "RAV-67: closeStack enters resting Start Page when closing all remaining tabs");
}

void test_workspaces_and_isolation()
{
    Ravel::TabManager manager;
    Ravel::WorkspacesModel wsModel;
    wsModel.setTabManager(&manager);
    Ravel::EssentialsModel essModel;
    essModel.setTabManager(&manager);
    Ravel::SidebarListModel listModel;
    listModel.setTabManager(&manager);

    check(wsModel.rowCount() == 1 && manager.activeWorkspaceId() == QStringLiteral("default"),
        "TabManager starts with default Personal workspace");
    check(!manager.deleteWorkspace(QStringLiteral("default")),
        "deleteWorkspace refuses to delete the last remaining workspace");

    int const essTab = manager.createTab(QStringLiteral("https://mail.example.com"), false);
    manager.setTabEssential(essTab, true);
    int const pTab1 = manager.createTab(QStringLiteral("https://personal1.example.com"), true);
    int const pTab2 = manager.createTab(QStringLiteral("https://personal2.example.com"), true);

    QString const workId = manager.createWorkspace(QStringLiteral("Work"), QStringLiteral("W"), QColor(QStringLiteral("#9ECE6A")));
    check(!workId.isEmpty() && wsModel.rowCount() == 2, "createWorkspace adds a new Space");
    check(manager.profileKeyForWorkspace(workId) == workId
            && !manager.profileKeyForWorkspace(workId).startsWith(QStringLiteral("space-space-"))
            && manager.profileKeyForWorkspace(workId) != manager.profileKeyForWorkspace(QStringLiteral("default")),
        "Polish 6: each Workspace receives a clean non-double-prefixed distinct profileKey");

    // Switch to Work -> remembers Personal's lastActiveTabId (pTab2), creates fresh tab in empty Work Space,
    // updates activeWorkspaceAccent, hides Personal tabs from SidebarListModel while keeping Essentials global!
    QList<int> activeRows;
    auto const markerUpdates = QObject::connect(&wsModel, &QAbstractItemModel::dataChanged, &wsModel,
        [&](QModelIndex const& first, QModelIndex const& last, QList<int> const& roles) {
            if (first == last && roles == QList<int> { Ravel::WorkspacesModel::IsActiveRole })
                activeRows.append(first.row());
        });
    check(manager.switchWorkspace(workId) && manager.activeWorkspaceId() == workId,
        "switchWorkspace switches active workspace to Work");
    QObject::disconnect(markerUpdates);
    check(activeRows == QList<int> { 0, 1 }, "RAV-501: a Space switch updates only the two active markers");
    check(manager.activeWorkspaceAccent() == QColor(QStringLiteral("#9ECE6A")),
        "activeWorkspaceAccent updates to incoming Workspace accent");
    check(listModel.rowIndexForTab(pTab1) == -1 && listModel.rowIndexForTab(pTab2) == -1
            && essModel.rowCount() == 1 && essModel.slotAt(0)->tabId == essTab,
        "SidebarListModel filters by active Workspace while Essentials stay global");

    // RAV-67: switching to empty Work rests on Start Page without creating a fake tab.
    check(manager.activeTabId() == -1 && manager.startPageState() == QStringLiteral("resting"),
        "RAV-67: switching to empty Workspace enters resting Start Page with no tab created");
    int const workTab = manager.createTab(QStringLiteral("https://work.example.com"), true);
    check(workTab > 0 && manager.tabById(workTab)->workspaceId == workId,
        "creating a tab in Work Space activates workTab cleanly");

    // Update Work space metadata
    check(manager.updateWorkspace(workId, QStringLiteral("Engineering"), QStringLiteral("E"), QColor(QStringLiteral("#E0AF68")))
            && manager.activeWorkspaceName() == QStringLiteral("Engineering")
            && manager.activeWorkspaceAccent() == QColor(QStringLiteral("#E0AF68")),
        "updateWorkspace updates Space name, icon, and accent");

    // Switch back to Personal -> restores pTab2 as active tab!
    check(manager.switchWorkspaceByIndex(0) && manager.activeWorkspaceId() == QStringLiteral("default")
            && manager.activeTabId() == pTab2 && listModel.rowIndexForTab(pTab2) >= 0,
        "switching back restores outgoing Space's lastActiveTabId and tabs");

    // nextWorkspace / previousWorkspace wrap cleanly
    manager.nextWorkspace();
    check(manager.activeWorkspaceId() == workId && manager.activeTabId() == workTab,
        "nextWorkspace switches to Work and restores workTab");
    manager.previousWorkspace();
    check(manager.activeWorkspaceId() == QStringLiteral("default") && manager.activeTabId() == pTab2,
        "previousWorkspace switches back to Personal");

    // Deleting Work removes its tabs cleanly while keeping Personal intact
    check(manager.deleteWorkspace(workId) && wsModel.rowCount() == 1 && manager.tabById(workTab) == nullptr,
        "deleteWorkspace removes Space and its tabs cleanly");

    // M4: Active tab isolation across Spaces on closeTab and cycleNextTab / cyclePreviousTab
    {
        Ravel::RavelConfig liveCfg(false);
        Ravel::TabManager isoMgr;
        isoMgr.setConfigForTesting(&liveCfg);

        // Polish 1: live theme reload updates default Space accent signal & value.
        int wsSignals = 0;
        QObject::connect(&isoMgr, &Ravel::TabManager::activeWorkspaceChanged, &isoMgr, [&]() { ++wsSignals; });
        liveCfg.loadFromTomlStrings(QString(), QStringLiteral("[colors]\naccent = \"#E0AF68\"\n"));
        check(wsSignals >= 1 && isoMgr.activeWorkspaceAccent() == QColor(QStringLiteral("#E0AF68")),
            "Polish 1: live theme reload updates default Space activeWorkspaceAccent");

        int const a1 = isoMgr.createTab(QStringLiteral("https://space-a-1.example.com"), true);
        int const a2 = isoMgr.createTab(QStringLiteral("https://space-a-2.example.com"), false);
        QString const spaceB = isoMgr.createWorkspace(QStringLiteral("Space B"));
        isoMgr.switchWorkspace(spaceB);
        check(isoMgr.activeTabId() == -1 && isoMgr.startPageState() == QStringLiteral("resting"),
            "RAV-67 M4: switching to empty Space B rests on Start Page");
        int const b1 = isoMgr.createTabInWorkspace(spaceB, QStringLiteral("https://space-b.example.com"), true);
        check(b1 > 0 && isoMgr.tabById(b1)->workspaceId == spaceB, "Space B activates its own tab b1");

        // Closing the ONLY tab in Space B (with no Essentials) must show Space B's Start Page,
        // NEVER activating Space A's tabs!
        isoMgr.closeTab(b1);
        check(isoMgr.activeWorkspaceId() == spaceB
                && isoMgr.activeTabId() == -1
                && isoMgr.startPageState() == QStringLiteral("resting")
                && isoMgr.activeTabId() != a1 && isoMgr.activeTabId() != a2,
            "RAV-67 M4: closing last tab in Space B shows Space B Start Page without crossing into Space A");

        // Ctrl+Tab / Ctrl+Shift+Tab only walk visible tabs in active Space (Essentials + Space B), never Space A!
        int const bFresh = isoMgr.createTab(QStringLiteral("https://space-b-1.example.com"), true);
        int const b2 = isoMgr.createTab(QStringLiteral("https://space-b-2.example.com"), false);
        int const ess = isoMgr.createTab(QStringLiteral("https://global-ess.example.com"), false);
        isoMgr.setTabEssential(ess, true);
        isoMgr.activateTab(b2);
        isoMgr.activateTab(bFresh);

        QSet<int> visitedNext;
        isoMgr.activateTab(bFresh);
        for (int step = 0; step < 6; ++step) {
            isoMgr.cycleNextTab();
            visitedNext.insert(isoMgr.activeTabId());
        }
        check(visitedNext == QSet<int>({ ess, bFresh, b2 })
                && !visitedNext.contains(a1) && !visitedNext.contains(a2),
            "M4: cycleNextTab stays strictly within active Space + global Essentials");

        QSet<int> visitedPrev;
        for (int step = 0; step < 6; ++step) {
            isoMgr.cyclePreviousTab();
            visitedPrev.insert(isoMgr.activeTabId());
        }
        check(visitedPrev == QSet<int>({ ess, bFresh, b2 })
                && !visitedPrev.contains(a1) && !visitedPrev.contains(a2),
            "M4: cyclePreviousTab stays strictly within active Space + global Essentials");

        // Closing active Essential while in Space B falls back to MRU awake Space B tab, never Space A.
        isoMgr.activateTab(ess);
        isoMgr.closeTab(ess);
        check(isoMgr.activeWorkspaceId() == spaceB
                && isoMgr.activeTabId() == bFresh,
            "RAV-67 M4: closing active Essential returns to MRU awake Space B tab, never another Space");
    }
}

void test_auto_archive()
{
    Ravel::RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\narchive_after = \"12h\"\n"));

    Ravel::TabManager manager;
    manager.setConfigForTesting(&cfg);
    Ravel::SidebarListModel listModel;
    listModel.setConfig(&cfg);
    listModel.setTabManager(&manager);

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    qint64 const hourMs = 3600LL * 1000LL;

    int const activeTab = manager.createTab(QStringLiteral("https://active.example.com"), true);
    int const pinnedTab = manager.createTab(QStringLiteral("https://pinned.example.com"), false);
    manager.setTabPinned(pinnedTab, true);
    int const essTab = manager.createTab(QStringLiteral("https://essential.example.com"), false);
    manager.setTabEssential(essTab, true);
    int const audibleTab = manager.createTab(QStringLiteral("https://music.example.com"), false);
    manager.setTabAudibleForTesting(audibleTab, true);

    int const expired1 = manager.createTab(QStringLiteral("https://old1.example.com"), false);
    int const expired2 = manager.createTab(QStringLiteral("https://old2.example.com"), false);
    int const soonTab = manager.createTab(QStringLiteral("https://soon.example.com"), false);

    // Age tabs deterministically:
    // activeTab, pinnedTab, essTab, audibleTab are all >13h old but MUST NEVER be archived!
    manager.setTabLastActiveMsForTesting(activeTab, nowMs - 14 * hourMs);
    manager.setTabLastActiveMsForTesting(pinnedTab, nowMs - 14 * hourMs);
    manager.setTabLastActiveMsForTesting(essTab, nowMs - 14 * hourMs);
    manager.setTabLastActiveMsForTesting(audibleTab, nowMs - 14 * hourMs);
    manager.setTabLastActiveMsForTesting(expired1, nowMs - 13 * hourMs);
    manager.setTabLastActiveMsForTesting(expired2, nowMs - 15 * hourMs);
    // soonTab has 20 minutes remaining before 12h threshold -> archiveSoonFraction > 0!
    manager.setTabLastActiveMsForTesting(soonTab, nowMs - (12 * hourMs - 20 * 60 * 1000LL));

    listModel.setArchiveClockOverrideForTesting(nowMs);
    int const soonRow = listModel.rowIndexForTab(soonTab);
    check(soonRow >= 0 && listModel.rowAt(soonRow)->archiveSoonFraction > 0.5
            && listModel.rowAt(soonRow)->archiveMinutesRemaining == 20,
        "SidebarListModel computes final-hour archiveSoonFraction and archiveMinutesRemaining");

    int const archivedCount = manager.runAutoArchivePass(nowMs);
    check(archivedCount == 2 && manager.lastArchivedCount() == 2 && manager.archivedCount() == 2,
        "runAutoArchivePass archives only expired Today tabs");
    check(manager.tabById(activeTab) != nullptr && manager.tabById(pinnedTab) != nullptr
            && manager.tabById(essTab) != nullptr && manager.tabById(audibleTab) != nullptr
            && manager.tabById(soonTab) != nullptr,
        "runAutoArchivePass never archives active, Pinned, Essential, audible, or unexpired tabs");
    check(manager.tabById(expired1) == nullptr && manager.tabById(expired2) == nullptr,
        "runAutoArchivePass removes expired Today tabs from live tab list");

    // Verify archiveNotice row is no longer inline in SidebarListModel (now lives in bottom SidebarTray)
    bool hasInlineNoticeRow = false;
    for (int i = 0; i < listModel.rowCount(); ++i) {
        if (listModel.rowAt(i)->kind == QStringLiteral("archiveNotice"))
            hasInlineNoticeRow = true;
    }
    check(!hasInlineNoticeRow && manager.lastArchiveReason() == QStringLiteral("archived"),
        "Auto-archive notice lives in bottom SidebarTray (no inline archiveNotice row in SidebarListModel)");

    // Search filtering & dayGroup formatting
    QVariantList const allArchived = manager.archivedTabs();
    QVariantList const filtered = manager.archivedTabs(QStringLiteral("old2"));
    check(allArchived.size() == 2 && filtered.size() == 1
            && filtered.first().toMap().value(QStringLiteral("url")).toString().contains(QStringLiteral("old2"))
            && filtered.first().toMap().value(QStringLiteral("dayGroup")).toString() == QStringLiteral("Today"),
        "archivedTabs supports live case-insensitive filtering and Today dayGroup label");

    // Verify archived tabs are kept indefinitely (no silent 30-day auto-deletion when future pass runs)
    manager.setTabLastActiveMsForTesting(soonTab, nowMs + 45LL * 24LL * hourMs);
    manager.runAutoArchivePass(nowMs + 45LL * 24LL * hourMs);
    check(manager.archivedCount() == 2,
        "Archived tabs persist indefinitely until restored or manually forgotten (no 30-day auto-delete)");

    // Undo restores both tabs cleanly and clears notice!
    int const restoredByUndo = manager.undoLastArchive();
    check(restoredByUndo == 2 && manager.lastArchivedCount() == 0 && manager.archivedCount() == 0,
        "undoLastArchive restores archived batch and clears archive notice");

    // Re-archive one tab inside a Today group, then test undo preserves group membership (Polish 4),
    // plus restoreArchivedTab & forgetArchivedTab
    QString const todayGrp = manager.createGroup(QStringLiteral("Reading"), /*isPinned=*/false);
    int const groupedExpired = manager.createTabInGroup(todayGrp, QStringLiteral("https://grouped-old.example.com"), false);
    manager.setTabLastActiveMsForTesting(groupedExpired, nowMs - 14 * hourMs);
    check(manager.runAutoArchivePass(nowMs) == 1 && manager.tabById(groupedExpired) == nullptr,
        "Polish 4: auto-archive archives expired Today tab inside a Today group");
    check(manager.undoLastArchive() == 1, "Polish 4: undoLastArchive restores grouped Today tab");
    bool restoredInGroup = false;
    for (auto const& t : manager.tabs()) {
        if (t.url == QStringLiteral("https://grouped-old.example.com") && t.groupId == todayGrp)
            restoredInGroup = true;
    }
    check(restoredInGroup, "Polish 4: undoLastArchive restores original Today groupId when group still exists");

    int const oldTarget = manager.createTab(QStringLiteral("https://restore-me.example.com"), false);
    int const forgetTarget = manager.createTab(QStringLiteral("https://forget-me.example.com"), false);
    manager.setTabLastActiveMsForTesting(oldTarget, nowMs - 14 * hourMs);
    manager.setTabLastActiveMsForTesting(forgetTarget, nowMs - 14 * hourMs);
    check(manager.runAutoArchivePass(nowMs) == 2, "second archive pass archives 2 expired tabs");

    QVariantList const afterSecond = manager.archivedTabs(QStringLiteral("restore-me"));
    QString const restoreArchiveId = afterSecond.first().toMap().value(QStringLiteral("archiveId")).toString();
    int const restoredId = manager.restoreArchivedTab(restoreArchiveId);
    check(restoredId > 0 && manager.activeTabId() == restoredId
            && manager.tabById(restoredId)->url == QStringLiteral("https://restore-me.example.com"),
        "restoreArchivedTab restores tab to Today and activates it");

    QVariantList const forgetList = manager.archivedTabs(QStringLiteral("forget-me"));
    QString const forgetArchiveId = forgetList.first().toMap().value(QStringLiteral("archiveId")).toString();
    check(manager.forgetArchivedTab(forgetArchiveId) && manager.archivedCount() == 0,
        "forgetArchivedTab removes archived entry permanently");

    // archive_after = "never" disables auto-archive completely
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\narchive_after = \"never\"\n"));
    int const neverTab = manager.createTab(QStringLiteral("https://keep-forever.example.com"), false);
    manager.setTabLastActiveMsForTesting(neverTab, nowMs - 999 * hourMs);
    check(manager.runAutoArchivePass(nowMs) == 0 && manager.tabById(neverTab) != nullptr,
        "archive_after = 'never' disables auto-archiving completely");
}

void test_auto_archive_guards()
{
    Ravel::RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\narchive_after = \"12h\"\n"));

    Ravel::TabManager manager;
    manager.setConfigForTesting(&cfg);
    Ravel::SidebarListModel listModel;
    listModel.setConfig(&cfg);
    listModel.setTabManager(&manager);

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    qint64 const hourMs = 3600LL * 1000LL;
    auto makeExpired = [&](QString const& url) {
        int const id = manager.createTab(url, false);
        manager.setTabLastActiveMsForTesting(id, nowMs - 14 * hourMs);
        return id;
    };

    int const activeTab = manager.createTab(QStringLiteral("https://active.example/"), true);
    Q_UNUSED(activeTab);

    int const userEditsTab = makeExpired(QStringLiteral("https://form.example/"));
    int const fileSelectedTab = makeExpired(QStringLiteral("https://upload.example/"));
    int const postResultTab = makeExpired(QStringLiteral("https://receipt.example/"));
    int const permPromptTab = makeExpired(QStringLiteral("https://perm.example/"));
    int const devToolsTab = makeExpired(QStringLiteral("https://devtools.example/"));
    int const ownsViewTab = makeExpired(QStringLiteral("https://native-pip.example/"));
    int const pipTab = makeExpired(QStringLiteral("https://paused-pip.example/"));
    manager.setTabInPip(pipTab, true); // paused floating video (isAudible == false)
    int const downloadTab = makeExpired(QStringLiteral("https://downloading.example/"));
    Ravel::DownloadGuard::instance()->setActiveDownloadForTabForTesting(downloadTab, true);
    int const agentTab = makeExpired(QStringLiteral("https://agent.example/"));
    manager.setTabAgentActive(agentTab, true);
    int const agentBusyTab = makeExpired(QStringLiteral("https://agent-busy.example/"));
    manager.setTabAgentBusy(agentBusyTab, true);

    // Non-blocking / policy-ignored tabs that MUST still archive:
    int const loadingTab = makeExpired(QStringLiteral("https://loading-only.example/"));
    int const notifTab = makeExpired(QStringLiteral("https://notif-only.example/"));
    int const plainTab = makeExpired(QStringLiteral("https://plain-old.example/"));

    QHash<int, quint32> blockers;
    blockers.insert(userEditsTab, Ravel::DiscardBlocker::UserEdits);
    blockers.insert(fileSelectedTab, Ravel::DiscardBlocker::FileSelected);
    blockers.insert(postResultTab, Ravel::DiscardBlocker::PostResult);
    blockers.insert(permPromptTab, Ravel::DiscardBlocker::AwaitingPermissionPrompt);
    blockers.insert(devToolsTab, Ravel::DiscardBlocker::DevToolsConnected);
    blockers.insert(ownsViewTab, Ravel::DiscardBlocker::OwnsAView);
    blockers.insert(loadingTab, Ravel::DiscardBlocker::Loading);
    blockers.insert(notifTab, Ravel::DiscardBlocker::MayShowNotifications);
    manager.setDiscardBlockersHookForTesting([&](int tabId) -> quint32 {
        return blockers.value(tabId, Ravel::DiscardBlocker::None);
    });

    // Also verify computeArchiveWarning hides the countdown for protected tabs
    int const soonProtected = manager.createTab(QStringLiteral("https://soon-edited.example/"), false);
    manager.setTabLastActiveMsForTesting(soonProtected, nowMs - (12 * hourMs - 15 * 60 * 1000LL));
    blockers.insert(soonProtected, Ravel::DiscardBlocker::UserEdits);
    listModel.setArchiveClockOverrideForTesting(nowMs);
    int const soonProtectedRow = listModel.rowIndexForTab(soonProtected);
    check(soonProtectedRow >= 0 && listModel.rowAt(soonProtectedRow)->archiveMinutesRemaining == -1
            && listModel.rowAt(soonProtectedRow)->archiveSoonFraction == 0.0,
        "RAV-73 archive: computeArchiveWarning suppresses countdown for protected tabs");

    int const archived = manager.runAutoArchivePass(nowMs);
    check(archived == 3, "RAV-73 archive: archives only Loading/MayShowNotifications/plain expired Today tabs");
    check(manager.tabById(loadingTab) == nullptr
            && manager.tabById(notifTab) == nullptr
            && manager.tabById(plainTab) == nullptr,
        "RAV-73 archive: unguarded expired tabs are archived cleanly");
    check(manager.tabById(userEditsTab) != nullptr, "RAV-73 archive: UserEdits keeps tab out of auto-archive");
    check(manager.tabById(fileSelectedTab) != nullptr, "RAV-73 archive: FileSelected keeps tab out of auto-archive");
    check(manager.tabById(postResultTab) != nullptr, "RAV-73 archive: PostResult keeps tab out of auto-archive");
    check(manager.tabById(permPromptTab) != nullptr, "RAV-73 archive: AwaitingPermissionPrompt keeps tab out of auto-archive");
    check(manager.tabById(devToolsTab) != nullptr, "RAV-73 archive: DevToolsConnected keeps tab out of auto-archive");
    check(manager.tabById(ownsViewTab) != nullptr, "RAV-73 archive: OwnsAView keeps tab out of auto-archive");
    check(manager.tabById(pipTab) != nullptr, "RAV-73 archive: paused floating video (isInPip) keeps tab out of auto-archive");
    check(manager.tabById(downloadTab) != nullptr, "RAV-73 archive: active download keeps tab out of auto-archive");
    check(manager.tabById(agentTab) != nullptr && manager.tabById(agentBusyTab) != nullptr,
        "RAV-73 archive: active/busy agent tab stays out of auto-archive");

    // Once blockers clear (download finishes, PiP exits, form submitted), tab archives on next pass
    blockers.remove(userEditsTab);
    manager.setTabInPip(pipTab, false);
    Ravel::DownloadGuard::instance()->setActiveDownloadForTabForTesting(downloadTab, false);
    check(manager.runAutoArchivePass(nowMs) == 3
            && manager.tabById(userEditsTab) == nullptr
            && manager.tabById(pipTab) == nullptr
            && manager.tabById(downloadTab) == nullptr,
        "RAV-73 archive: tabs archive cleanly once guards clear");

    Ravel::DownloadGuard::instance()->resetForTesting();
    manager.setDiscardBlockersHookForTesting({});
}

void test_chrome_resolver()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "ChromeResolver: QTemporaryDir created");
    if (!tempDir.isValid())
        return;

    QQmlEngine engine;
    Ravel::ChromeResolver resolver(false);
    resolver.setQmlEngine(&engine);
    resolver.setOverrideDirForTesting(tempDir.path(), /*watch=*/true);

    QStringList receivedErrors;
    int reloadCount = 0;
    QObject::connect(&resolver, &Ravel::ChromeResolver::errorOccurred, &resolver, [&](QString const& msg) {
        receivedErrors.append(msg);
    });
    QObject::connect(&resolver, &Ravel::ChromeResolver::chromeReloaded, &resolver, [&]() {
        ++reloadCount;
    });

    // 1. Default resolution with no override file returns built-in qrc:/ URL.
    QUrl const defaultUrl = resolver.resolveComponent(QStringLiteral("UrlPill"));
    check(defaultUrl == QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/components/UrlPill.qml"))
            && !resolver.hasValidOverride(QStringLiteral("UrlPill"))
            && receivedErrors.isEmpty(),
        "ChromeResolver resolves missing override to built-in qrc:/ component cleanly");

    check(resolver.resolveComponent(QStringLiteral("UnknownSlot")).isEmpty(),
        "ChromeResolver rejects unsupported slot names");

    // 2. Valid custom QML override resolves to local file URL with zero errors.
    QString const validOverridePath = tempDir.filePath(QStringLiteral("UrlPill.qml"));
    {
        QFile f(validOverridePath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text))
            f.write("import QtQuick\nItem { property string url: \"\" }\n");
    }
    auto approve = [&](QString const& slot, QString const& path) {
        auto const file = Ravel::LocalTrustStore::read(path, 256 * 1024, tempDir.path());
        Ravel::LocalTrustStore::approve("chrome_qml", slot, path, Ravel::LocalTrustStore::digest(file.rawBytes));
    };
    check(!resolver.hasValidOverride("UrlPill"), "Unapproved overrides stay off");
    approve("UrlPill", validOverridePath);
    resolver.reload();
    int const genBeforeValid = resolver.reloadGeneration();
    int const slotGenBefore = resolver.slotGeneration(QStringLiteral("UrlPill"));
    int const canvasGenBefore = resolver.slotGeneration(QStringLiteral("WebCanvasFrame"));
    check(!resolver.hasValidOverride("UrlPill"), "Approved chrome still requires explicit opt-in");
    resolver.setAllowCustomQml(true);

    QUrl const validResolved = resolver.resolveComponent(QStringLiteral("UrlPill"));
    check(validResolved == QUrl("qrc:/ravel-chrome/override/UrlPill.qml")
            && resolver.hasValidOverride(QStringLiteral("UrlPill"))
            && receivedErrors.isEmpty(),
        "ChromeResolver resolves approved QML using an isolated URL");
    check(resolver.reloadGeneration() == genBeforeValid + 1
            && resolver.slotGeneration(QStringLiteral("UrlPill")) == slotGenBefore + 1
            && resolver.slotGeneration(QStringLiteral("WebCanvasFrame")) == canvasGenBefore,
        "ChromeResolver hot-reload increments reloadGeneration and changed slotGeneration only");

    // 3. Deliberately broken custom QML override emits error toast and falls back to built-in qrc:/ URL.
    QString const brokenOverridePath = tempDir.filePath(QStringLiteral("TabRow.qml"));
    {
        QFile f(brokenOverridePath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text))
            f.write("import QtQuick\nItem {\n    this is deliberately broken syntax !!!\n}\n");
    }
    resolver.reload();

    approve("TabRow", brokenOverridePath);
    QUrl const brokenResolved = resolver.resolveComponent(QStringLiteral("TabRow"));
    check(brokenResolved == QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/components/TabRow.qml"))
            && !resolver.hasValidOverride(QStringLiteral("TabRow")),
        "ChromeResolver falls back to built-in qrc:/ component when override fails to compile");
    check(receivedErrors.size() == 1
            && receivedErrors.first().contains(QStringLiteral("Custom chrome: TabRow.qml:"))
            && receivedErrors.first().contains(QStringLiteral("Using default."))
            && resolver.lastError() == receivedErrors.first(),
        "ChromeResolver emits plain-English error toast message with filename and line number");

    // 4. QFileSystemWatcher debounced hot-reload fires when an override file is edited on disk.
    int const genBeforeWatch = resolver.reloadGeneration();
    {
        QFile f(validOverridePath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text))
            f.write("import QtQuick\nItem { property string url: \"reloaded\" }\n");
    }
    QElapsedTimer watchTimer;
    watchTimer.start();
    while (resolver.reloadGeneration() == genBeforeWatch && watchTimer.elapsed() < 1000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    check(resolver.reloadGeneration() > genBeforeWatch && reloadCount >= 3,
        "ChromeResolver QFileSystemWatcher triggers debounced hot-reload on file edit");
}

void test_session_persistence_and_lazy_restore()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "SessionStore test temp dir created");
    QString const sessionFile = tempDir.filePath(QStringLiteral("state/ravel/session.json"));

    // 1. Default TabManager has auto-save disabled (never pollutes user's ~/.local/state/ravel/session.json!)
    {
        Ravel::TabManager defaultMgr;
        check(!defaultMgr.isAutoSaveEnabled(),
            "TabManager disables disk auto-save by default so tests never touch ~/.local/state/ravel/session.json");
    }

    // 2. Environment opt-out RAVEL_NO_SESSION=1
    {
        bool const hadEnv = qEnvironmentVariableIsSet("RAVEL_NO_SESSION");
        QByteArray const prevEnv = qgetenv("RAVEL_NO_SESSION");
        qputenv("RAVEL_NO_SESSION", "1");
        check(Ravel::SessionStore::isSessionDisabledByEnvironment(),
            "SessionStore::isSessionDisabledByEnvironment honors RAVEL_NO_SESSION=1");
        qputenv("RAVEL_NO_SESSION", "0");
        check(!Ravel::SessionStore::isSessionDisabledByEnvironment(),
            "SessionStore::isSessionDisabledByEnvironment allows RAVEL_NO_SESSION=0");
        if (hadEnv)
            qputenv("RAVEL_NO_SESSION", prevEnv);
        else
            qunsetenv("RAVEL_NO_SESSION");
    }

    // 3. Full round-trip save -> load preserving Workspaces (name, icon, purple accent),
    //    Essentials + Essential Stack (name, order, MRU), Pinned Group (expanded/collapsed, color, name),
    //    Pinned Stack, Today tabs, Archive entries, active tab, and sidebar state!
    QString purpleWsId;
    QString essStackId;
    QString pinnedGrpId;
    QString pinnedStackId;
    int essSoloId = -1;
    int essMruId = -1;
    int essOtherId = -1;
    int pinnedGrpTabId = -1;
    int pinnedStackA = -1;
    int pinnedStackB = -1;
    int todayActiveId = -1;
    int todayInactiveId = -1;

    {
        Ravel::RavelConfig cfg(/*autoLoadFromDisk=*/false);
        cfg.setSidebarWidth(342);
        cfg.setSidebarCollapsed(true);

        Ravel::TabManager src;
        src.setConfigForTesting(&cfg);
        src.setSessionPathForTesting(sessionFile);
        src.setPinnedCollapsed(true);

        // Workspaces: default + Purple Workspace
        int const defaultTab = src.createTab(QStringLiteral("https://default.example.com"), true);
        src.setTabFaviconForTesting(defaultTab, testPng, QColor(QStringLiteral("#336699")));

        purpleWsId = src.createWorkspace(QStringLiteral("Work"), QStringLiteral("W"), QColor(QStringLiteral("#BB9AF7")));
        src.switchWorkspace(purpleWsId);

        // Essentials: solo Essential + Essential Stack (ordered with solo first, stack second)
        essSoloId = src.createTab(QStringLiteral("https://mail.example.com"), false);
        src.setTabEssential(essSoloId, true);
        src.setTabFaviconForTesting(essSoloId, testPng, QColor(QStringLiteral("#E0AF68")));

        essMruId = src.createTab(QStringLiteral("https://chat.example.com"), false);
        essOtherId = src.createTab(QStringLiteral("https://docs.example.com"), false);
        src.setTabEssential(essMruId, true);
        src.setTabEssential(essOtherId, true);
        essStackId = src.stackTabs(essMruId, essOtherId);
        src.renameStack(essStackId, QStringLiteral("Comms"));
        src.activateTab(essMruId);

        // Pinned Tab Group (collapsed, green accent, name)
        pinnedGrpId = src.createGroup(QStringLiteral("Docs"), /*isPinned=*/true, QColor(QStringLiteral("#9ECE6A")));
        pinnedGrpTabId = src.createTabInGroup(pinnedGrpId, QStringLiteral("https://wiki.example.com"), false);
        src.setGroupExpanded(pinnedGrpId, false);

        // Pinned Stack
        pinnedStackA = src.createTab(QStringLiteral("https://git.example.com/a"), false);
        pinnedStackB = src.createTab(QStringLiteral("https://git.example.com/b"), false);
        src.setTabPinned(pinnedStackA, true);
        src.setTabPinned(pinnedStackB, true);
        pinnedStackId = src.stackTabs(pinnedStackA, pinnedStackB);
        src.renameStack(pinnedStackId, QStringLiteral("Repos"));

        // Today tabs (one active, one inactive, plus one archived)
        todayInactiveId = src.createTab(QStringLiteral("https://news.example.com"), false);
        todayActiveId = src.createTab(QStringLiteral("https://active.example.com"), true);
        int const toArchive = src.createTab(QStringLiteral("https://old.example.com"), false);
        qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
        src.setTabLastActiveMsForTesting(toArchive, nowMs - 20LL * 3600LL * 1000LL);
        int const archivedCount = src.runAutoArchivePass(nowMs);
        check(archivedCount == 1 && src.archivedCount() == 1,
            "Session test: archived 1 expired Today tab before saving");

        src.activateTab(todayActiveId);
        check(src.saveSessionNow(), "SessionStore::saveJsonToFile writes session.json atomically");
        check(QFileInfo::exists(sessionFile), "Session file exists on disk at temp path");
    }

    // Restore into a brand-new TabManager + RavelConfig
    {
        Ravel::RavelConfig dstCfg(/*autoLoadFromDisk=*/false);
        Ravel::TabManager dst;
        dst.setConfigForTesting(&dstCfg);
        dst.setSessionPathForTesting(sessionFile);

        check(dst.loadSession(), "TabManager::loadSession restores saved session cleanly");

        // Sidebar state
        check(dstCfg.sidebarWidth() == 342
                && dstCfg.sidebarCollapsed()
                && dst.pinnedCollapsed(),
            "Session round-trip preserves sidebar width (342), collapsed (true), and pinnedCollapsed (true)");

        // Workspaces
        auto const* restoredWs = dst.workspaceById(purpleWsId);
        check(dst.workspaceCount() == 2
                && dst.activeWorkspaceId() == purpleWsId
                && restoredWs != nullptr
                && restoredWs->name == QStringLiteral("Work")
                && restoredWs->icon == QStringLiteral("W")
                && restoredWs->accent == QColor(QStringLiteral("#BB9AF7")),
            "Session round-trip preserves Workspaces (name, icon, #BB9AF7 purple accent, activeWorkspaceId)");

        // Essentials & Essential Stack
        auto const* restoredEssStack = dst.stackById(essStackId);
        check(restoredEssStack != nullptr
                && restoredEssStack->isEssential
                && restoredEssStack->name == QStringLiteral("Comms")
                && restoredEssStack->mruTabId == essMruId
                && restoredEssStack->memberTabIds.size() == 2
                && dst.essentialSlots().size() == 2
                && dst.essentialSlots().at(0) == QStringLiteral("tab:%1").arg(essSoloId)
                && dst.essentialSlots().at(1) == QStringLiteral("stack:%1").arg(essStackId),
            "Session round-trip preserves Essentials order, Essential Stack name, members, and MRU tab");

        // Pinned Group & Pinned Stack
        auto const* restoredGrp = dst.groupById(pinnedGrpId);
        auto const* restoredPinnedStack = dst.stackById(pinnedStackId);
        check(restoredGrp != nullptr
                && restoredGrp->name == QStringLiteral("Docs")
                && restoredGrp->isPinned
                && !restoredGrp->isExpanded
                && restoredGrp->color == QColor(QStringLiteral("#9ECE6A"))
                && dst.tabById(pinnedGrpTabId) != nullptr
                && dst.tabById(pinnedGrpTabId)->groupId == pinnedGrpId,
            "Session round-trip preserves Pinned Tab Group (name, color, collapsed state, member)");
        check(restoredPinnedStack != nullptr
                && !restoredPinnedStack->isEssential
                && restoredPinnedStack->name == QStringLiteral("Repos")
                && restoredPinnedStack->memberTabIds.size() == 2,
            "Session round-trip preserves Pinned Stack (name and members)");

        // Archive
        QVariantList const archived = dst.archivedTabs();
        check(dst.archivedCount() == 1
                && archived.size() == 1
                && archived.first().toMap().value(QStringLiteral("url")).toString() == QStringLiteral("https://old.example.com"),
            "Session round-trip preserves Archive entries");

        // Active tab & LAZY BACKGROUND RESTORE!
        auto const* activeTab = dst.tabById(todayActiveId);
        auto const* inactiveTab = dst.tabById(todayInactiveId);
        auto const* essSoloTab = dst.tabById(essSoloId);
        check(dst.activeTabId() == todayActiveId
                && activeTab != nullptr && activeTab->isActive && activeTab->isLoaded
                && inactiveTab != nullptr && !inactiveTab->isActive && !inactiveTab->isLoaded
                && essSoloTab != nullptr && !essSoloTab->isLoaded
                && essSoloTab->faviconSource == testPng
                && essSoloTab->themeColor == QColor(QStringLiteral("#E0AF68")),
            "Session lazy restore: active tab loads immediately (isLoaded==true), inactive tabs start deferred (isLoaded==false) with metadata intact");

        // Verify RavelWebViewItem honors deferredLoad and attachWebView does NOT prematurely mark deferred tabs loaded!
        Ravel::RavelWebViewItem deferredView;
        deferredView.setDeferredLoad(true);
        deferredView.setInitialUrl(inactiveTab->url);
        dst.attachWebView(todayInactiveId, &deferredView);
        check(!dst.tabById(todayInactiveId)->isLoaded
                && deferredView.deferredLoad()
                && deferredView.pageViewPtr() == nullptr,
            "Session lazy restore: deferred RavelWebViewItem keeps isLoaded==false and spawns no WebContent pageView");

        // Activating the deferred tab immediately flips isLoaded -> true and deferredLoad -> false!
        dst.activateTab(todayInactiveId);
        check(dst.activeTabId() == todayInactiveId
                && dst.tabById(todayInactiveId)->isLoaded
                && !deferredView.deferredLoad(),
            "Session lazy restore: activateTab() flips deferred tab to isLoaded==true and deferredLoad==false");
        dst.detachWebView(todayInactiveId, &deferredView);

        // Creating new IDs after restore must never collide with restored IDs
        int const freshTab = dst.createTab(QStringLiteral("https://fresh.example.com"), false);
        check(freshTab > todayActiveId && dst.tabById(freshTab) != nullptr,
            "Session restore advances ID counters past all restored IDs without collision");

        // Debounced auto-save writes updated session to disk after mutation
        QString const autoSavePath = tempDir.filePath(QStringLiteral("autosave/session.json"));
        dst.setSessionPathForTesting(autoSavePath);
        dst.setAutoSaveEnabled(true);
        dst.createTab(QStringLiteral("https://debounced.example.com"), false);
        QElapsedTimer waitSave;
        waitSave.start();
        while (!QFileInfo::exists(autoSavePath) && waitSave.elapsed() < 1200) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(15);
        }
        check(QFileInfo::exists(autoSavePath),
            "Session auto-save debounce timer writes session.json automatically after tab mutation");
    }

    // 4. Corrupt / malformed / wrong-version / empty session files fall back cleanly without crashing!
    {
        QString const badPath = tempDir.filePath(QStringLiteral("corrupt/session.json"));
        QDir().mkpath(QFileInfo(badPath).absolutePath());
        auto writeRaw = [&](QByteArray const& bytes) {
            QFile f(badPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                f.write(bytes);
        };

        Ravel::TabManager mgr;
        mgr.setSessionPathForTesting(badPath);

        Ravel::SessionStore::setDateForTesting(QDate(2026, 12, 18));
        writeRaw("{not valid json!!!");
        check(!mgr.loadSession() && mgr.rowCount() == 0,
            "Session fallback: malformed JSON returns false cleanly without crashing");

        writeRaw("");
        check(!mgr.loadSession() && mgr.rowCount() == 0,
            "Session fallback: empty session.json returns false cleanly");

        writeRaw("{\"version\": 0, \"tabs\": [{\"id\": 1, \"url\": \"https://x.test\"}]}");
        check(!mgr.loadSession() && mgr.rowCount() == 0,
            "Session fallback: unsupported schema version 0 returns false cleanly");
        QString const damagedDate = QDate(2026, 12, 18).toString(QStringLiteral("yyyy-MM-dd"));
        check(!QFileInfo::exists(badPath) && QFileInfo::exists(badPath + QStringLiteral(".damaged-") + damagedDate + QStringLiteral("-3")),
            "Session quarantine: damaged session.json is moved aside with date suffix without overwriting earlier copies");
        Ravel::SessionStore::setDateForTesting(QDate());

        QByteArray const futureRaw = R"({"version": 99, "tabs": [{"id": 1, "url": "https://x.test"}]})";
        writeRaw(futureRaw);
        check(mgr.loadSession() && mgr.rowCount() == 1
                && mgr.tabById(mgr.activeTabId())->url == QStringLiteral("https://x.test")
                && read_file_bytes(badPath) == futureRaw,
            "Session downgrade: newer version 99 loads readable tabs and keeps session.json untouched on disk");

        writeRaw("{\"version\": 1, \"tabs\": []}");
        check(mgr.loadSession() && mgr.rowCount() == 0 && mgr.activeTabId() == -1
                && mgr.startPageState() == QStringLiteral("resting") && QFileInfo::exists(badPath),
            "RAV-67 Session restore: empty tabs array enters resting Start Page cleanly (no .bak)");
    }

    // 5. Session migration removes legacy empty / "Ravel — Start" / about:srcdoc / about:blank tabs!
    {
        QJsonObject legacyRoot;
        legacyRoot.insert(QStringLiteral("version"), Ravel::SessionStore::kSchemaVersion);
        QJsonArray legacyTabs;
        auto mkTab = [](int id, QString const& title, QString const& url) {
            QJsonObject o;
            o.insert(QStringLiteral("id"), id);
            o.insert(QStringLiteral("title"), title);
            o.insert(QStringLiteral("url"), url);
            return o;
        };
        legacyTabs.append(mkTab(1, QStringLiteral("about:srcdoc"), QStringLiteral("about:srcdoc")));
        legacyTabs.append(mkTab(2, QStringLiteral("Ravel \u2014 Start"), QString()));
        legacyTabs.append(mkTab(3, QStringLiteral("New Tab"), QStringLiteral("about:blank")));
        legacyTabs.append(mkTab(4, QStringLiteral("Ravel"), QStringLiteral("https://ravelbrowser.com/")));
        legacyRoot.insert(QStringLiteral("tabs"), legacyTabs);
        legacyRoot.insert(QStringLiteral("activeTabId"), 2);

        Ravel::TabManager legacyDst;
        check(legacyDst.restoreSessionFromJson(legacyRoot)
                && legacyDst.rowCount() == 1
                && legacyDst.tabById(1) == nullptr
                && legacyDst.tabById(2) == nullptr
                && legacyDst.tabById(3) == nullptr
                && legacyDst.tabById(4) != nullptr
                && legacyDst.tabById(4)->url == QStringLiteral("https://ravelbrowser.com/")
                && legacyDst.activeTabId() == -1
                && legacyDst.startPageState() == QStringLiteral("resting"),
            "RAV-67: Session restore migrates away legacy empty / Ravel — Start / about:srcdoc tabs while preserving real tabs");
    }

    // 6. RAV-56 bug 3 + RAV-67: agent tabs are never saved, so closing your last own tab while
    // looking at an agent tab saves zero tabs. Restore keeps Spaces, folders and archive, and enters Start Page.
    {
        QString const path = tempDir.filePath(QStringLiteral("agent-only/session.json"));
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.setSessionPathForTesting(path);
        int const own = m.createTab(QStringLiteral("https://example.com/"), true);
        m.createTab(QStringLiteral("https://archived.example/"), false);
        m.clearTodayTabs(); // archives the inactive Today tab
        QString const work = m.createWorkspace(QStringLiteral("Work"));
        m.switchWorkspace(work);
        int const workTab = m.createTab(QStringLiteral("https://work-temp.example/"), true);
        QString const folder = m.createGroup(QStringLiteral("Reading"), /*isPinned=*/true);
        m.switchWorkspace(QStringLiteral("default"));
        m.closeTab(workTab);
        int const agent = m.createAgentTab(QStringLiteral("default"), QStringLiteral("https://docs.example/"));
        m.activateTab(agent); // the user looks at what the agent opened
        m.closeTab(own);
        bool const saved = m.saveSessionNow();
        QJsonObject savedRoot;
        Ravel::SessionStore::loadJsonFromFile(path, savedRoot);
        bool const savedZeroTabs = savedRoot.value(QStringLiteral("tabs")).toArray().isEmpty();

        Ravel::TabManager next;
        next.setAutoSaveEnabled(false);
        next.setSessionPathForTesting(path);
        bool const loaded = next.loadSession();
        check(saved && savedZeroTabs && loaded && next.workspaceById(work) != nullptr && next.groupById(folder) != nullptr
                && next.archivedCount() == m.archivedCount() && next.archivedCount() >= 1
                && next.rowCount() == 0 && next.activeTabId() == -1
                && next.startPageState() == QStringLiteral("resting")
                && !QFileInfo::exists(path + QStringLiteral(".bak")),
            "RAV-67: Session restore with zero saved tabs keeps Spaces, folders and archive, and starts at resting Start Page");

        // Opening a link at startup (deferAllTabs): the link tab is the only tab, no blank
        // welcome tab next to it (as Main.qml does for `ravel-shell <url>`).
        Ravel::TabManager withLink;
        withLink.setAutoSaveEnabled(false);
        withLink.setSessionPathForTesting(path);
        bool const loadedForLink = withLink.loadSession(/*deferAllTabs=*/true);
        bool const noTabsYet = withLink.rowCount() == 0;
        int const linkTab = withLink.createTab(QStringLiteral("https://link.example/"), true);
        check(loadedForLink && noTabsYet && withLink.workspaceById(work) != nullptr && withLink.groupById(folder) != nullptr
                && withLink.rowCount() == 1 && withLink.activeTabId() == linkTab
                && withLink.tabById(linkTab)->url == QStringLiteral("https://link.example/"),
            "Session restore with zero saved tabs plus a startup link opens only the link tab (RAV-56)");
    }

    // 7. RAV-99: Session URL allow-list keeps http, https, ravel, non-blank about, file, and
    // safe view-source URLs on save and restore while dropping javascript: and data:.
    {
        QStringList const allowed {
            QStringLiteral("http://example.com"),
            QStringLiteral("https://example.com/p?q=1"),
            QStringLiteral("ravel://settings/general"),
            QStringLiteral("about:settings"),
            QStringLiteral("about:preferences"),
            QStringLiteral("about:version"),
            QStringLiteral("file:///tmp/local.html"),
            QStringLiteral("view-source:https://example.com"),
            QStringLiteral("view-source:http://example.com/a"),
            QStringLiteral("view-source:file:///tmp/a.html"),
        };
        bool allowedOk = true;
        for (QString const& u : allowed) {
            if (Ravel::SessionStore::sanitizeSessionUrl(u) != u)
                allowedOk = false;
        }
        check(allowedOk, "RAV-99: sanitizeSessionUrl allows http, https, ravel, non-blank about, file, and safe view-source URLs");

        for (QString const& key : QStringLiteral("token access_token id_token refresh_token auth code api_key apikey key sig signature secret session session_id password passwd jwt oauth_token x-amz-signature x-amz-security-token").split(' ')) {
            QString const safe = QStringLiteral("https://example.com/watch?v=1&q=2&page=3&t=4&list=5");
            check(Ravel::SessionStore::sanitizeSessionUrl(QStringLiteral("https://user:pass@example.com/watch?v=1&q=2&page=3&t=4&list=5&%1=private#fragment").arg(key.toUpper())) == safe,
                "Session persistence removes sensitive data while retaining ordinary search and playback parameters");
        }
        QStringList const rejected {
            QStringLiteral("javascript:alert(1)"),
            QStringLiteral("  JaVaScRiPt:alert(1)"),
            QStringLiteral("java\nscript:alert(1)"),
            QStringLiteral("data:text/html,hi"),
            QStringLiteral("blob:https://example.com/id"),
            QStringLiteral("view-source:javascript:alert(1)"),
            QStringLiteral("view-source:data:text/html,hi"),
            QStringLiteral("view-source:view-source:https://example.com"),
            QStringLiteral("view-source:"),
            QStringLiteral("file://"),
            QStringLiteral("ftp://example.com/a"),
            QStringLiteral("about:blank"),
            QStringLiteral("about:blank#x"),
            QStringLiteral("about:srcdoc"),
            QStringLiteral("http:nohost"),
            QStringLiteral("https://"),
            QStringLiteral("not-a-url"),
        };
        bool rejectedOk = true;
        for (QString const& u : rejected) {
            if (!Ravel::SessionStore::sanitizeSessionUrl(u).isEmpty())
                rejectedOk = false;
        }
        check(rejectedOk, "RAV-99: sanitizeSessionUrl rejects javascript, data, unsafe view-source, blank, and malformed URLs");

        QJsonObject badRoot;
        badRoot.insert(QStringLiteral("version"), Ravel::SessionStore::kSchemaVersion);
        badRoot.insert(QStringLiteral("tabs"), QJsonArray {
            QJsonObject { { QStringLiteral("id"), -5 }, { QStringLiteral("url"), QStringLiteral("javascript:alert(1)") }, { QStringLiteral("title"), QJsonValue::Null } },
            QJsonObject { { QStringLiteral("id"), 1 }, { QStringLiteral("url"), 42 }, { QStringLiteral("title"), QStringLiteral("bad") } },
            QJsonObject { { QStringLiteral("id"), 2 }, { QStringLiteral("url"), QStringLiteral("data:text/html,x") }, { QStringLiteral("title"), QStringLiteral("data") } },
            QJsonObject { { QStringLiteral("id"), 3 }, { QStringLiteral("url"), QStringLiteral("view-source:javascript:alert(1)") }, { QStringLiteral("title"), QStringLiteral("vsjs") } },
        });
        Ravel::TabManager badDst;
        badDst.setAutoSaveEnabled(false);
        check(badDst.restoreSessionFromJson(badRoot)
                && badDst.rowCount() == 0
                && badDst.startPageState() == QStringLiteral("resting"),
            "RAV-99: damaged session with only unsafe tabs falls back to resting start page");

        QJsonObject mixedRoot;
        mixedRoot.insert(QStringLiteral("version"), Ravel::SessionStore::kSchemaVersion);
        mixedRoot.insert(QStringLiteral("tabs"), QJsonArray {
            QJsonObject { { QStringLiteral("id"), 1 }, { QStringLiteral("url"), QStringLiteral("https://ok.example.com") }, { QStringLiteral("title"), QStringLiteral("OK") } },
            QJsonObject { { QStringLiteral("id"), 2 }, { QStringLiteral("url"), QStringLiteral("ravel://settings/general") }, { QStringLiteral("title"), QStringLiteral("Settings") } },
            QJsonObject { { QStringLiteral("id"), 3 }, { QStringLiteral("url"), QStringLiteral("javascript:alert(1)") }, { QStringLiteral("title"), QStringLiteral("JS") } },
            QJsonObject { { QStringLiteral("id"), 4 }, { QStringLiteral("url"), QStringLiteral("file:///tmp/local.html") }, { QStringLiteral("title"), QStringLiteral("File") } },
            QJsonObject { { QStringLiteral("id"), 5 }, { QStringLiteral("url"), QStringLiteral("view-source:https://example.com") }, { QStringLiteral("title"), QStringLiteral("Source") } },
            QJsonObject { { QStringLiteral("id"), 6 }, { QStringLiteral("url"), QStringLiteral("data:text/html,x") }, { QStringLiteral("title"), QStringLiteral("Data") } },
        });
        mixedRoot.insert(QStringLiteral("archivedTabs"), QJsonArray {
            QJsonObject { { QStringLiteral("archiveId"), QStringLiteral("a-1") }, { QStringLiteral("url"), QStringLiteral("file:///tmp/arch.html") }, { QStringLiteral("title"), QStringLiteral("ArchFile") } },
            QJsonObject { { QStringLiteral("archiveId"), QStringLiteral("a-2") }, { QStringLiteral("url"), QStringLiteral("https://arch.example.com") }, { QStringLiteral("title"), QStringLiteral("Arch") } },
            QJsonObject { { QStringLiteral("archiveId"), QStringLiteral("a-3") }, { QStringLiteral("url"), QStringLiteral("javascript:alert(1)") }, { QStringLiteral("title"), QStringLiteral("BadJS") } },
            QJsonObject { { QStringLiteral("archiveId"), QStringLiteral("a-4") }, { QStringLiteral("url"), QStringLiteral("data:text/html,bad") }, { QStringLiteral("title"), QStringLiteral("BadData") } },
        });
        Ravel::TabManager mixedDst;
        mixedDst.setAutoSaveEnabled(false);
        check(mixedDst.restoreSessionFromJson(mixedRoot)
                && mixedDst.rowCount() == 4
                && mixedDst.tabById(1) != nullptr
                && mixedDst.tabById(2) != nullptr
                && mixedDst.tabById(3) == nullptr
                && mixedDst.tabById(4) != nullptr
                && mixedDst.tabById(5) != nullptr
                && mixedDst.tabById(6) == nullptr
                && mixedDst.archivedCount() == 2,
            "RAV-99: mixed session keeps safe, file, and view-source tabs and archive entries while dropping javascript and data");

        QTemporaryDir roundTripDir;
        QString const roundTripPath = roundTripDir.filePath(QStringLiteral("session.json"));
        mixedDst.setSessionPathForTesting(roundTripPath);
        Ravel::TabManager reloaded;
        reloaded.setAutoSaveEnabled(false);
        reloaded.setSessionPathForTesting(roundTripPath);
        QJsonObject roundTripJson;
        check(mixedDst.saveSessionNow()
                && Ravel::SessionStore::loadJsonFromFile(roundTripPath, roundTripJson)
                && reloaded.restoreSessionFromJson(roundTripJson)
                && reloaded.rowCount() == 4
                && reloaded.tabById(1) != nullptr
                && reloaded.tabById(2) != nullptr
                && reloaded.tabById(4) != nullptr
                && reloaded.tabById(5) != nullptr
                && reloaded.archivedCount() == 2,
            "RAV-99: save and reload round-trip preserves file and view-source tabs and archive entries");
    }
}

// RAV-56 bugs 9 and 10 (found by the ravel-known-bugs-tests structure fuzzer).
void test_rav56_folder_kind_and_active_tab()
{
    // Bug 9 (reopen): the folder moved from Pinned to Today while the tab was closed; the tab
    // comes back with the folder's kind.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.createTab(QStringLiteral("https://start.example/"), true);
        QString const folder = m.createGroup(QStringLiteral("Reading"), /*isPinned=*/true);
        int const tab = m.createTabInGroup(folder, QStringLiteral("https://article.example/"), true);
        m.closeTab(tab);
        m.setGroupPinned(folder, false);
        int const reopened = m.reopenLastClosedTab();
        auto const* t = m.tabById(reopened);
        auto const* g = m.groupById(folder);
        check(t && g && t->groupId == folder && !t->isPinned && !g->isPinned,
            "RAV-56: Ctrl+Shift+T into a folder that moved to Today reopens the tab as a Today tab");
    }

    // Bug 9 (undo): the tab's old folder moved from Pinned to Today while the Undo toast was up.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.createTab(QStringLiteral("https://start.example/"), true);
        QString const folder = m.createGroup(QStringLiteral("Reading"), /*isPinned=*/true);
        int const tab = m.createTabInGroup(folder, QStringLiteral("https://article.example/"), false);
        QString const work = m.createWorkspace(QStringLiteral("Work"));
        m.switchWorkspace(QStringLiteral("default"));
        m.moveTabToWorkspace(tab, work, { { QStringLiteral("confirmBoundary"), true } });
        m.setGroupPinned(folder, false);
        bool const undone = m.undoLastWorkspaceMove();
        auto const* t = m.tabById(tab);
        check(undone && t && t->groupId == folder && t->workspaceId == QStringLiteral("default") && !t->isPinned,
            "RAV-56: undoing a Space move into a folder that moved to Today restores the tab as a Today tab");
    }

    // Bug 10: undoing a move into the Space on screen picks a new active tab (or resting Start Page)
    // on screen, and deleting the other Space afterwards leaves valid state (never a dangling tab id).
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        int const fromDefault = m.createTab(QStringLiteral("https://moved.example/"), true);
        QString const work = m.createWorkspace(QStringLiteral("Work"));
        m.switchWorkspace(work);
        int const workTab = m.createTab(QStringLiteral("https://work.example/"), true);
        m.moveTabToWorkspace(fromDefault, work, { { QStringLiteral("confirmBoundary"), true } });
        m.activateTab(fromDefault);
        m.activateTab(workTab);
        m.closeTab(workTab);
        bool const setupOk = m.activeTabId() == fromDefault;
        m.undoLastWorkspaceMove();
        auto const* active = m.tabById(m.activeTabId());
        bool const validAfterUndo = (m.activeTabId() < 0 && m.startPageState() == QStringLiteral("resting"))
            || (active && (active->isEssential || active->workspaceId == m.activeWorkspaceId()));
        check(setupOk && validAfterUndo,
            "RAV-56: undoing a move into the Space on screen keeps valid active tab or Start Page");

        bool const deleted = m.deleteWorkspace(QStringLiteral("default"));
        check(deleted && m.activeWorkspaceId() == work
                && ((m.activeTabId() < 0 && m.startPageState() == QStringLiteral("resting"))
                    || m.tabById(m.activeTabId()) != nullptr),
            "RAV-56: deleting a Space never leaves an active tab id that points nowhere");
    }

}

// RAV-56 bug 01a283d9: a tab that can never be unloaded (a Ravel page such as Settings) must
// say so in SidebarListModel's canUnload role, which the row's − / × button reads; unloadTab()
// and canUnloadTab() give the same answer.
void test_rav56_cant_unload_rows()
{
    Ravel::TabManager mgr;
    mgr.setAutoSaveEnabled(false);
    Ravel::RavelConfig cfg(false);
    mgr.setConfigForTesting(&cfg);
    Ravel::SidebarListModel sidebar;
    sidebar.setConfig(&cfg);
    sidebar.setTabManager(&mgr);

    int const web = mgr.createTab(QStringLiteral("https://web.example.com"), true);
    int const settings = mgr.createTab(QStringLiteral("ravel://settings"), false);
    int const aliasSettings = mgr.createTab(QStringLiteral("about:preferences"), false);
    QString const folder = mgr.createGroup(QStringLiteral("Folder"), /*isPinned=*/true);
    int const folderWeb = mgr.createTabInGroup(folder, QStringLiteral("https://folder.example.com"), false);
    int const folderSettings = mgr.createTabInGroup(folder, QStringLiteral("ravel://settings#tabs"), false);

    auto canUnloadRow = [&](int tabId) -> QVariant {
        int const idx = sidebar.rowIndexForTab(tabId);
        return idx < 0 ? QVariant() : sidebar.data(sidebar.index(idx, 0), Ravel::SidebarListModel::CanUnloadRole);
    };
    check(sidebar.roleNames().value(Ravel::SidebarListModel::CanUnloadRole) == QByteArrayLiteral("canUnload"),
        "RAV-56: SidebarListModel exposes the canUnload role to QML");
    check(mgr.tabById(settings) && !mgr.tabById(settings)->internalPage.isEmpty()
            && mgr.tabById(aliasSettings) && !mgr.tabById(aliasSettings)->internalPage.isEmpty(),
        "RAV-56: ravel://settings and its about:preferences alias open as the Settings page");
    check(canUnloadRow(web) == QVariant(true) && canUnloadRow(folderWeb) == QVariant(true),
        "RAV-56: a loaded web tab (Today or in a folder) can be unloaded");
    check(canUnloadRow(settings) == QVariant(false) && canUnloadRow(aliasSettings) == QVariant(false)
            && canUnloadRow(folderSettings) == QVariant(false),
        "RAV-56: a Settings tab (Today, alias URL, or in a folder) can never be unloaded");
    check(!mgr.canUnloadTab(settings) && !mgr.unloadTab(settings) && !mgr.isTabUnloaded(settings),
        "RAV-56: canUnloadTab and unloadTab agree that Settings stays loaded");
    check(mgr.canUnloadTab(folderWeb) && mgr.unloadTab(folderWeb) && canUnloadRow(folderWeb) == QVariant(false)
            && !mgr.canUnloadTab(folderWeb),
        "RAV-56: once a web tab is unloaded its row says it can't be unloaded again (the button becomes ×)");

    // Settings as a split pane: its pane says canUnload=false, the web pane true.
    QString const sg = mgr.splitTabs(web, settings);
    int const splitIdx = sidebar.rowIndexForSplitGroup(sg);
    QVariantList const panes = splitIdx < 0 ? QVariantList()
        : sidebar.data(sidebar.index(splitIdx, 0), Ravel::SidebarListModel::SplitPanesRole).toList();
    bool webPaneCan = false;
    bool settingsPaneCan = true;
    for (QVariant const& p : panes) {
        QVariantMap const m = p.toMap();
        if (m.value(QStringLiteral("tabId")).toInt() == web)
            webPaneCan = m.value(QStringLiteral("canUnload")).toBool();
        if (m.value(QStringLiteral("tabId")).toInt() == settings)
            settingsPaneCan = m.value(QStringLiteral("canUnload")).toBool();
    }
    check(!sg.isEmpty() && panes.size() == 2 && webPaneCan && !settingsPaneCan,
        "RAV-56: in a split, the Settings pane can't be unloaded and the web pane can");
}

// RAV-56 note 11 (found by the ravel-known-bugs-tests structure fuzzer).
void test_rav56_stack_moves_and_off_screen_tabs()
{
    // Re-foldering one member of a Pinned stack moves the whole stack.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.createTab(QStringLiteral("https://start.example/"), true);
        QString const a = m.createGroup(QStringLiteral("A"), /*isPinned=*/true);
        QString const b = m.createGroup(QStringLiteral("B"), /*isPinned=*/true);
        int const t1 = m.createTabInGroup(a, QStringLiteral("https://one.example/"), false);
        int const t2 = m.createTabInGroup(a, QStringLiteral("https://two.example/"), false);
        QString const stack = m.stackTabs(t1, t2);
        m.setTabGroup(t2, b);
        auto const* x = m.tabById(t1);
        auto const* y = m.tabById(t2);
        check(!stack.isEmpty() && x && y && x->groupId == b && y->groupId == b && x->stackId == stack && y->stackId == stack,
            "RAV-56: setTabGroup on one member of a Pinned stack moves the whole stack to the folder");
        m.setTabGroup(t1, QString());
        check(m.tabById(t1)->groupId.isEmpty() && m.tabById(t2)->groupId.isEmpty() && m.tabById(t2)->stackId == stack,
            "RAV-56: taking one stack member out of its folder takes the whole stack out");
    }

    // Clearing the folder of an Essential stack member leaves the stack and its slot alone.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.createTab(QStringLiteral("https://start.example/"), true);
        int const e1 = m.createTab(QStringLiteral("https://e1.example/"), false);
        int const e2 = m.createTab(QStringLiteral("https://e2.example/"), false);
        m.setTabEssential(e1, true);
        m.setTabEssential(e2, true);
        QString const stack = m.stackTabs(e1, e2);
        QStringList const slotsBefore = m.essentialSlots();
        m.setTabGroup(e1, QString());
        check(!stack.isEmpty() && m.tabById(e1)->stackId == stack && m.tabById(e1)->isEssential && m.essentialSlots() == slotsBefore,
            "RAV-56: setTabGroup(essential, \"\") keeps an Essential stack member in its stack and slot");
    }

    // Duplicating or adding a folder tab in a Space that isn't on screen doesn't steal focus.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        int const home = m.createTab(QStringLiteral("https://home.example/"), true);
        QString const work = m.createWorkspace(QStringLiteral("Work"));
        m.switchWorkspace(work);
        int const workTab = m.createTab(QStringLiteral("https://work.example/"), true);
        QString const workFolder = m.createGroup(QStringLiteral("W"), false);
        m.switchWorkspace(QStringLiteral("default"));
        int const copy = m.duplicateTab(workTab);
        check(copy > 0 && copy != workTab && m.activeTabId() == home && m.activeWorkspaceId() == QStringLiteral("default"),
            "RAV-56: duplicating a tab in another Space keeps the active tab on screen");
        int const inFolder = m.createTabInGroup(workFolder, QStringLiteral("https://folder.example/"), true);
        check(inFolder > 0 && m.activeTabId() == home && m.workspaceById(work)->lastActiveTabId == inFolder,
            "RAV-56: a new tab in another Space's folder waits there as that Space's tab instead of becoming active");

        // Demoting the active Essential into a Space that isn't on screen picks a new active tab
        // on screen (the demoted tab waits in its new Space).
        int const ess = m.createTab(QStringLiteral("https://essential.example/"), true);
        m.setTabEssential(ess, true);
        m.activateTab(ess);
        bool const moved = m.reorderTabRelative(ess, workTab, false);
        auto const* nowActive = m.tabById(m.activeTabId());
        check(moved && !m.tabById(ess)->isEssential && m.tabById(ess)->workspaceId == work && nowActive
                && m.activeTabId() != ess && (nowActive->isEssential || nowActive->workspaceId == m.activeWorkspaceId()),
            "RAV-56: demoting the active Essential into a Space that isn't on screen keeps the active tab on screen");

        int const ess2 = m.createTab(QStringLiteral("https://essential-two.example/"), true);
        m.setTabEssential(ess2, true);
        m.activateTab(ess2);
        m.setTabGroup(ess2, workFolder);
        auto const* afterFolder = m.tabById(m.activeTabId());
        check(m.tabById(ess2)->groupId == workFolder && m.tabById(ess2)->workspaceId == work && afterFolder
                && m.activeTabId() != ess2 && (afterFolder->isEssential || afterFolder->workspaceId == m.activeWorkspaceId()),
            "RAV-56: putting the active Essential into another Space's folder keeps the active tab on screen");
    }
}

void test_html5_fullscreen_tab_lifecycle()
{
    Ravel::TabManager mgr;
    int stateChangedCount = 0;
    QObject::connect(&mgr, &Ravel::TabManager::activeTabStateChanged, [&]() { ++stateChangedCount; });

    int const tab1 = mgr.createTab(QStringLiteral("https://video.example.com/1"), true);
    int const tab2 = mgr.createTab(QStringLiteral("https://video.example.com/2"), false);

    Ravel::RavelWebViewItem view1;
    Ravel::RavelWebViewItem view2;
    mgr.attachWebView(tab1, &view1);
    mgr.attachWebView(tab2, &view2);

    check(!mgr.activeHtmlFullscreen() && !view1.htmlFullscreen() && !view2.htmlFullscreen(),
        "RAV-24: HTML5 fullscreen starts false on all tabs");

    // 1. Active tab enters HTML5 fullscreen -> TabManager exposes activeHtmlFullscreen == true
    stateChangedCount = 0;
    view1.setHtmlFullscreenForTesting(true);
    check(mgr.activeHtmlFullscreen() && view1.htmlFullscreen() && stateChangedCount >= 1,
        "RAV-24: active tab entering HTML5 fullscreen updates TabManager.activeHtmlFullscreen and notifies");

    // 2. Inactive tab cannot hijack HTML5 fullscreen
    view2.setHtmlFullscreenForTesting(true);
    check(!view2.htmlFullscreen() && mgr.activeHtmlFullscreen() && view1.htmlFullscreen(),
        "RAV-24: inactive tab claiming HTML5 fullscreen is rejected immediately without disturbing active tab");

    // 3. exitActiveHtmlFullscreen() exits DOM fullscreen on active webView and clears TabManager state
    stateChangedCount = 0;
    mgr.exitActiveHtmlFullscreen();
    check(!mgr.activeHtmlFullscreen() && !view1.htmlFullscreen() && stateChangedCount >= 1,
        "RAV-24: exitActiveHtmlFullscreen() exits active RavelWebViewItem fullscreen and emits activeTabStateChanged");

    // 4. Switching active tab exits HTML5 fullscreen on the outgoing tab first
    view1.setHtmlFullscreenForTesting(true);
    check(mgr.activeHtmlFullscreen() && view1.htmlFullscreen(),
        "RAV-24: active tab re-enters HTML5 fullscreen before tab switch");
    mgr.activateTab(tab2);
    check(mgr.activeTabId() == tab2 && !view1.htmlFullscreen() && !mgr.activeHtmlFullscreen(),
        "RAV-24: activateTab() cleanly exits HTML5 fullscreen on outgoing tab");

    // 5. Creating and activating a new tab exits HTML5 fullscreen on the outgoing tab
    view2.setHtmlFullscreenForTesting(true);
    check(mgr.activeHtmlFullscreen() && view2.htmlFullscreen(),
        "RAV-24: tab2 enters HTML5 fullscreen before new tab creation");
    int const tab3 = mgr.createTab(QStringLiteral("https://video.example.com/3"), true);
    check(mgr.activeTabId() == tab3 && !view2.htmlFullscreen() && !mgr.activeHtmlFullscreen(),
        "RAV-24: createTab(activate=true) exits HTML5 fullscreen on outgoing tab");

    // 6. Closing a fullscreen tab exits HTML5 fullscreen cleanly
    mgr.activateTab(tab1);
    view1.setHtmlFullscreenForTesting(true);
    check(mgr.activeHtmlFullscreen() && view1.htmlFullscreen(),
        "RAV-24: tab1 enters HTML5 fullscreen before closeTab");
    mgr.closeTab(tab1);
    check(!view1.htmlFullscreen() && !mgr.activeHtmlFullscreen(),
        "RAV-24: closeTab() exits HTML5 fullscreen on closing tab and clears activeHtmlFullscreen");

    // 7. Switching Workspaces exits HTML5 fullscreen on the outgoing tab
    QString const workSpaceId = mgr.createWorkspace(QStringLiteral("Work"));
    mgr.activateTab(tab2);
    view2.setHtmlFullscreenForTesting(true);
    check(mgr.activeHtmlFullscreen() && view2.htmlFullscreen(),
        "RAV-24: tab2 enters HTML5 fullscreen before workspace switch");
    mgr.switchWorkspace(workSpaceId);
    check(mgr.activeWorkspaceId() == workSpaceId && !view2.htmlFullscreen() && !mgr.activeHtmlFullscreen(),
        "RAV-24: switchWorkspace() exits HTML5 fullscreen cleanly");

    // 8. Model-only tab (without attached RavelWebViewItem) also supports exitActiveHtmlFullscreen cleanly
    int const headlessTab = mgr.createTab(QStringLiteral("https://headless.example.com"), true);
    mgr.setTabHtmlFullscreenForTesting(headlessTab, true);
    check(mgr.activeHtmlFullscreen(),
        "RAV-24: setTabHtmlFullscreenForTesting works on model-only active tab");
    mgr.exitActiveHtmlFullscreen();
    check(!mgr.activeHtmlFullscreen(),
        "RAV-24: exitActiveHtmlFullscreen clears model-only tab fullscreen cleanly");

    mgr.detachWebView(tab2, &view2);
}

void test_split_view_model_and_persistence()
{
    Ravel::TabManager mgr;
    Ravel::RavelConfig cfg(false);
    mgr.setConfigForTesting(&cfg);

    Ravel::SidebarListModel sidebar;
    sidebar.setConfig(&cfg);
    sidebar.setTabManager(&mgr);

    int const t1 = mgr.createTab(QStringLiteral("https://alpha.example.com"), true);
    int const t2 = mgr.createTab(QStringLiteral("https://beta.example.com"), false);
    int const t3 = mgr.createTab(QStringLiteral("https://gamma.example.com"), false);
    int const t4 = mgr.createTab(QStringLiteral("https://delta.example.com"), false);

    check(!mgr.activeTabIsSplit() && mgr.activeSplitGroupId().isEmpty(),
        "RAV-29: standalone active tab is not split");
    check(mgr.activeSplitPanes().size() == 1
            && mgr.activeSplitPanes().first().toMap().value(QStringLiteral("tabId")).toInt() == t1,
        "RAV-29: activeSplitPanes returns single-item list for standalone tab");

    // 1. Rejection guards: self, unknown, Essential, Stack
    check(mgr.splitTabs(t1, t1).isEmpty(), "RAV-29: self-split is rejected");
    check(mgr.splitTabs(t1, 99999).isEmpty(), "RAV-29: unknown dragged tab is rejected");
    check(mgr.splitTabs(99999, t1).isEmpty(), "RAV-29: unknown target tab is rejected");

    int const essTab = mgr.createTab(QStringLiteral("https://ess.example.com"), false);
    mgr.setTabEssential(essTab, true);
    check(mgr.splitTabs(t1, essTab).isEmpty() && mgr.splitTabs(essTab, t1).isEmpty(),
        "RAV-29: Essential tabs cannot be split directly");

    int const pinA = mgr.createTab(QStringLiteral("https://pina.example.com"), false);
    int const pinB = mgr.createTab(QStringLiteral("https://pinb.example.com"), false);
    mgr.setTabPinned(pinA, true);
    mgr.setTabPinned(pinB, true);
    QString const stackId = mgr.stackTabs(pinA, pinB);
    check(!stackId.isEmpty(), "RAV-29: pinned stack created for rejection check");
    check(mgr.splitTabs(t1, pinA).isEmpty() && mgr.splitTabs(pinA, t1).isEmpty(),
        "RAV-29: stacked tabs cannot be split directly");

    // 2. Create 2-pane split group
    QString const sg1 = mgr.splitTabs(t1, t2);
    check(!sg1.isEmpty(), "RAV-29: splitTabs creates 2-pane split group");
    check(mgr.activeTabIsSplit() && mgr.activeSplitGroupId() == sg1 && mgr.activeTabId() == t2,
        "RAV-29: splitTabs activates newly joined pane and updates activeSplitGroupId");
    check(mgr.splitTabs(t1, t2).isEmpty(), "RAV-29: splitting two tabs already in the same split group is rejected");

    QVariantList panes2 = mgr.activeSplitPanes();
    check(panes2.size() == 2
            && panes2.at(0).toMap().value(QStringLiteral("tabId")).toInt() == t1
            && panes2.at(1).toMap().value(QStringLiteral("tabId")).toInt() == t2
            && std::abs(panes2.at(0).toMap().value(QStringLiteral("ratio")).toDouble() - 0.5) < 1e-6
            && std::abs(panes2.at(1).toMap().value(QStringLiteral("ratio")).toDouble() - 0.5) < 1e-6
            && !panes2.at(0).toMap().value(QStringLiteral("isActivePane")).toBool()
            && panes2.at(1).toMap().value(QStringLiteral("isActivePane")).toBool(),
        "RAV-29: activeSplitPanes reports 2 panes with equal 0.5/0.5 ratios and active marker");

    // 3. SidebarListModel emits ONE "split" row (zero duplicate individual tab rows!)
    int splitRowCount = 0;
    int individualSplitMemberRows = 0;
    for (int i = 0; i < sidebar.rowCount(); ++i) {
        auto const* r = sidebar.rowAt(i);
        if (!r)
            continue;
        if (r->kind == QStringLiteral("split") && r->splitGroupId == sg1)
            ++splitRowCount;
        if (r->kind == QStringLiteral("tab") && (r->tabId == t1 || r->tabId == t2))
            ++individualSplitMemberRows;
    }
    int const idxT1 = sidebar.rowIndexForTab(t1);
    int const idxT2 = sidebar.rowIndexForTab(t2);
    check(splitRowCount == 1 && individualSplitMemberRows == 0 && idxT1 >= 0 && idxT1 == idxT2,
        "RAV-29: SidebarListModel emits single 'split' row with zero duplicate tab rows and maps both panes via rowIndexForTab");

    // 4. Extend to 3-pane split group; the fourth page is checked in test_rav309_split_shapes
    QString const sg1Ext = mgr.splitTabs(t1, t3);
    check(sg1Ext == sg1, "RAV-29: adding 3rd tab extends existing split group");
    QVariantList panes3 = mgr.activeSplitPanes();
    check(panes3.size() == 3
            && std::abs(panes3.at(0).toMap().value(QStringLiteral("ratio")).toDouble() - (1.0 / 3.0)) < 1e-6
            && std::abs(panes3.at(1).toMap().value(QStringLiteral("ratio")).toDouble() - (1.0 / 3.0)) < 1e-6
            && std::abs(panes3.at(2).toMap().value(QStringLiteral("ratio")).toDouble() - (1.0 / 3.0)) < 1e-6,
        "RAV-29: 3-pane split rebalances ratios to 1/3 each");
    check(sidebar.rowIndexForTab(t3) == sidebar.rowIndexForTab(t1),
        "RAV-29: SidebarListModel maps 3rd pane to the same single 'split' row");

    // 5. Ratio clamping (>= 0.18) and normalization to 1.0 + resetSplitPaneRatios
    check(mgr.setSplitPaneRatios(sg1, { 0.05, 0.05, 0.90 }),
        "RAV-29: setSplitPaneRatios accepts out-of-range ratios and normalizes them");
    auto const* sgPtr = mgr.splitGroupById(sg1);
    check(sgPtr && sgPtr->paneRatios.size() == 3
            && sgPtr->paneRatios.at(0) >= Ravel::TabManager::kMinSplitPaneRatio - 1e-6
            && sgPtr->paneRatios.at(1) >= Ravel::TabManager::kMinSplitPaneRatio - 1e-6
            && sgPtr->paneRatios.at(2) >= Ravel::TabManager::kMinSplitPaneRatio - 1e-6
            && std::abs((sgPtr->paneRatios.at(0) + sgPtr->paneRatios.at(1) + sgPtr->paneRatios.at(2)) - 1.0) < 1e-6,
        "RAV-29: split ratios are clamped >= 0.18 and sum to 1.0");
    check(mgr.resetSplitPaneRatios(sg1), "RAV-29: resetSplitPaneRatios succeeds");
    sgPtr = mgr.splitGroupById(sg1);
    check(sgPtr && std::abs(sgPtr->paneRatios.at(0) - (1.0 / 3.0)) < 1e-6,
        "RAV-29: resetSplitPaneRatios restores equal 1/3 widths");

    // 6. setSplitPaneOrder & focusNextSplitPane / focusPreviousSplitPane
    check(mgr.setSplitPaneOrder(sg1, { t3, t2, t1 }), "RAV-29: setSplitPaneOrder swaps first and third pane");
    sgPtr = mgr.splitGroupById(sg1);
    check(sgPtr && sgPtr->paneTabIds == QVector<int>({ t3, t2, t1 }),
        "RAV-29: setSplitPaneOrder updates pane order accurately");
    mgr.activateTab(t3);
    mgr.focusNextSplitPane();
    check(mgr.activeTabId() == t2, "RAV-29: focusNextSplitPane moves pane 0 -> pane 1");
    mgr.focusNextSplitPane();
    check(mgr.activeTabId() == t1, "RAV-29: focusNextSplitPane moves pane 1 -> pane 2");
    mgr.focusNextSplitPane();
    check(mgr.activeTabId() == t3, "RAV-29: focusNextSplitPane wraps pane 2 -> pane 0");
    mgr.focusPreviousSplitPane();
    check(mgr.activeTabId() == t1, "RAV-29: focusPreviousSplitPane wraps pane 0 -> pane 2");

    // 7. unsplitTab detaches pane directly below split group; auto-dissolves when 1 pane remains
    check(mgr.unsplitTab(t2), "RAV-29: unsplitTab detaches middle pane from 3-pane split");
    check(mgr.tabById(t2)->splitGroupId.isEmpty()
            && mgr.splitGroupById(sg1) != nullptr
            && mgr.splitGroupById(sg1)->paneTabIds.size() == 2,
        "RAV-29: unsplitTab leaves surviving 2-pane split group intact");
    check(mgr.unsplitTab(t1), "RAV-29: unsplitTab on 2-pane split auto-dissolves split group");
    check(mgr.splitGroupById(sg1) == nullptr
            && mgr.tabById(t3)->splitGroupId.isEmpty()
            && mgr.tabById(t1)->splitGroupId.isEmpty()
            && !mgr.activeTabIsSplit(),
        "RAV-29: split group dissolves cleanly when 1 pane remains");

    // 8. createSplitWithNewTab + closeTab auto-dissolve & surviving sibling activation
    mgr.activateTab(t1);
    int const splitNewId = mgr.createSplitWithNewTab(t1, QStringLiteral("https://newpane.example.com"));
    check(splitNewId >= 0 && mgr.activeTabId() == splitNewId && mgr.activeTabIsSplit(),
        "RAV-29: createSplitWithNewTab creates, splits, and activates new pane");
    QString const sg2 = mgr.activeSplitGroupId();
    check(mgr.closeTab(splitNewId), "RAV-29: closeTab removes active pane of 2-pane split");
    check(mgr.splitGroupById(sg2) == nullptr
            && mgr.tabById(t1)->splitGroupId.isEmpty()
            && mgr.activeTabId() == t1,
        "RAV-29: closing one pane of a 2-pane split dissolves group and activates surviving pane");

    // 9. setTabEssential & stackTabs cleanly unsplit first; setTabPinned/setTabGroup move whole split group
    QString const sg3 = mgr.splitTabs(t1, t2);
    check(!sg3.isEmpty(), "RAV-29: re-split t1 + t2 for conflict & folder tests");
    QString const folderId = mgr.createGroup(QStringLiteral("Research"), /*isPinned=*/true);
    mgr.setTabGroup(t1, folderId);
    check(mgr.tabById(t1)->groupId == folderId && mgr.tabById(t2)->groupId == folderId
            && mgr.tabById(t1)->isPinned && mgr.tabById(t2)->isPinned,
        "RAV-29: setTabGroup moves entire split group together into folder");

    // Collapsed folder visibility rule (§4.1) on split row
    mgr.setGroupExpanded(folderId, false);
    mgr.activateTab(t2);
    int peekSplitRows = 0;
    for (int i = 0; i < sidebar.rowCount(); ++i) {
        auto const* r = sidebar.rowAt(i);
        if (r && r->kind == QStringLiteral("split") && r->splitGroupId == sg3 && r->isPeek)
            ++peekSplitRows;
    }
    check(peekSplitRows == 1,
        "RAV-29: collapsed folder peeks active split group as a single 'split' row");

    // Promoting a split pane to Essential cleanly unsplits it first
    mgr.setTabEssential(t2, true);
    check(mgr.tabById(t2)->isEssential && mgr.tabById(t2)->splitGroupId.isEmpty()
            && mgr.splitGroupById(sg3) == nullptr && mgr.tabById(t1)->splitGroupId.isEmpty(),
        "RAV-29: setTabEssential(true) cleanly unsplits tab and dissolves 1-pane split group");

    // Stacking a pinned split pane cleanly unsplits it first
    mgr.setTabEssential(t2, false);
    mgr.setTabPinned(t1, true);
    mgr.setTabPinned(t2, true);
    QString const sg4 = mgr.splitTabs(t1, t2);
    check(!sg4.isEmpty(), "RAV-29: pinned split created for stack conflict test");
    QString const st2 = mgr.stackTabs(pinA, t1);
    check(!st2.isEmpty() && mgr.splitGroupById(sg4) == nullptr
            && mgr.tabById(t1)->splitGroupId.isEmpty() && mgr.tabById(t2)->splitGroupId.isEmpty(),
        "RAV-29: stackTabs cleanly unsplits split pane first so Stacks and Splits never conflict");

    // 10. Left-half insertion (insertBefore = true) & detaching from old split when joining another
    QString const sgLeft = mgr.splitTabs(t3, t4, /*insertBefore=*/true);
    check(!sgLeft.isEmpty() && mgr.splitGroupById(sgLeft)->paneTabIds == QVector<int>({ t4, t3 }),
        "RAV-29: splitTabs(target, dragged, insertBefore=true) places dragged tab on the left");

    // 11. SessionStore round-trip persistence + waking deferred sibling panes on activation
    int const bg1 = mgr.createTab(QStringLiteral("https://bg-split-1.example.com"), false);
    int const bg2 = mgr.createTab(QStringLiteral("https://bg-split-2.example.com"), false);
    QString const bgSplit = mgr.splitTabs(bg1, bg2);
    mgr.setSplitPaneRatios(bgSplit, { 0.30, 0.70 });
    // Activate sgLeft so sgLeft is active split and bgSplit is inactive split!
    mgr.activateTab(t4);
    mgr.setSplitPaneRatios(sgLeft, { 0.40, 0.60 });

    QJsonObject const saved = mgr.serializeSessionToJson();
    check(saved.value(QStringLiteral("splitGroups")).toArray().size() == 2,
        "RAV-29: serializeSessionToJson persists all split groups");

    Ravel::TabManager restored;
    restored.setConfigForTesting(&cfg);
    check(restored.restoreSessionFromJson(saved, /*deferAllTabs=*/false),
        "RAV-29: restoreSessionFromJson restores session with split groups");
    check(restored.activeTabIsSplit() && restored.activeSplitGroupId() == sgLeft,
        "RAV-29: restored active tab preserves active split group");
    auto const* restoredActiveSg = restored.splitGroupById(sgLeft);
    check(restoredActiveSg && restoredActiveSg->paneTabIds == QVector<int>({ t4, t3 })
            && std::abs(restoredActiveSg->paneRatios.at(0) - 0.40) < 1e-6
            && std::abs(restoredActiveSg->paneRatios.at(1) - 0.60) < 1e-6,
        "RAV-29: restored active split group preserves exact pane order and ratios");
    check(restored.tabById(t4)->isLoaded && restored.tabById(t3)->isLoaded,
        "RAV-29: ALL panes of restored active split group start loaded (not deferred)");
    check(!restored.tabById(bg1)->isLoaded && !restored.tabById(bg2)->isLoaded,
        "RAV-29: panes of inactive restored split group stay lazily deferred until activated");

    // Activating one pane of the inactive split group wakes ALL sibling panes!
    restored.activateTab(bg1);
    check(restored.tabById(bg1)->isLoaded && restored.tabById(bg2)->isLoaded,
        "RAV-29: activating one pane of a lazy split group wakes ALL sibling panes immediately");
    auto const* restoredBgSg = restored.splitGroupById(bgSplit);
    check(restoredBgSg && std::abs(restoredBgSg->paneRatios.at(0) - 0.30) < 1e-6,
        "RAV-29: inactive split group preserves saved ratios after restore");

    // closeSplitGroup cleans up all panes and keeps workspace alive
    check(restored.closeSplitGroup(bgSplit), "RAV-29: closeSplitGroup succeeds");
    check(restored.splitGroupById(bgSplit) == nullptr
            && restored.tabById(bg1) == nullptr && restored.tabById(bg2) == nullptr
            && restored.rowCount() >= 1 && restored.activeTabId() >= 0,
        "RAV-29: closeSplitGroup removes all panes and preserves active tab invariant");

    // Backward compatibility: v1 JSON without splitGroups + corrupt splitGroups entry ignored gracefully
    QJsonObject v1Legacy = saved;
    v1Legacy.remove(QStringLiteral("splitGroups"));
    Ravel::TabManager legacyMgr;
    legacyMgr.setConfigForTesting(&cfg);
    check(legacyMgr.restoreSessionFromJson(v1Legacy, false) && legacyMgr.splitGroups().isEmpty(),
        "RAV-29: restoreSessionFromJson is backward-compatible with v1 sessions lacking splitGroups");

    QJsonObject corruptSplit = saved;
    QJsonArray sgArr = corruptSplit.value(QStringLiteral("splitGroups")).toArray();
    QJsonObject badEntry;
    badEntry.insert(QStringLiteral("id"), QStringLiteral("split-corrupt"));
    badEntry.insert(QStringLiteral("paneTabIds"), QJsonArray { 88888, 99999 });
    sgArr.append(badEntry);
    corruptSplit.insert(QStringLiteral("splitGroups"), sgArr);
    Ravel::TabManager corruptMgr;
    corruptMgr.setConfigForTesting(&cfg);
    check(corruptMgr.restoreSessionFromJson(corruptSplit, false)
            && corruptMgr.splitGroupById(QStringLiteral("split-corrupt")) == nullptr,
        "RAV-29: restoreSessionFromJson gracefully ignores corrupt/orphaned splitGroups entries");

    // 12. Must-Fix 1 regression: addTabToNewGroup (Ctrl+G) on a split pane moves ALL panes
    //     together into the new pinned folder and survives SessionStore save+restore cleanly!
    {
        Ravel::TabManager grpMgr;
        grpMgr.setConfigForTesting(&cfg);
        int const ga = grpMgr.createTab(QStringLiteral("https://grp-a.example.com"), true);
        int const gb = grpMgr.createTab(QStringLiteral("https://grp-b.example.com"), false);
        QString const gSplit = grpMgr.splitTabs(ga, gb);
        check(!gSplit.isEmpty() && grpMgr.activeTabId() == gb,
            "RAV-29 Must-Fix 1: 2-pane split created before addTabToNewGroup");

        grpMgr.setPinnedCollapsed(true);
        QString const newFolderId = grpMgr.addTabToNewGroup(gb, QStringLiteral("Split Folder"));
        auto const* gSplitEntry = grpMgr.splitGroupById(gSplit);
        check(!newFolderId.isEmpty()
                && !grpMgr.pinnedCollapsed()
                && gSplitEntry != nullptr
                && gSplitEntry->isPinned
                && gSplitEntry->groupId == newFolderId
                && grpMgr.tabById(ga)->isPinned && grpMgr.tabById(ga)->groupId == newFolderId
                && grpMgr.tabById(gb)->isPinned && grpMgr.tabById(gb)->groupId == newFolderId,
            "RAV-29 Must-Fix 1: addTabToNewGroup moves ALL panes of split group into new pinned folder");

        QJsonObject const savedFolder = grpMgr.serializeSessionToJson();
        Ravel::TabManager restoredFolder;
        restoredFolder.setConfigForTesting(&cfg);
        check(restoredFolder.restoreSessionFromJson(savedFolder, false),
            "RAV-29 Must-Fix 1: session with grouped split restores cleanly");
        auto const* rSg = restoredFolder.splitGroupById(gSplit);
        check(rSg != nullptr
                && rSg->isPinned
                && rSg->groupId == newFolderId
                && restoredFolder.tabById(ga)->isPinned && restoredFolder.tabById(ga)->groupId == newFolderId
                && restoredFolder.tabById(gb)->isPinned && restoredFolder.tabById(gb)->groupId == newFolderId
                && restoredFolder.todayCount() == 0,
            "RAV-29 Must-Fix 1: grouped split survives SessionStore round-trip with all panes inside folder and zero stray Today siblings");
    }

    // 13. Polish 1 regression: splitTabs with insertBefore on a 2-pane split keeps tab-list order [d, a, b]
    {
        Ravel::TabManager orderMgr;
        orderMgr.setConfigForTesting(&cfg);
        int const oa = orderMgr.createTab(QStringLiteral("https://oa.example.com"), true);
        int const ob = orderMgr.createTab(QStringLiteral("https://ob.example.com"), false);
        int const od = orderMgr.createTab(QStringLiteral("https://od.example.com"), false);
        QString const oSg = orderMgr.splitTabs(oa, ob);
        check(!oSg.isEmpty(), "RAV-29 Polish 1: 2-pane split [a, b] created");
        check(orderMgr.splitTabs(oa, od, /*insertBefore=*/true) == oSg,
            "RAV-29 Polish 1: insertBefore prepends 3rd pane d into [a, b]");
        auto const* sg = orderMgr.splitGroupById(oSg);
        check(sg != nullptr
                && sg->paneTabIds == QVector<int>({ od, oa, ob })
                && orderMgr.indexOfTab(od) < orderMgr.indexOfTab(oa)
                && orderMgr.indexOfTab(oa) < orderMgr.indexOfTab(ob),
            "RAV-29 Polish 1: tab-list order matches pane order [d, a, b]");
    }

    // 14. Polish 2 & 3 regressions: activeTabStateChanged on Essential/Stack unsplit & lightweight splitRatiosChanged during divider drag
    {
        Ravel::TabManager sigMgr;
        sigMgr.setConfigForTesting(&cfg);
        int const sa = sigMgr.createTab(QStringLiteral("https://sa.example.com"), true);
        int const sb = sigMgr.createTab(QStringLiteral("https://sb.example.com"), false);
        int const sc = sigMgr.createTab(QStringLiteral("https://sc.example.com"), false);
        QString const sSg = sigMgr.splitTabs(sa, sb);

        // Polish 3: live drag setSplitPaneRatios(..., false) emits splitRatiosChanged & activeSplitPanesChanged WITHOUT structureChanged!
        int structureHits = 0;
        int ratioHits = 0;
        int panesHits = 0;
        QObject::connect(&sigMgr, &Ravel::TabManager::structureChanged, &sigMgr, [&]() { ++structureHits; });
        QObject::connect(&sigMgr, &Ravel::TabManager::splitRatiosChanged, &sigMgr, [&]() { ++ratioHits; });
        QObject::connect(&sigMgr, &Ravel::TabManager::activeSplitPanesChanged, &sigMgr, [&]() { ++panesHits; });
        check(sigMgr.setSplitPaneRatios(sSg, { 0.35, 0.65 }, /*commitSession=*/false),
            "RAV-29 Polish 3: live divider ratio drag updates ratios");
        check(ratioHits == 1 && panesHits == 1 && structureHits == 0,
            "RAV-29 Polish 3: live divider drag emits splitRatiosChanged + activeSplitPanesChanged with 0 structureChanged rebuilds");

        // Polish 2: setTabEssential on active split pane emits activeTabStateChanged immediately
        int activeStateHits = 0;
        QObject::connect(&sigMgr, &Ravel::TabManager::activeTabStateChanged, &sigMgr, [&]() { ++activeStateHits; });
        sigMgr.activateTab(sb);
        activeStateHits = 0;
        sigMgr.setTabEssential(sb, true);
        check(activeStateHits > 0 && !sigMgr.activeTabIsSplit(),
            "RAV-29 Polish 2: setTabEssential on active split pane emits activeTabStateChanged and clears activeTabIsSplit");

        // Polish 2: stackTabs pulling active pinned split pane out emits activeTabStateChanged immediately
        sigMgr.setTabPinned(sa, true);
        sigMgr.setTabPinned(sc, true);
        int const sd = sigMgr.createTab(QStringLiteral("https://sd.example.com"), false);
        sigMgr.setTabPinned(sd, true);
        QString const pinSg = sigMgr.splitTabs(sa, sc);
        check(!pinSg.isEmpty() && sigMgr.activeTabId() == sc && sigMgr.activeTabIsSplit(),
            "RAV-29 Polish 2: pinned split active before stackTabs");
        activeStateHits = 0;
        QString const stRes = sigMgr.stackTabs(sd, sc);
        check(!stRes.isEmpty() && activeStateHits > 0 && !sigMgr.activeTabIsSplit(),
            "RAV-29 Polish 2: stackTabs pulling active split pane emits activeTabStateChanged and clears activeTabIsSplit");
    }
}

void test_tab_unloading_and_session_persistence()
{
    Ravel::TabManager mgr;
    Ravel::SidebarListModel listModel;
    listModel.setTabManager(&mgr);

    int const t1 = mgr.createTab(QStringLiteral("https://alpha.example.com"), true);
    int const t2 = mgr.createTab(QStringLiteral("https://beta.example.com"), false);
    int const t3 = mgr.createTab(QStringLiteral("https://gamma.example.com"), false);

    Ravel::RavelWebViewItem view1;
    Ravel::RavelWebViewItem view2;
    Ravel::RavelWebViewItem view3;
    mgr.attachWebView(t1, &view1);
    mgr.attachWebView(t2, &view2);
    mgr.attachWebView(t3, &view3);
    mgr.activateTab(t3);
    mgr.activateTab(t1);

    check(!mgr.isTabUnloaded(t1) && !mgr.isTabUnloaded(t2) && !mgr.isTabUnloaded(t3) && mgr.activeIsLoaded(),
        "RAV-32: newly created tabs start loaded");

    // 1. Unload background tab t2 -> stays in list, metadata intact, WebView deferred, active stays t1
    check(mgr.unloadTab(t2)
            && mgr.isTabUnloaded(t2)
            && !mgr.tabById(t2)->isLoaded
            && view2.deferredLoad()
            && !view2.hasLivePageView()
            && mgr.activeTabId() == t1
            && mgr.tabById(t2)->url == QStringLiteral("https://beta.example.com"),
        "RAV-32: unloadTab on background tab unloads WebView cleanly without changing active tab");
    check(!mgr.unloadTab(t2),
        "RAV-32: calling unloadTab twice on an already-unloaded tab returns false");

    // SidebarListModel reflects isLoaded == false on unloaded tab
    int const row2 = listModel.rowIndexForTab(t2);
    check(row2 >= 0 && !listModel.data(listModel.index(row2, 0), Ravel::SidebarListModel::IsLoadedRole).toBool(),
        "RAV-32: SidebarListModel projects isLoaded=false for unloaded tab");

    // 2. Unload active tab t1 -> switches focus cleanly to nearest loaded sibling (t3)
    check(mgr.unloadTab(t1)
            && mgr.isTabUnloaded(t1)
            && view1.deferredLoad()
            && mgr.activeTabId() == t3
            && !mgr.isTabUnloaded(t3),
        "RAV-32: unloadTab on active tab switches focus to nearest loaded sibling without waking unloaded tabs");

    // 3. Clicking / activating unloaded tab t2 wakes it immediately
    check(mgr.activateTab(t2)
            && mgr.activeTabId() == t2
            && !mgr.isTabUnloaded(t2)
            && !view2.deferredLoad()
            && mgr.activeIsLoaded(),
        "RAV-32: activating an unloaded tab wakes it immediately");

    // 4. Unload individual pane in a Split View (t2 + t3) -> unloaded pane stays asleep while sibling stays active
    QString const sgId = mgr.splitTabs(t2, t3);
    check(!sgId.isEmpty() && mgr.activeTabId() == t3 && mgr.activeTabIsSplit(),
        "RAV-32: split group active before pane unload");
    check(mgr.unloadTab(t3)
            && mgr.isTabUnloaded(t3)
            && mgr.activeTabId() == t2
            && !mgr.isTabUnloaded(t2),
        "RAV-32: unloading active split pane switches focus to loaded sibling pane without waking unloaded pane");

    // 5. Session persistence preserves unloaded state cleanly AND two consecutive save+restore
    //    rounds never turn lazily-deferred background split panes into explicitlyUnloaded tabs (Must-Fix 1).
    QJsonObject const saved = mgr.serializeSessionToJson();
    Ravel::TabManager restored;
    check(restored.restoreSessionFromJson(saved, false),
        "RAV-32: session with unloaded tabs restores cleanly");
    check(restored.activeTabId() == t2 && !restored.isTabUnloaded(t2) && restored.isTabUnloaded(t3) && restored.isTabUnloaded(t1),
        "RAV-32: restored session keeps unloaded split pane and unloaded background tabs sleeping");

    // Two-round save/restore test with a background split group (sB, sC) + explicitly unloaded tab (sExplicit):
    {
        Ravel::TabManager twoRoundSrc;
        int const sActive = twoRoundSrc.createTab(QStringLiteral("https://active.example.com"), true);
        int const sB = twoRoundSrc.createTab(QStringLiteral("https://split-b.example.com"), false);
        int const sC = twoRoundSrc.createTab(QStringLiteral("https://split-c.example.com"), false);
        int const sExplicit = twoRoundSrc.createTab(QStringLiteral("https://explicit.example.com"), false);
        QString const bgSplit = twoRoundSrc.splitTabs(sB, sC);
        twoRoundSrc.activateTab(sActive);
        twoRoundSrc.unloadTab(sExplicit);
        check(!bgSplit.isEmpty() && twoRoundSrc.activeTabId() == sActive && twoRoundSrc.isTabUnloaded(sExplicit),
            "RAV-32 Must-Fix 1: background split group and explicitly unloaded tab ready before round 1");

        // Round 1: restore while sActive is active -> sB and sC are lazily deferred (NOT explicitly unloaded)
        QJsonObject const round1Json = twoRoundSrc.serializeSessionToJson();
        Ravel::TabManager r1;
        check(r1.restoreSessionFromJson(round1Json, false)
                && r1.activeTabId() == sActive
                && r1.isTabUnloaded(sB)
                && r1.isTabUnloaded(sC)
                && r1.isTabUnloaded(sExplicit),
            "RAV-32 Must-Fix 1: round 1 restores background split panes lazily deferred");

        // Round 2: save r1 WITHOUT activating (sB, sC) and restore into r2!
        QJsonObject const round2Json = r1.serializeSessionToJson();
        Ravel::TabManager r2;
        check(r2.restoreSessionFromJson(round2Json, false),
            "RAV-32 Must-Fix 1: round 2 restores cleanly");

        // Activating sB in r2 MUST wake BOTH sB AND its lazily-deferred sibling sC!
        r2.activateTab(sB);
        check(!r2.isTabUnloaded(sB) && !r2.isTabUnloaded(sC) && r2.isTabUnloaded(sExplicit),
            "RAV-32 Must-Fix 1: after two consecutive save/restore rounds, lazily-deferred split sibling wakes cleanly while explicitly unloaded tab stays asleep");

        // Explicitly unloaded tab also stays unloaded across round 2 even if it was the active sole pane or split sibling
        r2.unloadTab(sC);
        QJsonObject const round3Json = r2.serializeSessionToJson();
        Ravel::TabManager r3;
        check(r3.restoreSessionFromJson(round3Json, false)
                && !r3.isTabUnloaded(sB)
                && r3.isTabUnloaded(sC),
            "RAV-32 Must-Fix 1: explicitly unloaded split sibling stays unloaded across restart");
    }

    // 6. Sole loaded tab in workspace -> unloading keeps it selected as unloaded safely, then wakes on click
    Ravel::TabManager soloMgr;
    int const solo = soloMgr.createTab(QStringLiteral("https://solo.example.com"), true);
    Ravel::RavelWebViewItem soloView;
    soloMgr.attachWebView(solo, &soloView);
    check(soloMgr.unloadTab(solo)
            && soloMgr.activeTabId() == solo
            && soloMgr.isTabUnloaded(solo)
            && !soloMgr.activeIsLoaded()
            && soloView.deferredLoad(),
        "RAV-32: unloading sole tab in workspace enters safe unloaded state without crashing");
    check(soloMgr.activateTab(solo)
            && !soloMgr.isTabUnloaded(solo)
            && soloMgr.activeIsLoaded()
            && !soloView.deferredLoad(),
        "RAV-32: clicking unloaded sole tab wakes it cleanly");
}

struct ProbeReq {
    int tabId { -1 };
    quint64 seq { 0 };
    std::function<void(QString const&)> cb;
};

void captureProbes(Ravel::MediaController& media, QVector<ProbeReq>& probes)
{
    media.setProbeTransportForTesting([&probes](int tabId, quint64 seq, std::function<void(QString const&)> cb) {
        probes.append(ProbeReq { tabId, seq, std::move(cb) });
    });
}

template<typename Reply>
void drainProbes(QVector<ProbeReq>& probes, Reply reply)
{
    while (!probes.isEmpty()) {
        auto p = probes.takeFirst();
        p.cb(reply(p.seq));
    }
}

QJsonObject videoProbe(quint64 seq, bool playing, bool muted, double volume, double pos, double dur, QString const& title)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("__ravelMediaProbe"), static_cast<double>(seq));
    obj.insert(QStringLiteral("found"), true);
    obj.insert(QStringLiteral("isPlaying"), playing);
    obj.insert(QStringLiteral("isMuted"), muted);
    obj.insert(QStringLiteral("volume"), volume);
    obj.insert(QStringLiteral("positionSec"), pos);
    obj.insert(QStringLiteral("durationSec"), dur);
    obj.insert(QStringLiteral("hasVideo"), true);
    obj.insert(QStringLiteral("canSeek"), dur > 0.0);
    obj.insert(QStringLiteral("videoWidth"), 1280);
    obj.insert(QStringLiteral("videoHeight"), 720);
    obj.insert(QStringLiteral("title"), title);
    return obj;
}

QString playerProbeJson(quint64 seq, bool playing, bool muted, double volume, double pos, double dur,
    QString const& title, bool userPaused = false, bool ended = false)
{
    auto obj = videoProbe(seq, playing, muted, volume, pos, dur, title);
    obj.insert(QStringLiteral("userPaused"), userPaused);
    obj.insert(QStringLiteral("ended"), ended);
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

void test_artwork_lifetime()
{
    Ravel::RavelConfig config(false);
    config.setMediaHideWhenWatching(false);
    Ravel::TabManager tabs;
    tabs.setConfigForTesting(&config);
    tabs.createTab(QStringLiteral("https://home.example/"));
    auto const tab = tabs.createTab(QStringLiteral("https://music.example/a"), false);
    QVector<ProbeReq> requests;
    Ravel::MediaController media;
    media.setConfigForTesting(&config);
    media.setTabManager(&tabs);
    captureProbes(media, requests);
    auto const reply = [](quint64 seq) {
        auto result = videoProbe(seq, true, false, 1.0, 42.0, 600.0, QStringLiteral("Track"));
        result.insert(QStringLiteral("artworkUrl"), testPng);
        return QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
    };
    media.simulateAudioPlayStateForTesting(tab, true);
    drainProbes(requests, reply);
    media.advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
    media.runHoldTickForTesting();
    check(media.artworkUrl() == testPng, "RAV-508 shared playback accepts inline artwork");
    media.probeTabNow(tab);
    tabs.setTabUrlForTesting(tab, QStringLiteral("https://music.example/b"));
    bool const cleared = media.artworkUrl().isEmpty() && !requests.isEmpty();
    drainProbes(requests, reply);
    check(cleared && media.artworkUrl().isEmpty(), "RAV-508 navigation clears art and discards the previous page's reply");
    media.probeTabNow(tab);
    drainProbes(requests, reply);
    bool const refreshed = media.artworkUrl() == testPng;
    media.probeTabNow(tab);
    tabs.closeTab(tab);
    drainProbes(requests, reply);
    check(refreshed && media.artworkUrl().isEmpty(), "RAV-508 closing the tab revokes art including queued replies");
}

void test_media_controller_mpris_and_pip_geometry()
{
    // 1. PipGeometryStore: defaults, clamping, disabled-persistence safety, and atomic 0700/0600 round-trip
    {
        QTemporaryDir tempDir;
        QString const geomPath = tempDir.filePath(QStringLiteral("state/ravel/pip-geometry.json"));

        Ravel::PipGeometryStore disabledStore;
        disabledStore.setGeometryPathForTesting(geomPath);
        check(!disabledStore.persistenceEnabled()
                && disabledStore.width() == 420
                && disabledStore.height() == 236
                && !disabledStore.userPositioned(),
            "RAV-30: PipGeometryStore starts with 420x236 default and persistence disabled");
        disabledStore.recordGeometry(120, 80, 2400, 100, true);
        check(disabledStore.width() == 1600
                && disabledStore.height() == 158
                && disabledStore.x() == 120
                && disabledStore.y() == 80
                && disabledStore.userPositioned(),
            "RAV-30: PipGeometryStore clamps geometry to [280..1600] x [158..900]");
        check(!QFile::exists(geomPath),
            "RAV-30: PipGeometryStore does not auto-write to disk when persistenceEnabled == false");

        // Wayland xdg-shell reports (0, 0) for top-level window coords: verify size saves cleanly without clobbering userPositioned!
        Ravel::PipGeometryStore waylandStore;
        waylandStore.recordGeometry(0, 0, 760, 428, true);
        check(waylandStore.width() == 760
                && waylandStore.height() == 428
                && !waylandStore.userPositioned(),
            "RAV-30: PipGeometryStore records resized width/height cleanly when Wayland reports (0, 0)");

        Ravel::PipGeometryStore writer;
        writer.setGeometryPathForTesting(geomPath);
        writer.setPersistenceEnabled(true);
        writer.recordGeometry(640, 380, 520, 292, true);
        check(writer.saveNow() && QFile::exists(geomPath),
            "RAV-30: PipGeometryStore saves pip-geometry.json atomically with private permissions");

        QFileInfo const fileInfo(geomPath);
        QFile::Permissions const filePerms = fileInfo.permissions();
        QFile::Permissions const dirPerms = QFileInfo(fileInfo.absolutePath()).permissions();
        check((filePerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                && (filePerms & QFileDevice::ReadOwner) != 0
                && (filePerms & QFileDevice::WriteOwner) != 0,
            "RAV-30: pip-geometry.json enforces 0600 owner-only permissions");
        check((dirPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                           | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0,
            "RAV-30: pip-geometry.json state directory enforces 0700 owner-only permissions");

        Ravel::PipGeometryStore reader;
        reader.setGeometryPathForTesting(geomPath);
        reader.setPersistenceEnabled(true);
        check(reader.load()
                && reader.width() == 520
                && reader.height() == 292
                && reader.x() == 640
                && reader.y() == 380
                && reader.userPositioned(),
            "RAV-30: PipGeometryStore restores saved width, height, x, y, and userPositioned cleanly");
    }

    // 2. MediaController: multi-tab priority, transport controls, duration formatting, thumbnail resolution, and Auto-PiP lifecycle
    {
        check(Ravel::MediaController::formatDuration(0.0) == QStringLiteral("0:00")
                && Ravel::MediaController::formatDuration(84.0) == QStringLiteral("1:24")
                && Ravel::MediaController::formatDuration(3909.0) == QStringLiteral("1:05:09")
                && Ravel::MediaController::formatDuration(-5.0) == QStringLiteral("0:00"),
            "RAV-30: MediaController::formatDuration formats mm:ss and h:mm:ss cleanly");

        // Video identity may be used for resume, but never as a remote artwork fallback.
        check(Ravel::MediaController::youtubeVideoIdForUrl(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=42s")) == QStringLiteral("dQw4w9WgXcQ")
                && Ravel::MediaController::youtubeVideoIdForUrl(QStringLiteral("https://youtu.be/dQw4w9WgXcQ?si=abc")) == QStringLiteral("dQw4w9WgXcQ")
                && Ravel::MediaController::youtubeVideoIdForUrl(QStringLiteral("https://www.youtube.com/shorts/dQw4w9WgXcQ")) == QStringLiteral("dQw4w9WgXcQ")
                && Ravel::MediaController::youtubeThumbnailUrlForUrl(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"))
                    == QStringLiteral("https://i.ytimg.com/vi/dQw4w9WgXcQ/mqdefault.jpg")
                && Ravel::MediaController::normalizeArtworkUrl({}, QStringLiteral("https://youtu.be/dQw4w9WgXcQ")).isEmpty()
                && Ravel::MediaController::normalizeArtworkUrl(testPng, {}) == testPng,
            "RAV-508: video identity does not enable remote thumbnails, bounded PNGs work");

        Ravel::RavelConfig cfg(false);
        // RAV-62: these RAV-30 checks watch the player while the media tab is on screen.
        cfg.setMediaHideWhenWatching(false);
        Ravel::TabManager tabMgr;
        tabMgr.setConfigForTesting(&cfg);

        int const tabVideo = tabMgr.createTab(QStringLiteral("https://video.example.com/watch"), true);
        int const tabAudio = tabMgr.createTab(QStringLiteral("https://music.example.com/track"), false);
        int const tabDocs = tabMgr.createTab(QStringLiteral("https://docs.example.com/guide"), false);

        Ravel::MediaController media;
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabMgr);

        check(!media.hasMedia() && !media.visibleInTray() && !media.pipActive(),
            "RAV-30: MediaController starts idle with no media and no PiP");

        media.setMediaStateForTesting(tabVideo, {
            { QStringLiteral("title"), QStringLiteral("Linux Wayland Deep Dive") },
            { QStringLiteral("artist"), QStringLiteral("Ravel Channel") },
            { QStringLiteral("artworkUrl"), QStringLiteral("https://cdn.example.com/thumb.png") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("videoWidth"), 1920 },
            { QStringLiteral("videoHeight"), 1080 },
            { QStringLiteral("positionSec"), 45.0 },
            { QStringLiteral("durationSec"), 300.0 },
            { QStringLiteral("volume"), 0.8 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        check(media.hasMedia() && media.visibleInTray()
                && media.mediaTabId() == tabVideo
                && media.title() == QStringLiteral("Linux Wayland Deep Dive")
                && media.artist() == QStringLiteral("Ravel Channel")
                && media.isPlaying()
                && media.hasVideo()
                && media.canSeek(),
            "RAV-30: MediaController tracks active playing video tab metadata and state");

        media.setMediaStateForTesting(tabAudio, {
            { QStringLiteral("title"), QStringLiteral("Ambient Track") },
            { QStringLiteral("artist"), QStringLiteral("Synth Artist") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), false },
            { QStringLiteral("positionSec"), 20.0 },
            { QStringLiteral("durationSec"), 180.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        check(media.mediaTabId() == tabAudio && media.title() == QStringLiteral("Ambient Track"),
            "RAV-30: newly playing audio tab takes primary focus in MediaController");

        media.pause();
        // RAV-62: the paused card keeps the front through the 300 ms pause hold (a seek or a track
        // change never reorders), then hands it to what still plays.
        bool const heldFront = media.mediaTabId() == tabAudio;
        media.advanceClockForTesting(Ravel::MediaController::kPauseHoldMs + 50);
        media.runHoldTickForTesting();
        check(heldFront && media.mediaTabId() == tabVideo && media.isPlaying(),
            "RAV-30: pausing secondary tab falls back to still-playing video tab");

        double lastSeekPos = -1.0;
        bool raised = false;
        QObject::connect(&media, &Ravel::MediaController::seeked, [&](double pos) { lastSeekPos = pos; });
        QObject::connect(&media, &Ravel::MediaController::raiseWindowRequested, [&]() { raised = true; });
        media.seekBy(15.0);
        check(std::abs(media.positionSec() - 60.0) < 0.01 && std::abs(lastSeekPos - 60.0) < 0.01,
            "RAV-30: seekBy(+15s) updates position and emits seeked signal");
        media.seekBy(-15.0);
        check(std::abs(media.positionSec() - 45.0) < 0.01,
            "RAV-30: seekBy(-15s) updates position cleanly");
        media.toggleMute();
        check(media.isMuted() && tabMgr.tabById(tabVideo)->isMuted,
            "RAV-30: toggleMute syncs both MediaController and TabManager");
        media.setVolume(0.65);
        check(!media.isMuted() && std::abs(media.volume() - 0.65) < 0.001,
            "RAV-30: setVolume > 0 updates volume and unmutes cleanly");

        // Auto-PiP lifecycle
        tabMgr.activateTab(tabVideo);
        check(!media.pipActive(), "RAV-30: PiP stays closed while viewing the playing video tab");
        tabMgr.activateTab(tabDocs);
        check(media.pipActive() && media.pipTabId() == tabVideo,
            "RAV-30: switching away from actively playing video tab triggers Auto-PiP");

        media.focusMediaTab();
        check(raised && tabMgr.activeTabId() == tabVideo && !media.pipActive(),
            "RAV-30: returning to video tab closes Auto-PiP and raises window");

        tabMgr.activateTab(tabDocs);
        check(media.pipActive() && media.pipTabId() == tabVideo,
            "RAV-30: Auto-PiP triggers again after having returned to video tab");
        media.dismissPipManually();
        check(!media.pipActive(), "RAV-30: dismissPipManually closes PiP immediately");
        tabMgr.activateTab(tabAudio);
        check(!media.pipActive(), "RAV-30: Auto-PiP stays suppressed after manual dismiss");
        tabMgr.activateTab(tabVideo);
        tabMgr.activateTab(tabDocs);
        check(media.pipActive() && media.pipTabId() == tabVideo,
            "RAV-30: visiting the video tab re-arms Auto-PiP for subsequent tab switches");

        tabMgr.unloadTab(tabVideo);
        check(!media.pipActive() && media.pipTabId() == -1,
            "RAV-30: unloading the PiP tab immediately closes PiP and clears its media state");

        // Split View guard
        int const splitVid = tabMgr.createTab(QStringLiteral("https://video.example.com/split"), true);
        int const splitSide = tabMgr.createSplitWithNewTab(splitVid, QStringLiteral("https://notes.example.com"));
        tabMgr.activateTab(splitVid);
        media.setMediaStateForTesting(splitVid, {
            { QStringLiteral("title"), QStringLiteral("Split Video") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("durationSec"), 120.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        tabMgr.activateTab(splitSide);
        check(!media.pipActive(),
            "RAV-30: switching focus between panes in the same Split View does not trigger Auto-PiP");

        // [media] auto_pip = false disables Auto-PiP while manual togglePip() still works
        cfg.setMediaAutoPip(false);
        tabMgr.activateTab(splitVid);
        tabMgr.activateTab(tabDocs);
        check(!media.pipActive(), "RAV-30: [media] auto_pip = false suppresses Auto-PiP on tab switch");
        check(media.togglePip() && media.pipActive() && media.pipTabId() == splitVid,
            "RAV-30: manual togglePip() opens PiP even when auto_pip is false");
        tabMgr.closeTab(splitVid);
        check(!media.pipActive(), "RAV-30: closing PiP tab exits PiP cleanly");

        // Paused mini player stays visible until dismissed, then reappears on resume.
        media.setMediaStateForTesting(tabAudio, {
            { QStringLiteral("title"), QStringLiteral("Paused Track") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("durationSec"), 120.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        media.setMediaStateForTesting(tabAudio, {
            { QStringLiteral("title"), QStringLiteral("Paused Track") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("durationSec"), 120.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        check(media.hasMedia() && media.visibleInTray() && !media.isPlaying(),
            "RAV-30: paused media tab stays visible in Mini Media Player");
        media.dismissMiniPlayer();
        check(media.hasMedia() && !media.visibleInTray(),
            "RAV-30: dismissMiniPlayer hides paused mini player until playback resumes");
        media.play();
        check(media.visibleInTray() && media.isPlaying(),
            "RAV-30: resuming playback restores Mini Media Player visibility");
        cfg.setMediaMiniPlayer(false);
        check(!media.visibleInTray(),
            "RAV-30: [media] mini_player = false hides Mini Media Player card");
    }

    // 2b. RAV-30: First-switch Essential tab Auto-PiP deferred-confirm probe & race cancellation
    {
        Ravel::RavelConfig cfg(false);
        cfg.setMediaAutoPip(true);
        Ravel::TabManager tabMgr;
        tabMgr.setConfigForTesting(&cfg);

        int const essentialYt = tabMgr.createTab(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"), true);
        tabMgr.setTabEssential(essentialYt, true);
        int const essentialMusic = tabMgr.createTab(QStringLiteral("https://music.example.com/radio"), false);
        tabMgr.setTabEssential(essentialMusic, true);
        int const todayDocs = tabMgr.createTab(QStringLiteral("https://docs.example.com/guide"), false);
        tabMgr.activateTab(essentialYt);

        QVector<ProbeReq> pendingProbes;

        Ravel::MediaController media;
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabMgr);
        captureProbes(media, pendingProbes);

        auto makeProbeJson = [](quint64 seq, bool found, bool playing, bool hasVideo, QString const& title) {
            auto obj = videoProbe(seq, playing, false, 1.0, 12.0, 240.0, title);
            obj.insert(QStringLiteral("found"), found);
            obj.insert(QStringLiteral("isLiveStream"), false);
            obj.insert(QStringLiteral("hasVideo"), hasVideo);
            obj.insert(QStringLiteral("videoWidth"), hasVideo ? 1280 : 0);
            obj.insert(QStringLiteral("videoHeight"), hasVideo ? 720 : 0);
            obj.insert(QStringLiteral("artist"), QStringLiteral("Essential Channel"));
            return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        };

        // (a) Audio starts on Essential YouTube tab -> urgent probe fires immediately ->
        //     user switches away BEFORE that first probe returns -> probe confirms video ->
        //     Auto-PiP opens on the VERY FIRST switch!
        media.simulateAudioPlayStateForTesting(essentialYt, true);
        bool const urgentProbeFired = pendingProbes.size() == 1 && pendingProbes.first().tabId == essentialYt;
        tabMgr.activateTab(todayDocs);
        bool const armedOnFirstSwitch = !media.pipActive()
            && media.hasPendingAutoPipForTesting()
            && media.pendingAutoPipTabIdForTesting() == essentialYt;
        // Complete the first in-flight probe with confirmed playing video:
        auto firstProbe = pendingProbes.takeFirst();
        firstProbe.cb(makeProbeJson(firstProbe.seq, true, true, true, QStringLiteral("Essential YT Video")));
        check(urgentProbeFired && armedOnFirstSwitch
                && media.pipActive()
                && media.pipTabId() == essentialYt
                && !media.hasPendingAutoPipForTesting()
                && media.pipTitle() == QStringLiteral("Essential YT Video"),
            "RAV-30: switching away from playing Essential YouTube tab before first probe returns triggers Auto-PiP on the VERY FIRST switch");

        // (b) Race guard: user switches BACK to Essential YouTube tab before deferred probe returns ->
        //     when the probe arrives, Auto-PiP MUST NOT open!
        media.exitPip(false);
        media.clearMediaStateForTesting();
        pendingProbes.clear();
        tabMgr.activateTab(essentialYt);
        media.simulateAudioPlayStateForTesting(essentialYt, true);
        tabMgr.activateTab(todayDocs);
        bool const armedBeforeReturn = media.hasPendingAutoPipForTesting()
            && media.pendingAutoPipTabIdForTesting() == essentialYt;
        // User immediately switches BACK before probe returns:
        tabMgr.activateTab(essentialYt);
        bool const cancelledOnReturn = !media.hasPendingAutoPipForTesting();
        drainProbes(pendingProbes, [&](quint64 seq) {
            return makeProbeJson(seq, true, true, true, QStringLiteral("Essential YT Video"));
        });
        check(armedBeforeReturn && cancelledOnReturn && !media.pipActive(),
            "RAV-30: switching back to Essential tab before deferred probe completes cancels Auto-PiP cleanly");

        // (c) Race guard: stale probe returns found=false while urgent reprobe was queued on leave ->
        //     follow-up probe immediately runs and confirms video -> Auto-PiP pops on first switch!
        media.clearMediaStateForTesting();
        pendingProbes.clear();
        tabMgr.activateTab(essentialYt);
        media.simulateAudioPlayStateForTesting(essentialYt, true);
        tabMgr.activateTab(todayDocs);
        auto staleProbe = pendingProbes.takeFirst();
        staleProbe.cb(makeProbeJson(staleProbe.seq, false, false, false, QString()));
        bool const followUpQueued = pendingProbes.size() == 1
            && pendingProbes.first().tabId == essentialYt
            && media.hasPendingAutoPipForTesting();
        auto followUp = pendingProbes.takeFirst();
        followUp.cb(makeProbeJson(followUp.seq, true, true, true, QStringLiteral("Essential YT Retry")));
        check(followUpQueued && media.pipActive() && media.pipTabId() == essentialYt,
            "RAV-30: stale pre-video probe followed by urgent leave reprobe still opens Essential Auto-PiP on first switch");

        // (d) Audio-only Essential tab (no video) must NOT open Auto-PiP when deferred probe completes
        media.exitPip(false);
        media.clearMediaStateForTesting();
        pendingProbes.clear();
        tabMgr.activateTab(essentialMusic);
        media.simulateAudioPlayStateForTesting(essentialMusic, true);
        tabMgr.activateTab(todayDocs);
        drainProbes(pendingProbes, [&](quint64 seq) {
            return makeProbeJson(seq, true, true, false, QStringLiteral("Radio Stream"));
        });
        media.advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
        media.runHoldTickForTesting();
        check(!media.pipActive() && !media.hasPendingAutoPipForTesting() && media.hasMedia(),
            "RAV-30: audio-only Essential tab does not trigger Auto-PiP when deferred probe returns hasVideo=false");

        // (e) Unloading Essential tab before deferred probe returns cancels Auto-PiP cleanly
        media.clearMediaStateForTesting();
        pendingProbes.clear();
        tabMgr.activateTab(essentialYt);
        media.simulateAudioPlayStateForTesting(essentialYt, true);
        tabMgr.activateTab(todayDocs);
        tabMgr.unloadTab(essentialYt);
        bool const cancelledOnUnload = !media.hasPendingAutoPipForTesting();
        drainProbes(pendingProbes, [&](quint64 seq) {
            return makeProbeJson(seq, true, true, true, QStringLiteral("Unloaded YT"));
        });
        check(cancelledOnUnload && !media.pipActive(),
            "RAV-30: unloading Essential tab before deferred probe completes cancels Auto-PiP cleanly");

        media.setProbeTransportForTesting({});
    }

    // 2c. RAV-30: Auto-PiP & Mini Media Player ad/muted/tiny/short-loop/disablePiP exclusions + positive cases
    {
        Ravel::RavelConfig cfg(false);
        cfg.setMediaAutoPip(true);
        cfg.setMediaMiniPlayer(true);
        // RAV-62: these RAV-30 checks watch the player while the media tab is on screen.
        cfg.setMediaHideWhenWatching(false);
        Ravel::TabManager tabMgr;
        tabMgr.setConfigForTesting(&cfg);

        int const tabDiscord = tabMgr.createTab(QStringLiteral("https://discord.com/channels/@me"), true);
        int const tabVideo = tabMgr.createTab(QStringLiteral("https://video.example.com/watch"), false);
        int const tabOther = tabMgr.createTab(QStringLiteral("https://docs.example.com/notes"), false);

        Ravel::MediaController media;
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabMgr);

        // Negatives 1–6: switching away from these videos must not start Auto-PiP.
        auto checkNoAutoPip = [&](int tab, QString const& title, QVariantMap const& overrides, char const* label, bool muteTab = false) {
            media.clearMediaStateForTesting();
            tabMgr.activateTab(tab);
            QVariantMap state {
                { QStringLiteral("title"), title },
                { QStringLiteral("isPlaying"), true },
                { QStringLiteral("hasVideo"), true },
                { QStringLiteral("videoWidth"), 640 },
                { QStringLiteral("videoHeight"), 360 },
                { QStringLiteral("durationSec"), 45.0 },
            };
            state.insert(overrides);
            media.setMediaStateForTesting(tab, state);
            if (muteTab)
                tabMgr.setTabMuted(tab, true);
            tabMgr.activateTab(tabOther);
            check(!media.pipActive(), label);
            if (muteTab)
                tabMgr.setTabMuted(tab, false);
        };
        checkNoAutoPip(tabDiscord, QStringLiteral("Discord Nitro Ad"),
            { { QStringLiteral("isMuted"), true } },
            "RAV-30: playing muted video must not trigger Auto-PiP on tab switch");
        checkNoAutoPip(tabDiscord, QStringLiteral("Silent Promo"),
            { { QStringLiteral("isMuted"), false }, { QStringLiteral("volume"), 0.0 } },
            "RAV-30: zero-volume video must not trigger Auto-PiP on tab switch");
        checkNoAutoPip(tabDiscord, QStringLiteral("Tiny Banner Ad"),
            { { QStringLiteral("isMuted"), false }, { QStringLiteral("volume"), 1.0 },
                { QStringLiteral("videoWidth"), 200 }, { QStringLiteral("videoHeight"), 120 } },
            "RAV-30: small 200x120 unmuted ad video must not trigger Auto-PiP on tab switch");
        checkNoAutoPip(tabDiscord, QStringLiteral("Looping Sticker Ad"),
            { { QStringLiteral("durationSec"), 8.0 }, { QStringLiteral("loop"), true } },
            "RAV-30: short 8s looping video must not trigger Auto-PiP on tab switch");
        checkNoAutoPip(tabDiscord, QStringLiteral("Opt-out Video"),
            { { QStringLiteral("durationSec"), 120.0 }, { QStringLiteral("disablePictureInPicture"), true } },
            "RAV-30: disablePictureInPicture video must not trigger Auto-PiP on tab switch");
        checkNoAutoPip(tabVideo, QStringLiteral("User-Muted Video"),
            { { QStringLiteral("durationSec"), 180.0 } },
            "RAV-30: user-muted tab must not trigger Auto-PiP on tab switch", /*muteTab=*/true);

        // Negative 7a: non-audible tab with rejected ad/muted video stays suppressed from Mini Media Player, MPRIS, and Auto-PiP
        {
            media.clearMediaStateForTesting();
            QVector<ProbeReq> reqs;
            captureProbes(media, reqs);
            auto rejectVideoOnly = [&]() {
                drainProbes(reqs, [](quint64 seq) {
                    QJsonObject obj;
                    obj.insert(QStringLiteral("__ravelMediaProbe"), static_cast<double>(seq));
                    obj.insert(QStringLiteral("found"), false);
                    obj.insert(QStringLiteral("rejectedVideoOnly"), true);
                    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
                });
            };

            Ravel::MprisService mpris;
            cfg.setMediaMpris(false);
            mpris.setConfigForTesting(&cfg);
            mpris.setMediaController(&media);

            tabMgr.activateTab(tabDiscord);
            media.probeTabNow(tabDiscord);
            rejectVideoOnly();
            bool const silentAdSuppressed = !media.hasMedia()
                && !media.visibleInTray()
                && mpris.playbackStatus() == QStringLiteral("Stopped");
            tabMgr.activateTab(tabOther);
            check(silentAdSuppressed && !media.pipActive() && !media.hasMedia(),
                "RAV-30: silent/muted rejected video probe stays suppressed from Mini Media Player, MPRIS, and Auto-PiP");

            // Negative 7b (Regression 2): engine-audible tab whose only playing element is a hidden/tiny/short
            // <video> STILL shows in Mini Media Player & MPRIS while refusing Auto-PiP on tab switch!
            media.clearMediaStateForTesting();
            reqs.clear();
            tabMgr.activateTab(tabDiscord);
            media.simulateAudioPlayStateForTesting(tabDiscord, true);
            rejectVideoOnly();
            media.advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
            media.runHoldTickForTesting();
            bool const audibleKeptInMiniAndMpris = media.hasMedia()
                && media.visibleInTray()
                && !media.hasVideo()
                && mpris.playbackStatus() == QStringLiteral("Playing");
            tabMgr.activateTab(tabOther);
            rejectVideoOnly();
            check(audibleKeptInMiniAndMpris
                    && media.hasMedia()
                    && media.visibleInTray()
                    && !media.pipActive()
                    && !media.hasPendingAutoPipForTesting(),
                "RAV-30: engine-audible tab with hidden/tiny/short <video> stays in Mini Media Player & MPRIS while refusing Auto-PiP");

            // Negative 8: probe returning autoPipEligible=false (e.g. disablePictureInPicture) keeps
            // Mini Media Player active while refusing Auto-PiP on deferred tab switch
            media.clearMediaStateForTesting();
            reqs.clear();
            tabMgr.activateTab(tabDiscord);
            media.simulateAudioPlayStateForTesting(tabDiscord, true);
            tabMgr.activateTab(tabOther);
            while (!reqs.isEmpty()) {
                auto p = reqs.takeFirst();
                QJsonObject obj;
                obj.insert(QStringLiteral("__ravelMediaProbe"), static_cast<double>(p.seq));
                obj.insert(QStringLiteral("found"), true);
                obj.insert(QStringLiteral("isPlaying"), true);
                obj.insert(QStringLiteral("isMuted"), false);
                obj.insert(QStringLiteral("volume"), 1.0);
                obj.insert(QStringLiteral("durationSec"), 120.0);
                obj.insert(QStringLiteral("isLiveStream"), false);
                obj.insert(QStringLiteral("hasVideo"), true);
                obj.insert(QStringLiteral("autoPipEligible"), false);
                obj.insert(QStringLiteral("videoWidth"), 640);
                obj.insert(QStringLiteral("videoHeight"), 360);
                obj.insert(QStringLiteral("title"), QStringLiteral("No-PiP Stream"));
                p.cb(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
            }
            media.advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
            media.runHoldTickForTesting();
            check(!media.pipActive() && media.hasMedia() && media.visibleInTray(),
                "RAV-30: probe with autoPipEligible=false blocks deferred Auto-PiP while keeping Mini Media Player active");
            media.setProbeTransportForTesting({});
        }

        // Positive 1: real audible 640x360 finite-duration (>=15s) video triggers Auto-PiP cleanly
        media.clearMediaStateForTesting();
        tabMgr.activateTab(tabVideo);
        media.setMediaStateForTesting(tabVideo, {
            { QStringLiteral("title"), QStringLiteral("Real Finite Video") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isMuted"), false },
            { QStringLiteral("volume"), 1.0 },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("videoWidth"), 640 },
            { QStringLiteral("videoHeight"), 360 },
            { QStringLiteral("durationSec"), 180.0 },
        });
        tabMgr.activateTab(tabOther);
        check(media.pipActive() && media.pipTabId() == tabVideo,
            "RAV-30: real audible 640x360 finite video (>=15s) triggers Auto-PiP cleanly");

        // Positive 2: live stream (isLiveStream=true, duration=0/Infinity) triggers Auto-PiP cleanly
        media.exitPip(false);
        media.clearMediaStateForTesting();
        tabMgr.activateTab(tabVideo);
        media.setMediaStateForTesting(tabVideo, {
            { QStringLiteral("title"), QStringLiteral("Live Broadcast") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isMuted"), false },
            { QStringLiteral("volume"), 1.0 },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("isLiveStream"), true },
            { QStringLiteral("videoWidth"), 640 },
            { QStringLiteral("videoHeight"), 360 },
            { QStringLiteral("durationSec"), 0.0 },
        });
        tabMgr.activateTab(tabOther);
        check(media.pipActive() && media.pipTabId() == tabVideo && media.pipIsLiveStream(),
            "RAV-30: real audible 640x360 live stream triggers Auto-PiP cleanly");
        media.exitPip(false);
    }

    // 3. MprisService: metadata/status contract, two-way commands, kill switches, and live session D-Bus probe
    {
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager tabMgr;
        tabMgr.setConfigForTesting(&cfg);
        int const t1 = tabMgr.createTab(QStringLiteral("https://media.example.com/watch"), true);

        Ravel::MediaController media;
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabMgr);

        cfg.setMediaMpris(false);
        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&cfg);
        mpris.setMediaController(&media);
        check(!mpris.active() && mpris.playbackStatus() == QStringLiteral("Stopped"),
            "RAV-30: MprisService stays inactive when [media] mpris = false");

        QVariantMap const trackState {
            { QStringLiteral("title"), QStringLiteral("MPRIS Test Track") },
            { QStringLiteral("artist"), QStringLiteral("Ravel Orchestra") },
            { QStringLiteral("artworkUrl"), testPng },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 30.0 },
            { QStringLiteral("durationSec"), 240.0 },
            { QStringLiteral("volume"), 0.75 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        };
        media.setMediaStateForTesting(t1, trackState);

        QVariantMap const meta = mpris.metadata();
        check(mpris.playbackStatus() == QStringLiteral("Playing")
                && meta.value(QStringLiteral("xesam:title")).toString() == QStringLiteral("MPRIS Test Track")
                && meta.value(QStringLiteral("xesam:artist")).toStringList() == QStringList { QStringLiteral("Ravel Orchestra") }
                && !meta.contains(QStringLiteral("mpris:artUrl"))
                && meta.value(QStringLiteral("mpris:length")).toLongLong() == 240000000LL
                && mpris.positionMicroseconds() == 30000000LL
                && std::abs(mpris.volume() - 0.75) < 0.001,
            "RAV-30: MprisService exposes spec-compliant PlaybackStatus, Metadata, Position, and Volume");

        // Security: MprisService never exports file:// artwork URLs in mpris:artUrl
        auto localArtwork = trackState;
        localArtwork.insert(QStringLiteral("artworkUrl"), QStringLiteral("file:///etc/passwd"));
        media.setMediaStateForTesting(t1, localArtwork);
        check(!mpris.metadata().contains(QStringLiteral("mpris:artUrl")),
            "RAV-30 security: MprisService omits file:// artwork URLs from mpris:artUrl");
        media.setMediaStateForTesting(t1, trackState);

        mpris.handlePlayPause();
        check(!media.isPlaying() && mpris.playbackStatus() == QStringLiteral("Paused"),
            "RAV-30: MPRIS PlayPause toggles MediaController to Paused");
        mpris.handleSeek(15000000LL);
        check(std::abs(media.positionSec() - 45.0) < 0.01,
            "RAV-30: MPRIS Seek(+15s) advances MediaController position");
        mpris.handleSetPosition(QStringLiteral("/org/ravel/track/999999"), 100000000LL);
        check(std::abs(media.positionSec() - 45.0) < 0.01,
            "RAV-30: MPRIS SetPosition ignores mismatched trackId per MPRIS spec");
        mpris.handleSetPosition(mpris.currentTrackIdPath(), 90000000LL);
        check(std::abs(media.positionSec() - 90.0) < 0.01,
            "RAV-30: MPRIS SetPosition updates position when trackId matches");
        mpris.handleSetVolume(0.4);
        check(std::abs(media.volume() - 0.4) < 0.001,
            "RAV-30: MPRIS SetVolume updates MediaController volume");

#if defined(RAVEL_HAS_QT_DBUS)
        if (!Ravel::MprisService::isDisabledByEnvironment() && QDBusConnection::sessionBus().isConnected()) {
            cfg.setMediaMpris(true);
            QCoreApplication::processEvents();
            check(mpris.active() && mpris.serviceName().startsWith(QStringLiteral("org.mpris.MediaPlayer2.ravel")),
                "RAV-30: MprisService registers org.mpris.MediaPlayer2.ravel* on live session D-Bus");

            QDBusInterface propsIface(
                mpris.serviceName(),
                QStringLiteral("/org/mpris/MediaPlayer2"),
                QStringLiteral("org.freedesktop.DBus.Properties"),
                QDBusConnection::sessionBus());
            QDBusReply<QVariantMap> rootProps = propsIface.call(QStringLiteral("GetAll"), QStringLiteral("org.mpris.MediaPlayer2"));
            QDBusReply<QVariantMap> playerProps = propsIface.call(QStringLiteral("GetAll"), QStringLiteral("org.mpris.MediaPlayer2.Player"));
            check(rootProps.isValid()
                    && rootProps.value().value(QStringLiteral("Identity")).toString() == QStringLiteral("Ravel")
                    && rootProps.value().value(QStringLiteral("DesktopEntry")).toString() == QStringLiteral("com.ravelbrowser.ravel")
                    && rootProps.value().value(QStringLiteral("CanRaise")).toBool(),
                "RAV-30: live D-Bus org.mpris.MediaPlayer2 exports Identity='Ravel' and DesktopEntry");
            check(playerProps.isValid()
                    && playerProps.value().value(QStringLiteral("PlaybackStatus")).toString() == QStringLiteral("Paused")
                    && playerProps.value().value(QStringLiteral("CanSeek")).toBool(),
                "RAV-30: live D-Bus org.mpris.MediaPlayer2.Player exports PlaybackStatus and CanSeek");

            QDBusInterface playerIface(
                mpris.serviceName(),
                QStringLiteral("/org/mpris/MediaPlayer2"),
                QStringLiteral("org.mpris.MediaPlayer2.Player"),
                QDBusConnection::sessionBus());
            playerIface.call(QStringLiteral("PlayPause"));
            QCoreApplication::processEvents();
            check(media.isPlaying() && mpris.playbackStatus() == QStringLiteral("Playing"),
                "RAV-30: live D-Bus PlayPause() command resumes playback two-way in MediaController");

            playerIface.call(QStringLiteral("Seek"), QVariant::fromValue<qlonglong>(15000000LL));
            QCoreApplication::processEvents();
            check(std::abs(media.positionSec() - 105.0) < 0.05,
                "RAV-30: live D-Bus Seek() command seeks MediaController two-way");

            cfg.setMediaMpris(false);
            QCoreApplication::processEvents();
            check(!mpris.active(),
                "RAV-30: toggling [media] mpris = false cleanly unregisters D-Bus service");
        }
#endif
    }
}

void test_split_sleeping_pane_collapse_and_site_prefs()
{
    // 1. RAV-29: Split View sleeping-pane collapse (awake pane fills 100%, 3->2 awake normalized, wake re-splits!)
    {
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager mgr;
        mgr.setConfigForTesting(&cfg);

        int const p1 = mgr.createTab(QStringLiteral("https://x.example.com"), true);
        int const p2 = mgr.createTab(QStringLiteral("https://reddit.example.com"), false);
        int const p3 = mgr.createTab(QStringLiteral("https://docs.example.com"), false);
        QString const sg = mgr.splitTabs(p1, p2);
        mgr.splitTabs(p1, p3);
        mgr.setSplitPaneRatios(sg, { 0.5, 0.25, 0.25 });
        mgr.activateTab(p1);
        check(mgr.activeSplitPanes().size() == 3,
            "RAV-29 sleep collapse: 3 awake split panes render all 3 panes");

        // Unload p2 (middle pane): p1 and p3 stay awake and share 100% width with normalized ratios!
        check(mgr.unloadTab(p2) && mgr.isTabUnloaded(p2),
            "RAV-29 sleep collapse: unloading middle pane marks it unloaded");
        QVariantList const panesAfter1Sleep = mgr.activeSplitPanes();
        check(panesAfter1Sleep.size() == 2
                && panesAfter1Sleep.at(0).toMap().value(QStringLiteral("tabId")).toInt() == p1
                && panesAfter1Sleep.at(1).toMap().value(QStringLiteral("tabId")).toInt() == p3
                && std::abs(panesAfter1Sleep.at(0).toMap().value(QStringLiteral("ratio")).toDouble() - (2.0 / 3.0)) < 0.01
                && std::abs(panesAfter1Sleep.at(1).toMap().value(QStringLiteral("ratio")).toDouble() - (1.0 / 3.0)) < 0.01,
            "RAV-29 sleep collapse: unloading 1 of 3 panes normalizes remaining 2 awake panes to 100%");
        check(mgr.splitGroupById(sg) != nullptr && mgr.splitGroupById(sg)->paneTabIds.size() == 3,
            "RAV-29 sleep collapse: unloaded pane stays paired in the SplitGroupEntry for SplitTabRow");

        // Unload p3 as well -> only p1 is awake, expands to 100% single pane!
        check(mgr.unloadTab(p3) && mgr.isTabUnloaded(p3),
            "RAV-29 sleep collapse: unloading second sibling leaves only p1 awake");
        QVariantList const panesAfter2Sleep = mgr.activeSplitPanes();
        check(panesAfter2Sleep.size() == 1
                && panesAfter2Sleep.at(0).toMap().value(QStringLiteral("tabId")).toInt() == p1
                && std::abs(panesAfter2Sleep.at(0).toMap().value(QStringLiteral("ratio")).toDouble() - 1.0) < 1e-6,
            "RAV-29 sleep collapse: sole awake pane in split expands to 100% canvas width");

        // Clicking/activating sleeping pane p2 wakes ONLY p2 (keeps p3 explicitly unloaded) and re-splits [p1, p2]!
        mgr.activateTab(p2);
        QVariantList const panesAfterWakeP2 = mgr.activeSplitPanes();
        check(!mgr.isTabUnloaded(p2) && mgr.isTabUnloaded(p3)
                && panesAfterWakeP2.size() == 2
                && panesAfterWakeP2.at(0).toMap().value(QStringLiteral("tabId")).toInt() == p1
                && panesAfterWakeP2.at(1).toMap().value(QStringLiteral("tabId")).toInt() == p2,
            "RAV-29 sleep collapse: activating sleeping pane wakes it and re-splits smoothly while keeping other unloaded pane asleep");

        // Waking p3 restores all 3 panes at their original saved ratios (0.5 / 0.25 / 0.25)!
        mgr.activateTab(p3);
        QVariantList const panesAllAwake = mgr.activeSplitPanes();
        check(panesAllAwake.size() == 3
                && std::abs(panesAllAwake.at(0).toMap().value(QStringLiteral("ratio")).toDouble() - 0.5) < 0.01
                && std::abs(panesAllAwake.at(1).toMap().value(QStringLiteral("ratio")).toDouble() - 0.25) < 0.01
                && std::abs(panesAllAwake.at(2).toMap().value(QStringLiteral("ratio")).toDouble() - 0.25) < 0.01,
            "RAV-29 sleep collapse: waking final sleeping pane restores all 3 panes at saved ratios");
    }

    // 2. RAV-5: SitePrefsStore YouTube Theater mode atomic 0700/0600 persistence & RAVEL_NO_SESSION opt-out
    {
        check(Ravel::SitePrefsStore::isYouTubeHost(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"))
                && Ravel::SitePrefsStore::isYouTubeHost(QStringLiteral("https://m.youtube.com/watch?v=dQw4w9WgXcQ"))
                && Ravel::SitePrefsStore::isYouTubeHost(QStringLiteral("https://youtube.com/"))
                && !Ravel::SitePrefsStore::isYouTubeHost(QStringLiteral("https://example.com/youtube.com"))
                && Ravel::SitePrefsStore::canonicalSiteKey(QStringLiteral("https://m.youtube.com/watch?v=abc")) == QStringLiteral("youtube.com"),
            "RAV-5: SitePrefsStore identifies YouTube hosts and canonicalizes to youtube.com");

        QTemporaryDir tempDir;
        QString const prefsPath = tempDir.filePath(QStringLiteral("state/ravel/site-prefs.json"));

        // Disabled persistence must never write to disk automatically
        Ravel::SitePrefsStore disabledStore;
        disabledStore.setPrefsPathForTesting(prefsPath);
        disabledStore.setYoutubeTheater(true);
        check(!disabledStore.persistenceEnabled()
                && disabledStore.youtubeTheater()
                && !QFile::exists(prefsPath),
            "RAV-5: SitePrefsStore never writes to disk when persistenceEnabled == false");

        // Enabled persistence writes atomically with 0700 dir & 0600 file permissions and round-trips cleanly
        Ravel::SitePrefsStore writer;
        writer.setPrefsPathForTesting(prefsPath);
        writer.setPersistenceEnabled(true);
        writer.setYoutubeTheater(true);
        check(writer.saveNow() && QFile::exists(prefsPath),
            "RAV-5: SitePrefsStore saves site-prefs.json atomically with private permissions");

        QFileInfo const fileInfo(prefsPath);
        QFile::Permissions const fPerms = fileInfo.permissions();
        QFile::Permissions const dPerms = QFileInfo(fileInfo.absolutePath()).permissions();
        check((fPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                && (fPerms & QFileDevice::ReadOwner) != 0
                && (fPerms & QFileDevice::WriteOwner) != 0
                && (dPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                              | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0,
            "RAV-5: site-prefs.json enforces 0700 state dir and 0600 owner-only file permissions");

        Ravel::SitePrefsStore reader;
        reader.setPrefsPathForTesting(prefsPath);
        reader.setPersistenceEnabled(true);
        check(reader.load() && reader.youtubeTheater(),
            "RAV-5: SitePrefsStore reloads YouTube Theater mode=true across restarts");

        reader.setYoutubeTheater(false);
        check(reader.saveNow(), "RAV-5: SitePrefsStore saves toggled Theater mode=false");
        Ravel::SitePrefsStore reader2;
        reader2.setPrefsPathForTesting(prefsPath);
        reader2.setPersistenceEnabled(true);
        check(reader2.load() && !reader2.youtubeTheater(),
            "RAV-5: SitePrefsStore reloads toggled Theater mode=false cleanly");
    }
}

void test_peek_promote_to_workspace_and_signal()
{
    Ravel::TabManager mgr;
    int const t1 = mgr.createTab(QStringLiteral("https://example.com/start"), true);
    check(t1 > 0 && mgr.rowCount() == 1, "RAV-31: initial tab created in default workspace");

    // Promote directly into active workspace
    int const p1 = mgr.createTabInWorkspace(mgr.activeWorkspaceId(), QStringLiteral("https://ravelbrowser.com/peek1"), true);
    check(p1 > 0
            && mgr.rowCount() == 2
            && mgr.activeTabId() == p1
            && mgr.tabById(p1) != nullptr
            && mgr.tabById(p1)->workspaceId == mgr.activeWorkspaceId()
            && mgr.tabById(p1)->url == QStringLiteral("https://ravelbrowser.com/peek1"),
        "RAV-31: createTabInWorkspace promotes URL into active Space cleanly");

    // Promote into a brand-new empty Space (must NOT spawn an extra duplicate blank tab!)
    QString const researchWs = mgr.createWorkspace(QStringLiteral("Research"), QStringLiteral("R"), QColor(QStringLiteral("#A78BFA")));
    check(!researchWs.isEmpty(), "RAV-31: created secondary Research Space");
    int const p2 = mgr.createTabInWorkspace(researchWs, QStringLiteral("https://ravelbrowser.com/research"), true);
    check(p2 > 0
            && mgr.rowCount() == 3
            && mgr.workspaceTabCount(researchWs) == 1
            && mgr.activeWorkspaceId() == researchWs
            && mgr.activeTabId() == p2
            && mgr.tabById(p2) != nullptr
            && mgr.tabById(p2)->workspaceId == researchWs
            && mgr.tabById(p2)->url == QStringLiteral("https://ravelbrowser.com/research"),
        "RAV-31: createTabInWorkspace switches to target empty Space with exactly 1 promoted tab and 0 blank duplicates");

    // requestOpenInPeek signal
    QString emittedUrl;
    bool emittedFocus = false;
    QObject::connect(&mgr, &Ravel::TabManager::openInPeekRequested, [&](QString const& u, bool f) {
        emittedUrl = u;
        emittedFocus = f;
    });
    mgr.requestOpenInPeek(QStringLiteral("https://example.com/from-menu"), true);
    check(emittedUrl == QStringLiteral("https://example.com/from-menu") && emittedFocus,
        "RAV-31: TabManager::requestOpenInPeek emits openInPeekRequested with URL and focus flag");
}

// RAV-192: the tab entry stays where it is while Mini Ravel shows its page.
void test_rav192_tab_in_mini_ravel()
{
    Ravel::RavelConfig cfg(false);
    Ravel::TabManager mgr;
    mgr.setConfigForTesting(&cfg);
    mgr.setPeekSupportsPrivate(true);
    QString const home = mgr.activeWorkspaceId();
    QString const work = mgr.createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#7AA2F7")));
    QString const boxed = mgr.createWorkspace(QStringLiteral("Boxed"), QString(), QColor(QStringLiteral("#F7768E")));
    cfg.setSpaceLoginsMode(boxed, QStringLiteral("sandboxed"));
    mgr.switchWorkspace(home);

    auto url = [](int n) { return QStringLiteral("https://example.com/%1").arg(n); };
    auto rowOf = [&](int id) {
        for (int r = 0; r < mgr.rowCount(); ++r) {
            if (mgr.data(mgr.index(r, 0), Ravel::TabManager::TabIdRole).toInt() == id)
                return r;
        }
        return -1;
    };
    int const a = mgr.createTabInWorkspace(home, url(1), true);
    int const b = mgr.createTabInWorkspace(home, url(2), true);
    int const c = mgr.createTabInWorkspace(home, url(3), true);
    mgr.activateTab(b);
    int const rows = mgr.rowCount();
    int const spot = rowOf(b);

    int asked = -1;
    QObject::connect(&mgr, &Ravel::TabManager::moveTabToMiniRavelRequested, &mgr, [&](int id) { asked = id; });
    check(mgr.requestMoveTabToMiniRavel(b) && asked == b && !mgr.isTabInMiniRavel(b),
        "RAV-192: Open in Mini Ravel asks the shell to take the tab over");
    check(mgr.hostTabInMiniRavel(b) && mgr.miniRavelTabId() == b && mgr.rowCount() == rows && rowOf(b) == spot
            && mgr.activeTabId() != b && mgr.activeTabId() > 0 && mgr.tabById(b)->awayInMiniRavel(),
        "RAV-192: a tab in Mini Ravel keeps its entry and the main window shows another tab");

    check(mgr.openMiniRavelTabInSpace(home) == b && mgr.miniRavelTabId() < 0 && mgr.activeTabId() == b
            && mgr.rowCount() == rows && rowOf(b) == spot,
        "RAV-192: opening it in its own Space puts it back in its own spot without a copy");

    // RAV-305: another tab going out leaves the first one where it is, and needs a window of its own.
    mgr.hostTabInMiniRavel(a);
    check(!mgr.hostTabInMiniRavel(c) && !mgr.isTabInMiniRavel(c) && mgr.miniRavelTabId() == a,
        "RAV-305: the first Mini Ravel never swaps its tab for another");
    check(mgr.hostTabInMiniRavel(c, true) && mgr.miniRavelTabId() == a && mgr.tabById(a)->inMiniRavel && mgr.tabById(c)->inMiniRavel
            && mgr.miniRavelCount() == 2 && mgr.rowCount() == rows,
        "RAV-305: two tabs are out at the same time, without a copy");
    auto urls = [&]() {
        QStringList out;
        for (Ravel::TabEntry const& tab : mgr.tabs())
            out << tab.url;
        return out;
    };
    auto idOf = [&](QString const& address) {
        for (Ravel::TabEntry const& tab : mgr.tabs())
            if (tab.url == address)
                return tab.id;
        return -1;
    };
    // Closed together in either order, Undo puts both back where they were.
    QStringList const places = urls();
    int const d1 = mgr.createTabInWorkspace(home, url(11), true);
    int const d2 = mgr.createTabInWorkspace(home, url(12), true);
    mgr.createTabInWorkspace(home, url(13), true);
    QStringList const before = urls();
    for (bool const firstFirst : { true, false }) {
        int const one = firstFirst ? d1 : idOf(url(11));
        int const two = firstFirst ? d2 : idOf(url(12));
        bool const out = mgr.hostTabInMiniRavel(one, true) && mgr.hostTabInMiniRavel(two, true);
        int const batch = mgr.closeMiniRavels(firstFirst ? QList<int> { one, two } : QList<int> { two, one });
        bool const closed = urls().size() == before.size() - 2;
        mgr.undoCloseMiniRavels(batch);
        check(out && closed && urls() == before, "RAV-305: Undo puts two moved tabs back in their own places, whichever closed first");
    }
    for (int const n : { 11, 12, 13 })
        mgr.closeTab(idOf(url(n)));
    check(urls() == places && mgr.settleMiniRavel(a) && mgr.miniRavelTabId() < 0 && mgr.isTabInMiniRavel(c),
        "RAV-305: one of them goes home and the other stays out");

    // Same logins: the tab moves. Different logins: it still never doubles, and is never signed in there.
    check(mgr.openMiniRavelTabInSpace(work, c) == c && mgr.tabById(c)->workspaceId == work && mgr.activeWorkspaceId() == work
            && mgr.rowCount() == rows,
        "RAV-192: opening it in another Space with the same logins moves the tab there");
    mgr.hostTabInMiniRavel(c);
    int const fresh = mgr.openMiniRavelTabInSpace(boxed);
    int copies = 0;
    for (int r = 0; r < mgr.rowCount(); ++r) {
        if (mgr.data(mgr.index(r, 0), Ravel::TabManager::UrlRole).toString() == url(3))
            ++copies;
    }
    check(fresh > 0 && mgr.tabById(fresh)->workspaceId == boxed && mgr.isTabInSandboxedSpace(fresh) && copies == 1
            && mgr.miniRavelTabId() < 0,
        "RAV-192: opening it in a Sandboxed Space leaves one tab, in that Space's own session");

    // Saved spots stay put, and activating one brings its page back.
    mgr.switchWorkspace(home);
    mgr.setTabPinned(a, true);
    mgr.setTabEssential(b, true);
    mgr.createTabInWorkspace(home, url(4), true);
    for (int const saved : { a, b }) {
        mgr.hostTabInMiniRavel(saved);
        check(mgr.isTabInMiniRavel(saved) && !mgr.tabById(saved)->awayInMiniRavel(),
            "RAV-192: a pinned tab or Essential keeps its spot in the sidebar while its page is out");
        mgr.activateTab(saved);
        check(mgr.miniRavelTabId() < 0 && mgr.activeTabId() == saved,
            "RAV-192: clicking a pinned tab or Essential brings its page back");
        mgr.hostTabInMiniRavel(saved);
        check(mgr.closeMiniRavelTab() && mgr.tabById(saved) != nullptr && mgr.miniRavelTabId() < 0,
            "RAV-192: closing Mini Ravel keeps a pinned tab or Essential");
    }

    // Closing Mini Ravel closes an ordinary tab, and Reopen closed tab brings it back.
    int const d = mgr.createTabInWorkspace(home, url(5), true);
    mgr.createTabInWorkspace(home, url(6), true);
    int const dSpot = rowOf(d);
    mgr.hostTabInMiniRavel(d);
    check(mgr.closeMiniRavelTab() && mgr.tabById(d) == nullptr && mgr.miniRavelTabId() < 0,
        "RAV-192: closing Mini Ravel closes the ordinary tab it shows");
    mgr.reopenLastClosedTab();
    check(mgr.activeUrl() == url(5) && rowOf(mgr.activeTabId()) == dSpot,
        "RAV-192: Reopen closed tab restores it to its old spot");

    // Undo of a move between different logins puts the page away, so Mini Ravel gives the tab back first.
    int const u = mgr.createTabInWorkspace(home, url(7), true);
    mgr.createTabInWorkspace(home, url(8), true);
    bool const crossed = mgr.moveTabToWorkspace(u, boxed, { { QStringLiteral("confirmBoundary"), true } })
                             .value(QStringLiteral("ok")).toBool();
    mgr.hostTabInMiniRavel(u);
    check(crossed && mgr.miniRavelTabId() == u && !mgr.undoLastWorkspaceMove()
            && mgr.miniRavelTabId() == u && mgr.undoLastWorkspaceMove(true) && mgr.miniRavelTabId() < 0
            && !mgr.tabById(u)->inMiniRavel && mgr.tabById(u)->workspaceId == home,
        "RAV-192: Undo of a move between different logins closes Mini Ravel and brings the tab home");

    // Tabs that share a row aren't offered.
    check(!mgr.canMoveTabToMiniRavel(-1) && !mgr.requestMoveTabToMiniRavel(9999),
        "RAV-192: a tab that doesn't exist can't move to Mini Ravel");
}

void test_rav120_workspace_id_for_tab()
{
    Ravel::RavelConfig cfg(false);
    Ravel::TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    QString const defaultWs = mgr.activeWorkspaceId();
    QString const workWs = mgr.createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#7AA2F7")));
    QString const sbWs = mgr.createWorkspace(QStringLiteral("Sandbox"), QString(), QColor(QStringLiteral("#F7768E")));
    cfg.setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));

    int const essTab = mgr.createTabInWorkspace(defaultWs, QStringLiteral("https://example.com/essential"), true);
    mgr.setTabEssential(essTab, true);
    int const workTab = mgr.createTabInWorkspace(workWs, QStringLiteral("https://example.com/work"), false);
    int const sbTab = mgr.createTabInWorkspace(sbWs, QStringLiteral("https://example.com/sandbox"), false);

    // Switch to Work so default and Sandbox are inactive.
    mgr.switchWorkspace(workWs);
    check(mgr.workspaceIdForTab(workTab) == workWs,
        "RAV-120: workspaceIdForTab returns tab Space for active non-default tab");
    check(mgr.workspaceIdForTab(sbTab) == sbWs && mgr.isTabInSandboxedSpace(sbTab),
        "RAV-120: workspaceIdForTab returns Sandboxed Space even while another Space is active");
    check(mgr.workspaceIdForTab(essTab) == workWs,
        "RAV-120: workspaceIdForTab resolves Essential tab to active Space");
    check(mgr.workspaceIdForTab(-1) == workWs,
        "RAV-120: workspaceIdForTab falls back to active Space for invalid tab ID");

    // When a Sandboxed Space is active, Essentials resolve to the shared default Space (not Sandboxed).
    mgr.switchWorkspace(sbWs);
    check(mgr.workspaceIdForTab(essTab) == defaultWs && !mgr.isTabInSandboxedSpace(essTab),
        "RAV-120: workspaceIdForTab keeps Essential tab on shared default Space when Sandboxed Space is active");

    // openUrlFromPeek keeps links in Mini Ravel's Sandboxed Space while another Space is active,
    // and fails closed if a private Mini Ravel targets a non-sandboxed Space.
    mgr.switchWorkspace(defaultWs);
    int const peekSpawn = mgr.openUrlFromPeek(QStringLiteral("https://example.com/a"), false, sbWs, true);
    check(peekSpawn >= 0
            && mgr.tabById(peekSpawn) != nullptr
            && mgr.tabById(peekSpawn)->workspaceId == sbWs
            && mgr.activeWorkspaceId() == defaultWs,
        "RAV-120: openUrlFromPeek opens Sandboxed Mini Ravel link in Sandboxed Space without switching active Space");
    int const countBeforeLeak = mgr.rowCount();
    int const refusedLeak = mgr.openUrlFromPeek(QStringLiteral("https://example.com/leak"), false, defaultWs, true);
    check(refusedLeak == -1 && mgr.rowCount() == countBeforeLeak,
        "RAV-120: openUrlFromPeek fails closed when private Mini Ravel targets a non-sandboxed Space");

    // openInPeekFromSource agrees on Essentials (shared default Space, non-private when Sandbox is active)
    // and Sandboxed source tabs (keeps Sandboxed Space + private even while default is active).
    int peekHits = 0;
    QString peekUrl;
    bool peekFocus = false;
    QString peekSpace;
    bool peekPrivate = false;
    QObject::connect(&mgr, &Ravel::TabManager::openInPeekForSpaceRequested, &mgr,
        [&](QString const& url, bool focusUrl, QString const& wsId, bool isPrivate) {
            ++peekHits;
            peekUrl = url;
            peekFocus = focusUrl;
            peekSpace = wsId;
            peekPrivate = isPrivate;
        });

    mgr.switchWorkspace(sbWs);
    mgr.openInPeekFromSource(QStringLiteral("https://example.com/from-ess"), false, essTab);
    check(peekHits == 1
            && peekUrl == QStringLiteral("https://example.com/from-ess")
            && !peekFocus
            && peekSpace == defaultWs
            && !peekPrivate,
        "RAV-120/RAV-123: openInPeekFromSource keeps Essential on shared default Space with isPrivate=false");

    mgr.switchWorkspace(defaultWs);
    mgr.openInPeekFromSource(QStringLiteral("https://example.com/from-sb"), false, sbTab);
    check(peekHits == 2
            && peekUrl == QStringLiteral("https://example.com/from-sb")
            && !peekFocus
            && peekSpace == sbWs
            && peekPrivate,
        "RAV-120/RAV-123: openInPeekFromSource keeps Sandboxed source tab on Sandboxed Space with isPrivate=true");

    mgr.openInPeekFromSource(QString(), true, sbTab);
    check(peekHits == 3
            && peekUrl.isEmpty()
            && peekFocus
            && peekSpace == sbWs
            && peekPrivate,
        "RAV-120/RAV-123: openInPeekFromSource allows empty URL when focusUrl=true");

    mgr.openInPeekFromSource(QString(), false, sbTab);
    check(peekHits == 3,
        "RAV-120/RAV-123: openInPeekFromSource rejects empty URL when focusUrl=false");

    // openUrlFromSource from an Essential while a Sandboxed Space is active must place the new tab
    // in the shared default Space (never the Sandboxed Space):
    // - background spawn leaves the private tab active
    // - foreground spawn switches to the shared default Space and activates the new tab
    mgr.switchWorkspace(sbWs);
    mgr.activateTab(sbTab);
    check(!mgr.activateTab(essTab), "A Shared Essential cannot be activated in a private Space");
    int const essBgSpawn = mgr.openUrlFromSource(QStringLiteral("https://example.com/ess-bg"), false, essTab, false);
    auto const* essBgTab = mgr.tabById(essBgSpawn);
    check(essBgSpawn >= 0
            && essBgTab != nullptr
            && essBgTab->workspaceId == defaultWs
            && !mgr.isTabInSandboxedSpace(essBgSpawn)
            && mgr.activeWorkspaceId() == sbWs
            && mgr.activeTabId() == sbTab,
        "RAV-120: background opening from a Shared Essential leaves the private tab active");

    int const essFgSpawn = mgr.openUrlFromSource(QStringLiteral("https://example.com/ess-fg"), true, essTab, false);
    auto const* essFgTab = mgr.tabById(essFgSpawn);
    check(essFgSpawn >= 0
            && essFgTab != nullptr
            && essFgTab->workspaceId == defaultWs
            && !mgr.isTabInSandboxedSpace(essFgSpawn)
            && mgr.activeWorkspaceId() == defaultWs
            && mgr.activeTabId() == essFgSpawn,
        "RAV-120: foreground openUrlFromSource from Essential in Sandboxed Space opens and focuses tab in shared Space");

    // RAV-120 review SHOULD-FIX 3: When no ordinary (non-sandboxed) Space exists at all,
    // openUrlFromSource from an Essential falls back to non-private Mini Ravel ONLY for a
    // foreground user click — never for background middle-clicks or agent-driven Essentials.
    cfg.setSpaceLoginsMode(defaultWs, QStringLiteral("sandboxed"));
    cfg.setSpaceLoginsMode(workWs, QStringLiteral("sandboxed"));
    mgr.switchWorkspace(sbWs);
    mgr.activateTab(essTab);
    int const peekBeforeBg = peekHits;
    int const rowsBeforeAllSb = mgr.rowCount();
    int const bgRefused = mgr.openUrlFromSource(QStringLiteral("https://example.com/no-shared-bg"), false, essTab, false);
    check(bgRefused == -1 && peekHits == peekBeforeBg && mgr.rowCount() == rowsBeforeAllSb,
        "RAV-120: all-sandboxed Essential background spawn never pops Mini Ravel or creates sandboxed tab");

    mgr.setTabAgentActive(essTab, true);
    int const agentRefused = mgr.openUrlFromSource(QStringLiteral("https://example.com/no-shared-agent"), true, essTab, false);
    mgr.setTabAgentActive(essTab, false);
    check(agentRefused == -1 && peekHits == peekBeforeBg && mgr.rowCount() == rowsBeforeAllSb,
        "RAV-120: all-sandboxed agent-active Essential spawn never pops Mini Ravel or creates sandboxed tab");

    int const fgFallback = mgr.openUrlFromSource(QStringLiteral("https://example.com/no-shared-fg"), true, essTab, false);
    check(fgFallback == -1
            && peekHits == peekBeforeBg + 1
            && peekUrl == QStringLiteral("https://example.com/no-shared-fg")
            && !peekPrivate
            && mgr.rowCount() == rowsBeforeAllSb,
        "RAV-120: all-sandboxed foreground user Essential click falls back to non-private Mini Ravel");
    cfg.setSpaceLoginsMode(defaultWs, QStringLiteral("shared"));
    cfg.setSpaceLoginsMode(workWs, QStringLiteral("shared"));
}

void test_rav113_cross_site_link_routing()
{
    using Ravel::RavelConfig;
    check(RavelConfig::registrableDomainForUrl(QStringLiteral("https://www.example.com/path")) == QStringLiteral("example.com"),
        "RAV-113: registrable domain strips www subdomain");
    check(RavelConfig::registrableDomainForUrl(QStringLiteral("https://a.b.co.uk/test")) == QStringLiteral("b.co.uk"),
        "RAV-113: registrable domain respects multi-label public suffix co.uk");
    check(RavelConfig::registrableDomainForUrl(QStringLiteral("https://app.github.io/docs")) == QStringLiteral("app.github.io"),
        "RAV-113: registrable domain respects private suffix github.io");
    check(RavelConfig::registrableDomainForUrl(QStringLiteral("http://127.0.0.1:8080/a")) == QStringLiteral("127.0.0.1"),
        "RAV-113: registrable domain keeps IPv4 literal");
    check(RavelConfig::registrableDomainForUrl(QStringLiteral("http://localhost:8080/a")) == QStringLiteral("localhost"),
        "RAV-113: registrable domain keeps localhost");
    check(RavelConfig::registrableDomainForUrl(QStringLiteral("about:blank")).isEmpty(),
        "RAV-113: non-web URL has empty registrable domain");

    check(!RavelConfig::isCrossSiteWebNavigation(
              QStringLiteral("https://www.example.com/a"),
              QStringLiteral("https://news.example.com/b")),
        "RAV-113: subdomains of same registrable domain are same-site");
    check(RavelConfig::isCrossSiteWebNavigation(
              QStringLiteral("http://127.0.0.1:8080/a"),
              QStringLiteral("http://localhost:8080/b")),
        "RAV-113: 127.0.0.1 and localhost are cross-site");

    // RAV-120 review MUST-FIX 1 & 2: redirect wrapper unwrapping
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://mail.google.com/mail/u/0/#inbox/abc"),
              QStringLiteral("https://www.google.com/url?sa=D&q=https%3A%2F%2Fexample.com%2Freset%3Ftok%3Da%2Bb&usg=xyz"))
            == QStringLiteral("https://example.com/reset?tok=a+b"),
        "RAV-120: unwraps Gmail google.com/url?q= preserving query params and plus signs");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://www.youtube.com/watch?v=1"),
              QStringLiteral("https://www.youtube.com/redirect?q=https%3A%2F%2Fexample.org%2Fpage"))
            == QStringLiteral("https://example.org/page"),
        "RAV-120: unwraps YouTube /redirect?q= wrapper");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://www.facebook.com/feed"),
              QStringLiteral("https://l.facebook.com/l.php?u=https%3A%2F%2Fexample.org%2Fpost"))
            == QStringLiteral("https://example.org/post"),
        "RAV-120: unwraps Facebook l.facebook.com/l.php?u= wrapper");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://outlook.com/mail"),
              QStringLiteral("https://nam12.safelinks.protection.outlook.com/?url=https%3A%2F%2Fexample.org%2Fdoc"))
            == QStringLiteral("https://example.org/doc"),
        "RAV-120: unwraps Outlook SafeLinks ?url= wrapper");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://www.google.com/"),
              QStringLiteral("https://www.google.com/search?q=https%3A%2F%2Fexample.com%2F"))
            .isEmpty(),
        "RAV-120: never unwraps /search?q= queries");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/sso-start"))
            .isEmpty(),
        "RAV-120: never unwraps same-site sign-in/SSO endpoints without wrapper target");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/login?url=https%3A%2F%2Fidp.other.com%2Fauth"))
            .isEmpty(),
        "RAV-120: never unwraps /login?url= auth flows");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://mail.google.com/"),
              QStringLiteral("https://www.google.com/url?q=https%3A%2F%2Fdocs.google.com%2Fdoc1"))
            .isEmpty(),
        "RAV-120: never unwraps same-site destination inside wrapper");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://mail.google.com/"),
              QStringLiteral("https://www.google.com/url?q=javascript%3Aalert(1)"))
            .isEmpty(),
        "RAV-120: never unwraps non-http(s) scheme inside wrapper");

    // RAV-120 review Round 4 MUST-FIX 1: refuse local/private destinations from public sources
    QString const publicSrc = QStringLiteral("https://mail.google.com/mail/u/0/");
    QStringList const localTargets = {
        QStringLiteral("http://192.168.1.1/admin"),
        QStringLiteral("http://10.0.0.1/"),
        QStringLiteral("http://172.16.0.1/"),
        QStringLiteral("http://169.254.169.254/latest/meta-data"),
        QStringLiteral("http://localhost:8080/"),
        QStringLiteral("http://sub.localhost/"),
        QStringLiteral("http://127.0.0.1/"),
        QStringLiteral("http://127.1/"),
        QStringLiteral("http://2130706433/"),
        QStringLiteral("http://[::1]/"),
        QStringLiteral("http://[fc00::1]/"),
        QStringLiteral("http://[fe80::1]/"),
        QStringLiteral("http://0.0.0.0/"),
        QStringLiteral("http://router.local/"),
        QStringLiteral("http://svc.internal/"),
        QStringLiteral("http://router/"),
    };
    for (QString const& target : localTargets) {
        QString const wrapped = QStringLiteral("https://www.google.com/url?q=")
            + QString::fromLatin1(QUrl::toPercentEncoding(target));
        check(RavelConfig::unwrapCrossSiteRedirectWrapper(publicSrc, wrapped).isEmpty(),
            QStringLiteral("RAV-120 R4: refuses local/private wrapper target %1 from public source").arg(target).toUtf8().constData());
    }
    // Local/intranet source pages may still unwrap local destinations (fixtures + intranet wrappers)
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("http://127.0.0.1:8080/mail"),
              QStringLiteral("http://127.0.0.1:8080/url?q=http%3A%2F%2Flocalhost%3A8080%2Fdest"))
            == QStringLiteral("http://localhost:8080/dest"),
        "RAV-120 R4: local source may unwrap local cross-site wrapper target");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("http://mail.corp.local/"),
              QStringLiteral("http://mail.corp.local/url?q=http%3A%2F%2Fwiki.corp.internal%2Fdoc"))
            == QStringLiteral("http://wiki.corp.internal/doc"),
        "RAV-120 R4: intranet source may unwrap intranet cross-site wrapper target");

    // RAV-120 review Round 4 SHOULD-FIX: refuse userinfo, oauth2/saml2/openid/sso callbacks, and over-broad paths
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              publicSrc,
              QStringLiteral("https://www.google.com/url?q=https%3A%2F%2Fuser%3Apass%40evil.org%2F"))
            .isEmpty(),
        "RAV-120 R4: refuses decoded target carrying userinfo (public source)");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("http://127.0.0.1:8080/mail"),
              QStringLiteral("http://127.0.0.1:8080/url?q=http%3A%2F%2Fuser%3Apass%40localhost%3A8080%2Fdest"))
            .isEmpty(),
        "RAV-120 R4: refuses decoded target carrying userinfo (local source)");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/oauth2/redirect?url=https%3A%2F%2Fidp.other.com%2Fauth"))
            .isEmpty(),
        "RAV-120 R4: never unwraps /oauth2/redirect?url=");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/saml2/redirect?url=https%3A%2F%2Fidp.other.com%2Fauth"))
            .isEmpty(),
        "RAV-120 R4: never unwraps /saml2/redirect?url=");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/openid-connect/redirect?url=https%3A%2F%2Fidp.other.com%2Fauth"))
            .isEmpty(),
        "RAV-120 R4: never unwraps /openid-connect/redirect?url=");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/sso/callback?url=https%3A%2F%2Fidp.other.com%2Fauth"))
            .isEmpty(),
        "RAV-120 R4: never unwraps /sso/callback?url=");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/api/link?url=https%3A%2F%2Fexample.org%2F"))
            .isEmpty(),
        "RAV-120 R4: never unwraps multi-segment /api/link?url=");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/go/pricing?q=https%3A%2F%2Fexample.org%2F"))
            .isEmpty(),
        "RAV-120 R4: never unwraps /go/pricing?q=");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/go?url=https%3A%2F%2Fexample.org%2Fpage"))
            == QStringLiteral("https://example.org/page"),
        "RAV-120 R4: unwraps single-segment /go?url=");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://www.linkedin.com/feed"),
              QStringLiteral("https://www.linkedin.com/redir/redirect?target=https%3A%2F%2Fexample.org%2Farticle"))
            == QStringLiteral("https://example.org/article"),
        "RAV-120 R4: unwraps known redirect path with target= parameter");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/redirect?dest=https%3A%2F%2Fexample.org%2Fdoc"))
            == QStringLiteral("https://example.org/doc"),
        "RAV-120 R4: unwraps known redirect path with dest= parameter");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://app.example.com/"),
              QStringLiteral("https://app.example.com/out?redirect=https%3A%2F%2Fexample.org%2Fnews"))
            == QStringLiteral("https://example.org/news"),
        "RAV-120 R4: unwraps known redirect path with redirect= parameter");
    // RAV-113 Gmail new-window follow-up: single-encoded %20 in Gmail q= and auth/OAuth URL detection
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://mail.google.com/mail/u/0/#inbox/abc"),
              QStringLiteral("https://www.google.com/url?q=https://example.org/hello%20world&source=gmail&usg=xyz"))
            == QStringLiteral("https://example.org/hello%20world"),
        "RAV-113: unwraps Gmail wrapper when q= contains single-encoded spaces");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://mail.google.com/mail/u/0/#inbox/abc"),
              QStringLiteral("https://www.google.com/url?q=https://evil.example%5C@good.example/path&source=gmail"))
            .isEmpty(),
        "RAV-113: refuses wrapped target containing backslash");
    check(RavelConfig::unwrapCrossSiteRedirectWrapper(
              QStringLiteral("https://mail.google.com/mail/u/0/#inbox/abc"),
              QStringLiteral("https://www.google.com/url?q=https://example.org/a%0d%0ab&source=gmail"))
            .isEmpty(),
        "RAV-113: refuses wrapped target containing control characters");
    check(RavelConfig::isLikelyAuthOrOAuthUrl(QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth?client_id=123")),
        "RAV-113: detects Google OAuth URL");
    check(RavelConfig::isLikelyAuthOrOAuthUrl(QStringLiteral("https://idp.example.org/authorize?redirect_uri=https://app.example.com/cb")),
        "RAV-113: detects IdP authorize URL with redirect_uri");
    check(RavelConfig::isLikelyAuthOrOAuthUrl(QStringLiteral("http://localhost:8080/oauth-popup")),
        "RAV-113: detects /oauth-popup path");
    check(!RavelConfig::isLikelyAuthOrOAuthUrl(QStringLiteral("https://github.com/org/repo/pull/42")),
        "RAV-113: does not classify normal article/PR URL as auth/OAuth");
    check(!RavelConfig::isLikelyAuthOrOAuthUrl(QStringLiteral("https://docs.example.org/guides/getting-started")),
        "RAV-113: does not classify normal docs URL as auth/OAuth");
    check(!RavelConfig::isCrossSiteWebNavigation(
              QStringLiteral("http://127.0.0.1:8080/a"),
              QStringLiteral("http://127.0.0.1:9090/b")),
        "RAV-113: same host different port is same-site");
    check(!RavelConfig::isCrossSiteWebNavigation(
              QStringLiteral("ravel://settings"),
              QStringLiteral("https://example.com/")),
        "RAV-113: internal source URL is not cross-site");

    RavelConfig cfg(false);
    check(cfg.peekNewTabLinks(), "RAV-113: default peekNewTabLinks is true");
    check(cfg.effectiveNewTabLinkBehavior(QStringLiteral("https://example.com/a")) == QStringLiteral("peek"),
        "RAV-113: default new-tab link behavior is peek");
    cfg.setPeekNewTabLinks(false);
    check(cfg.effectiveNewTabLinkBehavior(QStringLiteral("https://example.com/a")) == QStringLiteral("normal"),
        "RAV-113: turning off peekNewTabLinks sets new-tab link behavior to normal");
    cfg.setPeekNewTabLinks(true);
    cfg.setPeekSiteOverrideForUrl(QStringLiteral("https://example.com/"), QStringLiteral("normal"));
    check(cfg.effectiveNewTabLinkBehavior(QStringLiteral("https://sub.example.com/a")) == QStringLiteral("normal"),
        "RAV-113: per-site normal override wins over peekNewTabLinks");
    cfg.setPeekSiteOverrideForUrl(QStringLiteral("https://example.com/"), QStringLiteral("default"));
    check(cfg.peekPinnedLinks() == QStringLiteral("peek") && cfg.peekTabLinks() == QStringLiteral("normal"),
        "RAV-113: default link routing is peek for pinned/essentials and normal for other tabs");
    check(cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/a"), true) == QStringLiteral("peek")
            && cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/a"), false) == QStringLiteral("normal"),
        "RAV-113: effective behavior follows defaults");

    cfg.setPeekPinnedLinks(QStringLiteral("normal"));
    cfg.setPeekTabLinks(QStringLiteral("peek"));
    check(cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/a"), true) == QStringLiteral("normal")
            && cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/a"), false) == QStringLiteral("peek"),
        "RAV-113: effective behavior reflects both settings");

    cfg.setPeekSiteOverrideForUrl(QStringLiteral("https://sub.example.com/x"), QStringLiteral("peek"));
    check(cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://www.example.com/y"), true) == QStringLiteral("peek"),
        "RAV-113: site override beats pinned_links setting across subdomains");

    cfg.setPeekSiteOverrideForUrl(QStringLiteral("https://example.com/"), QStringLiteral("normal"));
    check(cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/y"), false) == QStringLiteral("normal"),
        "RAV-113: site override beats tab_links setting");

    cfg.setPeekEnabled(false);
    check(cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/y"), true) == QStringLiteral("normal")
            && cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/y"), false) == QStringLiteral("normal"),
        "RAV-113: peek disabled forces normal even with site override");

    cfg.setPeekEnabled(true);
    cfg.setPeekSiteOverrideForUrl(QStringLiteral("https://example.com/"), QStringLiteral("default"));
    check(cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://example.com/y"), false) == QStringLiteral("peek"),
        "RAV-113: clearing site override falls back to tab_links setting");

    // Hand-written subdomain override is honored and cleanly cleared by Site Controls.
    check(cfg.loadFromTomlStrings(QStringLiteral("[peek]\npinned_links = \"normal\"\n[peek.sites]\n\"www.example.com\" = \"peek\"\n")),
        "RAV-113: load hand-edited subdomain override");
    check(cfg.effectiveCrossSiteLinkBehavior(QStringLiteral("https://www.example.com/a"), true) == QStringLiteral("peek"),
        "RAV-113: hand-edited subdomain override wins");
    check(cfg.setPeekSiteOverrideForUrl(QStringLiteral("https://www.example.com/a"), QStringLiteral("default"))
            && cfg.peekSiteOverrideForUrl(QStringLiteral("https://www.example.com/a")).isEmpty(),
        "RAV-113: clearing via Site Controls removes hand-edited subdomain override");
}

void test_rav6_config_hot_reload_theme_bridge_and_fallback()
{
    // 1. Strict [theme], [tabs], [fallback] schema parity + invalid rejections.
    Ravel::RavelConfig cfg(false);
    check(cfg.themeMode() == QStringLiteral("system")
            && cfg.themeAccent() == QStringLiteral("system")
            && cfg.essentialGlow() == QStringLiteral("favicon")
            && cfg.linkOpenPosition() == QStringLiteral("below-active")
            && cfg.inheritFolder()
            && cfg.fallbackBrowser() == QStringLiteral("auto")
            && cfg.fallbackDomains().isEmpty()
            && cfg.fallbackAutoRedirect(),
        "RAV-6: RavelConfig defaults for [theme], [tabs], and [fallback] match spec");

    check(cfg.loadFromTomlStrings(QStringLiteral(R"TOML(
[theme]
mode = "light"
accent = "#3D6FE0"
glass_opacity = 0.72
glass_tint = "#F3F2F5"
font_family = "Inter Variable"

[tabs]
essential_glow = "workspace"
link_open_position = "top"
inherit_folder = false

[fallback]
browser = "chromium"
domains = [
    "Netflix.com",
    "*.Spotify.com",
    "netflix.com",
]
auto_redirect = false
)TOML")),
        "RAV-6: RavelConfig parses multi-line [fallback] domains and full [theme]/[tabs] fields");
    check(!cfg.darkMode()
            && cfg.accent() == QColor(QStringLiteral("#3D6FE0"))
            && std::abs(cfg.glassOpacity() - 0.72) < 0.001
            && cfg.glassColor() == QColor(QStringLiteral("#F3F2F5"))
            && cfg.fontFamily() == QStringLiteral("Inter Variable")
            && cfg.essentialGlow() == QStringLiteral("workspace")
            && cfg.linkOpenPosition() == QStringLiteral("top")
            && !cfg.inheritFolder()
            && cfg.fallbackBrowser() == QStringLiteral("chromium")
            && cfg.fallbackDomains() == QStringList({ QStringLiteral("netflix.com"), QStringLiteral("*.spotify.com") })
            && !cfg.fallbackAutoRedirect(),
        "RAV-6: parsed values and lowercase domain normalization match Rust ravel-ipc");

    QStringList const badConfigs = {
        QStringLiteral("[theme]\nmode = \"Dark\"\n"),
        QStringLiteral("[theme]\naccent = \"System\"\n"),
        QStringLiteral("[theme]\naccent = \"#fff\"\n"),
        QStringLiteral("[theme]\nglass_opacity = 1.5\n"),
        QStringLiteral("[theme]\nglass_opacity = -0.1\n"),
        QStringLiteral("[theme]\nglass_tint = \"blue\"\n"),
        QStringLiteral("[tabs]\nessential_glow = \"rainbow\"\n"),
        QStringLiteral("[tabs]\nessential_glow = \"Favicon\"\n"),
        QStringLiteral("[tabs]\nlink_open_position = \"middle\"\n"),
        QStringLiteral("[tabs]\ninherit_folder = TRUE\n"),
        QStringLiteral("[fallback]\nbrowser = \"   \"\n"),
        QStringLiteral("[fallback]\ndomains = [\"https://netflix.com\"]\n"),
        QStringLiteral("[fallback]\ndomains = [\"*.\"]\n"),
        QStringLiteral("[fallback]\ndomains = [\"\"]\n"),
        QStringLiteral("[fallback]\nauto_redirect = FALSE\n"),
    };
    for (QString const& bad : badConfigs) {
        check(!cfg.loadFromTomlStrings(bad), "RAV-6: RavelConfig strictly rejects invalid/uppercase TOML");
    }
    // RAV-6: unknown keys and sections are skipped with a warning, never applied, and never
    // knock the rest of the config back to defaults (parity with Rust from_toml_str_compat).
    check(loadsWithWarning(cfg, QStringLiteral("[Theme]\nmode = \"dark\"\n"), QStringLiteral("[Theme]")) && cfg.themeMode() != QStringLiteral("dark"),
        "RAV-6: RavelConfig ignores (never applies) uppercase section [Theme] with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[theme]\nunknown = true\n"), QStringLiteral("theme.unknown")),
        "RAV-6: RavelConfig ignores unknown [theme] key with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[Fallback]\nbrowser = \"firefox\"\n"), QStringLiteral("[Fallback]")),
        "RAV-6: RavelConfig ignores (never applies) uppercase section [Fallback] with a warning");
    check(loadsWithWarning(cfg, QStringLiteral("[fallback]\nunknown = 1\n"), QStringLiteral("fallback.unknown")),
        "RAV-6: RavelConfig ignores unknown [fallback] key with a warning");

    // 2. Include cycle protection & live QFileSystemWatcher atomic hot-reload (preserving previous valid config on error!).
    QTemporaryDir tempDir;
    auto const configHome = qgetenv("XDG_CONFIG_HOME");
    auto restoreConfigHome = qScopeGuard([&] { qputenv("XDG_CONFIG_HOME", configHome); });
    qputenv("XDG_CONFIG_HOME", tempDir.path().toUtf8());
    check(tempDir.isValid(), "RAV-6: created temp dir for dotfiles hot-reload tests");
    if (tempDir.isValid()) {
        auto atomicWrite = [](QString const& path, QByteArray const& bytes) {
            QSaveFile f(path);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
                return false;
            f.write(bytes);
            return f.commit();
        };

        // Cycle test: a.toml includes b.toml which includes a.toml -> terminates cleanly!
        QString const cycleA = tempDir.filePath(QStringLiteral("cycle-a.toml"));
        QString const cycleB = tempDir.filePath(QStringLiteral("cycle-b.toml"));
        atomicWrite(cycleA, "include = \"cycle-b.toml\"\n[colors]\naccent = \"#9ECE6A\"\n");
        atomicWrite(cycleB, "include = \"cycle-a.toml\"\n[colors]\ndanger = \"#E0AF68\"\n");
        QString const cycleCfg = tempDir.filePath(QStringLiteral("cycle-config.toml"));
        atomicWrite(cycleCfg, "[theme]\ninclude = \"cycle-a.toml\"\n");
        cfg.loadFromPaths(cycleCfg, QString(), false);
        check(cfg.lastConfigValid()
                && cfg.accent() == QColor(QStringLiteral("#9ECE6A"))
                && cfg.danger() == QColor(QStringLiteral("#E0AF68")),
            "RAV-6: [theme] include loads external palette and safely breaks include cycles");

        // Live QFileSystemWatcher hot-reload test on config.toml + theme.toml!
        QString const cfgPath = tempDir.filePath(QStringLiteral("config.toml"));
        QString const themePath = tempDir.filePath(QStringLiteral("theme.toml"));
        atomicWrite(cfgPath, "[sidebar]\nwidth = 280\n\n[theme]\nmode = \"dark\"\n");
        atomicWrite(themePath, "[colors]\naccent = \"#7AA2F7\"\n");

        Ravel::RavelConfig watchedCfg(false);
        watchedCfg.loadFromPaths(cfgPath, themePath, /*watchFiles=*/true);
        check(watchedCfg.sidebarWidth() == 280 && watchedCfg.darkMode()
                && watchedCfg.accent() == QColor(QStringLiteral("#7AA2F7"))
                && !watchedCfg.watchedDirectoriesForTesting().isEmpty(),
            "RAV-6: watched RavelConfig loads initial config.toml + theme.toml and watches parent dir");

        int reloadCount = 0;
        QString lastWarning;
        QObject::connect(&watchedCfg, &Ravel::RavelConfig::configChanged, &watchedCfg, [&]() { ++reloadCount; });
        QObject::connect(&watchedCfg, &Ravel::RavelConfig::configReloadWarning, &watchedCfg, [&](QString const& w) {
            lastWarning = w;
        });

        // Atomic save of config.toml -> switches live to light mode, width 340, essential_glow=os-theme!
        check(atomicWrite(
                  cfgPath,
                  "[sidebar]\nwidth = 340\n\n[theme]\nmode = \"light\"\n\n[tabs]\nessential_glow = \"os-theme\"\n"),
            "RAV-6: atomic QSaveFile edit of config.toml succeeds");
        QElapsedTimer waitTimer;
        waitTimer.start();
        while (waitTimer.elapsed() < 1500 && (watchedCfg.sidebarWidth() != 340 || watchedCfg.darkMode())) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(15);
        }
        check(watchedCfg.sidebarWidth() == 340 && !watchedCfg.darkMode()
                && watchedCfg.essentialGlow() == QStringLiteral("os-theme")
                && reloadCount >= 1,
            "RAV-6: QFileSystemWatcher hot-reloads config.toml atomically in real time");

        // Atomic save of theme.toml -> updates accent live!
        check(atomicWrite(themePath, "[colors]\naccent = \"#BB9AF7\"\n"),
            "RAV-6: atomic QSaveFile edit of theme.toml succeeds");
        waitTimer.restart();
        while (waitTimer.elapsed() < 1500 && watchedCfg.accent() != QColor(QStringLiteral("#BB9AF7"))) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(15);
        }
        check(watchedCfg.accent() == QColor(QStringLiteral("#BB9AF7")),
            "RAV-6: QFileSystemWatcher hot-reloads theme.toml live");

        // Broken TOML save -> MUST keep previous valid config (width 340, light mode, #BB9AF7) AND emit warning!
        lastWarning.clear();
        check(atomicWrite(cfgPath, "[sidebar\nwidth = 9999\n"),
            "RAV-6: write broken config.toml for rollback check");
        waitTimer.restart();
        while (waitTimer.elapsed() < 1500 && lastWarning.isEmpty()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(15);
        }
        check(!lastWarning.isEmpty()
                && !watchedCfg.lastConfigValid()
                && watchedCfg.sidebarWidth() == 340
                && !watchedCfg.darkMode()
                && watchedCfg.accent() == QColor(QStringLiteral("#BB9AF7")),
            "RAV-6: broken config.toml preserves previous valid settings and emits configReloadWarning");

        // Restore valid config.toml, then break theme.toml -> MUST preserve previous valid theme & emit warning!
        check(atomicWrite(
                  cfgPath,
                  "[sidebar]\nwidth = 340\n\n[theme]\nmode = \"light\"\n\n[tabs]\nessential_glow = \"os-theme\"\n"),
            "RAV-6: restore valid config.toml before broken theme.toml rollback test");
        waitTimer.restart();
        while (waitTimer.elapsed() < 1500 && !watchedCfg.lastConfigValid()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(15);
        }
        check(watchedCfg.lastConfigValid() && watchedCfg.accent() == QColor(QStringLiteral("#BB9AF7")),
            "RAV-6: watched RavelConfig recovers cleanly after config.toml is fixed");

        lastWarning.clear();
        check(atomicWrite(themePath, "[colors\naccent = \"#123456\"\n"),
            "RAV-6: write syntax-broken theme.toml");
        waitTimer.restart();
        while (waitTimer.elapsed() < 1500 && lastWarning.isEmpty()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(15);
        }
        check(!lastWarning.isEmpty()
                && lastWarning.contains(QStringLiteral("theme.toml"))
                && !watchedCfg.lastConfigValid()
                && watchedCfg.sidebarWidth() == 340
                && !watchedCfg.darkMode()
                && watchedCfg.accent() == QColor(QStringLiteral("#BB9AF7")),
            "RAV-6: broken theme.toml preserves previous valid config/theme and emits configReloadWarning");

        check(atomicWrite(cfgPath, "[sidebar]\nwidth = 376\n[automation.spaces.test]\nlogins = \"sandboxed\"\n"),
            "change Space settings while the theme is broken");
        watchedCfg.reload();
        check(watchedCfg.sidebarWidth() == 376 && watchedCfg.spaceLoginsMode("test") == "sandboxed"
                && watchedCfg.accent() == QColor("#BB9AF7"),
            "A broken theme does not roll back new Space settings");
        QTemporaryDir outside;
        QString const remote = outside.filePath("outside.toml");
        check(atomicWrite(remote, "[colors]\naccent = \"#112233\"\n")
                && QFile::link(remote, tempDir.filePath("escape.toml"))
                && atomicWrite(themePath, "include = \"escape.toml\"\n"),
            "set up a theme link leaving the configuration folder");
        watchedCfg.reload();
        check(!watchedCfg.lastConfigValid() && watchedCfg.accent() == QColor("#BB9AF7"),
            "A symlink cannot take a theme include outside the allowed folders");

        // FIFO & oversized file guards (Must-Fix 2): must NEVER hang on a FIFO and must reject >256 KiB theme files!
        QString const fifoPath = tempDir.filePath(QStringLiteral("trap-fifo.toml"));
        QByteArray const fifoEncoded = QFile::encodeName(fifoPath);
        check(::mkfifo(fifoEncoded.constData(), 0600) == 0, "RAV-6: created POSIX FIFO for non-blocking file guard test");
        QString const fifoCfgPath = tempDir.filePath(QStringLiteral("fifo-config.toml"));
        atomicWrite(fifoCfgPath, "[theme]\ninclude = \"trap-fifo.toml\"\n");
        Ravel::RavelConfig fifoCfg(false);
        QElapsedTimer fifoTimer;
        fifoTimer.start();
        fifoCfg.loadFromPaths(fifoCfgPath, QString(), false);
        check(fifoTimer.elapsed() < 1000
                && !fifoCfg.lastConfigValid()
                && fifoCfg.lastConfigError().contains(QStringLiteral("regular file")),
            "RAV-6: [theme] include pointing at a FIFO is rejected immediately without hanging");

        QString const hugeThemePath = tempDir.filePath(QStringLiteral("huge-theme.toml"));
        QByteArray hugePayload("[colors]\naccent = \"#9ECE6A\"\n# ");
        hugePayload.append(QByteArray(270 * 1024, 'x'));
        atomicWrite(hugeThemePath, hugePayload);
        QString const hugeCfgPath = tempDir.filePath(QStringLiteral("huge-config.toml"));
        atomicWrite(hugeCfgPath, "[theme]\ninclude = \"huge-theme.toml\"\n");
        Ravel::RavelConfig hugeCfg(false);
        hugeCfg.loadFromPaths(hugeCfgPath, QString(), false);
        check(!hugeCfg.lastConfigValid()
                && hugeCfg.lastConfigError().contains(QStringLiteral("exceeds maximum size")),
            "RAV-6: oversized (>256 KiB) theme include is rejected cleanly by bounded reader");
    }

    // 3. SystemThemeBridge portal parsing & precedence tests.
    check(!Ravel::SystemThemeBridge::parsePortalColorScheme(0).has_value(),
        "RAV-6: portal color-scheme 0 maps to no preference");
    check(Ravel::SystemThemeBridge::parsePortalColorScheme(1) == std::optional<bool>(true),
        "RAV-6: portal color-scheme 1 maps to dark");
    check(Ravel::SystemThemeBridge::parsePortalColorScheme(2) == std::optional<bool>(false),
        "RAV-6: portal color-scheme 2 maps to light");
    QColor const parsedAccent = Ravel::SystemThemeBridge::parsePortalAccentColor(0.2, 0.4, 0.8);
    check(parsedAccent.isValid() && parsedAccent.blue() > parsedAccent.red(),
        "RAV-6: portal accent-color (ddd) converts cleanly to QColor");
    check(!Ravel::SystemThemeBridge::parsePortalAccentColor(1.5, 0.0, 0.0).isValid()
            && !Ravel::SystemThemeBridge::parsePortalAccentColor(-0.1, 0.5, 0.5).isValid(),
        "RAV-6: portal accent-color rejects out-of-range channels");
    QColor const variantAccent = Ravel::SystemThemeBridge::parsePortalAccentVariant(QVariantList { 0.5, 0.25, 0.75 });
    check(variantAccent.isValid(), "RAV-6: parsePortalAccentVariant parses RGB list cleanly");

    Ravel::RavelConfig osCfg(false);
    Ravel::SystemThemeBridge bridge;
    bridge.bindAndStart(&osCfg);
    bridge.setPortalValuesForTesting(false, QColor(QStringLiteral("#E0AF68")));
    check(!osCfg.darkMode() && osCfg.accent() == QColor(QStringLiteral("#E0AF68"))
            && osCfg.osAccent() == QColor(QStringLiteral("#E0AF68")),
        "RAV-6: SystemThemeBridge pushes OS light mode and accent when mode=system & accent=system");
    osCfg.setThemeMode(QStringLiteral("dark"));
    check(osCfg.darkMode(), "RAV-6: explicit theme.mode=dark overrides OS portal light mode");
    osCfg.setThemeMode(QStringLiteral("system"));
    check(!osCfg.darkMode(), "RAV-6: switching back to theme.mode=system restores OS portal light mode");
    bridge.setPortalValuesForTesting(true, QColor(QStringLiteral("#9ECE6A")));
    check(osCfg.darkMode() && osCfg.accent() == QColor(QStringLiteral("#9ECE6A")),
        "RAV-6: live OS portal change updates RavelConfig darkMode and accent instantaneously");
    bridge.clearTestingOverrides();

    // RAV-53: the desktop's reduce-animations switch.
    check(Ravel::SystemThemeBridge::parseEnableAnimationsVariant(QVariant(true)) == std::optional<bool>(true)
            && Ravel::SystemThemeBridge::parseEnableAnimationsVariant(QVariant(false)) == std::optional<bool>(false)
            && Ravel::SystemThemeBridge::parseEnableAnimationsVariant(QVariant(QStringLiteral("false"))) == std::optional<bool>(false)
            && !Ravel::SystemThemeBridge::parseEnableAnimationsVariant(QVariant()).has_value(),
        "RAV-53: portal enable-animations parses true/false and ignores junk");
    check(Ravel::SystemThemeBridge::parseKdeAnimationFactor(QVariant(QStringLiteral("0"))) == std::optional<bool>(false)
            && Ravel::SystemThemeBridge::parseKdeAnimationFactor(QVariant(0.0)) == std::optional<bool>(false)
            && Ravel::SystemThemeBridge::parseKdeAnimationFactor(QVariant(QStringLiteral("0.5"))) == std::optional<bool>(true)
            && Ravel::SystemThemeBridge::parseKdeAnimationFactor(QVariant(1)) == std::optional<bool>(true)
            && !Ravel::SystemThemeBridge::parseKdeAnimationFactor(QVariant(QStringLiteral("fast"))).has_value()
            && !Ravel::SystemThemeBridge::parseKdeAnimationFactor(QVariant(-1)).has_value(),
        "RAV-53: KDE AnimationDurationFactor 0 means off, other numbers on, junk unknown");
    {
        QTemporaryDir kdeDir;
        QString const kdePath = kdeDir.filePath(QStringLiteral("kdeglobals"));
        auto writeKde = [&](QByteArray const& body) {
            QFile f(kdePath);
            check(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "RAV-53: kdeglobals fixture writable");
            f.write(body);
        };
        writeKde("[General]\nAnimationDurationFactor=1\n\n[KDE]\nLookAndFeelPackage=org.kde.breeze\nAnimationDurationFactor=0\n");
        check(Ravel::SystemThemeBridge::readKdeGlobalsAnimations(kdePath) == std::optional<bool>(false),
            "RAV-53: kdeglobals [KDE] AnimationDurationFactor=0 reads as off (other groups ignored)");
        writeKde("[KDE]\nAnimationDurationFactor[$i]=0.25\n");
        check(Ravel::SystemThemeBridge::readKdeGlobalsAnimations(kdePath) == std::optional<bool>(true),
            "RAV-53: kdeglobals factor with an immutable marker reads as on");
        writeKde("[KDE]\nSingleClick=false\n");
        check(!Ravel::SystemThemeBridge::readKdeGlobalsAnimations(kdePath).has_value()
                && !Ravel::SystemThemeBridge::readKdeGlobalsAnimations(kdeDir.filePath(QStringLiteral("missing"))).has_value(),
            "RAV-53: no factor or no file means unknown");
    }
    using OB = std::optional<bool>;
    check(Ravel::SystemThemeBridge::combineAnimationSources(OB(true), std::nullopt, OB(false), /*kdeDesktop=*/true) == OB(false)
            && Ravel::SystemThemeBridge::combineAnimationSources(OB(false), std::nullopt, std::nullopt) == OB(false)
            && Ravel::SystemThemeBridge::combineAnimationSources(OB(true), OB(false), std::nullopt) == OB(false)
            && Ravel::SystemThemeBridge::combineAnimationSources(OB(true), OB(true), OB(false), true) == OB(true)
            && Ravel::SystemThemeBridge::combineAnimationSources(std::nullopt, std::nullopt, OB(true)) == OB(true)
            && Ravel::SystemThemeBridge::combineAnimationSources(std::nullopt, std::nullopt, OB(false)) == OB(false)
            && !Ravel::SystemThemeBridge::combineAnimationSources(std::nullopt, std::nullopt, std::nullopt).has_value(),
        "RAV-53: any source turning animations off wins; the KDE portal beats kdeglobals; nothing known is unknown");
    check(Ravel::SystemThemeBridge::combineAnimationSources(OB(true), std::nullopt, OB(false), /*kdeDesktop=*/false) == OB(true),
        "RAV-53: a stale kdeglobals on a non-KDE desktop can't override GNOME's answer");

    // 4. FallbackLauncher domain matching, strict URL allowlist, anti-recursion, and fake stub launch!
    check(Ravel::FallbackLauncher::domainMatchesPattern(QStringLiteral("netflix.com"), QStringLiteral("netflix.com"))
            && Ravel::FallbackLauncher::domainMatchesPattern(QStringLiteral("www.netflix.com"), QStringLiteral("netflix.com"))
            && !Ravel::FallbackLauncher::domainMatchesPattern(QStringLiteral("evil-netflix.com"), QStringLiteral("netflix.com"))
            && !Ravel::FallbackLauncher::domainMatchesPattern(QStringLiteral("notnetflix.com"), QStringLiteral("netflix.com"))
            && Ravel::FallbackLauncher::domainMatchesPattern(QStringLiteral("open.spotify.com"), QStringLiteral("*.spotify.com"))
            && Ravel::FallbackLauncher::domainMatchesPattern(QStringLiteral("spotify.com"), QStringLiteral("*.spotify.com"))
            && !Ravel::FallbackLauncher::domainMatchesPattern(QStringLiteral("evil-spotify.com"), QStringLiteral("*.spotify.com")),
        "RAV-6: FallbackLauncher domain matching supports exact + subdomains and rejects evil-netflix.com");

    QString normUrl;
    check(Ravel::FallbackLauncher::isLaunchableHttpUrl(QStringLiteral("https://netflix.com/watch/42"), normUrl)
            && normUrl == QStringLiteral("https://netflix.com/watch/42"),
        "RAV-6: FallbackLauncher allows valid https:// URL");
    check(Ravel::FallbackLauncher::isLaunchableHttpUrl(QStringLiteral("http://localhost:8080/app"), normUrl),
        "RAV-6: FallbackLauncher allows valid http:// URL");
    for (QString const& unsafe : {
             QStringLiteral("file:///etc/passwd"),
             QStringLiteral("javascript:alert(1)"),
             QStringLiteral("data:text/html,<h1>x</h1>"),
             QStringLiteral("--new-window"),
             QStringLiteral("https://example.com\n--evil"),
             QStringLiteral("https://user:pass@netflix.com/watch"),
             QStringLiteral("https://evil.com\\@netflix.com/"),
             QStringLiteral("https://netflix.com:0/watch"),
             QStringLiteral("about:blank"),
             QString(),
         }) {
        check(!Ravel::FallbackLauncher::isLaunchableHttpUrl(unsafe, normUrl),
            "RAV-6 / RAV-497: FallbackLauncher rejects non-http(s) / userinfo / backslash / :0 / flag / control URL");
    }
    check(Ravel::FallbackLauncher::instance()->hostForUrl(QStringLiteral("https://\u0430pple.com/")) == QStringLiteral("xn--pple-43d.com"),
        "RAV-497 (DIFF-04): FallbackLauncher::hostForUrl returns ASCII punycode");

    check(Ravel::FallbackLauncher::isSelfExecutable(QStringLiteral("/usr/bin/ravel"))
            && Ravel::FallbackLauncher::isSelfExecutable(QStringLiteral("/tmp/ravel-shell"))
            && Ravel::FallbackLauncher::isSelfExecutable(QStringLiteral("/usr/bin/xdg-open")),
        "RAV-6: FallbackLauncher anti-recursion detects ravel, ravel-shell, and xdg-open");

    QTemporaryDir binDir;
    check(binDir.isValid(), "RAV-6: created isolated bin dir for stub fallback browser test");
    if (binDir.isValid()) {
        QString const logFile = binDir.filePath(QStringLiteral("launched.log"));
        QString const stubFirefox = binDir.filePath(QStringLiteral("firefox"));
        QString const fakeRavel = binDir.filePath(QStringLiteral("ravel-shell"));
        QString const fakeXdgOpen = binDir.filePath(QStringLiteral("xdg-open"));
        for (QString const& disallowed : { fakeRavel, fakeXdgOpen }) {
            QFile f(disallowed);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                f.write("#!/bin/sh\nexit 0\n");
                f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            }
        }
        check(Ravel::FallbackLauncher::resolveBrowserProgram(QStringLiteral("ravel-shell"), { binDir.path() }).isEmpty()
                && Ravel::FallbackLauncher::resolveBrowserProgram(fakeRavel, { binDir.path() }).isEmpty()
                && Ravel::FallbackLauncher::resolveBrowserProgram(QStringLiteral("xdg-open"), { binDir.path() }).isEmpty()
                && Ravel::FallbackLauncher::resolveBrowserProgram(fakeXdgOpen, { binDir.path() }).isEmpty(),
            "RAV-6: FallbackLauncher refuses to resolve ravel-shell and xdg-open (zero infinite recursion)");

        {
            QFile f(stubFirefox);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QByteArray script = "#!/bin/sh\nprintf '%s\\n' \"$1\" >> \"" + logFile.toUtf8() + "\"\n";
                f.write(script);
                f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            }
        }
        check(Ravel::FallbackLauncher::resolveBrowserProgram(QStringLiteral("auto"), { binDir.path() }) == stubFirefox,
            "RAV-6: FallbackLauncher auto-detect resolves stub firefox in isolated PATH");

        auto* globalCfg = Ravel::RavelConfig::instance();
        globalCfg->loadFromTomlStrings(QStringLiteral(
            "[fallback]\nbrowser = \"auto\"\ndomains = [\"netflix.com\", \"*.spotify.com\"]\nauto_redirect = true\n"));
        auto* launcher = Ravel::FallbackLauncher::instance();
        launcher->setSearchPathsForTesting({ binDir.path() });

        QString launchedHost;
        QString launchedBrowser;
        bool launchedAuto = false;
        bool launchedFromNewTab = false;
        int launchedSourceTabId = -1;
        bool launchedActivate = true;
        auto conn = QObject::connect(
            launcher,
            &Ravel::FallbackLauncher::fallbackLaunched,
            [&](QString const& h, QString const& b, QString const&, bool a, bool fromNew, int srcId, bool act) {
                launchedHost = h;
                launchedBrowser = b;
                launchedAuto = a;
                launchedFromNewTab = fromNew;
                launchedSourceTabId = srcId;
                launchedActivate = act;
            });

        // 1-click launch
        check(launcher->openInFallback(QStringLiteral("https://figma.com/file/1")),
            "RAV-6: 1-click openInFallback launches stub browser cleanly");
        check(launchedHost == QStringLiteral("figma.com")
                && launchedBrowser == QStringLiteral("Firefox")
                && !launchedAuto
                && !launchedFromNewTab,
            "RAV-6: 1-click openInFallback emits fallbackLaunched with host and display name");

        // Auto-redirect via TabManager::navigateActive("netflix.com") -> fromNewTab == false!
        Ravel::TabManager tabMgr;
        int const tabId = tabMgr.createTab(QStringLiteral("https://example.com"), true);
        tabMgr.navigateActive(QStringLiteral("netflix.com"));
        check(launchedHost == QStringLiteral("netflix.com") && launchedAuto && !launchedFromNewTab,
            "RAV-6: TabManager::navigateActive auto-redirects configured fallback domain as active-tab nav");
        check(tabMgr.tabById(tabId)->url == QStringLiteral("https://example.com"),
            "RAV-6: auto-redirect leaves active Ravel tab untouched");

        // Auto-redirect via middle-click openUrlFromSource -> preserves fromNewTab=true, sourceTabId, activate=false!
        QString const next = QStringLiteral("https://netflix.com/watch/99");
        check(!launcher->tryAutoRedirect(next, true, tabId, false, false, true), "Repeat auto-redirect waits for cooldown");
        int const other = tabMgr.createTab(QStringLiteral("https://example.org"), false);
        check(!launcher->tryAutoRedirect(next, true, other, false, false, false), "No redirect without user activation");
        check(!launcher->tryAutoRedirect(next, true, other, false, true, true), "No redirect from a private tab");
        int const midResult = tabMgr.openUrlFromSource(next, false, other, false, true);
        check(midResult == -1
                && launchedHost == QStringLiteral("netflix.com")
                && launchedAuto
                && launchedFromNewTab
                && launchedSourceTabId == other
                && !launchedActivate
                && tabMgr.rowCount() == 2
                && tabMgr.activeUrl() == QStringLiteral("https://example.com"),
            "RAV-6: middle-click auto-redirect preserves new-tab origin metadata and leaves active tab untouched");

        // "Keep in Ravel" one-shot bypass allows navigation in Ravel once!
        launcher->allowUrlOnce(QStringLiteral("https://netflix.com"));
        launchedHost.clear();
        tabMgr.navigateActive(QStringLiteral("https://netflix.com"));
        check(launchedHost.isEmpty() && tabMgr.tabById(tabId)->url == QStringLiteral("https://netflix.com"),
            "RAV-6: allowUrlOnce (Keep in Ravel) lets the user open a fallback URL inside Ravel");

        // Disable for site removes the domain rule!
        check(launcher->disableDomainForSite(QStringLiteral("netflix.com"))
                && !launcher->matchesConfiguredDomain(QStringLiteral("https://netflix.com")),
            "RAV-6: disableDomainForSite removes matching domain from fallback rules");

        // Verify stub script actually received argv[1] without shell expansion!
        QElapsedTimer logWait;
        logWait.start();
        QByteArray logBytes;
        while (logWait.elapsed() < 1500) {
            QFile lf(logFile);
            if (lf.open(QIODevice::ReadOnly)) {
                logBytes = lf.readAll();
                if (logBytes.contains("https://figma.com/file/1") && logBytes.contains("https://netflix.com"))
                    break;
            }
            QThread::msleep(20);
        }
        check(logBytes.contains("https://figma.com/file/1") && logBytes.contains("https://netflix.com"),
            "RAV-6: fake stub browser script received exact validated URLs via QProcess::startDetached");

        QObject::disconnect(conn);
        launcher->clearTestingOverrides();
        globalCfg->loadFromTomlStrings(QString());
    }
}

void test_rav33_internal_settings_tab_plumbing()
{
    using Ravel::RavelConfig;
    using Ravel::TabEntry;
    using Ravel::TabManager;

    // 1. URL grammar & alias parsing (§4.3)
    check(TabManager::internalPageForUrl(QStringLiteral("ravel://settings")) == QStringLiteral("settings")
            && TabManager::internalPageForUrl(QStringLiteral("RAVEL://Settings/")) == QStringLiteral("settings")
            && TabManager::internalPageForUrl(QStringLiteral("ravel://settings#fallback")) == QStringLiteral("settings")
            && TabManager::internalSectionForUrl(QStringLiteral("ravel://settings#fallback")) == QStringLiteral("fallback")
            && TabManager::internalSectionForUrl(QStringLiteral("ravel://settings#passwords")) == QStringLiteral("passwords")
            && TabManager::internalPageForUrl(QStringLiteral("about:settings")) == QStringLiteral("settings")
            && TabManager::internalPageForUrl(QStringLiteral("about:preferences")) == QStringLiteral("settings")
            && TabManager::internalPageForUrl(QStringLiteral("chrome://settings")) == QStringLiteral("settings"),
        "RAV-33: internalPageForUrl and internalSectionForUrl accept ravel://settings and aliases");

    // RAV-51: /page[/sub]#setting routes, legacy #section rewrite, unsafe paths fall back to General.
    check(TabManager::internalPageForUrl(QStringLiteral("ravel://settings/appearance#theme-mode")) == QStringLiteral("settings")
            && TabManager::internalSectionForUrl(QStringLiteral("ravel://settings/appearance#theme-mode")) == QStringLiteral("appearance")
            && TabManager::internalAnchorForUrl(QStringLiteral("ravel://settings/appearance#theme-mode")) == QStringLiteral("theme-mode")
            && TabManager::internalSectionForUrl(QStringLiteral("ravel://settings#import")) == QStringLiteral("general/import")
            && TabManager::normalizeInternalUrl(QStringLiteral("ravel://settings#search")) == QStringLiteral("ravel://settings/general#search-engine")
            && TabManager::normalizeInternalUrl(QStringLiteral("ravel://settings")) == QStringLiteral("ravel://settings/general")
            && TabManager::normalizeInternalUrl(QStringLiteral("ravel://settings/evil")) == QStringLiteral("ravel://settings/general")
            && TabManager::normalizeInternalUrl(QStringLiteral("ravel://settings/../general")) == QStringLiteral("ravel://settings/general")
            && TabManager::internalPageForUrl(QStringLiteral("ravel://settings@evil.com/general")).isEmpty()
            && TabManager::settingsUrlForRoute(QStringLiteral("about/licenses")) == QStringLiteral("ravel://settings/about/licenses"),
        "RAV-51: settings routes, legacy rewrite and unsafe-path fallback");

    {
        RavelConfig histCfg(false);
        TabManager histTm;
        histTm.setConfigForTesting(&histCfg);
        int const hs = histTm.openSettings(QStringLiteral("general"));
        int aboutToMove = 0;
        QObject::connect(&histTm, &TabManager::settingsHistoryAboutToMove, [&](int id) {
            if (id == hs)
                ++aboutToMove;
        });
        bool const freshNoBack = !histTm.settingsCanGoBack(hs) && !histTm.activeCanGoBack();
        histTm.settingsNavigate(hs, QStringLiteral("appearance"));
        histTm.settingsSaveViewState(hs, 240.0, QString());
        histTm.settingsNavigate(hs, QStringLiteral("tabs"));
        bool const repick = !histTm.settingsNavigate(hs, QStringLiteral("tabs"));
        bool const len3 = histTm.settingsHistoryLength(hs) == 3 && histTm.activeCanGoBack();
        histTm.goBack();
        bool const backToAppearance = histTm.activeUrl() == QStringLiteral("ravel://settings/appearance")
            && histTm.settingsViewState(hs).value(QStringLiteral("scrollY")).toReal() == 240.0
            && histTm.activeCanGoForward();
        histTm.settingsBack(hs);
        bool const atGeneral = histTm.activeUrl() == QStringLiteral("ravel://settings/general") && !histTm.settingsCanGoBack(hs);
        bool const noUnderflow = !histTm.settingsBack(hs);
        histTm.goForward();
        bool const fwd = histTm.activeUrl() == QStringLiteral("ravel://settings/appearance");
        histTm.openSettings(QStringLiteral("media"));
        bool const dropped = !histTm.settingsCanGoForward(hs) && histTm.settingsHistoryLength(hs) == 3
            && histTm.activeUrl() == QStringLiteral("ravel://settings/media");
        for (int i = 0; i < 80; ++i)
            histTm.settingsNavigate(hs, (i % 2) ? QStringLiteral("tabs") : QStringLiteral("about"));
        bool const capped = histTm.settingsHistoryLength(hs) == 50;
        check(freshNoBack && repick && len3 && backToAppearance && atGeneral && noUnderflow && fwd && dropped && capped && aboutToMove >= 6,
            "RAV-51: per-tab Settings history (push, back with scroll, forward, drop forward, cap 50)");
    }

    check(TabManager::internalPageForUrl(QStringLiteral("ravel://nope")).isEmpty()
            && TabManager::isInternalUrl(QStringLiteral("ravel://nope")),
        "RAV-33: unknown ravel://nope is recognized as internal but has empty page");

    // 2. ShellHandoff rejects ravel://settings & aliases
    QString handoffOut;
    check(!Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("ravel://settings"), handoffOut)
            && !Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("about:settings"), handoffOut)
            && !Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("chrome://settings"), handoffOut),
        "RAV-33: ShellHandoff::validateHandoffUrl rejects ravel://settings and aliases");

    // 3. openSettings reuse per Space, create in another Space, global Essential reuse, toggleSettings MRU return
    RavelConfig cfg(false);
    TabManager tabMgr;
    tabMgr.setConfigForTesting(&cfg);

    int const web1 = tabMgr.createTab(QStringLiteral("https://example.com"), true);
    int const web2 = tabMgr.createTab(QStringLiteral("https://mozilla.org"), true);
    check(tabMgr.activeTabId() == web2, "RAV-33: web2 is active before opening settings");

    int const s1 = tabMgr.openSettings(QStringLiteral("tabs"));
    check(s1 >= 0 && tabMgr.activeTabId() == s1
            && tabMgr.activeInternalPage() == QStringLiteral("settings")
            && tabMgr.activeUrl() == QStringLiteral("ravel://settings/tabs")
            && tabMgr.tabById(s1)->title == QStringLiteral("Settings")
            && tabMgr.tabById(s1)->faviconSource == QStringLiteral("qrc:/qt/qml/Ravel/Shell/icons/settings-tab.svg")
            && tabMgr.tabById(s1)->isLoaded,
        "RAV-33: openSettings creates Settings tab with section, title, icon, and isLoaded");

    // Calling openSettings again in the same Space reuses s1 and updates section
    int const s1Again = tabMgr.openSettings(QStringLiteral("media"));
    check(s1Again == s1 && tabMgr.activeUrl() == QStringLiteral("ravel://settings/media"),
        "RAV-33: openSettings reuses existing Settings tab in same Space");

    // toggleSettings returns to MRU tab (web2), keeping Settings tab open
    bool const openedNow = tabMgr.toggleSettings();
    check(!openedNow && tabMgr.activeTabId() == web2 && tabMgr.tabById(s1) != nullptr,
        "RAV-33: toggleSettings returns to MRU previous tab and keeps Settings tab open");
    Q_UNUSED(web1);

    // Another Space creates its own Settings tab
    QString const ws2 = tabMgr.createWorkspace(QStringLiteral("Work"));
    tabMgr.switchWorkspace(ws2);
    int const s2 = tabMgr.openSettings();
    check(s2 >= 0 && s2 != s1 && tabMgr.tabById(s2)->workspaceId == ws2,
        "RAV-33: openSettings creates a separate Settings tab in another Space");

    // Promote s1 to Essential -> global Essential reuse in a third Space!
    tabMgr.setTabEssential(s1, true);
    QString const ws3 = tabMgr.createWorkspace(QStringLiteral("Personal"));
    tabMgr.switchWorkspace(ws3);
    int const s3 = tabMgr.openSettings(QStringLiteral("fallback"));
    check(s3 == s1 && tabMgr.activeUrl() == QStringLiteral("ravel://settings/fallback"),
        "RAV-33: openSettings reuses an Essential Settings tab globally");

    // 4. navigateActive behaviors
    TabManager navTm;
    navTm.setConfigForTesting(&cfg);
    int const emptyTab = navTm.createTab(QString(), true);
    navTm.navigateActive(QStringLiteral("ravel://settings#appearance"));
    check(navTm.rowCount() == 1 && navTm.activeTabId() == emptyTab
            && navTm.activeInternalPage() == QStringLiteral("settings")
            && navTm.activeUrl() == QStringLiteral("ravel://settings/appearance"),
        "RAV-33: navigateActive('ravel://settings') converts empty New Tab in place");

    // Navigate away from Settings to a web URL -> clears internalPage, sets initialUrl
    navTm.navigateActive(QStringLiteral("https://example.org"));
    check(navTm.activeTabId() == emptyTab
            && navTm.activeInternalPage().isEmpty()
            && navTm.tabById(emptyTab)->initialUrl == QStringLiteral("https://example.org"),
        "RAV-33: navigateActive(web URL) on Settings tab clears internalPage and sets initialUrl");

    // Navigate to ravel://settings on a web tab -> opens another tab, leaving web tab untouched
    navTm.navigateActive(QStringLiteral("ravel://settings"));
    check(navTm.rowCount() == 2
            && navTm.activeTabId() != emptyTab
            && navTm.activeInternalPage() == QStringLiteral("settings")
            && navTm.tabById(emptyTab)->url == QStringLiteral("https://example.org"),
        "RAV-33: navigateActive('ravel://settings') on web tab opens separate Settings tab");

    // Unknown ravel://nope emits toast and does not navigate
    QString errorToast;
    QObject::connect(&navTm, &TabManager::internalPageErrorToast, [&](QString const& m) { errorToast = m; });
    int const activeBeforeNope = navTm.activeTabId();
    navTm.navigateActive(QStringLiteral("ravel://nope"));
    check(!errorToast.isEmpty() && navTm.activeTabId() == activeBeforeNope && navTm.rowCount() == 2,
        "RAV-33: ravel://nope emits error toast and does not navigate");

    // 5. Security & no-ops on internal tabs
    int const settingsId = navTm.activeTabId();
    check(navTm.openUrlFromSource(QStringLiteral("ravel://settings"), true, emptyTab) == -1,
        "RAV-33: openUrlFromSource rejects ravel://settings");
    check(navTm.openUrlFromSource(QStringLiteral("about:settings"), true, emptyTab) == -1,
        "RAV-33: openUrlFromSource rejects about:settings");
    check(navTm.webViewForTab(settingsId) == nullptr,
        "RAV-33: webViewForTab(settings) is nullptr");
    check(!navTm.unloadTab(settingsId) && navTm.tabById(settingsId)->isLoaded,
        "RAV-33: unloadTab is a no-op on Settings tab");
    check(navTm.duplicateTab(settingsId) == settingsId && navTm.rowCount() == 2,
        "RAV-33: duplicateTab activates existing Settings tab without creating a duplicate");
    check(!navTm.toggleTabMuted(settingsId),
        "RAV-33: toggleTabMuted is a no-op on Settings tab");

    // 6. Session round-trip keeps ravel://settings#tabs, title=="Settings", isLoaded==true even with deferAllTabs
    navTm.setInternalPageSection(settingsId, QStringLiteral("tabs"));
    QJsonObject const saved = navTm.serializeSessionToJson();
    TabManager restored;
    restored.setConfigForTesting(&cfg);
    check(restored.restoreSessionFromJson(saved, /*deferAllTabs=*/true),
        "RAV-33: session restore succeeds");
    TabEntry const* restoredSettings = restored.tabById(settingsId);
    check(restoredSettings != nullptr
            && restoredSettings->internalPage == QStringLiteral("settings")
            && restoredSettings->url == QStringLiteral("ravel://settings/tabs")
            && restoredSettings->title == QStringLiteral("Settings")
            && restoredSettings->isLoaded,
        "RAV-33: session round-trip preserves ravel://settings#tabs, title, and isLoaded even under deferAllTabs");

    // 7. Auto-archive closes idle Settings tab without adding it to Archive
    TabManager archTm;
    archTm.setConfigForTesting(&cfg);
    int const keepWeb = archTm.createTab(QStringLiteral("https://example.com"), true);
    int const idleSettings = archTm.openSettings(QStringLiteral("appearance"));
    archTm.activateTab(keepWeb);
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    archTm.setTabLastActiveMsForTesting(idleSettings, nowMs - (24LL * 3600LL * 1000LL));
    int const archivedCountBefore = archTm.archivedCount();
    archTm.runAutoArchivePass(nowMs);
    check(archTm.tabById(idleSettings) == nullptr && archTm.archivedCount() == archivedCountBefore,
        "RAV-33: auto-archive closes idle Settings tab without adding to Archive");

    // 8. RAV-37 regressions:
    //    - ravel://settings#automation round-trips cleanly across internalSectionForUrl, normalizeInternalUrl,
    //      openSettings, and setInternalPageSection (appearance -> automation -> tabs never snaps back!).
    //    - ensureAutomationSpace sets empty icon ("") and configures RavelConfig defaults BEFORE workspacesChanged().
    //    - restoreSessionFromJson auto-heals legacy automation workspace icon "sparkle" back to "".
    check(TabManager::internalSectionForUrl(QStringLiteral("ravel://settings#automation")) == QStringLiteral("automation")
            && TabManager::normalizeInternalUrl(QStringLiteral("ravel://settings#automation")) == QStringLiteral("ravel://settings/automation"),
        "RAV-37: ravel://settings#automation round-trips cleanly");

    RavelConfig autoCfg(false);
    TabManager autoTm;
    autoTm.setConfigForTesting(&autoCfg);
    int const autoSettingsId = autoTm.openSettings(QStringLiteral("appearance"));
    check(autoTm.activeUrl() == QStringLiteral("ravel://settings/appearance"),
        "RAV-37: openSettings('appearance') starts at #appearance");
    autoTm.setInternalPageSection(autoSettingsId, QStringLiteral("automation"));
    check(autoTm.activeUrl() == QStringLiteral("ravel://settings/automation"),
        "RAV-37: setInternalPageSection('automation') keeps #automation fragment");
    autoTm.setInternalPageSection(autoSettingsId, QStringLiteral("tabs"));
    check(autoTm.activeUrl() == QStringLiteral("ravel://settings/tabs"),
        "RAV-37: navigating appearance -> automation -> tabs stays on #tabs without snapping back");
    int const openAutoReused = autoTm.openSettings(QStringLiteral("automation"));
    check(openAutoReused == autoSettingsId && autoTm.activeUrl() == QStringLiteral("ravel://settings/automation"),
        "RAV-37: openSettings('automation') navigates to #automation cleanly");

    bool defaultsReadyOnSignal = false;
    QObject::connect(&autoTm, &TabManager::workspacesChanged, [&]() {
        if (autoTm.hasAutomationSpace()) {
            defaultsReadyOnSignal = (autoCfg.rawSpaceAutomationPolicy(QStringLiteral("automation")).has_value()
                && autoCfg.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("read-only")
                && !autoCfg.spaceAutomationAllowAuth(QStringLiteral("automation")));
        }
    });
    QString const autoWsId = autoTm.ensureAutomationSpace();
    QString autoWsIcon = QStringLiteral("unset");
    for (auto const& ws : autoTm.workspaces()) {
        if (ws.id == autoWsId)
            autoWsIcon = ws.icon;
    }
    check(autoWsId == QStringLiteral("automation")
            && autoWsIcon.isEmpty()
            && defaultsReadyOnSignal,
        "RAV-37/RAV-127: ensureAutomationSpace uses empty icon and configures read-only + signed-in off defaults before workspacesChanged()");

    // RAV-127: Existing saved allow_agent_auth = true must NOT be overwritten by ensureAutomationSpace().
    {
        RavelConfig existingCfg(false);
        existingCfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("read-only"));
        existingCfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), true);
        TabManager existingTm;
        existingTm.setConfigForTesting(&existingCfg);
        QString const existingAutoId = existingTm.ensureAutomationSpace();
        check(existingAutoId == QStringLiteral("automation")
                && existingCfg.spaceAutomationAllowAuth(QStringLiteral("automation")),
            "RAV-127: ensureAutomationSpace preserves existing allow_agent_auth=true");
        // Calling again when the Space already exists also leaves it intact.
        existingTm.ensureAutomationSpace();
        check(existingCfg.spaceAutomationAllowAuth(QStringLiteral("automation")),
            "RAV-127: repeated ensureAutomationSpace preserves existing allow_agent_auth=true");
    }

    // Legacy session with automation icon == "sparkle" auto-heals to "" on restore; custom icons stay intact.
    QString const customWsId = autoTm.createWorkspace(QStringLiteral("Dev"), QStringLiteral("D"));
    QJsonObject legacySession = autoTm.serializeSessionToJson();
    QJsonArray wsArr = legacySession.value(QStringLiteral("workspaces")).toArray();
    for (int i = 0; i < wsArr.size(); ++i) {
        QJsonObject obj = wsArr.at(i).toObject();
        if (obj.value(QStringLiteral("id")).toString() == QStringLiteral("automation")) {
            obj.insert(QStringLiteral("icon"), QStringLiteral("sparkle"));
            wsArr[i] = obj;
        }
    }
    legacySession.insert(QStringLiteral("workspaces"), wsArr);

    TabManager healedTm;
    healedTm.setConfigForTesting(&autoCfg);
    check(healedTm.restoreSessionFromJson(legacySession, /*deferAllTabs=*/true),
        "RAV-37: restoreSessionFromJson succeeds for legacy sparkle automation session");
    QString healedAutoIcon = QStringLiteral("unset");
    QString preservedCustomIcon;
    for (auto const& ws : healedTm.workspaces()) {
        if (ws.id == QStringLiteral("automation"))
            healedAutoIcon = ws.icon;
        else if (ws.id == customWsId)
            preservedCustomIcon = ws.icon;
    }
    check(healedAutoIcon.isEmpty() && preservedCustomIcon == QStringLiteral("D"),
        "RAV-37: session restore auto-heals automation icon 'sparkle' to '' without touching other workspaces");
}

void test_rav42_background_agent_tabs_and_guards()
{
    using Ravel::RavelConfig;
    using Ravel::RavelWebViewItem;
    using Ravel::TabManager;

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    TabManager tm;
    tm.setConfigForTesting(&cfg);

    QString const personalId = tm.activeWorkspaceId();
    int const personalTab = tm.createTab(QStringLiteral("https://personal.example.com"), true);
    QString const autoId = tm.ensureAutomationSpace();
    check(!cfg.spaceAutomationAllowAuth(autoId),
        "RAV-127: fresh Automation Space defaults to signed-in pages off");
    check(tm.activeWorkspaceId() == personalId && tm.activeTabId() == personalTab,
        "RAV-42: ensureAutomationSpace never switches away from Personal");

    // 1. createAgentTab never changes activeWorkspaceId or activeTabId, starts agentOpened & muted.
    int const agentTab = tm.createAgentTab(autoId, QStringLiteral("https://agent.example.com"));
    check(agentTab > 0, "RAV-42: createAgentTab succeeds");
    check(tm.activeWorkspaceId() == personalId && tm.activeTabId() == personalTab,
        "RAV-42: createAgentTab never changes active Space or active tab");
    auto const* agentEntry = tm.tabById(agentTab);
    check(agentEntry && agentEntry->agentOpened && agentEntry->isMuted && agentEntry->workspaceId == autoId,
        "RAV-42: createAgentTab marks tab agentOpened, muted, and in target Space");

    // 2. G4: popup / target=_blank from background agent tab is forced activate=false and agentOpened.
    QString const popupUrl = QStringLiteral("https://popup.example.com");
    auto openPopup = [&] { return tm.openUrlFromSource(popupUrl, /*activate=*/true, agentTab, /*skipStartPage=*/true); };
    check(openPopup() < 0, "RAV-514: an agent popup needs an attached source view");
    RavelWebViewItem fakeBgView;
    fakeBgView.setDeferredLoad(true);
    fakeBgView.setTabId(agentTab);
    tm.attachWebView(agentTab, &fakeBgView);
    check(openPopup() < 0, "RAV-514: an agent popup needs a network policy");
    fakeBgView.setAgentNetworkPolicy([popupUrl](QString const& url, RavelWebViewItem::AgentRequest kind, QString&) {
        return kind == RavelWebViewItem::AgentRequest::Popup && url == popupUrl;
    });
    int const popupTab = openPopup();
    check(popupTab > 0, "RAV-42 G4: popup tab created");
    check(tm.activeWorkspaceId() == personalId && tm.activeTabId() == personalTab,
        "RAV-42 G4: popup from background agent tab never steals active tab or Space");
    auto const* popupEntry = tm.tabById(popupTab);
    check(popupEntry && popupEntry->workspaceId == autoId && popupEntry->agentOpened && popupEntry->isMuted,
        "RAV-42 G4: popup inherits background Space, agentOpened, and muted");

    // 3. G5: activateRequested from a background or agent tab is ignored cross-Space.
    emit fakeBgView.activateRequested();
    check(tm.activeWorkspaceId() == personalId && tm.activeTabId() == personalTab,
        "RAV-42 G5: activateRequested (window.focus) from background agent tab never steals focus or Space");
    tm.detachWebView(agentTab, &fakeBgView);

    // 4. agentOpened tabs are excluded from serializeSessionToJson() and closed-tab list.
    QJsonObject const saved = tm.serializeSessionToJson();
    QJsonArray const savedTabs = saved.value(QStringLiteral("tabs")).toArray();
    bool foundAgentInSession = false;
    for (auto const& v : savedTabs) {
        int const tid = v.toObject().value(QStringLiteral("id")).toInt(-1);
        if (tid == agentTab || tid == popupTab)
            foundAgentInSession = true;
    }
    check(!foundAgentInSession, "RAV-42: agentOpened tabs are excluded from session save");

    check(tm.closeTab(popupTab), "RAV-42: closeTab closes background agent popup");
    check(tm.closedTabsForWorkspace(autoId, 10).isEmpty() && tm.closedTabsForWorkspace(personalId, 10).isEmpty(),
        "RAV-146: a closed agent tab with separate logins is never listed");
    cfg.setSpaceAutomationAllowAuth(autoId, true);
    check(tm.closedTabsForWorkspace(autoId, 10).isEmpty(),
        "RAV-130: it stays unlisted once the Automation Space shares the person's logins");
    int const sharedPopupTab = tm.createAgentTab(autoId, QStringLiteral("https://shared-popup.example.com"));
    check(tm.closeTab(sharedPopupTab), "RAV-146: closeTab closes non-private agent tab");
    check(!tm.closedTabsForWorkspace(autoId, 10).isEmpty()
            && tm.closedTabsForWorkspace(autoId, 10).first().toMap().value(QStringLiteral("url")).toString()
                == QStringLiteral("https://shared-popup.example.com"),
        "RAV-146: closing non-private agentOpened tab enters Recently closed");
    cfg.setSpaceAutomationAllowAuth(autoId, false);
    tm.clearClosedTabsForTesting();
    check(tm.activeWorkspaceId() == personalId && tm.activeTabId() == personalTab,
        "RAV-42: closing background agent tab leaves active Space and tab untouched");

    // 5. WorkspaceSandboxedRole starts true when signed-in pages default off (RAV-127/RAV-49),
    // and tracks RavelConfig::setSpaceLoginsMode once signed-in pages are explicitly enabled.
    int const agentRow = tm.indexOfTab(agentTab);
    check(agentRow >= 0 && tm.data(tm.index(agentRow, 0), TabManager::WorkspaceSandboxedRole).toBool(),
        "RAV-127/RAV-49: agent tab starts sandboxed under default signed-in-off Automation Space");
    cfg.setSpaceAutomationAllowAuth(autoId, true);
    check(agentRow >= 0 && !tm.data(tm.index(agentRow, 0), TabManager::WorkspaceSandboxedRole).toBool(),
        "RAV-42: WorkspaceSandboxedRole is false for shared Space with signed-in pages enabled");
    int roleChangedCount = 0;
    QObject::connect(&tm, &QAbstractItemModel::dataChanged, &tm, [&](QModelIndex const& tl, QModelIndex const& br, QList<int> const& roles) {
        if (roles.contains(TabManager::WorkspaceSandboxedRole) && agentRow >= tl.row() && agentRow <= br.row())
            ++roleChangedCount;
    });
    cfg.setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
    check(tm.data(tm.index(agentRow, 0), TabManager::WorkspaceSandboxedRole).toBool() && roleChangedCount >= 1,
        "RAV-42: WorkspaceSandboxedRole updates and emits dataChanged on logins mode switch");

    // 5b. RAV-49 S2: Automation Space agent-opened tabs use a logged-out sandboxed session when
    // allow_agent_auth is false (even with logins = "shared"), and react to live flips of allow_agent_auth.
    {
        RavelConfig s2Cfg(false);
        s2Cfg.setAutomationEnabled(true);
        TabManager s2Tm;
        s2Tm.setConfigForTesting(&s2Cfg);
        QString const s2Personal = s2Tm.activeWorkspaceId();
        int const s2PersonalTab = s2Tm.createTab(QStringLiteral("https://personal.example.com"), true);
        QString const s2Auto = s2Tm.ensureAutomationSpace();
        s2Cfg.setSpaceLoginsMode(s2Auto, QStringLiteral("shared"));
        s2Cfg.setSpaceAutomationAllowAuth(s2Auto, false);

        int const s2UserAutoTab = s2Tm.createTabInWorkspace(s2Auto, QStringLiteral("https://user-auto.example.com"), false);
        int const s2AgentTab = s2Tm.createAgentTab(s2Auto, QStringLiteral("https://agent-off.example.com"));
        int const s2AgentRow = s2Tm.indexOfTab(s2AgentTab);
        int const s2UserAutoRow = s2Tm.indexOfTab(s2UserAutoTab);
        int const s2PersonalRow = s2Tm.indexOfTab(s2PersonalTab);

        check(s2AgentRow >= 0
                && s2Tm.data(s2Tm.index(s2AgentRow, 0), TabManager::WorkspaceSandboxedRole).toBool()
                && s2Tm.isTabInSandboxedSpace(s2AgentTab),
            "RAV-49 S2: agent tab created in Automation Space with allow_agent_auth=false starts sandboxed immediately");
        check(s2UserAutoRow >= 0
                && s2Tm.data(s2Tm.index(s2UserAutoRow, 0), TabManager::WorkspaceSandboxedRole).toBool()
                && s2Tm.isTabInSandboxedSpace(s2UserAutoTab),
            "RAV-130: a tab the person opens in the Automation Space uses the agents' logins too, never the person's");
        check(s2PersonalRow >= 0
                && !s2Tm.data(s2Tm.index(s2PersonalRow, 0), TabManager::WorkspaceSandboxedRole).toBool(),
            "RAV-49 S2: Personal Space tab stays non-sandboxed");

        RavelWebViewItem fakeAgentView;
        fakeAgentView.setDeferredLoad(true);
        fakeAgentView.setTabId(s2AgentTab);
        s2Tm.attachWebView(s2AgentTab, &fakeAgentView);
        check(fakeAgentView.privateSession(),
            "RAV-49 S2: attachWebView syncs privateSession=true for logged-out Automation agent tab");

        int s2RoleChanges = 0;
        QObject::connect(&s2Tm, &QAbstractItemModel::dataChanged, &s2Tm, [&](QModelIndex const& tl, QModelIndex const& br, QList<int> const& roles) {
            if (roles.contains(TabManager::WorkspaceSandboxedRole) && s2AgentRow >= tl.row() && s2AgentRow <= br.row())
                ++s2RoleChanges;
        });

        s2Cfg.setSpaceAutomationAllowAuth(s2Auto, true);
        check(!s2Tm.data(s2Tm.index(s2AgentRow, 0), TabManager::WorkspaceSandboxedRole).toBool()
                && !fakeAgentView.privateSession()
                && s2RoleChanges >= 1,
            "RAV-49 S2: flipping allow_agent_auth false->true switches Automation agent tab back to shared");

        int const changesBeforeOff = s2RoleChanges;
        s2Cfg.setSpaceAutomationAllowAuth(s2Auto, false);
        check(s2Tm.data(s2Tm.index(s2AgentRow, 0), TabManager::WorkspaceSandboxedRole).toBool()
                && fakeAgentView.privateSession()
                && s2RoleChanges > changesBeforeOff,
            "RAV-49 S2: flipping allow_agent_auth true->false switches Automation agent tab back to sandboxed");

        s2Tm.detachWebView(s2AgentTab, &fakeAgentView);
    }

    // 5c. RAV-127: Promoting an agent-flagged tab to Essential clears all agent flags.
    {
        int const promoTab = tm.createAgentTab(autoId, QStringLiteral("https://promo-essential.example.com"));
        tm.setTabAgentActive(promoTab, true);
        tm.pauseAgentOnTab(promoTab);
        tm.setTabAgentLive(promoTab, true);
        tm.setTabAgentBusy(promoTab, true);
        tm.setTabEssential(promoTab, true, true);
        auto const* pe = tm.tabById(promoTab);
        check(pe && pe->isEssential
                && !pe->agentActive && !pe->agentPaused && !pe->agentOpened && !pe->agentLive && !pe->agentBusy,
            "RAV-127: setTabEssential(true) clears all agent flags");
        tm.setTabEssential(promoTab, false);
        tm.closeTab(promoTab);
    }

    // 6. Take Over clears agentOpened and unmutes the tab so it becomes a normal user tab.
    tm.setTabAgentActive(agentTab, true);
    tm.takeOverAgentTab(agentTab);
    auto const* takenEntry = tm.tabById(agentTab);
    check(takenEntry && !takenEntry->agentOpened && !takenEntry->isMuted && takenEntry->agentTakenOver,
        "RAV-42: takeOverAgentTab clears agentOpened and unmutes tab");

    // Now the taken-over tab IS persisted in session.json!
    QJsonObject const savedAfterTakeOver = tm.serializeSessionToJson();
    bool foundTakenOver = false;
    for (auto const& v : savedAfterTakeOver.value(QStringLiteral("tabs")).toArray()) {
        if (v.toObject().value(QStringLiteral("id")).toInt(-1) == agentTab)
            foundTakenOver = true;
    }
    check(foundTakenOver, "RAV-42: taken-over tab persists in session.json");
}

void test_rav146_left_for_user_tabs()
{
    using namespace Ravel;

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    cfg.setAutomationSpaceEnabled(true);
    TabManager tm;
    tm.setConfigForTesting(&cfg);

    QString const personalId = tm.activeWorkspaceId();
    int const personalTab = tm.createTab(QStringLiteral("https://personal.example/"), true);
    QString const autoId = tm.ensureAutomationSpace();
    cfg.setSpaceLoginsMode(autoId, QStringLiteral("shared"));
    cfg.setSpaceAutomationAllowAuth(autoId, true);

    QString const sandboxId = tm.createWorkspace(QStringLiteral("Sandbox"));
    cfg.setSpaceLoginsMode(sandboxId, QStringLiteral("sandboxed"));

    // 1. Refuse leaving non-agent tabs in Automation and Personal Spaces.
    int const userAutoTab = tm.createTabInWorkspace(autoId, QStringLiteral("https://user-auto.example/"), false);
    check(!tm.leaveTabForUser(userAutoTab, QStringLiteral("Rune")),
        "RAV-146: leaveTabForUser refuses non-agent tab in Automation Space");
    check(!tm.leaveTabForUser(personalTab, QStringLiteral("Rune")),
        "RAV-176: leaveTabForUser refuses non-agent tab in Personal Space");

    int const pinnedAgent = tm.createAgentTab(autoId, QStringLiteral("https://pinned-agent.example/"));
    tm.setTabPinned(pinnedAgent, true);
    check(!tm.leaveTabForUser(pinnedAgent, QStringLiteral("Rune")),
        "RAV-146: leaveTabForUser refuses a pinned agent tab");
    {
        tm.switchWorkspace(autoId);
        QString const folderId = tm.createGroup(QStringLiteral("Erik Folder"), false, QColor(QStringLiteral("#9ECE6A")));
        tm.switchWorkspace(personalId);
        int const folderAgent = tm.createAgentTab(autoId, QStringLiteral("https://folder-agent.example/"));
        tm.setTabGroup(folderAgent, folderId);
        check(!tm.leaveTabForUser(folderAgent, QStringLiteral("Rune")),
            "RAV-146: leaveTabForUser refuses a foldered agent tab");
        tm.closeTab(folderAgent);
        tm.closeGroup(folderId);
    }
    tm.closeTab(pinnedAgent);

    // 2. Left tabs survive save/restore asleep; ephemeral agent tab is dropped.
    int const leftTab = tm.createAgentTab(autoId, QStringLiteral("https://left.example/doc"));
    check(leftTab > 0 && tm.leaveTabForUser(leftTab, QStringLiteral("Rune\n\x07  Researcher")),
        "RAV-146: leaveTabForUser marks agent tab left and sanitizes agent name");
    int const leftOnOpenTab = tm.createAgentTab(autoId, QStringLiteral("https://left-open.example/"), true);
    int const ephTab = tm.createAgentTab(autoId, QStringLiteral("https://ephemeral.example/"));
    check(leftOnOpenTab > 0 && !tm.tabById(leftOnOpenTab)->isLoaded
            && tm.tabById(leftOnOpenTab)->lifecycleState == LifecycleState::Discarded
            && tm.tabById(leftOnOpenTab)->leftForUser
            && tm.leftForUserTabCount() == 2,
        "RAV-146: createAgentTab(leftForUser=true) starts asleep and counts left tabs");
    check(tm.tabLeftByAgent(leftTab) == QStringLiteral("Rune Researcher"),
        "RAV-146: sanitizeAgentName strips control chars and collapses whitespace");

    // Switching into Automation Space must NOT auto-activate a left tab.
    check(tm.switchWorkspace(autoId) && !tm.tabById(leftTab)->isActive && !tm.tabById(leftOnOpenTab)->isActive,
        "RAV-146: switchWorkspace(Automation) does not auto-activate left tabs");
    tm.switchWorkspace(personalId);

    // Auto-archive protects left tabs and shows no countdown warning.
    qint64 const farFuture = QDateTime::currentMSecsSinceEpoch() + 7LL * 24 * 3600 * 1000;
    qreal warnFrac = 0.0;
    int warnMins = -1;
    tm.computeArchiveWarning(*tm.tabById(leftTab), farFuture, warnFrac, warnMins);
    int const sharedOld = tm.createTabInWorkspace(personalId, QStringLiteral("https://old.example/"), false);
    int const archivedCount = tm.runAutoArchivePass(farFuture);
    check(warnMins == -1 && warnFrac == 0.0 && archivedCount > 0
            && tm.tabById(leftTab) != nullptr && tm.tabById(leftOnOpenTab) != nullptr
            && tm.tabById(ephTab) != nullptr && tm.tabById(sharedOld) == nullptr,
        "RAV-146: auto-archive skips Automation tabs and still archives Shared tabs");

    QJsonObject const saved = tm.serializeSessionToJson();
    TabManager restored;
    restored.setConfigForTesting(&cfg);
    check(restored.restoreSessionFromJson(saved, false), "RAV-146: restoreSessionFromJson succeeds");
    auto const* rl1 = restored.tabById(leftTab);
    auto const* rl2 = restored.tabById(leftOnOpenTab);
    check(rl1 && rl1->leftForUser && rl1->agentOpened && rl1->isMuted
            && rl1->leftByAgent == QStringLiteral("Rune Researcher")
            && !rl1->isLoaded && rl1->lifecycleState == LifecycleState::Discarded && !rl1->isActive
            && rl2 && rl2->leftForUser && rl2->agentOpened && rl2->leftByAgent.isEmpty()
            && !rl2->isLoaded && rl2->lifecycleState == LifecycleState::Discarded && !rl2->isActive
            && restored.tabById(ephTab) == nullptr,
        "RAV-146: left tabs persist asleep across restart while ephemeral agent tabs drop");

    // 3. Selecting a left tab claims it as an ordinary saved tab. RAV-130: it keeps the Automation Space's
    // logins, so a person who signs in there signs in the agents.
    cfg.setSpaceAutomationAllowAuth(autoId, false);
    RavelWebViewItem fakeLeftView;
    fakeLeftView.setDeferredLoad(false);
    fakeLeftView.setPrivateSession(true);
    fakeLeftView.setTabId(leftTab);
    tm.attachWebView(leftTab, &fakeLeftView);
    tm.setTabLoaded(leftTab, true);
    int boundaryUnloads = 0;
    QObject::connect(&tm, &TabManager::sessionBoundaryUnloaded, &tm, [&](int, bool) { ++boundaryUnloads; });
    check(tm.activateTab(leftTab), "RAV-146: activateTab claims left tab");
    auto const* claimed = tm.tabById(leftTab);
    check(claimed && !claimed->leftForUser && claimed->leftByAgent.isEmpty()
            && !claimed->agentOpened && !claimed->isMuted && claimed->agentTakenOver
            && tm.isTabSandboxedSession(*claimed) && fakeLeftView.privateSession() && boundaryUnloads == 0,
        "RAV-146: selecting left tab clears marker, agentOpened, mute, locks agent out, and keeps its logins");
    tm.detachWebView(leftTab, &fakeLeftView);
    QJsonObject const savedClaimed = tm.serializeSessionToJson();
    bool savedNormal = false;
    for (auto const& v : savedClaimed.value(QStringLiteral("tabs")).toArray()) {
        QJsonObject const o = v.toObject();
        if (o.value(QStringLiteral("id")).toInt(-1) == leftTab)
            savedNormal = !o.contains(QStringLiteral("leftForUser"));
    }
    check(savedNormal, "RAV-146: claimed left tab is saved as a normal tab");

    // 4. Moving a left tab to Erik's Space or a Sandboxed Space clears marker and follows destination logins rule.
    int const pinClaimTab = tm.createAgentTab(autoId, QStringLiteral("https://pin-claim.example/"), true, QStringLiteral("Rune"));
    tm.setTabPinned(pinClaimTab, true);
    auto const* pinClaimed = tm.tabById(pinClaimTab);
    check(pinClaimed && pinClaimed->isPinned && !pinClaimed->leftForUser && !pinClaimed->agentOpened && pinClaimed->agentTakenOver,
        "RAV-146: pinning a left tab claims it and locks the agent out");
    tm.closeTab(pinClaimTab);

    QVariantMap const movePersonal = tm.moveTabToWorkspace(
        leftOnOpenTab, personalId, QVariantMap { { QStringLiteral("confirmBoundary"), true } });
    auto const* movedPersonal = tm.tabById(leftOnOpenTab);
    check(movePersonal.value(QStringLiteral("ok")).toBool()
            && movedPersonal && movedPersonal->workspaceId == personalId
            && !movedPersonal->leftForUser && !movedPersonal->agentOpened && !movedPersonal->isMuted
            && !tm.isTabSandboxedSession(*movedPersonal),
        "RAV-146: moving left tab to Personal clears marker and uses shared session");

    cfg.setSpaceAutomationAllowAuth(autoId, true);
    int const leftToSandbox = tm.createAgentTab(autoId, QStringLiteral("https://left-sandbox.example/"), true, QStringLiteral("Rune"));
    tm.setTabLoaded(leftToSandbox, true);
    QVariantMap const moveSandbox = tm.moveTabToWorkspace(
        leftToSandbox, sandboxId, QVariantMap { { QStringLiteral("confirmBoundary"), true } });
    auto const* movedSandbox = tm.tabById(leftToSandbox);
    check(moveSandbox.value(QStringLiteral("ok")).toBool()
            && movedSandbox && movedSandbox->workspaceId == sandboxId
            && !movedSandbox->leftForUser && !movedSandbox->agentOpened
            && tm.isTabSandboxedSession(*movedSandbox)
            && !movedSandbox->isLoaded,
        "RAV-146: moving left tab to Sandboxed Space clears marker and switches to sandboxed session");

    // 5. Closed agent tabs go to Recently closed only when non-private.
    cfg.setSpaceAutomationAllowAuth(autoId, true);
    tm.clearClosedTabsForTesting();
    int const sharedAgent = tm.createAgentTab(autoId, QStringLiteral("https://shared-agent.example/page"));
    tm.closeTabFromAgent(sharedAgent);
    QVariantList const recentShared = tm.closedTabsForWorkspace(autoId, 10);
    check(recentShared.size() == 1
            && recentShared.first().toMap().value(QStringLiteral("url")).toString() == QStringLiteral("https://shared-agent.example/page"),
        "RAV-146: closed non-private agent tab enters Recently closed");
    tm.switchWorkspace(autoId);
    int const reopened = tm.reopenLastClosedTab();
    check(reopened > 0 && tm.tabById(reopened) && !tm.tabById(reopened)->agentOpened,
        "RAV-146: reopening closed agent tab creates a normal tab");

    tm.clearClosedTabsForTesting();
    cfg.setSpaceAutomationAllowAuth(autoId, false);
    int const privAgent = tm.createAgentTab(autoId, QStringLiteral("https://private-agent.example/secret"));
    tm.closeTabFromAgent(privAgent);
    bool const unlistedInOwnSpace = tm.closedTabsForWorkspace(autoId, 10).isEmpty();
    cfg.setSpaceAutomationAllowAuth(autoId, true);
    check(unlistedInOwnSpace && tm.closedTabsForWorkspace(autoId, 10).isEmpty()
            && tm.closedTabsForWorkspace(personalId, 10).isEmpty() && tm.reopenLastClosedTab() < 0,
        "RAV-146: a closed agent tab with separate logins never reaches Recently closed or a shared reopen");
    cfg.setSpaceAutomationAllowAuth(autoId, false);

    int const sbAgent = tm.createAgentTab(sandboxId, QStringLiteral("https://sandbox-agent.example/secret"));
    tm.closeTabFromAgent(sbAgent);
    check(tm.closedTabsForWorkspace(sandboxId, 10).isEmpty(),
        "RAV-146: closed sandboxed-Space agent tab never leaks to closedTabsForWorkspace");
}

void test_rav176_left_for_user_any_space()
{
    using namespace Ravel;

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    cfg.setAutomationSpaceEnabled(true);
    TabManager tm;
    tm.setConfigForTesting(&cfg);

    QString const personalId = tm.activeWorkspaceId();
    int const personalTab = tm.createTab(QStringLiteral("https://personal-home.example/"), true);
    QString const autoId = tm.ensureAutomationSpace();
    cfg.setSpaceLoginsMode(autoId, QStringLiteral("shared"));
    cfg.setSpaceAutomationAllowAuth(autoId, true);
    QString const sandboxId = tm.createWorkspace(QStringLiteral("Sandbox176"));
    cfg.setSpaceLoginsMode(sandboxId, QStringLiteral("sandboxed"));

    // 1. createAgentTab(leftForUser=true) and leaveTabForUser succeed in Personal Space and sum globally.
    int const pLeft1 = tm.createAgentTab(personalId, QStringLiteral("https://personal-left-1.example/"), true, QStringLiteral("Rune"));
    auto const* lp1 = tm.tabById(pLeft1);
    check(pLeft1 > 0 && lp1 && lp1->workspaceId == personalId
            && lp1->leftForUser && lp1->agentOpened && lp1->isMuted
            && lp1->leftByAgent == QStringLiteral("Rune")
            && !lp1->isLoaded && lp1->lifecycleState == LifecycleState::Discarded,
        "RAV-176: createAgentTab(leftForUser=true) starts asleep in Personal Space");

    int const pLeft2 = tm.createAgentTab(personalId, QStringLiteral("https://personal-left-2.example/"));
    tm.setWorkspaceLastActiveTab(personalId, pLeft2);
    check(pLeft2 > 0 && tm.leaveTabForUser(pLeft2, QStringLiteral("Bird")),
        "RAV-176: leaveTabForUser succeeds on agent tab in Personal Space");
    auto const* pWs = tm.workspaceById(personalId);
    check(pWs && pWs->lastActiveTabId != pLeft2,
        "RAV-176: leaveTabForUser clears workspace lastActiveTabId when it matched");

    int const aLeft = tm.createAgentTab(autoId, QStringLiteral("https://auto-left.example/"), true, QStringLiteral("Rune"));
    check(aLeft > 0 && tm.leftForUserTabCount() == 3,
        "RAV-176: leftForUserTabCount sums left tabs across all Spaces");

    // 2. Refusals in Personal Space: non-agent, pinned, foldered, Essential.
    check(!tm.leaveTabForUser(personalTab, QStringLiteral("Rune")),
        "RAV-176: leaveTabForUser refuses user tab in Personal Space");
    int const pinnedAgent = tm.createAgentTab(personalId, QStringLiteral("https://personal-pinned.example/"));
    tm.setTabPinned(pinnedAgent, true);
    check(!tm.leaveTabForUser(pinnedAgent, QStringLiteral("Rune")),
        "RAV-176: leaveTabForUser refuses pinned agent tab in Personal Space");
    QString const folderId = tm.createGroup(QStringLiteral("PersonalFolder176"), false, QColor(QStringLiteral("#7AA2F7")));
    int const folderAgent = tm.createAgentTab(personalId, QStringLiteral("https://personal-folder.example/"));
    tm.setTabGroup(folderAgent, folderId);
    check(!tm.leaveTabForUser(folderAgent, QStringLiteral("Rune")),
        "RAV-176: leaveTabForUser refuses foldered agent tab in Personal Space");
    int const essAgent = tm.createAgentTab(personalId, QStringLiteral("https://personal-ess.example/"));
    tm.setTabEssential(essAgent, true);
    check(!tm.leaveTabForUser(essAgent, QStringLiteral("Rune")),
        "RAV-176: leaveTabForUser refuses Essential tab in Personal Space");
    tm.setTabEssential(essAgent, false);
    tm.closeTab(essAgent);
    tm.closeTab(pinnedAgent);
    tm.closeTab(folderAgent);
    tm.closeGroup(folderId);

    // 3. Switching into Personal Space does not auto-activate left tabs.
    tm.switchWorkspace(autoId);
    tm.switchWorkspace(personalId);
    check(tm.activeTabId() != pLeft1 && tm.activeTabId() != pLeft2
            && tm.tabById(pLeft1)->leftForUser && tm.tabById(pLeft2)->leftForUser,
        "RAV-176: switching into Personal Space does not auto-activate left tabs");

    // 4. Auto-archive protects left tabs in Personal Space and drops ephemeral agent tab.
    int const pEph = tm.createAgentTab(personalId, QStringLiteral("https://personal-eph.example/"));
    qint64 const farFuture = QDateTime::currentMSecsSinceEpoch() + 7LL * 24 * 3600 * 1000;
    qreal warnFrac = 0.0;
    int warnMins = -1;
    tm.computeArchiveWarning(*tm.tabById(pLeft1), farFuture, warnFrac, warnMins);
    tm.runAutoArchivePass(farFuture);
    check(warnMins == -1 && warnFrac == 0.0
            && tm.tabById(pLeft1) != nullptr && tm.tabById(pLeft2) != nullptr
            && tm.tabById(pEph) == nullptr,
        "RAV-176: left tabs in Personal Space never auto-archive while ephemeral agent tab does");

    // 5. tidyTodayTabs never moves an unread left-for-you tab into a folder or pins it.
    int const tidySib1 = tm.createTabInWorkspace(personalId, QStringLiteral("https://github.com/ravel/a"), false);
    int const tidyLeft = tm.createAgentTab(personalId, QStringLiteral("https://github.com/ravel/b"), true, QStringLiteral("Rune"));
    tm.tidyTodayTabs();
    auto const* tidyLeftEntry = tm.tabById(tidyLeft);
    check(tidyLeftEntry && tidyLeftEntry->leftForUser && !tidyLeftEntry->isPinned && tidyLeftEntry->groupId.isEmpty(),
        "RAV-176: tidyTodayTabs leaves unread left-for-you tab untouched");
    tm.closeTab(tidySib1);
    tm.closeTab(tidyLeft);

    // 6. Save/restore round trip keeps Personal left tabs asleep and drops non-left agent tabs.
    int const pEph2 = tm.createAgentTab(personalId, QStringLiteral("https://personal-eph-2.example/"));
    QJsonObject const saved = tm.serializeSessionToJson();
    TabManager restored;
    restored.setConfigForTesting(&cfg);
    check(restored.restoreSessionFromJson(saved, false), "RAV-176: restoreSessionFromJson succeeds");
    auto const* rl1 = restored.tabById(pLeft1);
    auto const* rl2 = restored.tabById(pLeft2);
    check(rl1 && rl1->workspaceId == personalId && rl1->leftForUser && rl1->agentOpened && rl1->isMuted
            && rl1->leftByAgent == QStringLiteral("Rune")
            && !rl1->isLoaded && rl1->lifecycleState == LifecycleState::Discarded && !rl1->isActive
            && rl2 && rl2->workspaceId == personalId && rl2->leftForUser && rl2->agentOpened && rl2->isMuted
            && rl2->leftByAgent == QStringLiteral("Bird")
            && !rl2->isLoaded && rl2->lifecycleState == LifecycleState::Discarded && !rl2->isActive
            && restored.tabById(pEph2) == nullptr,
        "RAV-176: Personal left tabs persist asleep across restart while ephemeral agent tabs drop");
    tm.closeTab(pEph2);

    // 7. Sandboxed Space left tab saves no resume snapshot and leaks nothing to Recently closed.
    int const sbLeft = tm.createAgentTab(sandboxId, QStringLiteral("https://sandbox-left.example/"), true, QStringLiteral("Rune"));
    DiscardSnapshot snap;
    snap.url = QStringLiteral("https://sandbox-left.example/");
    snap.scrollY = 420.0;
    snap.valid = true;
    // Attach snapshot via public discard path after loading.
    tm.setTabLoaded(sbLeft, true);
    tm.discardTabWithSnapshot(sbLeft, snap);
    auto const* sbTab = tm.tabById(sbLeft);
    check(sbLeft > 0 && sbTab && tm.isTabSandboxedSession(*sbTab),
        "RAV-176: Sandboxed Space left tab uses sandboxed session");
    QJsonObject const savedSb = tm.serializeSessionToJson();
    bool sbHasResume = false;
    for (auto const& v : savedSb.value(QStringLiteral("tabs")).toArray()) {
        QJsonObject const o = v.toObject();
        if (o.value(QStringLiteral("id")).toInt(-1) == sbLeft)
            sbHasResume = o.contains(QStringLiteral("resume"));
    }
    check(!sbHasResume, "RAV-176: Sandboxed Space left tab writes no resume snapshot to session.json");
    tm.clearClosedTabsForTesting();
    tm.closeTabFromAgent(sbLeft);
    check(tm.closedTabsForWorkspace(sandboxId, 10).isEmpty(),
        "RAV-176: closing Sandboxed Space left tab leaks nothing to Recently closed");

    // 8. Claiming left tabs in Personal via activate, setTabPinned, moveTabToPinned,
    //    setTabGroup, moveTabToWorkspace, and setTabEssential clears marker and sets agentTakenOver.
    tm.activateTab(pLeft1);
    auto const* claimedAct = tm.tabById(pLeft1);
    bool savedNormal = false;
    for (auto const& v : tm.serializeSessionToJson().value(QStringLiteral("tabs")).toArray()) {
        QJsonObject const o = v.toObject();
        if (o.value(QStringLiteral("id")).toInt(-1) == pLeft1)
            savedNormal = !o.contains(QStringLiteral("leftForUser"));
    }
    check(claimedAct && !claimedAct->leftForUser && claimedAct->leftByAgent.isEmpty()
            && !claimedAct->agentOpened && !claimedAct->isMuted && claimedAct->agentTakenOver && savedNormal,
        "RAV-176: activating Personal left tab claims it and saves as normal tab");

    int const pinClaim = tm.createAgentTab(personalId, QStringLiteral("https://p-pin-claim.example/"), true, QStringLiteral("Rune"));
    tm.setTabPinned(pinClaim, true);
    auto const* pc = tm.tabById(pinClaim);
    check(pc && pc->isPinned && !pc->leftForUser && pc->leftByAgent.isEmpty() && !pc->agentOpened && pc->agentTakenOver,
        "RAV-176: setTabPinned claims Personal left tab and locks agent out");
    tm.closeTab(pinClaim);

    int const dragPinClaim = tm.createAgentTab(personalId, QStringLiteral("https://p-dragpin-claim.example/"), true, QStringLiteral("Rune"));
    tm.moveTabToPinned(dragPinClaim, 0, personalId);
    auto const* dpc = tm.tabById(dragPinClaim);
    check(dpc && dpc->isPinned && !dpc->leftForUser && dpc->leftByAgent.isEmpty() && !dpc->agentOpened && dpc->agentTakenOver,
        "RAV-176: moveTabToPinned claims Personal left tab and locks agent out");
    tm.closeTab(dragPinClaim);

    QString const claimFolder = tm.createGroup(QStringLiteral("ClaimFolder176"), false, QColor(QStringLiteral("#9ECE6A")));
    int const grpClaim = tm.createAgentTab(personalId, QStringLiteral("https://p-grp-claim.example/"), true, QStringLiteral("Rune"));
    tm.setTabGroup(grpClaim, claimFolder);
    auto const* gc = tm.tabById(grpClaim);
    check(gc && gc->groupId == claimFolder && !gc->leftForUser && gc->leftByAgent.isEmpty() && !gc->agentOpened && gc->agentTakenOver,
        "RAV-176: setTabGroup claims Personal left tab and locks agent out");
    tm.closeTab(grpClaim);
    tm.closeGroup(claimFolder);

    int const moveClaim = tm.createAgentTab(personalId, QStringLiteral("https://p-move-claim.example/"), true, QStringLiteral("Rune"));
    QVariantMap const moveRes = tm.moveTabToWorkspace(moveClaim, sandboxId, QVariantMap { { QStringLiteral("confirmBoundary"), true } });
    auto const* mc = tm.tabById(moveClaim);
    check(moveRes.value(QStringLiteral("ok")).toBool() && mc && mc->workspaceId == sandboxId
            && !mc->leftForUser && mc->leftByAgent.isEmpty() && !mc->agentOpened && mc->agentTakenOver,
        "RAV-176: moveTabToWorkspace claims Personal left tab and locks agent out");
    tm.closeTab(moveClaim);

    int const essClaim = tm.createAgentTab(personalId, QStringLiteral("https://p-ess-claim.example/"), true, QStringLiteral("Rune"));
    int takenOverSignals = 0;
    QObject::connect(&tm, &TabManager::tabAgentTakenOver, &tm, [&](int tid) {
        if (tid == essClaim)
            ++takenOverSignals;
    });
    tm.setTabEssential(essClaim, true);
    auto const* ec = tm.tabById(essClaim);
    check(ec && ec->isEssential && !ec->leftForUser && ec->leftByAgent.isEmpty() && !ec->agentOpened
            && ec->agentTakenOver && takenOverSignals == 1,
        "RAV-176: setTabEssential claims Personal left tab and locks agent out");
    tm.setTabEssential(essClaim, false);
    tm.closeTab(essClaim);

    // 9. RAV-176 review: Split View panes cannot be left, joining a left tab into a split claims it
    //    (both dragged and target), and restore clears stale leftForUser on split members.
    int const splitPane = tm.createSplitWithNewTab(personalTab, QStringLiteral("https://personal-split-agent.example/"), false, /*agentOpened=*/true);
    check(splitPane > 0 && tm.tabById(splitPane) && !tm.tabById(splitPane)->splitGroupId.isEmpty()
            && !tm.leaveTabForUser(splitPane, QStringLiteral("Rune"))
            && !tm.tabById(splitPane)->leftForUser,
        "RAV-176: leaveTabForUser refuses a Split View pane");
    tm.closeTab(splitPane);

    int const splitDragLeft = tm.createAgentTab(personalId, QStringLiteral("https://p-split-drag-claim.example/"), true, QStringLiteral("Rune"));
    int dragSplitTakenOver = 0;
    QObject::connect(&tm, &TabManager::tabAgentTakenOver, &tm, [&](int tid) {
        if (tid == splitDragLeft)
            ++dragSplitTakenOver;
    });
    QString const dragSplitId = tm.splitTabs(personalTab, splitDragLeft, false, false);
    auto const* sdl = tm.tabById(splitDragLeft);
    check(!dragSplitId.isEmpty() && sdl && !sdl->leftForUser && sdl->leftByAgent.isEmpty()
            && !sdl->agentOpened && !sdl->isMuted && sdl->agentTakenOver
            && !sdl->explicitlyUnloaded && sdl->isLoaded && dragSplitTakenOver == 1,
        "RAV-176: joining a left tab (dragged) into a split claims and wakes it");
    tm.closeTab(splitDragLeft);

    int const splitTargetLeft = tm.createAgentTab(personalId, QStringLiteral("https://p-split-target-claim.example/"), true, QStringLiteral("Rune"));
    int const splitPeer = tm.createTabInWorkspace(personalId, QStringLiteral("https://p-split-peer.example/"), false);
    QString const targetSplitId = tm.splitTabs(splitTargetLeft, splitPeer, false, false);
    auto const* stl = tm.tabById(splitTargetLeft);
    check(!targetSplitId.isEmpty() && stl && !stl->leftForUser && stl->leftByAgent.isEmpty()
            && !stl->agentOpened && !stl->isMuted && stl->agentTakenOver
            && !stl->explicitlyUnloaded && stl->isLoaded,
        "RAV-176: joining a peer into a left tab (target) claims and wakes it");
    tm.closeTab(splitTargetLeft);
    tm.closeTab(splitPeer);

    int const restorePeer = tm.createSplitWithNewTab(personalTab, QStringLiteral("https://p-split-restore.example/"), false, /*agentOpened=*/false);
    QJsonObject mutatedSplitSession = tm.serializeSessionToJson();
    mutatedSplitSession.insert(QStringLiteral("activeTabId"), personalTab);
    QJsonArray mutatedTabs = mutatedSplitSession.value(QStringLiteral("tabs")).toArray();
    for (int i = 0; i < mutatedTabs.size(); ++i) {
        QJsonObject obj = mutatedTabs.at(i).toObject();
        if (obj.value(QStringLiteral("id")).toInt(-1) == restorePeer) {
            obj.insert(QStringLiteral("leftForUser"), true);
            obj.insert(QStringLiteral("leftByAgent"), QStringLiteral("Rune"));
            obj.insert(QStringLiteral("unloaded"), true);
            mutatedTabs[i] = obj;
        }
    }
    mutatedSplitSession.insert(QStringLiteral("tabs"), mutatedTabs);
    TabManager restoredSplit;
    restoredSplit.setConfigForTesting(&cfg);
    bool const restoredSplitOk = restoredSplit.restoreSessionFromJson(mutatedSplitSession, false);
    auto const* rp = restoredSplit.tabById(restorePeer);
    check(restoredSplitOk && rp && !rp->splitGroupId.isEmpty()
            && !rp->leftForUser && rp->leftByAgent.isEmpty() && !rp->agentOpened
            && !rp->isMuted && rp->agentTakenOver && !rp->explicitlyUnloaded && rp->isLoaded,
        "RAV-176: restoreSessionFromJson clears stale leftForUser on split members and loads active split");
    tm.closeTab(restorePeer);

    tm.closeTab(pLeft1);
    tm.closeTab(pLeft2);
    tm.closeTab(aLeft);
}

void test_rav43_folder_view_mode()
{
    using namespace Ravel;

    RavelConfig cfg(false);
    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    int const t1 = mgr.createTab(QStringLiteral("https://bank.example/a"), true);
    int const t2 = mgr.createTab(QStringLiteral("https://github.com/ravel/one"), false);
    int const t3 = mgr.createTab(QStringLiteral("https://github.com/ravel/two"), false);

    // 1. Every folder creation path defaults to "list".
    QString const gCreated = mgr.createGroup(QStringLiteral("Banking"), true, QColor(QStringLiteral("#9ECE6A")));
    QString const gSub = mgr.createGroup(QStringLiteral("Cards"), true, QColor(), gCreated);
    QString const gFromTab = mgr.addTabToNewGroup(t1, QStringLiteral("Added"));
    int const tidiedCount = mgr.tidyTodayTabs();
    QString gTidy;
    for (auto const& g : mgr.groups()) {
        if (g.id != gCreated && g.id != gSub && g.id != gFromTab) {
            gTidy = g.id;
            break;
        }
    }
    check(!gCreated.isEmpty() && mgr.groupViewMode(gCreated) == QStringLiteral("list")
            && !gSub.isEmpty() && mgr.groupViewMode(gSub) == QStringLiteral("list")
            && !gFromTab.isEmpty() && mgr.groupViewMode(gFromTab) == QStringLiteral("list")
            && tidiedCount >= 2 && !gTidy.isEmpty() && mgr.groupViewMode(gTidy) == QStringLiteral("list"),
        "RAV-43: createGroup, subfolder, addTabToNewGroup and tidyTodayTabs all default to viewMode=='list'");

    // 2. setGroupViewMode emits structureChanged once on change and 0 times on no-op.
    int structureHits = 0;
    QObject::connect(&mgr, &TabManager::structureChanged, &mgr, [&]() { ++structureHits; });

    check(mgr.setGroupViewMode(gCreated, QStringLiteral("grid"))
            && mgr.groupById(gCreated) != nullptr
            && mgr.groupById(gCreated)->viewMode == QStringLiteral("grid")
            && structureHits == 1,
        "RAV-43: setGroupViewMode('grid') updates entry and emits structureChanged once");

    structureHits = 0;
    check(mgr.setGroupViewMode(gCreated, QStringLiteral("grid")) && structureHits == 0,
        "RAV-43: setting the same viewMode is a no-op with 0 structureChanged emissions");

    // 3. Invalid values & unknown ids rejected cleanly; normalizer accepts whitespace/case.
    structureHits = 0;
    check(!mgr.setGroupViewMode(gCreated, QStringLiteral("tiles"))
            && !mgr.setGroupViewMode(gCreated, QString())
            && !mgr.setGroupViewMode(QStringLiteral("group-does-not-exist"), QStringLiteral("grid"))
            && mgr.groupViewMode(gCreated) == QStringLiteral("grid")
            && structureHits == 0,
        "RAV-43: invalid viewMode values and unknown group IDs return false and leave state unchanged");

    check(mgr.setGroupViewMode(gFromTab, QStringLiteral(" GRID "))
            && mgr.groupViewMode(gFromTab) == QStringLiteral("grid"),
        "RAV-43: normalizeGroupViewMode accepts trimmed/case-insensitive ' GRID '");

    // 4. toggleGroupViewMode and groupViewMode(unknown)
    check(mgr.toggleGroupViewMode(gFromTab) && mgr.groupViewMode(gFromTab) == QStringLiteral("list")
            && mgr.toggleGroupViewMode(gFromTab) && mgr.groupViewMode(gFromTab) == QStringLiteral("grid")
            && !mgr.toggleGroupViewMode(QStringLiteral("group-unknown"))
            && mgr.groupViewMode(QStringLiteral("group-unknown")).isEmpty(),
        "RAV-43: toggleGroupViewMode flips grid<->list and handles unknown group IDs cleanly");

    // 5. groupsForPicker includes viewMode.
    bool sawCreatedGrid = false;
    bool sawSubList = false;
    for (auto const& v : mgr.groupsForPicker()) {
        QVariantMap const m = v.toMap();
        if (m.value(QStringLiteral("groupId")).toString() == gCreated)
            sawCreatedGrid = (m.value(QStringLiteral("viewMode")).toString() == QStringLiteral("grid"));
        if (m.value(QStringLiteral("groupId")).toString() == gSub)
            sawSubList = (m.value(QStringLiteral("viewMode")).toString() == QStringLiteral("list"));
    }
    check(sawCreatedGrid && sawSubList,
        "RAV-43: groupsForPicker entries expose per-folder viewMode");

    // 6. Pinning, renaming, recoloring preserve viewMode; subfolders do not inherit parent's grid mode.
    QString const gSub2 = mgr.createGroup(QStringLiteral("Savings"), true, QColor(), gCreated);
    check(mgr.groupViewMode(gSub2) == QStringLiteral("list"),
        "RAV-43: newly created subfolder inside grid parent starts in 'list' mode");
    mgr.renameGroup(gCreated, QStringLiteral("Banking Renamed"));
    mgr.setGroupColor(gCreated, QColor(QStringLiteral("#7AA2F7")));
    mgr.setGroupPinned(gCreated, false);
    mgr.setGroupPinned(gCreated, true);
    check(mgr.groupViewMode(gCreated) == QStringLiteral("grid"),
        "RAV-43: renameGroup, setGroupColor and setGroupPinned preserve viewMode");

    // 7. JSON round-trip and schema version == 1.
    QJsonObject const saved = mgr.serializeSessionToJson();
    check(saved.value(QStringLiteral("version")).toInt(-1) == SessionStore::kSchemaVersion
            && SessionStore::kSchemaVersion == 1,
        "RAV-43: SessionStore schema version remains 1");
    QJsonArray const savedGroups = saved.value(QStringLiteral("groups")).toArray();
    QString jsonCreatedMode;
    QString jsonSubMode;
    for (auto const& gv : savedGroups) {
        QJsonObject const go = gv.toObject();
        if (go.value(QStringLiteral("id")).toString() == gCreated)
            jsonCreatedMode = go.value(QStringLiteral("viewMode")).toString();
        if (go.value(QStringLiteral("id")).toString() == gSub)
            jsonSubMode = go.value(QStringLiteral("viewMode")).toString();
    }
    check(jsonCreatedMode == QStringLiteral("grid") && jsonSubMode == QStringLiteral("list"),
        "RAV-43: serializeSessionToJson writes per-folder viewMode");

    TabManager restored;
    restored.setConfigForTesting(&cfg);
    check(restored.restoreSessionFromJson(saved, false)
            && restored.groupViewMode(gCreated) == QStringLiteral("grid")
            && restored.groupViewMode(gSub) == QStringLiteral("list"),
        "RAV-43: restoreSessionFromJson round-trips grid and list folder viewModes");

    // 8. Legacy v1 sessions (missing key) and corrupt viewMode values fall back to "list".
    QJsonObject legacyRoot = saved;
    QJsonArray legacyGroups;
    int idx = 0;
    for (auto const& gv : savedGroups) {
        QJsonObject go = gv.toObject();
        if (idx == 0)
            go.remove(QStringLiteral("viewMode"));
        else if (idx == 1)
            go.insert(QStringLiteral("viewMode"), QStringLiteral("mosaic"));
        else if (idx == 2)
            go.insert(QStringLiteral("viewMode"), 7);
        legacyGroups.append(go);
        ++idx;
    }
    legacyRoot.insert(QStringLiteral("groups"), legacyGroups);

    TabManager legacyRestored;
    legacyRestored.setConfigForTesting(&cfg);
    check(legacyRestored.restoreSessionFromJson(legacyRoot, false)
            && legacyRestored.groups().size() >= 3
            && legacyRestored.groups().at(0).viewMode == QStringLiteral("list")
            && legacyRestored.groups().at(1).viewMode == QStringLiteral("list")
            && legacyRestored.groups().at(2).viewMode == QStringLiteral("list"),
        "RAV-43: missing, unknown string, and non-string viewMode values restore cleanly as 'list'");

    // 9. Autosave debounce + saveSessionNow persistence on disk.
    QTemporaryDir tempDir;
    QString const sessionFile = tempDir.filePath(QStringLiteral("rav43/session.json"));
    mgr.setSessionPathForTesting(sessionFile);
    mgr.setAutoSaveEnabled(true);
    check(mgr.setGroupViewMode(gSub, QStringLiteral("grid")),
        "RAV-43: toggling subfolder to grid triggers autosave debounce");
    QElapsedTimer waitSave;
    waitSave.start();
    while (!QFileInfo::exists(sessionFile) && waitSave.elapsed() < 1200) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(15);
    }
    check(QFileInfo::exists(sessionFile),
        "RAV-43: autosave debounce writes session.json after setGroupViewMode");
    check(mgr.saveSessionNow(), "RAV-43: saveSessionNow succeeds");
    QFile f(sessionFile);
    QByteArray raw;
    if (f.open(QIODevice::ReadOnly))
        raw = f.readAll();
    check(raw.contains("\"viewMode\": \"grid\"") || raw.contains("\"viewMode\":\"grid\""),
        "RAV-43: persisted session.json contains viewMode=='grid'");
    Q_UNUSED(t2);
    Q_UNUSED(t3);
}

void test_rav43_sidebar_tile_rows()
{
    using namespace Ravel;

    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral(R"TOML(
[sidebar]
new_tab_position = "bottom"
[tabs]
collapsed_group_shows = "active"
)TOML"));

    TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    SidebarListModel model;
    model.setConfig(&cfg);
    model.setTabManager(&mgr);

    int resets = 0;
    int inserts = 0;
    int removes = 0;
    int dataChanges = 0;
    QObject::connect(&model, &QAbstractItemModel::modelReset, &model, [&]() { ++resets; });
    QObject::connect(&model, &QAbstractItemModel::rowsInserted, &model, [&](QModelIndex const&, int, int) { ++inserts; });
    QObject::connect(&model, &QAbstractItemModel::rowsRemoved, &model, [&](QModelIndex const&, int, int) { ++removes; });
    QObject::connect(&model, &QAbstractItemModel::dataChanged, &model,
        [&](QModelIndex const&, QModelIndex const&, QList<int> const&) { ++dataChanges; });

    // 1. Expanded grid folder with 4 tabs -> group header (viewMode=="grid") + 1 tileGrid row (tileCount==4), no tab rows.
    QString const gBank = mgr.createGroup(QStringLiteral("Banking"), /*isPinned=*/true, QColor(QStringLiteral("#9ECE6A")));
    int const b1 = mgr.createTabInGroup(gBank, QStringLiteral("https://bank1.example"), true);
    int const b2 = mgr.createTabInGroup(gBank, QStringLiteral("https://bank2.example"), false);
    int const b3 = mgr.createTabInGroup(gBank, QStringLiteral("https://bank3.example"), false);
    int const b4 = mgr.createTabInGroup(gBank, QStringLiteral("https://bank4.example"), false);
    mgr.setTabLoaded(b3, false);
    mgr.setTabLoaded(b4, false);

    resets = 0;
    inserts = 0;
    removes = 0;
    check(mgr.setGroupViewMode(gBank, QStringLiteral("grid")), "RAV-43: switched Banking folder to grid");
    check(resets == 0 && removes > 0 && inserts > 0,
        "RAV-43: list->grid toggle uses rowsRemoved + rowsInserted with zero modelReset");

    int const gIdx = model.rowIndexForGroup(gBank);
    check(gIdx >= 0
            && model.rowAt(gIdx)->viewMode == QStringLiteral("grid")
            && model.data(model.index(gIdx, 0), SidebarListModel::ViewModeRole).toString() == QStringLiteral("grid"),
        "RAV-43: group header row exposes viewMode=='grid'");
    check(gIdx + 1 < model.rowCount()
            && model.rowAt(gIdx + 1)->kind == QStringLiteral("tileGrid")
            && model.rowAt(gIdx + 1)->rowKey == QStringLiteral("tiles:%1").arg(gBank)
            && model.rowAt(gIdx + 1)->depth == 1
            && model.rowAt(gIdx + 1)->tileCount == 4
            && !model.rowAt(gIdx + 1)->isPeek
            && model.rowAt(gIdx + 1)->isActive,
        "RAV-43: expanded grid folder emits single tileGrid row with rowKey='tiles:<gid>', depth=1, tileCount=4");
    bool hasMemberTabRow = false;
    for (int i = 0; i < model.rowCount(); ++i) {
        if (model.rowAt(i)->kind == QStringLiteral("tab") && model.rowAt(i)->groupId == gBank)
            hasMemberTabRow = true;
    }
    check(!hasMemberTabRow, "RAV-43: expanded grid folder emits no individual tab rows for direct members");
    check(model.rowIndexForTab(b1) == gIdx + 1 && model.rowIndexForTab(b4) == gIdx + 1,
        "RAV-43: rowIndexForTab locates grid member tabs at the tileGrid row index");
    check(model.tileGridCount() == 1 && model.tileLineCount() == 2,
        "RAV-43: tileGridCount==1 and tileLineCount==ceil(4/3)==2");

    // 2. Pinned stack of 2 + 1 tab in a grid folder -> tileCount==2; 2-pane split counts as 1.
    QString const gStackSplit = mgr.createGroup(QStringLiteral("StackSplit"), /*isPinned=*/true);
    int const s1 = mgr.createTabInGroup(gStackSplit, QStringLiteral("https://s1.example"), false);
    int const s2 = mgr.createTabInGroup(gStackSplit, QStringLiteral("https://s2.example"), false);
    int const s3 = mgr.createTabInGroup(gStackSplit, QStringLiteral("https://s3.example"), false);
    mgr.stackTabs(s1, s2);
    mgr.setGroupViewMode(gStackSplit, QStringLiteral("grid"));
    int ssIdx = model.rowIndexForGroup(gStackSplit);
    check(ssIdx >= 0 && ssIdx + 1 < model.rowCount()
            && model.rowAt(ssIdx + 1)->kind == QStringLiteral("tileGrid")
            && model.rowAt(ssIdx + 1)->tileCount == 2
            && model.rowIndexForTab(s1) == ssIdx + 1
            && model.rowIndexForTab(s2) == ssIdx + 1
            && model.rowIndexForTab(s3) == ssIdx + 1,
        "RAV-43: Pinned stack of 2 + 1 tab counts as tileCount==2 and indexes all member tabs");

    int const sp1 = mgr.createTabInGroup(gStackSplit, QStringLiteral("https://sp1.example"), false);
    int const sp2 = mgr.createTabInGroup(gStackSplit, QStringLiteral("https://sp2.example"), false);
    mgr.splitTabs(sp1, sp2);
    ssIdx = model.rowIndexForGroup(gStackSplit);
    check(model.rowAt(ssIdx + 1)->tileCount == 3
            && model.rowIndexForTab(sp1) == ssIdx + 1
            && model.rowIndexForTab(sp2) == ssIdx + 1,
        "RAV-43: 2-pane split in grid folder counts as 1 tile (tileCount==3) and indexes both panes");
    // tileLineCount: Banking (4 -> 2 lines) + StackSplit (3 -> 1 line) = 3 lines
    check(model.tileGridCount() == 2 && model.tileLineCount() == 3,
        "RAV-43: tileLineCount sums ceil(tileCount/3) across multiple grid folders");

    // 3. Empty grid folder emits no tileGrid row; grid folder with subfolder emits grid BEFORE sub-header;
    //    grid subfolder emits its own tileGrid at depth 2.
    QString const gEmpty = mgr.createGroup(QStringLiteral("EmptyGrid"), /*isPinned=*/true);
    mgr.setGroupViewMode(gEmpty, QStringLiteral("grid"));
    int const emptyIdx = model.rowIndexForGroup(gEmpty);
    bool emptyHasGrid = (emptyIdx >= 0 && emptyIdx + 1 < model.rowCount()
        && model.rowAt(emptyIdx + 1)->kind == QStringLiteral("tileGrid")
        && model.rowAt(emptyIdx + 1)->groupId == gEmpty);
    check(!emptyHasGrid, "RAV-43: empty grid folder emits no tileGrid row");

    QString const gSub = mgr.createGroup(QStringLiteral("Cards"), /*isPinned=*/true, QColor(), gBank);
    int const subT1 = mgr.createTabInGroup(gSub, QStringLiteral("https://card1.example"), false);
    mgr.setGroupViewMode(gSub, QStringLiteral("grid"));
    int const bankIdx2 = model.rowIndexForGroup(gBank);
    int const subIdx = model.rowIndexForGroup(gSub);
    check(bankIdx2 >= 0 && subIdx == bankIdx2 + 2
            && model.rowAt(bankIdx2 + 1)->kind == QStringLiteral("tileGrid")
            && model.rowAt(bankIdx2 + 1)->groupId == gBank
            && model.rowAt(subIdx)->kind == QStringLiteral("group")
            && model.rowAt(subIdx)->depth == 1
            && subIdx + 1 < model.rowCount()
            && model.rowAt(subIdx + 1)->kind == QStringLiteral("tileGrid")
            && model.rowAt(subIdx + 1)->groupId == gSub
            && model.rowAt(subIdx + 1)->depth == 2
            && model.rowIndexForTab(subT1) == subIdx + 1,
        "RAV-43: parent tileGrid comes before subfolder header, and grid subfolder emits tileGrid at depth 2");

    // 4. Collapsed modes ("active", "active-and-loaded", "none") & incremental dataChanged (0 modelReset).
    mgr.activateTab(b1);
    resets = 0;
    dataChanges = 0;
    mgr.setGroupExpanded(gBank, false);
    int bankCollapsedIdx = model.rowIndexForGroup(gBank);
    check(resets == 0 && dataChanges > 0
            && bankCollapsedIdx + 1 < model.rowCount()
            && model.rowAt(bankCollapsedIdx + 1)->kind == QStringLiteral("tileGrid")
            && model.rowAt(bankCollapsedIdx + 1)->rowKey == QStringLiteral("tiles:%1").arg(gBank)
            && model.rowAt(bankCollapsedIdx + 1)->isPeek
            && model.rowAt(bankCollapsedIdx + 1)->tileCount == 1
            && model.rowIndexForTab(b1) == bankCollapsedIdx + 1
            && model.rowIndexForTab(b2) == -1,
        "RAV-43: collapsed grid ('active') keeps same tiles:<gid> row as isPeek with only active tab and 0 modelReset");

    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active-and-loaded\"\n"));
    bankCollapsedIdx = model.rowIndexForGroup(gBank);
    // b1 (active, loaded), b2 (loaded), subT1 (loaded in subfolder) qualify; b3 & b4 are unloaded.
    check(model.rowAt(bankCollapsedIdx + 1)->kind == QStringLiteral("tileGrid")
            && model.rowAt(bankCollapsedIdx + 1)->isPeek
            && model.rowAt(bankCollapsedIdx + 1)->tileCount == 3
            && model.rowIndexForTab(b1) == bankCollapsedIdx + 1
            && model.rowIndexForTab(b2) == bankCollapsedIdx + 1
            && model.rowIndexForTab(subT1) == bankCollapsedIdx + 1
            && model.rowIndexForTab(b3) == -1,
        "RAV-43: collapsed grid ('active-and-loaded') includes active + loaded direct and subfolder tabs");

    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"none\"\n"));
    bankCollapsedIdx = model.rowIndexForGroup(gBank);
    bool hasPeekGridUnderNone = (bankCollapsedIdx + 1 < model.rowCount()
        && model.rowAt(bankCollapsedIdx + 1)->kind == QStringLiteral("tileGrid")
        && model.rowAt(bankCollapsedIdx + 1)->groupId == gBank);
    check(!hasPeekGridUnderNone && model.rowIndexForTab(b1) == -1,
        "RAV-43: collapsed grid ('none') emits no tileGrid row");

    // Re-expand under "active" mode: stays incremental with 0 modelReset.
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
    resets = 0;
    dataChanges = 0;
    mgr.setGroupExpanded(gBank, true);
    check(resets == 0 && dataChanges > 0
            && model.rowAt(model.rowIndexForGroup(gBank) + 1)->tileCount == 4
            && !model.rowAt(model.rowIndexForGroup(gBank) + 1)->isPeek,
        "RAV-43: expanding grid folder updates tiles:<gid> via dataChanged with zero modelReset");

    // 5. Folder-scoped SidebarListModel (depth=0, no divider/newTab/group/tileGrid, peek filter, rowsMoved).
    SidebarListModel scoped;
    scoped.setConfig(&cfg);
    scoped.setTabManager(&mgr);
    scoped.setScopeGroupId(gBank);
    check(scoped.rowCount() == 4, "RAV-43: scoped SidebarListModel lists exact 4 direct members");
    bool scopedClean = true;
    for (int i = 0; i < scoped.rowCount(); ++i) {
        auto const* r = scoped.rowAt(i);
        if (!r || (r->kind != QStringLiteral("tab") && r->kind != QStringLiteral("split")) || r->depth != 0)
            scopedClean = false;
    }
    check(scopedClean, "RAV-43: scoped model emits only tab/split rows at depth=0 (no divider/newTab/group/tileGrid)");

    scoped.setScopePeekOnly(true);
    check(scoped.rowCount() == 1 && scoped.rowAt(0)->tabId == b1 && scoped.rowAt(0)->isPeek,
        "RAV-43: scoped model with scopePeekOnly=true applies collapsed_group_shows='active'");
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active-and-loaded\"\n"));
    check(scoped.rowCount() == 3,
        "RAV-43: scoped model with scopePeekOnly=true includes loaded subfolder members under 'active-and-loaded'");
    scoped.setScopePeekOnly(false);
    check(scoped.rowCount() == 4, "RAV-43: clearing scopePeekOnly returns direct members");

    int scopedMoves = 0;
    int scopedResets = 0;
    QObject::connect(&scoped, &QAbstractItemModel::rowsMoved, &scoped,
        [&](QModelIndex const&, int, int, QModelIndex const&, int) { ++scopedMoves; });
    QObject::connect(&scoped, &QAbstractItemModel::modelReset, &scoped, [&]() { ++scopedResets; });
    mgr.reorderTabRelative(b1, b4, /*insertAfter=*/true);
    check(scopedMoves == 1 && scopedResets == 0
            && scoped.rowAt(0)->tabId == b2
            && scoped.rowAt(3)->tabId == b1,
        "RAV-43: reorderTabRelative inside scoped folder emits rowsMoved==1 and modelReset==0");
}

bool essentialSlotsIntact(Ravel::TabManager const& mgr, int removedTab = -1)
{
    for (QString const& slot : mgr.essentialSlots()) {
        if (slot.startsWith(QStringLiteral("tab:"))) {
            int const tid = slot.mid(4).toInt();
            if (mgr.tabById(tid) == nullptr || tid == removedTab)
                return false;
        } else if (slot.startsWith(QStringLiteral("stack:"))) {
            auto const* st = mgr.stackById(slot.mid(6));
            if (!st)
                return false;
            for (int mid : st->memberTabIds) {
                if (mgr.tabById(mid) == nullptr)
                    return false;
            }
        }
    }
    return true;
}
}

void test_rav44_deferred_batch_import()
{
    Ravel::RavelConfig cfg(false);
    Ravel::TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    int const initialTab = mgr.createTab(QStringLiteral("https://existing.example.com/"), true);
    int const essentialTab = mgr.createTab(QStringLiteral("https://essential.example.com/"), false);
    mgr.setTabEssential(essentialTab, true);

    QString const origWs = mgr.activeWorkspaceId();
    QString const targetWs = mgr.createWorkspace(QStringLiteral("Work"));
    // Create an existing pinned folder in targetWs to test case-insensitive merge
    mgr.switchWorkspace(targetWs);
    QString const existingGroupId = mgr.createGroup(QStringLiteral("Reading"), /*isPinned=*/true);
    int const existingTargetTab = mgr.createTab(QStringLiteral("https://already-in-work.example.com/"), false);
    mgr.switchWorkspace(origWs);
    mgr.activateTab(initialTab);

    QString const sandboxWs = mgr.createWorkspace(QStringLiteral("Private"));
    cfg.setSpaceLoginsMode(sandboxWs, QStringLiteral("sandboxed"));
    QString const autoWs = mgr.ensureAutomationSpace();

    // Signal spies via QObject::connect
    int rowsInsertedSignals = 0;
    int lastInsertedCount = 0;
    int tabCreatedSignals = 0;
    int tabsImportedSignals = 0;
    QString importedBatchFromSig;
    int importedCountFromSig = 0;
    QObject::connect(&mgr, &QAbstractItemModel::rowsInserted, &mgr, [&](QModelIndex const&, int first, int last) {
        ++rowsInsertedSignals;
        lastInsertedCount = last - first + 1;
    });
    QObject::connect(&mgr, &Ravel::TabManager::tabCreated, &mgr, [&](int, bool) { ++tabCreatedSignals; });
    QObject::connect(&mgr, &Ravel::TabManager::tabsImported, &mgr, [&](QString const& bid, int cnt) {
        ++tabsImportedSignals;
        importedBatchFromSig = bid;
        importedCountFromSig = cnt;
    });

    // Build plan with:
    // - top folder "reading" (lowercase -> must merge into existingGroupId!)
    // - subfolder "Docs" under "reading"
    // - brand-new folder "News"
    // - duplicate of global Essential URL, duplicate of existingTargetTab URL, intra-batch duplicate
    // - 5 unique items + 1 forcePinned item
    QVector<Ravel::ImportPlanFolder> const folders = {
        { QStringLiteral("f1"), QStringLiteral("reading"), {} },
        { QStringLiteral("f2"), QStringLiteral("Docs"), QStringLiteral("f1") },
        { QStringLiteral("f3"), QStringLiteral("News"), {} },
    };
    QVector<Ravel::ImportPlanItem> const items = {
        { QStringLiteral("https://essential.example.com/"), QStringLiteral("Dup Essential"), QStringLiteral("f1"), false },
        { QStringLiteral("https://already-in-work.example.com/"), QStringLiteral("Dup In Work"), QStringLiteral("f1"), false },
        { QStringLiteral("https://a.example.com/"), QStringLiteral("Alpha"), QStringLiteral("f1"), false },
        { QStringLiteral("https://a.example.com:443"), QStringLiteral("Alpha Dup"), QStringLiteral("f1"), false },
        { QStringLiteral("https://b.example.com/guide"), QStringLiteral("Beta Docs"), QStringLiteral("f2"), false },
        { QStringLiteral("https://c.example.com/news"), QStringLiteral("Gamma News"), QStringLiteral("f3"), false },
        { QStringLiteral("https://d.example.com/loose"), QStringLiteral("Delta Loose"), {}, false },
        { QStringLiteral("https://pin.example.com/"), QStringLiteral("Pinned Tab"), {}, true },
    };

    // 1. Reject sandboxed & Automation targets
    auto const sandboxRes = mgr.applyImportPlan(sandboxWs, true, folders, items);
    auto const autoRes = mgr.applyImportPlan(autoWs, true, folders, items);
    check(sandboxRes.addedTabs == 0 && autoRes.addedTabs == 0 && rowsInsertedSignals == 0,
        "RAV-44: sandboxed and Automation Spaces are rejected by applyImportPlan");

    // 2. Apply into targetWs while current workspace stays origWs
    auto const res = mgr.applyImportPlan(targetWs, /*pinned=*/true, folders, items);
    check(res.addedTabs == 5
            && res.skippedDuplicates == 3
            && res.mergedFolders == 1
            && res.addedFolders == 2
            && !res.batchId.isEmpty(),
        "RAV-44: applyImportPlan deduplicates against target+Essentials, merges same-name folder, and creates new folders");
    check(rowsInsertedSignals == 1 && lastInsertedCount == 5 && tabCreatedSignals == 0
            && tabsImportedSignals == 1 && importedBatchFromSig == res.batchId && importedCountFromSig == 5,
        "RAV-44: single rowsInserted signal for all 5 tabs, 0 tabCreated, 1 tabsImported");
    check(mgr.activeTabId() == initialTab && mgr.activeWorkspaceId() == origWs,
        "RAV-44: activeTabId and activeWorkspaceId unchanged after batch import");

    // 3. Every imported row is unloaded, explicitlyUnloaded, discarded, in targetWs, with no webView
    bool allDeferred = true;
    int mergedFolderTabId = -1;
    int newsFolderTabId = -1;
    for (int tid : res.createdTabIds) {
        auto const* tab = mgr.tabById(tid);
        if (!tab || tab->isLoaded || !tab->explicitlyUnloaded
            || mgr.tabLifecycleState(tid) != QStringLiteral("discarded")
            || tab->workspaceId != targetWs || tab->isActive || !tab->isPinned || tab->webView) {
            allDeferred = false;
        }
        if (tab && tab->url == QStringLiteral("https://a.example.com/"))
            mergedFolderTabId = tid;
        if (tab && tab->url == QStringLiteral("https://c.example.com/news"))
            newsFolderTabId = tid;
    }
    check(allDeferred, "RAV-44: every imported tab starts unloaded, discarded, explicitlyUnloaded, pinned, in targetWs");
    check(mergedFolderTabId > 0 && mgr.tabById(mergedFolderTabId)->groupId == existingGroupId,
        "RAV-44: case-insensitive existing folder merged without duplication");

    // 4. Created groups live in targetWs (not current origWs) and start collapsed
    bool allGroupsInTargetCollapsed = !res.createdGroupIds.isEmpty();
    for (QString const& gid : res.createdGroupIds) {
        auto const* grp = mgr.groupById(gid);
        if (!grp || grp->workspaceId != targetWs || grp->isExpanded || !grp->isPinned)
            allGroupsInTargetCollapsed = false;
    }
    check(allGroupsInTargetCollapsed, "RAV-44: imported folders belong to target Space and start collapsed");

    // 5. Session JSON round-trip keeps "unloaded": true on all imported tabs
    QJsonObject const saved = mgr.serializeSessionToJson();
    int serializedUnloadedImported = 0;
    for (auto const& v : saved.value(QStringLiteral("tabs")).toArray()) {
        QJsonObject const o = v.toObject();
        if (res.createdTabIds.contains(o.value(QStringLiteral("id")).toInt())) {
            if (o.value(QStringLiteral("unloaded")).toBool(false))
                ++serializedUnloadedImported;
        }
    }
    check(serializedUnloadedImported == 5,
        "RAV-44: session JSON serialization keeps unloaded=true for all imported tabs");
    Ravel::TabManager restored;
    check(restored.restoreSessionFromJson(saved, false), "RAV-44: imported session restores cleanly");
    bool restoredAllUnloaded = true;
    for (int tid : res.createdTabIds) {
        if (!restored.isTabUnloaded(tid))
            restoredAllUnloaded = false;
    }
    check(restoredAllUnloaded, "RAV-44: session JSON round-trip keeps imported tabs unloaded");

    // 6. Undo keeps a tab woken by the user, removes the remaining unloaded tabs & now-empty new groups,
    //    and never pushes undone tabs onto the closed-tabs stack
    int const closedBeforeUndo = mgr.closedTabCount();
    QString const newsGroupId = mgr.tabById(newsFolderTabId)->groupId;
    mgr.activateTab(mergedFolderTabId); // wake 1 imported tab before undo
    check(mgr.undoImportBatch(res.batchId), "RAV-44: undoImportBatch succeeds");
    check(mgr.tabById(mergedFolderTabId) != nullptr, "RAV-44: undo keeps woken/opened imported tab");
    check(mgr.tabById(newsFolderTabId) == nullptr, "RAV-44: undo removes still-unloaded imported tabs");
    check(mgr.groupById(newsGroupId) == nullptr, "RAV-44: undo removes now-empty created group");
    check(mgr.groupById(existingGroupId) != nullptr, "RAV-44: undo preserves pre-existing merged group");
    check(mgr.closedTabCount() == closedBeforeUndo, "RAV-44: undo does not push onto closed-tabs stack");

    // 7. Undo regression: sleeping imported tabs promoted to Essential, stacked, or split survive
    //    undoImportBatch with ZERO dangling stack members, split members, or Essential slots.
    {
        QVector<Ravel::ImportPlanItem> const guardItems = {
            { QStringLiteral("https://stack-a.example.com/"), QStringLiteral("Stack A"), {}, false },
            { QStringLiteral("https://stack-b.example.com/"), QStringLiteral("Stack B"), {}, false },
            { QStringLiteral("https://ess-promoted.example.com/"), QStringLiteral("Ess Promoted"), {}, false },
            { QStringLiteral("https://split-a.example.com/"), QStringLiteral("Split A"), {}, false },
            { QStringLiteral("https://split-b.example.com/"), QStringLiteral("Split B"), {}, false },
            { QStringLiteral("https://plain-undo.example.com/"), QStringLiteral("Plain Undo"), {}, false },
        };
        auto const gRes = mgr.applyImportPlan(targetWs, /*pinned=*/true, {}, guardItems);
        check(gRes.addedTabs == 6 && gRes.createdTabIds.size() == 6,
            "RAV-44 undo-guard: imported 6 sleeping tabs for stack/Essential/split undo test");

        int const sA = gRes.createdTabIds[0];
        int const sB = gRes.createdTabIds[1];
        int const essId = gRes.createdTabIds[2];
        int const spA = gRes.createdTabIds[3];
        int const spB = gRes.createdTabIds[4];
        int const plainId = gRes.createdTabIds[5];

        QString const stackId = mgr.stackTabs(sA, sB);
        mgr.setTabEssential(essId, true);
        QString const splitId = mgr.splitTabs(spA, spB, /*insertBefore=*/false, /*activate=*/false);
        check(!stackId.isEmpty() && mgr.isTabEssential(essId) && !splitId.isEmpty(),
            "RAV-44 undo-guard: stacked, Essential-promoted, and split sleeping tabs prepared");

        check(mgr.undoImportBatch(gRes.batchId), "RAV-44 undo-guard: undoImportBatch succeeds");
        check(mgr.tabById(plainId) == nullptr, "RAV-44 undo-guard: untouched sleeping tab removed");
        check(mgr.tabById(sA) != nullptr && mgr.tabById(sB) != nullptr,
            "RAV-44 undo-guard: stacked sleeping imported tabs survive undo");
        check(mgr.tabById(essId) != nullptr && mgr.isTabEssential(essId),
            "RAV-44 undo-guard: Essential-promoted sleeping imported tab survives undo");
        check(mgr.tabById(spA) != nullptr && mgr.tabById(spB) != nullptr,
            "RAV-44 undo-guard: split sleeping imported tabs survive undo");

        int danglingStackMembers = 0;
        for (auto const& st : mgr.stacks()) {
            for (int mid : st.memberTabIds) {
                if (mgr.tabById(mid) == nullptr)
                    ++danglingStackMembers;
            }
        }
        int danglingSplitMembers = 0;
        for (auto const& sg : mgr.splitGroups()) {
            for (int pid : sg.paneTabIds) {
                if (mgr.tabById(pid) == nullptr)
                    ++danglingSplitMembers;
            }
        }
        check(danglingStackMembers == 0 && essentialSlotsIntact(mgr) && danglingSplitMembers == 0,
            "RAV-44 undo-guard: zero dangling stack members, Essential slots, or split panes after undoImportBatch");
    }
    Q_UNUSED(existingTargetTab);
}

void test_rav45_reader_mode_state_machine()
{
    using Ravel::RavelConfig;
    using Ravel::TabManager;

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(false);
    TabManager tm;
    tm.setConfigForTesting(&cfg);

    QString const validArticleJson = QStringLiteral(
        "{\"v\":1,\"ok\":true,\"title\":\"Reader Test Article\",\"site\":\"Example\","
        "\"blocks\":["
        "{\"t\":\"p\",\"r\":[{\"x\":\"")
        + QString(200, QLatin1Char('a'))
        + QStringLiteral("\"}]},"
        "{\"t\":\"p\",\"r\":[{\"x\":\"")
        + QString(200, QLatin1Char('b'))
        + QStringLiteral("\"}]},"
        "{\"t\":\"p\",\"r\":[{\"x\":\"")
        + QString(200, QLatin1Char('c'))
        + QStringLiteral("\"}]}"
        "]}");

    int const tabA = tm.createTab(QStringLiteral("https://example.com/article-a"), true);
    int const tabB = tm.createTab(QStringLiteral("https://example.com/article-b"), false);
    tm.activateTab(tabA);

    struct PendingExtract {
        int tabId { -1 };
        std::function<void(QString)> cb;
    };
    QVector<PendingExtract> pending;
    tm.setReaderExtractHookForTesting([&pending](int tabId, std::function<void(QString)> cb) {
        pending.append(PendingExtract { tabId, std::move(cb) });
    });

    int focusRequestedTab = -1;
    QString lastUnavailableReason;
    QString lastExitCause;
    int exitCount = 0;
    QObject::connect(&tm, &TabManager::readerFocusRequested, [&](int tid) { focusRequestedTab = tid; });
    QObject::connect(&tm, &TabManager::readerUnavailable, [&](int, QString const& r) { lastUnavailableReason = r; });
    QObject::connect(&tm, &TabManager::readerExited, [&](int, QString const& c) {
        lastExitCause = c;
        ++exitCount;
    });

    // 1. off -> loading -> on
    check(tm.activeReaderState() == QStringLiteral("off") && !tm.activeReaderOn() && tm.activeReaderAvailable(),
        "RAV-45: reader starts off and available on web tab");
    check(tm.toggleReaderMode(tabA) && tm.activeReaderState() == QStringLiteral("loading") && pending.size() == 1,
        "RAV-45: toggleReaderMode transitions off -> loading");
    auto firstReq = pending.takeFirst();
    firstReq.cb(validArticleJson);
    check(tm.activeReaderState() == QStringLiteral("on")
            && tm.activeReaderOn()
            && tm.readerArticleModel(tabA) != nullptr
            && tm.activeReaderMinutes() >= 1
            && focusRequestedTab == tabA,
        "RAV-45: extraction completion transitions loading -> on and requests reader focus");

    // 2. focusActiveWebView routes to readerFocusRequested while reader is on
    focusRequestedTab = -1;
    tm.focusActiveWebView();
    check(focusRequestedTab == tabA,
        "RAV-45: focusActiveWebView emits readerFocusRequested when reader is on");

    // 3. Per-tab isolation: A on, switch to B (off), back to A (still on)
    tm.activateTab(tabB);
    check(tm.activeReaderState() == QStringLiteral("off") && !tm.activeReaderOn(),
        "RAV-45: switching to tab B shows reader off");
    tm.activateTab(tabA);
    check(tm.activeReaderState() == QStringLiteral("on") && tm.activeReaderOn() && tm.readerArticleModel(tabA) != nullptr,
        "RAV-45: switching back to tab A keeps reader on");

    // 4. Reader state absent from session JSON
    QString const sessionStr = QString::fromUtf8(QJsonDocument(tm.serializeSessionToJson()).toJson(QJsonDocument::Compact));
    check(!sessionStr.contains(QStringLiteral("readerState"))
            && !sessionStr.contains(QStringLiteral("Reader Test Article")),
        "RAV-45: reader state and article content are absent from session JSON");

    // 5. Fragment-only URL change keeps reader; path change exits it
    tm.setTabUrlForTesting(tabA, QStringLiteral("https://example.com/article-a#section-2"));
    check(tm.activeReaderOn(), "RAV-45: fragment-only URL change keeps reader on");
    tm.setTabUrlForTesting(tabA, QStringLiteral("https://example.com/article-other"));
    check(!tm.activeReaderOn() && lastExitCause == QStringLiteral("navigation"),
        "RAV-45: path URL change exits reader with cause=navigation");

    // 6. Toggle during loading cancels and late callback is dropped
    check(tm.toggleReaderMode(tabA) && tm.activeReaderState() == QStringLiteral("loading") && pending.size() == 1,
        "RAV-45: re-entering starts loading");
    check(tm.toggleReaderMode(tabA) && tm.activeReaderState() == QStringLiteral("off"),
        "RAV-45: toggle during loading cancels back to off");
    auto cancelledReq = pending.takeFirst();
    cancelledReq.cb(validArticleJson);
    check(tm.activeReaderState() == QStringLiteral("off") && tm.readerArticleModel(tabA) == nullptr,
        "RAV-45: late callback after cancel is silently dropped");

    // 7. navGen change drops stale extraction result and resets loading cleanly to off
    lastUnavailableReason.clear();
    check(tm.toggleReaderMode(tabA) && pending.size() == 1, "RAV-45: loading started for navGen race");
    tm.bumpTabNavigationGenerationForTesting(tabA);
    auto staleNavReq = pending.takeFirst();
    staleNavReq.cb(validArticleJson);
    check(tm.activeReaderState() == QStringLiteral("off")
            && tm.readerArticleModel(tabA) == nullptr
            && lastUnavailableReason.isEmpty(),
        "RAV-45: mismatched navGen drops result and resets loading cleanly back to off");

    // 8. not-article emits readerUnavailable and sets activeReaderUnavailableHere
    lastUnavailableReason.clear();
    check(tm.toggleReaderMode(tabA) && pending.size() == 1, "RAV-45: loading started for not-article");
    auto notArtReq = pending.takeFirst();
    notArtReq.cb(QStringLiteral("{\"v\":1,\"ok\":false,\"reason\":\"not-article\"}"));
    check(tm.activeReaderState() == QStringLiteral("off")
            && lastUnavailableReason == QStringLiteral("not-article")
            && tm.activeReaderUnavailableHere(),
        "RAV-45: not-article emits readerUnavailable and sets activeReaderUnavailableHere");

    // 9. Exits on PiP, fullscreen, agent (when automation enabled), unload
    auto enterNow = [&]() {
        tm.toggleReaderMode(tabA);
        if (!pending.isEmpty())
            pending.takeFirst().cb(validArticleJson);
    };

    enterNow();
    check(tm.activeReaderOn(), "RAV-45: entered reader before PiP test");
    tm.setTabInPip(tabA, true);
    check(!tm.activeReaderOn() && lastExitCause == QStringLiteral("pip"), "RAV-45: PiP exits reader");
    tm.setTabInPip(tabA, false);

    enterNow();
    check(tm.activeReaderOn(), "RAV-45: entered reader before fullscreen test");
    tm.setTabHtmlFullscreenForTesting(tabA, true);
    check(!tm.activeReaderOn() && lastExitCause == QStringLiteral("fullscreen"), "RAV-45: fullscreen exits reader");
    tm.setTabHtmlFullscreenForTesting(tabA, false);

    cfg.setAutomationEnabled(true);
    enterNow();
    check(tm.activeReaderOn(), "RAV-45: entered reader before agent test");
    tm.setTabAgentActive(tabA, true);
    check(!tm.activeReaderOn() && lastExitCause == QStringLiteral("agent"), "RAV-45: agentActive exits reader");
    tm.setTabAgentActive(tabA, false);
    cfg.setAutomationEnabled(false);

    enterNow();
    check(tm.activeReaderOn(), "RAV-45: entered reader before unload test");
    tm.unloadTab(tabA);
    check(tm.tabById(tabA)->readerState == QStringLiteral("off") && lastExitCause == QStringLiteral("unloaded"),
        "RAV-45: unload exits reader with cause=unloaded");

    // Close tab deletes readerModel cleanly with NO readerExited signal
    tm.activateTab(tabB);
    tm.toggleReaderMode(tabB);
    pending.takeFirst().cb(validArticleJson);
    check(tm.activeReaderOn(), "RAV-45: tab B reader on before close");
    int const exitsBeforeClose = exitCount;
    tm.closeTab(tabB);
    check(exitCount == exitsBeforeClose, "RAV-45: closeTab deletes reader model without emitting readerExited");

    tm.setReaderExtractHookForTesting({});
}

static void test_rav46_ardia_native_import_and_undo()
{
    Ravel::TabManager mgr;
    QString const targetWs = mgr.createWorkspace(QStringLiteral("Ardia"));

    // 1. Pre-populate 10 existing Essentials (1 of which duplicates an Ardia Essential URL)
    int existingEssTabId = -1;
    for (int i = 0; i < 10; ++i) {
        int const tid = mgr.createTab(QStringLiteral("https://existing-ess-%1.example.test/").arg(i), false);
        mgr.setTabEssential(tid, true);
        if (i == 0)
            existingEssTabId = tid;
    }
    check(mgr.essentialSlots().size() == 10, "RAV-46: 10 pre-existing Essentials created");
    int const activeTabBefore = mgr.activeTabId();
    QString const activeWsBefore = mgr.activeWorkspaceId();

    // 2. Build an Ardia plan with:
    //    - 5 Essentials (1 dup of existing-ess-0 + 4 new -> 2 fit up to cap 12, 2 overflow cleanly to loose Pinned)
    //    - 1 Pinned Folder ("Dev") with 1 Pinned Tab (forcePinned=true)
    //    - 1 Loose Pinned Tab (forcePinned=true)
    //    - 2 Open Today Tabs (forceToday=true)
    QVector<Ravel::ImportPlanFolder> const folders = {
        { QStringLiteral("f-dev"), QStringLiteral("Dev"), {}, /*forcePinned=*/true },
    };
    QVector<Ravel::ImportPlanItem> const items = {
        { QStringLiteral("https://existing-ess-0.example.test/"), QStringLiteral("Dup Ess"), {}, false, /*isEssential=*/true, false },
        { QStringLiteral("https://ardia-ess-1.example.test/"), QStringLiteral("Ardia Ess 1"), {}, false, /*isEssential=*/true, false },
        { QStringLiteral("https://ardia-ess-2.example.test/"), QStringLiteral("Ardia Ess 2"), {}, false, /*isEssential=*/true, false },
        { QStringLiteral("https://ardia-ess-overflow-1.example.test/"), QStringLiteral("Overflow 1"), {}, false, /*isEssential=*/true, false },
        { QStringLiteral("https://ardia-ess-overflow-2.example.test/"), QStringLiteral("Overflow 2"), {}, false, /*isEssential=*/true, false },
        { QStringLiteral("https://ardia-folder-pin.example.test/"), QStringLiteral("Folder Pin"), QStringLiteral("f-dev"), /*forcePinned=*/true, false, false },
        { QStringLiteral("https://ardia-loose-pin.example.test/"), QStringLiteral("Loose Pin"), {}, /*forcePinned=*/true, false, false },
        { QStringLiteral("https://ardia-open-1.example.test/"), QStringLiteral("Open 1"), {}, false, false, /*forceToday=*/true },
        { QStringLiteral("https://ardia-open-2.example.test/"), QStringLiteral("Open 2"), {}, false, false, /*forceToday=*/true },
    };

    int rowsInsertedCalls = 0;
    int tabCreatedCalls = 0;
    int tabsImportedCalls = 0;
    QObject::connect(&mgr, &QAbstractItemModel::rowsInserted, [&]() { ++rowsInsertedCalls; });
    QObject::connect(&mgr, &Ravel::TabManager::tabCreated, [&]() { ++tabCreatedCalls; });
    QObject::connect(&mgr, &Ravel::TabManager::tabsImported, [&]() { ++tabsImportedCalls; });

    // Pass pinned=false to verify Ardia's per-item placement overrides (Essentials, forcePinned folders/tabs, forceToday open tabs)
    auto const res = mgr.applyImportPlan(targetWs, /*pinned=*/false, folders, items);
    check(res.skippedDuplicates == 1
            && res.addedTabs == 8
            && res.addedEssentials == 2
            && res.addedPinnedTabs == 4 // 2 overflow Essentials + 1 folder pin + 1 loose pin
            && res.addedOpenTabs == 2
            && res.addedFolders == 1
            && mgr.essentialSlots().size() == Ravel::ImportLimits::kMaxImportedEssentials,
        "RAV-46: applyImportPlan respects 12-Essential cap, deduplicates existing Essentials, pins folders/tabs, and puts open tabs in Today");
    check(rowsInsertedCalls == 1 && tabCreatedCalls == 0 && tabsImportedCalls == 1,
        "RAV-46: single rowsInserted transaction, 0 tabCreated, 1 tabsImported");
    check(mgr.activeTabId() == activeTabBefore && mgr.activeWorkspaceId() == activeWsBefore,
        "RAV-46: activeTabId and activeWorkspaceId unchanged after Ardia batch import");

    bool allUnloadedAndProperlyPlaced = true;
    int ess1Id = -1;
    int ess2Id = -1;
    int open1Id = -1;
    int folderPinId = -1;
    for (int tid : res.createdTabIds) {
        auto const* t = mgr.tabById(tid);
        if (!t || t->isLoaded || !t->explicitlyUnloaded
            || t->lifecycleState != Ravel::LifecycleState::Discarded) {
            allUnloadedAndProperlyPlaced = false;
            continue;
        }
        if (t->url == QStringLiteral("https://ardia-ess-1.example.test/")) {
            ess1Id = tid;
            if (!t->isEssential || t->isPinned || !t->groupId.isEmpty())
                allUnloadedAndProperlyPlaced = false;
        } else if (t->url == QStringLiteral("https://ardia-ess-2.example.test/")) {
            ess2Id = tid;
            if (!t->isEssential || t->isPinned || !t->groupId.isEmpty())
                allUnloadedAndProperlyPlaced = false;
        } else if (t->url == QStringLiteral("https://ardia-folder-pin.example.test/")) {
            folderPinId = tid;
            auto const* grp = mgr.groupById(t->groupId);
            if (t->isEssential || !t->isPinned || !grp || !grp->isPinned || grp->name != QStringLiteral("Dev"))
                allUnloadedAndProperlyPlaced = false;
        } else if (t->url == QStringLiteral("https://ardia-open-1.example.test/")) {
            open1Id = tid;
            if (t->isEssential || t->isPinned || !t->groupId.isEmpty() || t->workspaceId != targetWs)
                allUnloadedAndProperlyPlaced = false;
        }
    }
    check(allUnloadedAndProperlyPlaced && ess1Id > 0 && ess2Id > 0 && folderPinId > 0 && open1Id > 0,
        "RAV-46: every imported Essential, Pinned folder tab, and Open Today tab starts unloaded/discarded with exact placement");

    // 3. Undo batch:
    //    - Leave ess1 untouched -> MUST be removed and cleaned from essentialSlots!
    //    - Stack ess2 with existingEssTabId -> MUST survive undo with 0 dangling slots/stacks!
    //    - Leave pinned folder tabs & open tabs untouched -> MUST be removed along with empty "Dev" folder!
    QString const essStackId = mgr.stackTabs(existingEssTabId, ess2Id);
    check(!essStackId.isEmpty(), "RAV-46: stacked imported Essential with existing Essential");

    int const closedBeforeUndo = mgr.closedTabCount();
    check(mgr.undoImportBatch(res.batchId), "RAV-46: undoImportBatch succeeds");
    check(mgr.tabById(ess1Id) == nullptr, "RAV-46: untouched imported Essential removed on undo");
    check(mgr.tabById(ess2Id) != nullptr && mgr.isTabEssential(ess2Id),
        "RAV-46: stacked imported Essential survives undo");
    check(mgr.tabById(folderPinId) == nullptr && mgr.tabById(open1Id) == nullptr,
        "RAV-46: untouched pinned folder tab and open Today tab removed on undo");
    check(mgr.workspaceTabCount(targetWs) == 0, "RAV-46: target Space has 0 tabs remaining after undo");
    check(mgr.closedTabCount() == closedBeforeUndo, "RAV-46: undo does not push onto closed-tabs stack");

    check(essentialSlotsIntact(mgr, ess1Id),
        "RAV-46: zero dangling essentialSlots or stack members after undoImportBatch");

    // 4. Deleting an empty newly created Space while surviving Essentials exist must never leave
    //    any Essential holding a deleted workspaceId.
    check(mgr.deleteWorkspace(targetWs), "RAV-46: deleteWorkspace removes empty target Space");
    auto const* survivingEss = mgr.tabById(ess2Id);
    check(survivingEss != nullptr && survivingEss->isEssential
            && survivingEss->workspaceId != targetWs
            && mgr.workspaceById(survivingEss->workspaceId) != nullptr,
        "RAV-46: surviving Essential holds a live Space workspaceId after target Space deletion");
}

void test_workspace_moves_and_session_boundary()
{
    Ravel::RavelConfig cfg(false);
    Ravel::TabManager tm;
    tm.setConfigForTesting(&cfg);

    Ravel::WorkspacesModel wsModel;
    wsModel.setTabManager(&tm);

    QString const personalWs = QStringLiteral("default");
    QString const workWs = tm.createWorkspace(QStringLiteral("Work"), QStringLiteral("W"), QColor(QStringLiteral("#9ECE6A")));
    QString const researchWs = tm.createWorkspace(QStringLiteral("Research"), QStringLiteral("R"), QColor(QStringLiteral("#F7768E")));
    QString const research2Ws = tm.createWorkspace(QStringLiteral("Research2"), QStringLiteral("2"), QColor(QStringLiteral("#BB9AF7")));
    cfg.setSpaceLoginsMode(researchWs, QStringLiteral("sandboxed"));
    cfg.setSpaceLoginsMode(research2Ws, QStringLiteral("sandboxed"));
    QString const autoWs = tm.ensureAutomationSpace();

    // Verify WorkspacesModel hides Automation Space when automation.enabled == false
    bool sawAutoWhileOff = false;
    for (int i = 0; i < wsModel.rowCount(); ++i) {
        QModelIndex const idx = wsModel.index(i, 0);
        if (wsModel.data(idx, Ravel::WorkspacesModel::WorkspaceIdRole).toString() == autoWs)
            sawAutoWhileOff = true;
    }
    check(!sawAutoWhileOff, "RAV-42: WorkspacesModel hides Automation Space while automation.enabled is false");

    // Enable automation -> Automation Space appears in WorkspacesModel with IsAutomationRole
    cfg.setAutomationEnabled(true);
    bool sawResearchSandboxed = false;
    bool sawAutoFlag = false;
    for (int i = 0; i < wsModel.rowCount(); ++i) {
        QModelIndex const idx = wsModel.index(i, 0);
        QString const wid = wsModel.data(idx, Ravel::WorkspacesModel::WorkspaceIdRole).toString();
        bool const sb = wsModel.data(idx, Ravel::WorkspacesModel::IsSandboxedRole).toBool();
        bool const isAuto = wsModel.data(idx, Ravel::WorkspacesModel::IsAutomationRole).toBool();
        if (wid == researchWs && sb && !isAuto)
            sawResearchSandboxed = true;
        if (wid == autoWs && isAuto)
            sawAutoFlag = true;
    }
    check(sawResearchSandboxed && sawAutoFlag, "RAV-47: WorkspacesModel exposes isSandboxed and isAutomation roles");
    cfg.setAutomationEnabled(false);

    // 1. Shared->Shared tab move: ok, workspaceId updated, placed after dest's last same-section row,
    //    source lastActiveTabId reset if needed, crossedBoundary=false, isLoaded unchanged.
    int const p1 = tm.createTab(QStringLiteral("https://p1.example.com"), true);
    int const p2 = tm.createTab(QStringLiteral("https://p2.example.com"), false);
    int const w1 = tm.createTabInWorkspace(workWs, QStringLiteral("https://w1.example.com"), false);
    check(tm.tabById(p2)->isLoaded, "RAV-47(1): p2 starts loaded");
    QVariantMap const r1 = tm.moveTabToWorkspace(p2, workWs);
    check(r1.value(QStringLiteral("ok")).toBool()
            && r1.value(QStringLiteral("code")).toString() == QStringLiteral("ok")
            && !r1.value(QStringLiteral("crossedBoundary")).toBool()
            && tm.tabById(p2)->workspaceId == workWs
            && tm.tabById(p2)->isLoaded
            && tm.indexOfTab(p2) > tm.indexOfTab(w1),
        "RAV-47(1): Shared->Shared tab move preserves loaded state and places after dest last same-section row");

    // 2. Moving active tab: active becomes source Space fallback, activeWorkspaceId unchanged, dest.lastActiveTabId == moved.
    int const p3 = tm.createTab(QStringLiteral("https://p3.example.com"), true);
    tm.activateTab(p1);
    check(tm.activeTabId() == p1 && tm.activeWorkspaceId() == personalWs, "RAV-47(2): p1 active in Personal");
    QVariantMap const r2 = tm.moveTabToWorkspace(p1, workWs);
    check(r2.value(QStringLiteral("ok")).toBool()
            && tm.activeWorkspaceId() == personalWs
            && tm.activeTabId() == p3
            && tm.workspaceById(workWs)->lastActiveTabId == p1
            && tm.workspaceById(personalWs)->lastActiveTabId == p3,
        "RAV-47(2): moving active tab activates source fallback and updates dest lastActiveTabId");

    // 3. Moving the last tab of the active Space enters the resting Start Page in active Space.
    QVariantMap const r3 = tm.moveTabToWorkspace(p3, workWs);
    check(r3.value(QStringLiteral("ok")).toBool()
            && tm.activeWorkspaceId() == personalWs
            && tm.activeTabId() == -1
            && tm.startPageState() == QStringLiteral("resting"),
        "RAV-47(3): moving last tab of active Space enters resting Start Page in active Space");

    // 4. Pinned stack via moveStackToWorkspace: all members moved, workspaceId==dest, stack intact, contiguous.
    int const st1 = tm.createTab(QStringLiteral("https://st1.example.com"), false);
    int const st2 = tm.createTab(QStringLiteral("https://st2.example.com"), false);
    tm.setTabPinned(st1, true);
    tm.setTabPinned(st2, true);
    QString const stackId = tm.stackTabs(st1, st2);
    check(!stackId.isEmpty(), "RAV-47(4): created pinned stack");
    QVariantMap const r4 = tm.moveStackToWorkspace(stackId, workWs);
    auto const* movedStack = tm.stackById(stackId);
    check(r4.value(QStringLiteral("ok")).toBool()
            && movedStack != nullptr
            && movedStack->workspaceId == workWs
            && movedStack->memberTabIds == QVector<int>({ st1, st2 })
            && tm.tabById(st1)->workspaceId == workWs
            && tm.tabById(st2)->workspaceId == workWs
            && std::abs(tm.indexOfTab(st1) - tm.indexOfTab(st2)) == 1,
        "RAV-47(4): moveStackToWorkspace preserves stack, member order, and contiguous rows");

    // 5. Split pane moved via moveTabToWorkspace carries whole split, keeps ratios, emits activeTabStateChanged if active.
    int const sp1 = tm.createTab(QStringLiteral("https://sp1.example.com"), true);
    int const sp2 = tm.createTab(QStringLiteral("https://sp2.example.com"), false);
    QString const splitId = tm.splitTabs(sp1, sp2);
    tm.setSplitPaneRatios(splitId, { 0.35, 0.65 });
    int activeStateCount = 0;
    auto splitConn = QObject::connect(&tm, &Ravel::TabManager::activeTabStateChanged, &tm, [&]() { ++activeStateCount; });
    QVariantMap const r5 = tm.moveTabToWorkspace(sp1, workWs);
    QObject::disconnect(splitConn);
    auto const* movedSg = tm.splitGroupById(splitId);
    check(r5.value(QStringLiteral("ok")).toBool()
            && movedSg != nullptr
            && movedSg->workspaceId == workWs
            && tm.tabById(sp1)->workspaceId == workWs
            && tm.tabById(sp2)->workspaceId == workWs
            && movedSg->paneRatios.size() == 2
            && std::abs(movedSg->paneRatios.at(0) - 0.35) < 0.02
            && activeStateCount > 0,
        "RAV-47(5): moving one split pane moves whole split with ratios and emits activeTabStateChanged");

    // 6. Folder (grid, collapsed, coloured, with subfolder, stack and split inside) moves intact.
    QString const parentGrp = tm.createGroup(QStringLiteral("Projects"), true, QColor(QStringLiteral("#7AA2F7")));
    tm.setGroupViewMode(parentGrp, QStringLiteral("grid"));
    tm.setGroupExpanded(parentGrp, false);
    QString const childGrp = tm.createGroup(QStringLiteral("Sub"), true, QColor(QStringLiteral("#BB9AF7")), parentGrp);
    int const gf1 = tm.createTabInGroup(parentGrp, QStringLiteral("https://gf1.example.com"), false);
    int const gf2 = tm.createTabInGroup(parentGrp, QStringLiteral("https://gf2.example.com"), false);
    QString const grpStack = tm.stackTabs(gf1, gf2);
    int const gsp1 = tm.createTabInGroup(childGrp, QStringLiteral("https://gsp1.example.com"), false);
    int const gsp2 = tm.createTabInGroup(childGrp, QStringLiteral("https://gsp2.example.com"), false);
    QString const grpSplit = tm.splitTabs(gsp1, gsp2);
    // 17. Also seed an archived tab and closed tab inside parentGrp before moving!
    int const archSeed = tm.createTab(QStringLiteral("https://arch-seed.example.com"), false);
    QString const todayGrp = tm.createGroup(QStringLiteral("Reading"), false);
    tm.setTabGroup(archSeed, todayGrp);
    tm.setTabLastActiveMsForTesting(archSeed, QDateTime::currentMSecsSinceEpoch() - 48LL * 3600LL * 1000LL);
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\narchive_after = \"12h\"\n"));
    check(tm.runAutoArchivePass() >= 1, "RAV-47(17): seeded archived tab in Reading folder");
    cfg.loadFromTomlStrings(QStringLiteral("[tabs]\narchive_after = \"never\"\n"));
    // Re-apply sandboxed Space modes after loadFromTomlStrings reset in-memory config.
    cfg.setSpaceLoginsMode(researchWs, QStringLiteral("sandboxed"));
    cfg.setSpaceLoginsMode(research2Ws, QStringLiteral("sandboxed"));

    QVariantMap const r6 = tm.moveGroupToWorkspace(parentGrp, workWs);
    auto const* movedParent = tm.groupById(parentGrp);
    auto const* movedChild = tm.groupById(childGrp);
    check(r6.value(QStringLiteral("ok")).toBool()
            && movedParent && movedParent->workspaceId == workWs
            && movedParent->viewMode == QStringLiteral("grid")
            && !movedParent->isExpanded
            && movedParent->color == QColor(QStringLiteral("#7AA2F7"))
            && movedParent->name == QStringLiteral("Projects")
            && movedChild && movedChild->workspaceId == workWs
            && movedChild->parentGroupId == parentGrp
            && tm.stackById(grpStack)->workspaceId == workWs
            && tm.splitGroupById(grpSplit)->workspaceId == workWs
            && tm.tabById(gf1)->workspaceId == workWs
            && tm.tabById(gsp2)->workspaceId == workWs,
        "RAV-47(6): folder move carries subfolder, stack, split and preserves grid/collapsed/color/name/ids");

    {
        Ravel::SidebarListModel card;
        card.setWorkspaceId(workWs);
        card.setTabManager(&tm);
        card.setTabFilter(QStringLiteral(" GF2.EXAMPLE "));
        check(card.rowIndexForStack(grpStack) >= 0 && card.rowCount() == 2 && card.rowIndexForGroup(parentGrp) < 0,
            "RAV-492: searching a collapsed grid finds the stack by a member URL");
        card.setTabFilter(QStringLiteral("gsp1.example"));
        check(card.rowIndexForSplitGroup(grpSplit) >= 0 && card.rowCount() == 2,
            "RAV-492: the same search includes split tabs in a subfolder");
        card.setTabFilter({});
        check(card.rowIndexForGroup(parentGrp) >= 0 && !tm.groupById(parentGrp)->isExpanded,
            "RAV-492: clearing the filter restores the collapsed folder");
    }

    // 17 cont: move Reading folder and verify archived entry follows it to workWs
    QVariantMap const r17 = tm.moveGroupToWorkspace(todayGrp, workWs);
    bool archivedFollowed = false;
    for (QVariant const& v : tm.archivedTabs()) {
        QVariantMap const m = v.toMap();
        if (m.value(QStringLiteral("url")).toString() == QStringLiteral("https://arch-seed.example.com")
            && m.value(QStringLiteral("workspaceId")).toString() == workWs) {
            archivedFollowed = true;
        }
    }
    check(r17.value(QStringLiteral("ok")).toBool() && archivedFollowed,
        "RAV-47(17): archived tabs in moved folder follow it to destination Space");

    // 7. Child folder moved alone becomes top-level in dest.
    QVariantMap const r7 = tm.moveGroupToWorkspace(childGrp, personalWs);
    check(r7.value(QStringLiteral("ok")).toBool()
            && tm.groupById(childGrp)->workspaceId == personalWs
            && tm.groupById(childGrp)->parentGroupId.isEmpty(),
        "RAV-47(7): child folder moved alone becomes top-level in dest");

    // 8. Empty folder moves.
    QString const emptyGrp = tm.createGroup(QStringLiteral("EmptyFolder"), true);
    QVariantMap const r8 = tm.moveGroupToWorkspace(emptyGrp, workWs);
    check(r8.value(QStringLiteral("ok")).toBool()
            && tm.groupById(emptyGrp)->workspaceId == workWs,
        "RAV-47(8): empty folder moves cleanly");

    // 9. Shared->Sandboxed without confirm: needs-confirm and zero mutation.
    int const sbCandidate = tm.createTab(QStringLiteral("https://secret.example.com/magic?token=1"), false);
    QJsonObject const snapBefore = tm.serializeSessionToJson();
    QVariantMap const r9 = tm.moveTabToWorkspace(sbCandidate, researchWs);
    QJsonObject const snapAfter = tm.serializeSessionToJson();
    check(!r9.value(QStringLiteral("ok")).toBool()
            && r9.value(QStringLiteral("code")).toString() == QStringLiteral("needs-confirm")
            && r9.value(QStringLiteral("crossedBoundary")).toBool()
            && snapBefore == snapAfter,
        "RAV-47(9): Shared->Sandboxed without confirm returns needs-confirm with zero mutation");

    // 10. Shared->Sandboxed with confirmBoundary: ok, crossedBoundary, unloaded, explicitlyUnloaded==false,
    //     lifecycleState==discarded, initialUrl==url, discardSnapshot cleared, readerState==off, WorkspaceSandboxedRole==true.
    tm.setReaderExtractHookForTesting([](int, std::function<void(QString)> cb) {
        cb(QStringLiteral("{\"v\":1,\"ok\":true,\"title\":\"Sec\",\"site\":\"Example\",\"blocks\":["
                          "{\"t\":\"p\",\"r\":[{\"x\":\"")
            + QString(200, QLatin1Char('a'))
            + QStringLiteral("\"}]},{\"t\":\"p\",\"r\":[{\"x\":\"")
            + QString(200, QLatin1Char('b'))
            + QStringLiteral("\"}]},{\"t\":\"p\",\"r\":[{\"x\":\"")
            + QString(200, QLatin1Char('c'))
            + QStringLiteral("\"}]}]}"));
    });
    tm.activateTab(sbCandidate);
    tm.toggleReaderMode(sbCandidate);
    check(tm.tabById(sbCandidate)->readerState == QStringLiteral("on"), "RAV-47(10): reader on before crossing");
    // Also test DiscardSnapshot clear on a second crossing tab
    int const sbSnapTab = tm.createTab(QStringLiteral("https://form.example.com"), false);
    Ravel::DiscardSnapshot dsnap;
    dsnap.valid = true;
    dsnap.url = QStringLiteral("https://form.example.com");
    dsnap.scrollY = 420;
    tm.discardTabWithSnapshot(sbSnapTab, dsnap);
    check(tm.tabById(sbSnapTab)->discardSnapshot.has_value(), "RAV-47(10): discardSnapshot present before crossing");

    QVariantMap const r10 = tm.moveTabToWorkspace(sbCandidate, researchWs, { { QStringLiteral("confirmBoundary"), true } });
    int const sbRow = tm.indexOfTab(sbCandidate);
    auto const* movedSb = tm.tabById(sbCandidate);
    check(r10.value(QStringLiteral("ok")).toBool()
            && r10.value(QStringLiteral("crossedBoundary")).toBool()
            && movedSb->workspaceId == researchWs
            && !movedSb->isLoaded
            && !movedSb->explicitlyUnloaded
            && tm.tabLifecycleState(sbCandidate) == QStringLiteral("discarded")
            && movedSb->initialUrl == QStringLiteral("https://secret.example.com/magic?token=1")
            && movedSb->readerState == QStringLiteral("off")
            && tm.data(tm.index(sbRow, 0), Ravel::TabManager::WorkspaceSandboxedRole).toBool(),
        "RAV-47(10): Shared->Sandboxed with confirm unloads tab cleanly, clears reader, sets WorkspaceSandboxedRole");

    tm.moveTabToWorkspace(sbSnapTab, researchWs, { { QStringLiteral("confirmBoundary"), true } });
    check(!tm.tabById(sbSnapTab)->discardSnapshot.has_value(),
        "RAV-47(10b): crossing jar clears in-memory DiscardSnapshot (B5)");
    tm.setReaderExtractHookForTesting({});

    // 11. Sandboxed->Sandboxed: no confirm, stays loaded (same private jar).
    int const sbLoaded = tm.createTabInWorkspace(researchWs, QStringLiteral("https://sb.example.com"), false);
    check(tm.tabById(sbLoaded)->isLoaded, "RAV-47(11): sbLoaded starts loaded");
    QVariantMap const r11 = tm.moveTabToWorkspace(sbLoaded, research2Ws);
    check(r11.value(QStringLiteral("ok")).toBool()
            && !r11.value(QStringLiteral("crossedBoundary")).toBool()
            && tm.tabById(sbLoaded)->workspaceId == research2Ws
            && tm.tabById(sbLoaded)->isLoaded,
        "RAV-47(11): Sandboxed->Sandboxed moves live without confirm");

    // 12. Essential -> Sandboxed Space via moveTabToWorkspace: needs-confirm; with confirm: demoted & unloaded.
    int const ess1 = tm.createTab(QStringLiteral("https://ess1.example.com"), false);
    tm.setTabEssential(ess1, true);
    QVariantMap const r12NoConfirm = tm.moveTabToWorkspace(ess1, researchWs);
    check(!r12NoConfirm.value(QStringLiteral("ok")).toBool()
            && r12NoConfirm.value(QStringLiteral("code")).toString() == QStringLiteral("needs-confirm")
            && tm.tabById(ess1)->isEssential,
        "RAV-47(12a): Essential -> Sandboxed via moveTabToWorkspace requires confirm");
    QVariantMap const r12Confirm = tm.moveTabToWorkspace(ess1, researchWs, { { QStringLiteral("confirmBoundary"), true } });
    check(r12Confirm.value(QStringLiteral("ok")).toBool()
            && !tm.tabById(ess1)->isEssential
            && !tm.tabById(ess1)->isLoaded
            && tm.tabById(ess1)->workspaceId == researchWs
            && !tm.essentialSlots().contains(QStringLiteral("tab:%1").arg(ess1)),
        "RAV-47(12b): confirmed Essential -> Sandboxed demotes, removes slot, and unloads");

    // 13. B6: setTabEssential(true) from Sandboxed Space unloads tab & WorkspaceSandboxedRole=false;
    //         demoting Essential while active Space is Sandboxed unloads tab.
    int const sbToEss = tm.createTabInWorkspace(researchWs, QStringLiteral("https://sb-to-ess.example.com"), false);
    check(tm.tabById(sbToEss)->isLoaded, "RAV-47(13a): sbToEss starts loaded");
    tm.setTabEssential(sbToEss, true);
    check(!tm.tabById(sbToEss)->isEssential && tm.tabById(sbToEss)->isLoaded, "Private promotion requires confirmation");
    tm.setTabEssential(sbToEss, true, true);
    check(tm.tabById(sbToEss)->workspaceId == personalWs, "Private promotion reassigns the Shared Space");
    check(tm.tabById(sbToEss)->isEssential
            && !tm.tabById(sbToEss)->isLoaded
            && !tm.data(tm.index(tm.indexOfTab(sbToEss), 0), Ravel::TabManager::WorkspaceSandboxedRole).toBool(),
        "RAV-47(13a): B6 promote Sandboxed -> Essential unloads tab and clears WorkspaceSandboxedRole");

    int const essToSb = tm.createTab(QStringLiteral("https://ess-to-sb.example.com"), false);
    tm.setTabEssential(essToSb, true);
    tm.switchWorkspace(researchWs);
    check(tm.tabById(essToSb)->isLoaded, "RAV-47(13b): essToSb starts loaded");
    tm.setTabEssential(essToSb, false, true);
    check(!tm.tabById(essToSb)->isEssential
            && tm.tabById(essToSb)->workspaceId == researchWs
            && !tm.tabById(essToSb)->isLoaded,
        "RAV-47(13b): B6 demote Essential into Sandboxed Space unloads tab");
    tm.switchWorkspace(personalWs);

    // 14. A hidden Automation Space remains unavailable. A visible one uses its actual logins.
    int const pAutoTest = tm.createTab(QStringLiteral("https://auto-guard.example.com"), false);
    QVariantMap const approved { { QStringLiteral("confirmBoundary"), true } };
    check(!tm.moveTabToWorkspace(pAutoTest, autoWs, approved).value(QStringLiteral("ok")).toBool(),
        "RAV-492: approval cannot move a tab into a hidden Automation Space");
    cfg.setAutomationEnabled(true);
    auto const pre = tm.checkMoveToWorkspace(QStringLiteral("tab"), QString::number(pAutoTest), autoWs);
    check(pre.value(QStringLiteral("needsConfirm")).toBool() && pre.value(QStringLiteral("destOwnLogins")).toBool()
            && !tm.moveTabToWorkspace(pAutoTest, autoWs).value(QStringLiteral("ok")).toBool()
            && tm.tabById(pAutoTest)->workspaceId == personalWs,
        "RAV-492: moving to own logins asks first and leaves the tab in place");
    tm.setTabAgentActive(pAutoTest, true);
    check(tm.moveTabToWorkspace(pAutoTest, autoWs, approved).value(QStringLiteral("code")) == QStringLiteral("assistant-active"),
        "RAV-492: an assistant starting after preflight blocks this tab");
    tm.pauseAgentOnTab(pAutoTest);
    check(tm.moveTabToWorkspace(pAutoTest, autoWs, approved).value(QStringLiteral("ok")).toBool()
            && !tm.tabById(pAutoTest)->isLoaded && tm.tabById(pAutoTest)->workspaceId == autoWs
            && tm.tabById(pAutoTest)->agentTakenOver && !tm.tabById(pAutoTest)->agentActive,
        "RAV-492: pausing lets the owner move the tab without reloading or retaining assistant control");
    check(tm.moveTabToWorkspace(pAutoTest, personalWs).value(QStringLiteral("needsConfirm")).toBool()
            && tm.moveTabToWorkspace(pAutoTest, personalWs, approved).value(QStringLiteral("ok")).toBool(),
        "RAV-492: leaving own logins requires approval too");
    int const isolated = tm.createTabInWorkspace(researchWs, QStringLiteral("https://private.example/"), false);
    check(tm.sessionJarForWorkspace(autoWs) == "automation" && tm.sessionJarForWorkspace(researchWs) == "sandbox"
            && tm.moveTabToWorkspace(isolated, autoWs).value("needsConfirm").toBool()
            && tm.tabById(isolated)->workspaceId == researchWs && tm.tabById(isolated)->isLoaded,
        "Private to Automation waits for approval");
    check(tm.moveTabToWorkspace(isolated, autoWs, approved).value("ok").toBool()
            && !tm.tabById(isolated)->isLoaded && !tm.undoLastWorkspaceMove()
            && tm.tabById(isolated)->workspaceId == autoWs && tm.undoLastWorkspaceMove(true)
            && tm.tabById(isolated)->workspaceId == researchWs && !tm.tabById(isolated)->isLoaded,
        "Private to Automation unloads and undo must ask again");
    tm.closeTab(isolated);
    int const fromAutoTab = tm.createTabInWorkspace(autoWs, QStringLiteral("https://rescue.example.com"), false);
    QVariantMap const r14Out = tm.moveTabToWorkspace(fromAutoTab, workWs, { { QStringLiteral("confirmBoundary"), true } });
    check(r14Out.value(QStringLiteral("ok")).toBool()
            && tm.tabById(fromAutoTab)->workspaceId == workWs,
        "RAV-47(14b): moving out of Automation Space is allowed");

    // 15. assistant-active refused; allowed after takeOverAgentTab.
    cfg.setAutomationEnabled(true);
    int const agentTab = tm.createTab(QStringLiteral("https://agent.example.com"), false);
    tm.setTabAgentActive(agentTab, true);
    QVariantMap const r15Blocked = tm.moveTabToWorkspace(agentTab, workWs);
    check(!r15Blocked.value(QStringLiteral("ok")).toBool()
            && r15Blocked.value(QStringLiteral("code")).toString() == QStringLiteral("assistant-active"),
        "RAV-47(15a): assistant-active tab is refused");
    tm.takeOverAgentTab(agentTab);
    QVariantMap const r15Allowed = tm.moveTabToWorkspace(agentTab, workWs);
    check(r15Allowed.value(QStringLiteral("ok")).toBool()
            && tm.tabById(agentTab)->workspaceId == workWs,
        "RAV-47(15b): after takeOverAgentTab move is allowed");
    cfg.setAutomationEnabled(false);

    // 16. undoLastWorkspaceMove restores Space, section, group, row order, Essential slot index;
    //     hasWorkspaceMoveUndo goes false; undo after closing moved tab returns false.
    int const essUndo = tm.createTab(QStringLiteral("https://ess-undo.example.com"), false);
    tm.setTabEssential(essUndo, true);
    int const essSlotBefore = tm.essentialSlots().indexOf(QStringLiteral("tab:%1").arg(essUndo));
    int const essRowBefore = tm.indexOfTab(essUndo);
    QVariantMap const r16Move = tm.moveTabToWorkspace(essUndo, workWs);
    check(r16Move.value(QStringLiteral("ok")).toBool() && tm.hasWorkspaceMoveUndo(),
        "RAV-47(16a): move sets hasWorkspaceMoveUndo");
    check(tm.undoLastWorkspaceMove()
            && !tm.hasWorkspaceMoveUndo()
            && tm.tabById(essUndo)->isEssential
            && tm.essentialSlots().indexOf(QStringLiteral("tab:%1").arg(essUndo)) == essSlotBefore
            && tm.indexOfTab(essUndo) == essRowBefore,
        "RAV-47(16b): undoLastWorkspaceMove restores Essential slot index and row");

    int const closeUndoTab = tm.createTab(QStringLiteral("https://close-undo.example.com"), false);
    tm.moveTabToWorkspace(closeUndoTab, workWs);
    tm.closeTab(closeUndoTab);
    check(!tm.undoLastWorkspaceMove() && !tm.hasWorkspaceMoveUndo(),
        "RAV-47(16c): undo after moved tab was closed returns false and clears undo");

    // 18. Session round-trip preserves moved Space/group/stack/split assignments.
    QJsonObject const exported = tm.serializeSessionToJson();
    Ravel::TabManager restored;
    restored.setConfigForTesting(&cfg);
    check(restored.restoreSessionFromJson(exported)
            && restored.groupById(parentGrp) != nullptr
            && restored.groupById(parentGrp)->workspaceId == workWs
            && restored.groupById(parentGrp)->viewMode == QStringLiteral("grid")
            && restored.stackById(stackId) != nullptr
            && restored.stackById(stackId)->workspaceId == workWs
            && restored.splitGroupById(splitId) != nullptr
            && restored.splitGroupById(splitId)->workspaceId == workWs,
        "RAV-47(18): session serialize/restore round-trips moved Spaces, groups, stacks, and splits");
}

void test_cross_space_mutators_refuse()
{
    Ravel::RavelConfig cfg(false);
    Ravel::TabManager tm;
    tm.setConfigForTesting(&cfg);

    QString const space1 = QStringLiteral("default");
    QString const space2 = tm.createWorkspace(QStringLiteral("Work"));
    cfg.setSpaceLoginsMode(space2, QStringLiteral("sandboxed"));

    int const tabA = tm.createTab(QStringLiteral("https://a.example.com"), true);
    int const tabA2 = tm.createTab(QStringLiteral("https://a2.example.com"), false);
    QString const splitInSpace1 = tm.splitTabs(tabA, tabA2);

    tm.switchWorkspace(space2);
    int const tabB = tm.createTab(QStringLiteral("https://b.example.com"), true);
    QString const groupInSpace2 = tm.createGroup(QStringLiteral("WorkFolder"), true);
    tm.switchWorkspace(space1);

    int const tabC = tm.createTab(QStringLiteral("https://c.example.com"), false);

    // Every cross-Space mutator must refuse and leave Space 1 intact.
    check(!tm.reorderTabRelative(tabC, tabB, true) && tm.tabById(tabC)->workspaceId == space1,
        "RAV-47 mutator guard: reorderTabRelative refuses cross-Space");
    tm.setTabGroup(tabC, groupInSpace2);
    check(tm.tabById(tabC)->workspaceId == space1 && tm.tabById(tabC)->groupId.isEmpty(),
        "RAV-47 mutator guard: setTabGroup refuses cross-Space");
    check(!tm.moveTabIntoGroup(tabC, groupInSpace2) && tm.tabById(tabC)->workspaceId == space1,
        "RAV-47 mutator guard: moveTabIntoGroup refuses cross-Space");
    check(tm.splitTabs(tabB, tabC).isEmpty() && tm.tabById(tabC)->workspaceId == space1,
        "RAV-47 mutator guard: splitTabs refuses cross-Space");
    check(!tm.reorderSplitGroupRelative(splitInSpace1, tabB, true)
            && tm.splitGroupById(splitInSpace1)->workspaceId == space1
            && tm.tabById(tabA)->workspaceId == space1,
        "RAV-47 mutator guard: reorderSplitGroupRelative refuses cross-Space");
    check(!tm.setSplitGroupFolder(splitInSpace1, groupInSpace2)
            && tm.splitGroupById(splitInSpace1)->workspaceId == space1,
        "RAV-47 mutator guard: setSplitGroupFolder refuses cross-Space");

    // moveTabToToday on tabB (in space2) while space1 is active keeps it in space2!
    tm.setTabPinned(tabB, true);
    check(tm.moveTabToToday(tabB) && tm.tabById(tabB)->workspaceId == space2 && !tm.tabById(tabB)->isPinned,
        "RAV-47 mutator guard: moveTabToToday keeps non-Essential tab in its own Space");

    int const ess = tm.createTab(QStringLiteral("https://ess-demote.example.com"), false);
    tm.setTabEssential(ess, true);
    check(!tm.reorderTabRelative(ess, tabB, true) && tm.tabById(ess)->isEssential && tm.tabById(ess)->isLoaded,
        "Reorder cannot silently move a Shared Essential to a Sandboxed Space");
}

void test_sidebar_list_model_workspace_targeting()
{
    Ravel::RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\nnew_tab_position = \"top\"\n"));

    struct ProbeTabManager : Ravel::TabManager {
        using QObject::receivers;
    };
    ProbeTabManager tm;
    tm.setConfigForTesting(&cfg);

    QString const space1 = QStringLiteral("default");
    QString const space2 = tm.createWorkspace(QStringLiteral("Work"));

    int const s1Tab = tm.createTab(QStringLiteral("https://s1.example.com"), true);
    int const s1Pin = tm.createTab(QStringLiteral("https://s1pin.example.com"), false);
    tm.setTabPinned(s1Pin, true);

    tm.switchWorkspace(space2);
    int const s2Tab = tm.createTab(QStringLiteral("https://s2.example.com"), true);
    QString const s2GridGrp = tm.createGroup(QStringLiteral("WorkGrid"), true);
    tm.setGroupViewMode(s2GridGrp, QStringLiteral("grid"));
    int const s2GridTab1 = tm.createTabInGroup(s2GridGrp, QStringLiteral("https://wg1.example.com"), false);
    int const s2GridTab2 = tm.createTabInGroup(s2GridGrp, QStringLiteral("https://wg2.example.com"), false);
    tm.switchWorkspace(space1);

    // Collapse pinned globally in Space 1.
    tm.setPinnedCollapsed(true);

    // 1. Default model follows active Space; explicit model shows Space 2 while Space 1 is active.
    Ravel::SidebarListModel mainModel;
    mainModel.setConfig(&cfg);
    mainModel.setTabManager(&tm);

    int const baselineStructureReceivers = tm.receivers(SIGNAL(structureChanged()));

    {
        Ravel::SidebarListModel explicitModel;
        explicitModel.setConfig(&cfg);
        explicitModel.setTabManager(&tm);
        explicitModel.setWorkspaceId(space2);

        check(mainModel.effectiveWorkspaceId() == space1
                && mainModel.rowIndexForTab(s1Tab) >= 0
                && mainModel.rowIndexForTab(s2Tab) == -1
                && explicitModel.effectiveWorkspaceId() == space2
                && !explicitModel.workspaceMissing()
                && explicitModel.rowIndexForTab(s2Tab) >= 0
                && explicitModel.rowIndexForTab(s1Tab) == -1,
            "RAV-47 SidebarListModel: default follows active Space while explicit targets Space 2");

        // 2. Explicit model ignores pinnedCollapsed, has no newTab rows, and DOES have a divider.
        bool explicitHasNewTab = false;
        bool explicitHasDivider = false;
        bool explicitHasPinnedGroup = false;
        for (int i = 0; i < explicitModel.rowCount(); ++i) {
            auto const* row = explicitModel.rowAt(i);
            if (row->kind == QStringLiteral("newTab"))
                explicitHasNewTab = true;
            if (row->kind == QStringLiteral("divider"))
                explicitHasDivider = true;
            if (row->kind == QStringLiteral("group") && row->groupId == s2GridGrp)
                explicitHasPinnedGroup = true;
        }
        bool mainHasNewTab = false;
        for (int i = 0; i < mainModel.rowCount(); ++i) {
            if (mainModel.rowAt(i)->kind == QStringLiteral("newTab"))
                mainHasNewTab = true;
        }
        check(mainHasNewTab && !explicitHasNewTab && explicitHasDivider && explicitHasPinnedGroup,
            "RAV-47 SidebarListModel: explicit mode ignores pinnedCollapsed, omits newTab, keeps divider");

        // 3. Scoped explicit model yields tiles for Space 2 grid folder while Space 1 is active.
        Ravel::SidebarListModel scopedModel;
        scopedModel.setConfig(&cfg);
        scopedModel.setTabManager(&tm);
        scopedModel.setWorkspaceId(space2);
        scopedModel.setScopeGroupId(s2GridGrp);
        check(scopedModel.rowCount() == 2
                && scopedModel.rowIndexForTab(s2GridTab1) >= 0
                && scopedModel.rowIndexForTab(s2GridTab2) >= 0,
            "RAV-47 SidebarListModel: scoped explicit model yields Space 2 grid folder tiles");

        // 4. After a move, both models diff cleanly (rowsRemoved / rowsInserted, ZERO modelReset).
        int mainRemoved = 0, mainReset = 0, expInserted = 0, expReset = 0;
        QObject::connect(&mainModel, &QAbstractItemModel::rowsRemoved, &mainModel, [&]() { ++mainRemoved; });
        QObject::connect(&mainModel, &QAbstractItemModel::modelReset, &mainModel, [&]() { ++mainReset; });
        QObject::connect(&explicitModel, &QAbstractItemModel::rowsInserted, &explicitModel, [&]() { ++expInserted; });
        QObject::connect(&explicitModel, &QAbstractItemModel::modelReset, &explicitModel, [&]() { ++expReset; });

        int const moveCandidate = tm.createTab(QStringLiteral("https://diff-move.example.com"), false);
        mainRemoved = 0;
        mainReset = 0;
        expInserted = 0;
        expReset = 0;
        QVariantMap const mres = tm.moveTabToWorkspace(moveCandidate, space2);
        check(mres.value(QStringLiteral("ok")).toBool()
                && mainRemoved >= 1 && mainReset == 0
                && expInserted >= 1 && expReset == 0
                && mainModel.rowIndexForTab(moveCandidate) == -1
                && explicitModel.rowIndexForTab(moveCandidate) >= 0,
            "RAV-47 SidebarListModel: cross-Space move diffs both models with zero modelReset");

        // 5. Deleting space2 sets workspaceMissing=true and rowCount==0.
        tm.deleteWorkspace(space2);
        check(explicitModel.workspaceMissing() && explicitModel.rowCount() == 0,
            "RAV-47 SidebarListModel: deleting targeted Space sets workspaceMissing=true and rowCount=0");
    }

    // 6. Destroyed explicit models leave zero dangling connections on TabManager.
    check(tm.receivers(SIGNAL(structureChanged())) == baselineStructureReceivers,
        "RAV-47 SidebarListModel: destroyed explicit models return structureChanged receivers to baseline");
}

void test_rav47_review_probes_and_undo_safety()
{
    Ravel::RavelConfig cfg(false);
    Ravel::TabManager tm;
    tm.setConfigForTesting(&cfg);

    QString const personalWs = QStringLiteral("default");
    QString const workWs = tm.createWorkspace(QStringLiteral("Work"));
    QString const researchWs = tm.createWorkspace(QStringLiteral("Research"));
    QString const research2Ws = tm.createWorkspace(QStringLiteral("Research2"));
    cfg.setSpaceLoginsMode(researchWs, QStringLiteral("sandboxed"));
    cfg.setSpaceLoginsMode(research2Ws, QStringLiteral("sandboxed"));

    int const pAnchor = tm.createTab(QStringLiteral("https://personal-anchor.example.com"), true);
    int const wPeer = tm.createTabInWorkspace(workWs, QStringLiteral("https://work-peer.example.com"), false);

    // Probe B (I-1): split made after move -> undo must refuse without leaving dangling cross-Space split.
    {
        int const tB = tm.createTab(QStringLiteral("https://probe-b.example.com"), false);
        check(tm.moveTabToWorkspace(tB, workWs).value(QStringLiteral("ok")).toBool(),
            "RAV-47 Probe B: move Personal -> Work succeeds");
        QString const sgId = tm.splitTabs(wPeer, tB, false, false);
        check(!sgId.isEmpty() && tm.tabById(tB)->splitGroupId == sgId,
            "RAV-47 Probe B: post-move split created in Work");
        check(!tm.undoLastWorkspaceMove() && !tm.hasWorkspaceMoveUndo()
                && tm.tabById(tB)->workspaceId == workWs
                && tm.tabById(tB)->splitGroupId == sgId
                && tm.splitGroupById(sgId) != nullptr
                && tm.splitGroupById(sgId)->workspaceId == workWs,
            "RAV-47 Probe B: undo refuses after post-move split and preserves valid Work split");
        tm.unsplitTab(tB);
    }

    // Probe C (I-1): made Essential after move -> undo must refuse and closing tab leaves no stale Essential slot.
    {
        int const tC = tm.createTab(QStringLiteral("https://probe-c.example.com"), false);
        check(tm.moveTabToWorkspace(tC, workWs).value(QStringLiteral("ok")).toBool(),
            "RAV-47 Probe C: move Personal -> Work succeeds");
        tm.setTabEssential(tC, true);
        check(tm.tabById(tC)->isEssential, "RAV-47 Probe C: tab promoted to Essential after move");
        check(!tm.undoLastWorkspaceMove() && !tm.hasWorkspaceMoveUndo()
                && tm.tabById(tC)->isEssential,
            "RAV-47 Probe C: undo refuses after post-move Essential promotion");
        tm.closeTab(tC);
        QString const staleKey = QStringLiteral("tab:%1").arg(tC);
        check(!tm.essentialSlots().contains(staleKey),
            "RAV-47 Probe C: closing tab leaves zero stale Essential slot entry");
    }

    // Probe D (B-1): Sandboxed -> Sandboxed -> Essential -> loaded in Shared -> Undo must NEVER flip live view across jars;
    // AND Sandboxed -> Sandboxed -> destination switched to Shared & loaded -> Undo MUST unload before flipping back to Sandboxed.
    {
        int const tD1 = tm.createTabInWorkspace(researchWs, QStringLiteral("https://probe-d1.example.com"), false);
        tm.setTabLoaded(tD1, true);
        check(tm.moveTabToWorkspace(tD1, research2Ws).value(QStringLiteral("ok")).toBool()
                && tm.tabById(tD1)->isLoaded,
            "RAV-47 Probe D1: Sandboxed -> Sandboxed stays loaded (crossedBoundary=false)");
        tm.setTabEssential(tD1, true, true);
        check(!tm.tabById(tD1)->isLoaded && tm.tabById(tD1)->isEssential,
            "RAV-47 Probe D1: promote to Essential unloads across Sandboxed -> Shared (B6)");
        tm.setTabLoaded(tD1, true);
        check(tm.tabById(tD1)->isLoaded, "RAV-47 Probe D1: Essential tab reloaded in Shared jar");
        check(!tm.undoLastWorkspaceMove() && tm.tabById(tD1)->isEssential,
            "RAV-47 Probe D1: undo refuses mutated Essential tab (never flips live Shared view to Sandboxed)");
        tm.closeTab(tD1);

        int const tD2 = tm.createTabInWorkspace(researchWs, QStringLiteral("https://probe-d2.example.com"), false);
        tm.setTabLoaded(tD2, true);
        check(tm.moveTabToWorkspace(tD2, research2Ws).value(QStringLiteral("ok")).toBool()
                && tm.tabById(tD2)->isLoaded,
            "RAV-47 Probe D2: Research -> Research2 stays loaded (crossedBoundary=false)");
        cfg.setSpaceLoginsMode(research2Ws, QStringLiteral("shared"));
        check(!tm.undoLastWorkspaceMove() && !tm.hasWorkspaceMoveUndo()
                && tm.tabById(tD2)->workspaceId == research2Ws && !tm.tabById(tD2)->isLoaded,
            "Changing the destination login policy unloads the page and dismisses stale undo");
        cfg.setSpaceLoginsMode(research2Ws, QStringLiteral("sandboxed"));
    }

    // Probe E (I-1): moving 1 member out of a 2-member Essential stack dissolves the stack;
    // Undo must cleanly restore stack + remaining sibling stackId + remove temporary standalone tab: slot.
    {
        int const e1 = tm.createTab(QStringLiteral("https://ess-e1.example.com"), false);
        int const e2 = tm.createTab(QStringLiteral("https://ess-e2.example.com"), false);
        tm.setTabEssential(e1, true);
        tm.setTabEssential(e2, true);
        QString const stId = tm.stackTabs(e1, e2);
        QString const stackSlotKey = QStringLiteral("stack:%1").arg(stId);
        QString const e2StandaloneKey = QStringLiteral("tab:%1").arg(e2);
        int const slotsBefore = static_cast<int>(tm.essentialSlots().size());
        check(!stId.isEmpty()
                && tm.essentialSlots().contains(stackSlotKey)
                && !tm.essentialSlots().contains(e2StandaloneKey),
            "RAV-47 Probe E: 2-member Essential stack created with single stack: slot");

        check(tm.moveTabToWorkspace(e1, workWs).value(QStringLiteral("ok")).toBool()
                && tm.stackById(stId) == nullptr
                && tm.tabById(e2)->stackId.isEmpty()
                && tm.essentialSlots().contains(e2StandaloneKey),
            "RAV-47 Probe E: moving e1 out dissolves 2-member stack and replaces slot with standalone tab:e2");

        check(tm.undoLastWorkspaceMove()
                && tm.tabById(e1)->isEssential
                && tm.tabById(e1)->stackId == stId
                && tm.tabById(e2)->isEssential
                && tm.tabById(e2)->stackId == stId
                && tm.stackById(stId) != nullptr
                && tm.stackById(stId)->memberTabIds.size() == 2
                && tm.essentialSlots().contains(stackSlotKey)
                && !tm.essentialSlots().contains(e2StandaloneKey)
                && static_cast<int>(tm.essentialSlots().size()) == slotsBefore,
            "RAV-47 Probe E: undo restores Essential stack, sibling stackId, and removes temporary standalone tab: slot without duplicate");

        // Probe E2: if remaining sibling was mutated post-move, undo must refuse cleanly.
        check(tm.moveTabToWorkspace(e1, workWs).value(QStringLiteral("ok")).toBool(),
            "RAV-47 Probe E2: second move out succeeds");
        tm.setTabEssential(e2, false);
        check(!tm.undoLastWorkspaceMove() && !tm.hasWorkspaceMoveUndo()
                && tm.tabById(e1)->workspaceId == workWs
                && tm.stackById(stId) == nullptr,
            "RAV-47 Probe E2: undo refuses when dissolved stack sibling mutated post-move");
    }

    // Probe F (I-2): deleting source Space after move invalidates undo and never orphans tabs.
    {
        QString const spaceX = tm.createWorkspace(QStringLiteral("TempSpaceX"));
        int const tF = tm.createTabInWorkspace(spaceX, QStringLiteral("https://probe-f.example.com"), false);
        check(tm.moveTabToWorkspace(tF, workWs).value(QStringLiteral("ok")).toBool()
                && tm.hasWorkspaceMoveUndo(),
            "RAV-47 Probe F: move SpaceX -> Work records undo");
        check(tm.deleteWorkspace(spaceX), "RAV-47 Probe F: deleteWorkspace(SpaceX) succeeds");
        check(!tm.hasWorkspaceMoveUndo()
                && !tm.undoLastWorkspaceMove()
                && tm.tabById(tF) != nullptr
                && tm.tabById(tF)->workspaceId == workWs,
            "RAV-47 Probe F: deleting SpaceX dismisses undo and keeps tF live in Work (zero orphaned tabs)");
    }

    // I-3: Split creation inside a non-active Space (organizer column) must NEVER activate a tab in the other Space.
    {
        tm.switchWorkspace(personalWs);
        tm.activateTab(pAnchor);
        int const wS1 = tm.createTabInWorkspace(workWs, QStringLiteral("https://work-s1.example.com"), false);
        int const wS2 = tm.createTabInWorkspace(workWs, QStringLiteral("https://work-s2.example.com"), false);
        int const wS3 = tm.createTabInWorkspace(workWs, QStringLiteral("https://work-s3.example.com"), false);
        QString const splitInWork = tm.splitTabs(wS1, wS2, false, /*activate=*/false);
        check(!splitInWork.isEmpty()
                && tm.activeWorkspaceId() == personalWs
                && tm.activeTabId() == pAnchor,
            "RAV-47 I-3: splitTabs(..., activate=false) in non-active Work Space keeps activeTabId in Personal");
        // Even if activate=true is passed directly for a non-active Space, invariant keeps activeTabId in active Space!
        QString const splitInWork3 = tm.splitTabs(wS1, wS3, false, /*activate=*/true);
        check(splitInWork3 == splitInWork
                && tm.activeWorkspaceId() == personalWs
                && tm.activeTabId() == pAnchor,
            "RAV-47 I-3: splitTabs in non-active Space never moves activeTabId out of active Space");
    }

    // Probe B2: Move folder F from Personal -> Work, add a new tab inside F in Work, then Undo -> refused (no cross-Space dangling groupId).
    {
        tm.switchWorkspace(personalWs);
        QString const fB2 = tm.createGroup(QStringLiteral("FolderB2"), true, QColor(QStringLiteral("#7AA2F7")));
        int const fB2Tab = tm.createTabInGroup(fB2, QStringLiteral("https://fb2-orig.example.com"), false);
        check(tm.moveGroupToWorkspace(fB2, workWs).value(QStringLiteral("ok")).toBool()
                && tm.groupById(fB2)->workspaceId == workWs
                && tm.tabById(fB2Tab)->workspaceId == workWs,
            "RAV-47 Probe B2: move folder Personal -> Work succeeds");
        int const newTabInF = tm.createTabInGroup(fB2, QStringLiteral("https://fb2-added.example.com"), false);
        check(tm.tabById(newTabInF)->workspaceId == workWs && tm.tabById(newTabInF)->groupId == fB2,
            "RAV-47 Probe B2: new tab created inside moved folder in Work");
        check(!tm.undoLastWorkspaceMove() && !tm.hasWorkspaceMoveUndo()
                && tm.groupById(fB2)->workspaceId == workWs
                && tm.tabById(fB2Tab)->workspaceId == workWs
                && tm.tabById(newTabInF)->workspaceId == workWs
                && tm.tabById(newTabInF)->groupId == fB2,
            "RAV-47 Probe B2: undo refused after adding tab to moved folder (no cross-Space dangling groupId)");
    }

    // Probe B3: Move folder F from Personal -> Work, add a new subfolder under F in Work, then Undo -> refused (no cross-Space dangling parentGroupId).
    {
        tm.switchWorkspace(personalWs);
        QString const fB3 = tm.createGroup(QStringLiteral("FolderB3"), true, QColor(QStringLiteral("#9ECE6A")));
        int const fB3Tab = tm.createTabInGroup(fB3, QStringLiteral("https://fb3-orig.example.com"), false);
        check(tm.moveGroupToWorkspace(fB3, workWs).value(QStringLiteral("ok")).toBool()
                && tm.groupById(fB3)->workspaceId == workWs
                && tm.tabById(fB3Tab)->workspaceId == workWs,
            "RAV-47 Probe B3: move folder Personal -> Work succeeds");
        tm.switchWorkspace(workWs);
        QString const subB3 = tm.createGroup(QStringLiteral("SubB3"), true, QColor(QStringLiteral("#BB9AF7")), fB3);
        tm.switchWorkspace(personalWs);
        check(!subB3.isEmpty()
                && tm.groupById(subB3)->workspaceId == workWs
                && tm.groupById(subB3)->parentGroupId == fB3,
            "RAV-47 Probe B3: new subfolder created under moved folder in Work");
        check(!tm.undoLastWorkspaceMove() && !tm.hasWorkspaceMoveUndo()
                && tm.groupById(fB3)->workspaceId == workWs
                && tm.groupById(fB3)->workspaceId == tm.groupById(subB3)->workspaceId
                && tm.groupById(subB3)->parentGroupId == fB3,
            "RAV-47 Probe B3: undo refused after adding subfolder under moved folder (no cross-Space dangling parentGroupId)");
    }
}

void test_rav42_automation_space_toggle_and_non_destructive_hide()
{
    using Ravel::RavelConfig;
    using Ravel::TabManager;
    using Ravel::WorkspacesModel;

    RavelConfig cfg(false);
    TabManager tm;
    tm.setConfigForTesting(&cfg);

    WorkspacesModel wsModel;
    wsModel.setTabManager(&tm);

    auto modelHasSpace = [&](QString const& targetId) -> bool {
        for (int i = 0; i < wsModel.rowCount(); ++i) {
            if (wsModel.data(wsModel.index(i, 0), WorkspacesModel::WorkspaceIdRole).toString() == targetId)
                return true;
        }
        return false;
    };

    QString const personalWs = QStringLiteral("default");
    QString const workWs = tm.createWorkspace(QStringLiteral("Work"));
    QString const autoWs = tm.ensureAutomationSpace();
    cfg.setSpaceAutomationTrust(autoWs, QStringLiteral("full-control"));
    cfg.addSpaceAutomationDomain(autoWs, QStringLiteral("example.com"));
    cfg.setSpaceLoginsMode(autoWs, QStringLiteral("sandboxed"));

    // 1. Master automation.enabled == false -> Automation Space hidden & cannot be switched to.
    check(!modelHasSpace(autoWs) && !tm.switchWorkspace(autoWs) && tm.activeWorkspaceId() == personalWs,
        "RAV-42 UX: Automation Space is hidden and unswitchable while automation.enabled=false");

    // 2. Enable master automation -> Automation Space immediately visible & switchable; open background tab.
    cfg.setAutomationEnabled(true);
    check(modelHasSpace(autoWs) && tm.switchWorkspace(autoWs) && tm.activeWorkspaceId() == autoWs,
        "RAV-42 UX: Automation Space appears and becomes switchable when enabled");
    int const bgTab = tm.createAgentTab(autoWs, QStringLiteral("https://example.com/task"));
    tm.setTabAgentActive(bgTab, true);
    tm.setTabAgentLive(bgTab, true);
    tm.setSpaceAttention(autoWs, QStringLiteral("login"));
    check(tm.tabById(bgTab) && tm.tabById(bgTab)->isLoaded && tm.tabById(bgTab)->agentActive,
        "RAV-42 UX: agent tab in Automation Space starts loaded and agentActive");

    // 3. Toggle automation_space_enabled = false while viewing Automation Space:
    //    - switches cleanly back to Personal (first visible non-automation Space)
    //    - unloads Automation Space tab cleanly (0 background WebContent RAM)
    //    - hides Automation Space from WorkspacesModel, blocks switchWorkspace, skips in next/prev
    //    - preserves tab, trust, logins, and allowlist non-destructively!
    cfg.setAutomationSpaceEnabled(false);
    check(tm.activeWorkspaceId() == personalWs,
        "RAV-42 UX: disabling Automation Space while viewing it switches cleanly to Personal");
    check(!modelHasSpace(autoWs) && !tm.switchWorkspace(autoWs),
        "RAV-42 UX: disabled Automation Space is hidden from WorkspacesModel and unswitchable");
    check(tm.tabById(bgTab) != nullptr
            && !tm.tabById(bgTab)->isLoaded
            && !tm.tabById(bgTab)->agentActive
            && !tm.tabById(bgTab)->agentLive
            && !tm.spaceNeedsAttention(autoWs),
        "RAV-42 UX: disabling Automation Space unloads tabs & clears agent/attention state non-destructively");
    check(cfg.spaceAutomationTrust(autoWs) == QStringLiteral("full-control")
            && cfg.spaceLoginsMode(autoWs) == QStringLiteral("sandboxed")
            && cfg.spaceAutomationAllowedDomains(autoWs).contains(QStringLiteral("example.com")),
        "RAV-42 UX: disabling Automation Space preserves trust, logins, and allowlist config");

    // nextWorkspace / previousWorkspace cycle only between Personal and Work, skipping hidden Automation Space.
    tm.nextWorkspace();
    bool const skippedToWork = (tm.activeWorkspaceId() == workWs);
    tm.nextWorkspace();
    bool const wrappedToPersonal = (tm.activeWorkspaceId() == personalWs);
    check(skippedToWork && wrappedToPersonal,
        "RAV-42 UX: nextWorkspace skips hidden Automation Space");

    // 4. Toggle automation_space_enabled back ON -> Automation Space reappears with preserved tabs & config!
    cfg.setAutomationSpaceEnabled(true);
    check(modelHasSpace(autoWs)
            && tm.tabById(bgTab) != nullptr
            && tm.tabById(bgTab)->workspaceId == autoWs
            && cfg.spaceAutomationTrust(autoWs) == QStringLiteral("full-control")
            && cfg.spaceLoginsMode(autoWs) == QStringLiteral("sandboxed")
            && cfg.spaceAutomationAllowedDomains(autoWs).contains(QStringLiteral("example.com")),
        "RAV-42 UX: toggling Automation Space back ON restores visibility, tabs, and config intact");

    // 5. If Automation Space didn't exist yet and user toggles automation_space_enabled false -> true while enabled=true,
    //    TabManager ensures it exists immediately.
    tm.deleteWorkspace(autoWs);
    check(!tm.hasAutomationSpace(), "RAV-42 UX: deleted Automation Space before re-create check");
    cfg.setAutomationSpaceEnabled(false);
    cfg.setAutomationSpaceEnabled(true);
    check(tm.hasAutomationSpace() && modelHasSpace(QStringLiteral("automation")),
        "RAV-42 UX: toggling automation_space_enabled back ON ensures Automation Space exists");

    // 6. Review Fix #2: A user-created Space named "Automation" (or renamed to "Automation") is NOT treated as the
    //    dedicated Automation Space and stays visible & switchable even when automation is OFF!
    QString const userNamedAutoWs = tm.createWorkspace(QStringLiteral("Automation"));
    check(!tm.isAutomationWorkspace(userNamedAutoWs) && userNamedAutoWs != QStringLiteral("automation"),
        "RAV-42 UX Fix #2: user-created Space named 'Automation' is not classified as the dedicated Automation Space");
    cfg.setAutomationEnabled(false);
    check(!modelHasSpace(QStringLiteral("automation"))
            && modelHasSpace(userNamedAutoWs)
            && tm.switchWorkspace(userNamedAutoWs)
            && tm.activeWorkspaceId() == userNamedAutoWs,
        "RAV-42 UX Fix #2: user-created Space named 'Automation' remains visible & switchable while automation is off");
    tm.switchWorkspace(personalWs);
    tm.deleteWorkspace(userNamedAutoWs);

    // 7. Review Fix #3a: Never allow deleting the last non-automation Space even while Automation Space is visible.
    cfg.setAutomationEnabled(true);
    cfg.setAutomationSpaceEnabled(true);
    tm.deleteWorkspace(workWs);
    check(tm.nonAutomationWorkspaceCount() == 1 && tm.hasAutomationSpace(),
        "RAV-42 UX Fix #3a: 1 non-automation Space + Automation Space remain");
    check(!tm.deleteWorkspace(personalWs) && tm.workspaceById(personalWs) != nullptr,
        "RAV-42 UX Fix #3a: deleteWorkspace refuses to delete the last remaining non-automation Space while Automation is visible");

    // 8. Review Fix #3b (defense-in-depth): Restoring a session containing ONLY the dedicated Automation Space
    //    while automation is OFF must create a default Personal Space and switch activeWorkspaceId to it (never stranded!).
    {
        QTemporaryDir sessionTmp;
        QString const sessPath = sessionTmp.filePath(QStringLiteral("session.json"));
        QFile f(sessPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(R"({
                "version": 1,
                "activeWorkspaceId": "automation",
                "workspaces": [
                    { "id": "automation", "name": "Automation", "icon": "", "profileKey": "automation" }
                ],
                "tabs": []
            })");
            f.close();
        }
        RavelConfig offCfg(false);
        offCfg.setAutomationEnabled(false);
        TabManager restoredTm;
        restoredTm.setConfigForTesting(&offCfg);
        restoredTm.setSessionPathForTesting(sessPath);
        restoredTm.loadSession();
        check(!restoredTm.isAutomationWorkspace(restoredTm.activeWorkspaceId())
                && restoredTm.nonAutomationWorkspaceCount() >= 1
                && restoredTm.workspaceById(restoredTm.activeWorkspaceId()) != nullptr,
            "RAV-42 UX Fix #3b: session containing only hidden Automation Space auto-creates fallback Personal Space and never strands activeWorkspaceId");
    }
}

// RAV-56: the shell raises its soft open-file limit to the hard limit, and a session save
// still works (or fails cleanly, never crashing) when the process has run out of descriptors.
void test_rav56_open_file_limit_and_session_save_without_fds()
{
    struct rlimit original {};
    check(::getrlimit(RLIMIT_NOFILE, &original) == 0, "RAV-56: getrlimit works");

    // 1. raiseSoftToHard lifts a 1024 soft limit (systemd's default) to the hard limit.
    if (original.rlim_max != RLIM_INFINITY && original.rlim_max > 1024) {
        struct rlimit const low { 1024, original.rlim_max };
        check(::setrlimit(RLIMIT_NOFILE, &low) == 0, "RAV-56: test lowers the soft limit to 1024");
        auto const r = Ravel::OpenFileLimit::raiseSoftToHard();
        check(r.changed && r.softBefore == 1024 && r.softAfter == static_cast<quint64>(original.rlim_max) && r.error == 0,
            "RAV-56: raiseSoftToHard raises soft 1024 to the hard limit");
        auto const again = Ravel::OpenFileLimit::raiseSoftToHard();
        check(!again.changed && again.softAfter == r.softAfter, "RAV-56: raising again changes nothing");
    }

    // 2. Out of descriptors: the session still saves, using the ones held back for it.
    QTemporaryDir tmp;
    QString const path = tmp.filePath(QStringLiteral("state/ravel/session.json"));
    QDir().mkpath(QFileInfo(path).absolutePath());
    QJsonObject root;
    root.insert(QStringLiteral("version"), Ravel::SessionStore::kSchemaVersion);
    root.insert(QStringLiteral("note"), QStringLiteral("saved with no descriptors to spare"));

    int const openNow = Ravel::OpenFileLimit::openCount();
    check(openNow > 0, "RAV-56: openCount reads /proc/self/fd");
    struct rlimit const tight { static_cast<rlim_t>(openNow + 32), original.rlim_max };
    check(::setrlimit(RLIMIT_NOFILE, &tight) == 0, "RAV-56: test sets a tight soft limit");
    Ravel::OpenFileLimit::armReserve();
    check(Ravel::OpenFileLimit::reserveHeld() == Ravel::OpenFileLimit::kReserve, "RAV-56: descriptors are held back for the session");

    QList<int> hogs;
    auto exhaust = [&]() {
        for (;;) {
            int const fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
            if (fd < 0)
                return errno;
            hogs.append(fd);
        }
    };
    int const exhaustedErr = exhaust();
    check(exhaustedErr == EMFILE, "RAV-56: test runs the process out of descriptors (EMFILE)");

    QString err;
    bool const savedOut = Ravel::SessionStore::saveJsonToFile(path, root, &err);
    check(savedOut, QStringLiteral("RAV-56: session saves when out of descriptors (err=%1)").arg(err).toStdString().c_str());
    check(Ravel::OpenFileLimit::reserveHeld() == Ravel::OpenFileLimit::kReserve, "RAV-56: the save holds its descriptors back again afterwards");

    // 3. Nothing held back either: the save fails cleanly with a message, no crash, old file intact.
    Ravel::OpenFileLimit::releaseReserve();
    exhaust();
    QJsonObject newer = root;
    newer.insert(QStringLiteral("note"), QStringLiteral("newer"));
    err.clear();
    bool const savedNone = Ravel::SessionStore::saveJsonToFile(path, newer, &err);
    check(!savedNone && err.contains(QStringLiteral("Too many open files")),
        QStringLiteral("RAV-56: a save with no descriptors at all fails cleanly (err=%1)").arg(err).toStdString().c_str());

    for (int fd : hogs)
        ::close(fd);
    hogs.clear();
    check(::setrlimit(RLIMIT_NOFILE, &original) == 0, "RAV-56: test restores the open-file limit");
    Ravel::OpenFileLimit::armReserve();
    // Read back once descriptors are free: the save made out of descriptors is whole, and the
    // failed one after it left it alone.
    QJsonObject loaded;
    QString loadErr;
    bool const loadedOk = Ravel::SessionStore::loadJsonFromFile(path, loaded, &loadErr);
    check(savedOut && loadedOk && loaded.value(QStringLiteral("note")).toString() == root.value(QStringLiteral("note")).toString(),
        QStringLiteral("RAV-56: the session saved out of descriptors reads back whole, and the failed save left it intact (loadErr=%1 note=%2)")
            .arg(loadErr, loaded.value(QStringLiteral("note")).toString()).toStdString().c_str());
    check(Ravel::SessionStore::saveJsonToFile(path, newer), "RAV-56: saving works again once descriptors are free");
}

// RAV-56 bug 8: QML read `Theme.darkMode`, which Theme.qml never declared, so every dark-mode
// branch silently took the light-mode value. Every `Theme.<name>` / `Motion.<name>` used in QML
// must be declared in that singleton.
static QStringList undeclared_singleton_members(QString const& singleton)
{
    QDir const qmlRoot(QStringLiteral(RAVEL_REPO_ROOT_DIR "/shell/qml"));
    QFile defFile(qmlRoot.filePath(singleton + QStringLiteral(".qml")));
    if (!defFile.open(QIODevice::ReadOnly))
        return { QStringLiteral("<cannot read %1.qml>").arg(singleton) };
    QString const def = QString::fromUtf8(defFile.readAll());
    QSet<QString> declared;
    static QRegularExpression const declRe(QStringLiteral(
        R"((?:^|\n)\s*(?:readonly\s+)?(?:default\s+)?(?:property\s+[A-Za-z_<>.]+|function|signal)\s+([A-Za-z_][A-Za-z0-9_]*))"));
    for (auto it = declRe.globalMatch(def); it.hasNext();)
        declared.insert(it.next().captured(1));

    QSet<QString> missing;
    QRegularExpression const useRe(QStringLiteral(R"(\b%1\.([A-Za-z_][A-Za-z0-9_]*))").arg(singleton));
    QStringList pending { qmlRoot.absolutePath() };
    while (!pending.isEmpty()) {
        QDir const dir(pending.takeLast());
        for (QFileInfo const& fi : dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot)) {
            if (fi.isDir()) {
                pending.append(fi.absoluteFilePath());
                continue;
            }
            if (fi.suffix() != QStringLiteral("qml") && fi.suffix() != QStringLiteral("js"))
                continue;
            QFile f(fi.absoluteFilePath());
            if (!f.open(QIODevice::ReadOnly))
                continue;
            QString const text = QString::fromUtf8(f.readAll());
            for (auto it = useRe.globalMatch(text); it.hasNext();) {
                QString const name = it.next().captured(1);
                if (!declared.contains(name))
                    missing.insert(QStringLiteral("%1.%2 (%3)").arg(singleton, name, fi.fileName()));
            }
        }
    }
    QStringList out(missing.begin(), missing.end());
    out.sort();
    return out;
}

void test_qml_singleton_members_exist()
{
    QStringList const missing = undeclared_singleton_members(QStringLiteral("Theme"))
        + undeclared_singleton_members(QStringLiteral("Motion"));
    if (!missing.isEmpty())
        std::cout << "  undeclared: " << missing.join(QStringLiteral(", ")).toStdString() << '\n';
    check(missing.isEmpty(), "Every Theme/Motion member used in QML is declared in Theme.qml/Motion.qml (RAV-56)");
}

// RAV-239: tabs, archived tabs and shortcuts saved while an error page showed get their site's name back.
void test_saved_error_page_names_are_cleared()
{
    Ravel::TabManager tabs;
    QString const cant = QStringLiteral(u"Can\u2019t reach ");
    auto item = [](QString const& url, QString const& title) {
        return QJsonObject { { QStringLiteral("url"), url }, { QStringLiteral("title"), title } };
    };
    auto tab = [&](int id, QString const& url, QString const& title) {
        QJsonObject out = item(url, title);
        out.insert(QStringLiteral("id"), id);
        out.insert(QStringLiteral("workspaceId"), QStringLiteral("default"));
        return out;
    };
    QJsonObject archived = item(QStringLiteral("https://old.example/a"), cant + QStringLiteral("old.example"));
    archived.insert(QStringLiteral("archiveId"), QStringLiteral("archive-1"));
    QJsonObject space { { QStringLiteral("id"), QStringLiteral("default") }, { QStringLiteral("name"), QStringLiteral("Personal") },
        { QStringLiteral("startPageShortcuts"), QJsonArray { item(QStringLiteral("https://short.example/"), cant + QStringLiteral("short.example")) } } };
    QJsonObject const session {
        { QStringLiteral("version"), tabs.serializeSessionToJson().value(QStringLiteral("version")) },
        { QStringLiteral("workspaces"), QJsonArray { space } },
        { QStringLiteral("tabs"), QJsonArray {
            tab(1, QStringLiteral("https://down.example/page"), cant + QStringLiteral("down.example")),
            tab(2, QStringLiteral("https://blog.example/post"), cant + QStringLiteral("down.example")),
            tab(3, QStringLiteral("https://fine.example/"), QStringLiteral("Fine")) } },
        { QStringLiteral("archivedTabs"), QJsonArray { archived } },
    };
    bool const restored = tabs.restoreSessionFromJson(session);
    auto const* down = tabs.tabById(1);
    auto const* blog = tabs.tabById(2);
    auto const* fine = tabs.tabById(3);
    check(restored && down && down->title == QStringLiteral("down.example"), "RAV-239: a tab saved as an error page is called by its site");
    check(blog && blog->title == cant + QStringLiteral("down.example") && fine && fine->title == QStringLiteral("Fine"),
        "RAV-239: other saved names are left alone");
    check(tabs.archivedTabs().value(0).toMap().value(QStringLiteral("title")).toString() == QStringLiteral("old.example"),
        "RAV-239: so is an archived tab");
    check(tabs.startPageShortcutsForWorkspace(QStringLiteral("default")).value(0).toMap().value(QStringLiteral("title")).toString()
            == QStringLiteral("short.example"),
        "RAV-239: and a start page shortcut");
}

// RAV-57: an archived tab from a Sandboxed Space remembers it, across a session save and load,
// so palette.sock keeps it hidden even if its Space later goes away or stops being Sandboxed.
void test_archived_sandboxed_tabs_remember_it()
{
    QTemporaryDir tmp;
    QString const sessionFile = tmp.filePath(QStringLiteral("session.json"));
    Ravel::RavelConfig cfg(/*autoLoadFromDisk=*/false);
    Ravel::TabManager src;
    src.setConfigForTesting(&cfg);
    src.setSessionPathForTesting(sessionFile);
    QString const bankId = src.createWorkspace(QStringLiteral("Bank"));
    cfg.setSpaceLoginsMode(bankId, QStringLiteral("sandboxed"));
    int const keep = src.createTab(QStringLiteral("https://keep.example.com"), true);
    int const plainOld = src.createTab(QStringLiteral("https://plain-old.example.com"), false);
    int const bankOld = src.createTabInWorkspace(bankId, QStringLiteral("https://bank-old.example.com"), false);
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    for (int id : { plainOld, bankOld })
        src.setTabLastActiveMsForTesting(id, nowMs - 20LL * 3600LL * 1000LL);
    src.activateTab(keep);
    src.setTabFaviconForTesting(bankOld, testPng, QColor("#336699"));
    check(src.runAutoArchivePass(nowMs) == 1 && src.tabById(bankOld), "RAV-57: only ordinary tabs are auto-archived");
    src.switchWorkspace(bankId);
    src.activateTab(bankOld);
    for (auto const& value : src.serializeSessionToJson().value("tabs").toArray()) {
        auto const tab = value.toObject();
        if (tab.value("id").toInt() == bankOld)
            check(!tab.contains("faviconSource") && !tab.contains("themeColor"), "Private session rows contain no artwork or theme color");
    }
    check(src.saveSessionNow(), "RAV-57: session with archived tabs saves");

    Ravel::RavelConfig dstCfg(/*autoLoadFromDisk=*/false);
    Ravel::TabManager dst;
    dst.setConfigForTesting(&dstCfg);
    dstCfg.setSpaceLoginsMode(bankId, "sandboxed");
    dst.setSessionPathForTesting(sessionFile);
    check(dst.loadSession(), "RAV-57: session with archived tabs loads");
    check(dst.tabById(bankOld) && !dst.tabById(bankOld)->isLoaded && dst.activeWorkspaceId() != bankId,
        "Restoring the session keeps private tabs asleep and opens a Shared Space");
    bool bankSandboxed = false;
    bool plainSandboxed = true;
    for (QVariant const& v : dst.archivedTabs()) {
        QVariantMap const m = v.toMap();
        if (m.value(QStringLiteral("url")).toString().contains(QStringLiteral("bank-old")))
            bankSandboxed = true;
        if (m.value(QStringLiteral("url")).toString().contains(QStringLiteral("plain-old")))
            plainSandboxed = m.value(QStringLiteral("sandboxed")).toBool();
    }
    check(!bankSandboxed && !plainSandboxed,
        "RAV-57: private pages never reappear in the Shared Archive");
}

// RAV56-CFG-1..4, moved from test_known_bugs.cpp once RAV-57 C1/M2 (toml++) fixed them: the
// shell reads these valid TOML spellings the way raveld does.
void test_config_reads_toml_like_raveld()
{
    {
        Ravel::RavelConfig cfg(false);
        bool const ok = cfg.loadFromTomlStrings(QStringLiteral(
            "[sidebar]\nwidth = 300\n\n"
            "[automation]\nenabled = true\n\n"
            "[automation.spaces.\"work\"]\ntrust = \"read-only\"\n"));
        check(ok && cfg.spaceAutomationTrust(QStringLiteral("work")) == QStringLiteral("read-only"),
            "RAV56-CFG-1: quoted table key [automation.spaces.\"work\"] is read like [automation.spaces.work]");
    }
    {
        Ravel::RavelConfig cfg(false);
        bool const ok = cfg.loadFromTomlStrings(QStringLiteral(
            "[lifecycle]\nenabled = true\npinned = { sleep = \"unload\", unload_after = \"2h\" }\n"));
        check(ok && cfg.lifecycleKindSleep(QStringLiteral("pinned")) == QStringLiteral("unload"),
            "RAV56-CFG-2: inline table pinned = { sleep = \"unload\" } under [lifecycle] applies");
    }
    {
        Ravel::RavelConfig cfg(false);
        bool const ok = cfg.loadFromTomlStrings(QStringLiteral("[theme]\nfont_family = \"Caf\\u00e9 Sans\"\n"));
        check(ok && cfg.fontFamily() == QString::fromUtf8("Caf\xC3\xA9 Sans"),
            "RAV56-CFG-3: \\u00e9 escape in a TOML string is decoded");
    }
    {
        Ravel::RavelConfig cfg(false);
        bool const ok = cfg.loadFromTomlStrings(QStringLiteral("[lifecycle]\npinned.sleep = \"unload\"\n"));
        check(ok && cfg.lifecycleKindSleep(QStringLiteral("pinned")) == QStringLiteral("unload"),
            "RAV56-CFG-4: dotted key pinned.sleep under [lifecycle] applies");
    }
}

// ---- RAV-55: session saves off the GUI thread ----

QJsonArray session_tabs_on_disk(QString const& path)
{
    return QJsonDocument::fromJson(read_file_bytes(path)).object().value(QStringLiteral("tabs")).toArray();
}

bool session_on_disk_has_url(QString const& path, QString const& url)
{
    for (auto const& v : session_tabs_on_disk(path)) {
        if (v.toObject().value(QStringLiteral("url")).toString() == url)
            return true;
    }
    return false;
}

// Child mode for the crash test: start a background session save and SIGKILL this process
// halfway through writing the temporary file (the save thread is the one that dies).
int run_rav55_crash_mid_save_child(QString const& path)
{
    Ravel::TabManager mgr;
    mgr.setSessionPathForTesting(path);
    for (int i = 0; i < 40; ++i)
        mgr.createTab(QStringLiteral("https://crash-new-%1.example/").arg(i), i == 0);
    Ravel::SessionStore::setMidWriteHookForTesting([]() { ::raise(SIGKILL); });
    mgr.saveSessionInBackground();
    mgr.waitForSessionWrites(10000);
    return 3; // not reached: the hook kills the process
}

void test_rav55_session_saves_off_gui_thread()
{
    using namespace Ravel;
    QTemporaryDir tempDir;
    QString const path = tempDir.filePath(QStringLiteral("state/ravel/session.json"));

    // 1. A background save writes the file off the GUI thread; the GUI side only snapshots.
    {
        TabManager mgr;
        mgr.setSessionPathForTesting(path);
        int const a = mgr.createTab(QStringLiteral("https://first.example/"), true);
        mgr.createTab(QStringLiteral("https://second.example/"), false);
        mgr.saveSessionInBackground();
        check(mgr.waitForSessionWrites(10000) && session_on_disk_has_url(path, QStringLiteral("https://second.example/")),
            "RAV-55: background session save writes session.json from the save thread");
        QVariantMap const st = mgr.sessionSaveStats();
        check(st.value(QStringLiteral("snapshots")).toLongLong() == 1 && st.value(QStringLiteral("written")).toULongLong() == 1
                && st.value(QStringLiteral("syncWrites")).toULongLong() == 0,
            "RAV-55: one snapshot on the GUI thread, one write on the save thread, no synchronous write");
        check(!read_file_bytes(path).contains("\n  "),
            "RAV-55: session.json is written as compact JSON");

        // Identical state: the save thread skips rewriting the same bytes.
        mgr.saveSessionInBackground();
        mgr.waitForSessionWrites(10000);
        check(mgr.sessionSaveStats().value(QStringLiteral("skippedIdentical")).toULongLong() == 1
                && mgr.sessionSaveStats().value(QStringLiteral("written")).toULongLong() == 1,
            "RAV-55: a save with unchanged bytes is skipped, not rewritten");
        Q_UNUSED(a);
    }

    // Every committed state file syncs the containing directory, including backups.
    {
        QString const dsPath = tempDir.filePath(QStringLiteral("dirsync/session.json"));
        QString const otherPath = tempDir.filePath(QStringLiteral("dirsync/history.json"));
        TabManager mgr;
        mgr.setSessionPathForTesting(dsPath);
        mgr.createTab(QStringLiteral("https://dirsync.example/"), true);
        int const before = SessionStore::directorySyncCountForTesting();
        QJsonObject other;
        other.insert(QStringLiteral("version"), 1);
        bool const otherOk = SessionStore::saveJsonToFile(otherPath, other);
        check(otherOk && SessionStore::directorySyncCountForTesting() == before + 1
                && !read_file_bytes(otherPath).contains("\n  "),
            "RAV-55: saveJsonToFile (history, site prefs, geometry) writes compact JSON with a directory fsync");
        mgr.saveSessionInBackground();
        mgr.waitForSessionWrites(10000);
        int const afterBackground = SessionStore::directorySyncCountForTesting();
        mgr.createTab(QStringLiteral("https://dirsync-quit.example/"), false);
        bool const quitOk = mgr.saveSessionNow();
        check(afterBackground == before + 4 && quitOk && SessionStore::directorySyncCountForTesting() == afterBackground + 2,
            "RAV-55: background session saves and saveSessionNow fsync the state directory");
    }

    // 2. Coalescing: while one write is in flight, newer saves replace each other in the queue
    //    and only the newest one is written afterwards.
    {
        QString const coalescePath = tempDir.filePath(QStringLiteral("coalesce/session.json"));
        TabManager mgr;
        mgr.setSessionPathForTesting(coalescePath);
        mgr.createTab(QStringLiteral("https://base.example/"), true);
        std::atomic<int> hookCalls { 0 };
        SessionStore::setMidWriteHookForTesting([&hookCalls]() {
            ++hookCalls;
            QThread::msleep(150);
        });
        mgr.saveSessionInBackground(); // starts writing and sleeps in the hook
        QElapsedTimer waitStart;
        waitStart.start();
        while (hookCalls.load() == 0 && waitStart.elapsed() < 5000)
            QThread::msleep(2);
        QElapsedTimer guiTime;
        guiTime.start();
        for (int i = 0; i < 5; ++i) {
            mgr.createTab(QStringLiteral("https://burst-%1.example/").arg(i), false);
            mgr.saveSessionInBackground();
        }
        qint64 const guiMs = guiTime.elapsed();
        check(guiMs < 100,
            "RAV-55: saves requested while a write is in flight return at once (no waiting on the disk)");
        check(mgr.waitForSessionWrites(10000), "RAV-55: coalesced saves finish");
        SessionStore::setMidWriteHookForTesting({});
        QVariantMap const st = mgr.sessionSaveStats();
        check(st.value(QStringLiteral("written")).toULongLong() == 2 && st.value(QStringLiteral("coalesced")).toULongLong() == 4
                && hookCalls.load() == 2,
            "RAV-55: five saves during one in-flight write coalesce into a single follow-up write");
        check(session_on_disk_has_url(coalescePath, QStringLiteral("https://burst-4.example/"))
                && session_tabs_on_disk(coalescePath).size() == 6,
            "RAV-55: the coalesced write holds the newest state");
        check(st.value(QStringLiteral("snapshotMsMax")).toDouble() < 50.0,
            "RAV-55: the GUI-thread snapshot is cheap (well under a frame)");
    }

    // 3. Quit-time save: synchronous and durable, never overtaken by an older background write.
    {
        QString const quitPath = tempDir.filePath(QStringLiteral("quit/session.json"));
        TabManager mgr;
        mgr.setSessionPathForTesting(quitPath);
        mgr.createTab(QStringLiteral("https://old-state.example/"), true);
        std::atomic<int> hookCalls { 0 };
        SessionStore::setMidWriteHookForTesting([&hookCalls]() {
            if (++hookCalls == 1)
                QThread::msleep(200);
        });
        mgr.saveSessionInBackground(); // old state, in flight
        QElapsedTimer waitStart;
        waitStart.start();
        while (hookCalls.load() == 0 && waitStart.elapsed() < 5000)
            QThread::msleep(2);
        mgr.createTab(QStringLiteral("https://queued-state.example/"), false);
        mgr.saveSessionInBackground(); // queued behind the in-flight write
        mgr.createTab(QStringLiteral("https://quit-state.example/"), false);
        bool const saved = mgr.saveSessionNow(); // what aboutToQuit does
        bool const onDiskAtReturn = session_on_disk_has_url(quitPath, QStringLiteral("https://quit-state.example/"));
        SessionStore::setMidWriteHookForTesting({});
        mgr.waitForSessionWrites(10000);
        check(saved && onDiskAtReturn,
            "RAV-55: saveSessionNow (quit) has the newest state on disk when it returns, even with a write in flight");
        check(session_on_disk_has_url(quitPath, QStringLiteral("https://quit-state.example/"))
                && session_tabs_on_disk(quitPath).size() == 3,
            "RAV-55: an older background write never lands on top of the quit-time save");
        check(mgr.sessionSaveStats().value(QStringLiteral("syncWrites")).toULongLong() == 1
                && mgr.sessionSaveStats().value(QStringLiteral("written")).toULongLong() == 2,
            "RAV-55: the queued background save was dropped in favour of the synchronous one");
    }

    // 4. A save queued at shutdown still reaches the disk (the writer drains before exit).
    {
        QString const drainPath = tempDir.filePath(QStringLiteral("drain/session.json"));
        {
            TabManager mgr;
            mgr.setSessionPathForTesting(drainPath);
            mgr.createTab(QStringLiteral("https://drained.example/"), true);
            mgr.saveSessionInBackground();
        }
        check(session_on_disk_has_url(drainPath, QStringLiteral("https://drained.example/")),
            "RAV-55: a background save queued when TabManager goes away is still written");
    }

    // 5. Crash in the middle of a write: the previous good session stays and loads.
    {
        QString const crashPath = tempDir.filePath(QStringLiteral("crash/session.json"));
        TabManager good;
        good.setSessionPathForTesting(crashPath);
        good.createTab(QStringLiteral("https://kept-1.example/"), true);
        good.createTab(QStringLiteral("https://kept-2.example/"), false);
        check(good.saveSessionNow(), "RAV-55 crash: the good session is saved first");
        QByteArray const goodBytes = read_file_bytes(crashPath);

        QProcess child;
        child.setProgram(QCoreApplication::applicationFilePath());
        child.setArguments({ QStringLiteral("--rav55-crash-mid-save"), crashPath });
        child.setProcessChannelMode(QProcess::ForwardedChannels);
        child.start();
        bool const finished = child.waitForFinished(30000);
        bool const killed = finished && child.exitStatus() == QProcess::CrashExit;
        check(killed, "RAV-55 crash: the child was killed in the middle of its background save");
        check(read_file_bytes(crashPath) == goodBytes,
            "RAV-55 crash: session.json still holds the previous good session byte for byte");

        TabManager restored;
        restored.setSessionPathForTesting(crashPath);
        restored.setAutoSaveEnabled(false);
        bool const loaded = restored.loadSession(/*deferAllTabs=*/true);
        bool hasKept1 = false;
        bool hasKept2 = false;
        bool hasNew = false;
        for (auto const& t : restored.tabs()) {
            hasKept1 = hasKept1 || t.url == QStringLiteral("https://kept-1.example/");
            hasKept2 = hasKept2 || t.url == QStringLiteral("https://kept-2.example/");
            hasNew = hasNew || t.url.startsWith(QStringLiteral("https://crash-new-"));
        }
        check(loaded && hasKept1 && hasKept2 && !hasNew && restored.rowCount() == 2,
            "RAV-55 crash: after a kill mid-write the previous session loads");
        check(!QFileInfo::exists(crashPath + QStringLiteral(".bak")),
            "RAV-55 crash: the previous session was not treated as corrupt");
    }

    // 6. Old sessions: the indented files older Ravel builds wrote still load, including smart
    //    resume (RAV-48), sleep levels and archived tabs, and come back out unchanged.
    {
        QString const legacyPath = tempDir.filePath(QStringLiteral("legacy/session.json"));
        QDir().mkpath(QFileInfo(legacyPath).absolutePath());
        QByteArray const legacy = R"JSON({
    "activeTabId": 2,
    "activeWorkspaceId": "default",
    "archivedTabs": [
        {
            "archiveId": "a1",
            "archivedAtMs": 1765000000000,
            "faviconSource": "",
            "groupId": "",
            "title": "Archived",
            "url": "https://archived.example/",
            "workspaceId": "default"
        }
    ],
    "essentialSlots": [],
    "groups": [
        {
            "color": "",
            "id": "g1",
            "isExpanded": true,
            "isPinned": true,
            "name": "Folder",
            "parentGroupId": "",
            "sleep": "doze",
            "viewMode": "grid",
            "workspaceId": "default"
        }
    ],
    "nextWorkspaceId": 2,
    "sidebar": {
        "collapsed": false,
        "pinnedCollapsed": false,
        "width": 308
    },
    "splitGroups": [],
    "stacks": [],
    "tabs": [
        {
            "faviconSource": "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP438AAAAQBAYDFKhhdAAAAAElFTkSuQmCC",
            "groupId": "g1",
            "id": 1,
            "isEssential": false,
            "isPinned": true,
            "lastActiveMs": 1765000000000,
            "resume": {
                "media": [
                    {
                        "index": 0,
                        "tag": "video",
                        "time": 83.5
                    }
                ],
                "scrollX": 0,
                "scrollY": 1200,
                "v": 2
            },
            "splitGroupId": "",
            "stackId": "",
            "title": "Video",
            "unloaded": true,
            "url": "https://video.example/watch",
            "workspaceId": "default"
        },
        {
            "faviconSource": "",
            "groupId": "",
            "id": 2,
            "isEssential": false,
            "isPinned": false,
            "lastActiveMs": 1765000001000,
            "sleep": "freeze",
            "splitGroupId": "",
            "stackId": "",
            "title": "Docs",
            "unloaded": false,
            "url": "https://docs.example/",
            "workspaceId": "default"
        }
    ],
    "version": 1,
    "workspaces": [
        {
            "accent": "",
            "icon": "",
            "id": "default",
            "lastActiveTabId": 2,
            "name": "Personal",
            "profileKey": "space-default"
        }
    ]
}
)JSON";
        {
            QFile f(legacyPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                f.write(legacy);
        }
        TabManager mgr;
        mgr.setSessionPathForTesting(legacyPath);
        mgr.setAutoSaveEnabled(false);
        bool const loaded = mgr.loadSession(/*deferAllTabs=*/true);
        auto const* video = mgr.tabById(1);
        check(loaded && mgr.rowCount() == 2 && video && video->discardSnapshot.has_value()
                && std::abs(video->discardSnapshot->scrollY - 1200.0) < 0.5 && mgr.archivedCount() == 1
                && mgr.groups().size() == 1 && mgr.groups().first().viewMode == QStringLiteral("grid"),
            "RAV-55: an indented session from an older build loads (resume, folders, archive)");

        mgr.saveSessionInBackground();
        mgr.waitForSessionWrites(10000);
        QJsonObject const rewritten = QJsonDocument::fromJson(read_file_bytes(legacyPath)).object();
        QJsonObject videoObj;
        QJsonObject docsObj;
        for (auto const& v : rewritten.value(QStringLiteral("tabs")).toArray()) {
            if (v.toObject().value(QStringLiteral("id")).toInt() == 1)
                videoObj = v.toObject();
            if (v.toObject().value(QStringLiteral("id")).toInt() == 2)
                docsObj = v.toObject();
        }
        QJsonObject const resume = videoObj.value(QStringLiteral("resume")).toObject();
        QJsonArray const media = resume.value(QStringLiteral("media")).toArray();
        check(resume.value(QStringLiteral("scrollY")).toDouble() == 1200.0 && media.size() == 1
                && std::abs(media.first().toObject().value(QStringLiteral("time")).toDouble() - 83.5) < 0.001,
            "RAV-55: smart resume (scroll and video position) survives a background save");
        check(videoObj.value(QStringLiteral("faviconSource")).toString() == QStringLiteral("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP438AAAAQBAYDFKhhdAAAAAElFTkSuQmCC")
                && docsObj.value(QStringLiteral("sleep")).toString() == QStringLiteral("freeze")
                && rewritten.value(QStringLiteral("archivedTabs")).toArray().size() == 1
                && rewritten.value(QStringLiteral("groups")).toArray().first().toObject().value(QStringLiteral("sleep")).toString() == QStringLiteral("doze"),
            "RAV-55: favicons, sleep levels, folders and the archive survive the new save path");

        TabManager again;
        again.setSessionPathForTesting(legacyPath);
        again.setAutoSaveEnabled(false);
        check(again.loadSession(true) && again.rowCount() == 2
                && again.serializeSessionToJson() == mgr.serializeSessionToJson(),
            "RAV-55: the compact session reloads to exactly the same state");
    }

    // 7. The GUI-thread snapshot with 200 tabs, all unloaded and 190 of them with a resume point
    //    (scroll and a video position). This is the common case once RAV-48 unloads idle tabs.
    {
        QString const bigPath = tempDir.filePath(QStringLiteral("unloaded200/session.json"));
        QJsonArray tabs;
        for (int i = 1; i <= 200; ++i) {
            QJsonObject t;
            t.insert(QStringLiteral("id"), i);
            t.insert(QStringLiteral("title"), QStringLiteral("Tab %1 with a longer title like real pages have").arg(i));
            t.insert(QStringLiteral("url"), QStringLiteral("https://site-%1.example/watch?v=abcdefghijk&list=%1").arg(i));
            t.insert(QStringLiteral("faviconSource"), QString());
            t.insert(QStringLiteral("workspaceId"), QStringLiteral("default"));
            t.insert(QStringLiteral("lastActiveMs"), 1765000000000.0 + i);
            t.insert(QStringLiteral("unloaded"), true);
            if (i > 10) {
                QJsonObject media;
                media.insert(QStringLiteral("tag"), QStringLiteral("video"));
                media.insert(QStringLiteral("index"), 0);
                media.insert(QStringLiteral("time"), 60.0 + i);
                QJsonObject resume;
                resume.insert(QStringLiteral("v"), 2);
                resume.insert(QStringLiteral("scrollX"), 0);
                resume.insert(QStringLiteral("scrollY"), 100 * i);
                resume.insert(QStringLiteral("media"), QJsonArray { media });
                t.insert(QStringLiteral("resume"), resume);
            }
            tabs.append(t);
        }
        QJsonObject ws;
        ws.insert(QStringLiteral("id"), QStringLiteral("default"));
        ws.insert(QStringLiteral("name"), QStringLiteral("Personal"));
        ws.insert(QStringLiteral("profileKey"), QStringLiteral("space-default"));
        QJsonObject root;
        root.insert(QStringLiteral("version"), SessionStore::kSchemaVersion);
        root.insert(QStringLiteral("tabs"), tabs);
        root.insert(QStringLiteral("workspaces"), QJsonArray { ws });
        root.insert(QStringLiteral("activeWorkspaceId"), QStringLiteral("default"));
        root.insert(QStringLiteral("activeTabId"), 1);
        check(SessionStore::saveJsonToFile(bigPath, root), "RAV-55: wrote the 200-tab unloaded session fixture");

        TabManager mgr;
        mgr.setSessionPathForTesting(bigPath);
        mgr.setAutoSaveEnabled(false);
        bool const loaded = mgr.loadSession(/*deferAllTabs=*/true);
        int withResume = 0;
        for (int i = 1; i <= 200; ++i) {
            auto const* t = mgr.tabById(i);
            if (t && !t->isLoaded && t->discardSnapshot.has_value())
                ++withResume;
        }
        check(loaded && mgr.rowCount() == 200 && withResume == 190,
            "RAV-55: 200 unloaded tabs load, 190 of them with a resume point");
        for (int i = 0; i < 50; ++i)
            mgr.saveSessionInBackground();
        mgr.waitForSessionWrites(10000);
        QVariantMap const st = mgr.sessionSaveStats();
        double const meanMs = st.value(QStringLiteral("snapshotMsMean")).toDouble();
        double const maxMs = st.value(QStringLiteral("snapshotMsMax")).toDouble();
        std::cout << "  RAV-55 snapshot, 200 unloaded tabs (190 with resume): mean " << meanMs << " ms, max " << maxMs
                  << " ms over " << st.value(QStringLiteral("snapshots")).toLongLong() << " snapshots\n";
        check(session_tabs_on_disk(bigPath).size() == 200,
            "RAV-55: the 200-tab unloaded session is written back whole");
        check(meanMs < 20.0,
            "RAV-55: the GUI-thread snapshot of 200 unloaded tabs stays cheap (mean under 20 ms even on a loaded builder)");
    }
}

// ---- RAV-55: the media poll leaves paused tabs alone ----

void test_rav55_media_poll_parks_paused_tabs()
{
    using namespace Ravel;
    RavelConfig cfg(false);
    TabManager tabMgr;
    tabMgr.setConfigForTesting(&cfg);
    int const home = tabMgr.createTab(QStringLiteral("https://home.example/"), true);
    QVector<int> mediaTabs;
    for (int i = 0; i < 5; ++i)
        mediaTabs.append(tabMgr.createTab(QStringLiteral("https://video-%1.example/watch").arg(i), false));
    tabMgr.activateTab(home);

    QVector<ProbeReq> probes;
    MediaController media;
    media.setConfigForTesting(&cfg);
    media.setTabManager(&tabMgr);
    media.setPollTreatsTabsAsLiveForTesting(true);
    captureProbes(media, probes);
    auto probeJson = [](quint64 seq, bool playing) {
        auto const obj = videoProbe(seq, playing, false, 1.0, 42.0, 600.0, QStringLiteral("Clip"));
        return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    };
    auto answerAll = [&](bool playing) {
        drainProbes(probes, [&](quint64 seq) {
            return probeJson(seq, playing);
        });
    };

    // Five tabs play, then pause (what a user does with a few videos in the background).
    for (int tid : mediaTabs) {
        media.simulateAudioPlayStateForTesting(tid, true);
        answerAll(true);
    }
    media.advanceClockForTesting(Ravel::MediaController::kMinPlayedMs);
    media.runHoldTickForTesting();
    check(media.pollTimerActiveForTesting() && media.pollIntervalForTesting() == 500
            && media.pollTargetsForTesting().size() == 5,
        "RAV-55 media: playing tabs are polled every 500 ms");
    for (int tid : mediaTabs) {
        media.simulateAudioPlayStateForTesting(tid, false);
        answerAll(false);
    }
    check(media.hasMedia() && !media.isPlaying() && media.pollTargetsForTesting().size() == 5
            && media.pollIntervalForTesting() == 1500,
        "RAV-55 media: just-paused tabs keep a slow poll for a short while (mini player settles)");

    // After the short window, a full minute of poll ticks probes nothing.
    media.advanceClockForTesting(11000);
    quint64 const before = media.pollProbeCount();
    media.runPollTickForTesting();
    check(!media.pollTimerActiveForTesting() && media.pollTargetsForTesting().isEmpty(),
        "RAV-55 media: the poll timer stops once every media tab is paused");
    for (int i = 0; i < 40; ++i) {
        media.advanceClockForTesting(1500);
        media.runPollTickForTesting();
    }
    check(media.pollProbeCount() == before && probes.isEmpty(),
        "RAV-55 media: five paused media tabs get zero poll probes in a minute");
    check(media.hasMedia() && media.mediaTabId() >= 0,
        "RAV-55 media: the paused media still shows in the mini player");

    // Re-arm on play from the page (engine audio event).
    int const first = mediaTabs.first();
    media.simulateAudioPlayStateForTesting(first, true);
    check(probes.size() == 1 && probes.first().tabId == first, "RAV-55 media: an audio event probes the tab at once");
    answerAll(true);
    check(media.pollTimerActiveForTesting() && media.pollIntervalForTesting() == 500
            && media.pollTargetsForTesting() == QVector<int> { first },
        "RAV-55 media: the poll resumes when a paused tab starts playing");
    media.runPollTickForTesting();
    check(probes.size() == 1 && probes.first().tabId == first,
        "RAV-55 media: only the playing tab is probed, never the paused ones");
    answerAll(true);

    // Pause from the mini player: settles, then parks.
    media.pause();
    check(media.pollTimerActiveForTesting() && media.pollIntervalForTesting() == 1500,
        "RAV-55 media: pausing from the mini player keeps a short settle poll");
    media.advanceClockForTesting(11000);
    media.runPollTickForTesting();
    answerAll(false);
    media.advanceClockForTesting(11000);
    media.runPollTickForTesting();
    check(!media.pollTimerActiveForTesting(), "RAV-55 media: and then the poll parks again");

    // Play, seek and mute from the mini player re-arm it.
    media.play();
    check(media.pollTimerActiveForTesting() && media.pollTargetsForTesting().contains(media.mediaTabId()),
        "RAV-55 media: play from the mini player resumes the poll");
    answerAll(true);
    media.pause();
    answerAll(false);
    media.advanceClockForTesting(11000);
    media.runPollTickForTesting();
    check(!media.pollTimerActiveForTesting(), "RAV-55 media: parked after pausing again");
    media.seekTo(120.0);
    check(media.pollTimerActiveForTesting() && media.positionSec() == 120.0,
        "RAV-55 media: a seek on a paused tab polls briefly so the new position shows");
    media.advanceClockForTesting(11000);
    media.runPollTickForTesting();
    answerAll(false);
    media.advanceClockForTesting(11000);
    media.runPollTickForTesting();

    // Activating a paused media tab polls it for a while, then parks.
    int const third = mediaTabs.at(2);
    tabMgr.activateTab(third);
    check(media.pollTargetsForTesting() == QVector<int> { third } && media.pollTimerActiveForTesting(),
        "RAV-55 media: switching to a paused media tab polls it briefly");
    tabMgr.activateTab(home);
    media.advanceClockForTesting(11000);
    media.runPollTickForTesting();
    answerAll(false);
    check(!media.pollTimerActiveForTesting(), "RAV-55 media: and it parks after the window");

    // PiP keeps its tab polled while open even when paused; closing PiP parks it again.
    int const pipTab = mediaTabs.at(1);
    check(media.enterPip(pipTab) && media.pollTargetsForTesting().contains(pipTab) && media.pollTimerActiveForTesting(),
        "RAV-55 media: an open PiP window keeps its paused tab polled");
    media.advanceClockForTesting(60000);
    media.runPollTickForTesting();
    check(probes.size() == 1 && probes.first().tabId == pipTab, "RAV-55 media: PiP tab probed while PiP is open");
    answerAll(false);
    media.exitPip(false);
    media.advanceClockForTesting(11000);
    media.runPollTickForTesting();
    answerAll(false);
    check(!media.pollTimerActiveForTesting() && media.pollTargetsForTesting().isEmpty(),
        "RAV-55 media: closing PiP lets the paused tab park");

    // Frozen tabs are never woken by the poll, even if their last state says playing.
    int const frozen = mediaTabs.at(3);
    media.simulateAudioPlayStateForTesting(frozen, true);
    answerAll(true);
    check(media.pollTargetsForTesting() == QVector<int> { frozen }, "RAV-55 media: playing tab is a poll target");
    tabMgr.setTabLifecycleState(frozen, LifecycleState::Frozen);
    check(media.pollTargetsForTesting().isEmpty() && !media.pollTimerActiveForTesting(),
        "RAV-55 media: freezing the tab takes it out of the poll and stops the timer");
    quint64 const frozenBefore = media.pollProbeCount();
    for (int i = 0; i < 40; ++i) {
        media.advanceClockForTesting(500);
        media.runPollTickForTesting();
    }
    check(media.pollProbeCount() == frozenBefore && probes.isEmpty(),
        "RAV-55 media: a frozen tab gets zero poll probes");
    tabMgr.setTabLifecycleState(frozen, LifecycleState::Awake);
    check(media.pollTimerActiveForTesting() && media.pollTargetsForTesting() == QVector<int> { frozen },
        "RAV-55 media: thawing a playing tab puts it back in the poll");

    // Unloaded tabs leave the poll for good.
    tabMgr.unloadTab(frozen);
    check(media.pollTargetsForTesting().isEmpty() && !media.pollTimerActiveForTesting(),
        "RAV-55 media: an unloaded tab is never polled");
}


// ---- RAV-62: the sidebar player across Spaces (docs/design/rav-62/options.md §8.6) ----

namespace {

struct Rav62Fixture {
    Ravel::RavelConfig cfg { false };
    Ravel::TabManager tabs;
    Ravel::MediaController media;
    QString personal;
    QString test;
    QString sandboxed;
    QString automation;
    int home { -1 };

    Rav62Fixture()
    {
        tabs.setConfigForTesting(&cfg);
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabs);
        home = tabs.createTab(QStringLiteral("https://home.example/"), true);
        personal = tabs.currentWorkspaceId();
        test = tabs.createWorkspace(QStringLiteral("Test"), QString(), QColor(QStringLiteral("#9ECE6A")));
        sandboxed = tabs.createWorkspace(QStringLiteral("Private"), QString(), QColor(QStringLiteral("#F7768E")));
        cfg.setSpaceLoginsMode(sandboxed, QStringLiteral("sandboxed"));
        automation = tabs.ensureAutomationSpace();
        // Every Space has a plain page to be on, so "the tab on screen" is never the media tab.
        homes.insert(test, tabs.createTabInWorkspace(test, QStringLiteral("https://test-home.example/"), false));
        homes.insert(sandboxed, tabs.createTabInWorkspace(sandboxed, QStringLiteral("https://private-home.example/"), false));
        homes.insert(automation, tabs.createTabInWorkspace(automation, QStringLiteral("https://auto-home.example/"), false));
        homes.insert(personal, home);
        goTo(personal);
    }

    void goTo(QString const& ws)
    {
        tabs.switchWorkspace(ws);
        if (homes.contains(ws))
            tabs.activateTab(homes.value(ws));
    }

    QHash<QString, int> homes;

    int tabIn(QString const& ws, QString const& url) { return tabs.createTabInWorkspace(ws, url, false); }

    void play(int tabId, QString const& title)
    {
        media.setMediaStateForTesting(tabId, {
            { QStringLiteral("title"), title },
            { QStringLiteral("artist"), QStringLiteral("Channel") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 30.0 },
            { QStringLiteral("durationSec"), 600.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
    }

    // Paused in the page itself (not from the player).
    void pauseInPage(int tabId, QString const& title)
    {
        media.setMediaStateForTesting(tabId, {
            { QStringLiteral("title"), title },
            { QStringLiteral("artist"), QStringLiteral("Channel") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 30.0 },
            { QStringLiteral("durationSec"), 600.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
    }

    // Lets every pause hold run out (the injected clock; no sleeping).
    void afterHold()
    {
        media.advanceClockForTesting(Ravel::MediaController::kPauseHoldMs + 50);
        media.runHoldTickForTesting();
    }

    void advanceAndTick(qint64 ms)
    {
        media.advanceClockForTesting(ms);
        media.runHoldTickForTesting();
    }

    bool homeShowsPair(int front, int back)
    {
        tabs.activateTab(home);
        return media.visibleTabIds() == (QVector<int> { front, back });
    }

    void playThenPause(int tab, QString const& title, qint64 playMs = 0)
    {
        tabs.activateTab(tab);
        play(tab, title);
        if (playMs)
            advanceAndTick(playMs);
        pauseInPage(tab, title);
        afterHold();
    }
    bool shows(int tabId) const { return media.visibleTabIds().contains(tabId); }
};

QString rav62Ids(QVector<int> const& ids)
{
    QStringList out;
    for (int id : ids)
        out.append(QString::number(id));
    return out.join(QLatin1Char(','));
}

} // namespace

void test_media_controller_rav62_spaces()
{
    // 1. The Space filter for every Playing media × Paused media combination (§5.2).
    for (QString const& playing : { QStringLiteral("follow"), QStringLiteral("stay"), QStringLiteral("pause") }) {
        for (QString const& paused : { QStringLiteral("stay"), QStringLiteral("follow") }) {
            Rav62Fixture f;
            f.cfg.setMediaPlayingElsewhere(playing);
            f.cfg.setMediaPausedElsewhere(paused);
            int const local = f.tabIn(f.personal, QStringLiteral("https://local.example/v"));
            int const other = f.tabIn(f.test, QStringLiteral("https://other.example/v"));
            f.play(other, QStringLiteral("Other"));
            f.pauseInPage(local, QStringLiteral("Local"));
            bool const playingShown = f.shows(other);
            bool const localShown = f.shows(local);
            f.pauseInPage(other, QStringLiteral("Other"));
            f.afterHold();
            bool const pausedShown = f.shows(other);
            // "Pauses" pauses media when you leave its Space; media started again elsewhere shows like Follows me.
            bool const wantPlaying = playing != QStringLiteral("stay");
            bool const wantPaused = paused == QStringLiteral("follow");
            QString const label = QStringLiteral("RAV-62: Playing media %1 x Paused media %2: other-Space playing %3, paused %4; this Space's paused media shows")
                                      .arg(playing, paused, wantPlaying ? QStringLiteral("shows") : QStringLiteral("hidden"),
                                          wantPaused ? QStringLiteral("shows") : QStringLiteral("hidden"));
            check(playingShown == wantPlaying && pausedShown == wantPaused && localShown, label.toUtf8().constData());
            // Its Space's dot keeps its media colour whatever the setting (§8.1).
            f.play(other, QStringLiteral("Other"));
            check(f.media.playingWorkspaceIds() == QStringList { f.test },
                QStringLiteral("RAV-62: playingWorkspaceIds has the playing Space under %1/%2").arg(playing, paused).toUtf8().constData());
        }
    }

    // 2. Left paused vs paused here.
    {
        Rav62Fixture f;
        int const other = f.tabIn(f.test, QStringLiteral("https://other.example/v"));
        f.play(other, QStringLiteral("Talk"));
        check(f.media.visibleInTray() && f.media.mediaTabId() == other && f.media.frontFromOtherSpace()
                && f.media.frontWorkspaceId() == f.test && f.media.frontSpaceName() == QStringLiteral("Test"),
            "RAV-62: playing media from another Space is the front card, from that Space");
        f.media.pause(); // from the player, while in Personal
        f.afterHold();
        check(f.shows(other) && f.media.frontFromOtherSpace() && !f.media.frontPlayingHeld()
                && f.media.frontState() == static_cast<int>(Ravel::MediaController::ItemState::Paused),
            "RAV-62: paused here from the player, it stays in this Space (paused, with its chip)");
        f.goTo(f.test);
        f.goTo(f.personal);
        check(!f.shows(other) && !f.media.visibleInTray(),
            "RAV-62: once you leave the Space you paused it in, it's left paused in its own Space");
        f.play(other, QStringLiteral("Talk"));
        f.pauseInPage(other, QStringLiteral("Talk"));
        f.afterHold();
        check(!f.shows(other), "RAV-62: paused in its own page, other-Space media is left paused (not shown)");
        f.goTo(f.test);
        check(f.shows(other) && !f.media.frontFromOtherSpace(), "RAV-62: in its own Space, paused media shows, without a chip");
    }

    // 3. Playing media: Pauses. Leaving a Space pauses its audible media, never PiP, Essentials,
    // the Automation Space or assistant tabs.
    {
        Rav62Fixture f;
        f.cfg.setMediaPlayingElsewhere(QStringLiteral("pause"));
        f.goTo(f.test);
        int const music = f.tabIn(f.test, QStringLiteral("https://music.example/a"));
        int const pip = f.tabIn(f.test, QStringLiteral("https://video.example/pip"));
        int const agent = f.tabIn(f.test, QStringLiteral("https://agent.example/v"));
        int const ess = f.tabs.createTab(QStringLiteral("https://radio.example/"), false);
        f.tabs.setTabEssential(ess, true);
        f.play(music, QStringLiteral("Music"));
        f.play(pip, QStringLiteral("PiP"));
        f.play(agent, QStringLiteral("Agent"));
        f.play(ess, QStringLiteral("Radio"));
        f.tabs.setTabAgentOpened(agent, true);
        check(f.media.enterPip(pip) && f.media.pipActive(), "RAV-62 setup: a video is in Picture-in-Picture");
        f.goTo(f.personal);
        check(!f.media.isTabPlaying(music) && f.media.isTabPlaying(pip) && f.media.isTabPlaying(ess) && f.media.isTabPlaying(agent),
            "RAV-62: Pauses pauses the Space's media on leaving, but never PiP, Essentials or assistant tabs");
        f.afterHold();
        check(f.shows(pip) && !f.shows(music),
            "RAV-62: under Pauses, the PiP video follows you (it's playing); the paused one stays in its Space");
        f.media.exitPip(false);
    }

    // 4. Essentials everywhere (funneling to origin Space); 5. Sandboxed and Automation exclusions (and playingWorkspaceIds).
    {
        Rav62Fixture f;
        f.cfg.setMediaPausedElsewhere(QStringLiteral("follow"));
        QString const work = f.tabs.createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#7AA2F7")));
        f.homes.insert(work, f.tabs.createTabInWorkspace(work, QStringLiteral("https://work-home.example/"), false));
        int const ess = f.tabs.createTab(QStringLiteral("https://radio.example/"), false);
        f.tabs.setTabEssential(ess, true);
        int const sand = f.tabIn(f.sandboxed, QStringLiteral("https://secret.example/v"));
        int const autoTab = f.tabIn(f.automation, QStringLiteral("https://bot.example/v"));
        int const agent = f.tabIn(work, QStringLiteral("https://agent.example/v"));
        f.tabs.setTabAgentActive(agent, true);
        f.play(ess, QStringLiteral("Radio"));
        f.play(sand, QStringLiteral("Secret"));
        f.play(autoTab, QStringLiteral("Bot"));
        f.play(agent, QStringLiteral("Agent"));
        auto essRow = [&]() {
            for (auto const& r : f.media.itemsModel()->rows())
                if (r.tabId == ess)
                    return r;
            return Ravel::MediaItemRow {};
        };
        bool const inPersonal = f.shows(ess) && !essRow().fromOtherSpace
            && essRow().workspaceId == f.personal && essRow().isEssential;
        f.goTo(f.test);
        bool const inTest = f.shows(ess) && essRow().fromOtherSpace
            && essRow().workspaceId == f.personal && essRow().spaceName == QStringLiteral("Personal")
            && essRow().isEssential;
        check(inPersonal && inTest,
            "RAV-62: an Essential shows in every Space and funnels to the Space it started playing from");
        check(f.media.playingWorkspaceIds().contains(f.personal)
                && !f.media.playingWorkspaceIds().contains(f.sandboxed)
                && !f.media.playingWorkspaceIds().contains(f.automation)
                && !f.media.playingWorkspaceIds().contains(work)
                && !f.media.playingWorkspaceIds().contains(QString()),
            "RAV-62: playingWorkspaceIds includes Essential origin Space and leaves out Sandboxed, Automation and assistant tabs");
        check(!f.shows(sand) && !f.shows(autoTab) && !f.shows(agent),
            "RAV-62: Sandboxed, Automation and assistant media never show in another Space, even with Follows me");
        f.pauseInPage(sand, QStringLiteral("Secret"));
        f.afterHold();
        check(!f.shows(sand), "RAV-62: paused Sandboxed media doesn't follow either, even with Paused media: Follows me");
        f.goTo(f.sandboxed);
        check(f.shows(sand), "RAV-62: Sandboxed media shows inside its own Space");
        f.goTo(f.automation);
        check(!f.shows(autoTab), "RAV-62: Automation Space media is never listed, even there");

        // Unknown origin and Sandboxed origin on an Essential produce no funnel/chip/dot tint.
        f.media.clearMediaStateForTesting();
        f.goTo(f.test);
        f.media.setMediaStateForTesting(ess, {
            { QStringLiteral("title"), QStringLiteral("Unknown radio") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
            { QStringLiteral("startedWorkspaceId"), QString() },
        });
        bool const unknownOk = f.shows(ess) && essRow().isEssential && !essRow().fromOtherSpace
            && essRow().workspaceId.isEmpty() && f.media.playingWorkspaceIds().isEmpty();
        f.goTo(f.sandboxed);
        f.tabs.activateTab(ess);
        f.play(ess, QStringLiteral("Private radio"));
        f.goTo(f.test);
        bool const sandEssOk = f.shows(ess) && essRow().isEssential && !essRow().fromOtherSpace
            && essRow().workspaceId.isEmpty() && !f.media.playingWorkspaceIds().contains(f.sandboxed);
        check(unknownOk && sandEssOk,
            "RAV-62: an Essential with unknown or Sandboxed origin shows in every Space with no funnel or dot tint");
    }

    // 6. Hide while you're watching it, with Split View focus.
    {
        Rav62Fixture f;
        int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/split"));
        int const side = f.tabs.createSplitWithNewTab(vid, QStringLiteral("https://notes.example/"));
        f.tabs.activateTab(vid);
        f.play(vid, QStringLiteral("Split video"));
        bool const hiddenWhenFocused = !f.shows(vid) && !f.media.visibleInTray() && f.media.mediaTabId() == vid;
        f.tabs.activateTab(side);
        bool const shownWhenOtherPaneFocused = f.shows(vid) && f.media.visibleInTray();
        f.tabs.activateTab(vid);
        f.cfg.setMediaHideWhenWatching(false);
        bool const shownWhenSettingOff = f.shows(vid);
        check(hiddenWhenFocused && shownWhenOtherPaneFocused && shownWhenSettingOff,
            "RAV-62: Hide while you're watching it hides the focused pane's media only, and only while on");
        f.cfg.setMediaHideWhenWatching(true);
        f.media.enterPip(vid);
        check(!f.media.pipActive() || f.shows(vid), "RAV-62: a video in PiP isn't on screen, so the player shows it");
        f.media.exitPip(false);
    }

    // 7. Frozen and unloaded items keep their metadata and position (from a DiscardSnapshot).
    {
        Rav62Fixture f;
        int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/lecture"));
        f.media.setMediaStateForTesting(vid, {
            { QStringLiteral("title"), QStringLiteral("Lecture 4") },
            { QStringLiteral("artist"), QStringLiteral("Uni") },
            { QStringLiteral("artworkUrl"), testPng },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 100.0 },
            { QStringLiteral("durationSec"), 3600.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        f.tabs.setTabLifecycleState(vid, Ravel::LifecycleState::Frozen);
        auto row = [&]() {
            auto const& rows = f.media.itemsModel()->rows();
            return rows.isEmpty() ? Ravel::MediaItemRow {} : rows.first();
        };
        bool const frozenKept = row().tabId == vid && row().title == QStringLiteral("Lecture 4")
            && row().artist == QStringLiteral("Uni") && std::abs(row().positionSec - 100.0) < 0.01
            && row().state == static_cast<int>(Ravel::MediaController::ItemState::Asleep);
        Ravel::DiscardSnapshot snap;
        snap.url = QStringLiteral("https://video.example/lecture");
        snap.valid = true;
        Ravel::CapturedMedia m;
        m.tag = QStringLiteral("video");
        m.index = 0;
        m.currentTime = 123.0;
        m.duration = 3600.0;
        snap.media.append(m);
        bool const unloaded = f.tabs.discardTabWithSnapshot(vid, snap);
        check(frozenKept && unloaded && row().tabId == vid && row().title == QStringLiteral("Lecture 4")
                && row().artworkUrl == testPng
                && std::abs(row().positionSec - 123.0) < 0.01
                && row().state == static_cast<int>(Ravel::MediaController::ItemState::Asleep),
            "RAV-62: a frozen, then unloaded item keeps its title, artist, artwork and the snapshot's position");
    }

    // 8. Keep paused media: 1 hour expiry on the injected clock; Don't keep.
    {
        Rav62Fixture f;
        f.cfg.setMediaKeepPaused(QStringLiteral("1h"));
        int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/k"));
        f.play(vid, QStringLiteral("Kept"));
        f.pauseInPage(vid, QStringLiteral("Kept"));
        f.afterHold();
        bool const timerArmed = f.media.holdTimerActiveForTesting();
        f.media.advanceClockForTesting(59LL * 60 * 1000);
        f.media.runHoldTickForTesting();
        bool const at59 = f.shows(vid);
        f.media.advanceClockForTesting(2LL * 60 * 1000);
        f.media.runHoldTickForTesting();
        bool const at61 = f.shows(vid);
        check(timerArmed && at59 && !at61, "RAV-62: Keep paused media For 1 hour: listed at 59 min, gone at 61 min");
        f.play(vid, QStringLiteral("Kept"));
        check(f.shows(vid), "RAV-62: an expired item comes back when it plays again");

        f.cfg.setMediaKeepPaused(QStringLiteral("off"));
        f.pauseInPage(vid, QStringLiteral("Kept"));
        bool const heldThroughHold = f.shows(vid);
        f.afterHold();
        bool const goneAfterHold = !f.shows(vid);
        f.play(vid, QStringLiteral("Kept"));
        f.media.pause();
        f.afterHold();
        bool const pausedFromPlayerStays = f.shows(vid);
        check(heldThroughHold && goneAfterHold && pausedFromPlayerStays,
            "RAV-62: Don't keep drops media the moment it pauses, except what you paused from the player");
        f.media.togglePlayPauseItem(vid);
        bool const resumed = f.media.isTabPlaying(vid);
        f.pauseInPage(vid, QStringLiteral("Kept"));
        f.afterHold();
        check(resumed && !f.shows(vid), "RAV-517: resuming clears the sidebar pause before a later in-page pause");
    }

    // 9. Per-item dismiss, and reappearing on play.
    {
        Rav62Fixture f;
        QVector<QPair<int, QString>> commands;
        f.media.setCommandTransportForTesting([&commands](int tabId, QString const& js) { commands.append({ tabId, js }); });
        int const a = f.tabIn(f.personal, QStringLiteral("https://a.example/v"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://b.example/v"));
        f.play(a, QStringLiteral("A"));
        f.pauseInPage(b, QStringLiteral("B"));
        commands.clear();
        f.media.dismissItem(a);
        bool const pausedA = !f.media.isTabPlaying(a) && !commands.isEmpty() && commands.last().first == a
            && commands.last().second.contains(QStringLiteral("pause()"));
        check(pausedA && !f.shows(a) && f.shows(b) && f.media.mediaTabId() == b,
            "RAV-62: × on playing media pauses and hides it; the next item takes the front");
        commands.clear();
        f.media.dismissMiniPlayer(); // × on B, paused
        check(commands.isEmpty() && !f.shows(b) && !f.media.visibleInTray(), "RAV-62: × on paused media only hides it");
        f.media.simulateAudioPlayStateForTesting(a, true);
        bool const lateReportIgnored = !f.shows(a);
        f.media.advanceClockForTesting(Ravel::MediaController::kDismissSettleMs + 100);
        f.media.simulateAudioPlayStateForTesting(a, false);
        f.media.simulateAudioPlayStateForTesting(a, true);
        check(lateReportIgnored && f.shows(a) && !f.shows(b),
            "RAV-62: a dismissed item comes back only when it starts playing again (not from × 's own late report)");

        // Dismissing an already paused item needs no delay before a real replay.
        f.tabs.activateTab(a);
        f.pauseInPage(a, QStringLiteral("A"));
        f.afterHold();
        f.tabs.activateTab(f.home);
        bool const shown = f.shows(a);
        f.media.dismissItem(a);
        bool const dismissed = !f.shows(a);
        f.tabs.activateTab(a);
        f.media.simulateAudioPlayStateForTesting(a, true);
        f.tabs.activateTab(f.home);
        check(shown && dismissed && f.shows(a),
            "RAV-62 S16: dismissing paused A hides it; replaying A brings its card back immediately");
    }

    // 10. Ordering (§5.4), including a brought-forward card and a frozen (open) stack.
    {
        Rav62Fixture f;
        f.cfg.setMediaHideWhenWatching(false);
        int const l1 = f.tabIn(f.personal, QStringLiteral("https://l1.example/"));
        int const l2 = f.tabIn(f.personal, QStringLiteral("https://l2.example/"));
        int const e1 = f.tabIn(f.test, QStringLiteral("https://e1.example/"));
        int const p1 = f.tabIn(f.personal, QStringLiteral("https://p1.example/"));
        int const p2 = f.tabIn(f.personal, QStringLiteral("https://p2.example/"));
        f.play(e1, QStringLiteral("E1"));
        f.play(p1, QStringLiteral("P1"));
        f.play(p2, QStringLiteral("P2"));
        f.pauseInPage(l1, QStringLiteral("L1"));
        f.pauseInPage(l2, QStringLiteral("L2"));
        QVector<int> const want { p2, p1, e1, l2, l1 };
        check(f.media.visibleTabIds() == want,
            QStringLiteral("RAV-62: order is playing here, playing elsewhere, paused (newest first): got %1 want %2")
                .arg(rav62Ids(f.media.visibleTabIds()), rav62Ids(want)).toUtf8().constData());
        f.media.bringForward(l1);
        check(f.media.visibleTabIds().first() == l1 && f.media.mediaTabId() == l1,
            "RAV-62: a card brought forward is the front card");
        f.play(p1, QStringLiteral("P1"));
        check(f.media.visibleTabIds().first() == l1, "RAV-62: it stays in front while others play");
        f.media.setOrderFrozen(true);
        QVector<int> const before = f.media.visibleTabIds();
        int const third = before.at(3);
        f.media.bringForward(third);
        QVector<int> after = before;
        after.swapItemsAt(0, 3);
        f.media.togglePlayPauseItem(l2);
        check(f.media.visibleTabIds() == after,
            QStringLiteral("RAV-62: while the stack is open, a click swaps two cards and nothing else reorders: got %1 want %2")
                .arg(rav62Ids(f.media.visibleTabIds()), rav62Ids(after)).toUtf8().constData());
        f.media.setOrderFrozen(false);
        check(f.media.visibleTabIds().first() == third && f.media.visibleTabIds().at(1) == l2,
            "RAV-62: when the stack folds, the order settles (the picked card stays in front)");
        f.media.dismissItem(third);
        check(f.media.visibleTabIds().first() == l2, "RAV-62: dismissing the brought-forward card lets the order take over");
    }

    // 11. playingWorkspaceIds (and the front card's funnel state) ignore a pause shorter than the hold.
    {
        Rav62Fixture f;
        int const other = f.tabIn(f.test, QStringLiteral("https://other.example/v"));
        f.play(other, QStringLiteral("Talk"));
        bool const lit = f.media.playingWorkspaceIds() == QStringList { f.test } && f.media.frontPlayingHeld();
        int dotSignals = 0;
        auto const conn = QObject::connect(&f.media, &Ravel::MediaController::playingWorkspaceIdsChanged, [&]() { ++dotSignals; });
        f.pauseInPage(other, QStringLiteral("Talk")); // a seek or track change
        bool const heldNow = f.media.playingWorkspaceIds() == QStringList { f.test } && f.media.frontPlayingHeld()
            && f.media.holdTimerActiveForTesting();
        f.media.advanceClockForTesting(200);
        f.media.runHoldTickForTesting();
        bool const heldAt200 = f.media.playingWorkspaceIds() == QStringList { f.test } && f.media.frontPlayingHeld();
        f.play(other, QStringLiteral("Talk"));
        bool const noBlink = dotSignals == 0;
        f.pauseInPage(other, QStringLiteral("Talk"));
        f.media.advanceClockForTesting(Ravel::MediaController::kPauseHoldMs + 1);
        f.media.runHoldTickForTesting();
        QObject::disconnect(conn);
        check(lit && heldNow && heldAt200 && noBlink && f.media.playingWorkspaceIds().isEmpty() && !f.media.frontPlayingHeld(),
            "RAV-62: a pause shorter than 300 ms never changes the dot or the funnel; a real pause does after the hold");
    }

    // 12. RAV-30 follow-up: media that becomes private in place leaves MPRIS at once.
    {
        Rav62Fixture f;
        int const other = f.tabIn(f.test, QStringLiteral("https://other.example/v"));
        f.play(other, QStringLiteral("Talk"));
        bool const published = f.media.mprisTabId() == other;
        f.tabs.setTabAgentActive(other, true);
        bool const goneOnAgent = f.media.mprisTabId() == -1 && !f.shows(other);
        f.tabs.setTabAgentActive(other, false);
        bool const back = f.media.mprisTabId() == other;
        f.cfg.setSpaceLoginsMode(f.test, QStringLiteral("sandboxed"));
        bool const goneOnSandboxed = f.media.mprisTabId() == -1 && !f.media.playingWorkspaceIds().contains(f.test);
        check(published && goneOnAgent && back && goneOnSandboxed,
            "RAV-62: playing media taken over by an assistant, or whose Space turns Sandboxed, leaves MPRIS and the dot at once");
    }

    // 13. Playing media: Pauses. The switch's own pause gets no hold, so the media you just left never
    // shows in the Space you enter, not even for 300 ms (checked at once, with no settling).
    {
        Rav62Fixture f;
        f.cfg.setMediaPlayingElsewhere(QStringLiteral("pause"));
        f.goTo(f.test);
        int const music = f.tabIn(f.test, QStringLiteral("https://music.example/a"));
        f.tabs.activateTab(music); // on screen, so Hide while you're watching it hides it in Test
        f.play(music, QStringLiteral("Music"));
        bool const hiddenWhileWatching = !f.shows(music) && f.media.isTabPlaying(music);
        f.tabs.switchWorkspace(f.personal);
        bool const atSwitch = !f.shows(music) && !f.media.visibleInTray() && !f.media.isTabPlaying(music)
            && !f.media.frontPlayingHeld() && !f.media.playingWorkspaceIds().contains(f.test);
        f.tabs.activateTab(f.homes.value(f.personal));
        bool const afterActivate = !f.shows(music) && !f.media.visibleInTray();
        check(hiddenWhileWatching && atSwitch && afterActivate,
            "RAV-62: under Pauses, the media you leave is paused at once and never shows in the new Space (no 300 ms flash)");
    }

    // 14. Two items playing: a seek or a track change (a pause shorter than the hold) never moves a card
    // or the MPRIS pick; a real pause hands the front over once the hold ends.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://a.example/v"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://b.example/v"));
        f.play(b, QStringLiteral("B"));
        f.play(a, QStringLiteral("A")); // the newest start: the front card
        QVector<int> const both { a, b };
        bool const setup = f.media.visibleTabIds() == both && f.media.mprisTabId() == a;
        f.pauseInPage(a, QStringLiteral("A")); // the front card's track change
        f.media.advanceClockForTesting(100);
        f.media.runHoldTickForTesting();
        bool const frontKept = f.media.visibleTabIds() == both && f.media.mediaTabId() == a
            && f.media.mprisTabId() == a && f.media.frontPlayingHeld();
        f.play(a, QStringLiteral("A"));
        bool const frontAfterResume = f.media.visibleTabIds() == both && f.media.mprisTabId() == a;
        f.pauseInPage(b, QStringLiteral("B")); // a seek on the card behind
        f.media.advanceClockForTesting(100);
        f.media.runHoldTickForTesting();
        f.play(b, QStringLiteral("B"));
        bool const backKept = f.media.visibleTabIds() == both && f.media.mprisTabId() == a;
        f.pauseInPage(a, QStringLiteral("A")); // a real pause
        bool const heldFirst = f.media.visibleTabIds().first() == a;
        f.afterHold();
        bool const handedOver = f.media.visibleTabIds().first() == b && f.media.mprisTabId() == b;
        check(setup && frontKept && frontAfterResume && backKept && heldFirst && handedOver,
            QStringLiteral("RAV-62: with two playing, a short pause never reorders the stack or MPRIS; a real pause hands over after the hold "
                           "(setup %1, front kept %2, after resume %3, back kept %4, held %5, handed over %6: %7)")
                .arg(setup).arg(frontKept).arg(frontAfterResume).arg(backKept).arg(heldFirst).arg(handedOver)
                .arg(rav62Ids(f.media.visibleTabIds()))
                .toUtf8().constData());
    }
}

void test_mpris_service_rav62_private_media()
{
    // A Sandboxed (or assistant) item is never published: the metadata is empty, not just hidden.
    {
        Rav62Fixture f;
        f.cfg.setMediaMpris(false); // the snapshot helpers only; nothing goes on the bus
        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&f.cfg);
        mpris.setMediaController(&f.media);
        int const sand = f.tabIn(f.sandboxed, QStringLiteral("https://secret.example/v"));
        f.goTo(f.sandboxed);
        f.media.setMediaStateForTesting(sand, {
            { QStringLiteral("title"), QStringLiteral("Secret talk") },
            { QStringLiteral("artworkUrl"), testPng },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        check(f.media.artworkUrl().isEmpty(), "RAV-508 private playback hides even valid artwork");
        QVariantMap const meta = mpris.metadata();
        bool const blind = f.media.visibleInTray() && f.media.mediaTabId() == sand && !mpris.exposesMedia()
            && mpris.playbackStatus() == QStringLiteral("Stopped") && meta.size() == 1
            && !meta.contains(QStringLiteral("xesam:title")) && !meta.contains(QStringLiteral("mpris:artUrl"))
            && !mpris.canPlay() && mpris.controlledTabId() == -1;
        check(blind, "RAV-62 MPRIS: only Sandboxed media playing: MPRIS publishes no track (trackid only), even with it on the front card");

        int const pub = f.tabIn(f.test, QStringLiteral("https://public.example/v"));
        f.play(pub, QStringLiteral("Public talk"));
        f.play(sand, QStringLiteral("Secret talk")); // newer
        QVariantMap const meta2 = mpris.metadata();
        check(mpris.exposesMedia() && mpris.controlledTabId() == pub
                && meta2.value(QStringLiteral("xesam:title")).toString() == QStringLiteral("Public talk")
                && mpris.playbackStatus() == QStringLiteral("Playing"),
            "RAV-62 MPRIS: with Sandboxed media in front, MPRIS shows the public item from another Space instead");

        int const agent = f.tabIn(f.personal, QStringLiteral("https://agent.example/v"));
        f.tabs.setTabAgentOpened(agent, true);
        f.play(agent, QStringLiteral("Assistant video"));
        check(mpris.controlledTabId() == pub, "RAV-62 MPRIS: an assistant's tab is never MPRIS's pick");
    }

    // Media keys go to the audible, non-Sandboxed item, even under Stays in its Space.
    {
        Rav62Fixture f;
        f.cfg.setMediaMpris(false);
        f.cfg.setMediaPlayingElsewhere(QStringLiteral("stay"));
        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&f.cfg);
        mpris.setMediaController(&f.media);
        int const local = f.tabIn(f.personal, QStringLiteral("https://local.example/v"));
        int const music = f.tabIn(f.test, QStringLiteral("https://music.example/a"));
        int const sand = f.tabIn(f.sandboxed, QStringLiteral("https://secret.example/v"));
        f.pauseInPage(local, QStringLiteral("Local"));
        f.play(music, QStringLiteral("Music"));
        f.play(sand, QStringLiteral("Secret"));
        bool const setup = f.media.mediaTabId() == local && !f.shows(music) && mpris.controlledTabId() == music;
        mpris.handlePlayPause();
        bool const pausedMusic = !f.media.isTabPlaying(music) && !f.media.isTabPlaying(local) && f.media.isTabPlaying(sand);
        mpris.handlePlayPause();
        check(setup && pausedMusic && f.media.isTabPlaying(music) && !f.media.isTabPlaying(local),
            "RAV-62 MPRIS: media keys reach the audible item you hear (not the front card, never Sandboxed media)");
    }
}

void test_rav62_media_config_keys()
{
    Ravel::RavelConfig cfg(false);
    check(cfg.mediaHideWhenWatching() && cfg.mediaPlayingElsewhere() == QStringLiteral("follow")
            && cfg.mediaPausedElsewhere() == QStringLiteral("stay")
            && cfg.mediaLeftPaused() == QStringLiteral("show")
            && cfg.mediaKeepPaused() == QStringLiteral("dismissed"),
        "RAV-62: Sidebar player defaults: hide while watching on, Follows me, Stays in its Space, Show a player, Until dismissed");
    bool const ok = cfg.loadFromTomlStrings(QStringLiteral(
        "[media]\nhide_when_watching = false\nplaying_elsewhere = \"pause\"\npaused_elsewhere = \"follow\"\nleft_paused = \"hide\"\nkeep_paused = \"1d\"\n"));
    check(ok && !cfg.mediaHideWhenWatching() && cfg.mediaPlayingElsewhere() == QStringLiteral("pause")
            && cfg.mediaPausedElsewhere() == QStringLiteral("follow")
            && cfg.mediaLeftPaused() == QStringLiteral("hide")
            && cfg.mediaKeepPaused() == QStringLiteral("1d"),
        "RAV-62: the five [media] keys load");
    cfg.resetCategory(QStringLiteral("page:media"));
    check(cfg.mediaLeftPaused() == QStringLiteral("show"),
        "RAV-62: Reset Media restores media.left_paused to show");
    Ravel::RavelConfig cfg2(false);
    bool const ok2 = cfg2.loadFromTomlStrings(QStringLiteral(
        "[media]\nplaying_elsewhere = \"teleport\"\nleft_paused = \"always\"\nkeep_paused = \"1w\"\nmpris = false\n"));
    check(ok2 && cfg2.mediaPlayingElsewhere() == QStringLiteral("follow")
            && cfg2.mediaLeftPaused() == QStringLiteral("show")
            && cfg2.mediaKeepPaused() == QStringLiteral("dismissed")
            && !cfg2.mediaMpris(),
        "RAV-62: an unknown value warns and keeps the default, and the rest of the file still loads");
    Ravel::RavelConfig cfg3(false);
    check(!cfg3.loadFromTomlStrings(QStringLiteral("[media]\nhide_when_watching = \"yes\"\n"))
            && !cfg3.loadFromTomlStrings(QStringLiteral("[media]\nleft_paused = true\n")),
        "RAV-62: a wrong type fails the file, as for every other key");
}

void test_media_controller_rav62_played_only_and_pip()
{
    // (a) Opening a page with paused media never shows the player (or MPRIS).
    {
        Rav62Fixture f;
        f.cfg.setMediaMpris(false);
        f.media.setPollTreatsTabsAsLiveForTesting(true);
        QVector<ProbeReq> probes;
        captureProbes(f.media, probes);
        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&f.cfg);
        mpris.setMediaController(&f.media);

        int const pausedPage = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=paused00001"));
        f.tabs.activateTab(pausedPage);
        f.media.probeTabNow(pausedPage);
        drainProbes(probes, [&](quint64 seq) {
            return playerProbeJson(seq, /*playing=*/false, /*muted=*/false, 1.0, 120.0, 600.0, QStringLiteral("Newest updates"));
        });
        f.tabs.activateTab(f.home);
        check(!f.media.visibleInTray() && !f.media.hasMedia() && f.media.itemCount() == 0 && mpris.controlledTabId() == -1,
            "RAV-62 (a): opening a page with paused media never shows the player");
    }

    // (b) Autoplay preview under 10 s (muted or short audible preview) never shows the player.
    {
        Rav62Fixture f;
        f.media.setPollTreatsTabsAsLiveForTesting(true);
        QVector<ProbeReq> probes;
        captureProbes(f.media, probes);
        auto answerAll = [&](bool playing, bool muted, double pos, bool userPaused = false, bool ended = false, double dur = 8.0) {
            drainProbes(probes, [&](quint64 seq) {
                return playerProbeJson(seq, playing, muted, 1.0, pos, dur, QStringLiteral("Hover Preview"), userPaused, ended);
            });
        };

        int const mutedTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=mutedprev01"));
        f.tabs.activateTab(mutedTab);
        f.media.probeTabNow(mutedTab);
        answerAll(/*playing=*/true, /*muted=*/true, 2.0, false, false, 30.0);
        f.advanceAndTick(30'000);
        f.tabs.activateTab(f.home);
        check(!f.media.visibleInTray() && !f.media.hasMedia(),
            "RAV-62 (b1): muted autoplay never shows the player even after 30 s");

        int const previewTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=audpreview1"));
        f.tabs.activateTab(previewTab);
        f.media.simulateAudioPlayStateForTesting(previewTab, true);
        answerAll(/*playing=*/true, /*muted=*/false, 1.0, false, false, 8.0);
        f.advanceAndTick(5'000);
        f.tabs.activateTab(f.home);
        bool const hiddenDuringShortPreview = !f.media.visibleInTray() && f.media.itemCount() == 0;
        f.media.simulateAudioPlayStateForTesting(previewTab, false);
        answerAll(/*playing=*/false, /*muted=*/false, 5.0, /*userPaused=*/false, /*ended=*/false, 8.0);
        f.afterHold();
        bool const hiddenAfterAutoStop = !f.media.visibleInTray() && !f.media.hasMedia();

        int const endedTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=endedprev01"));
        f.tabs.activateTab(endedTab);
        f.media.simulateAudioPlayStateForTesting(endedTab, true);
        answerAll(/*playing=*/true, /*muted=*/false, 1.0, false, false, 8.0);
        f.media.advanceClockForTesting(4'000);
        f.media.simulateAudioPlayStateForTesting(endedTab, false);
        answerAll(/*playing=*/false, /*muted=*/false, 8.0, /*userPaused=*/false, /*ended=*/true, 8.0);
        f.afterHold();
        f.tabs.activateTab(f.home);

        f.cfg.setMediaAutoPip(false);
        int const shortLongVid = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=short30vid1"));
        f.tabs.activateTab(shortLongVid);
        f.media.simulateAudioPlayStateForTesting(shortLongVid, true);
        answerAll(/*playing=*/true, /*muted=*/false, 1.0, false, false, 30.0);
        f.advanceAndTick(5'000);
        f.tabs.activateTab(f.home);
        bool const hiddenNonPipUnder10s = !f.media.visibleInTray() && !f.media.hasMedia();
        check(hiddenDuringShortPreview && hiddenAfterAutoStop && hiddenNonPipUnder10s
                && !f.media.visibleInTray() && !f.media.hasMedia(),
            "RAV-62 (b2): audible autoplay preview under 10 s never shows the player while playing or after ending");
    }

    // (c) Media played over 10 s (or user-paused under 10 s) qualifies, survives sleep/wake, and clears on close/nav.
    {
        Rav62Fixture f;
        f.cfg.setMediaMpris(false);
        f.cfg.setMediaAutoPip(false);
        f.media.setPollTreatsTabsAsLiveForTesting(true);
        QVector<ProbeReq> probes;
        captureProbes(f.media, probes);
        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&f.cfg);
        mpris.setMediaController(&f.media);

        auto answerAll = [&](bool playing, double pos, bool userPaused = false) {
            drainProbes(probes, [&](quint64 seq) {
                return playerProbeJson(seq, playing, /*muted=*/false, 1.0, pos, 600.0, QStringLiteral("Real Video"), userPaused);
            });
        };

        int const vid = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
        f.tabs.activateTab(vid);
        f.media.simulateAudioPlayStateForTesting(vid, true);
        answerAll(true, 1.0);
        f.advanceAndTick(6'000);
        f.media.simulateAudioPlayStateForTesting(vid, false);
        answerAll(false, 7.0, /*userPaused=*/false);
        f.tabs.activateTab(f.home);
        bool const hiddenAfter6s = !f.media.visibleInTray();

        // Resume for 3 s (cumulative 9 s): still under 10 s.
        f.tabs.activateTab(vid);
        f.media.simulateAudioPlayStateForTesting(vid, true);
        answerAll(true, 7.0);
        f.advanceAndTick(3'000);
        f.tabs.activateTab(f.home);
        bool const hiddenAt9s = !f.media.visibleInTray();

        // Advance 1.5 s (cumulative 10.5 s): now qualifies!
        f.advanceAndTick(1'500);
        bool const shownAt10s = f.media.visibleInTray() && f.shows(vid);
        f.media.simulateAudioPlayStateForTesting(vid, false);
        answerAll(false, 11.5, /*userPaused=*/false);
        f.afterHold();
        bool const pausedQualifiedShows = f.media.visibleInTray() && f.shows(vid);

        // Sleep & wake persistence (freeze/thaw + Smart Resume unload/reload).
        f.tabs.setTabLifecycleState(vid, Ravel::LifecycleState::Frozen);
        bool const shownFrozen = f.media.visibleInTray() && f.shows(vid);
        f.tabs.setTabLifecycleState(vid, Ravel::LifecycleState::Awake);
        bool const shownThawed = f.media.visibleInTray() && f.shows(vid);
        Ravel::DiscardSnapshot snap;
        snap.url = QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ");
        snap.valid = true;
        Ravel::CapturedMedia cm;
        cm.tag = QStringLiteral("video");
        cm.index = 0;
        cm.currentTime = 11.5;
        cm.duration = 600.0;
        snap.media.append(cm);
        bool const unloaded = f.tabs.discardTabWithSnapshot(vid, snap);
        bool const shownUnloaded = f.media.visibleInTray() && f.shows(vid);
        f.tabs.setTabLoaded(vid, true);
        f.media.notifyWakeLoadFinishedForTesting(vid, QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
        bool const shownWoken = f.media.visibleInTray() && f.shows(vid);

        // Same-video timestamp update keeps session; navigating to a different video clears it.
        f.tabs.setTabUrlForTesting(vid, QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=45s"));
        bool const keptTimestamp = f.media.visibleInTray() && f.shows(vid);
        f.tabs.setTabUrlForTesting(vid, QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=90s#chapter2"));
        bool const keptSameVideo = keptTimestamp && f.media.visibleInTray() && f.shows(vid);
        f.tabs.setTabUrlForTesting(vid, QStringLiteral("https://www.youtube.com/watch?v=oHg5SJYRHA0"));
        bool const clearedOnNav = !f.shows(vid) && !f.media.visibleInTray();

        // User-paused under 10 s (page click pause OR desktop media key pause) qualifies;
        // automatic Space-switch pause and dismiss do NOT qualify.
        int const pagePauseTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=pagepause01"));
        f.tabs.activateTab(pagePauseTab);
        f.media.simulateAudioPlayStateForTesting(pagePauseTab, true);
        answerAll(true, 1.0);
        f.media.advanceClockForTesting(3'000);
        f.media.simulateAudioPlayStateForTesting(pagePauseTab, false);
        answerAll(false, 4.0, /*userPaused=*/true);
        f.afterHold();
        f.tabs.activateTab(f.home);
        bool const pageUserPausedShown = f.media.visibleInTray() && f.shows(pagePauseTab);
        f.tabs.closeTab(pagePauseTab);
        bool const clearedOnClose = !f.shows(pagePauseTab) && !f.media.visibleInTray();

        int const keyPauseTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=keypause001"));
        f.tabs.activateTab(keyPauseTab);
        f.media.simulateAudioPlayStateForTesting(keyPauseTab, true);
        answerAll(true, 1.0);
        f.media.advanceClockForTesting(2'500);
        mpris.handlePause();
        f.afterHold();
        f.tabs.activateTab(f.home);
        bool const keyUserPausedShown = f.media.visibleInTray() && f.shows(keyPauseTab);
        f.tabs.closeTab(keyPauseTab);

        f.cfg.setMediaPlayingElsewhere(QStringLiteral("pause"));
        f.goTo(f.test);
        int const autoSwitchPauseTab = f.tabIn(f.test, QStringLiteral("https://www.youtube.com/watch?v=autoswitch1"));
        f.media.simulateAudioPlayStateForTesting(autoSwitchPauseTab, true);
        answerAll(true, 1.0);
        f.media.advanceClockForTesting(3'000);
        f.goTo(f.personal);
        f.goTo(f.test);
        bool const autoPauseNotQualified = !f.shows(autoSwitchPauseTab) && !f.media.visibleInTray()
            && !f.media.isQualifiedForTesting(autoSwitchPauseTab);
        f.cfg.setMediaPlayingElsewhere(QStringLiteral("follow"));

        int const dismissTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=dismisstab1"));
        f.media.simulateAudioPlayStateForTesting(dismissTab, true);
        answerAll(true, 1.0);
        f.media.advanceClockForTesting(3'000);
        f.media.dismissItem(dismissTab);
        bool const dismissNotQualified = !f.shows(dismissTab) && !f.media.visibleInTray()
            && !f.media.isQualifiedForTesting(dismissTab);

        check(hiddenAfter6s && hiddenAt9s && shownAt10s && pausedQualifiedShows
                && shownFrozen && shownThawed && unloaded && shownUnloaded && shownWoken
                && keptSameVideo && clearedOnNav && pageUserPausedShown && clearedOnClose
                && keyUserPausedShown && autoPauseNotQualified && dismissNotQualified,
            QStringLiteral("RAV-62 (c): >10s or user-paused qualifies, survives sleep/wake, clears on nav/close "
                           "(6s=%1 9s=%2 10s=%3 paused=%4 frz=%5 thw=%6 unl=%7 wake=%8 same=%9 nav=%10 pagePause=%11 close=%12 keyPause=%13 auto=%14 dis=%15)")
                .arg(hiddenAfter6s).arg(hiddenAt9s).arg(shownAt10s).arg(pausedQualifiedShows)
                .arg(shownFrozen).arg(shownThawed).arg(shownUnloaded).arg(shownWoken)
                .arg(keptSameVideo).arg(clearedOnNav).arg(pageUserPausedShown).arg(clearedOnClose)
                .arg(keyUserPausedShown).arg(autoPauseNotQualified).arg(dismissNotQualified)
                .toUtf8().constData());
    }

    // (c2) In-page address changes while playing or in PiP keep the session; paused pages reset.
    {
        Rav62Fixture f;
        f.cfg.setMediaMpris(false);
        f.cfg.setMediaAutoPip(false);
        f.media.setPollTreatsTabsAsLiveForTesting(true);
        QVector<ProbeReq> probes;
        captureProbes(f.media, probes);
        auto answerAll = [&](bool playing, double pos, bool userPaused = false) {
            drainProbes(probes, [&](quint64 seq) {
                return playerProbeJson(seq, playing, /*muted=*/false, 1.0, pos, 240.0, QStringLiteral("Track"), userPaused);
            });
        };

        int const plTab = f.tabIn(f.personal, QStringLiteral("https://music.youtube.com/watch?v=playlist001"));
        f.tabs.activateTab(f.home);
        f.media.setMediaStateForTesting(plTab, {
            { QStringLiteral("title"), QStringLiteral("Playlist Track 1") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 12.0 },
            { QStringLiteral("durationSec"), 240.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        f.tabs.setTabUrlForTesting(plTab, QStringLiteral("https://music.youtube.com/watch?v=playlist002"));
        bool const keptPlayingTrackChange = f.media.visibleInTray() && f.shows(plTab)
            && f.media.isQualifiedForTesting(plTab)
            && f.media.playedMsForTesting(plTab) >= Ravel::MediaController::kMinPlayedMs;

        bool const enteredPip = f.media.enterPip(plTab);
        f.tabs.setTabUrlForTesting(plTab, QStringLiteral("https://music.youtube.com/watch?v=playlist003"));
        bool const keptPipNextTrack = enteredPip && f.media.pipActive() && f.media.pipTabId() == plTab
            && f.shows(plTab) && f.media.isQualifiedForTesting(plTab);
        f.media.exitPip(false);

        f.media.setMediaStateForTesting(plTab, {
            { QStringLiteral("title"), QStringLiteral("Playlist Track 3") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 5.0 },
            { QStringLiteral("durationSec"), 200.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        f.tabs.setTabUrlForTesting(plTab, QStringLiteral("https://music.youtube.com/watch?v=playlist004"));
        bool const clearedPausedNav = !f.shows(plTab) && !f.media.visibleInTray()
            && !f.media.isQualifiedForTesting(plTab);

        int const unplayedTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=neverplayed1"));
        f.tabs.activateTab(unplayedTab);
        f.media.probeTabNow(unplayedTab);
        answerAll(/*playing=*/false, 0.0, /*userPaused=*/false);
        f.tabs.setTabUrlForTesting(unplayedTab, QStringLiteral("https://www.youtube.com/watch?v=neverplayed2"));
        bool const unplayedNavReset = !f.shows(unplayedTab) && !f.media.isQualifiedForTesting(unplayedTab)
            && !f.media.hasMedia();
        f.media.probeTabNow(unplayedTab);
        answerAll(/*playing=*/false, 0.0, /*userPaused=*/true);
        bool const unplayedUserPauseIgnored = !f.shows(unplayedTab) && !f.media.isQualifiedForTesting(unplayedTab)
            && !f.media.hasMedia();
        f.tabs.closeTab(unplayedTab);
        f.tabs.activateTab(f.home);

        int const unloadedTab = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=unloaded001"));
        f.media.setMediaStateForTesting(unloadedTab, {
            { QStringLiteral("title"), QStringLiteral("Resume Video") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 42.0 },
            { QStringLiteral("durationSec"), 500.0 },
            { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
        });
        Ravel::DiscardSnapshot snap;
        snap.url = QStringLiteral("https://www.youtube.com/watch?v=unloaded001");
        snap.valid = true;
        Ravel::CapturedMedia cm;
        cm.tag = QStringLiteral("video");
        cm.index = 0;
        cm.currentTime = 42.0;
        cm.duration = 500.0;
        snap.media.append(cm);
        bool const unloaded = f.tabs.discardTabWithSnapshot(unloadedTab, snap);
        f.tabs.setTabLoaded(unloadedTab, true);
        f.tabs.setTabUrlForTesting(unloadedTab, QStringLiteral("https://www.youtube.com/watch?v=unloaded002"));
        bool const keptUnloadedUrlRole = unloaded && f.shows(unloadedTab)
            && f.media.isQualifiedForTesting(unloadedTab);
        f.media.notifyWakeLoadFinishedForTesting(unloadedTab, QStringLiteral("https://www.youtube.com/watch?v=unloaded002"));
        bool const clearedUnloadedDifferentLoad = !f.shows(unloadedTab)
            && !f.media.isQualifiedForTesting(unloadedTab);

        check(keptPlayingTrackChange && keptPipNextTrack && clearedPausedNav
                && unplayedNavReset && unplayedUserPauseIgnored && keptUnloadedUrlRole
                && clearedUnloadedDifferentLoad,
            QStringLiteral("RAV-62 (c2): in-page URL change keeps playing/PiP/reloading sessions and resets paused ones "
                           "(play=%1 pip=%2 clr=%3 unp=%4 unpPause=%5 unl=%6 diffLoad=%7)")
                .arg(keptPlayingTrackChange).arg(keptPipNextTrack).arg(clearedPausedNav)
                .arg(unplayedNavReset).arg(unplayedUserPauseIgnored).arg(keptUnloadedUrlRole)
                .arg(clearedUnloadedDifferentLoad)
                .toUtf8().constData());
    }

    // (d) While the playing tab is on screen (hide_when_watching=true), no other paused video shows
    //     (unless it is in PiP or another source is really playing).
    // (e) Music really playing elsewhere does show (while paused media stays hidden).
    {
        Rav62Fixture f;
        int const tabA = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=watchingA01"));
        int const tabB = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=pausedB0002"));
        int const tabC = f.tabIn(f.test, QStringLiteral("https://music.example/real-track"));
        f.tabs.activateTab(tabB);
        f.pauseInPage(tabB, QStringLiteral("Old Paused Video"));
        f.media.setMediaStateForTesting(tabB, {
            { QStringLiteral("title"), QStringLiteral("Old Paused Video") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 45.0 },
            { QStringLiteral("durationSec"), 600.0 },
            { QStringLiteral("userPaused"), true },
            { QStringLiteral("playedMs"), 15'000 },
        });
        f.tabs.activateTab(f.home);
        bool const pausedBShownOnHome = f.media.visibleInTray() && f.shows(tabB);

        // Activate Tab A and start playing video A on screen (both under 10 s and over 10 s):
        // whole player stack is hidden while watching A.
        f.tabs.activateTab(tabA);
        f.media.setMediaStateForTesting(tabA, {
            { QStringLiteral("title"), QStringLiteral("Watching Now") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 2.0 },
            { QStringLiteral("durationSec"), 600.0 },
        });
        bool const hiddenAt2s = !f.media.visibleInTray() && f.media.visibleTabIds().isEmpty();
        f.advanceAndTick(12'000);
        bool const hiddenAt12s = !f.media.visibleInTray() && f.media.visibleTabIds().isEmpty();

        // Music really playing elsewhere (>= 10 s) DOES show while paused Tab B stays hidden.
        f.media.setMediaStateForTesting(tabC, {
            { QStringLiteral("title"), QStringLiteral("Real Music") },
            { QStringLiteral("artist"), QStringLiteral("Band") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), false },
            { QStringLiteral("positionSec"), 15.0 },
            { QStringLiteral("durationSec"), 240.0 },
            { QStringLiteral("playedMs"), 12'000 },
        });
        bool const onlyMusicShows = f.media.visibleInTray()
            && f.media.visibleTabIds() == (QVector<int> { tabC })
            && !f.shows(tabB) && !f.shows(tabA);

        // Dismissing music and pausing Tab A on screen never brings Tab B back;
        // switching to home shows newest-paused Tab A in front of Tab B; "Hide them" hides both.
        f.media.dismissItem(tabC);
        f.media.setMediaStateForTesting(tabA, {
            { QStringLiteral("title"), QStringLiteral("Watching Now") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 14.0 },
            { QStringLiteral("durationSec"), 600.0 },
        });
        f.afterHold();
        bool const hiddenAfterPauseA = !f.media.visibleInTray() && f.media.visibleTabIds().isEmpty();
        bool const aInFrontOfBOnHome = f.homeShowsPair(tabA, tabB);
        f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
        bool const hiddenUnderHideThem = f.media.visibleTabIds().isEmpty();

        check(pausedBShownOnHome && hiddenAt2s && hiddenAt12s && onlyMusicShows
                && hiddenAfterPauseA && aInFrontOfBOnHome && hiddenUnderHideThem,
            QStringLiteral("RAV-62 (d,e): playing tab hides paused media (%1,%2,%3), music shows (%4), pausing A keeps stack hidden (%5), home stacks A,B (%6), hide hides (%7)")
                .arg(pausedBShownOnHome).arg(hiddenAt2s).arg(hiddenAt12s).arg(onlyMusicShows)
                .arg(hiddenAfterPauseA).arg(aInFrontOfBOnHome).arg(hiddenUnderHideThem)
                .toUtf8().constData());
    }

    // (f) PiP shows the player card (even for active tab, <10s, or other-Space paused under "stay"),
    //     drives the PiP video, and returnToPipTab() works;
    // (g) after PiP closes, normal rules apply again.
    {
        Rav62Fixture f;
        f.cfg.setMediaMpris(false);
        QVector<QPair<int, QString>> commands;
        f.media.setCommandTransportForTesting([&commands](int tabId, QString const& js) { commands.append({ tabId, js }); });
        int raised = 0;
        QObject::connect(&f.media, &Ravel::MediaController::raiseWindowRequested, [&]() { ++raised; });

        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&f.cfg);
        mpris.setMediaController(&f.media);

        // 1. Active tab under 10 s entered into PiP shows the player; closing PiP restores hidden state.
        int const shortActiveVid = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=pipshort001"));
        f.tabs.activateTab(shortActiveVid);
        f.media.setMediaStateForTesting(shortActiveVid, {
            { QStringLiteral("title"), QStringLiteral("Short PiP") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 2.0 },
            { QStringLiteral("durationSec"), 300.0 },
        });
        bool const hiddenBeforePip = !f.media.visibleInTray();
        bool const enteredShortPip = f.media.enterPip(shortActiveVid);
        bool const shownWhileInPip = f.media.visibleInTray() && f.shows(shortActiveVid)
            && f.media.frontIsInPip()
            && !f.media.itemsModel()->rows().isEmpty() && f.media.itemsModel()->rows().first().isInPip;
        f.media.dismissPipManually();
        f.tabs.activateTab(f.home);
        bool const hiddenAfterUnder10sPipClose = !f.media.visibleInTray() && !f.shows(shortActiveVid);

        // 2. Video in another Space ("test") paused under paused_elsewhere="stay" & keep_paused="off":
        //    entering PiP shows it in Personal with fromOtherSpace + isInPip, controls drive PiP,
        //    and returnToPipTab() focuses Test/otherVid and restores normal hide-while-watching rules.
        f.cfg.setMediaPausedElsewhere(QStringLiteral("stay"));
        f.cfg.setMediaKeepPaused(QStringLiteral("off"));
        int const otherVid = f.tabIn(f.test, QStringLiteral("https://www.youtube.com/watch?v=pipother002"));
        f.media.setMediaStateForTesting(otherVid, {
            { QStringLiteral("title"), QStringLiteral("Other Space PiP") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 40.0 },
            { QStringLiteral("durationSec"), 500.0 },
            { QStringLiteral("playedMs"), 15'000 },
            { QStringLiteral("userPaused"), true },
        });
        f.goTo(f.personal);
        bool const hiddenPausedBeforePip = !f.media.visibleInTray() && !f.shows(otherVid);
        bool const enteredOtherPip = f.media.enterPip(otherVid);
        auto const& rows = f.media.itemsModel()->rows();
        bool const shownOtherPip = f.media.visibleInTray() && f.media.mediaTabId() == otherVid
            && f.media.frontIsInPip()
            && !rows.isEmpty() && rows.first().isInPip && f.media.frontFromOtherSpace()
            && f.media.frontWorkspaceId() == f.test;

        commands.clear();
        f.media.togglePlayPause();
        bool const pipPlayedFromCard = f.media.pipIsPlaying() && !commands.isEmpty() && commands.last().first == otherVid;
        f.media.seekBy(15.0);
        bool const pipSeekedFromCard = std::abs(f.media.pipPositionSec() - 55.0) < 0.01;
        f.media.toggleMute();
        bool const pipMutedFromCard = f.media.pipIsMuted();
        f.media.setVolume(0.5);
        bool const pipUnmutedFromCard = !f.media.pipIsMuted() && std::abs(f.media.volume() - 0.5) < 0.01;
        f.media.togglePlayPause(); // paused via card
        f.afterHold();

        // Back-to-tab switches Space to Test, activates otherVid, closes PiP, and hides card while watching.
        int const raisedBefore = raised;
        f.media.returnToPipTab();
        bool const returnedToTab = !f.media.pipActive() && f.tabs.currentWorkspaceId() == f.test
            && f.tabs.activeTabId() == otherVid && raised > raisedBefore && !f.media.visibleInTray();

        // Switching back to Personal: normal rules (paused_elsewhere="stay", keep_paused="off") hide it again.
        f.goTo(f.personal);
        bool const normalAfterReturn = !f.shows(otherVid) && !f.media.visibleInTray();

        // Sandboxed PiP stays out of other Spaces and MPRIS.
        int const sandVid = f.tabIn(f.sandboxed, QStringLiteral("https://www.youtube.com/watch?v=pipsandbox3"));
        f.media.setMediaStateForTesting(sandVid, {
            { QStringLiteral("title"), QStringLiteral("Private PiP") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("positionSec"), 20.0 },
            { QStringLiteral("durationSec"), 300.0 },
            { QStringLiteral("playedMs"), 15'000 },
        });
        f.media.enterPip(sandVid);
        bool const sandboxBlockedInPersonal = !f.shows(sandVid) && mpris.controlledTabId() != sandVid;
        f.goTo(f.sandboxed);
        bool const sandboxShownInOwnSpace = f.shows(sandVid) && mpris.controlledTabId() != sandVid;
        f.media.dismissPipManually();

        check(hiddenBeforePip && enteredShortPip && shownWhileInPip && hiddenAfterUnder10sPipClose
                && hiddenPausedBeforePip && enteredOtherPip && shownOtherPip
                && pipPlayedFromCard && pipSeekedFromCard && pipMutedFromCard && pipUnmutedFromCard
                && returnedToTab && normalAfterReturn && sandboxBlockedInPersonal && sandboxShownInOwnSpace,
            QStringLiteral("RAV-62 (f,g): PiP shows card, drives video, returns to tab, restores normal rules after close "
                           "(hidBefore=%1 entShort=%2 shwPip=%3 hidAfter=%4 hidPaused=%5 entOther=%6 shwOther=%7 "
                           "play=%8 seek=%9 mute=%10 unmute=%11 ret=%12 norm=%13 sbOut=%14 sbIn=%15)")
                .arg(hiddenBeforePip).arg(enteredShortPip).arg(shownWhileInPip).arg(hiddenAfterUnder10sPipClose)
                .arg(hiddenPausedBeforePip).arg(enteredOtherPip).arg(shownOtherPip)
                .arg(pipPlayedFromCard).arg(pipSeekedFromCard).arg(pipMutedFromCard).arg(pipUnmutedFromCard)
                .arg(returnedToTab).arg(normalAfterReturn).arg(sandboxBlockedInPersonal).arg(sandboxShownInOwnSpace)
                .toUtf8().constData());
    }

    // (h) Essential origin Space tracking (PiP, async audio after leave, deleted/Sandboxed Space,
    //     normal-tab promotion), plus normal/Pinned/folder PiP Space reporting.
    {
        Rav62Fixture f;
        f.cfg.setMediaAutoPip(false);
        QString const work = f.tabs.createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#7AA2F7")));
        f.homes.insert(work, f.tabs.createTabInWorkspace(work, QStringLiteral("https://work-home.example/"), false));

        // 1. Essential started in Personal -> switch to Test + PiP -> pause/resume keeps Personal;
        //    activating on Test and playing moves origin to Test (funnels to Test from Work).
        int const ess = f.tabs.createTab(QStringLiteral("https://www.youtube.com/watch?v=esspip00001"), false);
        f.tabs.setTabEssential(ess, true);
        f.tabs.setTabLoaded(ess, true);
        f.goTo(f.personal);
        f.tabs.activateTab(ess);
        f.play(ess, QStringLiteral("Essential PiP"));
        f.goTo(f.test);
        bool const essPipEntered = f.media.enterPip(ess);
        bool const essPipPersonal = essPipEntered && f.media.frontIsEssential() && f.media.frontIsInPip()
            && f.media.frontFromOtherSpace() && f.media.frontWorkspaceId() == f.personal;
        f.media.togglePlayPause();
        f.afterHold();
        bool const essPausedPipKeepsPersonal = f.media.frontIsInPip()
            && f.media.frontFromOtherSpace() && f.media.frontWorkspaceId() == f.personal;
        f.media.togglePlayPause();
        bool const essResumedKeepsPersonal = f.media.frontFromOtherSpace()
            && f.media.frontWorkspaceId() == f.personal;
        f.media.exitPip(false);
        f.tabs.activateTab(ess);
        f.goTo(work);
        bool const essMovedToTest = f.media.frontIsEssential() && f.media.frontFromOtherSpace()
            && f.media.frontWorkspaceId() == f.test;

        // 2. Async audio start right after leaving an active Essential credits the Space left.
        f.media.clearMediaStateForTesting();
        f.goTo(f.personal);
        f.tabs.activateTab(ess);
        f.tabs.switchWorkspace(f.test);
        f.tabs.activateTab(f.homes.value(f.test));
        f.media.simulateAudioPlayStateForTesting(ess, true);
        f.advanceAndTick(Ravel::MediaController::kMinPlayedMs);
        bool const asyncOriginOk = f.shows(ess) && f.media.frontIsEssential()
            && f.media.frontFromOtherSpace() && f.media.frontWorkspaceId() == f.personal;

        // 3. Essential started in Work loses its funnel cleanly when Work is turned Sandboxed or deleted.
        f.media.clearMediaStateForTesting();
        f.goTo(work);
        f.tabs.activateTab(ess);
        f.play(ess, QStringLiteral("Work Essential"));
        f.goTo(f.personal);
        bool const beforeSandbox = f.media.frontFromOtherSpace() && f.media.frontWorkspaceId() == work;
        f.cfg.setSpaceLoginsMode(work, QStringLiteral("sandboxed"));
        bool const afterSandbox = !f.media.frontFromOtherSpace() && f.media.frontWorkspaceId().isEmpty();
        f.cfg.setSpaceLoginsMode(work, QStringLiteral("shared"));
        bool const afterUnSandbox = f.media.frontFromOtherSpace() && f.media.frontWorkspaceId() == work;
        f.tabs.deleteWorkspace(work);
        bool const afterDelete = !f.media.frontFromOtherSpace() && f.media.frontWorkspaceId().isEmpty();

        // 4. Playing normal tab promoted to Essential keeps its origin Space.
        f.media.clearMediaStateForTesting();
        f.goTo(f.personal);
        int const promo = f.tabIn(f.personal, QStringLiteral("https://www.youtube.com/watch?v=promo000001"));
        f.tabs.activateTab(promo);
        f.play(promo, QStringLiteral("Promoted"));
        f.tabs.setTabEssential(promo, true);
        f.goTo(f.test);
        bool const promoKeepsPersonal = f.shows(promo) && f.media.frontIsEssential()
            && f.media.frontFromOtherSpace() && f.media.frontWorkspaceId() == f.personal;

        // 5. Normal, Pinned, and folder tabs from Test viewed from Personal (playing & PiP) keep Test.
        auto checkKind = [&](int tabId) {
            f.media.clearMediaStateForTesting();
            f.tabs.setTabLoaded(tabId, true);
            f.goTo(f.test);
            f.tabs.activateTab(tabId);
            f.play(tabId, QStringLiteral("Kind"));
            f.goTo(f.personal);
            bool const okPlay = f.media.frontFromOtherSpace() && f.media.frontWorkspaceId() == f.test;
            bool const ent = f.media.enterPip(tabId);
            bool const okPip = ent && f.media.frontIsInPip() && f.media.frontFromOtherSpace()
                && f.media.frontWorkspaceId() == f.test;
            f.media.exitPip(false);
            return okPlay && okPip;
        };
        int const normalT = f.tabIn(f.test, QStringLiteral("https://www.youtube.com/watch?v=norm0000001"));
        int const pinnedT = f.tabIn(f.test, QStringLiteral("https://www.youtube.com/watch?v=pin00000001"));
        f.tabs.setTabPinned(pinnedT, true);
        f.goTo(f.test);
        QString const folderId = f.tabs.createGroup(QStringLiteral("Watch"), false, QColor(QStringLiteral("#9ECE6A")));
        int const folderT = f.tabIn(f.test, QStringLiteral("https://www.youtube.com/watch?v=fold0000001"));
        f.tabs.setTabGroup(folderT, folderId);
        bool const kindsOk = checkKind(normalT) && checkKind(pinnedT) && checkKind(folderT);

        check(essPipPersonal && essPausedPipKeepsPersonal && essResumedKeepsPersonal && essMovedToTest
                && asyncOriginOk && beforeSandbox && afterSandbox && afterUnSandbox && afterDelete
                && promoKeepsPersonal && kindsOk,
            QStringLiteral("RAV-62 (h): Essential origin Space (PiP/pause/resume/move/async/sandbox/delete/promote) & tab kinds "
                           "(pip=%1 pPip=%2 res=%3 move=%4 async=%5 sb=%6/%7/%8 del=%9 promo=%10 kinds=%11)")
                .arg(essPipPersonal).arg(essPausedPipKeepsPersonal).arg(essResumedKeepsPersonal).arg(essMovedToTest)
                .arg(asyncOriginOk).arg(beforeSandbox).arg(afterSandbox).arg(afterUnSandbox).arg(afterDelete)
                .arg(promoKeepsPersonal).arg(kindsOk)
                .toUtf8().constData());
    }
}

void test_media_controller_rav62_player_rules()
{
    // S1: Zen-style stack — play A 15 s, pause A; open B, play B 15 s, pause B (and repeat 3x); switch to plain tab.
    {
        Rav62Fixture f;
        f.cfg.setMediaAutoPip(false);
        int const tabA = f.tabIn(f.personal, QStringLiteral("https://video.example/a"));
        int const tabB = f.tabIn(f.personal, QStringLiteral("https://video.example/b"));
        f.playThenPause(tabA, QStringLiteral("Video A"), 15'000);

        f.tabs.activateTab(tabB);
        f.play(tabB, QStringLiteral("Video B"));
        f.advanceAndTick(15'000);
        // With hide_when_watching=true, the whole stack is hidden while B plays on screen.
        bool const hiddenWhileWatchingB = f.media.visibleTabIds().isEmpty();
        // Leaving B while B still plays reveals B in front and paused A behind.
        bool const bInFrontOnHomePlaying = f.homeShowsPair(tabB, tabA);
        // With hide_when_watching=false, B is in front and paused A stays behind it on B's tab too.
        f.tabs.activateTab(tabB);
        f.cfg.setMediaHideWhenWatching(false);
        bool const bInFrontOfAWhileWatching = f.media.visibleTabIds() == (QVector<int> { tabB, tabA });

        // With hide_when_watching=true, pausing B on its tab keeps the whole stack hidden across 3x play/pause.
        f.cfg.setMediaHideWhenWatching(true);
        f.pauseInPage(tabB, QStringLiteral("Video B"));
        f.afterHold();
        f.advanceAndTick(5'000);
        bool hiddenAcross3x = f.media.visibleTabIds().isEmpty();

        for (int i = 0; i < 3; ++i) {
            f.play(tabB, QStringLiteral("Video B"));
            f.pauseInPage(tabB, QStringLiteral("Video B"));
            f.afterHold();
            hiddenAcross3x = hiddenAcross3x && f.media.visibleTabIds().isEmpty();
        }
        bool const bThenAOnHome = f.homeShowsPair(tabB, tabA);

        // Under "Hide them", paused-and-left A and B are both hidden.
        f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
        bool const bothHidden = f.media.visibleTabIds().isEmpty();
        check(hiddenWhileWatchingB && bInFrontOnHomePlaying && bInFrontOfAWhileWatching
                && hiddenAcross3x && bThenAOnHome && bothHidden,
            QStringLiteral("RAV-62 S1: hide stack while watching B, stack B,A after leaving (hidB=%1 hPlay=%2 watchOff=%3 3x=%4 home=%5 hide=%6)")
                .arg(hiddenWhileWatchingB).arg(bInFrontOnHomePlaying).arg(bInFrontOfAWhileWatching)
                .arg(hiddenAcross3x).arg(bThenAOnHome).arg(bothHidden)
                .toUtf8().constData());
    }

    // S2: B's first seconds (0.5 s, 3 s, 12 s) + pause at 3 s + 2 s ding keeps A (both test state and probe transport).
    {
        Rav62Fixture f;
        f.cfg.setMediaHideWhenWatching(false);
        int const tabA = f.tabIn(f.personal, QStringLiteral("https://video.example/s2-a"));
        int const tabB = f.tabIn(f.personal, QStringLiteral("https://video.example/s2-b"));
        f.pauseInPage(tabA, QStringLiteral("A"));
        f.tabs.activateTab(tabB);
        f.media.setMediaStateForTesting(tabB, {
            { QStringLiteral("title"), QStringLiteral("B") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("durationSec"), 600.0 },
        });
        f.advanceAndTick(500);
        bool const onlyAAt05 = f.media.visibleTabIds() == (QVector<int> { tabA });
        f.advanceAndTick(2500);
        bool const onlyAAt3 = f.media.visibleTabIds() == (QVector<int> { tabA });
        f.advanceAndTick(9000);
        bool const bInFrontAt12 = f.media.visibleTabIds() == (QVector<int> { tabB, tabA });

        // Pause B at 3 s with hide_when_watching=true: whole stack stays hidden on B's tab;
        // B qualifies on user pause and joins in front of A on leaving.
        Rav62Fixture f2;
        int const a2 = f2.tabIn(f2.personal, QStringLiteral("https://video.example/s2-a2"));
        int const b2 = f2.tabIn(f2.personal, QStringLiteral("https://video.example/s2-b2"));
        f2.pauseInPage(a2, QStringLiteral("A2"));
        f2.tabs.activateTab(b2);
        f2.media.setMediaStateForTesting(b2, {
            { QStringLiteral("title"), QStringLiteral("B2") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("durationSec"), 600.0 },
        });
        f2.media.advanceClockForTesting(3000);
        f2.media.setMediaStateForTesting(b2, {
            { QStringLiteral("title"), QStringLiteral("B2") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("durationSec"), 600.0 },
            { QStringLiteral("userPaused"), true },
        });
        f2.afterHold();
        bool const onlyA2OnPauseAt3s = f2.media.visibleTabIds().isEmpty();
        f2.tabs.activateTab(f2.home);
        bool const b2ThenA2AfterLeave = f2.media.visibleTabIds() == (QVector<int> { b2, a2 });

        // Real probe transport: 2 s sound on screen doesn't hide A (even with hide_when_watching=true);
        // 600 s realB stacks in front of a3 after 10 s with hide_when_watching=false.
        Rav62Fixture f3;
        f3.cfg.setMediaHideWhenWatching(true);
        f3.media.setPollTreatsTabsAsLiveForTesting(true);
        QVector<ProbeReq> probes;
        captureProbes(f3.media, probes);
        int const a3 = f3.tabIn(f3.personal, QStringLiteral("https://video.example/s2-a3"));
        int const ding = f3.tabIn(f3.personal, QStringLiteral("https://video.example/s2-ding"));
        f3.pauseInPage(a3, QStringLiteral("A3"));
        f3.tabs.activateTab(ding);
        f3.media.simulateAudioPlayStateForTesting(ding, true);
        drainProbes(probes, [&](quint64 seq) {
            return playerProbeJson(seq, true, false, 1.0, 0.2, 2.0, QStringLiteral("Ding"));
        });
        bool const dingKeepsA = f3.media.visibleTabIds() == (QVector<int> { a3 });
        f3.media.simulateAudioPlayStateForTesting(ding, false);
        f3.cfg.setMediaHideWhenWatching(false);
        int const realB = f3.tabIn(f3.personal, QStringLiteral("https://video.example/s2-realb"));
        f3.tabs.activateTab(realB);
        f3.media.simulateAudioPlayStateForTesting(realB, true);
        bool const waitsForProbe = f3.media.visibleTabIds() == (QVector<int> { a3 });
        while (!probes.isEmpty()) {
            auto p = probes.takeFirst();
            if (p.tabId == ding)
                p.cb(playerProbeJson(p.seq, false, false, 1.0, 2.0, 2.0, QStringLiteral("Ding"), false, true));
            else
                p.cb(playerProbeJson(p.seq, true, false, 1.0, 0.5, 600.0, QStringLiteral("Real B")));
        }
        bool const waitsFor10s = f3.media.visibleTabIds() == (QVector<int> { a3 });
        f3.advanceAndTick(10'500);
        bool const realBStacksInFront = f3.media.visibleTabIds() == (QVector<int> { realB, a3 });

        check(onlyAAt05 && onlyAAt3 && bInFrontAt12 && onlyA2OnPauseAt3s && b2ThenA2AfterLeave
                && dingKeepsA && waitsForProbe && waitsFor10s && realBStacksInFront,
            QStringLiteral("RAV-62 S2: B qualifies at 10s (or user pause) and stacks in front of A; 2s ding keeps A "
                           "(05=%1 3=%2 12=%3 p3=%4 leave=%5 ding=%6 wait=%7 w10=%8 probe=%9)")
                .arg(onlyAAt05).arg(onlyAAt3).arg(bInFrontAt12).arg(onlyA2OnPauseAt3s).arg(b2ThenA2AfterLeave)
                .arg(dingKeepsA).arg(waitsForProbe).arg(waitsFor10s).arg(realBStacksInFront).toUtf8().constData());
    }

    // S3: Leave paused, nothing new — both media.left_paused = "show" (default) and "hide" (Q1).
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s3-a"));
        f.tabs.activateTab(a);
        f.play(a, QStringLiteral("A"));
        f.pauseInPage(a, QStringLiteral("A"));
        f.afterHold();
        f.tabs.activateTab(f.home);
        bool const defaultShows = f.cfg.mediaLeftPaused() == QStringLiteral("show") && f.shows(a);
        f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
        bool const liveHides = !f.shows(a);
        f.cfg.setMediaLeftPaused(QStringLiteral("show"));
        bool const liveRestores = f.shows(a);

        // Fresh start under "hide": leaving a paused tab shows no card; pausing from card keeps it.
        Rav62Fixture fHide;
        fHide.cfg.setMediaLeftPaused(QStringLiteral("hide"));
        int const hA = fHide.tabIn(fHide.personal, QStringLiteral("https://video.example/s3-ha"));
        fHide.tabs.activateTab(hA);
        fHide.play(hA, QStringLiteral("HA"));
        fHide.pauseInPage(hA, QStringLiteral("HA"));
        fHide.afterHold();
        fHide.tabs.activateTab(fHide.home);
        bool const hiddenWhenLeftPaused = !fHide.shows(hA) && fHide.media.visibleTabIds().isEmpty();

        // Pause from the sidebar card while playing out of sight: stays visible under "hide".
        fHide.tabs.activateTab(hA);
        fHide.play(hA, QStringLiteral("HA"));
        fHide.tabs.activateTab(fHide.home);
        fHide.media.togglePlayPauseItem(hA);
        fHide.afterHold();
        bool const cardPauseKeepsUnderHide = fHide.shows(hA);
        // Visiting the tab and leaving it paused hides it again.
        fHide.tabs.activateTab(hA);
        fHide.tabs.activateTab(fHide.home);
        bool const revisitLeaveHides = !fHide.shows(hA);

        check(defaultShows && liveHides && liveRestores && hiddenWhenLeftPaused && cardPauseKeepsUnderHide && revisitLeaveHides,
            QStringLiteral("RAV-62 S3: left_paused show/hide live toggle, left-paused hidden, card-pause kept "
                           "(def=%1 lh=%2 lr=%3 hid=%4 card=%5 rev=%6)")
                .arg(defaultShows).arg(liveHides).arg(liveRestores).arg(hiddenWhenLeftPaused)
                .arg(cardPauseKeepsUnderHide).arg(revisitLeaveHides).toUtf8().constData());
    }

    // S4: Play from card doesn't put other paused cards away; starting a 3rd video in its page stacks it in front.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s4-a"));
        int const c = f.tabIn(f.personal, QStringLiteral("https://video.example/s4-c"));
        int const d = f.tabIn(f.personal, QStringLiteral("https://video.example/s4-d"));
        f.tabs.activateTab(a);
        f.pauseInPage(a, QStringLiteral("A"));
        f.tabs.activateTab(c);
        f.pauseInPage(c, QStringLiteral("C"));
        f.tabs.activateTab(f.home);
        f.media.togglePlayPauseItem(a);
        bool const cStaysAFront = f.media.visibleTabIds() == (QVector<int> { a, c });
        f.media.togglePlayPauseItem(a);
        f.afterHold();
        f.cfg.setMediaHideWhenWatching(false);
        f.tabs.activateTab(d);
        f.play(d, QStringLiteral("D"));
        bool const dStacksInFront = f.media.visibleTabIds() == (QVector<int> { d, a, c });
        f.pauseInPage(d, QStringLiteral("D"));
        f.afterHold();
        f.tabs.activateTab(f.home);
        bool const allThreeKept = f.media.visibleTabIds() == (QVector<int> { d, a, c });
        f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
        // Card-paused a stays while left-paused c and d hide; revisiting and leaving a hides it too.
        bool const cardKeptOthersHidden = f.media.visibleTabIds() == (QVector<int> { a });
        f.tabs.activateTab(a);
        f.tabs.activateTab(f.home);
        bool const leftHidden = cardKeptOthersHidden && f.media.visibleTabIds().isEmpty();
        check(cStaysAFront && dStacksInFront && allThreeKept && leftHidden,
            QStringLiteral("RAV-62 S4: playing A from card keeps C; starting D stacks D,A,C; Hide them hides left paused (%1,%2,%3,%4)")
                .arg(cStaysAFront).arg(dStacksInFront).arg(allThreeKept).arg(leftHidden).toUtf8().constData());
    }

    // S5: Media keys / MPRIS play doesn't put other paused cards away.
    {
        Rav62Fixture f;
        f.cfg.setMediaMpris(false);
        Ravel::MprisService mpris;
        mpris.setConfigForTesting(&f.cfg);
        mpris.setMediaController(&f.media);
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s5-a"));
        int const c = f.tabIn(f.personal, QStringLiteral("https://video.example/s5-c"));
        f.pauseInPage(c, QStringLiteral("C"));
        f.pauseInPage(a, QStringLiteral("A"));
        bool const pickedA = mpris.controlledTabId() == a;
        mpris.handlePlay();
        bool const cStaysAFront = f.media.isTabPlaying(a) && f.media.visibleTabIds() == (QVector<int> { a, c });
        check(pickedA && cStaysAFront,
            "RAV-62 S5: MPRIS play keeps other paused cards and puts resumed card in front");
    }

    // S6: Music playing elsewhere stays when video V starts and pauses on screen.
    {
        Rav62Fixture f;
        int const m = f.tabIn(f.test, QStringLiteral("https://music.example/s6-m"));
        int const v = f.tabIn(f.personal, QStringLiteral("https://video.example/s6-v"));
        f.play(m, QStringLiteral("Music"));
        f.tabs.activateTab(v);
        f.play(v, QStringLiteral("Video"));
        bool const onlyMusicWhilePlaying = f.media.visibleTabIds() == (QVector<int> { m }) && !f.shows(v);
        f.pauseInPage(v, QStringLiteral("Video"));
        f.afterHold();
        bool const onlyMusicAfterPause = f.media.visibleTabIds() == (QVector<int> { m }) && !f.shows(v);
        check(onlyMusicWhilePlaying && onlyMusicAfterPause,
            "RAV-62 S6: music playing elsewhere stays while on-screen video starts and pauses");
    }

    // S7: Short ding (2 s) or muted autoplay in another tab keeps paused A.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s7-a"));
        int const ding = f.tabIn(f.personal, QStringLiteral("https://video.example/s7-ding"));
        int const muted = f.tabIn(f.personal, QStringLiteral("https://video.example/s7-muted"));
        f.pauseInPage(a, QStringLiteral("A"));
        f.media.setMediaStateForTesting(ding, {
            { QStringLiteral("title"), QStringLiteral("Ding") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), false },
            { QStringLiteral("durationSec"), 2.0 },
        });
        f.advanceAndTick(2'000);
        bool const afterDing = f.shows(a);
        // The 2 s ding finishes before the muted autoplay starts.
        f.media.setMediaStateForTesting(ding, {
            { QStringLiteral("title"), QStringLiteral("Ding") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("ended"), true },
            { QStringLiteral("hasVideo"), false },
            { QStringLiteral("durationSec"), 2.0 },
        });
        f.media.setMediaStateForTesting(muted, {
            { QStringLiteral("title"), QStringLiteral("Muted") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("isMuted"), true },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("durationSec"), 600.0 },
        });
        f.advanceAndTick(30'000);
        check(afterDing && f.shows(a),
            "RAV-62 S7: short ding and muted autoplay in another tab keep paused A");
    }

    // S8: Background playlist seek (< 300 ms) and end+next-item (< 2.5 s) keep paused A and keep M in place.
    {
        Rav62Fixture f;
        f.cfg.setMediaAutoPip(false);
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s8-a"));
        int const m = f.tabIn(f.personal, QStringLiteral("https://music.example/watch?v=playlist111"));
        int const n = f.tabIn(f.personal, QStringLiteral("https://music.example/watch?v=otherplay11"));
        f.play(m, QStringLiteral("Mix 1"));
        f.play(n, QStringLiteral("Other playing"));
        f.pauseInPage(a, QStringLiteral("A"));
        QVector<int> const orderBefore = f.media.visibleTabIds();

        // Short pause (< 300 ms) on M
        f.pauseInPage(m, QStringLiteral("Mix 1"));
        f.advanceAndTick(200);
        f.play(m, QStringLiteral("Mix 1"));
        bool const afterShortPause = f.shows(a) && f.media.visibleTabIds() == orderBefore;

        // Ended + next item + URL change within 1.5 s (< 2.5 s end grace)
        f.media.setMediaStateForTesting(m, {
            { QStringLiteral("title"), QStringLiteral("Mix 1") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), false },
            { QStringLiteral("ended"), true },
            { QStringLiteral("durationSec"), 180.0 },
            { QStringLiteral("playedMs"), 15'000 },
        });
        f.advanceAndTick(1500);
        f.tabs.setTabUrlForTesting(m, QStringLiteral("https://music.example/watch?v=playlist222"));
        f.media.setMediaStateForTesting(m, {
            { QStringLiteral("title"), QStringLiteral("Mix 2") },
            { QStringLiteral("isPlaying"), true },
            { QStringLiteral("isAudible"), true },
            { QStringLiteral("hasVideo"), false },
            { QStringLiteral("ended"), false },
            { QStringLiteral("durationSec"), 180.0 },
            { QStringLiteral("playedMs"), 15'000 },
        });
        bool const afterTrackChange = f.shows(a) && f.media.visibleTabIds() == orderBefore;
        check(afterShortPause && afterTrackChange,
            QStringLiteral("RAV-62 S8: background seek and end+next within 2.5s keep paused A and keep M's order (short=%1 next=%2)")
                .arg(afterShortPause).arg(afterTrackChange).toUtf8().constData());
    }

    // S9: PiP paused card survives B starting; closing PiP without going back keeps card; going to tab hides it.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.test, QStringLiteral("https://video.example/s9-a"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://video.example/s9-b"));
        f.play(a, QStringLiteral("PiP A"));
        f.pauseInPage(a, QStringLiteral("PiP A"));
        f.afterHold();
        f.goTo(f.personal);
        bool const entered = f.media.enterPip(a);
        f.tabs.activateTab(b);
        f.play(b, QStringLiteral("B"));
        f.advanceAndTick(15'000);
        bool const pipKeptWithFunnelInfo = entered && f.shows(a) && f.media.frontIsInPip() && f.media.frontFromOtherSpace();
        f.media.dismissPipManually();
        bool const keptAfterClose = f.shows(a) && !f.media.pipActive();
        f.tabs.switchWorkspace(f.test);
        f.tabs.activateTab(a);
        bool const hiddenOnTab = !f.shows(a);
        check(pipKeptWithFunnelInfo && keptAfterClose && hiddenOnTab,
            QStringLiteral("RAV-62 S9: paused PiP card survives B, stays after PiP close without return, hides on tab (pip=%1 close=%2 tab=%3)")
                .arg(pipKeptWithFunnelInfo).arg(keptAfterClose).arg(hiddenOnTab).toUtf8().constData());
    }

    // S10: Other Space, "Paused media: stays" — starting B in Space 1 leaves C in Space 2.
    {
        Rav62Fixture f;
        f.cfg.setMediaPausedElsewhere(QStringLiteral("stay"));
        int const c = f.tabIn(f.test, QStringLiteral("https://video.example/s10-c"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://video.example/s10-b"));
        f.pauseInPage(c, QStringLiteral("C"));
        f.goTo(f.personal);
        f.tabs.activateTab(b);
        f.play(b, QStringLiteral("B"));
        f.advanceAndTick(15'000);
        f.goTo(f.test);
        check(f.shows(c),
            "RAV-62 S10: with paused_elsewhere=stay, starting B in Space 1 leaves C paused in Space 2");
    }

    // S11: Other Space, "Paused media: follows me" (Q2) — starting B in Space 1 keeps C in Space 2 behind it; Sandboxed never leaks.
    {
        Rav62Fixture f;
        f.cfg.setMediaHideWhenWatching(false);
        f.cfg.setMediaPausedElsewhere(QStringLiteral("follow"));
        int const c = f.tabIn(f.test, QStringLiteral("https://video.example/s11-c"));
        int const sand = f.tabIn(f.sandboxed, QStringLiteral("https://video.example/s11-sand"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://video.example/s11-b"));
        f.pauseInPage(c, QStringLiteral("C"));
        f.pauseInPage(sand, QStringLiteral("Sand"));
        f.goTo(f.personal);
        f.tabs.activateTab(b);
        f.play(b, QStringLiteral("B"));
        f.advanceAndTick(15'000);
        bool const stackedInSpace1 = f.media.visibleTabIds() == (QVector<int> { b, c })
            && !f.shows(sand) && f.media.mprisTabId() != sand;
        f.goTo(f.test);
        bool const stackedInSpace2 = f.media.visibleTabIds() == (QVector<int> { b, c });
        f.goTo(f.sandboxed);
        bool const sandOnlyInOwnSpace = f.shows(sand) && f.media.mprisTabId() != sand;
        check(stackedInSpace1 && stackedInSpace2 && sandOnlyInOwnSpace,
            QStringLiteral("RAV-62 S11: with paused_elsewhere=follow, B keeps C stacked behind it and Sandboxed never leaks (%1,%2,%3)")
                .arg(stackedInSpace1).arg(stackedInSpace2).arg(sandOnlyInOwnSpace).toUtf8().constData());
    }

    // S12: Playing elsewhere, all 3 settings — Space 1 play/pause never changes V.
    for (QString const& mode : { QStringLiteral("follow"), QStringLiteral("stay"), QStringLiteral("pause") }) {
        Rav62Fixture f;
        f.cfg.setMediaPlayingElsewhere(mode);
        f.cfg.setMediaPausedElsewhere(QStringLiteral("stay"));
        int const v = f.tabIn(f.test, QStringLiteral("https://video.example/s12-v"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://video.example/s12-b"));
        f.goTo(f.test);
        f.play(v, QStringLiteral("V"));
        f.goTo(f.personal);
        bool const beforeOk = mode == QStringLiteral("follow")
            ? (f.shows(v) && f.media.frontFromOtherSpace() && f.media.isTabPlaying(v))
            : (mode == QStringLiteral("stay")
                ? (!f.shows(v) && f.media.isTabPlaying(v))
                : (!f.shows(v) && !f.media.isTabPlaying(v)));
        f.tabs.activateTab(b);
        f.play(b, QStringLiteral("B"));
        f.advanceAndTick(15'000);
        bool const duringOk = mode == QStringLiteral("follow")
            ? (f.shows(v) && f.media.isTabPlaying(v))
            : (mode == QStringLiteral("stay")
                ? (!f.shows(v) && f.media.isTabPlaying(v))
                : (!f.shows(v) && !f.media.isTabPlaying(v)));
        f.pauseInPage(b, QStringLiteral("B"));
        f.afterHold();
        bool const afterOk = mode == QStringLiteral("follow")
            ? (f.shows(v) && f.media.isTabPlaying(v))
            : (mode == QStringLiteral("stay")
                ? (!f.shows(v) && f.media.isTabPlaying(v))
                : (!f.shows(v) && !f.media.isTabPlaying(v)));
        check(beforeOk && duringOk && afterOk,
            QStringLiteral("RAV-62 S12: playing_elsewhere=%1 unaffected by play/pause on Space 1 screen").arg(mode).toUtf8().constData());
    }

    // S13: Sleep — paused card survives freeze/unload and wakes on Play; dismissed tab frozen/unloaded never shows.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s13-a"));
        int const dismissedTab = f.tabIn(f.personal, QStringLiteral("https://video.example/s13-d"));
        f.pauseInPage(dismissedTab, QStringLiteral("Dismissed"));
        f.media.dismissItem(dismissedTab);
        f.play(a, QStringLiteral("A"));
        f.pauseInPage(a, QStringLiteral("A"));
        f.afterHold();
        f.tabs.setTabLifecycleState(a, Ravel::LifecycleState::Frozen);
        bool const frozenShown = f.shows(a) && f.media.frontState() == static_cast<int>(Ravel::MediaController::ItemState::Asleep);
        Ravel::DiscardSnapshot snapA;
        snapA.url = QStringLiteral("https://video.example/s13-a");
        snapA.valid = true;
        Ravel::CapturedMedia cm;
        cm.tag = QStringLiteral("video");
        cm.currentTime = 42.0;
        cm.duration = 600.0;
        snapA.media.append(cm);
        bool const unloadedA = f.tabs.discardTabWithSnapshot(a, snapA);
        bool const unloadedShown = unloadedA && f.shows(a) && f.media.frontState() == static_cast<int>(Ravel::MediaController::ItemState::Asleep);
        f.media.togglePlayPauseItem(a);
        bool const wokeA = f.media.isTabPlaying(a);

        f.tabs.setTabLifecycleState(dismissedTab, Ravel::LifecycleState::Frozen);
        bool const dismissedStillHiddenFrozen = !f.shows(dismissedTab);
        Ravel::DiscardSnapshot snapD;
        snapD.url = QStringLiteral("https://video.example/s13-d");
        snapD.valid = true;
        snapD.media.append(cm);
        f.tabs.discardTabWithSnapshot(dismissedTab, snapD);
        bool const dismissedStillHiddenUnloaded = !f.shows(dismissedTab);
        check(frozenShown && unloadedShown && wokeA && dismissedStillHiddenFrozen && dismissedStillHiddenUnloaded,
            "RAV-62 S13: sleep keeps paused card and Play wakes it; dismissed tab never returns on freeze/unload");
    }

    // S14: Close front card tab -> gone at once, next card moves to front.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s14-a"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://video.example/s14-b"));
        f.play(a, QStringLiteral("A"));
        f.play(b, QStringLiteral("B"));
        bool const bFront = f.media.visibleTabIds() == (QVector<int> { b, a });
        f.tabs.closeTab(b);
        check(bFront && f.media.visibleTabIds() == (QVector<int> { a }),
            "RAV-62 S14: closing the front card's tab removes it at once and promotes the next card");
    }

    // S15: Ended — stays up to 2.5 s, gone after 2.5 s; autoplay-next within 2.5 s keeps same card with no gap.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s15-a"));
        f.play(a, QStringLiteral("A"));
        f.media.setMediaStateForTesting(a, {
            { QStringLiteral("title"), QStringLiteral("A") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("ended"), true },
            { QStringLiteral("durationSec"), 600.0 },
            { QStringLiteral("playedMs"), 15'000 },
        });
        f.advanceAndTick(1500);
        bool const shownDuringGrace = f.shows(a) && f.media.frontState() == static_cast<int>(Ravel::MediaController::ItemState::Paused);
        f.advanceAndTick(1200);
        bool const goneAfterGrace = !f.shows(a);

        // Autoplay-next within 2.5 s keeps same card with no gap.
        int const b = f.tabIn(f.test, QStringLiteral("https://video.example/s15-b"));
        f.cfg.setMediaPausedElsewhere(QStringLiteral("stay"));
        f.play(b, QStringLiteral("Ep 1"));
        f.media.setMediaStateForTesting(b, {
            { QStringLiteral("title"), QStringLiteral("Ep 1") },
            { QStringLiteral("isPlaying"), false },
            { QStringLiteral("isAudible"), false },
            { QStringLiteral("hasVideo"), true },
            { QStringLiteral("ended"), true },
            { QStringLiteral("durationSec"), 600.0 },
            { QStringLiteral("playedMs"), 15'000 },
        });
        f.advanceAndTick(1000);
        bool const noGapInOtherSpace = f.shows(b);
        f.play(b, QStringLiteral("Ep 2"));
        f.advanceAndTick(3000);
        bool const keptPlayingAfterAutoplay = f.shows(b) && f.media.isTabPlaying(b);
        check(shownDuringGrace && goneAfterGrace && noGapInOtherSpace && keptPlayingAfterAutoplay,
            QStringLiteral("RAV-62 S15: ended card stays 2.5s then clears; autoplay-next keeps same card (grace=%1 gone=%2 gap=%3 next=%4)")
                .arg(shownDuringGrace).arg(goneAfterGrace).arg(noGapInOtherSpace).arg(keptPlayingAfterAutoplay).toUtf8().constData());
    }

    // S19: Order — two playing (newest start first), two paused (latest pause first even if earlier start), 200 ms hold keeps front.
    {
        Rav62Fixture f;
        int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/s19-a"));
        int const b = f.tabIn(f.personal, QStringLiteral("https://video.example/s19-b"));
        f.play(a, QStringLiteral("A"));
        f.play(b, QStringLiteral("B"));
        bool const playingOrder = f.media.visibleTabIds() == (QVector<int> { b, a });
        f.pauseInPage(b, QStringLiteral("B"));
        f.advanceAndTick(200);
        bool const holdKeepsB = f.media.visibleTabIds() == (QVector<int> { b, a });
        f.afterHold();
        f.pauseInPage(a, QStringLiteral("A"));
        f.afterHold();
        bool const pausedLatestFirst = f.media.visibleTabIds() == (QVector<int> { a, b });
        check(playingOrder && holdKeepsB && pausedLatestFirst,
            QStringLiteral("RAV-62 S19: order playing newest-start, 200ms hold keeps front, paused latest-pause first (play=%1 hold=%2 pause=%3)")
                .arg(playingOrder).arg(holdKeepsB).arg(pausedLatestFirst).toUtf8().constData());
    }

    // S20: Async in-page pause + tab/Space switch races, stale in-flight probe, and unrelated dataChanged
    // under Erik's exact Settings > Media (Hide while watching: off, Playing: Follows me, Paused: Stays,
    // Paused videos you switch away from: Hide them, Keep paused: Until dismissed).
    {
        auto runAsyncRace = [&](bool autoPip, bool probeBeforeAudioOff, bool withPreSwitchInFlight) {
            Rav62Fixture f;
            f.cfg.setMediaHideWhenWatching(false);
            f.cfg.setMediaPlayingElsewhere(QStringLiteral("follow"));
            f.cfg.setMediaPausedElsewhere(QStringLiteral("stay"));
            f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            f.cfg.setMediaKeepPaused(QStringLiteral("dismissed"));
            f.cfg.setMediaAutoPip(autoPip);
            f.media.setPollTreatsTabsAsLiveForTesting(true);
            QVector<ProbeReq> probes;
            captureProbes(f.media, probes);
            auto drain = [&](bool playing, bool userPaused) {
                drainProbes(probes, [&](quint64 seq) {
                    return playerProbeJson(seq, playing, false, 1.0, 20.0, 600.0, QStringLiteral("AsyncVid"), userPaused);
                });
            };

            int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/s20-tab"));
            f.tabs.activateTab(vid);
            f.media.simulateAudioPlayStateForTesting(vid, true);
            drain(true, false);
            f.advanceAndTick(15'000);

            ProbeReq preSwitch;
            if (withPreSwitchInFlight) {
                f.media.probeTabNow(vid);
                if (!probes.isEmpty())
                    preSwitch = probes.takeFirst();
            }

            if (probeBeforeAudioOff) {
                f.tabs.activateTab(f.home);
                if (withPreSwitchInFlight && preSwitch.cb)
                    preSwitch.cb(playerProbeJson(preSwitch.seq, true, false, 1.0, 20.0, 600.0, QStringLiteral("AsyncVid"), false));
                drain(false, true);
                f.media.simulateAudioPlayStateForTesting(vid, false);
            } else {
                f.media.simulateAudioPlayStateForTesting(vid, false);
                f.tabs.activateTab(f.home);
                if (withPreSwitchInFlight && preSwitch.cb)
                    preSwitch.cb(playerProbeJson(preSwitch.seq, true, false, 1.0, 20.0, 600.0, QStringLiteral("AsyncVid"), false));
                drain(false, true);
            }
            // Drain any follow-up probe requested by the audio-off / switch transition.
            drain(false, true);
            f.afterHold();
            return !f.shows(vid) && f.media.visibleTabIds().isEmpty() && !f.media.pipActive();
        };

        bool const okA_pip = runAsyncRace(true, false, false);
        bool const okB_pip = runAsyncRace(true, true, false);
        bool const okA_nopip = runAsyncRace(false, false, false);
        bool const okB_nopip = runAsyncRace(false, true, false);
        bool const okPre_pip = runAsyncRace(true, false, true);
        bool const okPre_nopip = runAsyncRace(false, true, true);
        check(okA_pip && okB_pip && okA_nopip && okB_nopip && okPre_pip && okPre_nopip,
            QStringLiteral("RAV-62 S20a: async in-page pause + tab switch hides card under left_paused=hide "
                           "(Apip=%1 Bpip=%2 Anp=%3 Bnp=%4 Ppip=%5 Pnp=%6)")
                .arg(okA_pip).arg(okB_pip).arg(okA_nopip).arg(okB_nopip).arg(okPre_pip).arg(okPre_nopip)
                .toUtf8().constData());

        // Async in-page pause + Space switch (both to a Space with an awake tab and to an empty Space / Start Page).
        auto runAsyncSpaceRace = [&](bool emptyTargetSpace) {
            Rav62Fixture f;
            f.cfg.setMediaHideWhenWatching(false);
            f.cfg.setMediaPlayingElsewhere(QStringLiteral("follow"));
            f.cfg.setMediaPausedElsewhere(QStringLiteral("follow"));
            f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            f.cfg.setMediaKeepPaused(QStringLiteral("dismissed"));
            f.cfg.setMediaAutoPip(false);
            f.media.setPollTreatsTabsAsLiveForTesting(true);
            QVector<ProbeReq> probes;
            captureProbes(f.media, probes);
            auto drain = [&](bool playing, bool userPaused) {
                drainProbes(probes, [&](quint64 seq) {
                    return playerProbeJson(seq, playing, false, 1.0, 20.0, 600.0, QStringLiteral("SpaceVid"), userPaused);
                });
            };
            QString targetWs = f.test;
            if (emptyTargetSpace)
                targetWs = f.tabs.createWorkspace(QStringLiteral("Empty"), QString(), QColor(QStringLiteral("#7DCFFF")));

            int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/s20-space"));
            f.tabs.activateTab(vid);
            f.media.simulateAudioPlayStateForTesting(vid, true);
            drain(true, false);
            f.advanceAndTick(15'000);

            f.media.simulateAudioPlayStateForTesting(vid, false);
            f.tabs.switchWorkspace(targetWs);
            drain(false, true);
            f.afterHold();
            bool const hiddenInOther = !f.shows(vid) && f.media.visibleTabIds().isEmpty();
            f.goTo(f.personal);
            bool const hiddenBackHome = !f.shows(vid) && f.media.visibleTabIds().isEmpty();
            return hiddenInOther && hiddenBackHome;
        };
        bool const okSpaceAwake = runAsyncSpaceRace(false);
        bool const okSpaceEmpty = runAsyncSpaceRace(true);
        check(okSpaceAwake && okSpaceEmpty,
            QStringLiteral("RAV-62 S20b: async in-page pause + Space switch hides card in both Spaces (awake=%1 empty=%2)")
                .arg(okSpaceAwake).arg(okSpaceEmpty).toUtf8().constData());

        // Stale in-flight probe returning playing=true after card pause on-tab + tab switch.
        {
            Rav62Fixture f;
            f.cfg.setMediaHideWhenWatching(false);
            f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            f.cfg.setMediaAutoPip(false);
            f.media.setPollTreatsTabsAsLiveForTesting(true);
            QVector<ProbeReq> probes;
            captureProbes(f.media, probes);
            int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/s20-stale"));
            f.tabs.activateTab(vid);
            f.media.simulateAudioPlayStateForTesting(vid, true);
            drainProbes(probes, [&](quint64 seq) {
                return playerProbeJson(seq, true, false, 1.0, 20.0, 600.0, QStringLiteral("StaleVid"), false);
            });
            f.advanceAndTick(15'000);
            // Start an in-flight probe while playing, then pause on-tab and leave.
            f.media.probeTabNow(vid);
            ProbeReq stale = probes.takeFirst();
            f.media.pause();
            f.afterHold();
            f.tabs.activateTab(f.home);
            bool const hiddenBeforeStale = !f.shows(vid);
            // Deliver the stale probe started before pause.
            stale.cb(playerProbeJson(stale.seq, true, false, 1.0, 21.0, 600.0, QStringLiteral("StaleVid"), false));
            drainProbes(probes, [&](quint64 seq) {
                return playerProbeJson(seq, false, false, 1.0, 21.0, 600.0, QStringLiteral("StaleVid"), true);
            });
            f.afterHold();
            bool const hiddenAfterStale = !f.shows(vid) && !f.media.isTabPlaying(vid);
            check(hiddenBeforeStale && hiddenAfterStale,
                QStringLiteral("RAV-62 S20c: stale in-flight playing probe cannot resurrect paused-and-left card (before=%1 after=%2)")
                    .arg(hiddenBeforeStale).arg(hiddenAfterStale).toUtf8().constData());
        }

        // Unrelated TitleRole dataChanged while tab->isAudible lags after pauseOnTab.
        {
            Rav62Fixture f;
            f.cfg.setMediaHideWhenWatching(false);
            f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            f.cfg.setMediaAutoPip(false);
            int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/s20-title"));
            f.tabs.activateTab(vid);
            f.tabs.setTabAudibleForTesting(vid, true);
            f.advanceAndTick(15'000);
            f.media.pause();
            f.afterHold();
            f.tabs.activateTab(f.home);
            bool const hiddenBeforeTitle = !f.shows(vid);
            // Simulate Ladybird sending a title update while TabEntry::isAudible is still true.
            f.tabs.setTabPresentationForTesting(vid, QStringLiteral("Updated Title"), QString());
            f.afterHold();
            bool const hiddenAfterTitle = !f.shows(vid) && !f.media.isTabPlaying(vid);
            check(hiddenBeforeTitle && hiddenAfterTitle,
                QStringLiteral("RAV-62 S20d: unrelated TitleRole update cannot resurrect paused-and-left card (before=%1 after=%2)")
                    .arg(hiddenBeforeTitle).arg(hiddenAfterTitle).toUtf8().constData());
        }

        // Full 2 x 2 x 4 matrix: left_paused x paused_elsewhere x keep_paused, both tab switch and Space switch.
        {
            bool matrixOk = true;
            QString matrixDetail;
            for (QString const& left : { QStringLiteral("hide"), QStringLiteral("show") }) {
                for (QString const& pe : { QStringLiteral("stay"), QStringLiteral("follow") }) {
                    for (QString const& kp : { QStringLiteral("dismissed"), QStringLiteral("1h"), QStringLiteral("1d"), QStringLiteral("off") }) {
                        // Play -> pause -> switch tab (stay in same Space).
                        {
                            Rav62Fixture f;
                            f.cfg.setMediaHideWhenWatching(false);
                            f.cfg.setMediaLeftPaused(left);
                            f.cfg.setMediaPausedElsewhere(pe);
                            f.cfg.setMediaKeepPaused(kp);
                            int const v = f.tabIn(f.personal, QStringLiteral("https://video.example/m-tab"));
                            f.tabs.activateTab(v);
                            f.play(v, QStringLiteral("M"));
                            f.pauseInPage(v, QStringLiteral("M"));
                            f.afterHold();
                            f.tabs.activateTab(f.home);
                            bool const wantTab = (left == QStringLiteral("show")) && (kp != QStringLiteral("off"));
                            bool ok = (f.shows(v) == wantTab);
                            if (wantTab && kp == QStringLiteral("1h")) {
                                f.advanceAndTick(59LL * 60 * 1000);
                                ok = ok && f.shows(v);
                                f.advanceAndTick(2LL * 60 * 1000);
                                ok = ok && !f.shows(v);
                            } else if (wantTab && kp == QStringLiteral("1d")) {
                                f.advanceAndTick(23LL * 60 * 60 * 1000);
                                ok = ok && f.shows(v);
                                f.advanceAndTick(2LL * 60 * 60 * 1000);
                                ok = ok && !f.shows(v);
                            }
                            if (!ok) {
                                matrixOk = false;
                                matrixDetail += QStringLiteral(" tab(%1,%2,%3)").arg(left, pe, kp);
                            }
                        }
                        // Play -> pause -> switch Space, then return to personal home.
                        {
                            Rav62Fixture f;
                            f.cfg.setMediaHideWhenWatching(false);
                            f.cfg.setMediaLeftPaused(left);
                            f.cfg.setMediaPausedElsewhere(pe);
                            f.cfg.setMediaKeepPaused(kp);
                            int const v = f.tabIn(f.personal, QStringLiteral("https://video.example/m-ws"));
                            f.tabs.activateTab(v);
                            f.play(v, QStringLiteral("M"));
                            f.pauseInPage(v, QStringLiteral("M"));
                            f.afterHold();
                            f.goTo(f.test);
                            bool const wantOther = (left == QStringLiteral("show"))
                                && (pe == QStringLiteral("follow"))
                                && (kp != QStringLiteral("off"));
                            bool ok = (f.shows(v) == wantOther);
                            f.goTo(f.personal);
                            bool const wantHome = (left == QStringLiteral("show")) && (kp != QStringLiteral("off"));
                            ok = ok && (f.shows(v) == wantHome);
                            if (!ok) {
                                matrixOk = false;
                                matrixDetail += QStringLiteral(" ws(%1,%2,%3)").arg(left, pe, kp);
                            }
                        }
                    }
                }
            }
            // PiP stays visible under Hide them + Don't keep; card-pause while already away stays under Hide them.
            Rav62Fixture fExc;
            fExc.cfg.setMediaHideWhenWatching(false);
            fExc.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            fExc.cfg.setMediaKeepPaused(QStringLiteral("off"));
            int const pipV = fExc.tabIn(fExc.personal, QStringLiteral("https://video.example/m-pip"));
            fExc.tabs.activateTab(pipV);
            fExc.play(pipV, QStringLiteral("PiP"));
            bool const entered = fExc.media.enterPip(pipV);
            fExc.pauseInPage(pipV, QStringLiteral("PiP"));
            fExc.afterHold();
            fExc.tabs.activateTab(fExc.home);
            bool const pipKept = entered && fExc.shows(pipV);
            fExc.media.exitPip(false);
            int const cardV = fExc.tabIn(fExc.personal, QStringLiteral("https://video.example/m-card"));
            fExc.play(cardV, QStringLiteral("Card"));
            fExc.media.togglePlayPauseItem(cardV);
            fExc.afterHold();
            bool const cardAwayKept = fExc.shows(cardV);
            check(matrixOk && pipKept && cardAwayKept,
                QStringLiteral("RAV-62 S20e: 2x2x4 paused-media matrix + PiP/card-away exceptions (m=%1 pip=%2 card=%3%4)")
                    .arg(matrixOk).arg(pipKept).arg(cardAwayKept).arg(matrixDetail).toUtf8().constData());
        }

        // Stack eligibility matrix.
        {
            Rav62Fixture f;
            f.cfg.setMediaHideWhenWatching(true);
            f.cfg.setMediaPlayingElsewhere(QStringLiteral("follow"));
            f.cfg.setMediaPausedElsewhere(QStringLiteral("follow"));
            f.cfg.setMediaLeftPaused(QStringLiteral("show"));
            f.cfg.setMediaKeepPaused(QStringLiteral("dismissed"));
            int const a = f.tabIn(f.personal, QStringLiteral("https://video.example/st-a"));
            int const b = f.tabIn(f.test, QStringLiteral("https://video.example/st-b"));
            f.play(a, QStringLiteral("A"));
            f.play(b, QStringLiteral("B"));
            bool const twoPlaying = f.media.itemCount() == 2;
            f.tabs.activateTab(a);
            f.pauseInPage(a, QStringLiteral("A"));
            f.afterHold();
            f.tabs.activateTab(f.home);
            bool const onePlayOnePausedShow = f.media.itemCount() == 2;
            f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            bool const onePlayOnePausedHide = f.media.itemCount() == 1 && f.shows(b) && !f.shows(a);
            f.cfg.setMediaLeftPaused(QStringLiteral("show"));
            f.tabs.activateTab(b);
            f.pauseInPage(b, QStringLiteral("B"));
            f.afterHold();
            f.goTo(f.personal);
            bool const twoPausedShow = f.media.itemCount() == 2;
            f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            bool const twoPausedHide = f.media.itemCount() == 0 && !f.media.visibleInTray();
            // PiP paused + 1 playing -> 2 even under hide + off.
            f.cfg.setMediaKeepPaused(QStringLiteral("off"));
            f.play(a, QStringLiteral("A"));
            bool const entered = f.media.enterPip(a);
            f.pauseInPage(a, QStringLiteral("A"));
            f.afterHold();
            f.play(b, QStringLiteral("B"));
            bool const pipAndPlaying = entered && f.media.itemCount() == 2;
            f.media.exitPip(false);
            // Sequential A -> pause -> B -> play B stacks B in front of A under "show", only B under "hide";
            // pausing B and switching to home keeps both under "show" and hides both under "hide".
            Rav62Fixture fSeq;
            fSeq.cfg.setMediaHideWhenWatching(false);
            fSeq.cfg.setMediaLeftPaused(QStringLiteral("show"));
            fSeq.cfg.setMediaKeepPaused(QStringLiteral("dismissed"));
            int const sa = fSeq.tabIn(fSeq.personal, QStringLiteral("https://video.example/seq-a"));
            int const sb = fSeq.tabIn(fSeq.personal, QStringLiteral("https://video.example/seq-b"));
            fSeq.tabs.activateTab(sa);
            fSeq.play(sa, QStringLiteral("SA"));
            fSeq.pauseInPage(sa, QStringLiteral("SA"));
            fSeq.afterHold();
            fSeq.tabs.activateTab(sb);
            fSeq.play(sb, QStringLiteral("SB"));
            bool const seqPlayShow = fSeq.media.visibleTabIds() == (QVector<int> { sb, sa });
            fSeq.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            bool const seqPlayHide = fSeq.media.visibleTabIds() == (QVector<int> { sb });
            fSeq.cfg.setMediaLeftPaused(QStringLiteral("show"));
            fSeq.pauseInPage(sb, QStringLiteral("SB"));
            fSeq.afterHold();
            fSeq.tabs.activateTab(fSeq.home);
            bool const seqPausedShow = fSeq.media.itemCount() == 2
                && fSeq.media.visibleTabIds() == (QVector<int> { sb, sa });
            fSeq.cfg.setMediaLeftPaused(QStringLiteral("hide"));
            bool const seqPausedHide = fSeq.media.itemCount() == 0 && fSeq.media.visibleTabIds().isEmpty();
            bool const seqStacks = seqPlayShow && seqPlayHide && seqPausedShow && seqPausedHide;
            check(twoPlaying && onePlayOnePausedShow && onePlayOnePausedHide && twoPausedShow && twoPausedHide
                    && pipAndPlaying && seqStacks,
                QStringLiteral("RAV-62 S20f: stack eligibility matrix (2p=%1 1p1ps=%2 1p1ph=%3 2ps=%4 2ph=%5 pip=%6 seq=%7)")
                    .arg(twoPlaying).arg(onePlayOnePausedShow).arg(onePlayOnePausedHide)
                    .arg(twoPausedShow).arg(twoPausedHide).arg(pipAndPlaying).arg(seqStacks)
                    .toUtf8().constData());
        }

        // S20g: Review M1 (closing PiP survives poll under Hide them), E3/Nit 1 (late userPaused vs non-user),
        //       card-pause-then-poll, Nit 2 (muted after qualifying), and M2 (hide paused stack while watching B).
        {
            auto setupLive = [&](Rav62Fixture& f, QVector<ProbeReq>& probes) {
                f.cfg.setMediaHideWhenWatching(false);
                f.cfg.setMediaPlayingElsewhere(QStringLiteral("follow"));
                f.cfg.setMediaPausedElsewhere(QStringLiteral("stay"));
                f.cfg.setMediaLeftPaused(QStringLiteral("hide"));
                f.cfg.setMediaKeepPaused(QStringLiteral("dismissed"));
                f.cfg.setMediaAutoPip(false);
                f.media.setPollTreatsTabsAsLiveForTesting(true);
                captureProbes(f.media, probes);
            };
            auto drain = [&](QVector<ProbeReq>& probes, bool playing, bool userPaused, bool muted = false) {
                drainProbes(probes, [&](quint64 seq) {
                    return playerProbeJson(seq, playing, muted, 1.0, 20.0, 600.0, QStringLiteral("PollVid"), userPaused);
                });
            };

            // M1: pause in page -> enter PiP -> switch away -> close PiP -> later poll with userPaused:true keeps card.
            auto runM1 = [&](bool sandboxedCase) {
                Rav62Fixture f;
                QVector<ProbeReq> probes;
                setupLive(f, probes);
                QString const ws = sandboxedCase ? f.sandboxed : f.personal;
                int const homeTab = f.homes.value(ws);
                int const vid = f.tabIn(ws, QStringLiteral("https://video.example/m1"));
                f.goTo(ws);
                f.tabs.activateTab(vid);
                f.media.simulateAudioPlayStateForTesting(vid, true);
                drain(probes, true, false);
                f.advanceAndTick(15'000);
                f.media.simulateAudioPlayStateForTesting(vid, false);
                drain(probes, false, true);
                f.afterHold();
                bool const entered = f.media.enterPip(vid);
                f.tabs.activateTab(homeTab);
                bool const inPip = entered && f.shows(vid);
                f.media.dismissPipManually();
                bool const afterClose = f.shows(vid);
                f.media.probeTabNow(vid);
                drain(probes, false, true);
                f.afterHold();
                bool const afterPoll = f.shows(vid);
                return inPip && afterClose && afterPoll;
            };
            bool const m1Ok = runM1(false);
            bool const m1SandOk = runM1(true);

            // E3 (late userPaused after confirm probe said playing hides) and Nit 1 (late non-user pause stays shown).
            auto runLatePause = [&](bool userPaused) {
                Rav62Fixture f;
                QVector<ProbeReq> probes;
                setupLive(f, probes);
                int const vid = f.tabIn(f.personal, QStringLiteral("https://video.example/e3"));
                f.tabs.activateTab(vid);
                f.media.simulateAudioPlayStateForTesting(vid, true);
                drain(probes, true, false);
                f.advanceAndTick(15'000);
                f.tabs.activateTab(f.home);
                drain(probes, true, false);
                bool const stillShown = f.shows(vid);
                f.media.simulateAudioPlayStateForTesting(vid, false);
                drain(probes, false, userPaused);
                f.afterHold();
                return stillShown && (userPaused ? !f.shows(vid) : f.shows(vid));
            };
            bool const lateUserHides = runLatePause(true);
            bool const lateAutoStays = runLatePause(false);

            // Card pause while away followed by poll reporting userPaused:true keeps card under Hide them.
            Rav62Fixture fCard;
            QVector<ProbeReq> cardProbes;
            setupLive(fCard, cardProbes);
            int const cardVid = fCard.tabIn(fCard.personal, QStringLiteral("https://video.example/card-poll"));
            fCard.tabs.activateTab(cardVid);
            fCard.media.simulateAudioPlayStateForTesting(cardVid, true);
            drain(cardProbes, true, false);
            fCard.media.advanceClockForTesting(15'000);
            fCard.media.runHoldTickForTesting();
            fCard.tabs.activateTab(fCard.home);
            drain(cardProbes, true, false);
            fCard.media.togglePlayPauseItem(cardVid);
            fCard.afterHold();
            fCard.media.probeTabNow(cardVid);
            drain(cardProbes, false, true);
            fCard.afterHold();
            bool const cardPollKept = fCard.shows(cardVid);

            // Nit 2: qualified with sound, then tab-muted, paused in page, and left quickly still gets confirm probe and hides.
            Rav62Fixture fMute;
            QVector<ProbeReq> muteProbes;
            setupLive(fMute, muteProbes);
            int const muteVid = fMute.tabIn(fMute.personal, QStringLiteral("https://video.example/nit2"));
            fMute.tabs.activateTab(muteVid);
            fMute.media.simulateAudioPlayStateForTesting(muteVid, true);
            drain(muteProbes, true, false, false);
            fMute.media.advanceClockForTesting(15'000);
            fMute.media.runHoldTickForTesting();
            fMute.tabs.setTabMuted(muteVid, true);
            fMute.media.simulateAudioPlayStateForTesting(muteVid, false);
            drain(muteProbes, true, false, true);
            fMute.tabs.activateTab(fMute.home);
            drain(muteProbes, false, false, true);
            fMute.afterHold();
            bool const nit2Hidden = !fMute.shows(muteVid);

            // M2: hide_when_watching=true + left_paused="show": playing B hides paused A on B's tab; leaving B shows { B, A }.
            Rav62Fixture fM2;
            fM2.cfg.setMediaHideWhenWatching(true);
            fM2.cfg.setMediaLeftPaused(QStringLiteral("show"));
            fM2.cfg.setMediaKeepPaused(QStringLiteral("dismissed"));
            fM2.cfg.setMediaAutoPip(false);
            int const m2A = fM2.tabIn(fM2.personal, QStringLiteral("https://video.example/m2-a"));
            int const m2B = fM2.tabIn(fM2.personal, QStringLiteral("https://video.example/m2-b"));
            fM2.playThenPause(m2A, QStringLiteral("M2 A"));
            fM2.tabs.activateTab(m2B);
            fM2.media.setMediaStateForTesting(m2B, {
                { QStringLiteral("title"), QStringLiteral("M2 B") },
                { QStringLiteral("isPlaying"), true },
                { QStringLiteral("isAudible"), true },
                { QStringLiteral("hasVideo"), true },
                { QStringLiteral("durationSec"), 600.0 },
            });
            fM2.advanceAndTick(3'000);
            bool const m2HiddenAt3 = fM2.media.visibleTabIds().isEmpty();
            fM2.advanceAndTick(9'000);
            bool const m2HiddenAt12 = fM2.media.visibleTabIds().isEmpty();
            bool const m2HomePlaying = fM2.homeShowsPair(m2B, m2A);
            fM2.tabs.activateTab(m2B);
            fM2.pauseInPage(m2B, QStringLiteral("M2 B"));
            fM2.afterHold();
            bool const m2PausedOnTabHidden = fM2.media.visibleTabIds().isEmpty();
            bool const m2HomePaused = fM2.homeShowsPair(m2B, m2A);
            bool const m2Ok = m2HiddenAt3 && m2HiddenAt12 && m2HomePlaying && m2PausedOnTabHidden && m2HomePaused;

            check(m1Ok && m1SandOk && lateUserHides && lateAutoStays && cardPollKept && nit2Hidden && m2Ok,
                QStringLiteral("RAV-62 S20g: M1 PiP-close poll, E3/Nit1/Nit2, card-poll, and M2 on-screen stack hide "
                               "(m1=%1 m1S=%2 e3=%3 n1=%4 card=%5 n2=%6 m2=%7)")
                    .arg(m1Ok).arg(m1SandOk).arg(lateUserHides).arg(lateAutoStays)
                    .arg(cardPollKept).arg(nit2Hidden).arg(m2Ok).toUtf8().constData());
        }
    }
}

static void test_rav71_content_blocker_bridge_manifest_and_counts()
{
    QTemporaryDir tmp;
    check(tmp.isValid(), "RAV-71 bridge: temp dir created");
    if (!tmp.isValid())
        return;

    auto writeBundle = [](QString const& dirPath, QString const& rev, QString const& commitDate, QByteArray const& body) {
        QDir().mkpath(dirPath);
        for (char const* fname : { "easyList.txt", "easyPrivacy.txt", "easyListCookie.txt" }) {
            QFile f(QDir(dirPath).filePath(QString::fromLatin1(fname)));
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                f.write(body);
        }
        QJsonObject obj;
        obj.insert(QStringLiteral("rev"), rev);
        obj.insert(QStringLiteral("commit_date"), commitDate);
        QFile mf(QDir(dirPath).filePath(QStringLiteral("manifest.json")));
        if (mf.open(QIODevice::WriteOnly | QIODevice::Truncate))
            mf.write(QJsonDocument(obj).toJson());
    };
    auto readFileBytes = [](QString const& path) -> QByteArray {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray {};
    };
    auto setFileMtimeUtc = [](QString const& path, qint64 secs) {
        struct timespec times[2] {};
        times[0].tv_sec = secs;
        times[1].tv_sec = secs;
        QByteArray const utf8 = path.toUtf8();
        ::utimensat(AT_FDCWD, utf8.constData(), times, 0);
    };

    QString const targetDir = tmp.filePath(QStringLiteral("Lists"));
    QString const bundled1 = tmp.filePath(QStringLiteral("bundled1"));
    QDateTime const date1 = QDateTime::fromString(QStringLiteral("2026-12-10T12:00:00Z"), Qt::ISODate).toUTC();
    writeBundle(bundled1, QStringLiteral("rev-1"), QStringLiteral("2026-12-10T12:00:00Z"), "bundled-rev1\n");

    bool wrote = false;
    bool const seed1Ok = Ravel::ContentBlockerBridge::seedBundledListsFromDir(bundled1, targetDir, true, &wrote);
    bool mtime1Match = true;
    for (char const* fname : { "easyList.txt", "easyPrivacy.txt", "easyListCookie.txt" }) {
        QFileInfo const info(QDir(targetDir).filePath(QString::fromLatin1(fname)));
        if (!info.exists() || info.lastModified().toUTC() != date1)
            mtime1Match = false;
    }
    check(seed1Ok && wrote && mtime1Match,
        "RAV-71 bridge: commit_date from manifest.json sets initial seeded list mtime");

    // Simulate daily update writing a newer easyList.txt before Ravel updates to rev-2 (commit_date 2026-12-12).
    QString const targetEasyList = QDir(targetDir).filePath(QStringLiteral("easyList.txt"));
    QByteArray const dailyFresh = "daily-fresh-list\n";
    {
        QFile f(targetEasyList);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(dailyFresh);
    }
    QDateTime const dailyDate = QDateTime::fromString(QStringLiteral("2026-12-15T12:00:00Z"), Qt::ISODate).toUTC();
    setFileMtimeUtc(targetEasyList, dailyDate.toSecsSinceEpoch());

    QString const bundled2 = tmp.filePath(QStringLiteral("bundled2"));
    QDateTime const date2 = QDateTime::fromString(QStringLiteral("2026-12-12T12:00:00Z"), Qt::ISODate).toUTC();
    writeBundle(bundled2, QStringLiteral("rev-2"), QStringLiteral("2026-12-12T12:00:00Z"), "bundled-rev2\n");
    wrote = false;
    bool const seed2Ok = Ravel::ContentBlockerBridge::seedBundledListsFromDir(bundled2, targetDir, true, &wrote);
    check(seed2Ok && wrote
            && readFileBytes(targetEasyList) == dailyFresh
            && QFileInfo(targetEasyList).lastModified().toUTC() == dailyDate
            && readFileBytes(QDir(targetDir).filePath(QStringLiteral("easyPrivacy.txt"))) == QByteArray("bundled-rev2\n")
            && QFileInfo(QDir(targetDir).filePath(QStringLiteral("easyPrivacy.txt"))).lastModified().toUTC() == date2
            && readFileBytes(QDir(targetDir).filePath(QStringLiteral("easyListCookie.txt"))) == QByteArray("bundled-rev2\n")
            && QFileInfo(QDir(targetDir).filePath(QStringLiteral("easyListCookie.txt"))).lastModified().toUTC() == date2,
        "RAV-71 bridge: with daily updates on, Ravel update preserves newer daily-updated list and updates older ones");

    // With daily updates off, a Ravel update overwrites bundled lists regardless of mtime.
    QString const bundled3 = tmp.filePath(QStringLiteral("bundled3"));
    writeBundle(bundled3, QStringLiteral("rev-3"), QStringLiteral("2026-12-13T12:00:00Z"), "bundled-rev3\n");
    wrote = false;
    bool const seed3Ok = Ravel::ContentBlockerBridge::seedBundledListsFromDir(bundled3, targetDir, false, &wrote);
    check(seed3Ok && wrote && readFileBytes(targetEasyList) == QByteArray("bundled-rev3\n"),
        "RAV-71 bridge: with daily updates off, Ravel update replaces bundled lists");

    // Blocked host summarization: empty, duplicate requests from one site, mixed case + empty, and 100-entry cap.
    auto const emptySum = Ravel::ContentBlockerBridge::summarizeBlockedHosts({});
    check(emptySum.distinctSiteCount == 0 && emptySum.pairCount == 0 && !emptySum.capped,
        "RAV-71 bridge: summarizeBlockedHosts handles empty list");

    auto const sameSiteSum = Ravel::ContentBlockerBridge::summarizeBlockedHosts(
        { QStringLiteral("127.0.0.2"), QStringLiteral("127.0.0.2"), QStringLiteral("127.0.0.2") });
    check(sameSiteSum.distinctSiteCount == 1 && sameSiteSum.pairCount == 3 && !sameSiteSum.capped,
        "RAV-71 bridge: summarizeBlockedHosts collapses duplicate requests on same host to 1 distinct site");

    auto const mixedSum = Ravel::ContentBlockerBridge::summarizeBlockedHosts(
        { QStringLiteral("Ads.Example"), QStringLiteral("ads.example"), QStringLiteral("tracker.net"), QString() });
    check(mixedSum.distinctSiteCount == 2 && mixedSum.pairCount == 4 && !mixedSum.capped,
        "RAV-71 bridge: summarizeBlockedHosts deduplicates case-insensitively and ignores empty hosts");

    QList<QString> cappedHosts;
    cappedHosts.reserve(100);
    for (int i = 0; i < 100; ++i)
        cappedHosts.append(QStringLiteral("host%1.example").arg(i % 42));
    auto const cappedSum = Ravel::ContentBlockerBridge::summarizeBlockedHosts(cappedHosts);
    check(cappedSum.distinctSiteCount == 42 && cappedSum.pairCount == 100 && cappedSum.capped,
        "RAV-71 bridge: summarizeBlockedHosts marks lists at >=100 pairs as capped");
}

void test_rav67_start_page_and_next_tab_rule()
{
    // 1. Closing last ordinary tab NEVER wakes a sleeping/unloaded or Frozen pinned tab or Essential.
    {
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.setConfigForTesting(&cfg);

        int const pUnloaded = m.createTab(QStringLiteral("https://pinned-unloaded.example/"), true);
        m.setTabPinned(pUnloaded, true);
        int const pFrozen = m.createTab(QStringLiteral("https://pinned-frozen.example/"), true);
        m.setTabPinned(pFrozen, true);
        int const essSleeping = m.createTab(QStringLiteral("https://ess-sleeping.example/"), true);
        m.setTabEssential(essSleeping, true);
        int const today = m.createTab(QStringLiteral("https://today.example/"), true);

        m.unloadTab(pUnloaded);
        m.setTabLifecycleState(pFrozen, Ravel::LifecycleState::Frozen);
        m.unloadTab(essSleeping);

        int wakeCalls = 0;
        m.setBeforeTabWakeCallback([&](int tid) {
            if (tid == pUnloaded || tid == pFrozen || tid == essSleeping)
                ++wakeCalls;
        });

        check(m.closeTab(today) && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && wakeCalls == 0
                && !m.tabById(pUnloaded)->isLoaded
                && m.tabById(pFrozen)->lifecycleState == Ravel::LifecycleState::Frozen
                && !m.tabById(essSleeping)->isLoaded,
            "RAV-67: closing last ordinary tab never wakes unloaded/frozen pinned tab or Essential");
    }

    // 2. MRU rule across Today tabs, awake Pinned/Essential ONLY when literally the previous tab,
    //    awake Ctrl+click children before Start Page, plain background/agent tabs skipped, and
    //    tabs inside collapsed folders (direct & nested) always skipped.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);

        int const essVisited = m.createTab(QStringLiteral("https://ess.example/"), true);
        m.setTabEssential(essVisited, true);
        int const tBgUnvisited = m.createTab(QStringLiteral("https://unvisited-bg.example/"), false);
        int const t1 = m.createTab(QStringLiteral("https://t1.example/"), true);
        QString const parentFolder = m.createGroup(QStringLiteral("ParentFolder"), /*isPinned=*/true);
        QString const childFolder = m.createGroup(QStringLiteral("ChildFolder"), /*isPinned=*/true, QColor(), parentFolder);
        int const foldedTab = m.createTabInGroup(childFolder, QStringLiteral("https://folded.example/"), true);
        int const awakePinned = m.createTab(QStringLiteral("https://pinned-awake.example/"), true);
        m.setTabPinned(awakePinned, true);
        int const t2 = m.createTab(QStringLiteral("https://t2.example/"), true);

        // Collapse ancestor folder -> foldedTab stays awake but hidden, must NEVER be selected in pool.
        m.setGroupExpanded(parentFolder, false);
        m.activateTab(essVisited);
        m.activateTab(awakePinned);
        m.activateTab(t1);
        m.activateTab(t2);

        // Closing t2 goes to t1 (ordinary MRU), NOT tBgUnvisited or foldedTab.
        check(m.closeTab(t2) && m.activeTabId() == t1,
            "RAV-67: closing tab picks MRU awake ordinary tab over unvisited/model-adjacent tabs");
        // Closing t1 skips awakePinned & essVisited because neither was literally used just before t1,
        // skips nested collapsed folder & unvisited plain background tab -> resting Start Page!
        check(m.closeTab(t1) && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && m.tabById(foldedTab) != nullptr && m.tabById(tBgUnvisited) != nullptr,
            "RAV-67: Decision 1 skips non-immediate awake pinned/Essential and enters resting Start Page");

        // Direct return to awake pinned tab or Essential when it WAS literally used just before.
        int const tDirect1 = m.createTab(QStringLiteral("https://direct1.example/"), true);
        m.activateTab(awakePinned);
        int const tDirect2 = m.createTab(QStringLiteral("https://direct2.example/"), true);
        check(m.closeTab(tDirect2) && m.activeTabId() == awakePinned,
            "RAV-67: closing tab returns to awake pinned tab when literally used just before");
        check(m.closeTab(awakePinned) && m.activeTabId() == tDirect1,
            "RAV-67: closing pinned tab falls back down awake ordinary MRU list");
        m.activateTab(essVisited);
        m.activateTab(tDirect1);
        check(m.closeTab(tDirect1) && m.activeTabId() == essVisited,
            "RAV-67: closing tab returns to awake Essential when literally used just before");
        m.closeTab(essVisited);

        // Decision 2: awake unvisited Ctrl+click children count before Start Page; agent/plain bg don't.
        int const opener = m.createTab(QStringLiteral("https://opener.example/"), true);
        int const child1 = m.openUrlFromSource(QStringLiteral("https://child1.example/"), false, opener, true);
        int const child2 = m.openUrlFromSource(QStringLiteral("https://child2.example/"), false, opener, true);
        int const agentPeer = m.createAgentTab(QStringLiteral("default"), QStringLiteral("https://agent-peer.example/"));
        check(m.closeTab(opener) && m.activeTabId() == child1,
            "RAV-67: Decision 2 closing opener picks awake unvisited Ctrl+click child before Start Page");
        check(m.closeTab(child1) && m.activeTabId() == child2,
            "RAV-67: Decision 2 picks remaining awake Ctrl+click child before Start Page");
        check(m.closeTab(child2) && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && m.tabById(agentPeer) != nullptr && m.tabById(tBgUnvisited) != nullptr,
            "RAV-67: after Ctrl+click children close, plain background & agent tabs never become active");

        // Must-fix 7: lastActivatedMs stays monotonic for background tabs so Recent sort is unchanged.
        int const sortOlder = m.createTab(QStringLiteral("https://sort-old.example/"), true);
        int const sortNewerBg = m.createTab(QStringLiteral("https://sort-new-bg.example/"), false);
        check(m.tabById(sortNewerBg)->lastActivatedMs > m.tabById(sortOlder)->lastActivatedMs,
            "RAV-67: background-created tab keeps monotonic lastActivatedMs");
        m.sortTodayTabs(QStringLiteral("recent"));
        check(m.indexOfTab(sortNewerBg) < m.indexOfTab(sortOlder),
            "RAV-67: Today Recent sort still places newly opened background tab first");
        m.closeTab(sortOlder);
        m.closeTab(sortNewerBg);
    }

    // 3. Split View: closing active pane keeps surviving awake sibling pane on screen.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        int const other = m.createTab(QStringLiteral("https://other.example/"), true);
        int const p1 = m.createTab(QStringLiteral("https://pane1.example/"), true);
        int const p2 = m.createTab(QStringLiteral("https://pane2.example/"), true);
        m.splitTabs(p1, p2);
        m.activateTab(other); // give other higher recent stamp than p1
        m.activateTab(p2);
        check(m.closeTab(p2) && m.activeTabId() == p1,
            "RAV-67: closing active Split View pane keeps surviving awake sibling pane");
    }

    // 4. Space switch: switching to a Space whose tabs are all asleep or empty shows resting Start Page
    //    without waking any tab.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.createTab(QStringLiteral("https://s1.example/"), true);
        QString const wsSleep = m.createWorkspace(QStringLiteral("SleepingSpace"));
        int const sleepPin = m.createTabInWorkspace(wsSleep, QStringLiteral("https://sleep-pin.example/"), false);
        m.setTabPinned(sleepPin, true);
        m.unloadTab(sleepPin);
        QString const wsEmpty = m.createWorkspace(QStringLiteral("EmptySpace"));

        check(m.switchWorkspace(wsSleep) && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && !m.tabById(sleepPin)->isLoaded,
            "RAV-67: switching to Space with only sleeping tabs shows Start Page without waking");
        check(m.switchWorkspace(wsEmpty) && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting"),
            "RAV-67: switching to empty Space shows resting Start Page");
    }

    // 5. Draft lifecycle (beginDraft, single-draft cap, cancelDraft, commitDraft, promoteRestingToDraft,
    //    and Website draft tab).
    {
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.setConfigForTesting(&cfg);

        int const page = m.createTab(QStringLiteral("https://reading.example/"), true);
        int draftStartedCount = 0;
        int draftFocusCount = 0;
        int draftCancelledCount = 0;
        QObject::connect(&m, &Ravel::TabManager::draftStarted, &m, [&]() { ++draftStartedCount; });
        QObject::connect(&m, &Ravel::TabManager::draftFocusRequested, &m, [&]() { ++draftFocusCount; });
        QObject::connect(&m, &Ravel::TabManager::draftCancelled, &m, [&]() { ++draftCancelledCount; });

        m.beginDraft();
        check(m.startPageState() == QStringLiteral("draft") && m.draftReturnTabId() == page
                && m.activeTabId() == -1 && draftStartedCount == 1 && m.rowCount() == 1,
            "RAV-67: beginDraft enters draft state without creating a real tab row");
        m.beginDraft();
        check(draftStartedCount == 1 && draftFocusCount == 1 && m.startPageState() == QStringLiteral("draft"),
            "RAV-67: calling beginDraft while already in draft refocuses without duplicating draft");
        check(m.cancelDraft() && m.activeTabId() == page && m.startPageState() == QStringLiteral("none")
                && draftCancelledCount == 1,
            "RAV-67: cancelDraft restores awake return tab");

        // Cancelling draft when no return tab qualifies goes cleanly to resting.
        m.closeTab(page);
        check(m.startPageState() == QStringLiteral("resting"), "RAV-67: closes back to resting");
        m.promoteRestingToDraft();
        check(m.startPageState() == QStringLiteral("draft"), "RAV-67: promoteRestingToDraft promotes to draft");
        int const committed = m.commitDraft(QStringLiteral("example.org"));
        check(committed > 0 && m.activeTabId() == committed
                && m.tabById(committed)->skipStartPage
                && m.startPageState() == QStringLiteral("handoff"),
            "RAV-67: commitDraft opens real tab and enters handoff");
        m.finishStartPageHandoff();
        check(m.startPageState() == QStringLiteral("none"),
            "RAV-67: finishStartPageHandoff settles to none");

        // Website draft mode: created draft tab never enters session.json or closedTabs on cancel/switch,
        // and promotes cleanly on promoteDraftTab.
        cfg.setNewTabPage(QStringLiteral("website"));
        cfg.setNewTabUrl(QStringLiteral("kagi.com"));
        m.beginDraft();
        int const draftWebId = m.activeTabId();
        check(draftWebId > 0 && m.tabById(draftWebId)->isDraftTab
                && m.tabById(draftWebId)->url == QStringLiteral("https://kagi.com")
                && m.startPageState() == QStringLiteral("draft"),
            "RAV-67: website mode beginDraft opens draft Website tab");
        QJsonArray const savedDraftArr = m.serializeSessionToJson().value(QStringLiteral("tabs")).toArray();
        bool savedHasDraft = false;
        for (auto const& v : savedDraftArr) {
            if (v.toObject().value(QStringLiteral("id")).toInt() == draftWebId)
                savedHasDraft = true;
        }
        check(!savedHasDraft, "RAV-67: untouched Website draft tab is excluded from session snapshot");
        m.clearClosedTabsForTesting();
        check(m.cancelDraft() && m.tabById(draftWebId) == nullptr && m.closedTabCount() == 0
                && m.activeTabId() == committed,
            "RAV-67: cancelling Website draft tab removes it cleanly without adding to closedTabs");

        m.beginDraft();
        int const promotedDraftId = m.activeTabId();
        check(m.promoteDraftTab(promotedDraftId) && !m.tabById(promotedDraftId)->isDraftTab
                && m.startPageState() == QStringLiteral("none"),
            "RAV-67: promoteDraftTab converts Website draft tab into a real tab");

        // Closing the last non-draft tab in Website mode opens the configured Website draft tab
        // (including localhost); closing that draft tab settles in resting without looping, and
        // agent close stays quiet resting without opening any website.
        m.closeTab(committed);
        cfg.setNewTabUrl(QStringLiteral("localhost:8080/home"));
        check(m.closeTab(promotedDraftId)
                && m.activeTabId() > 0
                && m.tabById(m.activeTabId())->isDraftTab
                && m.tabById(m.activeTabId())->url == QStringLiteral("https://localhost:8080/home")
                && m.startPageState() == QStringLiteral("draft"),
            "RAV-67: closing last tab in Website mode opens Website draft tab (with localhost support)");
        int const closeDraftId = m.activeTabId();
        check(m.closeTab(closeDraftId)
                && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting"),
            "RAV-67: closing the Website draft tab settles in resting without looping");
        int const agentWebTab = m.createAgentTab(QStringLiteral("default"), QStringLiteral("https://agent.example/"));
        m.activateTab(agentWebTab);
        check(m.closeTabFromAgent(agentWebTab)
                && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && m.quietResting(),
            "RAV-67: closeTabFromAgent never opens Website mode and enters quietResting");

        // Split with new tab (empty URL) opens a draft split pane with startPageState == "none"
        // so the sibling pane remains visible; closing/cancelling removes it without closedTabs record.
        cfg.setNewTabPage(QStringLiteral("start-page"));
        m.clearClosedTabsForTesting();
        int const splitHost = m.createTab(QStringLiteral("https://left.example/"), true);
        int const splitDraft = m.createSplitWithNewTab(splitHost);
        check(splitDraft > 0
                && m.activeTabId() == splitDraft
                && m.tabById(splitDraft)->isDraftTab
                && !m.tabById(splitDraft)->splitGroupId.isEmpty()
                && m.startPageState() == QStringLiteral("none"),
            "RAV-67: createSplitWithNewTab opens draft split pane without full-canvas overlay");
        check(m.closeTab(splitDraft)
                && m.activeTabId() == splitHost
                && m.closedTabCount() == 0,
            "RAV-67: closing draft split pane keeps sibling pane without closed-tab record");
        m.closeTab(splitHost);
    }

    // 6. Automation Space: background agent tab on empty browser never steals activeTabId, and
    //    closeTabFromAgent sets quietResting without waking sleeping tabs.
    {
        Ravel::RavelConfig cfg(false);
        cfg.setAutomationEnabled(true);
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.setConfigForTesting(&cfg);
        QString const autoWs = m.ensureAutomationSpace();
        m.enterRestingStartPage(false);
        int const agentBg = m.createAgentTab(autoWs, QStringLiteral("https://auto.example/1"));
        check(agentBg > 0 && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && !m.tabById(agentBg)->userVisited && m.tabById(agentBg)->lastVisitedMs == 0,
            "RAV-67: createAgentTab on empty browser never steals focus and leaves userVisited false");

        m.switchWorkspace(autoWs);
        check(m.activeTabId() == agentBg,
            "RAV-67: switching to Automation Space activates awake agent tab for Live Peek");
        m.closeTabFromAgent(agentBg);
        int const pinAuto = m.createTabInWorkspace(autoWs, QStringLiteral("https://auto-pin.example/"), true);
        m.setTabPinned(pinAuto, true);
        m.unloadTab(pinAuto);
        int const agentLive = m.createAgentTab(autoWs, QStringLiteral("https://auto.example/live"));
        m.activateTab(agentLive);
        check(m.closeTabFromAgent(agentLive) && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && m.quietResting()
                && !m.tabById(pinAuto)->isLoaded,
            "RAV-67: closeTabFromAgent enters quietResting without waking sleeping tabs");
    }

    // 7. Per-Space custom Start Page shortcuts, URL validation, Recently Closed list + reopenClosedTabAt,
    //    and multi-window StartPageController isolation.
    {
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        QString const workWs = m.createWorkspace(QStringLiteral("Work"));
        int const t = m.createTab(QStringLiteral("https://docs.example/page"), true);

        check(!m.addStartPageShortcut(QStringLiteral("javascript:alert(1)"))
                && !m.addStartPageShortcut(QStringLiteral("file:///etc/passwd"))
                && !m.addStartPageShortcut(QStringLiteral("data:text/html,hi")),
            "RAV-67: custom Start Page shortcuts reject non-http(s) URLs");
        check(m.addTabToStartPage(t)
                && m.addStartPageShortcut(QStringLiteral("kagi.com"), QStringLiteral("Kagi"))
                && m.isUrlOnStartPage(QStringLiteral("https://docs.example/page"))
                && m.startPageShortcutsForWorkspace().size() == 2
                && m.startPageShortcutsForWorkspace(workWs).isEmpty(),
            "RAV-67: custom Start Page shortcuts store cleanly per Space");

        QJsonObject const saved = m.serializeSessionToJson();
        Ravel::TabManager restored;
        restored.setAutoSaveEnabled(false);
        check(restored.restoreSessionFromJson(saved)
                && restored.startPageShortcutsForWorkspace().size() == 2
                && restored.startPageShortcutsForWorkspace(workWs).isEmpty(),
            "RAV-67: per-Space Start Page shortcuts survive session.json round-trip");

        check(m.removeStartPageShortcut(QStringLiteral("https://kagi.com"))
                && m.startPageShortcutsForWorkspace().size() == 1,
            "RAV-67: removeStartPageShortcut deletes shortcut cleanly");

        // Recently closed list + click reopen from Start Page.
        m.clearClosedTabsForTesting();
        int const r1 = m.createTab(QStringLiteral("https://first-closed.example/"), true);
        int const r2 = m.createTab(QStringLiteral("https://second-closed.example/"), true);
        m.closeTab(r1);
        m.closeTab(r2);
        QVariantList const recent = m.closedTabsForWorkspace(QStringLiteral("default"), 4);
        check(recent.size() == 2
                && recent.at(0).toMap().value(QStringLiteral("url")).toString() == QStringLiteral("https://second-closed.example/")
                && recent.at(1).toMap().value(QStringLiteral("url")).toString() == QStringLiteral("https://first-closed.example/"),
            "RAV-67: closedTabsForWorkspace returns Space-scoped entries newest first");
        int const oldClosedIdx = recent.at(1).toMap().value(QStringLiteral("index")).toInt();
        int const reopenedSpecific = m.reopenClosedTabAt(oldClosedIdx);
        check(reopenedSpecific > 0 && m.activeTabId() == reopenedSpecific
                && m.tabById(reopenedSpecific)->url == QStringLiteral("https://first-closed.example/"),
            "RAV-67: reopenClosedTabAt reopens the specific recently closed row");

        // Multi-window StartPageController isolation: closing tab in Window 2 never steals Window 1's active tab.
        m.closeTab(t);
        m.closeTab(reopenedSpecific);
        int const w1Tab = m.createTab(QStringLiteral("https://win1.example/"), true);
        int const w2Tab = m.createTab(QStringLiteral("https://win2.example/"), false);
        Ravel::StartPageController win1;
        win1.setWindowKey(QStringLiteral("win-1"));
        win1.setIsPrimaryWindow(true);
        win1.setTabManager(&m);
        Ravel::StartPageController win2;
        win2.setWindowKey(QStringLiteral("win-2"));
        win2.setIsPrimaryWindow(false);
        win2.setTabManager(&m);
        win2.setWindowActiveTabId(w2Tab);
        check(win1.windowActiveTabId() == w1Tab && win2.windowActiveTabId() == w2Tab,
            "RAV-67: secondary StartPageController tracks independent active tab");
        check(win2.closeWindowActiveTab(QStringLiteral("default"))
                && win2.windowActiveTabId() == -1
                && win2.startPageState() == QStringLiteral("resting")
                && win1.windowActiveTabId() == w1Tab
                && win1.startPageState() == QStringLiteral("none"),
            "RAV-67: secondary window closing its active tab skips primary window's active tab and enters resting Start Page");
    }

    // 8. Reviewer must-fix regression coverage: Website draft cancel signal, collapsed-folder
    //    split sibling & draft return, empty folder draft, unknown ravel:// commit, draft insert
    //    index adjustment, and unload/split/move/deleteWorkspace fallbacks.
    {
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.setConfigForTesting(&cfg);

        // (a) Must-fix 3: Website draft cancel with 0 other tabs emits activeTabChanged & enters resting.
        cfg.setNewTabPage(QStringLiteral("website"));
        cfg.setNewTabUrl(QStringLiteral("kagi.com"));
        int activeChangedSignals = 0;
        QObject::connect(&m, &Ravel::TabManager::activeTabChanged, &m, [&]() { ++activeChangedSignals; });
        m.beginDraft();
        int const zeroOtherDraft = m.activeTabId();
        check(zeroOtherDraft > 0 && m.tabById(zeroOtherDraft)->isDraftTab,
            "RAV-67: Website draft opens when 0 other tabs exist");
        activeChangedSignals = 0;
        check(m.cancelDraft()
                && activeChangedSignals >= 1
                && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && m.rowCount() == 0,
            "RAV-67: cancelling Website draft with 0 other tabs emits activeTabChanged and enters resting");
        cfg.setNewTabPage(QStringLiteral("start-page"));

        // (b) Must-fix 3: deleteWorkspace closing off-screen active tab with no fallback emits activeTabChanged.
        QString const extraWs = m.createWorkspace(QStringLiteral("Offscreen"));
        int const offTab = m.createTabInWorkspace(extraWs, QStringLiteral("https://off.example/"), true);
        m.switchWorkspace(QStringLiteral("default"));
        m.activateTab(offTab);
        check(m.activeTabId() == offTab && m.activeWorkspaceId() == QStringLiteral("default"),
            "RAV-67: setup offscreen active tab before deleteWorkspace");
        activeChangedSignals = 0;
        check(m.deleteWorkspace(extraWs)
                && activeChangedSignals >= 1
                && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting"),
            "RAV-67: deleteWorkspace with no fallback emits activeTabChanged and enters resting");

        // (c) Must-fix 4: Split View inside a collapsed folder keeps sibling pane on close,
        //     and cancelling Draft opened over a tab in a collapsed folder returns to it.
        QString const folded = m.createGroup(QStringLiteral("CollapsedHost"), false);
        int const paneA = m.createTabInGroup(folded, QStringLiteral("https://split-a.example/"), true);
        int const paneB = m.createTabInGroup(folded, QStringLiteral("https://split-b.example/"), false);
        m.splitTabs(paneA, paneB, false, true);
        m.setGroupExpanded(folded, false);
        check(m.activeTabId() == paneB && m.isTabInCollapsedFolder(paneA),
            "RAV-67: active split inside collapsed folder has collapsed sibling");
        check(m.closeTab(paneB) && m.activeTabId() == paneA && m.startPageState() == QStringLiteral("none"),
            "RAV-67: closing split pane inside collapsed folder keeps surviving sibling pane");
        m.beginDraft();
        check(m.startPageState() == QStringLiteral("draft") && m.draftReturnTabId() == paneA,
            "RAV-67: beginDraft over collapsed-folder tab captures return id");
        check(m.cancelDraft() && m.activeTabId() == paneA && m.startPageState() == QStringLiteral("none"),
            "RAV-67: cancelDraft returns to awake tab inside collapsed folder");
        m.closeTab(paneA);

        // (d) Must-fix 5b: empty folder tab via createTabInGroup(groupId, "", true) is a draft.
        QString const grp = m.createGroup(QStringLiteral("WorkFolder"), false);
        int const baseFolderTab = m.createTabInGroup(grp, QStringLiteral("https://base-folder.example/"), true);
        int const folderDraft = m.createTabInGroup(grp, QString(), true);
        check(folderDraft > 0
                && m.activeTabId() == folderDraft
                && m.tabById(folderDraft)->isDraftTab
                && m.tabById(folderDraft)->url.isEmpty()
                && m.tabById(folderDraft)->groupId == grp
                && m.startPageState() == QStringLiteral("draft"),
            "RAV-67: createTabInGroup empty URL opens draft inside folder without WebContent");
        QJsonArray const savedWithFolderDraft = m.serializeSessionToJson().value(QStringLiteral("tabs")).toArray();
        bool sessionHasFolderDraft = false;
        for (auto const& v : savedWithFolderDraft) {
            if (v.toObject().value(QStringLiteral("id")).toInt() == folderDraft)
                sessionHasFolderDraft = true;
        }
        check(!sessionHasFolderDraft, "RAV-67: untouched folder draft is excluded from session.json");
        check(m.cancelDraft()
                && m.tabById(folderDraft) == nullptr
                && m.activeTabId() == baseFolderTab
                && m.startPageState() == QStringLiteral("none"),
            "RAV-67: cancelDraft removes empty folder draft and returns to prior tab");
        int const folderDraftCommit = m.createTabInGroup(grp, QString(), true);
        m.navigateActive(QStringLiteral("https://folder-target.example/"));
        check(m.tabById(folderDraftCommit) != nullptr
                && !m.tabById(folderDraftCommit)->isDraftTab
                && m.tabById(folderDraftCommit)->url == QStringLiteral("https://folder-target.example/")
                && m.startPageState() == QStringLiteral("none"),
            "RAV-67: navigating empty folder draft promotes it into a real tab in that folder");
        int const folderDraftSettings = m.createTabInGroup(grp, QString(), true);
        m.navigateActive(QStringLiteral("ravel://settings"));
        check(m.tabById(folderDraftSettings) != nullptr
                && !m.tabById(folderDraftSettings)->isDraftTab
                && m.tabById(folderDraftSettings)->internalPage == QStringLiteral("settings")
                && m.startPageState() == QStringLiteral("none"),
            "RAV-67: navigating empty folder draft to ravel://settings promotes it cleanly");
        m.closeGroup(grp);
        m.clearClosedTabsForTesting();

        // (e) Must-fix 8: unknown ravel:// commit never leaves blank canvas (resting or draft).
        QString lastErrToast;
        QObject::connect(&m, &Ravel::TabManager::internalPageErrorToast, &m, [&](QString const& msg) {
            lastErrToast = msg;
        });
        check(m.startPageState() == QStringLiteral("resting") && m.commitDraft(QStringLiteral("ravel://nonexistent")) < 0
                && !lastErrToast.isEmpty()
                && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting"),
            "RAV-67: unknown ravel:// from resting Start Page keeps resting state with toast");
        int const retAnchor = m.createTab(QStringLiteral("https://anchor.example/"), true);
        m.beginDraft();
        lastErrToast.clear();
        check(m.commitDraft(QStringLiteral("ravel://nonexistent")) < 0
                && !lastErrToast.isEmpty()
                && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("draft")
                && m.draftReturnTabId() == retAnchor
                && m.cancelDraft()
                && m.activeTabId() == retAnchor,
            "RAV-67: unknown ravel:// from draft keeps draft state and Esc still returns");
        m.beginDraft();
        int const settingsFromStart = m.commitDraft(QStringLiteral("ravel://settings"));
        check(settingsFromStart >= 0 && m.activeTabId() == settingsFromStart
                && m.startPageState() == QStringLiteral("none"),
            "RAV-67: valid ravel://settings from draft commits and clears startPageState");
        m.closeTab(settingsFromStart);
        m.closeTab(retAnchor);

        // (f) Nice-to-have: removing draft adjusts insertIndex accurately.
        cfg.setNewTabPosition(QStringLiteral("top"));
        cfg.setNewTabPage(QStringLiteral("website"));
        cfg.setNewTabUrl(QStringLiteral("kagi.com"));
        int const slotA = m.createTab(QStringLiteral("https://slot-a.example/"), true);
        int const slotB = m.createTab(QStringLiteral("https://slot-b.example/"), false);
        m.beginDraft(); // Website draft at top (row 0), shifting slotA->1, slotB->2
        int const betweenTabs = m.createTab(QStringLiteral("https://between.example/"), true, 2);
        check(m.indexOfTab(slotA) == 0 && m.indexOfTab(betweenTabs) == 1 && m.indexOfTab(slotB) == 2,
            "RAV-67: removing top Website draft adjusts insertIndex so tab lands at exact target row");
        cfg.setNewTabPage(QStringLiteral("start-page"));
        cfg.setNewTabPosition(QStringLiteral("bottom"));
        m.closeTab(betweenTabs);
        m.closeTab(slotB);
        m.closeTab(slotA);

        // (g) unloadTab, closeSplitGroup, moveTabToWorkspace fallbacks & resting Start Page.
        int const awakeFallback = m.createTab(QStringLiteral("https://awake-fb.example/"), true);
        int const pinAsleep = m.createTab(QStringLiteral("https://pin-sleep.example/"), false);
        m.setTabPinned(pinAsleep, true);
        m.unloadTab(pinAsleep);
        int const unloadTarget = m.createTab(QStringLiteral("https://unload-target.example/"), true);
        check(m.unloadTab(unloadTarget) && m.activeTabId() == awakeFallback
                && !m.tabById(pinAsleep)->isLoaded,
            "RAV-67: unloadTab on active tab falls back to awake MRU tab without waking sleeping pinned");
        m.closeTab(unloadTarget);

        int const s1 = m.createTab(QStringLiteral("https://sp1.example/"), true);
        int const s2 = m.createTab(QStringLiteral("https://sp2.example/"), true);
        QString const sgClose = m.splitTabs(s1, s2);
        m.closeTab(awakeFallback);
        m.activateTab(s2);
        check(m.closeSplitGroup(sgClose) && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && !m.tabById(pinAsleep)->isLoaded,
            "RAV-67: closeSplitGroup with only sleeping pinned left enters resting Start Page");

        int const moveSole = m.createTab(QStringLiteral("https://move-sole.example/"), true);
        QString const destWs = m.createWorkspace(QStringLiteral("Dest"));
        QVariantMap const moveRes = m.moveTabToWorkspace(moveSole, destWs, { { QStringLiteral("confirmBoundary"), true } });
        check(moveRes.value(QStringLiteral("ok")).toBool()
                && m.activeTabId() == -1
                && m.startPageState() == QStringLiteral("resting")
                && !m.tabById(pinAsleep)->isLoaded,
            "RAV-67: moving last awake tab to another Space enters resting Start Page without waking sleeping pinned");
        m.closeTab(pinAsleep);
        m.deleteWorkspace(destWs);
    }
}

void test_rav4_collapsed_folder_keep_visible()
{
    auto findGroupJson = [](QJsonObject const& root, QString const& gid) -> QJsonObject {
        QJsonArray const arr = root.value(QStringLiteral("groups")).toArray();
        for (auto const& v : arr) {
            QJsonObject const obj = v.toObject();
            if (obj.value(QStringLiteral("id")).toString() == gid)
                return obj;
        }
        return {};
    };
    auto jsonKeptIds = [&](QJsonObject const& root, QString const& gid) -> QVector<int> {
        QVector<int> ids;
        QJsonArray const arr = findGroupJson(root, gid).value(QStringLiteral("collapsedKeptTabIds")).toArray();
        for (auto const& v : arr)
            ids.append(v.toInt(-1));
        return ids;
    };

    // 1. Collapse -> switch away -> still visible; 2. Collapse again -> hidden;
    // 3. Second tab activated inside collapsed folder -> accumulates; 4. Close / move out / move active in.
    {
        Ravel::RavelConfig cfg(false);
        cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));

        Ravel::TabManager manager;
        manager.setConfigForTesting(&cfg);
        Ravel::SidebarListModel model;
        model.setConfig(&cfg);
        model.setTabManager(&manager);

        int resets = 0;
        int inserts = 0;
        int removes = 0;
        QObject::connect(&model, &QAbstractItemModel::modelReset, &model, [&]() { ++resets; });
        QObject::connect(&model, &QAbstractItemModel::rowsInserted, &model, [&](QModelIndex const&, int, int) { ++inserts; });
        QObject::connect(&model, &QAbstractItemModel::rowsRemoved, &model, [&](QModelIndex const&, int, int) { ++removes; });

        QString const fWork = manager.createGroup(QStringLiteral("Work"), /*isPinned=*/true);
        int const t1 = manager.createTabInGroup(fWork, QStringLiteral("https://one.example/"), true);
        int const t2 = manager.createTabInGroup(fWork, QStringLiteral("https://two.example/"), false);
        int const t3 = manager.createTabInGroup(fWork, QStringLiteral("https://three.example/"), false);
        int const out = manager.createTab(QStringLiteral("https://outside.example/"), false);
        manager.activateTab(t1);

        // Collapse while t1 is active -> t1 visible as peek, t2/t3 hidden.
        resets = 0;
        inserts = 0;
        removes = 0;
        check(manager.toggleGroupExpanded(fWork) && !manager.groupById(fWork)->isExpanded,
            "RAV-4: toggleGroupExpanded collapses Work folder");
        check(resets == 0
                && model.rowIndexForTab(t1) >= 0
                && model.rowAt(model.rowIndexForTab(t1))->isPeek
                && model.rowIndexForTab(t2) == -1
                && model.rowIndexForTab(t3) == -1,
            "RAV-4: collapsing folder with active t1 keeps t1 visible as peek");

        // Switch away to outside tab -> t1 MUST stay visible!
        resets = 0;
        removes = 0;
        manager.activateTab(out);
        check(manager.activeTabId() == out
                && resets == 0
                && removes == 0
                && model.rowIndexForTab(t1) >= 0
                && model.rowAt(model.rowIndexForTab(t1))->isPeek
                && !model.rowAt(model.rowIndexForTab(t1))->isActive
                && model.rowIndexForTab(t2) == -1
                && model.rowIndexForTab(t3) == -1,
            "RAV-4: switching away to outside tab keeps previously active t1 visible under collapsed folder");

        // Expand -> collapse while outside tab is active -> t1 hidden cleanly.
        check(manager.toggleGroupExpanded(fWork) && manager.groupById(fWork)->isExpanded,
            "RAV-4: expanding Work folder restores normal visibility");
        check(model.rowIndexForTab(t1) >= 0 && !model.rowAt(model.rowIndexForTab(t1))->isPeek
                && model.rowIndexForTab(t2) >= 0 && model.rowIndexForTab(t3) >= 0
                && !findGroupJson(manager.serializeSessionToJson(), fWork).contains(QStringLiteral("collapsedKeptTabIds")),
            "RAV-4: expanded folder clears kept tabs and shows all children normally");
        manager.toggleGroupExpanded(fWork);
        check(!manager.groupById(fWork)->isExpanded
                && model.rowIndexForTab(t1) == -1
                && model.rowIndexForTab(t2) == -1
                && model.rowIndexForTab(t3) == -1,
            "RAV-4: expand then collapse while out is active hides all folder tabs");

        // Collapse action on an already-collapsed folder clears kept tabs.
        manager.setGroupExpanded(fWork, true);
        manager.activateTab(t1);
        manager.setGroupExpanded(fWork, false);
        manager.activateTab(out);
        check(model.rowIndexForTab(t1) >= 0, "RAV-4: precondition t1 kept under collapsed folder");
        resets = 0;
        removes = 0;
        check(manager.setGroupExpanded(fWork, false)
                && !manager.groupById(fWork)->isExpanded
                && resets == 0
                && removes == 1
                && model.rowIndexForTab(t1) == -1,
            "RAV-4: setGroupExpanded(false) on already-collapsed folder clears kept tabs incrementally");

        // Expand -> activate t2 -> collapse -> only t2 is kept.
        manager.setGroupExpanded(fWork, true);
        manager.activateTab(t2);
        manager.setGroupExpanded(fWork, false);
        check(model.rowIndexForTab(t2) >= 0 && model.rowIndexForTab(t1) == -1,
            "RAV-4: expand -> activate t2 -> collapse keeps only t2");

        // Accumulate multiple tabs while collapsed (activate existing + foreground create), background stays hidden.
        manager.setGroupExpanded(fWork, true);
        manager.activateTab(t1);
        manager.setGroupExpanded(fWork, false);
        manager.activateTab(out);
        resets = 0;
        inserts = 0;
        manager.activateTab(t2);
        check(resets == 0
                && inserts == 1
                && model.rowIndexForTab(t1) >= 0
                && model.rowIndexForTab(t2) >= 0
                && model.rowIndexForTab(t3) == -1,
            "RAV-4: activating second tab inside collapsed folder adds it incrementally while keeping first");
        manager.activateTab(out);
        check(model.rowIndexForTab(t1) >= 0
                && model.rowIndexForTab(t2) >= 0
                && model.rowIndexForTab(t3) == -1,
            "RAV-4: switching back to outside tab keeps both t1 and t2 visible");

        int const tBg = manager.createTabInGroup(fWork, QStringLiteral("https://bg.example/"), false);
        check(model.rowIndexForTab(tBg) == -1,
            "RAV-4: background tab created in collapsed folder stays hidden");
        int const tFg = manager.createTabInGroup(fWork, QStringLiteral("https://fg.example/"), true);
        check(model.rowIndexForTab(tFg) >= 0 && model.rowIndexForTab(t1) >= 0 && model.rowIndexForTab(t2) >= 0,
            "RAV-4: foreground tab opened in collapsed folder accumulates into kept set");
        manager.activateTab(out);
        check(model.rowIndexForTab(t1) >= 0
                && model.rowIndexForTab(t2) >= 0
                && model.rowIndexForTab(tFg) >= 0
                && model.rowIndexForTab(t3) == -1
                && model.rowIndexForTab(tBg) == -1,
            "RAV-4: switching away preserves all three kept tabs (t1, t2, tFg)");

        // Re-collapse while t2 is active drops t1 and tFg, keeps only t2.
        manager.activateTab(t2);
        manager.setGroupExpanded(fWork, false);
        check(model.rowIndexForTab(t2) >= 0
                && model.rowIndexForTab(t1) == -1
                && model.rowIndexForTab(tFg) == -1
                && jsonKeptIds(manager.serializeSessionToJson(), fWork) == QVector<int>({ t2 }),
            "RAV-4: re-collapsing while t2 is active replaces kept set with only t2");
        manager.activateTab(out);
        check(model.rowIndexForTab(t2) >= 0 && model.rowIndexForTab(t1) == -1 && model.rowIndexForTab(tFg) == -1,
            "RAV-4: after re-collapse + switch away only t2 stays visible");

        manager.closeTab(tBg);
        manager.closeTab(tFg);

        // Close / move out / move active tab into collapsed folder.
        manager.setGroupExpanded(fWork, true);
        manager.activateTab(t1);
        manager.setGroupExpanded(fWork, false);
        manager.activateTab(t2);
        manager.activateTab(out);
        check(model.rowIndexForTab(t1) >= 0 && model.rowIndexForTab(t2) >= 0,
            "RAV-4: both t1 and t2 kept before close/move pruning");

        manager.closeTab(t1);
        check(manager.tabById(t1) == nullptr
                && model.rowIndexForTab(t2) >= 0
                && jsonKeptIds(manager.serializeSessionToJson(), fWork) == QVector<int>({ t2 }),
            "RAV-4: closing a kept tab prunes it from kept set while preserving remaining kept tabs");

        manager.setTabGroup(t2, QString());
        check(jsonKeptIds(manager.serializeSessionToJson(), fWork).isEmpty(),
            "RAV-4: moving a kept tab out of collapsed folder prunes it from kept set");
        manager.setTabGroup(t2, fWork);
        check(model.rowIndexForTab(t2) == -1,
            "RAV-4: moving pruned tab back into collapsed folder while inactive keeps it hidden");

        // Moving the active outside tab into the collapsed folder keeps it visible after switching away.
        manager.setTabGroup(out, fWork);
        int const out2 = manager.createTab(QStringLiteral("https://out2.example/"), true);
        check(model.rowIndexForTab(out) >= 0
                && model.rowAt(model.rowIndexForTab(out))->isPeek
                && manager.activeTabId() == out2,
            "RAV-4: moving an active tab into a collapsed folder keeps it visible after switching away");
        manager.setGroupExpanded(fWork, false);
        check(model.rowIndexForTab(out) == -1,
            "RAV-4: collapsing again hides moved-in kept tab");
    }

    // 5. Settings modes ("none", "active-and-loaded") & RAV-36 playing/PiP; 6. Nested, Tile Grid, Split View.
    {
        Ravel::RavelConfig cfg(false);
        cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"none\"\n"));

        Ravel::TabManager manager;
        manager.setConfigForTesting(&cfg);
        Ravel::SidebarListModel model;
        model.setConfig(&cfg);
        model.setTabManager(&manager);

        QString const fModes = manager.createGroup(QStringLiteral("Modes"), /*isPinned=*/true);
        int const m1 = manager.createTabInGroup(fModes, QStringLiteral("https://m1.example/"), true);
        int const m2 = manager.createTabInGroup(fModes, QStringLiteral("https://m2.example/"), false);
        int const out = manager.createTab(QStringLiteral("https://out.example/"), false);

        // "none" ("Hide All") mode keeps nothing visible.
        manager.activateTab(m1);
        manager.setGroupExpanded(fModes, false);
        check(model.rowIndexForTab(m1) == -1 && model.rowIndexForTab(m2) == -1,
            "RAV-4: collapsed_group_shows='none' hides active tab");
        manager.activateTab(out);
        manager.activateTab(m2);
        manager.activateTab(out);
        check(model.rowIndexForTab(m1) == -1 && model.rowIndexForTab(m2) == -1,
            "RAV-4: collapsed_group_shows='none' hides kept tabs even after switching away or activating inside");

        // "active-and-loaded" mode adds kept-visible rule (even if kept tab is later unloaded!).
        cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active-and-loaded\"\n"));
        manager.setGroupExpanded(fModes, true);
        manager.activateTab(m1);
        manager.setGroupExpanded(fModes, false);
        manager.activateTab(out);
        manager.setTabLoaded(m1, false);
        manager.setTabLoaded(m2, false);
        check(model.rowIndexForTab(m1) >= 0
                && !model.rowAt(model.rowIndexForTab(m1))->isLoaded
                && model.rowIndexForTab(m2) == -1,
            "RAV-4: active-and-loaded keeps m1 visible even when unloaded while hiding non-kept unloaded m2");
        manager.setTabLoaded(m1, true);
        manager.setTabLoaded(m2, true);

        // Playing audio / PiP (RAV-36) under "active" mode still shows alongside kept tab and hides when stopped.
        cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
        manager.setGroupExpanded(fModes, true);
        manager.activateTab(m1);
        manager.setGroupExpanded(fModes, false);
        manager.activateTab(out);
        manager.setTabAudibleForTesting(m2, true);
        check(model.rowIndexForTab(m1) >= 0 && model.rowIndexForTab(m2) >= 0,
            "RAV-4 + RAV-36: audible non-kept tab shows alongside kept tab under collapsed folder");
        manager.setTabAudibleForTesting(m2, false);
        check(model.rowIndexForTab(m1) >= 0 && model.rowIndexForTab(m2) == -1,
            "RAV-4 + RAV-36: stopping audio hides non-kept tab while kept tab stays visible");

        // Nested subfolder inside collapsed parent folder.
        QString const parentGrp = manager.createGroup(QStringLiteral("Parent"), /*isPinned=*/true);
        QString const subGrp = manager.createGroup(QStringLiteral("Sub"), /*isPinned=*/true, QColor(), parentGrp);
        int const subTab = manager.createTabInGroup(subGrp, QStringLiteral("https://nested.example/"), true);
        manager.setGroupExpanded(parentGrp, false);
        manager.activateTab(out);
        check(model.rowIndexForTab(subTab) >= 0 && model.rowAt(model.rowIndexForTab(subTab))->isPeek,
            "RAV-4: active tab in nested subfolder stays visible when parent collapses and user switches away");
        manager.setGroupExpanded(parentGrp, true);
        manager.setGroupExpanded(parentGrp, false);
        check(model.rowIndexForTab(subTab) == -1,
            "RAV-4: expand -> collapse parent hides nested kept tab");

        // Tile Grid folder (viewMode = "grid") in both main and folder-scoped SidebarListModel.
        QString const gGrid = manager.createGroup(QStringLiteral("GridPack"), /*isPinned=*/true);
        manager.setGroupViewMode(gGrid, QStringLiteral("grid"));
        int const g1 = manager.createTabInGroup(gGrid, QStringLiteral("https://g1.example/"), true);
        int const g2 = manager.createTabInGroup(gGrid, QStringLiteral("https://g2.example/"), false);
        Ravel::SidebarListModel scoped;
        scoped.setConfig(&cfg);
        scoped.setTabManager(&manager);
        scoped.setScopeGroupId(gGrid);
        scoped.setScopePeekOnly(true);

        manager.activateTab(g1);
        manager.setGroupExpanded(gGrid, false);
        manager.activateTab(out);
        int gridRowIdx = model.rowIndexForGroup(gGrid) + 1;
        check(gridRowIdx < model.rowCount()
                && model.rowAt(gridRowIdx)->kind == QStringLiteral("tileGrid")
                && model.rowAt(gridRowIdx)->isPeek
                && model.rowAt(gridRowIdx)->tileCount == 1
                && model.rowIndexForTab(g1) == gridRowIdx
                && model.rowIndexForTab(g2) == -1
                && scoped.rowCount() == 1
                && scoped.rowAt(0)->tabId == g1,
            "RAV-4: collapsed grid folder keeps active g1 tile visible after switching away (main + scoped)");

        manager.activateTab(g2);
        manager.activateTab(out);
        gridRowIdx = model.rowIndexForGroup(gGrid) + 1;
        check(gridRowIdx < model.rowCount()
                && model.rowAt(gridRowIdx)->tileCount == 2
                && model.rowIndexForTab(g1) == gridRowIdx
                && model.rowIndexForTab(g2) == gridRowIdx
                && scoped.rowCount() == 2,
            "RAV-4: activating second tile inside collapsed grid accumulates both tiles in main + scoped models");

        manager.setGroupExpanded(gGrid, false);
        check(model.rowIndexForTab(g1) == -1
                && model.rowIndexForTab(g2) == -1
                && scoped.rowCount() == 0,
            "RAV-4: collapsing grid folder again hides kept tiles");

        // Split View inside collapsed folder keeps split row visible; closing active split pane keeps surviving pane.
        QString const fSplit = manager.createGroup(QStringLiteral("SplitFolder"), /*isPinned=*/false);
        int const sp1 = manager.createTabInGroup(fSplit, QStringLiteral("https://sp1.example/"), false);
        int const sp2 = manager.createTabInGroup(fSplit, QStringLiteral("https://sp2.example/"), true);
        QString const sgId = manager.splitTabs(sp1, sp2);
        check(!sgId.isEmpty(), "RAV-4: split created inside folder");
        manager.activateTab(sp2);
        manager.setGroupExpanded(fSplit, false);
        manager.activateTab(out);
        check(model.rowIndexForTab(sp1) >= 0 && model.rowIndexForTab(sp2) >= 0,
            "RAV-4: collapsed folder keeps split row visible after switching away");
        manager.closeTab(sp2);
        check(manager.tabById(sp2) == nullptr && model.rowIndexForTab(sp1) >= 0,
            "RAV-4: closing one pane of kept split keeps surviving pane visible until next collapse");
        manager.setGroupExpanded(fSplit, false);
        check(model.rowIndexForTab(sp1) == -1,
            "RAV-4: collapsing folder again hides surviving split pane");
    }

    // 7. Restart persistence (session.json round-trip, legacy session upgrade, stale/corrupt cleanup).
    {
        QTemporaryDir tmpDir;
        check(tmpDir.isValid(), "RAV-4: temp dir created for session persistence test");
        QString const sessionPath = tmpDir.filePath(QStringLiteral("session.json"));

        QString fKept;
        QString fExpanded;
        QString fEmpty;
        int k1 = -1;
        int k2 = -1;
        int k3 = -1;
        int e1 = -1;
        int u1 = -1;
        int essId = -1;
        int out = -1;
        QJsonObject savedRoot;

        {
            Ravel::RavelConfig srcCfg(false);
            srcCfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
            Ravel::TabManager src;
            src.setConfigForTesting(&srcCfg);
            src.setSessionPathForTesting(sessionPath);

            fKept = src.createGroup(QStringLiteral("Kept"), /*isPinned=*/true);
            k1 = src.createTabInGroup(fKept, QStringLiteral("https://k1.example/"), true);
            k2 = src.createTabInGroup(fKept, QStringLiteral("https://k2.example/"), false);
            k3 = src.createTabInGroup(fKept, QStringLiteral("https://k3.example/"), false);

            fExpanded = src.createGroup(QStringLiteral("Expanded"), /*isPinned=*/true);
            e1 = src.createTabInGroup(fExpanded, QStringLiteral("https://e1.example/"), false);

            fEmpty = src.createGroup(QStringLiteral("EmptyKept"), /*isPinned=*/true);
            u1 = src.createTabInGroup(fEmpty, QStringLiteral("https://u1.example/"), false);

            essId = src.createTab(QStringLiteral("https://ess.example/"), false);
            src.setTabEssential(essId, true);
            out = src.createTab(QStringLiteral("https://out.example/"), false);

            src.activateTab(k1);
            src.setGroupExpanded(fKept, false);
            src.activateTab(out);
            src.setGroupExpanded(fEmpty, false);
            src.activateTab(k2);
            src.activateTab(out);

            check(src.saveSessionNow(), "RAV-4: saveSessionNow writes session with kept tabs");
            QFile f(sessionPath);
            check(f.open(QIODevice::ReadOnly), "RAV-4: saved session.json is readable");
            savedRoot = QJsonDocument::fromJson(f.readAll()).object();
            check(jsonKeptIds(savedRoot, fKept) == QVector<int>({ k1, k2 })
                    && !findGroupJson(savedRoot, fExpanded).contains(QStringLiteral("collapsedKeptTabIds"))
                    && !findGroupJson(savedRoot, fEmpty).contains(QStringLiteral("collapsedKeptTabIds")),
                "RAV-4: session.json stores collapsedKeptTabIds only for collapsed folders with kept tabs");
        }

        // Restore with deferAllTabs=true under "active" mode: deferred kept tabs remain visible!
        {
            Ravel::RavelConfig dstCfg(false);
            dstCfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
            Ravel::TabManager dst;
            dst.setConfigForTesting(&dstCfg);
            dst.setSessionPathForTesting(sessionPath);
            Ravel::SidebarListModel dstModel;
            dstModel.setConfig(&dstCfg);
            dstModel.setTabManager(&dst);

            check(dst.loadSession(/*deferAllTabs=*/true), "RAV-4: loadSession(deferAllTabs=true) succeeds");
            check(!dst.groupById(fKept)->isExpanded
                    && dst.activeTabId() == out
                    && !dst.tabById(k1)->isLoaded
                    && !dst.tabById(k2)->isLoaded
                    && dstModel.rowIndexForTab(k1) >= 0
                    && dstModel.rowAt(dstModel.rowIndexForTab(k1))->isPeek
                    && dstModel.rowIndexForTab(k2) >= 0
                    && dstModel.rowAt(dstModel.rowIndexForTab(k2))->isPeek
                    && dstModel.rowIndexForTab(k3) == -1
                    && dstModel.rowIndexForTab(u1) == -1,
                "RAV-4: restored collapsed folder keeps deferred k1 & k2 visible under 'active' mode");
            dst.setGroupExpanded(fKept, false);
            check(dstModel.rowIndexForTab(k1) == -1 && dstModel.rowIndexForTab(k2) == -1,
                "RAV-4: collapsing restored folder again hides kept tabs");
        }

        // Restore under "active-and-loaded" mode with deferred tabs -> kept k1 & k2 still shown, k3 hidden.
        {
            Ravel::RavelConfig dstCfg(false);
            dstCfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active-and-loaded\"\n"));
            Ravel::TabManager dst;
            dst.setConfigForTesting(&dstCfg);
            dst.setSessionPathForTesting(sessionPath);
            Ravel::SidebarListModel dstModel;
            dstModel.setConfig(&dstCfg);
            dstModel.setTabManager(&dst);

            check(dst.loadSession(/*deferAllTabs=*/true)
                    && dstModel.rowIndexForTab(k1) >= 0
                    && dstModel.rowIndexForTab(k2) >= 0
                    && dstModel.rowIndexForTab(k3) == -1,
                "RAV-4: restored collapsed folder keeps deferred kept tabs under 'active-and-loaded' mode");
        }

        // Legacy session upgrade: missing collapsedKeptTabIds when active tab is inside collapsed folder.
        {
            QJsonObject legacyRoot = savedRoot;
            legacyRoot.insert(QStringLiteral("activeTabId"), k3);
            QJsonArray wsArr = legacyRoot.value(QStringLiteral("workspaces")).toArray();
            for (int i = 0; i < wsArr.size(); ++i) {
                QJsonObject wsObj = wsArr.at(i).toObject();
                wsObj.insert(QStringLiteral("lastActiveTabId"), k3);
                wsArr[i] = wsObj;
            }
            legacyRoot.insert(QStringLiteral("workspaces"), wsArr);
            QJsonArray grpArr = legacyRoot.value(QStringLiteral("groups")).toArray();
            for (int i = 0; i < grpArr.size(); ++i) {
                QJsonObject gObj = grpArr.at(i).toObject();
                gObj.remove(QStringLiteral("collapsedKeptTabIds"));
                grpArr[i] = gObj;
            }
            legacyRoot.insert(QStringLiteral("groups"), grpArr);

            Ravel::RavelConfig cfg(false);
            cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
            Ravel::TabManager dst;
            dst.setConfigForTesting(&cfg);
            Ravel::SidebarListModel dstModel;
            dstModel.setConfig(&cfg);
            dstModel.setTabManager(&dst);

            check(dst.restoreSessionFromJson(legacyRoot, false)
                    && dst.activeTabId() == k3,
                "RAV-4: legacy session restore activates k3 inside collapsed folder");
            dst.activateTab(out);
            check(dstModel.rowIndexForTab(k3) >= 0 && dstModel.rowIndexForTab(k1) == -1,
                "RAV-4: legacy session without collapsedKeptTabIds still keeps restored active k3 visible on switch away");
        }

        // Stale / corrupt collapsedKeptTabIds cleanup on restore.
        {
            QJsonObject dirtyRoot = savedRoot;
            QJsonArray grpArr = dirtyRoot.value(QStringLiteral("groups")).toArray();
            for (int i = 0; i < grpArr.size(); ++i) {
                QJsonObject gObj = grpArr.at(i).toObject();
                if (gObj.value(QStringLiteral("id")).toString() == fKept)
                    gObj.insert(QStringLiteral("collapsedKeptTabIds"), QJsonArray({ 999999, essId, e1, k1, k1 }));
                else if (gObj.value(QStringLiteral("id")).toString() == fExpanded)
                    gObj.insert(QStringLiteral("collapsedKeptTabIds"), QJsonArray({ e1 }));
                grpArr[i] = gObj;
            }
            dirtyRoot.insert(QStringLiteral("groups"), grpArr);

            Ravel::RavelConfig cfg(false);
            cfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
            Ravel::TabManager dst;
            dst.setConfigForTesting(&cfg);
            Ravel::SidebarListModel dstModel;
            dstModel.setConfig(&cfg);
            dstModel.setTabManager(&dst);

            check(dst.restoreSessionFromJson(dirtyRoot, false),
                "RAV-4: restoreSessionFromJson succeeds with stale/corrupt collapsedKeptTabIds");
            QJsonObject const cleaned = dst.serializeSessionToJson();
            check(jsonKeptIds(cleaned, fKept) == QVector<int>({ k1 })
                    && !findGroupJson(cleaned, fExpanded).contains(QStringLiteral("collapsedKeptTabIds")),
                "RAV-4: stale/invalid/cross-folder/duplicate/expanded collapsedKeptTabIds are pruned on restore");
        }
    }
}

void test_session_backup_and_recovery()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "RAV-73 session: QTemporaryDir created");
    if (!tempDir.isValid())
        return;

    QDate const pinnedToday(2026, 12, 18);
    Ravel::SessionStore::setDateForTesting(pinnedToday);
    QString const sessionPath = tempDir.filePath(QStringLiteral("state/session.json"));
    QString const lastGoodPath = sessionPath + QStringLiteral(".last-good");
    QString const todayStr = pinnedToday.toString(QStringLiteral("yyyy-MM-dd"));
    QString const dailyPath = sessionPath + QStringLiteral(".daily-") + todayStr;

    QByteArray goodBytes;
    QString workWsId;
    QString docsGroupId;
    {
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager src;
        src.setConfigForTesting(&cfg);
        src.setSessionPathForTesting(sessionPath);

        src.createTab(QStringLiteral("https://alpha.example/"), true);
        src.createTab(QStringLiteral("https://beta.example/"), false);
        workWsId = src.createWorkspace(QStringLiteral("Work"));
        src.switchWorkspace(workWsId);
        docsGroupId = src.createGroup(QStringLiteral("Docs"), /*isPinned=*/true);
        src.createTabInGroup(docsGroupId, QStringLiteral("https://docs.example/"), false);
        int const toArchive = src.createTab(QStringLiteral("https://archived.example/"), false);
        qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
        src.setTabLastActiveMsForTesting(toArchive, nowMs - 20LL * 3600LL * 1000LL);
        cfg.loadFromTomlStrings(QStringLiteral("[tabs]\narchive_after = \"12h\"\n"));
        src.runAutoArchivePass(nowMs);

        check(src.saveSessionNow(), "RAV-73 session: initial meaningful session saves cleanly");
        goodBytes = read_file_bytes(sessionPath);

        QFileInfo const lastGoodInfo(lastGoodPath);
        QFileInfo const dailyInfo(dailyPath);
        auto isMode0600 = [](QString const& p) {
            QFile::Permissions const perms = QFile::permissions(p);
            return (perms & QFileDevice::ReadOwner) && (perms & QFileDevice::WriteOwner)
                && !(perms & QFileDevice::ReadGroup) && !(perms & QFileDevice::WriteGroup)
                && !(perms & QFileDevice::ReadOther) && !(perms & QFileDevice::WriteOther);
        };
        check(lastGoodInfo.exists() && read_file_bytes(lastGoodPath) == goodBytes && isMode0600(lastGoodPath),
            "RAV-73 session: meaningful save writes 0600 .last-good backup");
        check(dailyInfo.exists() && read_file_bytes(dailyPath) == goodBytes && isMode0600(dailyPath),
            "RAV-73 session: meaningful save writes 0600 .daily-YYYY-MM-DD backup");
    }

    // Fresh empty session (single blank welcome tab, default Space) must NEVER overwrite good backups!
    {
        QString const emptyPath = tempDir.filePath(QStringLiteral("preserve/session.json"));
        QDir().mkpath(QFileInfo(emptyPath).absolutePath());
        QFile lg(emptyPath + QStringLiteral(".last-good"));
        if (lg.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            lg.write(goodBytes);
            lg.close();
        }
        QFile dy(emptyPath + QStringLiteral(".daily-") + todayStr);
        if (dy.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            dy.write(goodBytes);
            dy.close();
        }

        Ravel::TabManager fresh;
        fresh.setSessionPathForTesting(emptyPath);
        fresh.createTab(QString(), true); // single blank welcome tab
        check(fresh.saveSessionNow(), "RAV-73 session: fresh empty session saves to session.json");
        check(read_file_bytes(emptyPath + QStringLiteral(".last-good")) == goodBytes
                && read_file_bytes(emptyPath + QStringLiteral(".daily-") + todayStr) == goodBytes,
            "RAV-73 session: saving a fresh empty session never overwrites existing good backups");
    }

    // Corrupt session.json -> quarantines damaged file and auto-restores from .last-good with notice!
    {
        QFile f(sessionPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write("{corrupt-truncated");
        f.close();

        Ravel::RavelConfig cfg(false);
        Ravel::TabManager dst;
        dst.setConfigForTesting(&cfg);
        dst.setSessionPathForTesting(sessionPath);
        bool const loaded = dst.loadSession(/*deferAllTabs=*/true);
        QString const damaged1 = sessionPath + QStringLiteral(".damaged-") + todayStr;
        check(loaded && QFileInfo::exists(damaged1)
                && read_file_bytes(damaged1) == QByteArray("{corrupt-truncated")
                && read_file_bytes(sessionPath) == goodBytes
                && dst.workspaceById(workWsId) != nullptr
                && dst.groupById(docsGroupId) != nullptr
                && dst.archivedCount() == 1
                && dst.property("sessionNotice").toString() == QStringLiteral("Your tabs were restored from a backup."),
            "RAV-73 session: corrupt session.json is quarantined and auto-restored from .last-good with user notice");

        // Corrupt a second time on the same day -> preserves damaged1 and writes damaged-2, plus
        // empty file counts as damaged too!
        QFile f2(sessionPath);
        if (f2.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f2.write("");
        f2.close();
        Ravel::TabManager dst2;
        dst2.setConfigForTesting(&cfg);
        dst2.setSessionPathForTesting(sessionPath);
        bool const loaded2 = dst2.loadSession(/*deferAllTabs=*/true);
        QString const damaged2 = sessionPath + QStringLiteral(".damaged-") + todayStr + QStringLiteral("-2");
        check(loaded2 && QFileInfo::exists(damaged1) && QFileInfo::exists(damaged2)
                && read_file_bytes(damaged1) == QByteArray("{corrupt-truncated")
                && read_file_bytes(damaged2).isEmpty()
                && read_file_bytes(sessionPath) == goodBytes,
            "RAV-73 session: second damage on same day creates unique -2 quarantine file and still restores");
    }

    // Corrupt BOTH session.json AND .last-good -> falls back to newest .daily-* backup!
    {
        QFile f(sessionPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write("bad-primary");
        f.close();
        QFile lg(lastGoodPath);
        if (lg.open(QIODevice::WriteOnly | QIODevice::Truncate))
            lg.write("bad-last-good");
        lg.close();

        Ravel::RavelConfig cfg(false);
        Ravel::TabManager dst;
        dst.setConfigForTesting(&cfg);
        dst.setSessionPathForTesting(sessionPath);
        bool const loaded = dst.loadSession(/*deferAllTabs=*/true);
        check(loaded && read_file_bytes(sessionPath) == goodBytes
                && dst.workspaceById(workWsId) != nullptr
                && dst.groupById(docsGroupId) != nullptr
                && dst.archivedCount() == 1
                && dst.property("sessionNotice").toString() == QStringLiteral("Your tabs were restored from a backup."),
            "RAV-73 session: falls back to .daily-* backup when both session.json and .last-good are damaged");
    }

    // 7-day daily rotation: at most kMaxDailyBackups (5) newest .daily-* files are kept!
    {
        QString const rotPath = tempDir.filePath(QStringLiteral("rotation/session.json"));
        Ravel::TabManager rotMgr;
        rotMgr.setSessionPathForTesting(rotPath);
        rotMgr.createTab(QStringLiteral("https://rot.example/"), true);

        QDate const baseDate(2026, 12, 10);
        for (int day = 0; day < 7; ++day) {
            Ravel::SessionStore::setDateForTesting(baseDate.addDays(day));
            rotMgr.createTab(QStringLiteral("https://rot-%1.example/").arg(day), false);
            rotMgr.saveSessionNow();
        }
        Ravel::SessionStore::setDateForTesting(pinnedToday);

        int dailyCount = 0;
        for (int day = 0; day < 7; ++day) {
            bool const exists = QFileInfo::exists(Ravel::SessionStore::dailyBackupPath(rotPath, baseDate.addDays(day)));
            if (exists)
                ++dailyCount;
            if (day < 2)
                check(!exists, "RAV-73 session: old daily backup beyond 5-day cap is pruned");
            else
                check(exists, "RAV-73 session: newest 5 daily backups are retained");
        }
        check(dailyCount == Ravel::SessionStore::kMaxDailyBackups,
            "RAV-73 session: daily rotation keeps exactly kMaxDailyBackups (5) files");
    }

    // Downgrade protection: newer schema version (99) is never destroyed or overwritten!
    {
        QString const newerPath = tempDir.filePath(QStringLiteral("downgrade/session.json"));
        QDir().mkpath(QFileInfo(newerPath).absolutePath());

        // Case A: newer version still has readable tabs array -> loads tabs, write-protects file on disk
        QByteArray const newerReadable = R"({"version":99,"tabs":[{"id":1,"url":"https://newer.example/"}]})";
        {
            QFile f(newerPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                f.write(newerReadable);
        }
        Ravel::TabManager older;
        older.setSessionPathForTesting(newerPath);
        older.setAutoSaveEnabled(true);
        bool const loadedReadable = older.loadSession(/*deferAllTabs=*/true);
        older.createTab(QStringLiteral("https://should-not-overwrite.example/"), false);
        bool const saveBlocked = !older.saveSessionNow();
        older.saveSessionInBackground();
        older.waitForSessionWrites(2000);
        bool const noticeSet = older.property("sessionNotice").toString()
            .contains(QStringLiteral("won't overwrite them and changes made now won't be kept"));
        older.clearSessionNotice();
        check(loadedReadable && older.rowCount() == 2
                && older.tabById(1) != nullptr
                && older.tabById(1)->url == QStringLiteral("https://newer.example/")
                && older.property("sessionWriteProtected").toBool()
                && noticeSet
                && older.property("sessionNotice").toString().isEmpty()
                && saveBlocked
                && read_file_bytes(newerPath) == newerReadable
                && !QFileInfo::exists(newerPath + QStringLiteral(".bak"))
                && !QFileInfo::exists(newerPath + QStringLiteral(".damaged-") + todayStr),
            "RAV-73 session: downgrade with readable tabs loads them and write-protects newer session.json");

        // Case B: opaque future format without tabs array -> returns false, still write-protects newer file!
        QByteArray const newerOpaque = R"({"version":99,"format":"future-opaque"})";
        {
            QFile f(newerPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                f.write(newerOpaque);
        }
        Ravel::TabManager olderOpaque;
        olderOpaque.setSessionPathForTesting(newerPath);
        bool const loadedOpaque = olderOpaque.loadSession(/*deferAllTabs=*/true);
        olderOpaque.createTab(QStringLiteral("https://fresh.example/"), true);
        bool const opaqueSaveBlocked = !olderOpaque.saveSessionNow();
        check(!loadedOpaque && olderOpaque.property("sessionWriteProtected").toBool()
                && opaqueSaveBlocked && read_file_bytes(newerPath) == newerOpaque,
            "RAV-73 session: downgrade with opaque newer format keeps newer session.json untouched on disk");
    }

    // Nit 7: damaged backups cap at kMaxDamagedBackups (5) newest files without losing newest.
    {
        QString const capPath = tempDir.filePath(QStringLiteral("cap-damaged/session.json"));
        QDir().mkpath(QFileInfo(capPath).absolutePath());
        for (int n = 1; n <= 7; ++n) {
            QFile f(capPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(QByteArray("{bad-") + QByteArray::number(n));
                f.close();
            }
            check(Ravel::SessionStore::quarantineDamagedFile(capPath),
                "RAV-73 session: quarantine damaged file succeeds within loop");
        }
        QStringList const remaining = Ravel::SessionStore::listDamagedFiles(capPath);
        check(remaining.size() == Ravel::SessionStore::kMaxDamagedBackups
                && !QFileInfo::exists(capPath + QStringLiteral(".damaged-") + todayStr)
                && !QFileInfo::exists(capPath + QStringLiteral(".damaged-") + todayStr + QStringLiteral("-2"))
                && QFileInfo::exists(capPath + QStringLiteral(".damaged-") + todayStr + QStringLiteral("-3"))
                && QFileInfo::exists(capPath + QStringLiteral(".damaged-") + todayStr + QStringLiteral("-7")),
            "RAV-73 session: .damaged-* files cap at 5 newest and prune oldest copies");
    }

    // Nit 9: legacy session.json.bak is offered as a last-resort restore candidate.
    {
        QString const bakRestorePath = tempDir.filePath(QStringLiteral("legacy-bak/session.json"));
        QDir().mkpath(QFileInfo(bakRestorePath).absolutePath());
        {
            QFile f(bakRestorePath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write("{corrupt-current");
                f.close();
            }
            QFile bak(bakRestorePath + QStringLiteral(".bak"));
            if (bak.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                bak.write(goodBytes);
                bak.close();
            }
        }
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager dstBak;
        dstBak.setConfigForTesting(&cfg);
        dstBak.setSessionPathForTesting(bakRestorePath);
        check(dstBak.loadSession(/*deferAllTabs=*/true)
                && read_file_bytes(bakRestorePath) == goodBytes
                && dstBak.workspaceById(workWsId) != nullptr
                && dstBak.property("sessionNotice").toString() == QStringLiteral("Your tabs were restored from a backup."),
            "RAV-73 session: falls back to legacy session.json.bak when .last-good and .daily-* are absent");
    }

    Ravel::SessionStore::setDateForTesting(QDate());
}

void test_before_unload_close_and_quit()
{
    auto pumpForMs = [](int ms) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (elapsed.elapsed() < ms)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    };
    auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
        QElapsedTimer elapsed;
        elapsed.start();
        while (!pred() && elapsed.elapsed() < timeoutMs)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        return pred();
    };

    // 1. Single-tab Stay / Leave / timeout / watchdog-pause / Automation Space / non-live sync close
    {
        Ravel::RavelConfig cfg(false);
        cfg.setAutomationEnabled(true);
        Ravel::TabManager mgr;
        mgr.setConfigForTesting(&cfg);
        mgr.setCloseTimeoutMsForTesting(60);

        QSet<int> liveTabs;
        QSet<int> needsCheckTabs;
        QVector<int> closeRequests;
        QVector<QPair<int, bool>> answers;
        mgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return liveTabs.contains(tid); },
            .needsBeforeUnloadCheck = [&](int tid) { return needsCheckTabs.contains(tid); },
            .requestClose = [&](int tid) { closeRequests.append(tid); },
            .requestClosePreflight = {},
            .requestCloseWithoutPrompting = {},
            .answerBeforeUnload = [&](int tid, bool leave) { answers.append({ tid, leave }); },
            .restoreDrainedTab = {},
        });

        QVector<int> promptedTabs;
        QObject::connect(&mgr, &Ravel::TabManager::beforeUnloadPromptShown, &mgr, [&](int tid) {
            promptedTabs.append(tid);
        });

        int const tabA = mgr.createTab(QStringLiteral("https://app.example/form"), true);
        int const tabB = mgr.createTab(QStringLiteral("https://other.example/"), true);
        liveTabs.insert(tabA);
        liveTabs.insert(tabB);
        needsCheckTabs.insert(tabA);
        needsCheckTabs.insert(tabB);
        check(mgr.activeTabId() == tabB, "RAV-73 beforeunload setup: tabB is initially active");

        // Closing inactive tabA defers removal, switches focus when beforeunload prompts,
        // pauses watchdog while user is reading prompt, and Stay keeps tabA alive.
        check(mgr.requestCloseTab(tabA), "RAV-73 beforeunload: requestCloseTab returns true");
        check(closeRequests == QVector<int> { tabA } && mgr.tabById(tabA) != nullptr,
            "RAV-73 beforeunload: live tab is not removed before engine closes it");
        mgr.notifyBeforeUnloadRequestedForTesting(tabA);
        check(mgr.activeTabId() == tabA && promptedTabs == QVector<int> { tabA },
            "RAV-73 beforeunload: prompting tab becomes active and emits beforeUnloadPromptShown");
        pumpForMs(140);
        check(mgr.tabById(tabA) != nullptr,
            "RAV-73 beforeunload: watchdog pauses while user is viewing Leave/Stay prompt");

        bool const stayed = mgr.answerBeforeUnload(tabA, false);
        pumpForMs(120);
        check(stayed && answers == QVector<QPair<int, bool>> { { tabA, false } }
                && mgr.tabById(tabA) != nullptr,
            "RAV-73 beforeunload: clicking Stay keeps tab open and cancels close watchdog");

        // Leave waits for engine on_close (pagehide/unload finished), then removes tabA.
        closeRequests.clear();
        answers.clear();
        check(mgr.requestCloseTab(tabA), "RAV-73 beforeunload: second close request starts");
        mgr.notifyBeforeUnloadRequestedForTesting(tabA);
        bool const left = mgr.answerBeforeUnload(tabA, true);
        check(left && answers == QVector<QPair<int, bool>> { { tabA, true } }
                && mgr.tabById(tabA) != nullptr,
            "RAV-73 beforeunload: clicking Leave notifies engine before removing tab");
        mgr.notifyEngineClosedForTesting(tabA);
        check(mgr.tabById(tabA) == nullptr,
            "RAV-73 beforeunload: engine close completion removes tab");

        // Hung page timeout: never answers close -> watchdog force-closes it.
        int const tabHung = mgr.createTab(QStringLiteral("https://hang.example/"), false);
        liveTabs.insert(tabHung);
        needsCheckTabs.insert(tabHung);
        check(mgr.requestCloseTab(tabHung) && mgr.tabById(tabHung) != nullptr,
            "RAV-73 beforeunload: hung tab waits initially");
        bool const hungClosed = waitUntil([&]() { return mgr.tabById(tabHung) == nullptr; }, 500);
        check(hungClosed, "RAV-73 beforeunload: hung page times out and closes automatically");

        // Automation Space / agent-opened tab must switch Space and show prompt when user closes it.
        QString const personalWs = mgr.activeWorkspaceId();
        QString const autoWs = mgr.ensureAutomationSpace();
        int const agentTab = mgr.createAgentTab(autoWs, QStringLiteral("https://agent.example/draft"));
        liveTabs.insert(agentTab);
        needsCheckTabs.insert(agentTab);
        check(mgr.activeWorkspaceId() == personalWs, "RAV-73 beforeunload: stays in personal Space initially");
        check(mgr.requestCloseTab(agentTab), "RAV-73 beforeunload: requestCloseTab on agent tab accepted");
        mgr.notifyBeforeUnloadRequestedForTesting(agentTab);
        check(mgr.activeWorkspaceId() == autoWs && mgr.activeTabId() == agentTab
                && promptedTabs.last() == agentTab,
            "RAV-73 beforeunload: closing Automation Space tab switches Space and shows prompt");
        check(mgr.answerBeforeUnload(agentTab, true), "RAV-73 beforeunload: Leave on agent tab answers engine");
        mgr.notifyEngineClosedForTesting(agentTab);
        check(mgr.tabById(agentTab) == nullptr, "RAV-73 beforeunload: agent tab closes on engine confirmation");

        // Clean live tab with needsBeforeUnloadCheck == false must close SYNCHRONOUSLY even if engine never replies (hung clean page)!
        int const cleanHungTab = mgr.createTab(QStringLiteral("https://clean-hung.example/"), true);
        liveTabs.insert(cleanHungTab);
        // Intentionally NOT in needsCheckTabs, and requestClose hook never calls notifyEngineClosedForTesting.
        closeRequests.clear();
        check(mgr.requestCloseTab(cleanHungTab)
                && closeRequests == QVector<int> { cleanHungTab }
                && mgr.tabById(cleanHungTab) == nullptr,
            "RAV-73 beforeunload: live tab without beforeunload handler closes synchronously after detached requestClose");

        // Should-fix #4: prompt dismissed without explicit answer (e.g. on_load_start) clears stuck pending state
        int const stuckTab = mgr.createTab(QStringLiteral("https://dismiss-mid-close.example/"), true);
        liveTabs.insert(stuckTab);
        needsCheckTabs.insert(stuckTab);
        closeRequests.clear();
        check(mgr.requestCloseTab(stuckTab) && mgr.tabById(stuckTab) != nullptr,
            "RAV-73 beforeunload: close starts normally before prompt dismissal");
        mgr.notifyBeforeUnloadRequestedForTesting(stuckTab);
        mgr.notifyBeforeUnloadDismissedForTesting(stuckTab);
        closeRequests.clear();
        check(mgr.requestCloseTab(stuckTab) && closeRequests == QVector<int> { stuckTab },
            "RAV-73 beforeunload: prompt dismissal without answer allows re-closing tab immediately");
        mgr.notifyEngineClosedForTesting(stuckTab);
        check(mgr.tabById(stuckTab) == nullptr,
            "RAV-73 beforeunload: re-closed tab after dismissal closes cleanly");

        // Non-live / unloaded / internal tabs close synchronously without invoking requestClose.
        mgr.switchWorkspace(personalWs);
        int const internalTab = mgr.openSettings(QString());
        int const unloadedTab = mgr.createTab(QStringLiteral("https://sleeping.example/"), false);
        closeRequests.clear();
        check(mgr.requestCloseTab(internalTab) && mgr.tabById(internalTab) == nullptr,
            "RAV-73 beforeunload: internal tab closes synchronously");
        check(mgr.requestCloseTab(unloadedTab) && mgr.tabById(unloadedTab) == nullptr,
            "RAV-73 beforeunload: unloaded/non-live tab closes synchronously");
        check(closeRequests.isEmpty(),
            "RAV-73 beforeunload: unloaded and internal tabs never invoke beforeunload close");
    }

    // 2. Multi-tab prepareWindowClose(): Stay cancels, Leave+Leave drains without clearing m_tabs
    {
        QTemporaryDir tempDir;
        QString const sessionPath = tempDir.filePath(QStringLiteral("quit/session.json"));
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager quitMgr;
        quitMgr.setConfigForTesting(&cfg);
        quitMgr.setSessionPathForTesting(sessionPath);
        quitMgr.setCloseTimeoutMsForTesting(120);

        QSet<int> liveTabs;
        QSet<int> needsCheckTabs;
        QVector<int> preflightRequests;
        QVector<int> withoutPromptRequests;
        QVector<QPair<int, bool>> answers;
        quitMgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return liveTabs.contains(tid); },
            .needsBeforeUnloadCheck = [&](int tid) { return needsCheckTabs.contains(tid); },
            .requestClose = {},
            .requestClosePreflight = [&](int tid) { preflightRequests.append(tid); },
            .requestCloseWithoutPrompting = [&](int tid) { withoutPromptRequests.append(tid); },
            .answerBeforeUnload = [&](int tid, bool leave) { answers.append({ tid, leave }); },
            .restoreDrainedTab = {},
        });

        int approvedCount = 0;
        int cancelledCount = 0;
        QObject::connect(&quitMgr, &Ravel::TabManager::windowCloseApproved, &quitMgr, [&]() { ++approvedCount; });
        QObject::connect(&quitMgr, &Ravel::TabManager::windowCloseCancelled, &quitMgr, [&]() { ++cancelledCount; });

        int const q1 = quitMgr.createTab(QStringLiteral("https://quit1.example/"), true);
        int const q2 = quitMgr.createTab(QStringLiteral("https://quit2.example/"), true);
        int const q3 = quitMgr.createTab(QStringLiteral("https://quit3-clean.example/"), false);
        quitMgr.activateTab(q1);
        liveTabs.insert(q1);
        liveTabs.insert(q2);
        liveTabs.insert(q3);
        needsCheckTabs.insert(q1);
        needsCheckTabs.insert(q2);
        // q3 intentionally omitted from needsCheckTabs (no beforeunload handler), still needs pagehide drain.

        // Cancel flow: q1 Leave -> q2 Stay -> windowCloseCancelled, zero drain calls, all tabs kept.
        check(!quitMgr.prepareWindowClose(), "RAV-73 quit: prepareWindowClose returns false while live tabs exist");
        check(preflightRequests == QVector<int> { q1 },
            "RAV-73 quit: preflight starts with active tab q1");
        quitMgr.notifyBeforeUnloadRequestedForTesting(q1);
        check(quitMgr.answerBeforeUnload(q1, true), "RAV-73 quit: Leave on q1 succeeds");
        quitMgr.notifyPreflightCompletedForTesting(q1, true);
        check(preflightRequests == QVector<int> { q1, q2 },
            "RAV-73 quit: preflight advances to q2 after q1 Leave");
        quitMgr.notifyBeforeUnloadRequestedForTesting(q2);
        check(quitMgr.activeTabId() == q2,
            "RAV-73 quit: preflight activates prompting tab q2 so prompt is visible");
        check(quitMgr.answerBeforeUnload(q2, false), "RAV-73 quit: Stay on q2 succeeds");
        quitMgr.notifyPreflightCompletedForTesting(q2, false);
        check(cancelledCount == 1 && approvedCount == 0 && withoutPromptRequests.isEmpty()
                && quitMgr.tabById(q1) && quitMgr.tabById(q2) && quitMgr.tabById(q3),
            "RAV-73 quit: Stay cancels window close cleanly without draining or losing tabs");

        // Approve flow: q1 Leave -> q2 Leave (skips clean q3 preflight) -> drains q1, q2, q3
        // -> keeps all 3 tabs in m_tabs so saveSessionNow() saves them -> windowCloseApproved.
        preflightRequests.clear();
        quitMgr.activateTab(q1);
        check(!quitMgr.prepareWindowClose(), "RAV-73 quit: second prepareWindowClose starts preflight");
        check(preflightRequests == QVector<int> { q1 }, "RAV-73 quit: second run starts with q1");
        quitMgr.notifyPreflightCompletedForTesting(q1, true);
        check(preflightRequests == QVector<int> { q1, q2 }, "RAV-73 quit: advances to q2");
        quitMgr.notifyPreflightCompletedForTesting(q2, true);
        check(!preflightRequests.contains(q3),
            "RAV-73 quit: skips preflight on clean tab q3 with needsBeforeUnloadCheck == false");
        check(withoutPromptRequests.contains(q1) && withoutPromptRequests.contains(q2)
                && withoutPromptRequests.contains(q3) && withoutPromptRequests.size() == 3,
            "RAV-73 quit: drain fires close-without-prompting (pagehide/unload) on all 3 live tabs");
        check(approvedCount == 0, "RAV-73 quit: does not approve close until live tabs drain");

        quitMgr.notifyEngineClosedForTesting(q1);
        quitMgr.notifyEngineClosedForTesting(q2);
        check(approvedCount == 0, "RAV-73 quit: waits for final tab q3 before approving");
        quitMgr.notifyEngineClosedForTesting(q3);
        check(approvedCount == 1 && quitMgr.rowCount() == 3
                && quitMgr.tabById(q1) && quitMgr.tabById(q2) && quitMgr.tabById(q3)
                && quitMgr.prepareWindowClose(),
            "RAV-73 quit: approves window close after drain while preserving tabs for aboutToQuit save");

        check(quitMgr.saveSessionNow(), "RAV-73 quit: saveSessionNow succeeds after drain");
        QFile sf(sessionPath);
        QByteArray const savedBytes = sf.open(QIODevice::ReadOnly) ? sf.readAll() : QByteArray();
        QJsonDocument const savedDoc = QJsonDocument::fromJson(savedBytes);
        check(savedDoc.object().value(QStringLiteral("tabs")).toArray().size() == 3,
            "RAV-73 quit: session on disk preserves all 3 drained tabs");
    }

    // 3. Multi-tab quit timeout & auto-archive protection while close prompt pending
    {
        Ravel::TabManager hangQuitMgr;
        hangQuitMgr.setCloseTimeoutMsForTesting(50);
        QSet<int> liveTabs;
        QVector<int> withoutPromptRequests;
        hangQuitMgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return liveTabs.contains(tid); },
            .needsBeforeUnloadCheck = [](int) { return true; },
            .requestClose = {},
            .requestClosePreflight = [](int) {},
            .requestCloseWithoutPrompting = [&](int tid) { withoutPromptRequests.append(tid); },
            .answerBeforeUnload = {},
            .restoreDrainedTab = {},
        });
        int approvedCount = 0;
        QObject::connect(&hangQuitMgr, &Ravel::TabManager::windowCloseApproved, &hangQuitMgr, [&]() { ++approvedCount; });
        int const h1 = hangQuitMgr.createTab(QStringLiteral("https://hang1.example/"), true);
        int const h2 = hangQuitMgr.createTab(QStringLiteral("https://hang2.example/"), false);
        liveTabs.insert(h1);
        liveTabs.insert(h2);
        check(!hangQuitMgr.prepareWindowClose(), "RAV-73 quit timeout: starts async preflight");
        check(waitUntil([&]() { return approvedCount == 1; }, 600),
            "RAV-73 quit timeout: hung preflight tabs time out and approve window close");

        // Hung drain timeout test
        Ravel::TabManager drainHangMgr;
        drainHangMgr.setCloseTimeoutMsForTesting(50);
        QSet<int> drainLive;
        drainHangMgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return drainLive.contains(tid); },
            .needsBeforeUnloadCheck = [](int) { return true; },
            .requestClose = {},
            .requestClosePreflight = [&](int tid) {
                QTimer::singleShot(0, &drainHangMgr, [&, tid]() { drainHangMgr.notifyPreflightCompletedForTesting(tid, true); });
            },
            .requestCloseWithoutPrompting = {},
            .answerBeforeUnload = {},
            .restoreDrainedTab = {},
        });
        int drainApproved = 0;
        QObject::connect(&drainHangMgr, &Ravel::TabManager::windowCloseApproved, &drainHangMgr, [&]() { ++drainApproved; });
        int const d1 = drainHangMgr.createTab(QStringLiteral("https://drain-hang.example/"), true);
        drainLive.insert(d1);
        check(!drainHangMgr.prepareWindowClose(), "RAV-73 quit drain timeout: starts preflight");
        check(waitUntil([&]() { return drainApproved == 1; }, 600) && drainHangMgr.tabById(d1) != nullptr,
            "RAV-73 quit drain timeout: hung drain times out, approves close, and preserves tab");

        // Auto-archive protection while pending single-tab close prompt
        Ravel::RavelConfig cfg(false);
        cfg.setArchiveAfter(QStringLiteral("1h"));
        Ravel::TabManager archMgr;
        archMgr.setConfigForTesting(&cfg);
        archMgr.setCloseTimeoutMsForTesting(500);
        QSet<int> archLive;
        archMgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return archLive.contains(tid); },
            .needsBeforeUnloadCheck = [](int) { return true; },
            .requestClose = {},
            .requestClosePreflight = {},
            .requestCloseWithoutPrompting = {},
            .answerBeforeUnload = {},
            .restoreDrainedTab = {},
        });
        int const archTab = archMgr.createTab(QStringLiteral("https://unsaved-form.example/"), false);
        int const otherTab = archMgr.createTab(QStringLiteral("https://active.example/"), true);
        archLive.insert(archTab);
        archLive.insert(otherTab);
        qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
        archMgr.setTabLastActiveMsForTesting(archTab, nowMs - 2LL * 3600LL * 1000LL);
        check(archMgr.requestCloseTab(archTab), "RAV-73 archive guard: pending close accepted");
        archMgr.notifyBeforeUnloadRequestedForTesting(archTab);
        archMgr.activateTab(otherTab);
        int const archived = archMgr.runAutoArchivePass(nowMs);
        check(archived == 0 && archMgr.tabById(archTab) != nullptr,
            "RAV-73 archive guard: auto-archive skips tab with pending beforeunload close");
        archMgr.answerBeforeUnload(archTab, false);
    }

    // 4. Bulk closes (stack, split, group, Clear Today, Space) & Restart-to-update callback preflight/drain
    {
        Ravel::RavelConfig cfg(false);
        Ravel::TabManager bulkMgr;
        bulkMgr.setConfigForTesting(&cfg);
        bulkMgr.setCloseTimeoutMsForTesting(120);

        QSet<int> liveTabs;
        QSet<int> needsCheckTabs;
        QVector<int> closeRequests;
        QVector<int> preflightRequests;
        QVector<int> withoutPromptRequests;
        bulkMgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return liveTabs.contains(tid); },
            .needsBeforeUnloadCheck = [&](int tid) { return needsCheckTabs.contains(tid); },
            .requestClose = [&](int tid) { closeRequests.append(tid); },
            .requestClosePreflight = [&](int tid) { preflightRequests.append(tid); },
            .requestCloseWithoutPrompting = [&](int tid) { withoutPromptRequests.append(tid); },
            .answerBeforeUnload = {},
            .restoreDrainedTab = {},
        });

        int bulkCancelledCount = 0;
        QObject::connect(&bulkMgr, &Ravel::TabManager::bulkCloseCancelled, &bulkMgr, [&]() { ++bulkCancelledCount; });

        // Stack: clean stack closes synchronously (firing detached requestClose on members);
        // dirty stack asks, Stay cancels all members, Leave drains & removes stack.
        int const sClean1 = bulkMgr.createTab(QStringLiteral("https://s1.example/"), true);
        int const sClean2 = bulkMgr.createTab(QStringLiteral("https://s2.example/"), false);
        bulkMgr.setTabPinned(sClean1, true);
        bulkMgr.setTabPinned(sClean2, true);
        liveTabs.insert(sClean1);
        liveTabs.insert(sClean2);
        QString const cleanStackId = bulkMgr.stackTabs(sClean1, sClean2);
        closeRequests.clear();
        check(!cleanStackId.isEmpty() && bulkMgr.requestCloseStack(cleanStackId)
                && closeRequests.contains(sClean1) && closeRequests.contains(sClean2)
                && bulkMgr.stackById(cleanStackId) == nullptr
                && bulkMgr.tabById(sClean1) == nullptr && bulkMgr.tabById(sClean2) == nullptr,
            "RAV-73 bulk: clean stack closes synchronously while firing detached requestClose");

        int const sDirty = bulkMgr.createTab(QStringLiteral("https://sd.example/"), true);
        int const sBuddy = bulkMgr.createTab(QStringLiteral("https://sb.example/"), false);
        bulkMgr.setTabPinned(sDirty, true);
        bulkMgr.setTabPinned(sBuddy, true);
        liveTabs.insert(sDirty);
        liveTabs.insert(sBuddy);
        needsCheckTabs.insert(sDirty);
        QString const dirtyStackId = bulkMgr.stackTabs(sDirty, sBuddy);
        preflightRequests.clear();
        withoutPromptRequests.clear();
        check(!dirtyStackId.isEmpty() && bulkMgr.requestCloseStack(dirtyStackId) && preflightRequests == QVector<int> { sDirty },
            "RAV-73 bulk: dirty stack starts preflight on dirty member");
        bulkMgr.notifyPreflightCompletedForTesting(sDirty, false);
        check(bulkCancelledCount == 1 && bulkMgr.stackById(dirtyStackId) != nullptr
                && bulkMgr.tabById(sDirty) != nullptr && bulkMgr.tabById(sBuddy) != nullptr,
            "RAV-73 bulk: Stay on dirty stack cancels close and preserves all stack members");

        preflightRequests.clear();
        closeRequests.clear();
        withoutPromptRequests.clear();
        check(bulkMgr.requestCloseStack(dirtyStackId), "RAV-73 bulk: second stack close accepted");
        bulkMgr.notifyPreflightCompletedForTesting(sDirty, true);
        check(withoutPromptRequests == QVector<int> { sDirty } && closeRequests.contains(sBuddy)
                && bulkMgr.tabById(sDirty) != nullptr,
            "RAV-73 bulk: Leave on stack drains dirty member and detaches clean buddy");
        bulkMgr.notifyEngineClosedForTesting(sDirty);
        check(bulkMgr.stackById(dirtyStackId) == nullptr
                && bulkMgr.tabById(sDirty) == nullptr && bulkMgr.tabById(sBuddy) == nullptr,
            "RAV-73 bulk: stack removes cleanly after drain completes");

        // Folder / group close with dirty member: Stay cancels, Leave drains & removes folder.
        QString const grpId = bulkMgr.createGroup(QStringLiteral("UnsavedFolder"), /*isPinned=*/true);
        int const gTab = bulkMgr.createTabInGroup(grpId, QStringLiteral("https://folder-dirty.example/"), true);
        liveTabs.insert(gTab);
        needsCheckTabs.insert(gTab);
        preflightRequests.clear();
        withoutPromptRequests.clear();
        check(bulkMgr.requestCloseGroup(grpId) && preflightRequests == QVector<int> { gTab },
            "RAV-73 bulk: requestCloseGroup prompts dirty member");
        bulkMgr.notifyPreflightCompletedForTesting(gTab, false);
        check(bulkCancelledCount == 2 && bulkMgr.groupById(grpId) != nullptr && bulkMgr.tabById(gTab) != nullptr,
            "RAV-73 bulk: Stay cancels folder close cleanly");
        check(bulkMgr.requestCloseGroup(grpId), "RAV-73 bulk: retry folder close accepted");
        bulkMgr.notifyPreflightCompletedForTesting(gTab, true);
        bulkMgr.notifyEngineClosedForTesting(gTab);
        check(bulkMgr.groupById(grpId) == nullptr && bulkMgr.tabById(gTab) == nullptr,
            "RAV-73 bulk: Leave drains and removes folder");

        // Clear Today with inactive dirty Today tab & active pinned tab:
        // Stay preserves Today tab; Leave prompts on dirty Today tab, archives it, and restores active pinned tab.
        QString const pinnedGrp = bulkMgr.createGroup(QStringLiteral("Pinned"), /*isPinned=*/true);
        int const activePinned = bulkMgr.createTabInGroup(pinnedGrp, QStringLiteral("https://pinned.example/"), true);
        int const dirtyToday = bulkMgr.createTab(QStringLiteral("https://today-dirty.example/"), false);
        bulkMgr.activateTab(activePinned);
        liveTabs.insert(activePinned);
        liveTabs.insert(dirtyToday);
        needsCheckTabs.insert(dirtyToday);
        preflightRequests.clear();
        withoutPromptRequests.clear();
        check(bulkMgr.requestClearTodayTabs() && preflightRequests == QVector<int> { dirtyToday },
            "RAV-73 bulk: requestClearTodayTabs asks beforeunload on inactive dirty Today tab");
        bulkMgr.notifyBeforeUnloadRequestedForTesting(dirtyToday);
        bulkMgr.notifyPreflightCompletedForTesting(dirtyToday, false);
        check(bulkCancelledCount == 3 && bulkMgr.tabById(dirtyToday) != nullptr,
            "RAV-73 bulk: Stay cancels Clear Today and keeps dirty Today tab open");
        bulkMgr.activateTab(activePinned);
        check(bulkMgr.requestClearTodayTabs(), "RAV-73 bulk: second requestClearTodayTabs accepted");
        bulkMgr.notifyBeforeUnloadRequestedForTesting(dirtyToday);
        bulkMgr.notifyPreflightCompletedForTesting(dirtyToday, true);
        bulkMgr.notifyEngineClosedForTesting(dirtyToday);
        check(bulkMgr.tabById(dirtyToday) == nullptr && bulkMgr.activeTabId() == activePinned
                && bulkMgr.archivedCount() >= 1,
            "RAV-73 bulk: Leave archives dirty Today tab even after focus and restores previous active tab");

        // Split group & Delete Space bulk close with dirty member.
        int const sp1 = bulkMgr.createTab(QStringLiteral("https://sp1.example/"), true);
        int const sp2 = bulkMgr.createTab(QStringLiteral("https://sp2.example/"), false);
        liveTabs.insert(sp1);
        liveTabs.insert(sp2);
        needsCheckTabs.insert(sp1);
        QString const splitId = bulkMgr.splitTabs(sp1, sp2);
        check(!splitId.isEmpty() && bulkMgr.requestCloseSplitGroup(splitId),
            "RAV-73 bulk: requestCloseSplitGroup starts preflight");
        bulkMgr.notifyPreflightCompletedForTesting(sp1, true);
        bulkMgr.notifyEngineClosedForTesting(sp1);
        check(bulkMgr.splitGroupById(splitId) == nullptr && bulkMgr.tabById(sp1) == nullptr && bulkMgr.tabById(sp2) == nullptr,
            "RAV-73 bulk: Leave closes split group cleanly");

        QString const extraWs = bulkMgr.createWorkspace(QStringLiteral("WorkTmp"));
        bulkMgr.switchWorkspace(extraWs);
        int const wsDirty = bulkMgr.createTab(QStringLiteral("https://ws-dirty.example/"), true);
        liveTabs.insert(wsDirty);
        needsCheckTabs.insert(wsDirty);
        bulkMgr.switchWorkspace(QStringLiteral("default"));
        check(bulkMgr.requestDeleteWorkspace(extraWs), "RAV-73 bulk: requestDeleteWorkspace starts preflight");
        bulkMgr.notifyPreflightCompletedForTesting(wsDirty, false);
        check(bulkCancelledCount == 4 && bulkMgr.workspaceById(extraWs) != nullptr && bulkMgr.tabById(wsDirty) != nullptr,
            "RAV-73 bulk: Stay cancels Space delete and keeps Space and tab");
        check(bulkMgr.requestDeleteWorkspace(extraWs), "RAV-73 bulk: retry requestDeleteWorkspace accepted");
        bulkMgr.notifyPreflightCompletedForTesting(wsDirty, true);
        bulkMgr.notifyEngineClosedForTesting(wsDirty);
        check(bulkMgr.workspaceById(extraWs) == nullptr && bulkMgr.tabById(wsDirty) == nullptr,
            "RAV-73 bulk: Leave deletes Space after draining its dirty tab");

        // Restart to update callback preflight: prepareQuitForCallback Stay cancels vs Leave approves without windowCloseApproved.
        Ravel::TabManager restartMgr;
        restartMgr.setConfigForTesting(&cfg);
        restartMgr.setCloseTimeoutMsForTesting(120);
        QSet<int> rLive;
        QSet<int> rNeeds;
        restartMgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return rLive.contains(tid); },
            .needsBeforeUnloadCheck = [&](int tid) { return rNeeds.contains(tid); },
            .requestClose = {},
            .requestClosePreflight = [](int) {},
            .requestCloseWithoutPrompting = {},
            .answerBeforeUnload = {},
            .restoreDrainedTab = {},
        });
        int restartApproved = 0;
        int restartCancelled = 0;
        int winApproved = 0;
        QObject::connect(&restartMgr, &Ravel::TabManager::windowCloseApproved, &restartMgr, [&]() { ++winApproved; });
        int const rDirty = restartMgr.createTab(QStringLiteral("https://restart-dirty.example/"), true);
        rLive.insert(rDirty);
        rNeeds.insert(rDirty);
        bool const immediateStay = restartMgr.prepareQuitForCallback(
            [&]() { ++restartApproved; },
            [&]() { ++restartCancelled; });
        check(!immediateStay, "RAV-73 restart: prepareQuitForCallback defers when live tabs exist");
        restartMgr.notifyPreflightCompletedForTesting(rDirty, false);
        check(restartCancelled == 1 && restartApproved == 0 && restartMgr.tabById(rDirty) != nullptr,
            "RAV-73 restart: Stay invokes cancel callback and preserves tabs");
        bool const immediateLeave = restartMgr.prepareQuitForCallback(
            [&]() { ++restartApproved; },
            [&]() { ++restartCancelled; });
        check(!immediateLeave, "RAV-73 restart: retry prepareQuitForCallback defers cleanly");
        restartMgr.notifyPreflightCompletedForTesting(rDirty, true);
        restartMgr.notifyEngineClosedForTesting(rDirty);
        check(restartApproved == 1 && winApproved == 0 && restartMgr.tabById(rDirty) != nullptr,
            "RAV-73 restart: Leave drains and fires restart approval callback without emitting windowCloseApproved");

        // Failed restart recovery after drain: restore active tab live and background tab deferred, reset phase to Idle.
        Ravel::TabManager restartRecMgr;
        restartRecMgr.setConfigForTesting(&cfg);
        restartRecMgr.setCloseTimeoutMsForTesting(120);
        QSet<int> recLive;
        QSet<int> recNeeds;
        QHash<int, bool> recRestored;
        restartRecMgr.setCloseHooksForTesting({
            .isLiveWebTab = [&](int tid) { return recLive.contains(tid); },
            .needsBeforeUnloadCheck = [&](int tid) { return recNeeds.contains(tid); },
            .requestClose = {},
            .requestClosePreflight = [](int) {},
            .requestCloseWithoutPrompting = {},
            .answerBeforeUnload = {},
            .restoreDrainedTab = [&](int tid, bool reloadNow) { recRestored.insert(tid, reloadNow); },
        });
        int recApproved = 0;
        int recCancelled = 0;
        int const recActive = restartRecMgr.createTab(QStringLiteral("https://rec-active.example/"), true);
        int const recBg = restartRecMgr.createTab(QStringLiteral("https://rec-bg.example/"), false);
        recLive.insert(recActive);
        recLive.insert(recBg);
        recNeeds.insert(recActive);
        bool const recImmediate = restartRecMgr.prepareQuitForCallback(
            [&]() { ++recApproved; },
            [&]() { ++recCancelled; });
        check(!recImmediate, "RAV-73 restart recovery: prepareQuitForCallback enters async preflight");
        restartRecMgr.notifyPreflightCompletedForTesting(recActive, true);
        restartRecMgr.notifyEngineClosedForTesting(recActive);
        restartRecMgr.notifyEngineClosedForTesting(recBg);
        check(recApproved == 1 && recCancelled == 0,
            "RAV-73 restart recovery: drain completes and invokes approval callback");

        restartRecMgr.recoverFromFailedRestart();
        auto const* recActiveEntry = restartRecMgr.tabById(recActive);
        auto const* recBgEntry = restartRecMgr.tabById(recBg);
        check(recRestored.size() == 2
                && recRestored.value(recActive) == true
                && recRestored.contains(recBg) && recRestored.value(recBg) == false
                && recActiveEntry && recActiveEntry->isLoaded && recActiveEntry->lifecycleState == Ravel::LifecycleState::Active
                && recBgEntry && !recBgEntry->isLoaded && recBgEntry->lifecycleState == Ravel::LifecycleState::Discarded
                && recBgEntry->initialUrl == QStringLiteral("https://rec-bg.example/"),
            "RAV-73 restart recovery: active tab reloads immediately and background tab restores deferred cleanly");

        bool const canRestartAgain = !restartRecMgr.prepareQuitForCallback(
            [&]() { ++recApproved; },
            [&]() { ++recCancelled; });
        check(canRestartAgain, "RAV-73 restart recovery: resets quit phase to Idle so later close/restart works again");
        restartRecMgr.notifyPreflightCompletedForTesting(recActive, false);
    }
}

void test_rav74_ctrl_tab_visible_and_awake()
{
    Ravel::RavelConfig cfg(false);
    Ravel::TabManager mgr;
    mgr.setConfigForTesting(&cfg);
    Ravel::SidebarListModel sidebarModel;
    sidebarModel.setTabManager(&mgr);
    sidebarModel.setConfig(&cfg);

    int const t1 = mgr.createTab(QStringLiteral("https://t1.example/"), true);
    int const t2 = mgr.createTab(QStringLiteral("https://t2.example/"), false);
    QString const g1 = mgr.createGroup(QStringLiteral("Fold"), false);
    int const f1 = mgr.createTabInGroup(g1, QStringLiteral("https://f1.example/"), false);
    int const f2 = mgr.createTabInGroup(g1, QStringLiteral("https://f2.example/"), false);
    mgr.setGroupExpanded(g1, false);

    auto collectCycle = [&](bool forward, int steps) -> QSet<int> {
        QSet<int> seen;
        for (int i = 0; i < steps; ++i) {
            if (forward)
                mgr.cycleNextTab();
            else
                mgr.cyclePreviousTab();
            seen.insert(mgr.activeTabId());
        }
        return seen;
    };

    // 1. Collapsed folder (active mode): hidden tabs skipped; audible/kept-visible tab included.
    mgr.activateTab(t1);
    bool const hiddenInModelDefault = sidebarModel.rowIndexForTab(f1) < 0 && sidebarModel.rowIndexForTab(f2) < 0
        && !mgr.isTabVisibleInSidebar(f1) && !mgr.isTabVisibleInSidebar(f2);
    QSet<int> const nextDefault = collectCycle(true, mgr.rowCount() + 2);
    QSet<int> const prevDefault = collectCycle(false, mgr.rowCount() + 2);
    check(hiddenInModelDefault
            && nextDefault == QSet<int>({ t1, t2 })
            && prevDefault == QSet<int>({ t1, t2 })
            && !nextDefault.contains(f1) && !nextDefault.contains(f2),
        "RAV-74 #1: Ctrl+Tab skips tabs hidden inside a collapsed folder");

    mgr.setTabAudibleForTesting(f1, true);
    bool const keptVisibleInModel = sidebarModel.rowIndexForTab(f1) >= 0 && sidebarModel.rowIndexForTab(f2) < 0
        && mgr.isTabVisibleInSidebar(f1) && !mgr.isTabVisibleInSidebar(f2);
    mgr.activateTab(t1);
    QSet<int> const nextKept = collectCycle(true, mgr.rowCount() + 2);
    QSet<int> const prevKept = collectCycle(false, mgr.rowCount() + 2);
    check(keptVisibleInModel
            && nextKept == QSet<int>({ t1, t2, f1 })
            && prevKept == QSet<int>({ t1, t2, f1 })
            && !nextKept.contains(f2),
        "RAV-74 #1: Ctrl+Tab includes a tab kept visible under a collapsed folder and still skips hidden siblings");

    // 2. collapsed_group_shows = active-and-loaded vs none
    mgr.setTabAudibleForTesting(f1, false);
    cfg.setCollapsedGroupShows(QStringLiteral("active-and-loaded"));
    bool const bothLoadedVisible = sidebarModel.rowIndexForTab(f1) >= 0 && sidebarModel.rowIndexForTab(f2) >= 0
        && mgr.isTabVisibleInSidebar(f1) && mgr.isTabVisibleInSidebar(f2);
    mgr.unloadTab(f2);
    bool const unloadedHidden = sidebarModel.rowIndexForTab(f2) < 0 && !mgr.isTabVisibleInSidebar(f2);
    mgr.activateTab(t1);
    QSet<int> const nextActiveLoaded = collectCycle(true, mgr.rowCount() + 2);
    check(bothLoadedVisible && unloadedHidden
            && nextActiveLoaded == QSet<int>({ t1, t2, f1 })
            && !nextActiveLoaded.contains(f2),
        "RAV-74 #1: Ctrl+Tab honors active-and-loaded collapsed folder visibility");

    cfg.setCollapsedGroupShows(QStringLiteral("none"));
    mgr.setTabAudibleForTesting(f1, true);
    bool const noneModeHidesAudible = sidebarModel.rowIndexForTab(f1) < 0 && !mgr.isTabVisibleInSidebar(f1);
    mgr.activateTab(t1);
    QSet<int> const nextNoneMode = collectCycle(true, mgr.rowCount() + 2);
    check(noneModeHidesAudible && nextNoneMode == QSet<int>({ t1, t2 }) && !nextNoneMode.contains(f1),
        "RAV-74 #1: Ctrl+Tab skips collapsed folder tabs when collapsed_group_shows is none");

    cfg.setCollapsedGroupShows(QStringLiteral("active"));
    mgr.setTabAudibleForTesting(f1, false);

    // 3. Nested collapsed folder (parent collapsed, child expanded)
    QString const gParent = mgr.createGroup(QStringLiteral("Parent"), false);
    QString const gChild = mgr.createGroup(QStringLiteral("Child"), false, QColor(), gParent);
    int const subTab = mgr.createTabInGroup(gChild, QStringLiteral("https://sub.example/"), false);
    mgr.setGroupExpanded(gParent, false);
    mgr.activateTab(t1);
    QSet<int> const nextNested = collectCycle(true, mgr.rowCount() + 2);
    check(sidebarModel.rowIndexForTab(subTab) < 0 && !mgr.isTabVisibleInSidebar(subTab) && !nextNested.contains(subTab),
        "RAV-74 #1: Ctrl+Tab skips tabs inside expanded child of collapsed parent folder");

    // 4. Collapsed Pinned section
    int const pinTab = mgr.createTab(QStringLiteral("https://pin.example/"), false);
    mgr.setTabPinned(pinTab, true);
    mgr.setPinnedCollapsed(true);
    mgr.activateTab(t1);
    QSet<int> const nextPinnedCollapsed = collectCycle(true, mgr.rowCount() + 2);
    QSet<int> const prevPinnedCollapsed = collectCycle(false, mgr.rowCount() + 2);
    check(sidebarModel.rowIndexForTab(pinTab) < 0 && !mgr.isTabVisibleInSidebar(pinTab)
            && !nextPinnedCollapsed.contains(pinTab)
            && !prevPinnedCollapsed.contains(pinTab),
        "RAV-74 #1: Ctrl+Tab skips Pinned tabs when the Pinned section is collapsed");

    // 5. Sleeping (Frozen) and unloaded tabs are skipped and never woken
    Ravel::TabManager sleepMgr;
    sleepMgr.setConfigForTesting(&cfg);
    int const tAwake1 = sleepMgr.createTab(QStringLiteral("https://awake1.example/"), true);
    int const tFrozen = sleepMgr.createTab(QStringLiteral("https://frozen.example/"), false);
    int const tUnloaded = sleepMgr.createTab(QStringLiteral("https://unloaded.example/"), false);
    int const tAwake2 = sleepMgr.createTab(QStringLiteral("https://awake2.example/"), false);
    sleepMgr.setTabLifecycleState(tFrozen, Ravel::LifecycleState::Frozen);
    sleepMgr.unloadTab(tUnloaded);
    sleepMgr.activateTab(tAwake1);

    sleepMgr.cycleNextTab();
    bool const jumpedOverSleeping = sleepMgr.activeTabId() == tAwake2
        && !sleepMgr.isTabAwake(tFrozen)
        && sleepMgr.tabLifecycleState(tFrozen) == QStringLiteral("frozen")
        && !sleepMgr.tabById(tUnloaded)->isLoaded;
    sleepMgr.cyclePreviousTab();
    bool const backOverSleeping = sleepMgr.activeTabId() == tAwake1
        && !sleepMgr.isTabAwake(tFrozen)
        && !sleepMgr.tabById(tUnloaded)->isLoaded;
    check(jumpedOverSleeping && backOverSleeping,
        "RAV-74 #1: Ctrl+Tab skips frozen and unloaded tabs without waking them");

    sleepMgr.unloadTab(tAwake2);
    sleepMgr.cycleNextTab();
    bool const staysOnOnlyAwakeNext = sleepMgr.activeTabId() == tAwake1
        && !sleepMgr.isTabAwake(tFrozen)
        && !sleepMgr.tabById(tUnloaded)->isLoaded
        && !sleepMgr.tabById(tAwake2)->isLoaded;
    sleepMgr.cyclePreviousTab();
    bool const staysOnOnlyAwakePrev = sleepMgr.activeTabId() == tAwake1
        && !sleepMgr.isTabAwake(tFrozen)
        && !sleepMgr.tabById(tUnloaded)->isLoaded
        && !sleepMgr.tabById(tAwake2)->isLoaded;
    check(staysOnOnlyAwakeNext && staysOnOnlyAwakePrev,
        "RAV-74 #1: Ctrl+Tab stays on active tab when all other visible tabs are asleep");

    // 6. RAV-4 + RAV-74 integration: Ctrl+Tab lands on a tab kept visible in a collapsed folder and skips hidden siblings
    {
        mgr.activateTab(t1);
        mgr.setGroupExpanded(g1, false);
        bool const clearedFirst = sidebarModel.rowIndexForTab(f1) < 0 && !mgr.isTabVisibleInSidebar(f1);
        mgr.activateTab(f1);
        mgr.activateTab(t1);
        bool const keptVisibleAfterSwitch = sidebarModel.rowIndexForTab(f1) >= 0
            && sidebarModel.rowIndexForTab(f2) < 0
            && mgr.isTabVisibleInSidebar(f1)
            && !mgr.isTabVisibleInSidebar(f2);
        QSet<int> const keptCycleNext = collectCycle(true, mgr.rowCount() + 2);
        mgr.activateTab(t1);
        QSet<int> const keptCyclePrev = collectCycle(false, mgr.rowCount() + 2);
        mgr.activateTab(t1);
        mgr.setGroupExpanded(g1, false);
        QSet<int> const afterRecollapse = collectCycle(true, mgr.rowCount() + 2);
        check(clearedFirst && keptVisibleAfterSwitch
                && keptCycleNext.contains(f1) && !keptCycleNext.contains(f2)
                && keptCyclePrev.contains(f1) && !keptCyclePrev.contains(f2)
                && !afterRecollapse.contains(f1) && !afterRecollapse.contains(f2),
            "RAV-74 + RAV-4: Ctrl+Tab lands on a kept-visible tab under a collapsed folder and skips hidden/re-collapsed siblings");
    }

    // 7. Nested outermost collapsed ancestor: child's kept list must not leak when collapsed parent hasn't kept it
    {
        int const subKept = subTab;
        int const subHidden = mgr.createTabInGroup(gChild, QStringLiteral("https://subhidden.example/"), false);
        mgr.setGroupExpanded(gParent, true);
        mgr.setGroupExpanded(gChild, true);
        mgr.activateTab(subKept);
        mgr.setGroupExpanded(gChild, false);
        mgr.activateTab(t1);
        mgr.setGroupExpanded(gParent, false);
        bool const hiddenWhenParentCollapsed = sidebarModel.rowIndexForTab(subKept) < 0
            && !mgr.isTabVisibleInSidebar(subKept);
        QSet<int> const cycleWhileParentOnly = collectCycle(true, mgr.rowCount() + 2);

        mgr.activateTab(subKept);
        mgr.activateTab(t1);
        bool const shownWhenParentKeeps = sidebarModel.rowIndexForTab(subKept) >= 0
            && sidebarModel.rowIndexForTab(subHidden) < 0
            && mgr.isTabVisibleInSidebar(subKept)
            && !mgr.isTabVisibleInSidebar(subHidden);
        QSet<int> const cycleWhenParentKeeps = collectCycle(true, mgr.rowCount() + 2);
        check(hiddenWhenParentCollapsed
                && !cycleWhileParentOnly.contains(subKept)
                && shownWhenParentKeeps
                && cycleWhenParentKeeps.contains(subKept)
                && !cycleWhenParentKeeps.contains(subHidden),
            "RAV-74 + RAV-4: outermost collapsed ancestor kept list drives both sidebar and Ctrl+Tab");
        mgr.closeGroup(gParent);
    }

    // 8. RAV-4 nit: Hide all ("none") mode must not record kept tabs
    {
        Ravel::RavelConfig noneCfg(false);
        noneCfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"none\"\n"));
        Ravel::TabManager noneMgr;
        noneMgr.setConfigForTesting(&noneCfg);
        Ravel::SidebarListModel noneModel;
        noneModel.setConfig(&noneCfg);
        noneModel.setTabManager(&noneMgr);

        QString const gHide = noneMgr.createGroup(QStringLiteral("HideAll"), false);
        int const h1 = noneMgr.createTabInGroup(gHide, QStringLiteral("https://h1.example/"), false);
        int const h2 = noneMgr.createTabInGroup(gHide, QStringLiteral("https://h2.example/"), false);
        int const hOut = noneMgr.createTab(QStringLiteral("https://hout.example/"), false);
        noneMgr.activateTab(h1);
        noneMgr.setGroupExpanded(gHide, false);
        noneMgr.activateTab(hOut);
        noneMgr.activateTab(h2);
        noneMgr.activateTab(hOut);
        bool const emptyInNone = noneMgr.groupById(gHide)->collapsedKeptTabIds.isEmpty();

        noneCfg.setCollapsedGroupShows(QStringLiteral("active"));
        bool const stillHiddenAfterConfigFlip = noneModel.rowIndexForTab(h1) < 0
            && noneModel.rowIndexForTab(h2) < 0
            && !noneMgr.isTabVisibleInSidebar(h1)
            && !noneMgr.isTabVisibleInSidebar(h2);
        check(emptyInNone && stillHiddenAfterConfigFlip,
            "RAV-4 nit: collapsed_group_shows='none' does not record kept tabs");
    }

    // 9. RAV-4 nit: undoing a Space move restores collapsed kept-visible state (both tab move and folder move)
    {
        Ravel::RavelConfig undoCfg(false);
        undoCfg.loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
        Ravel::TabManager undoMgr;
        undoMgr.setConfigForTesting(&undoCfg);
        Ravel::SidebarListModel undoModel;
        undoModel.setConfig(&undoCfg);
        undoModel.setTabManager(&undoMgr);

        QString const wsSrc = undoMgr.activeWorkspaceId();
        QString const wsDst = undoMgr.createWorkspace(QStringLiteral("DestSpace"));
        QString const gKeep = undoMgr.createGroup(QStringLiteral("KeptFolder"), false);
        int const k1 = undoMgr.createTabInGroup(gKeep, QStringLiteral("https://k1.example/"), false);
        int const k2 = undoMgr.createTabInGroup(gKeep, QStringLiteral("https://k2.example/"), false);
        int const sOut = undoMgr.createTab(QStringLiteral("https://sout.example/"), false);
        undoMgr.activateTab(k1);
        undoMgr.setGroupExpanded(gKeep, false);
        undoMgr.activateTab(sOut);

        QVariantMap const tabMoveRes = undoMgr.moveTabToWorkspace(k1, wsDst);
        bool const movedOutPruned = tabMoveRes.value(QStringLiteral("ok")).toBool()
            && !undoMgr.groupById(gKeep)->collapsedKeptTabIds.contains(k1);
        bool const undoneTabMove = undoMgr.undoLastWorkspaceMove()
            && undoMgr.tabById(k1) != nullptr
            && undoMgr.tabById(k1)->workspaceId == wsSrc
            && undoMgr.tabById(k1)->groupId == gKeep
            && undoMgr.groupById(gKeep)->collapsedKeptTabIds.contains(k1)
            && undoModel.rowIndexForTab(k1) >= 0
            && undoModel.rowIndexForTab(k2) < 0
            && undoMgr.isTabVisibleInSidebar(k1)
            && !undoMgr.isTabVisibleInSidebar(k2);

        QVariantMap const grpMoveRes = undoMgr.moveGroupToWorkspace(gKeep, wsDst);
        bool const undoneGroupMove = grpMoveRes.value(QStringLiteral("ok")).toBool()
            && undoMgr.undoLastWorkspaceMove()
            && undoMgr.groupById(gKeep)->workspaceId == wsSrc
            && !undoMgr.groupById(gKeep)->isExpanded
            && undoMgr.groupById(gKeep)->collapsedKeptTabIds.contains(k1)
            && undoModel.rowIndexForTab(k1) >= 0
            && undoMgr.isTabVisibleInSidebar(k1);
        check(movedOutPruned && undoneTabMove && undoneGroupMove,
            "RAV-4 nit: undoLastWorkspaceMove restores collapsed folder kept-visible state");
    }
}

void test_pip_handoff()
{
    Ravel::TabManager tabs;
    Ravel::MediaController media;
    media.setTabManager(&tabs);
    int raises = 0;
    QObject::connect(&media, &Ravel::MediaController::raiseWindowRequested, [&]() { ++raises; });
    int const video = tabs.createTab(QStringLiteral("https://video.example/watch"), true);
    Ravel::PipOptions const dock { true, true, QRect(-960, 50, 960, 540) };
    auto const missing = media.handlePipRequest(QStringLiteral("pip_toggle"), dock);
    check(!missing.value("ok").toBool() && missing.value("error").toString() == QStringLiteral("no_video_candidate")
            && !missing.value("active").toBool() && !missing.value("has_video_candidate").toBool()
            && !media.pipExternallyDocked() && !media.pipNoFocus(),
        "RAV-470: no video gives an immediate failure without leaving pending dock settings");
    media.setMediaStateForTesting(video, {
        { QStringLiteral("title"), QStringLiteral("Lecture") },
        { QStringLiteral("hasVideo"), true },
        { QStringLiteral("isPlaying"), true },
    });
    auto const status = media.handlePipRequest(QStringLiteral("pip_status"));
    check(status.value("ok").toBool() && status.value("has_video_candidate").toBool() && !media.pipActive(),
        "RAV-470: status sees the active video without opening PiP");
    auto const entered = media.handlePipRequest(QStringLiteral("pip_enter"), dock);
    check(entered.value("ok").toBool() && entered.value("active").toBool() && entered.value("tab_id").toInt() == video
            && entered.value("title").toString() == QStringLiteral("Lecture") && entered.value("is_playing").toBool()
            && entered.value("externally_docked").toBool() && entered.value("no_focus").toBool()
            && media.pipHasExternalRect() && media.pipExternalRect() == dock.rect,
        "RAV-470: enter returns the docked video's real state");
    media.handlePipRequest(QStringLiteral("pip_enter"), { true, false, {} });
    check(media.pipTabId() == video && media.pipExternallyDocked() && !media.pipNoFocus() && !media.pipHasExternalRect(),
        "RAV-470: entering again updates placement and honors explicit no_focus false");
    auto const closed = media.handlePipRequest(QStringLiteral("pip_toggle"), dock);
    check(closed.value("ok").toBool() && !closed.value("active").toBool() && !media.pipExternallyDocked()
            && !media.pipHasExternalRect() && !media.pipNoFocus() && media.handlePipRequest(QStringLiteral("pip_exit")).value("ok").toBool(),
        "RAV-470: toggle exits and another exit succeeds");
    media.handlePipRequest(QStringLiteral("pip_toggle"), dock);
    media.handlePipRequest(QStringLiteral("pip_exit"));
    check(media.togglePip() && !media.pipExternallyDocked() && !media.pipNoFocus() && !media.pipHasExternalRect() && raises == 0,
        "RAV-470: handoff never raises Ravel and the shortcut opens normal PiP after exit");
    media.exitPip(false);
}

void test_rav74_manual_vs_auto_pip_return()
{
    Ravel::RavelConfig cfg(false);
    cfg.setMediaAutoPip(true);
    Ravel::TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    Ravel::MediaController media;
    media.setConfigForTesting(&cfg);
    media.setTabManager(&tabs);

    int const tabVideo = tabs.createTab(QStringLiteral("https://video.example/watch"), true);
    int const tabDocs = tabs.createTab(QStringLiteral("https://docs.example/"), false);
    media.setMediaStateForTesting(tabVideo, {
        { QStringLiteral("title"), QStringLiteral("Lecture") },
        { QStringLiteral("isPlaying"), true },
        { QStringLiteral("isAudible"), true },
        { QStringLiteral("hasVideo"), true },
        { QStringLiteral("durationSec"), 300.0 },
        { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
    });

    // 1. Auto-PiP still closes when returning to its tab
    tabs.activateTab(tabDocs);
    bool const autoOpened = media.pipActive() && media.pipTabId() == tabVideo;
    tabs.activateTab(tabVideo);
    bool const autoClosedOnReturn = !media.pipActive();
    check(autoOpened && autoClosedOnReturn,
        "RAV-74 #3: Auto-PiP still closes when returning to its tab");

    // 2. Manual PiP opened via enterPip (button / menu) stays open when returning to its tab
    bool const manualOpened = media.enterPip(tabVideo) && media.pipActive() && media.pipTabId() == tabVideo;
    tabs.activateTab(tabDocs);
    bool const stayedOnOtherTab = media.pipActive() && media.pipTabId() == tabVideo;
    tabs.activateTab(tabVideo);
    bool const manualStayedOnReturn = media.pipActive() && media.pipTabId() == tabVideo;
    check(manualOpened && stayedOnOtherTab && manualStayedOnReturn,
        "RAV-74 #3: manual PiP opened via enterPip stays open when returning to its tab");

    // 3. Manual PiP opened via togglePip (shortcut) stays open when returning to its tab
    media.exitPip(false);
    tabs.activateTab(tabVideo);
    bool const toggleOpened = media.togglePip() && media.pipActive() && media.pipTabId() == tabVideo;
    tabs.activateTab(tabDocs);
    tabs.activateTab(tabVideo);
    bool const toggleStayedOnReturn = media.pipActive() && media.pipTabId() == tabVideo;
    check(toggleOpened && toggleStayedOnReturn,
        "RAV-74 #3: manual PiP opened via togglePip shortcut stays open when returning to its tab");

    // 4. Explicit close paths still close manual PiP cleanly
    tabs.activateTab(tabDocs);
    media.returnToPipTab();
    bool const returnBtnClosed = !media.pipActive() && tabs.activeTabId() == tabVideo;
    media.enterPip(tabVideo);
    media.dismissPipManually();
    bool const dismissBtnClosed = !media.pipActive();
    media.enterPip(tabVideo);
    media.togglePip();
    bool const toggleOffClosed = !media.pipActive();
    check(returnBtnClosed && dismissBtnClosed && toggleOffClosed,
        "RAV-74 #3: returnToPipTab, dismissPipManually, and togglePip still close manual PiP");

    // 5. Auto-PiP on another tab never replaces an open manual PiP
    media.enterPip(tabVideo);
    int const tabVideo2 = tabs.createTab(QStringLiteral("https://video2.example/watch"), true);
    media.setMediaStateForTesting(tabVideo2, {
        { QStringLiteral("title"), QStringLiteral("Second Video") },
        { QStringLiteral("isPlaying"), true },
        { QStringLiteral("isAudible"), true },
        { QStringLiteral("hasVideo"), true },
        { QStringLiteral("durationSec"), 300.0 },
        { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
    });
    tabs.activateTab(tabDocs);
    check(media.pipActive() && media.pipTabId() == tabVideo,
        "RAV-74 #3: Auto-PiP from another tab does not replace already-open manual PiP");
    media.exitPip(false);
}

void test_rav74_auto_pip_just_paused_video()
{
    Ravel::RavelConfig cfg(false);
    cfg.setMediaAutoPip(true);
    Ravel::TabManager tabs;
    tabs.setConfigForTesting(&cfg);

    QVector<ProbeReq> pendingProbes;

    Ravel::MediaController media;
    media.setConfigForTesting(&cfg);
    media.setTabManager(&tabs);
    captureProbes(media, pendingProbes);

    auto makeProbeJson = [](quint64 seq, bool playing, bool userPaused = false) {
        auto obj = videoProbe(seq, playing, false, 1.0, 20.0, 240.0, QStringLiteral("Live Video"));
        obj.insert(QStringLiteral("userPaused"), userPaused);
        obj.insert(QStringLiteral("isLiveStream"), false);
        obj.insert(QStringLiteral("autoPipEligible"), playing);
        return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    };

    int const tabVideo = tabs.createTab(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"), true);
    int const tabDocs = tabs.createTab(QStringLiteral("https://docs.example/"), false);

    // Establish cached playing + autoPipEligible state via probe
    media.simulateAudioPlayStateForTesting(tabVideo, true);
    if (!pendingProbes.isEmpty()) {
        auto p = pendingProbes.takeFirst();
        p.cb(makeProbeJson(p.seq, true));
    }
    bool const initiallyEligible = media.autoPipEligibleForTesting(tabVideo);

    // Subcase A: video just paused in page (<500ms ago, cached isPlaying still true) before quick Ctrl+Tab
    pendingProbes.clear();
    tabs.activateTab(tabDocs);
    bool const didNotPopStale = !media.pipActive() && pendingProbes.size() == 1 && pendingProbes.first().tabId == tabVideo;
    if (!pendingProbes.isEmpty()) {
        auto p = pendingProbes.takeFirst();
        p.cb(makeProbeJson(p.seq, false, true));
    }
    check(initiallyEligible && didNotPopStale && !media.pipActive() && !media.hasPendingAutoPipForTesting(),
        "RAV-74 #4: switching away right after pausing video does not pop out from stale cached state");

    // Subcase B: video actually still playing -> live confirmation opens Auto-PiP and return closes it
    tabs.activateTab(tabVideo);
    pendingProbes.clear();
    media.probeTabNow(tabVideo);
    if (!pendingProbes.isEmpty()) {
        auto p = pendingProbes.takeFirst();
        p.cb(makeProbeJson(p.seq, true));
    }
    tabs.activateTab(tabDocs);
    bool const waitedForConfirm = !media.pipActive() && pendingProbes.size() == 1;
    if (!pendingProbes.isEmpty()) {
        auto p = pendingProbes.takeFirst();
        p.cb(makeProbeJson(p.seq, true));
    }
    bool const poppedAfterConfirm = media.pipActive() && media.pipTabId() == tabVideo;
    tabs.activateTab(tabVideo);
    bool const autoClosedAfterConfirm = !media.pipActive();
    check(waitedForConfirm && poppedAfterConfirm && autoClosedAfterConfirm,
        "RAV-74 #4: Auto-PiP opens once live probe confirms playback and closes on return");

    // Subcase C: pre-switch in-flight probe returning isPlaying=true cannot trigger Auto-PiP after user paused & switched
    pendingProbes.clear();
    media.probeTabNow(tabVideo);
    bool const preSwitchProbeStarted = pendingProbes.size() == 1;
    auto preSwitchProbe = pendingProbes.isEmpty() ? ProbeReq {} : pendingProbes.takeFirst();
    tabs.activateTab(tabDocs);
    if (preSwitchProbe.cb)
        preSwitchProbe.cb(makeProbeJson(preSwitchProbe.seq, true));
    bool const ignoredPreSwitchProbe = !media.pipActive() && pendingProbes.size() == 1;
    if (!pendingProbes.isEmpty()) {
        auto postSwitchProbe = pendingProbes.takeFirst();
        postSwitchProbe.cb(makeProbeJson(postSwitchProbe.seq, false, true));
    }
    check(preSwitchProbeStarted && ignoredPreSwitchProbe && !media.pipActive(),
        "RAV-74 #4: pre-switch in-flight probe cannot pop out a video paused right before switching tabs");

    // Subcase D: pauseOnTab clears autoPipEligible immediately
    pendingProbes.clear();
    tabs.activateTab(tabVideo);
    media.probeTabNow(tabVideo);
    if (!pendingProbes.isEmpty()) {
        auto p = pendingProbes.takeFirst();
        p.cb(makeProbeJson(p.seq, true));
    }
    bool const eligibleBeforePause = media.autoPipEligibleForTesting(tabVideo);
    media.pause();
    check(eligibleBeforePause && !media.autoPipEligibleForTesting(tabVideo),
        "RAV-74 #4: pausing via MediaController clears autoPipEligible immediately");
}

void test_rav74_cross_site_favicon_clearing()
{
    // 0. Pure site-comparison helper cases (same site includes scheme upgrade & www normalization)
    check(Ravel::RavelWebViewItem::isSameSiteForFavicon(
              QStringLiteral("https://github.com/a"), QStringLiteral("https://github.com/b"))
            && Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("https://github.com/a#1"), QStringLiteral("https://github.com/a#2"))
            && Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("http://example.com/"), QStringLiteral("https://example.com/"))
            && Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("https://example.com/a"), QStringLiteral("https://www.example.com/b"))
            && !Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("https://mail.google.com/"), QStringLiteral("https://docs.google.com/"))
            && !Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("https://github.com/a"), QStringLiteral("https://example.com/a"))
            && !Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("http://localhost:3000/"), QStringLiteral("http://localhost:5173/"))
            && !Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("https://github.com/"), QStringLiteral("file:///tmp/plain.html"))
            && !Ravel::RavelWebViewItem::isSameSiteForFavicon(
                QStringLiteral("data:text/html,a"), QStringLiteral("data:text/html,b")),
        "RAV-74 #5: isSameSiteForFavicon matches same site (incl. scheme/www) and rejects subdomains, cross-host, port, file, and data");

    Ravel::RavelConfig cfg(false);
    Ravel::TabManager mgr;
    mgr.setConfigForTesting(&cfg);

    // 1. Live attached RavelWebViewItem with its own favicon: same-site keeps icon, cross-site and loadHtml drop it
    int const t1 = mgr.createTab(QStringLiteral("https://github.com/org/repo"), true);
    Ravel::RavelWebViewItem view;
    view.setDeferredLoad(true);
    view.loadUrl(QStringLiteral("https://github.com/org/repo"));
    mgr.attachWebView(t1, &view);
    view.setFaviconSourceForTesting(QStringLiteral("data:image/png;base64,GH"), QStringLiteral("https://github.com/org/repo"));

    view.loadUrl(QStringLiteral("https://github.com/org/other"));
    bool const keptSameSiteWithView = view.faviconSource() == QStringLiteral("data:image/png;base64,GH")
        && mgr.tabById(t1)->faviconSource == QStringLiteral("data:image/png;base64,GH");

    view.loadUrl(QStringLiteral("http://localhost:8080/plain"));
    bool const clearedCrossSiteWithView = view.faviconSource().isEmpty()
        && mgr.tabById(t1)->faviconSource.isEmpty();

    view.setFaviconSourceForTesting(QStringLiteral("data:image/png;base64,LOCAL"), QStringLiteral("http://localhost:8080/plain"));
    view.loadHtml(QStringLiteral("<p>hi</p>"));
    bool const clearedLoadHtml = view.faviconSource().isEmpty() && mgr.tabById(t1)->faviconSource.isEmpty();
    check(keptSameSiteWithView && clearedCrossSiteWithView && clearedLoadHtml,
        "RAV-74 #5: attached view keeps favicon on same-site navigation and drops it on cross-site navigation or loadHtml");

    // 2. Session-restored saved favicon preserved on same-site attach, dropped on cross-site navigation
    int const tRestored = mgr.createTab(QStringLiteral("https://github.com/a"), true);
    mgr.setTabFaviconForTesting(tRestored, QStringLiteral("data:image/png;base64,SAVED"));
    Ravel::RavelWebViewItem restoredView;
    restoredView.setDeferredLoad(true);
    restoredView.loadUrl(QStringLiteral("https://github.com/a"));
    mgr.attachWebView(tRestored, &restoredView);
    bool const keptOnAttach = mgr.tabById(tRestored)->faviconSource == QStringLiteral("data:image/png;base64,SAVED");
    restoredView.loadUrl(QStringLiteral("http://localhost:8080/"));
    bool const droppedAfterCrossSite = mgr.tabById(tRestored)->faviconSource.isEmpty();
    check(keptOnAttach && droppedAfterCrossSite,
        "RAV-74 #5: session-restored favicon survives same-site attach and drops on cross-site navigation");

    // 3. Headless TabManager::navigateActive (no webView): same-site keeps, cross-site drops
    int const t2 = mgr.createTab(QStringLiteral("https://github.com/a"), true);
    mgr.setTabFaviconForTesting(t2, QStringLiteral("data:image/png;base64,GH2"));
    mgr.navigateActive(QStringLiteral("https://github.com/b"));
    bool const keptSameSiteHeadless = mgr.tabById(t2)->faviconSource == QStringLiteral("data:image/png;base64,GH2");
    mgr.navigateActive(QStringLiteral("http://localhost:8080/"));
    bool const clearedCrossSiteHeadless = mgr.tabById(t2)->faviconSource.isEmpty();
    check(keptSameSiteHeadless && clearedCrossSiteHeadless,
        "RAV-74 #5: headless navigateActive keeps favicon on same-site navigation and drops it on cross-site navigation");
}

void test_rav490_space_switch_loaded_tab()
{
    Ravel::TabManager tabs;
    tabs.setAutoSaveEnabled(false);
    QString const home = tabs.activeWorkspaceId();
    QString const work = tabs.createWorkspace(QStringLiteral("Work"));
    auto showing = [&](int id) {
        return id >= 0 && tabs.activeTabId() == id && tabs.startPageState() == QStringLiteral("none");
    };

    int const today = tabs.createTab(QStringLiteral("https://today.example/"), true);
    tabs.nextWorkspace();
    check(tabs.activeWorkspaceId() == work && tabs.activeTabId() == -1 && tabs.quietResting()
            && tabs.startPageState() == QStringLiteral("resting") && tabs.rowCount() == 1,
        "RAV-490: an empty Space rests without creating a tab");
    int const report = tabs.createTab(QStringLiteral("https://report.example/"), true);
    tabs.previousWorkspace();
    check(tabs.activeWorkspaceId() == home && showing(today),
        "RAV-490: cycling Spaces returns directly to the Today tab");

    QString const parent = tabs.createGroup(QStringLiteral("Projects"), true);
    QString const folder = tabs.createGroup(QStringLiteral("Reading"), true, QColor(), parent);
    int const pinned = tabs.createTabInGroup(folder, QStringLiteral("https://reading.example/"), true);
    tabs.setGroupExpanded(parent, false);
    check(tabs.switchWorkspaceByIndex(1) && showing(report) && tabs.workspaceLastActiveTabId(home) == pinned
            && tabs.switchWorkspaceByIndex(0) && showing(pinned) && tabs.isTabInCollapsedFolder(pinned),
        "RAV-490: return to the pinned page inside a folded ancestor without expanding it");

    int const second = tabs.createTabInGroup(folder, QStringLiteral("https://second.example/"), true);
    QString const split = tabs.splitTabs(pinned, second);
    tabs.activateTab(pinned);
    check(!split.isEmpty() && tabs.switchWorkspace(work) && tabs.switchWorkspace(home)
            && showing(pinned) && tabs.activeSplitGroupId() == split && tabs.isTabInActiveSplit(second),
        "RAV-490: a folded Split View returns with the same pane focused");

    int const essential = tabs.createTab(QStringLiteral("https://mail.example/"), false);
    tabs.setTabEssential(essential, true);
    tabs.activateTab(essential);
    check(tabs.switchWorkspace(work) && showing(report) && tabs.switchWorkspace(home) && showing(pinned),
        "RAV-490: leaving an Essential uses each Space's own last page");
    tabs.beginDraft();
    check(tabs.switchWorkspace(work) && tabs.switchWorkspace(home) && showing(pinned),
        "RAV-490: an untouched New Tab does not replace the last page");

    tabs.activateTab(today);
    tabs.switchWorkspace(work);
    tabs.setTabLifecycleState(today, Ravel::LifecycleState::Frozen);
    check(!tabs.isTabUnloaded(today) && tabs.switchWorkspace(home) && showing(today)
            && tabs.tabLifecycleState(today) == QStringLiteral("active"),
        "RAV-490: a frozen page is still loaded and resumes on return");

    tabs.beginDraft();
    int const loading = tabs.commitDraft(QStringLiteral("https://opening.example/"));
    check(tabs.startPageState() == QStringLiteral("handoff") && tabs.switchWorkspace(work)
            && tabs.switchWorkspace(home) && showing(loading),
        "RAV-490: a newly committed page returns directly during Start Page handoff");

    Ravel::TabManager fallback;
    fallback.setAutoSaveEnabled(false);
    QString const origin = fallback.activeWorkspaceId();
    QString const away = fallback.createWorkspace(QStringLiteral("Away"));
    int const pin = fallback.createTab(QStringLiteral("https://pin.example/"), true);
    fallback.setTabPinned(pin, true);
    int const last = fallback.createTab(QStringLiteral("https://last.example/"), true);
    int const background = fallback.createTab(QStringLiteral("https://background.example/"), false);
    fallback.switchWorkspace(away);
    fallback.unloadTab(last);
    check(fallback.switchWorkspace(origin) && fallback.activeTabId() == pin && fallback.isTabUnloaded(last),
        "RAV-490: an unloaded last tab yields to the most recently used loaded pin");
    fallback.switchWorkspace(away);
    fallback.closeTab(pin);
    check(fallback.switchWorkspace(origin) && fallback.activeTabId() == background,
        "RAV-490: a closed last tab leaves a loaded background page available");
    fallback.switchWorkspace(away);
    fallback.registerWindowActiveTab(QStringLiteral("other"), background);
    check(fallback.switchWorkspace(origin) && fallback.activeTabId() == -1 && fallback.quietResting(),
        "RAV-490: switching Spaces never takes a page from another window");
    fallback.unregisterWindowActiveTab(QStringLiteral("other"));
    fallback.switchWorkspace(away);
    fallback.unloadTab(background);
    check(fallback.switchWorkspace(origin) && fallback.activeTabId() == -1 && fallback.quietResting()
            && fallback.startPageState() == QStringLiteral("resting")
            && fallback.isTabUnloaded(last) && fallback.isTabUnloaded(background),
        "RAV-490: returning to an entirely unloaded Space leaves its tabs unloaded");
}

void test_rav76_workspace_last_active_tab_id()
{
    Ravel::TabManager mgr;
    QString const ws0 = mgr.activeWorkspaceId();
    QString const ws1 = mgr.createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ece6a")));
    check(mgr.workspaceLastActiveTabId(ws1) == -1,
        "RAV-76: empty Space has workspaceLastActiveTabId == -1");
    int const t0 = mgr.createTab(QStringLiteral("https://ravelbrowser.com/a"), true);
    int const t1 = mgr.createTabInWorkspace(ws1, QStringLiteral("https://nixos.org/b"), false);
    int const ess = mgr.createTab(QStringLiteral("https://mail.example.test"), false);
    mgr.setTabEssential(ess, true);

    mgr.activateTab(t0);
    mgr.switchWorkspace(ws1);
    check(mgr.workspaceLastActiveTabId(ws0) == t0,
        "RAV-76: switching away saves the outgoing Space's last active non-Essential tab for pager snapshots");

    mgr.activateTab(t1);
    mgr.switchWorkspace(ws0);
    check(mgr.workspaceLastActiveTabId(ws1) == t1,
        "RAV-76: switching back saves Work Space's last active tab");

    // Closing the saved tab makes workspaceLastActiveTabId return -1 cleanly.
    mgr.closeTab(t1);
    check(mgr.workspaceLastActiveTabId(ws1) == -1,
        "RAV-76: closing a Space's saved lastActiveTabId returns -1");

    // Essential tabs are never stored as Space-local lastActiveTabId.
    mgr.activateTab(ess);
    mgr.switchWorkspace(ws1);
    check(mgr.workspaceLastActiveTabId(ws0) != ess,
        "RAV-76: an active Essential tab never overwrites a Space's lastActiveTabId");
    check(mgr.workspaceLastActiveTabId(QStringLiteral("nonexistent-space")) == -1,
        "RAV-76: nonexistent Space returns -1");

    // Per-Space pinned/today counts used by SpacePagerPage's SectionDivider.
    mgr.setTabPinned(t0, true);
    int const t0Today = mgr.createTabInWorkspace(ws0, QStringLiteral("https://ravelbrowser.com/today"), false);
    Q_UNUSED(t0Today);
    check(mgr.workspacePinnedCount(ws0) == 1 && mgr.workspaceTodayCount(ws0) == 1,
        "RAV-76: workspacePinnedCount/workspaceTodayCount report per-Space counts excluding Essentials");
    check(mgr.workspacePinnedCount(ws1) == 0 && mgr.workspaceTodayCount(ws1) == 0,
        "RAV-76: empty Space has zero pinned and today counts");
}

void test_rav88_space_switch_replaces_rows_cleanly()
{
    Ravel::TabManager mgr;
    QString const personalWs = mgr.currentWorkspaceId();
    QString const importedWs = mgr.createWorkspace(QStringLiteral("Ardia Imported"), QStringLiteral("A"), QColor(QStringLiteral("#BB9AF7")));

    // Build an Ardia-like imported Space with pinned folders, loose pinned tabs, and Today tabs.
    QVector<Ravel::ImportPlanFolder> folders;
    Ravel::ImportPlanFolder movedFolder;
    movedFolder.key = QStringLiteral("f_move");
    movedFolder.name = QStringLiteral("Projects");
    movedFolder.forcePinned = true;
    folders.append(movedFolder);

    for (int f = 0; f < 6; ++f) {
        Ravel::ImportPlanFolder extra;
        extra.key = QStringLiteral("f_%1").arg(f);
        extra.name = QStringLiteral("Imported Folder %1").arg(f + 1);
        extra.forcePinned = true;
        folders.append(extra);
    }

    QVector<Ravel::ImportPlanItem> items;
    for (int i = 0; i < 5; ++i) {
        Ravel::ImportPlanItem it;
        it.url = QStringLiteral("https://proj%1.example.test/").arg(i);
        it.title = QStringLiteral("Project %1").arg(i + 1);
        it.folderKey = QStringLiteral("f_move");
        it.forcePinned = true;
        items.append(it);
    }
    for (int f = 0; f < 6; ++f) {
        for (int i = 0; i < 3; ++i) {
            Ravel::ImportPlanItem it;
            it.url = QStringLiteral("https://imp%1-%2.example.test/").arg(f).arg(i);
            it.title = QStringLiteral("Imported %1-%2").arg(f).arg(i);
            it.folderKey = QStringLiteral("f_%1").arg(f);
            it.forcePinned = true;
            items.append(it);
        }
    }
    for (int i = 0; i < 12; ++i) {
        Ravel::ImportPlanItem it;
        it.url = QStringLiteral("https://today%1.example.test/").arg(i);
        it.title = QStringLiteral("Imported Today %1").arg(i + 1);
        it.forceToday = true;
        items.append(it);
    }
    auto const applied = mgr.applyImportPlan(importedWs, true, folders, items);
    check(applied.addedFolders == 7 && applied.addedTabs == 35,
        "RAV-88: Ardia-like import fixture creates folders, pinned tabs, and Today tabs");

    // Move the "Projects" folder and one Today tab from the imported Space into Personal.
    QString movedGroupId;
    int movedTabId = -1;
    for (auto const& g : mgr.groups()) {
        if (g.workspaceId == importedWs && g.name == QStringLiteral("Projects")) {
            movedGroupId = g.id;
            break;
        }
    }
    for (auto const& t : mgr.tabs()) {
        if (t.workspaceId == importedWs && !t.isPinned && !t.isEssential) {
            movedTabId = t.id;
            break;
        }
    }
    QVariantMap const moveGrpRes = mgr.moveGroupToWorkspace(movedGroupId, personalWs);
    QVariantMap const moveTabRes = mgr.moveTabToWorkspace(movedTabId, personalWs);
    check(moveGrpRes.value(QStringLiteral("ok")).toBool() && moveTabRes.value(QStringLiteral("ok")).toBool(),
        "RAV-88: moving imported folder and tab into Personal succeeds");
    mgr.setGroupExpanded(movedGroupId, true);

    // Ensure Personal also has an active Today tab (like Erik's namelix.com/app).
    mgr.switchWorkspace(personalWs);
    int const activePersonalTab = mgr.createTab(QStringLiteral("https://namelix.example.test/app"), true);
    mgr.createTab(QStringLiteral("https://today-b.example.test/"), false);

    // Switch to the imported Space and expand its folders so it has many rows above & below divider.
    mgr.switchWorkspace(importedWs);
    for (auto const& g : mgr.groups()) {
        if (g.workspaceId == importedWs)
            mgr.setGroupExpanded(g.id, true);
    }

    Ravel::SidebarListModel model;
    model.setTabManager(&mgr);
    int const importedRowCount = model.rowCount();
    check(importedRowCount >= 35, "RAV-88: imported Space has full pinned + divider + Today row set");

    QVector<QPair<int, int>> removedRanges;
    QVector<QPair<int, int>> insertedRanges;
    int modelResets = 0;
    QObject::connect(&model, &QAbstractItemModel::rowsRemoved, &model,
        [&](QModelIndex const&, int first, int last) { removedRanges.append({ first, last }); });
    QObject::connect(&model, &QAbstractItemModel::rowsInserted, &model,
        [&](QModelIndex const&, int first, int last) { insertedRanges.append({ first, last }); });
    QObject::connect(&model, &QAbstractItemModel::modelReset, &model, [&]() { ++modelResets; });

    // Switch from Imported Space -> Personal.
    // SidebarListModel must NOT keep "divider" anchored across Spaces (which triggers Qt QQuickListView's
    // empty visibleItems / blank list bug when the outgoing Space was scrolled). Instead it replaces
    // the entire row range in one remove-all + one insert-all with zero modelReset so ListView reuseItems
    // pools and reuses delegates cleanly and resets originY/contentY to 0.
    mgr.switchWorkspace(personalWs);
    int const personalRowCount = model.rowCount();
    bool const singleFullRemove = (removedRanges.size() == 1
        && removedRanges.first().first == 0
        && removedRanges.first().second == importedRowCount - 1);
    bool const singleFullInsert = (insertedRanges.size() == 1
        && insertedRanges.first().first == 0
        && insertedRanges.first().second == personalRowCount - 1);
    check(modelResets == 0 && singleFullRemove && singleFullInsert,
        "RAV-88: switching Spaces replaces all rows in one remove-all + one insert-all without anchoring divider or resetting model");
    check(model.rowIndexForGroup(movedGroupId) == 0
            && model.rowAt(0) && model.rowAt(0)->isExpanded
            && model.rowIndexForTab(activePersonalTab) >= 0
            && model.rowIndexForTab(movedTabId) >= 0,
        "RAV-88: Personal Space shows moved expanded folder and tabs after switch");

    // Same-Space operations must still diff incrementally without replacing the whole list.
    removedRanges.clear();
    insertedRanges.clear();
    modelResets = 0;
    mgr.setGroupExpanded(movedGroupId, false);
    bool const incrementalCollapse = (modelResets == 0
        && removedRanges.size() == 1
        && removedRanges.first().first > 0
        && removedRanges.first().second < personalRowCount - 1
        && insertedRanges.isEmpty());
    check(incrementalCollapse,
        "RAV-88: same-Space folder collapse still uses incremental diff without replacing divider");

    // Explicit workspaceId mode (Space Organizer / RAV-76 SpacePagerPage) must also replace cleanly.
    Ravel::SidebarListModel explicitModel;
    explicitModel.setTabManager(&mgr);
    explicitModel.setWorkspaceId(importedWs);
    int const expOldCount = explicitModel.rowCount();
    QVector<QPair<int, int>> expRemoved;
    QVector<QPair<int, int>> expInserted;
    int expResets = 0;
    QObject::connect(&explicitModel, &QAbstractItemModel::rowsRemoved, &explicitModel,
        [&](QModelIndex const&, int first, int last) { expRemoved.append({ first, last }); });
    QObject::connect(&explicitModel, &QAbstractItemModel::rowsInserted, &explicitModel,
        [&](QModelIndex const&, int first, int last) { expInserted.append({ first, last }); });
    QObject::connect(&explicitModel, &QAbstractItemModel::modelReset, &explicitModel, [&]() { ++expResets; });
    explicitModel.setWorkspaceId(personalWs);
    int const expNewCount = explicitModel.rowCount();
    check(expResets == 0
            && expRemoved.size() == 1 && expRemoved.first().first == 0 && expRemoved.first().second == expOldCount - 1
            && expInserted.size() == 1 && expInserted.first().first == 0 && expInserted.first().second == expNewCount - 1,
        "RAV-88: explicit workspaceId switch also replaces all rows cleanly with zero modelReset");
}

void test_workspace_reordering()
{
    using namespace Ravel;

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    cfg.setAutomationSpaceEnabled(true);

    TabManager mgr;
    mgr.setConfigForTesting(&cfg);
    mgr.setAutoSaveEnabled(false);

    WorkspacesModel wsModel;
    wsModel.setTabManager(&mgr);

    QString const personal = QStringLiteral("default");
    QString const work = mgr.createWorkspace(QStringLiteral("Work"), QStringLiteral("W"), QColor(QStringLiteral("#9ECE6A")));
    QString const research = mgr.createWorkspace(QStringLiteral("Research"), QString(), QColor(QStringLiteral("#F7768E")));
    cfg.setSpaceLoginsMode(research, QStringLiteral("sandboxed"));
    QString const automation = mgr.ensureAutomationSpace();

    int const pTab = mgr.createTabInWorkspace(personal, QStringLiteral("https://personal.example.com"), true);
    Q_UNUSED(pTab);
    int const wTab = mgr.createTabInWorkspace(work, QStringLiteral("https://work.example.com"), false);
    mgr.switchWorkspace(work);
    mgr.activateTab(wTab);
    check(mgr.activeWorkspaceId() == work && mgr.activeTabId() == wTab,
        "RAV-87: Work starts active with wTab");

    auto visibleOrder = [&]() {
        QStringList out;
        for (int i = 0; i < wsModel.rowCount(); ++i)
            out.append(wsModel.data(wsModel.index(i, 0), WorkspacesModel::WorkspaceIdRole).toString());
        return out;
    };

    check(visibleOrder() == QStringList({ personal, work, research, automation }),
        "RAV-87: initial order is Personal, Work, Research, Automation");

    int rowsMovedCount = 0;
    int modelResetCount = 0;
    int activeChangedCount = 0;
    QObject::connect(&wsModel, &QAbstractItemModel::rowsMoved, &wsModel, [&]() { ++rowsMovedCount; });
    QObject::connect(&wsModel, &QAbstractItemModel::modelReset, &wsModel, [&]() { ++modelResetCount; });
    QObject::connect(&mgr, &TabManager::activeWorkspaceChanged, &mgr, [&]() { ++activeChangedCount; });

    // Boundary & invalid calls refuse cleanly.
    check(!mgr.moveWorkspaceByDelta(personal, -1), "RAV-87: cannot move first Space left");
    check(!mgr.moveWorkspaceByDelta(automation, +1), "RAV-87: cannot move last Space right");
    check(!mgr.moveWorkspace(work, 1), "RAV-87: moving Space to its own index returns false");
    check(!mgr.moveWorkspace(work, -1) && !mgr.moveWorkspace(work, 4), "RAV-87: out-of-range target index returns false");
    check(!mgr.moveWorkspace(QStringLiteral("no-such-space"), 0), "RAV-87: unknown Space ID returns false");
    check(!mgr.moveWorkspaceByDelta(work, 0), "RAV-87: zero delta returns false");
    check(mgr.workspaceVisibleIndex(QStringLiteral("no-such-space")) == -1, "RAV-87: unknown Space visible index is -1");

    // Move left: active Space (Work: 1 -> 0).
    check(mgr.moveWorkspaceByDelta(work, -1), "RAV-87: move active Work Space left");
    check(visibleOrder() == QStringList({ work, personal, research, automation }),
        "RAV-87: Work moved left ahead of Personal");
    auto const page = wsModel.pagerInfoAt(wsModel.indexOfWorkspace(work));
    check(page.value(QStringLiteral("index")).toInt() == 0 && page.value(QStringLiteral("workspaceId")).toString() == work
            && page.value(QStringLiteral("name")).toString() == QStringLiteral("Work")
            && page.value(QStringLiteral("icon")).toString() == QStringLiteral("W")
            && page.value(QStringLiteral("accent")).value<QColor>() == mgr.activeWorkspaceAccent()
            && page.value(QStringLiteral("tabCount")).toInt() == 1,
        "RAV-501: cached page metadata follows the moved Space");
    check(wsModel.indexOfWorkspace(QStringLiteral("missing")) == -1 && wsModel.pagerInfoAt(-1).isEmpty()
            && wsModel.pagerInfoAt(wsModel.rowCount()).isEmpty(),
        "RAV-501: missing Spaces and out-of-range pages have no metadata");
    check(mgr.activeWorkspaceId() == work && mgr.activeTabId() == wTab,
        "RAV-87: active Space and tab stay active after moving active Space");

    // Move right: Research (2 -> 3, past Automation).
    check(mgr.moveWorkspaceByDelta(research, +1), "RAV-87: move sandboxed Research Space right past Automation");
    check(visibleOrder() == QStringList({ work, personal, automation, research }),
        "RAV-87: Research moved after Automation with no special cases");

    // Move last -> first: Research (3 -> 0).
    check(mgr.moveWorkspace(research, 0), "RAV-87: move Research from last to first");
    check(visibleOrder() == QStringList({ research, work, personal, automation }),
        "RAV-87: Research moved to index 0");

    // Move Automation to index 0, then move Personal to last.
    check(mgr.moveWorkspace(automation, 0), "RAV-87: move Automation Space to first");
    check(visibleOrder() == QStringList({ automation, research, work, personal }),
        "RAV-87: Automation Space moves like any other Space");
    check(mgr.moveWorkspace(research, 3), "RAV-87: move Research to last");
    check(visibleOrder() == QStringList({ automation, work, personal, research }),
        "RAV-87: Research moved to last index");

    check(rowsMovedCount == 5 && modelResetCount == 0,
        "RAV-87: WorkspacesModel emits rowsMoved (not modelReset) on single-Space moves");
    check(activeChangedCount == 0 && mgr.activeWorkspaceId() == work && mgr.activeTabId() == wTab,
        "RAV-87: reordering never emits activeWorkspaceChanged and keeps active Space intact");

    // Move destinations follow the visible dots, including Automation.
    QVariantList const dests = mgr.moveDestinationsFor(QStringLiteral("tab"), QString::number(wTab));
    QStringList destIds;
    for (QVariant const& dv : dests)
        destIds.append(dv.toMap().value(QStringLiteral("workspaceId")).toString());
    check(destIds == QStringList({ automation, personal, research }),
        "RAV-87: moveDestinationsFor follows reordered Spaces");

    // switchWorkspaceByIndex, nextWorkspace, previousWorkspace follow new order [automation, work, personal, research].
    check(mgr.switchWorkspaceByIndex(0) && mgr.activeWorkspaceId() == automation,
        "RAV-87: switchWorkspaceByIndex(0) follows new order (Automation)");
    mgr.nextWorkspace();
    check(mgr.activeWorkspaceId() == work, "RAV-87: nextWorkspace advances to Work");
    mgr.nextWorkspace();
    check(mgr.activeWorkspaceId() == personal, "RAV-87: nextWorkspace advances to Personal");
    mgr.previousWorkspace();
    check(mgr.activeWorkspaceId() == work, "RAV-87: previousWorkspace returns to Work");

    // Hidden Automation Space is skipped when moving visible Spaces.
    cfg.setAutomationSpaceEnabled(false);
    check(visibleOrder() == QStringList({ work, personal, research }),
        "RAV-87: disabling Automation hides it from visible order");
    check(mgr.workspaceVisibleIndex(automation) == -1,
        "RAV-87: hidden Automation Space reports visible index -1");
    check(mgr.moveWorkspaceByDelta(personal, -1),
        "RAV-87: moving visible Space left skips hidden Automation slot");
    check(visibleOrder() == QStringList({ personal, work, research }),
        "RAV-87: visible order updated cleanly while Automation is hidden");
    check(mgr.moveWorkspaceByDelta(personal, +1),
        "RAV-87: moving visible Space right works while Automation is hidden");
    check(visibleOrder() == QStringList({ work, personal, research }),
        "RAV-87: visible order restored while Automation is hidden");
    cfg.setAutomationSpaceEnabled(true);
    check(visibleOrder() == QStringList({ automation, work, personal, research }),
        "RAV-87: re-enabling Automation restores it in its slot");

    // Save/load round-trip preserves exact order (including Automation & Sandboxed) and active Space.
    QTemporaryDir tmpDir;
    check(tmpDir.isValid(), "RAV-87: temp dir created for session round-trip");
    QString const sessionPath = tmpDir.filePath(QStringLiteral("session.json"));
    mgr.setSessionPathForTesting(sessionPath);
    check(mgr.saveSessionNow(), "RAV-87: saveSessionNow writes reordered session");

    TabManager reloaded;
    reloaded.setConfigForTesting(&cfg);
    reloaded.setAutoSaveEnabled(false);
    reloaded.setSessionPathForTesting(sessionPath);
    check(reloaded.loadSession(/*deferAllTabs=*/true), "RAV-87: reloaded session cleanly");
    QStringList reloadedOrder;
    for (auto const& ws : reloaded.workspaces())
        reloadedOrder.append(ws.id);
    check(reloadedOrder == QStringList({ automation, work, personal, research })
            && reloaded.activeWorkspaceId() == work,
        "RAV-87: reordered Spaces and active Space survive save/load round-trip");

    // Old v1 session JSON without any extra order key loads in its existing order.
    QString const legacyPath = tmpDir.filePath(QStringLiteral("legacy.json"));
    QJsonObject legacyRoot;
    legacyRoot.insert(QStringLiteral("version"), 1);
    legacyRoot.insert(QStringLiteral("activeWorkspaceId"), QStringLiteral("legacy-b"));
    legacyRoot.insert(QStringLiteral("workspaces"), QJsonArray {
        QJsonObject { { QStringLiteral("id"), QStringLiteral("legacy-a") }, { QStringLiteral("name"), QStringLiteral("Alpha") } },
        QJsonObject { { QStringLiteral("id"), QStringLiteral("legacy-b") }, { QStringLiteral("name"), QStringLiteral("Beta") } },
        QJsonObject { { QStringLiteral("id"), QStringLiteral("legacy-c") }, { QStringLiteral("name"), QStringLiteral("Gamma") } },
    });
    legacyRoot.insert(QStringLiteral("tabs"), QJsonArray {
        QJsonObject { { QStringLiteral("id"), 1 }, { QStringLiteral("title"), QStringLiteral("A") },
            { QStringLiteral("url"), QStringLiteral("https://a.example.com") }, { QStringLiteral("workspaceId"), QStringLiteral("legacy-a") } },
    });
    check(SessionStore::saveJsonToFile(legacyPath, legacyRoot), "RAV-87: wrote legacy session fixture");

    TabManager legacyMgr;
    legacyMgr.setAutoSaveEnabled(false);
    legacyMgr.setSessionPathForTesting(legacyPath);
    check(legacyMgr.loadSession(/*deferAllTabs=*/true), "RAV-87: legacy session loads");
    QStringList legacyOrder;
    for (auto const& ws : legacyMgr.workspaces())
        legacyOrder.append(ws.id);
    check(legacyOrder == QStringList({ QStringLiteral("legacy-a"), QStringLiteral("legacy-b"), QStringLiteral("legacy-c") })
            && legacyMgr.activeWorkspaceId() == QStringLiteral("legacy-b"),
        "RAV-87: old session with no saved order key keeps its existing order");
}

void test_rav160_transient_active_state_does_not_save_session()
{
    using namespace Ravel;
    QTemporaryDir tempDir;
    QString const path = tempDir.filePath(QStringLiteral("state/ravel/session.json"));

    TabManager mgr;
    mgr.setSessionPathForTesting(path);
    mgr.setAutoSaveEnabled(true);
    int const t1 = mgr.createTab(QStringLiteral("https://x.com/LadybirdBrowser"), true);
    check(mgr.saveSessionNow() && mgr.waitForSessionWrites(10000),
        "RAV-160: initial session save succeeds");

    qint64 const snapsBefore = mgr.sessionSaveStats().value(QStringLiteral("snapshots")).toLongLong();
    quint64 const writtenBefore = mgr.sessionSaveStats().value(QStringLiteral("written")).toULongLong();

    // Transient UI signals on the active tab (zoom, fullscreen, link hover / loadProgress via activeTabStateChanged)
    // must NOT arm session.json autosaves.
    for (int i = 0; i < 10; ++i) {
        mgr.syncTabZoomLevel(t1, 1.0 + (i % 2) * 0.1);
        mgr.setTabHtmlFullscreenForTesting(t1, (i % 2) == 0);
        emit mgr.activeTabStateChanged();
    }

    QElapsedTimer wait;
    wait.start();
    while (wait.elapsed() < 450) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    mgr.waitForSessionWrites(5000);

    qint64 const snapsAfterTransient = mgr.sessionSaveStats().value(QStringLiteral("snapshots")).toLongLong();
    quint64 const writtenAfterTransient = mgr.sessionSaveStats().value(QStringLiteral("written")).toULongLong();
    check(snapsAfterTransient == snapsBefore && writtenAfterTransient == writtenBefore,
        "RAV-160: transient activeTabStateChanged bursts do not trigger session snapshots or disk writes");

    // Real persisted mutations still schedule and complete an autosave cleanly.
    mgr.createTab(QStringLiteral("https://x.com/ladybirdbrowser/status/2124895696516202969"), false);
    QElapsedTimer saveWait;
    saveWait.start();
    while (saveWait.elapsed() < 2000
        && mgr.sessionSaveStats().value(QStringLiteral("snapshots")).toLongLong() == snapsBefore) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    check(mgr.waitForSessionWrites(10000)
            && mgr.sessionSaveStats().value(QStringLiteral("snapshots")).toLongLong() > snapsBefore
            && session_on_disk_has_url(path, QStringLiteral("https://x.com/ladybirdbrowser/status/2124895696516202969")),
        "RAV-160: real persisted tab mutation still triggers debounced background session save");
}

// RAV-265: tabs closed as one split or stack come back together: one line in Recently Closed, one
// Ctrl+Shift+T, and a split or stack again.
void test_rav265_closed_together_comes_back_together()
{
    using namespace Ravel;
    auto url = [](char const* name) { return QStringLiteral("https://%1.example/").arg(QLatin1String(name)); };
    auto rowOf = [](TabManager const& m, QString const& wanted) {
        for (int row = 0; row < m.rowCount(); ++row) {
            if (m.data(m.index(row, 0), TabManager::UrlRole).toString() == wanted)
                return row;
        }
        return -1;
    };
    auto idOf = [&](TabManager const& m, QString const& wanted) {
        int const row = rowOf(m, wanted);
        return row < 0 ? -1 : m.data(m.index(row, 0), TabManager::TabIdRole).toInt();
    };
    RavelConfig cfg(false);

    // A split of three, with its own widths and the middle pane in front.
    {
        TabManager m;
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
        m.createTab(url("before"), true);
        int const a = m.createTab(url("a"), true);
        int const b = m.createTab(url("b"), false);
        int const c = m.createTab(url("c"), false);
        m.createTab(url("after"), false);
        m.setTabPresentationForTesting(a, QStringLiteral("Page A"), {});
        m.setTabPresentationForTesting(b, QStringLiteral("Page B"), {});
        m.setTabPresentationForTesting(c, QStringLiteral("Page C"), {});
        QString const split = m.splitTabs(a, b);
        m.splitTabs(b, c);
        m.setSplitPaneRatios(split, { 0.5, 0.3, 0.2 });
        m.activateTab(b);
        m.clearClosedTabsForTesting();

        check(m.requestCloseSplitGroup(split) && m.rowCount() == 2, "RAV-265: the whole split closes");
        QVariantList const listed = m.closedTabsForWorkspace(QStringLiteral("default"), 10);
        check(m.closedTabCount() == 1 && listed.size() == 1,
            "RAV-265: a split closed as a whole is one line in Recently Closed");
        QVariantMap const line = listed.value(0).toMap();
        check(line.value(QStringLiteral("title")).toString() == QStringLiteral("Page A + Page B + Page C")
                && line.value(QStringLiteral("detail")).toString() == QStringLiteral("Split of 3 tabs")
                && line.value(QStringLiteral("kind")).toString() == QStringLiteral("split")
                && line.value(QStringLiteral("tabCount")).toInt() == 3,
            "RAV-265: that line names every tab and says it was a split");

        int const shown = m.reopenLastClosedTab();
        auto const* tab = m.tabById(shown);
        auto const* sg = tab ? m.splitGroupById(tab->splitGroupId) : nullptr;
        check(m.rowCount() == 5 && sg && sg->paneTabIds.size() == 3
                && sg->paneTabIds == QVector<int> { idOf(m, url("a")), idOf(m, url("b")), idOf(m, url("c")) },
            "RAV-265: one Ctrl+Shift+T brings all three back as a split, in the same order");
        check(sg && qAbs(sg->paneRatios.at(0) - 0.5) < 0.001 && qAbs(sg->paneRatios.at(2) - 0.2) < 0.001,
            "RAV-265: the panes keep their widths");
        check(shown == idOf(m, url("b")) && m.activeTabId() == shown && m.activeSplitPaneIds().size() == 3,
            "RAV-265: the pane that was in front is in front again, with the others beside it");
        check(rowOf(m, url("before")) == 0 && rowOf(m, url("a")) == 1 && rowOf(m, url("c")) == 3 && rowOf(m, url("after")) == 4,
            "RAV-265: the split goes back to its old place");
        check(m.closedTabCount() == 0 && m.reopenLastClosedTab() == -1 && m.rowCount() == 5,
            "RAV-265: nothing is left to bring back a second time");
    }

    // A pinned stack in a folder, brought back from its line in Recently Closed.
    {
        TabManager m;
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
        int const other = m.createTab(url("other"), true);
        QString const folder = m.createGroup(QStringLiteral("Folder"), /*isPinned=*/true);
        int const a = m.createTabInGroup(folder, url("a"), false);
        int const b = m.createTabInGroup(folder, url("b"), false);
        int const c = m.createTabInGroup(folder, url("c"), false);
        QString const stack = m.stackTabs(a, b);
        m.stackTabs(a, c);
        m.renameStack(stack, QStringLiteral("Reading"));
        m.activateTab(c);
        m.activateTab(other);
        m.clearClosedTabsForTesting();

        // One tab closed out of the stack first, then the rest of it: two separate steps back.
        check(m.closeTab(b) && m.requestCloseStack(stack) && m.rowCount() == 1, "RAV-265: the whole stack closes");
        QVariantList const listed = m.closedTabsForWorkspace(QStringLiteral("default"), 10);
        QVariantMap const line = listed.value(0).toMap();
        check(listed.size() == 2 && line.value(QStringLiteral("title")).toString() == QStringLiteral("Reading")
                && line.value(QStringLiteral("detail")).toString() == QStringLiteral("Stack of 2 tabs")
                && line.value(QStringLiteral("kind")).toString() == QStringLiteral("stack"),
            "RAV-265: a stack closed as a whole is one line with the stack's name");

        int const shown = m.reopenClosedTabAt(line.value(QStringLiteral("index")).toInt());
        auto const* tab = m.tabById(shown);
        auto const* st = tab ? m.stackById(tab->stackId) : nullptr;
        check(st && st->name == QStringLiteral("Reading") && !st->isEssential
                && st->memberTabIds == QVector<int> { idOf(m, url("a")), idOf(m, url("c")) },
            "RAV-265: picking it in Recently Closed brings the stack back with its name and order");
        check(tab && tab->url == url("c") && m.activeTabId() == shown && tab->isPinned && tab->groupId == folder,
            "RAV-265: the tab last used in the stack is shown, still pinned in its folder");
        auto const* asleep = m.tabById(idOf(m, url("a")));
        check(tab && tab->isLoaded && asleep && !asleep->isLoaded,
            "RAV-265: only the shown tab of the stack loads");

        int const again = m.reopenLastClosedTab();
        tab = m.tabById(again);
        st = tab ? m.stackById(tab->stackId) : nullptr;
        check(tab && tab->url == url("b") && st && st->memberTabIds.size() == 3 && st->memberTabIds.at(1) == again,
            "RAV-265: the tab closed out of the stack before it goes back into it");
    }

    // An Essential stack goes back to its old tile.
    {
        TabManager m;
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
        QVector<int> ids;
        for (char const* name : { "e0", "e1", "e2", "e3" }) {
            ids.append(m.createTab(url(name), true));
            m.setTabEssential(ids.last(), true);
        }
        QString const stack = m.stackTabs(ids.at(1), ids.at(2));
        QStringList const slotsBefore = m.essentialSlots();
        m.clearClosedTabsForTesting();
        check(m.requestCloseStack(stack), "RAV-265: an Essential stack closes");
        int const shown = m.reopenLastClosedTab();
        auto const* tab = m.tabById(shown);
        check(tab && tab->isEssential && !tab->stackId.isEmpty() && m.essentialSlots() == slotsBefore,
            "RAV-265: an Essential stack comes back in its old tile");
    }

    // "Leave site?" and the person stays: nothing closes and nothing is listed. Leaving lists it once.
    {
        TabManager m;
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
        QSet<int> asks;
        m.setCloseHooksForTesting({
            .isLiveWebTab = [](int) { return true; },
            .needsBeforeUnloadCheck = [&](int id) { return asks.contains(id); },
            .requestClose = [](int) {},
            .requestClosePreflight = [](int) {},
            .requestCloseWithoutPrompting = [](int) {},
            .answerBeforeUnload = {},
            .restoreDrainedTab = {},
        });
        int const a = m.createTab(url("a"), true);
        int const b = m.createTab(url("b"), false);
        QString const split = m.splitTabs(a, b);
        asks.insert(b);
        m.clearClosedTabsForTesting();
        m.requestCloseSplitGroup(split);
        m.notifyPreflightCompletedForTesting(b, false);
        check(m.rowCount() == 2 && m.splitGroupById(split) && m.closedTabCount() == 0,
            "RAV-265: staying on the page keeps the split and lists nothing");
        m.requestCloseSplitGroup(split);
        m.notifyPreflightCompletedForTesting(b, true);
        m.notifyEngineClosedForTesting(b);
        check(m.rowCount() == 0 && m.closedTabCount() == 1
                && m.closedTabsForWorkspace(QStringLiteral("default"), 10).value(0).toMap().value(QStringLiteral("tabCount")).toInt() == 2,
            "RAV-265: leaving closes the split and lists it once");
        m.reopenLastClosedTab();
        check(m.rowCount() == 2 && m.activeSplitPaneIds().size() == 2, "RAV-265: and it comes back as a split");
    }

    // Tabs with nothing to bring back are left out, as when they are closed alone.
    {
        TabManager m;
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
        int const a = m.createTab(url("a"), true);
        int const empty = m.createSplitWithNewTab(a, QString());
        m.clearClosedTabsForTesting();
        check(empty >= 0 && m.closeSplitGroup(m.tabById(a)->splitGroupId) && m.closedTabCount() == 1,
            "RAV-265: a split with an empty pane lists only the real tab");
        QVariantMap const line = m.closedTabsForWorkspace(QStringLiteral("default"), 10).value(0).toMap();
        int const shown = m.reopenLastClosedTab();
        check(line.value(QStringLiteral("detail")).toString() == QStringLiteral("a.example")
                && m.rowCount() == 1 && m.tabById(shown) && m.tabById(shown)->splitGroupId.isEmpty(),
            "RAV-265: it comes back as an ordinary tab");
    }

    // Sandboxed tabs: never listed, and only back in a Space with those logins, as for a single tab.
    {
        TabManager m;
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
        m.createTab(url("home"), true);
        QString const sandbox = m.createWorkspace(QStringLiteral("Sandbox"));
        cfg.setSpaceLoginsMode(sandbox, QStringLiteral("sandboxed"));
        m.switchWorkspace(sandbox);
        int const a = m.createTab(url("a"), true);
        int const b = m.createTab(url("b"), false);
        m.clearClosedTabsForTesting();
        check(m.isWorkspaceSandboxed(sandbox) && m.closeSplitGroup(m.splitTabs(a, b))
                && m.closedTabsForWorkspace(sandbox, 10).isEmpty()
                && m.closedTabsForWorkspace(QStringLiteral("default"), 10).isEmpty(),
            "RAV-265: a Sandboxed split is listed nowhere");
        m.switchWorkspace(QStringLiteral("default"));
        check(m.reopenLastClosedTab() == -1, "RAV-265: a Sandboxed split never comes back in another Space");
        m.switchWorkspace(sandbox);
        int const shown = m.reopenLastClosedTab();
        check(shown >= 0 && m.tabById(shown)->workspaceId == sandbox && m.activeSplitPaneIds().size() == 2,
            "RAV-265: in its own Space a Sandboxed split comes back, as a single tab does");
    }
}

// RAV-268: a folder closed with its tabs comes back whole: one line in Recently Closed, one Ctrl+Shift+T.
void test_rav268_closed_folder_comes_back()
{
    using namespace Ravel;
    auto url = [](QString const& name) { return QStringLiteral("https://%1.example/").arg(name); };
    auto rowOf = [&](TabManager const& m, QString const& name) {
        for (int row = 0; row < m.rowCount(); ++row) {
            if (m.data(m.index(row, 0), TabManager::UrlRole).toString() == url(name))
                return row;
        }
        return -1;
    };
    auto tabOf = [&](TabManager const& m, QString const& name) -> TabEntry const* {
        int const row = rowOf(m, name);
        return row < 0 ? nullptr : m.tabById(m.data(m.index(row, 0), TabManager::TabIdRole).toInt());
    };
    auto folderNamed = [](TabManager const& m, QString const& name) -> TabGroupEntry const* {
        for (auto const& g : m.groups()) {
            if (g.name == name)
                return &g;
        }
        return nullptr;
    };
    auto loadedCount = [](TabManager const& m) {
        return std::count_if(m.tabs().cbegin(), m.tabs().cend(), [](TabEntry const& t) { return t.isLoaded; });
    };
    auto listed = [](TabManager const& m, QString const& space = QStringLiteral("default")) {
        return m.closedTabsForWorkspace(space, 25);
    };
    RavelConfig cfg(false);
    auto prepare = [&](TabManager& m) {
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
    };

    // A folder between two others, with a tab, a split, a stack and a folder of its own.
    {
        TabManager m;
        prepare(m);
        SidebarListModel sidebar;
        sidebar.setTabManager(&m);
        auto sidebarText = [&]() {
            QStringList out;
            for (int i = 0; i < sidebar.rowCount(); ++i)
                out << QStringLiteral("%1 %2 %3").arg(sidebar.rowAt(i)->kind, sidebar.rowAt(i)->title).arg(sidebar.rowAt(i)->depth);
            return out;
        };
        int const today = m.createTab(url(QStringLiteral("today")), true);
        QString const before = m.createGroup(QStringLiteral("Before"), /*isPinned=*/true);
        m.createTabInGroup(before, url(QStringLiteral("b")), false);
        QString const work = m.createGroup(QStringLiteral("Work"), /*isPinned=*/true, QColor(QStringLiteral("#9ECE6A")));
        m.setGroupViewMode(work, QStringLiteral("list"));
        int const w1 = m.createTabInGroup(work, url(QStringLiteral("w1")), false);
        int const s1 = m.createTabInGroup(work, url(QStringLiteral("s1")), false);
        int const s2 = m.createTabInGroup(work, url(QStringLiteral("s2")), false);
        int const k1 = m.createTabInGroup(work, url(QStringLiteral("k1")), false);
        int const k2 = m.createTabInGroup(work, url(QStringLiteral("k2")), false);
        QString const inner = m.createGroup(QStringLiteral("Inner"), true, QColor(QStringLiteral("#F7768E")), work);
        m.setGroupViewMode(inner, QStringLiteral("grid"));
        m.createTabInGroup(inner, url(QStringLiteral("i1")), false);
        QString const emptyInner = m.createGroup(QStringLiteral("Empty inside"), true, QColor(), work);
        QString const after = m.createGroup(QStringLiteral("After"), /*isPinned=*/true);
        m.createTabInGroup(after, url(QStringLiteral("a")), false);
        QString const split = m.splitTabs(s1, s2);
        m.setSplitPaneRatios(split, { 0.7, 0.3 });
        QString const stack = m.stackTabs(k1, k2);
        m.renameStack(stack, QStringLiteral("Reading"));
        m.activateTab(w1);
        m.activateTab(today);
        m.clearClosedTabsForTesting();
        QStringList const sidebarBefore = sidebarText();
        int const rowsBefore = m.rowCount();

        check(m.requestCloseGroup(work) && !m.groupById(work) && !m.groupById(inner) && !m.groupById(emptyInner)
                && m.rowCount() == rowsBefore - 6,
            "RAV-268: the folder closes with everything in it");
        QVariantMap const line = listed(m).value(0).toMap();
        check(m.closedTabCount() == 1 && listed(m).size() == 1,
            "RAV-268: a closed folder is one line in Recently Closed");
        check(line.value(QStringLiteral("title")).toString() == QStringLiteral("Work")
                && line.value(QStringLiteral("detail")).toString() == QStringLiteral("Folder of 6 tabs")
                && line.value(QStringLiteral("kind")).toString() == QStringLiteral("folder")
                && line.value(QStringLiteral("tabCount")).toInt() == 6
                && line.value(QStringLiteral("icon")).toString() == QStringLiteral("folder"),
            "RAV-268: that line has the folder's name, how many tabs, and the folder icon");

        int const shown = m.reopenLastClosedTab();
        auto const* folder = folderNamed(m, QStringLiteral("Work"));
        auto const* innerBack = folderNamed(m, QStringLiteral("Inner"));
        check(folder && folder->color == QColor(QStringLiteral("#9ECE6A")) && folder->isPinned && folder->workspaceId == QStringLiteral("default"),
            "RAV-268: one Ctrl+Shift+T brings the folder back with its name and colour");
        if (!folder)
            return; // the rest is about what is in it
        check(innerBack && folder && innerBack->parentGroupId == folder->id && innerBack->color == QColor(QStringLiteral("#F7768E"))
                && innerBack->viewMode == QStringLiteral("grid") && folderNamed(m, QStringLiteral("Empty inside"))
                && folderNamed(m, QStringLiteral("Empty inside"))->parentGroupId == folder->id,
            "RAV-268: the folders inside it are inside it again, also an empty one");
        check(sidebarText().size() == sidebarBefore.size() && m.rowCount() == rowsBefore,
            "RAV-268: nothing is missing or doubled in the sidebar");
        bool sameOrder = true;
        QStringList const sidebarAfter = sidebarText();
        for (int i = 0; i < sidebarBefore.size() && i < sidebarAfter.size(); ++i)
            sameOrder = sameOrder && sidebarBefore.at(i) == sidebarAfter.at(i);
        check(sameOrder, "RAV-268: the folder and its tabs are in their old places, between the same folders");
        if (!sameOrder)
            std::cerr << sidebarBefore.join(QStringLiteral(" | ")).toStdString() << "\n" << sidebarAfter.join(QStringLiteral(" | ")).toStdString() << "\n";
        auto const* pane = tabOf(m, QStringLiteral("s1"));
        auto const* sg = pane ? m.splitGroupById(pane->splitGroupId) : nullptr;
        check(sg && sg->paneTabIds == QVector<int> { pane->id, tabOf(m, QStringLiteral("s2"))->id }
                && qAbs(sg->paneRatios.at(0) - 0.7) < 0.001 && folder && sg->groupId == folder->id && sg->isPinned,
            "RAV-268: the split in it is a split again, with its widths");
        auto const* member = tabOf(m, QStringLiteral("k1"));
        auto const* st = member ? m.stackById(member->stackId) : nullptr;
        check(st && st->name == QStringLiteral("Reading") && st->memberTabIds.size() == 2 && folder && member->groupId == folder->id,
            "RAV-268: the stack in it is a stack again, with its name");
        check(m.tabById(shown) && m.tabById(shown)->url == url(QStringLiteral("w1")) && m.activeTabId() == shown,
            "RAV-268: the tab last used in the folder is shown");
        check(loadedCount(m) == 4 && tabOf(m, QStringLiteral("w1"))->isLoaded && !tabOf(m, QStringLiteral("s1"))->isLoaded
                && !tabOf(m, QStringLiteral("k1"))->isLoaded && !tabOf(m, QStringLiteral("i1"))->isLoaded,
            "RAV-268: the other tabs of the folder come back asleep");
        check(m.closedTabCount() == 0 && m.reopenLastClosedTab() == -1, "RAV-268: nothing is left to bring back twice");

        // Waking one pane of the split wakes the other one, as after a restart.
        m.activateTab(tabOf(m, QStringLiteral("s1"))->id);
        check(tabOf(m, QStringLiteral("s2"))->isLoaded, "RAV-268: the panes of a split that came back asleep wake together");
    }

    // Tabs closed out of the folder earlier still find it, and a folder closed on its own goes back inside.
    {
        TabManager m;
        prepare(m);
        m.createTab(url(QStringLiteral("today")), true);
        QString const outer = m.createGroup(QStringLiteral("Outer"), true);
        m.createTabInGroup(outer, url(QStringLiteral("o1")), false);
        int const o2 = m.createTabInGroup(outer, url(QStringLiteral("o2")), false);
        QString const child = m.createGroup(QStringLiteral("Child"), true, QColor(), outer);
        m.createTabInGroup(child, url(QStringLiteral("c1")), false);
        m.clearClosedTabsForTesting();
        m.closeTab(o2);
        m.closeGroup(child);
        m.closeGroup(outer);
        check(m.closedTabCount() == 3 && listed(m).value(1).toMap().value(QStringLiteral("detail")).toString() == QStringLiteral("Folder of 1 tab"),
            "RAV-268: a folder of one tab is still listed as a folder");
        m.reopenLastClosedTab();
        m.reopenLastClosedTab();
        auto const* outerBack = folderNamed(m, QStringLiteral("Outer"));
        auto const* childBack = folderNamed(m, QStringLiteral("Child"));
        check(outerBack && childBack && childBack->parentGroupId == outerBack->id && tabOf(m, QStringLiteral("c1"))
                && tabOf(m, QStringLiteral("c1"))->groupId == childBack->id,
            "RAV-268: a folder closed on its own goes back inside the folder it was in");
        m.reopenLastClosedTab();
        outerBack = folderNamed(m, QStringLiteral("Outer"));
        check(tabOf(m, QStringLiteral("o2")) && tabOf(m, QStringLiteral("o2"))->groupId == outerBack->id && m.groups().size() == 2,
            "RAV-268: a tab closed before its folder goes back into that folder");
    }

    // A folder folded up stays folded up, and one in a folded away Pinned section is shown.
    {
        TabManager m;
        prepare(m);
        QString const folder = m.createGroup(QStringLiteral("Folded"), true);
        int const f1 = m.createTabInGroup(folder, url(QStringLiteral("f1")), false);
        m.createTabInGroup(folder, url(QStringLiteral("f2")), false);
        m.createTab(url(QStringLiteral("today")), true);
        m.activateTab(f1);
        m.setGroupExpanded(folder, false);
        m.closeGroup(folder);
        m.setPinnedCollapsed(true);
        int const shown = m.reopenLastClosedTab();
        auto const* back = folderNamed(m, QStringLiteral("Folded"));
        check(back && !back->isExpanded && back->collapsedKeptTabIds == QVector<int> { shown }
                && m.tabById(shown)->url == url(QStringLiteral("f1")),
            "RAV-268: a folded folder comes back folded, with the same tab peeking out");
        check(!m.pinnedCollapsed(), "RAV-268: a folder never comes back out of sight");
    }

    // The folder around it is gone, or in another Space now; or its own Space is gone.
    {
        TabManager m;
        prepare(m);
        m.createTab(url(QStringLiteral("today")), true);
        QString const outer = m.createGroup(QStringLiteral("Outer"), true);
        m.createTabInGroup(outer, url(QStringLiteral("o1")), false);
        QString const child = m.createGroup(QStringLiteral("Child"), true, QColor(), outer);
        m.createTabInGroup(child, url(QStringLiteral("c1")), false);
        m.clearClosedTabsForTesting();
        m.closeGroup(child);
        m.closeGroup(outer);
        m.reopenClosedTabAt(0);
        auto const* back = folderNamed(m, QStringLiteral("Child"));
        check(back && back->parentGroupId.isEmpty() && tabOf(m, QStringLiteral("c1"))->groupId == back->id,
            "RAV-268: with the folder around it gone, a folder stands on its own");

        m.reopenLastClosedTab();
        QString const other = m.createWorkspace(QStringLiteral("Other"));
        m.switchWorkspace(QStringLiteral("default"));
        QString const second = m.createGroup(QStringLiteral("Second"), true, QColor(), folderNamed(m, QStringLiteral("Outer"))->id);
        m.createTabInGroup(second, url(QStringLiteral("s1")), false);
        m.closeGroup(second);
        m.moveGroupToWorkspace(folderNamed(m, QStringLiteral("Outer"))->id, other);
        m.reopenLastClosedTab();
        back = folderNamed(m, QStringLiteral("Second"));
        check(back && back->parentGroupId.isEmpty() && back->workspaceId == QStringLiteral("default")
                && tabOf(m, QStringLiteral("s1"))->workspaceId == QStringLiteral("default"),
            "RAV-268: a folder whose old surroundings moved to another Space stays in its own");

        m.switchWorkspace(other);
        QString const lost = m.createGroup(QStringLiteral("Lost"), true);
        m.createTabInGroup(lost, url(QStringLiteral("l1")), false);
        m.closeGroup(lost);
        m.deleteWorkspace(other);
        check(listed(m).value(0).toMap().value(QStringLiteral("title")).toString() == QStringLiteral("Lost"),
            "RAV-268: a folder closed in a Space that is gone is still listed");
        int const shown = m.reopenLastClosedTab();
        back = folderNamed(m, QStringLiteral("Lost"));
        check(back && back->workspaceId == m.activeWorkspaceId() && m.tabById(shown)->workspaceId == m.activeWorkspaceId()
                && m.tabById(shown)->groupId == back->id,
            "RAV-268: it comes back in the Space on screen");
    }

    // The folder around it moved down to Today: tabs don't stack there, and none is lost.
    {
        TabManager m;
        prepare(m);
        QString const outer = m.createGroup(QStringLiteral("Outer"), true);
        m.createTabInGroup(outer, url(QStringLiteral("o1")), true);
        QString const child = m.createGroup(QStringLiteral("Child"), true, QColor(), outer);
        int const c1 = m.createTabInGroup(child, url(QStringLiteral("c1")), false);
        int const c2 = m.createTabInGroup(child, url(QStringLiteral("c2")), false);
        m.stackTabs(c1, c2);
        m.closeGroup(child);
        m.setGroupPinned(outer, false);
        m.reopenLastClosedTab();
        auto const* back = folderNamed(m, QStringLiteral("Child"));
        check(back && !back->isPinned && back->parentGroupId == outer && m.stacks().isEmpty()
                && tabOf(m, QStringLiteral("c1")) && !tabOf(m, QStringLiteral("c1"))->isPinned && tabOf(m, QStringLiteral("c2")),
            "RAV-268: a folder follows the one around it to Today, with all its tabs");
    }

    // "Leave site?" and the person stays: nothing closes and nothing is listed.
    {
        TabManager m;
        prepare(m);
        QSet<int> asks;
        m.setCloseHooksForTesting({
            .isLiveWebTab = [](int) { return true; },
            .needsBeforeUnloadCheck = [&](int id) { return asks.contains(id); },
            .requestClose = [](int) {},
            .requestClosePreflight = [](int) {},
            .requestCloseWithoutPrompting = [](int) {},
            .answerBeforeUnload = {},
            .restoreDrainedTab = {},
        });
        QString const folder = m.createGroup(QStringLiteral("Asks"), true);
        m.createTabInGroup(folder, url(QStringLiteral("a")), true);
        int const b = m.createTabInGroup(folder, url(QStringLiteral("b")), false);
        asks.insert(b);
        m.requestCloseGroup(folder);
        m.notifyPreflightCompletedForTesting(b, false);
        check(m.rowCount() == 2 && m.groupById(folder) && m.closedTabCount() == 0,
            "RAV-268: staying on the page keeps the folder and lists nothing");
        m.requestCloseGroup(folder);
        m.notifyPreflightCompletedForTesting(b, true);
        m.notifyEngineClosedForTesting(b);
        check(m.rowCount() == 0 && m.closedTabCount() == 1, "RAV-268: leaving closes the folder and lists it once");
        m.reopenLastClosedTab();
        check(m.rowCount() == 2 && folderNamed(m, QStringLiteral("Asks")), "RAV-268: and it comes back");
    }

    // An empty tab in it has nothing to bring back, and doesn't shift where the folder goes. Taking a tab
    // out of a folder closes nothing.
    {
        TabManager m;
        prepare(m);
        QString const folder = m.createGroup(QStringLiteral("Mixed"), true);
        m.createTabInGroup(folder, QString(), false);
        m.createTabInGroup(folder, url(QStringLiteral("x")), false);
        QString const last = m.createGroup(QStringLiteral("Last"), true);
        int const l = m.createTabInGroup(last, url(QStringLiteral("l")), true);
        m.closeGroup(folder);
        check(listed(m).value(0).toMap().value(QStringLiteral("tabCount")).toInt() == 1, "RAV-268: an empty tab isn't counted");
        m.reopenLastClosedTab();
        check(rowOf(m, QStringLiteral("x")) == 0 && m.rowCount() == 2 && m.groups().first().name == QStringLiteral("Mixed"),
            "RAV-268: the folder is above the same folder as before");
        m.setTabGroup(l, QString());
        check(m.tabById(l) && m.closedTabCount() == 0, "RAV-268: taking a tab out of a folder closes nothing");
    }

    // A hundred tabs: one page loads.
    {
        TabManager m;
        prepare(m);
        m.createTab(url(QStringLiteral("today")), true);
        QString const folder = m.createGroup(QStringLiteral("Big"), true);
        for (int i = 0; i < 100; ++i)
            m.createTabInGroup(folder, url(QStringLiteral("p%1").arg(i)), false);
        m.closeGroup(folder);
        int mostLoaded = 0;
        QObject::connect(&m, &TabManager::structureChanged, &m, [&]() {
            mostLoaded = std::max(mostLoaded, static_cast<int>(loadedCount(m)));
        });
        m.reopenLastClosedTab();
        bool inOrder = m.rowCount() == 101;
        for (int i = 0; i < 100; ++i)
            inOrder = inOrder && rowOf(m, QStringLiteral("p%1").arg(i)) == i + 1;
        check(inOrder, "RAV-268: a folder of 100 tabs comes back complete and in order");
        check(loadedCount(m) == 2 && mostLoaded == 2, "RAV-268: and only the tab shown loads, never all at once");
    }

    // After a restart a closed folder is forgotten, exactly like a closed tab: neither is ever saved.
    {
        QTemporaryDir dir;
        QString const path = dir.filePath(QStringLiteral("session.json"));
        TabManager m;
        prepare(m);
        m.setSessionPathForTesting(path);
        m.createTab(url(QStringLiteral("kept")), true);
        int const single = m.createTab(url(QStringLiteral("closedtab")), false);
        QString const folder = m.createGroup(QStringLiteral("Closedfolder"), true);
        m.createTabInGroup(folder, url(QStringLiteral("infolder")), false);
        m.closeTab(single);
        m.closeGroup(folder);
        check(m.closedTabCount() == 2 && m.saveSessionNow(), "RAV-268: the session saves");
        QFile file(path);
        QByteArray const saved = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        check(saved.contains("kept.example") && !saved.contains("closedtab.example") && !saved.contains("infolder.example")
                && !saved.contains("Closedfolder"),
            "RAV-268: a closed folder isn't written down, as a closed tab isn't");
    }

    // Sandboxed: listed nowhere, and only back in its own Space.
    {
        TabManager m;
        prepare(m);
        m.createTab(url(QStringLiteral("home")), true);
        QString const sandbox = m.createWorkspace(QStringLiteral("Sandbox"));
        cfg.setSpaceLoginsMode(sandbox, QStringLiteral("sandboxed"));
        m.switchWorkspace(sandbox);
        QString const folder = m.createGroup(QStringLiteral("Secret"), true);
        m.createTabInGroup(folder, url(QStringLiteral("s")), true);
        m.clearClosedTabsForTesting();
        m.closeGroup(folder);
        check(m.closedTabCount() == 1 && listed(m, sandbox).isEmpty() && listed(m).isEmpty(),
            "RAV-268: a Sandboxed folder is listed nowhere");
        m.switchWorkspace(QStringLiteral("default"));
        check(m.reopenLastClosedTab() == -1 && !folderNamed(m, QStringLiteral("Secret")),
            "RAV-268: a Sandboxed folder never comes back in another Space");
        m.switchWorkspace(sandbox);
        check(m.reopenLastClosedTab() >= 0 && folderNamed(m, QStringLiteral("Secret"))
                && folderNamed(m, QStringLiteral("Secret"))->workspaceId == sandbox,
            "RAV-268: in its own Space it comes back, as a single tab does");
    }

    // Clear takes a Today folder away with its tabs: Undo brings the folder back too.
    {
        TabManager m;
        prepare(m);
        m.createTab(url(QStringLiteral("front")), true);
        QString const folder = m.createGroup(QStringLiteral("Trip"), /*isPinned=*/false, QColor(QStringLiteral("#7DCFFF")));
        m.createTabInGroup(folder, url(QStringLiteral("t1")), false);
        QString const inner = m.createGroup(QStringLiteral("Hotels"), false, QColor(), folder);
        m.createTabInGroup(inner, url(QStringLiteral("h1")), false);
        check(m.clearTodayTabs() == 2 && m.groups().isEmpty(), "RAV-268: Clear takes the folder away");
        check(m.undoLastArchive() == 2 && m.rowCount() == 3, "RAV-268: Undo brings the tabs back");
        auto const* back = folderNamed(m, QStringLiteral("Trip"));
        auto const* innerBack = folderNamed(m, QStringLiteral("Hotels"));
        check(back && back->color == QColor(QStringLiteral("#7DCFFF")) && innerBack && innerBack->parentGroupId == back->id
                && tabOf(m, QStringLiteral("t1"))->groupId == back->id && tabOf(m, QStringLiteral("h1"))->groupId == innerBack->id,
            "RAV-268: and into their folders");
        check(!tabOf(m, QStringLiteral("t1"))->isLoaded && !tabOf(m, QStringLiteral("h1"))->isLoaded, "RAV-268: asleep");

        // A folder stays while a folder in it keeps a tab, and is offered back only while Undo is.
        m.activateTab(tabOf(m, QStringLiteral("h1"))->id);
        m.clearTodayTabs();
        check(folderNamed(m, QStringLiteral("Trip")) && folderNamed(m, QStringLiteral("Hotels")),
            "RAV-268: Clear leaves the folder around a tab that stays");
        m.dismissArchiveNotice();
        check(m.undoLastArchive() == 0 && m.groups().size() == 2, "RAV-268: no Undo, no folders out of nowhere");
    }
}

// RAV-281: clearing Sandboxed logins, or deleting a Sandboxed Space, forgets what was closed there and
// nothing else.
void test_rav281_cleared_sandbox_forgets_closed_tabs()
{
    using namespace Ravel;
    RavelConfig cfg(false);
    auto url = [](QString const& name) { return QStringLiteral("https://%1.example/").arg(name); };

    // Closes a tab, a split, a stack and a folder in the Space on screen: four steps.
    auto closeOneOfEach = [&](TabManager& m, QString const& tag) {
        auto tab = [&](QString const& name) { return m.createTab(url(tag + name), false); };
        m.closeTab(tab(QStringLiteral("tab")));
        int const s1 = tab(QStringLiteral("s1"));
        m.closeSplitGroup(m.splitTabs(s1, tab(QStringLiteral("s2"))));
        int const k1 = tab(QStringLiteral("k1"));
        int const k2 = tab(QStringLiteral("k2"));
        m.setTabPinned(k1, true);
        m.setTabPinned(k2, true);
        m.closeStack(m.stackTabs(k1, k2));
        QString const folder = m.createGroup(tag, true);
        m.createTabInGroup(folder, url(tag + QStringLiteral("f")), false);
        m.closeGroup(folder);
    };
    auto countBack = [](TabManager& m, QString const& space) {
        m.switchWorkspace(space);
        int count = 0;
        while (m.reopenLastClosedTab() >= 0)
            ++count;
        return count;
    };
    struct Spaces {
        QString one, two, plain;
    };
    auto prepare = [&](TabManager& m) {
        m.setConfigForTesting(&cfg);
        m.setAutoSaveEnabled(false);
        m.createTab(url(QStringLiteral("home")), true);
        Spaces s { m.createWorkspace(QStringLiteral("One")), m.createWorkspace(QStringLiteral("Two")), m.createWorkspace(QStringLiteral("Plain")) };
        cfg.setSpaceLoginsMode(s.plain, QStringLiteral("shared"));
        // One was an ordinary Space when this tab closed.
        cfg.setSpaceLoginsMode(s.one, QStringLiteral("shared"));
        m.switchWorkspace(s.one);
        m.clearClosedTabsForTesting();
        m.closeTab(m.createTab(url(QStringLiteral("earlier")), false));
        cfg.setSpaceLoginsMode(s.one, QStringLiteral("sandboxed"));
        cfg.setSpaceLoginsMode(s.two, QStringLiteral("sandboxed"));
        closeOneOfEach(m, QStringLiteral("one"));
        // An Essential belongs to no Space and uses the ordinary logins.
        int const essential = m.createTab(url(QStringLiteral("essential")), false);
        m.setTabEssential(essential, true, true);
        m.closeTab(essential);
        m.switchWorkspace(s.two);
        closeOneOfEach(m, QStringLiteral("two"));
        m.switchWorkspace(s.plain);
        closeOneOfEach(m, QStringLiteral("plain"));
        m.switchWorkspace(QStringLiteral("default"));
        return s;
    };

    {
        TabManager m;
        Spaces const s = prepare(m);
        check(m.closedTabCount() == 13, "RAV-281: a tab, split, stack and folder closed in each Space are remembered");
        int const revision = m.closedTabsRevision();
        m.clearSandbox();
        check(m.closedTabCount() == 5 && m.closedTabsRevision() != revision,
            "RAV-281: clearing the logins forgets everything closed with them");
        check(countBack(m, s.two) == 0, "RAV-281: nothing comes back in a cleared Sandboxed Space");
        check(countBack(m, s.plain) == 5, "RAV-281: an ordinary Space keeps all of its closed tabs, and the Essential is kept");
    }
    {
        TabManager m;
        Spaces const s = prepare(m);
        check(m.deleteWorkspace(s.one) && m.closedTabCount() == 9,
            "RAV-281: deleting a Sandboxed Space forgets everything closed there");
        bool surfaced = false;
        for (QVariant const& line : m.closedTabsForWorkspace(QStringLiteral("default"), 25)) {
            QString const closed = line.toMap().value(QStringLiteral("url")).toString();
            surfaced = surfaced || closed == url(QStringLiteral("earlier")) || closed.contains(QStringLiteral("one"));
        }
        check(!surfaced, "RAV-281: nothing closed there shows up in another Space");
        check(countBack(m, s.two) == 4, "RAV-281: another Sandboxed Space keeps what was closed in it");
        check(countBack(m, s.plain) == 5, "RAV-281: so does an ordinary Space");
    }
    {
        TabManager m;
        Spaces const s = prepare(m);
        check(m.deleteWorkspace(s.plain) && m.closedTabCount() == 13 && countBack(m, QStringLiteral("default")) == 5,
            "RAV-281: deleting an ordinary Space forgets nothing: its closed tabs come back in another one");
    }
}

// RAV-282: clearing Sandboxed logins, or deleting a Sandboxed Space, forgets its archived tabs too, in Undo
// and on disk. Every other Space keeps its own.
void test_rav282_cleared_sandbox_forgets_archived_tabs()
{
    using namespace Ravel;
    auto url = [](QString const& name) { return QStringLiteral("https://%1.example/").arg(name); };
    auto archived = [](TabManager const& m) {
        QStringList names;
        for (QVariant const& v : m.archivedTabs())
            names << QUrl(v.toMap().value(QStringLiteral("url")).toString()).host().section(QLatin1Char('.'), 0, 0);
        names.sort();
        return names.join(QLatin1Char(' '));
    };
    struct Fixture {
        QTemporaryDir dir;
        RavelConfig cfg { false };
        TabManager m;
        QString plain, one, two;
    };
    // Auto-archive runs in Shared Spaces only. Explicit Clear also works in a private Space.
    auto prepare = [&](Fixture& f, QString Fixture::* last) {
        TabManager& m = f.m;
        m.setConfigForTesting(&f.cfg);
        m.setSessionPathForTesting(f.dir.filePath(QStringLiteral("session.json")));
        m.createTab(url(QStringLiteral("home")), true);
        f.plain = m.createWorkspace(QStringLiteral("Plain"));
        f.one = m.createWorkspace(QStringLiteral("One"));
        f.two = m.createWorkspace(QStringLiteral("Two"));
        f.cfg.setSpaceLoginsMode(f.plain, QStringLiteral("shared"));
        // One was an ordinary Space when its first tab was archived.
        f.cfg.setSpaceLoginsMode(f.one, QStringLiteral("shared"));
        f.cfg.setSpaceLoginsMode(f.two, QStringLiteral("sandboxed"));
        qint64 const now = QDateTime::currentMSecsSinceEpoch();
        for (auto const& [space, name] : { std::pair { f.plain, QStringLiteral("plain") }, std::pair { f.one, QStringLiteral("one") }, std::pair { f.two, QStringLiteral("two") } })
            m.setTabLastActiveMsForTesting(m.createTabInWorkspace(space, url(name), false), now - 20LL * 3600LL * 1000LL);
        m.runAutoArchivePass(now);
        f.cfg.setSpaceLoginsMode(f.one, QStringLiteral("sandboxed"));
        m.switchWorkspace(f.*last);
        m.createTab(url(QStringLiteral("front")), true);
        m.createTab(url(QStringLiteral("loose")), false);
        QString const folder = m.createGroup(QStringLiteral("Trip"), /*isPinned=*/false);
        m.createTabInGroup(folder, url(QStringLiteral("inside")), false);
        m.clearTodayTabs();
    };
    auto archivedOnDisk = [&](Fixture& f) {
        f.m.saveSessionNow();
        RavelConfig cfg(false);
        TabManager again;
        again.setConfigForTesting(&cfg);
        again.setSessionPathForTesting(f.dir.filePath(QStringLiteral("session.json")));
        return again.loadSession() ? archived(again) : QStringLiteral("not loaded");
    };

    {
        Fixture f;
        prepare(f, &Fixture::two);
        check(archived(f.m) == QStringLiteral("inside loose two") && f.m.lastArchivedCount() == 3,
            "RAV-282: Private Archive shows only the three explicitly cleared tabs");
        check(archivedOnDisk(f) == "plain", "RAV-282: a private Archive stays in memory");
        f.m.clearSandbox();
        check(archived(f.m).isEmpty(), "RAV-282: clearing the logins empties the Private Archive");
        f.m.switchWorkspace(f.plain);
        check(archived(f.m) == QStringLiteral("plain"), "RAV-282: clearing the logins preserves Shared archives");
        f.m.switchWorkspace(f.two);
        check(archivedOnDisk(f) == QStringLiteral("plain"), "RAV-282: on disk too");
        int const before = f.m.rowCount();
        check(f.m.lastArchivedCount() == 0 && f.m.undoLastArchive() == 0 && f.m.rowCount() == before && f.m.groups().isEmpty(),
            "RAV-282: Undo after Clear brings back no tab and no folder from before");
        // What is cleared from now on can come back.
        f.m.createTab(url(QStringLiteral("new")), false);
        check(f.m.clearTodayTabs() == 1 && f.m.undoLastArchive() == 1, "RAV-282: Undo works again for tabs opened since");
    }
    {
        Fixture f;
        prepare(f, &Fixture::plain);
        f.m.clearSandbox();
        check(archived(f.m) == QStringLiteral("inside loose plain") && f.m.lastArchivedCount() == 2,
            "RAV-282: an ordinary Space keeps its Archive and its Undo");
        check(f.m.undoLastArchive() == 2 && f.m.groups().size() == 1 && archivedOnDisk(f) == QStringLiteral("plain"),
            "RAV-282: and its Undo brings the tabs and their folder back");
    }
    {
        // Logins that only make way for others, when a setting changes: nobody asked to forget anything.
        Fixture f;
        prepare(f, &Fixture::two);
        f.m.replaceSandboxLogins();
        check(archived(f.m) == QStringLiteral("inside loose two") && f.m.lastArchivedCount() == 3,
            "RAV-282: a changed setting that replaces the logins leaves the Archive alone");
    }
    {
        Fixture f;
        prepare(f, &Fixture::two);
        check(f.m.deleteWorkspace(f.two) && f.m.switchWorkspace(f.plain) && archived(f.m) == "plain" && archivedOnDisk(f) == "plain",
            "RAV-282: deleting a Sandboxed Space forgets its archived tabs, and only those");
        check(f.m.lastArchivedCount() == 0 && f.m.undoLastArchive() == 0 && f.m.groups().isEmpty(), "RAV-282: and Undo has nothing left to offer");
    }
}

void test_rav289_new_folder_name()
{
    Ravel::TabManager m;
    m.setAutoSaveEnabled(false);
    m.createGroup(QString(), true);
    check(m.groups().size() == 1 && m.groups().first().name == QStringLiteral("New Folder"), "RAV-289: a folder without a name is a New Folder");
}

// RAV-284: what Undo brings back is asleep; the tab in front stays as it was.
void test_rav284_undo_brings_tabs_back_asleep()
{
    using namespace Ravel;
    auto url = [](QString const& name) { return QStringLiteral("https://%1.example/").arg(name); };
    RavelConfig cfg(false);
    TabManager m;
    m.setConfigForTesting(&cfg);
    m.setAutoSaveEnabled(false);
    int const front = m.createTab(url(QStringLiteral("front")), true);
    for (int i = 0; i < 3; ++i)
        m.createTab(url(QStringLiteral("t%1").arg(i)), false);
    m.createTabInGroup(m.createGroup(QStringLiteral("Trip"), /*isPinned=*/false), url(QStringLiteral("t3")), false);
    m.createTab(QStringLiteral("ravel://settings/general"), false);
    check(m.clearTodayTabs() == 5 && m.undoLastArchive() == 5 && m.rowCount() == 6, "RAV-284: Undo brings all five back");
    check(m.activeTabId() == front && m.tabById(front)->isLoaded, "RAV-284: the tab in front stays in front, awake");
    int asleep = 0;
    int first = -1;
    bool settingsAwake = false;
    for (auto const& tab : m.tabs()) {
        if (tab.id == front)
            continue;
        if (!tab.internalPage.isEmpty()) {
            settingsAwake = tab.isLoaded && tab.lifecycleState != LifecycleState::Discarded;
            continue;
        }
        asleep += !tab.isLoaded && tab.lifecycleState == LifecycleState::Discarded && !tab.explicitlyUnloaded;
        if (tab.url == url(QStringLiteral("t0")))
            first = tab.id;
    }
    check(asleep == 4, "RAV-284: the pages come back asleep");
    check(settingsAwake, "RAV-284: Ravel's own Settings page doesn't sleep");
    m.activateTab(first);
    check(m.tabById(first) && m.tabById(first)->isLoaded, "RAV-284: one wakes when it is opened");
}

// RAV-264: a page moves with its width, rows follow the pages, and taking out the page in front leaves
// the rest on screen.
void test_rav264_split_moves_and_take_out()
{
    using Order = QVector<int>;
    Ravel::TabManager m;
    m.setAutoSaveEnabled(false);
    auto tab = [&](char const* name) { return m.createTab(QStringLiteral("https://%1.example.com").arg(QLatin1String(name)), false); };
    int const a = tab("a");
    int const b = tab("b");
    int const c = tab("c");
    int const below = tab("below");
    QString const sg = m.splitTabs(a, b);
    m.splitTabs(a, c);
    m.setSplitPaneRatios(sg, { 0.5, 0.3, 0.2 });

    auto order = [&]() { auto const* g = m.splitGroupById(sg); return g ? g->paneTabIds : Order {}; };
    auto ratioOf = [&](Ravel::TabManager const& from, int id) {
        auto const* g = from.splitGroupById(sg);
        qsizetype const i = g ? g->paneTabIds.indexOf(id) : -1;
        return i >= 0 ? g->paneRatios.at(i) : -1.0;
    };
    auto keepsWidths = [&](Ravel::TabManager const& from) {
        return std::abs(ratioOf(from, a) - 0.5) < 1e-6 && std::abs(ratioOf(from, b) - 0.3) < 1e-6 && std::abs(ratioOf(from, c) - 0.2) < 1e-6;
    };
    auto rows = [&]() {
        Order out;
        for (auto const& t : m.tabs()) {
            if (t.splitGroupId == sg)
                out.append(t.id);
        }
        return out;
    };

    check(order() == Order({ a, b, c }) && !m.moveSplitPane(a, QStringLiteral("left")) && !m.moveSplitPane(c, QStringLiteral("right")),
        "RAV-264: a page at the end of the row can't move further");
    check(m.moveSplitPane(a, QStringLiteral("right")) && order() == Order({ b, a, c }) && keepsWidths(m) && rows() == order(),
        "RAV-264: a page moves one place and takes its width and its row with it");
    check(m.setSplitPaneOrder(sg, { c, b }) && order() == Order({ c, a, b }) && keepsWidths(m) && rows() == order(),
        "RAV-264: reordering some of the pages leaves the others where they are");
    check(!m.setSplitPaneOrder(sg, { c, a, b }) && !m.setSplitPaneOrder(sg, { c, c }) && !m.setSplitPaneOrder(sg, { c, below })
            && !m.moveSplitPane(below, QStringLiteral("right")) && order() == Order({ c, a, b }),
        "RAV-264: the same order, a page twice and a page from elsewhere change nothing");
    auto info = m.splitInfo(b);
    check(info.value(QStringLiteral("id")).toString() == sg && info.value(QStringLiteral("index")).toInt() == 2
            && info.value(QStringLiteral("count")).toInt() == 3 && info.value(QStringLiteral("uneven")).toBool()
            && !info.value(QStringLiteral("pinned")).toBool() && m.splitInfo(below).isEmpty(),
        "RAV-264: splitInfo tells the place, the count and that widths differ");

    // A restart, and closing and bringing back.
    Ravel::TabManager again;
    again.setAutoSaveEnabled(false);
    check(again.restoreSessionFromJson(m.serializeSessionToJson(), false) && again.splitGroupById(sg)
            && again.splitGroupById(sg)->paneTabIds == Order({ c, a, b }) && keepsWidths(again),
        "RAV-264: order and widths are the same after a restart");
    {
        check(again.closeSplitGroup(sg) && again.reopenLastClosedTab() >= 0, "RAV-264: a closed split comes back");
        QStringList urls;
        QList<double> widths;
        for (auto const& g : again.splitGroups()) {
            for (int i = 0; i < g.paneTabIds.size(); ++i) {
                auto const* t = again.tabById(g.paneTabIds.at(i));
                urls << (t->url.isEmpty() ? t->initialUrl : t->url).mid(8, 1);
                widths << g.paneRatios.at(i);
            }
        }
        check(urls == QStringList({ QStringLiteral("c"), QStringLiteral("a"), QStringLiteral("b") }) && widths.size() == 3
                && std::abs(widths.at(0) - 0.2) < 1e-6 && std::abs(widths.at(1) - 0.5) < 1e-6 && std::abs(widths.at(2) - 0.3) < 1e-6,
            "RAV-264: brought back with the order and widths it was moved to");
    }

    m.resetSplitPaneRatios(sg);
    check(!m.splitInfo(b).value(QStringLiteral("uneven")).toBool(), "RAV-264: nothing to even out once widths are even");

    // Taking out the page in front: its right neighbour takes over, and the tab lands below the split.
    m.activateTab(a);
    int activeChanges = 0;
    QObject::connect(&m, &Ravel::TabManager::activeTabChanged, &m, [&]() { ++activeChanges; });
    check(m.unsplitTab(a) && m.activeTabId() == b && activeChanges == 1 && order() == Order({ c, b }) && m.activeSplitGroupId() == sg,
        "RAV-264: taking out the page in front leaves the other two on screen");
    Order all;
    for (auto const& t : m.tabs())
        all.append(t.id);
    check(all.indexOf(a) == all.indexOf(b) + 1 && all.indexOf(b) == all.indexOf(c) + 1 && all.indexOf(below) > all.indexOf(a),
        "RAV-264: the tab taken out is just below the split");

    // The last page has no right neighbour: the left one takes over.
    check(m.unsplitTab(b) && m.activeTabId() == c && m.splitGroups().isEmpty() && m.tabById(b)->splitGroupId.isEmpty(),
        "RAV-264: of two pages, the other one stays and both are ordinary tabs");

    // A pinned split keeps both pinned; an unloaded half is not woken to take over.
    QString const pinned = m.splitTabs(b, c);
    m.setTabPinned(b, true);
    m.activateTab(c);
    m.unloadTab(b);
    check(!m.tabById(b)->isLoaded && m.unsplitTab(c) && m.activeTabId() == c && !m.tabById(b)->isLoaded && m.tabById(b)->explicitlyUnloaded
            && m.tabById(b)->isPinned && m.tabById(c)->isPinned && !m.splitGroupById(pinned),
        "RAV-264: taking out the only page on screen wakes nothing, and both stay pinned");

    // Leaving Split View with the page you are in keeps it in front.
    m.splitTabs(a, below);
    m.activateTab(a);
    check(m.unsplitTab(a, true) && m.activeTabId() == a && m.splitGroups().isEmpty(), "RAV-264: leaving Split View keeps the page you are in");

    // A third page added next to an empty new one.
    m.activateTab(a);
    int const blank = m.createSplitWithNewTab(a);
    int const second = m.createSplitWithNewTab(a);
    check(blank >= 0 && second >= 0 && m.tabById(second) && m.activeTabId() == second && m.activeTabIsSplit(),
        "RAV-264: a tab can be added while an empty new one is in front");
    check(m.createSplitWithNewTab(second) == second && m.activeTabId() == second && m.splitInfo(second).value("count").toInt() == 2,
        "RAV-264: adding a tab next to an empty new one goes to that one");
    int const alone = m.createTabInGroup(m.createGroup("Folder"), QString(), true);
    check(m.tabById(alone) && m.createSplitWithNewTab(alone) == -1 && m.tabById(alone) && m.activeTabId() == alone,
        "RAV-264: an empty new tab on its own can't be split, and stays");
}

// RAV-309: a split as text, "a b | c d" for two rows and "a b / c d" for two columns of pages.
QString split_text(Ravel::TabManager const& m, int id)
{
    auto const* t = m.tabById(id);
    auto const* sg = t ? m.splitGroupById(t->splitGroupId) : nullptr;
    if (!sg)
        return QStringLiteral("alone");
    if (!sg->isValid())
        return QStringLiteral("broken");
    QString out;
    int at = 0;
    for (int line = 0; line < sg->lineCounts.size(); ++line) {
        if (line > 0)
            out += sg->columns ? QStringLiteral(" / ") : QStringLiteral(" | ");
        for (int i = 0; i < sg->lineCounts.at(line); ++i, ++at) {
            auto const* page = m.tabById(sg->paneTabIds.at(at));
            QString const url = page->url.isEmpty() ? page->initialUrl : page->url;
            out += (i > 0 ? QStringLiteral(" ") : QString()) + url.mid(8, 1);
        }
    }
    return sg->columns && sg->lineCounts.size() == 1 ? out + QStringLiteral(" stacked") : out;
}

struct SplitTabs {
    Ravel::TabManager m;
    int a, b, c, d, e;

    SplitTabs()
    {
        m.setAutoSaveEnabled(false);
        a = tab("a");
        b = tab("b");
        c = tab("c");
        d = tab("d");
        e = tab("e");
        m.activateTab(a);
    }
    int tab(char const* name) { return m.createTab(QStringLiteral("https://%1.example.com").arg(QLatin1String(name)), false); }
    QString at(int id) const { return split_text(m, id); }
    QString reason(int target, int tab, char const* side) const
    {
        return m.dropPreview(target, tab, QLatin1String(side)).value(QStringLiteral("reason")).toString();
    }
    // What the glass shows is what the drop gives.
    bool drop(int target, int tab, char const* side)
    {
        QVariantMap const said = m.dropPreview(target, tab, QLatin1String(side));
        if (m.placeBesidePage(target, tab, QLatin1String(side)).isEmpty())
            return false;
        m.activateTab(target);
        return said.value(QStringLiteral("panes")).toList().size() == m.activeSplitPanes().size() && samePlaces(said.value(QStringLiteral("panes")).toList());
    }
    bool samePlaces(QVariantList const& said) const
    {
        QVariantList const now = m.activeSplitPanes();
        for (int i = 0; i < now.size(); ++i) {
            for (char const* key : { "tabId", "ratio", "line", "lineRatio", "columns" }) {
                if (now.at(i).toMap().value(QLatin1String(key)) != said.at(i).toMap().value(QLatin1String(key)))
                    return false;
            }
        }
        return true;
    }
};

void test_rav309_split_shapes()
{
    using Ravel::SplitLayout;
    {
        SplitTabs s;
        check(s.drop(s.a, s.b, "bottom") && s.at(s.a) == QStringLiteral("a b stacked"), "RAV-309: a tab dropped on the bottom edge goes below");
        check(s.drop(s.a, s.c, "right") && s.at(s.a) == QStringLiteral("a c | b"), "RAV-309: beside the upper of two stacked pages: two above a wide one");
        check(s.drop(s.b, s.d, "left") && s.at(s.a) == QStringLiteral("a d / c b"), "RAV-309: the fourth beside the wide page makes two by two");
        check(s.reason(s.a, s.e, "right") == QStringLiteral("full") && s.m.placeBesidePage(s.a, s.e, QStringLiteral("right")).isEmpty()
                && s.m.splitTabs(s.a, s.e).isEmpty() && s.m.createSplitWithNewTab(s.a) == -1 && s.at(s.e) == QStringLiteral("alone"),
            "RAV-309: four pages are the most");
        QVector<int> rows;
        for (auto const& t : s.m.tabs()) {
            if (!t.splitGroupId.isEmpty())
                rows.append(t.id);
        }
        check(rows == s.m.splitGroupById(s.m.tabById(s.a)->splitGroupId)->paneTabIds, "RAV-309: the tabs stand in the list in the order of the pages");
        check(s.m.unsplitTab(s.d) && s.at(s.a) == QStringLiteral("a / c b"), "RAV-309: taking one of four out gives its room to the page it shared a side with");
        check(s.m.unsplitTab(s.a) && s.at(s.c) == QStringLiteral("c b stacked"), "RAV-309: taking the large page out leaves the two one above the other");
    }
    {
        SplitTabs s;
        check(s.drop(s.a, s.b, "top") && s.at(s.a) == QStringLiteral("b a stacked"), "RAV-309: dropped on the top edge goes above");
    }
    {
        SplitTabs s;
        s.m.splitTabs(s.a, s.b);
        check(s.at(s.a) == QStringLiteral("a b") && s.m.splitTabs(s.a, s.c) == s.m.tabById(s.a)->splitGroupId && s.at(s.a) == QStringLiteral("a b c"),
            "RAV-309: added with a button, three stand side by side as before");
        check(!s.m.splitTabs(s.a, s.d).isEmpty() && s.m.splitInfo(s.d).value(QStringLiteral("count")).toInt() == 4 && s.m.splitGroupById(s.m.tabById(s.a)->splitGroupId)->isValid()
                && s.at(s.a).contains(QLatin1Char('/')),
            "RAV-309: a fourth added with a button makes two by two");
    }
    {
        SplitTabs s;
        s.m.splitTabs(s.a, s.b);
        s.drop(s.b, s.c, "bottom");
        check(s.at(s.a) == QStringLiteral("a / b c"), "RAV-309: below the right one of two: one large with two stacked on the right");
        check(s.drop(s.a, s.d, "top") && s.at(s.a) == QStringLiteral("d a / b c"), "RAV-309: above the large one: two by two");
        SplitTabs t;
        t.m.splitTabs(t.a, t.b);
        check(t.drop(t.a, t.c, "bottom") && t.at(t.a) == QStringLiteral("a c / b"), "RAV-309: two stacked on the left of one large");
        SplitTabs u;
        u.drop(u.a, u.b, "bottom");
        check(u.drop(u.b, u.c, "right") && u.at(u.a) == QStringLiteral("a | b c"), "RAV-309: one wide with two below");
        // Three stacked pages, or three in a line and one more, aren't shapes.
        SplitTabs v;
        v.drop(v.a, v.b, "bottom");
        check(v.reason(v.b, v.c, "bottom") == QStringLiteral("room") && v.reason(v.a, v.c, "top") == QStringLiteral("room") && v.at(v.c) == QStringLiteral("alone")
                && v.m.placeBesidePage(v.b, v.c, QStringLiteral("bottom")).isEmpty(),
            "RAV-309: three pages never stand one above another");
    }

    // The call Gather uses.
    {
        SplitTabs s;
        QString const two = s.m.layOutTabs({ s.b, s.a });
        check(!two.isEmpty() && s.at(s.a) == QStringLiteral("b a") && s.m.activeTabId() == s.b, "RAV-309: two tabs laid out: side by side, the first in front");
        s.m.layOutTabs({ s.a, s.b, s.c });
        auto const* three = s.m.splitGroupById(s.m.tabById(s.a)->splitGroupId);
        check(s.at(s.a) == QStringLiteral("a / b c") && three && std::abs(three->lineRatios.at(0) - 0.6) < 1e-6 && s.m.splitGroups().size() == 1,
            "RAV-309: three laid out: one large with two stacked beside it");
        s.m.layOutTabs({ s.a, s.b, s.c, s.d }, false);
        check(s.at(s.a) == QStringLiteral("a c / b d") && s.m.splitGroups().size() == 1, "RAV-309: four laid out two by two, read left to right");
        QString const before = s.at(s.a);
        check(s.m.layOutTabs({ s.a }).isEmpty() && s.m.layOutTabs({ s.a, s.a }).isEmpty() && s.m.layOutTabs({ s.a, 9999 }).isEmpty()
                && s.m.layOutTabs({ s.a, s.b, s.c, s.d, s.e }).isEmpty() && s.at(s.a) == before,
            "RAV-309: one tab, the same twice, one that isn't there and five change nothing");
        s.m.setTabEssential(s.e, true);
        check(s.m.layOutTabs({ s.a, s.e }).isEmpty() && s.at(s.a) == before, "RAV-309: an Essential isn't laid out");
    }

    // Every size stays in range, whatever is asked for.
    SplitLayout wild = SplitLayout::forGathered({ 1, 2, 3, 4 });
    wild.resize(1, 3, 0.999);
    wild.resize(1, 2, -5);
    check(wild.isValid() && std::abs(wild.lineRatios.at(0) - SplitLayout::kMinRatio) < 1e-6, "RAV-309: a gap can't be dragged past the smallest share");
}

void test_rav309_drops_and_moves()
{
    {
        // Within a split: the keys, trading places, and dropping a page on another's edge.
        SplitTabs s;
        s.m.layOutTabs({ s.a, s.b, s.c, s.d }); // a b over c d
        auto info = [&](int id, char const* key) { return s.m.splitInfo(id).value(QLatin1String(key)); };
        check(info(s.a, "shape") == QStringLiteral("both") && !info(s.a, "left").toBool() && !info(s.a, "up").toBool() && info(s.a, "right").toBool()
                && info(s.a, "down").toBool() && info(s.d, "left").toBool() && info(s.d, "up").toBool() && !info(s.d, "down").toBool(),
            "RAV-309: the arrows follow which sides have a page");
        check(s.m.moveSplitPane(s.a, QStringLiteral("down")) && s.at(s.a) == QStringLiteral("c a / b d") && s.m.moveSplitPane(s.a, QStringLiteral("right"))
                && s.at(s.a) == QStringLiteral("c d / b a") && !s.m.moveSplitPane(s.a, QStringLiteral("down")) && s.m.moveSplitPane(s.a, QStringLiteral("up"))
                && s.at(s.a) == QStringLiteral("c d / a b"),
            "RAV-309: one place down, right and up, and no further than the edge");
        check(!s.m.moveSplitPane(s.a, QStringLiteral("sideways")) && !s.m.moveSplitPane(s.e, QStringLiteral("up")), "RAV-309: other words and a tab outside a split do nothing");
        check(s.m.tradeSplitPanes(s.a, s.d) && s.at(s.a) == QStringLiteral("c a / d b") && !s.m.tradeSplitPanes(s.a, s.a) && !s.m.tradeSplitPanes(s.a, s.e),
            "RAV-309: any two pages trade places");
        check(s.drop(s.b, s.c, "right") == false && s.m.dropPreview(s.a, s.a, QStringLiteral("left")).value(QStringLiteral("reason")) == QStringLiteral("no"),
            "RAV-309: a third column has no room, and a page has no place beside itself");
        s.m.unsplitTab(s.d); // c a / b
        check(s.at(s.a) == QStringLiteral("c a / b") && s.drop(s.b, s.c, "bottom") && s.at(s.a) == QStringLiteral("a / b c"),
            "RAV-309: a page dropped on another page's edge leaves its place and goes there");
        auto const* pane = s.m.tabById(s.a);
        auto const* sg = pane ? s.m.splitGroupById(pane->splitGroupId) : nullptr;
        check(s.m.activeTabId() == s.b && s.m.activeSplitPanes().size() == 3 && sg && sg->isValid()
                && sg->paneTabIds == QVector<int>({ s.a, s.b, s.c }),
            "RAV-309: all three stay on screen");
        s.m.unsplitTab(s.c);
        check(s.at(s.a) == QStringLiteral("a b") && s.m.placeBesidePage(s.b, s.a, QStringLiteral("bottom")).size() > 0 && s.at(s.a) == QStringLiteral("b a stacked")
                && s.m.splitInfo(s.a).value(QStringLiteral("shape")) == QStringLiteral("stack"),
            "RAV-309: side by side becomes stacked by dropping one below the other");
        check(s.m.swapSplitPanes(s.m.tabById(s.a)->splitGroupId) && s.at(s.a) == QStringLiteral("a b stacked"), "RAV-309: two stacked pages swap places");
    }
    {
        // Resizing: only the two sides of the gap change, and even evens everything.
        SplitTabs s;
        s.m.layOutTabs({ s.a, s.b, s.c, s.d });
        QString const id = s.m.tabById(s.a)->splitGroupId;
        auto now = [&]() { return Ravel::SplitLayout(*s.m.splitGroupById(id)); };
        int structure = 0;
        QObject::connect(&s.m, &Ravel::TabManager::structureChanged, &s.m, [&]() { ++structure; });
        check(s.m.resizeSplit(id, s.a, s.b, 0.7, false) && std::abs(now().lineRatios.at(0) - 0.7) < 1e-6 && s.m.resizeSplit(id, s.a, s.c, 0.3, false)
                && std::abs(now().paneRatios.at(0) - 0.3) < 1e-6 && std::abs(now().paneRatios.at(2) - 0.5) < 1e-6 && structure == 0,
            "RAV-309: a gap between columns and one inside a column resize on their own, without rebuilding the list");
        check(s.m.splitInfo(s.d).value(QStringLiteral("uneven")).toBool() && s.m.resetSplitPaneRatios(id) && now().isEven() && !s.m.splitInfo(s.d).value(QStringLiteral("uneven")).toBool(),
            "RAV-309: even sizes evens both ways");
    }
    {
        // A tab from anywhere: it takes the place in the list of the page it is dropped on.
        SplitTabs s;
        QString const folder = s.m.createGroup(QStringLiteral("Folder"));
        s.m.setTabPinned(s.b, true);
        s.m.setTabGroup(s.c, folder);
        check(s.drop(s.a, s.b, "right") && !s.m.tabById(s.b)->isPinned, "RAV-309: a pinned tab dropped on a loose page joins it as a loose tab");
        s.m.unsplitTab(s.b);
        s.m.setTabPinned(s.b, true);
        check(s.drop(s.b, s.a, "bottom") && s.m.tabById(s.a)->isPinned && s.m.tabById(s.b)->isPinned, "RAV-309: dropped on a pinned page it is pinned too");
        s.m.unsplitTab(s.a);
        s.m.setTabPinned(s.a, true);
        check(s.drop(s.b, s.a, "bottom") && s.m.tabById(s.a)->isPinned && s.m.tabById(s.b)->isPinned, "RAV-309: pinned beside pinned stays pinned");
        check(s.drop(s.c, s.d, "top") && s.m.tabById(s.d)->groupId == folder, "RAV-309: dropped on a page in a folder it goes into the folder");
        check(s.drop(s.c, s.b, "left") && s.at(s.b) == QStringLiteral("d | b c") && s.at(s.a) == QStringLiteral("alone") && s.m.tabById(s.b)->groupId == folder,
            "RAV-309: a half of another split leaves it and joins");
    }
    {
        // Stacks: one tab leaves its stack; a page in a stack, and an Essential, take no tab.
        SplitTabs s;
        for (int id : { s.b, s.c, s.d })
            s.m.setTabPinned(id, true);
        s.m.stackTabs(s.b, s.c);
        s.m.stackTabs(s.b, s.d);
        check(s.reason(s.a, s.c, "bottom").isEmpty() && s.drop(s.a, s.c, "bottom") && s.m.tabById(s.c)->stackId.isEmpty() && s.at(s.a) == QStringLiteral("a c stacked")
                && !s.m.tabById(s.b)->stackId.isEmpty() && !s.m.tabById(s.d)->stackId.isEmpty(),
            "RAV-309: one tab of a stack leaves it and joins the page");
        check(s.reason(s.b, s.a, "left") == QStringLiteral("stack") && !s.drop(s.b, s.a, "left") && s.m.splitTabs(s.a, s.b).isEmpty(), "RAV-309: a page in a stack takes no tab");
        check(s.drop(s.b, s.d, "right") && s.at(s.b) == QStringLiteral("b d") && s.m.stacks().isEmpty() && s.m.tabById(s.b)->isPinned && s.m.tabById(s.d)->isPinned,
            "RAV-309: a tab dropped on the page of its own stack: both leave it and are a pinned split");
        s.m.setTabEssential(s.e, true);
        check(s.reason(s.a, s.e, "left") == QStringLiteral("essential") && s.reason(s.e, s.a, "left") == QStringLiteral("essential") && !s.drop(s.a, s.e, "left")
                && s.m.tabById(s.e)->isEssential,
            "RAV-309: an Essential stays out of splits");
        int const far = s.m.createTabInWorkspace(s.m.createWorkspace(QStringLiteral("Other")), QStringLiteral("https://f.example.com"), false);
        check(s.reason(s.a, far, "left") == QStringLiteral("no") && !s.drop(s.a, far, "left"), "RAV-309: a tab of another Space doesn't join by a drop");
    }
    {
        // An asleep page isn't on screen: the others share its room, and a drop wakes the split.
        SplitTabs s;
        s.m.layOutTabs({ s.a, s.b, s.c });
        s.m.unloadTab(s.b);
        QVariantList const shown = s.m.activeSplitPanes();
        check(shown.size() == 2 && s.m.splitInfo(s.a).value(QStringLiteral("count")).toInt() == 3 && s.at(s.a) == QStringLiteral("a / b c"),
            "RAV-309: a page asleep keeps its place, the others show");
        check(s.drop(s.c, s.d, "bottom") == false && s.drop(s.a, s.d, "bottom") && s.m.activeSplitPanes().size() == 4 && s.at(s.a) == QStringLiteral("a d / b c"),
            "RAV-309: a tab that joins makes the whole split show");
    }
}

void test_rav309_shapes_are_kept()
{
    SplitTabs s;
    s.m.layOutTabs({ s.a, s.b, s.c, s.d });
    QString const id = s.m.tabById(s.a)->splitGroupId;
    s.m.resizeSplit(id, s.a, s.b, 0.7);
    s.m.resizeSplit(id, s.a, s.c, 0.3);
    Ravel::SplitLayout const was = *s.m.splitGroupById(id);
    QJsonObject const root = QJsonDocument::fromJson(QJsonDocument(s.m.serializeSessionToJson()).toJson()).object();

    Ravel::TabManager again;
    again.setAutoSaveEnabled(false);
    check(again.restoreSessionFromJson(root, false) && again.splitGroupById(id) && again.splitGroupById(id)->sameShape(was) && split_text(again, s.a) == QStringLiteral("a c / b d"),
        "RAV-309: shape and sizes are the same after a restart");

    // What an older Ravel reads is still there and says every page; what it never wrote may be missing.
    auto splitsOf = [](QJsonObject const& from) { return from.value(QStringLiteral("splitGroups")).toArray(); };
    QJsonObject split = splitsOf(root).at(0).toObject();
    check(split.value(QStringLiteral("paneTabIds")).toArray().size() == 4 && split.value(QStringLiteral("paneRatios")).toArray().size() == 4 && split.contains(QStringLiteral("layout")),
        "RAV-309: pages and sizes are saved where an older version looks for them");
    auto restoredWith = [&](QJsonValue const& layout) {
        QJsonObject changed = split;
        if (layout.isUndefined())
            changed.remove(QStringLiteral("layout"));
        else
            changed.insert(QStringLiteral("layout"), layout);
        QJsonObject file = root;
        file.insert(QStringLiteral("splitGroups"), QJsonArray { changed });
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        bool const ok = m.restoreSessionFromJson(file, false);
        auto const* sg = m.splitGroupById(id);
        return ok && sg && sg->isValid() && sg->count() == 4 && m.tabs().size() == s.m.tabs().size();
    };
    check(restoredWith(QJsonValue(QJsonValue::Undefined)) && restoredWith(7) && restoredWith(QJsonObject {})
            && restoredWith(QJsonObject { { QStringLiteral("lines"), QStringLiteral("columns") }, { QStringLiteral("counts"), QJsonArray { 9, -5 } }, { QStringLiteral("sizes"), QJsonArray { 0, QStringLiteral("x") } } }),
        "RAV-309: a missing or damaged shape loses no page");

    // A plain row is saved exactly as before.
    SplitTabs plain;
    plain.m.splitTabs(plain.a, plain.b);
    check(!splitsOf(plain.m.serializeSessionToJson()).at(0).toObject().contains(QStringLiteral("layout")),
        "RAV-309: side by side is saved as it always was");

    // Pinned, in a folder, in another Space.
    check(s.m.setSplitGroupPinned(id, true) && s.m.splitGroupById(id)->sameShape(was), "RAV-309: pinning keeps the shape");
    QString const folder = s.m.createGroup(QStringLiteral("Work"));
    check(s.m.setSplitGroupFolder(id, folder) && s.m.splitGroupById(id)->sameShape(was) && s.at(s.a) == QStringLiteral("a c / b d"), "RAV-309: a folder keeps the shape");
    QString const space = s.m.createWorkspace(QStringLiteral("Other"));
    check(s.m.moveSplitGroupToWorkspace(id, space).value(QStringLiteral("ok")).toBool(), "RAV-309: the split moves to another Space");
    int inSpace = -1;
    for (auto const& sg : s.m.splitGroups()) {
        if (sg.workspaceId == space)
            inSpace = sg.paneTabIds.first();
    }
    check(split_text(s.m, inSpace) == QStringLiteral("a c / b d") && s.m.splitGroupById(s.m.tabById(inSpace)->splitGroupId)->sameShape(was),
        "RAV-309: and keeps its shape and sizes there");

    // Closed and brought back: the whole split, and one page of it.
    check(again.closeSplitGroup(id) && again.reopenLastClosedTab() >= 0 && again.splitGroups().size() == 1 && again.splitGroups().at(0).sameShape(was),
        "RAV-309: a closed split comes back in its shape");
    SplitTabs one;
    one.m.layOutTabs({ one.a, one.b, one.c, one.d });
    one.m.resizeSplit(one.m.tabById(one.a)->splitGroupId, one.a, one.b, 0.7);
    check(one.m.closeTab(one.d) && one.at(one.a) == QStringLiteral("a c / b") && one.m.reopenLastClosedTab() >= 0 && one.at(one.a) == QStringLiteral("a c / b d")
            && std::abs(one.m.splitGroupById(one.m.tabById(one.a)->splitGroupId)->lineRatios.at(0) - 0.7) < 1e-6,
        "RAV-309: a closed page comes back to its place, and the sizes are as they were");
    check(one.m.closeTab(one.a) && one.m.closeTab(one.c) && one.at(one.b).startsWith(QStringLiteral("b ")) && one.m.reopenLastClosedTab() >= 0 && one.m.reopenLastClosedTab() >= 0
            && one.m.splitGroups().size() == 1 && one.m.splitGroups().at(0).count() == 4 && one.m.splitGroups().at(0).paneTabIds.indexOf(one.b) == 2,
        "RAV-309: two pages closed one after the other both come back to their places");
    one.m.closeTab(one.b);
    one.m.unsplitTab(one.m.splitGroups().at(0).paneTabIds.last());
    int const back = one.m.reopenLastClosedTab();
    check(back >= 0 && one.m.tabById(back)->splitGroupId.isEmpty() && one.m.splitGroups().at(0).count() == 2,
        "RAV-309: when the split has changed since, it is a tab of its own");
}

void test_rav309_leaving_a_split()
{
    // The page in front closes or goes to sleep: a c / b d.
    for (bool closes : { false, true }) {
        QString const how = closes ? QStringLiteral("closing") : QStringLiteral("unloading");
        auto leave = [&](SplitTabs& s, int id) { return closes ? s.m.closeTab(id) : s.m.unloadTab(id); };
        SplitTabs s;
        s.m.activateTab(s.e);
        s.m.layOutTabs({ s.a, s.b, s.c, s.d });
        s.m.unloadTab(s.c);
        check(leave(s, s.a) && (s.m.activeTabId() == s.b || s.m.activeTabId() == s.d) && !s.m.tabById(s.c)->isLoaded,
            qPrintable(QStringLiteral("RAV-309: %1 the page in front skips the asleep page beside it for an awake one of the split").arg(how)));
        SplitTabs t;
        t.m.activateTab(t.e);
        t.m.layOutTabs({ t.a, t.b, t.c, t.d });
        for (int id : { t.b, t.c, t.d })
            t.m.unloadTab(id);
        leave(t, t.a);
        check(closes ? t.m.activeTabId() == t.c && t.m.tabById(t.c)->isLoaded && t.at(t.c).size() > 3 : t.m.activeTabId() == t.e && !t.m.tabById(t.c)->isLoaded,
            closes ? "RAV-309: closing it with every other page asleep wakes the nearest one of the split" : "RAV-309: unloading it with every other page asleep leaves the split and wakes nothing");
    }

    // Pinned c, b, d; b joins the loose a and finds its way back.
    struct Pinned : SplitTabs {
        Pinned()
        {
            for (int id : { c, b, d })
                m.setTabPinned(id, true);
            m.reorderTabRelative(b, c, true);
            m.reorderTabRelative(d, b, true);
        }
        QVector<int> pinned() const
        {
            QVector<int> ids;
            for (auto const& t : m.tabs()) {
                if (t.isPinned && t.groupId.isEmpty())
                    ids.append(t.id);
            }
            return ids;
        }
        bool home() const
        {
            auto const* loose = m.tabById(a);
            return pinned() == QVector<int> { c, b, d } && (!loose || !loose->isPinned) && m.tabById(b)->splitGroupId.isEmpty();
        }
    };
    auto joined = [](Pinned& s) { return s.drop(s.a, s.b, "right") && !s.m.tabById(s.b)->isPinned && s.pinned() == QVector<int> { s.c, s.d }; };
    {
        Pinned s;
        check(s.pinned() == QVector<int> { s.c, s.b, s.d } && s.m.splitChanges(s.a, s.b) == QStringLiteral("unpins") && s.m.splitChanges(s.c, s.b).isEmpty()
                && s.m.splitChanges(s.a, s.e).isEmpty() && s.m.splitChanges(s.b, s.a).isEmpty(),
            "RAV-309: only a pinned tab beside a loose page is said to be unpinned");
        check(joined(s) && s.m.splitChanges(s.a, s.b).isEmpty() && s.m.unsplitTab(s.b) && s.home(), "RAV-309: taken out of the split it is back in its place in Pinned");
        check(joined(s) && s.m.unsplitTab(s.a) && s.home(), "RAV-309: and when the loose page is the one taken out");
        check(joined(s) && s.m.closeTab(s.a) && s.home(), "RAV-309: and when the loose page closes");
        int const again = s.m.reopenLastClosedTab();
        check(again >= 0 && s.m.tabById(again)->splitGroupId == s.m.tabById(s.b)->splitGroupId && !s.m.tabById(again)->splitGroupId.isEmpty() && !s.m.tabById(again)->isPinned
                && !s.m.tabById(s.b)->isPinned && s.m.activeTabId() == again && s.m.unsplitTab(s.b) && s.pinned() == QVector<int> { s.c, s.b, s.d },
            "RAV-309: that page reopened is loose again with the pinned tab beside it, which still knows its place");
    }
    {
        Pinned s;
        joined(s);
        s.drop(s.b, s.e, "bottom");
        check(s.m.closeTab(s.a) && !s.m.tabById(s.b)->isPinned && s.m.unsplitTab(s.b) && !s.m.tabById(s.a) && s.pinned() == QVector<int> { s.c, s.b, s.d },
            "RAV-309: with other pages left in the split it stays until it leaves itself");
    }
    {
        Pinned s;
        joined(s);
        s.m.closeTab(s.b);
        int const again = s.m.reopenLastClosedTab();
        check(again >= 0 && !s.m.tabById(again)->splitGroupId.isEmpty() && s.m.unsplitTab(again) && s.pinned() == QVector<int> { s.c, again, s.d },
            "RAV-309: closed and reopened it still knows its place");
        s.drop(s.a, again, "right");
        s.m.closeTab(again);
        s.m.closeTab(s.a);
        int const loose = s.m.reopenLastClosedTab();
        int const back = s.m.reopenLastClosedTab();
        check(loose >= 0 && back >= 0 && s.m.unsplitTab(back) && s.pinned() == QVector<int> { s.c, back, s.d } && !s.m.tabById(loose)->isPinned,
            "RAV-309: and with both closed and reopened");
        s.drop(loose, back, "right");
        s.m.closeSplitGroup(s.m.tabById(back)->splitGroupId);
        s.m.reopenLastClosedTab();
        QVector<int> const both = s.m.splitGroups().value(0).paneTabIds;
        check(both.size() == 2 && s.m.unsplitTab(both.at(1)) && s.pinned() == QVector<int> { s.c, both.at(1), s.d } && !s.m.tabById(both.at(0))->isPinned,
            "RAV-309: and when the whole split closed and came back");
    }
    {
        // From split to split, and after a restart.
        Pinned s;
        joined(s);
        check(s.drop(s.e, s.b, "bottom") && s.at(s.b) == QStringLiteral("e b stacked"), "RAV-309: straight into another split");
        QJsonObject const root = QJsonDocument::fromJson(QJsonDocument(s.m.serializeSessionToJson()).toJson()).object();
        Ravel::TabManager later;
        later.setAutoSaveEnabled(false);
        later.restoreSessionFromJson(root, false);
        QVector<int> ids;
        check(later.unsplitTab(s.b) && later.tabById(s.b)->isPinned, "RAV-309: after a restart it still goes back to Pinned");
        for (auto const& t : later.tabs()) {
            if (t.isPinned)
                ids.append(t.id);
        }
        check(ids == QVector<int> { s.c, s.b, s.d } && s.m.unsplitTab(s.b) && s.home(), "RAV-309: in its place, there and here");
        bool written = false;
        for (auto const& t : s.m.serializeSessionToJson().value(QStringLiteral("tabs")).toArray())
            written |= t.toObject().contains(QStringLiteral("splitReturn"));
        check(!written, "RAV-309: nothing about it is saved outside a split");
        QJsonObject odd = root;
        QJsonArray tabs = root.value(QStringLiteral("tabs")).toArray();
        for (int i = 0; i < tabs.size(); ++i) {
            QJsonObject t = tabs.at(i).toObject();
            t.insert(QStringLiteral("splitReturn"), i % 2 ? QJsonValue(QJsonObject { { QStringLiteral("groupId"), 7 }, { QStringLiteral("above"), QJsonArray { QStringLiteral("x"), -4, 9999 } } }) : QJsonValue(3));
            tabs.replace(i, t);
        }
        odd.insert(QStringLiteral("tabs"), tabs);
        Ravel::TabManager damaged;
        damaged.setAutoSaveEnabled(false);
        check(damaged.restoreSessionFromJson(odd, false) && damaged.tabs().size() == s.m.tabs().size() && damaged.unsplitTab(s.b), "RAV-309: a damaged way back loses no tab");
    }
    {
        // A place the person chose since then wins, and a place that is gone gives the nearest one.
        Pinned s;
        joined(s);
        QString const split = s.m.tabById(s.b)->splitGroupId;
        QString const folder = s.m.createGroup(QStringLiteral("Folder"));
        s.m.setSplitGroupFolder(split, folder);
        check(s.m.unsplitTab(s.b) && s.m.tabById(s.b)->groupId == folder && !s.m.tabById(s.b)->isPinned, "RAV-309: moved into a folder with the split, it stays there");
        Pinned t;
        joined(t);
        t.m.closeTab(t.c);
        check(t.m.unsplitTab(t.b) && t.pinned() == QVector<int> { t.b, t.d }, "RAV-309: with the tab above it gone it is the first");
        Pinned u;
        joined(u);
        u.m.setTabEssential(u.a, true);
        check(u.m.tabById(u.b)->isPinned && u.pinned() == QVector<int> { u.c, u.b, u.d }, "RAV-309: the other page becoming an Essential brings it back too");
        Pinned v;
        v.m.stackTabs(v.c, v.d);
        v.m.reorderTabRelative(v.b, v.d, true);
        joined(v);
        check(v.m.unsplitTab(v.b) && v.pinned() == QVector<int> { v.c, v.d, v.b }, "RAV-309: below a stack, not between its tabs");
    }
    {
        // Out of a pinned folder.
        SplitTabs s;
        QString const folder = s.m.createGroup(QStringLiteral("Work"));
        s.m.setTabGroup(s.b, folder);
        s.m.setTabGroup(s.c, folder);
        s.m.setGroupPinned(folder, true);
        check(s.m.splitChanges(s.a, s.b) == QStringLiteral("unpinsFromFolder") && s.drop(s.a, s.b, "right") && s.m.tabById(s.b)->groupId.isEmpty() && s.m.unsplitTab(s.b)
                && s.m.tabById(s.b)->groupId == folder && s.m.tabById(s.b)->isPinned,
            "RAV-309: out of a pinned folder and back into it");
        s.drop(s.a, s.b, "right");
        s.m.closeGroup(folder);
        check(s.m.unsplitTab(s.b) && s.m.tabById(s.b)->isPinned && s.m.tabById(s.b)->groupId.isEmpty(), "RAV-309: with the folder gone it is a pinned tab of its own");
    }
}

// A pinned tab beside a loose page is only lent to that split: what archives the page sends the tab home.
void test_rav309_archiving_beside_a_pinned_tab()
{
    qint64 const now = QDateTime::currentMSecsSinceEpoch();
    qint64 const hour = 3600LL * 1000LL;
    using Ids = QVector<int>;
    auto idsOf = [](Ravel::TabManager const& m, bool pinned) {
        Ids ids;
        for (auto const& t : m.tabs()) {
            if (t.isPinned == pinned && !t.isEssential)
                ids.append(t.id);
        }
        return ids;
    };
    auto urlsOf = [](Ravel::TabManager const& m) {
        QStringList names;
        for (auto const& t : m.tabs()) {
            if (!t.isPinned && !t.isEssential)
                names.append(QUrl(t.url).host().section(QLatin1Char('.'), 0, 0));
        }
        return names.join(QLatin1Char(' '));
    };
    // Pinned c, b, d. Today a, e, f, with b lent to a and f in front.
    struct Lent : SplitTabs {
        Ravel::RavelConfig cfg { false };
        int f;
        explicit Lent(bool stacked = false)
        {
            cfg.loadFromTomlStrings(QStringLiteral("[tabs]\narchive_after = \"12h\"\n"));
            m.setConfigForTesting(&cfg);
            f = tab("f");
            for (int id : { c, b, d })
                m.setTabPinned(id, true);
            m.reorderTabRelative(b, c, true);
            m.reorderTabRelative(d, b, true);
            if (stacked) {
                m.stackTabs(c, d);
                m.reorderTabRelative(b, d, true);
            }
        }
        ~Lent() { m.setConfigForTesting(nullptr); }
        bool lend() { return drop(a, b, "right") && !m.tabById(b)->isPinned && m.activateTab(f); }
    };

    enum Way { Clear, ClearButton, Expiry, RestoredExpiry };
    for (Way const way : { Clear, ClearButton, Expiry, RestoredExpiry }) {
        for (bool const stacked : { false, true }) {
            static char const* const names[] = { "Clear", "the Clear button", "13 hours", "a restart and 13 hours" };
            auto say = [&](char const* what) {
                return QStringLiteral("RAV-309: %1%2: %3").arg(QLatin1String(names[way]), stacked ? QStringLiteral(" (below a stack)") : QString(), QLatin1String(what)).toUtf8();
            };
            Lent s(stacked);
            Ids const pinned = idsOf(s.m, true);
            QString const space = s.m.tabById(s.b)->workspaceId;
            check(pinned == (stacked ? Ids { s.c, s.d, s.b } : Ids { s.c, s.b, s.d }) && s.lend() && urlsOf(s.m) == QStringLiteral("a b e f"), say("the pinned tab is beside the page").constData());

            Ravel::TabManager later;
            later.setAutoSaveEnabled(false);
            later.setConfigForTesting(&s.cfg);
            if (way == RestoredExpiry)
                check(later.restoreSessionFromJson(QJsonDocument::fromJson(QJsonDocument(s.m.serializeSessionToJson()).toJson()).object(), false) && later.activeTabId() == s.f, say("the session comes back").constData());
            Ravel::TabManager& m = way == RestoredExpiry ? later : s.m;
            Ravel::RavelWebViewItem view;
            m.attachWebView(s.b, &view);
            bool const loaded = m.tabById(s.b)->isLoaded;

            if (way == Clear)
                m.clearTodayTabs();
            else if (way == ClearButton)
                m.requestClearTodayTabs();
            else
                m.runAutoArchivePass(now + 13 * hour);

            auto home = [&] {
                auto const* tab = m.tabById(s.b);
                return tab && tab->isPinned && tab->splitGroupId.isEmpty() && tab->groupId.isEmpty() && !tab->splitReturn && tab->workspaceId == space
                    && tab->webView == &view && tab->isLoaded == loaded && idsOf(m, true) == pinned;
            };
            check(home(), say("it is back in its place in Pinned, the same tab and page").constData());
            if (stacked)
                check(m.tabById(s.c) && !m.tabById(s.c)->stackId.isEmpty() && m.tabById(s.c)->stackId == m.tabById(s.d)->stackId, say("the stack above it is whole").constData());
            check(m.lastArchivedCount() == 2 && m.archivedCount() == 2 && urlsOf(m) == QStringLiteral("f") && m.splitGroups().isEmpty() && m.activeTabId() == s.f,
                say("the ordinary tabs are archived, and only those").constData());
            check(m.undoLastArchive() == 2 && home() && urlsOf(m) == QStringLiteral("a e f") && m.archivedCount() == 0,
                say("Undo brings those back in their order, and the pinned tab stays one pinned tab").constData());
        }
    }

    for (bool const restored : { false, true }) {
        Lent s;
        s.lend();
        Ravel::TabManager later;
        later.setAutoSaveEnabled(false);
        later.setConfigForTesting(&s.cfg);
        if (restored)
            later.restoreSessionFromJson(s.m.serializeSessionToJson(), false);
        Ravel::TabManager& m = restored ? later : s.m;
        check(m.runAutoArchivePass(now + 11 * hour) == 0 && urlsOf(m) == QStringLiteral("a b e f") && split_text(m, s.a) == QStringLiteral("a b") && !m.tabById(s.b)->isPinned,
            restored ? "RAV-309: 11 hours after a restart nothing changes" : "RAV-309: after 11 hours nothing changes");
    }
    {
        // The split goes on without the archived page: the tab stays in it, and Undo still counts it in Today.
        for (bool const clears : { true, false }) {
            Lent s;
            int const g = s.tab("g");
            s.lend();
            s.drop(s.b, g, "bottom");
            s.m.activateTab(s.f);
            s.m.setTabAudibleForTesting(g, true);
            QString const before = urlsOf(s.m);
            clears ? s.m.clearTodayTabs() : s.m.runAutoArchivePass(now + 13 * hour);
            auto const* lent = s.m.tabById(s.b);
            check(lent && !lent->isPinned && !lent->splitGroupId.isEmpty() && lent->splitGroupId == s.m.tabById(g)->splitGroupId && !s.m.tabById(s.a) && !s.m.tabById(s.e),
                clears ? "RAV-309: Clear leaves it in a split that another page keeps going" : "RAV-309: 13 hours leave it in a split that another page keeps going");
            check(s.m.undoLastArchive() == 2 && urlsOf(s.m) == before && s.m.unsplitTab(s.b) && idsOf(s.m, true) == Ids { s.c, s.b, s.d },
                "RAV-309: Undo gives the same order, and it still knows its place");
        }
    }
    {
        // Lent into a loose folder, and out of a pinned one.
        Lent s;
        QString const loose = s.m.createGroup(QStringLiteral("Loose"));
        QString const work = s.m.createGroup(QStringLiteral("Work"));
        s.m.setTabGroup(s.a, loose);
        s.m.setTabGroup(s.b, work);
        s.m.setGroupPinned(work, true);
        check(s.lend() && s.m.tabById(s.b)->groupId == loose, "RAV-309: a tab of a pinned folder is beside a page in a loose one");
        s.m.clearTodayTabs();
        auto isBack = [&] { return s.m.tabById(s.b) && s.m.tabById(s.b)->isPinned && s.m.tabById(s.b)->groupId == work; };
        check(isBack() && !s.m.groupById(loose), "RAV-309: Clear sends it back to its folder and leaves no empty one");
        s.m.undoLastArchive();
        check(isBack() && s.m.groupById(loose) && urlsOf(s.m).split(QLatin1Char(' ')).size() == 3, "RAV-309: and Undo brings back the loose folder without it");
    }
    {
        // A pinned tab that the person moved with its split is an ordinary tab by now.
        Lent s;
        s.lend();
        s.m.setSplitGroupFolder(s.m.tabById(s.b)->splitGroupId, s.m.createGroup(QStringLiteral("Folder")));
        check(s.m.runAutoArchivePass(now + 13 * hour) == 3 && !s.m.tabById(s.b), "RAV-309: moved into a loose folder on purpose, it is archived like the rest");
    }
}

void test_rav464_bulk_close_thaw_reader_and_stale_refs()
{
    using Ravel::RavelConfig;
    using Ravel::TabManager;

    QString const validArticleJson = QStringLiteral(
        "{\"v\":1,\"ok\":true,\"title\":\"Bulk Close Reader Article\",\"site\":\"Example\","
        "\"blocks\":["
        "{\"t\":\"p\",\"r\":[{\"x\":\"")
        + QString(200, QLatin1Char('a'))
        + QStringLiteral("\"}]},"
        "{\"t\":\"p\",\"r\":[{\"x\":\"")
        + QString(200, QLatin1Char('b'))
        + QStringLiteral("\"}]},"
        "{\"t\":\"p\",\"r\":[{\"x\":\"")
        + QString(200, QLatin1Char('c'))
        + QStringLiteral("\"}]}"
        "]}");

    auto verifyWakeBeforeClose = [](QVector<QPair<QString, int>> const& events, int tabId) -> bool {
        int wakeIdx = -1;
        int closeIdx = -1;
        for (int i = 0; i < events.size(); ++i) {
            if (events.at(i).second != tabId)
                continue;
            if (events.at(i).first == QLatin1String("wake") && wakeIdx < 0)
                wakeIdx = i;
            if (events.at(i).first == QLatin1String("close") && closeIdx < 0)
                closeIdx = i;
        }
        return wakeIdx >= 0 && closeIdx >= 0 && wakeIdx < closeIdx;
    };

    // 1. closeGroup: before-wake precedes close, HTML fullscreen exits, Reader model is freed,
    // and stale previousVisitedTabId / hoveredPaneTabId / ws.lastActiveTabId are all cleared.
    {
        RavelConfig cfg(false);
        TabManager tm;
        tm.setConfigForTesting(&cfg);
        tm.setReaderExtractHookForTesting([&validArticleJson](int, std::function<void(QString)> cb) {
            cb(validArticleJson);
        });

        int const keeper = tm.createTab(QStringLiteral("https://keeper.example"), true);
        QString const grp = tm.createGroup(QStringLiteral("Folder"));
        int const g1 = tm.createTabInGroup(grp, QStringLiteral("https://folder-1.example"), false);
        int const g2 = tm.createTabInGroup(grp, QStringLiteral("https://folder-2.example"), false);
        tm.activateTab(g1);
        tm.activateTab(g2);
        check(tm.toggleReaderMode(g1) && tm.readerArticleModel(g1) != nullptr,
            "RAV-464 closeGroup: reader model attached to folder member");
        QPointer<QObject> g1Reader = tm.readerArticleModel(g1);
        tm.setTabHtmlFullscreenForTesting(g2, true);
        tm.setHoveredPaneTabIdForTesting(g1);
        check(tm.previousVisitedTabIdForTesting() == g1 && tm.hoveredPaneTabIdForTesting() == g1,
            "RAV-464 closeGroup: stale refs seeded before close");

        // Also seed a background Space whose lastActiveTabId points into a folder we close.
        QString const bgWs = tm.createWorkspace(QStringLiteral("Background"));
        QString const mainWs = tm.activeWorkspaceId();
        tm.switchWorkspace(bgWs);
        QString const bgGrp = tm.createGroup(QStringLiteral("BgFolder"));
        int const bgTab = tm.createTabInGroup(bgGrp, QStringLiteral("https://bg-folder.example"), true);
        tm.switchWorkspace(mainWs);
        tm.activateTab(g1);
        tm.activateTab(g2);
        tm.setTabHtmlFullscreenForTesting(g2, true);
        tm.setHoveredPaneTabIdForTesting(g1);
        check(tm.workspaceById(bgWs) && tm.workspaceById(bgWs)->lastActiveTabId == bgTab,
            "RAV-464 closeGroup: background workspace lastActiveTabId points to folder tab");

        QVector<QPair<QString, int>> events;
        bool fullscreenExitedBeforeClose = false;
        tm.setBeforeTabWakeCallback([&](int tid) { events.append({ QStringLiteral("wake"), tid }); });
        QObject::connect(&tm, &TabManager::tabClosed, &tm, [&](int tid) {
            events.append({ QStringLiteral("close"), tid });
        });
        QObject::connect(&tm, &TabManager::activeTabStateChanged, &tm, [&]() {
            if (tm.activeTabId() == g2 && !tm.activeHtmlFullscreen())
                fullscreenExitedBeforeClose = true;
        });

        check(tm.closeGroup(grp), "RAV-464 closeGroup: closes active folder");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        check(verifyWakeBeforeClose(events, g1) && verifyWakeBeforeClose(events, g2),
            "RAV-464 closeGroup: notifyBeforeTabWake runs before tabClosed for every member");
        check(fullscreenExitedBeforeClose,
            "RAV-464 closeGroup: exits HTML fullscreen on closing active member");
        check(g1Reader.isNull(),
            "RAV-464 closeGroup: ReaderArticleModel is deleted instead of leaked");
        check(tm.previousVisitedTabIdForTesting() == -1 && tm.hoveredPaneTabIdForTesting() == -1
                && tm.activeTabId() == keeper,
            "RAV-464 closeGroup: clears stale previousVisitedTabId and hoveredPaneTabId");

        events.clear();
        check(tm.closeGroup(bgGrp), "RAV-464 closeGroup: closes background folder");
        check(verifyWakeBeforeClose(events, bgTab)
                && tm.workspaceById(bgWs) && tm.workspaceById(bgWs)->lastActiveTabId == -1,
            "RAV-464 closeGroup: thaws background member and clears ws.lastActiveTabId");
    }

    // 2. closeStack: before-wake precedes close, HTML fullscreen exits, Reader model is freed,
    // and stale previousVisitedTabId / hoveredPaneTabId / ws.lastActiveTabId are cleared.
    {
        RavelConfig cfg(false);
        TabManager tm;
        tm.setConfigForTesting(&cfg);
        tm.setReaderExtractHookForTesting([&validArticleJson](int, std::function<void(QString)> cb) {
            cb(validArticleJson);
        });

        int const keeper = tm.createTab(QStringLiteral("https://keeper.example"), true);
        int const s1 = tm.createTab(QStringLiteral("https://stack-1.example"), false);
        int const s2 = tm.createTab(QStringLiteral("https://stack-2.example"), false);
        tm.setTabPinned(s1, true);
        tm.setTabPinned(s2, true);
        QString const stackId = tm.stackTabs(s1, s2);
        check(!stackId.isEmpty(), "RAV-464 closeStack: stack created");
        tm.activateTab(s1);
        tm.activateTab(s2);
        check(tm.toggleReaderMode(s1) && tm.readerArticleModel(s1) != nullptr,
            "RAV-464 closeStack: reader model attached to stack member");
        QPointer<QObject> s1Reader = tm.readerArticleModel(s1);
        tm.setTabHtmlFullscreenForTesting(s2, true);
        tm.setHoveredPaneTabIdForTesting(s1);

        QVector<QPair<QString, int>> events;
        bool fullscreenExitedBeforeClose = false;
        tm.setBeforeTabWakeCallback([&](int tid) { events.append({ QStringLiteral("wake"), tid }); });
        QObject::connect(&tm, &TabManager::tabClosed, &tm, [&](int tid) {
            events.append({ QStringLiteral("close"), tid });
        });
        QObject::connect(&tm, &TabManager::activeTabStateChanged, &tm, [&]() {
            if (tm.activeTabId() == s2 && !tm.activeHtmlFullscreen())
                fullscreenExitedBeforeClose = true;
        });

        check(tm.closeStack(stackId), "RAV-464 closeStack: closes stack");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        check(verifyWakeBeforeClose(events, s1) && verifyWakeBeforeClose(events, s2),
            "RAV-464 closeStack: notifyBeforeTabWake runs before tabClosed for every member");
        check(fullscreenExitedBeforeClose,
            "RAV-464 closeStack: exits HTML fullscreen on closing active member");
        check(s1Reader.isNull(),
            "RAV-464 closeStack: ReaderArticleModel is deleted instead of leaked");
        check(tm.previousVisitedTabIdForTesting() == -1 && tm.hoveredPaneTabIdForTesting() == -1
                && tm.activeTabId() == keeper,
            "RAV-464 closeStack: clears stale previousVisitedTabId and hoveredPaneTabId");
    }

    // 3. closeSplitGroup: before-wake precedes close, Reader model is freed,
    // and stale previousVisitedTabId / hoveredPaneTabId are cleared.
    {
        RavelConfig cfg(false);
        TabManager tm;
        tm.setConfigForTesting(&cfg);
        tm.setReaderExtractHookForTesting([&validArticleJson](int, std::function<void(QString)> cb) {
            cb(validArticleJson);
        });

        int const keeper = tm.createTab(QStringLiteral("https://keeper.example"), true);
        int const p1 = tm.createTab(QStringLiteral("https://pane-1.example"), false);
        int const p2 = tm.createTab(QStringLiteral("https://pane-2.example"), false);
        QString const splitId = tm.splitTabs(p1, p2);
        check(!splitId.isEmpty(), "RAV-464 closeSplitGroup: split created");
        tm.activateTab(p1);
        tm.activateTab(p2);
        check(tm.toggleReaderMode(p1) && tm.readerArticleModel(p1) != nullptr,
            "RAV-464 closeSplitGroup: reader model attached to split pane");
        QPointer<QObject> p1Reader = tm.readerArticleModel(p1);
        tm.setHoveredPaneTabIdForTesting(p1);

        QVector<QPair<QString, int>> events;
        tm.setBeforeTabWakeCallback([&](int tid) { events.append({ QStringLiteral("wake"), tid }); });
        QObject::connect(&tm, &TabManager::tabClosed, &tm, [&](int tid) {
            events.append({ QStringLiteral("close"), tid });
        });

        check(tm.closeSplitGroup(splitId), "RAV-464 closeSplitGroup: closes split group");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        check(verifyWakeBeforeClose(events, p1) && verifyWakeBeforeClose(events, p2),
            "RAV-464 closeSplitGroup: notifyBeforeTabWake runs before tabClosed for every pane");
        check(p1Reader.isNull(),
            "RAV-464 closeSplitGroup: ReaderArticleModel is deleted instead of leaked");
        check(tm.previousVisitedTabIdForTesting() == -1 && tm.hoveredPaneTabIdForTesting() == -1
                && tm.activeTabId() == keeper,
            "RAV-464 closeSplitGroup: clears stale previousVisitedTabId and hoveredPaneTabId");
    }
}

void test_rav464_automation_space_sandboxed_seeding_and_transitions()
{
    using Ravel::DiscardSnapshot;
    using Ravel::RavelConfig;
    using Ravel::TabManager;

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    TabManager tm;
    tm.setConfigForTesting(&cfg);

    int const personalTab = tm.createTab(QStringLiteral("https://personal.example"), true);
    Q_UNUSED(personalTab);

    // (a) Newly created "automation" workspace seeds m_lastWorkspaceSandboxed["automation"] == true.
    QString const autoId = tm.ensureAutomationSpace();
    check(tm.isWorkspaceSandboxed(autoId)
            && tm.hasLastWorkspaceSandboxedForTesting(autoId)
            && tm.lastWorkspaceSandboxedForTesting(autoId),
        "RAV-464: ensureAutomationSpace seeds m_lastWorkspaceSandboxed[automation] == true");

    // (b) Direct setSpaceAutomationAllowAuth("automation", true) (with NO intervening
    // setSpaceLoginsMode) detects the sandboxed->shared transition for BOTH agent-opened
    // and non-agent unloaded tabs, clearing their discardSnapshot and emitting WorkspaceSandboxedRole.
    int const userUnloaded = tm.createTabInWorkspace(autoId, QStringLiteral("https://user-auto.example"), false);
    int const agentUnloaded = tm.createAgentTab(autoId, QStringLiteral("https://agent-auto.example"));
    DiscardSnapshot snapUser;
    snapUser.valid = true;
    snapUser.url = QStringLiteral("https://user-auto.example");
    snapUser.scrollY = 120.0;
    DiscardSnapshot snapAgent;
    snapAgent.valid = true;
    snapAgent.url = QStringLiteral("https://agent-auto.example");
    snapAgent.scrollY = 240.0;
    check(tm.discardTabWithSnapshot(userUnloaded, snapUser) && tm.discardTabWithSnapshot(agentUnloaded, snapAgent),
        "RAV-464: both automation tabs unloaded with discardSnapshots");
    check(tm.tabById(userUnloaded)->discardSnapshot.has_value() && tm.tabById(agentUnloaded)->discardSnapshot.has_value(),
        "RAV-464: discardSnapshots present before direct allow_agent_auth flip");

    int const userRow = tm.indexOfTab(userUnloaded);
    int const agentRow = tm.indexOfTab(agentUnloaded);
    int userRoleChanges = 0;
    int agentRoleChanges = 0;
    QObject::connect(&tm, &QAbstractItemModel::dataChanged, &tm, [&](QModelIndex const& tl, QModelIndex const& br, QList<int> const& roles) {
        if (!roles.contains(TabManager::WorkspaceSandboxedRole))
            return;
        if (userRow >= tl.row() && userRow <= br.row())
            ++userRoleChanges;
        if (agentRow >= tl.row() && agentRow <= br.row())
            ++agentRoleChanges;
    });

    cfg.setSpaceAutomationAllowAuth(autoId, true);
    check(!tm.isWorkspaceSandboxed(autoId) && !tm.lastWorkspaceSandboxedForTesting(autoId),
        "RAV-464: direct allow_agent_auth=true transitions automation space to non-sandboxed");
    check(userRoleChanges >= 1 && agentRoleChanges >= 1
            && !tm.data(tm.index(userRow, 0), TabManager::WorkspaceSandboxedRole).toBool()
            && !tm.data(tm.index(agentRow, 0), TabManager::WorkspaceSandboxedRole).toBool(),
        "RAV-464: direct allow_agent_auth=true emits WorkspaceSandboxedRole for both non-agent and agent tabs");
    check(!tm.tabById(userUnloaded)->discardSnapshot.has_value()
            && !tm.tabById(agentUnloaded)->discardSnapshot.has_value(),
        "RAV-464: direct allow_agent_auth=true clears discardSnapshot on both non-agent and agent unloaded tabs");

    // (c) When logins == "sandboxed", flipping allow_agent_auth does NOT change wantSandboxed
    // and must NOT spuriously unload loaded tabs, clear snapshots, or emit WorkspaceSandboxedRole.
    cfg.setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
    check(tm.isWorkspaceSandboxed(autoId) && tm.lastWorkspaceSandboxedForTesting(autoId),
        "RAV-464: logins=sandboxed keeps automation space sandboxed");

    int const sbLoadedAgent = tm.createAgentTab(autoId, QStringLiteral("https://sb-loaded.example"));
    int const sbUnloadedAgent = tm.createAgentTab(autoId, QStringLiteral("https://sb-unloaded.example"));
    DiscardSnapshot snapSb;
    snapSb.valid = true;
    snapSb.url = QStringLiteral("https://sb-unloaded.example");
    snapSb.scrollY = 360.0;
    check(tm.tabById(sbLoadedAgent)->isLoaded && tm.discardTabWithSnapshot(sbUnloadedAgent, snapSb),
        "RAV-464: sandboxed automation loaded + unloaded agent tabs prepared");

    int const sbLoadedRow = tm.indexOfTab(sbLoadedAgent);
    int const sbUnloadedRow = tm.indexOfTab(sbUnloadedAgent);
    int spuriousRoleChanges = 0;
    int spuriousUnloads = 0;
    QObject::connect(&tm, &QAbstractItemModel::dataChanged, &tm, [&](QModelIndex const& tl, QModelIndex const& br, QList<int> const& roles) {
        if (!roles.contains(TabManager::WorkspaceSandboxedRole))
            return;
        if ((sbLoadedRow >= tl.row() && sbLoadedRow <= br.row())
            || (sbUnloadedRow >= tl.row() && sbUnloadedRow <= br.row())) {
            ++spuriousRoleChanges;
        }
    });
    QObject::connect(&tm, &TabManager::tabUnloaded, &tm, [&](int tid) {
        if (tid == sbLoadedAgent || tid == sbUnloadedAgent)
            ++spuriousUnloads;
    });

    cfg.setSpaceAutomationAllowAuth(autoId, false);
    cfg.setSpaceAutomationAllowAuth(autoId, true);
    check(tm.isWorkspaceSandboxed(autoId)
            && tm.tabById(sbLoadedAgent)->isLoaded
            && tm.tabById(sbUnloadedAgent)->discardSnapshot.has_value()
            && spuriousUnloads == 0
            && spuriousRoleChanges == 0,
        "RAV-464: flipping allow_agent_auth under logins=sandboxed does not spuriously unload or wipe snapshots");
}

namespace Ravel {

struct AutomationGrantTests {
    static void run()
    {
        using Access = TabManager::AutomationAccess;
        {
            // Keep a single attached view across same-login Space changes.
            // A stale Interactive flag would deny even ordinary page loads.
            RavelConfig settings(false);
            TabManager model;
            model.setConfigForTesting(&settings);
            auto const home = model.activeWorkspaceId();
            auto const work = model.createWorkspace("Work");
            int const id = model.createTabInWorkspace(work, "https://example.com/", false);
            RavelWebViewItem view;
            model.mutableTabById(id)->agentPage.emplace().backing = AgentMode::Interactive;
            model.attachWebView(id, &view);
            auto const cleared = [&] {
                auto const* tab = model.tabById(id);
                return tab && tab->webView == &view && !tab->agentPage && !view.interactiveAgentPage();
            };
            check(view.interactiveAgentPage() && model.moveTabToWorkspace(id, home).value("ok").toBool()
                    && cleared(), "RAV-566 moving an Interactive tab restores normal loading on its existing view");
            model.mutableTabById(id)->agentPage.emplace().backing = AgentMode::Interactive;
            view.setInteractiveAgentPage(true);
            check(model.undoLastWorkspaceMove() && cleared(), "RAV-566 undo clears the current Interactive filter");
            model.setTabEssential(id, true);
            model.mutableTabById(id)->agentPage.emplace().backing = AgentMode::Interactive;
            view.setInteractiveAgentPage(true);
            check(model.tabById(id)->workspaceId == work && model.deleteWorkspace(work) && cleared(),
                "RAV-566 an Essential surviving Space deletion loses the Interactive filter");
        }
        {
            using S = AgentPage::Signal;
            using D = AgentPage::Decision;
            for (auto signal : { S::Captcha, S::Login, S::Hidden, S::Attachment, S::TlsFailure, S::Unresolved, S::Forbidden, S::Denied, S::Empty }) {
                AgentPage page;
                check(page.decide(AgentMode::Smart, signal, true, false) == D::Stop
                    && page.decide(AgentMode::Smart, S::ScriptShell, true, false) == D::Stop, "RAV-566 refusals are terminal");
            }
            for (auto signal : { S::Click, S::Fill, S::Type, S::Key }) {
                AgentPage page;
                check(page.decide(AgentMode::Smart, signal, false, false) == D::Stop
                    && page.decide(AgentMode::Smart, signal, true, true) == D::ShowVisual
                    && page.decide(AgentMode::Smart, signal, true, false) == D::LoadInteractive, "RAV-566 input needs access before promotion");
            }
            AgentPage page;
            check(page.decide(AgentMode::Smart, S::Read, true, false) == D::LightweightUnavailable
                    && page.decide(AgentMode::Lightweight, S::Read, true, false) == D::LightweightUnavailable,
                "RAV-566 signed-in Lightweight unavailable without a session adapter");
            check(page.decide(AgentMode::Smart, S::Static, true, false) == D::Stay
                    && page.decide(AgentMode::Lightweight, S::ScriptShell, true, false) == D::InteractiveRequired
                    && page.decide(AgentMode::Smart, S::ScriptShell, true, false) == D::LoadInteractive
                    && page.decide(AgentMode::Smart, S::ScriptShell, true, false) == D::Stop, "RAV-566 only one hydration attempt");
            RavelConfig settings(false);
            check(!settings.loadFromTomlStrings("[automation.spaces.work]\nagent_mode = 'grant'"), "RAV-566 invalid config choice rejected");
            check(settings.loadFromTomlStrings("[automation.spaces.work]\nagent_mode = 'visual'")
                    && settings.rawSpaceAutomationPolicy("work")->agentMode == AgentMode::Visual
                    && !settings.automationEnabled(), "RAV-566 valid choice never changes the kill switch");
            settings.setAutomationEnabled(true);
            settings.setAutomationSpaceEnabled(true);
            TabManager model;
            model.setConfigForTesting(&settings);
            auto const space = model.ensureAutomationSpace();
            settings.setSpaceAutomationTrust(space, "full-control");
            settings.addSpaceAutomationDomain(space, "example.com");
            QObject owner;
            auto const group = model.createResearchFolder(space, "Research", &owner, "Rune");
            QString const handle = model.automationFolderHandle(group, &owner);
            model.enableAgentModes();
            int const id = model.createAgentFolderTab(group, handle, &owner, "https://example.com/route?q=1#here");
            check(id > 0 && model.isTabUnloaded(id) && !model.wakeTabInBackground(id)
                    && model.resolvedAgentMode(id) == AgentMode::Smart, "RAV-566 parked research tab has no implicit wake");
            settings.setSpaceAgentMode(space, AgentMode::Lightweight);
            check(model.resolvedAgentMode(id) == AgentMode::Lightweight
                    && model.setFolderAgentMode(group, AgentMode::Interactive) && model.resolvedAgentMode(id) == AgentMode::Interactive
                    && model.setTabAgentMode(id, AgentMode::Visual) && model.resolvedAgentMode(id) == AgentMode::Visual
                    && model.setTabAgentMode(id, {}) && model.resolvedAgentMode(id) == AgentMode::Interactive
                    && model.effectiveTabAutomationPolicy(id, &owner) == Access::Space, "RAV-566 independent tab, folder and Space choices");
            {
                TabManager saved;
                saved.setConfigForTesting(&settings);
                saved.enableAgentModes();
                auto const personal = saved.createTab("https://example.com/ordinary", true);
                auto const folder = saved.addTabToNewGroup(personal, "Ordinary");
                check(saved.resolvedAgentMode(personal) == AgentMode::Smart
                        && saved.setFolderAgentMode(folder, AgentMode::Lightweight)
                        && saved.setTabAgentMode(personal, AgentMode::Interactive)
                        && saved.resolvedAgentMode(personal) == AgentMode::Interactive,
                    "RAV-581 ordinary Spaces default to Smart");
                TabManager restored;
                restored.setConfigForTesting(&settings);
                restored.enableAgentModes();
                check(restored.restoreSessionFromJson(saved.serializeSessionToJson(), true)
                        && restored.tabById(personal) && !restored.tabById(personal)->agentPage
                        && !restored.tabById(personal)->agentModeOverride
                        && restored.resolvedAgentMode(personal) == AgentMode::Lightweight
                        && restored.effectiveTabAutomationPolicy(personal, &owner) == Access::Denied,
                    "RAV-566 restart keeps the folder preference without overrides, jobs or grants");
            }
            settings.setSpaceAgentMode(space, AgentMode::Smart);
            model.setFolderAgentMode(group, {});
            int const active = model.activeTabId();
            check(model.advanceAgentPage(id, &owner, S::ScriptShell) == D::LoadInteractive && model.activeTabId() == active
                    && !model.isTabUnloaded(id) && model.activateTab(id) && !model.isTabAgentPaused(id)
                    && model.tabById(id)->agentPage->backing == AgentMode::Visual, "RAV-566 watching a promoted tab retains control");
            model.pauseAgentOnTab(id);
            check(model.advanceAgentPage(id, &owner, S::Type) == D::Stop, "RAV-566 pause wins over agent input");

            // RAV-599: what an assistant leaves in its folder is the person's, and no assistant's, once it is gone.
            for (bool const vanished : { false, true }) {
                TabManager left;
                left.setConfigForTesting(&settings);
                auto const leftSpace = left.ensureAutomationSpace();
                auto rune = std::make_unique<QObject>();
                QObject other;
                auto const gifts = left.createResearchFolder(leftSpace, "Gift ideas", rune.get(), "Rune");
                auto const kept = left.createResearchFolder(leftSpace, "Other work", &other, "Bird");
                left.enableAgentModes();
                auto const giftHandle = left.automationFolderHandle(gifts, rune.get());
                int const loaded = left.createAgentFolderTab(gifts, giftHandle, rune.get(), "https://example.com/loaded");
                int const asleep = left.createAgentFolderTab(gifts, giftHandle, rune.get(), "https://example.com/asleep");
                int const others = left.createAgentFolderTab(kept, left.automationFolderHandle(kept, &other), &other, "https://example.com/other");
                check(left.advanceAgentPage(loaded, rune.get(), S::ScriptShell) == D::LoadInteractive && left.isTabUnloaded(asleep)
                        && left.effectiveTabAutomationPolicy(loaded, rune.get()) == Access::Space,
                    "RAV-599 an assistant at work has one open and one sleeping tab");

                QString reason;
                check(!left.handOffResearchTab(asleep, rune.get(), left.tabById(asleep)->automationGeneration,
                          left.tabById(asleep)->automationDocument, &reason)
                        && reason == "page_not_ready" && left.tabById(asleep)->agentOpened && left.tabById(asleep)->researchJob == rune.get(),
                    "RAV-599 a hand-over that fails says why and changes nothing");

                // Ravel can be killed at any time, so the saved session already has the tabs as the person's.
                TabManager after;
                after.setConfigForTesting(&settings);
                after.enableAgentModes();
                bool saved = after.restoreSessionFromJson(left.serializeSessionToJson(), true);
                for (int tab : { loaded, asleep }) {
                    auto const* entry = after.tabById(tab);
                    saved = saved && entry && !entry->agentOpened && !entry->researchJob && entry->automationUserOnly
                        && after.effectiveTabAutomationPolicy(tab, rune.get()) == Access::Denied
                        && after.effectiveTabAutomationPolicy(tab) == Access::Denied;
                }
                check(saved, "RAV-599 a restart gives the tabs to the person and to no assistant");

                check(!left.releaseResearchTab(loaded, &other) && !left.releaseResearchFolders(&other, gifts)
                        && left.effectiveTabAutomationPolicy(loaded, rune.get()) == Access::Space,
                    "RAV-599 one assistant can't end another's work");
                QObject* const gone = rune.get();
                if (vanished)
                    rune.reset();
                else
                    check(left.releaseResearchFolders(rune.get()) == 1 && left.releaseResearchFolders(rune.get()) == 0,
                        "RAV-599 finishing ends the assistant's own folders once");
                for (int tab : { loaded, asleep }) {
                    auto const* entry = left.tabById(tab);
                    bool theirs = entry && entry->groupId == gifts && !entry->agentOpened && !entry->agentPage && !entry->researchJob
                        && entry->automationUserOnly && !entry->agentLive && !entry->agentPaused && entry->isMuted;
                    left.switchWorkspace(leftSpace);
                    theirs = theirs && left.activateTab(tab);
                    entry = left.tabById(tab);
                    check(theirs && entry && !left.isTabUnloaded(tab) && !entry->isMuted && !entry->agentOpened
                            && left.effectiveTabAutomationPolicy(tab) == Access::Denied
                            && left.effectiveTabAutomationPolicy(tab, &other) == Access::Denied
                            && (vanished || left.effectiveTabAutomationPolicy(tab, gone) == Access::Denied),
                        "RAV-599 a left tab opens with sound for the person and stays closed to assistants");
                }
                check(!left.ownsResearchFolder(gifts, &other) && left.ownsResearchFolder(kept, &other) && left.tabById(others)->agentOpened
                        && left.effectiveTabAutomationPolicy(others, &other) == Access::Space,
                    "RAV-599 other assistants keep their own folders");
            }

            // RAV-599: a tab changes hands only when its access has really ended. Pause, Resume and
            // sharing are not an end: the assistant's mark carries the limits on where its page may go.
            {
                TabManager tabs;
                tabs.setConfigForTesting(&settings);
                auto const shareSpace = tabs.ensureAutomationSpace();
                QObject job;
                int const own = tabs.createTabInWorkspace(shareSpace, "https://example.com/own", false);
                auto const shared = tabs.addTabToNewGroup(own, "Shared");
                tabs.setGroupPinned(shared, true);
                auto const target = "folder:" + shared;
                auto const generation = [&] { return tabs.automationSummary(target).value("generation").toULongLong(); };
                auto const access = [&](int tab) { return tabs.effectiveTabAutomationPolicy(tab, &job); };
                check(tabs.grantAutomation(target, "full-control", "1h"), "RAV-599 the person shares a folder");

                int const loose = tabs.createAgentTab(shareSpace, "https://example.com/loose");
                tabs.pauseAgentOnTab(loose);
                check(tabs.grantAutomation("tab:" + QString::number(loose), "full-control", "1h") && access(loose) == Access::Denied
                        && tabs.tabById(loose)->agentPaused && tabs.tabById(loose)->agentOpened,
                    "RAV-599 sharing a paused assistant tab leaves it paused");
                tabs.resumeAgentOnTab(loose);
                check(access(loose) == Access::Control && tabs.tabById(loose)->agentOpened, "RAV-599 only Resume ends that pause");

                int const dropped = tabs.createAgentTab(shareSpace, "https://example.com/dropped");
                tabs.pauseAgentOnTab(dropped);
                check(tabs.moveTabIntoSharedFolder(dropped, shared, generation()) && access(dropped) == Access::Denied
                        && tabs.tabById(dropped)->agentPaused && tabs.tabById(dropped)->agentOpened,
                    "RAV-599 dropping a paused assistant tab into a shared folder leaves it paused");
                tabs.resumeAgentOnTab(dropped);
                check(access(dropped) == Access::Control && tabs.tabById(dropped)->agentOpened, "RAV-599 only Resume ends the dropped tab's pause");

                int const page = tabs.createAgentFolderTab(shared, tabs.automationFolderHandle(shared, &job), &job, "https://example.com/new");
                check(page > 0 && access(page) == Access::Control && tabs.tabById(page)->agentOpened, "RAV-599 an assistant opens a page in the shared folder");
                for (bool const forAttention : { false, true }) {
                    if (forAttention)
                        tabs.pauseAgentForAttention(page);
                    else
                        tabs.pauseAgentOnTab(page);
                    bool const held = access(page) == Access::Denied && tabs.tabById(page)->agentPaused && tabs.tabById(page)->agentOpened;
                    tabs.resumeAgentOnTab(page);
                    check(held && access(page) == Access::Control && tabs.tabById(page)->agentOpened,
                        "RAV-599 pausing and resuming an assistant's page keeps its mark");
                }
                bool const held = tabs.manageAutomation(target, "pause", generation()) && access(page) == Access::Denied
                    && tabs.tabById(page)->agentOpened && tabs.tabById(dropped)->agentOpened;
                check(held && tabs.manageAutomation(target, "resume", generation()) && access(page) == Access::Control
                        && tabs.tabById(page)->agentOpened && tabs.tabById(dropped)->agentOpened,
                    "RAV-599 pausing and resuming a shared folder keeps the marks");

                // A sleeping page from the assistant's own folder, dropped into the share by the person.
                auto const research = tabs.createResearchFolder(shareSpace, "Research", &job, "Rune");
                tabs.enableAgentModes();
                int const moved = tabs.createAgentFolderTab(research, tabs.automationFolderHandle(research, &job), &job, "https://example.com/moved");
                tabs.pauseAgentOnTab(moved);
                check(moved > 0 && tabs.isTabUnloaded(moved) && tabs.moveTabIntoSharedFolder(moved, shared, generation())
                        && access(moved) == Access::Denied && tabs.tabById(moved)->agentPaused && !tabs.tabById(moved)->researchJob,
                    "RAV-599 a paused research tab stays paused in a shared folder");
                tabs.switchWorkspace(shareSpace);
                check(tabs.activateTab(moved) && !tabs.isTabUnloaded(moved), "RAV-599 that tab still opens for the person");

                tabs.pauseAgentOnTab(dropped);
                bool stopped = tabs.manageAutomation(target, "stop", generation());
                for (int tab : { page, dropped }) {
                    auto const* entry = tabs.tabById(tab);
                    stopped = stopped && entry && !entry->agentOpened && entry->automationUserOnly && access(tab) == Access::Denied;
                }
                check(stopped && !tabs.tabById(page)->agentPaused && tabs.tabById(dropped)->agentPaused,
                    "RAV-599 stopping the share gives its pages to the person and keeps the person's pause");
                check(tabs.grantAutomation(target, "full-control", "1h") && access(page) == Access::Control && access(dropped) == Access::Denied,
                    "RAV-599 sharing again is the person's choice and doesn't end a pause");
            }

            // RAV-599: a "Forever" share survives a clean restart, but not for what an assistant opened in it.
            {
                QTemporaryDir dir;
                auto const path = dir.filePath("session.json");
                QObject job;
                TabManager before;
                before.setConfigForTesting(&settings);
                before.setSessionPathForTesting(path);
                auto const shareSpace = before.ensureAutomationSpace();
                int const own = before.createTabInWorkspace(shareSpace, "https://example.com/own", false);
                auto const shared = before.addTabToNewGroup(own, "Shared");
                before.setGroupPinned(shared, true);
                bool const ready = before.grantAutomation("folder:" + shared, "full-control", "indefinite");
                int const page = before.createAgentFolderTab(shared, before.automationFolderHandle(shared, &job), &job, "https://example.com/new");
                int const single = before.createAgentTab(shareSpace, "https://example.com/single");
                check(ready && page > 0 && before.effectiveTabAutomationPolicy(page, &job) == Access::Control
                        && before.grantAutomation("tab:" + QString::number(single), "full-control", "indefinite"),
                    "RAV-599 two assistant pages are shared until the person stops");
                before.finishAutomationSession();

                TabManager after;
                after.setConfigForTesting(&settings);
                after.setSessionPathForTesting(path);
                check(after.loadSession(true) && after.effectiveTabAutomationPolicy(own, &job) == Access::Control,
                    "RAV-599 the person's own shared tab is still shared after a restart");
                for (int tab : { page, single }) {
                    auto const* entry = after.tabById(tab);
                    bool theirs = entry && !entry->agentOpened && entry->automationUserOnly
                        && after.effectiveTabAutomationPolicy(tab, &job) == Access::Denied && after.effectiveTabAutomationPolicy(tab) == Access::Denied;
                    after.switchWorkspace(shareSpace);
                    theirs = theirs && after.activateTab(tab) && !after.isTabUnloaded(tab);
                    check(theirs && after.effectiveTabAutomationPolicy(tab, &job) == Access::Denied,
                        "RAV-599 an assistant's page comes back for the person only");
                }
                check(after.grantAutomation("folder:" + shared, "full-control", "1h") && after.effectiveTabAutomationPolicy(page, &job) == Access::Control,
                    "RAV-599 the person can share that page again");
            }

            // RAV-568 Slice 3: Space/folder/tab inheritance, folder move recomputation,
            // cross-Space drop, failed config save rollback, applies-on-next-page, takeover & automation off.
            {
                QTemporaryDir cfgDir;
                QString const cfgPath = cfgDir.filePath("config.toml");
                QString const themePath = cfgDir.filePath("theme.toml");
                RavelConfig persistentCfg(false);
                persistentCfg.loadFromPaths(cfgPath, themePath, false);
                persistentCfg.setPersistenceEnabled(true);
                persistentCfg.setAutomationEnabled(true);
                persistentCfg.setAutomationSpaceEnabled(true);
                persistentCfg.flushPendingWrites();

                TabManager tm3;
                tm3.setConfigForTesting(&persistentCfg);
                auto const autoWs = tm3.ensureAutomationSpace();
                auto const workWs = tm3.createWorkspace("WorkMode");
                persistentCfg.setSpaceAutomationTrust(autoWs, "full-control");
                persistentCfg.addSpaceAutomationDomain(autoWs, "example.com");
                persistentCfg.flushPendingWrites();

                // RAV-581: every Space starts in Smart.
                check(persistentCfg.spaceAgentMode(autoWs) == "smart"
                        && persistentCfg.spaceAgentMode(workWs) == "smart",
                    "RAV-581 default Space mode is Smart in every Space");

                QObject researchOwner;
                auto const folderA = tm3.createResearchFolder(autoWs, "FolderA", &researchOwner, "Rune");
                auto const folderB = tm3.createResearchFolder(autoWs, "FolderB", &researchOwner, "Rune");
                QString const handleA = tm3.automationFolderHandle(folderA, &researchOwner);
                int const t1 = tm3.createAgentFolderTab(folderA, handleA, &researchOwner, "https://example.com/a", std::nullopt);
                int const t2 = tm3.createAgentFolderTab(folderA, handleA, &researchOwner, "https://example.com/b", std::nullopt);
                check(t1 > 0 && t2 > 0
                        && tm3.isTabUnloaded(t1) && !tm3.tabById(t1)->isLoaded && tm3.tabById(t1)->webView == nullptr
                        && tm3.tabById(t1)->agentPage.has_value()
                        && tm3.tabById(t1)->agentPage->backing == AgentMode::Lightweight
                        && tm3.tabById(t1)->lifecycleState == LifecycleState::Discarded
                        && !tm3.tabAgentModeInfo(t1).value("isLoaded").toBool()
                        && tm3.resolvedAgentMode(t1) == AgentMode::Smart
                        && tm3.tabAgentModeInfo(t1).value("inheritedFrom") == "folder"
                        && tm3.tabAgentModeInfo(t1).value("inherited") == "smart",
                    "RAV-568/RAV-572 research tabs park unloaded at 0 MB by default and inherit Space Smart mode cleanly");

                // RAV-572: Lightweight metadata updates and parked navigations preserve 0-MB unloaded state.
                {
                    quint64 const docBeforeMeta = tm3.tabById(t1)->automationDocument;
                    check(tm3.updateLightweightTabMetadata(t1, &researchOwner, "Article Title", "https://example.com/a-final")
                            && tm3.isTabUnloaded(t1) && !tm3.tabById(t1)->isLoaded && tm3.tabById(t1)->webView == nullptr
                            && tm3.tabById(t1)->title == "Article Title"
                            && tm3.tabById(t1)->url == "https://example.com/a-final"
                            && tm3.tabById(t1)->automationDocument == docBeforeMeta
                            && tm3.navigateParkedAgentTab(t1, &researchOwner, "https://example.com/next-page")
                            && tm3.isTabUnloaded(t1) && !tm3.tabById(t1)->isLoaded && tm3.tabById(t1)->webView == nullptr
                            && tm3.tabById(t1)->url == "https://example.com/next-page"
                            && tm3.tabById(t1)->automationDocument == docBeforeMeta + 1,
                        "RAV-572 Lightweight metadata update and parked navigation keep tab unloaded at 0 MB");
                    tm3.navigateParkedAgentTab(t1, &researchOwner, "https://example.com/a");
                }

                // Folder A = Lightweight, Folder B = Interactive; moving t1 between folders recomputes immediately.
                check(tm3.setFolderAgentModeChoice(folderA, "lightweight").value("ok").toBool()
                        && tm3.setFolderAgentModeChoice(folderB, "interactive").value("ok").toBool()
                        && tm3.resolvedAgentMode(t1) == AgentMode::Lightweight
                        && tm3.tabAgentModeInfo(t1).value("inherited") == "lightweight",
                    "RAV-568 folder override updates child tabs without tab override");
                tm3.setTabGroup(t1, folderB);
                check(tm3.resolvedAgentMode(t1) == AgentMode::Interactive
                        && tm3.tabAgentModeInfo(t1).value("inherited") == "interactive",
                    "RAV-568 moving tab to another folder recomputes inherited mode");
                tm3.setTabGroup(t1, {});
                check(tm3.resolvedAgentMode(t1) == AgentMode::Smart
                        && tm3.tabAgentModeInfo(t1).value("inheritedFrom") == "space",
                    "RAV-568 removing tab from folder falls back to Space setting");

                // Per-tab override lasts for life of tab across same-Space folder moves, dropped on cross-Space move.
                check(tm3.setTabAgentModeChoice(t2, "visual").value("ok").toBool()
                        && tm3.resolvedAgentMode(t2) == AgentMode::Visual
                        && tm3.tabAgentModeInfo(t2).value("override") == "visual",
                    "RAV-568 tab override wins over folder override");
                tm3.setTabGroup(t2, folderB);
                check(tm3.resolvedAgentMode(t2) == AgentMode::Visual,
                    "RAV-568 tab override survives same-Space folder move");
                check(tm3.moveTabToWorkspace(t2, workWs, { { QStringLiteral("confirmBoundary"), true } }).value("ok").toBool()
                        && !tm3.tabById(t2)->agentModeOverride.has_value()
                        && tm3.resolvedAgentMode(t2) == AgentMode::Smart
                        && tm3.tabAgentModeInfo(t2).value("override").toString().isEmpty(),
                    "RAV-568 cross-Space move drops per-tab override");

                // Durable Space config save + reload + reset + failed-save rollback with cancellation.
                check(tm3.setSpaceAgentModeChoice(autoWs, "interactive").value("ok").toBool()
                        && persistentCfg.spaceAgentMode(autoWs) == "interactive",
                    "RAV-568 Space choice persists via RavelConfig");
                RavelConfig reloadedCfg(false);
                reloadedCfg.loadFromPaths(cfgPath, themePath, false);
                check(reloadedCfg.spaceAgentMode(autoWs) == "interactive",
                    "RAV-568 Space choice reloads cleanly from config.toml");

                // Simulate failed save by making config file read-only: preserves prior preference & cancels pending work.
                int cancelledId = -1;
                auto cancelConn = QObject::connect(&tm3, &TabManager::automationAccessEnded, [&](int cid) { cancelledId = cid; });
                quint64 const docBefore = tm3.tabById(t1)->automationDocument;
                ::chmod(QFile::encodeName(cfgPath).constData(), 0444);
                auto const failRes = tm3.setSpaceAgentModeChoice(autoWs, "lightweight");
                ::chmod(QFile::encodeName(cfgPath).constData(), 0644);
                QObject::disconnect(cancelConn);
                check(!failRes.value("ok").toBool()
                        && failRes.value("message").toString() == "Couldn't save this choice."
                        && persistentCfg.spaceAgentMode(autoWs) == "interactive"
                        && cancelledId == t1
                        && tm3.tabById(t1)->automationDocument > docBefore,
                    "RAV-568 failed config save shows plain error, preserves prior preference, and cancels pending work");

                // Downgrading a live loaded tab sets appliesNextPage without reloading and clears on next navigation.
                tm3.mutableTabById(t1)->agentPage.emplace().backing = AgentMode::Visual;
                tm3.setTabLoaded(t1, true);
                auto const downgradeRes = tm3.setTabAgentModeChoice(t1, "lightweight");
                check(downgradeRes.value("ok").toBool()
                        && downgradeRes.value("appliesNextPage").toBool()
                        && downgradeRes.value("message").toString() == "Applies on the next page."
                        && tm3.tabAgentModeInfo(t1).value("statusText").toString() == "Applies on the next page."
                        && tm3.tabById(t1)->isLoaded,
                    "RAV-568 live tab downgrade keeps page and reports Applies on the next page");
                tm3.automationPageChanging(t1, "https://example.com/next");
                check(!tm3.tabAgentModeInfo(t1).value("appliesNextPage").toBool(),
                    "RAV-568 appliesNextPage clears on next page navigation");

                // Watch-while-working showFullPageForTab refuses cross-Space steal, promotes in-Space, and takeover restores human tiles.
                tm3.switchWorkspace(workWs);
                check(!tm3.showFullPageForTab(t1), "RAV-568 showFullPageForTab never steals focus from another Space");
                tm3.switchWorkspace(autoWs);
                tm3.setTabLoaded(t1, false);
                tm3.mutableTabById(t1)->agentPage.emplace().backing = AgentMode::Lightweight;
                check(tm3.showFullPageForTab(t1)
                        && tm3.tabById(t1)->agentPage->backing == AgentMode::Visual
                        && !tm3.isTabAgentPaused(t1) && !tm3.isTabAgentTakenOver(t1)
                        && tm3.tabAgentModeInfo(t1).value("agentManaged").toBool(),
                    "RAV-568 showFullPageForTab promotes to Visual while keeping agent live");
                tm3.takeOverAgentTab(t1);
                check(tm3.isTabAgentTakenOver(t1)
                        && !tm3.tabAgentModeInfo(t1).value("agentManaged").toBool()
                        && tm3.tabAgentModeInfo(t1).value("statusText").toString() == "You're in control",
                    "RAV-568 post-takeover clears agentManaged (restoring standard tiles) and shows You're in control");

                // Blocker #2 regression: userInteracted on a watched research tab sets both agentPaused &
                // agentTakenOver; clearAgentTakeOver ("Allow assistant on this tab again") clears both.
                {
                    int const watchedTab = tm3.createAgentFolderTab(folderA, handleA, &researchOwner, "https://example.com/watch", std::nullopt);
                    RavelWebViewItem watchView;
                    tm3.attachWebView(watchedTab, &watchView);
                    tm3.mutableTabById(watchedTab)->agentPage.emplace().backing = AgentMode::Visual;
                    bool pausedSignalCleared = false;
                    auto pauseConn = QObject::connect(&tm3, &TabManager::tabAgentPausedChanged, [&](int pid, bool paused) {
                        if (pid == watchedTab && !paused)
                            pausedSignalCleared = true;
                    });
                    emit watchView.userInteracted();
                    bool const takenAndPaused = tm3.isTabAgentTakenOver(watchedTab) && tm3.isTabAgentPaused(watchedTab);
                    tm3.clearAgentTakeOver(watchedTab);
                    QObject::disconnect(pauseConn);
                    auto const afterClearInfo = tm3.tabAgentModeInfo(watchedTab);
                    check(takenAndPaused
                            && !tm3.isTabAgentTakenOver(watchedTab)
                            && !tm3.isTabAgentPaused(watchedTab)
                            && pausedSignalCleared
                            && !afterClearInfo.value("takenOver").toBool()
                            && !afterClearInfo.value("paused").toBool(),
                        "RAV-568 clearAgentTakeOver clears both agentTakenOver and agentPaused after watched userInteracted");
                    tm3.closeTab(watchedTab);
                }

                // Reset automation removes agent_mode from config.toml on disk and automation off hides all mode info.
                persistentCfg.resetCategory("automation");
                persistentCfg.flushPendingWrites();
                RavelConfig afterResetCfg(false);
                afterResetCfg.loadFromPaths(cfgPath, themePath, false);
                check(persistentCfg.spaceAgentMode(autoWs) == "smart"
                        && afterResetCfg.rawSpaceAgentMode(autoWs).isEmpty()
                        && afterResetCfg.spaceAgentMode(autoWs) == "smart"
                        && !persistentCfg.automationEnabled()
                        && tm3.tabAgentModeInfo(t1).isEmpty()
                        && tm3.folderAgentModeInfo(folderA).isEmpty(),
                    "RAV-568 reset removes agent_mode from disk and automation off hides all Agent Mode metadata");
            }
        }
        RavelConfig cfg(false);
        cfg.setAutomationEnabled(true);
        cfg.setAutomationSpaceEnabled(false);
        cfg.setSpaceAutomationTrust("default", "full-control");
        cfg.setSpaceAutomationAllowAuth("default", true);
        cfg.setSpaceAutomationAllowedDomains("default", { "example.com", "example.org" });
        TabManager tabs;
        tabs.setConfigForTesting(&cfg);
        {
            auto const group = tabs.createGroup("Usage", true);
            int const awake = tabs.createTabInGroup(group, "about:blank", true);
            int const frozen = tabs.createTabInGroup(group, "about:blank", false);
            int const unloaded = tabs.createTabInGroup(group, "about:blank", false);
            tabs.setTabLoaded(frozen, true);
            tabs.setTabLifecycleState(frozen, LifecycleState::Frozen);
            tabs.setTabLoaded(unloaded, false);
            tabs.setMemoryProvider([=](int id) -> qint64 { return id == awake ? 120 : id == frozen ? 22 : 1000; });
            auto const usage = tabs.folderUsage(group);
            check(usage.value("count") == 3 && usage.value("bytes").toLongLong() == 142
                    && usage.value("awake") == 1 && usage.value("sleeping") == 1 && usage.value("unloaded") == 1,
                "RAV-560 folder totals include sleeping memory and ignore stale samples for unloaded members");
            tabs.setMemoryProvider({});
            tabs.closeGroup(group);
        }
        QObject job;
        QObject otherJob;
        auto const research = tabs.createResearchFolder("default", "Research", &job, "Rune");
        check(!research.isEmpty() && tabs.ownsResearchFolder(research, &job) && !tabs.ownsResearchFolder(research, &otherJob)
                && tabs.automationSummary("folder:" + research).value("agentCreated").toBool(),
            "RAV-546 same folder name confers no rights on another job");
        auto const folder = tabs.createGroup("Research", true);
        auto const target = "folder:" + folder;
        auto const nested = tabs.createGroup("Private", true, {}, folder);
        auto const url = QStringLiteral("https://example.com/page");
        int const member = tabs.createTabInGroup(folder, url);
        int const sibling = tabs.createTabInGroup(nested, url, false);
        int const unrelated = tabs.createTab(url, false);
        int const excluded = tabs.createTabInGroup(folder, "https://192.168.1.10/", false);
        auto allowed = [&](int id) { return tabs.effectiveTabAutomationPolicy(id) != Access::Denied; };
        auto gen = [&] { return tabs.automationSummary(target).value("generation").toULongLong(); };
        auto change = [&](QString const& action) { return tabs.manageAutomation(target, action, gen()); };
        check(!tabs.grantAutomation(target, "read-only", "5m"), "RAV-546 broader Space requires explicit selective choice");
        cfg.setSpaceSharedOnly("default", true);
        check(!tabs.ownsResearchFolder(research, &job) && tabs.createResearchFolder("default", "Research", &job, "Rune").isEmpty(),
            "RAV-546 selective mode ends research authority and refuses creation");
        check(!allowed(member) && !allowed(unrelated) && !tabs.grantAutomation(target, "read-only", "0"),
            "RAV-546 selective access starts empty and bad durations are refused");
        auto const empty = tabs.createGroup("Drop here", true);
        auto const dropKey = "folder:" + empty;
        auto const publicUrl = QStringLiteral("http://news.example.net:8080/article");
        auto const unlisted = QStringLiteral("https://news.example.net/article");
        auto const single = tabs.createTab(unlisted, false);
        auto const twin = tabs.createTab(unlisted, false);
        auto const tabKey = "tab:" + QString::number(single);
        auto generation = [&](QString const& key) { return tabs.automationSummary(key).value("generation").toULongLong(); };
        for (auto const& [level, access] : { std::pair { "read_only", Access::Read }, { "read_page", Access::Read },
                 { "browse_site", Access::Browse }, { "full_control", Access::Control } }) {
            check(tabs.grantAutomation(tabKey, level, "5m") && tabs.effectiveTabAutomationPolicy(single) == access
                    && tabs.manageAutomation(tabKey, "stop", generation(tabKey)), "RAV-555 share levels and aliases");
        }
        check(tabs.grantAutomation(tabKey, "read-only", "5m") && allowed(single) && !allowed(twin)
                && cfg.spaceAutomationMatchingDomain("default", unlisted).isEmpty()
                && tabs.automationShares("default").size() == 1,
            "RAV-554 an unlisted site is shared on one unpinned tab only");
        int const tabHandle = tabs.tabById(single)->automationHandle;
        auto const document = tabs.tabById(single)->automationDocument;
        tabs.setTabUrlForTesting(single, unlisted + "/next");
        check(allowed(single) && tabs.tabById(single)->automationHandle == tabHandle
                && tabs.tabById(single)->automationDocument != document,
            "RAV-556 same-origin navigation retires the old document and keeps the handle");
        auto const admission = tabs.tabById(single)->automationGeneration;
        check(tabs.sharedAutomationOrigin(single, admission) == "https://news.example.net"
                && tabs.manageAutomation(tabKey, "pause", generation(tabKey))
                && tabs.sharedAutomationOrigin(single, admission).isEmpty()
                && tabs.manageAutomation(tabKey, "resume", generation(tabKey)) && allowed(single)
                && tabs.sharedAutomationOrigin(single, admission).isEmpty(),
            "RAV-554 pause retires the origin exception and its generation");
        tabs.setTabUrlForTesting(single, "https://news.example.net:8888/");
        tabs.setTabUrlForTesting(single, unlisted);
        check(!allowed(single) && !generation(tabKey) && tabs.tabById(single)->automationHandle != tabHandle, "RAV-554 a port change retires the individual grant permanently");
        tabs.setTabUrlForTesting(single, publicUrl);
        check(tabs.grantAutomation(dropKey, "full-control", "5m")
                && tabs.moveTabIntoSharedFolder(single, empty, generation(dropKey)) && allowed(single)
                && !tabs.grantAutomation(tabKey, "read-only", "1h"),
            "RAV-554 empty folder accepts a deliberate public HTTP drop without overlapping grants");
        tabs.setTabGroup(single, {});
        check(!allowed(single) && tabs.manageAutomation(dropKey, "stop", generation(dropKey))
                && tabs.automationShares("default").isEmpty(),
            "RAV-554 drag-out retires the origin and Stop removes the empty folder");
        tabs.setTabEssential(twin, true);
        auto const namedKey = "essential:" + QString::number(twin);
        check(tabs.grantAutomation(namedKey, "read-only", "5m") && allowed(twin)
                && tabs.manageAutomation(namedKey, "browse_site", generation(namedKey))
                && tabs.effectiveTabAutomationPolicy(twin) == Access::Browse
                && tabs.manageAutomation(namedKey, "stop", generation(namedKey)) && !allowed(twin),
            "RAV-554 a named Essential can share an unlisted public origin");
        cfg.setSpaceAutomationAllowedDomains("default", { "127.0.0.1", "localhost" });
        for (auto const* address : { "file:///tmp/page", "ravel://settings", "about:blank", "http://localhost/",
                 "http://127.0.0.1/", "http://0x7f000001/", "https://[::1]/", "https://10.2.3.4/",
                 "http://169.254.169.254/", "https://metadata.google.internal/", "https://user@example.com/" }) {
            tabs.setTabUrlForTesting(single, address);
            check(!tabs.grantAutomation(tabKey, "full-control", "5m") && !allowed(single),
                "RAV-554 no local, private, internal or credential-bearing origin can be shared");
        }
        cfg.setSpaceAutomationAllowedDomains("default", { "example.com", "example.org" });
        tabs.closeTab(single);
        tabs.closeTab(twin);
        tabs.closeGroup(empty);
        int ended = 0;
        QObject::connect(&tabs, &TabManager::automationSharingEnded, &tabs, [&](auto, auto) { ++ended; });
        for (auto const& [duration, seconds] : QMap<QString, int> { { "5m", 300 }, { "1h", 3600 }, { "1d", 86400 } }.asKeyValueRange()) {
            auto const start = TabManager::bootTimeMs();
            check(tabs.grantAutomation(target, "read-only", duration) && allowed(member) && !allowed(sibling)
                    && !allowed(excluded) && !allowed(unrelated), "RAV-546 direct eligible members only");
            auto const deadline = tabs.m_grants.value(target).deadline;
            auto const old = gen();
            check(deadline >= start + seconds * 1000 && deadline <= TabManager::bootTimeMs() + seconds * 1000
                    && change("extend") && tabs.m_grants.value(target).deadline == deadline + 900000
                    && !tabs.manageAutomation(target, "pause", old), "RAV-546 exact boot-time duration, extension and stale control");
            int const handle = tabs.tabById(member)->automationHandle;
            auto const original = gen();
            check(change("full_control") && tabs.effectiveTabAutomationPolicy(member) == Access::Control
                    && !tabs.manageAutomation(target, "read_page", original)
                    && change("browse_site") && tabs.effectiveTabAutomationPolicy(member) == Access::Browse
                    && change("read_page") && tabs.effectiveTabAutomationPolicy(member) == Access::Read
                    && tabs.tabById(member)->automationHandle == handle && !allowed(excluded)
                    && tabs.m_grants.value(target).deadline == deadline + 900000,
                "RAV-556 changing level keeps the original timer, handle and member set");
            check(change("pause") && !allowed(member) && !tabs.moveTabIntoSharedFolder(unrelated, folder, gen())
                    && tabs.m_grants.value(target).deadline == deadline + 900000 && change("resume") && allowed(member),
                "RAV-546 pause keeps deadline, refuses drops and resumes only current member");
            change("pause");
            tabs.m_grants[target].deadline = TabManager::bootTimeMs() - 1;
            check(!allowed(member) && !change("extend") && !change("resume") && !gen(),
                "RAV-546 suspend past deadline before timer signal cannot resume or extend");
        }
        check(ended == 3, "RAV-546 one expiry notification per share");

        auto const grouped = tabs.createGroup("Books", true);
        auto const books = "folder:" + grouped;
        int const first = tabs.createTabInGroup(grouped, url, false);
        int const second = tabs.createTabInGroup(grouped, url, false);
        auto const bookStack = tabs.stackTabs(first, second);
        check(!bookStack.isEmpty() && tabs.grantAutomation(books, "read-only", "1h") && allowed(first) && allowed(second),
            "RAV-546 sharing an existing stack checks both members");
        auto const imported = tabs.applyImportPlan("default", true, { { "books", "Books", {} } },
            { { "https://example.com/imported", "Imported", "books", false } });
        check(imported.mergedFolders == 1 && imported.createdTabIds.size() == 1
                && !allowed(imported.createdTabIds.first()), "RAV-546 merging an import by name never admits it");
        int const book = imported.createdTabIds.value(0, -1);
        QObject firstJob, secondJob;
        tabs.noteSharedActivity(first, &firstJob);
        tabs.setTabAgentBusy(first, true);
        auto const excludedBook = tabs.tabAutomationSummary(book);
        check(tabs.automationSummary(books).value("working").toBool() && tabs.tabAutomationSummary(first).value("working").toBool()
                && !tabs.tabAutomationSummary(second).value("working").toBool()
                && excludedBook.value("excluded").toBool() && !excludedBook.value("shared").toBool()
                && !excludedBook.value("working").toBool() && !excludedBook.value("paused").toBool()
                && excludedBook.value("level").toString().isEmpty() && excludedBook.value("remainingMs").toLongLong() == -1
                && !excludedBook.value("generation").toULongLong(), "RAV-546 excluded tabs never inherit folder activity, level or timer");
        tabs.setTabAgentBusy(first, false);
        auto const linger = tabs.m_activity.value(first).value(0).until - TabManager::bootTimeMs();
        check(linger > 24500 && linger <= 25000 && !tabs.tabById(first)->agentBusy
                && tabs.automationSummary(books).value("working").toBool()
                && !tabs.tabAutomationSummary(second).value("working").toBool(),
            "RAV-560 the 25 second cue belongs to the working member and never holds the busy lock");
        if (!tabs.m_activity.value(first).isEmpty())
            tabs.m_activity[first].first().until = TabManager::bootTimeMs() + 10;
        tabs.noteSharedActivity(first, &firstJob);
        check(tabs.m_activity.value(first).value(0).until > TabManager::bootTimeMs() + 24500,
            "RAV-560 each command renews the visual deadline");
        tabs.noteSharedActivity(first, &secondJob);
        check(tabs.finishSharedActivity({ first }, &firstJob) == 1 && tabs.finishSharedActivity({ first }, &firstJob) == 0
                && tabs.tabAutomationSummary(first).value("working").toBool()
                && tabs.finishSharedActivity({ first }, &secondJob) == 1 && !tabs.automationSummary(books).value("working").toBool(),
            "RAV-560 one caller cannot finish another caller's cue");
        tabs.noteSharedActivity(first, &firstJob);
        tabs.setWorkspaceLastActiveTab("default", first);
        tabs.setSpaceAttention("default", "login");
        tabs.setWorkspaceLastActiveTab("default", second);
        tabs.setSpaceAttention("default", "captcha");
        check(tabs.tabAutomationSummary(first).value("attention") == "login"
                && tabs.tabAutomationSummary(second).value("attention") == "captcha"
                && tabs.automationSummary(books).value("waitingTabId") == second,
            "RAV-559 simultaneous requests stay on their own tabs");
        tabs.setTabAttention(first, {});
        check(tabs.tabAutomationSummary(first).value("waitingTabId") == -1
                && tabs.tabAutomationSummary(second).value("waitingTabId") == second,
            "RAV-560 viewing one member preserves the other request");
        tabs.clearSpaceAttention("default");
        auto booksGeneration = [&] { return tabs.automationSummary(books).value("generation").toULongLong(); };
        check(tabs.manageAutomation(books, "pause", booksGeneration()) && !tabs.tabAutomationSummary(book).value("paused").toBool()
                && !tabs.tabAutomationSummary(first).value("excluded").toBool() && tabs.manageAutomation(books, "resume", booksGeneration())
                && !tabs.automationSummary(books).value("working").toBool(),
            "RAV-546 pausing a folder keeps included and excluded members distinct");
        check(tabs.tabById(book) && tabs.tabById(book)->automationUserOnly && !tabs.tabById(book)->automationGeneration
                && tabs.moveTabIntoSharedFolder(book, grouped, booksGeneration()) && allowed(book)
                && tabs.tabById(book)->automationHandle >= 1100000000 && tabs.tabById(book)->automationGeneration,
            "RAV-546 a confirmed import admission creates a fresh handle even in the same folder");
        tabs.setTabGroup(book, {});
        check(!allowed(book), "RAV-546 dragging an admitted import out immediately retires access");
        bool batchRetired = false;
        auto const batchCheck = QObject::connect(&tabs, &TabManager::automationAccessEnded, &tabs, [&](int id) {
            if (id == first || id == second)
                batchRetired = !allowed(first) && !allowed(second) && tabs.tabById(first)->groupId == grouped
                    && tabs.tabById(second)->groupId == grouped;
        });
        check(tabs.moveStackIntoGroup(bookStack, folder) && batchRetired,
            "RAV-546 the entire moving stack is retired before callback or placement");
        QObject::disconnect(batchCheck);
        check(tabs.manageAutomation(books, "stop", tabs.automationSummary(books).value("generation").toULongLong()),
            "RAV-546 stop an empty share");

        check(tabs.grantAutomation(target, "read-only", "indefinite") && !change("extend")
                && change("elevate") && tabs.effectiveTabAutomationPolicy(member) == Access::Control,
            "RAV-546 indefinite explicit elevation within Space ceiling");
        check(tabs.moveTabIntoSharedFolder(unrelated, folder, gen()) && allowed(unrelated),
            "RAV-546 trusted drop admits the exact member");
        auto const oldHandle = tabs.tabById(unrelated)->automationHandle;
        bool beforePlacement = false;
        QObject::connect(&tabs, &TabManager::automationAccessEnded, &tabs, [&](int id) {
            if (id == unrelated)
                beforePlacement = !allowed(id) && tabs.tabById(id)->groupId == folder;
        });
        tabs.setTabGroup(unrelated, {});
        check(beforePlacement && !allowed(unrelated) && allowed(member) && tabs.tabById(unrelated)->automationHandle != oldHandle,
            "RAV-546 drag out retires the member before publishing placement, without cancelling its sibling");
        tabs.setTabGroup(unrelated, folder);
        check(!allowed(unrelated) && !allowed(tabs.duplicateTab(member)), "RAV-546 automatic moves and copies never enroll");
        tabs.setTabUrlForTesting(member, "https://example.org/");
        tabs.setTabUrlForTesting(member, url);
        check(!allowed(member), "RAV-546 changing site and returning does not revive admission");
        check(change("stop") && tabs.grantAutomation(target, "read-only", "5m"), "RAV-546 fresh approval");
        auto const other = tabs.createWorkspace("Second");
        tabs.switchWorkspace("default");
        tabs.setTabAgentBusy(member, true);
        check(tabs.checkMoveToWorkspace("group", folder, other).value("code") == "assistant-active"
                && tabs.moveGroupToWorkspace(folder, other).value("message") == "Pause agents before moving this folder.",
            "RAV-546 both move checks reject busy folders");
        tabs.setTabAgentBusy(member, false);
        check(tabs.moveGroupToWorkspace(folder, other).value("ok").toBool() && !allowed(member)
                && tabs.undoLastWorkspaceMove() && !gen() && !allowed(member), "RAV-546 undo restores placement only");
        cfg.setSpaceSharedOnly("default", false);
        check(!allowed(member), "RAV-546 no Space fallback after undo");
        cfg.setSpaceSharedOnly("default", true);
        int const named = tabs.createTab(url, true);
        int const front = tabs.createTab(url, false);
        tabs.setTabEssential(named, true);
        tabs.setTabEssential(front, true);
        auto const stack = tabs.stackTabs(named, front);
        auto const essential = "essential:" + QString::number(named);
        check(!stack.isEmpty() && !allowed(named) && tabs.grantAutomation(essential, "read-only", "5m")
                && tabs.activateTab(front) && allowed(named) && !allowed(front), "RAV-546 ESS-01 only the named stack member");
        cfg.setSpaceLoginsMode(other, "sandboxed");
        check(tabs.switchWorkspace(other) && tabs.isWorkspaceSandboxed(other) && !allowed(named)
                && tabs.automationSummary(essential).isEmpty() && tabs.tabAutomationSummary(named).isEmpty(),
            "RAV-546 a Private viewing Space receives no Essential sharing summary");
        check(tabs.switchWorkspace("default") && tabs.automationSummary(essential).value("shared").toBool()
                && allowed(named) && !allowed(front), "RAV-546 returning to the owner shows only its approved member");
        tabs.unstackTab(front);
        check(!allowed(named) && !allowed(front), "RAV-546 stack membership change ends admission");
        cfg.setSpaceAutomationTrust("default", "read-only");
        check(!tabs.grantAutomation(target, "full-control", "1h") && tabs.grantAutomation(target, "read-only", "1h")
                && !change("elevate"), "RAV-546 Space ceiling restricts approval and elevation");
        cfg.setSpaceAutomationAllowAuth("default", false);
        cfg.setSpaceAutomationAllowAuth("default", true);
        check(!gen() && !allowed(member), "RAV-546 login revocation with dedicated Space disabled");
        tabs.grantAutomation(target, "read-only", "indefinite");
        cfg.setAutomationEnabled(false);
        cfg.setAutomationEnabled(true);
        check(!gen() && !allowed(member), "RAV-546 global off then on never restores access");

        QTemporaryDir dir;
        auto const path = dir.filePath("session.json");
        tabs.setSessionPathForTesting(path);
        check(tabs.grantAutomation(target, "read-only", "indefinite") && tabs.grantAutomation(essential, "read-only", "1h"),
            "RAV-546 prepare clean restart");
        tabs.finishAutomationSession();
        auto const file = path + ".shares";
        check(QFileInfo(file).isFile() && !(QFileInfo(file).permissions() & (QFile::ReadOther | QFile::ReadGroup)),
            "RAV-546 private clean shutdown receipt");
        auto restore = [&](TabManager& model) {
            model.setConfigForTesting(&cfg);
            model.setSessionPathForTesting(path);
            return model.loadSession(true);
        };
        TabManager restarted;
        check(restore(restarted) && !QFileInfo::exists(file) && restarted.effectiveTabAutomationPolicy(member) == Access::Read
                && restarted.effectiveTabAutomationPolicy(named) == Access::Denied, "RAV-546 only verified indefinite admissions survive");
        auto const* restored = restarted.tabById(sibling);
        check(restored && restored->automationUserOnly && restored->automationHandle == -1 && !restored->automationGeneration
                && restarted.moveTabIntoSharedFolder(sibling, folder, restarted.automationSummary(target).value("generation").toULongLong())
                && restarted.tabById(sibling)->automationHandle >= 1100000000 && restarted.tabById(sibling)->automationGeneration
                && restarted.effectiveTabAutomationPolicy(sibling) == Access::Read,
            "RAV-546 a deliberate drop of a restored tab allocates a usable admission");
        restarted.setTabGroup(sibling, {});
        check(restarted.effectiveTabAutomationPolicy(sibling) == Access::Denied,
            "RAV-546 moving the restored member out revokes its grant");
        cfg.setSpaceAutomationTrust("default", "full-control");
        check(restarted.grantAutomation(target, "browse_site", "indefinite")
                && restarted.grantAutomation(essential, "full_control", "indefinite"), "RAV-555 prepare persistent shares");
        restarted.finishAutomationSession();
        TabManager restoredLevels;
        check(restore(restoredLevels) && restoredLevels.effectiveTabAutomationPolicy(member) == Access::Browse
                && restoredLevels.effectiveTabAutomationPolicy(named) == Access::Control, "RAV-555 restored Browse site and Control site");
        restoredLevels.finishAutomationSession();
        QFile damage(path);
        check(damage.open(QIODevice::WriteOnly | QIODevice::Truncate), "RAV-546 damage primary");
        damage.write("{");
        damage.close();
        TabManager backup;
        check(restore(backup) && !backup.sessionNotice().isEmpty() && backup.effectiveTabAutomationPolicy(member) == Access::Denied,
            "RAV-546 recovery from a backup cannot restore authority");
        check(backup.grantAutomation(target, "read-only", "indefinite") && QDir().mkdir(file),
            "RAV-546 inject failed safe state commit");
        backup.finishAutomationSession();
        QDir().rmdir(file);
        TabManager failed;
        check(restore(failed) && failed.effectiveTabAutomationPolicy(member) == Access::Denied,
            "RAV-546 failed receipt write requires reapproval");

        // RAV-579 SEC-01 & SEC-05: taking over an indefinitely shared tab withdraws it permanently so
        // it never resurrects across clean session save/restore, and always rotates handle/doc/generation.
        {
            QTemporaryDir secDir;
            auto const secPath = secDir.filePath("sec01-session.json");
            RavelConfig secCfg(false);
            secCfg.setAutomationEnabled(true);
            secCfg.setAutomationSpaceEnabled(true);
            secCfg.setSpaceSharedOnly("default", true);
            secCfg.setSpaceAutomationTrust("default", "full-control");
            secCfg.setSpaceAutomationAllowAuth("default", true);
            secCfg.setSpaceLoginsMode("default", "shared");
            secCfg.setSpaceAutomationAllowedDomains("default", { "example.com" });

            TabManager secTabs;
            secTabs.setConfigForTesting(&secCfg);
            secTabs.setSessionPathForTesting(secPath);
            int const sharedTab = secTabs.createTab("https://example.com/private-share", false);
            QString const shareTarget = "tab:" + QString::number(sharedTab);
            check(secTabs.grantAutomation(shareTarget, "full-control", "indefinite")
                    && secTabs.effectiveTabAutomationPolicy(sharedTab) == Access::Control,
                "RAV-579 SEC-01 setup indefinite individual share");
            quint64 const docBefore = secTabs.tabById(sharedTab)->automationDocument;
            quint64 const genBefore = secTabs.tabById(sharedTab)->automationGeneration;
            int const handleBefore = secTabs.tabById(sharedTab)->automationHandle;
            int endedId = -1;
            auto endConn = QObject::connect(&secTabs, &TabManager::automationAccessEnded, [&](int id) { endedId = id; });
            secTabs.takeOverAgentTab(sharedTab);
            QObject::disconnect(endConn);
            auto const* afterTakeOver = secTabs.tabById(sharedTab);
            check(afterTakeOver && afterTakeOver->agentTakenOver && afterTakeOver->automationUserOnly
                    && afterTakeOver->automationDocument > docBefore
                    && afterTakeOver->automationGeneration > genBefore
                    && afterTakeOver->automationHandle != handleBefore
                    && endedId == sharedTab
                    && secTabs.effectiveTabAutomationPolicy(sharedTab) == Access::Denied
                    && secTabs.admittedOrigin(*afterTakeOver, afterTakeOver->workspaceId, true).isEmpty(),
                "RAV-579 SEC-01/SEC-05 takeOverAgentTab withdraws share, rotates handle/doc/gen, and emits automationAccessEnded");
            secTabs.finishAutomationSession();
            TabManager secRestored;
            secRestored.setConfigForTesting(&secCfg);
            secRestored.setSessionPathForTesting(secPath);
            check(secRestored.loadSession(true)
                    && secRestored.effectiveTabAutomationPolicy(sharedTab) == Access::Denied,
                "RAV-579 SEC-01 taken-over indefinite share never resurrects after restart");

            // SEC-05: watched-research userInteracted also bumps document+generation, rotates handle,
            // sets automationUserOnly, clears researchJob, and emits automationAccessEnded.
            TabManager secTabs2;
            secTabs2.setConfigForTesting(&secCfg);
            QString const autoWs = secTabs2.ensureAutomationSpace();
            secCfg.setSpaceSharedOnly(autoWs, false);
            secCfg.setSpaceAutomationTrust(autoWs, "full-control");
            secCfg.setSpaceLoginsMode(autoWs, "own");
            secCfg.setSpaceAutomationAllowedDomains(autoWs, { "example.com" });
            QObject researchJob;
            QString const rFolder = secTabs2.createResearchFolder(autoWs, "SEC05", &researchJob, "Rune");
            QString const rHandle = secTabs2.automationFolderHandle(rFolder, &researchJob);
            secTabs2.enableAgentModes();
            int const rTab = secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/watched", AgentMode::Smart);
            RavelWebViewItem rView;
            secTabs2.attachWebView(rTab, &rView);
            secTabs2.mutableTabById(rTab)->agentPage.emplace().backing = AgentMode::Visual;
            quint64 const rDocBefore = secTabs2.tabById(rTab)->automationDocument;
            quint64 const rGenBefore = secTabs2.tabById(rTab)->automationGeneration;
            int const rHandleBefore = secTabs2.tabById(rTab)->automationHandle;
            int rEndedId = -1;
            auto rEndConn = QObject::connect(&secTabs2, &TabManager::automationAccessEnded, [&](int id) { rEndedId = id; });
            emit rView.userInteracted();
            QObject::disconnect(rEndConn);
            auto const* rAfter = secTabs2.tabById(rTab);
            check(rAfter && rAfter->agentTakenOver && rAfter->automationUserOnly && !rAfter->researchJob
                    && rAfter->automationDocument > rDocBefore
                    && rAfter->automationGeneration > rGenBefore
                    && rAfter->automationHandle != rHandleBefore
                    && rEndedId == rTab,
                "RAV-579 SEC-05 watched-research userInteracted bumps doc+gen, rotates handle, sets userOnly, emits automationAccessEnded");

            // RAV-579 SEC-02: enforce user's Agent Mode ceiling on open and prepareAgentMode without overwriting override.
            secCfg.setSpaceAgentMode(autoWs, AgentMode::Lightweight);
            check(secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/l1", AgentMode::Visual) < 0
                    && secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/l2", AgentMode::Interactive) < 0
                    && secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/l3", AgentMode::Smart) < 0,
                "RAV-579 SEC-02 createAgentFolderTab rejects escalating above Lightweight Space ceiling");
            int const lightTab = secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/l4", AgentMode::Lightweight);
            check(lightTab > 0
                    && !secTabs2.prepareAgentMode(lightTab, &researchJob, AgentMode::Visual)
                    && !secTabs2.prepareAgentMode(lightTab, &researchJob, AgentMode::Interactive)
                    && secTabs2.prepareAgentMode(lightTab, &researchJob, AgentMode::Lightweight),
                "RAV-579 SEC-02 prepareAgentMode enforces Lightweight ceiling");
            check(secTabs2.advanceAgentPage(lightTab, &researchJob, AgentPage::Signal::Present) == AgentPage::Decision::Stop
                    && !secTabs2.tabById(lightTab)->isLoaded
                    && secTabs2.tabById(lightTab)->agentPage
                    && secTabs2.tabById(lightTab)->agentPage->backing == AgentMode::Lightweight,
                "RAV-579 SEC-02 advanceAgentPage refuses Signal::Present under Lightweight ceiling without waking tab");

            secCfg.setSpaceAgentMode(autoWs, AgentMode::Interactive);
            int const interTab = secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/i1", AgentMode::Lightweight);
            check(interTab > 0
                    && secTabs2.advanceAgentPage(interTab, &researchJob, AgentPage::Signal::Present) == AgentPage::Decision::Stop
                    && !secTabs2.tabById(interTab)->isLoaded
                    && secTabs2.tabById(interTab)->agentPage
                    && secTabs2.tabById(interTab)->agentPage->backing == AgentMode::Lightweight,
                "RAV-579 SEC-02 advanceAgentPage refuses Signal::Present under Interactive ceiling without waking tab");

            secCfg.setSpaceAgentMode(autoWs, AgentMode::Smart);
            check(secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/s1", AgentMode::Visual) < 0,
                "RAV-579 SEC-02 createAgentFolderTab rejects Visual above Smart Space ceiling");
            int const smartTab = secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/s2", std::nullopt);
            check(smartTab > 0
                    && secTabs2.resolvedAgentMode(smartTab) == AgentMode::Smart
                    && !secTabs2.prepareAgentMode(smartTab, &researchJob, AgentMode::Visual)
                    && secTabs2.prepareAgentMode(smartTab, &researchJob, AgentMode::Lightweight)
                    && !secTabs2.tabById(smartTab)->agentModeOverride.has_value()
                    && secTabs2.resolvedAgentMode(smartTab) == AgentMode::Smart,
                "RAV-579 SEC-02 prepareAgentMode allows per-call narrowing without overwriting tab->agentModeOverride");
            int const smartPickTab = secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/s3", AgentMode::Lightweight);
            check(smartPickTab > 0
                    && secTabs2.advanceAgentPage(smartPickTab, &researchJob, AgentPage::Signal::Present) == AgentPage::Decision::ShowVisual,
                "RAV-579 SEC-02 advanceAgentPage allows Signal::Present on Lightweight tab under Smart Space ceiling");
            secCfg.setSpaceAgentMode(autoWs, AgentMode::Visual);
            int const visualPickTab = secTabs2.createAgentFolderTab(rFolder, rHandle, &researchJob, "https://example.com/v1", AgentMode::Lightweight);
            check(visualPickTab > 0
                    && secTabs2.advanceAgentPage(visualPickTab, &researchJob, AgentPage::Signal::Present) == AgentPage::Decision::ShowVisual,
                "RAV-579 SEC-02 advanceAgentPage allows Signal::Present under Visual Space ceiling");
        }
    }
};

struct PopupGestureTest {
    static void run()
    {
        using Web::UIEvents::MouseButton;
        TabManager manager;
        PopupLimits::Budget budget;
        budget.owner = &manager;
        budget.clock.start();
        QStringList toasts;
        QObject::connect(&manager, &TabManager::internalPageErrorToast, &manager,
            [&](QString const& message) { toasts.append(message); });
        RavelWebViewItem view;
        view.setPrivateSession(true);
        view.queuePageUrl(QStringLiteral("https://private.example/"));
        auto open = [&] { return budget.allowPopup(1, &view); };

        int opened = 0;
        for (int i = 0; i < 6; ++i) {
            auto const button = i % 2 ? MouseButton::Primary : MouseButton::Middle;
            auto const mods = i == 1 ? Qt::ShiftModifier : i == 3 ? Qt::ControlModifier : Qt::NoModifier;
            view.notePagePress(button, mods);
            view.notePageAnswered(button, false);
            view.notePageRelease(button, mods);
            opened += open();
            view.takeClickForLink();
            view.notePageAnswered(button, true);
        }
        check(opened == 6 && budget.clock.elapsed() < 5000 && budget.openings.value(1).isEmpty() && toasts.isEmpty(),
            "RAV-509 six distinct rapid clicks open all six targets without using the popup budget");

        // The first window.open runs on mousedown. Neither release nor the
        // page finishing the event gives the remaining calls another press.
        view.notePagePress(MouseButton::Primary, Qt::NoModifier);
        bool const first = open();
        view.notePageAnswered(MouseButton::Primary, false);
        view.notePageRelease(MouseButton::Primary, Qt::NoModifier);
        bool const second = open();
        view.notePageAnswered(MouseButton::Primary, true);
        check(first && second && open() && open() && !open() && budget.openings.value(1).size() == 3,
            "RAV-509 one click allows one target and three extra window.open calls, blocking the fifth");
        check(!open() && !view.url().isEmpty() && toasts == QStringList { QStringLiteral("Blocked multiple popups") },
            "RAV-509 blocked private popups share one notice without the host");

        RavelWebViewItem other;
        auto unprompted = [&] { return budget.allowPopup(2, &other); };
        check(unprompted() && unprompted() && unprompted() && !unprompted() && !unprompted(),
            "RAV-509 only three unprompted popups within five seconds on another source");

        // The page can be busy answering the first click when a second arrives.
        for (int i = 0; i < 2; ++i) {
            view.notePagePress(MouseButton::Middle, Qt::NoModifier);
            view.notePageRelease(MouseButton::Middle, Qt::NoModifier);
        }
        bool both = true;
        for (int i = 0; i < 2; ++i) {
            view.notePageAnswered(MouseButton::Middle, false);
            both &= open() && !open() && view.takeClickForLink() == RavelWebViewItem::LinkClick::PlainMiddle;
            view.notePageAnswered(MouseButton::Middle, true);
        }
        check(both && !open(), "RAV-509 two queued clicks each keep one opening and their routing modifiers");

        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, {}, true);
        view.notePopupKeyPress(enter);
        bool const key = open();
        view.notePopupKeyPress(repeat);
        check(key && !open(), "RAV-509 Enter opens once and auto-repeat cannot refill the allowance");
        view.notePopupKeyPress(enter);
        view.dropAnsweredPageClicks();
        check(!open(), "RAV-509 a new document cannot spend an earlier activation");

        // Sign-in popups with a named target skip takeClickForLink. A previous
        // unused link must neither mask the next activation nor fund a burst.
        view.setHoveredUrl(QStringLiteral("https://example.org/sign-in"));
        for (int i = 0; i < 2; ++i) {
            view.notePagePress(MouseButton::Primary, Qt::NoModifier);
            view.notePageRelease(MouseButton::Primary, Qt::NoModifier);
            view.notePageAnswered(MouseButton::Primary, false);
            view.notePageAnswered(MouseButton::Primary, true);
        }
        check(open() && !open(), "RAV-509 unused answered clicks cannot accumulate popup allowances");
        view.notePopupKeyPress(enter);
        check(open() && !open(), "RAV-509 a keyboard activation after a named popup still counts once");
        view.dropAnsweredPageClicks();

        budget.staged = 32;
        view.notePopupKeyPress(enter);
        bool const full = !open();
        budget.staged = 0;
        check(full && !open(), "RAV-509 a fresh press cannot bypass the process cap or retry after it clears");
        budget.limit = 300;
        budget.staged = 200;
        view.notePagePress(MouseButton::Primary, Qt::NoModifier);
        check(!open(), "RAV-509 a fresh click cannot bypass the tab cap");
    }
};

struct PageMetadataTest {
    static void run()
    {
        RavelWebViewItem view;
        view.queuePageUrl(QStringLiteral("https://example.org/"));
        int titles = 0, urls = 0, icons = 0;
        QObject::connect(&view, &RavelWebViewItem::titleChanged, [&] { ++titles; });
        QObject::connect(&view, &RavelWebViewItem::urlChanged, [&] { ++urls; });
        QObject::connect(&view, &RavelWebViewItem::faviconSourceChanged, [&] { ++icons; });
        auto small = MUST(Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, { 128, 128 }));
        auto tooWide = MUST(Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, { 1025, 1 }));
        auto tooTall = MUST(Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, { 1, 1025 }));
        QByteArray oversizedRaw(4 * 1024 * 1024 + 4, '\0');
        auto tooManyBytes = MUST(Gfx::Bitmap::create_wrapper(
            Gfx::BitmapFormat::BGRA8888,
            Gfx::AlphaType::Premultiplied,
            { 1, 1 },
            static_cast<size_t>(oversizedRaw.size()),
            oversizedRaw.data()));
        view.findInPage(QString(1000, QChar('z')), false);
        check(view.findQuery().size() == 512, "RAV-521 direct find queries are bounded");
        view.endFindInPage();
        view.queueFavicon(*tooWide);
        check(!view.m_faviconTimer.isActive(), "RAV-506/RAV-569 rejects >1024px wide favicon before encoding");
        view.queueFavicon(*tooTall);
        check(!view.m_faviconTimer.isActive(), "RAV-506/RAV-569 rejects >1024px tall favicon before encoding");
        view.queueFavicon(*tooManyBytes);
        check(!view.m_faviconTimer.isActive(), "RAV-506/RAV-569 rejects >4 MiB favicon backing store before encoding");
        for (int i = 0; i < 100; ++i) {
            view.queuePageUrl(QStringLiteral("https://example.org/%1").arg(i));
            view.queuePageTitle(utf16_string_from_qstring(QStringLiteral("\n\u061c\u202e\u2066Title%1\u007f").arg(i)), {});
            view.queueFavicon(*small);
        }
        check(!titles && !urls && !icons && view.m_titleTimer.interval() == 250
                && view.m_urlTimer.interval() == 150 && view.m_faviconTimer.interval() == 250,
            "RAV-506 a burst queues three trailing updates");
        QEventLoop loop;
        QTimer::singleShot(400, &loop, &QEventLoop::quit);
        loop.exec();
        check(titles == 1 && urls == 1 && icons == 1 && view.title() == QStringLiteral("Title99")
                && view.url().endsWith(QStringLiteral("/99")) && view.faviconSource().size() <= 65536,
            "RAV-506 one sanitized title, final address and bounded PNG per burst");
        view.queuePageTitle(utf16_string_from_qstring(QString(4096, QChar('x'))), {});
        view.queueFavicon({});
        view.queuePageUrl(QStringLiteral("https://other.example/"));
        check(view.title().size() == 512 && titles == 2 && icons == 2 && urls == 2
                && !view.m_titleTimer.isActive() && !view.m_faviconTimer.isActive(),
            "RAV-506 changing origin flushes and caps metadata immediately");
        view.queuePageTitle(utf16_string_from_qstring(QStringLiteral("discarded")), {});
        emit view.pageViewUnloaded();
        view.flushPageMetadata();
        check(titles == 2, "RAV-506 unloaded pages cannot deliver a late title");

        // RAV-569: standard high-res favicons (192x192, 512x512, including NullBee-style
        // #D4AE60 gold monoline on transparent) are downscaled to <=64x64 instead of dropped,
        // pass validation/decoding, stay <=64 KiB, and extract a warm gold Essential accent.
        auto makeGoldMonoline = [](int w, int h) {
            auto bmp = MUST(Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, { w, h }));
            int const inset = std::max(1, std::min(w, h) / 6);
            int const stroke = std::max(2, std::min(w, h) / 14);
            Gfx::Color const gold(0xD4, 0xAE, 0x60, 0xFF);
            for (int y = inset; y < h - inset; ++y) {
                for (int x = inset; x < w - inset; ++x) {
                    bool const onBorder = (x - inset < stroke) || ((w - inset - 1 - x) < stroke)
                        || (y - inset < stroke) || ((h - inset - 1 - y) < stroke);
                    if (onBorder)
                        bmp->set_pixel(x, y, gold);
                }
            }
            return bmp;
        };
        for (int const dim : { 192, 512 }) {
            RavelWebViewItem hiResView;
            hiResView.queuePageUrl(QStringLiteral("https://nullbee.com/"));
            auto hiResIcon = makeGoldMonoline(dim, dim);
            hiResView.queueFavicon(*hiResIcon);
            check(hiResView.m_faviconTimer.isActive(),
                dim == 192
                    ? "RAV-569 queues 192x192 high-res favicon for encoding"
                    : "RAV-569 queues 512x512 high-res favicon for encoding");
            hiResView.flushFavicon();
            QString const encoded = hiResView.faviconSource();
            QImage const decoded = FaviconPalette::decodeFaviconDataUrl(encoded);
            FaviconPalette paletteCache;
            auto const palette = paletteCache.sampleForOrigin(
                FaviconPalette::originKeyForUrl(QStringLiteral("https://nullbee.com/")),
                encoded,
                QColor(),
                QColor(QStringLiteral("#7AA2F7")));
            check(!encoded.isEmpty() && encoded.size() <= 65536 && isValidFaviconDataUrl(encoded)
                    && !decoded.isNull() && decoded.width() == 64 && decoded.height() == 64,
                dim == 192
                    ? "RAV-569 192x192 favicon downscales cleanly to 64x64 bounded PNG"
                    : "RAV-569 512x512 favicon downscales cleanly to 64x64 bounded PNG");
            check(palette.mode == FaviconPalette::Mode::Solid
                    && palette.fillA.isValid() && palette.ringA.isValid()
                    && palette.fillA.hslHue() >= 25 && palette.fillA.hslHue() <= 60
                    && palette.ringA.hslHue() >= 20 && palette.ringA.hslHue() <= 65,
                dim == 192
                    ? "RAV-569 192x192 gold-on-transparent favicon extracts warm gold Essential accent"
                    : "RAV-569 512x512 gold-on-transparent favicon extracts warm gold Essential accent");
        }
        RavelWebViewItem wideHiResView;
        wideHiResView.queuePageUrl(QStringLiteral("https://nullbee.com/wide"));
        auto wideHiResIcon = makeGoldMonoline(512, 256);
        wideHiResView.queueFavicon(*wideHiResIcon);
        wideHiResView.flushFavicon();
        QImage const wideDecoded = FaviconPalette::decodeFaviconDataUrl(wideHiResView.faviconSource());
        check(isValidFaviconDataUrl(wideHiResView.faviconSource()) && !wideDecoded.isNull()
                && wideDecoded.width() == 64 && wideDecoded.height() == 32,
            "RAV-569 non-square 512x256 high-res favicon preserves aspect ratio at 64x32");
    }
};

}

static void testResourceLimits()
{
    using namespace Ravel;
    PageMetadataTest::run();
    PopupGestureTest::run();
    QList<qint64> burst, other;
    check(PopupLimits::admit(burst, 0) && PopupLimits::admit(burst, 100)
            && PopupLimits::admit(burst, 200) && !PopupLimits::admit(burst, 4999)
            && PopupLimits::admit(other, 4999) && PopupLimits::admit(burst, 5000)
            && !PopupLimits::admit(burst, 5001),
        "RAV-506 popup allowance slides independently per source");
    TabManager manager;
    check(PopupLimits::hasRoom(manager, 32, 31) && !PopupLimits::hasRoom(manager, 32, 32)
            && !PopupLimits::hasRoom(manager, 300, 200),
        "RAV-506 staged windows count against process and tab limits");
    QTemporaryDir dir;
    QFile config(dir.filePath(QStringLiteral("config.toml")));
    check(config.open(QIODevice::WriteOnly), "RAV-506 creates isolated lifecycle settings");
    config.write("[lifecycle]\nmax_awake_processes = 41\n");
    config.close();
    check(PopupLimits::awakeLimit({}) == 32 && PopupLimits::awakeLimit(config.fileName()) == 41,
        "RAV-506 default and explicit lifecycle process limits");

    DownloadsManager downloads(true);
    auto put = [&](int id, QString const& state) {
        downloads.upsertDownloadForTesting(QString::number(id), {}, {}, {}, 0, 1, state);
    };
    for (int i = 0; i <= 200; ++i)
        put(i, QStringLiteral("downloading"));
    check(downloads.items().size() == 201 && downloads.activeCount() == 201,
        "RAV-506 all active downloads survive overflow");
    put(1, QStringLiteral("completed"));
    put(2, QStringLiteral("cancelled"));
    put(3, QStringLiteral("failed"));
    put(201, QStringLiteral("completed"));
    check(downloads.items().size() == 200 && downloads.activeCount() == 198
            && downloads.items().at(198).toMap().value(QStringLiteral("id")) == QStringLiteral("3"),
        "RAV-506 evicts oldest settled downloads including on completion");

    SitePrefsStore prefs;
    prefs.setPrefsPathForTesting(dir.filePath(QStringLiteral("prefs.json")));
    QString const key = QStringLiteral("zoom");
    for (int i = 0; i < 2000; ++i)
        prefs.setSitePref(QString::number(i), key, 2);
    prefs.sitePref(QStringLiteral("0"), key);
    prefs.setSitePref(QStringLiteral("new"), key, 3);
    check(!prefs.sitePref(QStringLiteral("1"), key).isValid() && prefs.saveNow() && prefs.load(),
        "RAV-506 removes the least recently used host and saves the bounded store");
    prefs.setSitePref(QStringLiteral("newer"), key, 4);
    check(prefs.sitePref(QStringLiteral("0"), key).isValid() && !prefs.sitePref(QStringLiteral("2"), key).isValid(),
        "RAV-506 host recency survives a restart");
}

void test_rav580_ux_craft_and_state_machine()
{
    using namespace Ravel;
    std::cout << "Running test_rav580_ux_craft_and_state_machine...\n";
    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    cfg.setAutomationSpaceEnabled(true);
    cfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("full-control"));
    cfg.setSpaceWebMode(QStringLiteral("automation"), QStringLiteral("public"));
    cfg.setSpaceAutomationAllowedDomains(QStringLiteral("automation"), { QStringLiteral("example.com") });
    cfg.setSpaceAutomationTrust(QStringLiteral("default"), QStringLiteral("full-control"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("default"), true);
    cfg.setSpaceAutomationAllowedDomains(QStringLiteral("default"), { QStringLiteral("example.com") });
    cfg.setSpaceSharedOnly(QStringLiteral("default"), true);

    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    tabs.ensureAutomationSpace();
    QString const autoWs = QStringLiteral("automation");
    QString const personalWs = QStringLiteral("default");

    // H1: pauseAgentForAttention vs explicit pauseAgentOnTab
    QObject job;
    QString const researchGroup = tabs.createResearchFolder(autoWs, QStringLiteral("Trips"), &job, QStringLiteral("Rune"));
    QString const handle = tabs.automationFolderHandle(researchGroup, &job);
    int const autoTab = tabs.createAgentFolderTab(researchGroup, handle, &job, QStringLiteral("https://example.com/trip"), AgentMode::Smart);
    check(autoTab > 0, "RAV-580 H1: created Automation folder tab");
    tabs.setTabAttention(autoTab, QStringLiteral("login"));
    tabs.pauseAgentForAttention(autoTab);
    auto const attSummary = tabs.tabAutomationSummary(autoTab);
    auto const attMode = tabs.tabAgentModeInfo(autoTab);
    check(tabs.isTabAgentPaused(autoTab)
            && !attSummary.value(QStringLiteral("paused")).toBool()
            && attSummary.value(QStringLiteral("waitingTabId")).toInt() == autoTab
            && attMode.value(QStringLiteral("needsAttention")).toBool()
            && !attMode.value(QStringLiteral("paused")).toBool(),
        "RAV-580 H1: background attention pause stays Needs you without contradictory Paused UI");

    tabs.pauseAgentOnTab(autoTab);
    auto const userPausedSummary = tabs.tabAutomationSummary(autoTab);
    auto const userPausedMode = tabs.tabAgentModeInfo(autoTab);
    auto const folderPausedSummary = tabs.automationSummary(QStringLiteral("folder:") + researchGroup);
    check(userPausedSummary.value(QStringLiteral("paused")).toBool()
            && userPausedMode.value(QStringLiteral("paused")).toBool()
            && !userPausedMode.value(QStringLiteral("needsAttention")).toBool()
            && userPausedMode.value(QStringLiteral("statusText")).toString() == QStringLiteral("Paused")
            && folderPausedSummary.value(QStringLiteral("waitingTabId")).toInt() == -1,
        "RAV-580 H1: explicit user Pause suppresses Needs you consistently on tab and folder");

    // M3: Paused takes precedence over agentModeAppliesNextPage
    tabs.resumeAgentOnTab(autoTab);
    tabs.setTabAttention(autoTab, {});
    tabs.switchWorkspace(autoWs);
    tabs.showFullPageForTab(autoTab);
    tabs.setTabLoaded(autoTab, true);
    tabs.pauseAgentOnTab(autoTab);
    auto const modeRes = tabs.setTabAgentModeChoice(autoTab, QStringLiteral("lightweight"));
    check(modeRes.value(QStringLiteral("ok")).toBool() && modeRes.value(QStringLiteral("appliesNextPage")).toBool(),
        "RAV-580 M3: downgrading a loaded tab marks Applies on the next page");
    check(tabs.tabAgentModeInfo(autoTab).value(QStringLiteral("statusText")).toString() == QStringLiteral("Paused"),
        "RAV-580 M3: Paused status takes precedence over Applies on the next page");
    tabs.resumeAgentOnTab(autoTab);
    check(tabs.tabAgentModeInfo(autoTab).value(QStringLiteral("statusText")).toString() == QStringLiteral("Applies on the next page."),
        "RAV-580 M3: resuming restores Applies on the next page when still pending");
    tabs.switchWorkspace(personalWs);

    // RAV-581: a mode can be chosen wherever an assistant may open a sleeping tab.
    int const pTab = tabs.createTabInWorkspace(personalWs, QStringLiteral("https://example.com/news"), true);
    QString const pFolder = tabs.createGroup(QStringLiteral("News"), true);
    tabs.setTabGroup(pTab, pFolder);
    check(tabs.grantAutomation(QStringLiteral("folder:") + pFolder, QStringLiteral("read-only"), QStringLiteral("5m")),
        "RAV-581: shared Personal folder granted");
    int const pUnshared = tabs.createTabInWorkspace(personalWs, QStringLiteral("https://example.com/mine"), false);
    check(tabs.folderAgentModeInfo(pFolder).value(QStringLiteral("canChooseMode")).toBool()
            && tabs.tabAgentModeInfo(pTab).value(QStringLiteral("canChooseMode")).toBool()
            && !tabs.tabAgentModeInfo(pUnshared).value(QStringLiteral("canChooseMode")).toBool()
            && tabs.folderAgentModeInfo(researchGroup).value(QStringLiteral("canChooseMode")).toBool()
            && tabs.tabAgentModeInfo(autoTab).value(QStringLiteral("canChooseMode")).toBool(),
        "RAV-581: Agent mode on shared Personal tabs and folders, not on private ones");

    // RAV-581: tab, then folder, then Space, then Smart. An open Personal page is
    // never told that a choice waits for its next page.
    auto const modeOf = [&] { return tabs.tabAgentModeInfo(pTab).value(QStringLiteral("resolved")).toString(); };
    bool order = modeOf() == QStringLiteral("smart");
    tabs.setSpaceAgentModeChoice(personalWs, QStringLiteral("visual"));
    order &= modeOf() == QStringLiteral("visual");
    tabs.setFolderAgentModeChoice(pFolder, QStringLiteral("interactive"));
    order &= modeOf() == QStringLiteral("interactive");
    auto const lowered = tabs.setTabAgentModeChoice(pTab, QStringLiteral("lightweight"));
    order &= modeOf() == QStringLiteral("lightweight");
    check(order && lowered.value(QStringLiteral("ok")).toBool() && !lowered.value(QStringLiteral("appliesNextPage")).toBool()
            && !tabs.tabAgentModeInfo(pTab).value(QStringLiteral("appliesNextPage")).toBool()
            && !tabs.tabAgentModeInfo(pTab).value(QStringLiteral("canShowFullPage")).toBool(),
        "RAV-581: tab, folder, Space order on a shared Personal tab");

    // RAV-581: a sleeping tab wakes as far as its mode allows, and a look at it
    // or a move to another Space always ends the limited page.
    {
        RavelWebViewItem view;
        int const asleep = tabs.createTabInWorkspace(personalWs, QStringLiteral("https://example.com/asleep"), false);
        tabs.setTabGroup(asleep, pFolder);
        // Sharing covers the tabs that are in the folder at that time.
        check(tabs.grantAutomation(QStringLiteral("folder:") + pFolder, QStringLiteral("read-only"), QStringLiteral("5m")),
            "RAV-581: folder shared again with a second tab");
        tabs.attachWebView(asleep, &view);
        tabs.setTabLoaded(asleep, false);
        auto const limited = [&] {
            return view.interactiveAgentPage() && tabs.tabById(asleep)->agentPage
                && tabs.tabById(asleep)->agentPage->backing == AgentMode::Interactive;
        };
        auto const full = [&] { return !view.interactiveAgentPage() && !tabs.tabById(asleep)->agentPage; };
        check(!tabs.prepareAgentWake(asleep, AgentMode::Lightweight) && full()
                && tabs.tabAgentModeInfo(asleep).value(QStringLiteral("canShowFullPage")).toBool(),
            "RAV-581: Lightweight never starts a page");
        check(tabs.prepareAgentWake(asleep, AgentMode::Visual) && full()
                && tabs.prepareAgentWake(asleep, AgentMode::Smart) && limited()
                && tabs.prepareAgentWake(asleep, AgentMode::Interactive) && limited(),
            "RAV-581: Smart and Interactive wake without pictures, Visual with them");
        tabs.setTabLoaded(asleep, true);
        check(limited() && tabs.activateTab(asleep) && full(),
            "RAV-581: opening the tab shows the whole page");
        tabs.activateTab(pTab);
        tabs.setTabLoaded(asleep, false);
        tabs.prepareAgentWake(asleep, AgentMode::Smart);
        tabs.setTabLoaded(asleep, true);
        tabs.setTabLoaded(asleep, false);
        check(full(), "RAV-581: unloading forgets how the page was opened");
        tabs.prepareAgentWake(asleep, AgentMode::Smart);
        tabs.setTabLoaded(asleep, true);
        tabs.manageAutomation(QStringLiteral("folder:") + pFolder, QStringLiteral("stop"),
            tabs.automationSummary(QStringLiteral("folder:") + pFolder).value(QStringLiteral("generation")).toULongLong());
        check(limited() && !tabs.tabById(asleep)->agentPage->stopped && tabs.wakeTabInBackground(asleep),
            "RAV-581: ending a share leaves the person's tab able to wake");
        QString const other = tabs.createWorkspace(QStringLiteral("Elsewhere"));
        check(tabs.moveTabToWorkspace(asleep, other).value(QStringLiteral("ok")).toBool() && full(),
            "RAV-581: a move to another Space lifts the limits");
        tabs.detachWebView(asleep, &view);
    }

    // RAV-581: an assistant's new tab starts as its mode allows, before anything sees the row.
    {
        bool limitedFirst = true;
        auto const seen = QObject::connect(&tabs, &QAbstractItemModel::rowsInserted, [&](QModelIndex const&, int row, int) {
            auto const& tab = tabs.tabs().at(row);
            limitedFirst &= tab.agentPage && tab.agentPage->backing == AgentMode::Interactive && tab.isLoaded;
        });
        QString const url = QStringLiteral("https://example.com/new");
        int const smart = tabs.createAgentTab(personalWs, url, false, {}, AgentMode::Smart);
        int const interactive = tabs.createAgentTab(personalWs, url, false, {}, AgentMode::Interactive);
        int const beside = tabs.createSplitWithNewTab(smart, url, false, true, AgentMode::Smart);
        QObject::disconnect(seen);
        int const visual = tabs.createAgentTab(personalWs, url, false, {}, AgentMode::Visual);
        int const light = tabs.createAgentTab(personalWs, url, false, {}, AgentMode::Lightweight);
        int const person = tabs.createTabInWorkspace(personalWs, url, false);
        check(smart > 0 && interactive > 0 && beside > 0 && limitedFirst, "RAV-581: Smart and Interactive tabs and splits start without pictures");
        check(tabs.tabById(visual)->isLoaded && !tabs.tabById(visual)->agentPage && tabs.tabById(person)->isLoaded && !tabs.tabById(person)->agentPage
                && tabs.isTabUnloaded(light) && !tabs.tabById(light)->agentPage && tabs.isTabAgentOpened(light) && !tabs.isTabLeftForUser(light),
            "RAV-581: Visual tabs and the person's start in full, Lightweight ones asleep");
        for (int id : { beside, smart, interactive, visual, light, person })
            tabs.closeTab(id);

        // An assistant's page beside tabs that went to sleep by themselves leaves them asleep until the person looks.
        for (auto const mode : { AgentMode::Lightweight, AgentMode::Smart, AgentMode::Interactive }) {
            int const front = tabs.createTabInWorkspace(personalWs, url, false);
            int const source = tabs.createTabInWorkspace(personalWs, url, false);
            int const sibling = tabs.createTabInWorkspace(personalWs, url, false);
            tabs.activateTab(front);
            tabs.splitTabs(source, sibling, false, false);
            tabs.setTabAgentModeChoice(source, agentModeName(mode));
            auto const sleep = [&] { return tabs.discardTabWithSnapshot(source, {}) && tabs.discardTabWithSnapshot(sibling, {}); };
            auto const bothLoaded = [&](bool loaded) { return tabs.tabById(source)->isLoaded == loaded && tabs.tabById(sibling)->isLoaded == loaded; };
            bool const slept = sleep() && !tabs.tabById(source)->explicitlyUnloaded;
            int const third = tabs.createSplitWithNewTab(source, url, false, true, AgentMode::Smart);
            check(slept && third > 0 && tabs.tabById(third)->isLoaded && tabs.tabById(third)->splitGroupId == tabs.tabById(sibling)->splitGroupId
                    && bothLoaded(false) && tabs.tabById(source)->lifecycleState == LifecycleState::Discarded,
                "RAV-581: an assistant's split wakes no sleeping page");
            check(tabs.activateTab(source) && bothLoaded(true), "RAV-581: the whole split wakes when the person opens it");
            tabs.activateTab(front);
            int const own = sleep() ? tabs.createSplitWithNewTab(source, url, false) : -1;
            check(own > 0 && bothLoaded(true), "RAV-581: a split the person makes still wakes its pages");
            for (int id : { own, third, sibling, source, front })
                tabs.closeTab(id);
        }

        // A research tab that goes to sleep is parked again, whatever it had opened as.
        QObject reader;
        QString const parking = tabs.createResearchFolder(autoWs, QStringLiteral("Parking"), &reader, QStringLiteral("Rune"));
        int const parked = tabs.createAgentFolderTab(parking, tabs.automationFolderHandle(parking, &reader), &reader, url, std::nullopt);
        bool again = parked > 0;
        for (int i = 0; i < 2; ++i) {
            again &= tabs.advanceAgentPage(parked, &reader, AgentPage::Signal::ScriptShell) == AgentPage::Decision::LoadInteractive
                && tabs.tabById(parked)->agentPage->backing == AgentMode::Interactive;
            tabs.setTabLoaded(parked, false);
            again &= tabs.tabById(parked)->agentPage && tabs.tabById(parked)->agentPage->backing == AgentMode::Lightweight
                && !tabs.wakeTabInBackground(parked);
        }
        check(again, "RAV-581: an unloaded research tab is parked, and can open again");
        QString const next = QStringLiteral("https://example.com/next");
        check(tabs.navigateParkedAgentTab(parked, &reader, next) && tabs.tabById(parked)->initialUrl == next && tabs.isTabUnloaded(parked),
            "RAV-581: a parked research tab moves on without a page");
        tabs.closeTab(parked);
    }

    // H6 + M1: Space-level Personal reads trigger noteSharedActivity & WorkspacesModel agentBusy + trimSharedActivity
    cfg.setSpaceSharedOnly(personalWs, false);
    int const openPTab = tabs.createTabInWorkspace(personalWs, QStringLiteral("https://example.com/cnn"), false);
    tabs.noteSharedActivity(openPTab, &job);
    check(tabs.tabAutomationSummary(openPTab).value(QStringLiteral("working")).toBool()
            && tabs.hasActiveSharedActivity(personalWs),
        "RAV-580 H6: Space-level Personal read lights up shared activity");
    WorkspacesModel wsModel;
    wsModel.setTabManager(&tabs);
    int const pRow = wsModel.indexOfWorkspace(personalWs);
    check(pRow >= 0 && wsModel.data(wsModel.index(pRow, 0), WorkspacesModel::AgentBusyRole).toBool(),
        "RAV-580 M1: WorkspacesModel reflects active shared activity in agentBusy");
    tabs.trimSharedActivity(openPTab, &job, 0);
    check(!tabs.hasActiveSharedActivity(personalWs)
            && !wsModel.data(wsModel.index(pRow, 0), WorkspacesModel::AgentBusyRole).toBool(),
        "RAV-580 M1: trimSharedActivity decays and clears agentBusy cleanly");

    // H7: Unpinned folders in Automation Space retain targetWorkspace and automationSummary
    tabs.switchWorkspace(autoWs);
    int const unpinnedTab = tabs.createTabInWorkspace(autoWs, QStringLiteral("https://example.com/unpinned"), false);
    QString const unpinnedGroup = tabs.createGroup(QStringLiteral("Scratch"), false);
    tabs.setTabGroup(unpinnedTab, unpinnedGroup);
    check(!tabs.groupById(unpinnedGroup)->isPinned, "RAV-580 H7: Automation folder is unpinned");
    auto const unpinnedSummary = tabs.automationSummary(QStringLiteral("folder:") + unpinnedGroup);
    check(!unpinnedSummary.isEmpty() && unpinnedSummary.value(QStringLiteral("isAutomationSpace")).toBool()
            && unpinnedSummary.value(QStringLiteral("target")).toString() == QStringLiteral("folder:") + unpinnedGroup,
        "RAV-580 H7: unpinned Automation Space folder gets automationSummary");
}

int main(int argc, char* argv[])
{
    QTemporaryDir trustHome;
    if (!trustHome.isValid())
        return 2;
    qputenv("XDG_STATE_HOME", QFile::encodeName(trustHome.path()));
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    if (argc >= 3 && QByteArray(argv[1]) == "--rav55-crash-mid-save")
        return run_rav55_crash_mid_save_child(QString::fromLocal8Bit(argv[2]));

    Ravel::AutomationGrantTests::run();
    testResourceLimits();
    test_tab_creation_switching_and_closing();
    test_rav265_closed_together_comes_back_together();
    test_rav264_split_moves_and_take_out();
    test_rav309_split_shapes();
    test_rav309_drops_and_moves();
    test_rav309_shapes_are_kept();
    test_rav309_leaving_a_split();
    test_rav309_archiving_beside_a_pinned_tab();
    test_rav268_closed_folder_comes_back();
    test_rav281_cleared_sandbox_forgets_closed_tabs();
    test_rav282_cleared_sandbox_forgets_archived_tabs();
    test_rav284_undo_brings_tabs_back_asleep();
    test_rav289_new_folder_name();
    test_config_reads_toml_like_raveld();
    test_archived_sandboxed_tabs_remember_it();
    test_saved_error_page_names_are_cleared();
    test_middle_click_smart_placement();
    test_tab_groups_crud_and_utilities();
    test_today_clear_sort_and_tidy();
    test_sidebar_list_model_rules_and_diffs();
    test_url_host_helpers();
    test_ravel_config_defaults_and_toml_loading();
    test_glass_bridge_policies();
    test_huge_url_hover_pretruncation();
    test_clipboard_formats();
    test_favicon_palette();
    test_essentials_and_stacks();
    test_workspaces_and_isolation();
    test_auto_archive();
    test_auto_archive_guards();
    test_chrome_resolver();
    test_session_persistence_and_lazy_restore();
    test_rav56_folder_kind_and_active_tab();
    test_rav56_stack_moves_and_off_screen_tabs();
    test_rav56_cant_unload_rows();
    test_qml_singleton_members_exist();
    test_html5_fullscreen_tab_lifecycle();
    test_artwork_lifetime();
    test_media_controller_mpris_and_pip_geometry();
    test_media_controller_rav62_spaces();
    test_mpris_service_rav62_private_media();
    test_rav62_media_config_keys();
    test_media_controller_rav62_played_only_and_pip();
    test_media_controller_rav62_player_rules();
    test_split_view_model_and_persistence();
    test_tab_unloading_and_session_persistence();
    test_split_sleeping_pane_collapse_and_site_prefs();
    test_peek_promote_to_workspace_and_signal();
    test_rav120_workspace_id_for_tab();
    test_rav192_tab_in_mini_ravel();
    test_rav113_cross_site_link_routing();
    test_rav6_config_hot_reload_theme_bridge_and_fallback();
    test_rav33_internal_settings_tab_plumbing();
    test_rav42_background_agent_tabs_and_guards();
    test_rav146_left_for_user_tabs();
    test_rav176_left_for_user_any_space();
    test_rav43_folder_view_mode();
    test_rav43_sidebar_tile_rows();
    test_rav44_deferred_batch_import();
    test_rav45_reader_mode_state_machine();
    test_rav46_ardia_native_import_and_undo();
    test_workspace_moves_and_session_boundary();
    test_cross_space_mutators_refuse();
    test_sidebar_list_model_workspace_targeting();
    test_rav47_review_probes_and_undo_safety();
    test_rav42_automation_space_toggle_and_non_destructive_hide();
    test_rav55_session_saves_off_gui_thread();
    test_rav55_media_poll_parks_paused_tabs();
    test_rav56_open_file_limit_and_session_save_without_fds();
    test_rav71_content_blocker_bridge_manifest_and_counts();
    test_rav67_start_page_and_next_tab_rule();
    test_rav4_collapsed_folder_keep_visible();
    test_session_backup_and_recovery();
    test_before_unload_close_and_quit();
    test_rav74_ctrl_tab_visible_and_awake();
    test_pip_handoff();
    test_rav74_manual_vs_auto_pip_return();
    test_rav74_auto_pip_just_paused_video();
    test_rav74_cross_site_favicon_clearing();
    test_rav490_space_switch_loaded_tab();
    test_rav76_workspace_last_active_tab_id();
    test_rav88_space_switch_replaces_rows_cleanly();
    test_workspace_reordering();
    test_rav160_transient_active_state_does_not_save_session();
    test_rav464_bulk_close_thaw_reader_and_stale_refs();
    test_rav464_automation_space_sandboxed_seeding_and_transitions();
    test_rav580_ux_craft_and_state_machine();

    if (failures > 0) {
        std::cerr << failures << " tabmodel/config test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all TabManager, RavelConfig, and GlassBridge tests passed\n";
    return 0;
}
