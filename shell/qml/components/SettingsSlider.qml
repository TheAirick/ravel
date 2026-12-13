import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Controlled slider with default-value tick, tabular readout pill, keyboard stepping,
// double-click reset, and live Binding restoration (§2.5).
Item {
    id: slider

    property real sourceValue: 0
    property real minValue: 0
    property real maxValue: 100
    property real stepSize: 1
    property real defaultValue: 0
    property real displayMultiplier: 1.0
    property string suffix: ""
    property bool integerOutput: false

    // Controlled state: local value during drag, restored to sourceValue binding on release
    property real displayValue: sourceValue
    property bool interacting: false
    readonly property real currentValue: sourceValue

    signal activated(real value)

    function activate(val) {
        var clamped = clampAndSnap(Number(val))
        activated(clamped)
    }

    function clampAndSnap(raw) {
        var c = Math.max(minValue, Math.min(maxValue, raw))
        if (stepSize > 0)
            c = Math.round((c - minValue) / stepSize) * stepSize + minValue
        c = Math.max(minValue, Math.min(maxValue, c))
        return integerOutput ? Math.round(c) : Math.round(c * 100.0) / 100.0
    }

    function ratioFor(val) {
        var span = maxValue - minValue
        if (span <= 0)
            return 0
        return Math.max(0, Math.min(1, (val - minValue) / span))
    }

    function stepBy(deltaSteps) {
        if (!enabled)
            return
        var next = clampAndSnap(sourceValue + deltaSteps * stepSize)
        activated(next)
    }

    Binding on displayValue {
        value: slider.sourceValue
        when: !slider.interacting
        restoreMode: Binding.RestoreBindingOrValue
    }

    implicitWidth: 220
    implicitHeight: 28
    width: parent ? Math.min(parent.width, 280) : 220
    height: 28
    activeFocusOnTab: enabled

    Keys.onLeftPressed: stepBy(-1)
    Keys.onRightPressed: stepBy(1)
    Keys.onDownPressed: stepBy(-1)
    Keys.onUpPressed: stepBy(1)
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_PageUp) {
            stepBy(10)
            event.accepted = true
        } else if (event.key === Qt.Key_PageDown) {
            stepBy(-10)
            event.accepted = true
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 10

        Item {
            id: trackHit
            Layout.fillWidth: true
            Layout.minimumWidth: 80
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter

            readonly property real padX: 9
            readonly property real usableW: Math.max(1, width - 2 * padX)
            readonly property real knobCenterX: padX + slider.ratioFor(slider.displayValue) * usableW
            readonly property real defaultCenterX: padX + slider.ratioFor(slider.defaultValue) * usableW

            // Focus ring around slider track
            Rectangle {
                visible: slider.activeFocus
                anchors.fill: parent
                anchors.margins: -2
                radius: 8
                color: "transparent"
                border.width: 2
                border.color: Theme.focusRing
            }

            // Track background
            Rectangle {
                id: trackBg
                x: trackHit.padX
                anchors.verticalCenter: parent.verticalCenter
                width: trackHit.usableW
                height: 4
                radius: 2
                color: Theme.inkA(0.12)

                // Filled track
                Rectangle {
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: Math.max(0, Math.min(parent.width, trackHit.knobCenterX - trackHit.padX))
                    radius: 2
                    color: Theme.workspaceAccent
                }
            }

            // 2 px default value dot
            Rectangle {
                width: 2
                height: 2
                radius: 1
                x: Math.round(trackHit.defaultCenterX - 1)
                anchors.verticalCenter: parent.verticalCenter
                color: Theme.inkA(0.45)
            }

            // Handle (16 px default, 18 px on hover/drag)
            Rectangle {
                id: handle
                readonly property int sz: (trackMouse.containsMouse || slider.interacting) ? 18 : 16
                width: sz
                height: sz
                radius: sz / 2
                x: Math.round(trackHit.knobCenterX - sz / 2)
                anchors.verticalCenter: parent.verticalCenter
                color: "#FFFFFF"
                border.width: 1
                border.color: Theme.inkA(0.20)
            }

            MouseArea {
                id: trackMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: slider.enabled
                preventStealing: true
                cursorShape: Qt.PointingHandCursor

                function updateFromX(mx) {
                    var ratio = Math.max(0, Math.min(1, (mx - trackHit.padX) / trackHit.usableW))
                    var val = slider.clampAndSnap(slider.minValue + ratio * (slider.maxValue - slider.minValue))
                    slider.displayValue = val
                    slider.activated(val)
                }

                onPressed: function(mouse) {
                    slider.interacting = true
                    updateFromX(mouse.x)
                }
                onPositionChanged: function(mouse) {
                    if (pressed)
                        updateFromX(mouse.x)
                }
                onReleased: slider.interacting = false
                onCanceled: slider.interacting = false
                onDoubleClicked: {
                    slider.interacting = false
                    slider.activated(slider.clampAndSnap(slider.defaultValue))
                }
            }
        }

        // Tabular readout pill (min W 44)
        Rectangle {
            Layout.preferredWidth: Math.max(44, readoutText.implicitWidth + 12)
            Layout.preferredHeight: 22
            Layout.alignment: Qt.AlignVCenter
            radius: 6
            color: Theme.fillMuted

            Text {
                id: readoutText
                anchors.centerIn: parent
                text: Math.round(slider.displayValue * slider.displayMultiplier) + slider.suffix
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.features: ({ "tnum": 1 })
                font.hintingPreference: Font.PreferNoHinting
            }
        }
    }
}
