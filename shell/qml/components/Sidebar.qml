import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Mac-Ardia sidebar chrome (§1.1, §1.4, §2.1–2.10, §3.1–§3.6, §4.1–§4.4).
Item {
    id: sidebar

    property var tabManager: null
    property var mediaController: null
    property var targetWindow: null
    property bool collapsed: false
    property bool peekMode: false
    property string side: RavelConfig.sidebarSide
    property string newTabPosition: RavelConfig.newTabPosition
    property int maxAllowedWidth: Theme.sidebarMaxWidth
    property Item canvasItem: null
    property var pointerTracker: null
    property bool externalOverlayOpen: false
    property bool canvasMenuOpen: false
    property bool windowActive: targetWindow ? Boolean(targetWindow.active) : true
    property Item organizerColumn: null
    property bool organizerOpen: false

    readonly property bool urlBarFocused: urlPill.editing
    readonly property bool resizing: resizeMouse.resizeDragging
    readonly property bool collapseSnapPending: resizeMouse.collapseSnapActive
    readonly property bool dragActive: dragState.active
    // RAV-53: a row or tile is held down (rows and tiles open their tab on the press, and the press
    // may still become a drag); ChromeHost keeps the hover sidebar up under it.
    readonly property bool pointerHeld: sidebarList.pressHeld || essentialsGrid.pressHeld
    readonly property QtObject dragModel: dragState
    readonly property bool siteControlsOpen: siteControls.visible
    readonly property bool hasOpenOverlay: utilityRow.hasOpenOverlay
        || sidebarList.hasOpenOverlay
        || essentialsGrid.hasOpenMenu
        || urlPill.hasOpenMenu
        || stackPopover.visible
        || stackPopover.hasSubmenuOpen
        || siteControls.visible
        || siteControls.hasSubmenuOpen
        || tabHoverCard.visible
        || archiveDrawer.open
        || sidebarTray.hasOpenOverlay
        || bottomStrip.hasOpenOverlay
        || boundaryConfirm.visible
        || dragState.active

    // Tab hover card suppression (§4.2): intentionally excludes tabHoverCard.visible itself.
    readonly property bool tabHoverSuppressed: !RavelConfig.tabHoverCards
        || dragState.active
        || resizeMouse.resizeDragging
        || resizeMouse.collapseSnapActive
        || sidebarList.hasOpenOverlay
        || stackPopover.visible
        || siteControls.visible
        || urlPill.hasOpenMenu
        || utilityRow.hasOpenOverlay
        || essentialsGrid.hasOpenMenu
        || archiveDrawer.open
        || bottomStrip.hasOpenOverlay
        || sidebarTray.hasOpenOverlay
        || boundaryConfirm.visible
        || externalOverlayOpen
        || canvasMenuOpen
        || !windowActive

    signal toggleCollapsed()
    signal resizeWidthRequested(int newWidth)
    signal resetWidthRequested()
    signal newTabRequested()
    signal focusUrlBarRequested()
    signal focusWebViewRequested()
    signal settingsRequested(string section)
    signal moveSettingsToPeekRequested(int tabId)
    signal commandPaletteRequested()
    signal miniRavelRequested()
    signal historyRequested()
    signal autofillRequested()
    signal sendToRequested(string actionId)
    signal boostCreatedToastRequested(string domain)
    signal toastRequested(string message, bool isInfo)
    signal toggleOrganizerRequested()

    function openSiteControls() {
        siteControls.openNear(urlPill, false)
    }

    function dismissSiteControlsOnEscape() {
        if (siteControls.hasSubmenuOpen)
            siteControls.closeSubmenusInternally()
        else if (siteControls.visible)
            siteControls.close()
    }

    function focusUrlBar() {
        siteControls.close()
        tabHoverCard.dismiss(true)
        urlPill.focusAndSelect()
    }

    function renameFocusedGroup() {
        sidebarList.renameFocusedGroup()
    }

    function openArchiveDrawer() {
        stackPopover.close()
        siteControls.close()
        tabHoverCard.dismiss(true)
        archiveDrawer.openDrawer()
    }

    function closeTransientPopovers() {
        utilityRow.closeAppMenu()
        stackPopover.close()
        siteControls.close()
        tabHoverCard.dismiss(true)
        if (boundaryConfirm.visible)
            boundaryConfirm.close()
        if (organizerColumn && organizerColumn.closePopovers)
            organizerColumn.closePopovers()
        if (archiveDrawer.open)
            archiveDrawer.closeDrawer()
        cancelActiveDrag()
    }

    function openActiveTabMoveMenu() {
        if (!sidebar.tabManager)
            return
        var tid = sidebar.tabManager.activeTabId
        if (tid < 0)
            return
        var rowItem = sidebarList.rowItemForTab(tid)
        sidebarList.openTabContextMenu(tid, false, "", 12, 12, rowItem || urlPill)
    }

    function openNewSpacePopover() {
        bottomStrip.openCreateWorkspacePopover()
    }

    function moveReasonText(code) {
        if (code === "assistant-active")
            return qsTr("Pause the assistant on this tab before moving it.")
        if (code === "automation-destination")
            return qsTr("Tabs can't be moved into the Automation Space.")
        if (code === "same-space")
            return ""
        return qsTr("Can't move here")
    }

    function requestMove(kind, id, wsId, anchorItem, options) {
        if (!sidebar.tabManager || !wsId || wsId.length === 0)
            return false
        var opts = options ? Object.assign({}, options) : {}
        var pre = sidebar.tabManager.checkMoveToWorkspace(kind, String(id), wsId)
        if (!pre.ok) {
            var reason = moveReasonText(String(pre.code || ""))
            if (reason.length > 0)
                sidebar.toastRequested(reason, false)
            return false
        }
        if (pre.needsConfirm) {
            boundaryConfirm.openFor(kind, String(id), wsId, anchorItem || sidebar, opts)
            return false
        }
        var doUnstack = Boolean(opts._unstackBeforeMove)
        var doUnsplit = Boolean(opts._unsplitBeforeMove)
        delete opts._folderTitle
        delete opts._unstackBeforeMove
        delete opts._unsplitBeforeMove
        if (doUnstack)
            sidebar.tabManager.unstackTab(Number(id))
        if (doUnsplit)
            sidebar.tabManager.unsplitTab(Number(id))
        var res
        if (kind === "group")
            res = sidebar.tabManager.moveGroupToWorkspace(String(id), wsId, opts)
        else if (kind === "stack")
            res = sidebar.tabManager.moveStackToWorkspace(String(id), wsId, opts)
        else if (kind === "split")
            res = sidebar.tabManager.moveSplitGroupToWorkspace(String(id), wsId, opts)
        else
            res = sidebar.tabManager.moveTabToWorkspace(Number(id), wsId, opts)
        return Boolean(res && res.ok)
    }

    function cancelActiveDrag() {
        if (!dragState.active)
            return
        stackDwellTimer.stop()
        folderExpandTimer.stop()
        dragAutoScrollTimer.stop()
        dragState.reset()
        if (stackPopover.dragOutActive)
            stackPopover.close()
    }

    onExternalOverlayOpenChanged: {
        if (externalOverlayOpen)
            siteControls.close()
    }

    onCollapsedChanged: {
        if (collapsed) {
            utilityRow.closeAppMenu()
            stackPopover.close()
            siteControls.close()
            tabHoverCard.dismiss(true)
            if (boundaryConfirm.visible)
                boundaryConfirm.close()
            if (archiveDrawer.open)
                archiveDrawer.closeDrawer()
        }
    }

    property string _lastWorkspaceId: tabManager ? String(tabManager.activeWorkspaceId || "") : ""

    Connections {
        target: sidebar.tabManager
        function onActiveWorkspaceChanged() {
            const nextWs = sidebar.tabManager ? String(sidebar.tabManager.activeWorkspaceId || "") : ""
            if (nextWs === sidebar._lastWorkspaceId)
                return
            sidebar._lastWorkspaceId = nextWs
            stackPopover.close()
            siteControls.close()
            tabHoverCard.dismiss(true)
        }
        function onStructureChanged() {
            if (tabHoverCard.visible && tabHoverCard.tabId >= 0 && !sidebarList.hasRowForTab(tabHoverCard.tabId))
                tabHoverCard.dismiss(true)
        }
    }

    readonly property bool isRightSide: side === "right"

    // ---- Shared Drag-and-Drop Coordinator (§3.6 & RAV-47 §3.3, §4.6) ----
    QtObject {
        id: dragState
        property bool active: false
        property string sourceKind: "" // "essential" | "row" | "popoverUnstack" | "group"
        property string sourceListKey: "main" // "main" | "organizer" | "essentials" | "popover"
        property string sourceWorkspaceId: "" // "" for Essentials
        property int sourceSlotIndex: -1
        property int tabId: -1
        property string stackId: ""
        property string splitGroupId: ""
        property bool isPinned: false
        property bool isStack: false
        property bool isSplit: false
        property bool isGroup: false
        property string groupId: ""
        property color folderColor: "transparent"
        property int folderTabCount: 0
        property bool fromTile: false
        property string title: ""
        property string faviconSource: ""
        property real lastGlobalX: 0
        property real lastGlobalY: 0

        // Cross-Space & target list state (RAV-47)
        property string targetListKey: "" // "" | "main" | "organizer" | "dot" | "essentials"
        property string targetWorkspaceId: ""
        property string crossState: "" // "" | "accept" | "confirm" | "blocked"
        property string crossBlockedReason: ""
        property color dotTargetAccent: "transparent"
        property string dropInsertEdge: "" // "" | "top" | "bottom"
        property string _cachedCrossListKey: ""
        property string _cachedCrossWsId: ""
        property string _cachedCrossState: ""
        property string _cachedCrossReason: ""

        // Pending 220ms dwell target & live folder drag container/displacement state (RAV-32)
        property string dwellKind: "" // "" | "essentialStack" | "pinnedStack" | "splitTab" | "folder"
        property int dwellTargetTabId: -1
        property int dwellTargetSlotIndex: -1
        property string dwellTargetGroupId: ""
        property string dwellTargetRowKey: ""
        property bool dwellInsertLeft: false
        property bool dwellReady: false
        property string dragTargetFolderId: ""
        property int dragFolderInsertIndex: -1
        property int dragFolderAnchorTabId: -1
        property bool dragFolderInsertAfter: false
        property string gridReorderRowKey: ""
        property string gridReorderEdge: ""
        property int essentialReorderSlot: -1
        property string essentialReorderZone: ""

        function dragKind() {
            if (isGroup)
                return "group"
            if (isSplit)
                return "split"
            if (isStack && sourceKind !== "popoverUnstack")
                return "stack"
            return "tab"
        }

        function dragEntityId() {
            if (isGroup)
                return groupId
            if (isSplit)
                return splitGroupId
            if (isStack && sourceKind !== "popoverUnstack")
                return stackId
            return String(tabId)
        }

        function reset() {
            active = false
            sourceKind = ""
            sourceListKey = "main"
            sourceWorkspaceId = ""
            sourceSlotIndex = -1
            tabId = -1
            stackId = ""
            splitGroupId = ""
            isPinned = false
            isStack = false
            isSplit = false
            isGroup = false
            groupId = ""
            folderColor = "transparent"
            folderTabCount = 0
            fromTile = false
            title = ""
            faviconSource = ""
            targetListKey = ""
            targetWorkspaceId = ""
            crossState = ""
            crossBlockedReason = ""
            dotTargetAccent = "transparent"
            _cachedCrossListKey = ""
            _cachedCrossWsId = ""
            _cachedCrossState = ""
            _cachedCrossReason = ""
            essentialReorderSlot = -1
            essentialReorderZone = ""
            bottomStrip.spaceDropTargetWorkspaceId = ""
            bottomStrip.spaceDropState = ""
            bottomStrip.spaceDropBlockedReason = ""
            clearDwell()
        }

        function clearDwell() {
            dwellKind = ""
            dwellTargetTabId = -1
            dwellTargetSlotIndex = -1
            dwellTargetGroupId = ""
            dwellTargetRowKey = ""
            dwellInsertLeft = false
            dwellReady = false
            dragTargetFolderId = ""
            dragFolderInsertIndex = -1
            dragFolderAnchorTabId = -1
            dragFolderInsertAfter = false
            gridReorderRowKey = ""
            gridReorderEdge = ""
            dropInsertEdge = ""
            essentialReorderSlot = -1
            essentialReorderZone = ""
            stackDwellTimer.stop()
            folderExpandTimer.stop()
        }
    }

    Timer {
        id: stackDwellTimer
        interval: Motion.dwellDelay
        repeat: false
        onTriggered: {
            if (dragState.active && dragState.dwellKind.length > 0)
                dragState.dwellReady = true
        }
    }

    Timer {
        id: folderExpandTimer
        interval: Motion.folderExpandDwellDelay
        repeat: false
        onTriggered: {
            if (dragState.active && dragState.dwellKind === "folder"
                && dragState.dwellTargetGroupId.length > 0 && sidebar.tabManager) {
                var targetGid = dragState.dwellTargetGroupId
                sidebar.tabManager.setGroupExpanded(targetGid, true)
                var hitTarget = sidebar.listUnderPointer(dragState.lastGlobalX, dragState.lastGlobalY)
                var activeList = hitTarget ? hitTarget.list : sidebarList
                if (sidebar.tabManager.groupViewMode(targetGid) === "grid") {
                    sidebar.updateDragPosition(dragState.lastGlobalX, dragState.lastGlobalY)
                } else {
                    var lp = activeList.mapFromGlobal(dragState.lastGlobalX, dragState.lastGlobalY)
                    var grpIdx = activeList.hitTestLocal(lp.x, lp.y).index
                    if (grpIdx >= 0)
                        dragState.dragFolderInsertIndex = grpIdx + 1
                }
            }
        }
    }

    Timer {
        id: dragAutoScrollTimer
        interval: 16
        repeat: true
        running: dragState.active
        onTriggered: {
            var hitTarget = sidebar.listUnderPointer(dragState.lastGlobalX, dragState.lastGlobalY)
            var activeList = hitTarget ? hitTarget.list : sidebarList
            var localList = activeList.mapFromGlobal(dragState.lastGlobalX, dragState.lastGlobalY)
            activeList.applyDragAutoScroll(localList.y, 0.016)
        }
    }

    function listUnderPointer(gx, gy) {
        var org = (sidebar.organizerColumn && sidebar.organizerColumn.visible) ? sidebar.organizerColumn.list : null
        if (org && org.visible) {
            var p = org.mapFromGlobal(gx, gy)
            if (p.x >= 0 && p.y >= 0 && p.x <= org.width && p.y <= org.height)
                return { list: org, key: "organizer", ws: String(sidebar.organizerColumn.workspaceId || "") }
        }
        var m = sidebarList.mapFromGlobal(gx, gy)
        if (m.x >= 0 && m.y >= 0 && m.x <= sidebarList.width && m.y <= sidebarList.height)
            return { list: sidebarList, key: "main", ws: sidebar.tabManager ? String(sidebar.tabManager.activeWorkspaceId || "") : "" }
        return null
    }

    function _resolveSourceWorkspace(listKey, sourceKind, groupId) {
        if (sourceKind === "essential")
            return ""
        if (groupId && groupId.length > 0 && sidebar.tabManager)
            return String(sidebar.tabManager.groupWorkspaceId(groupId) || "")
        if (listKey === "organizer" && sidebar.organizerColumn)
            return String(sidebar.organizerColumn.workspaceId || "")
        return sidebar.tabManager ? String(sidebar.tabManager.activeWorkspaceId || "") : ""
    }

    function beginDrag(sourceKind, slotIdx, tabId, isPinned, isStack, stackId, title, fav, gx, gy) {
        beginDragFromList(sourceKind === "essential" ? "essentials" : (sourceKind === "popoverUnstack" ? "popover" : "main"),
            sourceKind, slotIdx, tabId, isPinned, isStack, stackId, title, fav, gx, gy, false)
    }

    function beginTileDrag(tabId, isPinned, isStack, stackId, title, fav, gx, gy) {
        beginDragFromList("main", "row", -1, tabId, isPinned, isStack, stackId, title, fav, gx, gy, true)
    }

    function beginDragFromList(listKey, sourceKind, slotIdx, tabId, isPinned, isStack, stackId, title, fav, gx, gy, fromTile) {
        dragState.reset()
        dragState.active = true
        dragState.sourceListKey = listKey
        dragState.sourceKind = sourceKind
        dragState.sourceSlotIndex = slotIdx
        dragState.tabId = tabId
        dragState.isPinned = isPinned
        dragState.isStack = isStack
        dragState.stackId = stackId
        dragState.fromTile = Boolean(fromTile)
        dragState.title = title
        dragState.faviconSource = fav
        dragState.sourceWorkspaceId = _resolveSourceWorkspace(listKey, sourceKind, "")
        updateDragPosition(gx, gy)
    }

    function beginSplitDrag(splitGroupId, leadTabId, isPinned, title, fav, gx, gy) {
        beginSplitDragFromList("main", splitGroupId, leadTabId, isPinned, title, fav, gx, gy, false)
    }

    function beginSplitTileDrag(splitGroupId, leadTabId, isPinned, title, fav, gx, gy) {
        beginSplitDragFromList("main", splitGroupId, leadTabId, isPinned, title, fav, gx, gy, true)
    }

    function beginSplitDragFromList(listKey, splitGroupId, leadTabId, isPinned, title, fav, gx, gy, fromTile) {
        dragState.reset()
        dragState.active = true
        dragState.sourceListKey = listKey
        dragState.sourceKind = "row"
        dragState.sourceSlotIndex = -1
        dragState.tabId = leadTabId
        dragState.isPinned = isPinned
        dragState.isStack = false
        dragState.stackId = ""
        dragState.isSplit = true
        dragState.fromTile = Boolean(fromTile)
        dragState.splitGroupId = splitGroupId ? String(splitGroupId) : ""
        dragState.title = title
        dragState.faviconSource = fav
        dragState.sourceWorkspaceId = _resolveSourceWorkspace(listKey, "row", "")
        updateDragPosition(gx, gy)
    }

    function beginGroupDrag(listKey, groupId, isPinned, title, folderColor, childCount, gx, gy) {
        dragState.reset()
        dragState.active = true
        dragState.sourceListKey = listKey
        dragState.sourceKind = "group"
        dragState.isGroup = true
        dragState.groupId = groupId ? String(groupId) : ""
        dragState.isPinned = Boolean(isPinned)
        dragState.title = title ? String(title) : ""
        dragState.folderColor = folderColor !== undefined ? folderColor : "transparent"
        dragState.folderTabCount = Number(childCount || 0)
        dragState.sourceWorkspaceId = _resolveSourceWorkspace(listKey, "group", dragState.groupId)
        updateDragPosition(gx, gy)
    }

    function _isCrossSpaceTarget(target) {
        if (!target || !target.ws || target.ws.length === 0)
            return false
        if (dragState.sourceKind === "essential")
            return target.key === "organizer"
        return dragState.sourceWorkspaceId.length > 0 && target.ws !== dragState.sourceWorkspaceId
    }

    function _evaluateListHit(target, gx, gy) {
        var list = target.list
        var isCrossSpace = _isCrossSpaceTarget(target)

        dragState.targetListKey = target.key
        dragState.targetWorkspaceId = target.ws

        if (isCrossSpace) {
            if (dragState._cachedCrossListKey !== target.key || dragState._cachedCrossWsId !== target.ws) {
                var pre = sidebar.tabManager
                    ? sidebar.tabManager.checkMoveToWorkspace(dragState.dragKind(), dragState.dragEntityId(), target.ws)
                    : { ok: false, code: "invalid-destination", needsConfirm: false }
                dragState._cachedCrossListKey = target.key
                dragState._cachedCrossWsId = target.ws
                dragState._cachedCrossState = !pre.ok ? "blocked" : (pre.needsConfirm ? "confirm" : "accept")
                dragState._cachedCrossReason = pre.ok ? "" : String(pre.code || "")
            }
            dragState.crossState = dragState._cachedCrossState
            dragState.crossBlockedReason = dragState._cachedCrossReason
        } else {
            dragState.crossState = ""
            dragState.crossBlockedReason = ""
        }

        var listLocal = list.mapFromGlobal(gx, gy)
        var lHit = list.hitTestLocal(listLocal.x, listLocal.y)

        // Folder drags never nest into folders, stack, or split — show a clean reorder line on row edges.
        if (dragState.isGroup) {
            dragState.clearDwell()
            if (lHit.kind === "tab" || lHit.kind === "split" || lHit.kind === "group") {
                if (lHit.kind !== "group" || lHit.groupId !== dragState.groupId) {
                    dragState.dwellTargetRowKey = lHit.rowKey
                    dragState.dropInsertEdge = (lHit.zone === "bottom" || lHit.relY >= 0.5) ? "bottom" : "top"
                }
            }
            return
        }

        // 2a. Dragging over a COLLAPSED folder header:
        if (lHit.kind === "group" && !lHit.isExpanded && lHit.groupId.length > 0) {
            if (lHit.relY < 0.24) {
                dragState.clearDwell()
                if (isCrossSpace) {
                    dragState.dwellTargetRowKey = lHit.rowKey
                    dragState.dropInsertEdge = "top"
                }
                return
            }
            var sameCollapsedFolder = (dragState.dwellKind === "folder" && dragState.dwellTargetGroupId === lHit.groupId)
            if (!sameCollapsedFolder) {
                dragState.clearDwell()
                dragState.dwellKind = "folder"
                dragState.dwellTargetGroupId = lHit.groupId
                dragState.dwellTargetRowKey = lHit.rowKey
                dragState.dwellReady = true
                folderExpandTimer.restart()
            }
            dragState.dragTargetFolderId = lHit.groupId
            dragState.dragFolderInsertIndex = -1
            dragState.dragFolderAnchorTabId = -1
            dragState.dragFolderInsertAfter = false
            return
        }

        // 2b. Check undisplaced expanded folder container bounds (zero dead zones, zero oscillation, RAV-32).
        var folderHit = list.hitTestExpandedFolderAt(listLocal.x, listLocal.y, dragState.dragTargetFolderId)
        var enclosingFolderId = folderHit.valid
            ? folderHit.groupId
            : ((lHit.index >= 0) ? list.enclosingExpandedGroupIdForRow(lHit.index) : "")

        // Preserve top ~24% reorder strip above an expanded folder header!
        if (lHit.kind === "group" && lHit.isExpanded && lHit.relY < 0.24 && !folderHit.valid) {
            dragState.clearDwell()
            if (isCrossSpace) {
                dragState.dwellTargetRowKey = lHit.rowKey
                dragState.dropInsertEdge = "top"
            }
            return
        }

        // Stack & split dwells are DISABLED across Spaces (RAV-47 §4.6).
        var pointerOnFolderChild = !folderHit.valid
            || (lHit.index > folderHit.startIdx && lHit.index <= folderHit.endIdx)

        if (!isCrossSpace && pointerOnFolderChild && lHit.kind === "tab" && lHit.isPinned && lHit.zone === "center"
            && lHit.tabId >= 0 && lHit.tabId !== dragState.tabId
            && !dragState.isSplit
            && (dragState.isPinned || dragState.sourceKind === "popoverUnstack")) {
            if (dragState.dwellKind !== "pinnedStack" || dragState.dwellTargetTabId !== lHit.tabId) {
                stackDwellTimer.stop()
                folderExpandTimer.stop()
                dragState.dwellKind = "pinnedStack"
                dragState.dwellTargetTabId = lHit.tabId
                dragState.dwellTargetSlotIndex = -1
                dragState.dwellTargetGroupId = ""
                dragState.dwellTargetRowKey = lHit.rowKey
                dragState.dropInsertEdge = ""
                dragState.dwellReady = false
                stackDwellTimer.restart()
            }
            dragState.dragTargetFolderId = enclosingFolderId
            dragState.dragFolderInsertIndex = -1
            dragState.gridReorderRowKey = ""
            dragState.gridReorderEdge = ""
            return
        }

        var canDragIntoSplit = !isCrossSpace && dragState.sourceKind === "row"
            && !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0
        if (pointerOnFolderChild && canDragIntoSplit && lHit.zone === "center") {
            var validStandaloneTarget = lHit.kind === "tab" && !lHit.isStack
                && lHit.tabId >= 0 && lHit.tabId !== dragState.tabId
                && (!lHit.isPinned || !dragState.isPinned)
            var validSplitRowTarget = lHit.kind === "split"
                && lHit.splitGroupId.length > 0 && lHit.splitPaneCount < 3
                && lHit.tabId >= 0 && lHit.tabId !== dragState.tabId
            if (validStandaloneTarget || validSplitRowTarget) {
                dragState.dwellInsertLeft = (lHit.relX < 0.5)
                if (dragState.dwellKind !== "splitTab" || dragState.dwellTargetRowKey !== lHit.rowKey) {
                    stackDwellTimer.stop()
                    folderExpandTimer.stop()
                    dragState.dwellKind = "splitTab"
                    dragState.dwellTargetTabId = lHit.tabId
                    dragState.dwellTargetSlotIndex = -1
                    dragState.dwellTargetGroupId = ""
                    dragState.dwellTargetRowKey = lHit.rowKey
                    dragState.dropInsertEdge = ""
                    dragState.dwellInsertLeft = (lHit.relX < 0.5)
                    dragState.dwellReady = false
                    stackDwellTimer.restart()
                }
                dragState.dragTargetFolderId = enclosingFolderId
                dragState.dragFolderInsertIndex = -1
                dragState.gridReorderRowKey = ""
                dragState.gridReorderEdge = ""
                return
            }
        }

        // 2c. Anywhere inside an expanded folder's undisplaced span
        if (folderHit.valid) {
            stackDwellTimer.stop()
            folderExpandTimer.stop()
            dragState.dwellKind = "folder"
            dragState.dwellTargetTabId = -1
            dragState.dwellTargetSlotIndex = -1
            dragState.dwellTargetGroupId = folderHit.groupId
            dragState.dwellTargetRowKey = folderHit.headerRowKey
            dragState.dropInsertEdge = ""
            dragState.dwellReady = true
            dragState.dragTargetFolderId = folderHit.groupId
            dragState.dragFolderInsertIndex = folderHit.insertRowIdx
            dragState.dragFolderAnchorTabId = folderHit.anchorTabId
            dragState.dragFolderInsertAfter = folderHit.insertAfter
            dragState.gridReorderRowKey = folderHit.gridEdgeRowKey ? String(folderHit.gridEdgeRowKey) : ""
            dragState.gridReorderEdge = folderHit.gridEdge ? String(folderHit.gridEdge) : ""
            return
        }

        dragState.clearDwell()
        if (isCrossSpace && (lHit.kind === "tab" || lHit.kind === "split")) {
            dragState.dwellTargetRowKey = lHit.rowKey
            dragState.dropInsertEdge = (lHit.zone === "bottom" || lHit.relY >= 0.5) ? "bottom" : "top"
        } else if (!isCrossSpace && dragState.sourceKind === "row" && !dragState.isStack
            && (lHit.kind === "tab" || lHit.kind === "split") && (lHit.zone === "top" || lHit.zone === "bottom")
            && lHit.tabId >= 0 && lHit.tabId !== dragState.tabId
            && (!dragState.isSplit || lHit.splitGroupId !== dragState.splitGroupId)) {
            // RAV-53 item 12: a same-Space reorder shows where the row will land, with the same
            // edge rule finishDrag uses (bottom zone: after the row, top zone: before it).
            dragState.dwellTargetRowKey = lHit.rowKey
            dragState.dropInsertEdge = lHit.zone === "bottom" ? "bottom" : "top"
        }
    }

    function updateDragPosition(gx, gy) {
        if (!dragState.active)
            return
        dragState.lastGlobalX = gx
        dragState.lastGlobalY = gy

        var pLocal = sidebar.mapFromGlobal(gx, gy)
        dragGhost.pointerX = pLocal.x
        dragGhost.pointerY = pLocal.y

        // 0. Space dots hit-test (RAV-47 §3.3 — evaluated BEFORE Essentials; hover NEVER switches Space!)
        var dotHit = bottomStrip.spaceSwitcherHit(gx, gy)
        if (dotHit.workspaceId && dotHit.workspaceId.length > 0 && sidebar.tabManager) {
            var dotPre = sidebar.tabManager.checkMoveToWorkspace(dragState.dragKind(), dragState.dragEntityId(), dotHit.workspaceId)
            var dotState = !dotPre.ok ? "blocked" : (dotPre.needsConfirm ? "confirm" : "accept")
            dragState.targetListKey = "dot"
            dragState.targetWorkspaceId = dotHit.workspaceId
            dragState.crossState = dotState
            dragState.crossBlockedReason = dotPre.ok ? "" : String(dotPre.code || "")
            dragState.dotTargetAccent = dotHit.accent
            bottomStrip.spaceDropTargetWorkspaceId = dotHit.workspaceId
            bottomStrip.spaceDropState = dotState
            bottomStrip.spaceDropBlockedReason = dragState.crossBlockedReason
            dragState.clearDwell()
            return
        } else {
            bottomStrip.spaceDropTargetWorkspaceId = ""
            bottomStrip.spaceDropState = ""
            bottomStrip.spaceDropBlockedReason = ""
            dragState.dotTargetAccent = "transparent"
        }

        // 1. Check Essentials grid hit (accepts Essential, popoverUnstack, and any single Today/Pinned tab; rejects folders/stacks/splits)
        if (essentialsGrid.visible) {
            var egLocal = essentialsGrid.mapFromGlobal(gx, gy)
            var eHit = essentialsGrid.hitTestLocal(egLocal.x, egLocal.y)
            if (eHit.inGrid) {
                dragState.targetListKey = "essentials"
                dragState.targetWorkspaceId = ""
                dragState.crossState = ""
                dragState.crossBlockedReason = ""
                var canTargetEssential = !dragState.isGroup
                    && ((dragState.sourceKind === "essential")
                        || (dragState.sourceKind === "popoverUnstack")
                        || (dragState.sourceKind === "row" && !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0))
                if (eHit.slotIndex >= 0 && canTargetEssential) {
                    var sameEssential = (dragState.sourceKind === "essential" && eHit.slotIndex === dragState.sourceSlotIndex)
                        || (dragState.sourceKind === "popoverUnstack" && eHit.stackId.length > 0 && eHit.stackId === dragState.stackId)
                    if (!sameEssential && eHit.zone === "center") {
                        dragState.essentialReorderSlot = -1
                        dragState.essentialReorderZone = ""
                        if (dragState.dwellKind !== "essentialStack" || dragState.dwellTargetSlotIndex !== eHit.slotIndex) {
                            dragState.clearDwell()
                            dragState.dwellKind = "essentialStack"
                            dragState.dwellTargetSlotIndex = eHit.slotIndex
                            dragState.dwellTargetTabId = eHit.tabId
                            stackDwellTimer.restart()
                        }
                    } else if (!sameEssential && (eHit.zone === "left" || eHit.zone === "right")) {
                        dragState.clearDwell()
                        dragState.essentialReorderSlot = eHit.slotIndex
                        dragState.essentialReorderZone = eHit.zone
                    } else {
                        dragState.clearDwell()
                    }
                } else {
                    dragState.clearDwell()
                }
                return
            }
        }

        // 2. Check SidebarList under pointer (main or organizer)
        var target = listUnderPointer(gx, gy)
        if (target) {
            _evaluateListHit(target, gx, gy)
            return
        }

        dragState.clearDwell()
        dragState.targetListKey = ""
        dragState.targetWorkspaceId = ""
        dragState.crossState = ""
        dragState.crossBlockedReason = ""
    }

    function _buildCrossSpacePlacement(target, lHit) {
        var opts = {}
        if (!dragState.isGroup && dragState.dwellReady && dragState.dwellKind === "folder" && dragState.dwellTargetGroupId.length > 0) {
            opts.targetGroupId = dragState.dwellTargetGroupId
            if (dragState.dragFolderAnchorTabId >= 0) {
                opts.anchorTabId = dragState.dragFolderAnchorTabId
                opts.insertAfter = dragState.dragFolderInsertAfter
            }
            return opts
        }
        if (lHit.kind === "group" && lHit.groupId.length > 0) {
            var firstId = target.list.firstChildTabIdForGroup(lHit.groupId)
            if (firstId >= 0) {
                opts.anchorTabId = firstId
                opts.insertAfter = (lHit.zone === "bottom" || lHit.relY >= 0.5)
            } else {
                opts.section = lHit.isPinned ? "pinned" : "today"
            }
            return opts
        }
        if ((lHit.kind === "tab" || lHit.kind === "split") && lHit.tabId >= 0) {
            opts.anchorTabId = lHit.tabId
            opts.insertAfter = (lHit.zone === "bottom" || lHit.relY >= 0.5)
            return opts
        }
        if (lHit.kind === "divider" || lHit.aboveDivider)
            opts.section = "pinned"
        else
            opts.section = "today"
        return opts
    }

    function finishDrag(gx, gy) {
        if (!dragState.active)
            return
        stackDwellTimer.stop()
        folderExpandTimer.stop()

        if (!sidebar.tabManager || (gx < 0 && gy < 0)) {
            dragState.reset()
            return
        }

        // 0. Drop on a Space dot (RAV-47 §3.3)
        var dotHit = bottomStrip.spaceSwitcherHit(gx, gy)
        if (dotHit.workspaceId && dotHit.workspaceId.length > 0) {
            var wsId = dotHit.workspaceId
            var dotItem = bottomStrip.spaceDotItemFor(wsId)
            var dKind = dragState.dragKind()
            var dEntityId = dragState.dragEntityId()
            var dOpts = {}
            if (dragState.isGroup)
                dOpts._folderTitle = dragState.title
            if (dragState.sourceKind === "popoverUnstack")
                dOpts._unstackBeforeMove = true
            var dotPre = sidebar.tabManager.checkMoveToWorkspace(dKind, dEntityId, wsId)
            if (!dotPre.ok) {
                var errTxt = moveReasonText(String(dotPre.code || ""))
                if (errTxt.length > 0)
                    sidebar.toastRequested(errTxt, false)
            } else if (dotPre.needsConfirm) {
                boundaryConfirm.openFor(dKind, dEntityId, wsId, dotItem || bottomStrip, dOpts)
            } else {
                if (dotItem) {
                    var dotCenter = dotItem.mapToItem(sidebar, dotItem.width * 0.5, dotItem.height * 0.5)
                    dragGhost.playAbsorbTo(dotCenter.x, dotCenter.y)
                }
                bottomStrip.pulseSpaceDotAbsorb(wsId)
                requestMove(dKind, dEntityId, wsId, dotItem || bottomStrip, dOpts)
            }
            dragState.reset()
            return
        }

        // 1. Check cross-Space list drop before same-Space dwell/reorder (RAV-47 §4.6)
        var target = listUnderPointer(gx, gy)
        if (target && _isCrossSpaceTarget(target)) {
            var crossLocal = target.list.mapFromGlobal(gx, gy)
            var crossHit = target.list.hitTestLocal(crossLocal.x, crossLocal.y)
            var cKind = dragState.dragKind()
            var cEntityId = dragState.dragEntityId()
            var cOpts = _buildCrossSpacePlacement(target, crossHit)
            if (dragState.isGroup)
                cOpts._folderTitle = dragState.title
            if (dragState.sourceKind === "popoverUnstack")
                cOpts._unstackBeforeMove = true
            var crossPre = sidebar.tabManager.checkMoveToWorkspace(cKind, cEntityId, target.ws)
            if (!crossPre.ok) {
                var cErr = moveReasonText(String(crossPre.code || ""))
                if (cErr.length > 0)
                    sidebar.toastRequested(cErr, false)
            } else if (crossPre.needsConfirm) {
                var anchorRow = (crossHit.rowKey && crossHit.rowKey.length > 0)
                    ? target.list.rowItemForKey(crossHit.rowKey)
                    : null
                boundaryConfirm.openFor(cKind, cEntityId, target.ws, anchorRow || target.list, cOpts)
            } else {
                requestMove(cKind, cEntityId, target.ws, target.list, cOpts)
            }
            dragState.reset()
            return
        }

        // Folder drag on same list: reorder or move between Pinned/Today via moveGroupToWorkspace
        if (dragState.isGroup) {
            if (target) {
                var gLocal = target.list.mapFromGlobal(gx, gy)
                var gHit = target.list.hitTestLocal(gLocal.x, gLocal.y)
                if (gHit.kind !== "none") {
                    var gOpts = _buildCrossSpacePlacement(target, gHit)
                    sidebar.tabManager.moveGroupToWorkspace(dragState.groupId, target.ws, gOpts)
                }
            }
            dragState.reset()
            return
        }

        // 2. Committed 220ms same-Space dwell target (stacking, split, or dropping into folder)
        if (dragState.dwellReady) {
            var dwellList = target ? target.list : sidebarList
            var dwellWs = target ? target.ws : (sidebar.tabManager ? String(sidebar.tabManager.activeWorkspaceId || "") : "")
            if (dragState.dwellKind === "essentialStack" && dragState.dwellTargetTabId >= 0) {
                if (dragState.sourceKind === "popoverUnstack") {
                    sidebar.tabManager.unstackTab(dragState.tabId)
                    sidebar.tabManager.setTabEssential(dragState.tabId, true)
                } else if (dragState.sourceKind === "row" && !dragState.isStack) {
                    sidebar.tabManager.setTabEssential(dragState.tabId, true)
                }
                sidebar.tabManager.stackTabs(dragState.dwellTargetTabId, dragState.tabId)
            } else if (dragState.dwellKind === "pinnedStack" && dragState.dwellTargetTabId >= 0) {
                if (dragState.sourceKind === "popoverUnstack") {
                    sidebar.tabManager.unstackTab(dragState.tabId)
                    sidebar.tabManager.moveTabToPinned(dragState.tabId, -1, dwellWs)
                }
                sidebar.tabManager.stackTabs(dragState.dwellTargetTabId, dragState.tabId)
            } else if (dragState.dwellKind === "splitTab" && dragState.dwellTargetTabId >= 0) {
                var activateSplit = !target || target.key !== "organizer"
                sidebar.tabManager.splitTabs(dragState.dwellTargetTabId, dragState.tabId, dragState.dwellInsertLeft, activateSplit)
            } else if (dragState.dwellKind === "folder" && dragState.dwellTargetGroupId.length > 0) {
                sidebar.noteDropDeparture()
                if (dragState.isSplit && dragState.splitGroupId.length > 0) {
                    sidebar.tabManager.setSplitGroupFolder(dragState.splitGroupId, dragState.dwellTargetGroupId)
                } else if (dragState.isStack && dragState.sourceKind !== "popoverUnstack") {
                    if (dragState.isPinned && dragState.stackId.length > 0)
                        sidebar.tabManager.moveStackIntoGroup(dragState.stackId, dragState.dwellTargetGroupId)
                } else {
                    if (dragState.sourceKind === "popoverUnstack")
                        sidebar.tabManager.unstackTab(dragState.tabId)
                    if (dragState.dragFolderAnchorTabId >= 0 && dragState.dragFolderAnchorTabId !== dragState.tabId) {
                        sidebar.tabManager.reorderTabRelative(
                            dragState.tabId,
                            dragState.dragFolderAnchorTabId,
                            dragState.dragFolderInsertAfter)
                        sidebar.tabManager.moveTabIntoGroup(dragState.tabId, dragState.dwellTargetGroupId)
                    } else {
                        var firstChildId = dwellList.firstChildTabIdForGroup(dragState.dwellTargetGroupId)
                        if (firstChildId >= 0 && firstChildId !== dragState.tabId && !dragState.dragFolderInsertAfter && dwellList.isGroupExpanded(dragState.dwellTargetGroupId)) {
                            sidebar.tabManager.reorderTabRelative(dragState.tabId, firstChildId, false)
                            sidebar.tabManager.moveTabIntoGroup(dragState.tabId, dragState.dwellTargetGroupId)
                        } else {
                            sidebar.tabManager.moveTabIntoGroup(dragState.tabId, dragState.dwellTargetGroupId)
                        }
                    }
                }
            }
            dragState.reset()
            return
        }

        // 3. Drop inside Essentials grid (reorder, promote-at-slot, or popover unstack)
        if (essentialsGrid.visible) {
            var egLocal = essentialsGrid.mapFromGlobal(gx, gy)
            var eHit = essentialsGrid.hitTestLocal(egLocal.x, egLocal.y)
            if (eHit.inGrid) {
                sidebar.noteDropDeparture()
                if (eHit.slotIndex >= 0) {
                    var insertSlot = eHit.zone === "right" ? (eHit.slotIndex + 1) : eHit.slotIndex
                    if (dragState.sourceKind === "essential" && eHit.slotIndex !== dragState.sourceSlotIndex) {
                        sidebar.tabManager.reorderEssentialSlot(dragState.sourceSlotIndex, eHit.slotIndex)
                    } else if (dragState.sourceKind === "popoverUnstack") {
                        if (eHit.stackId !== dragState.stackId) {
                            sidebar.tabManager.unstackTab(dragState.tabId)
                            sidebar.tabManager.promoteTabToEssentialAt(dragState.tabId, insertSlot)
                        }
                    } else if (dragState.sourceKind === "row" && !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0) {
                        sidebar.tabManager.promoteTabToEssentialAt(dragState.tabId, insertSlot)
                    }
                } else if (eHit.zone === "empty") {
                    if (dragState.sourceKind === "essential" && essentialsGrid.count > 0) {
                        sidebar.tabManager.reorderEssentialSlot(dragState.sourceSlotIndex, essentialsGrid.count - 1)
                    } else if (dragState.sourceKind === "popoverUnstack") {
                        sidebar.tabManager.unstackTab(dragState.tabId)
                        sidebar.tabManager.setTabEssential(dragState.tabId, true)
                    } else if (dragState.sourceKind === "row" && !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0) {
                        sidebar.tabManager.setTabEssential(dragState.tabId, true)
                    }
                }
                dragState.reset()
                return
            }
        }

        // 4. Drop inside same-Space SidebarList (reorder, pin above divider, unpin below divider, unstack)
        var dropTarget = target || { list: sidebarList, key: "main", ws: sidebar.tabManager ? String(sidebar.tabManager.activeWorkspaceId || "") : "" }
        var listLocal = dropTarget.list.mapFromGlobal(gx, gy)
        var lHit = dropTarget.list.hitTestLocal(listLocal.x, listLocal.y)
        if (dropTarget.key === "main")
            sidebar.noteDropDeparture()
        if (lHit.kind !== "none") {
            if (dragState.sourceKind === "popoverUnstack") {
                sidebar.tabManager.unstackTab(dragState.tabId)
                if (lHit.aboveDivider)
                    sidebar.tabManager.moveTabToPinned(dragState.tabId, -1, dropTarget.ws)
                else
                    sidebar.tabManager.moveTabToToday(dragState.tabId, -1, dropTarget.ws)
            } else if (dragState.isSplit && dragState.splitGroupId.length > 0) {
                if ((lHit.kind === "tab" || lHit.kind === "split") && lHit.tabId >= 0
                    && lHit.splitGroupId !== dragState.splitGroupId) {
                    sidebar.tabManager.reorderSplitGroupRelative(dragState.splitGroupId, lHit.tabId, lHit.zone === "bottom")
                } else if (lHit.kind === "divider" || lHit.aboveDivider) {
                    sidebar.tabManager.setSplitGroupPinned(dragState.splitGroupId, true)
                } else {
                    sidebar.tabManager.setSplitGroupPinned(dragState.splitGroupId, false)
                }
            } else if (dragState.isStack) {
                if (dragState.sourceKind === "row" && dragState.isPinned && dragState.stackId.length > 0
                    && lHit.kind === "tab" && lHit.isPinned && lHit.tabId >= 0) {
                    sidebar.tabManager.reorderStackRelative(dragState.stackId, lHit.tabId, lHit.zone === "bottom")
                }
            } else if (lHit.kind === "group" && lHit.relY < 0.24 && lHit.groupId.length > 0) {
                var firstInGrp = dropTarget.list.firstChildTabIdForGroup(lHit.groupId)
                if (firstInGrp >= 0 && firstInGrp !== dragState.tabId)
                    sidebar.tabManager.reorderTabRelative(dragState.tabId, firstInGrp, false)
                sidebar.tabManager.setTabGroup(dragState.tabId, "")
                sidebar.tabManager.setTabPinned(dragState.tabId, lHit.isPinned)
            } else if ((lHit.kind === "tab" || lHit.kind === "split") && lHit.tabId >= 0 && lHit.tabId !== dragState.tabId) {
                sidebar.tabManager.reorderTabRelative(dragState.tabId, lHit.tabId, lHit.zone === "bottom")
            } else if (lHit.kind === "divider" || lHit.aboveDivider) {
                sidebar.tabManager.moveTabToPinned(dragState.tabId, -1, dropTarget.ws)
            } else {
                sidebar.tabManager.moveTabToToday(dragState.tabId, -1, dropTarget.ws)
            }
        } else if (dragState.sourceKind === "popoverUnstack") {
            var sbLocal = sidebar.mapFromGlobal(gx, gy)
            if (sbLocal.x >= 0 && sbLocal.x <= sidebar.width && sbLocal.y >= 0 && sbLocal.y <= sidebar.height)
                sidebar.tabManager.unstackTab(dragState.tabId)
        }

        dragState.reset()
    }

    // ---- Two-finger horizontal trackpad swipe over sidebar for Workspace switching (§4.3) ----
    property real swipeOffsetX: 0
    property bool swipeActive: false

    Timer {
        id: swipeSettleTimer
        interval: 160
        repeat: false
        onTriggered: {
            sidebar.swipeActive = false
            sidebar.swipeOffsetX = 0
        }
    }

    WheelHandler {
        id: spaceSwipeHandler
        orientation: Qt.Horizontal
        enabled: sidebar.tabManager !== null && sidebar.tabManager.workspaceCount > 1 && !dragState.active
        onWheel: function(event) {
            var dx = event.pixelDelta.x
            if (Math.abs(dx) < 0.5 && Math.abs(event.angleDelta.x) >= 15)
                dx = event.angleDelta.x * 0.4
            if (Math.abs(dx) < 0.5)
                return

            var wsIdx = sidebar.tabManager.activeWorkspaceIndex
            var wsCount = sidebar.tabManager.workspaceCount
            var atStart = (wsIdx <= 0 && (sidebar.swipeOffsetX + dx) > 0)
            var atEnd = (wsIdx >= wsCount - 1 && (sidebar.swipeOffsetX + dx) < 0)

            sidebar.swipeActive = true
            var next = sidebar.swipeOffsetX + ((atStart || atEnd) ? (dx * 0.3) : dx)
            if (atStart)
                next = Math.min(40, next)
            else if (atEnd)
                next = Math.max(-40, next)

            var commitThreshold = Math.max(48, sidebar.width * 0.30)
            if (!atStart && next >= commitThreshold) {
                sidebar.tabManager.previousWorkspace()
                sidebar.swipeActive = false
                sidebar.swipeOffsetX = 0
                swipeSettleTimer.stop()
            } else if (!atEnd && next <= -commitThreshold) {
                sidebar.tabManager.nextWorkspace()
                sidebar.swipeActive = false
                sidebar.swipeOffsetX = 0
                swipeSettleTimer.stop()
            } else {
                sidebar.swipeOffsetX = next
                swipeSettleTimer.restart()
            }
        }
    }

    ColumnLayout {
        id: sidebarColumn
        anchors.fill: parent
        anchors.leftMargin: Theme.sidebarPadX
        anchors.rightMargin: Theme.sidebarPadX
        anchors.topMargin: Theme.sidebarPadTop
        anchors.bottomMargin: Theme.sidebarPadBottom
        spacing: Theme.stackGap
        opacity: sidebar.collapseSnapPending ? 0.72 : 1.0

        Behavior on opacity {
            OpacityAnimator {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        TopUtilityRow {
            id: utilityRow
            objectName: "topUtilityRow"
            Layout.fillWidth: true
            canGoBack: sidebar.tabManager ? sidebar.tabManager.activeCanGoBack : false
            canGoForward: sidebar.tabManager ? sidebar.tabManager.activeCanGoForward : false
            isLoading: sidebar.tabManager ? sidebar.tabManager.activeIsLoading : false
            sidebarCollapsed: sidebar.collapsed
            organizerOpen: sidebar.organizerOpen
            targetWindow: sidebar.targetWindow
            onToggleSidebar: sidebar.toggleCollapsed()
            onBack: {
                if (sidebar.tabManager)
                    sidebar.tabManager.goBack()
            }
            onForward: {
                if (sidebar.tabManager)
                    sidebar.tabManager.goForward()
            }
            onReload: {
                if (sidebar.tabManager)
                    sidebar.tabManager.reload()
            }
            onStop: {
                if (sidebar.tabManager)
                    sidebar.tabManager.stop()
            }
            onSettingsRequested: function(section) {
                sidebar.settingsRequested(section)
            }
            onCommandPaletteRequested: sidebar.commandPaletteRequested()
            onMiniRavelRequested: sidebar.miniRavelRequested()
            onNewSpaceRequested: bottomStrip.openCreateWorkspacePopover()
            onToggleOrganizerRequested: sidebar.toggleOrganizerRequested()
            onArchiveRequested: sidebar.openArchiveDrawer()
            onHistoryRequested: sidebar.historyRequested()
            onDownloadsRequested: bottomStrip.openDownloadsPopover()
        }

        UrlPill {
            id: urlPill
            objectName: "urlPill"
            Layout.fillWidth: true
            tabManager: sidebar.tabManager
            activeTabId: sidebar.tabManager ? sidebar.tabManager.activeTabId : -1
            url: sidebar.tabManager ? sidebar.tabManager.activeUrl : ""
            isLoading: sidebar.tabManager ? sidebar.tabManager.activeIsLoading : false
            loadProgress: sidebar.tabManager ? sidebar.tabManager.activeLoadProgress : 0.0
            siteControlsOpen: siteControls.visible
            readerState: sidebar.tabManager ? sidebar.tabManager.activeReaderState : "off"
            readerMinutes: sidebar.tabManager ? sidebar.tabManager.activeReaderMinutes : 0
            onReaderToggleRequested: {
                if (sidebar.tabManager)
                    sidebar.tabManager.toggleReaderModeActive()
            }
            onNavigate: function(rawUrl) {
                if (sidebar.tabManager)
                    sidebar.tabManager.navigateActive(rawUrl)
            }
            onCancelEdit: sidebar.focusWebViewRequested()
            onOpenSettingsRequested: function(section) {
                sidebar.settingsRequested(section)
            }
            onSiteControlsToggleRequested: function(anchor) {
                tabHoverCard.dismiss(true)
                siteControls.toggle(anchor)
            }
            onSiteControlsFocusThisSiteRequested: function(anchor) {
                tabHoverCard.dismiss(true)
                siteControls.openNear(anchor, true)
            }
            onAutofillRequested: sidebar.autofillRequested()
        }

        // Global 3-column Essentials grid (§2.5 & §3.1–§3.4); collapses cleanly to 0 height when empty.
        EssentialsGrid {
            id: essentialsGrid
            objectName: "essentialsGrid"
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            tabManager: sidebar.tabManager
            openStackId: (stackPopover.visible && !stackPopover.dragOutActive) ? stackPopover.stackId : ""
            pointerOverPopover: stackPopover.visible && !stackPopover.dragOutActive && stackPopover.pointerHovered
            draggingSlotIndex: (dragState.active && dragState.sourceKind === "essential") ? dragState.sourceSlotIndex : -1
            dropTargetSlotIndex: (dragState.active && dragState.dwellReady && dragState.dwellKind === "essentialStack")
                ? dragState.dwellTargetSlotIndex
                : -1
            reorderTargetSlotIndex: dragState.active ? dragState.essentialReorderSlot : -1
            reorderTargetZone: dragState.active ? dragState.essentialReorderZone : ""

            onOpenStackPopoverRequested: function(sid, anchorTile) {
                var sname = anchorTile && anchorTile.stackName ? anchorTile.stackName : qsTr("Stack")
                stackPopover.toggleOrOpenForStack(sid, sname, anchorTile, false)
            }
            onCloseStackPopoverRequested: stackPopover.close()
            onFocusWebViewRequested: sidebar.focusWebViewRequested()
            onEssentialDragStarted: function(slotIdx, tid, sid, stacked, ttl, fav, gx, gy) {
                sidebar.beginDrag("essential", slotIdx, tid, false, stacked, sid, ttl, fav, gx, gy)
            }
            onEssentialDragMoved: function(gx, gy) {
                sidebar.updateDragPosition(gx, gy)
            }
            onEssentialDragEnded: function(gx, gy) {
                sidebar.finishDrag(gx, gy)
            }
            onMoveSpaceRequested: function(kind, id, wsId, anchor, opts) {
                sidebar.requestMove(kind, id, wsId, anchor, opts)
            }
            // RAV-53 item 8: to and from Essentials, the tab travels.
            travelHiddenTabId: travelGhost.hiddenTabId
            travelReveal: travelGhost.revealOpacity
            onTileDeparting: function(tid, tile) {
                if (!essentialsGrid.visible || essentialsGrid.height <= 0)
                    return
                var p = essentialsGrid.mapToItem(travelGhost.parent, tile.x, tile.y)
                travelGhost.noteDeparture(tid, { x: p.x, y: p.y, width: tile.width, height: tile.height }, tile)
            }
            onTileArrived: function(tid) {
                travelGhost.noteArrival(tid, "tile")
            }
        }

        // Workspace-scoped scrolling list container + Archived Tabs slide-up drawer (§2.6–§2.9, §4.4)
        Item {
            id: listHost
            Layout.fillWidth: true
            Layout.fillHeight: true

            SidebarList {
                id: sidebarList
                objectName: "sidebarList"
                x: Math.round(sidebar.swipeOffsetX)
                y: 0
                width: parent.width
                height: parent.height
                tabManager: sidebar.tabManager
                newTabPosition: sidebar.newTabPosition
                travelGhost: travelGhost
                draggingTabId: (dragState.active && dragState.sourceListKey === "main" && dragState.sourceKind === "row" && !dragState.isStack && !dragState.isSplit) ? dragState.tabId : -1
                draggingStackId: (dragState.active && dragState.sourceListKey === "main" && dragState.sourceKind === "row" && dragState.isStack) ? dragState.stackId : ""
                draggingSplitGroupId: (dragState.active && dragState.sourceListKey === "main" && dragState.sourceKind === "row" && dragState.isSplit) ? dragState.splitGroupId : ""
                draggingGroupId: (dragState.active && dragState.sourceListKey === "main" && dragState.isGroup) ? dragState.groupId : ""
                dropTargetRowKey: (dragState.active && dragState.targetListKey === "main"
                    && ((dragState.dwellReady && (dragState.dwellKind === "pinnedStack" || dragState.dwellKind === "folder"))
                        || dragState.dropInsertEdge.length > 0))
                    ? dragState.dwellTargetRowKey
                    : ""
                dropInsertEdge: (dragState.active && dragState.targetListKey === "main") ? dragState.dropInsertEdge : ""
                dropBlocked: dragState.active && dragState.targetListKey === "main" && dragState.crossState === "blocked"
                splitDropTargetRowKey: (dragState.active && dragState.targetListKey === "main" && dragState.dwellReady && dragState.dwellKind === "splitTab")
                    ? dragState.dwellTargetRowKey
                    : ""
                splitDropInsertLeft: dragState.dwellInsertLeft
                dragTargetFolderId: (dragState.active && dragState.targetListKey === "main") ? dragState.dragTargetFolderId : ""
                dragFolderInsertIndex: (dragState.active && dragState.targetListKey === "main") ? dragState.dragFolderInsertIndex : -1
                gridReorderRowKey: (dragState.active && dragState.targetListKey === "main") ? dragState.gridReorderRowKey : ""
                gridReorderEdge: (dragState.active && dragState.targetListKey === "main") ? dragState.gridReorderEdge : ""
                openStackId: (stackPopover.visible && !stackPopover.dragOutActive) ? stackPopover.stackId : ""

                Behavior on x {
                    enabled: !sidebar.swipeActive
                    NumberAnimation {
                        duration: Motion.ms(220)
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeOutCurve
                    }
                }

                onNewTabRequested: sidebar.newTabRequested()
                onFocusUrlBarRequested: sidebar.focusUrlBarRequested()
                onFocusWebViewRequested: sidebar.focusWebViewRequested()
                onOpenStackPopoverRequested: function(sid, sname, anchorItem) {
                    stackPopover.toggleOrOpenForStack(sid, sname, anchorItem, false)
                }
                onCloseStackPopoverRequested: stackPopover.close()
                onOpenArchiveDrawerRequested: sidebar.openArchiveDrawer()
                onMoveSettingsToPeekRequested: function(tid) {
                    sidebar.moveSettingsToPeekRequested(tid)
                }
                onMoveSpaceRequested: function(kind, id, wsId, anchor, opts) {
                    sidebar.requestMove(kind, id, wsId, anchor, opts)
                }
                onRowDragStarted: function(tid, pinned, stacked, sid, ttl, fav, gx, gy) {
                    sidebar.beginDrag("row", -1, tid, pinned, stacked, sid, ttl, fav, gx, gy)
                }
                onTileDragStarted: function(tid, pinned, stacked, sid, ttl, fav, gx, gy) {
                    sidebar.beginTileDrag(tid, pinned, stacked, sid, ttl, fav, gx, gy)
                }
                onSplitRowDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                    sidebar.beginSplitDrag(sgId, leadId, pinned, ttl, fav, gx, gy)
                }
                onSplitTileDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                    sidebar.beginSplitTileDrag(sgId, leadId, pinned, ttl, fav, gx, gy)
                }
                onGroupDragStarted: function(gid, pinned, ttl, gColor, count, gx, gy) {
                    sidebar.beginGroupDrag("main", gid, pinned, ttl, gColor, count, gx, gy)
                }
                onRowDragMoved: function(gx, gy) {
                    sidebar.updateDragPosition(gx, gy)
                }
                onRowDragEnded: function(gx, gy) {
                    sidebar.finishDrag(gx, gy)
                }
                onRowHoverChanged: function(rowItem, isNowHovered) {
                    if (isNowHovered)
                        tabHoverCard.hoverRow(rowItem)
                    else
                        tabHoverCard.leaveRow(rowItem)
                }
                onRowPressed: tabHoverCard.dismiss(true)
                onListScrolled: tabHoverCard.dismiss(true)
                onRowRecycled: function(rowItem) { tabHoverCard.forgetRow(rowItem) }
            }

            // Dark-glass Archive Drawer sliding up over the list region (§4.4)
            ArchiveDrawer {
                id: archiveDrawer
                objectName: "archiveDrawer"
                anchors.fill: parent
                tabManager: sidebar.tabManager
                backdropSourceItem: sidebarList
                onTabRestored: sidebar.focusWebViewRequested()
            }
        }

        // Bottom-of-sidebar Notification & Media Tray (Clear/Archive/Tidy Undo banners & RAV-30 Mini Media Player)
        SidebarTray {
            id: sidebarTray
            objectName: "sidebarTray"
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            tabManager: sidebar.tabManager
            mediaController: sidebar.mediaController
        }

        // Minimal Bottom Strip: centered SpaceSwitcher dots with hover-reveal Downloads & New Workspace (§2.10, §4.3 & RAV-36)
        BottomStrip {
            id: bottomStrip
            objectName: "bottomStrip"
            Layout.fillWidth: true
            tabManager: sidebar.tabManager
            dragActive: dragState.active
            organizerOpen: sidebar.organizerOpen
            onToggleOrganizerRequested: sidebar.toggleOrganizerRequested()
        }
    }

    // Shared S3 Stack Picker Popover for both Stacked Essentials and Stacked Pinned rows (§3.4 & §3.5)
    StackPopover {
        id: stackPopover
        objectName: "stackPopover"
        tabManager: sidebar.tabManager
        sidebarContentWidth: Math.max(200, Math.round(sidebar.width - 2 * Theme.sidebarPadX))
        sidebarContentRef: sidebarColumn

        onMemberActivated: sidebar.focusWebViewRequested()
        onMemberDragOutStarted: function(tid, sid, ttl, fav, gx, gy) {
            sidebar.beginDrag("popoverUnstack", -1, tid, false, false, sid, ttl, fav, gx, gy)
        }
        onMemberDragOutMoved: function(gx, gy) {
            sidebar.updateDragPosition(gx, gy)
        }
        onMemberDragOutEnded: function(gx, gy) {
            sidebar.finishDrag(gx, gy)
        }
        onMoveSpaceRequested: function(kind, id, wsId, anchor, opts) {
            sidebar.requestMove(kind, id, wsId, anchor, opts)
        }
    }

    // Session-jar boundary confirmation card (RAV-47 §3.4)
    SpaceMoveConfirmCard {
        id: boundaryConfirm
        objectName: "spaceMoveConfirmCard"
        tabManager: sidebar.tabManager
    }

    // RAV-40 Part B: Sidebar-adjacent frosted Site Controls pop-out card
    SiteControlPopover {
        id: siteControls
        objectName: "siteControlsPopover"
        tabManager: sidebar.tabManager
        canvasItem: sidebar.canvasItem
        sidebarItem: sidebar
        side: sidebar.side
        onAutofillRequested: sidebar.autofillRequested()
        onSendToRequested: function(actionId) { sidebar.sendToRequested(actionId) }
        onSettingsRequested: function(section) { sidebar.settingsRequested(section) }
        onFocusUrlBarRequested: sidebar.focusUrlBarRequested()
        onFocusWebViewRequested: sidebar.focusWebViewRequested()
        onBoostCreatedToastRequested: function(domain) { sidebar.boostCreatedToastRequested(domain) }
    }

    // RAV-40 Part C: Sidebar tab hover quick-action pop-out card
    TabHoverPopover {
        id: tabHoverCard
        objectName: "tabHoverPopover"
        tabManager: sidebar.tabManager
        canvasItem: sidebar.canvasItem
        sidebarItem: sidebar
        side: sidebar.side
        pointerTracker: sidebar.pointerTracker
        suppressed: sidebar.tabHoverSuppressed
        onFocusUrlBarRequested: sidebar.focusUrlBarRequested()
    }

    // RAV-53 item 8: tabs travel to their new home (pin, Essentials, folders, drops).
    TravelGhost {
        id: travelGhost
        anchors.fill: parent
        z: 210
        locate: function(tid) { return sidebar.travelTargetFor(tid) }
        onPaired: sidebarList.noteTravelPaired()
    }

    // Where tab tid is drawn now, for the TravelGhost: its Essential tile, or its row or folder tile
    // in the list when that is on screen.
    function travelTargetFor(tid) {
        var tile = (essentialsGrid.visible && essentialsGrid.height > 0) ? essentialsGrid.tileForTab(tid) : null
        if (tile)
            return tile
        return sidebarList.visibleItemForTab(tid)
    }

    // A dragged tab dropped where it stays in this sidebar: it lands from where it was let go.
    function noteDropDeparture() {
        if (!dragState.active || dragState.tabId < 0 || dragState.isStack || dragState.isSplit || dragState.isGroup
                || dragState.sourceKind === "popoverUnstack")
            return
        travelGhost.noteDeparture(dragState.tabId,
            { x: dragGhost.x, y: dragGhost.y, width: dragGhost.width, height: dragGhost.height },
            { title: dragState.title, faviconSource: dragState.faviconSource, isActive: false,
              kind: dragGhost.tileMode ? "tile" : "row", fill: Theme.popover },
            { override: true, flyHome: true })
    }

    // Floating drag proxy visual (§3.6, RAV-29 & RAV-47)
    DragGhost {
        id: dragGhost
        objectName: "dragGhost"
        active: dragState.active
        title: dragState.title
        faviconSource: dragState.faviconSource
        tileMode: dragState.sourceKind === "essential" || dragState.fromTile
        chipMode: dragState.active && dragState.dwellReady && dragState.dwellKind === "splitTab"
        folderMode: dragState.isGroup
        folderColor: dragState.folderColor
        folderTabCount: dragState.folderTabCount
        badgeAccent: (dragState.targetListKey === "dot" && dragState.crossState === "accept") ? dragState.dotTargetAccent : "transparent"
        showLockBadge: dragState.crossState === "confirm"
        blockedVisual: dragState.crossState === "blocked"
    }

    // Sidebar resize handle on the canvas-facing edge (§1.4; hidden while floating in peek mode)
    Item {
        id: resizeZone
        objectName: "sidebarResizeZone"
        visible: !sidebar.peekMode
        width: Theme.resizeHandleWidth
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        x: sidebar.isRightSide ? -(width / 2) : (sidebar.width - width / 2)
        z: 10

        Rectangle {
            id: resizeGrip
            objectName: "sidebarResizeGrip"
            anchors.centerIn: parent
            width: Theme.resizeGripWidth
            height: Theme.resizeGripHeight
            radius: 1
            color: resizeMouse.collapseSnapActive ? Theme.workspaceAccent : Theme.resizeGrip
            opacity: (resizeMouse.containsMouse || resizeMouse.resizeDragging) ? 1.0 : 0.0

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.fast
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            Behavior on color {
                ColorAnimation {
                    duration: Motion.fast
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        MouseArea {
            id: resizeMouse
            objectName: "sidebarResizeMouse"
            anchors.fill: parent
            hoverEnabled: true
            preventStealing: true
            cursorShape: Qt.SplitHCursor
            property real startGlobalX: 0
            property int startWidth: Theme.sidebarDefaultWidth
            property bool resizeDragging: false
            property bool collapseSnapActive: false

            onPressed: function(mouse) {
                startGlobalX = mapToGlobal(mouse.x, mouse.y).x
                startWidth = Math.round(sidebar.width)
                resizeDragging = true
                collapseSnapActive = false
            }

            onPositionChanged: function(mouse) {
                if (!pressed)
                    return
                var currentGlobalX = mapToGlobal(mouse.x, mouse.y).x
                var delta = sidebar.isRightSide ? (startGlobalX - currentGlobalX) : (currentGlobalX - startGlobalX)
                var proposed = Math.round(startWidth + delta)
                if (proposed < Theme.sidebarCollapseSnap) {
                    collapseSnapActive = true
                    return
                }
                collapseSnapActive = false
                var upper = Math.max(Theme.sidebarMinWidth, sidebar.maxAllowedWidth)
                var clamped = Math.max(Theme.sidebarMinWidth, Math.min(upper, proposed))
                sidebar.resizeWidthRequested(clamped)
            }

            onReleased: function(mouse) {
                var currentGlobalX = mapToGlobal(mouse.x, mouse.y).x
                var delta = sidebar.isRightSide ? (startGlobalX - currentGlobalX) : (currentGlobalX - startGlobalX)
                var shouldCollapse = collapseSnapActive || (startWidth + delta < Theme.sidebarCollapseSnap)
                // Clear resizeDragging BEFORE firing toggleCollapsed() so ChromeHost re-enables
                // the sidebar x Behavior and plays the full 220 ms collapse slide smoothly (M3).
                resizeDragging = false
                collapseSnapActive = false
                if (shouldCollapse) {
                    // Restore last valid pre-drag width so re-expanding returns to a good width (§1.4).
                    var upper = Math.max(Theme.sidebarMinWidth, sidebar.maxAllowedWidth)
                    var preserved = Math.max(Theme.sidebarMinWidth, Math.min(upper, startWidth))
                    sidebar.resizeWidthRequested(preserved)
                    sidebar.toggleCollapsed()
                }
            }

            onCanceled: {
                resizeDragging = false
                collapseSnapActive = false
            }

            onDoubleClicked: {
                resizeDragging = false
                collapseSnapActive = false
                sidebar.resetWidthRequested()
            }
        }
    }
}
