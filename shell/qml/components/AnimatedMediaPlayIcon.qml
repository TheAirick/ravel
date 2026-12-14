import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Solid Play <-> Pause morphing icon (RAV-34 §6.8).
// Uses a single WindingFill live proxy in 24x24 Lucide coordinates during morph and swaps to
// rounded-corner play-solid / pause-solid glyphs at rest.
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
        var l0x = _lerp(6.0, 6.0, t)
        var l0y = _lerp(4.0, 4.0, t)
        var l1x = _lerp(12.75, 10.5, t)
        var l1y = _lerp(8.0, 4.0, t)
        var l2x = _lerp(12.75, 10.5, t)
        var l2y = _lerp(16.0, 20.0, t)
        var l3x = _lerp(6.0, 6.0, t)
        var l3y = _lerp(20.0, 20.0, t)

        var r0x = _lerp(12.75, 13.5, t)
        var r0y = _lerp(8.0, 4.0, t)
        var r1x = _lerp(19.5, 18.0, t)
        var r1y = _lerp(12.0, 4.0, t)
        var r2x = _lerp(19.5, 18.0, t)
        var r2y = _lerp(12.0, 20.0, t)
        var r3x = _lerp(12.75, 13.5, t)
        var r3y = _lerp(16.0, 20.0, t)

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
            x: 0
            y: 0
            width: 24
            height: 24
            visible: root._showProxy
            preferredRendererType: Shape.CurveRenderer
            transform: Scale {
                xScale: root.width / 24.0
                yScale: root.height / 24.0
            }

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
