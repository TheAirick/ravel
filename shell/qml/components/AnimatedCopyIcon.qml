import QtQuick
import Ravel.Shell

// Copy -> Checkmark icon with left-to-right clip reveal and pop curve (RAV-34 §6.9).
Item {
    id: root

    property bool copied: false
    property int opticalSize: 16
    property color color: Theme.iconPrimary
    property color copiedColor: Theme.workspaceAccent
    property bool hovered: false
    property bool pressed: false

    readonly property bool animating: copyOpacityAnim.running
        || copyScaleAnim.running
        || checkWidthAnim.running
        || checkOpacityAnim.running
        || checkScaleAnim.running
    readonly property string visualState: copied ? "check" : "copy"

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function snapToRest() {
        copyOpacityAnim.complete()
        copyScaleAnim.complete()
        checkWidthAnim.complete()
        checkOpacityAnim.complete()
        checkScaleAnim.complete()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    Item {
        id: copyLayer
        anchors.centerIn: parent
        width: root.opticalSize
        height: root.opticalSize
        transformOrigin: Item.Center
        opacity: root.copied ? 0.0 : 1.0
        scale: root.copied ? 0.6 : 1.0

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                id: copyOpacityAnim
                duration: root.copied ? Motion.iconFadeOut : Motion.iconFadeIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.copied ? Motion.easeInCurve : Motion.emilEaseOut
            }
        }

        Behavior on scale {
            enabled: !Motion.reducedMotion
            ScaleAnimator {
                id: copyScaleAnim
                duration: root.copied ? Motion.iconFadeOut : Motion.iconFadeIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.copied ? Motion.easeInCurve : Motion.emilEaseOut
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "copy"
            opticalSize: root.opticalSize
            color: root.color
        }
    }

    // Left-to-right clip-reveal inside fixed 16x16 box (zero layout shift)
    Item {
        id: checkClip
        x: 0
        y: 0
        width: root.copied ? root.opticalSize : 0
        height: root.opticalSize
        clip: true
        opacity: root.copied ? 1.0 : 0.0

        Behavior on width {
            enabled: !Motion.reducedMotion && root.copied
            NumberAnimation {
                id: checkWidthAnim
                duration: Motion.copyReveal
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                id: checkOpacityAnim
                duration: root.copied ? Motion.iconFadeIn : Motion.iconFadeOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.copied ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        Item {
            id: checkInner
            x: 0
            y: 0
            width: root.opticalSize
            height: root.opticalSize
            transformOrigin: Item.Center
            scale: root.copied ? 1.0 : 0.8

            Behavior on scale {
                enabled: !Motion.reducedMotion
                ScaleAnimator {
                    id: checkScaleAnim
                    duration: root.copied ? Motion.iconPop : Motion.iconFadeOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: root.copied ? Motion.popCurve : Motion.easeInCurve
                }
            }

            WonderIcon {
                anchors.centerIn: parent
                name: "check"
                opticalSize: root.opticalSize
                color: root.copiedColor
                animateColor: false
            }
        }
    }
}
