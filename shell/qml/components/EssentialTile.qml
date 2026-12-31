import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Essential tile supporting plain Essentials and 3-state Stacked Essentials (S1/S2/S3, §2.5 & §3.1–§3.4).
Item {
    id: tile
    property bool filterMatch: false

    property int slotIndex: 0
    property string slotId: ""
    property bool isStack: false
    property string stackId: ""
    property var sharing: null
    readonly property var shareInfo: sharing ? sharing.essential(tabId, stackId) : null
    readonly property string detailKey: sharing && shareInfo && (shareInfo.shared || sharing.hasReply(shareInfo))
        ? shareInfo.target : ""
    readonly property string tileLineKey: "essentials"
    signal detailHover(bool over)
    Accessible.role: Accessible.Button
    Accessible.name: title
    Accessible.description: sharing && shareInfo ? sharing.description(shareInfo) : ""

    property string stackName: "Stack"
    property int tabId: -1
    property string title: ""
    property string url: ""
    property int memberCount: 1
    property var favicons: []
    property string activeFavicon: ""
    property bool isActive: false
    property bool hasLoadedMember: false
    property color fillA: Theme.withA(Theme.workspaceAccentAnimated, 0.20)
    property color fillB: fillA
    property color ringA: Theme.withA(Theme.workspaceAccentAnimated, 0.90)
    property color ringB: ringA
    property color ringTL: ringA
    property color ringTR: ringB
    property color ringBR: ringB
    property color ringBL: ringA

    // Popover / drag state driven by EssentialsGrid & Sidebar
    property bool stackOpen: false
    property bool dropTargetActive: false
    property bool isBeingDragged: false
    // RAV-53: dragged over its grid, the tile's place is the grid's ghost slot, so it isn't drawn.
    property bool liftedOut: false
    property bool pointerOverPopover: false
    // The grid's record of what is held down (RAV-263).
    property HeldClick heldClick: null

    // RAV-263: sent when the button is let go, never on the press: a press may become a drag, and a
    // dragged tab must not open.
    signal activateRequested(int tabId, string stackId, bool isStack)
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
    opacity: liftedOut ? 0.0 : (isBeingDragged ? 0.35 : 1.0) * travelOpacity

    // RAV-53 item 2: held down with the left button, not dragging.
    readonly property bool pressVisual: tileMouse.pressed && (tileMouse.pressedButtons & Qt.LeftButton) && !tileMouse.dragging

    Component.onDestruction: {
        if (pressVisual && tile.heldClick)
            tile.heldClick.rowGone()
    }

    PressSpring {
        id: tilePressSpring
        target: tile
        pressed: tile.pressVisual
        pressedScale: Motion.pressScaleControl
    }
    // RAV-53: dropped into its grid's slot, the tile lets go from the drag's lift on the release spring.
    function landFromDrag() {
        tilePressSpring.land(Motion.dragLiftScale)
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
        if (detailKey) {
            tile.detailHover(isHovered)
            return
        }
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
        if (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) {
            contextMenuRequested(width / 2, height, tile)
            event.accepted = true
        } else if (event.key === Qt.Key_Right && detailKey) {
            sharing.show(tile, true)
            event.accepted = true
        } else if (tile.isStack && (event.key === Qt.Key_Space || event.key === Qt.Key_Down)) {
            tile.openStackRequested(tile.stackId, tile)
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            tile.activateRequested(tile.tabId, tile.stackId, tile.isStack)
            event.accepted = true
        }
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
        color: visible ? Theme.withA(Theme.workspaceAccent, 0.14) : "transparent"
        border.width: 2
        border.color: visible ? Theme.workspaceAccent : "transparent"
        opacity: tile.dropTargetActive || tile.filterMatch ? 1.0 : 0.0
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
        border.color: visible ? Theme.focusRing : "transparent"
        visible: tile.activeFocus && (tile.focusReason === Qt.TabFocusReason || tile.focusReason === Qt.BacktabFocusReason)
    }

    HoverHandler {
        id: tileHover
    }

    // §3.1 State machine on click, for what was pressed (HeldClick.take):
    // - Plain Essential -> activate tab
    // - S2 with a loaded member -> activate the displayed tab (S1)
    // - Multi-icon stack or S1 (active stack) -> open StackPopover (S3)
    // - S3 (Open) -> close StackPopover
    function click(pressed) {
        if (pressed.stackId.length === 0)
            tile.activateRequested(pressed.tabId, "", false)
        else if (tile.stackId === pressed.stackId && tile.stackOpen)
            tile.closeStackRequested()
        else if (tile.stackId === pressed.stackId && (tile.isActive || !tile.hasLoadedMember))
            tile.openStackRequested(tile.stackId, tile)
        else
            tile.activateRequested(pressed.tabId, pressed.stackId, true)
    }

    MouseArea {
        id: tileMouse
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.PointingHandCursor
        property bool dragging: false

        onPressed: function(mouse) {
            if (mouse.button !== Qt.LeftButton)
                return
            dragging = false
            if (tile.heldClick)
                tile.heldClick.begin(tile, mouse.x, mouse.y, tile.tabId, tile.isStack ? tile.stackId : "")
        }

        onPositionChanged: function(mouse) {
            if (!(mouse.buttons & Qt.LeftButton))
                return
            var at = tile.mapToGlobal(mouse.x, mouse.y)
            if (!dragging && tile.heldClick && tile.heldClick.isDrag(at)) {
                dragging = true
                tile.heldClick.dragging = true
                tile.dragStarted(tile, at.x, at.y)
            } else if (dragging) {
                tile.dragMoved(at.x, at.y)
            }
        }

        onReleased: function(mouse) {
            var at = tile.mapToGlobal(mouse.x, mouse.y)
            if (dragging) {
                dragging = false
                var slipped = tile.heldClick ? tile.heldClick.take(at) : null
                // isBeingDragged is false once Escape ended the drag: then nothing happens here.
                if (tile.isBeingDragged && slipped) {
                    tile.dragEnded(-1, -1)
                    tile.click(slipped)
                    return
                }
                tile.dragEnded(at.x, at.y)
                return
            }
            if (mouse.button === Qt.RightButton) {
                tile.contextMenuRequested(mouse.x, mouse.y, tile)
                return
            }
            if (mouse.button !== Qt.LeftButton)
                return
            // Letting go somewhere else cancels the click (the visual press springs back).
            var target = tile.heldClick ? tile.heldClick.take(at) : null
            if (target)
                tile.click(target)
        }

        onCanceled: {
            if (dragging) {
                dragging = false
                tile.dragEnded(-1, -1)
            } else if (tile.heldClick) {
                tile.heldClick.rowGone()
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

    Loader {
        active: tile.detailKey.length > 0
        anchors.top: parent.top
        anchors.right: parent.right
        width: Theme.favicon
        height: width
        sourceComponent: MouseArea {
            cursorShape: Qt.PointingHandCursor
            onClicked: if (tile.sharing && tile.detailKey) tile.sharing.show(tile, false)
            Rectangle {
                objectName: "sharingEssentialDot"
                anchors.centerIn: parent
                width: Theme.sharingDot
                height: width
                radius: width / 2
                color: tile.sharing && tile.shareInfo && tile.sharing.attention(tile.shareInfo)
                    ? Theme.agentAttention : Theme.sharingViolet
                opacity: tile.shareInfo && tile.shareInfo.paused ? 0.5 : 1
            }
        }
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
