import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Sidebar toggle icon matching Lucide panel-left / panel-right (24x24 viewBox) with a
// render-thread sliding divider bar synced to Motion.sidebarCollapse / Motion.sidebarExpand (RAV-34 §6.2).
Item {
    id: root

    property int opticalSize: 18
    property color color: Theme.iconPrimary
    property string side: RavelConfig.sidebarSide    // "left" | "right"
    property bool collapsed: false
    property bool hovered: false
    property bool pressed: false
    property bool dual: false
    property bool dualActive: false

    readonly property real innerLeft: 3.0
    readonly property real innerTop: 3.0
    readonly property real innerWidth: 18.0
    readonly property real innerHeight: 18.0
    readonly property real barStroke: 1.9
    readonly property bool isRight: side === "right"
    readonly property real restBarX: isRight
        ? (collapsed ? 18.5 : 15.0)
        : (collapsed ? 5.5 : 9.0)
    readonly property real targetBarX: {
        if (!hovered || Motion.reducedMotion)
            return restBarX
        return isRight ? 16.75 : 7.25
    }
    readonly property real barX: innerLeft + bar.x + barStroke * 0.5
    readonly property bool animating: barAnim.running
    readonly property string visualState: (isRight ? "right-" : "left-") + (collapsed ? "collapsed" : "expanded")

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function _computeTargetBarX() {
        var rightSide = (root.side === "right")
        var rest = rightSide
            ? (root.collapsed ? 18.5 : 15.0)
            : (root.collapsed ? 5.5 : 9.0)
        if (!root.hovered || Motion.reducedMotion)
            return rest
        return rightSide ? 16.75 : 7.25
    }

    function _barOffsetFor(centerX) {
        return centerX - root.innerLeft - root.barStroke * 0.5
    }

    function _animateBar(durationMs, curve) {
        var dest = _barOffsetFor(_computeTargetBarX())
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
        bar.x = _barOffsetFor(_computeTargetBarX())
    }

    Component.onCompleted: {
        bar.x = _barOffsetFor(_computeTargetBarX())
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

    // Scaled 24x24 Lucide container so frame and sliding divider share identical stroke weight
    Item {
        x: 0
        y: 0
        width: 24
        height: 24
        transform: Scale {
            xScale: root.width / 24.0
            yScale: root.height / 24.0
        }

        Shape {
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer

            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: root.barStroke
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                PathSvg {
                    path: "M5 3H19A2 2 0 0 1 21 5V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V5A2 2 0 0 1 5 3Z"
                }
            }
        }

        // Inner frame bounds in 24x24 Lucide space: x=3..21, y=3..21
        Item {
            x: root.innerLeft
            y: root.innerTop
            width: root.innerWidth
            height: root.innerHeight
            clip: true

            Rectangle {
                id: bar
                x: root._barOffsetFor(9.0)
                y: 0
                width: root.barStroke
                height: root.innerHeight
                antialiasing: true
                color: root.color
            }

            // Second 1.5px column bar for dual-sidebar Space Organizer toggle (RAV-47 §4.1)
            Rectangle {
                id: dualBar
                visible: root.dual
                width: 1.5
                height: root.innerHeight
                y: 0
                antialiasing: true
                x: {
                    var shown = root.dualActive || root.hovered
                    if (root.isRight)
                        return shown ? (9.5 - root.innerLeft - 0.75) : -2.0
                    return shown ? (14.5 - root.innerLeft - 0.75) : (root.innerWidth + 1.0)
                }
                opacity: (root.dualActive || root.hovered) ? 1.0 : 0.65
                color: root.color

                Behavior on x {
                    enabled: root.dual && !Motion.reducedMotion
                    NumberAnimation {
                        duration: Motion.iconMorph
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
            }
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
