#include "config/RavelConfig.h"
#include "engine/GlassBridge.h"
#include "engine/HoverOverlayRenderer.h"
#include "model/SidebarListModel.h"
#include "model/TabManager.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QVector>

#include <cmath>
#include <iostream>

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

    // Closing the last remaining tab creates a fresh welcome tab.
    check(manager.closeTab(t3) && manager.rowCount() == 1 && manager.activeTabId() != t3,
        "closing last remaining tab spawns a fresh welcome tab");
    check(manager.activeUrl().isEmpty() && manager.activeTitle() == QStringLiteral("New Tab"),
        "fresh welcome tab after last close has empty URL and New Tab title");
}

void test_middle_click_smart_placement()
{
    Ravel::TabManager manager;
    int const pinned = manager.createTab(QStringLiteral("https://mail.example.com"), true);
    manager.setTabPinned(pinned, true);
    manager.setTabGroup(pinned, QStringLiteral("pinned-mail"));

    int const a = manager.createTab(QStringLiteral("https://news.ycombinator.com"), true);
    manager.setTabGroup(a, QStringLiteral("today-research"));
    int const d = manager.createTab(QStringLiteral("https://tail.example.com"), false);

    // Three background middle-clicks from tab A should insert in Firefox reading order:
    // pinned, A, B, C, E, D — all inheriting A's groupId and staying in background.
    int const b = manager.openUrlFromSource(QStringLiteral("https://b.example.com"), false, a);
    int const c = manager.openUrlFromSource(QStringLiteral("https://c.example.com"), false, a);
    int const e = manager.openUrlFromSource(QStringLiteral("https://e.example.com"), false, a);

    check(manager.activeTabId() == a, "background middle-click leaves source tab active");
    check(manager.indexOfTab(pinned) == 0
            && manager.indexOfTab(a) == 1
            && manager.indexOfTab(b) == 2
            && manager.indexOfTab(c) == 3
            && manager.indexOfTab(e) == 4
            && manager.indexOfTab(d) == 5,
        "middle-click spawns tabs directly below source in reading order");

    auto const* tabB = manager.tabById(b);
    auto const* tabC = manager.tabById(c);
    check(tabB && tabB->groupId == QStringLiteral("today-research")
            && tabC && tabC->groupId == QStringLiteral("today-research"),
        "middle-click spawned tabs inherit source Today group");

    // Middle-click from a Pinned tab goes to top of Today (right after pinned tabs),
    // does NOT inherit the pinned folder, and preserves Firefox reading order (A, B, C)
    // across consecutive spawns from the same Pinned tab.
    int const fromPinned1 = manager.openUrlFromSource(QStringLiteral("https://doc1.example.com"), false, pinned);
    int const fromPinned2 = manager.openUrlFromSource(QStringLiteral("https://doc2.example.com"), false, pinned);
    int const fromPinned3 = manager.openUrlFromSource(QStringLiteral("https://doc3.example.com"), false, pinned);
    check(manager.indexOfTab(fromPinned1) == 1
            && manager.indexOfTab(fromPinned2) == 2
            && manager.indexOfTab(fromPinned3) == 3
            && manager.indexOfTab(a) == 4,
        "middle-click chain from pinned tab inserts at top of Today in A, B, C reading order");
    auto const* tabFromPinned1 = manager.tabById(fromPinned1);
    auto const* tabFromPinned3 = manager.tabById(fromPinned3);
    check(tabFromPinned1 && tabFromPinned1->groupId.isEmpty() && !tabFromPinned1->isPinned
            && tabFromPinned3 && tabFromPinned3->groupId.isEmpty() && !tabFromPinned3->isPinned,
        "middle-click from pinned tab does not inherit pinned group or pinned flag");

    // Verify background spawn signal fires for activate=false and NOT for activate=true.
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
    QString const todayGrp = manager.addTabToNewGroup(todayTab, QStringLiteral("Linux"));
    check(!todayGrp.isEmpty() && manager.groupById(todayGrp) != nullptr
            && !manager.groupById(todayGrp)->isPinned
            && manager.tabById(todayTab)->groupId == todayGrp,
        "addTabToNewGroup creates a Today group for a Today tab and assigns the tab");

    int const dupTab = manager.duplicateTab(todayTab);
    check(dupTab > 0 && dupTab != todayTab
            && manager.tabById(dupTab)->url == QStringLiteral("https://nixos.org")
            && manager.tabById(dupTab)->groupId == todayGrp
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

    // Closing the last remaining group spawns a fresh welcome tab (last-tab invariant).
    check(manager.closeGroup(todayGrp), "closeGroup closes final Today group");
    check(manager.rowCount() == 1 && manager.activeTabId() > 0 && manager.activeUrl().isEmpty(),
        "closing final group preserves last-tab invariant with a fresh welcome tab");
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

    // Tidy without duplicates sorts cleanly; tidy with duplicate domains groups 2+ matching hosts,
    // while ignoring non-host schemes (data:, file:, about:).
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
    check(organized >= 4, "tidyTodayTabs reports count of organized tabs");
    check(!manager.tabById(gh1)->groupId.isEmpty()
            && manager.tabById(gh1)->groupId == manager.tabById(gh2)->groupId,
        "tidyTodayTabs groups 2+ ungrouped github.com tabs together");
    auto const* ghGroup = manager.groupById(manager.tabById(gh1)->groupId);
    check(ghGroup && ghGroup->name == QStringLiteral("GitHub") && !ghGroup->isPinned,
        "tidyTodayTabs names GitHub group cleanly in Today section");
    check(!manager.tabById(yt1)->groupId.isEmpty()
            && manager.tabById(yt1)->groupId == manager.tabById(yt2)->groupId,
        "tidyTodayTabs groups 2+ ungrouped youtube.com tabs together");
    check(manager.tabById(aTab)->groupId.isEmpty(),
        "tidyTodayTabs leaves singleton-domain tabs ungrouped");
    check(manager.tabById(data1)->groupId.isEmpty() && manager.tabById(data2)->groupId.isEmpty()
            && manager.tabById(file1)->groupId.isEmpty() && manager.tabById(file2)->groupId.isEmpty()
            && manager.tabById(about1)->groupId.isEmpty() && manager.tabById(about2)->groupId.isEmpty()
            && manager.groups().size() == 2,
        "tidyTodayTabs never groups data:, file:, or about: tabs into bogus host groups");

    // clearTodayTabs closes all unpinned Today tabs & empty Today groups, activating Pinned tab.
    manager.activateTab(gh1);
    int const cleared = manager.clearTodayTabs();
    check(cleared == 13, "clearTodayTabs returns exact count of cleared Today tabs");
    check(manager.todayCount() == 0 && manager.pinnedCount() == 1
            && manager.activeTabId() == pinned && manager.groups().isEmpty(),
        "clearTodayTabs clears Today tabs and empty Today groups and activates remaining Pinned tab");

    // When NO Pinned tabs exist, clearTodayTabs opens one fresh welcome tab so browser is never tabless.
    manager.setTabPinned(pinned, false);
    int const clearedAll = manager.clearTodayTabs();
    check(clearedAll == 1 && manager.rowCount() == 1 && manager.activeTabId() != pinned
            && manager.activeUrl().isEmpty(),
        "clearTodayTabs with no Pinned tabs spawns one fresh welcome tab");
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
}

void test_url_host_helpers()
{
    check(Ravel::TabManager::displayHostForUrl(QStringLiteral("https://www.nullbee.com/f/RAV-25"))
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
    check(cfg.collapsedGroupShows() == QStringLiteral("active-and-loaded"),
        "RavelConfig default collapsedGroupShows is active-and-loaded (locked choice 3)");
    check(cfg.windowControls() == QStringLiteral("auto"), "RavelConfig default windowControls is auto");
    check(cfg.effectiveWindowControls() == QStringLiteral("none"),
        "RavelConfig auto windowControls resolves to none on tiling WM");
    check(cfg.windowInset() == 6, "RavelConfig default windowInset is 6");
    check(cfg.windowRadius() == 10, "RavelConfig default windowRadius is 10");
    check(cfg.motionMode() == QStringLiteral("full"), "RavelConfig default motionMode is full");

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

    // Verify shared config fixtures match Rust ravel-ipc schema and validation bounds 100%.
    QString const fixturesDir = QStringLiteral(RAVEL_REPO_ROOT_DIR "/tests/fixtures");
    cfg.loadFromPaths(fixturesDir + QStringLiteral("/config-valid.toml"), QString(), false);
    check(cfg.lastConfigValid(), "shared config-valid.toml passes RavelConfig validation");
    check(cfg.chromeMode() == QStringLiteral("sidebar"), "shared fixture parses [chrome] mode");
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
    check(cfg.motionMode() == QStringLiteral("reduced"), "shared fixture parses [motion] mode");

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
    check(!cfg.loadFromTomlStrings(QStringLiteral("chrome = \"none\"\n")),
        "RavelConfig rejects top-level chrome = \"none\" (matches ravel-ipc deny_unknown_fields)");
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

    // Strict case-sensitivity parity with Rust ravel-ipc serde parser (RAV-25 nit).
    check(!cfg.loadFromTomlStrings(QStringLiteral("[Sidebar]\nwidth = 280\n")),
        "RavelConfig rejects uppercase section [Sidebar]");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\nDensity = \"compact\"\n")),
        "RavelConfig rejects uppercase key Density");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\ndensity = \"Compact\"\n")),
        "RavelConfig rejects uppercase enum value Compact");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\ncollapsed = TRUE\n")),
        "RavelConfig rejects uppercase boolean TRUE");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[window]\nglass = \"Off\"\n")),
        "RavelConfig rejects uppercase window.glass enum Off");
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

}

int main(int argc, char* argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    test_tab_creation_switching_and_closing();
    test_middle_click_smart_placement();
    test_tab_groups_crud_and_utilities();
    test_today_clear_sort_and_tidy();
    test_sidebar_list_model_rules_and_diffs();
    test_url_host_helpers();
    test_ravel_config_defaults_and_toml_loading();
    test_glass_bridge_policies();
    test_huge_url_hover_pretruncation();

    if (failures > 0) {
        std::cerr << failures << " tabmodel/config test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all TabManager, RavelConfig, and GlassBridge tests passed\n";
    return 0;
}
