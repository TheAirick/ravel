import QtQuick
import Ravel.Shell

// RAV-53: where a dragged tab or tile will land. One look and one motion for every drop target:
// the gap a folder or the loose list opens between rows (row sized), and the ghost slot the
// Essentials and folder tile grids open between tiles (tile sized, with the tile's corners).
// A translucent fill in the accent colour with a thin accent outline; it follows its target on the
// gap's own timing (gapSlide, outCubic), so it moves with the rows or tiles it sits between, and
// fades in and out on the hover tokens. Reduced and Off: it jumps (and appears at once).
Rectangle {
    id: slot

    property bool shown: false
    // The drop would be refused (a cross-Space move that's blocked): grey instead of the accent.
    property bool blocked: false
    property color accent: Theme.workspaceAccent
    // Something else under the pointer takes the drop instead (a tile to stack onto): the slot
    // stays where it is but steps back, so the stack target reads as the one that's active.
    property bool dimmed: false

    // Where it sits while shown. When it goes, it stays where it was while it fades.
    property real slotX: 0
    property real slotY: 0
    function _place() {
        if (slot.shown) {
            slot.x = slot.slotX
            slot.y = slot.slotY
        }
    }
    onSlotXChanged: _place()
    onSlotYChanged: _place()
    onShownChanged: _place()
    Component.onCompleted: _place()

    enabled: false
    color: !visible ? "transparent" : Theme.withA(blocked ? Theme.ink : accent, Theme.dark ? 0.12 : 0.10)
    border.width: 1
    border.color: !visible ? "transparent" : blocked ? Theme.inkA(0.25) : Theme.withA(accent, 0.48)
    opacity: shown ? (dimmed ? 0.35 : 1.0) : 0.0
    visible: opacity > 0.001

    Behavior on x {
        enabled: slot.opacity > 0.01 && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.gapSlide
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.outCubicCurve
        }
    }
    Behavior on y {
        enabled: slot.opacity > 0.01 && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.gapSlide
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.outCubicCurve
        }
    }
    Behavior on width {
        enabled: slot.opacity > 0.01 && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.gapSlide
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.outCubicCurve
        }
    }
    Behavior on height {
        enabled: slot.opacity > 0.01 && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.gapSlide
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.outCubicCurve
        }
    }
    // A NumberAnimation, not an OpacityAnimator: an Animator writes the value back only when it
    // stops, and the slot's opacity is read while it fades (its visibility, the checks).
    Behavior on opacity {
        enabled: Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.hoverInMs
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }
}
