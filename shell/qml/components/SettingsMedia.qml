import QtQuick
import Ravel.Shell

// Category C: Media & Mini Ravel (§2.6 C).
SettingsMediaRows {
    id: mediaRoot

    property bool confirmReset: false

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: mediaRoot.confirmReset = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Media ----
    SettingsCard {
        groupTitle: qsTr("Media")

        Repeater { model: 1; delegate: mediaRoot.row_media_auto_pip }

        Repeater { model: 1; delegate: mediaRoot.row_media_mpris }
    }

    // ---- Sidebar Player (RAV-62 §7) ----
    // The five child rows dim while the mini player is off, except Playing Media: its Pauses
    // still matters then. Paused Media and left-paused dim under Don't Keep (nothing paused stays to place).
    SettingsCard {
        groupTitle: qsTr("Sidebar Player")

        Repeater { model: 1; delegate: mediaRoot.row_media_mini_player }

        Repeater { model: 1; delegate: mediaRoot.row_media_hide_when_watching }

        Repeater { model: 1; delegate: mediaRoot.row_media_playing_elsewhere }

        Repeater { model: 1; delegate: mediaRoot.row_media_paused_elsewhere }

        Repeater { model: 1; delegate: mediaRoot.row_media_left_paused }

        Repeater { model: 1; delegate: mediaRoot.row_media_keep_paused }
    }

    // Two-click footer reset button
    Item {
        width: parent.width
        height: 28

        Text {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: mediaRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Media")
            color: mediaRoot.confirmReset
                ? Theme.danger
                : (resetMediaMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            opacity: mediaRoot.controlsEnabled ? 1.0 : 0.45

            MouseArea {
                id: resetMediaMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: mediaRoot.controlsEnabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (mediaRoot.confirmReset) {
                        resetConfirmTimer.stop()
                        mediaRoot.confirmReset = false
                        RavelConfig.resetCategory("page:media")
                    } else {
                        mediaRoot.confirmReset = true
                        resetConfirmTimer.restart()
                    }
                }
            }
        }
    }
}
