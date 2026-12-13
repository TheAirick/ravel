import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Solid Play <-> Pause morphing icon (RAV-34 §6.8).
// Uses a single WindingFill live proxy during morph and swaps to rounded-corner
// play-solid / pause-solid Wonder gap glyphs at rest.
Item {
    id: root

    property bool playing: false
    property int opticalSize: 16
    property color color: Theme.textActive
    property bool hovered: false
    property bool pressed: false

    property bool _ready: false
    property real progress: 0.0
    readonly property bool animating: progressAnim.running || pressScaleAnim.running
    readonly property string visualState: playing ? "pause" : "play"
    readonly property bool _showProxy: progressAnim.running || (progress > 0.001 && progress < 0.999)

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function _lerp(a, b, t) {
        return a + (b - a) * t
    }

    function _morphPath(t) {
        var s = root.opticalSize / 16.0
        var l0x = _lerp(4.5, 4.0, t) * s
        var l0y = _lerp(3.0, 3.0, t) * s
        var l1x = _lerp(8.5, 7.0, t) * s
        var l1y = _lerp(5.5, 3.0, t) * s
        var l2x = _lerp(8.5, 7.0, t) * s
        var l2y = _lerp(10.5, 13.0, t) * s
        var l3x = _lerp(4.5, 4.0, t) * s
        var l3y = _lerp(13.0, 13.0, t) * s

        var r0x = _lerp(8.5, 9.0, t) * s
        var r0y = _lerp(5.5, 3.0, t) * s
        var r1x = _lerp(12.5, 12.0, t) * s
        var r1y = _lerp(8.0, 3.0, t) * s
        var r2x = _lerp(12.5, 12.0, t) * s
        var r2y = _lerp(8.0, 13.0, t) * s
        var r3x = _lerp(8.5, 9.0, t) * s
        var r3y = _lerp(10.5, 13.0, t) * s

        return "M" + l0x.toFixed(3) + " " + l0y.toFixed(3)
            + "L" + l1x.toFixed(3) + " " + l1y.toFixed(3)
            + "L" + l2x.toFixed(3) + " " + l2y.toFixed(3)
            + "L" + l3x.toFixed(3) + " " + l3y.toFixed(3) + "Z"
            + "M" + r0x.toFixed(3) + " " + r0y.toFixed(3)
            + "L" + r1x.toFixed(3) + " " + r1y.toFixed(3)
            + "L" + r2x.toFixed(3) + " " + r2y.toFixed(3)
            + "L" + r3x.toFixed(3) + " " + r3y.toFixed(3) + "Z"
    }

    Component.onCompleted: {
        progress = playing ? 1.0 : 0.0
        _ready = true
    }

    function snapToRest() {
        progressAnim.stop()
        progress = playing ? 1.0 : 0.0
    }

    onPlayingChanged: {
        var dest = playing ? 1.0 : 0.0
        if (!_ready || Motion.reducedMotion) {
            progressAnim.stop()
            progress = dest
            return
        }
        progressAnim.stop()
        progressAnim.from = progress
        progressAnim.to = dest
        progressAnim.duration = Motion.iconMorph
        progressAnim.restart()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    NumberAnimation {
        id: progressAnim
        target: root
        property: "progress"
        duration: Motion.iconMorph
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.easeInOutCurve
    }

    Item {
        id: pressBox
        anchors.fill: parent
        transformOrigin: Item.Center
        scale: (!Motion.reducedMotion && root.pressed) ? Motion.pressScaleIcon : 1.0

        Behavior on scale {
            enabled: !Motion.reducedMotion
            ScaleAnimator {
                id: pressScaleAnim
                duration: root.pressed ? Motion.pressDown : Motion.pressUp
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        // Static rounded-corner solid glyph at rest
        WonderIcon {
            anchors.centerIn: parent
            visible: !root._showProxy
            name: root.progress >= 0.5 ? "pause-solid" : "play-solid"
            opticalSize: root.opticalSize
            color: root.color
            animateColor: false
        }

        // Single WindingFill ShapePath proxy during morph (zero seam double-alpha)
        Shape {
            anchors.fill: parent
            visible: root._showProxy
            preferredRendererType: Shape.CurveRenderer

            ShapePath {
                fillRule: ShapePath.WindingFill
                fillColor: root.color
                strokeWidth: -1
                PathSvg {
                    path: root._showProxy ? root._morphPath(root.progress) : "M0 0"
                }
            }
        }
    }
}
