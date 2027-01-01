import QtQuick
import QtQml
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell
import "SettingsIndex.js" as SettingsIndex
import "SettingsShortcutCatalog.js" as ShortcutCatalog

// Native in-tab & Mini Ravel Settings page (RAV-33 §2, redesigned in RAV-51).
// Routes: ravel://settings[/<page>[/<sub-page>]][#<setting>] (SettingsRoutes.h / SettingsIndex.js).
// Adapts to its own width: wide (>= 820), medium (600-819, icon rail), narrow (< 600, down to 280).
Rectangle {
    id: settingsPage

    property var tabManager: null
    property int tabId: -1
    // Route from the host: "<page>[/<sub>][#<anchor>]" (legacy section names are accepted).
    property string section: "general"
    property string hostMode: "tab" // "tab" | "peek"
    property bool paneActive: true
    property real cornerRadius: Theme.canvasRadius

    signal moveToPeekRequested(int tabId)
    signal sectionChangedByUser(string nextSection)

    readonly property string layoutMode: width >= 820 ? "wide" : (width >= 600 ? "medium" : "narrow")
    readonly property bool isNarrow: layoutMode === "narrow"
    readonly property real pagePadX: isNarrow ? 16 : Theme.settingsPagePadX
    readonly property bool controlsEditable: RavelConfig.configEditable
    readonly property bool usesTabHistory: hostMode === "tab" && tabManager !== null && tabId >= 0

    // Current route.
    property string currentPath: "general"     // "general" | "general/import" | ...
    property string currentAnchor: ""
    readonly property var currentSplit: SettingsIndex.splitRoute(currentPath)
    readonly property string activePage: currentSplit.page
    readonly property string activeSub: currentSplit.sub
    // Pre-RAV-51 name kept for hosts and tests: the selected rail page.
    readonly property string activeCategory: activePage
    readonly property var activePageMeta: SettingsIndex.pageBySlug(activePage)
    readonly property string pageTitle: SettingsIndex.titleForRoute(currentPath)
    readonly property string parentTitle: activeSub.length > 0 && activePageMeta ? activePageMeta.title : ""
    readonly property string pageIntro: (activeSub.length === 0 && activePageMeta && activePageMeta.intro) ? activePageMeta.intro : ""

    // History state mirrored for the header (tab host: TabManager; Mini Ravel host: local stack).
    property bool historyCanGoBack: false
    property bool historyCanGoForward: false
    property string historyBackTitle: ""
    property string historyForwardTitle: ""
    property int _lastHistoryIndex: -1
    property int historyIndex: -1
    property var _localHistory: []          // peek host: [{ route, scrollY, query }]
    property int _localIndex: -1

    // ---- Search (§5) ----
    // The field text. It survives a jump so Back can show the same results again.
    property string searchQuery: ""
    // True while the content column shows results instead of the page.
    property bool showingResults: false
    readonly property bool searching: showingResults && searchQuery.trim().length > 0
    // Config notifications also refresh action and shortcut models, mostly with
    // the same matches.
    property var searchResult: ({ total: 0, groups: [], counts: {}, flat: [] })
    readonly property var matches: searching
        ? SettingsIndex.search(searchQuery, settingsPage.searchContext())
        : ({ total: 0, groups: [], counts: {}, flat: [] })
    property string _resultsFor: ""         // the search the rows on screen belong to
    onMatchesChanged: {
        var words = searching ? searchQuery.trim() : ""
        var sameSearch = words === _resultsFor
        _resultsFor = words
        if (JSON.stringify(matches.flat) === JSON.stringify(searchResult.flat))
            return
        if (!sameSearch) {
            if (searchResult.total > 0) {
                _leftResults = JSON.stringify(searchResult.flat)
                _leftRoom = heldRoom
            }
            heldRow = null
            layoutTimer.restart()
            resultsView.clearRows()
            searchResult = matches
            return
        }
        // A setting changed here or elsewhere adds or removes results. Leave the one in use where it is.
        var current = searchResult.flat[searchHighlight]
        holdRow(rowInUse())
        resultsView.keepFocus()
        searchResult = matches
        // Until the person picks a result, the first one is highlighted.
        var at = current && highlightPicked ? matches.flat.findIndex(function(entry) { return entry.id === current.id }) : 0
        searchHighlight = at >= 0 ? at : Math.max(0, Math.min(searchHighlight, matches.total - 1))
    }
    property int searchHighlight: 0
    // False until the pointer, the arrows or Tab choose a result.
    property bool highlightPicked: false

    // The page scrolls along while results come and go or change height around `heldRow`, for as long as
    // rows are still being laid out and unfolding, or until the person scrolls or moves on.
    property Item heldRow: null
    property real _heldAt: 0
    // Empty space below the results, when they are too short to scroll that far without it.
    // It goes away as the person scrolls up. Back brings it back with the same results.
    property real heldRoom: 0
    property string _leftResults: ""
    property real _leftRoom: 0
    readonly property real heldTop: rowTop(heldRow)
    onHeldTopChanged: if (heldRow) settingsPage.keepHeldRow()

    function rowTop(row) {
        var y = 0
        for (var item = row; item && item !== contentFlick.contentItem; item = item.parent)
            y += item.y
        return y
    }

    function rowInUse() {
        return resultsView.pressedRow || settingsPage.heldRow || resultsView.focusedRow()
            || (settingsPage.highlightPicked ? resultsView.itemForIndex(settingsPage.searchHighlight) : null)
    }

    // A change can also leave the same results and only make some taller or shorter. This runs before the
    // rows move to make up for it. Scrolling, a new search, Back and a resized window set the place themselves.
    function holdForNewHeight() {
        if (!settingsPage.searching || contentFlick.moving || vScroll.pressed || layoutTimer.running || settleTimer.running)
            return
        var row = settingsPage.rowInUse()
        if (row)
            settingsPage.holdRow(row)
    }

    function holdRow(row) {
        if (row !== settingsPage.heldRow) {
            settingsPage.heldRow = null
            settingsPage._heldAt = settingsPage.rowTop(row) - contentFlick.contentY
            settingsPage.heldRow = row
        }
        heldTimer.restart()
    }

    function keepHeldRow() {
        // Negative when the results end above the bottom of the view: that gap needs room too.
        var end = contentFlick.ownHeight - contentFlick.height
        if (settingsPage.heldRow) {
            var y = Math.max(0, settingsPage.heldTop - settingsPage._heldAt)
            settingsPage.heldRoom = y > 0 ? Math.max(0, y - end) : 0
            contentFlick.contentY = y
        } else if (settingsPage.heldRoom > 0 && !(settingsPage.searching && contentFlick.moving)) {
            // Not during a wheel turn or flick: a new content height would stop it halfway.
            settingsPage.heldRoom = settingsPage.searching && contentFlick.contentY > 0
                ? Math.max(0, Math.min(settingsPage.heldRoom, contentFlick.contentY - end)) : 0
        }
    }

    Timer {
        id: heldTimer
        interval: 500
        onTriggered: settingsPage.heldRow = null
    }

    // Rows are still finding their height after a new search or Back, and wrap again in a resized window.
    Timer {
        id: layoutTimer
        interval: 100
    }
    readonly property string resultsTitle: !searching ? ""
        : (searchResult.total === 1 ? qsTr("1 result for \u201C%1\u201D").arg(searchQuery.trim())
            : qsTr("%1 results for \u201C%2\u201D").arg(searchResult.total).arg(searchQuery.trim()))

    property bool copiedTomlFeedback: false
    property real pageTransitionX: 0
    property real pageTransitionY: 0
    property real pageTransitionOpacity: 1.0
    property bool _initialized: false
    property bool narrowSearchOpen: false

    // ---- Narrow (< 600 px): two levels, like phone settings (§8) ----
    // The page list shows for a fresh Settings tab and after Back from a page opened from it.
    property bool narrowListOpen: false
    property int _listReturnIndex: -1
    readonly property bool showingNarrowList: isNarrow && narrowListOpen && !searching
    // True when Back stays on this page: it clears the search, or (narrow) returns to the page
    // list. TabManager mirrors it so the sidebar buttons and Alt+Left act like the header.
    readonly property bool localBackPending: searching
        || (isNarrow && !narrowListOpen && (_listReturnIndex === historyIndex || !historyCanGoBack))
    onLocalBackPendingChanged: settingsPage.reportLocalBack()
    onUsesTabHistoryChanged: settingsPage.reportLocalBack()
    property int _reportedLocalBackTabId: -1

    function reportLocalBack() {
        var tm = settingsPage.tabManager
        if (!tm)
            return
        if (settingsPage._reportedLocalBackTabId >= 0 && settingsPage._reportedLocalBackTabId !== settingsPage.tabId) {
            tm.setSettingsLocalBack(settingsPage._reportedLocalBackTabId, false)
            settingsPage._reportedLocalBackTabId = -1
        }
        if (!settingsPage.usesTabHistory)
            return
        tm.setSettingsLocalBack(settingsPage.tabId, settingsPage.localBackPending)
        settingsPage._reportedLocalBackTabId = settingsPage.tabId
    }

    function currentHistoryIndex() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsHistoryIndex(settingsPage.tabId)
        return settingsPage._localIndex
    }

    function openNarrowList() {
        settingsPage.narrowListOpen = true
        settingsPage._listReturnIndex = -1
        jumpAnim.stop()
        contentFlick.contentY = 0
        settingsPage.startPageTransition(-Motion.settingsSubpageShift, 0, Motion.settingsHistorySlide)
    }

    // Picking a page from the list pushes it; Back from there returns to the list.
    function pickFromList(slug) {
        settingsPage.narrowListOpen = false
        settingsPage.navigateTo(slug)
        settingsPage._listReturnIndex = settingsPage.currentHistoryIndex()
        jumpAnim.stop()
        contentFlick.contentY = 0
        settingsPage.startPageTransition(Motion.settingsSubpageShift, 0, Motion.settingsHistorySlide)
    }

    // ---- Navigation API ----

    // Pick a page / sub-page / setting. Pushes one history entry unless it is the current route.
    function navigateTo(route) {
        var target = SettingsIndex.normalizeRoute(route)
        var hash = target.indexOf("#")
        var targetPath = hash >= 0 ? target.slice(0, hash) : target
        var targetAnchor = hash >= 0 ? target.slice(hash + 1) : ""
        if (targetPath === settingsPage.currentPath && targetAnchor.length === 0)
            return false
        if (settingsPage.usesTabHistory) {
            var moved = settingsPage.tabManager.settingsNavigate(settingsPage.tabId, target, true)
            if (!moved && targetAnchor.length > 0) {
                settingsPage.currentAnchor = targetAnchor
                if (!settingsPage._pendingJump)
                    settingsPage.scheduleSettle(targetAnchor, 0)
            }
            return moved
        }
        // Mini Ravel / hostless: local stack with the same behaviour.
        settingsPage.saveLocalViewState()
        var hist = settingsPage._localHistory.slice(0, settingsPage._localIndex + 1)
        hist.push({ route: target, scrollY: 0, query: "" })
        while (hist.length > 50)
            hist.shift()
        settingsPage._localHistory = hist
        settingsPage._localIndex = hist.length - 1
        settingsPage.applyRoute(target, "push")
        settingsPage.sectionChangedByUser(target)
        return true
    }

    // Pre-RAV-51 entry point (rail ids, harness): same as navigateTo.
    function selectCategory(nextId) {
        return settingsPage.navigateTo(nextId)
    }

    function goBack() {
        if (settingsPage.searching) {
            settingsPage.clearSearch()
            return true
        }
        // Narrow: Back from a page opened from the list (or from the first page) shows the list.
        if (settingsPage.isNarrow && !settingsPage.narrowListOpen
                && (settingsPage.currentHistoryIndex() === settingsPage._listReturnIndex || !settingsPage.historyCanGoBack)) {
            settingsPage.openNarrowList()
            return true
        }
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsBack(settingsPage.tabId)
        if (settingsPage._localIndex <= 0)
            return false
        settingsPage.saveLocalViewState()
        settingsPage._localIndex -= 1
        var entry = settingsPage._localHistory[settingsPage._localIndex]
        settingsPage.applyRoute(entry.route, "back")
        settingsPage.sectionChangedByUser(entry.route)
        return true
    }

    function goForward() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsForward(settingsPage.tabId)
        if (settingsPage._localIndex >= settingsPage._localHistory.length - 1)
            return false
        settingsPage.saveLocalViewState()
        settingsPage._localIndex += 1
        var entry = settingsPage._localHistory[settingsPage._localIndex]
        settingsPage.applyRoute(entry.route, "forward")
        settingsPage.sectionChangedByUser(entry.route)
        return true
    }

    function historyLength() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsHistoryLength(settingsPage.tabId)
        return settingsPage._localHistory.length
    }

    function saveLocalViewState() {
        if (settingsPage._localIndex < 0 || settingsPage._localIndex >= settingsPage._localHistory.length)
            return
        var hist = settingsPage._localHistory.slice()
        var e = hist[settingsPage._localIndex]
        hist[settingsPage._localIndex] = { route: e.route, scrollY: contentFlick.contentY, query: settingsPage.currentQuery() }
        settingsPage._localHistory = hist
    }

    function currentViewState() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsViewState(settingsPage.tabId)
        if (settingsPage._localIndex >= 0 && settingsPage._localIndex < settingsPage._localHistory.length)
            return settingsPage._localHistory[settingsPage._localIndex]
        return { scrollY: 0, query: "" }
    }

    // Search query to remember on the history entry being left.
    property string _jumpQuery: ""
    function currentQuery() {
        if (settingsPage._jumpQuery.length > 0)
            return settingsPage._jumpQuery
        return settingsPage.searching ? settingsPage.searchQuery : ""
    }

    // Live rows for the search index (boost domains, right-click actions, Spaces, shortcuts).
    function searchContext() {
        var spaces = []
        for (var i = 0; i < spaceList.count; ++i) {
            var o = spaceList.objectAt(i)
            if (o)
                spaces.push({ id: o.workspaceId, name: o.name,
                    automationOn: RavelConfig.automationEnabled,
                    hasAgentMode: RavelConfig.automationEnabled && o.workspaceId === "automation",
                    canShare: RavelConfig.automationEnabled && o.workspaceId !== "automation"
                        && RavelConfig.spaceLoginsMode(o.workspaceId) !== "sandboxed" })
        }
        return {
            boostDomains: BoostsManager.discoveredDomains || [],
            builtinActions: ContextActionsManager.builtinActions || [],
            customActions: ContextActionsManager.customActions || [],
            spaces: spaces,
            shortcutGroups: ShortcutCatalog.shortcutGroups(RavelConfig)
        }
    }

    function setSearchText(text) {
        settingsPage.searchQuery = String(text || "")
        settingsPage.showingResults = settingsPage.searchQuery.trim().length > 0
        settingsPage.searchHighlight = 0
        settingsPage.highlightPicked = false
        settingsPage.heldRow = null
        if (settingsPage.showingResults) {
            jumpAnim.stop()
            contentFlick.contentY = 0
            if (FallbackLauncher.ensureDiscovered !== undefined)
                FallbackLauncher.ensureDiscovered()
        }
    }

    // Esc: clear the search and show the page underneath, without touching history.
    function clearSearch() {
        jumpAnim.stop()
        settingsPage.searchQuery = ""
        settingsPage.showingResults = false
        settingsPage.searchHighlight = 0
    }

    function focusSearch() {
        if (sideRail.visible && sideRail.layoutMode === "wide")
            return sideRail.focusSearch()
        // Medium and narrow: the field sits in the scrolling column, so bring it into view.
        jumpAnim.stop()
        contentFlick.contentY = 0
        narrowSearchOpen = true
        Qt.callLater(function() {
            if (!settingsPage || settingsPage._destroying || !settingsPage.parent)
                return
            narrowSearchField.forceActiveFocus()
            narrowSearchField.selectAll()
        })
        return true
    }

    function moveSearchHighlight(delta) {
        var n = settingsPage.searchResult.total
        if (n <= 0)
            return
        settingsPage.heldRow = null
        settingsPage.highlightPicked = true
        settingsPage.searchHighlight = (settingsPage.searchHighlight + delta + n) % n
        var item = resultsView.itemForIndex(settingsPage.searchHighlight)
        if (item) {
            var p = item.mapToItem(centerColumn, 0, 0)
            var top = centerWrapper.y + p.y - Theme.settingsHeaderH - 8
            var bottom = centerWrapper.y + p.y + item.height + 8
            if (top < contentFlick.contentY) {
                jumpAnim.stop()
                contentFlick.contentY = Math.max(0, top)
            } else if (bottom > contentFlick.contentY + contentFlick.height) {
                jumpAnim.stop()
                contentFlick.contentY = Math.min(contentFlick.contentHeight - contentFlick.height, bottom - contentFlick.height)
            }
        }
    }

    function handleSearchKey(event) {
        if (event.key === Qt.Key_Tab && searching && !(event.modifiers & Qt.ShiftModifier)) {
            var row = resultsView.itemForIndex(searchHighlight)
            if (row) {
                row.focusEditor()
                event.accepted = true
            }
        } else if (event.key === Qt.Key_Down) {
            settingsPage.moveSearchHighlight(1)
            event.accepted = true
        } else if (event.key === Qt.Key_Up) {
            settingsPage.moveSearchHighlight(-1)
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            if (settingsPage.searching)
                settingsPage.activateResult(settingsPage.searchHighlight)
            event.accepted = true
        } else if (event.key === Qt.Key_Escape) {
            // First Esc clears, a second one leaves the field.
            if (settingsPage.searchQuery.length > 0)
                settingsPage.clearSearch()
            else
                settingsPage.forceActiveFocus()
            event.accepted = true
        }
    }

    // §5.4: jump to a result. Pushes the destination; the query stays on the entry we leave.
    property var _pendingJump: null
    property Item lastLandedRow: null
    function activateResult(index) {
        if (index < 0)
            return false
        var entry = (settingsPage.searchResult.flat || [])[index]
        return settingsPage.jumpToSearchEntry(entry)
    }

    function jumpToSearchEntry(entry) {
        if (!entry || !entry.page || entry.page.length === 0)
            return false
        var anchor = entry.kind === "shortcut" ? "" : SettingsIndex.anchorForId(entry.id)
        var entryPath = SettingsIndex.entryPath(entry)
        var route = entryPath + (anchor.length > 0 ? "#" + anchor : "")
        settingsPage.lastLandedRow = null
        settingsPage._pendingJump = entry
        // The entry we leave keeps the query, so Back shows these results again.
        settingsPage._jumpQuery = settingsPage.searchQuery
        settingsPage.showingResults = false
        settingsPage.navigateTo(route)
        settingsPage._jumpQuery = ""
        // Jump once the destination page has laid out (resetting settle state cleanly).
        if (settingsPage._pendingJump)
            settingsPage.scheduleSettle("", 0)
        return true
    }

    function allSearchableEntries() {
        var out = []
        for (var i = 0; i < SettingsIndex.entries.length; ++i) {
            var e = SettingsIndex.entries[i]
            if (e.kind !== "where" && String(e.page || "").length > 0)
                out.push(e)
        }
        var live = SettingsIndex.expandTemplates(settingsPage.searchContext())
        for (var j = 0; j < live.length; ++j) {
            if (String(live[j].page || "").length > 0)
                out.push(live[j])
        }
        return out
    }

    function landOnRow(row) {
        if (!row)
            return false
        settingsPage.lastLandedRow = row
        settingsPage.scrollToRow(row, true)
        if (row.flashHighlight !== undefined) {
            row.flashHighlight()
        } else {
            for (var p = row.parent; p; p = p.parent) {
                if (p.flashHighlight !== undefined) {
                    p.flashHighlight()
                    break
                }
            }
        }
        if (!(row.focusControl !== undefined && row.focusControl())) {
            if (row.activeFocusOnTab && row.enabled) {
                row.forceActiveFocus()
            } else {
                var inner = SettingsIndex.firstFocusable(row)
                if (inner)
                    inner.forceActiveFocus()
                else
                    row.forceActiveFocus()
            }
        }
        return true
    }

    function jumpToEntry(entry) {
        settingsPage._pendingJump = null
        var row = null
        if (entry.kind === "shortcut")
            row = settingsPage.shortcutRowFor(entry)
        else
            row = settingsPage.rowForId(entry.id)
        return settingsPage.landOnRow(row)
    }

    function shortcutRowFor(entry) {
        var rows = []
        settingsPage.collectShortcutRows(settingsPage.activePageItem(), rows)
        for (var i = 0; i < rows.length; ++i) {
            if (rows[i].title === entry.title && rows[i].visible) {
                var card = rows[i].parent
                while (card && card.groupTitle === undefined)
                    card = card.parent
                if (!card || String(card.groupTitle) === String(entry.card))
                    return rows[i]
            }
        }
        return null
    }

    // ---- Index parity helpers for the settings tests (§5.1) ----
    function indexCovers(rowId) {
        return SettingsIndex.entryById(rowId) !== null || SettingsIndex.templateForId(rowId) !== null
    }

    function indexTitleForId(rowId) {
        var e = SettingsIndex.entryById(rowId)
        return e ? String(e.title || "") : ""
    }

    function indexIdsForRoute(route) {
        var out = []
        var split = SettingsIndex.splitRoute(route)
        for (var i = 0; i < SettingsIndex.entries.length; ++i) {
            var e = SettingsIndex.entries[i]
            var entryRoute = e.id === "import" ? "general" : SettingsIndex.entryPath(e)
            if (entryRoute === split.path)
                out.push(e.id)
        }
        return out
    }

    function indexDuplicateIds() {
        var seen = {}
        var dup = []
        for (var i = 0; i < SettingsIndex.entries.length; ++i) {
            var id = SettingsIndex.entries[i].id
            if (seen[id])
                dup.push(id)
            seen[id] = true
        }
        return dup
    }

    function searchResultIds() {
        var flat = settingsPage.searchResult.flat || []
        var out = []
        for (var i = 0; i < flat.length; ++i)
            out.push(flat[i].id)
        return out
    }

    function collectShortcutRows(item, out) {
        if (!item)
            return
        if (String(item.objectName || "").indexOf("settingsShortcutRow_") === 0)
            out.push(item)
        var kids = item.children
        for (var i = 0; i < kids.length; ++i)
            settingsPage.collectShortcutRows(kids[i], out)
    }

    function refreshHistoryState() {
        var entries = []
        var idx = -1
        if (settingsPage.usesTabHistory) {
            entries = settingsPage.tabManager.settingsHistoryEntries(settingsPage.tabId)
            idx = settingsPage.tabManager.settingsHistoryIndex(settingsPage.tabId)
        } else {
            entries = settingsPage._localHistory
            idx = settingsPage._localIndex
        }
        settingsPage.historyIndex = idx
        settingsPage.historyCanGoBack = idx > 0
        settingsPage.historyCanGoForward = idx >= 0 && idx < entries.length - 1
        settingsPage.historyBackTitle = idx > 0 ? SettingsIndex.titleForRoute(entryRoute(entries[idx - 1])) : ""
        settingsPage.historyForwardTitle = (idx >= 0 && idx < entries.length - 1) ? SettingsIndex.titleForRoute(entryRoute(entries[idx + 1])) : ""
    }

    function entryRoute(entry) {
        if (!entry)
            return "general"
        var r = entry.route !== undefined ? String(entry.route) : SettingsIndex.normalizeRoute(entry.url)
        var hash = r.indexOf("#")
        return hash >= 0 ? r.slice(0, hash) : r
    }

    // Host-driven route change (URL changed, back/forward, deep link, session restore).
    function applyRoute(route, direction) {
        var target = SettingsIndex.normalizeRoute(route)
        var hash = target.indexOf("#")
        var nextPath = hash >= 0 ? target.slice(0, hash) : target
        var nextAnchor = hash >= 0 ? target.slice(hash + 1) : ""

        var dir = direction || ""
        if (settingsPage.usesTabHistory) {
            var idx = settingsPage.tabManager.settingsHistoryIndex(settingsPage.tabId)
            if (dir.length === 0 && settingsPage._lastHistoryIndex >= 0)
                dir = idx < settingsPage._lastHistoryIndex ? "back" : "forward"
            settingsPage._lastHistoryIndex = idx
        }

        var pathChanged = nextPath !== settingsPage.currentPath
        var wasSub = settingsPage.activeSub.length > 0
        if (settingsPage._initialized && (pathChanged || nextAnchor.length > 0))
            settingsPage.narrowListOpen = false
        settingsPage.currentPath = nextPath
        settingsPage.currentAnchor = nextAnchor
        settingsPage.refreshHistoryState()

        if (pathChanged && settingsPage._initialized) {
            var isSub = SettingsIndex.splitRoute(nextPath).sub.length > 0
            var shift = (isSub || wasSub) ? Motion.settingsSubpageShift : Motion.settingsHistoryShift
            if (dir === "back")
                settingsPage.startPageTransition(-shift, 0, Motion.settingsHistorySlide)
            else if (dir === "forward" || (dir === "push" && isSub))
                settingsPage.startPageTransition(shift, 0, Motion.settingsHistorySlide)
            else
                settingsPage.startPageTransition(0, 6, Motion.settingsPageIn)
        }

        var state = settingsPage.currentViewState()
        var restoreY = (state && state.scrollY !== undefined) ? Number(state.scrollY) : 0
        var restoreQuery = (state && state.query) ? String(state.query) : ""
        if (restoreQuery.length > 0) {
            settingsPage.searchQuery = restoreQuery
            settingsPage.showingResults = true
        } else {
            settingsPage.showingResults = false
        }
        jumpAnim.stop()
        contentFlick.contentY = 0
        settingsPage.scheduleSettle(nextAnchor, restoreY)
    }

    // Positioners lay a newly loaded page out at polish time, so scroll restores and anchor
    // jumps wait until the content height has stopped changing (a few 16 ms ticks at most).
    // Once a page has already settled at the current width and height, land via Qt.callLater
    // right after bindings flush instead of waiting two 16 ms timer ticks (RAV-477).
    property string _settleAnchor: ""
    property real _settleRestoreY: -1
    property var _settleAction: null
    property int _settleTicks: 0
    property real _settleLastH: -1
    property bool _settleImmediatePending: false
    property bool _destroying: false

    function isActivePageSettledForWidth() {
        if (settingsPage.showingResults || settingsPage.showingNarrowList)
            return false
        var loader = settingsPage.activePageLoader()
        var pageItem = loader ? loader.item : null
        return loader !== null && pageItem !== null
            && pageHostItem.width > 0
            && Math.abs(loader.settledWidth - pageHostItem.width) < 0.5
            && loader.settledHeight > 0
    }

    function isActivePageSettled() {
        if (!settingsPage.isActivePageSettledForWidth())
            return false
        var loader = settingsPage.activePageLoader()
        var pageItem = loader ? loader.item : null
        // Allow up to 8 px for pre-polish RowLayout rounding when a cached Loader
        // flips visible again; any real row/banner/density change shifts height by >= 44 px.
        return pageItem !== null
            && pageItem.implicitHeight > 0
            && Math.abs(loader.settledHeight - pageItem.implicitHeight) <= 8
    }

    function markActivePageSettled() {
        if (settingsPage.showingResults || settingsPage.showingNarrowList || !pageColumn.visible)
            return
        var loader = settingsPage.activePageLoader()
        var pageItem = loader ? loader.item : null
        if (loader && loader.visible && pageItem && pageHostItem.width > 0 && pageItem.implicitHeight > 0) {
            loader.settledWidth = pageHostItem.width
            loader.settledHeight = pageItem.implicitHeight
        }
    }

    function finishSettle(recordSettled) {
        settleTimer.stop()
        settingsPage._settleImmediatePending = false
        if (recordSettled)
            settingsPage.markActivePageSettled()
        var anchor = settingsPage._settleAnchor
        var restoreY = settingsPage._settleRestoreY
        var action = settingsPage._settleAction
        settingsPage._settleAnchor = ""
        settingsPage._settleRestoreY = -1
        settingsPage._settleAction = null
        if (action) {
            action()
        } else if (settingsPage._pendingJump && !settingsPage.showingResults) {
            settingsPage.jumpToEntry(settingsPage._pendingJump)
        } else if (anchor.length > 0 && settingsPage.currentAnchor === anchor && !settingsPage.showingResults) {
            settingsPage.jumpToAnchor(anchor)
        } else if (restoreY > 0) {
            if (settingsPage.searching && JSON.stringify(settingsPage.searchResult.flat) === settingsPage._leftResults)
                settingsPage.heldRoom = settingsPage._leftRoom
            jumpAnim.stop()
            contentFlick.contentY = Math.max(0, Math.min(restoreY, contentFlick.contentHeight - contentFlick.height))
        }
    }

    function _runImmediateSettle() {
        if (!settingsPage || settingsPage._destroying || !settingsPage._settleImmediatePending || !settingsPage.parent)
            return
        settingsPage._settleImmediatePending = false
        var pageItem = settingsPage.activePageItem()
        if (pageItem && pageItem.forceLayout !== undefined && typeof pageItem.forceLayout === "function")
            pageItem.forceLayout()
        pageColumn.forceLayout()
        centerColumn.forceLayout()
        if (settingsPage.isActivePageSettled()) {
            settingsPage.finishSettle(false)
        } else {
            settingsPage._settleTicks = 0
            settingsPage._settleLastH = -1
            settleTimer.restart()
        }
    }

    function scheduleSettle(anchor, restoreY, action) {
        if (settingsPage._destroying)
            return
        settingsPage._settleAnchor = anchor || ""
        settingsPage._settleRestoreY = restoreY > 0 ? restoreY : -1
        settingsPage._settleAction = action || null
        settingsPage._settleTicks = 0
        settingsPage._settleLastH = -1
        settingsPage._settleImmediatePending = false
        var hasWork = settingsPage._settleAnchor.length > 0 || settingsPage._settleRestoreY >= 0
            || settingsPage._settleAction || settingsPage._pendingJump
        if (!hasWork) {
            // Plain page visit: still record settled dimensions once layout stabilizes
            // so a subsequent jump or Back to this page can land without waiting.
            if (settingsPage.isActivePageSettled() || settingsPage.showingResults || settingsPage.showingNarrowList)
                settleTimer.stop()
            else
                settleTimer.restart()
            return
        }
        if (settingsPage.isActivePageSettledForWidth()) {
            settleTimer.stop()
            settingsPage._settleImmediatePending = true
            Qt.callLater(settingsPage._runImmediateSettle)
            return
        }
        settleTimer.restart()
    }

    function settleTick() {
        if (settingsPage._destroying || !settingsPage.parent) {
            settleTimer.stop()
            return
        }
        var pageItem = settingsPage.activePageItem()
        pageColumn.forceLayout()
        centerColumn.forceLayout()
        settingsPage._settleTicks += 1
        if (!pageItem && settingsPage._settleTicks < 12)
            return
        var h = contentFlick.contentHeight
        var stable = Math.abs(h - settingsPage._settleLastH) < 0.5
        settingsPage._settleLastH = h
        if (!stable && settingsPage._settleTicks < 12)
            return
        settingsPage.finishSettle(true)
    }

    Timer {
        id: settleTimer
        interval: 16
        repeat: true
        onTriggered: settingsPage.settleTick()
    }

    function startPageTransition(fromX, fromY, duration) {
        if (Motion.scale <= 0 || duration <= 0) {
            settingsPage.pageTransitionX = 0
            settingsPage.pageTransitionY = 0
            settingsPage.pageTransitionOpacity = 1.0
            return
        }
        pageTransitionAnim.stop()
        transitionX.from = fromX
        transitionX.duration = duration
        transitionY.from = fromY
        transitionY.duration = duration
        transitionOpacity.duration = duration
        settingsPage.pageTransitionX = fromX
        settingsPage.pageTransitionY = fromY
        settingsPage.pageTransitionOpacity = 0.0
        pageTransitionAnim.start()
    }

    // ---- Rows & anchors ----

    function findRows(item, out) {
        if (!item)
            return
        var name = item.objectName ? String(item.objectName) : ""
        if (name.indexOf("settingsRow_") === 0 || name.indexOf("settingsControl_") === 0 || name.indexOf("settingsCard_") === 0)
            out.push(item)
        var kids = item.children
        for (var i = 0; i < kids.length; ++i)
            settingsPage.findRows(kids[i], out)
    }

    function activePageLoader() {
        for (var i = 0; i < pageRepeater.count; ++i) {
            var loader = pageRepeater.itemAt(i)
            if (loader && loader.routePath === settingsPage.currentPath)
                return loader
        }
        return null
    }

    function activePageItem() {
        var loader = settingsPage.activePageLoader()
        return loader ? loader.item : null
    }

    function isSettingsTargetItem(item) {
        if (!item)
            return false
        var name = item.objectName ? String(item.objectName) : ""
        return name.indexOf("settingsRow_") === 0 || name.indexOf("settingsControl_") === 0 || name.indexOf("settingsCard_") === 0
    }

    function isInteractiveTarget(item) {
        return Boolean(item && item.enabled !== false && item.rowEnabled !== false)
    }

    function lastVisibleSettingsTarget(node, requireEnabled) {
        if (!node || !node.visible || node.height <= 0)
            return null
        var name = node.objectName ? String(node.objectName) : ""
        // Never descend inside a SettingsRow into its inner settingsControl_*.
        if (name.indexOf("settingsRow_") === 0)
            return (!requireEnabled || settingsPage.isInteractiveTarget(node)) ? node : null
        var kids = node.children
        if (kids) {
            for (var i = kids.length - 1; i >= 0; --i) {
                var found = settingsPage.lastVisibleSettingsTarget(kids[i], requireEnabled)
                if (found)
                    return found
            }
        }
        if (settingsPage.isSettingsTargetItem(node) && (!requireEnabled || settingsPage.isInteractiveTarget(node)))
            return node
        return null
    }

    function findFallbackPass(item, root, requireEnabled) {
        for (var cur = item; cur && cur !== root; cur = cur.parent) {
            if (cur !== item && cur.visible && cur.height > 0 && settingsPage.isSettingsTargetItem(cur)
                    && (!requireEnabled || settingsPage.isInteractiveTarget(cur))) {
                return cur
            }
            var p = cur.parent
            if (p && p.children) {
                var kids = p.children
                var curIdx = -1
                for (var i = 0; i < kids.length; ++i) {
                    if (kids[i] === cur) {
                        curIdx = i
                        break
                    }
                }
                for (var b = curIdx - 1; b >= 0; --b) {
                    var found = settingsPage.lastVisibleSettingsTarget(kids[b], requireEnabled)
                    if (found)
                        return found
                }
            }
        }
        var sp = item.parent
        if (sp && sp.children) {
            var skids = sp.children
            var selfIdx = -1
            for (var s = 0; s < skids.length; ++s) {
                if (skids[s] === item) {
                    selfIdx = s
                    break
                }
            }
            for (var f = selfIdx + 1; f < skids.length; ++f) {
                var fwd = settingsPage.lastVisibleSettingsTarget(skids[f], requireEnabled)
                if (fwd)
                    return fwd
            }
        }
        return null
    }

    function nearestVisibleFallback(item) {
        if (!item)
            return null
        var root = settingsPage.activePageItem()
        return settingsPage.findFallbackPass(item, root, true)
            || settingsPage.findFallbackPass(item, root, false)
    }

    function _findRowBySuffix(matchSuffix) {
        var root = settingsPage.activePageItem()
        var rows = []
        settingsPage.findRows(root, rows)
        var prefixes = ["settingsRow_", "settingsControl_", "settingsCard_"]
        for (var p = 0; p < prefixes.length; ++p) {
            for (var i = 0; i < rows.length; ++i) {
                var name = String(rows[i].objectName)
                if (name.indexOf(prefixes[p]) === 0 && rows[i].visible && rows[i].height > 0
                        && matchSuffix(name.slice(prefixes[p].length)))
                    return rows[i]
            }
        }
        // Conditional hidden child rows (e.g. Website address when Start page is selected,
        // or Space access when Automation is off): land on the nearest visible controlling row.
        for (var p2 = 0; p2 < prefixes.length; ++p2) {
            for (var i2 = 0; i2 < rows.length; ++i2) {
                var name2 = String(rows[i2].objectName)
                if (name2.indexOf(prefixes[p2]) === 0
                        && matchSuffix(name2.slice(prefixes[p2].length))) {
                    var fallback = settingsPage.nearestVisibleFallback(rows[i2])
                    if (fallback)
                        return fallback
                }
            }
        }
        return null
    }

    // Row for a search-index id ("theme_glass_opacity") on the active page, or null.
    function rowForId(rowId) {
        return _findRowBySuffix(function(suffix) { return suffix === rowId })
    }

    function rowForAnchor(anchor) {
        return _findRowBySuffix(function(suffix) { return SettingsIndex.anchorForId(suffix) === anchor })
    }

    // Scroll so `row` sits just under the header; returns the target contentY.
    function scrollToRow(row, animate) {
        if (!row)
            return -1
        jumpAnim.stop()
        var p = row.mapToItem(centerColumn, 0, 0)
        var rowTop = centerWrapper.y + p.y
        var visibleTop = contentFlick.contentY + Theme.settingsHeaderH
        var visibleBottom = contentFlick.contentY + contentFlick.height
        if (rowTop >= visibleTop && rowTop + row.height <= visibleBottom)
            return contentFlick.contentY
        var paneMid = Theme.settingsHeaderH + (contentFlick.height - Theme.settingsHeaderH) / 2
        var target = rowTop + row.height / 2 - paneMid
        target = Math.max(0, Math.min(target, contentFlick.contentHeight - contentFlick.height))
        if (animate && Motion.scale > 0 && Math.abs(target - contentFlick.contentY) > 1) {
            jumpAnim.from = contentFlick.contentY
            jumpAnim.to = target
            jumpAnim.start()
        } else {
            contentFlick.contentY = target
        }
        return target
    }

    // Deep-link / search jump. Unknown anchors silently leave the page at the top.
    function jumpToAnchor(anchor) {
        var row = settingsPage.rowForAnchor(String(anchor || ""))
        return settingsPage.landOnRow(row)
    }

    onSectionChanged: {
        if (!settingsPage._initialized)
            return
        var target = SettingsIndex.normalizeRoute(settingsPage.section)
        var current = settingsPage.currentPath + (settingsPage.currentAnchor.length > 0 ? "#" + settingsPage.currentAnchor : "")
        // The Mini Ravel host echoes our own navigation back through `section`.
        if (!settingsPage.usesTabHistory && target === current)
            return
        settingsPage.applyRoute(target, "")
    }

    Component.onCompleted: {
        var initial = SettingsIndex.normalizeRoute(settingsPage.section)
        if (!settingsPage.usesTabHistory) {
            settingsPage._localHistory = [{ route: initial, scrollY: 0, query: "" }]
            settingsPage._localIndex = 0
        }
        settingsPage.applyRoute(initial, "")
        settingsPage.narrowListOpen = initial === "general" && settingsPage.historyLength() <= 1
        settingsPage._initialized = true
        settingsPage.reportLocalBack()
    }

    onTabIdChanged: settingsPage.reportLocalBack()

    Component.onDestruction: {
        settingsPage._destroying = true
        settingsPage._settleImmediatePending = false
        settingsPage._pendingJump = null
        settingsPage._settleAnchor = ""
        settingsPage._settleRestoreY = -1
        settingsPage._settleAction = null
        settleTimer.stop()
        jumpAnim.stop()
        pageTransitionAnim.stop()
        if (settingsPage.tabManager && settingsPage._reportedLocalBackTabId >= 0)
            settingsPage.tabManager.setSettingsLocalBack(settingsPage._reportedLocalBackTabId, false)
    }

    Connections {
        target: settingsPage.Window.window
        ignoreUnknownSignals: true
        function onSettingsSearchFocusRequested(requestedTabId) {
            if (requestedTabId === settingsPage.tabId && settingsPage.hostMode === "tab")
                settingsPage.focusSearch()
        }
    }

    Instantiator {
        id: spaceList
        model: WorkspacesModel { tabManager: settingsPage.tabManager }
        delegate: QtObject {
            required property string workspaceId
            required property string name
        }
    }

    Connections {
        target: settingsPage.tabManager
        enabled: settingsPage.usesTabHistory
        ignoreUnknownSignals: true
        function onSettingsHistoryAboutToMove(movingTabId) {
            if (movingTabId === settingsPage.tabId)
                settingsPage.tabManager.settingsSaveViewState(settingsPage.tabId, contentFlick.contentY, settingsPage.currentQuery())
        }
        // Sidebar Back and Alt+Left on this tab while Back stays on the page (search, page list).
        function onSettingsBackRequested(requestedTabId) {
            if (requestedTabId === settingsPage.tabId)
                settingsPage.goBack()
        }
    }

    radius: cornerRadius
    color: Theme.settingsPageBg
    clip: true
    focus: true

    // Mouse back/forward buttons (only while the Settings page is under the pointer).
    TapHandler {
        acceptedButtons: Qt.BackButton | Qt.ForwardButton
        onTapped: function(eventPoint, button) {
            if (button === Qt.BackButton)
                settingsPage.goBack()
            else if (button === Qt.ForwardButton)
                settingsPage.goForward()
        }
    }

    // Mini Ravel has no TabManager tab, so Alt+Left/Right is handled here.
    Keys.onPressed: function(event) {
        if (((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_F)
                || (event.key === Qt.Key_Slash && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier)))) {
            settingsPage.focusSearch()
            event.accepted = true
            return
        }
        if (event.key === Qt.Key_Escape && settingsPage.searching) {
            settingsPage.clearSearch()
            event.accepted = true
            return
        }
        if (settingsPage.usesTabHistory)
            return
        if ((event.modifiers & Qt.AltModifier) && event.key === Qt.Key_Left) {
            settingsPage.goBack()
            event.accepted = true
        } else if ((event.modifiers & Qt.AltModifier) && event.key === Qt.Key_Right) {
            settingsPage.goForward()
            event.accepted = true
        }
    }

    Timer {
        id: copiedTomlTimer
        interval: 1500
        repeat: false
        onTriggered: settingsPage.copiedTomlFeedback = false
    }

    ParallelAnimation {
        id: pageTransitionAnim
        NumberAnimation {
            id: transitionX
            target: settingsPage
            property: "pageTransitionX"
            to: 0
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            id: transitionY
            target: settingsPage
            property: "pageTransitionY"
            to: 0
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            id: transitionOpacity
            target: settingsPage
            property: "pageTransitionOpacity"
            from: 0.0
            to: 1.0
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    NumberAnimation {
        id: jumpAnim
        target: contentFlick
        property: "contentY"
        duration: Motion.settingsJumpScroll
        easing.type: Easing.InOutCubic
    }

    // ---- Page components (route table, §9 step 1) ----
    // To add a page: one entry in SettingsIndex.js `pages`, one slug in SettingsRoutes.h and one
    // Component here. Pages load on first visit and stay loaded.
    readonly property var pageComponents: ({
        "general": generalPage,
        "general/import": importPage,
        "appearance": appearancePage,
        "tabs": tabsPage,
        "performance": performancePage,
        "passwords": passwordsPage,
        "privacy": privacyPage,
        "boosts": boostsPage,
        "media": mediaPage,
        "fallback": fallbackPage,
        "shortcuts": shortcutsPage,
        "automation": automationPage,
        "rules": rulesPage,
        "about": aboutPage,
        "about/licenses": licensesPage
    })
    readonly property var routePaths: Object.keys(pageComponents)

    Component {
        id: generalPage
        SettingsGeneral {
            objectName: "settingsCategory_general"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
            pageHost: settingsPage
        }
    }
    Component {
        id: importPage
        SettingsImport {
            objectName: "settingsCategory_import"
            stacked: settingsPage.isNarrow
            controlsEnabled: true
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: appearancePage
        SettingsAppearance {
            objectName: "settingsCategory_appearance"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: tabsPage
        SettingsTabs {
            objectName: "settingsCategory_tabs"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            pageHost: settingsPage
        }
    }
    Component {
        id: performancePage
        SettingsPerformance {
            objectName: "settingsCategory_performance"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: rulesPage
        SettingsRules {
            objectName: "settingsCategory_rules"
            stacked: settingsPage.isNarrow
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: passwordsPage
        SettingsPasswords {
            objectName: "settingsCategory_passwords"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: privacyPage
        SettingsPrivacy {
            objectName: "settingsCategory_privacy"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: boostsPage
        SettingsBoosts {
            objectName: "settingsCategory_boosts"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: mediaPage
        SettingsMedia {
            objectName: "settingsCategory_media"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: fallbackPage
        SettingsFallback {
            objectName: "settingsCategory_fallback"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: shortcutsPage
        SettingsShortcuts {
            objectName: "settingsCategory_shortcuts"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: automationPage
        SettingsAutomation {
            objectName: "settingsCategory_automation"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: aboutPage
        SettingsAbout {
            objectName: "settingsCategory_about"
            stacked: settingsPage.isNarrow
            tabManager: settingsPage.tabManager
            pageHost: settingsPage
            sourceTabId: settingsPage.tabId
        }
    }
    Component {
        id: licensesPage
        SettingsLicenses {
            objectName: "settingsCategory_licenses"
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        SettingsRail {
            id: sideRail
            objectName: "settingsRail"
            visible: !settingsPage.isNarrow
            Layout.preferredWidth: visible ? implicitWidth : 0
            Layout.fillHeight: true
            layoutMode: settingsPage.layoutMode === "medium" ? "medium" : "wide"
            currentPage: settingsPage.activePage
            searchText: settingsPage.searchQuery
            searching: settingsPage.searching
            searchCounts: settingsPage.searchResult.counts
            searchHasNoResults: settingsPage.searching && settingsPage.searchResult.total === 0
            onPageSelected: function(slug) {
                // Clicking a page while searching clears the search and opens it (§5.3).
                var wasSearching = settingsPage.searching
                settingsPage.clearSearch()
                if (!settingsPage.navigateTo(slug) && wasSearching) {
                    jumpAnim.stop()
                    contentFlick.contentY = 0
                }
            }
            onSearchTextEdited: function(text) { settingsPage.setSearchText(text) }
            onSearchKeyPressed: function(event) { settingsPage.handleSearchKey(event) }
            onSearchButtonClicked: settingsPage.focusSearch()
        }

        Item {
            id: contentPane
            objectName: "settingsContentPane"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            readonly property real columnWidth: Math.min(Theme.settingsContentMaxW, Math.max(0, width - 2 * settingsPage.pagePadX))
            readonly property real columnX: Math.round((width - columnWidth) * 0.5)

            Flickable {
                id: contentFlick
                objectName: "settingsContentFlickable"
                anchors.fill: parent
                contentWidth: width
                readonly property real ownHeight: centerWrapper.y + centerColumn.implicitHeight + 40
                contentHeight: ownHeight + settingsPage.heldRoom
                boundsBehavior: Flickable.StopAtBounds
                clip: true
                onOwnHeightChanged: settingsPage.keepHeldRow()
                onWidthChanged: layoutTimer.restart()
                onHeightChanged: {
                    layoutTimer.restart()
                    settingsPage.keepHeldRow()
                }
                onContentYChanged: if (!settingsPage.heldRow) settingsPage.keepHeldRow()
                onMovementStarted: {
                    jumpAnim.stop()
                    settingsPage.heldRow = null
                }
                onMovementEnded: settingsPage.keepHeldRow()

                HoverHandler {
                    id: flickHover
                }

                ScrollBar.vertical: ScrollBar {
                    id: vScroll
                    objectName: "settingsVerticalScrollBar"
                    readonly property bool needsScroll: contentFlick.contentHeight > contentFlick.height + 1
                    onPressedChanged: {
                        if (pressed)
                            jumpAnim.stop()
                        settingsPage.heldRow = null
                    }
                    anchors.right: parent.right
                    anchors.rightMargin: 3
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    topPadding: Theme.settingsHeaderH + 4
                    bottomPadding: Math.max(6, settingsPage.cornerRadius)
                    width: 6
                    policy: ScrollBar.AsNeeded
                    visible: needsScroll
                    opacity: (needsScroll && (flickHover.hovered || active)) ? 0.85 : 0.0
                    Behavior on opacity {
                        OpacityAnimator { duration: Motion.fast }
                    }
                    contentItem: Rectangle {
                        implicitWidth: 6
                        radius: 3
                        color: Theme.inkA(0.28)
                    }
                    background: Item {}
                }

                Item {
                    id: centerWrapper
                    width: contentPane.columnWidth
                    x: contentPane.columnX
                    y: Theme.settingsHeaderH + 8
                    height: centerColumn.implicitHeight

                    Column {
                        id: centerColumn
                        width: parent.width
                        spacing: 16

                        // ---- Global state banners (§1.3: on every page) ----
                        SettingsBanner {
                            id: invalidConfigBanner
                            objectName: "settingsInvalidConfigBanner"
                            visible: !RavelConfig.configEditable
                            width: parent.width
                            variant: "danger"
                            text: qsTr("config.toml has a problem: %1. Fix it to save changes here.")
                                .arg(RavelConfig.lastConfigError)
                            actionLabel: qsTr("Open config.toml")
                            onActionClicked: RavelConfig.openConfigFile()
                        }

                        SettingsBanner {
                            id: unknownConfigBanner
                            objectName: "settingsUnknownConfigBanner"
                            visible: RavelConfig.configEditable && RavelConfig.configWarnings.length > 0
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Ignoring settings this version of Ravel doesn't know: %1. They may come from a newer Ravel; everything else still works.")
                                .arg(RavelConfig.configWarnings.join(", "))
                        }

                        SettingsBanner {
                            id: readOnlyBanner
                            objectName: "settingsReadOnlyBanner"
                            visible: RavelConfig.configEditable
                                && RavelConfig.saveState === "session-only"
                                && RavelConfig.readOnlyConfig
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Your config.toml is read-only (managed by another tool). Changes last until you quit.")
                            actionLabel: settingsPage.copiedTomlFeedback ? qsTr("Copied ✓") : qsTr("Copy as TOML")
                            onActionClicked: {
                                var snippet = RavelConfig.pendingTomlSnippet()
                                if (settingsPage.tabManager && settingsPage.tabManager.copyTextToClipboard(snippet)) {
                                    settingsPage.copiedTomlFeedback = true
                                    copiedTomlTimer.restart()
                                }
                            }
                        }

                        SettingsBanner {
                            id: persistenceOffBanner
                            objectName: "settingsPersistenceOffBanner"
                            visible: RavelConfig.configEditable
                                && RavelConfig.saveState === "session-only"
                                && !RavelConfig.readOnlyConfig
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Saving is off for this session.")
                        }

                        SettingsBanner {
                            id: invalidThemeBanner
                            objectName: "settingsInvalidThemeBanner"
                            visible: RavelConfig.lastThemeError.length > 0
                            width: parent.width
                            variant: "danger"
                            text: qsTr("theme.toml has a problem: %1. Using your last good theme.")
                                .arg(RavelConfig.lastThemeError)
                            actionLabel: RavelConfig.themeFilePath.length > 0 ? qsTr("Open theme file") : ""
                            onActionClicked: RavelConfig.openThemeFile()
                        }

                        // Narrow / medium: search field above the content (the wide rail has its own).
                        Rectangle {
                            id: narrowSearchBox
                            objectName: "settingsNarrowSearch"
                            visible: settingsPage.layoutMode !== "wide"
                                && (settingsPage.showingNarrowList || settingsPage.narrowSearchOpen || settingsPage.searchQuery.length > 0)
                            width: parent.width
                            height: Theme.settingsSearchH
                            radius: height / 2
                            color: narrowSearchField.activeFocus ? Theme.inkA(0.09) : Theme.settingsSearchFill
                            border.width: 1
                            border.color: narrowSearchField.activeFocus ? Theme.withA(Theme.workspaceAccent, 0.55) : Theme.settingsEdge

                            WonderIcon {
                                id: narrowSearchGlyph
                                x: 10
                                anchors.verticalCenter: parent.verticalCenter
                                name: "search"
                                opticalSize: 14
                                color: Theme.textTertiary
                            }

                            TextInput {
                                id: narrowSearchField
                                objectName: "settingsNarrowSearchField"
                                anchors.left: narrowSearchGlyph.right
                                anchors.leftMargin: 6
                                anchors.right: parent.right
                                anchors.rightMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                text: settingsPage.searchQuery
                                clip: true
                                color: Theme.textPrimary
                                selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody
                                selectByMouse: true
                                onTextEdited: settingsPage.setSearchText(text)
                                Keys.onPressed: function(event) { settingsPage.handleSearchKey(event) }
                                onActiveFocusChanged: if (!activeFocus && text.length === 0) settingsPage.narrowSearchOpen = false

                                Text {
                                    anchors.fill: parent
                                    verticalAlignment: Text.AlignVCenter
                                    visible: narrowSearchField.text.length === 0
                                    text: qsTr("Search Settings\u2026")
                                    color: Theme.textTertiary
                                    font: narrowSearchField.font
                                    elide: Text.ElideRight
                                }
                            }
                        }

                        // ---- Narrow (< 600 px): the page list, phone-settings style (§8) ----
                        Column {
                            id: narrowList
                            objectName: "settingsNarrowList"
                            visible: settingsPage.showingNarrowList
                            width: parent.width
                            spacing: Theme.settingsGroupGap
                            opacity: settingsPage.pageTransitionOpacity
                            transform: Translate { x: settingsPage.pageTransitionX }

                            Repeater {
                                model: settingsPage.isNarrow ? SettingsIndex.groups : []

                                delegate: SettingsCard {
                                    id: listGroup
                                    required property var modelData
                                    readonly property var groupPages: SettingsIndex.pages.filter(function(pg) { return pg.group === listGroup.modelData.id })
                                    objectName: "settingsListGroup_" + modelData.id
                                    visible: groupPages.length > 0
                                    groupTitle: modelData.title

                                    Repeater {
                                        model: listGroup.groupPages

                                        delegate: Item {
                                            id: listItem
                                            required property var modelData
                                            required property int index
                                            objectName: "settingsListItem_" + modelData.slug
                                            width: parent ? parent.width : 0
                                            height: Theme.settingsRowMinH
                                            activeFocusOnTab: true

                                            Keys.onSpacePressed: settingsPage.pickFromList(listItem.modelData.slug)
                                            Keys.onReturnPressed: settingsPage.pickFromList(listItem.modelData.slug)

                                            Rectangle {
                                                visible: listItem.index > 0
                                                anchors.top: parent.top
                                                anchors.left: parent.left
                                                anchors.right: parent.right
                                                anchors.leftMargin: 1
                                                anchors.rightMargin: 1
                                                height: 1
                                                color: Theme.settingsRowDivider
                                            }

                                            Rectangle {
                                                readonly property real r: Math.max(0, Theme.settingsCardRadius - 1)
                                                anchors.fill: parent
                                                anchors.margins: 1
                                                topLeftRadius: listItem.index === 0 ? r : 0
                                                topRightRadius: listItem.index === 0 ? r : 0
                                                bottomLeftRadius: listItem.index === listGroup.groupPages.length - 1 ? r : 0
                                                bottomRightRadius: listItem.index === listGroup.groupPages.length - 1 ? r : 0
                                                color: listMouse.pressed ? Theme.settingsRowPress
                                                    : (listMouse.containsMouse ? Theme.settingsRowHover : "transparent")
                                                border.width: listItem.activeFocus ? 2 : 0
                                                border.color: Theme.focusRing
                                            }

                                            Rectangle {
                                                id: listTile
                                                x: Theme.settingsRowPadX
                                                anchors.verticalCenter: parent.verticalCenter
                                                width: Theme.settingsTile
                                                height: Theme.settingsTile
                                                radius: Theme.settingsTileRadius
                                                color: Theme.settingsTileFill
                                                border.width: 1
                                                border.color: Theme.settingsTileRim

                                                WonderIcon {
                                                    anchors.centerIn: parent
                                                    name: listItem.modelData.glyph
                                                    opticalSize: Theme.settingsTileGlyphSize
                                                    color: Theme.settingsTileGlyph
                                                }
                                            }

                                            Text {
                                                anchors.left: listTile.right
                                                anchors.leftMargin: 10
                                                anchors.right: listChevron.left
                                                anchors.rightMargin: 8
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: listItem.modelData.title
                                                textFormat: Text.PlainText
                                                color: Theme.textPrimary
                                                font.family: Theme.fontFamily
                                                font.pixelSize: Theme.fontBody
                                                font.weight: Theme.fontWeightRegular
                                                font.hintingPreference: Font.PreferNoHinting
                                                elide: Text.ElideRight
                                            }

                                            WonderIcon {
                                                id: listChevron
                                                anchors.right: parent.right
                                                anchors.rightMargin: Theme.settingsRowPadX
                                                anchors.verticalCenter: parent.verticalCenter
                                                name: "chevron-right"
                                                opticalSize: 14
                                                color: Theme.textTertiary
                                            }

                                            MouseArea {
                                                id: listMouse
                                                anchors.fill: parent
                                                hoverEnabled: true
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: settingsPage.pickFromList(listItem.modelData.slug)
                                            }
                                        }
                                    }
                                }
                            }

                            // config.toml button under the list (the rail footer in wide/medium).
                            Rectangle {
                                id: listFooter
                                objectName: "settingsNarrowListFooter"
                                width: parent.width
                                height: Theme.settingsControlH + 6
                                radius: Theme.settingsControlRadius
                                color: listFooterMouse.containsMouse ? Theme.settingsControlFillHover : Theme.settingsControlFill
                                border.width: 1
                                border.color: Theme.settingsControlRim

                                Row {
                                    anchors.centerIn: parent
                                    spacing: 6

                                    WonderIcon {
                                        anchors.verticalCenter: parent.verticalCenter
                                        name: "file-code"
                                        opticalSize: 14
                                        color: Theme.textSecondary
                                    }

                                    Text {
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: qsTr("Open config.toml")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.weight: Theme.fontWeightMedium
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                }

                                MouseArea {
                                    id: listFooterMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: RavelConfig.openConfigFile()
                                }
                            }
                        }

                        SettingsSearchResults {
                            id: resultsView
                            pageHost: settingsPage
                            objectName: "settingsSearchResults"
                            visible: settingsPage.searching
                            width: parent.width
                            result: settingsPage.searchResult
                            query: settingsPage.searchQuery
                            highlightIndex: settingsPage.searchHighlight
                            tabManager: settingsPage.tabManager
                            sourceTabId: settingsPage.tabId
                            onRowHeightChanged: settingsPage.holdForNewHeight()
                            onActivated: function(index) { settingsPage.activateResult(index) }
                            onHovered: function(index) {
                                if (index < 0)
                                    return
                                settingsPage.searchHighlight = index
                                settingsPage.highlightPicked = true
                            }
                            onFocused: function(index) {
                                settingsPage.searchHighlight = index
                                settingsPage.moveSearchHighlight(0)
                            }
                        }

                        // ---- Page content (with its intro line, Q3) ----
                        Column {
                            id: pageColumn
                            visible: !settingsPage.searching && !settingsPage.showingNarrowList
                            width: parent.width
                            spacing: 14
                            opacity: settingsPage.pageTransitionOpacity
                            transform: Translate {
                                x: settingsPage.pageTransitionX
                                y: settingsPage.pageTransitionY
                            }

                            Text {
                                objectName: "settingsPageIntro"
                                visible: settingsPage.pageIntro.length > 0
                                x: 14
                                width: parent.width - 28
                                text: settingsPage.pageIntro
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall + 1
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.WordWrap
                                maximumLineCount: 2
                                elide: Text.ElideRight
                            }

                            Item {
                                id: pageHostItem
                                objectName: "settingsPageHost"
                                width: parent.width
                                implicitHeight: {
                                    for (var i = 0; i < pageRepeater.count; ++i) {
                                        var loader = pageRepeater.itemAt(i)
                                        if (loader && loader.routePath === settingsPage.currentPath && loader.item)
                                            return loader.item.implicitHeight
                                    }
                                    return 0
                                }
                                height: implicitHeight

                                Repeater {
                                    id: pageRepeater
                                    model: settingsPage.routePaths

                                    delegate: Loader {
                                        id: pageLoader
                                        required property string modelData
                                        readonly property string routePath: modelData
                                        readonly property bool current: settingsPage.currentPath === routePath
                                        property bool visited: false
                                        property real settledWidth: -1
                                        property real settledHeight: -1
                                        objectName: "settingsPageLoader_" + routePath.replace("/", "_")
                                        width: pageHostItem.width
                                        active: visited || current
                                        visible: current
                                        sourceComponent: settingsPage.pageComponents[routePath]
                                        onCurrentChanged: if (current) visited = true
                                        Component.onCompleted: if (current) visited = true
                                    }
                                }
                            }
                        }
                    }
                }
            }

            SettingsHeader {
                id: header
                objectName: "settingsHeader"
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                z: 2
                tabManager: settingsPage.tabManager
                hostMode: settingsPage.hostMode
                contentX: contentPane.columnX
                contentWidth: contentPane.columnWidth
                title: settingsPage.showingNarrowList ? qsTr("Settings") : settingsPage.pageTitle
                parentTitle: settingsPage.showingNarrowList ? "" : settingsPage.parentTitle
                resultsTitle: settingsPage.resultsTitle
                canGoBack: settingsPage.historyCanGoBack || settingsPage.searching
                    || (settingsPage.isNarrow && !settingsPage.narrowListOpen)
                canGoForward: settingsPage.historyCanGoForward
                backTitle: settingsPage.searching ? settingsPage.pageTitle
                    : ((settingsPage.isNarrow && !settingsPage.narrowListOpen
                        && (settingsPage._listReturnIndex === settingsPage.historyIndex || !settingsPage.historyCanGoBack))
                        ? qsTr("Settings") : settingsPage.historyBackTitle)
                forwardTitle: settingsPage.historyForwardTitle
                scrolled: contentFlick.contentY > 0.5
                onBackClicked: settingsPage.goBack()
                onForwardClicked: settingsPage.goForward()
                onParentClicked: settingsPage.navigateTo(settingsPage.activePage)
                onMoveToPeekRequested: settingsPage.moveToPeekRequested(settingsPage.tabId)
            }
        }
    }
}
