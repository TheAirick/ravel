import QtQuick
import Ravel.Shell

// RAV-51 / RAV-84: shared "you landed here" highlight overlay for SettingsRow and SettingsCard.
Rectangle {
    id: hitRoot

    property real hitOpacity: 0.0
    readonly property bool highlighted: hitOpacity > 0.01
    property real cornerRadius: Theme.settingsCardRadius
    property bool _hitHolding: false

    function flash() {
        hitInAnim.stop()
        hitOutAnim.stop()
        hitHoldTimer.stop()
        if (Motion.scale <= 0) {
            hitRoot.hitOpacity = 1.0
            hitRoot._hitHolding = true
            hitHoldTimer.interval = Motion.settingsHitReducedHold
            hitHoldTimer.start()
            return
        }
        hitHoldTimer.interval = Motion.settingsHitHold
        hitInAnim.start()
    }

    function fade() {
        hitRoot._hitHolding = false
        if (Motion.scale <= 0)
            hitRoot.hitOpacity = 0.0
        else
            hitOutAnim.start()
    }

    radius: cornerRadius
    visible: hitOpacity > 0.001
    opacity: hitOpacity
    color: Theme.settingsHitFill
    border.width: 1
    border.color: Theme.settingsHitRim

    NumberAnimation {
        id: hitInAnim
        target: hitRoot
        property: "hitOpacity"
        to: 1.0
        duration: Motion.settingsHitIn
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
        onFinished: {
            hitRoot._hitHolding = true
            hitHoldTimer.start()
        }
    }

    Timer {
        id: hitHoldTimer
        repeat: false
        onTriggered: {
            // Hovering the row/card keeps the highlight until the pointer leaves.
            if (!hitHover.hovered)
                hitRoot.fade()
        }
    }

    NumberAnimation {
        id: hitOutAnim
        target: hitRoot
        property: "hitOpacity"
        to: 0.0
        duration: Motion.settingsHitOut
        easing.type: Easing.OutCubic
    }

    HoverHandler {
        id: hitHover
        onHoveredChanged: {
            if (!hovered && hitRoot._hitHolding && !hitHoldTimer.running)
                hitRoot.fade()
            else if (hovered && hitOutAnim.running) {
                hitOutAnim.stop()
                hitRoot.hitOpacity = 1.0
                hitRoot._hitHolding = true
            }
        }
    }
}
