import QtQuick
import Ravel.Shell

// Plus icon with 90-degree symmetry click spin (RAV-34 §6.10).
Item {
    id: root

    property int opticalSize: 16
    property color color: Theme.iconSecondary
    property bool hovered: false
    property bool pressed: false

    readonly property real angle: rotor.rotation
    readonly property bool animating: spinAnim.running
    readonly property string visualState: spinAnim.running ? "spinning" : "idle"

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function impulse() {
        if (Motion.reducedMotion)
            return
        spinAnim.restart()
    }

    function snapToRest() {
        spinAnim.stop()
        rotor.rotation = 0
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

        WonderIcon {
            anchors.centerIn: parent
            name: "plus"
            opticalSize: root.opticalSize
            color: root.color
        }
    }

    SequentialAnimation {
        id: spinAnim
        RotationAnimator {
            target: rotor
            from: 0
            to: 90
            duration: Motion.ms(360)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
        PropertyAction {
            target: rotor
            property: "rotation"
            value: 0
        }
    }
}
