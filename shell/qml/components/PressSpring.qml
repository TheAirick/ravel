import QtQuick
import Ravel.Shell

// RAV-53 item 2: rows and tiles press on a spring. Drives `target.scale`: down to `pressedScale`
// on Motion.springPress (critically damped, never bounces, at every Bounce level) while `pressed`,
// and back to 1 on Motion.springRelease with Motion.springReleaseCurve (follows Bounce: None lands
// exactly, Subtle and Playful swing a little past 1). Reduced and Off never scale; the component's
// own pressed fill is what shows the press there.
//
// It runs on a ScaleAnimator (render thread), so a busy GUI thread right after the release (the tab
// switches on the release, RAV-263) can't stall the spring. Animators write the item's scale back only when
// they stop or finish, so --verify-motion and --record-motion set Motion.traceAnimators, which
// plays the same move (same duration, same curve) on a NumberAnimation twin that updates the item
// every frame and can be traced against the spring.
//
// An Animator writes the item's whole transform on the render thread, and knows nothing of the
// item's `transform:` list. A sidebar row is moved by one (the drag's slot, rows arriving and
// leaving), so while an Animator ran, the row was drawn back at its unshifted place, over its
// neighbour (RAV-263). For such a target set targetShifts: the spring then runs on the twin.
//
// Popovers that anchor to a pressed item use its unscaled geometry (see StackPopover), so a press
// never moves an anchor.
Item {
    id: spring

    property Item target: null
    property bool pressed: false
    property real pressedScale: Motion.pressScaleRow
    property bool targetShifts: false
    readonly property bool running: animator.running || twin.running

    visible: false
    width: 0
    height: 0

    Component.onCompleted: {
        if (spring.pressed)
            spring.sync()
    }

    onPressedChanged: spring.sync()

    // RAV-53: a tile dropped into a grid's slot settles: from the drag's lift scale back to 1 on the
    // release spring, so it follows Bounce like a tile let go after a press. Not under a press, and
    // never under Reduced or Off.
    function land(fromScale) {
        if (!spring.target || spring.pressed || Motion.reducedMotion)
            return
        animator.stop()
        twin.stop()
        spring.target.scale = fromScale
        spring.sync()
    }

    // Back to rest at once (no animation).
    function rest() {
        animator.stop()
        twin.stop()
        if (spring.target)
            spring.target.scale = 1.0
    }

    function sync() {
        if (!spring.target)
            return
        // Stopping an Animator writes its current value back, so the next move starts from where
        // the item is on screen.
        animator.stop()
        twin.stop()
        if (Motion.reducedMotion) {
            spring.target.scale = 1.0
            return
        }
        var to = spring.pressed ? spring.pressedScale : 1.0
        var duration = spring.pressed ? Motion.springPress : Motion.springRelease
        var curve = spring.pressed ? Motion.criticalCurve : Motion.springReleaseCurve
        if (duration <= 0) {
            spring.target.scale = to
            return
        }
        var anim = (Motion.traceAnimators || spring.targetShifts) ? twin : animator
        anim.to = to
        anim.duration = duration
        anim.easing.bezierCurve = curve
        anim.start()
    }

    ScaleAnimator {
        id: animator
        target: spring.target
        easing.type: Easing.BezierSpline
    }

    NumberAnimation {
        id: twin
        target: spring.target
        property: "scale"
        easing.type: Easing.BezierSpline
    }
}
