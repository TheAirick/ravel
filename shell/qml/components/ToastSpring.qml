import QtQuick
import Ravel.Shell

// RAV-53 item 13: toasts arrive on a spring. Drives `target` (the toast's card): it arrives
// y +riseY -> 0 and scale 0.96 -> 1 on Motion.springPop (follows Bounce), leaves to scale 0.98
// over 120 ms on leaveCurve, and a repeated toast "jumps" to Motion.jumpScale and back. The
// toast's own opacity does the fade (Motion.toastFadeIn / toastLeave). Reduced and Off never
// move or scale: the card rests at y 0, scale 1, and only the fade runs.
// These are NumberAnimations rather than Animators on purpose: they move one small card with no
// dependents (two properties, no relayout), which --verify-motion shows costs far under the 2 ms
// budget, and unlike Animators they update the item every frame, so --record-motion can trace
// them and check them against the spring curve.
Item {
    id: spring

    property Item target: null
    property real riseY: Motion.toastRiseY
    readonly property bool running: enterAnim.running || leaveAnim.running || jumpAnim.running

    visible: false
    width: 0
    height: 0

    function _rest() {
        enterAnim.stop()
        leaveAnim.stop()
        jumpAnim.stop()
        if (spring.target) {
            spring.target.y = 0
            spring.target.scale = 1.0
        }
    }

    function arrive() {
        if (!spring.target)
            return
        _rest()
        if (Motion.reducedMotion)
            return
        spring.target.y = spring.riseY
        spring.target.scale = Motion.toastFromScale
        enterAnim.start()
    }

    function depart() {
        if (!spring.target)
            return
        enterAnim.stop()
        jumpAnim.stop()
        if (Motion.reducedMotion) {
            _rest()
            return
        }
        leaveAnim.start()
    }

    function jump() {
        // A repeat during the arrival needs no jump (the card is still springing in), and starting
        // one there would snap y back to 0 in a single frame.
        if (!spring.target || Motion.reducedMotion || enterAnim.running)
            return
        leaveAnim.stop()
        jumpAnim.stop()
        spring.target.y = 0
        spring.target.scale = 1.0
        jumpAnim.start()
    }

    ParallelAnimation {
        id: enterAnim
        NumberAnimation {
            target: spring.target
            property: "y"
            to: 0
            duration: Motion.springPop
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springPopCurve
        }
        NumberAnimation {
            target: spring.target
            property: "scale"
            to: 1.0
            duration: Motion.springPop
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springPopCurve
        }
    }

    NumberAnimation {
        id: leaveAnim
        target: spring.target
        property: "scale"
        to: Motion.toastLeaveScale
        duration: Motion.toastLeave
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.leaveCurve
    }

    // Subtle/Playful: a quick kick up, then spring back on springPop (its shape gives the bounce).
    // None: 1.03 up and back as two 90 ms emil tweens, which never overshoot.
    SequentialAnimation {
        id: jumpAnim
        NumberAnimation {
            target: spring.target
            property: "scale"
            from: 1.0
            to: Motion.jumpScale
            duration: Motion.toastJumpTween
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            target: spring.target
            property: "scale"
            from: Motion.jumpScale
            to: 1.0
            duration: Motion.bounceOvershoots ? Motion.springPop : Motion.toastJumpTween
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.bounceOvershoots ? Motion.springPopCurve : Motion.emilEaseOut
        }
    }
}
