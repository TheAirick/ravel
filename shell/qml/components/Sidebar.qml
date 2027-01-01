import QtQuick
import QtQuick.Controls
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

    property string lastRenameKind: ""
    property string lastRenameId: ""

    readonly property bool urlBarFocused: urlPill.editing
    readonly property bool resizing: resizeMouse.resizeDragging
    readonly property bool collapseSnapPending: resizeMouse.collapseSnapActive
    readonly property bool dragActive: dragState.active || bottomStrip.reordering || sidebarList.halfDragging
    readonly property bool swipeTintActive: spaceStrip.swipeTintActive
    readonly property color swipeTintColor: spaceStrip.swipeTintColor
    // RAV-53: a row or tile is held down (the press may still become a drag); ChromeHost keeps the
    // hover sidebar up under it.
    readonly property bool pointerHeld: sidebarList.pressHeld || essentialsGrid.pressHeld || bottomStrip.pressHeld
    readonly property bool hasRenameTarget: {
        if (lastRenameKind === "group")
            return lastRenameId.length > 0 && sidebarList.hasGroupRow(lastRenameId)
        if (lastRenameKind === "stack")
            return hasStackTarget(lastRenameId)
        return sidebarList.hasRenameableGroupTarget
    }
    readonly property QtObject dragModel: dragState
    readonly property bool siteControlsOpen: siteControls.visible
    readonly property bool hasInteractiveOverlay: utilityRow.hasOpenOverlay
        || sidebarList.hasOpenOverlay
        || essentialsGrid.hasOpenMenu
        || urlPill.hasOpenMenu
        || stackPopover.visible
        || stackPopover.hasSubmenuOpen
        || siteControls.visible
        || siteControls.hasSubmenuOpen
        || archiveDrawer.open
        || sidebarTray.hasOpenOverlay
        || bottomStrip.hasOpenOverlay
        || boundaryConfirm.visible || consent.visible
    readonly property bool hasOpenOverlay: hasInteractiveOverlay
        || tabHoverCard.visible
        || dragState.active
        || bottomStrip.reordering

    // Tab hover card suppression (§4.2): intentionally excludes tabHoverCard.visible itself.
    readonly property bool tabHoverSuppressed: !RavelConfig.tabHoverCards
        || dragState.active
        || sidebarList.halfDragging
        || bottomStrip.reordering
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
        || boundaryConfirm.visible || consent.visible
        || externalOverlayOpen
        || canvasMenuOpen
        || !windowActive

    signal toggleCollapsed()
    signal resizeWidthRequested(int newWidth)
    signal resetWidthRequested()
    signal newTabRequested()
    signal startPageFocusRequested()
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
        siteControls.dismissOnEscape()
    }

    function focusUrlBar() {
        siteControls.close()
        tabHoverCard.dismiss(true)
        urlPill.focusAndSelect()
    }

    function hasStackTarget(sid) {
        return Boolean(sid && sid.length > 0
            && (essentialsGrid.tileForStack(sid) !== null || sidebarList.hasStackRow(sid)))
    }

    function clearLastRenameTarget() {
        lastRenameKind = ""
        lastRenameId = ""
        sidebarList.clearLastClickedRow()
    }

    function renameFocusedGroup() {
        if (lastRenameKind === "stack" && lastRenameId.length > 0 && sidebar.tabManager) {
            var members = sidebar.tabManager.stackMembers(lastRenameId)
            if (!members || members.length <= 1)
                return
            var anchor = essentialsGrid.tileForStack(lastRenameId)
            var sname = anchor && anchor.stackName ? anchor.stackName : ""
            if (!anchor) {
                anchor = sidebarList.rowItemForStack(lastRenameId)
                sname = sidebarList.stackNameForId(lastRenameId)
            }
            if (anchor)
                stackPopover.openForStack(lastRenameId, sname && sname.length > 0 ? sname : qsTr("Stack"), anchor, true)
            return
        }
        sidebarList.renameFocusedGroup(lastRenameKind === "group" ? lastRenameId : "")
    }

    Connections {
        target: sidebar.tabManager
        ignoreUnknownSignals: true
        function onActiveWorkspaceChanged() {
            sidebar.clearLastRenameTarget()
        }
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

    function showBoardStack(id, name, anchor, rename) {
        stackPopover.toggleOrOpenForStack(id, name || qsTr("Stack"), anchor, rename)
    }

    function closeBoardStack() {
        stackPopover.close()
    }

    function editOrganizerSpace(space, anchor) {
        bottomStrip.openEditWorkspacePopover(space.workspaceId, space.name, space.icon, space.accent, anchor)
    }

    function openNewSpacePopover(anchor) {
        bottomStrip.openCreateWorkspacePopoverAt(anchor)
    }

    function moveReasonText(code, kind) {
        if (code === "assistant-active" && kind === "group")
            return qsTr("Pause agents before moving this folder.")
        if (code === "assistant-active")
            return qsTr("Pause the assistant on this tab before moving it.")
        if (code === "invalid-destination")
            return qsTr("That Space is no longer available.")
        if (code === "same-space")
            return ""
        return qsTr("Can't move here")
    }

    function requestMove(kind, id, wsId, anchorItem, options, onAccepted, confirmed) {
        if (!sidebar.tabManager || !wsId || wsId.length === 0)
            return false
        var opts = options ? Object.assign({}, options) : {}
        var pre = sidebar.tabManager.checkMoveToWorkspace(kind, String(id), wsId)
        if (organizerColumn)
            organizerColumn.pending = null
        if (!pre.ok) {
            var reason = moveReasonText(String(pre.code || ""), kind)
            if (reason.length > 0)
                sidebar.toastRequested(reason, false)
            return false
        }
        if (pre.needsConfirm && !confirmed && organizerColumn) {
            organizerColumn.askMove(kind, String(id), wsId, opts, pre)
            return false
        }
        if (confirmed)
            opts.confirmBoundary = true
        else if (pre.needsConfirm) {
            boundaryConfirm.openFor(kind, String(id), wsId, anchorItem || sidebar, opts)
            return false
        }
        if (onAccepted)
            onAccepted()
        return boundaryConfirm.executeMove(kind, String(id), wsId, opts)
    }

    function cancelActiveDrag() {
        if (bottomStrip.reordering) {
            bottomStrip.cancelSpaceReorder()
            return
        }
        if (sidebarList.halfDragging) {
            sidebarList.cancelHalfDrag()
            return
        }
        if (!dragState.active)
            return
        stackDwellTimer.stop()
        folderExpandTimer.stop()
        dragAutoScrollTimer.stop()
        // RAV-53: a cancelled drag glides back: the tab flies home from where the pointer is, and
        // the rows and tiles that made room slide back as the slot closes.
        sidebar.noteDropDeparture()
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
            bottomStrip.cancelSpaceReorder()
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
            shareUi.clear()
            stackPopover.close()
            siteControls.close()
            tabHoverCard.dismiss(true)
        }
        function onStructureChanged() {
            if (tabHoverCard.visible && !tabHoverCard.detailKey && tabHoverCard.tabId >= 0 && !sidebarList.hasRowForTab(tabHoverCard.tabId))
                tabHoverCard.dismiss(true)
        }
    }

    readonly property bool isRightSide: side === "right"

    // ---- Shared Drag-and-Drop Coordinator (§3.6 & RAV-47 §3.3, §4.6) ----
    QtObject {
        id: dragState
        property bool active: false
        property string sourceKind: "" // "essential" | "row" | "popoverUnstack" | "group"
        property string sourceListKey: "main" // "main" | "board:<id>" | "essentials" | "popover"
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
        property string targetListKey: "" // "" | "main" | "board:<id>" | "dot" | "essentials"
        property string targetWorkspaceId: ""
        property string crossState: "" // "" | "accept" | "confirm" | "blocked"
        property string crossBlockedReason: ""
        property color dotTargetAccent: "transparent"
        property string dropInsertEdge: "" // "" | "top" | "bottom"
        property string _cachedCrossListKey: ""
        property string _cachedCrossWsId: ""
        property string _cachedCrossState: ""
        property string _cachedCrossReason: ""

        // Pending dwell target (Motion.dwellDelay, splitDwellDelay) & live folder drag container/displacement state (RAV-32)
        property string dwellKind: "" // "" | "essentialStack" | "pinnedStack" | "splitTab" | "folder" | "listSlot"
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
        // RAV-53: a slot in the loose list (dwellKind "listSlot") uses dragFolderInsertIndex /
        // dragFolderAnchorTabId / dragFolderInsertAfter like a folder slot, with no folder. When no loose
        // row sits next to the slot, listSlotFallback says where the drop goes instead:
        // "groupTop" (just above folder listSlotGroupId), "pinned" (end of Pinned) or "today".
        property string listSlotFallback: ""
        property string listSlotGroupId: ""
        property string listSlotAnchorSplitId: ""
        property bool listSlotGroupPinned: false
        // RAV-53 (Erik): the ghost slot open in a tile grid, "essentials" or "folder:<group id>", and
        // where in it (the dragged tile's index after the drop; TileReflow.js). Kept across moves
        // (the slot rule depends on where it is now) and cleared when the pointer leaves that grid.
        property string gridSlotOwner: ""
        property int gridSlotIndex: -1
        // RAV-309: over the pages: WebCanvasFrame.aimTabDrop's answer. "" when the pointer isn't there.
        property string pageDrop: ""
        property string sourceFolder: ""
        property bool wasShared: false
        readonly property var shareDestination: sidebar.sharingUi && active && sourceKind === "row"
            && !isGroup && !isStack && !isSplit && targetListKey === "main" && dwellKind === "folder"
            && dwellTargetGroupId && dwellTargetGroupId !== sourceFolder
                ? shareUi.summary("folder:" + dwellTargetGroupId) : null
        readonly property string shareHint: shareDestination && shareDestination.shared && !shareDestination.paused
            ? qsTr("Drop to share · %1").arg(shareUi.access(shareDestination.level)) : ""
        readonly property string destinationKey: shareHint && shareDestination && sidebar.windowActive
            && !sidebar.externalOverlayOpen && !sidebar.canvasMenuOpen
            ? JSON.stringify([shareDestination.target, shareDestination.generation, shareDestination.name,
                RavelConfig.automationRevision, sidebar.width, sidebar.height]) : ""
        property string shownSelection: ""
        property bool stable: false
        onDestinationKeyChanged: {
            stable = false
            if (destinationKey) {
                shownSelection = JSON.stringify(sidebar.tabManager.sharingSelection(shareDestination.target, tabId))
                shareExposure.restart()
            } else
                shownSelection = ""
        }
        // Letting go here makes this.
        readonly property string dropLabel: shareHint || (pageDrop === "split" || (dwellReady && dwellKind === "splitTab")
            ? splitLabel(sidebar.tabManager && tabId >= 0 ? (pageDrop === "split" ? sidebar.canvasItem.tabDropChanges
                : sidebar.tabManager.splitChanges(dwellTargetTabId, tabId)) : "")
            : (dwellReady && (dwellKind === "essentialStack" || dwellKind === "pinnedStack") ? qsTr("Stack") : ""))

        function splitLabel(changes) {
            return changes === "unpins" ? qsTr("Split, unpins this tab")
                : changes === "unpinsFromFolder" ? qsTr("Split, unpins this tab and takes it out of its folder")
                : changes === "folder" ? qsTr("Split, takes this tab out of its folder") : qsTr("Split")
        }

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
            if (wasShared && sidebar.sharingUi && !shareUi.tab(tabId).shared)
                shareUi.departed()
            wasShared = false
            sourceFolder = ""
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
            gridSlotOwner = ""
            gridSlotIndex = -1
            pageDrop = ""
            if (sidebar.canvasItem)
                sidebar.canvasItem.clearTabDrop()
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
            listSlotFallback = ""
            listSlotGroupId = ""
            listSlotAnchorSplitId = ""
            listSlotGroupPinned = false
            stackDwellTimer.stop()
            folderExpandTimer.stop()
        }
    }

    Timer {
        id: stackDwellTimer
        interval: dragState.dwellKind === "splitTab" ? Motion.splitDwellDelay : Motion.dwellDelay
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
        if (sidebar.organizerColumn) {
            let card = sidebar.organizerColumn.cardAt(gx, gy)
            if (card)
                return { list: card.list, key: card.list.listKey, ws: card.workspaceId }
            if (sidebar.collapsed)
                return null
        }
        if (sidebar.organizerColumn && sidebar.contains(sidebar.mapFromGlobal(gx, gy)))
            return { list: sidebarList, key: "main", ws: sidebar.tabManager.activeWorkspaceId }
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
        if (listKey.startsWith("board:"))
            return listKey.slice("board:".length)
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
        if (sidebar.sharingUi && sourceKind === "row" && !isStack) {
            const info = shareUi.tab(tabId)
            dragState.sourceFolder = sidebarList.rowInfoFromListModel(tabId, false, "").groupId || ""
            dragState.wasShared = Boolean(info.shared)
        }
        dragState.sourceWorkspaceId = sourceKind === "popoverUnstack" && sidebar.tabManager
            ? sidebar.tabManager.workspaceIdForTab(tabId) : _resolveSourceWorkspace(listKey, sourceKind, "")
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
            return target.key.startsWith("board:") || Boolean(organizerColumn)
        return dragState.sourceWorkspaceId.length > 0 && target.ws !== dragState.sourceWorkspaceId
    }

    // RAV-53 (Erik): loose tabs drag like tabs in a folder. Over the loose list (tabs and splits
    // outside folders, the divider, the strip above a folder, the empty space at the end) a drag opens
    // the same slot a folder opens: rows from the slot down slide aside, the slot shows where the row
    // lands, and the drop settles there. Same rule as hitTestExpandedFolderAt: undisplaced geometry,
    // the upper part of a row puts the slot above it, the lower part below it. Returns false when the
    // pointer isn't over a place a slot can go, or the dragged thing can't land there.
    function _setLooseListSlot(list, lHit) {
        if (dragState.isGroup || lHit.inTileGrid)
            return false
        var plainTab = !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0
            && (dragState.sourceKind === "row" || dragState.sourceKind === "essential")
        var splitRow = dragState.isSplit && dragState.sourceKind === "row" && dragState.splitGroupId.length > 0
        var pinnedStack = dragState.isStack && dragState.sourceKind === "row" && dragState.isPinned
            && dragState.stackId.length > 0
        if (!plainTab && !splitRow && !pinnedStack)
            return false

        var slot = -1
        var fallback = ""
        var groupId = ""
        if ((lHit.kind === "tab" || lHit.kind === "split") && lHit.depth === 0 && lHit.index >= 0) {
            var after = lHit.zone === "bottom" || (lHit.zone === "center" && lHit.relY >= 0.5)
            slot = after ? lHit.index + 1 : lHit.index
        } else if (lHit.kind === "group" && lHit.depth === 0 && lHit.relY < 0.24 && lHit.index >= 0) {
            slot = lHit.index
            fallback = "groupTop"
            groupId = lHit.groupId
        } else if (lHit.kind === "divider" && lHit.index >= 0) {
            slot = lHit.index
            fallback = "pinned"
        } else if (lHit.kind === "empty" && !lHit.aboveDivider) {
            slot = list.rowCount
            fallback = "today"
        } else {
            return false
        }

        var anchor = list.looseSlotAnchor(slot)
        if (pinnedStack && (!anchor || !anchor.isPinned))
            return false
        if (!anchor && fallback === "groupTop" && !plainTab)
            return false
        if (!anchor && fallback.length === 0)
            return false

        stackDwellTimer.stop()
        folderExpandTimer.stop()
        dragState.dwellKind = "listSlot"
        dragState.dwellTargetTabId = -1
        dragState.dwellTargetSlotIndex = -1
        dragState.dwellTargetGroupId = ""
        dragState.dwellTargetRowKey = ""
        dragState.dropInsertEdge = ""
        dragState.dwellReady = true
        dragState.dragTargetFolderId = ""
        dragState.dragFolderInsertIndex = slot
        dragState.dragFolderAnchorTabId = anchor ? anchor.tabId : -1
        dragState.dragFolderInsertAfter = anchor ? anchor.insertAfter : false
        dragState.listSlotAnchorSplitId = anchor ? anchor.splitGroupId : ""
        dragState.listSlotFallback = fallback
        dragState.listSlotGroupId = groupId
        dragState.listSlotGroupPinned = fallback === "groupTop" && lHit.isPinned
        dragState.gridReorderRowKey = ""
        dragState.gridReorderEdge = ""
        return true
    }

    // Drops into the loose-list slot set by _setLooseListSlot.
    function _dropIntoLooseListSlot(list, ws) {
        var tm = sidebar.tabManager
        var anchorId = dragState.dragFolderAnchorTabId
        var after = dragState.dragFolderInsertAfter
        var fallback = dragState.listSlotFallback
        if (dragState.isSplit) {
            if (anchorId >= 0) {
                if (dragState.listSlotAnchorSplitId !== dragState.splitGroupId)
                    tm.reorderSplitGroupRelative(dragState.splitGroupId, anchorId, after)
            } else {
                tm.setSplitGroupPinned(dragState.splitGroupId, fallback === "pinned")
            }
            return
        }
        if (dragState.isStack) {
            if (anchorId >= 0)
                tm.reorderStackRelative(dragState.stackId, anchorId, after)
            return
        }
        if (anchorId >= 0) {
            if (anchorId !== dragState.tabId)
                tm.reorderTabRelative(dragState.tabId, anchorId, after)
            return
        }
        if (fallback === "groupTop" && dragState.listSlotGroupId.length > 0) {
            var firstInGrp = list.firstChildTabIdForGroup(dragState.listSlotGroupId)
            if (firstInGrp >= 0 && firstInGrp !== dragState.tabId)
                tm.reorderTabRelative(dragState.tabId, firstInGrp, false)
            tm.setTabGroup(dragState.tabId, "")
            tm.setTabPinned(dragState.tabId, dragState.listSlotGroupPinned)
        } else if (fallback === "pinned") {
            tm.moveTabToPinned(dragState.tabId, -1, ws)
        } else {
            tm.moveTabToToday(dragState.tabId, -1, ws)
        }
    }

    // A stack or split dwell on a row's middle. RAV-53: a drop slot already open in the same list
    // (or the same folder) stays where it is, dimmed, instead of closing: closing it would slide the
    // row under the pointer back up, out from under it, and the next pointer move would hit the row
    // below. The dwell wins on drop; the slot closes then.
    function _keepSlotForMiddleDwell(enclosingFolderId) {
        var keepSlot = dragState.dragFolderInsertIndex >= 0 && dragState.dragTargetFolderId === enclosingFolderId
        dragState.dragTargetFolderId = enclosingFolderId
        if (!keepSlot)
            dragState.dragFolderInsertIndex = -1
        dragState.gridReorderRowKey = ""
        dragState.gridReorderEdge = ""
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
                if (!isCrossSpace && _setLooseListSlot(list, lHit))
                    return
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
            if (!isCrossSpace && _setLooseListSlot(list, lHit))
                return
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
            _keepSlotForMiddleDwell(enclosingFolderId)
            return
        }

        var canDragIntoSplit = !isCrossSpace && dragState.sourceKind === "row"
            && !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0
        if (pointerOnFolderChild && canDragIntoSplit && lHit.zone === "center") {
            var validStandaloneTarget = lHit.kind === "tab" && !lHit.isStack
                && lHit.tabId >= 0 && lHit.tabId !== dragState.tabId
                && (!lHit.isPinned || !dragState.isPinned)
            var validSplitRowTarget = lHit.kind === "split"
                && lHit.splitGroupId.length > 0 && lHit.splitPaneCount < 4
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
                _keepSlotForMiddleDwell(enclosingFolderId)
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
            if (folderHit.gridSlot !== undefined && folderHit.gridSlot >= 0) {
                dragState.gridSlotOwner = "folder:" + folderHit.groupId
                dragState.gridSlotIndex = folderHit.gridSlot
            }
            return
        }

        // Same Space: the loose-list slot (set without clearing first, so an unchanged slot doesn't
        // close and reopen on every pointer move).
        if (!isCrossSpace && _setLooseListSlot(list, lHit))
            return
        dragState.clearDwell()
        if (isCrossSpace && (lHit.kind === "tab" || lHit.kind === "split")) {
            // RAV-53 item 12: across Spaces the drop goes through the move dialog, so the row stays
            // put and the insertion line shows where it will land.
            dragState.dwellTargetRowKey = lHit.rowKey
            dragState.dropInsertEdge = (lHit.zone === "bottom" || lHit.relY >= 0.5) ? "bottom" : "top"
        }
    }

    function updateDragPosition(gx, gy) {
        if (!dragState.active)
            return
        _updateDragPositionInner(gx, gy)
        // A grid's ghost slot closes when the pointer leaves that grid.
        var owner = dragState.gridSlotOwner
        if (owner.length > 0) {
            var still = owner === "essentials"
                ? dragState.targetListKey === "essentials"
                : (dragState.dragTargetFolderId.length > 0 && owner === "folder:" + dragState.dragTargetFolderId)
            if (!still) {
                dragState.gridSlotOwner = ""
                dragState.gridSlotIndex = -1
            }
        }
    }

    // The pages changed while a tab is held over them.
    Connections {
        target: sidebar.canvasItem
        ignoreUnknownSignals: true
        function onTabDropStateChanged() {
            if (dragState.pageDrop.length > 0)
                dragState.pageDrop = sidebar.canvasItem.tabDropState
        }
    }

    // RAV-309: a tab over the pages in the window lands on the edge of one. Any tab does: loose, pinned, in a
    // folder, a half of a split, or one tab out of a stack. A whole stack and an Essential stay out, and
    // a folder has nothing to do there.
    function _aimAtPages(gx, gy, inSidebar) {
        if (!sidebar.canvasItem || dragState.isGroup)
            return ""
        if (sidebar.organizerOpen || inSidebar || listUnderPointer(gx, gy)) {
            sidebar.canvasItem.clearTabDrop()
            return ""
        }
        var cannot = dragState.sourceKind === "essential" ? "essential" : (dragState.dragKind() === "stack" ? "stack" : "")
        return sidebar.canvasItem.aimTabDrop(gx, gy, dragState.tabId, dragState.title, dragState.faviconSource, cannot)
    }

    function _updateDragPositionInner(gx, gy) {
        dragState.lastGlobalX = gx
        dragState.lastGlobalY = gy

        var pLocal = sidebar.mapFromGlobal(gx, gy)
        var ghostPoint = dragGhost.parent.mapFromGlobal(gx, gy)
        dragGhost.pointerX = ghostPoint.x
        dragGhost.pointerY = ghostPoint.y

        // 0. Space dots hit-test (RAV-47 §3.3 — evaluated BEFORE Essentials; hover NEVER switches Space!)
        var dotHit = sidebar.collapsed && sidebar.organizerOpen ? {} : bottomStrip.spaceSwitcherHit(gx, gy)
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
            dragState.pageDrop = ""
            if (sidebar.canvasItem)
                sidebar.canvasItem.clearTabDrop()
            dragState.clearDwell()
            return
        } else {
            bottomStrip.spaceDropTargetWorkspaceId = ""
            bottomStrip.spaceDropState = ""
            bottomStrip.spaceDropBlockedReason = ""
            dragState.dotTargetAccent = "transparent"
        }

        // 0b. The pages (RAV-309)
        dragState.pageDrop = _aimAtPages(gx, gy, sidebar.contains(pLocal))
        if (dragState.pageDrop.length > 0) {
            dragState.clearDwell()
            dragState.targetListKey = ""
            dragState.targetWorkspaceId = ""
            dragState.crossState = ""
            dragState.crossBlockedReason = ""
            return
        }

        // 1. Check Essentials grid hit (accepts Essential, popoverUnstack, and any single Today/Pinned tab; rejects folders/stacks/splits)
        if (essentialsGrid.visible && !sidebar.organizerColumn) {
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
                if (!canTargetEssential) {
                    dragState.clearDwell()
                    return
                }
                // RAV-53 (Erik): the tiles reflow around a ghost slot that follows the pointer. The
                // middle half of a tile stacks onto it (after the usual dwell); its outer quarters
                // put the slot before or after it (TileReflow.hit).
                var prevSlot = dragState.gridSlotOwner === "essentials" ? dragState.gridSlotIndex : -1
                var r = essentialsGrid.slotHit(eHit, prevSlot)
                var sameEssential = (dragState.sourceKind === "popoverUnstack" && eHit.stackId.length > 0 && eHit.stackId === dragState.stackId)
                if (r.stackIndex >= 0 && !sameEssential) {
                    if (dragState.dwellKind !== "essentialStack" || dragState.dwellTargetSlotIndex !== r.stackIndex) {
                        dragState.clearDwell()
                        dragState.dwellKind = "essentialStack"
                        dragState.dwellTargetSlotIndex = r.stackIndex
                        dragState.dwellTargetTabId = eHit.tabId
                        stackDwellTimer.restart()
                    }
                } else {
                    dragState.clearDwell()
                }
                dragState.gridSlotOwner = "essentials"
                dragState.gridSlotIndex = r.slot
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

    Timer {
        id: shareExposure
        interval: Motion.consentDwell
        onTriggered: dragState.stable = !!dragState.destinationKey && sidebar.windowActive
    }

    function shareDrop(id, info) {
        if (!sidebar.sharingUi || !info.shared || info.paused)
            return false
        const ok = sidebar.tabManager.moveTabIntoSharedFolder(id, info.target.slice(7), info.generation)
        sidebar.toastRequested(ok ? qsTr("Shared with agents · %1").arg(shareUi.status(shareUi.summary(info.target)))
            : qsTr("Couldn’t share this tab. Check the website and sharing time."), ok)
        return ok
    }

    function finishDrag(gx, gy) {
        if (!dragState.active)
            return
        // RAV-53: the loose-list slot is decided where the pointer lets go, so the drop lands in the
        // slot that showed there (a pending dwell keeps its own state, as before).
        if (!(gx < 0 && gy < 0) && (dragState.dwellKind === "listSlot" || dragState.dwellKind === ""))
            updateDragPosition(gx, gy)
        stackDwellTimer.stop()
        folderExpandTimer.stop()

        if (!sidebar.tabManager || (gx < 0 && gy < 0)) {
            // A drag the system cancelled (the window lost focus, the row went away) glides home
            // like Escape (RAV-53).
            if (sidebar.tabManager)
                sidebar.noteDropDeparture()
            dragState.reset()
            return
        }

        // A release at another position cannot silently use the old preview.
        // Only a plain, same-Space, browser-owned row can reach this path.
        if (dragState.destinationKey) {
            const key = dragState.destinationKey
            const stable = dragState.stable
            const shown = dragState.shownSelection
            const id = dragState.tabId
            updateDragPosition(gx, gy)
            const info = dragState.shareDestination
            const anchor = dragState.dragFolderAnchorTabId
            const after = dragState.dragFolderInsertAfter
            const matched = info && sidebar.windowActive && !sidebar.externalOverlayOpen && dragState.destinationKey === key
                && shown === JSON.stringify(sidebar.tabManager.sharingSelection(info.target, id))
            dragState.reset()
            if (!matched)
                return
            if (!stable || info.level !== "read-only") {
                consent.review(info.target, "drop", id)
                return
            }
            if (shareDrop(id, info) && anchor >= 0 && shareUi.tab(anchor).target === info.target)
                sidebar.tabManager.reorderTabRelative(id, anchor, after)
            return
        }

        // 0. Drop on a Space dot (RAV-47 §3.3)
        var dotHit = sidebar.collapsed && sidebar.organizerOpen ? {} : bottomStrip.spaceSwitcherHit(gx, gy)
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
            requestMove(dKind, dEntityId, wsId, dotItem || bottomStrip, dOpts, function() {
                if (dotItem) {
                    var dotCenter = dotItem.mapToItem(sidebar, dotItem.width * 0.5, dotItem.height * 0.5)
                    dragGhost.playAbsorbTo(dotCenter.x, dotCenter.y)
                }
                bottomStrip.pulseSpaceDotAbsorb(wsId)
            })
            dragState.reset()
            return
        }

        // 0b. On the pages: what the glass there shows, or nothing (RAV-309)
        if (dragState.pageDrop.length > 0) {
            sidebar.noteDropDeparture()
            sidebar.canvasItem.dropAimedTab()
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
            var cOpts = crossHit.kind === "none" ? {} : _buildCrossSpacePlacement(target, crossHit)
            if (dragState.isGroup)
                cOpts._folderTitle = dragState.title
            if (dragState.sourceKind === "popoverUnstack")
                cOpts._unstackBeforeMove = true
            var anchorRow = (crossHit.rowKey && crossHit.rowKey.length > 0)
                ? target.list.rowItemForKey(crossHit.rowKey)
                : null
            requestMove(cKind, cEntityId, target.ws, anchorRow || target.list, cOpts)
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

        // A stack or split dwell that hasn't armed yet drops into the slot it kept open, where the
        // list shows the tab will go, in the loose list or in a folder (RAV-53). A tile-grid folder
        // keeps its slot as the grid's ghost slot instead of a list index.
        var gridSlotOpen = dragState.dragTargetFolderId.length > 0 && dragState.gridSlotIndex >= 0
            && dragState.gridSlotOwner === "folder:" + dragState.dragTargetFolderId
        if (!dragState.dwellReady && (dragState.dwellKind === "splitTab" || dragState.dwellKind === "pinnedStack")
            && (dragState.dragFolderInsertIndex >= 0 || gridSlotOpen)) {
            if (dragState.dragTargetFolderId.length === 0) {
                dragState.dwellKind = "listSlot"
            } else {
                // The slot is in a folder: the folder drop lands on the slot's anchor.
                dragState.dwellKind = "folder"
                dragState.dwellTargetGroupId = dragState.dragTargetFolderId
            }
            dragState.dwellReady = true
        }

        // 2. Committed same-Space dwell target (stacking, split, or dropping into folder)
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
                var activateSplit = !target || target.key === "main"
                sidebar.tabManager.splitTabs(dragState.dwellTargetTabId, dragState.tabId, dragState.dwellInsertLeft, activateSplit)
            } else if (dragState.dwellKind === "listSlot") {
                if (!target || target.key === "main")
                    sidebar.noteDropDeparture()
                dwellList.beginSlotSettle(dragState.tabId)
                _dropIntoLooseListSlot(dwellList, dwellWs)
            } else if (dragState.dwellKind === "folder" && dragState.dwellTargetGroupId.length > 0) {
                sidebar.noteDropDeparture()
                dwellList.beginSlotSettle(dragState.tabId)
                var settleGrid = dwellList.rowItemForTileGrid(dragState.dwellTargetGroupId)
                if (settleGrid && settleGrid.beginSettle)
                    settleGrid.beginSettle()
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

        // 3. Drop inside Essentials grid: into the ghost slot (reorder, promote, or popover unstack)
        if (essentialsGrid.visible && !sidebar.organizerColumn) {
            var egLocal = essentialsGrid.mapFromGlobal(gx, gy)
            var eHit = essentialsGrid.hitTestLocal(egLocal.x, egLocal.y)
            if (eHit.inGrid) {
                var slot = dragState.gridSlotOwner === "essentials" ? dragState.gridSlotIndex : -1
                sidebar.noteDropDeparture()
                essentialsGrid.beginSettle()
                if (slot >= 0) {
                    if (dragState.sourceKind === "essential") {
                        if (dragState.sourceSlotIndex >= 0 && slot !== dragState.sourceSlotIndex)
                            sidebar.tabManager.reorderEssentialSlot(dragState.sourceSlotIndex, slot)
                    } else if (dragState.sourceKind === "popoverUnstack") {
                        sidebar.tabManager.unstackTab(dragState.tabId)
                        sidebar.tabManager.promoteTabToEssentialAt(dragState.tabId, slot)
                    } else if (dragState.sourceKind === "row" && !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0) {
                        sidebar.tabManager.promoteTabToEssentialAt(dragState.tabId, slot)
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

    // ---- Two-finger horizontal trackpad swipe over sidebar for Space switching (§4.3, RAV-76 item 4) ----
    property real _lastSwipeWheelMs: 0

    Timer {
        id: swipeSettleTimer
        interval: 120
        repeat: false
        onTriggered: {
            if (spaceStrip.swiping) {
                var idleMs = sidebar._lastSwipeWheelMs > 0
                    ? Math.max(0, Date.now() - sidebar._lastSwipeWheelMs)
                    : interval
                spaceStrip.endSwipeWithIdle(idleMs)
            }
            sidebar._lastSwipeWheelMs = 0
        }
    }

    WheelHandler {
        id: spaceSwipeHandler
        orientation: Qt.Horizontal
        enabled: sidebar.tabManager !== null && sidebar.tabManager.workspaceCount > 1 && !dragState.active && !bottomStrip.reordering
        onWheel: function(event) {
            if (event.phase === Qt.ScrollEnd) {
                swipeSettleTimer.stop()
                if (spaceStrip.swiping) {
                    var idleMs = sidebar._lastSwipeWheelMs > 0
                        ? Math.max(0, Date.now() - sidebar._lastSwipeWheelMs)
                        : 0
                    spaceStrip.endSwipeWithIdle(idleMs)
                }
                sidebar._lastSwipeWheelMs = 0
                return
            }
            // Ignore post-lift touchpad momentum when not actively swiping so kinetic coasting
            // never starts a second accidental Space switch.
            if (event.phase === Qt.ScrollMomentum && !spaceStrip.swiping)
                return

            var dx = event.pixelDelta.x
            if (Math.abs(dx) < 0.5 && Math.abs(event.angleDelta.x) >= 15)
                dx = event.angleDelta.x * 0.4
            if (Math.abs(dx) < 0.5)
                return

            var now = Date.now()
            var dt = sidebar._lastSwipeWheelMs > 0 ? Math.max(1, Math.min(80, now - sidebar._lastSwipeWheelMs)) : 16
            sidebar._lastSwipeWheelMs = now
            spaceStrip.updateSwipe(dx, dt)
            swipeSettleTimer.restart()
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
            canReload: sidebar.tabManager ? sidebar.tabManager.activeTabId >= 0 : false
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
            activeWebView: sidebar.tabManager ? sidebar.tabManager.activeWebView : null
            activeTabId: sidebar.tabManager ? sidebar.tabManager.activeTabId : -1
            startPageActive: Boolean(sidebar.tabManager && sidebar.tabManager.activeTabId < 0)
            url: sidebar.tabManager ? sidebar.tabManager.activeUrl : ""
            isLoading: sidebar.tabManager ? sidebar.tabManager.activeIsLoading : false
            loadProgress: sidebar.tabManager ? sidebar.tabManager.activeLoadProgress : 0.0
            siteControlsOpen: siteControls.visible
            readerState: sidebar.tabManager ? sidebar.tabManager.activeReaderState : "off"
            onStartPageFocusRequested: sidebar.startPageFocusRequested()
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

        Loader {
            Layout.fillWidth: true
            active: Boolean(sidebar.organizerColumn && !sidebar.collapsed && sidebar.organizerColumn.current)
            visible: active
            sourceComponent: SpaceOrganizerHeader {
                board: sidebar.organizerColumn
                space: board ? board.current : null
            }
        }

        EssentialsGrid {
            id: essentialsGrid
            sharing: sidebar.sharingUi
            onSharingHover: (row, over) => over ? tabHoverCard.hoverRow(row) : tabHoverCard.leaveRow(row)
            visible: sidebar.tabManager && !sidebar.tabManager.privateContext
            objectName: "essentialsGrid"
            tabFilter: sidebar.organizerColumn ? sidebar.organizerColumn.filterText : ""
            Layout.fillWidth: true
            tabManager: sidebar.tabManager
            openStackId: (stackPopover.visible && !stackPopover.dragOutActive) ? stackPopover.stackId : ""
            pointerOverPopover: stackPopover.visible && !stackPopover.dragOutActive && stackPopover.pointerHovered
            dropTargetSlotIndex: (dragState.active && dragState.dwellReady && dragState.dwellKind === "essentialStack")
                ? dragState.dwellTargetSlotIndex
                : -1
            dropSlotIndex: (dragState.active && dragState.gridSlotOwner === "essentials") ? dragState.gridSlotIndex : -1
            draggingTabId: (dragState.active && dragState.sourceKind === "essential" && !dragState.isStack) ? dragState.tabId : -1
            draggingStackId: (dragState.active && dragState.sourceKind === "essential" && dragState.isStack) ? dragState.stackId : ""
            dragActive: dragState.active

            onTileInteracted: function(kind, targetId) {
                sidebarList.clearLastClickedRow()
                if (kind === "stack" && targetId.length > 0) {
                    sidebar.lastRenameKind = "stack"
                    sidebar.lastRenameId = targetId
                } else {
                    sidebar.lastRenameKind = ""
                    sidebar.lastRenameId = ""
                }
            }
            onOpenStackPopoverRequested: function(sid, anchorTile) {
                var sname = anchorTile && anchorTile.stackName ? anchorTile.stackName : qsTr("Stack")
                stackPopover.toggleOrOpenForStack(sid, sname, anchorTile, false)
            }
            onRenameStackPopoverRequested: function(sid, anchorTile) {
                var sname = anchorTile && anchorTile.stackName ? anchorTile.stackName : qsTr("Stack")
                stackPopover.openForStack(sid, sname, anchorTile, true)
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
                travelGhost.noteArrival(tid)
            }
        }

        // Workspace-scoped scrolling list container + Space pager + Archived Tabs slide-up drawer (§2.6–§2.9, §4.4, RAV-76 item 4)
        Item {
            id: listHost
            Layout.fillWidth: true
            Layout.fillHeight: true

            SpaceStrip {
                id: spaceStrip
                objectName: "spaceStrip"
                anchors.fill: parent
                tabManager: sidebar.tabManager
                activeListItem: sidebarList

                SidebarList {
                    id: sidebarList
                    sharing: sidebar.sharingUi
                    objectName: "sidebarList"
                    anchors.fill: parent
                    tabManager: sidebar.tabManager
                    deferWorkspaceChanges: true
                    newTabPosition: sidebar.newTabPosition
                    travelGhost: travelGhost
                    dragModel: dragState
                    listKey: "main"
                    tabFilter: sidebar.organizerColumn ? sidebar.organizerColumn.filterText : ""
                    openStackId: (stackPopover.visible && !stackPopover.dragOutActive) ? stackPopover.stackId : ""

                    onNewTabRequested: sidebar.newTabRequested()
                    onFocusStartPageRequested: sidebar.startPageFocusRequested()
                    onFocusUrlBarRequested: sidebar.focusUrlBarRequested()
                    onFocusWebViewRequested: sidebar.focusWebViewRequested()
                    onSidebarRowInteracted: function(kind, targetId) {
                        if ((kind === "group" || kind === "stack") && targetId.length > 0) {
                            sidebar.lastRenameKind = kind
                            sidebar.lastRenameId = targetId
                        } else {
                            sidebar.lastRenameKind = ""
                            sidebar.lastRenameId = ""
                        }
                    }
                    onOpenStackPopoverRequested: function(sid, sname, anchorItem) {
                        stackPopover.toggleOrOpenForStack(sid, sname, anchorItem, false)
                    }
                    onRenameStackPopoverRequested: function(sid, sname, anchorItem) {
                        stackPopover.openForStack(sid, sname, anchorItem, true)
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
                    cardTabId: tabHoverCard.visible ? tabHoverCard.tabId : -1
                    onListScrolled: tabHoverCard.dismiss(true)
                    onRowRecycled: function(rowItem) { tabHoverCard.forgetRow(rowItem) }
                }
            }

            Rectangle {
                anchors.fill: parent
                visible: sidebar.organizerOpen && dragState.active && dragState.targetListKey === "main"
                    && dragState.crossState === "confirm"
                radius: Theme.radiusControl
                color: Theme.settingsWarningFill
                border.width: Theme.borderWidth * 2
                border.color: Theme.settingsWarningTone
            }

            // A page held by its handle is over the sidebar: letting go takes it out of the split (RAV-309).
            Rectangle {
                objectName: "takeOutHint"
                anchors.fill: parent
                radius: Theme.radiusControl
                color: Theme.withA(Theme.workspaceAccent, 0.10)
                border.width: 2
                border.color: Theme.withA(Theme.workspaceAccent, 0.85)
                opacity: sidebar.canvasItem && sidebar.canvasItem.pageOverSidebar ? 1.0 : 0.0
                visible: opacity > 0.001

                Behavior on opacity {
                    NumberAnimation {
                        duration: Motion.fade(Motion.quick)
                        easing.type: Easing.OutCubic
                    }
                }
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
            // RAV-62 §4.1: while the front card is from another Space the tray sits
            // Theme.mediaFunnelLift higher so the funnel's neck has room. The neck draws past the
            // tray's bottom into the strip, under the dots (the strip has no fill of its own).
            Layout.bottomMargin: mediaLiftAmount
            property real mediaLiftAmount: mediaLifted ? Theme.mediaFunnelLift : 0
            Behavior on mediaLiftAmount {
                enabled: Motion.scale > 0.0
                NumberAnimation {
                    duration: Motion.rowGrow
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.snappyCurve
                }
            }
            tabManager: sidebar.tabManager
            mediaController: sidebar.mediaController
            spaceSwitcher: bottomStrip.spaceSwitcherItem
            funnelLayoutKey: y + height + bottomStrip.y + bottomStrip.height + sidebar.width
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
            mediaPlayingWorkspaceIds: sidebar.mediaController ? sidebar.mediaController.playingWorkspaceIds : []
            mediaLitWorkspaceId: sidebarTray.mediaPointedWorkspaceId
            funnelWorkspaceId: sidebarTray.funnelWorkspaceId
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

    // All sidebar surfaces share the same model. No per-row timers, permission
    // caches or inboxes. The model's revision also ticks for finite deadlines.
    readonly property var sharingUi: RavelConfig.automationEnabled && tabManager
        && tabManager.sessionJarForWorkspace(tabManager.activeWorkspaceId) !== "sandbox"
        && !organizerColumn ? shareUi : null
    onSharingUiChanged: {
        if (!sharingUi && shareUi && consent && boundaryConfirm) {
            shareUi.clear()
            if (tabHoverCard && tabHoverCard.details)
                tabHoverCard.dismiss(true)
        }
    }

    QtObject {
        id: shareUi
        objectName: "sidebarSharing"
        readonly property var manager: sidebar.tabManager
        property int refresh: 0
        property var menu: null
        property string choice: ""
        property string modeTarget: ""
        property double menuGeneration: 0
        property string level: "read-only"
        property string duration: "5m"
        property string stack: ""
        readonly property var durations: ["5m", "1h", "1d", "indefinite"]
        readonly property var labels: [qsTr("5 minutes"), qsTr("1 hour"), qsTr("1 day"), qsTr("Until I turn it off")]
        readonly property var current: choice ? summary(choice) : ({})
        readonly property var currentModeInfo: modeTarget ? agentModeInfo(modeTarget) : ({})
        readonly property string menuTime: status(current)
        readonly property string menuDetail: {
            if (!current.shared) {
                if (currentModeInfo && currentModeInfo.canChooseMode
                        && (current.agentCreated || currentModeInfo.isAutomationSpace))
                    return modeLabel(currentModeInfo.resolved)
                return ""
            }
            if (current.paused)
                return qsTr("Paused")
            const mode = current.level === "full-control" ? qsTr("Control")
                : current.level === "browse_site" ? qsTr("Browse") : qsTr("Read")
            const minutes = Math.ceil(current.remainingMs / 60000)
            const time = current.remainingMs < 0 ? qsTr("Forever")
                : minutes > 0 && minutes % 60 === 0 ? qsTr("%1h").arg(minutes / 60) : qsTr("%1m").arg(minutes)
            return mode + " · " + time
        }
        readonly property string warning: notice(current, current.shared ? current.level : level)

        function modeLabel(value) {
            if (value === "lightweight")
                return qsTr("Lightweight")
            if (value === "interactive")
                return qsTr("Interactive")
            if (value === "visual")
                return qsTr("Visual")
            return qsTr("Smart")
        }
        function modeHint(value) {
            if (value === "lightweight")
                return qsTr("Read text and links only.")
            if (value === "interactive")
                return qsTr("Use forms and buttons in the background.")
            if (value === "visual")
                return qsTr("Show the whole page.")
            return qsTr("Start with text. Use more when the page needs it.")
        }
        function modeIcon(value) {
            if (value === "lightweight")
                return IconSet.action
            if (value === "interactive")
                return IconSet.interactive
            if (value === "visual")
                return IconSet.backgroundReads
            return IconSet.assistant
        }
        function agentModeInfo(target) {
            if (!sidebar.sharingUi || !target)
                return {}
            refresh
            manager.sharingRevision
            RavelConfig.automationRevision
            if (target.startsWith("folder:"))
                return manager.folderAgentModeInfo(target.slice(7))
            if (target.startsWith("tab:"))
                return manager.tabAgentModeInfo(Number(target.slice(4)))
            return {}
        }
        function applyMode(target, nextMode) {
            if (!sidebar.sharingUi || !target)
                return { ok: false }
            let res = { ok: false }
            if (target.startsWith("folder:"))
                res = manager.setFolderAgentModeChoice(target.slice(7), nextMode)
            else if (target.startsWith("tab:"))
                res = manager.setTabAgentModeChoice(Number(target.slice(4)), nextMode)
            refresh++
            if (!res || !res.ok)
                sidebar.toastRequested((res && res.message) ? String(res.message) : qsTr("Couldn't save this choice."), false)
            else if (res.appliesNextPage)
                sidebar.toastRequested(res.message ? String(res.message) : qsTr("Applies on the next page."), true)
            return res
        }
        function modeMenuRows(target) {
            const m = agentModeInfo(target)
            if (!m || !m.canChooseMode)
                return []
            const inheritLabel = target.startsWith("folder:")
                ? qsTr("Use Space setting (%1)").arg(modeLabel(m.inherited))
                : (m.inheritedFrom === "folder"
                    ? qsTr("Use folder setting (%1)").arg(modeLabel(m.inherited))
                    : qsTr("Use Space setting (%1)").arg(modeLabel(m.inherited)))
            const list = [
                { header: qsTr("Agent mode") },
                { id: "share-mode:" + target + ":", label: inheritLabel,
                    checked: !m.override, checkGroup: "agent-mode", confirmClose: true }
            ]
            for (const value of ["smart", "lightweight", "interactive", "visual"]) {
                list.push({
                    id: "share-mode:" + target + ":" + value,
                    label: modeLabel(value),
                    subtitle: modeHint(value),
                    checked: m.override === value,
                    inherited: !m.override && m.resolved === value,
                    checkGroup: "agent-mode",
                    confirmClose: true
                })
            }
            list.push({ caption: qsTr("Access stays the same."), wrap: true })
            return list
        }

        function summary(target) {
            if (!sidebar.sharingUi || !target)
                return {}
            refresh
            manager.sharingRevision
            RavelConfig.automationRevision
            return manager.automationSummary(target)
        }
        function tab(id) {
            if (!sidebar.sharingUi || id < 0)
                return {}
            refresh
            manager.sharingRevision
            return manager.tabAutomationSummary(id)
        }
        function essential(tabId, stackId) {
            if (!sidebar.sharingUi)
                return {}
            if (!stackId)
                return summary("essential:" + tabId)
            let reply = {}
            refresh
            manager.sharingRevision
            for (const member of manager.stackMembers(stackId)) {
                const info = summary("essential:" + member.tabId)
                if (info.shared)
                    return info
                if (!reply.target && hasReply(info))
                    reply = info
            }
            return reply
        }
        function hasReply(info) {
            return Boolean(info && info.comments && info.comments.preview)
        }
        function attention(info) {
            return Boolean(info.waitingTabId >= 0 && !info.paused
                || info.comments && (info.comments.unread || info.comments.unreadCount > 0))
        }
        function description(info) {
            const parts = []
            if (info.shared)
                parts.push(qsTr("Shared with agents"), status(info))
            if (info.waitingTabId >= 0 && !info.paused)
                parts.push(qsTr("Needs you"))
            else if (info.working)
                parts.push(qsTr("Agent working"))
            if (info.comments && (info.comments.unread || info.comments.unreadCount > 0))
                parts.push(qsTr("New reply"))
            return parts.join(" · ")
        }
        function access(value) {
            return value === "full-control" ? qsTr("Control site")
                : value === "browse_site" ? qsTr("Browse site") : qsTr("Read page")
        }
        function status(info) {
            if (!info.shared)
                return ""
            const ms = info.remainingMs
            const time = ms < 0 ? qsTr("Until turned off")
                : ms < 60000 ? qsTr("%1s left").arg(Math.ceil(ms / 1000))
                : qsTr("%1m left").arg(Math.ceil(ms / 60000))
            return (info.paused ? qsTr("Paused") : access(info.level)) + " · " + time
        }
        function notice(info, value) {
            if (!info.target)
                return ""
            if (info.blocked && !info.shared)
                return info.blocked
            if (info.logins !== "shared")
                return qsTr("Automation uses separate logins.")
            return value === "full-control"
                ? qsTr("Uses your personal logins. Agents can click and type as you on shared sites.")
                : value === "browse_site" ? qsTr("Agents can follow links on shared sites using your logins.")
                : qsTr("Uses your personal logins. Agents can read signed-in pages on shared sites.")
        }
        function count(info) {
            if (String(info.target).startsWith("essential:"))
                return qsTr("Only this Essential · %1").arg(info.site || qsTr("Unavailable"))
            if (String(info.target).startsWith("tab:"))
                return info.site || qsTr("Unavailable")
            if (!info.eligible && !info.excluded)
                return qsTr("Empty folder — tabs you drag in will be shared")
            return (info.eligible === 1 ? qsTr("1 eligible tab") : qsTr("%1 eligible tabs").arg(info.eligible))
                + (info.excluded ? qsTr(" · %1 excluded").arg(info.excluded) : "")
        }
        function clear() {
            if (menu && menu.menuItems.some(row => row.id === "sharing")) {
                menu.closeFromHost(true)
                menu.menuItems = []
            }
            menu = null
            choice = ""
            modeTarget = ""
            stack = ""
            if (consent.visible)
                consent.close()
            if (boundaryConfirm.pendingWorkspaceId === "automation")
                boundaryConfirm.cancelMove()
        }
        function show(row, focus) {
            if (!sidebar.sharingUi || sidebar.tabHoverSuppressed)
                return
            tabHoverCard.openForRow(row)
            if (focus)
                tabHoverCard.enterDetails()
        }
        function departed() { sidebar.toastRequested(qsTr("Access ended. Pending actions canceled."), true) }
        function manage(info, action) {
            if (!sidebar.sharingUi || !info.shared)
                return
            const ok = manager.manageAutomation(info.target, action, info.generation)
            refresh++
            if (!ok) {
                sidebar.toastRequested(qsTr("Sharing changed. Check the details and try again."), false)
                return
            }
            sidebar.toastRequested(action === "stop" ? qsTr("Sharing stopped. Pending actions canceled.")
                : action === "extend" ? qsTr("Added 15 minutes")
                : action === "resume" ? qsTr("Sharing resumed.")
                : action === "pause" ? (info.remainingMs < 0 ? qsTr("Access paused.")
                    : qsTr("Access paused. The timer keeps running.")) : qsTr("Access changed to %1").arg(access(action)), true)
        }
        function addRows(items, host, target, stackId, explicitModeTarget) {
            if (!sidebar.sharingUi)
                return
            const info = stackId ? essential(-1, stackId) : summary(target)
            const mTarget = explicitModeTarget || (!stackId ? target : "")
            const mInfo = mTarget ? agentModeInfo(mTarget) : ({})
            const canMode = Boolean(mInfo && mInfo.canChooseMode)
            if (!stackId && !info.target && !canMode)
                return
            menu = host
            stack = stackId || ""
            level = "read-only"
            duration = "5m"
            choice = stackId && !info.shared ? "" : info.target || ""
            modeTarget = mTarget
            menuGeneration = info.generation || 0
            if (!info.agentCreated || canMode)
                items.push({ id: "sharing", icon: IconSet.assistant,
                    label: qsTr("Agents"), detail: menuDetail, liveDetail: shareUi, submenu: rows() })
        }
        function rows() {
            if (!choice && stack) {
                const members = [{header: qsTr("Choose a tab to share")}]
                for (const m of manager.stackMembers(stack)) {
                    if (summary("essential:" + m.tabId).target)
                        members.push({id: "share-member:" + m.tabId, keepOpen: true,
                            label: m.title || RavelConfig.displayHostForUrl(m.url) || qsTr("Untitled tab")})
                }
                return members
            }
            const info = current
            const mInfo = modeTarget ? agentModeInfo(modeTarget) : ({})
            if (mInfo && mInfo.canChooseMode && (info.agentCreated || mInfo.isAutomationSpace))
                return modeMenuRows(modeTarget)
            const result = [{header: info.name || qsTr("Untitled tab")}]
            if (info.shared)
                result.push({caption: menuTime, liveTime: shareUi})
            result.push({caption: count(info), wrap: true}, {header: qsTr("Access")})
            const active = info.shared ? info.level : level
            const hints = {
                "read-only": qsTr("Scroll and read open pages — never leaves"),
                "browse_site": qsTr("Follow links on the same site — no typing or forms"),
                "full-control": qsTr("Click, type, and fill forms — stays on this site")
            }
            for (const value of ["read-only", "browse_site", "full-control"]) {
                result.push({id: "share-" + value, label: access(value), checked: active === value,
                    enabled: value !== "full-control" || !info.fullControlBlocked,
                    keepOpen: !info.shared, checkGroup: "access", subtitle: hints[value]})
            }
            if (info.fullControlBlocked && !info.blocked)
                result.push({caption: info.fullControlBlocked, wrap: true})
            if (info.shared) {
                result.push({separator: true})
                if (info.remainingMs > 0)
                    result.push({id: "share-extend", label: qsTr("+15m")})
                result.push({id: info.paused ? "share-resume" : "share-pause",
                    label: info.paused ? qsTr("Resume") : qsTr("Pause")},
                    {id: "share-stop", label: qsTr("Stop sharing"), destructive: true})
                if (mInfo && mInfo.canChooseMode) {
                    result.push({separator: true})
                    const mRows = modeMenuRows(modeTarget)
                    for (let i = 0; i < mRows.length; ++i)
                        result.push(mRows[i])
                }
            } else {
                result.push({header: qsTr("How long")},
                    {id: "share-duration", keepOpen: true, chips: durations.map(value => ({
                        id: "share-" + value, label: value === "indefinite" ? qsTr("Forever") : value,
                        checked: duration === value
                    }))})
            }
            result.push({caption: warning || qsTr("Unavailable"), wrap: true})
            if (!info.shared)
                result.push({id: "share-confirm", primary: true,
                    label: choice.startsWith("folder:") ? qsTr("Share folder")
                        : choice.startsWith("tab:") ? qsTr("Share tab") : qsTr("Share Essential"),
                    enabled: Boolean(info.target && !info.blocked && (level !== "full-control" || !info.fullControlBlocked))})
            return result
        }
        function handle(action, host, anchor) {
            if (!action.startsWith("share-"))
                return false
            if (menu !== host || !sidebar.sharingUi)
                return true
            if (action.startsWith("share-mode:")) {
                const payload = action.slice(11)
                const sep = payload.lastIndexOf(":")
                if (sep > 0) {
                    const mTarget = payload.slice(0, sep)
                    const mValue = payload.slice(sep + 1)
                    if (mTarget === modeTarget)
                        applyMode(mTarget, mValue)
                }
                return true
            }
            if (choice && (!current.target || current.generation !== menuGeneration)) {
                clear()
                return true
            }
            const key = action.slice(6)
            if (key === "confirm") {
                if (!current.shared && !current.blocked)
                    consent.review(choice, "share")
            } else if (current.shared && ["stop", "pause", "resume", "extend", "read-only", "browse_site", "full-control"].includes(key)) {
                manage(current, key)
            } else {
                if (key.startsWith("member:")) {
                    if (!stack || !manager.stackMembers(stack).some(m => String(m.tabId) === key.slice(7)))
                        return true
                    choice = "essential:" + key.slice(7)
                } else if (durations.includes(key))
                    duration = key
                else if (key === "read-only" || key === "browse_site" || key === "full-control")
                    level = key
                host.replaceSubmenu("sharing", rows())
            }
            return true
        }
    }

    Connections {
        target: sidebar.sharingUi ? sidebar.tabManager : null
        function onSpaceAttentionChanged() { shareUi.refresh++ }
        function onTabAgentActiveChanged() { shareUi.refresh++ }
        function onTabAgentPausedChanged() { shareUi.refresh++ }
        function onStructureChanged() {
            shareUi.refresh++
            if (shareUi.menu && shareUi.menu.isOpen && shareUi.choice && !shareUi.current.target)
                shareUi.clear()
        }
        function onAutomationSharingChanged() {
            const host = shareUi.menu
            if (host && host.isOpen && shareUi.choice && shareUi.summary(shareUi.choice).generation !== shareUi.menuGeneration)
                shareUi.clear()
        }
    }

    // A non-focusing popup can cover a focused dialog. Check the overlay at
    // the text and both actions, including at the moment of activation.
    function uncovered(dialog) {
        const item = dialog.contentItem
        const overlay = dialog.parent
        if (!item || !item.parent || !overlay || !item.visible)
            return false
        for (const x of [0.1, 0.5, 0.9]) {
            for (const y of [0.1, 0.5, 0.9]) {
                const point = item.mapToItem(overlay, item.width * x, item.height * y)
                if (overlay.childAt(point.x, point.y) !== item.parent)
                    return false
            }
        }
        return true
    }

    // A modal, in-window sheet keeps the affirmative action out of text fields
    // and ordinary menu activation. The displayed selection must still match.
    GlassPopup {
        id: consent
        objectName: "sharingConsent"
        property string targetKey: ""
        property string operation: ""
        property string snapshot: ""
        property string heading: ""
        property string body: ""
        property int dropId: -1
        property bool ready: false
        readonly property bool exposed: opened && activeFocus && sidebar.windowActive && sidebar.sharingUi !== null
            && !sidebar.externalOverlayOpen && !sidebar.canvasMenuOpen && !sidebar.dragActive
        modal: true
        wantsFocus: true
        dim: false
        useGlassTransitions: false
        parent: Overlay.overlay
        width: Math.min(Theme.tabHoverCardW + Theme.rowH * 3, parent ? parent.width - Theme.hoverCardPad * 2 : Theme.tabHoverCardW)
        height: Math.min(sheet.implicitHeight + padding * 2, parent ? parent.height : sheet.implicitHeight)
        padding: Theme.hoverCardPad * 2
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        z: zPanel
        closePolicy: Popup.CloseOnEscape
        function identity() {
            if (!sidebar.sharingUi || !targetKey)
                return ""
            const info = shareUi.summary(targetKey)
            return JSON.stringify([sidebar.tabManager.activeWorkspaceId, RavelConfig.automationRevision,
                info.target, info.spaceId, info.name, info.generation, info.agentCreated, info.creator,
                info.logins, info.blocked, info.fullControlBlocked, info.eligible, info.excluded,
                shareUi.level, shareUi.duration, sidebar.tabManager.sharingSelection(targetKey, dropId)])
        }
        function review(key, mode, tab = -1) {
            if (visible || !sidebar.sharingUi)
                return
            const info = shareUi.summary(key)
            if (!info.target || (mode === "archive" && !info.agentCreated))
                return
            operation = mode
            targetKey = key
            dropId = tab
            const name = info.name || qsTr("Untitled tab")
            heading = mode === "archive" ? qsTr("Archive %1?").arg(name)
                : mode === "drop" ? qsTr("Share this tab in %1?").arg(name) : qsTr("Share %1?").arg(name)
            body = mode === "archive" ? qsTr("Sharing will stop and these tabs will close. Find them in Archived Tabs.")
                + (info.logins !== "shared" ? " " + qsTr("These archived tabs last until you quit Ravel.") : "")
                : (mode === "drop" ? shareUi.status(info)
                    : shareUi.access(shareUi.level) + " · " + shareUi.labels[shareUi.durations.indexOf(shareUi.duration)]
                    + "\n" + shareUi.count(info) + (key.startsWith("folder:")
                        ? "\n" + qsTr("Agents can access tabs you add later, too. Subfolders stay private.") : ""))
                    + "\n\n" + shareUi.notice(info, mode === "drop" ? info.level : shareUi.level)
            snapshot = identity()
            resolveBackdropFrom(sidebar)
            open()
            cancel.forceActiveFocus()
            restart()
        }
        function restart() {
            if (!dwell) return
            ready = false
            dwell.stop()
            if (exposed && snapshot)
                dwell.restart()
        }
        function valid() {
            return exposed && snapshot && snapshot === identity() && sidebar.uncovered(consent)
                && sheet.contentHeight <= sheet.height + 0.5
        }
        function accept() {
            if (!ready || !valid())
                return
            const key = targetKey
            const id = dropId
            const mode = operation
            const info = shareUi.summary(key)
            snapshot = ""
            close()
            if (mode === "drop") {
                sidebar.shareDrop(id, info)
            } else if (mode === "archive") {
                if (!sidebar.tabManager.requestArchiveResearchFolder(key.slice(7)))
                    sidebar.toastRequested(qsTr("Couldn’t archive this folder. Check its tabs and try again."), false)
            } else if (mode === "share") {
                const ok = sidebar.tabManager.grantAutomation(key, shareUi.level, shareUi.duration)
                sidebar.toastRequested(ok ? qsTr("Shared with agents") : qsTr("Couldn’t share. Check this Space’s access and logins."), ok)
            }
        }
        onExposedChanged: restart()
        onXChanged: restart()
        onYChanged: restart()
        onWidthChanged: restart()
        onHeightChanged: restart()
        onClosed: {
            snapshot = ""
            heading = ""
            body = ""
            targetKey = ""
            operation = ""
            ready = false
        }
        FrameAnimation {
            running: consent.exposed
            onTriggered: if (!sidebar.uncovered(consent)) consent.restart()
        }
        Timer {
            id: dwell
            interval: Motion.consentDwell
            onTriggered: {
                if (consent.valid())
                    consent.ready = true
                else
                    consent.close()
            }
        }
        Connections {
            target: consent.visible ? consent._hostWindow : null
            function onXChanged() { consent.restart() }
            function onYChanged() { consent.restart() }
            function onActiveFocusItemChanged() { consent.restart() }
        }
        Connections {
            target: consent.visible ? sidebar.tabManager : null
            function check() { if (consent.snapshot && consent.snapshot !== consent.identity()) consent.close() }
            function onStructureChanged() { check() }
            function onAutomationSharingChanged() { check() }
            function onDataChanged() { check() }
        }
        contentItem: Flickable {
            id: sheet
            implicitHeight: words.implicitHeight
            contentHeight: words.implicitHeight
            clip: true
            Column {
                id: words
                width: sheet.width
                spacing: Theme.hoverCardPad
                Text {
                    width: parent.width
                    text: consent.heading
                    textFormat: Text.PlainText
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightSemiBold
                    color: Theme.textPrimary
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    wrapMode: Text.Wrap
                }
                Text {
                    width: parent.width
                    text: consent.body
                    textFormat: Text.PlainText
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    color: Theme.textSecondary
                    wrapMode: Text.Wrap
                }
                Flow {
                    width: parent.width
                    spacing: Theme.glassPad
                    ConsentButton {
                        dialog: consent
                        id: cancel
                        objectName: "sharingCancel"
                        label: qsTr("Cancel")
                        onClicked: consent.close()
                    }
                    ConsentButton {
                        dialog: consent
                        objectName: "sharingAccept"
                        affirmative: true
                        label: consent.operation === "archive" ? qsTr("Done & archive") : qsTr("Share with agents")
                        onClicked: consent.accept()
                    }
                }
            }
        }
        component ConsentButton: Rectangle {
            id: button
            required property var dialog
            required property string label
            property bool affirmative: false
            property int heldKey: 0
            property bool heldClick: false
            signal clicked()
            activeFocusOnTab: true
            width: Math.min(parent.width, caption.implicitWidth + Theme.hoverCardPad * 2)
            height: Theme.rowH
            radius: Theme.radiusButton
            color: affirmative ? Theme.withA(Theme.sharingViolet, 0.18) : Theme.fillHover
            border.color: activeFocus ? Theme.focusRing : Theme.stroke
            opacity: affirmative && !dialog.ready ? 0.55 : 1
            Accessible.role: Accessible.Button
            Accessible.name: label
            Accessible.ignored: !dialog.visible
            Accessible.onPressAction: if (!affirmative || dialog.ready) clicked()
            Text {
                id: caption
                anchors.centerIn: parent
                text: button.label
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.weight: Theme.fontWeightMedium
                font.pixelSize: Theme.fontSmall + 1
            }
            onActiveFocusChanged: heldKey = 0
            Connections {
                target: button.dialog
                function onReadyChanged() { button.heldClick = false; button.heldKey = 0 }
            }
            Keys.onPressed: event => {
                if ([Qt.Key_Return, Qt.Key_Enter, Qt.Key_Space].includes(event.key)) {
                    event.accepted = true
                    if (!event.isAutoRepeat && (!affirmative || dialog.ready))
                        heldKey = event.key
                }
            }
            Keys.onReleased: event => {
                if (event.key === heldKey && !event.isAutoRepeat) {
                    heldKey = 0
                    event.accepted = true
                    clicked()
                }
            }
            MouseArea {
                anchors.fill: parent
                onPressed: button.heldClick = !button.affirmative || dialog.ready
                onCanceled: button.heldClick = false
                onClicked: if (button.heldClick) button.clicked()
            }
        }
    }

    // Session-jar boundary confirmation card (RAV-47 §3.4)
    SpaceMoveConfirmCard {
        id: boundaryConfirm
        ownerSidebar: sidebar
        onFeedback: (message, ok) => sidebar.toastRequested(message, ok)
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
        sharing: sidebar.sharingUi
        onArchiveRequested: key => consent.review(key, "archive")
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
        // RAV-53: a tab dropped into a tile grid lands, then its tile lets go on the release spring.
        onLanded: function(tid) {
            if (tid !== sidebar._dropLandingTabId)
                return
            sidebar._dropLandingTabId = -1
            var it = sidebar.travelTargetFor(tid)
            if (it && it.landFromDrag)
                it.landFromDrag()
        }
    }
    property int _dropLandingTabId: -1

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
        sidebar._dropLandingTabId = dragState.tabId
    }

    // Floating drag proxy visual (§3.6, RAV-29 & RAV-47)
    DragGhost {
        id: dragGhost
        objectName: "dragGhost"
        parent: sidebar.collapsed && sidebar.organizerColumn ? sidebar.organizerColumn : sidebar
        active: dragState.active
        title: dragState.title
        faviconSource: dragState.faviconSource
        tileMode: dragState.sourceKind === "essential" || dragState.fromTile
        chipMode: dragState.active && (dragState.pageDrop.length > 0
            || (dragState.dwellReady && dragState.dwellKind === "splitTab"))
        dropLabel: dragState.dropLabel
        folderMode: dragState.isGroup
        folderColor: dragState.folderColor
        folderTabCount: dragState.folderTabCount
        badgeAccent: (dragState.targetListKey === "dot" && dragState.crossState === "accept") ? dragState.dotTargetAccent : "transparent"
        showLockBadge: dragState.crossState === "confirm"
        blockedVisual: dragState.crossState === "blocked" || dragState.pageDrop === "refused"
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
