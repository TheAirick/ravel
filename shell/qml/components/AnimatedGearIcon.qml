import QtQuick
import Ravel.Shell

// Settings hex-nut icon with 30-degree flat-top hover pose and 60-degree symmetry
// click impulse spin (RAV-34 §6.5).
Item {
    id: root

    property int opticalSize: 16
    property color color: Theme.iconSecondary
    property bool hovered: false
    property bool pressed: false
    property bool active: false

    readonly property real angle: (hoverRotor.rotation + clickRotor.rotation) % 360
    readonly property bool animating: hoverRotAnim.running || clickAnim.running
    readonly property string visualState: active ? "active" : (hovered ? "hovered" : "idle")

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function impulse() {
        if (Motion.reducedMotion)
            return
        clickAnim.restart()
    }

    function snapToRest() {
        clickAnim.stop()
        hoverRotAnim.complete()
        clickRotor.rotation = 0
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
            duration: Motion.base
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Item {
        id: hoverRotor
        anchors.centerIn: parent
        width: root.opticalSize
        height: root.opticalSize
        transformOrigin: Item.Center
        rotation: (!Motion.reducedMotion && root.hovered) ? Motion.gearHoverDeg : 0

        Behavior on rotation {
            enabled: !Motion.reducedMotion
            RotationAnimator {
                id: hoverRotAnim
                duration: root.hovered ? Motion.ms(360) : Motion.ms(300)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        Item {
            id: clickRotor
            anchors.centerIn: parent
            width: root.opticalSize
            height: root.opticalSize
            transformOrigin: Item.Center
            rotation: 0

            WonderIcon {
                anchors.centerIn: parent
                name: "settings"
                opticalSize: root.opticalSize
                color: root.color
                animateColor: false
            }
        }
    }

    SequentialAnimation {
        id: clickAnim
        RotationAnimator {
            target: clickRotor
            from: 0
            to: Motion.gearClickDeg
            duration: Motion.iconSpin
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
        PropertyAction {
            target: clickRotor
            property: "rotation"
            value: 0
        }
    }
}
