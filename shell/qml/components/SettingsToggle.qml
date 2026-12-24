import QtQuick
import Ravel.Shell

// Pill switch toggle (36x20 default, knob 16 px white with subtle shadow, Space toggles, §2.5).
Item {
    id: toggle

    property bool currentValue: false

    signal activated(bool value)

    function activate(val) {
        activated(Boolean(val))
    }

    function flip() {
        if (!enabled)
            return
        activated(!currentValue)
    }

    implicitWidth: Theme.settingsToggleW
    implicitHeight: Theme.settingsToggleH
    width: implicitWidth
    height: implicitHeight
    activeFocusOnTab: true

    Accessible.role: Accessible.CheckBox
    Accessible.name: {
        for (var p = parent; p; p = p.parent) {
            if (p.displayTitle !== undefined)
                return p.displayTitle
        }
        return ""
    }
    Accessible.checked: currentValue
    Accessible.onPressAction: flip()

    Keys.onSpacePressed: flip()
    Keys.onReturnPressed: flip()

    // Focus ring
    Rectangle {
        visible: toggle.activeFocus
        anchors.fill: parent
        anchors.margins: -3
        radius: (height) / 2
        color: "transparent"
        border.width: 2
        border.color: Theme.focusRing
    }

    Rectangle {
        id: track
        anchors.fill: parent
        radius: height / 2
        color: toggle.currentValue ? Theme.workspaceAccent : Theme.fillStrong

        Behavior on color {
            ColorAnimation {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        // Subtle knob shadow
        Rectangle {
            width: knob.width
            height: knob.height
            radius: knob.radius
            x: knob.x
            y: knob.y + 1
            color: Qt.rgba(0, 0, 0, 0.18)
        }

        Rectangle {
            id: knob
            width: Math.max(14, track.height - 4)
            height: width
            radius: width / 2
            y: 2
            x: toggle.currentValue ? (track.width - width - 2) : 2
            color: "#FFFFFF"

            Behavior on x {
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }
    }

    MouseArea {
        anchors.fill: parent
        enabled: toggle.enabled
        cursorShape: Qt.PointingHandCursor
        onClicked: toggle.flip()
    }
}
