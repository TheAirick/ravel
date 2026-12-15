import QtQuick
import Ravel.Shell

// Category C: Media & Mini Ravel (§2.6 C).
Column {
    id: mediaRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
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

        SettingsRow {
            objectName: "settingsRow_media_auto_pip"
            title: qsTr("Auto Picture-in-Picture")
            subtitle: qsTr("Pop playing video out when you switch tabs.")
            stacked: mediaRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: mediaRoot.controlsEnabled
            onRowClicked: RavelConfig.setMediaAutoPip(!RavelConfig.mediaAutoPip)

            SettingsToggle {
                objectName: "settingsControl_media_auto_pip"
                currentValue: RavelConfig.mediaAutoPip
                onActivated: function(v) { RavelConfig.setMediaAutoPip(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_media_mini_player"
            title: qsTr("Mini Player in Sidebar")
            subtitle: qsTr("Show what's playing at the bottom of the sidebar.")
            stacked: mediaRoot.stacked
            clickableRow: true
            rowEnabled: mediaRoot.controlsEnabled
            onRowClicked: RavelConfig.setMediaMiniPlayer(!RavelConfig.mediaMiniPlayer)

            SettingsToggle {
                objectName: "settingsControl_media_mini_player"
                currentValue: RavelConfig.mediaMiniPlayer
                onActivated: function(v) { RavelConfig.setMediaMiniPlayer(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_media_mpris"
            title: qsTr("System Media Controls")
            subtitle: qsTr("Use media keys and your desktop's player controls.")
            stacked: mediaRoot.stacked
            clickableRow: true
            rowEnabled: mediaRoot.controlsEnabled
            onRowClicked: RavelConfig.setMediaMpris(!RavelConfig.mediaMpris)

            SettingsToggle {
                objectName: "settingsControl_media_mpris"
                currentValue: RavelConfig.mediaMpris
                onActivated: function(v) { RavelConfig.setMediaMpris(Boolean(v)) }
            }
        }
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
