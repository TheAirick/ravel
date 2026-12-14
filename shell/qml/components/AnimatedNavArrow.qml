import QtQuick
import Ravel.Shell

// Micro-animated Back/Forward navigation chevron or arrow (RAV-34 §6.4).
Item {
    id: root

    property string direction: "back"      // "back" | "forward"
    property string variant: "chevron"     // "chevron" | "arrow"
    property int opticalSize: 20
    property color color: Theme.iconPrimary
    property bool hovered: false
    property bool pressed: false

    readonly property int sign: direction === "back" ? -1 : 1
    readonly property string resolvedGlyphName: variant === "arrow"
        ? (direction === "back" ? "arrow-left" : "arrow-right")
        : (direction === "back" ? "chevron-left" : "chevron-right")
    readonly property real restOffsetX: (!enabled || Motion.reducedMotion)
        ? 0
        : (pressed ? sign * Motion.iconPressNudgePx
            : (hovered ? sign * Motion.iconHoverNudgePx : 0))

    readonly property real offsetX: hoverShift.x + impulseShift.x
    readonly property bool animating: impulseAnim.running || xBehaviorAnim.running
    readonly property string visualState: !enabled
        ? "disabled"
        : (impulseAnim.running ? "impulse"
            : (pressed ? "pressed" : (hovered ? "hovered" : "idle")))

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function impulse() {
        if (!enabled || Motion.reducedMotion)
            return
        impulseAnim.restart()
    }

    function snapToRest() {
        impulseAnim.stop()
        impulseShift.x = 0
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    onEnabledChanged: {
        if (!enabled)
            snapToRest()
    }

    Item {
        id: hoverShift
        width: root.opticalSize
        height: root.opticalSize
        x: root.restOffsetX

        Behavior on x {
            enabled: !Motion.reducedMotion
            XAnimator {
                id: xBehaviorAnim
                duration: root.pressed
                    ? Motion.pressDown
                    : (root.hovered ? Motion.iconHoverMove : Motion.iconHoverReturn)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        Item {
            id: impulseShift
            width: root.opticalSize
            height: root.opticalSize
            x: 0

            WonderIcon {
                anchors.centerIn: parent
                name: root.resolvedGlyphName
                opticalSize: root.opticalSize
                color: root.enabled ? root.color : Theme.iconDisabled
            }
        }
    }

    SequentialAnimation {
        id: impulseAnim
        XAnimator {
            target: impulseShift
            from: 0
            to: root.sign * (Motion.iconImpulseNudgePx - (root.hovered ? Motion.iconHoverNudgePx : 0))
            duration: Motion.iconImpulseOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        XAnimator {
            target: impulseShift
            to: 0
            duration: Motion.iconImpulseBack
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
    }
}
