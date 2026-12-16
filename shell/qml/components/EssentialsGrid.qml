import QtQuick
import Ravel.Shell
import "SleepMenu.js" as SleepMenu

// 3-column global Essentials tile grid (§2.5, §3.1–§3.4, §3.6).
// Zero height when empty so clean initial sidebar stays unchanged.
Item {
    id: gridRoot

    property var tabManager: null
    property string openStackId: ""
    property bool pointerOverPopover: false
    property int draggingSlotIndex: -1
    property int dropTargetSlotIndex: -1
    property int reorderTargetSlotIndex: -1
    property string reorderTargetZone: "" // "" | "left" | "right"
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

    readonly property int count: essentialsModel.count
    readonly property int columns: 3
    readonly property int rows: count > 0 ? Math.ceil(count / columns) : 0
    readonly property int tileGap: Theme.tileGap
    readonly property int tileH: Theme.tileH
    readonly property int tileW: Math.max(24, Math.floor((width - (columns - 1) * tileGap) / columns))
    readonly property bool hasOpenMenu: tileContextMenu.visible

    signal openStackPopoverRequested(string stackId, Item anchorTile)
    signal closeStackPopoverRequested()
    signal focusWebViewRequested()
    // Tiles held down right now (RAV-53): the hover sidebar isn't dismissed under a press.
    property int _pressesHeld: 0
    readonly property bool pressHeld: _pressesHeld > 0
    signal essentialDragStarted(int slotIndex, int tabId, string stackId, bool isStack, string title, string faviconSource, real globalX, real globalY)
    signal essentialDragMoved(real globalX, real globalY)
    signal essentialDragEnded(real globalX, real globalY)
    signal moveSpaceRequested(string kind, string id, string workspaceId, Item anchorItem, var options)

    visible: count > 0
    implicitHeight: count > 0 ? (rows * tileH + Math.max(0, rows - 1) * tileGap) : 0

    function tileAt(idx) {
        return tileRepeater.itemAt(idx)
    }

    // Locate slot index and horizontal zone ("left" | "center" | "right" | "empty") for a point in grid coordinates.
    function hitTestLocal(localX, localY) {
        if (count <= 0 || localX < 0 || localY < 0 || localX > width || localY > height)
            return { inGrid: false, slotIndex: -1, zone: "none", tabId: -1, stackId: "", isStack: false }

        var col = Math.floor(localX / (tileW + tileGap))
        var row = Math.floor(localY / (tileH + tileGap))
        if (col < 0 || col >= columns || row < 0 || row >= rows)
            return { inGrid: true, slotIndex: -1, zone: "empty", tabId: -1, stackId: "", isStack: false }

        var idx = row * columns + col
        if (idx < 0 || idx >= count)
            return { inGrid: true, slotIndex: -1, zone: "empty", tabId: -1, stackId: "", isStack: false }

        var cellX = col * (tileW + tileGap)
        var relX = (localX - cellX) / Math.max(1, tileW)
        var zone = "center"
        if (relX < 0.25)
            zone = "left"
        else if (relX > 0.75)
            zone = "right"

        var modelIdx = essentialsModel.index(idx, 0)
        return {
            inGrid: true,
            slotIndex: idx,
            zone: zone,
            tabId: Number(essentialsModel.data(modelIdx, EssentialsModel.TabIdRole)),
            stackId: String(essentialsModel.data(modelIdx, EssentialsModel.StackIdRole) || ""),
            isStack: Boolean(essentialsModel.data(modelIdx, EssentialsModel.IsStackRole))
        }
    }

    function openTileContextMenu(slotTabId, slotStackId, slotIsStack, localX, localY, anchorTile) {
        var items = []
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
            items.push({ id: "remove-essential", label: qsTr("Remove from Essentials") })
            if (gridRoot.tabManager && slotTabId >= 0) {
                var dests = gridRoot.tabManager.moveDestinationsFor("tab", String(slotTabId))
                if (dests && dests.length > 0) {
                    var sub = []
                    for (var i = 0; i < dests.length; ++i) {
                        var d = dests[i]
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
        tileContextMenu.targetTabId = slotTabId
        tileContextMenu.targetStackId = slotStackId
        tileContextMenu.targetIsStack = slotIsStack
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
            required paletteMode
            required fillA
            required fillB
            required ringA
            required ringB
            required ringTL
            required ringTR
            required ringBR
            required ringBL
            required lightSilhouette

            slotIndex: index
            travelHiddenTabId: gridRoot.travelHiddenTabId
            travelReveal: gridRoot.travelReveal
            width: gridRoot.tileW
            height: gridRoot.tileH
            x: Math.round((index % gridRoot.columns) * (gridRoot.tileW + gridRoot.tileGap))
            y: Math.round(Math.floor(index / gridRoot.columns) * (gridRoot.tileH + gridRoot.tileGap))

            stackOpen: isStack && stackId.length > 0 && gridRoot.openStackId === stackId
            dropTargetActive: gridRoot.dropTargetSlotIndex === index
            reorderEdge: gridRoot.reorderTargetSlotIndex === index ? gridRoot.reorderTargetZone : ""
            isBeingDragged: gridRoot.draggingSlotIndex === index
            pointerOverPopover: stackOpen && gridRoot.pointerOverPopover

            Behavior on x {
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
            Behavior on y {
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            onActivateRequested: function(tid, sid, stacked, focusPage) {
                if (!gridRoot.tabManager)
                    return
                if (stacked && sid.length > 0)
                    gridRoot.tabManager.activateStack(sid)
                else
                    gridRoot.tabManager.activateTab(tid)
                // Opened on the press: the page is focused on the release (focusPageRequested).
                if (focusPage)
                    gridRoot.focusWebViewRequested()
            }
            onFocusPageRequested: gridRoot.focusWebViewRequested()
            onPressHeldChanged: function(held) {
                gridRoot._pressesHeld = Math.max(0, gridRoot._pressesHeld + (held ? 1 : -1))
            }

            onOpenStackRequested: function(sid, anchor) {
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

    PopoverCard {
        id: tileContextMenu
        objectName: "essentialTileContextMenu"
        property int targetTabId: -1
        property string targetStackId: ""
        property bool targetIsStack: false
        property Item targetAnchorTile: null

        onMenuItemTriggered: function(actionId) {
            if (!gridRoot.tabManager)
                return
            if (SleepMenu.handle(actionId, gridRoot.tabManager, TabLifecycleManager))
                return
            if (actionId === "open-stack" && targetStackId.length > 0) {
                gridRoot.openStackPopoverRequested(targetStackId, targetAnchorTile)
            } else if (actionId === "rename-stack" && targetStackId.length > 0) {
                gridRoot.openStackPopoverRequested(targetStackId, targetAnchorTile)
            } else if (actionId === "unstack-all" && targetStackId.length > 0) {
                if (gridRoot.openStackId === targetStackId)
                    gridRoot.closeStackPopoverRequested()
                gridRoot.tabManager.unstackAll(targetStackId)
            } else if (actionId === "close-stack" && targetStackId.length > 0) {
                if (gridRoot.openStackId === targetStackId)
                    gridRoot.closeStackPopoverRequested()
                gridRoot.tabManager.closeStack(targetStackId)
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
                gridRoot.tabManager.closeTab(targetTabId)
            }
        }
    }
}
