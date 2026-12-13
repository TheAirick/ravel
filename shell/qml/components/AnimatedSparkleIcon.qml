import QtQuick
import Ravel.Shell

// Tidy 4-point sparkle icon with 90-degree symmetry sweep, scale pop, and accent flash (RAV-34 §6.10).
Item {
    id: root

    property int opticalSize: 16
    property color color: Theme.iconSecondary
    property bool hovered: false
    property bool pressed: false

    readonly property real angle: rotor.rotation
    readonly property bool animating: sweepAnim.running || flashAnim.running
    readonly property string visualState: sweepAnim.running ? "impulse" : "idle"

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function impulse() {
        if (Motion.reducedMotion)
            return
        sweepAnim.restart()
        flashAnim.restart()
    }

    function snapToRest() {
        sweepAnim.stop()
        flashAnim.stop()
        rotor.rotation = 0
        rotor.scale = 1.0
        accentOverlay.opacity = 0.0
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    Item {
        id: rotor
        anchors.centerIn: parent
        width: root.opticalSize
        height: root.opticalSize
        transformOrigin: Item.Center
        rotation: 0
        scale: 1.0

        WonderIcon {
            anchors.centerIn: parent
            name: "sparkle"
            opticalSize: root.opticalSize
            color: root.color
        }

        WonderIcon {
            id: accentOverlay
            anchors.centerIn: parent
            name: "sparkle"
            opticalSize: root.opticalSize
            color: Theme.workspaceAccent
            animateColor: false
            opacity: 0.0
        }
    }

    ParallelAnimation {
        id: sweepAnim

        SequentialAnimation {
            RotationAnimator {
                target: rotor
                from: 0
                to: 90
                duration: Motion.ms(420)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.springCurve
            }
            PropertyAction {
                target: rotor
                property: "rotation"
                value: 0
            }
        }

        SequentialAnimation {
            ScaleAnimator {
                target: rotor
                from: 1.0
                to: 1.18
                duration: Motion.ms(110)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.popCurve
            }
            ScaleAnimator {
                target: rotor
                from: 1.18
                to: 1.0
                duration: Motion.iconPop
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
    }

    SequentialAnimation {
        id: flashAnim
        OpacityAnimator {
            target: accentOverlay
            from: 0.0
            to: 1.0
            duration: Motion.ms(100)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        OpacityAnimator {
            target: accentOverlay
            from: 1.0
            to: 0.0
            duration: Motion.ms(300)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }
}
