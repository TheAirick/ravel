import QtQuick
import Ravel.Shell

// Theme mode toggle icon morphing between sun (blooming rays), moon (swing),
// and system (half-disc flip) using ping-pong Wonder slots (RAV-34 §6.7).
Item {
    id: root

    property int opticalSize: 20
    property color color: Theme.iconSecondary
    property bool hovered: false
    property bool pressed: false
    property string mode: RavelConfig.themeMode   // "light" | "dark" | "system"

    property string _activeMode: mode
    property bool _usingSlotA: true

    readonly property string displayedMode: _activeMode
    readonly property bool animating: transitionAnim.running
    readonly property string visualState: _activeMode

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function _resetSlot(slot, isVisible) {
        slot.visible = isVisible
        slot.opacity = isVisible ? 1.0 : 0.0
        slot.scale = 1.0
        slot.rotation = 0
        slot.raysRotation = 0
        slot.raysScale = 1.0
    }

    function snapToRest() {
        transitionAnim.stop()
        _activeMode = root.mode
        var activeSlot = _usingSlotA ? slotA : slotB
        var idleSlot = _usingSlotA ? slotB : slotA
        activeSlot.slotMode = _activeMode
        _resetSlot(activeSlot, true)
        _resetSlot(idleSlot, false)
    }

    Component.onCompleted: {
        _activeMode = root.mode
        slotA.slotMode = _activeMode
        _resetSlot(slotA, true)
        _resetSlot(slotB, false)
    }

    onModeChanged: {
        if (mode === _activeMode)
            return
        if (Motion.reducedMotion) {
            snapToRest()
            return
        }

        transitionAnim.stop()
        var outSlot = _usingSlotA ? slotA : slotB
        var inSlot = _usingSlotA ? slotB : slotA
        _usingSlotA = !_usingSlotA
        _activeMode = mode

        inSlot.slotMode = mode
        outSlot.visible = true
        outSlot.opacity = 1.0
        outSlot.scale = 1.0
        outSlot.rotation = 0

        inSlot.visible = true
        inSlot.opacity = 0.0
        if (mode === "light") {
            inSlot.scale = 0.6
            inSlot.rotation = 0
            inSlot.raysRotation = 45
            inSlot.raysScale = 0.5
        } else if (mode === "dark") {
            inSlot.scale = 0.7
            inSlot.rotation = -35
            inSlot.raysRotation = 0
            inSlot.raysScale = 1.0
        } else {
            inSlot.scale = 1.0
            inSlot.rotation = 180
            inSlot.raysRotation = 0
            inSlot.raysScale = 1.0
        }

        outOpacityAnim.target = outSlot
        outScaleAnim.target = outSlot
        outRotAnim.target = outSlot

        inOpacityAnim.target = inSlot
        inScaleAnim.target = inSlot
        inScaleAnim.from = inSlot.scale
        inScaleAnim.easing.bezierCurve = (mode === "light") ? Motion.popCurve : Motion.springCurve
        inRotAnim.target = inSlot
        inRotAnim.from = inSlot.rotation
        inRotAnim.easing.bezierCurve = (mode === "dark") ? Motion.springCurve : Motion.emilEaseOut

        sunRaysRotAnim.target = inSlot.raysItem
        sunRaysScaleAnim.target = inSlot.raysItem
        sunRaysRotAnim.from = (mode === "light") ? 45 : 0
        sunRaysScaleAnim.from = (mode === "light") ? 0.5 : 1.0

        transitionAnim.restart()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    Behavior on color {
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    component ThemeSlot: Item {
        id: slot
        property string slotMode: "dark"
        property alias raysItem: sunRaysItem
        property alias raysRotation: sunRaysItem.rotation
        property alias raysScale: sunRaysItem.scale

        anchors.centerIn: parent
        width: root.opticalSize
        height: root.opticalSize
        transformOrigin: Item.Center

        WonderIcon {
            anchors.centerIn: parent
            visible: slot.slotMode === "light"
            name: "sun"
            part: "core"
            opticalSize: root.opticalSize
            color: root.color
            animateColor: false
        }

        Item {
            id: sunRaysItem
            anchors.centerIn: parent
            width: root.opticalSize
            height: root.opticalSize
            visible: slot.slotMode === "light"
            transformOrigin: Item.Center

            WonderIcon {
                anchors.centerIn: parent
                name: "sun"
                part: "rays"
                opticalSize: root.opticalSize
                color: root.color
                animateColor: false
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            visible: slot.slotMode === "dark"
            name: "theme-dark"
            opticalSize: root.opticalSize
            color: root.color
            animateColor: false
        }

        WonderIcon {
            anchors.centerIn: parent
            visible: slot.slotMode !== "light" && slot.slotMode !== "dark"
            name: "theme-system"
            opticalSize: root.opticalSize
            color: root.color
            animateColor: false
        }
    }

    ThemeSlot {
        id: slotA
        slotMode: "dark"
    }

    ThemeSlot {
        id: slotB
        slotMode: "light"
        visible: false
        opacity: 0.0
    }

    ParallelAnimation {
        id: transitionAnim

        // Outgoing glyph
        OpacityAnimator {
            id: outOpacityAnim
            from: 1.0
            to: 0.0
            duration: Motion.themeMorphOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
        ScaleAnimator {
            id: outScaleAnim
            from: 1.0
            to: 0.6
            duration: Motion.themeMorphOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
        RotationAnimator {
            id: outRotAnim
            from: 0
            to: -60
            duration: Motion.themeMorphOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }

        // Incoming glyph
        OpacityAnimator {
            id: inOpacityAnim
            from: 0.0
            to: 1.0
            duration: Motion.themeMorphIn
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        ScaleAnimator {
            id: inScaleAnim
            from: 0.6
            to: 1.0
            duration: Motion.themeMorphIn
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }
        RotationAnimator {
            id: inRotAnim
            from: 0
            to: 0
            duration: Motion.themeMorphIn
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }

        // Sun rays delayed bloom (40ms offset)
        SequentialAnimation {
            PauseAnimation { duration: Motion.ms(40) }
            ParallelAnimation {
                RotationAnimator {
                    id: sunRaysRotAnim
                    from: 45
                    to: 0
                    duration: Motion.themeMorphIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.springCurve
                }
                ScaleAnimator {
                    id: sunRaysScaleAnim
                    from: 0.5
                    to: 1.0
                    duration: Motion.themeMorphIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.springCurve
                }
            }
        }

        onFinished: {
            var activeSlot = root._usingSlotA ? slotA : slotB
            var idleSlot = root._usingSlotA ? slotB : slotA
            root._resetSlot(activeSlot, true)
            root._resetSlot(idleSlot, false)
        }
    }
}
