import QtQuick
import Ravel.Shell

// Single-draw-call translucent frosted jewel-ring SDF tile surface (§2.5, RAV-32)
// powered by tile.frag.qsb, with a zero-warning Rectangle fallback under GraphicsInfo.Software.
Item {
    id: surface

    property real radius: Theme.radiusControl
    property real ringWidth: 2.25
    property real haloPad: 5.5
    property bool active: false
    property bool glowEnabled: true
    property bool hovered: false
    property bool pressed: false
    property bool stackOpen: false
    property color fillA: Theme.withA(Theme.workspaceAccentAnimated, 0.20)
    property color fillB: fillA
    property color ringA: Theme.withA(Theme.workspaceAccentAnimated, 0.90)
    property color ringB: ringA
    property color ringTL: ringA
    property color ringTR: ringB
    property color ringBR: ringB
    property color ringBL: ringA

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property color resolvedIdleFill: pressed
        ? Theme.inkA(Theme.dark ? 0.045 : 0.04)
        : (active && !glowEnabled
            ? Theme.tabActiveFill
            : (stackOpen
                ? Theme.inkA(Theme.dark ? 0.12 : 0.09)
                : (hovered
                    ? Theme.inkA(Theme.dark ? 0.105 : 0.08)
                    : Theme.inkA(Theme.dark ? 0.065 : 0.048))))
    readonly property color resolvedIdleStroke: (active && !glowEnabled)
        ? Theme.tabActiveBorder
        : (stackOpen
            ? Theme.strokeStrong
            : (hovered
                ? Theme.inkA(Theme.dark ? 0.15 : 0.14)
                : Theme.inkA(Theme.dark ? 0.09 : 0.095)))
    readonly property color resolvedActiveBaseFill: Theme.dark
        ? Qt.rgba(0.11, 0.11, 0.13, 0.56)
        : Qt.rgba(1.0, 1.0, 1.0, 0.62)

    property real activeMix: (active && glowEnabled) ? 1.0 : 0.0
    Behavior on activeMix {
        NumberAnimation {
            duration: Motion.ms(160)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    // Hardware-accelerated single-draw-call SDF translucent jewel-ring + outer ambient halo shader
    Loader {
        anchors.fill: parent
        anchors.margins: -surface.haloPad
        active: !surface.isSoftwareRenderer
        sourceComponent: ShaderEffect {
            readonly property size itemSize: Qt.size(Math.max(1, width), Math.max(1, height))
            readonly property real radius: surface.radius
            readonly property real ringWidth: surface.ringWidth
            readonly property real haloPad: surface.haloPad
            readonly property real activeMix: surface.activeMix
            readonly property color idleFill: surface.resolvedIdleFill
            readonly property color idleStroke: surface.resolvedIdleStroke
            readonly property color activeBaseFill: surface.resolvedActiveBaseFill
            readonly property color ringTL: surface.ringTL
            readonly property color ringTR: surface.ringTR
            readonly property color ringBR: surface.ringBR
            readonly property color ringBL: surface.ringBL
            fragmentShader: "qrc:/ravel/shaders/tile.frag.qsb"
        }
    }

    // Software renderer fallback (offscreen --smoke-test / --render-check)
    Rectangle {
        anchors.fill: parent
        visible: surface.isSoftwareRenderer
        radius: surface.radius
        color: (surface.active && surface.glowEnabled) ? surface.resolvedActiveBaseFill : surface.resolvedIdleFill
        border.width: (surface.active && surface.glowEnabled) ? Math.max(2, Math.round(surface.ringWidth)) : 1
        border.color: (surface.active && surface.glowEnabled) ? surface.ringTL : surface.resolvedIdleStroke

        Rectangle {
            anchors.fill: parent
            anchors.margins: 2
            visible: surface.active && surface.glowEnabled
            radius: Math.max(0, surface.radius - 2)
            color: Qt.rgba(surface.fillA.r, surface.fillA.g, surface.fillA.b, Math.min(0.24, Math.max(0.18, surface.fillA.a)))
        }
    }
}
