import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Sidebar toggle icon with frame matching Wonder sidebar (20/16) and a render-thread sliding
// divider bar synced to Motion.sidebarCollapse / Motion.sidebarExpand (RAV-34 §6.2).
Item {
    id: root

    property int opticalSize: 20
    property color color: Theme.iconPrimary
    property string side: RavelConfig.sidebarSide    // "left" | "right"
    property bool collapsed: false
    property bool hovered: false
    property bool pressed: false

    readonly property bool is20: opticalSize >= 20
    readonly property int innerLeft: is20 ? 4 : 3
    readonly property int innerTop: is20 ? 6 : 5
    readonly property int innerWidth: is20 ? 12 : 10
    readonly property int innerHeight: is20 ? 8 : 6
    readonly property bool isRight: side === "right"
    readonly property real restBarX: is20
        ? (isRight ? (collapsed ? 15 : 12) : (collapsed ? 4 : 7))
        : (isRight ? (collapsed ? 12 : 10) : (collapsed ? 3 : 5))
    readonly property real targetBarX: {
        if (!hovered || Motion.reducedMotion)
            return restBarX
        return is20 ? (isRight ? 13.5 : 5.5) : (isRight ? 11 : 4)
    }
    readonly property real barX: innerLeft + bar.x
    readonly property bool animating: barAnim.running
    readonly property string visualState: (isRight ? "right-" : "left-") + (collapsed ? "collapsed" : "expanded")

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function _computeTargetBarX() {
        var large = (root.opticalSize >= 20)
        var rightSide = (root.side === "right")
        var rest = large
            ? (rightSide ? (root.collapsed ? 15 : 12) : (root.collapsed ? 4 : 7))
            : (rightSide ? (root.collapsed ? 12 : 10) : (root.collapsed ? 3 : 5))
        if (!root.hovered || Motion.reducedMotion)
            return rest
        return large ? (rightSide ? 13.5 : 5.5) : (rightSide ? 11 : 4)
    }

    function _animateBar(durationMs, curve) {
        var dest = _computeTargetBarX() - root.innerLeft
        if (Motion.reducedMotion || durationMs <= 0) {
            barAnim.stop()
            bar.x = dest
            return
        }
        var startX = bar.x
        barAnim.stop()
        if (Math.abs(startX - dest) < 0.01) {
            bar.x = dest
            return
        }
        barAnim.from = startX
        barAnim.to = dest
        barAnim.duration = durationMs
        barAnim.easing.bezierCurve = curve
        barAnim.restart()
    }

    function snapToRest() {
        barAnim.stop()
        bar.x = _computeTargetBarX() - root.innerLeft
    }

    Component.onCompleted: {
        bar.x = _computeTargetBarX() - root.innerLeft
    }

    onOpticalSizeChanged: snapToRest()
    onSideChanged: snapToRest()
    onCollapsedChanged: _animateBar(
        collapsed ? Motion.sidebarCollapse : Motion.sidebarExpand,
        collapsed ? Motion.easeInOutCurve : Motion.emilEaseOut)
    onHoveredChanged: {
        if (Motion.reducedMotion)
            return
        _animateBar(
            hovered ? Motion.iconHoverMove : Motion.iconHoverReturn,
            Motion.emilEaseOut)
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    Behavior on color {
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.color
            strokeWidth: 1.35
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg {
                path: root.is20
                    ? "M5.9 5.5H14.1A2.4 2.4 0 0 1 16.5 7.9V12.1A2.4 2.4 0 0 1 14.1 14.5H5.9A2.4 2.4 0 0 1 3.5 12.1V7.9A2.4 2.4 0 0 1 5.9 5.5Z"
                    : "M4.4 4.5H11.6A1.9 1.9 0 0 1 13.5 6.4V9.6A1.9 1.9 0 0 1 11.6 11.5H4.4A1.9 1.9 0 0 1 2.5 9.6V6.4A1.9 1.9 0 0 1 4.4 4.5Z"
            }
        }
    }

    // Inner frame bounds: 20px (x=4..16, y=6..14) | 16px (x=3..13, y=5..11)
    Item {
        x: root.innerLeft
        y: root.innerTop
        width: root.innerWidth
        height: root.innerHeight
        clip: true

        Rectangle {
            id: bar
            x: 3
            y: 0
            width: 1.35
            height: root.innerHeight
            antialiasing: true
            color: root.color
        }
    }

    XAnimator {
        id: barAnim
        target: bar
        from: 0
        to: 0
        duration: Motion.sidebarCollapse
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.easeInOutCurve
    }
}
