import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Essential tile supporting plain Essentials and 3-state Stacked Essentials (S1/S2/S3, §2.5 & §3.1–§3.4).
Item {
    id: tile

    property int slotIndex: 0
    property string slotId: ""
    property bool isStack: false
    property string stackId: ""
    property string stackName: "Stack"
    property int tabId: -1
    property string title: ""
    property string url: ""
    property int memberCount: 1
    property var favicons: []
    property string activeFavicon: ""
    property bool isActive: false
    property bool hasLoadedMember: false
    property string paletteMode: "none"
    property color fillA: Theme.withA(Theme.workspaceAccent, 0.20)
    property color fillB: fillA
    property color ringA: Theme.withA(Theme.workspaceAccent, 0.90)
    property color ringB: ringA
    property color ringTL: ringA
    property color ringTR: ringB
    property color ringBR: ringB
    property color ringBL: ringA
    property bool lightSilhouette: false

    // Popover / drag state driven by EssentialsGrid & Sidebar
    property bool stackOpen: false
    property bool dropTargetActive: false
    property string reorderEdge: "" // "" | "left" | "right"
    property bool isBeingDragged: false
    property bool pointerOverPopover: false

    // focusPage false: opened on the press (RAV-53 item 2); focusPageRequested follows on a
    // release that didn't become a drag, so a hover sidebar stays while the press may still drag.
    signal activateRequested(int tabId, string stackId, bool isStack, bool focusPage)
    signal focusPageRequested()
    signal pressHeldChanged(bool held)
    signal openStackRequested(string stackId, Item anchorTile)
    signal closeStackRequested()
    signal contextMenuRequested(real localX, real localY, Item anchorTile)
    signal dragStarted(Item sourceTile, real globalX, real globalY)
    signal dragMoved(real globalX, real globalY)
    signal dragEnded(real globalX, real globalY)

    // S1: active stack; S2: inactive stack; S3: popover open (§3.1)
    // Loaded stacks keep showing the front/last-active tab's favicon + small stack corner badge even when inactive;
    // only stacks with ALL members unloaded show the multi-icon cluster.
    readonly property string stackVisualState: !isStack ? "plain" : (stackOpen ? "S3" : (isActive ? "S1" : "S2"))
    readonly property bool showSideBySideFavicons: isStack && !hasLoadedMember
    readonly property bool showStackBadge: isStack && hasLoadedMember
    readonly property bool isHovered: tileHover.hovered || badgeMouse.containsMouse

    activeFocusOnTab: true
    // RAV-53 item 8: hidden while a TravelGhost flies to this tile (fades in under Reduced).
    property int travelHiddenTabId: -1
    property real travelReveal: 1.0
    readonly property real travelOpacity: (travelHiddenTabId >= 0 && travelHiddenTabId === tabId) ? travelReveal : 1.0
    opacity: (isBeingDragged ? 0.35 : 1.0) * travelOpacity

    // RAV-53 item 2: held down with the left button, not dragging.
    readonly property bool pressVisual: tileMouse.pressed && (tileMouse.pressedButtons & Qt.LeftButton) && !tileMouse.dragging

    onPressVisualChanged: tile.pressHeldChanged(pressVisual)
    Component.onDestruction: {
        if (pressVisual)
            tile.pressHeldChanged(false)
    }

    PressSpring {
        target: tile
        pressed: tile.pressVisual
        pressedScale: Motion.pressScaleControl
    }

    onDropTargetActiveChanged: {
        if (dropTargetActive && Motion.scale > 0.0)
            dropPopAnim.restart()
    }

    SequentialAnimation {
        id: dropPopAnim
        ScaleAnimator {
            target: tile
            from: 1.0
            to: 1.03
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }
        ScaleAnimator {
            target: tile
            from: 1.03
            to: 1.0
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    // Hover trigger option (§3.1: stack_popover_trigger = "hover" opens after 350ms dwell)
    Timer {
        id: hoverOpenTimer
        interval: 350
        repeat: false
        onTriggered: {
            if (tile.isStack && RavelConfig.stackPopoverTrigger === "hover" && tile.isHovered && !tile.stackOpen)
                tile.openStackRequested(tile.stackId, tile)
        }
    }

    Timer {
        id: hoverCloseTimer
        interval: 250
        repeat: false
        onTriggered: {
            if (tile.isStack && RavelConfig.stackPopoverTrigger === "hover"
                && tile.stackOpen && !tile.isHovered && !tile.pointerOverPopover) {
                tile.closeStackRequested()
            }
        }
    }

    onIsHoveredChanged: {
        if (!tile.isStack || RavelConfig.stackPopoverTrigger !== "hover")
            return
        if (isHovered) {
            hoverCloseTimer.stop()
            if (!stackOpen)
                hoverOpenTimer.restart()
        } else {
            hoverOpenTimer.stop()
            if (stackOpen && !pointerOverPopover)
                hoverCloseTimer.restart()
        }
    }

    onPointerOverPopoverChanged: {
        if (!tile.isStack || RavelConfig.stackPopoverTrigger !== "hover")
            return
        if (pointerOverPopover)
            hoverCloseTimer.stop()
        else if (stackOpen && !isHovered)
            hoverCloseTimer.restart()
    }

    Keys.onPressed: function(event) {
        if (tile.isStack && (event.key === Qt.Key_Space || event.key === Qt.Key_Down)) {
            tile.openStackRequested(tile.stackId, tile)
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            tile.activateRequested(tile.tabId, tile.stackId, tile.isStack, true)
            event.accepted = true
        }
    }

    // Vertical accent insertion indicator when dragging onto outer 25% left/right edge
    Rectangle {
        id: reorderIndicator
        objectName: "essentialReorderIndicator"
        visible: tile.reorderEdge === "left" || tile.reorderEdge === "right"
        x: tile.reorderEdge === "right" ? (parent.width + 2) : -4
        y: 3
        width: 2
        height: Math.max(8, parent.height - 6)
        radius: 1
        color: Theme.workspaceAccent
        z: 10
    }

    // Outer 2px accent drop ring sitting in the 6px gap (§2.5 & §3.6)
    Rectangle {
        id: dropRing
        objectName: "essentialDropRing"
        x: -2
        y: -2
        width: parent.width + 4
        height: parent.height + 4
        radius: Theme.radiusControl + 2
        color: Theme.withA(Theme.workspaceAccent, 0.14)
        border.width: 2
        border.color: Theme.workspaceAccent
        opacity: tile.dropTargetActive ? 1.0 : 0.0
        visible: opacity > 0.001

        Behavior on opacity {
            OpacityAnimator {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    // Translucent frosted jewel-ring SDF surface (idle / hover / active 4-quadrant jewel / S3 open, §2.5, RAV-32)
    TileSurface {
        id: tileSurface
        objectName: "tileSurface"
        anchors.fill: parent
        radius: Theme.radiusControl
        ringWidth: 2.25
        active: tile.isActive
        glowEnabled: RavelConfig.essentialGlow !== "none"
        hovered: tile.isHovered
        pressed: tile.pressVisual
        stackOpen: tile.stackOpen
        fillA: tile.fillA
        fillB: tile.fillB
        ringA: tile.ringA
        ringB: tile.ringB
        ringTL: tile.ringTL
        ringTR: tile.ringTR
        ringBR: tile.ringBR
        ringBL: tile.ringBL
    }

    // Keyboard-only focus ring (§2.12)
    Rectangle {
        anchors.fill: parent
        anchors.margins: 1
        radius: Theme.radiusControl - 1
        color: "transparent"
        border.width: 2
        border.color: Theme.focusRing
        visible: tile.activeFocus && (tile.focusReason === Qt.TabFocusReason || tile.focusReason === Qt.BacktabFocusReason)
    }

    HoverHandler {
        id: tileHover
    }

    MouseArea {
        id: tileMouse
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.PointingHandCursor
        property real pressLocalX: 0
        property real pressLocalY: 0
        property bool dragging: false
        property bool openedOnPress: false

        onPressed: function(mouse) {
            openedOnPress = false
            if (mouse.button !== Qt.LeftButton)
                return
            pressLocalX = mouse.x
            pressLocalY = mouse.y
            dragging = false
            // RAV-53 item 2 (Q3): a plain press opens the Essential now (an inactive stack opens
            // its last-used tab); it stays open if the press becomes a drag. An active or open
            // stack's picker and modifier clicks act on release, as before.
            if (mouse.modifiers !== Qt.NoModifier)
                return
            if (!tile.isStack) {
                openedOnPress = true
                tile.activateRequested(tile.tabId, "", false, false)
            } else if (!tile.stackOpen && !tile.isActive) {
                openedOnPress = true
                tile.activateRequested(tile.tabId, tile.stackId, true, false)
            }
        }

        onPositionChanged: function(mouse) {
            if (!(mouse.buttons & Qt.LeftButton))
                return
            var dist = Math.hypot(mouse.x - pressLocalX, mouse.y - pressLocalY)
            if (!dragging && dist >= Qt.styleHints.startDragDistance) {
                dragging = true
                var gStart = tile.mapToGlobal(mouse.x, mouse.y)
                tile.dragStarted(tile, gStart.x, gStart.y)
            } else if (dragging) {
                var gMove = tile.mapToGlobal(mouse.x, mouse.y)
                tile.dragMoved(gMove.x, gMove.y)
            }
        }

        onReleased: function(mouse) {
            if (dragging) {
                dragging = false
                openedOnPress = false
                var gEnd = tile.mapToGlobal(mouse.x, mouse.y)
                tile.dragEnded(gEnd.x, gEnd.y)
                return
            }
            if (mouse.button === Qt.RightButton) {
                tile.contextMenuRequested(mouse.x, mouse.y, tile)
                return
            }
            if (mouse.button !== Qt.LeftButton)
                return
            if (openedOnPress) {
                openedOnPress = false
                tile.focusPageRequested()
                return
            }
            // Releasing outside the tile cancels the click (the visual press springs back).
            if (mouse.x < 0 || mouse.y < 0 || mouse.x > width || mouse.y > height)
                return

            // §3.1 State machine on click:
            // - Plain Essential -> activate tab
            // - S2 (Inactive stack) -> activate MRU (S1)
            // - S1 (Active stack) -> open StackPopover (S3)
            // - S3 (Open) -> close StackPopover
            if (!tile.isStack) {
                tile.activateRequested(tile.tabId, "", false, true)
            } else if (tile.stackOpen) {
                tile.closeStackRequested()
            } else if (tile.isActive) {
                tile.openStackRequested(tile.stackId, tile)
            } else {
                tile.activateRequested(tile.tabId, tile.stackId, true, true)
            }
        }

        onCanceled: {
            openedOnPress = false
            if (dragging) {
                dragging = false
                tile.dragEnded(-1, -1)
            }
        }
    }

    // Helper: centered single 16px favicon (plain Essential or S1 active stack, §2.5 & §3.2)
    TileFavicon {
        id: singleFaviconHost
        visible: !tile.showSideBySideFavicons
        anchors.centerIn: parent
        faviconSource: tile.activeFavicon
        title: tile.title
        url: tile.url
        isActive: tile.isActive
        isLoading: false
        monogramFromHost: false
    }

    // S2 / S3 side-by-side favicon row (§3.3)
    TileStackFavicons {
        id: stackFaviconRow
        visible: tile.showSideBySideFavicons
        anchors.fill: parent
        favicons: tile.favicons
        memberCount: tile.memberCount
        divider: false
    }

    // S1 Stack Badge: 11x9 folder-outline glyph anchored 6px right / 5px bottom, 20x20 hit zone (§3.2)
    Item {
        id: stackBadgeZone
        objectName: "essentialStackBadge"
        visible: tile.showStackBadge
        width: 20
        height: 20
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        z: 5

        MicroFolderGlyph {
            anchors.right: parent.right
            anchors.rightMargin: 6
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 5
            color: badgeMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
        }

        MouseArea {
            id: badgeMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: tile.openStackRequested(tile.stackId, tile)
        }
    }
}
