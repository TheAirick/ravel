import QtQuick
import Ravel.Shell

// Clear Today down-arrow icon with hover drop bounce (RAV-34 §6.10).
Item {
    id: root

    property int opticalSize: 16
    property color color: Theme.iconSecondary
    property bool hovered: false
    property bool pressed: false

    readonly property real offsetY: arrowItem.y
    readonly property bool animating: dropAnim.running
    readonly property string visualState: dropAnim.running ? "drop" : "idle"

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize
    clip: true

    function impulse() {
        if (Motion.reducedMotion)
            return
        dropAnim.restart()
    }

    function snapToRest() {
        dropAnim.stop()
        arrowItem.y = 0
    }

    onHoveredChanged: {
        if (hovered && !Motion.reducedMotion)
            dropAnim.restart()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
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
            name: "arrow-down"
            opticalSize: root.opticalSize
            color: root.color
        }
    }

    SequentialAnimation {
        id: dropAnim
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
}
