import QtQuick
import Qt.labs.qmlmodels
import Ravel.Shell
import "SleepMenu.js" as SleepMenu

// Unified scrolling sidebar list (Pinned -> Divider -> Today -> New Tab, §2.2, §2.6–§2.9, §3.5, §4.1, §4.4, §5.3, RAV-32).
// Holds the single clipping ListView, whole-folder hover/drag halo, zero-lag gliding hover pill,
// live folder drag displacement, and shared unclipped PopoverCard context menus.
Item {
    id: sidebarList

    property var tabManager: null
    property string workspaceId: ""
    property bool organizerMode: false
    property string modelObjectName: "sidebarListModel"
    property string newTabPosition: RavelConfig.newTabPosition
    property string renamingGroupId: ""
    property string lastFocusedGroupId: ""
    property int draggingTabId: -1
    property string draggingStackId: ""
    property string draggingSplitGroupId: ""
    property string draggingGroupId: ""
    property string dropTargetRowKey: ""
    property string dropInsertEdge: "" // "" | "top" | "bottom" (reorder line for cross-Space / edge drops)
    property bool dropBlocked: false
    property color accentOverride: "transparent"
    property string splitDropTargetRowKey: ""
    property bool splitDropInsertLeft: false
    // Whole-folder drag container highlight & live child displacement (RAV-32)
    property string dragTargetFolderId: ""
    property int dragFolderInsertIndex: -1
    // RAV-43 grid tile reorder indicator & List <-> Grid morph state
    property string gridReorderRowKey: ""
    property string gridReorderEdge: ""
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

    readonly property bool hasOpenOverlay: tabContextMenu.visible
        || tabContextMenu.hasOpenSubmenu
        || splitContextMenu.visible
        || splitContextMenu.hasOpenSubmenu
        || groupContextMenu.visible
        || groupContextMenu.hasOpenSubmenu
        || todayMenu.visible
        || todayMenu.hasOpenSubmenu
        || renamingGroupId.length > 0
    readonly property int estimatedContentHeight: listModel.count * (Theme.rowH + Theme.rowGap)
        + listModel.tileLineCount * (Theme.folderTileH + Theme.tileGap)
        + listModel.tileGridCount * (2 * Theme.folderGridPadY - Theme.rowH)
    readonly property bool listOverflows: height > 0
        && (estimatedContentHeight + Theme.rowH + Theme.rowGap) > height
    readonly property int rowCount: listModel.count
    readonly property bool workspaceMissing: listModel.workspaceMissing
    readonly property color effectiveAccent: (accentOverride !== undefined && accentOverride.a > 0.01)
        ? accentOverride
        : Theme.workspaceAccent
    readonly property bool dragSuppressHover: dragTargetFolderId.length > 0
        || splitDropTargetRowKey.length > 0
        || dropTargetRowKey.length > 0

    signal newTabRequested()
    signal focusUrlBarRequested()
    signal focusWebViewRequested()
    signal openStackPopoverRequested(string stackId, string stackName, Item anchorItem)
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
    signal rowHoverChanged(Item rowItem, bool isNowHovered)
    signal rowPressed()
    signal listScrolled()

    function bumpLayoutRevision() {
        _layoutRevision += 1
    }

    // Rows and tiles held down right now (RAV-53): the hover sidebar isn't dismissed under a press.
    property int _pressesHeld: 0
    readonly property bool pressHeld: _pressesHeld > 0
    function notePressHeld(held) {
        sidebarList._pressesHeld = Math.max(0, sidebarList._pressesHeld + (held ? 1 : -1))
    }

    function activateFromRow(tabId) {
        sidebarList.openFromRow(tabId, true)
    }

    function activateStackFromRow(stackId) {
        sidebarList.openStackFromRow(stackId, true)
    }

    // focusPage false: the tab opened on the press (RAV-53 item 2); the row asks for the page's
    // focus on its release instead, so a hover sidebar isn't dismissed under a press that may
    // still become a drag.
    function openFromRow(tabId, focusPage) {
        if (!sidebarList.tabManager)
            return
        if (sidebarList.organizerMode)
            sidebarList.tabManager.openTabInSpace(tabId)
        else
            sidebarList.tabManager.activateTab(tabId)
        if (focusPage)
            sidebarList.focusWebViewRequested()
    }

    function openStackFromRow(stackId, focusPage) {
        if (!sidebarList.tabManager)
            return
        if (sidebarList.organizerMode)
            sidebarList.tabManager.openStackInSpace(stackId)
        else
            sidebarList.tabManager.activateStack(stackId)
        if (focusPage)
            sidebarList.focusWebViewRequested()
    }

    onDragTargetFolderIdChanged: bumpLayoutRevision()
    onDragFolderInsertIndexChanged: bumpLayoutRevision()

    function rowItemForTab(tabId) {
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
        if (!sidebarList.tabManager)
            return null
        var tid = sidebarList.tabManager.activeTabId
        if (tid < 0)
            return null
        listView.forceLayout()
        var item = rowItemForTab(tid)
        return rowHoldsTab(item, tid) ? item : null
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

    function rowItemForGroup(groupId) {
        var idx = listModel.rowIndexForGroup(groupId)
        return idx >= 0 ? listView.itemAtIndex(idx) : null
    }

    function rowItemForKey(rowKey) {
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

    function closeContextMenus() {
        if (tabContextMenu.visible)
            tabContextMenu.close()
        if (splitContextMenu.visible)
            splitContextMenu.close()
        if (groupContextMenu.visible)
            groupContextMenu.close()
        if (todayMenu.visible)
            todayMenu.close()
    }

    function rowItemForTileGrid(groupId) {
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

    function displacementForRowIndex(rowIndex, _rev) {
        if (sidebarList.dragTargetFolderId.length === 0 || sidebarList.dragFolderInsertIndex < 0)
            return 0
        if (!isGroupExpanded(sidebarList.dragTargetFolderId))
            return 0
        if (rowIndex >= sidebarList.dragFolderInsertIndex)
            return Theme.rowH + Theme.rowGap
        return 0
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

    function clearRowHoverImmediate() {
        folderHaloLeaveTimer.stop()
        sidebarList.hoveredRowKey = ""
        sidebarList.hoveredRowItem = null
        sidebarList.hoveredGroupId = ""
    }

    function clearRowHover() {
        clearRowHoverImmediate()
    }

    function renameFocusedGroup() {
        if (lastFocusedGroupId.length > 0 && listModel.rowIndexForGroup(lastFocusedGroupId) >= 0)
            renamingGroupId = lastFocusedGroupId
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

        // RAV-43 §4.5: Tile Grid folders never open a list displacement slot (insertRowIdx == -1);
        // they resolve anchorTabId + gridEdgeRowKey/gridEdge directly from the FolderTileGrid delegate.
        if (matchedSpan.isGrid) {
            var gridAnchorTabId = -1
            var gridInsertAfter = false
            var gridEdgeRowKey = ""
            var gridEdge = ""
            var gridItem = rowItemForTileGrid(matchedSpan.groupId)
            if (gridItem && gridItem.count > 0) {
                if (contentY < matchedSpan.headerTop + matchedSpan.headerHeight) {
                    var firstTile = gridItem.tileInfoAt(0)
                    if (firstTile) {
                        gridAnchorTabId = firstTile.tabId
                        gridInsertAfter = false
                        gridEdgeRowKey = firstTile.rowKey
                        gridEdge = "left"
                    }
                } else {
                    var gp = sidebarList.mapToItem(gridItem, localX, localY)
                    var tHit = gridItem.hitTestTile(gp.x, gp.y)
                    if (tHit.slotIndex >= 0) {
                        gridAnchorTabId = tHit.tabId
                        gridInsertAfter = (tHit.zone === "right") || (tHit.zone === "center" && tHit.relX >= 0.5)
                        gridEdgeRowKey = tHit.rowKey
                        gridEdge = gridInsertAfter ? "right" : "left"
                    } else {
                        var lastTile = gridItem.tileInfoAt(gridItem.count - 1)
                        if (lastTile) {
                            gridAnchorTabId = lastTile.tabId
                            gridInsertAfter = true
                            gridEdgeRowKey = lastTile.rowKey
                            gridEdge = "right"
                        }
                    }
                }
            }

            return {
                valid: true,
                groupId: matchedSpan.groupId,
                headerRowKey: matchedSpan.headerRowKey,
                isPinned: matchedSpan.isPinned,
                startIdx: matchedSpan.startIdx,
                endIdx: matchedSpan.endIdx,
                insertRowIdx: -1,
                anchorTabId: gridAnchorTabId,
                insertAfter: gridInsertAfter,
                gridEdgeRowKey: gridEdgeRowKey,
                gridEdge: gridEdge
            }
        }

        // Compute monotonic insertion slot against undisplaced child midpoints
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
                if (contentY < cMid) {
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
            gridEdge: ""
        }
    }

    // Hit-test a point in sidebarList local coordinates for drag-and-drop (§3.6, RAV-29, RAV-32).
    function hitTestLocal(localX, localY) {
        if (localX < 0 || localY < 0 || localX > width || localY > height)
            return { kind: "none", index: -1, rowKey: "", tabId: -1, groupId: "", depth: 0, isPinned: false, isExpanded: true, isStack: false, stackId: "", splitGroupId: "", splitPaneCount: 0, relX: 0.5, relY: 0.5, zone: "none", aboveDivider: false }

        var contentY = localY + listView.contentY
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
                if (relY < 0.30)
                    zone = "top"
                else if (relY > 0.70)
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
                    items.push({ id: "open-in-peek", label: qsTr("Open in Peek Window") })
            }
            if (!isInternalRow) {
                var rowHost = FallbackLauncher.hostForUrl(rowUrl)
                if (rowHost.length > 0) {
                    items.push({ id: "open-in-fallback", label: qsTr("Open in Fallback Browser"), shortcut: "Ctrl+Shift+F" })
                    var alreadyFallback = FallbackLauncher.matchesConfiguredDomain(rowUrl)
                    items.push({
                        id: "toggle-fallback-domain",
                        label: alreadyFallback
                            ? qsTr("Stop opening %1 in Fallback").arg(rowHost)
                            : qsTr("Always open %1 in Fallback").arg(rowHost)
                    })
                }
            }
            items.push({ separator: true })
        }
        items.push({ id: "essential", label: qsTr("Add to Essentials") })
        items.push({ id: "pin", label: isPinned ? qsTr("Unpin tab") : qsTr("Pin tab") })
        items.push({ id: "new-group", label: qsTr("Add to new group"), shortcut: "Ctrl+G" })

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
            items.push({ header: qsTr("Move to group") })
            for (var j = 0; j < moveChoices.length; ++j)
                items.push(moveChoices[j])
        }

        if (currentGroupId.length > 0)
            items.push({ id: "remove-from-group", label: qsTr("Remove from group") })

        if (!sidebarList.organizerMode && !isInternalRow) {
            items.push({ separator: true })
            items.push({ id: "duplicate", label: qsTr("Duplicate tab") })
            items.push({ id: "mute", label: isMuted ? qsTr("Unmute tab") : qsTr("Mute tab") })
        }
        items.push({ separator: true })
        if (!sidebarList.organizerMode && !isStackedRow && !isInternalRow)
            items.push(SleepMenu.parentRow("tab", tabId, TabLifecycleManager.tabSleepInfo(tabId)))
        if (!sidebarList.organizerMode && RavelConfig.automationEnabled && !isStackedRow && !isInternalRow && isAgentTakenOverRow)
            items.push({ id: "allow-agent-again", label: qsTr("Allow assistant on this tab again") })
        if (!isStackedRow && isLoadedRow && !isInternalRow) {
            if (TabLifecycleManager.tabShowsFormResult(tabId)) {
                // A page reached by sending a form: say what coming back will do before unloading.
                items.push({ id: "unload-ask", label: qsTr("Unload tab"), submenu: [
                    { caption: qsTr("This page came from a form.") },
                    { caption: qsTr("Coming back reloads it without sending the form again.") },
                    { id: "unload", label: qsTr("Unload anyway"), icon: "power" }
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

        var rowIdx = listModel.rowIndexForSplitGroup(splitGroupId)
        var paneCount = 2
        var paneLoaded = true
        if (rowIdx >= 0) {
            var modelIdx = listModel.index(rowIdx, 0)
            var panes = listModel.data(modelIdx, SidebarListModel.SplitPanesRole)
            if (panes && panes.length !== undefined) {
                paneCount = Number(panes.length)
                if (paneIndex >= 0 && paneIndex < panes.length && panes[paneIndex].isLoaded !== undefined)
                    paneLoaded = Boolean(panes[paneIndex].isLoaded)
            }
        }

        var items = []
        if (!sidebarList.organizerMode && paneCount < 3)
            items.push({ id: "split-new", label: qsTr("Split with new tab"), shortcut: "Ctrl+Alt+S" })
        if (!sidebarList.organizerMode) {
            items.push({ id: "swap-panes", label: qsTr("Swap panes") })
            items.push({ id: "reset-ratios", label: qsTr("Reset pane widths") })
            items.push({ separator: true })
        }
        var splitMoveSub = buildMoveSpaceSubmenu("split", splitGroupId, "move-split-space:")
        if (splitMoveSub.length > 0) {
            items.push({ id: "move-split-space", label: qsTr("Move split to Space"), submenu: splitMoveSub })
            if (paneTabId >= 0) {
                var paneMoveSub = buildMoveSpaceSubmenu("split", splitGroupId, "move-pane-space:")
                items.push({ id: "move-pane-space", label: qsTr("Move this pane to Space"), submenu: paneMoveSub })
            }
            items.push({ separator: true })
        }
        items.push({ id: "unsplit-pane", label: qsTr("Unsplit this tab") })
        if (paneLoaded)
            items.push({ id: "unload-pane", label: qsTr("Unload this pane") })
        items.push({ id: "close-pane", label: qsTr("Close this pane") })
        items.push({ separator: true })
        items.push({ id: "close-split", label: qsTr("Close all split panes"), destructive: true })

        splitContextMenu.targetSplitGroupId = splitGroupId
        splitContextMenu.targetPaneTabId = paneTabId
        splitContextMenu.targetPaneIndex = paneIndex
        splitContextMenu.targetPaneCount = paneCount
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
            items.push({ id: "new-tab-in-group", label: qsTr("New tab in group") })
        items.push({
            id: "toggle-view-mode",
            label: viewMode === "grid" ? qsTr("Switch to List View") : qsTr("Switch to Tile Grid")
        })
        items.push({ id: "pin-group", label: isPinned ? qsTr("Unpin group") : qsTr("Pin group") })
        items.push(SleepMenu.parentRow("group", groupId, TabLifecycleManager.groupSleepInfo(groupId)))
        var grpMoveSub = buildMoveSpaceSubmenu("group", groupId, "move-group-space:")
        if (grpMoveSub.length > 0)
            items.push({ id: "move-space", label: qsTr("Move folder to Space"), submenu: grpMoveSub })
        items.push({ separator: true })
        items.push({ id: "close-group", label: qsTr("Close group"), destructive: true })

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
            { id: "new-group", label: qsTr("New Tab Group"), shortcut: "Ctrl+G" },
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
        todayMenu.openAt(anchorItem, localX, localY)
    }

    SidebarListModel {
        id: listModel
        objectName: sidebarList.modelObjectName
        tabManager: sidebarList.tabManager
        workspaceId: sidebarList.workspaceId
    }

    Connections {
        target: listModel
        function onRowsInserted() { sidebarList.bumpLayoutRevision() }
        function onRowsRemoved() {
            sidebarList.clearStaleRenamingGroup()
            sidebarList.bumpLayoutRevision()
        }
        function onDataChanged() { sidebarList.bumpLayoutRevision() }
        function onModelReset() {
            sidebarList.clearStaleRenamingGroup()
            sidebarList.clearRowHover()
            sidebarList.bumpLayoutRevision()
            activePill.reset()
        }
        // The list now shows another Space: its active row is a fresh start, not a glide.
        function onWorkspaceIdChanged() {
            activePill.reset()
        }
    }

    // Single clipping container in the sidebar (§5.3)
    ListView {
        id: listView
        objectName: "tabList"
        anchors.fill: parent
        anchors.bottomMargin: stickyBottomNewTabRow.visible ? (Theme.rowH + Theme.rowGap) : 0
        model: listModel
        spacing: Theme.rowGap
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        cacheBuffer: 400
        onContentYChanged: sidebarList.listScrolled()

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
                ? Theme.withA(sidebarList.dropBlocked ? Theme.ink : sidebarList.effectiveAccent, Theme.dark ? 0.11 : 0.09)
                : (Theme.dark ? Qt.rgba(1, 1, 1, 0.05) : Qt.rgba(0, 0, 0, 0.045))
            border.width: isDragTarget ? 1.5 : 1
            border.color: isDragTarget
                ? (sidebarList.dropBlocked ? Theme.inkA(0.25) : Theme.withA(sidebarList.effectiveAccent, 0.80))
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

        // Indented insertion slot indicator shown inside the live displaced gap during drag-into-folder (RAV-32)
        Rectangle {
            id: folderDropGapIndicator
            objectName: "folderDropGapIndicator"
            parent: listView.contentItem
            z: -8
            enabled: false
            readonly property bool activeGap: folderHoverHalo.isDragTarget
                && sidebarList.dragFolderInsertIndex >= 0
                && folderHoverHalo.bounds.valid

            x: 14
            y: activeGap ? sidebarList.dropGapY(sidebarList.dragFolderInsertIndex, sidebarList._layoutRevision) : 0
            width: Math.max(20, listView.width - 20)
            height: Theme.rowH
            radius: Theme.radiusRow
            color: Theme.withA(sidebarList.dropBlocked ? Theme.ink : sidebarList.effectiveAccent, Theme.dark ? 0.12 : 0.10)
            border.width: 1
            border.color: sidebarList.dropBlocked ? Theme.inkA(0.25) : Theme.withA(sidebarList.effectiveAccent, 0.48)
            opacity: activeGap ? 1.0 : 0.0
            visible: opacity > 0.001

            Behavior on y {
                enabled: folderDropGapIndicator.opacity > 0.01 && Motion.scale > 0.0
                NumberAnimation {
                    duration: Motion.folderDisplacementMs
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.hoverInMs
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }

        // RAV-53 item 1: the shared active tab pill, under the rows; it glides between them.
        ActiveRowPill {
            id: activePill
            parent: listView.contentItem
            z: -4
            x: 0
            width: listView.width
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
            y: targetRow
                ? Math.round(sidebarList.dropInsertEdge === "bottom" ? (targetRow.y + targetRow.height + 1) : (targetRow.y - 2))
                : 0
            color: sidebarList.dropBlocked ? Theme.inkA(0.25) : sidebarList.effectiveAccent
        }

        // Double-click empty list space below the last tab opens a new tab (§2.9)
        MouseArea {
            anchors.fill: parent
            z: -20
            onDoubleClicked: sidebarList.newTabRequested()
        }

        add: Transition {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        remove: Transition {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                to: 0.0
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }

        displaced: Transition {
            enabled: Motion.scale > 0.0
            NumberAnimation {
                property: "y"
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInOutCurve
            }
        }

        delegate: DelegateChooser {
            role: "kind"

            DelegateChoice {
                roleValue: "tab"
                TabRow {
                    id: tabDelegate
                    required property int index
                    required rowKey
                    required tabId
                    required title
                    required url
                    required faviconSource
                    required depth
                    required isActive
                    required isLoaded
                    required isLoading
                    required lifecycleState
                    required agentActive
                    required agentPaused
                    required isAudible
                    required isMuted
                    required isPinned
                    required isPeek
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
                    tabManager: sidebarList.tabManager
                    openOnPress: !sidebarList.organizerMode
                    dropTargetActive: sidebarList.dropTargetRowKey.length > 0 && sidebarList.dropTargetRowKey === rowKey && sidebarList.dropInsertEdge.length === 0
                    splitDropTargetActive: sidebarList.splitDropTargetRowKey.length > 0 && sidebarList.splitDropTargetRowKey === rowKey
                    splitDropInsertLeft: sidebarList.splitDropInsertLeft
                    dragDisplacementY: sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision)
                    suppressHoverHighlight: sidebarList.dragSuppressHover
                    isBeingDragged: isStack
                        ? (sidebarList.draggingStackId.length > 0 && sidebarList.draggingStackId === stackId)
                        : (sidebarList.draggingTabId >= 0 && sidebarList.draggingTabId === tabId)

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
                    onActivateRequested: function(id, focusPage) {
                        sidebarList.openFromRow(id, focusPage)
                    }
                    onFocusPageRequested: sidebarList.focusWebViewRequested()
                    onPressHeldChanged: function(held) { sidebarList.notePressHeld(held) }
                    onUnloadRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.unloadTab(id)
                    }
                    onCloseRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.closeTab(id)
                    }
                    onCloseStackRequested: function(sid) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.closeStack(sid)
                    }
                    onOpenStackRequested: function(sid, sname, anchor) {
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
                    tabManager: sidebarList.tabManager
                    splitDropTargetActive: sidebarList.splitDropTargetRowKey.length > 0 && sidebarList.splitDropTargetRowKey === rowKey
                    dragDisplacementY: sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision)
                    suppressHoverHighlight: sidebarList.dragSuppressHover
                    isBeingDragged: sidebarList.draggingSplitGroupId.length > 0 && sidebarList.draggingSplitGroupId === splitGroupId

                    onHoverStateChanged: function(isNowHovered) {
                        sidebarList.setRowHovered(splitDelegate.rowKey, splitDelegate.index, splitDelegate, isNowHovered)
                    }
                    onActivatePaneRequested: function(id) {
                        sidebarList.activateFromRow(id)
                    }
                    onUnloadPaneRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.unloadTab(id)
                    }
                    onClosePaneRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.closeTab(id)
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
                    required activeInGroup

                    width: listView.width
                    dropTargetActive: (sidebarList.dropTargetRowKey.length > 0 && sidebarList.dropTargetRowKey === rowKey && sidebarList.dropInsertEdge.length === 0)
                        || (sidebarList.dragTargetFolderId.length > 0 && sidebarList.dragTargetFolderId === groupId)
                    dragDisplacementY: sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision)
                    suppressHoverHighlight: sidebarList.dragSuppressHover
                    isBeingDragged: sidebarList.draggingGroupId.length > 0 && sidebarList.draggingGroupId === groupId
                    accentOverride: sidebarList.accentOverride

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
                        sidebarList.openGroupContextMenu(gid, lx, ly, anchor)
                    }
                    onFocusedGroupChanged: function(gid) {
                        sidebarList.lastFocusedGroupId = gid
                    }
                }
            }

            DelegateChoice {
                roleValue: "tileGrid"
                FolderTileGrid {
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
                    required viewMode
                    required tileCount

                    width: listView.width
                    tabManager: sidebarList.tabManager
                    workspaceId: sidebarList.workspaceId
                    gridRowIndex: index
                    openOnPress: !sidebarList.organizerMode
                    folderName: title
                    morphFromHeight: sidebarList.morphGroupId === groupId ? sidebarList.morphFromHeight : 0
                    dragDisplacementY: sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision)
                    suppressHoverHighlight: sidebarList.dragSuppressHover
                    draggingTabId: sidebarList.draggingTabId
                    draggingStackId: sidebarList.draggingStackId
                    draggingSplitGroupId: sidebarList.draggingSplitGroupId
                    dropTargetRowKey: sidebarList.dropTargetRowKey
                    splitDropTargetRowKey: sidebarList.splitDropTargetRowKey
                    splitDropInsertLeft: sidebarList.splitDropInsertLeft
                    gridReorderRowKey: sidebarList.gridReorderRowKey
                    gridReorderEdge: sidebarList.gridReorderEdge
                    openStackId: sidebarList.openStackId

                    onLayoutChanged: sidebarList.bumpLayoutRevision()
                    onTileHoverStateChanged: function(tileItem, isNowHovered) {
                        sidebarList.setTileHovered(tileItem, tileGridDelegate.index, isNowHovered)
                    }
                    onTilePressedForHoverCard: sidebarList.rowPressed()
                    onActivateTabRequested: function(id, focusPage) {
                        sidebarList.openFromRow(id, focusPage)
                    }
                    onActivateStackRequested: function(sid, focusPage) {
                        sidebarList.openStackFromRow(sid, focusPage)
                    }
                    onTileFocusPageRequested: sidebarList.focusWebViewRequested()
                    onTilePressHeldChanged: function(held) { sidebarList.notePressHeld(held) }
                    onOpenStackPopoverRequested: function(sid, sname, anchor) {
                        sidebarList.openStackPopoverRequested(sid, sname, anchor)
                    }
                    onCloseStackPopoverRequested: sidebarList.closeStackPopoverRequested()
                    onCloseTabRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.closeTab(id)
                    }
                    onUnloadTabRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.unloadTab(id)
                    }
                    onCloseStackRequested: function(sid) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.closeStack(sid)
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
                    objectName: "sectionDivider"
                    required property int index
                    width: listView.width
                    pinnedCollapsed: (!sidebarList.organizerMode && sidebarList.tabManager) ? sidebarList.tabManager.pinnedCollapsed : false
                    pinnedCount: (!sidebarList.organizerMode && sidebarList.tabManager) ? sidebarList.tabManager.pinnedCount : 0
                    todayCount: (!sidebarList.organizerMode && sidebarList.tabManager) ? sidebarList.tabManager.todayCount : 0
                    transform: Translate {
                        y: sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision)
                        Behavior on y {
                            enabled: Motion.scale > 0.0
                            NumberAnimation {
                                duration: Motion.folderDisplacementMs
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                        }
                    }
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
                            sidebarList.tabManager.clearTodayTabs()
                    }
                }
            }

            DelegateChoice {
                roleValue: "newTab"
                NewTabRow {
                    objectName: "newTabRowTop"
                    required property int index
                    width: listView.width
                    todayMenuOpen: todayMenu.visible
                    transform: Translate {
                        y: sidebarList.displacementForRowIndex(index, sidebarList._layoutRevision)
                        Behavior on y {
                            enabled: Motion.scale > 0.0
                            NumberAnimation {
                                duration: Motion.folderDisplacementMs
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                        }
                    }
                    onNewTabRequested: sidebarList.newTabRequested()
                    onTodayMenuRequested: function(lx, ly, anchor) {
                        sidebarList.openTodayMenu(lx, ly, anchor)
                    }
                }
            }
        }

        // Inline bottom "+ New Tab" row when list does not overflow (Mac Ardia §2.9)
        footer: Item {
            width: listView.width
            height: (!sidebarList.organizerMode && sidebarList.newTabPosition === "bottom" && !sidebarList.listOverflows)
                ? (Theme.rowH + Theme.rowGap)
                : 0
            visible: height > 0
            transform: Translate {
                y: sidebarList.displacementForRowIndex(listModel.count, sidebarList._layoutRevision)
                Behavior on y {
                    enabled: Motion.scale > 0.0
                    NumberAnimation {
                        duration: Motion.folderDisplacementMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
            }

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
            if (actionId === "open-stack" && targetStackId.length > 0) {
                sidebarList.openStackPopoverRequested(targetStackId, qsTr("Stack"), targetAnchor)
                return
            }
            if (actionId === "rename-stack" && targetStackId.length > 0) {
                sidebarList.openStackPopoverRequested(targetStackId, qsTr("Stack"), targetAnchor)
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
                sidebarList.tabManager.closeStack(targetStackId)
                return
            }
            if (targetTabId < 0)
                return
            if (actionId === "split-new") {
                sidebarList.tabManager.createSplitWithNewTab(targetTabId)
            } else if (actionId === "open-in-mini-ravel") {
                sidebarList.moveSettingsToPeekRequested(targetTabId)
            } else if (actionId === "open-in-peek") {
                sidebarList.tabManager.requestOpenInPeek(targetUrl, targetUrl.length === 0)
            } else if (actionId === "open-in-fallback") {
                FallbackLauncher.openInFallback(targetUrl)
            } else if (actionId === "toggle-fallback-domain") {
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
                sidebarList.tabManager.setTabGroup(targetTabId, "")
            } else if (actionId === "duplicate") {
                sidebarList.tabManager.duplicateTab(targetTabId)
            } else if (actionId === "mute") {
                sidebarList.tabManager.toggleTabMuted(targetTabId)
            } else if (actionId === "allow-agent-again") {
                sidebarList.tabManager.clearAgentTakeOver(targetTabId)
            } else if (actionId === "unload") {
                sidebarList.tabManager.unloadTab(targetTabId)
            } else if (actionId === "close") {
                sidebarList.tabManager.closeTab(targetTabId)
            }
        }
    }

    // Shared in-window PopoverCard for SplitTabRow right-click context menus (RAV-29)
    PopoverCard {
        id: splitContextMenu
        objectName: "splitContextMenu"
        property string targetSplitGroupId: ""
        property int targetPaneTabId: -1
        property int targetPaneIndex: 0
        property int targetPaneCount: 2
        property Item targetAnchor: null

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager || targetSplitGroupId.length === 0)
                return
            if (actionId === "split-new" && targetPaneTabId >= 0) {
                sidebarList.tabManager.createSplitWithNewTab(targetPaneTabId)
            } else if (actionId.indexOf("move-split-space:") === 0) {
                sidebarList.requestMove("split", targetSplitGroupId, actionId.slice("move-split-space:".length), targetAnchor, {})
            } else if (actionId.indexOf("move-pane-space:") === 0 && targetPaneTabId >= 0) {
                sidebarList.requestMove("tab", String(targetPaneTabId), actionId.slice("move-pane-space:".length), targetAnchor, { _unsplitBeforeMove: true })
            } else if (actionId === "swap-panes") {
                var n = Math.max(2, targetPaneCount)
                var a = Math.max(0, Math.min(n - 1, targetPaneIndex))
                var b = (a + 1) % n
                sidebarList.tabManager.swapSplitPanes(targetSplitGroupId, a, b)
            } else if (actionId === "reset-ratios") {
                sidebarList.tabManager.resetSplitPaneRatios(targetSplitGroupId)
            } else if (actionId === "unsplit-pane" && targetPaneTabId >= 0) {
                sidebarList.tabManager.unsplitTab(targetPaneTabId)
            } else if (actionId === "unload-pane" && targetPaneTabId >= 0) {
                sidebarList.tabManager.unloadTab(targetPaneTabId)
            } else if (actionId === "close-pane" && targetPaneTabId >= 0) {
                sidebarList.tabManager.closeTab(targetPaneTabId)
            } else if (actionId === "close-split") {
                sidebarList.tabManager.closeSplitGroup(targetSplitGroupId)
            }
        }
    }

    // Shared in-window PopoverCard for TabGroupSection right-click context menus
    PopoverCard {
        id: groupContextMenu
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
                sidebarList.tabManager.closeGroup(targetGroupId)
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
        objectName: "todayMenu"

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
                    gid = sidebarList.tabManager.createGroup(qsTr("New Group"), true)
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
                sidebarList.tabManager.clearTodayTabs()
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
