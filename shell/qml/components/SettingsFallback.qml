import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Category D: Fallback Browser (§2.6 D & §3.9).
SettingsFallbackRows {
    id: fallbackRoot

    property bool confirmReset: false

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: fallbackRoot.confirmReset = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Browser group ----
    SettingsCard {
        groupTitle: qsTr("Browser")

        Repeater { model: 1; delegate: fallbackRoot.row_fallback_browser }

        // Inline Custom Command editor (visible when user picks "Custom command…")
        Repeater { model: 1; delegate: fallbackRoot.row_fallback_custom_command }

        Repeater { model: 1; delegate: fallbackRoot.row_fallback_auto_redirect }
    }

    // ---- Sites group ----
    SettingsCard {
        groupTitle: qsTr("Sites")

        Repeater { model: 1; delegate: fallbackRoot.row_fallback_domains }
    }

    // Two-click footer reset button
    Item {
        width: parent.width
        height: 28

        Text {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: fallbackRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Fallback Browser")
            color: fallbackRoot.confirmReset
                ? Theme.danger
                : (resetFbMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            opacity: fallbackRoot.controlsEnabled ? 1.0 : 0.45

            MouseArea {
                id: resetFbMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: fallbackRoot.controlsEnabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (fallbackRoot.confirmReset) {
                        resetConfirmTimer.stop()
                        fallbackRoot.confirmReset = false
                        fallbackRoot.customCommandOpen = false
                        RavelConfig.resetCategory("fallback")
                    } else {
                        fallbackRoot.confirmReset = true
                        resetConfirmTimer.restart()
                    }
                }
            }
        }
    }
}
