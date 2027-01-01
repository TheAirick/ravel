pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Shared quick-action tile for SiteControlPopover and TabHoverPopover (RAV-40 §3.2).
// Uses a lightweight rounded Rectangle (not TileSurface) to avoid per-tile ShaderEffect overhead.
Item {
    id: tile

    property int radius: Theme.popoutTileRadius
    property string iconName: ""
    property string label: ""
    property string valueText: ""
    property bool active: false
    property color activeColor: Theme.workspaceAccent
    property string tooltipText: ""
    property bool keyboardFocusable: true
    property string actionIdentity: ""
    Accessible.role: Accessible.Button
    Accessible.name: label

    default property alias customIcon: customIconSlot.data

    signal clicked()
    signal wheel(int steps)

    readonly property bool hovered: tileMouse.containsMouse && tile.enabled
    readonly property bool pressed: tileMouse.pressed && tile.enabled
    readonly property bool hasCustomIcon: customIconSlot.children.length > 0
    readonly property bool hasLabel: tile.label.length > 0
    readonly property int glyphSize: tile.hasLabel ? 16 : 18
    readonly property color resolvedGlyphColor: !tile.enabled
        ? Theme.iconDisabled
        : (tile.active ? tile.activeColor : Theme.iconPrimary)

    function pulseConfirm(): void {
        if (Motion.reducedMotion)
            return
        confirmAnim.restart()
    }

    implicitWidth: 62
    implicitHeight: tile.hasLabel ? Theme.hoverTileH : Theme.popoutTileH
    width: implicitWidth
    height: implicitHeight
    opacity: tile.enabled ? 1.0 : 0.38
    activeFocusOnTab: tile.keyboardFocusable && tile.enabled

    Keys.onReturnPressed: function(event) {
        if (!tile.enabled)
            return
        tile.clicked()
        event.accepted = true
    }
    Keys.onEnterPressed: function(event) {
        if (!tile.enabled)
            return
        tile.clicked()
        event.accepted = true
    }
    Keys.onSpacePressed: function(event) {
        if (!tile.enabled)
            return
        tile.clicked()
        event.accepted = true
    }

    // Passive hover handler so tooltips also work when the tile is disabled (e.g. HTTPS-only Autofill).
    HoverHandler {
        id: tileHover
    }

    ToolTip.visible: tileHover.hovered && tile.tooltipText.length > 0
    ToolTip.delay: 450
    ToolTip.text: tile.tooltipText

    // Keyboard focus ring
    Rectangle {
        visible: tile.keyboardFocusable && tile.activeFocus
        anchors.fill: parent
        anchors.margins: -3
        radius: tile.radius + 3
        color: "transparent"
        border.width: 2
        border.color: Theme.focusRing
    }

    Rectangle {
        id: surface
        anchors.fill: parent
        radius: tile.radius
        color: tile.active
            ? Theme.withA(tile.activeColor, tile.hovered ? 0.20 : 0.14)
            : (tile.hovered ? Theme.popoutTileFillHover : Theme.popoutTileFill)
        border.width: Theme.borderWidth
        border.color: tile.active
            ? Theme.withA(tile.activeColor, 0.30)
            : Theme.popoutTileStroke
        scale: tile.pressed ? Motion.pressScaleControl : 1.0

        Behavior on color {
            enabled: !Motion.reducedMotion
            ColorAnimation {
                duration: tile.hovered ? Motion.hoverIn : Motion.hoverOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Behavior on scale {
            enabled: !Motion.reducedMotion
            ScaleAnimator {
                duration: tile.pressed ? Motion.pressDown : Motion.pressUp
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Column {
            anchors.centerIn: parent
            spacing: tile.hasLabel ? 3 : 0

            Item {
                id: glyphHost
                anchors.horizontalCenter: parent.horizontalCenter
                width: tile.valueText.length > 0 ? valueLabel.implicitWidth : tile.glyphSize
                height: tile.valueText.length > 0 ? valueLabel.implicitHeight : tile.glyphSize

                SequentialAnimation {
                    id: confirmAnim
                    ScaleAnimator {
                        target: glyphHost
                        from: 1.0
                        to: 1.12
                        duration: Math.max(1, Math.round(Motion.tileConfirm * 0.45))
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.popCurve
                    }
                    ScaleAnimator {
                        target: glyphHost
                        from: 1.12
                        to: 1.0
                        duration: Math.max(1, Math.round(Motion.tileConfirm * 0.55))
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Item {
                    id: customIconSlot
                    anchors.centerIn: parent
                    width: tile.glyphSize
                    height: tile.glyphSize
                    visible: tile.hasCustomIcon && tile.valueText.length === 0
                }

                Loader {
                    anchors.centerIn: parent
                    active: !tile.hasCustomIcon && tile.valueText.length === 0 && tile.iconName.length > 0
                    sourceComponent: Component {
                        WonderIcon {
                            name: tile.iconName
                            opticalSize: tile.glyphSize
                            color: tile.resolvedGlyphColor
                        }
                    }
                }

                Text {
                    id: valueLabel
                    anchors.centerIn: parent
                    visible: tile.valueText.length > 0
                    text: tile.valueText
                    color: tile.resolvedGlyphColor
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightSemiBold
                    font.features: ({ "tnum": 1 })
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }
            }

            Text {
                visible: tile.hasLabel
                anchors.horizontalCenter: parent.horizontalCenter
                width: Math.max(0, tile.width - 6)
                horizontalAlignment: Text.AlignHCenter
                elide: Text.ElideRight
                text: tile.label
                color: tile.active ? tile.activeColor : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Math.max(9, Theme.fontSmall - 1)
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }
        }
    }

    MouseArea {
        id: tileMouse
        anchors.fill: parent
        hoverEnabled: true
        enabled: tile.enabled
        cursorShape: tile.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        property string pressedFor: ""
        onPressed: pressedFor = tile.actionIdentity
        onCanceled: pressedFor = ""
        onClicked: {
            if (pressedFor === tile.actionIdentity)
                tile.clicked()
        }
        onWheel: function(event) {
            const dy = event.angleDelta.y
            if (dy !== 0) {
                tile.wheel(dy > 0 ? 1 : -1)
                event.accepted = true
            }
        }
    }
}
