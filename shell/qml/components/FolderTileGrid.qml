import QtQuick
import Ravel.Shell

// Sidebar folder Tile Grid row delegate (RAV-43 §2.1–§2.2, §3.2, §4.3–§4.5, §5.1–§5.5).
// Uses a folder-scoped SidebarListModel and absolute-positioned Repeater of FolderTile items
// so height, columns, and tile coordinates are strictly acyclic with zero binding loops.
Item {
    id: grid

    property var tabManager: null
    property string workspaceId: ""
    property int gridRowIndex: -1
    property string rowKey: ""
    property string groupId: ""
    property string folderName: ""
    property int depth: 1
    property bool isPinned: false
    property bool isPeek: false
    property color groupColor: "transparent"
    property string viewMode: "grid"
    property int tileCount: 0

    // Morph / drag / hover state driven by SidebarList
    property real morphFromHeight: 0
    property real dragDisplacementY: 0.0
    property bool suppressHoverHighlight: false
    property int draggingTabId: -1
    property string draggingStackId: ""
    property string draggingSplitGroupId: ""
    property string dropTargetRowKey: ""
    property string splitDropTargetRowKey: ""
    property bool splitDropInsertLeft: false
    property string gridReorderRowKey: ""
    property string gridReorderEdge: ""
    property string openStackId: ""
    // RAV-53 item 2: tiles open their tab on the press (off in the Space organizer).
    property bool openOnPress: true

    // focusPage false: opened on the press; tileFocusPageRequested follows on the release.
    signal activateTabRequested(int tabId, bool focusPage)
    signal activateStackRequested(string stackId, bool focusPage)
    signal tileFocusPageRequested()
    signal tilePressHeldChanged(bool held)
    signal openStackPopoverRequested(string stackId, string stackName, Item anchorTile)
    signal closeStackPopoverRequested()
    signal closeTabRequested(int tabId)
    signal unloadTabRequested(int tabId)
    signal closeStackRequested(string stackId)
    signal toggleMuteRequested(int tabId)
    signal tileContextMenuRequested(var info, real localX, real localY, Item anchorTile)
    signal splitContextMenuRequested(string splitGroupId, int paneTabId, int paneIndex, real localX, real localY, Item anchorTile)
    signal tileDragStarted(int tabId, bool isPinned, bool isStack, string stackId, string title, string faviconSource, real globalX, real globalY)
    signal splitTileDragStarted(string splitGroupId, int leadTabId, bool isPinned, string title, string faviconSource, real globalX, real globalY)
    signal tileDragMoved(real globalX, real globalY)
    signal tileDragEnded(real globalX, real globalY)
    signal tileHoverStateChanged(Item tileItem, bool isNowHovered)
    signal tilePressedForHoverCard()
    signal layoutChanged()

    // Pure geometry derived ONLY from width, depth, isPeek, tilesModel.count, and Theme tokens (§3.2 & §5.5)
    readonly property int gridX: Math.round(14 + Math.max(0, depth - 1) * Theme.indentStep)
    readonly property int gridW: Math.max(0, width - gridX - 6)
    readonly property int gap: Theme.tileGap
    readonly property int cols: Math.floor((gridW - 2 * gap) / 3) >= Theme.folderTileMinW ? 3 : 2
    readonly property int tileW: Math.max(24, Math.floor((gridW - (cols - 1) * gap) / cols))
    readonly property int tileH: isPeek ? Theme.folderPeekTileH : Theme.folderTileH
    readonly property int count: tilesModel.count
    readonly property int lines: count > 0 ? Math.ceil(count / cols) : 0
    readonly property int targetHeight: lines > 0
        ? (2 * Theme.folderGridPadY + lines * tileH + Math.max(0, lines - 1) * gap)
        : 0

    property real _displayHeight: targetHeight
    property bool _morphing: false
    property bool _ready: false
    property bool _startedWithMorph: false
    // RAV-53 items 5 and 6 (see TabRow): list motion, travel hiding, and delegate reuse.
    property int travelHiddenTabId: -1
    property real travelReveal: 1.0
    property real listFade: 1.0
    property real listShiftX: 0.0
    property real listShiftY: 0.0
    property bool pooled: false

    opacity: listFade

    height: _displayHeight

    Behavior on height {
        enabled: Motion.scale > 0.0 && !grid._morphing && grid._ready
        NumberAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    onHeightChanged: grid.layoutChanged()

    transform: [
        Translate {
            y: grid.dragDisplacementY
            Behavior on y {
                enabled: Motion.scale > 0.0 && !grid.pooled
                NumberAnimation {
                    duration: Motion.gapSlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.outCubicCurve
                }
            }
        },
        Translate {
            x: grid.listShiftX
            y: grid.listShiftY
        }
    ]

    // RAV-53 step 0: reused delegates (see TabRow). Pooled, the grid isn't "ready", so the tiles of
    // the folder it comes back for are made without their entrance and its height snaps.
    ListView.onPooled: {
        grid.pooled = true
        grid._ready = false
        morphAnim.stop()
        grid.stopListMotion()
    }
    ListView.onReused: {
        grid.stopListMotion()
        grid._startDisplay()
        grid.pooled = false
    }

    function stopListMotion() {
        grid.listFade = 1.0
        grid.listShiftX = 0.0
        grid.listShiftY = 0.0
    }

    NumberAnimation {
        id: morphAnim
        target: grid
        property: "_displayHeight"
        duration: Motion.folderGridMorph
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
        onFinished: {
            grid._morphing = false
            grid._startedWithMorph = false
            grid._displayHeight = Qt.binding(function() { return grid.targetHeight })
        }
        onStopped: {
            grid._morphing = false
            grid._startedWithMorph = false
            grid._displayHeight = Qt.binding(function() { return grid.targetHeight })
        }
    }

    Component.onCompleted: grid._startDisplay()

    function _startDisplay() {
        if (Motion.scale > 0.0 && morphFromHeight > 0 && Math.abs(morphFromHeight - targetHeight) > 0.5) {
            _startedWithMorph = true
            _morphing = true
            _displayHeight = morphFromHeight
            morphAnim.from = morphFromHeight
            morphAnim.to = targetHeight
            morphAnim.restart()
        } else {
            _displayHeight = Qt.binding(function() { return grid.targetHeight })
        }
        _ready = true
    }

    function tileAt(slotIdx) {
        return (slotIdx >= 0 && slotIdx < tileRepeater.count) ? tileRepeater.itemAt(slotIdx) : null
    }

    function firstTabId() {
        if (tilesModel.count <= 0)
            return -1
        return Number(tilesModel.data(tilesModel.index(0, 0), SidebarListModel.TabIdRole))
    }

    function tileInfoAt(slotIdx) {
        if (slotIdx < 0 || slotIdx >= tilesModel.count)
            return null
        var mi = tilesModel.index(slotIdx, 0)
        var sPanes = tilesModel.data(mi, SidebarListModel.SplitPanesRole)
        return {
            slotIndex: slotIdx,
            kind: String(tilesModel.data(mi, SidebarListModel.KindRole) || ""),
            rowKey: String(tilesModel.data(mi, SidebarListModel.RowKeyRole) || ""),
            tabId: Number(tilesModel.data(mi, SidebarListModel.TabIdRole)),
            isPinned: Boolean(tilesModel.data(mi, SidebarListModel.IsPinnedRole)),
            isStack: Boolean(tilesModel.data(mi, SidebarListModel.IsStackRole)),
            stackId: String(tilesModel.data(mi, SidebarListModel.StackIdRole) || ""),
            splitGroupId: String(tilesModel.data(mi, SidebarListModel.SplitGroupIdRole) || ""),
            splitPaneCount: (sPanes && sPanes.length !== undefined) ? Number(sPanes.length) : 0
        }
    }

    function tileItemForTab(targetTabId) {
        if (targetTabId < 0)
            return null
        for (var i = 0; i < tileRepeater.count; ++i) {
            var item = tileRepeater.itemAt(i)
            if (!item)
                continue
            if (item.tabId === targetTabId)
                return item
            if (item.isSplit && item.splitPanes) {
                for (var p = 0; p < item.splitPanes.length; ++p) {
                    if (Number(item.splitPanes[p].tabId) === targetTabId)
                        return item
                }
            }
        }
        return null
    }

    // Tile-level hit-test in FolderTileGrid local coordinates using EssentialsGrid's 25/50/25 zone split (§4.5).
    function hitTestTile(localX, localY) {
        var emptyResult = {
            slotIndex: -1,
            zone: "empty",
            tabId: -1,
            rowKey: "",
            kind: "tileGrid",
            isPinned: grid.isPinned,
            isStack: false,
            stackId: "",
            splitGroupId: "",
            splitPaneCount: 0,
            relX: 0.5,
            relY: 0.5
        }
        if (tilesModel.count <= 0)
            return emptyResult

        var gx = localX - gridX
        var gy = localY - Theme.folderGridPadY
        if (gx < 0 || gy < 0 || gx > gridW)
            return emptyResult

        var col = Math.floor(gx / (tileW + gap))
        var line = Math.floor(gy / (tileH + gap))
        if (col < 0 || col >= cols || line < 0 || line >= lines)
            return emptyResult

        var idx = line * cols + col
        if (idx < 0 || idx >= tilesModel.count)
            return emptyResult

        var cellX = col * (tileW + gap)
        var cellY = line * (tileH + gap)
        var relX = Math.max(0.0, Math.min(1.0, (gx - cellX) / Math.max(1, tileW)))
        var relY = Math.max(0.0, Math.min(1.0, (gy - cellY) / Math.max(1, tileH)))
        var zone = "center"
        if (relX < 0.25)
            zone = "left"
        else if (relX > 0.75)
            zone = "right"

        var info = tileInfoAt(idx)
        if (!info)
            return emptyResult
        return {
            slotIndex: idx,
            zone: zone,
            tabId: info.tabId,
            rowKey: info.rowKey,
            kind: info.kind,
            isPinned: info.isPinned,
            isStack: info.isStack,
            stackId: info.stackId,
            splitGroupId: info.splitGroupId,
            splitPaneCount: info.splitPaneCount,
            relX: relX,
            relY: relY
        }
    }

    SidebarListModel {
        id: tilesModel
        objectName: "folderTilesModel_" + grid.groupId
        tabManager: grid.tabManager
        workspaceId: grid.workspaceId
        scopeGroupId: grid.groupId
        scopePeekOnly: grid.isPeek
    }

    Repeater {
        id: tileRepeater
        model: tilesModel

        delegate: FolderTile {
            id: tileDelegate
            objectName: "folderTile_" + tabId
            travelHiddenTabId: grid.travelHiddenTabId
            travelReveal: grid.travelReveal
            pooled: grid.pooled

            required property int index
            required kind
            required rowKey
            required tabId
            required groupId
            required title
            required url
            required faviconSource
            required isActive
            required isLoaded
            required isLoading
            required lifecycleState
            required agentActive
            required agentPaused
            required agentTakenOver
            required isAudible
            required isMuted
            required isInPip
            required isPinned
            required isPeek
            required recentlySpawned
            required isStack
            required stackId
            required stackName
            required stackCount
            required stackFavicons
            required splitGroupId
            required splitPanes
            required archiveSoonFraction
            required archiveMinutesRemaining

            slotIndex: index
            openOnPress: grid.openOnPress
            folderName: grid.folderName
            groupColor: grid.groupColor
            tileLineKey: grid.groupId + ":" + Math.floor(index / Math.max(1, grid.cols))
            width: grid.tileW
            height: grid.tileH
            x: Math.round(grid.gridX + (index % grid.cols) * (grid.tileW + grid.gap))
            y: Math.round(Theme.folderGridPadY + Math.floor(index / grid.cols) * (grid.tileH + grid.gap))

            animateEntrance: grid._startedWithMorph || grid._ready
            entranceDelayMs: grid._startedWithMorph
                ? Math.min(index * Motion.folderTileStagger, Motion.folderTileStaggerMax)
                : 0

            stackOpen: isStack && stackId.length > 0 && grid.openStackId === stackId
            dropTargetActive: grid.dropTargetRowKey.length > 0 && grid.dropTargetRowKey === rowKey
            splitDropTargetActive: grid.splitDropTargetRowKey.length > 0 && grid.splitDropTargetRowKey === rowKey
            splitDropInsertLeft: grid.splitDropInsertLeft
            reorderEdge: (grid.gridReorderRowKey.length > 0 && grid.gridReorderRowKey === rowKey)
                ? grid.gridReorderEdge
                : ""
            suppressHoverHighlight: grid.suppressHoverHighlight
            isBeingDragged: kind === "split"
                ? (grid.draggingSplitGroupId.length > 0 && grid.draggingSplitGroupId === splitGroupId)
                : (isStack
                    ? (grid.draggingStackId.length > 0 && grid.draggingStackId === stackId)
                    : (grid.draggingTabId >= 0 && grid.draggingTabId === tabId))

            Behavior on x {
                enabled: Motion.scale > 0.0 && grid._ready
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
            Behavior on y {
                enabled: Motion.scale > 0.0 && grid._ready
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            onHoverStateChanged: function(isNowHovered) {
                grid.tileHoverStateChanged(tileDelegate, isNowHovered)
            }
            onPressedForHoverCard: grid.tilePressedForHoverCard()
            onActivateRequested: function(id, focusPage) { grid.activateTabRequested(id, focusPage) }
            onActivateStackRequested: function(sid, focusPage) { grid.activateStackRequested(sid, focusPage) }
            onFocusPageRequested: grid.tileFocusPageRequested()
            onPressHeldChanged: function(held) { grid.tilePressHeldChanged(held) }
            onOpenStackRequested: function(sid, sname, anchor) { grid.openStackPopoverRequested(sid, sname, anchor) }
            onCloseStackRequested: grid.closeStackPopoverRequested()
            onCloseTabRequested: function(id) { grid.closeTabRequested(id) }
            onUnloadTabRequested: function(id) { grid.unloadTabRequested(id) }
            onCloseAllStackRequested: function(sid) { grid.closeStackRequested(sid) }
            onToggleMuteRequested: function(id) { grid.toggleMuteRequested(id) }
            onContextMenuRequested: function(lx, ly, anchor) {
                grid.tileContextMenuRequested({
                    tabId: tileDelegate.tabId,
                    isStack: tileDelegate.isStack,
                    stackId: tileDelegate.stackId,
                    isPinned: tileDelegate.isPinned,
                    isMuted: tileDelegate.isMuted,
                    isLoaded: tileDelegate.isLoaded,
                    isActive: tileDelegate.isActive,
                    agentTakenOver: tileDelegate.agentTakenOver,
                    lifecycleState: tileDelegate.lifecycleState,
                    groupId: tileDelegate.groupId,
                    url: tileDelegate.url
                }, lx, ly, anchor)
            }
            onSplitContextMenuRequested: function(sgId, paneId, paneIdx, lx, ly, anchor) {
                grid.splitContextMenuRequested(sgId, paneId, paneIdx, lx, ly, anchor)
            }
            onDragStarted: function(id, pinned, stacked, sid, ttl, fav, gx, gy) {
                grid.tileDragStarted(id, pinned, stacked, sid, ttl, fav, gx, gy)
            }
            onSplitDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                grid.splitTileDragStarted(sgId, leadId, pinned, ttl, fav, gx, gy)
            }
            onDragMoved: function(gx, gy) { grid.tileDragMoved(gx, gy) }
            onDragEnded: function(gx, gy) { grid.tileDragEnded(gx, gy) }
        }
    }
}
