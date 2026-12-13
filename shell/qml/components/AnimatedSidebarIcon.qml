import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Sidebar toggle icon with frame matching Wonder sidebar-16 and a render-thread sliding
// divider bar synced to Motion.sidebarCollapse / Motion.sidebarExpand (RAV-34 §6.2).
Item {
    id: root

    property int opticalSize: 16
    property color color: Theme.iconPrimary
    property string side: RavelConfig.sidebarSide    // "left" | "right"
    property bool collapsed: false
    property bool hovered: false
    property bool pressed: false

    readonly property bool isRight: side === "right"
    readonly property int restBarX: isRight ? (collapsed ? 12 : 10) : (collapsed ? 3 : 5)
    readonly property int targetBarX: {
        if (!hovered || Motion.reducedMotion)
            return restBarX
        return isRight ? 11 : 4
    }
    readonly property real barX: 3 + bar.x
    readonly property bool animating: barAnim.running
    readonly property string visualState: (isRight ? "right-" : "left-") + (collapsed ? "collapsed" : "expanded")

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function _computeTargetBarX() {
        var rightSide = (root.side === "right")
        var rest = rightSide ? (root.collapsed ? 12 : 10) : (root.collapsed ? 3 : 5)
        if (!root.hovered || Motion.reducedMotion)
            return rest
        return rightSide ? 11 : 4
    }

    function _animateBar(durationMs, curve) {
        var dest = _computeTargetBarX() - 3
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
        bar.x = _computeTargetBarX() - 3
    }

    Component.onCompleted: {
        bar.x = _computeTargetBarX() - 3
    }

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
            strokeWidth: 1
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg {
                path: "M4.4 4.5H11.6A1.9 1.9 0 0 1 13.5 6.4V9.6A1.9 1.9 0 0 1 11.6 11.5H4.4A1.9 1.9 0 0 1 2.5 9.6V6.4A1.9 1.9 0 0 1 4.4 4.5Z"
            }
        }
    }

    // Inner frame bounds: x = 3..13, y = 5..11
    Item {
        x: 3
        y: 5
        width: 10
        height: 6
        clip: true

        Rectangle {
            id: bar
            x: 2
            y: 0
            width: 1
            height: 6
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
