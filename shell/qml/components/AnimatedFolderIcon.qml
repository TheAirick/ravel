import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Tab Group folder icon with hinged lid tilt and gentle y-squash on open (RAV-34 §6.1).
// Authored on the 24x24 Lucide single-centerline stroke grid so progress == 0 is pixel-identical
// to static `folder` and progress == 1 is pixel-identical to static `folder-open`.
Item {
    id: root

    property int opticalSize: 18
    property bool open: false
    property color color: Theme.iconPrimary
    property bool hovered: false
    property bool pressed: false

    property bool _ready: false
    property real progress: 0.0
    readonly property bool animating: progressAnim.running || squashAnim.running
    readonly property string visualState: open ? "open" : "closed"
    readonly property real _flapOpacity: Math.max(0.0, Math.min(1.0, (progress - 0.02) / 0.85))
    readonly property bool _useUnifiedOpenPath: _flapOpacity >= 0.999

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function _outerShellPath(p) {
        var raw = Math.max(0.0, Math.min(1.0, p))
        // Hold exact static Lucide `folder` coordinates for the first 1% (< 1 frame) so
        // static <-> live proxy handoff is mathematically and pixel-wise 0-diff.
        var t = raw <= 0.01 ? 0.0 : (raw - 0.01) / 0.99
        var brX = (20.0 - 1.61 * t).toFixed(3)
        var rBotX = (22.0 - 1.68 * t).toFixed(3)
        var rBotY = (18.0 + 0.54 * t).toFixed(3)
        var rTopX = (22.0 - 0.08 * t).toFixed(3)
        var rTopY = (10.0 + 2.54 * t).toFixed(3)
        var wallX = (22.0 - 2.0 * t).toFixed(3)
        var topRightX = (20.0 - 2.0 * t).toFixed(3)

        if (root._useUnifiedOpenPath) {
            var lx = (2.0 + 4.4 * t).toFixed(3)
            var ly = (10.0 + 1.5 * t).toFixed(3)
            var lcx = (4.0 + 4.32 * t).toFixed(3)
            // Exact unified 2-subpath Lucide `folder-open` geometry at progress -> 1
            return "M" + wallX + " 10V8A2 2 0 0 0 " + topRightX + " 6"
                + "H12.1A2 2 0 0 1 10.41 5.1L9.6 3.9A2 2 0 0 0 7.93 3"
                + "H4A2 2 0 0 0 2 5V18A2 2 0 0 0 4 20"
                + "M4 20L" + lx + " " + ly + "A2 2 0 0 1 " + lcx + " 10H" + wallX
                + "A2 2 0 0 1 " + rTopX + " " + rTopY
                + "L" + rBotX + " " + rBotY
                + "A2 2 0 0 1 " + brX + " 20H4Z"
        }

        if (t <= 0.0) {
            return "M20 20A2 2 0 0 0 22 18V8A2 2 0 0 0 20 6"
                + "H12.1A2 2 0 0 1 10.41 5.1L9.6 3.9A2 2 0 0 0 7.93 3"
                + "H4A2 2 0 0 0 2 5V18A2 2 0 0 0 4 20Z"
        }

        var rightWall = t <= 0.02
            ? ("V8")
            : ("L" + rTopX + " " + rTopY + "A2 2 0 0 0 " + wallX + " 10V8")

        return "M" + brX + " 20"
            + "A2 2 0 0 0 " + rBotX + " " + rBotY
            + rightWall
            + "A2 2 0 0 0 " + topRightX + " 6"
            + "H12.1A2 2 0 0 1 10.41 5.1L9.6 3.9A2 2 0 0 0 7.93 3"
            + "H4A2 2 0 0 0 2 5V18A2 2 0 0 0 4 20Z"
    }

    function _flapCreasePath(p) {
        var t = Math.max(0.0, Math.min(1.0, p))
        var lx = (2.0 + 4.4 * t).toFixed(3)
        var ly = (10.0 + 1.5 * t).toFixed(3)
        var lcx = (4.0 + 4.32 * t).toFixed(3)
        var wallX = (22.0 - 2.0 * t).toFixed(3)
        return "M4 20L" + lx + " " + ly + "A2 2 0 0 1 " + lcx + " 10H" + wallX
    }

    Component.onCompleted: {
        progress = open ? 1.0 : 0.0
        _ready = true
    }

    function snapToRest() {
        progressAnim.stop()
        squashAnim.stop()
        progress = open ? 1.0 : 0.0
        lidScale.yScale = 1.0
    }

    onOpenChanged: {
        var dest = open ? 1.0 : 0.0
        if (!_ready || Motion.reducedMotion) {
            progressAnim.stop()
            squashAnim.stop()
            progress = dest
            lidScale.yScale = 1.0
            return
        }
        progressAnim.stop()
        progressAnim.from = progress
        progressAnim.to = dest
        progressAnim.duration = open ? Motion.folderOpen : Motion.folderClose
        progressAnim.easing.bezierCurve = open ? Motion.popCurve : Motion.emilEaseOut
        progressAnim.restart()
        if (open)
            squashAnim.restart()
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
        duration: Motion.folderOpen
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.popCurve
    }

    Behavior on color {
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    // Exact Lucide folder glyph at closed rest
    WonderIcon {
        anchors.centerIn: parent
        visible: !root.animating && root.progress <= 0.001
        name: "folder"
        opticalSize: root.opticalSize
        color: root.color
        animateColor: false
    }

    // Live single-centerline Lucide proxy during animation and open state (24x24 viewBox)
    Item {
        anchors.fill: parent
        visible: root.animating || root.progress > 0.001

        transform: Scale {
            id: lidScale
            origin.x: root.width * 0.5
            origin.y: root.height * (20.0 / 24.0)
            xScale: 1.0
            yScale: 1.0
        }

        Shape {
            x: 0
            y: 0
            width: 24
            height: 24
            preferredRendererType: Shape.CurveRenderer
            transform: Scale {
                xScale: root.width / 24.0
                yScale: root.height / 24.0
            }

            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1.9
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin

                PathSvg {
                    path: root._outerShellPath(root.progress)
                }
            }
        }

        // Hinged front flap crease fades smoothly from 0 -> 1 during mid-animation
        Shape {
            x: 0
            y: 0
            width: 24
            height: 24
            preferredRendererType: Shape.CurveRenderer
            opacity: root._flapOpacity
            visible: !root._useUnifiedOpenPath && root._flapOpacity > 0.001
            transform: Scale {
                xScale: root.width / 24.0
                yScale: root.height / 24.0
            }

            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1.9
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin

                PathSvg {
                    path: root._flapCreasePath(root.progress)
                }
            }
        }
    }

    SequentialAnimation {
        id: squashAnim
        NumberAnimation {
            target: lidScale
            property: "yScale"
            from: 1.0
            to: 1.06
            duration: Motion.ms(90)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            target: lidScale
            property: "yScale"
            to: 1.0
            duration: Motion.ms(170)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
    }
}
