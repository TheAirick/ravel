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
    opacity: isBeingDragged ? 0.35 : 1.0
    scale: tileMouse.pressed ? Motion.pressScaleControl : 1.0

    Behavior on scale {
        ScaleAnimator {
            duration: tileMouse.pressed ? Motion.pressDown : Motion.pressUp
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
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
            tile.activateRequested(tile.tabId, tile.stackId, tile.isStack)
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
        pressed: tileMouse.pressed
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

        onPressed: function(mouse) {
            if (mouse.button !== Qt.LeftButton)
                return
            pressLocalX = mouse.x
            pressLocalY = mouse.y
            dragging = false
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

            // §3.1 State machine on click:
            // - Plain Essential -> activate tab
            // - S2 (Inactive stack) -> activate MRU (S1)
            // - S1 (Active stack) -> open StackPopover (S3)
            // - S3 (Open) -> close StackPopover
            if (!tile.isStack) {
                tile.activateRequested(tile.tabId, "", false)
            } else if (tile.stackOpen) {
                tile.closeStackRequested()
            } else if (tile.isActive) {
                tile.openStackRequested(tile.stackId, tile)
            } else {
                tile.activateRequested(tile.tabId, tile.stackId, true)
            }
        }

        onCanceled: {
            if (dragging) {
                dragging = false
                tile.dragEnded(-1, -1)
            }
        }
    }

    // Helper: centered single 16px favicon (plain Essential or S1 active stack, §2.5 & §3.2)
    Item {
        id: singleFaviconHost
        visible: !tile.showSideBySideFavicons
        width: Theme.favicon
        height: Theme.favicon
        anchors.centerIn: parent

        Image {
            id: singleFavImg
            anchors.fill: parent
            source: tile.activeFavicon
            asynchronous: true
            cache: true
            smooth: true
            sourceSize: Qt.size(32, 32)
            fillMode: Image.PreserveAspectFit
            visible: status === Image.Ready
        }

        // Clean initial letter badge only when the tab has no favicon image yet
        Rectangle {
            anchors.fill: parent
            radius: 4
            color: tile.isActive ? Theme.inkA(0.14) : Theme.inkA(0.10)
            visible: singleFavImg.status !== Image.Ready

            Text {
                anchors.centerIn: parent
                text: tile.title.length > 0 ? tile.title.charAt(0).toUpperCase() : "R"
                color: tile.isActive ? Theme.textActive : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }
        }
    }

    // S2 / S3 side-by-side favicon row (§3.3)
    // - 2 members: pitch clamp(tileW * 0.36, 24, 33)
    // - 3 members: pitch clamp(tileW * 0.28, 20, 26)
    // - 4+: 2 favicons + "+N" label (11px / 600, ink α0.60)
    Item {
        id: stackFaviconRow
        visible: tile.showSideBySideFavicons
        anchors.fill: parent

        readonly property int slotCount: tile.memberCount <= 2 ? 2 : 3
        readonly property real pitch: tile.memberCount <= 2
            ? Math.max(24, Math.min(33, tile.width * 0.36))
            : Math.max(20, Math.min(26, tile.width * 0.28))
        readonly property real span: (slotCount - 1) * pitch
        readonly property real startCenterX: (tile.width - span) * 0.5

        Repeater {
            model: stackFaviconRow.slotCount

            delegate: Item {
                id: favSlot
                required property int index
                readonly property bool isOverflowChip: tile.memberCount >= 4 && index === 2
                readonly property string favSrc: (!isOverflowChip && tile.favicons && index < tile.favicons.length)
                    ? String(tile.favicons[index] || "")
                    : ""

                x: Math.round(stackFaviconRow.startCenterX + index * stackFaviconRow.pitch - width * 0.5)
                y: Math.round((tile.height - height) * 0.5)
                width: isOverflowChip ? 20 : Theme.favicon
                height: Theme.favicon

                Image {
                    id: memberFavImg
                    anchors.fill: parent
                    visible: !favSlot.isOverflowChip && status === Image.Ready
                    source: favSlot.favSrc
                    asynchronous: true
                    cache: true
                    smooth: true
                    sourceSize: Qt.size(32, 32)
                    fillMode: Image.PreserveAspectFit
                }

                Rectangle {
                    anchors.fill: parent
                    radius: 4
                    color: Theme.inkA(0.14)
                    visible: !favSlot.isOverflowChip && memberFavImg.status !== Image.Ready

                    Text {
                        anchors.centerIn: parent
                        text: String(favSlot.index + 1)
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }

                Text {
                    visible: favSlot.isOverflowChip
                    anchors.centerIn: parent
                    text: "+" + (tile.memberCount - 2)
                    color: Theme.inkA(0.60)
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }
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

        Shape {
            width: 11
            height: 9
            anchors.right: parent.right
            anchors.rightMargin: 6
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 5

            ShapePath {
                strokeWidth: 1.2
                strokeColor: badgeMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.45)
                fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin
                capStyle: ShapePath.RoundCap
                startX: 1.0; startY: 2.6
                PathLine { x: 1.0; y: 8.0 }
                PathLine { x: 10.0; y: 8.0 }
                PathLine { x: 10.0; y: 3.1 }
                PathLine { x: 5.8; y: 3.1 }
                PathLine { x: 4.7; y: 1.3 }
                PathLine { x: 1.0; y: 1.3 }
                PathLine { x: 1.0; y: 2.6 }
            }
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
