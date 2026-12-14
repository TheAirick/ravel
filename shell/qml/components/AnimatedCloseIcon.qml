import QtQuick
import Ravel.Shell

// Close ("×") <-> Unload ("–") rotation morph icon (RAV-34 §6.10).
// Swaps back to static Wonder close/minus glyphs at rest so translucent ink never double-blends.
Item {
    id: root

    property string mode: "close"      // "close" | "minus"
    property int opticalSize: 20
    property color color: Theme.iconPrimary
    property bool hovered: false
    property bool pressed: false

    property bool _ready: false
    property real progress: 0.0
    readonly property string text: mode === "minus" ? "\u2013" : "\u00D7"
    readonly property bool animating: progressAnim.running
    readonly property string visualState: mode === "minus" ? "minus" : "close"
    readonly property bool _showProxy: progressAnim.running || (progress > 0.001 && progress < 0.999)

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    Component.onCompleted: {
        progress = mode === "minus" ? 1.0 : 0.0
        _ready = true
    }

    function snapToRest() {
        progressAnim.stop()
        progress = mode === "minus" ? 1.0 : 0.0
    }

    onModeChanged: {
        var dest = mode === "minus" ? 1.0 : 0.0
        if (!_ready || Motion.reducedMotion) {
            progressAnim.stop()
            progress = dest
            return
        }
        progressAnim.stop()
        progressAnim.from = progress
        progressAnim.to = dest
        progressAnim.duration = Motion.ms(160)
        progressAnim.restart()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    NumberAnimation {
        id: progressAnim
        target: root
        property: "progress"
        duration: Motion.ms(160)
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.easeInOutCurve
    }

    WonderIcon {
        anchors.centerIn: parent
        visible: !root._showProxy
        name: root.progress >= 0.5 ? "minus" : "close"
        opticalSize: root.opticalSize
        color: root.color
    }

    Item {
        anchors.fill: parent
        visible: root._showProxy

        Rectangle {
            anchors.centerIn: parent
            width: Math.round(root.opticalSize * 9 / 16)
            height: 1.35
            radius: 0.675
            antialiasing: true
            color: root.color
            rotation: 45 * (1.0 - root.progress)
        }

        Rectangle {
            anchors.centerIn: parent
            width: Math.round(root.opticalSize * 9 / 16)
            height: 1.35
            radius: 0.675
            antialiasing: true
            color: root.color
            rotation: -45 * (1.0 - root.progress)
        }
    }
}
