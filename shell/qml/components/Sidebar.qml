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

    readonly property bool urlBarFocused: urlPill.editing
    readonly property bool resizing: resizeMouse.resizeDragging
    readonly property bool collapseSnapPending: resizeMouse.collapseSnapActive
    readonly property bool dragActive: dragState.active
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
        if (archiveDrawer.open)
            archiveDrawer.closeDrawer()
        cancelActiveDrag()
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

    // ---- Shared Drag-and-Drop Coordinator (§3.6) ----
    QtObject {
        id: dragState
        property bool active: false
        property string sourceKind: "" // "essential" | "row" | "popoverUnstack"
        property int sourceSlotIndex: -1
        property int tabId: -1
        property string stackId: ""
        property string splitGroupId: ""
        property bool isPinned: false
        property bool isStack: false
        property bool isSplit: false
        property bool fromTile: false
        property string title: ""
        property string faviconSource: ""
        property real lastGlobalX: 0
        property real lastGlobalY: 0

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

        function reset() {
            active = false
            sourceKind = ""
            sourceSlotIndex = -1
            tabId = -1
            stackId = ""
            splitGroupId = ""
            isPinned = false
            isStack = false
            isSplit = false
            fromTile = false
            title = ""
            faviconSource = ""
            essentialReorderSlot = -1
            essentialReorderZone = ""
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
                if (sidebar.tabManager.groupViewMode(targetGid) === "grid") {
                    sidebar.updateDragPosition(dragState.lastGlobalX, dragState.lastGlobalY)
                } else {
                    var grpIdx = sidebarList.hitTestLocal(
                        sidebarList.mapFromGlobal(dragState.lastGlobalX, dragState.lastGlobalY).x,
                        sidebarList.mapFromGlobal(dragState.lastGlobalX, dragState.lastGlobalY).y).index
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
            var localList = sidebarList.mapFromGlobal(dragState.lastGlobalX, dragState.lastGlobalY)
            sidebarList.applyDragAutoScroll(localList.y, 0.016)
        }
    }

    function beginDrag(sourceKind, slotIdx, tabId, isPinned, isStack, stackId, title, fav, gx, gy) {
        beginDragInternal(sourceKind, slotIdx, tabId, isPinned, isStack, stackId, title, fav, gx, gy, false)
    }

    function beginTileDrag(tabId, isPinned, isStack, stackId, title, fav, gx, gy) {
        beginDragInternal("row", -1, tabId, isPinned, isStack, stackId, title, fav, gx, gy, true)
    }

    function beginDragInternal(sourceKind, slotIdx, tabId, isPinned, isStack, stackId, title, fav, gx, gy, fromTile) {
        dragState.reset()
        dragState.active = true
        dragState.sourceKind = sourceKind
        dragState.sourceSlotIndex = slotIdx
        dragState.tabId = tabId
        dragState.isPinned = isPinned
        dragState.isStack = isStack
        dragState.stackId = stackId
        dragState.fromTile = Boolean(fromTile)
        dragState.title = title
        dragState.faviconSource = fav
        updateDragPosition(gx, gy)
    }

    function beginSplitDrag(splitGroupId, leadTabId, isPinned, title, fav, gx, gy) {
        beginSplitDragInternal(splitGroupId, leadTabId, isPinned, title, fav, gx, gy, false)
    }

    function beginSplitTileDrag(splitGroupId, leadTabId, isPinned, title, fav, gx, gy) {
        beginSplitDragInternal(splitGroupId, leadTabId, isPinned, title, fav, gx, gy, true)
    }

    function beginSplitDragInternal(splitGroupId, leadTabId, isPinned, title, fav, gx, gy, fromTile) {
        dragState.reset()
        dragState.active = true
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
        updateDragPosition(gx, gy)
    }

    function updateDragPosition(gx, gy) {
        if (!dragState.active)
            return
        dragState.lastGlobalX = gx
        dragState.lastGlobalY = gy

        var pLocal = sidebar.mapFromGlobal(gx, gy)
        dragGhost.pointerX = pLocal.x
        dragGhost.pointerY = pLocal.y

        // 1. Check Essentials grid hit (accepts Essential, popoverUnstack, and any single Today/Pinned tab!)
        if (essentialsGrid.visible) {
            var egLocal = essentialsGrid.mapFromGlobal(gx, gy)
            var eHit = essentialsGrid.hitTestLocal(egLocal.x, egLocal.y)
            if (eHit.inGrid) {
                var canTargetEssential = (dragState.sourceKind === "essential")
                    || (dragState.sourceKind === "popoverUnstack")
                    || (dragState.sourceKind === "row" && !dragState.isStack && !dragState.isSplit && dragState.tabId >= 0)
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

        // 2. Check SidebarList hit
        var listLocal = sidebarList.mapFromGlobal(gx, gy)
        var lHit = sidebarList.hitTestLocal(listLocal.x, listLocal.y)

        // 2a. Dragging over a COLLAPSED folder header:
        // - Top ~24% edge band stays a clean reorder zone ABOVE the folder (never traps reorder).
        // - Lower/middle body (>= 24%) highlights the collapsed folder & arms auto-expand timer.
        if (lHit.kind === "group" && !lHit.isExpanded && lHit.groupId.length > 0) {
            if (lHit.relY < 0.24) {
                dragState.clearDwell()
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
        var folderHit = sidebarList.hitTestExpandedFolderAt(listLocal.x, listLocal.y, dragState.dragTargetFolderId)
        var enclosingFolderId = folderHit.valid
            ? folderHit.groupId
            : ((lHit.index >= 0) ? sidebarList.enclosingExpandedGroupIdForRow(lHit.index) : "")

        // Preserve top ~24% reorder strip above an expanded folder header!
        if (lHit.kind === "group" && lHit.isExpanded && lHit.relY < 0.24 && !folderHit.valid) {
            dragState.clearDwell()
            return
        }

        // Only evaluate child-level stack/split dwell when pointer actually lands on a child row inside
        // the folder (not on the header or inside the bottom opened drop slot).
        var pointerOnFolderChild = !folderHit.valid
            || (lHit.index > folderHit.startIdx && lHit.index <= folderHit.endIdx)

        if (pointerOnFolderChild && lHit.kind === "tab" && lHit.isPinned && lHit.zone === "center"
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
                dragState.dwellReady = false
                stackDwellTimer.restart()
            }
            dragState.dragTargetFolderId = enclosingFolderId
            dragState.dragFolderInsertIndex = -1
            dragState.gridReorderRowKey = ""
            dragState.gridReorderEdge = ""
            return
        }

        // Drag-to-Split target (RAV-29): center 40% band of another standalone Today/Pinned tab
        // (excluding Pinned-onto-Pinned which stays a Stack) or a 2-pane SplitTabRow!
        var canDragIntoSplit = dragState.sourceKind === "row"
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

        // 2c. Anywhere inside an expanded folder's undisplaced span (header body, children, gaps,
        // or opened bottom drop slot) keeps dragTargetFolderId rock-solid with zero clearDwell flicker!
        if (folderHit.valid) {
            stackDwellTimer.stop()
            folderExpandTimer.stop()
            dragState.dwellKind = "folder"
            dragState.dwellTargetTabId = -1
            dragState.dwellTargetSlotIndex = -1
            dragState.dwellTargetGroupId = folderHit.groupId
            dragState.dwellTargetRowKey = folderHit.headerRowKey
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

        // 1. Committed 220ms dwell target (stacking or dropping into folder)
        if (dragState.dwellReady) {
            if (dragState.dwellKind === "essentialStack" && dragState.dwellTargetTabId >= 0) {
                if (dragState.sourceKind === "popoverUnstack") {
                    sidebar.tabManager.unstackTab(dragState.tabId)
                    // Promote member from Pinned stack popover to Essential before stacking.
                    sidebar.tabManager.setTabEssential(dragState.tabId, true)
                } else if (dragState.sourceKind === "row" && !dragState.isStack) {
                    // Auto-promote regular Today or Pinned tab to Essential and stack cleanly!
                    sidebar.tabManager.setTabEssential(dragState.tabId, true)
                }
                sidebar.tabManager.stackTabs(dragState.dwellTargetTabId, dragState.tabId)
            } else if (dragState.dwellKind === "pinnedStack" && dragState.dwellTargetTabId >= 0) {
                if (dragState.sourceKind === "popoverUnstack") {
                    sidebar.tabManager.unstackTab(dragState.tabId)
                    sidebar.tabManager.moveTabToPinned(dragState.tabId)
                }
                sidebar.tabManager.stackTabs(dragState.dwellTargetTabId, dragState.tabId)
            } else if (dragState.dwellKind === "splitTab" && dragState.dwellTargetTabId >= 0) {
                sidebar.tabManager.splitTabs(dragState.dwellTargetTabId, dragState.tabId, dragState.dwellInsertLeft)
            } else if (dragState.dwellKind === "folder" && dragState.dwellTargetGroupId.length > 0) {
                if (dragState.isSplit && dragState.splitGroupId.length > 0) {
                    sidebar.tabManager.setSplitGroupFolder(dragState.splitGroupId, dragState.dwellTargetGroupId)
                } else if (dragState.isStack && dragState.sourceKind !== "popoverUnstack") {
                    // M3: move whole Pinned stack as a unit (Essential stack onto folder is a safe no-op).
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
                        var firstChildId = sidebarList.firstChildTabIdForGroup(dragState.dwellTargetGroupId)
                        if (firstChildId >= 0 && firstChildId !== dragState.tabId && !dragState.dragFolderInsertAfter && sidebarList.isGroupExpanded(dragState.dwellTargetGroupId)) {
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

        // 2. Drop inside Essentials grid (reorder, promote-at-slot, or popover unstack)
        if (essentialsGrid.visible) {
            var egLocal = essentialsGrid.mapFromGlobal(gx, gy)
            var eHit = essentialsGrid.hitTestLocal(egLocal.x, egLocal.y)
            if (eHit.inGrid) {
                if (eHit.slotIndex >= 0) {
                    var insertSlot = eHit.zone === "right" ? (eHit.slotIndex + 1) : eHit.slotIndex
                    if (dragState.sourceKind === "essential" && eHit.slotIndex !== dragState.sourceSlotIndex) {
                        sidebar.tabManager.reorderEssentialSlot(dragState.sourceSlotIndex, eHit.slotIndex)
                    } else if (dragState.sourceKind === "popoverUnstack") {
                        // Dropping back on own stack tile cancels (§3.6); dropping elsewhere unstacks!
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

        // 3. Drop inside SidebarList (reorder, pin above divider, unpin below divider, unstack)
        var listLocal = sidebarList.mapFromGlobal(gx, gy)
        var lHit = sidebarList.hitTestLocal(listLocal.x, listLocal.y)
        if (lHit.kind !== "none") {
            if (dragState.sourceKind === "popoverUnstack") {
                sidebar.tabManager.unstackTab(dragState.tabId)
                if (lHit.aboveDivider)
                    sidebar.tabManager.moveTabToPinned(dragState.tabId)
                else
                    sidebar.tabManager.moveTabToToday(dragState.tabId)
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
                // M3: dragging a whole stack never splits it — reorder Pinned stack within Pinned,
                // and treat incompatible cross-section drops as a safe no-op!
                if (dragState.sourceKind === "row" && dragState.isPinned && dragState.stackId.length > 0
                    && lHit.kind === "tab" && lHit.isPinned && lHit.tabId >= 0) {
                    sidebar.tabManager.reorderStackRelative(dragState.stackId, lHit.tabId, lHit.zone === "bottom")
                }
            } else if (lHit.kind === "group" && lHit.relY < 0.24 && lHit.groupId.length > 0) {
                // Top-edge reorder zone on a folder header places the dragged tab right ABOVE the folder (not inside it).
                var firstInGrp = sidebarList.firstChildTabIdForGroup(lHit.groupId)
                if (firstInGrp >= 0 && firstInGrp !== dragState.tabId)
                    sidebar.tabManager.reorderTabRelative(dragState.tabId, firstInGrp, false)
                sidebar.tabManager.setTabGroup(dragState.tabId, "")
                sidebar.tabManager.setTabPinned(dragState.tabId, lHit.isPinned)
            } else if ((lHit.kind === "tab" || lHit.kind === "split") && lHit.tabId >= 0 && lHit.tabId !== dragState.tabId) {
                sidebar.tabManager.reorderTabRelative(dragState.tabId, lHit.tabId, lHit.zone === "bottom")
            } else if (lHit.kind === "divider" || lHit.aboveDivider) {
                sidebar.tabManager.moveTabToPinned(dragState.tabId)
            } else {
                sidebar.tabManager.moveTabToToday(dragState.tabId)
            }
        } else if (dragState.sourceKind === "popoverUnstack") {
            // Dropped anywhere else inside sidebar unstacks into standalone tile/row (§3.6)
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
                draggingTabId: (dragState.active && dragState.sourceKind === "row" && !dragState.isStack && !dragState.isSplit) ? dragState.tabId : -1
                draggingStackId: (dragState.active && dragState.sourceKind === "row" && dragState.isStack) ? dragState.stackId : ""
                draggingSplitGroupId: (dragState.active && dragState.sourceKind === "row" && dragState.isSplit) ? dragState.splitGroupId : ""
                dropTargetRowKey: (dragState.active && dragState.dwellReady
                    && (dragState.dwellKind === "pinnedStack" || dragState.dwellKind === "folder"))
                    ? dragState.dwellTargetRowKey
                    : ""
                splitDropTargetRowKey: (dragState.active && dragState.dwellReady && dragState.dwellKind === "splitTab")
                    ? dragState.dwellTargetRowKey
                    : ""
                splitDropInsertLeft: dragState.dwellInsertLeft
                dragTargetFolderId: dragState.active ? dragState.dragTargetFolderId : ""
                dragFolderInsertIndex: dragState.active ? dragState.dragFolderInsertIndex : -1
                gridReorderRowKey: dragState.active ? dragState.gridReorderRowKey : ""
                gridReorderEdge: dragState.active ? dragState.gridReorderEdge : ""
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

    // Floating drag proxy visual (§3.6 & RAV-29)
    DragGhost {
        id: dragGhost
        objectName: "dragGhost"
        active: dragState.active
        title: dragState.title
        faviconSource: dragState.faviconSource
        tileMode: dragState.sourceKind === "essential" || dragState.fromTile
        chipMode: dragState.active && dragState.dwellReady && dragState.dwellKind === "splitTab"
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
