import QtQuick
import Ravel.Shell
import "SleepMenu.js" as SleepMenu
import "TileReflow.js" as TileReflow

// 3-column global Essentials tile grid (§2.5, §3.1–§3.4, §3.6).
// Zero height when empty so clean initial sidebar stays unchanged.
Item {
    id: gridRoot

    property var tabManager: null
    property var sharing: null
    signal sharingHover(Item row, bool over)
    property string tabFilter: ""
    property string openStackId: ""
    property bool pointerOverPopover: false
    property int dropTargetSlotIndex: -1
    // RAV-53 (Erik): while a tab or tile is dragged over the grid, the other tiles reflow around a
    // ghost slot where it will land (TileReflow.js, DropSlot.qml). dropSlotIndex: that slot, as the
    // tile's index after the drop (-1: none). The dragged Essential (draggingTabId / draggingStackId)
    // is found by id, not by its starting index, so the tiles stay put while a drop rebuilds the grid.
    property int dropSlotIndex: -1
    property int draggingTabId: -1
    property string draggingStackId: ""
    property bool dragActive: false
    // RAV-53 item 8: the tab a TravelGhost is flying to (its tile stays hidden until it lands).
    property int travelHiddenTabId: -1
    property real travelReveal: 1.0

    // Travel hooks (RAV-53 item 8): a tile that leaves the grid reports where it was drawn, and a
    // new tile reports its arrival, so the sidebar can fly the tab between its two homes.
    // RAV-53 item 8: a tab leaves or joins the Essentials (TravelGhost). tile: { x, y, width, height,
    // title, faviconSource, isActive, kind, fill } in grid coordinates, from just before the change.
    signal tileDeparting(int tabId, var tile)
    signal tileArrived(int tabId)

    function tileForTab(tid) {
        if (tid < 0)
            return null
        for (var i = 0; i < tileRepeater.count; ++i) {
            var t = tileRepeater.itemAt(i)
            if (t && !t.isStack && t.tabId === tid)
                return t
        }
        return null
    }

    function tileForStack(sid) {
        var rev = gridRoot._modelRev
        if (rev < 0 || !sid || sid.length === 0)
            return null
        for (var i = 0; i < tileRepeater.count; ++i) {
            var t = tileRepeater.itemAt(i)
            if (t && t.isStack && t.stackId === sid)
                return t
        }
        return null
    }

    readonly property int count: essentialsModel.count
    readonly property int columns: 3
    property int _modelRev: 0
    readonly property int dragSourceIndex: {
        if (_modelRev < 0 || (draggingTabId < 0 && draggingStackId.length === 0))
            return -1
        for (var i = 0; i < essentialsModel.count; ++i) {
            var mi = essentialsModel.index(i, 0)
            var stacked = Boolean(essentialsModel.data(mi, EssentialsModel.IsStackRole))
            if (draggingStackId.length > 0) {
                if (stacked && String(essentialsModel.data(mi, EssentialsModel.StackIdRole) || "") === draggingStackId)
                    return i
            } else if (!stacked && Number(essentialsModel.data(mi, EssentialsModel.TabIdRole)) === draggingTabId) {
                return i
            }
        }
        return -1
    }
    // Cells drawn: one more than the tiles while a tab from outside has a slot here.
    readonly property int shownCount: TileReflow.shownCount(count, dragSourceIndex, dropSlotIndex)
    readonly property int rows: shownCount > 0 ? Math.ceil(shownCount / columns) : 0
    readonly property int tileGap: Theme.tileGap
    readonly property int tileH: Theme.tileH
    readonly property int tileW: Math.max(24, Math.floor((width - (columns - 1) * tileGap) / columns))
    function closeContextMenu() { tileContextMenu.close() }
    readonly property bool hasOpenMenu: tileContextMenu.visible

    signal openStackPopoverRequested(string stackId, Item anchorTile)
    signal renameStackPopoverRequested(string stackId, Item anchorTile)
    signal tileInteracted(string kind, string targetId)
    signal closeStackPopoverRequested()
    signal focusWebViewRequested()
    // A tile is held down right now (RAV-53): the hover sidebar isn't dismissed under it.
    readonly property bool pressHeld: gridPress.holding
    HeldClick {
        id: gridPress
        onReleasedElsewhere: function(target) { gridRoot.openPressed(target) }
    }

    // A click whose tile went away between the press and the release (RAV-263): the grid makes all of
    // its tiles again whenever one arrives or leaves.
    function openPressed(target) {
        var tile = gridRoot.tileForStack(target.stackId)
        if (tile)
            tile.click(target)
        else
            gridRoot.openTile(target.tabId, target.stackId)
    }

    // Does nothing when the tab or stack was closed under the press.
    function openTile(tabId, stackId) {
        if (!gridRoot.tabManager)
            return
        var stack = stackId.length > 0 && gridRoot.tabManager.activateStack(stackId)
        if (!stack && !gridRoot.tabManager.activateTab(tabId))
            return
        gridRoot.tileInteracted(stack ? "stack" : "tab", stack ? stackId : "")
        gridRoot.focusWebViewRequested()
    }
    signal essentialDragStarted(int slotIndex, int tabId, string stackId, bool isStack, string title, string faviconSource, real globalX, real globalY)
    signal essentialDragMoved(real globalX, real globalY)
    signal essentialDragEnded(real globalX, real globalY)
    signal moveSpaceRequested(string kind, string id, string workspaceId, Item anchorItem, var options)

    visible: count > 0
    implicitHeight: count > 0 ? (rows * tileH + Math.max(0, rows - 1) * tileGap) : 0

    // A slot that needs a new row (or gives it back) grows the grid on the gap's timing. Only around
    // a drag: tiles added or removed otherwise keep their own motion (item 8 travel).
    property bool _heightGlide: false
    onDragActiveChanged: {
        if (dragActive) {
            heightGlideTimer.stop()
            _heightGlide = true
        } else {
            heightGlideTimer.restart()
        }
    }
    Timer {
        id: heightGlideTimer
        interval: 400
        onTriggered: gridRoot._heightGlide = false
    }
    Behavior on implicitHeight {
        enabled: Motion.scale > 0.0 && gridRoot._heightGlide && !gridRoot._settling
        NumberAnimation {
            duration: Motion.gapSlide
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.outCubicCurve
        }
    }

    // A drop into the slot (RAV-53): the tiles already stand where the drop puts them, so while the
    // grid rebuilds they take their places at once (no glide back and forth) and the dropped tab
    // flies into its tile (TravelGhost). A cancelled drag doesn't call this: the tiles glide back.
    property bool _settling: false
    function beginSettle() {
        _settling = true
        settleTimer.restart()
    }
    Timer {
        id: settleTimer
        interval: 100
        onTriggered: gridRoot._settling = false
    }

    function cellX(cell) {
        return Math.round((cell % columns) * (tileW + tileGap))
    }
    function cellY(cell) {
        return Math.round(Math.floor(cell / columns) * (tileH + tileGap))
    }

    // Where a drag over the grid puts the slot: TileReflow.hit on what the pointer is over.
    // prevSlot: the slot this grid has open now (-1: none yet).
    function slotHit(eHit, prevSlot) {
        return TileReflow.hit({ kind: eHit.shownKind, index: eHit.slotIndex }, eHit.zone,
            count, dragSourceIndex, prevSlot)
    }

    function tileAt(idx) {
        return tileRepeater.itemAt(idx)
    }

    // What is drawn under a point in grid coordinates (RAV-53: with the tiles where they are drawn
    // now, around an open slot). slotIndex: the model index of the tile there (-1: none); zone:
    // "left" | "center" | "right" over a tile (quarter, half, quarter), "slot" over the open slot,
    // "empty" past the last cell; shownKind: "tile" | "slot" | "empty".
    function hitTestLocal(localX, localY) {
        if (count <= 0 || localX < 0 || localY < 0 || localX > width || localY > height)
            return { inGrid: false, slotIndex: -1, zone: "none", tabId: -1, stackId: "", isStack: false, shownKind: "empty", cell: -1 }

        var h = TileReflow.hitCell(localX, localY, columns, rows, tileW, tileH, tileGap, count, dragSourceIndex, dropSlotIndex)
        if (h.shownKind !== "tile")
            return { inGrid: true, slotIndex: -1, zone: h.zone, tabId: -1, stackId: "", isStack: false,
                     shownKind: h.shownKind, cell: h.cell }

        var modelIdx = essentialsModel.index(h.index, 0)
        return {
            inGrid: true,
            slotIndex: h.index,
            zone: h.zone,
            tabId: Number(essentialsModel.data(modelIdx, EssentialsModel.TabIdRole)),
            stackId: String(essentialsModel.data(modelIdx, EssentialsModel.StackIdRole) || ""),
            isStack: Boolean(essentialsModel.data(modelIdx, EssentialsModel.IsStackRole)),
            shownKind: "tile",
            cell: h.cell
        }
    }

    function urlForEssentialTab(tid) {
        if (tid < 0)
            return ""
        for (var i = 0; i < essentialsModel.count; ++i) {
            var mi = essentialsModel.index(i, 0)
            if (Boolean(essentialsModel.data(mi, EssentialsModel.IsStackRole)))
                continue
            if (Number(essentialsModel.data(mi, EssentialsModel.TabIdRole)) === tid)
                return String(essentialsModel.data(mi, EssentialsModel.UrlRole) || "")
        }
        return ""
    }

    function openTileContextMenu(slotTabId, slotStackId, slotIsStack, localX, localY, anchorTile) {
        gridRoot.tileInteracted(slotIsStack && slotStackId ? "stack" : "tab", slotIsStack ? slotStackId : "")
        var items = []
        var rowUrl = slotIsStack ? "" : gridRoot.urlForEssentialTab(slotTabId)
        if (slotIsStack) {
            items.push({ id: "open-stack", label: qsTr("Show stacked tabs") })
            items.push({ id: "rename-stack", label: qsTr("Rename stack…"), shortcut: "F2" })
            items.push({ id: "unstack-all", label: qsTr("Unstack all") })
            items.push({ separator: true })
            items.push(SleepMenu.parentRow("kind", "essentials", TabLifecycleManager.kindSleepInfo("essentials"),
                                           qsTr("Sleep: all Essentials"), "sleep-menu-essentials"))
            items.push({ separator: true })
            items.push({ id: "close-stack", label: qsTr("Close all tabs in stack"), destructive: true })
        } else {
            var trimmedUrl = rowUrl.trim()
            var isInternalRow = trimmedUrl.toLowerCase().indexOf("ravel://") === 0
            if (RavelConfig.peekEnabled && slotTabId >= 0 && trimmedUrl.length > 0 && !isInternalRow) {
                items.push({ id: "open-in-peek", label: qsTr("Open in Mini Ravel") })
                items.push({ separator: true })
            }
            items.push({ id: "remove-essential", label: qsTr("Remove from Essentials") })
            if (gridRoot.tabManager && slotTabId >= 0) {
                var dests = gridRoot.tabManager.moveDestinationsFor("tab", String(slotTabId))
                if (dests && dests.length > 0) {
                    var sub = []
                    for (var i = 0; i < dests.length; ++i) {
                        var d = dests[i]
                        if (d.workspaceId === "automation" && !gridRoot.sharing)
                            continue
                        var blocked = String(d.blockedReason || "").length > 0
                        sub.push({
                            id: "move-space:" + d.workspaceId,
                            label: d.name,
                            dotColor: d.accent,
                            icon: (d.icon && String(d.icon).length > 0) ? String(d.icon) : undefined,
                            enabled: !blocked,
                            shortcut: blocked
                                ? qsTr("Assistant busy")
                                : (d.needsConfirm ? (d.isSandboxed ? qsTr("Sandboxed") : qsTr("Shared")) : "")
                        })
                    }
                    if (sub.length > 0)
                        items.push({ id: "move-space", label: qsTr("Move to Space"), submenu: sub })
                }
            }
            items.push({ separator: true })
            if (slotTabId >= 0)
                items.push(SleepMenu.parentRow("tab", slotTabId, TabLifecycleManager.tabSleepInfo(slotTabId)))
            var allRow = SleepMenu.parentRow("kind", "essentials", TabLifecycleManager.kindSleepInfo("essentials"),
                                             qsTr("Sleep: all Essentials"), "sleep-menu-essentials")
            // Lines up with the Sleep row's label above it (mockup 3).
            allRow.alignIcon = slotTabId >= 0
            items.push(allRow)
            items.push({ separator: true })
            items.push({ id: "close-tab", label: qsTr("Close tab"), destructive: true })
        }
        if (sharing) {
            const sharedRows = []
            sharing.addRows(sharedRows, tileContextMenu, "essential:" + slotTabId, slotStackId)
            const at = items.findIndex(m => m.id === (slotIsStack ? "unstack-all" : "remove-essential"))
            items.splice(at + 1, 0, ...sharedRows)
        }
        tileContextMenu.targetTabId = slotTabId
        tileContextMenu.targetStackId = slotStackId
        tileContextMenu.targetIsStack = slotIsStack
        tileContextMenu.targetUrl = rowUrl
        tileContextMenu.targetAnchorTile = anchorTile
        tileContextMenu.menuItems = items
        tileContextMenu.openAt(anchorTile, localX, localY)
    }

    EssentialsModel {
        id: essentialsModel
        objectName: "essentialsModel"
        tabManager: gridRoot.tabManager
    }

    // The model resets on every change of the Essentials, so compare the tabs before and after.
    property var _beforeReset: []
    Connections {
        target: essentialsModel
        function onModelAboutToBeReset() {
            var snap = []
            for (var i = 0; i < tileRepeater.count; ++i) {
                var t = tileRepeater.itemAt(i)
                if (!t || t.isStack || t.tabId < 0)
                    continue
                var at = t.mapToItem(gridRoot, 0, 0)
                snap.push({ tabId: t.tabId, x: at.x, y: at.y, width: t.width, height: t.height,
                            title: t.title, faviconSource: t.activeFavicon, isActive: t.isActive,
                            kind: "tile", fill: t.fillA })
            }
            gridRoot._beforeReset = snap
        }
        function onModelReset() {
            gridRoot._modelRev++
            var before = gridRoot._beforeReset
            gridRoot._beforeReset = []
            var now = {}
            for (var i = 0; i < essentialsModel.count; ++i) {
                var mi = essentialsModel.index(i, 0)
                if (Boolean(essentialsModel.data(mi, EssentialsModel.IsStackRole)))
                    continue
                var tid = Number(essentialsModel.data(mi, EssentialsModel.TabIdRole))
                if (tid >= 0)
                    now[tid] = true
            }
            var had = {}
            for (var b = 0; b < before.length; ++b) {
                had[before[b].tabId] = true
                if (!now[before[b].tabId])
                    gridRoot.tileDeparting(before[b].tabId, before[b])
            }
            for (var key in now) {
                if (!had[key])
                    gridRoot.tileArrived(Number(key))
            }
        }
    }

    Repeater {
        id: tileRepeater
        model: essentialsModel

        delegate: EssentialTile {
            id: tileDelegate
            sharing: gridRoot.sharing
            onDetailHover: over => gridRoot.sharingHover(tileDelegate, over)
            objectName: "essentialTile_" + index

            required property int index
            required slotId
            required isStack
            required stackId
            required stackName
            required tabId
            required title
            required url
            required memberCount
            required favicons
            required activeFavicon
            required isActive
            required hasLoadedMember
            required fillA
            required fillB
            required ringA
            required ringB
            required ringTL
            required ringTR
            required ringBR
            required ringBL

            filterMatch: gridRoot.tabFilter.length > 0
                && (title + " " + stackName + " " + url).toLowerCase().includes(gridRoot.tabFilter.toLowerCase())
            slotIndex: index
            heldClick: gridPress
            travelHiddenTabId: gridRoot.travelHiddenTabId
            travelReveal: gridRoot.travelReveal
            width: gridRoot.tileW
            height: gridRoot.tileH
            readonly property int cell: TileReflow.cellOf(index, gridRoot.dragSourceIndex, gridRoot.dropSlotIndex)
            x: gridRoot.cellX(cell)
            y: gridRoot.cellY(cell)

            stackOpen: isStack && stackId.length > 0 && gridRoot.openStackId === stackId
            dropTargetActive: gridRoot.dropTargetSlotIndex === index
            isBeingDragged: gridRoot.dragSourceIndex === index
            // Lifted out: its place is the ghost slot now.
            liftedOut: isBeingDragged && gridRoot.dropSlotIndex >= 0
            pointerOverPopover: stackOpen && gridRoot.pointerOverPopover

            // Tiles reflow around the slot on the gap's timing, like rows around the list's slot.
            Behavior on x {
                enabled: Motion.scale > 0.0 && !gridRoot._settling
                NumberAnimation {
                    duration: Motion.gapSlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.outCubicCurve
                }
            }
            Behavior on y {
                enabled: Motion.scale > 0.0 && !gridRoot._settling
                NumberAnimation {
                    duration: Motion.gapSlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.outCubicCurve
                }
            }

            onActivateRequested: function(tid, sid, stacked) {
                gridRoot.openTile(tid, stacked ? sid : "")
            }

            onOpenStackRequested: function(sid, anchor) {
                gridRoot.tileInteracted("stack", sid)
                gridRoot.openStackPopoverRequested(sid, anchor)
            }

            onCloseStackRequested: gridRoot.closeStackPopoverRequested()

            onContextMenuRequested: function(lx, ly, anchor) {
                gridRoot.openTileContextMenu(tileDelegate.tabId, tileDelegate.stackId, tileDelegate.isStack, lx, ly, anchor)
            }

            onDragStarted: function(src, gx, gy) {
                gridRoot.essentialDragStarted(
                    tileDelegate.index,
                    tileDelegate.tabId,
                    tileDelegate.stackId,
                    tileDelegate.isStack,
                    tileDelegate.isStack ? tileDelegate.stackName : tileDelegate.title,
                    tileDelegate.activeFavicon,
                    gx,
                    gy)
            }
            onDragMoved: function(gx, gy) {
                gridRoot.essentialDragMoved(gx, gy)
            }
            onDragEnded: function(gx, gy) {
                gridRoot.essentialDragEnded(gx, gy)
            }
        }
    }

    // The ghost slot: the tile's size and corners, under the tiles.
    DropSlot {
        id: dropSlot
        objectName: "essentialDropSlot"
        z: -1
        shown: gridRoot.dropSlotIndex >= 0
        dimmed: gridRoot.dropTargetSlotIndex >= 0
        readonly property int cell: Math.max(0, gridRoot.dropSlotIndex)
        slotX: gridRoot.cellX(cell)
        slotY: gridRoot.cellY(cell)
        width: gridRoot.tileW
        height: gridRoot.tileH
        radius: Theme.radiusControl
    }

    PopoverCard {
        id: tileContextMenu
        sidebarMenu: true
        objectName: "essentialTileContextMenu"
        property int targetTabId: -1
        property string targetStackId: ""
        property bool targetIsStack: false
        property string targetUrl: ""
        property Item targetAnchorTile: null

        onMenuItemTriggered: function(actionId) {
            if (!gridRoot.tabManager)
                return
            if (gridRoot.sharing && gridRoot.sharing.handle(actionId, tileContextMenu, targetAnchorTile))
                return
            if (SleepMenu.handle(actionId, gridRoot.tabManager, TabLifecycleManager))
                return
            if (actionId === "open-stack" && targetStackId.length > 0) {
                gridRoot.openStackPopoverRequested(targetStackId, targetAnchorTile)
            } else if (actionId === "rename-stack" && targetStackId.length > 0) {
                gridRoot.renameStackPopoverRequested(targetStackId, targetAnchorTile)
            } else if (actionId === "unstack-all" && targetStackId.length > 0) {
                if (gridRoot.openStackId === targetStackId)
                    gridRoot.closeStackPopoverRequested()
                gridRoot.tabManager.unstackAll(targetStackId)
            } else if (actionId === "close-stack" && targetStackId.length > 0) {
                if (gridRoot.openStackId === targetStackId)
                    gridRoot.closeStackPopoverRequested()
                gridRoot.tabManager.requestCloseStack(targetStackId)
            } else if (actionId === "open-in-peek" && targetTabId >= 0) {
                if (!gridRoot.tabManager.requestMoveTabToMiniRavel(targetTabId)) {
                    var openUrl = targetUrl.length > 0 ? targetUrl : gridRoot.urlForEssentialTab(targetTabId)
                    gridRoot.tabManager.openInPeekFromSource(openUrl, openUrl.length === 0, targetTabId)
                }
            } else if (actionId === "remove-essential" && targetTabId >= 0) {
                gridRoot.tabManager.setTabEssential(targetTabId, false)
            } else if (actionId.indexOf("move-space:") === 0 && targetTabId >= 0) {
                gridRoot.moveSpaceRequested(
                    "tab",
                    String(targetTabId),
                    actionId.slice("move-space:".length),
                    targetAnchorTile,
                    { section: "today" })
            } else if (actionId === "close-tab" && targetTabId >= 0) {
                gridRoot.tabManager.requestCloseTab(targetTabId)
            }
        }
    }
}
