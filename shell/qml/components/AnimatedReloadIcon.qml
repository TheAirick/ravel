import QtQuick
import Ravel.Shell

// Reload / Stop icon with click impulse spin, 120fps render-thread load loop,
// hover-to-stop crossfade, and deterministic forward coast-to-upright settle (RAV-34 §6.3).
Item {
    id: root

    property int opticalSize: 16
    property color color: Theme.iconPrimary
    property bool loading: false
    property bool hovered: false
    property bool pressed: false

    property double _loopStartMs: 0

    readonly property bool spinning: loopAnim.running
    readonly property real angle: spinner.rotation
    readonly property bool showingStop: Motion.reducedMotion ? loading : (loading && hovered)
    readonly property bool animating: impulseAnim.running
        || loopAnim.running
        || settleAnim.running
        || spinnerOpacityAnim.running
        || stopOpacityAnim.running
        || stopScaleAnim.running
    readonly property string visualState: {
        if (loading)
            return showingStop ? "loading-stop" : (spinning ? "loading-spin" : "loading")
        if (settleAnim.running)
            return "settling"
        if (impulseAnim.running)
            return "impulse"
        return "idle"
    }

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function impulse() {
        if (Motion.reducedMotion || loading)
            return
        settleAnim.stop()
        loopAnim.stop()
        spinner.rotation = 0
        impulseAnim.restart()
    }

    function snapToRest() {
        impulseAnim.stop()
        loopAnim.stop()
        settleAnim.stop()
        spinner.rotation = 0
        spinner.opacity = showingStop ? 0.0 : 1.0
        stopGlyph.opacity = showingStop ? 1.0 : 0.0
        stopGlyph.scale = showingStop ? 1.0 : 0.7
    }

    function _startLoadLoop() {
        if (Motion.reducedMotion || !loading)
            return
        settleAnim.stop()
        spinner.rotation = 0
        _loopStartMs = Date.now()
        loopAnim.restart()
    }

    function _settleFromLoop() {
        var wasRunning = loopAnim.running
        loopAnim.stop()
        if (Motion.reducedMotion || !wasRunning) {
            spinner.rotation = 0
            return
        }
        var elapsed = Math.max(0, Date.now() - _loopStartMs)
        var a = ((elapsed / Motion.iconLoopPeriod) * 360.0) % 360.0
        if (a < 1.0 || a > 359.0) {
            spinner.rotation = 0
            return
        }
        spinner.rotation = a
        var remaining = 360.0 - a
        settleRotAnim.from = a
        settleRotAnim.to = 360.0
        settleRotAnim.duration = Math.max(Motion.ms(120), Math.round((remaining / 360.0) * Motion.iconSettleMax))
        settleAnim.restart()
    }

    onLoadingChanged: {
        if (Motion.reducedMotion) {
            snapToRest()
            return
        }
        if (loading) {
            if (!impulseAnim.running)
                _startLoadLoop()
        } else {
            _settleFromLoop()
        }
    }

    Component.onCompleted: {
        if (loading && !Motion.reducedMotion)
            _startLoadLoop()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
            else if (root.loading)
                root._startLoadLoop()
        }
    }

    Item {
        id: spinner
        anchors.centerIn: parent
        width: root.opticalSize
        height: root.opticalSize
        transformOrigin: Item.Center
        opacity: root.showingStop ? 0.0 : 1.0

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                id: spinnerOpacityAnim
                duration: root.showingStop ? Motion.iconFadeOut : Motion.iconHoverReturn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "refresh"
            opticalSize: root.opticalSize
            color: root.color
        }
    }

    Item {
        id: stopGlyph
        anchors.centerIn: parent
        width: root.opticalSize
        height: root.opticalSize
        transformOrigin: Item.Center
        opacity: root.showingStop ? 1.0 : 0.0
        scale: root.showingStop ? 1.0 : 0.7

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                id: stopOpacityAnim
                duration: root.showingStop ? Motion.iconFadeIn : Motion.iconHoverReturn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        Behavior on scale {
            enabled: !Motion.reducedMotion
            ScaleAnimator {
                id: stopScaleAnim
                duration: root.showingStop ? Motion.iconPop : Motion.iconHoverReturn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.showingStop ? Motion.popCurve : Motion.emilEaseOut
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "close"
            opticalSize: root.opticalSize
            color: root.color
        }
    }

    SequentialAnimation {
        id: impulseAnim
        RotationAnimator {
            target: spinner
            from: 0
            to: 360
            duration: Motion.iconSpin
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
        PropertyAction {
            target: spinner
            property: "rotation"
            value: 0
        }
        onFinished: {
            if (root.loading && !Motion.reducedMotion)
                root._startLoadLoop()
        }
    }

    RotationAnimator {
        id: loopAnim
        target: spinner
        from: 0
        to: 360
        duration: Motion.iconLoopPeriod
        loops: Animation.Infinite
        easing.type: Easing.Linear
        running: false
    }

    SequentialAnimation {
        id: settleAnim
        RotationAnimator {
            id: settleRotAnim
            target: spinner
            from: 0
            to: 360
            duration: Motion.iconSettleMax
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        PropertyAction {
            target: spinner
            property: "rotation"
            value: 0
        }
    }
}
