import QtQuick
import Ravel.Shell

// Micro-animated Back/Forward navigation chevron or arrow (RAV-34 §6.4).
Item {
    id: root

    property string direction: "back"      // "back" | "forward"
    property string variant: "chevron"     // "chevron" | "arrow"
    property int opticalSize: 16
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

    readonly property real offsetX: inner.x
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
        inner.x = 0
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
        id: inner
        width: root.opticalSize
        height: root.opticalSize
        x: impulseAnim.running ? x : root.restOffsetX

        Behavior on x {
            enabled: !Motion.reducedMotion && !impulseAnim.running
            XAnimator {
                id: xBehaviorAnim
                duration: root.pressed
                    ? Motion.pressDown
                    : (root.hovered ? Motion.iconHoverMove : Motion.iconHoverReturn)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: root.resolvedGlyphName
            opticalSize: root.opticalSize
            color: root.enabled ? root.color : Theme.iconDisabled
        }
    }

    SequentialAnimation {
        id: impulseAnim
        XAnimator {
            target: inner
            to: root.sign * Motion.iconImpulseNudgePx
            duration: Motion.iconImpulseOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        XAnimator {
            target: inner
            to: root.restOffsetX
            duration: Motion.iconImpulseBack
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
    }
}
