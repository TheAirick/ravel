import QtQuick
import Qt.labs.qmlmodels
import Ravel.Shell
import "SleepMenu.js" as SleepMenu
import "SplitWords.js" as SplitWords

// Unified scrolling sidebar list (Pinned -> Divider -> Today -> New Tab, §2.2, §2.6–§2.9, §3.5, §4.1, §4.4, §5.3, RAV-32).
// Holds the single clipping ListView, whole-folder hover/drag halo, zero-lag gliding hover pill,
// live folder drag displacement, and shared unclipped PopoverCard context menus.
Item {
    id: sidebarList

    property var tabManager: null
    property var sharing: null
    property string workspaceId: ""
    property bool organizerMode: false
    property bool modelPaused: false
    property alias tabFilter: listModel.tabFilter
    property bool deferWorkspaceChanges: false
    property bool arrivingProxyActive: false
    property color _frozenLeavingAccent: "transparent"
    property int _deferredArrivalSwapCount: 0
    property string modelObjectName: "sidebarListModel"
    property string newTabPosition: RavelConfig.newTabPosition
    property string renamingGroupId: ""
    property string lastFocusedGroupId: ""
    property var dragModel: null
    property string listKey: ""
    property int draggingTabId: (dragModel && dragModel.active
        && dragModel.sourceListKey === listKey
        && dragModel.sourceKind === "row"
        && !dragModel.isStack && !dragModel.isSplit) ? dragModel.tabId : -1
    property string draggingStackId: (dragModel && dragModel.active
        && dragModel.sourceListKey === listKey
        && dragModel.sourceKind === "row"
        && dragModel.isStack) ? dragModel.stackId : ""
    property string draggingSplitGroupId: (dragModel && dragModel.active
        && dragModel.sourceListKey === listKey
        && dragModel.sourceKind === "row"
        && dragModel.isSplit) ? dragModel.splitGroupId : ""
    property string draggingGroupId: (dragModel && dragModel.active
        && dragModel.sourceListKey === listKey
        && dragModel.isGroup) ? dragModel.groupId : ""
    property string dropTargetRowKey: (dragModel && dragModel.active
        && dragModel.targetListKey === listKey
        && ((dragModel.dwellReady
            && (dragModel.dwellKind === "pinnedStack" || dragModel.dwellKind === "folder"))
            || String(dragModel.dropInsertEdge || "").length > 0))
        ? String(dragModel.dwellTargetRowKey || "")
        : ""
    property string dropInsertEdge: (dragModel && dragModel.active && dragModel.targetListKey === listKey)
        ? String(dragModel.dropInsertEdge || "")
        : "" // "" | "top" | "bottom" (reorder line: same-Space reorders, cross-Space and folder edge drops)
    property bool dropBlocked: Boolean(dragModel && dragModel.active
        && dragModel.targetListKey === listKey
        && String(dragModel.crossState || "") === "blocked")
    property color accentOverride: "transparent"
    property string splitDropTargetRowKey: (dragModel && dragModel.active
        && dragModel.targetListKey === listKey
        && dragModel.dwellReady && dragModel.dwellKind === "splitTab")
        ? String(dragModel.dwellTargetRowKey || "")
        : ""
    property bool splitDropInsertLeft: dragModel ? Boolean(dragModel.dwellInsertLeft) : false
    // Whole-folder drag container highlight & live child displacement (RAV-32)
    property string dragTargetFolderId: (dragModel && dragModel.active && dragModel.targetListKey === listKey)
        ? String(dragModel.dragTargetFolderId || "")
        : ""
    property int dragFolderInsertIndex: (dragModel && dragModel.active && dragModel.targetListKey === listKey)
        ? Number(dragModel.dragFolderInsertIndex)
        : -1
    // RAV-43 grid tile reorder indicator & List <-> Grid morph state
    property string gridReorderRowKey: (dragModel && dragModel.active && dragModel.targetListKey === listKey)
        ? String(dragModel.gridReorderRowKey || "")
        : ""
    property string gridReorderEdge: (dragModel && dragModel.active && dragModel.targetListKey === listKey)
        ? String(dragModel.gridReorderEdge || "")
        : ""
    // RAV-53: the ghost slot open in the tile-grid folder dragTargetFolderId (-1: none).
    property int gridSlotIndex: (dragModel && dragModel.active && dragModel.targetListKey === listKey
        && String(dragModel.dragTargetFolderId || "").length > 0
        && String(dragModel.gridSlotOwner || "") === "folder:" + String(dragModel.dragTargetFolderId || ""))
        ? Number(dragModel.gridSlotIndex)
        : -1
    property string openStackId: ""
    property string morphGroupId: ""
    property real morphFromHeight: 0
    // Shared hover tracking for whole-folder halo & zero-lag gliding hover pill (RAV-32)
    property string hoveredRowKey: ""
    property Item hoveredRowItem: null
    property string hoveredGroupId: ""
    property int _layoutRevision: 0
    property int _folderSpansCacheRev: -1
    property var _folderSpansCache: []

    readonly property bool hasOpenOverlay: tabContextMenu.isOpen
        || tabContextMenu.hasOpenSubmenu
        || splitContextMenu.isOpen
        || splitContextMenu.hasOpenSubmenu
        || groupContextMenu.isOpen
        || groupContextMenu.hasOpenSubmenu
        || todayMenu.isOpen
        || todayMenu.hasOpenSubmenu
        || renamingGroupId.length > 0
    readonly property int estimatedContentHeight: listModel.count * (Theme.rowH + Theme.rowGap)
        + listModel.tileLineCount * (Theme.folderTileH + Theme.tileGap)
        + listModel.tileGridCount * (2 * Theme.folderGridPadY - Theme.rowH)
        + listModel.stackedSplitCount * (Theme.splitRowH(Theme.rowH, true) - Theme.rowH)
    readonly property bool listOverflows: height > 0
        && (estimatedContentHeight + Theme.rowH + Theme.rowGap) > height
    readonly property int rowCount: listModel.count
    readonly property bool workspaceMissing: listModel.workspaceMissing
    readonly property color effectiveAccent: (accentOverride !== undefined && accentOverride.a > 0.01)
        ? accentOverride
        : Theme.workspaceAccent
    readonly property bool dragSuppressHover: dragTargetFolderId.length > 0 || dragFolderInsertIndex >= 0
        || splitDropTargetRowKey.length > 0
        || dropTargetRowKey.length > 0

    signal newTabRequested()
    signal focusStartPageRequested()
    signal focusUrlBarRequested()
    signal focusWebViewRequested()
    signal openStackPopoverRequested(string stackId, string stackName, Item anchorItem)
    signal renameStackPopoverRequested(string stackId, string stackName, Item anchorItem)
    signal sidebarRowInteracted(string kind, string targetId)
    signal closeStackPopoverRequested()
    signal openArchiveDrawerRequested()
    signal moveSettingsToPeekRequested(int tabId)
    signal moveSpaceRequested(string kind, string id, string workspaceId, Item anchorItem, var options)
    signal rowDragStarted(int tabId, bool isPinned, bool isStack, string stackId, string title, string faviconSource, real globalX, real globalY)
    signal tileDragStarted(int tabId, bool isPinned, bool isStack, string stackId, string title, string faviconSource, real globalX, real globalY)
    signal splitRowDragStarted(string splitGroupId, int leadTabId, bool isPinned, string title, string faviconSource, real globalX, real globalY)
    signal splitTileDragStarted(string splitGroupId, int leadTabId, bool isPinned, string title, string faviconSource, real globalX, real globalY)
    signal groupDragStarted(string groupId, bool isPinned, string title, color groupColor, int childCount, real globalX, real globalY)
    signal rowDragMoved(real globalX, real globalY)
    signal rowDragEnded(real globalX, real globalY)
    // rowItem: a tab's row or tile, or one half of a split (RAV-264).
    signal rowHoverChanged(Item rowItem, bool isNowHovered)
    signal rowPressed()
    signal listScrolled()
    // A row went into the ListView's reuse pool (RAV-53 step 0): anything holding on to it (the
    // hover card) lets go, since it comes back showing another tab.
    signal rowRecycled(Item rowItem)

    function bumpLayoutRevision() {
        _layoutRevision += 1
    }

    // RAV-76 / item 4: SpaceStrip queries current scroll offset before a switch so the leaving
    // snapshot matches what was on screen, and asks the arriving list to build its delegates and
    // snap the active pill before the slide starts (Cra's beginSpaceSettle).
    function currentScrollY() {
        return listView.contentY
    }

    function prepareForSpaceArrival() {
        activePill.reset()
    }
    function commitWorkspaceArrival() {
        sidebarList._resetScrollOnBulk = true
        sidebarList._beginBulk()
        if (sidebarList.arrivingProxyActive) {
            sidebarList.arrivingProxyActive = false
            sidebarList._frozenLeavingAccent = "transparent"
        }
        listModel.syncIfDirty()
        activePill.reset()
    }
    function beginDeferredSpaceArrival(leavingAccent) {
        if (leavingAccent !== undefined)
            sidebarList._frozenLeavingAccent = leavingAccent
        sidebarList.arrivingProxyActive = true
        sidebarList._resetScrollOnBulk = true
        sidebarList._footerArmed = false
        sidebarList.renamingGroupId = ""
        if (sidebarList.hoveredRowItem)
            sidebarList.rowHoverChanged(sidebarList.hoveredRowItem, false)
        sidebarList.clearRowHover()
        // Keep activePill frozen in place on the leaving Space so activePageSlot slides out
        // pixel-identically without creating a duplicate SpacePagerPage; reset it on landing.
        // Cancel any held non-dragging press on visible rows immediately so releasing across a
        // Space switch clicks nothing (RAV-53 step 0 / checkReuseSpaceSwitch).
        if (listPress.holding) {
            listPress.drop()
            var children = listView.contentItem ? listView.contentItem.children : []
            for (var i = 0; i < children.length; ++i) {
                var ch = children[i]
                if (ch && typeof ch.cancelHeldPress === "function")
                    ch.cancelHeldPress()
            }
        }
    }
    function finishDeferredSpaceArrival(doLayout) {
        if (!sidebarList.arrivingProxyActive)
            return
        var shouldLayout = (doLayout === undefined) ? true : Boolean(doLayout)
        sidebarList._deferredArrivalSwapCount += 1
        sidebarList._resetScrollOnBulk = true
        sidebarList._beginBulk()
        sidebarList.arrivingProxyActive = false
        sidebarList._frozenLeavingAccent = "transparent"
        activePill.reset()
        listModel.syncIfDirty()
        sidebarList._flushScrollReset()
        if (shouldLayout) {
            listView.forceLayout()
            activePill._rescan()
        }
    }
    function rescanActivePill() {
        if (!sidebarList.arrivingProxyActive)
            activePill._rescan()
    }

    // A row, tile or pane is held down right now (RAV-53): the hover sidebar isn't dismissed under it.
    readonly property bool pressHeld: listPress.holding
    // RAV-264: the split whose half is being dragged past the others, and the tab of the open hover card.
    property Item halfDragRow: null
    readonly property bool halfDragging: halfDragRow !== null
    property int cardTabId: -1

    function cancelHalfDrag() {
        if (sidebarList.halfDragRow)
            sidebarList.halfDragRow.cancelHalfDrag()
    }
    HeldClick {
        id: listPress
        onReleasedElsewhere: function(target) { sidebarList.openPressed(target) }
    }

    // A click whose row went away between the press and the release (RAV-263).
    function openPressed(target) {
        if (target.stackId.length > 0) {
            var row = sidebarList.hasStackRow(target.stackId) ? sidebarList.rowItemForStack(target.stackId) : null
            if (row && row.stackId === target.stackId) {
                row.click(target)
                return
            }
            if (sidebarList.activateStackFromRow(target.stackId))
                return
        }
        sidebarList.activateFromRow(target.tabId)
    }

    // Both do nothing, and say so, when the tab or stack was closed under the press.
    function activateFromRow(tabId) {
        if (!sidebarList.tabManager)
            return false
        var opened = sidebarList.organizerMode
            ? sidebarList.tabManager.openTabInSpace(tabId)
            : sidebarList.tabManager.activateTab(tabId)
        if (!opened)
            return false
        sidebarList.lastFocusedGroupId = ""
        sidebarList.sidebarRowInteracted("tab", "")
        sidebarList.focusWebViewRequested()
        return true
    }

    function activateStackFromRow(stackId) {
        if (!sidebarList.tabManager)
            return false
        var opened = sidebarList.organizerMode
            ? sidebarList.tabManager.openStackInSpace(stackId)
            : sidebarList.tabManager.activateStack(stackId)
        if (!opened)
            return false
        sidebarList.lastFocusedGroupId = ""
        sidebarList.sidebarRowInteracted("stack", stackId)
        sidebarList.focusWebViewRequested()
        return true
    }

    onDragTargetFolderIdChanged: bumpLayoutRevision()
    onDragFolderInsertIndexChanged: bumpLayoutRevision()

    function rowItemForTab(tabId) {
        if (sidebarList.arrivingProxyActive) {
            var idx0 = listModel.rowIndexForTab(tabId)
            var raw0 = idx0 >= 0 ? listView.itemAtIndex(idx0) : null
            sidebarList.finishDeferredSpaceArrival(raw0 === null)
            if (raw0 !== null) {
                if (typeof raw0.tileItemForTab === "function")
                    return raw0.tileItemForTab(tabId)
                return raw0
            }
        }
        var idx = listModel.rowIndexForTab(tabId)
        if (idx < 0)
            return null
        var item = listView.itemAtIndex(idx)
        if (item && typeof item.tileItemForTab === "function")
            return item.tileItemForTab(tabId)
        return item
    }

    // The row (or tile) of the active tab, for the shared pill. Right after a Space switch the
    // ListView hasn't applied the model's removals yet, so itemAtIndex() can still answer with the
    // old Space's row at the same index: lay the list out first, then make sure the row really
    // holds the active tab.
    function activeRowItem() {
        if (sidebarList.arrivingProxyActive)
            return null
        if (!sidebarList.tabManager)
            return null
        var tid = sidebarList.tabManager.activeTabId
        if (tid < 0) {
            if (sidebarList.tabManager.startPageState === "draft") {
                var flushedDraft = sidebarList._resetScrollOnBulk
                sidebarList._flushScrollReset()
                var draftItem = flushedDraft ? null : rowItemForKey("draft")
                if (!draftItem) {
                    listView.forceLayout()
                    draftItem = rowItemForKey("draft")
                }
                return draftItem
            }
            return null
        }
        var flushed = sidebarList._resetScrollOnBulk
        sidebarList._flushScrollReset()
        var item = flushed ? null : rowItemForTab(tid)
        if (!rowHoldsTab(item, tid)) {
            listView.forceLayout()
            item = rowItemForTab(tid)
        }
        return rowHoldsTab(item, tid) ? item : null
    }

    // The row or folder tile drawing tab tabId when it is on screen (RAV-53 item 8: where the
    // TravelGhost lands), else null.
    function visibleItemForTab(tabId) {
        if (sidebarList.arrivingProxyActive)
            sidebarList.finishDeferredSpaceArrival()
        listView.forceLayout()
        var item = rowItemForTab(tabId)
        if (!item || !rowHoldsTab(item, tabId) || !item.visible)
            return null
        var p = item.mapToItem(listView, 0, 0)
        if (p.y + item.height <= 0 || p.y >= listView.height)
            return null
        return item
    }

    function rowHoldsTab(item, tabId) {
        if (!item)
            return false
        if (item.tabId !== undefined)
            return Number(item.tabId) === tabId
        var panes = item.splitPanes
        if (panes && panes.length !== undefined) {
            for (var i = 0; i < panes.length; ++i) {
                if (panes[i] && Number(panes[i].tabId) === tabId)
                    return true
            }
        }
        return false
    }

    function directChildSpanHeight(gid) {
        var startIdx = listModel.rowIndexForGroup(gid)
        if (startIdx < 0)
            return 0
        var startMi = listModel.index(startIdx, 0)
        if (!Boolean(listModel.data(startMi, SidebarListModel.IsExpandedRole)))
            return 0
        var headerDepth = Number(listModel.data(startMi, SidebarListModel.DepthRole))
        var total = 0
        var childRows = 0
        for (var i = startIdx + 1; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            var d = Number(listModel.data(mi, SidebarListModel.DepthRole))
            if (d <= headerDepth)
                break
            var k = String(listModel.data(mi, SidebarListModel.KindRole) || "")
            if (k === "group")
                break
            if (k === "tileGrid")
                return 0
            var item = listView.itemAtIndex(i)
            total += (item && item.height > 1) ? item.height : Theme.rowH
            ++childRows
        }
        if (childRows > 1)
            total += (childRows - 1) * Theme.rowGap
        return total
    }

    function toggleGroupViewMode(gid) {
        if (!sidebarList.tabManager)
            return
        morphGroupId = gid
        morphFromHeight = directChildSpanHeight(gid)
        sidebarList.tabManager.toggleGroupViewMode(gid)
        Qt.callLater(function() {
            sidebarList.morphGroupId = ""
            sidebarList.morphFromHeight = 0
        })
    }

    function groupTitleById(gid) {
        var idx = listModel.rowIndexForGroup(gid)
        if (idx < 0)
            return ""
        return String(listModel.data(listModel.index(idx, 0), SidebarListModel.TitleRole) || "")
    }

    function hasRowForTab(tabId) {
        return listModel.rowIndexForTab(tabId) >= 0
    }

    readonly property bool hasRenameableGroupTarget: sidebarList._layoutRevision >= 0
        && lastFocusedGroupId.length > 0
        && listModel.rowIndexForGroup(lastFocusedGroupId) >= 0

    function hasGroupRow(gid) {
        var rev = sidebarList._layoutRevision
        return rev >= 0 && Boolean(gid && gid.length > 0 && listModel.rowIndexForGroup(gid) >= 0)
    }

    function rowIndexForStack(sid) {
        if (!sid || sid.length === 0)
            return -1
        for (var i = 0; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            if (Boolean(listModel.data(mi, SidebarListModel.IsStackRole))
                    && String(listModel.data(mi, SidebarListModel.StackIdRole) || "") === sid) {
                return i
            }
        }
        return -1
    }

    function hasStackRow(sid) {
        var rev = sidebarList._layoutRevision
        return rev >= 0 && rowIndexForStack(sid) >= 0
    }

    function rowItemForStack(sid) {
        if (sidebarList.arrivingProxyActive)
            sidebarList.finishDeferredSpaceArrival()
        var idx = rowIndexForStack(sid)
        if (idx < 0)
            return null
        if (!listView.itemAtIndex(idx))
            listView.positionViewAtIndex(idx, ListView.Contain)
        return listView.itemAtIndex(idx)
    }

    function stackNameForId(sid) {
        var idx = rowIndexForStack(sid)
        if (idx < 0)
            return ""
        return String(listModel.data(listModel.index(idx, 0), SidebarListModel.StackNameRole) || "")
    }

    function clearLastClickedRow() {
        lastFocusedGroupId = ""
    }

    function rowItemForGroup(groupId) {
        if (sidebarList.arrivingProxyActive)
            sidebarList.finishDeferredSpaceArrival()
        var idx = listModel.rowIndexForGroup(groupId)
        return idx >= 0 ? listView.itemAtIndex(idx) : null
    }

    function rowItemForKey(rowKey) {
        if (sidebarList.arrivingProxyActive)
            sidebarList.finishDeferredSpaceArrival()
        if (!rowKey || rowKey.length === 0)
            return null
        for (var i = 0; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            if (String(listModel.data(mi, SidebarListModel.RowKeyRole) || "") === rowKey)
                return listView.itemAtIndex(i)
        }
        return null
    }

    function buildMoveSpaceSubmenu(kind, id, actionPrefix) {
        if (!sidebarList.tabManager)
            return []
        var dests = sidebarList.tabManager.moveDestinationsFor(kind, String(id))
        if (!dests || dests.length === 0)
            return []
        var prefix = actionPrefix || "move-space:"
        var out = []
        for (var i = 0; i < dests.length; ++i) {
            var d = dests[i]
            if (d.workspaceId === "automation" && (!RavelConfig.automationEnabled
                    || sidebarList.tabManager.sessionJarForWorkspace(sidebarList.workspaceId || sidebarList.tabManager.activeWorkspaceId) === "sandbox"))
                continue
            var blocked = String(d.blockedReason || "").length > 0
            out.push({
                id: prefix + d.workspaceId,
                label: d.name,
                dotColor: d.accent,
                icon: (d.icon && String(d.icon).length > 0) ? String(d.icon) : undefined,
                enabled: !blocked,
                shortcut: blocked
                    ? qsTr("Assistant busy")
                    : (d.needsConfirm ? (d.isSandboxed ? qsTr("Sandboxed") : qsTr("Shared")) : "")
            })
        }
        return out
    }

    function requestMove(kind, id, wsId, anchorItem, options) {
        sidebarList.moveSpaceRequested(String(kind), String(id), String(wsId), anchorItem || sidebarList, options || ({}))
    }

    function clearMenuTargets(keepToday) {
        closeContextMenus(keepToday)
        tabContextMenu.targetUrl = ""
        groupContextMenu.targetTitle = ""
    }

    function closeContextMenus(keepToday) {
        if (tabContextMenu.visible)
            tabContextMenu.close()
        if (splitContextMenu.visible)
            splitContextMenu.close()
        if (groupContextMenu.visible)
            groupContextMenu.close()
        if (todayMenu.visible && !keepToday)
            todayMenu.close()
    }

    function rowItemForTileGrid(groupId) {
        if (sidebarList.arrivingProxyActive)
            sidebarList.finishDeferredSpaceArrival()
        for (var i = 0; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            if (String(listModel.data(mi, SidebarListModel.KindRole)) === "tileGrid"
                && String(listModel.data(mi, SidebarListModel.GroupIdRole)) === groupId) {
                return listView.itemAtIndex(i)
            }
        }
        return null
    }

    function dividerRowItem() {
        if (sidebarList.arrivingProxyActive)
            sidebarList.finishDeferredSpaceArrival()
        for (var i = 0; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            if (String(listModel.data(mi, SidebarListModel.KindRole)) === "divider")
                return listView.itemAtIndex(i)
        }
        return null
    }

    function firstChildTabIdForGroup(groupId) {
        var startIdx = listModel.rowIndexForGroup(groupId)
        if (startIdx < 0)
            return -1
        var headerDepth = Number(listModel.data(listModel.index(startIdx, 0), SidebarListModel.DepthRole))
        for (var i = startIdx + 1; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            var d = Number(listModel.data(mi, SidebarListModel.DepthRole))
            if (d <= headerDepth)
                break
            var k = String(listModel.data(mi, SidebarListModel.KindRole) || "")
            if (k === "tab" || k === "split")
                return Number(listModel.data(mi, SidebarListModel.TabIdRole))
            if (k === "tileGrid") {
                var gridItem = listView.itemAtIndex(i)
                if (gridItem && typeof gridItem.firstTabId === "function")
                    return gridItem.firstTabId()
            }
        }
        return -1
    }

    // Resolve the root expanded folder ID enclosing a given row index ("" if none or collapsed).
    function enclosingExpandedGroupIdForRow(rowIndex) {
        if (rowIndex < 0 || rowIndex >= listModel.count)
            return ""
        var mi = listModel.index(rowIndex, 0)
        var kind = String(listModel.data(mi, SidebarListModel.KindRole) || "")
        var depth = Number(listModel.data(mi, SidebarListModel.DepthRole))
        var expanded = Boolean(listModel.data(mi, SidebarListModel.IsExpandedRole))
        var gid = String(listModel.data(mi, SidebarListModel.GroupIdRole) || "")

        if (kind === "group" && depth === 0)
            return expanded ? gid : ""
        if (depth === 0)
            return ""

        for (var i = rowIndex - 1; i >= 0; --i) {
            var pi = listModel.index(i, 0)
            var pk = String(listModel.data(pi, SidebarListModel.KindRole) || "")
            var pd = Number(listModel.data(pi, SidebarListModel.DepthRole))
            if (pk === "group" && pd === 0) {
                var pExp = Boolean(listModel.data(pi, SidebarListModel.IsExpandedRole))
                var pGid = String(listModel.data(pi, SidebarListModel.GroupIdRole) || "")
                return pExp ? pGid : ""
            }
        }
        return ""
    }

    function isGroupExpanded(gid) {
        if (!gid || gid.length === 0)
            return false
        var idx = listModel.rowIndexForGroup(gid)
        if (idx < 0)
            return false
        return Boolean(listModel.data(listModel.index(idx, 0), SidebarListModel.IsExpandedRole))
    }

    // Computes the unified bounding geometry of an expanded folder (header + all visible children)
    // in listView.contentItem coordinates for whole-folder hover & drag halos (RAV-32).
    function expandedGroupBounds(gid, _rev) {
        if (!gid || gid.length === 0)
            return { valid: false, top: 0, bottom: 0, startIdx: -1, endIdx: -1 }
        var startIdx = listModel.rowIndexForGroup(gid)
        if (startIdx < 0)
            return { valid: false, top: 0, bottom: 0, startIdx: -1, endIdx: -1 }

        var startModelIdx = listModel.index(startIdx, 0)
        if (!Boolean(listModel.data(startModelIdx, SidebarListModel.IsExpandedRole)))
            return { valid: false, top: 0, bottom: 0, startIdx: -1, endIdx: -1 }

        var headerDepth = Number(listModel.data(startModelIdx, SidebarListModel.DepthRole))
        var endIdx = startIdx
        for (var i = startIdx + 1; i < listModel.count; ++i) {
            var d = Number(listModel.data(listModel.index(i, 0), SidebarListModel.DepthRole))
            if (d <= headerDepth)
                break
            endIdx = i
        }

        var startItem = listView.itemAtIndex(startIdx)
        var endItem = listView.itemAtIndex(endIdx)
        var topY = startItem ? startItem.y : (startIdx * (Theme.rowH + Theme.rowGap))
        var bottomY = endItem
            ? (endItem.y + endItem.height)
            : ((endIdx + 1) * (Theme.rowH + Theme.rowGap) - Theme.rowGap)

        var padExtra = (sidebarList.dragTargetFolderId === gid
            && sidebarList.dragFolderInsertIndex >= startIdx
            && sidebarList.dragFolderInsertIndex <= endIdx + 1)
            ? (Theme.rowH + Theme.rowGap)
            : 0

        return {
            valid: true,
            top: Math.max(0, topY - 3),
            bottom: bottomY + padExtra + 4,
            startIdx: startIdx,
            endIdx: endIdx
        }
    }

    // RAV-53 item 12: while a reorder line shows, the rows either side of it nudge 3 px apart
    // (the row above up, the row below down). Reduced and Off: no nudge.
    readonly property int _nudgeTargetIndex: {
        if (sidebarList.dropTargetRowKey.length === 0 || sidebarList.dropInsertEdge.length === 0 || Motion.reducedMotion)
            return -1
        for (var i = 0; i < listModel.count; ++i) {
            if (sidebarList._rowKeyAt(i) === sidebarList.dropTargetRowKey)
                return i
        }
        return -1
    }
    function nudgeForRowIndex(rowIndex) {
        var t = sidebarList._nudgeTargetIndex
        if (t < 0)
            return 0
        var below = sidebarList.dropInsertEdge === "bottom" ? t + 1 : t
        if (rowIndex === below)
            return Motion.gapNudgePx
        if (rowIndex === below - 1)
            return -Motion.gapNudgePx
        return 0
    }

    // The drop slot: rows from dragFolderInsertIndex down slide one row lower to open a gap where the
    // dragged row will land. Inside an expanded folder (dragTargetFolderId set) and, since RAV-53, in the
    // loose list too (dragTargetFolderId empty): one slot, one motion, one settle for both.
    readonly property bool dropSlotActive: dragFolderInsertIndex >= 0
        && (dragTargetFolderId.length === 0 || (_layoutRevision >= 0 && isGroupExpanded(dragTargetFolderId)))
    readonly property bool looseDropSlot: dropSlotActive && dragTargetFolderId.length === 0
    // A drop out of an open slot settles without a jolt (RAV-53). The rows between the slot and the
    // dragged row's old place (or every row from the slot down, when the row comes from outside this
    // list) are already drawn where the drop puts them: beginSlotSettle, called just before the drop
    // changes the model, marks them, so their gap offset drops to 0 at once and their list move is
    // instant, both in the next frame. The other rows glide on the gap's timing (gapSlide).
    property bool _slotSettling: false
    property var _snapKeys: ({})
    function slotSnaps(rowIndex, _keys) {
        return _keys[sidebarList._rowKeyAt(rowIndex)] === true
    }
    function _settleSnaps(item) {
        return item !== null && item !== undefined && item.rowKey !== undefined
            && sidebarList._snapKeys[String(item.rowKey)] === true
    }
    function beginSlotSettle(tabId) {
        var s = sidebarList.dragFolderInsertIndex
        if (!sidebarList.dropSlotActive || s < 0)
            return
        var from = -1
        for (var i = 0; i < listModel.count; ++i) {
            if (Number(listModel.data(listModel.index(i, 0), SidebarListModel.TabIdRole)) === tabId) {
                from = i
                break
            }
        }
        var end = from < 0 ? listModel.count : (from > s ? from : -1)
        var keys = {}
        for (var j = s; j < end; ++j)
            keys[sidebarList._rowKeyAt(j)] = true
        if (from < 0)
            keys.__footer = true
        sidebarList._snapKeys = keys
        sidebarList._slotSettling = true
        slotSettleTimer.restart()
    }
    Timer {
        id: slotSettleTimer
        interval: 100
        onTriggered: {
            sidebarList._slotSettling = false
            sidebarList._snapKeys = ({})
        }
    }

    function displacementForRowIndex(rowIndex, _rev) {
        var nudge = sidebarList.nudgeForRowIndex(rowIndex)
        if (!sidebarList.dropSlotActive)
            return nudge
        if (rowIndex >= sidebarList.dragFolderInsertIndex)
            return Theme.rowH + Theme.rowGap + nudge
        return nudge
    }

    // RAV-53: what a drop into the loose-list slot at row index `slot` lands next to: the loose row
    // (a tab or split outside any folder) just above the slot, after it; else the one just below,
    // before it. null when neither side is a loose row (Sidebar then falls back to a section end).
    function looseSlotAnchor(slot) {
        var rowAt = function(i, after) {
            if (i < 0 || i >= listModel.count)
                return null
            var mi = listModel.index(i, 0)
            var k = String(listModel.data(mi, SidebarListModel.KindRole) || "")
            if ((k !== "tab" && k !== "split") || Number(listModel.data(mi, SidebarListModel.DepthRole)) !== 0)
                return null
            var t = Number(listModel.data(mi, SidebarListModel.TabIdRole))
            if (!(t >= 0))
                return null
            return {
                tabId: t,
                insertAfter: after,
                isPinned: Boolean(listModel.data(mi, SidebarListModel.IsPinnedRole)),
                splitGroupId: String(listModel.data(mi, SidebarListModel.SplitGroupIdRole) || "")
            }
        }
        return rowAt(slot - 1, true) || rowAt(slot, false)
    }

    function dropGapY(insertIdx, _rev) {
        if (insertIdx < 0)
            return 0
        if (insertIdx < listModel.count) {
            var item = listView.itemAtIndex(insertIdx)
            if (item)
                return item.y
        }
        if (insertIdx > 0 && insertIdx - 1 < listModel.count) {
            var prev = listView.itemAtIndex(insertIdx - 1)
            if (prev)
                return prev.y + prev.height + Theme.rowGap
        }
        return insertIdx * (Theme.rowH + Theme.rowGap)
    }

    // Cached expanded folder bounding spans per _layoutRevision so HoverHandler::pointChanged
    // never walks the entire SidebarListModel on every pointer move (RAV-32).
    function cachedExpandedFolderSpans() {
        if (_folderSpansCacheRev === _layoutRevision)
            return _folderSpansCache
        var spans = []
        for (var i = 0; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            if (String(listModel.data(mi, SidebarListModel.KindRole)) !== "group")
                continue
            if (Number(listModel.data(mi, SidebarListModel.DepthRole)) !== 0)
                continue
            if (!Boolean(listModel.data(mi, SidebarListModel.IsExpandedRole)))
                continue
            var gid = String(listModel.data(mi, SidebarListModel.GroupIdRole) || "")
            var b = expandedGroupBounds(gid, _layoutRevision)
            if (b.valid)
                spans.push({ groupId: gid, top: b.top, bottom: b.bottom })
        }
        _folderSpansCache = spans
        _folderSpansCacheRev = _layoutRevision
        return spans
    }

    // Returns the top-level expanded group ID whose continuous bounding box (header + all children
    // + inter-row gaps) contains contentY, or "" if none. Keeps folderHoverHalo rock-solid across
    // 2-4px spacing gaps between sibling rows inside an expanded folder (RAV-32).
    function expandedGroupIdAtContentY(contentY) {
        if (contentY < 0)
            return ""
        var spans = cachedExpandedFolderSpans()
        for (var i = 0; i < spans.length; ++i) {
            if (contentY >= spans[i].top && contentY <= spans[i].bottom)
                return spans[i].groupId
        }
        return ""
    }

    // Sticky leave-delay timer (75ms) so crossing the 2-4px spacing gaps between rows inside
    // an expanded folder NEVER flashes the folder container halo off and back on (RAV-32).
    Timer {
        id: folderHaloLeaveTimer
        objectName: "folderHaloLeaveTimer"
        interval: 75
        repeat: false
        onTriggered: {
            if (listViewHover.hovered && sidebarList.hoveredGroupId.length > 0) {
                var pointerContentY = listViewHover.point.position.y + listView.contentY
                var stillInGid = sidebarList.expandedGroupIdAtContentY(pointerContentY)
                if (stillInGid === sidebarList.hoveredGroupId)
                    return
            }
            sidebarList.hoveredRowKey = ""
            sidebarList.hoveredRowItem = null
            sidebarList.hoveredGroupId = ""
        }
    }

    function setRowHovered(rKey, rowIdx, itemRef, isNowHovered) {
        setRowHoveredInternal(rKey, rowIdx, itemRef, isNowHovered, true)
    }

    function setRowHoveredInternal(rKey, rowIdx, itemRef, isNowHovered, forwardCard) {
        var shouldForwardCard = Boolean(forwardCard)
        var eligibleTabRow = false
        if (shouldForwardCard) {
            if (rowIdx >= 0 && rowIdx < listModel.count) {
                var mi = listModel.index(rowIdx, 0)
                var kind = String(listModel.data(mi, SidebarListModel.KindRole) || "")
                var isStack = Boolean(listModel.data(mi, SidebarListModel.IsStackRole))
                eligibleTabRow = (kind === "tab" && !isStack)
                    || (kind === "group" && itemRef && (itemRef.detailKey || !isNowHovered))
            } else if (!isNowHovered && itemRef && itemRef.tabId !== undefined && !Boolean(itemRef.isStack)) {
                eligibleTabRow = true
            }
        }

        if (isNowHovered) {
            var nextGroupId = sidebarList.enclosingExpandedGroupIdForRow(rowIdx)
            folderHaloLeaveTimer.stop()
            sidebarList.hoveredRowKey = rKey
            sidebarList.hoveredRowItem = itemRef
            sidebarList.hoveredGroupId = nextGroupId
        } else if (sidebarList.hoveredRowKey === rKey) {
            // Keep hoveredGroupId sticky across inter-row gaps for 75ms (cancelled immediately
            // when any header or sibling child of the same folder enters, or when pointer stays
            // inside the folder's continuous bounding span).
            if (sidebarList.hoveredGroupId.length > 0) {
                folderHaloLeaveTimer.restart()
            } else {
                sidebarList.hoveredRowKey = ""
                sidebarList.hoveredRowItem = null
            }
        }

        if (eligibleTabRow && itemRef)
            sidebarList.rowHoverChanged(itemRef, isNowHovered)
    }

    function setTileHovered(tileItem, gridRowIdx, isNowHovered) {
        if (!tileItem)
            return
        setRowHoveredInternal("tiles:" + tileItem.groupId, gridRowIdx, tileItem, isNowHovered, false)
        var eligible = tileItem.kind === "tab" && !tileItem.isStack
        if (eligible)
            sidebarList.rowHoverChanged(tileItem, isNowHovered)
    }

    function clearRowHover() {
        folderHaloLeaveTimer.stop()
        sidebarList.hoveredRowKey = ""
        sidebarList.hoveredRowItem = null
        sidebarList.hoveredGroupId = ""
    }

    function itemWithin(item, ancestor) {
        for (var it = item; it; it = it.parent) {
            if (it === ancestor)
                return true
        }
        return false
    }

    // ---- RAV-53 batch 2 (items 5, 6, 8, 14): which motion each model change plays ----
    //
    // The ListView starts its add/remove/displaced transitions at the next layout, after the model
    // has sent everything for one change. SidebarListModel sends a folder toggle as the header's
    // dataChanged (IsExpandedRole) plus the children's inserts or removes, in one synchronous burst:
    // expanding sends the header change first, collapsing sends the removes first. So each burst is
    // classified as it arrives (per row key) and read when the transitions start:
    //   add:    "cascade" (a folder opened: item 5) | "grow" (a new row: item 6)
    //   remove: "cascade" (a folder closed: item 5) | "fold" (a closed row: item 6)
    //   a row the TravelGhost carries (item 8) shows neither: it hides and the ghost flies.
    // A Space switch or reset is "bulk": no list motion at all (and rows are reused, step 0).
    property bool _bulk: false
    property bool _resetScrollOnBulk: false
    property bool _burstOpen: false
    property var _burstExpanded: ({})      // gid -> true/false, folders toggled in this burst
    property var _burstRemoved: []         // [{ key, ancestors }] removed in this burst
    property var _addKindByKey: ({})
    property var _removeKindByKey: ({})
    property string _addDisplaceKind: "grow"     // "cascade" | "grow" | "travel"
    property string _removeDisplaceKind: "fold"  // "cascade" | "fold" | "travel"
    property bool _footerArmed: false            // the list footer glides on its next move
    readonly property bool listMotionEnabled: Motion.fadesAllowed && !sidebarList._bulk
    // Set by Sidebar: the TravelGhost that carries tabs to their new place (item 8). Null: no travel.
    property Item travelGhost: null
    readonly property int travelHiddenTabId: travelGhost ? travelGhost.hiddenTabId : -1
    readonly property real travelReveal: travelGhost ? travelGhost.revealOpacity : 1.0

    function _flushScrollReset() {
        if (!sidebarList._resetScrollOnBulk)
            return
        sidebarList._resetScrollOnBulk = false
        revealScroll.stop()
        listView.contentY = 0
    }
    function _beginBulk() {
        sidebarList._bulk = true
        sidebarList._footerArmed = false
        Qt.callLater(sidebarList._endBulk)
    }
    function _endBulk() {
        if (sidebarList.arrivingProxyActive)
            return
        sidebarList._flushScrollReset()
        listView.forceLayout()
        sidebarList._bulk = false
    }

    function _openBurst() {
        if (sidebarList._burstOpen)
            return
        sidebarList._burstOpen = true
        sidebarList._burstExpanded = ({})
        sidebarList._burstRemoved = []
        sidebarList._addDisplaceKind = "grow"
        sidebarList._removeDisplaceKind = "fold"
        sidebarList._footerArmed = true
        Qt.callLater(sidebarList._closeBurst)
    }
    function _closeBurst() {
        sidebarList._burstOpen = false
        sidebarList._burstExpanded = ({})
        sidebarList._burstRemoved = []
    }

    function _rowKeyAt(i) {
        return String(listModel.data(listModel.index(i, 0), SidebarListModel.RowKeyRole) || "")
    }
    function _depthAt(i) {
        return Number(listModel.data(listModel.index(i, 0), SidebarListModel.DepthRole))
    }
    // The folders a row sits in, innermost first (walks up to the rows with a smaller depth).
    function _ancestorGroups(i) {
        var out = []
        var d = sidebarList._depthAt(i)
        for (var k = i - 1; k >= 0 && d > 0; --k) {
            var dk = sidebarList._depthAt(k)
            if (dk >= d)
                continue
            var mi = listModel.index(k, 0)
            if (String(listModel.data(mi, SidebarListModel.KindRole) || "") === "group")
                out.push(String(listModel.data(mi, SidebarListModel.GroupIdRole) || ""))
            d = dk
        }
        return out
    }
    function _anyToggled(ancestors, expanded) {
        for (var i = 0; i < ancestors.length; ++i) {
            if (sidebarList._burstExpanded[ancestors[i]] === expanded)
                return true
        }
        return false
    }

    function _noteInserted(first, last) {
        sidebarList._openBurst()
        var cascade = false
        for (var i = first; i <= last; ++i) {
            var anc = sidebarList._ancestorGroups(i)
            var kind = sidebarList._anyToggled(anc, true) ? "cascade" : "grow"
            cascade = cascade || kind === "cascade"
            sidebarList._addKindByKey[sidebarList._rowKeyAt(i)] = kind
            sidebarList._noteArrivalAt(i)
        }
        if (cascade)
            sidebarList._addDisplaceKind = "cascade"
    }

    function _noteAboutToRemove(first, last) {
        sidebarList._openBurst()
        for (var i = first; i <= last; ++i) {
            var key = sidebarList._rowKeyAt(i)
            sidebarList._removeKindByKey[key] = "fold"
            sidebarList._burstRemoved.push({ key: key, ancestors: sidebarList._ancestorGroups(i) })
            sidebarList._noteDepartureAt(i)
        }
    }

    // A folder's expanded flag changed: on expand its children arrive after this (cascade in);
    // on collapse they already left in this burst (cascade out).
    function _noteExpandedChanged(row) {
        sidebarList._openBurst()
        var mi = listModel.index(row, 0)
        var gid = String(listModel.data(mi, SidebarListModel.GroupIdRole) || "")
        var expanded = Boolean(listModel.data(mi, SidebarListModel.IsExpandedRole))
        sidebarList._burstExpanded[gid] = expanded
        if (expanded)
            return
        var any = false
        for (var i = 0; i < sidebarList._burstRemoved.length; ++i) {
            var r = sidebarList._burstRemoved[i]
            if (r.ancestors.indexOf(gid) >= 0) {
                sidebarList._removeKindByKey[r.key] = "cascade"
                any = true
            }
        }
        if (any)
            sidebarList._removeDisplaceKind = "cascade"
    }

    // ---- RAV-53 item 8: departures and arrivals for the TravelGhost ----
    function _tabRowInfo(item) {
        if (!item || item.tabId === undefined || item.tabId < 0 || Boolean(item.isStack))
            return null
        return { title: String(item.title || ""), faviconSource: String(item.faviconSource || ""),
                 isActive: Boolean(item.isActive), kind: "row" }
    }
    // Only rows on screen take off: a row scrolled out of view has nowhere visible to fly from.
    function _rowOnScreen(item) {
        if (!item)
            return false
        var top = item.y - listView.contentY
        return top + item.height > 0 && top < listView.height
    }
    function _noteDepartureAt(i) {
        if (!sidebarList.travelGhost)
            return
        var mi = listModel.index(i, 0)
        if (String(listModel.data(mi, SidebarListModel.KindRole) || "") !== "tab")
            return
        var item = listView.itemAtIndex(i)
        var info = sidebarList._tabRowInfo(item)
        if (!info || !sidebarList._rowOnScreen(item))
            return
        sidebarList.travelGhost.noteDeparture(item.tabId, sidebarList.travelGhost.rectOf(item), info)
    }
    function _noteArrivalAt(i) {
        if (!sidebarList.travelGhost)
            return
        var mi = listModel.index(i, 0)
        if (String(listModel.data(mi, SidebarListModel.KindRole) || "") !== "tab"
                || Boolean(listModel.data(mi, SidebarListModel.IsStackRole)))
            return
        sidebarList.travelGhost.noteArrival(Number(listModel.data(mi, SidebarListModel.TabIdRole)))
    }
    // A pin, unpin, move into a folder or drop: one row moves inside the list.
    property var _movingTabIds: []
    function _noteAboutToMove(start, end) {
        sidebarList._openBurst()
        var ids = []
        for (var i = start; i <= end; ++i) {
            var mi = listModel.index(i, 0)
            if (String(listModel.data(mi, SidebarListModel.KindRole) || "") === "tab")
                ids.push(Number(listModel.data(mi, SidebarListModel.TabIdRole)))
            sidebarList._noteDepartureAt(i)
        }
        sidebarList._movingTabIds = ids
    }
    function _noteMoved() {
        if (sidebarList.travelGhost) {
            for (var i = 0; i < sidebarList._movingTabIds.length; ++i)
                sidebarList.travelGhost.noteArrival(sidebarList._movingTabIds[i])
        }
        sidebarList._movingTabIds = []
    }
    // The ghost paired a departure with an arrival in this list: rows make room on travel timing.
    function noteTravelPaired() {
        sidebarList._addDisplaceKind = sidebarList._addDisplaceKind === "cascade" ? "cascade" : "travel"
        sidebarList._removeDisplaceKind = sidebarList._removeDisplaceKind === "cascade" ? "cascade" : "travel"
    }
    function _travelClaims(item) {
        return sidebarList.travelGhost !== null && item && item.tabId !== undefined
            && sidebarList.travelGhost.claims(Number(item.tabId))
    }

    // Per-item transition parameters, read when each item's transition starts.
    function addKindFor(item) {
        if (!item)
            return "grow"
        if (sidebarList._travelClaims(item))
            return "travel"
        return sidebarList._addKindByKey[String(item.rowKey || "")] || "grow"
    }
    function removeKindFor(item) {
        if (!item)
            return "fold"
        if (sidebarList._travelClaims(item))
            return "travel"
        return sidebarList._removeKindByKey[String(item.rowKey || "")] || "fold"
    }
    function addStagger(index, targets) {
        if (!targets || targets.length === undefined || targets.length === 0)
            return 0
        var lo = targets[0]
        for (var i = 1; i < targets.length; ++i)
            lo = Math.min(lo, targets[i])
        return Math.min(Math.max(0, index - lo) * Motion.staggerStep, Motion.staggerMax)
    }

    // A delegate went into the reuse pool (RAV-53 step 0, RAV-55 finding 3). The row has already
    // reported its press, hover and the pill as a destruction would; this drops what the list and
    // the hover card still hold for it.
    function noteRowPooled(rowItem) {
        if (!rowItem)
            return
        if (sidebarList.hoveredRowItem && sidebarList.itemWithin(sidebarList.hoveredRowItem, rowItem)) {
            folderHaloLeaveTimer.stop()
            sidebarList.hoveredRowKey = ""
            sidebarList.hoveredRowItem = null
        }
        sidebarList.rowRecycled(rowItem)
    }

    function renameFocusedGroup(explicitGroupId) {
        var gid = (explicitGroupId && explicitGroupId.length > 0) ? explicitGroupId : lastFocusedGroupId
        if (!gid || gid.length === 0)
            return
        var idx = listModel.rowIndexForGroup(gid)
        if (idx < 0)
            return
        if (!listView.itemAtIndex(idx))
            listView.positionViewAtIndex(idx, ListView.Contain)
        renamingGroupId = gid
    }

    function clearStaleRenamingGroup() {
        if (renamingGroupId.length > 0 && listModel.rowIndexForGroup(renamingGroupId) < 0)
            renamingGroupId = ""
    }

    // Computes the undisplaced layout span and monotonic insertion slot for an expanded folder
    // in listView.contentItem coordinates (RAV-32). Using undisplaced item.y guarantees zero
    // oscillation feedback when Translate { y: dragDisplacementY } shifts rows visually.
    function expandedFolderSpan(gid, isActiveDropTarget) {
        if (!gid || gid.length === 0)
            return { valid: false }
        var startIdx = listModel.rowIndexForGroup(gid)
        if (startIdx < 0)
            return { valid: false }
        var startModelIdx = listModel.index(startIdx, 0)
        if (!Boolean(listModel.data(startModelIdx, SidebarListModel.IsExpandedRole)))
            return { valid: false }

        var headerDepth = Number(listModel.data(startModelIdx, SidebarListModel.DepthRole))
        var headerRowKey = String(listModel.data(startModelIdx, SidebarListModel.RowKeyRole) || "")
        var headerPinned = Boolean(listModel.data(startModelIdx, SidebarListModel.IsPinnedRole))
        var viewMode = String(listModel.data(startModelIdx, SidebarListModel.ViewModeRole) || "list")
        var isGrid = (viewMode === "grid")
        var endIdx = startIdx
        for (var i = startIdx + 1; i < listModel.count; ++i) {
            var d = Number(listModel.data(listModel.index(i, 0), SidebarListModel.DepthRole))
            if (d <= headerDepth)
                break
            endIdx = i
        }

        var startItem = listView.itemAtIndex(startIdx)
        var endItem = listView.itemAtIndex(endIdx)
        var headerTop = startItem ? startItem.y : (startIdx * (Theme.rowH + Theme.rowGap))
        var headerHeight = (startItem && startItem.height > 1) ? startItem.height : Theme.rowH
        var undisplacedBottom = endItem
            ? (endItem.y + endItem.height)
            : ((endIdx + 1) * (Theme.rowH + Theme.rowGap) - Theme.rowGap)

        var captureTop = headerTop + headerHeight * 0.24
        var captureBottom = isGrid
            ? (undisplacedBottom + 6)
            : (undisplacedBottom + (isActiveDropTarget ? (Theme.rowH + Theme.rowGap + 8) : 6))

        return {
            valid: true,
            groupId: gid,
            headerRowKey: headerRowKey,
            isPinned: headerPinned,
            viewMode: viewMode,
            isGrid: isGrid,
            startIdx: startIdx,
            endIdx: endIdx,
            headerTop: headerTop,
            headerHeight: headerHeight,
            undisplacedBottom: undisplacedBottom,
            captureTop: captureTop,
            captureBottom: captureBottom
        }
    }

    // Hit-test pointer coordinates against expanded folder containers using undisplaced geometry.
    // Eliminates inter-row gap dead zones and 60Hz displacement oscillation cleanly (RAV-32).
    function hitTestExpandedFolderAt(localX, localY, activeDragFolderId) {
        if (localX < 0 || localY < 0 || localX > width || localY > height)
            return { valid: false }

        var contentY = localY + listView.contentY
        var matchedSpan = null

        var trySpan = function(span) {
            if (span && span.valid && contentY >= span.captureTop && contentY <= span.captureBottom)
                return span
            return null
        }

        // Priority to the currently-targeted folder so moving into its opened bottom drop slot
        // stays locked smoothly without flickering to adjacent rows beneath the folder.
        if (activeDragFolderId && activeDragFolderId.length > 0)
            matchedSpan = trySpan(expandedFolderSpan(activeDragFolderId, true))

        if (!matchedSpan) {
            for (var i = 0; i < listModel.count; ++i) {
                var mi = listModel.index(i, 0)
                if (String(listModel.data(mi, SidebarListModel.KindRole)) !== "group")
                    continue
                if (Number(listModel.data(mi, SidebarListModel.DepthRole)) !== 0)
                    continue
                if (!Boolean(listModel.data(mi, SidebarListModel.IsExpandedRole)))
                    continue
                var gid = String(listModel.data(mi, SidebarListModel.GroupIdRole) || "")
                var candidate = trySpan(expandedFolderSpan(gid, gid === activeDragFolderId))
                if (candidate) {
                    matchedSpan = candidate
                    break
                }
            }
        }

        if (!matchedSpan)
            return { valid: false }

        // RAV-43 §4.5: Tile Grid folders never open a list displacement slot (insertRowIdx == -1).
        // RAV-53: they open a ghost slot between their tiles instead (FolderTileGrid.slotHitAt,
        // TileReflow.js); the tile it lands next to gives anchorTabId + gridEdgeRowKey/gridEdge.
        if (matchedSpan.isGrid) {
            var res = { slot: -1, stackIndex: -1, anchorTabId: -1, insertAfter: false, anchorRowKey: "", edge: "" }
            var gridItem = rowItemForTileGrid(matchedSpan.groupId)
            if (gridItem && gridItem.count > 0) {
                var prevSlot = (activeDragFolderId === matchedSpan.groupId) ? sidebarList.gridSlotIndex : -1
                var gp = sidebarList.mapToItem(gridItem, localX, localY)
                res = gridItem.slotHitAt(gp.x, gp.y, prevSlot,
                    contentY < matchedSpan.headerTop + matchedSpan.headerHeight)
            }

            return {
                valid: true,
                groupId: matchedSpan.groupId,
                headerRowKey: matchedSpan.headerRowKey,
                isPinned: matchedSpan.isPinned,
                startIdx: matchedSpan.startIdx,
                endIdx: matchedSpan.endIdx,
                insertRowIdx: -1,
                anchorTabId: res.anchorTabId,
                insertAfter: res.insertAfter,
                gridEdgeRowKey: res.anchorRowKey,
                gridEdge: res.edge,
                gridSlot: res.slot
            }
        }

        // Compute monotonic insertion slot against undisplaced child midpoints, reading the pointer
        // where the rows are drawn (restContentY)
        var restY = restContentY(contentY)
        var insertRowIdx = matchedSpan.startIdx + 1
        var anchorTabId = -1
        var insertAfter = false

        if (matchedSpan.endIdx > matchedSpan.startIdx) {
            var placed = false
            for (var c = matchedSpan.startIdx + 1; c <= matchedSpan.endIdx; ++c) {
                var cItem = listView.itemAtIndex(c)
                var cTop = cItem ? cItem.y : (c * (Theme.rowH + Theme.rowGap))
                var cH = (cItem && cItem.height > 1) ? cItem.height : Theme.rowH
                var cMid = cTop + cH * 0.5
                var cTabId = Number(listModel.data(listModel.index(c, 0), SidebarListModel.TabIdRole))
                if (restY < cMid) {
                    insertRowIdx = c
                    anchorTabId = cTabId
                    insertAfter = false
                    placed = true
                    break
                }
            }
            if (!placed) {
                insertRowIdx = matchedSpan.endIdx + 1
                anchorTabId = Number(listModel.data(listModel.index(matchedSpan.endIdx, 0), SidebarListModel.TabIdRole))
                insertAfter = true
            }
        }

        return {
            valid: true,
            groupId: matchedSpan.groupId,
            headerRowKey: matchedSpan.headerRowKey,
            isPinned: matchedSpan.isPinned,
            startIdx: matchedSpan.startIdx,
            endIdx: matchedSpan.endIdx,
            insertRowIdx: insertRowIdx,
            anchorTabId: anchorTabId,
            insertAfter: insertAfter,
            gridEdgeRowKey: "",
            gridEdge: "",
            gridSlot: -1
        }
    }

    // RAV-53: while a drop slot is open the rows from the slot on are drawn a row lower, so hit
    // tests read the pointer where the rows are drawn: over the slot itself it keeps the slot (the
    // top of the row the slot opened before); below it, it reads the row the pointer is over, not
    // the one that would be there at rest. Takes and gives list content y.
    function restContentY(contentY) {
        if (!dropSlotActive)
            return contentY
        var gapTop = dropGapY(dragFolderInsertIndex, _layoutRevision)
        var room = Theme.rowH + Theme.rowGap
        if (contentY >= gapTop + room)
            return contentY - room
        if (contentY >= gapTop)
            return gapTop + 1
        return contentY
    }

    // Hit-test a point in sidebarList local coordinates for drag-and-drop (§3.6, RAV-29, RAV-32).
    function hitTestLocal(localX, localY) {
        if (sidebarList.arrivingProxyActive)
            sidebarList.finishDeferredSpaceArrival()
        if (localX < 0 || localY < 0 || localX > width || localY > height)
            return { kind: "none", index: -1, rowKey: "", tabId: -1, groupId: "", depth: 0, isPinned: false, isExpanded: true, isStack: false, stackId: "", splitGroupId: "", splitPaneCount: 0, relX: 0.5, relY: 0.5, zone: "none", aboveDivider: false }

        var contentY = restContentY(localY + listView.contentY)
        var clampedX = Math.max(4, Math.min(localX, listView.width - 4))
        var idx = listView.indexAt(clampedX, contentY)
        // Bridge 2-4px Theme.rowGap spacing between adjacent rows so pointer sweeps never hit a "-1" dead zone!
        if (idx < 0 && listModel.count > 0) {
            var bestDist = Theme.rowGap + 2
            for (var r = 0; r < listModel.count; ++r) {
                var rItem = listView.itemAtIndex(r)
                if (!rItem)
                    continue
                var rTop = rItem.y
                var rBot = rItem.y + rItem.height
                if (contentY >= rTop && contentY <= rBot) {
                    idx = r
                    break
                }
                var dist = contentY < rTop ? (rTop - contentY) : (contentY - rBot)
                if (dist <= bestDist) {
                    bestDist = dist
                    idx = r
                }
            }
        }
        var dividerIdx = -1
        for (var i = 0; i < listModel.count; ++i) {
            var mi = listModel.index(i, 0)
            if (String(listModel.data(mi, SidebarListModel.KindRole)) === "divider") {
                dividerIdx = i
                break
            }
        }

        if (idx < 0) {
            var dividerItem = dividerIdx >= 0 ? listView.itemAtIndex(dividerIdx) : null
            var aboveDiv = dividerItem ? (contentY < dividerItem.y) : false
            return { kind: "empty", index: -1, rowKey: "", tabId: -1, groupId: "", depth: 0, isPinned: aboveDiv, isExpanded: true, isStack: false, stackId: "", splitGroupId: "", splitPaneCount: 0, relX: 0.5, relY: 0.5, zone: "none", aboveDivider: aboveDiv }
        }

        var modelIdx = listModel.index(idx, 0)
        var kind = String(listModel.data(modelIdx, SidebarListModel.KindRole) || "")
        var rowKey = String(listModel.data(modelIdx, SidebarListModel.RowKeyRole) || "")
        var tid = Number(listModel.data(modelIdx, SidebarListModel.TabIdRole))
        var gid = String(listModel.data(modelIdx, SidebarListModel.GroupIdRole) || "")
        var rowDepth = Number(listModel.data(modelIdx, SidebarListModel.DepthRole))
        var pinned = Boolean(listModel.data(modelIdx, SidebarListModel.IsPinnedRole))
        var expanded = Boolean(listModel.data(modelIdx, SidebarListModel.IsExpandedRole))
        var stacked = Boolean(listModel.data(modelIdx, SidebarListModel.IsStackRole))
        var sid = String(listModel.data(modelIdx, SidebarListModel.StackIdRole) || "")
        var sgId = String(listModel.data(modelIdx, SidebarListModel.SplitGroupIdRole) || "")
        var sPanes = listModel.data(modelIdx, SidebarListModel.SplitPanesRole)
        var sPaneCount = (sPanes && sPanes.length !== undefined) ? Number(sPanes.length) : 0

        var zone = "center"
        var relX = 0.5
        var relY = 0.5
        var inTileGrid = false
        var gridGroupId = ""
        var gridSlot = -1
        var gridEmpty = false
        var item = listView.itemAtIndex(idx)
        if (kind === "tileGrid" && item && typeof item.hitTestTile === "function") {
            inTileGrid = true
            gridGroupId = gid
            var ptInGrid = sidebarList.mapToItem(item, localX, localY)
            var tileHit = item.hitTestTile(ptInGrid.x, ptInGrid.y)
            gridSlot = tileHit.slotIndex
            gridEmpty = (tileHit.slotIndex < 0)
            if (tileHit.slotIndex >= 0) {
                kind = tileHit.kind
                tid = tileHit.tabId
                rowKey = tileHit.rowKey
                pinned = tileHit.isPinned
                stacked = tileHit.isStack
                sid = tileHit.stackId
                sgId = tileHit.splitGroupId
                sPaneCount = tileHit.splitPaneCount
                relX = tileHit.relX
                relY = tileHit.relY
                zone = tileHit.zone
            } else {
                zone = "empty"
            }
        } else {
            if (item && item.height > 1) {
                relY = Math.max(0.0, Math.min(1.0, (contentY - item.y) / item.height))
                // The middle half is the split or stack target, as on tiles (RAV-263).
                if (relY < 0.25)
                    zone = "top"
                else if (relY > 0.75)
                    zone = "bottom"
            }
            if (item && item.width > 1)
                relX = Math.max(0.0, Math.min(1.0, (localX - item.x) / item.width))
        }

        return {
            kind: kind,
            index: idx,
            rowKey: rowKey,
            tabId: tid,
            groupId: gid,
            depth: rowDepth,
            isPinned: pinned,
            isExpanded: expanded,
            isStack: stacked,
            stackId: sid,
            splitGroupId: sgId,
            splitPaneCount: sPaneCount,
            relX: relX,
            relY: relY,
            zone: zone,
            aboveDivider: dividerIdx >= 0 ? (idx < dividerIdx) : pinned,
            inTileGrid: inTileGrid,
            gridGroupId: gridGroupId,
            gridSlot: gridSlot,
            gridEmpty: gridEmpty
        }
    }

    // Auto-scroll when pointer approaches within 32px of list top/bottom edges (§3.6).
    function applyDragAutoScroll(localY, dtSec) {
        if (listView.contentHeight <= listView.height)
            return
        var edge = 32
        var speed = 0
        if (localY >= 0 && localY < edge) {
            speed = -900 * ((edge - localY) / edge)
        } else if (localY > listView.height - edge && localY <= listView.height) {
            speed = 900 * ((localY - (listView.height - edge)) / edge)
        }
        if (speed !== 0) {
            var maxY = Math.max(0, listView.contentHeight - listView.height)
            listView.contentY = Math.max(0, Math.min(maxY, listView.contentY + speed * dtSec))
        }
    }

    function rowInfoFromListModel(tabId, isStack, stackId) {
        var idx = listModel.rowIndexForTab(tabId)
        var info = {
            tabId: tabId,
            isStack: Boolean(isStack),
            stackId: stackId ? String(stackId) : "",
            isPinned: false,
            isMuted: false,
            isLoaded: true,
            isActive: false,
            isDraft: false,
            agentTakenOver: false,
            lifecycleState: "awake",
            groupId: "",
            url: ""
        }
        if (idx >= 0) {
            var modelIdx = listModel.index(idx, 0)
            var rowKind = String(listModel.data(modelIdx, SidebarListModel.KindRole) || "")
            if (rowKind === "tab") {
                info.isPinned = Boolean(listModel.data(modelIdx, SidebarListModel.IsPinnedRole))
                info.isMuted = Boolean(listModel.data(modelIdx, SidebarListModel.IsMutedRole))
                info.isLoaded = Boolean(listModel.data(modelIdx, SidebarListModel.IsLoadedRole))
                info.isActive = Boolean(listModel.data(modelIdx, SidebarListModel.IsActiveRole))
                info.isDraft = Boolean(listModel.data(modelIdx, SidebarListModel.IsDraftRole))
                info.agentTakenOver = Boolean(listModel.data(modelIdx, SidebarListModel.AgentTakenOverRole))
                info.lifecycleState = String(listModel.data(modelIdx, SidebarListModel.LifecycleStateRole) || "awake")
                info.isStack = info.isStack || Boolean(listModel.data(modelIdx, SidebarListModel.IsStackRole))
                info.groupId = String(listModel.data(modelIdx, SidebarListModel.GroupIdRole) || "")
                info.url = String(listModel.data(modelIdx, SidebarListModel.UrlRole) || "")
            } else if (rowKind === "tileGrid") {
                var tile = rowItemForTab(tabId)
                if (tile) {
                    info.isPinned = Boolean(tile.isPinned)
                    info.isMuted = Boolean(tile.isMuted)
                    info.isLoaded = Boolean(tile.isLoaded)
                    info.isActive = Boolean(tile.isActive)
                    info.agentTakenOver = Boolean(tile.agentTakenOver)
                    info.lifecycleState = String(tile.lifecycleState || "awake")
                    info.isStack = info.isStack || Boolean(tile.isStack)
                    info.stackId = info.stackId.length > 0 ? info.stackId : String(tile.stackId || "")
                    info.groupId = String(tile.groupId || "")
                    info.url = String(tile.url || "")
                }
            }
        }
        return info
    }

    function openTabContextMenu(tabId, isStack, stackId, localX, localY, anchorItem) {
        openTabContextMenuFor(rowInfoFromListModel(tabId, isStack, stackId), localX, localY, anchorItem)
    }

    function openTabContextMenuFor(info, localX, localY, anchorItem) {
        if (!sidebarList.tabManager || !info)
            return

        var tabId = Number(info.tabId)
        var isStack = Boolean(info.isStack)
        var stackId = String(info.stackId || "")

        if (isStack && stackId.length > 0) {
            sidebarList.lastFocusedGroupId = ""
            sidebarList.sidebarRowInteracted("stack", stackId)
            tabContextMenu.targetTabId = tabId
            tabContextMenu.targetPinned = true
            tabContextMenu.targetStackId = stackId
            tabContextMenu.targetAnchor = anchorItem
            var stackItems = [
                { id: "open-stack", label: qsTr("Show stacked tabs") },
                { id: "rename-stack", label: qsTr("Rename stack…"), shortcut: "F2" },
                { id: "unstack-all", label: qsTr("Unstack all") }
            ]
            var stackMoveSub = buildMoveSpaceSubmenu("stack", stackId, "move-stack-space:")
            if (stackMoveSub.length > 0)
                stackItems.push({ id: "move-space", label: qsTr("Move stack to Space"), submenu: stackMoveSub })
            stackItems.push({ separator: true })
            stackItems.push({ id: "close-stack", label: qsTr("Close all tabs in stack"), destructive: true })
            tabContextMenu.menuItems = stackItems
            tabContextMenu.openAt(anchorItem, localX, localY)
            return
        }

        sidebarList.lastFocusedGroupId = ""
        sidebarList.sidebarRowInteracted("tab", "")

        var isPinned = Boolean(info.isPinned)
        var isMuted = Boolean(info.isMuted)
        var isLoadedRow = info.isLoaded !== undefined ? Boolean(info.isLoaded) : true
        var isAgentTakenOverRow = Boolean(info.agentTakenOver)
        var isStackedRow = Boolean(isStack)
        var currentGroupId = String(info.groupId || "")
        var rowUrl = String(info.url || "")

        var isInternalRow = rowUrl.toLowerCase().indexOf("ravel://") === 0
        var items = []
        if (!sidebarList.organizerMode && !isStackedRow) {
            items.push({ id: "split-new", label: qsTr("Split View with new tab"), shortcut: "Ctrl+Alt+S" })
            if (RavelConfig.peekEnabled) {
                if (isInternalRow)
                    items.push({ id: "open-in-mini-ravel", label: qsTr("Open in Mini Ravel") })
                else
                    items.push({ id: "open-in-peek", label: qsTr("Open in Mini Ravel") })
            }
            if (!isInternalRow) {
                var rowHost = FallbackLauncher.hostForUrl(rowUrl)
                if (rowHost.length > 0) {
                    items.push({ id: "open-in-fallback", label: qsTr("Open in Fallback Browser"), shortcut: "Ctrl+Shift+F" })
                    var alreadyFallback = FallbackLauncher.matchesConfiguredDomain(rowUrl)
                    if (sidebarList.tabManager.sessionJarForWorkspace(sidebarList.tabManager.workspaceIdForTab(tabId)) === "shared") {
                        items.push({
                            id: "toggle-fallback-domain",
                            label: alreadyFallback
                                ? qsTr("Stop opening %1 in Fallback").arg(rowHost)
                                : qsTr("Always open %1 in Fallback").arg(rowHost)
                        })
                    }
                }
            }
            items.push({ separator: true })
        }
        items.push({ id: "essential", label: qsTr("Add to Essentials") })
        items.push({ id: "pin", label: isPinned ? qsTr("Unpin tab") : qsTr("Pin tab") })
        items.push({ id: "new-group", label: qsTr("Add to new folder"), shortcut: "Ctrl+G" })

        var moveSpaceSub = buildMoveSpaceSubmenu("tab", tabId, "move-space:")
        if (moveSpaceSub.length > 0)
            items.push({ id: "move-space", label: qsTr("Move to Space"), submenu: moveSpaceSub })

        var groups = sidebarList.tabManager.groupsForPicker(sidebarList.workspaceId)
        var moveChoices = []
        for (var i = 0; i < groups.length; ++i) {
            var g = groups[i]
            if (g.groupId === currentGroupId)
                continue
            moveChoices.push({
                id: "move:" + g.groupId,
                label: g.name,
                dotColor: g.color,
                indent: true
            })
        }
        if (moveChoices.length > 0) {
            items.push({ separator: true })
            items.push({ header: qsTr("Move to folder") })
            for (var j = 0; j < moveChoices.length; ++j)
                items.push(moveChoices[j])
        }

        if (currentGroupId.length > 0)
            items.push({ id: "remove-from-group", label: qsTr("Remove from folder") })

        if (!sidebarList.organizerMode && !isInternalRow) {
            items.push({ separator: true })
            if (!isStackedRow && !Boolean(info.isDraft) && rowUrl.length > 0 && rowUrl !== "about:blank") {
                var onStart = sidebarList.tabManager.isUrlOnStartPage(rowUrl)
                items.push({
                    id: onStart ? "remove-start-page" : "add-start-page",
                    label: onStart ? qsTr("Remove from start page") : qsTr("Add to start page")
                })
            }
            items.push({ id: "duplicate", label: qsTr("Duplicate tab") })
            items.push({ id: "mute", label: isMuted ? qsTr("Unmute tab") : qsTr("Mute tab") })
        }
        items.push({ separator: true })
        if (!sidebarList.organizerMode && !isStackedRow && !isInternalRow)
            items.push(SleepMenu.parentRow("tab", tabId, TabLifecycleManager.tabSleepInfo(tabId)))
        if (sharing && !sidebarList.organizerMode && !isStackedRow && !isInternalRow) {
            const member = sharing.tab(tabId)
            sharing.addRows(items, tabContextMenu, member.shared || member.paused ? member.target : "tab:" + tabId, "", "tab:" + tabId)
        }
        if (!sidebarList.organizerMode && sidebarList.sharing && !isStackedRow && !isInternalRow && isAgentTakenOverRow)
            items.push({ id: "allow-agent-again", label: qsTr("Allow assistant on this tab again") })
        if (!isStackedRow && isLoadedRow && !isInternalRow) {
            if (TabLifecycleManager.tabShowsFormResult(tabId)) {
                // A page reached by sending a form: say what coming back will do before unloading.
                items.push({ id: "unload-ask", label: qsTr("Unload tab"), submenu: [
                    { caption: qsTr("This page came from a form.") },
                    { caption: qsTr("Coming back reloads it without sending the form again.") },
                    { id: "unload", label: qsTr("Unload anyway"), icon: IconSet.unload }
                ] })
            } else {
                items.push({ id: "unload", label: qsTr("Unload tab") })
            }
        }
        items.push({ id: "close", label: qsTr("Close tab"), destructive: true })

        tabContextMenu.targetTabId = tabId
        tabContextMenu.targetPinned = isPinned
        tabContextMenu.targetStackId = ""
        tabContextMenu.targetUrl = rowUrl
        tabContextMenu.targetAnchor = anchorItem
        tabContextMenu.menuItems = items
        tabContextMenu.openAt(anchorItem, localX, localY)
    }

    function openSplitContextMenu(splitGroupId, paneTabId, paneIndex, localX, localY, anchorItem) {
        if (!sidebarList.tabManager || splitGroupId.length === 0)
            return
        sidebarList.lastFocusedGroupId = ""
        sidebarList.sidebarRowInteracted("tab", "")

        var rowIdx = listModel.rowIndexForSplitGroup(splitGroupId)
        var paneLoaded = true
        var split = sidebarList.tabManager.splitInfo(paneTabId)
        var paneCount = Number(split.count || 2)
        if (rowIdx >= 0) {
            var modelIdx = listModel.index(rowIdx, 0)
            var panes = listModel.data(modelIdx, SidebarListModel.SplitPanesRole)
            if (panes && panes.length !== undefined) {
                if (paneIndex >= 0 && paneIndex < panes.length && panes[paneIndex].isLoaded !== undefined)
                    paneLoaded = Boolean(panes[paneIndex].isLoaded)
            }
        }

        // RAV-264: everything the hover card has, in the same words.
        var items = []
        items.push({ id: "pin-split", label: split.pinned ? qsTr("Unpin split") : qsTr("Pin split") })
        if (!sidebarList.organizerMode && paneCount < 4)
            items.push({ id: "split-new", label: qsTr("Add a tab"), shortcut: "Ctrl+Alt+S" })
        items.push({ id: "unsplit-pane", label: qsTr("Take out") })
        items.push({ separator: true })
        if (!sidebarList.organizerMode) {
            if (paneCount > 2) {
                items.push({ id: "move-left", label: qsTr("Move left"), shortcut: "Ctrl+Alt+Shift+[", enabled: Boolean(split.left) })
                items.push({ id: "move-right", label: qsTr("Move right"), shortcut: "Ctrl+Alt+Shift+]", enabled: Boolean(split.right) })
                if (split.shape === "both") {
                    items.push({ id: "move-up", label: qsTr("Move up"), shortcut: "Ctrl+Alt+Shift+PgUp", enabled: Boolean(split.up) })
                    items.push({ id: "move-down", label: qsTr("Move down"), shortcut: "Ctrl+Alt+Shift+PgDown", enabled: Boolean(split.down) })
                }
            } else {
                items.push({ id: "swap-sides", label: SplitWords.swap(split.shape) })
            }
            if (split.uneven)
                items.push({ id: "even-widths", label: SplitWords.even(split.shape) })
            items.push({ separator: true })
        }
        var splitMoveSub = buildMoveSpaceSubmenu("split", splitGroupId, "move-split-space:")
        if (splitMoveSub.length > 0) {
            items.push({ id: "move-split-space", label: qsTr("Move split to Space"), submenu: splitMoveSub })
            if (paneTabId >= 0) {
                var paneMoveSub = buildMoveSpaceSubmenu("split", splitGroupId, "move-pane-space:")
                items.push({ id: "move-pane-space", label: qsTr("Move this tab to Space"), submenu: paneMoveSub })
            }
            items.push({ separator: true })
        }
        if (paneLoaded)
            items.push({ id: "unload-pane", label: qsTr("Unload this tab") })
        items.push({ id: "close-pane", label: qsTr("Close this tab") })
        items.push({ separator: true })
        items.push({ id: "close-split", label: qsTr("Close split"), destructive: true })

        splitContextMenu.targetSplitGroupId = splitGroupId
        splitContextMenu.targetPaneTabId = paneTabId
        splitContextMenu.targetPinned = Boolean(split.pinned)
        splitContextMenu.targetAnchor = anchorItem
        splitContextMenu.menuItems = items
        splitContextMenu.openAt(anchorItem, localX, localY)
    }

    function openGroupContextMenu(groupId, localX, localY, anchorItem) {
        if (!sidebarList.tabManager)
            return
        var idx = listModel.rowIndexForGroup(groupId)
        var isPinned = false
        var viewMode = "list"
        var activeColor = Qt.rgba(0, 0, 0, 0)
        if (idx >= 0) {
            var modelIdx = listModel.index(idx, 0)
            isPinned = Boolean(listModel.data(modelIdx, SidebarListModel.IsPinnedRole))
            viewMode = String(listModel.data(modelIdx, SidebarListModel.ViewModeRole) || "list")
            var c = listModel.data(modelIdx, SidebarListModel.GroupColorRole)
            if (c)
                activeColor = c
        }

        var items = [
            { id: "rename", label: qsTr("Rename"), shortcut: "F2" },
            { separator: true },
            { header: qsTr("Color") },
            {
                swatches: [
                    { color: "", label: qsTr("Default") },
                    { color: "#7AA2F7", label: qsTr("Blue") },
                    { color: "#9ECE6A", label: qsTr("Green") },
                    { color: "#E0AF68", label: qsTr("Amber") },
                    { color: "#F7768E", label: qsTr("Rose") },
                    { color: "#BB9AF7", label: qsTr("Purple") },
                    { color: "#7DCFFF", label: qsTr("Teal") }
                ],
                activeColor: activeColor
            },
            { separator: true }
        ]
        if (!sidebarList.organizerMode)
            items.push({ id: "new-tab-in-group", label: qsTr("New tab in folder") })
        items.push({
            id: "toggle-view-mode",
            label: viewMode === "grid" ? qsTr("Switch to List View") : qsTr("Switch to Tile Grid")
        })
        items.push({ id: "pin-group", label: isPinned ? qsTr("Unpin folder") : qsTr("Pin folder") })
        items.push(SleepMenu.parentRow("group", groupId, TabLifecycleManager.groupSleepInfo(groupId)))
        if ((isPinned || (sidebarList.tabManager && sidebarList.tabManager.isAutomationWorkspace(sidebarList.workspaceId))) && sharing)
            sharing.addRows(items, groupContextMenu, "folder:" + groupId, "")
        var grpMoveSub = buildMoveSpaceSubmenu("group", groupId, "move-group-space:")
        if (grpMoveSub.length > 0)
            items.push({ id: "move-space", label: qsTr("Move folder to Space"), submenu: grpMoveSub })
        items.push({ separator: true })
        items.push({ id: "close-group", label: qsTr("Close folder"), destructive: true })

        groupContextMenu.targetGroupId = groupId
        groupContextMenu.targetPinned = isPinned
        groupContextMenu.targetTitle = groupTitleById(groupId)
        groupContextMenu.targetAnchor = anchorItem
        groupContextMenu.menuItems = items
        groupContextMenu.openAt(anchorItem, localX, localY)
    }

    function archiveAfterDisplayLabel(code) {
        if (code === "12h")
            return qsTr("12h")
        if (code === "24h")
            return qsTr("24h")
        if (code === "7d")
            return qsTr("7d")
        if (code === "30d")
            return qsTr("30d")
        return qsTr("Never")
    }

    function buildTodayMenuItems() {
        if (!sidebarList.tabManager)
            return []
        var sortMode = sidebarList.tabManager.todaySortMode
        var archiveSetting = RavelConfig.archiveAfter
        var closeBehavior = RavelConfig.closeButtonBehavior
        var showActiveClose = RavelConfig.showCloseOnActive
        return [
            { id: "new-group", label: qsTr("New folder"), shortcut: "Ctrl+G" },
            { id: "tidy", label: qsTr("Tidy Today tabs") },
            { id: "clear", label: qsTr("Clear unpinned tabs"), destructive: true },
            { separator: true },
            { id: "archived-tabs", label: qsTr("Archived tabs…") },
            {
                id: "archive-after",
                label: qsTr("Archive after: %1").arg(archiveAfterDisplayLabel(archiveSetting)),
                submenu: [
                    { id: "archive-after:12h", label: qsTr("12 hours"), checked: archiveSetting === "12h", keepOpen: true },
                    { id: "archive-after:24h", label: qsTr("24 hours"), checked: archiveSetting === "24h", keepOpen: true },
                    { id: "archive-after:7d", label: qsTr("7 days"), checked: archiveSetting === "7d", keepOpen: true },
                    { id: "archive-after:30d", label: qsTr("30 days"), checked: archiveSetting === "30d", keepOpen: true },
                    { id: "archive-after:never", label: qsTr("Never"), checked: archiveSetting === "never", keepOpen: true }
                ]
            },
            SleepMenu.parentRow("kind", "today", TabLifecycleManager.kindSleepInfo("today"),
                                qsTr("Sleep: Today tabs"), "sleep-menu-today"),
            {
                id: "tab-close-behavior",
                label: qsTr("Tab close button"),
                submenu: [
                    { id: "close-behavior:unload-then-close", label: qsTr("Unload (–) then close (×)"), checked: closeBehavior === "unload-then-close", keepOpen: true },
                    { id: "close-behavior:close", label: qsTr("Close directly (×)"), checked: closeBehavior === "close", keepOpen: true },
                    { separator: true },
                    { id: "toggle-show-close-active", label: qsTr("Show on active tab"), checked: showActiveClose, keepOpen: true }
                ]
            },
            { separator: true },
            { header: qsTr("Sort by") },
            { id: "sort:manual", label: qsTr("Manual"), checked: sortMode === "manual", keepOpen: true },
            { id: "sort:recent", label: qsTr("Recent"), checked: sortMode === "recent", keepOpen: true },
            { id: "sort:domain", label: qsTr("Domain"), checked: sortMode === "domain", keepOpen: true }
        ]
    }

    function refreshTodayMenuItems() {
        if (todayMenu.visible)
            todayMenu.menuItems = buildTodayMenuItems()
    }

    function openTodayMenu(localX, localY, anchorItem) {
        if (!sidebarList.tabManager)
            return
        todayMenu.menuItems = buildTodayMenuItems()
        todayMenu.sourceSpaceId = sidebarList.tabManager.activeWorkspaceId
        todayMenu.openAt(anchorItem, localX, localY)
    }

    SidebarListModel {
        id: listModel
        objectName: sidebarList.modelObjectName
        active: !sidebarList.modelPaused && !sidebarList.arrivingProxyActive
        deferWorkspaceChanges: sidebarList.deferWorkspaceChanges
        tabManager: sidebarList.tabManager
        workspaceId: sidebarList.workspaceId
    }

    Connections {
        target: listModel
        function onRowsInserted(parent, first, last) {
            if (!sidebarList._bulk)
                sidebarList._noteInserted(first, last)
            sidebarList.bumpLayoutRevision()
        }
        function onRowsAboutToBeRemoved(parent, first, last) {
            if (!sidebarList._bulk)
                sidebarList._noteAboutToRemove(first, last)
        }
        function onRowsRemoved() {
            sidebarList.clearStaleRenamingGroup()
            sidebarList.bumpLayoutRevision()
        }
        function onRowsAboutToBeMoved(parent, start, end) {
            if (!sidebarList._bulk)
                sidebarList._noteAboutToMove(start, end)
        }
        function onRowsMoved() {
            if (!sidebarList._bulk)
                sidebarList._noteMoved()
            sidebarList.bumpLayoutRevision()
        }
        function onDataChanged(topLeft, bottomRight, roles) {
            if (!sidebarList._bulk && roles && roles.indexOf(SidebarListModel.IsExpandedRole) >= 0) {
                for (var r = topLeft.row; r <= bottomRight.row; ++r) {
                    if (String(listModel.data(listModel.index(r, 0), SidebarListModel.KindRole) || "") === "group")
                        sidebarList._noteExpandedChanged(r)
                }
            }
            sidebarList.bumpLayoutRevision()
        }
        function onModelAboutToBeReset() {
            sidebarList._beginBulk()
        }
        function onModelReset() {
            sidebarList.clearStaleRenamingGroup()
            sidebarList.clearRowHover()
            sidebarList.bumpLayoutRevision()
            activePill.reset()
        }
        // The list now shows another Space: its active row is a fresh start, not a glide, and its
        // rows arrive without list motion (RAV-53 batch 2).
        function onWorkspaceIdChanged() {
            listPress.drop()
            sidebarList._resetScrollOnBulk = true
            sidebarList._beginBulk()
            activePill.reset()
        }
    }

    // RAV-53 item 14: when the active tab changes to a row outside the list's view (Ctrl+Tab, a
    // palette pick, a background tab Ravel reveals), scroll just enough to show the whole row over
    // listMove (220 ms snappy); never when it's already in view. More than two views away: jump to
    // one view away first, then glide. Reduced and Off: at once. Not during a Space switch, a drag,
    // or in the Space organizer.
    Connections {
        target: sidebarList.tabManager
        function onPrivateSessionReset() { sidebarList.clearMenuTargets() }
        function onActiveWorkspaceChanged() {
            // A color refresh also signals activeWorkspaceChanged. Only the Today
            // settings menu can stay up, and only in the Space that opened it.
            sidebarList.clearMenuTargets(todayMenu.sourceSpaceId === sidebarList.tabManager.activeWorkspaceId)
        }
        function onBrowsingDataCleared() { sidebarList.clearMenuTargets() }
        function onActiveTabChanged() {
            if (!sidebarList.organizerMode)
                Qt.callLater(sidebarList.revealActiveRow)
        }
        function onTabSpawnedInBackground(spawnedId) {
            if (sidebarList.arrivingProxyActive)
                return
            var row = sidebarList.rowItemForTab(spawnedId)
            if (row && !row.pooled && row.triggerLandingGlow)
                row.triggerLandingGlow()
        }
    }

    function revealActiveRow() {
        if (!sidebarList.tabManager || sidebarList._bulk || sidebarList.arrivingProxyActive || sidebarList.organizerMode
                || sidebarList.draggingTabId >= 0 || sidebarList.draggingStackId.length > 0
                || sidebarList.draggingSplitGroupId.length > 0 || sidebarList.draggingGroupId.length > 0
                || !sidebarList.visible || listView.height <= 0)
            return
        var tid = sidebarList.tabManager.activeTabId
        if (tid < 0)
            return
        listView.forceLayout()
        var idx = listModel.rowIndexForTab(tid)
        if (idx < 0)
            return
        var top, bottom
        var item = sidebarList.rowItemForTab(tid)
        if (item && sidebarList.rowHoldsTab(item, tid)) {
            var p = item.mapToItem(listView.contentItem, 0, 0)
            top = p.y
            bottom = p.y + item.height
        } else {
            // Not made yet (far off screen): let the view say where the row would be.
            var keepY = listView.contentY
            listView.positionViewAtIndex(idx, ListView.Contain)
            var made = sidebarList.rowItemForTab(tid)
            if (!made) {
                listView.contentY = keepY
                return
            }
            var q = made.mapToItem(listView.contentItem, 0, 0)
            top = q.y
            bottom = q.y + made.height
            listView.contentY = keepY
        }
        var viewTop = listView.contentY
        var viewBottom = viewTop + listView.height
        var target
        if (top < viewTop)
            target = top
        else if (bottom > viewBottom)
            target = bottom - listView.height
        else
            return // already in view
        var minY = listView.originY
        var maxY = Math.max(minY, listView.originY + listView.contentHeight - listView.height)
        target = Math.max(minY, Math.min(maxY, target))
        revealScroll.stop()
        if (Motion.reducedMotion) {
            listView.contentY = target
            return
        }
        // Far away: start one view short of the row, so the glide covers a bounded distance.
        var dist = target - listView.contentY
        if (Math.abs(dist) > 2 * listView.height)
            listView.contentY = target - (dist > 0 ? listView.height : -listView.height)
        revealScroll.from = listView.contentY
        revealScroll.to = target
        revealScroll.start()
    }

    NumberAnimation {
        id: revealScroll
        objectName: "sidebarRevealScroll"
        target: listView
        property: "contentY"
        duration: Motion.listMove
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.snappyCurve
    }

    // Shared ListView transitions (gated by listMotionEnabled so Space switches snap cleanly).
    Transition {
        id: addTrans
        enabled: sidebarList.listMotionEnabled
        readonly property string kind: sidebarList.addKindFor(addTrans.ViewTransition.item)
        readonly property bool reduced: Motion.reducedMotion
        SequentialAnimation {
            PropertyAction {
                property: "listFade"
                value: addTrans.kind === "travel" ? 1.0 : 0.0
            }
            PropertyAction {
                property: "listShiftY"
                value: (addTrans.kind === "cascade" && !addTrans.reduced) ? -Motion.folderChildDropPx : 0.0
            }
            PauseAnimation {
                duration: addTrans.reduced ? 0
                    : (addTrans.kind === "cascade"
                        ? sidebarList.addStagger(addTrans.ViewTransition.index, addTrans.ViewTransition.targetIndexes)
                        : (addTrans.kind === "grow" ? Motion.rowFadeDelay : 0))
            }
            ParallelAnimation {
                NumberAnimation {
                    property: "listFade"
                    to: 1.0
                    duration: addTrans.kind === "travel" ? 0
                        : (addTrans.reduced ? Motion.fade(Motion.reducedFade)
                            : (addTrans.kind === "cascade" ? Motion.folderChildIn : Motion.rowFadeIn))
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
                NumberAnimation {
                    property: "listShiftY"
                    to: 0.0
                    duration: (addTrans.kind === "cascade" && !addTrans.reduced) ? Motion.folderChildIn : 0
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }
    }

    Transition {
        id: removeTrans
        enabled: sidebarList.listMotionEnabled
        readonly property string kind: sidebarList.removeKindFor(removeTrans.ViewTransition.item)
        readonly property bool reduced: Motion.reducedMotion
        ParallelAnimation {
            // RAV-399: never over at once. A row that goes in no time (its stand-in flies) made Qt 6.12's ListView
            // skip the next row that leaves in the same change: that one stayed, drawn under the new split's names.
            PauseAnimation { duration: 1 }
            NumberAnimation {
                property: "listFade"
                to: 0.0
                duration: removeTrans.kind === "travel" ? 0
                    : (removeTrans.reduced ? Motion.fade(Motion.reducedFade)
                        : (removeTrans.kind === "cascade" ? Motion.folderChildOut : Motion.rowFadeOut))
                easing.type: Easing.BezierSpline
                easing.bezierCurve: (removeTrans.kind === "cascade" || removeTrans.reduced)
                    ? (removeTrans.reduced ? Motion.emilEaseOut : Motion.easeInCurve)
                    : Motion.leaveCurve
            }
            NumberAnimation {
                property: "listShiftX"
                to: (removeTrans.kind === "fold" && !removeTrans.reduced) ? -Motion.rowSlideOutPx : 0.0
                duration: (removeTrans.kind === "fold" && !removeTrans.reduced) ? Motion.rowFadeOut : 0
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                property: "listShiftY"
                to: (removeTrans.kind === "cascade" && !removeTrans.reduced) ? -Motion.folderChildRisePx : 0.0
                duration: (removeTrans.kind === "cascade" && !removeTrans.reduced) ? Motion.folderChildOut : 0
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }
    }

    Transition {
        id: addDisplacedTrans
        enabled: sidebarList.listMotionEnabled && !Motion.reducedMotion
        readonly property string kind: sidebarList._addDisplaceKind
        NumberAnimation {
            properties: "x,y"
            duration: sidebarList._settleSnaps(addDisplacedTrans.ViewTransition.item) ? 0
                : (addDisplacedTrans.kind === "grow" ? Motion.rowGrow : Motion.listMove)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: addDisplacedTrans.kind === "grow" ? Motion.emilEaseOut : Motion.snappyCurve
        }
    }

    Transition {
        id: removeDisplacedTrans
        enabled: sidebarList.listMotionEnabled
        readonly property string kind: sidebarList._removeDisplaceKind
        readonly property bool reduced: Motion.reducedMotion
        SequentialAnimation {
            PauseAnimation {
                duration: removeDisplacedTrans.reduced
                    ? (removeDisplacedTrans.kind === "travel" ? 0 : Motion.fade(Motion.reducedFade))
                    : (removeDisplacedTrans.kind === "fold" ? Motion.rowFoldDelay : 0)
            }
            NumberAnimation {
                properties: "x,y"
                duration: removeDisplacedTrans.reduced ? 0
                    : (removeDisplacedTrans.kind === "fold" ? Motion.rowFold : Motion.listMove)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: removeDisplacedTrans.kind === "fold" ? Motion.emilEaseOut : Motion.snappyCurve
            }
        }
    }

    Transition {
        id: moveTrans
        enabled: sidebarList.listMotionEnabled && !Motion.reducedMotion
        NumberAnimation {
            properties: "x,y"
            duration: sidebarList._travelClaims(moveTrans.ViewTransition.item) ? 0 : Motion.listMove
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.snappyCurve
        }
    }

    Transition {
        id: moveDisplacedTrans
        enabled: sidebarList.listMotionEnabled && !Motion.reducedMotion
        NumberAnimation {
            properties: "x,y"
            duration: !sidebarList._slotSettling ? Motion.listMove
                : (sidebarList._settleSnaps(moveDisplacedTrans.ViewTransition.item) ? 0 : Motion.gapSlide)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: sidebarList._slotSettling ? Motion.outCubicCurve : Motion.snappyCurve
        }
    }

    // Single clipping container in the sidebar (§5.3). RAV-53 (Erik): it clips above and below
    // for scrolling but reaches out to the sidebar's own edges at the sides, so the active row's
    // pill, its rim and its glow (and a pressed or travelling row) are never cut flat at the
    // list's left or right edge. The list itself keeps its place and width inside it.
    Item {
        id: listClip
        objectName: "tabListClip"
        readonly property int sideRoom: Theme.sidebarPadX
        anchors.fill: parent
        anchors.leftMargin: -sideRoom
        anchors.rightMargin: -sideRoom
        anchors.bottomMargin: stickyBottomNewTabRow.visible ? (Theme.rowH + Theme.rowGap) : 0
        clip: true
        ListView {
            id: listView
            objectName: "tabList"
            anchors.fill: parent
            anchors.leftMargin: listClip.sideRoom
            anchors.rightMargin: listClip.sideRoom
            model: listModel
            spacing: Theme.rowGap
            // listClip does the clipping, wider than the list (see there)
            clip: false
            boundsBehavior: Flickable.StopAtBounds
            cacheBuffer: 400
            // RAV-53 step 0 (RAV-55 finding 3): rows that leave the list go to a pool and come back for
            // the next rows instead of being made again, so a Space switch rebinds rows rather than
            // building 200 new ones. Every row resets its own per-row state on ListView.onPooled /
            // onReused; noteRowPooled() drops what the list and the hover card hold.
            reuseItems: true
            // SidebarList manages focus explicitly on interactive rows (TabGroupSection, etc.)
            // and never uses ListView.currentIndex. Keeping currentIndex at -1 prevents
            // QQuickItemView::updateCurrent() from calling setFocus(true) on unrelated
            // delegates (such as SectionDivider) when kept-visible or folder rows change.
            currentIndex: -1
            keyNavigationEnabled: false
            onContentYChanged: sidebarList.listScrolled()
            onMovementStarted: revealScroll.stop()

            HoverHandler {
                id: listViewHover
                onHoveredChanged: {
                    if (!hovered)
                        sidebarList.clearRowHover()
                }
                onPointChanged: {
                    if (!hovered || sidebarList.dragSuppressHover)
                        return
                    var hitGid = sidebarList.expandedGroupIdAtContentY(point.position.y + listView.contentY)
                    if (hitGid.length > 0) {
                        folderHaloLeaveTimer.stop()
                        if (sidebarList.hoveredGroupId !== hitGid)
                            sidebarList.hoveredGroupId = hitGid
                    }
                }
            }

            // Whole-folder hover halo & drag-into-folder luminous container backdrop (RAV-32).
            // Parented directly to listView.contentItem so it scrolls 1:1 with the rows with zero drift!
            Rectangle {
                id: folderHoverHalo
                readonly property color dropAccent: sidebarList.dragModel && sidebarList.dragModel.shareHint
                    ? Theme.sharingViolet : sidebarList.effectiveAccent
                objectName: "folderHoverHalo"
                parent: listView.contentItem
                z: -12
                enabled: false

                readonly property bool isDragTarget: sidebarList.dragTargetFolderId.length > 0
                    && sidebarList.isGroupExpanded(sidebarList.dragTargetFolderId)
                readonly property string targetGroupId: isDragTarget
                    ? sidebarList.dragTargetFolderId
                    : sidebarList.hoveredGroupId
                readonly property var bounds: sidebarList.expandedGroupBounds(targetGroupId, sidebarList._layoutRevision)

                x: 0
                y: bounds.valid ? bounds.top : 0
                width: listView.width
                height: bounds.valid ? Math.max(Theme.rowH, bounds.bottom - bounds.top) : Theme.rowH
                radius: 10
                color: isDragTarget
                    ? Theme.withA(sidebarList.dropBlocked ? Theme.ink : folderHoverHalo.dropAccent, Theme.dark ? 0.11 : 0.09)
                    : (Theme.dark ? Qt.rgba(1, 1, 1, 0.05) : Qt.rgba(0, 0, 0, 0.045))
                border.width: isDragTarget ? 1.5 : 1
                border.color: isDragTarget
                    ? (sidebarList.dropBlocked ? Theme.inkA(0.25) : Theme.withA(folderHoverHalo.dropAccent, 0.80))
                    : (Theme.dark ? Qt.rgba(1, 1, 1, 0.085) : Qt.rgba(0, 0, 0, 0.08))
                opacity: bounds.valid ? 1.0 : 0.0
                visible: opacity > 0.001

                Behavior on y {
                    enabled: folderHoverHalo.opacity > 0.01 && Motion.scale > 0.0
                    NumberAnimation {
                        duration: Motion.folderDisplacementMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Behavior on height {
                    enabled: folderHoverHalo.opacity > 0.01 && Motion.scale > 0.0
                    NumberAnimation {
                        duration: Motion.folderDisplacementMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Behavior on opacity {
                    enabled: Motion.scale > 0.0
                    OpacityAnimator {
                        duration: folderHoverHalo.bounds.valid ? Motion.hoverInMs : Motion.hoverOutMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Behavior on color {
                    ColorAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Behavior on border.color {
                    ColorAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
            }

            // Insertion slot shown inside the live displaced gap: in a folder (indented, RAV-32) and in the
            // loose list (RAV-53), so every tab drag shows the same slot.
            DropSlot {
                id: folderDropGapIndicator
                objectName: "folderDropGapIndicator"
                parent: listView.contentItem
                z: -8
                readonly property bool activeGap: sidebarList.looseDropSlot
                    || (folderHoverHalo.isDragTarget
                        && sidebarList.dragFolderInsertIndex >= 0
                        && folderHoverHalo.bounds.valid)
                // Loose rows have no indent; folder children sit 14 px in with a 6 px right inset (TabRow).
                readonly property bool loose: sidebarList.looseDropSlot

                shown: activeGap
                blocked: sidebarList.dropBlocked
                accent: sidebarList.effectiveAccent
                // A row's middle is the target (split, or a pinned stack): the slot waits, dimmed.
                dimmed: sidebarList.splitDropTargetRowKey.length > 0
                    || (sidebarList.dropTargetRowKey.indexOf("tab:") === 0 && sidebarList.dropInsertEdge.length === 0)
                slotX: loose ? 0 : 14
                slotY: activeGap ? sidebarList.dropGapY(sidebarList.dragFolderInsertIndex, sidebarList._layoutRevision) : 0
                width: loose ? listView.width : Math.max(20, listView.width - 20)
                height: Theme.rowH
                radius: Theme.radiusRow
            }

            // RAV-53 item 1: the shared active tab pill, under the rows; it glides between them.
            ActiveRowPill {
                id: activePill
                parent: listView.contentItem
                z: -4
                x: 0
                width: listView.width
                frozen: sidebarList.arrivingProxyActive
                accentOverride: sidebarList._frozenLeavingAccent
                activeRowFinder: (function() {
                    return sidebarList.tabManager ? sidebarList.activeRowItem() : null
                })
            }

            // Crisp 2px horizontal reorder / cross-Space insertion line (RAV-47 §4.6)
            Rectangle {
                id: reorderDropLine
                objectName: "reorderDropLine"
                parent: listView.contentItem
                z: 20
                enabled: false
                readonly property Item targetRow: (sidebarList.dropTargetRowKey.length > 0 && sidebarList.dropInsertEdge.length > 0)
                    ? sidebarList.rowItemForKey(sidebarList.dropTargetRowKey)
                    : null
                visible: targetRow !== null
                x: 6
                width: Math.max(20, listView.width - 12)
                height: 2
                radius: 1
                // RAV-53 item 12: the line glides to its new place (insertLineGlide, 90 ms emil) instead of
                // jumping. Relative (§5.1 rule 1): only the offset from where it belongs animates, so a
                // list that moves meanwhile moves the line with it. Reduced and Off: it jumps.
                function _lineYFor(row) {
                    return row
                        ? Math.round(sidebarList.dropInsertEdge === "bottom" ? (row.y + row.height + 1) : (row.y - 2))
                        : 0
                }
                readonly property real baseY: _lineYFor(targetRow)
                property real glideOffset: 0.0
                property real _shownY: -1
                // Where the line was drawn when it last hid. Every pointer move clears the drop target
                // and sets it again, so the line hides and shows within one event; it glides on from here
                // instead of jumping. Forgotten once it stays hidden past that event.
                property real _lastDrawnY: -1
                y: baseY + glideOffset
                function _glideFrom(from) {
                    lineGlide.stop()
                    if (Motion.reducedMotion || Math.abs(from) < 0.01) {
                        reorderDropLine.glideOffset = 0.0
                        return
                    }
                    reorderDropLine.glideOffset = from
                    lineGlide.from = from
                    lineGlide.start()
                }
                function _forgetLastDrawn() {
                    if (!reorderDropLine.visible)
                        reorderDropLine._lastDrawnY = -1
                }
                onBaseYChanged: {
                    if (!reorderDropLine.visible)
                        return
                    var was = reorderDropLine._shownY
                    reorderDropLine._shownY = baseY
                    if (was < 0) {
                        lineGlide.stop()
                        reorderDropLine.glideOffset = 0.0
                        return
                    }
                    reorderDropLine._glideFrom(was + reorderDropLine.glideOffset - baseY)
                }
                onVisibleChanged: {
                    if (!visible) {
                        reorderDropLine._lastDrawnY = reorderDropLine._shownY >= 0
                            ? reorderDropLine._shownY + reorderDropLine.glideOffset : -1
                        lineGlide.stop()
                        reorderDropLine.glideOffset = 0.0
                        reorderDropLine._shownY = -1
                        Qt.callLater(reorderDropLine._forgetLastDrawn)
                    } else {
                        // Read the row, not baseY: baseY may not have caught up with targetRow yet.
                        var y = reorderDropLine._lineYFor(reorderDropLine.targetRow)
                        reorderDropLine._shownY = y
                        var last = reorderDropLine._lastDrawnY
                        reorderDropLine._lastDrawnY = -1
                        reorderDropLine._glideFrom(last >= 0 ? last - y : 0.0)
                    }
                }
                NumberAnimation {
                    id: lineGlide
                    target: reorderDropLine
                    property: "glideOffset"
                    to: 0.0
                    duration: Motion.insertLineGlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
                color: sidebarList.dropBlocked ? Theme.inkA(0.25) : sidebarList.effectiveAccent
            }

            // Double-click empty list space below the last tab opens a new tab (§2.9)
            MouseArea {
                anchors.fill: parent
                z: -20
                onDoubleClicked: sidebarList.newTabRequested()
            }

            // RAV-53 items 5 and 6: rows that arrive and leave. Every row delegate has listFade and
            // listShiftX/Y (its own entrance/exit, so its opacity binding survives); the kind of each
            // row's motion comes from SidebarList's per-burst classifier (addKindFor/removeKindFor).
            //   cascade in  (folder opens):  from 6 px above and transparent, 160 ms emil, staggered
            //                                min(i x 14, 84) ms; rows below move 220 ms snappy
            //   grow        (a new row):     fades in 140 ms emil from +50 ms; rows below 180 ms emil
            //   cascade out (folder closes): fades 90 ms easeIn while rising 4 px; rows below 220 snappy
            //   fold        (a closed row):  fades 120 ms leaveCurve, slides 8 px left (120 emil); rows
            //                                below close the gap from +60 ms over 200 ms emil
            //   travel      (item 8):        hidden at once (the TravelGhost flies); rows 220 snappy
            // This is the design's "displaced" variant of item 6 (the room opens and closes by moving
            // the rows below, rows keep their height): see docs/design/rav-53-motion-audit.md, batch 2.
            // Reduced: fades only (120 ms); rows jump, after the fade when something leaves. Off: none.
            add: Motion.fadesAllowed ? addTrans : null
            remove: Motion.fadesAllowed ? removeTrans : null
            addDisplaced: (Motion.fadesAllowed && !Motion.reducedMotion) ? addDisplacedTrans : null
            removeDisplaced: Motion.fadesAllowed ? removeDisplacedTrans : null
            move: (Motion.fadesAllowed && !Motion.reducedMotion) ? moveTrans : null
            moveDisplaced: (Motion.fadesAllowed && !Motion.reducedMotion) ? moveDisplacedTrans : null

            delegate: DelegateChooser {
                role: "kind"

                DelegateChoice {
                    roleValue: "tab"
                    TabRow {
                        sharing: sidebarList.sharing
                        id: tabDelegate
                        filterMatch: sidebarList.tabFilter.length > 0
                        required property int index
                        required rowKey
                        required tabId
                        required title
                        required url
                        required faviconSource
                        required depth
                        required isActive
                        required isLoaded
                        required canUnload
                        required isLoading
                        required lifecycleState
                        required agentActive
                        required agentPaused
                        required leftForUser
                        required leftByAgent
                        required isAudible
                        required isMuted
                        required isPinned
                        required isPeek
                        required isDraft
                        required recentlySpawned
                        required groupId
                        required isStack
                        required stackId
                        required stackName
                        required stackCount
                        required stackFavicons
                        required archiveSoonFraction
                        required archiveMinutesRemaining

                        width: listView.width
                        heldClick: listPress
                        travelHiddenTabId: sidebarList.travelHiddenTabId
                        travelReveal: sidebarList.travelReveal
                        dropTargetActive: sidebarList.dropTargetRowKey.length > 0 && sidebarList.dropTargetRowKey === rowKey && sidebarList.dropInsertEdge.length === 0
                        splitDropTargetActive: sidebarList.splitDropTargetRowKey.length > 0 && sidebarList.splitDropTargetRowKey === rowKey
                        splitDropInsertLeft: sidebarList.splitDropInsertLeft
                        dragDisplacementY: (sidebarList.dropSlotActive || sidebarList._nudgeTargetIndex >= 0)
                            ? sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision) : 0
                        dragDisplacementSnap: sidebarList._slotSettling
                            ? sidebarList.slotSnaps(index, sidebarList._snapKeys) : false
                        suppressHoverHighlight: sidebarList.dragSuppressHover
                        isBeingDragged: isStack
                            ? (sidebarList.draggingStackId.length > 0 && sidebarList.draggingStackId === stackId)
                            : (sidebarList.draggingTabId >= 0 && sidebarList.draggingTabId === tabId)
                        onPooledChanged: {
                            if (pooled)
                                sidebarList.noteRowPooled(tabDelegate)
                        }

                        onHoverStateChanged: function(isNowHovered) {
                            sidebarList.setRowHovered(tabDelegate.rowKey, tabDelegate.index, tabDelegate, isNowHovered)
                        }
                        onPressedForHoverCard: sidebarList.rowPressed()
                        onActiveRowChanged: function(active, fresh) {
                            if (active)
                                activePill.rowActive(tabDelegate, tabDelegate.rowKey, fresh)
                            else
                                activePill.rowInactive(tabDelegate)
                        }
                        onActivateRequested: function(id) {
                            sidebarList.activateFromRow(id)
                        }
                        onActivateStackRequested: function(sid) {
                            sidebarList.activateStackFromRow(sid)
                        }
                        onUnloadRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestUnloadTab(id)
                        }
                        onCloseRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestCloseTab(id)
                        }
                        onCloseStackRequested: function(sid) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestCloseStack(sid)
                        }
                        onOpenStackRequested: function(sid, sname, anchor) {
                            sidebarList.lastFocusedGroupId = ""
                            sidebarList.sidebarRowInteracted("stack", sid)
                            sidebarList.openStackPopoverRequested(sid, sname, anchor)
                        }
                        onToggleMuteRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.toggleTabMuted(id)
                        }
                        onContextMenuRequested: function(id, stacked, sid, lx, ly, anchor) {
                            sidebarList.openTabContextMenu(id, stacked, sid, lx, ly, anchor)
                        }
                        onDragStarted: function(id, pinned, stacked, sid, ttl, fav, gx, gy) {
                            sidebarList.rowDragStarted(id, pinned, stacked, sid, ttl, fav, gx, gy)
                        }
                        onDragMoved: function(gx, gy) {
                            sidebarList.rowDragMoved(gx, gy)
                        }
                        onDragEnded: function(gx, gy) {
                            sidebarList.rowDragEnded(gx, gy)
                        }
                    }
                }

                DelegateChoice {
                    roleValue: "split"
                    SplitTabRow {
                        id: splitDelegate
                        objectName: "splitTabRow_" + splitGroupId
                        required property int index
                        required rowKey
                        required splitGroupId
                        required splitPanes
                        required depth
                        required isActive
                        required isPinned
                        required isPeek
                        required groupId

                        width: listView.width
                        heldClick: listPress
                        tabManager: sidebarList.tabManager
                        travelHiddenTabId: sidebarList.travelHiddenTabId
                        travelReveal: sidebarList.travelReveal
                        splitDropTargetActive: sidebarList.splitDropTargetRowKey.length > 0 && sidebarList.splitDropTargetRowKey === rowKey
                        dragDisplacementY: (sidebarList.dropSlotActive || sidebarList._nudgeTargetIndex >= 0)
                            ? sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision) : 0
                        dragDisplacementSnap: sidebarList._slotSettling
                            ? sidebarList.slotSnaps(index, sidebarList._snapKeys) : false
                        suppressHoverHighlight: sidebarList.dragSuppressHover
                        isBeingDragged: sidebarList.draggingSplitGroupId.length > 0 && sidebarList.draggingSplitGroupId === splitGroupId
                        cardTabId: sidebarList.cardTabId
                        onPressedForHoverCard: sidebarList.rowPressed()
                        onHalfHoverChanged: function(half, isNowHovered) {
                            sidebarList.rowHoverChanged(half, isNowHovered)
                        }
                        onHalfGone: function(half) {
                            sidebarList.rowRecycled(half)
                        }
                        onHalfDraggingChanged: {
                            if (halfDragging)
                                sidebarList.halfDragRow = splitDelegate
                            else if (sidebarList.halfDragRow === splitDelegate)
                                sidebarList.halfDragRow = null
                        }
                        onPooledChanged: {
                            if (pooled)
                                sidebarList.noteRowPooled(splitDelegate)
                        }

                        onHoverStateChanged: function(isNowHovered) {
                            sidebarList.setRowHovered(splitDelegate.rowKey, splitDelegate.index, splitDelegate, isNowHovered)
                        }
                        onActivatePaneRequested: function(id) {
                            sidebarList.activateFromRow(id)
                        }
                        onUnloadPaneRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestUnloadTab(id)
                        }
                        onClosePaneRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestCloseTab(id)
                        }
                        onContextMenuRequested: function(sgId, paneId, paneIdx, lx, ly, anchor) {
                            sidebarList.openSplitContextMenu(sgId, paneId, paneIdx, lx, ly, anchor)
                        }
                        onDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                            sidebarList.splitRowDragStarted(sgId, leadId, pinned, ttl, fav, gx, gy)
                        }
                        onDragMoved: function(gx, gy) {
                            sidebarList.rowDragMoved(gx, gy)
                        }
                        onDragEnded: function(gx, gy) {
                            sidebarList.rowDragEnded(gx, gy)
                        }
                    }
                }

                DelegateChoice {
                    roleValue: "group"
                    TabGroupSection {
                        id: groupDelegate
                        sharing: sidebarList.sharing
                        objectName: "tabGroupRow_" + groupId
                        required property int index
                        required rowKey
                        required groupId
                        required title
                        required depth
                        required isPinned
                        required isExpanded
                        required viewMode
                        required groupColor
                        required childCount

                        width: listView.width
                        dropTargetActive: (sidebarList.dropTargetRowKey.length > 0 && sidebarList.dropTargetRowKey === rowKey && sidebarList.dropInsertEdge.length === 0)
                            || (sidebarList.dragTargetFolderId.length > 0 && sidebarList.dragTargetFolderId === groupId)
                        dragDisplacementY: (sidebarList.dropSlotActive || sidebarList._nudgeTargetIndex >= 0)
                            ? sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision) : 0
                        dragDisplacementSnap: sidebarList._slotSettling
                            ? sidebarList.slotSnaps(index, sidebarList._snapKeys) : false
                        suppressHoverHighlight: sidebarList.dragSuppressHover
                        isBeingDragged: sidebarList.draggingGroupId.length > 0 && sidebarList.draggingGroupId === groupId
                        accentOverride: sidebarList.accentOverride
                        onPooledChanged: {
                            if (pooled)
                                sidebarList.noteRowPooled(groupDelegate)
                        }
                        // Back from the pool for the folder being renamed: start the rename again.
                        onReusedFromPool: {
                            if (sidebarList.renamingGroupId === groupDelegate.groupId && !groupDelegate.renaming)
                                groupDelegate.startRename()
                        }

                        onHoverStateChanged: function(isNowHovered) {
                            sidebarList.setRowHovered(groupDelegate.rowKey, groupDelegate.index, groupDelegate, isNowHovered)
                        }
                        onGroupDragStarted: function(gid, pinned, ttl, gColor, count, gx, gy) {
                            sidebarList.groupDragStarted(gid, pinned, ttl, gColor, count, gx, gy)
                        }
                        onGroupDragMoved: function(gx, gy) {
                            sidebarList.rowDragMoved(gx, gy)
                        }
                        onGroupDragEnded: function(gx, gy) {
                            sidebarList.rowDragEnded(gx, gy)
                        }

                        Connections {
                            target: sidebarList
                            function onRenamingGroupIdChanged() {
                                if (groupDelegate.pooled)
                                    return
                                if (sidebarList.renamingGroupId === groupDelegate.groupId && !groupDelegate.renaming)
                                    groupDelegate.startRename()
                                else if (groupDelegate.renaming && sidebarList.renamingGroupId !== groupDelegate.groupId)
                                    groupDelegate.cancelRename()
                            }
                        }

                        Component.onCompleted: {
                            if (sidebarList.renamingGroupId === groupDelegate.groupId)
                                groupDelegate.startRename()
                        }

                        onToggleRequested: function(gid) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.toggleGroupExpanded(gid)
                        }
                        onViewModeToggleRequested: function(gid) {
                            sidebarList.toggleGroupViewMode(gid)
                        }
                        onRenameCommitted: function(gid, nextName) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.renameGroup(gid, nextName)
                            if (sidebarList.renamingGroupId === gid)
                                sidebarList.renamingGroupId = ""
                        }
                        onRenameCancelled: function(gid) {
                            if (sidebarList.renamingGroupId === gid)
                                sidebarList.renamingGroupId = ""
                        }
                        onContextMenuRequested: function(gid, lx, ly, anchor) {
                            sidebarList.lastFocusedGroupId = gid
                            sidebarList.sidebarRowInteracted("group", gid)
                            sidebarList.openGroupContextMenu(gid, lx, ly, anchor)
                        }
                        onFocusedGroupChanged: function(gid) {
                            sidebarList.lastFocusedGroupId = gid
                            sidebarList.sidebarRowInteracted("group", gid)
                        }
                        onFocusPageRequested: {
                            if (!sidebarList.organizerMode && sidebarList.tabManager && sidebarList.renamingGroupId.length === 0)
                                sidebarList.tabManager.focusActiveWebView()
                        }
                    }
                }

                DelegateChoice {
                    roleValue: "tileGrid"
                    FolderTileGrid {
                        sharing: sidebarList.sharing
                        id: tileGridDelegate
                        objectName: "folderTileGrid_" + groupId
                        required property int index
                        required rowKey
                        required groupId
                        required property string title
                        required depth
                        required isPinned
                        required isPeek
                        required groupColor

                        width: listView.width
                        heldClick: listPress
                        tabManager: sidebarList.tabManager
                        workspaceId: sidebarList.workspaceId
                        travelHiddenTabId: sidebarList.travelHiddenTabId
                        travelReveal: sidebarList.travelReveal
                        folderName: title
                        morphFromHeight: sidebarList.morphGroupId === groupId ? sidebarList.morphFromHeight : 0
                        dragDisplacementY: (sidebarList.dropSlotActive || sidebarList._nudgeTargetIndex >= 0)
                            ? sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision) : 0
                        dragDisplacementSnap: sidebarList._slotSettling
                            ? sidebarList.slotSnaps(index, sidebarList._snapKeys) : false
                        suppressHoverHighlight: sidebarList.dragSuppressHover
                        draggingTabId: sidebarList.draggingTabId
                        draggingStackId: sidebarList.draggingStackId
                        draggingSplitGroupId: sidebarList.draggingSplitGroupId
                        dropTargetRowKey: sidebarList.dropTargetRowKey
                        splitDropTargetRowKey: sidebarList.splitDropTargetRowKey
                        splitDropInsertLeft: sidebarList.splitDropInsertLeft
                        dropSlotIndex: (sidebarList.dragTargetFolderId.length > 0 && sidebarList.dragTargetFolderId === groupId)
                            ? sidebarList.gridSlotIndex : -1
                        openStackId: sidebarList.openStackId
                        onPooledChanged: {
                            if (pooled)
                                sidebarList.noteRowPooled(tileGridDelegate)
                        }

                        onLayoutChanged: sidebarList.bumpLayoutRevision()
                        onTileHoverStateChanged: function(tileItem, isNowHovered) {
                            sidebarList.setTileHovered(tileItem, tileGridDelegate.index, isNowHovered)
                        }
                        onTilePressedForHoverCard: sidebarList.rowPressed()
                        onActivateTabRequested: function(id) {
                            sidebarList.activateFromRow(id)
                        }
                        onActivateStackRequested: function(sid) {
                            sidebarList.activateStackFromRow(sid)
                        }
                        onOpenStackPopoverRequested: function(sid, sname, anchor) {
                            sidebarList.lastFocusedGroupId = ""
                            sidebarList.sidebarRowInteracted("stack", sid)
                            sidebarList.openStackPopoverRequested(sid, sname, anchor)
                        }
                        onCloseStackPopoverRequested: sidebarList.closeStackPopoverRequested()
                        onCloseTabRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestCloseTab(id)
                        }
                        onUnloadTabRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestUnloadTab(id)
                        }
                        onCloseStackRequested: function(sid) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestCloseStack(sid)
                        }
                        onToggleMuteRequested: function(id) {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.toggleTabMuted(id)
                        }
                        onTileContextMenuRequested: function(info, lx, ly, anchor) {
                            sidebarList.openTabContextMenuFor(info, lx, ly, anchor)
                        }
                        onSplitContextMenuRequested: function(sgId, paneId, paneIdx, lx, ly, anchor) {
                            sidebarList.openSplitContextMenu(sgId, paneId, paneIdx, lx, ly, anchor)
                        }
                        onTileDragStarted: function(id, pinned, stacked, sid, ttl, fav, gx, gy) {
                            sidebarList.tileDragStarted(id, pinned, stacked, sid, ttl, fav, gx, gy)
                        }
                        onSplitTileDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                            sidebarList.splitTileDragStarted(sgId, leadId, pinned, ttl, fav, gx, gy)
                        }
                        onTileDragMoved: function(gx, gy) {
                            sidebarList.rowDragMoved(gx, gy)
                        }
                        onTileDragEnded: function(gx, gy) {
                            sidebarList.rowDragEnded(gx, gy)
                        }
                    }
                }

                DelegateChoice {
                    roleValue: "divider"
                    SectionDivider {
                        id: dividerDelegate
                        objectName: "sectionDivider"
                        required property int index
                        // List motion (RAV-53 items 5 and 6, see TabRow).
                        property real listFade: 1.0
                        property real listShiftX: 0.0
                        property real listShiftY: 0.0
                        opacity: pooled ? 0.0 : listFade
                        ListView.onPooled: {
                            listFade = 1.0
                            listShiftX = 0.0
                            listShiftY = 0.0
                        }
                        ListView.onReused: {
                            listFade = 1.0
                            listShiftX = 0.0
                            listShiftY = 0.0
                        }
                        width: listView.width
                        pinnedCollapsed: (!sidebarList.organizerMode && sidebarList.tabManager) ? sidebarList.tabManager.pinnedCollapsed : false
                        pinnedCount: (!sidebarList.organizerMode && sidebarList.tabManager) ? sidebarList.tabManager.pinnedCount : 0
                        transform: [
                            Translate {
                                y: sidebarList.displacementForRowIndex(dividerDelegate.index, sidebarList._layoutRevision)
                                Behavior on y {
                                    enabled: Motion.scale > 0.0 && !sidebarList.slotSnaps(dividerDelegate.index, sidebarList._snapKeys)
                                    NumberAnimation {
                                        duration: Motion.gapSlide
                                        easing.type: Easing.BezierSpline
                                        easing.bezierCurve: Motion.outCubicCurve
                                    }
                                }
                            },
                            Translate {
                                x: dividerDelegate.listShiftX
                                y: dividerDelegate.listShiftY
                            }
                        ]
                        onTogglePinnedCollapsed: {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.togglePinnedCollapsed()
                        }
                        onTidyToday: {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.tidyTodayTabs()
                        }
                        onClearToday: {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.requestClearTodayTabs()
                        }
                    }
                }

                DelegateChoice {
                    roleValue: "newTab"
                    NewTabRow {
                        id: newTabDelegate
                        objectName: "newTabRowTop"
                        required property int index
                        property real listFade: 1.0
                        property real listShiftX: 0.0
                        property real listShiftY: 0.0
                        opacity: pooled ? 0.0 : listFade
                        ListView.onPooled: {
                            listFade = 1.0
                            listShiftX = 0.0
                            listShiftY = 0.0
                        }
                        ListView.onReused: {
                            listFade = 1.0
                            listShiftX = 0.0
                            listShiftY = 0.0
                        }
                        width: listView.width
                        todayMenuOpen: todayMenu.visible
                        transform: [
                            Translate {
                                y: sidebarList.displacementForRowIndex(newTabDelegate.index, sidebarList._layoutRevision)
                                Behavior on y {
                                    enabled: Motion.scale > 0.0 && !sidebarList.slotSnaps(newTabDelegate.index, sidebarList._snapKeys)
                                    NumberAnimation {
                                        duration: Motion.gapSlide
                                        easing.type: Easing.BezierSpline
                                        easing.bezierCurve: Motion.outCubicCurve
                                    }
                                }
                            },
                            Translate {
                                x: newTabDelegate.listShiftX
                                y: newTabDelegate.listShiftY
                            }
                        ]
                        onNewTabRequested: sidebarList.newTabRequested()
                        onTodayMenuRequested: function(lx, ly, anchor) {
                            sidebarList.openTodayMenu(lx, ly, anchor)
                        }
                    }
                }

                DelegateChoice {
                    roleValue: "draft"
                    DraftTabRow {
                        id: draftTabDelegate
                        required property int index
                        required title
                        required rowKey
                        required isActive
                        width: listView.width
                        dragDisplacementY: (sidebarList.dropSlotActive || sidebarList._nudgeTargetIndex >= 0)
                            ? sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision) : 0
                        dragDisplacementSnap: sidebarList._slotSettling
                            ? sidebarList.slotSnaps(index, sidebarList._snapKeys) : false
                        onActiveRowChanged: function(active, fresh) {
                            if (active)
                                activePill.rowActive(draftTabDelegate, draftTabDelegate.rowKey, fresh)
                            else
                                activePill.rowInactive(draftTabDelegate)
                        }
                        onFocusDraftRequested: sidebarList.focusStartPageRequested()
                        onCancelRequested: {
                            if (sidebarList.tabManager)
                                sidebarList.tabManager.cancelDraft()
                        }
                    }
                }
            }

            // Inline bottom "+ New Tab" row when list does not overflow (Mac Ardia §2.9)
            footer: Item {
                id: listFooter
                objectName: "sidebarListFooter"
                width: listView.width
                height: (!sidebarList.organizerMode && sidebarList.newTabPosition === "bottom" && !sidebarList.listOverflows)
                    ? (Theme.rowH + Theme.rowGap)
                    : 0
                visible: height > 0
                // RAV-53 item 6: the footer isn't one of the ListView's items, so its displaced
                // transitions don't move it; it glides here instead, on the same timing as the rows
                // (relative: only the offset from where it belongs animates).
                property real glideOffset: 0.0
                property real _lastY: -1
                property var _curve: Motion.emilEaseOut
                onYChanged: {
                    var was = listFooter._lastY
                    listFooter._lastY = y
                    var armed = sidebarList._footerArmed
                    sidebarList._footerArmed = false
                    if (was < 0 || !armed || !listFooter.visible || !sidebarList.listMotionEnabled) {
                        footerGlide.stop()
                        listFooter.glideOffset = 0.0
                        return
                    }
                    var from = was + listFooter.glideOffset - y
                    var down = from < 0 // the footer moved down: rows arrived
                    var kind = down ? sidebarList._addDisplaceKind : sidebarList._removeDisplaceKind
                    footerGlide.stop()
                    listFooter.glideOffset = from
                    footerPause.duration = Motion.reducedMotion
                        ? ((down || kind === "travel") ? 0 : Motion.fade(Motion.reducedFade))
                        : (kind === "fold" ? Motion.rowFoldDelay : 0)
                    footerMove.from = from
                    footerMove.duration = Motion.reducedMotion ? 0
                        : (kind === "grow" ? Motion.rowGrow : (kind === "fold" ? Motion.rowFold : Motion.listMove))
                    listFooter._curve = (kind === "grow" || kind === "fold") ? Motion.emilEaseOut : Motion.snappyCurve
                    footerGlide.start()
                }
                SequentialAnimation {
                    id: footerGlide
                    PauseAnimation { id: footerPause }
                    NumberAnimation {
                        id: footerMove
                        target: listFooter
                        property: "glideOffset"
                        to: 0.0
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: listFooter._curve
                    }
                }
                transform: [
                    Translate {
                        y: sidebarList.displacementForRowIndex(listModel.count, sidebarList._layoutRevision)
                        Behavior on y {
                            enabled: Motion.scale > 0.0 && sidebarList._snapKeys.__footer !== true
                            NumberAnimation {
                                duration: Motion.gapSlide
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.outCubicCurve
                            }
                        }
                    },
                    Translate {
                        y: listFooter.glideOffset
                    }
                ]

                NewTabRow {
                    objectName: "newTabRowInline"
                    y: Theme.rowGap
                    width: parent.width
                    todayMenuOpen: todayMenu.visible
                    onNewTabRequested: sidebarList.newTabRequested()
                    onTodayMenuRequested: function(lx, ly, anchor) {
                        sidebarList.openTodayMenu(lx, ly, anchor)
                    }
                }
            }
        }
    }

    // Sticky footer "+ New Tab" row when list overflows (§2.9)
    NewTabRow {
        id: stickyBottomNewTabRow
        objectName: "newTabRowSticky"
        visible: !sidebarList.organizerMode && sidebarList.newTabPosition === "bottom" && sidebarList.listOverflows
        todayMenuOpen: todayMenu.visible
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        onNewTabRequested: sidebarList.newTabRequested()
        onTodayMenuRequested: function(lx, ly, anchor) {
            sidebarList.openTodayMenu(lx, ly, anchor)
        }
    }

    // Shared in-window PopoverCard for TabRow right-click context menus
    PopoverCard {
        id: tabContextMenu
        sidebarMenu: true
        onClosed: Qt.callLater(function() { if (!tabContextMenu.visible) tabContextMenu.targetUrl = "" })
        objectName: "tabContextMenu"
        property int targetTabId: -1
        property bool targetPinned: false
        property string targetStackId: ""
        property string targetUrl: ""
        property Item targetAnchor: null

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager)
                return
            if (SleepMenu.handle(actionId, sidebarList.tabManager, TabLifecycleManager))
                return
            if (sidebarList.sharing && sidebarList.sharing.handle(actionId, tabContextMenu, targetAnchor))
                return
            if (actionId === "open-stack" && targetStackId.length > 0) {
                sidebarList.openStackPopoverRequested(targetStackId, qsTr("Stack"), targetAnchor)
                return
            }
            if (actionId === "rename-stack" && targetStackId.length > 0) {
                sidebarList.renameStackPopoverRequested(
                    targetStackId,
                    sidebarList.stackNameForId(targetStackId) || qsTr("Stack"),
                    targetAnchor)
                return
            }
            if (actionId === "unstack-all" && targetStackId.length > 0) {
                sidebarList.tabManager.unstackAll(targetStackId)
                return
            }
            if (actionId.indexOf("move-stack-space:") === 0 && targetStackId.length > 0) {
                sidebarList.requestMove("stack", targetStackId, actionId.slice("move-stack-space:".length), targetAnchor, {})
                return
            }
            if (actionId === "close-stack" && targetStackId.length > 0) {
                sidebarList.tabManager.requestCloseStack(targetStackId)
                return
            }
            if (targetTabId < 0)
                return
            if (actionId === "split-new") {
                sidebarList.tabManager.createSplitWithNewTab(targetTabId)
            } else if (actionId === "open-in-mini-ravel") {
                sidebarList.moveSettingsToPeekRequested(targetTabId)
            } else if (actionId === "open-in-peek") {
                // The live page moves; only a tab without one of its own (such as a blank tab) opens by address.
                if (!sidebarList.tabManager.requestMoveTabToMiniRavel(targetTabId))
                    sidebarList.tabManager.openInPeekFromSource(targetUrl, targetUrl.length === 0, targetTabId)
            } else if (actionId === "open-in-fallback") {
                FallbackLauncher.openInFallback(targetUrl, sidebarList.tabManager.isTabInSandboxedSpace(targetTabId))
            } else if (actionId === "toggle-fallback-domain" && targetTabId >= 0 && sidebarList.tabManager.sessionJarForWorkspace(sidebarList.tabManager.workspaceIdForTab(targetTabId)) === "shared") {
                FallbackLauncher.toggleDomainFallback(targetUrl)
            } else if (actionId === "essential") {
                sidebarList.tabManager.setTabEssential(targetTabId, true)
            } else if (actionId === "pin") {
                sidebarList.tabManager.setTabPinned(targetTabId, !targetPinned)
            } else if (actionId === "new-group") {
                var gid = sidebarList.tabManager.addTabToNewGroup(targetTabId)
                if (gid.length > 0)
                    sidebarList.lastFocusedGroupId = gid
            } else if (actionId.indexOf("move-space:") === 0) {
                sidebarList.requestMove("tab", String(targetTabId), actionId.slice("move-space:".length), targetAnchor, {})
            } else if (actionId.startsWith("move:")) {
                sidebarList.tabManager.setTabGroup(targetTabId, actionId.slice(5))
            } else if (actionId === "remove-from-group") {
                const shared = sidebarList.sharing && sidebarList.sharing.tab(targetTabId).shared
                sidebarList.tabManager.setTabGroup(targetTabId, "")
                if (shared && sidebarList.sharing && !sidebarList.sharing.tab(targetTabId).shared)
                    sidebarList.sharing.departed()
            } else if (actionId === "add-start-page") {
                sidebarList.tabManager.addTabToStartPage(targetTabId)
            } else if (actionId === "remove-start-page") {
                sidebarList.tabManager.removeStartPageShortcut(targetUrl)
            } else if (actionId === "duplicate") {
                sidebarList.tabManager.duplicateTab(targetTabId)
            } else if (actionId === "mute") {
                sidebarList.tabManager.toggleTabMuted(targetTabId)
            } else if (actionId === "allow-agent-again") {
                sidebarList.tabManager.clearAgentTakeOver(targetTabId)
            } else if (actionId === "unload") {
                sidebarList.tabManager.requestUnloadTab(targetTabId)
            } else if (actionId === "close") {
                sidebarList.tabManager.requestCloseTab(targetTabId)
            }
        }
    }

    // Shared in-window PopoverCard for SplitTabRow right-click context menus (RAV-29)
    PopoverCard {
        id: splitContextMenu
        sidebarMenu: true
        objectName: "splitContextMenu"
        property string targetSplitGroupId: ""
        property int targetPaneTabId: -1
        property bool targetPinned: false
        property Item targetAnchor: null

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager || targetSplitGroupId.length === 0)
                return
            if (actionId === "pin-split" && targetPaneTabId >= 0) {
                sidebarList.tabManager.setTabPinned(targetPaneTabId, !targetPinned)
            } else if (actionId === "split-new" && targetPaneTabId >= 0) {
                sidebarList.tabManager.createSplitWithNewTab(targetPaneTabId)
            } else if (actionId.indexOf("move-split-space:") === 0) {
                sidebarList.requestMove("split", targetSplitGroupId, actionId.slice("move-split-space:".length), targetAnchor, {})
            } else if (actionId.indexOf("move-pane-space:") === 0 && targetPaneTabId >= 0) {
                sidebarList.requestMove("tab", String(targetPaneTabId), actionId.slice("move-pane-space:".length), targetAnchor, { _unsplitBeforeMove: true })
            } else if (actionId === "swap-sides") {
                sidebarList.tabManager.swapSplitPanes(targetSplitGroupId)
            } else if (["move-left", "move-right", "move-up", "move-down"].indexOf(actionId) >= 0) {
                sidebarList.tabManager.moveSplitPane(targetPaneTabId, actionId.slice("move-".length))
            } else if (actionId === "even-widths") {
                sidebarList.tabManager.resetSplitPaneRatios(targetSplitGroupId)
            } else if (actionId === "unsplit-pane" && targetPaneTabId >= 0) {
                sidebarList.tabManager.unsplitTab(targetPaneTabId)
            } else if (actionId === "unload-pane" && targetPaneTabId >= 0) {
                sidebarList.tabManager.requestUnloadTab(targetPaneTabId)
            } else if (actionId === "close-pane" && targetPaneTabId >= 0) {
                sidebarList.tabManager.requestCloseTab(targetPaneTabId)
            } else if (actionId === "close-split") {
                sidebarList.tabManager.requestCloseSplitGroup(targetSplitGroupId)
            }
        }
    }

    // Shared in-window PopoverCard for TabGroupSection right-click context menus
    PopoverCard {
        id: groupContextMenu
        sidebarMenu: true
        onClosed: Qt.callLater(function() { if (!groupContextMenu.visible) groupContextMenu.targetTitle = "" })
        objectName: "groupContextMenu"
        property string targetGroupId: ""
        property bool targetPinned: false
        property string targetTitle: ""
        property Item targetAnchor: null

        onSwatchSelected: function(swatchColor) {
            if (sidebarList.tabManager && targetGroupId.length > 0)
                sidebarList.tabManager.setGroupColor(targetGroupId, swatchColor)
        }

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager || targetGroupId.length === 0)
                return
            if (SleepMenu.handle(actionId, sidebarList.tabManager, TabLifecycleManager))
                return
            if (sidebarList.sharing && sidebarList.sharing.handle(actionId, groupContextMenu, targetAnchor))
                return
            if (actionId === "rename") {
                sidebarList.renamingGroupId = targetGroupId
            } else if (actionId === "new-tab-in-group") {
                sidebarList.tabManager.createTabInGroup(targetGroupId, "", true)
                Qt.callLater(sidebarList.focusUrlBarRequested)
            } else if (actionId === "toggle-view-mode") {
                sidebarList.toggleGroupViewMode(targetGroupId)
            } else if (actionId === "pin-group") {
                sidebarList.tabManager.setGroupPinned(targetGroupId, !targetPinned)
            } else if (actionId.indexOf("move-group-space:") === 0) {
                sidebarList.requestMove("group", targetGroupId, actionId.slice("move-group-space:".length), targetAnchor, { _folderTitle: targetTitle })
            } else if (actionId === "close-group") {
                sidebarList.tabManager.requestCloseGroup(targetGroupId)
            }
        }
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            sidebarList.refreshTodayMenuItems()
        }
    }

    // Shared in-window PopoverCard for "+ New Tab" Today Menu (§2.9 & §4.4, RAV-32)
    PopoverCard {
        id: todayMenu
        sidebarMenu: true
        objectName: "todayMenu"
        property string sourceSpaceId: ""

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager)
                return
            if (SleepMenu.handle(actionId, sidebarList.tabManager, TabLifecycleManager))
                return
            if (actionId === "new-group") {
                var gid = ""
                if (sidebarList.tabManager.activeTabId >= 0) {
                    gid = sidebarList.tabManager.addTabToNewGroup(sidebarList.tabManager.activeTabId)
                } else {
                    gid = sidebarList.tabManager.createGroup(qsTr("New Folder"), true)
                    if (sidebarList.tabManager.pinnedCollapsed)
                        sidebarList.tabManager.pinnedCollapsed = false
                }
                if (gid.length > 0) {
                    sidebarList.lastFocusedGroupId = gid
                    sidebarList.renamingGroupId = gid
                }
            } else if (actionId === "tidy") {
                sidebarList.tabManager.tidyTodayTabs()
            } else if (actionId === "clear") {
                sidebarList.tabManager.requestClearTodayTabs()
            } else if (actionId === "archived-tabs") {
                sidebarList.openArchiveDrawerRequested()
            } else if (actionId.startsWith("archive-after:")) {
                RavelConfig.archiveAfter = actionId.slice("archive-after:".length)
                sidebarList.refreshTodayMenuItems()
            } else if (actionId.startsWith("close-behavior:")) {
                RavelConfig.closeButtonBehavior = actionId.slice("close-behavior:".length)
                sidebarList.refreshTodayMenuItems()
            } else if (actionId === "toggle-show-close-active") {
                RavelConfig.showCloseOnActive = !RavelConfig.showCloseOnActive
                sidebarList.refreshTodayMenuItems()
            } else if (actionId.startsWith("sort:")) {
                sidebarList.tabManager.sortTodayTabs(actionId.slice(5))
                sidebarList.refreshTodayMenuItems()
            }
        }
    }
}
