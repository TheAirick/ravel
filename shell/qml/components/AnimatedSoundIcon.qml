import QtQuick
import Ravel.Shell

// Sound / Muted icon keeping the static speaker body while waves <-> cross swap (RAV-34 §6.10).
Item {
    id: root

    property bool muted: false
    property int opticalSize: 16
    property color color: Theme.iconPrimary
    property color mutedColor: color
    property color crossColor: color
    property bool hovered: false
    property bool pressed: false

    readonly property bool animating: wavesOpacityAnim.running
        || wavesScaleAnim.running
        || crossOpacityAnim.running
        || crossScaleAnim.running
    readonly property string visualState: muted ? "muted" : "unmuted"

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function snapToRest() {
        wavesOpacityAnim.complete()
        wavesScaleAnim.complete()
        crossOpacityAnim.complete()
        crossScaleAnim.complete()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    // Shared static speaker body
    WonderIcon {
        anchors.centerIn: parent
        name: "sound"
        part: "body"
        opticalSize: root.opticalSize
        color: root.muted ? root.mutedColor : root.color
    }

    // Sound waves layer
    Item {
        id: wavesLayer
        anchors.fill: parent
        opacity: root.muted ? 0.0 : 1.0
        transform: Scale {
            id: wavesScale
            origin.x: root.opticalSize * 0.68
            origin.y: root.opticalSize * 0.5
            xScale: root.muted ? 0.6 : 1.0
            yScale: xScale

            Behavior on xScale {
                enabled: !Motion.reducedMotion
                NumberAnimation {
                    id: wavesScaleAnim
                    duration: root.muted ? Motion.iconFadeOut : Motion.iconPop
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: root.muted ? Motion.easeInCurve : Motion.popCurve
                }
            }
        }

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                id: wavesOpacityAnim
                duration: root.muted ? Motion.iconFadeOut : Motion.iconFadeIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.muted ? Motion.easeInCurve : Motion.emilEaseOut
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "sound"
            part: "waves"
            opticalSize: root.opticalSize
            color: root.color
        }
    }

    // Muted cross layer (origin at cross center)
    Item {
        id: crossLayer
        anchors.fill: parent
        opacity: root.muted ? 1.0 : 0.0
        transform: Scale {
            id: crossScale
            origin.x: root.opticalSize * 0.735
            origin.y: root.opticalSize * 0.5
            xScale: root.muted ? 1.0 : 0.6
            yScale: xScale

            Behavior on xScale {
                enabled: !Motion.reducedMotion
                NumberAnimation {
                    id: crossScaleAnim
                    duration: root.muted ? Motion.iconPop : Motion.iconFadeOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: root.muted ? Motion.popCurve : Motion.easeInCurve
                }
            }
        }

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                id: crossOpacityAnim
                duration: root.muted ? Motion.iconFadeIn : Motion.iconFadeOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.muted ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "sound-muted"
            part: "cross"
            opticalSize: root.opticalSize
            color: root.crossColor
        }
    }
}
