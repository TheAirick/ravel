import QtQuick
import Ravel.Shell

// Single-draw-call rounded-rect SDF tile surface (§2.5) powered by tile.frag.qsb,
// with a clean zero-warning Rectangle fallback under GraphicsInfo.Software (offscreen).
Item {
    id: surface

    property real radius: Theme.radiusControl
    property real ringWidth: 3.0
    property bool active: false
    property bool hovered: false
    property bool pressed: false
    property bool stackOpen: false
    property color fillA: Theme.withA(Theme.workspaceAccent, 0.85)
    property color fillB: fillA
    property color ringA: Theme.workspaceAccent
    property color ringB: ringA

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property color resolvedIdleFill: pressed
        ? Theme.inkA(0.07)
        : (stackOpen ? Theme.fillStrong : (hovered ? Theme.inkA(0.13) : Theme.fillMuted))
    readonly property color resolvedIdleStroke: stackOpen
        ? Theme.strokeStrong
        : (hovered ? Theme.strokeHover : Theme.stroke)

    property real activeMix: active ? 1.0 : 0.0
    Behavior on activeMix {
        NumberAnimation {
            duration: Motion.ms(160)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    // Hardware-accelerated single-draw-call SDF tile shader
    Loader {
        anchors.fill: parent
        active: !surface.isSoftwareRenderer
        sourceComponent: ShaderEffect {
            readonly property size itemSize: Qt.size(Math.max(1, width), Math.max(1, height))
            readonly property real radius: surface.radius
            readonly property real ringWidth: surface.ringWidth
            readonly property real activeMix: surface.activeMix
            readonly property color idleFill: surface.resolvedIdleFill
            readonly property color idleStroke: surface.resolvedIdleStroke
            readonly property color fillA: surface.fillA
            readonly property color fillB: surface.fillB
            readonly property color ringA: surface.ringA
            readonly property color ringB: surface.ringB
            fragmentShader: "qrc:/ravel/shaders/tile.frag.qsb"
        }
    }

    // Software renderer fallback (offscreen --smoke-test / --render-check)
    Rectangle {
        anchors.fill: parent
        visible: surface.isSoftwareRenderer
        radius: surface.radius
        color: surface.active ? surface.fillA : surface.resolvedIdleFill
        border.width: surface.active ? Math.round(surface.ringWidth) : 1
        border.color: surface.active ? surface.ringA : surface.resolvedIdleStroke
    }
}
