import QtQuick
import Ravel.Shell

// Downloads icon composed from Wonder `download` tray + arrow parts with hover bounce
// and pulse() animation hook (RAV-34 §6.6).
Item {
    id: root

    property int opticalSize: 18
    property color color: Theme.iconSecondary
    property bool hovered: false
    property bool pressed: false
    property bool open: false

    readonly property real arrowOffsetY: arrowItem.y
    readonly property bool animating: hoverBounceAnim.running || pulseAnim.running
    readonly property string visualState: pulseAnim.running
        ? "pulsing"
        : (hoverBounceAnim.running ? "hover-bounce" : (open ? "open" : "idle"))

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize
    clip: true

    function pulse() {
        if (Motion.reducedMotion)
            return
        hoverBounceAnim.stop()
        arrowItem.y = 0
        arrowItem.opacity = 1.0
        trayScale.yScale = 1.0
        pulseAnim.restart()
    }

    function snapToRest() {
        hoverBounceAnim.stop()
        pulseAnim.stop()
        arrowItem.y = 0
        arrowItem.opacity = 1.0
        trayScale.yScale = 1.0
    }

    onHoveredChanged: {
        if (hovered && !Motion.reducedMotion && !pulseAnim.running)
            hoverBounceAnim.restart()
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

    Item {
        id: trayItem
        anchors.fill: parent
        transform: Scale {
            id: trayScale
            origin.x: root.opticalSize / 2
            origin.y: Math.round(root.opticalSize * 21 / 24)
            xScale: 1.0
            yScale: 1.0
        }

        WonderIcon {
            anchors.centerIn: parent
            name: IconSet.download
            part: "tray"
            opticalSize: root.opticalSize
            color: root.color
            animateColor: false
        }
    }

    Item {
        id: arrowItem
        width: root.opticalSize
        height: root.opticalSize
        x: 0
        y: 0

        WonderIcon {
            anchors.centerIn: parent
            name: IconSet.download
            part: "arrow"
            opticalSize: root.opticalSize
            color: root.color
            animateColor: false
        }
    }

    SequentialAnimation {
        id: hoverBounceAnim
        YAnimator {
            target: arrowItem
            from: 0
            to: 2
            duration: Motion.ms(90)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        YAnimator {
            target: arrowItem
            from: 2
            to: 0
            duration: Motion.iconImpulseBack
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
    }

    ParallelAnimation {
        id: pulseAnim

        ParallelAnimation {
            YAnimator {
                target: arrowItem
                from: -5
                to: 0
                duration: Motion.iconPop
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.popCurve
            }
            OpacityAnimator {
                target: arrowItem
                from: 0.0
                to: 1.0
                duration: Motion.iconPop
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        SequentialAnimation {
            PauseAnimation { duration: Motion.ms(120) }
            NumberAnimation {
                target: trayScale
                property: "yScale"
                from: 1.0
                to: 0.85
                duration: Motion.ms(80)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                target: trayScale
                property: "yScale"
                from: 0.85
                to: 1.0
                duration: Motion.ms(200)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.springCurve
            }
        }
    }
}
