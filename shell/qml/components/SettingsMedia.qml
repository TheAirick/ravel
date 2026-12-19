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
            title: qsTr("Auto picture-in-picture")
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
            objectName: "settingsRow_media_mpris"
            title: qsTr("System media controls")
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

    // ---- Sidebar Player (RAV-62 §7) ----
    // The five child rows dim while the mini player is off, except Playing Media: its Pauses
    // still matters then. Paused Media and left-paused dim under Don't Keep (nothing paused stays to place).
    SettingsCard {
        groupTitle: qsTr("Sidebar Player")

        SettingsRow {
            objectName: "settingsRow_media_mini_player"
            title: qsTr("Mini player in sidebar")
            subtitle: qsTr("Show what's playing at the bottom of the sidebar.")
            stacked: mediaRoot.stacked
            showDivider: false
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
            objectName: "settingsRow_media_hide_when_watching"
            title: qsTr("Hide while you're watching it")
            subtitle: qsTr("Tuck the player away while its tab is on screen.")
            indent: true
            isNew: true
            stacked: mediaRoot.stacked
            clickableRow: true
            rowEnabled: mediaRoot.controlsEnabled && RavelConfig.mediaMiniPlayer
            onRowClicked: RavelConfig.setMediaHideWhenWatching(!RavelConfig.mediaHideWhenWatching)

            SettingsToggle {
                objectName: "settingsControl_media_hide_when_watching"
                currentValue: RavelConfig.mediaHideWhenWatching
                onActivated: function(v) { RavelConfig.setMediaHideWhenWatching(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_media_playing_elsewhere"
            title: qsTr("Playing media")
            subtitle: qsTr("When you switch to another Space.")
            indent: true
            isNew: true
            stacked: mediaRoot.stacked
            rowEnabled: mediaRoot.controlsEnabled

            SettingsDropdown {
                objectName: "settingsControl_media_playing_elsewhere"
                clampContainer: mediaRoot.clampContainer
                minButtonWidth: 0
                popupMinWidth: 300
                detailLines: 2
                currentValue: RavelConfig.mediaPlayingElsewhere
                model: [
                    { value: "follow", label: qsTr("Follows Me"),
                      detail: qsTr("Keeps playing. The player shows it everywhere and funnels to its Space.") },
                    { value: "stay", label: qsTr("Stays in Its Space"),
                      detail: qsTr("Keeps playing. The player shows it only in its own Space.") },
                    { value: "pause", label: qsTr("Pauses"),
                      detail: qsTr("Leaving the Space pauses it. Picture-in-Picture keeps playing.") }
                ]
                onActivated: function(v) { RavelConfig.setMediaPlayingElsewhere(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_media_paused_elsewhere"
            title: qsTr("Paused media")
            subtitle: qsTr("Videos you paused, even after their tab goes to sleep.")
            indent: true
            isNew: true
            stacked: mediaRoot.stacked
            rowEnabled: mediaRoot.controlsEnabled && RavelConfig.mediaMiniPlayer
                && RavelConfig.mediaKeepPaused !== "off"

            SettingsSegmented {
                objectName: "settingsControl_media_paused_elsewhere"
                clampContainer: mediaRoot.clampContainer
                currentValue: RavelConfig.mediaPausedElsewhere
                model: [
                    { value: "stay", label: qsTr("Stays in Its Space") },
                    { value: "follow", label: qsTr("Follows Me") }
                ]
                onActivated: function(v) { RavelConfig.setMediaPausedElsewhere(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_media_left_paused"
            title: qsTr("Paused videos you switch away from")
            subtitle: qsTr("Keep paused videos in the sidebar player stack when you switch away or play another video.")
            indent: true
            isNew: true
            stacked: mediaRoot.stacked
            rowEnabled: mediaRoot.controlsEnabled && RavelConfig.mediaMiniPlayer
                && RavelConfig.mediaKeepPaused !== "off"

            SettingsSegmented {
                objectName: "settingsControl_media_left_paused"
                clampContainer: mediaRoot.clampContainer
                currentValue: RavelConfig.mediaLeftPaused
                model: [
                    { value: "show", label: qsTr("Show a player") },
                    { value: "hide", label: qsTr("Hide them") }
                ]
                onActivated: function(v) { RavelConfig.setMediaLeftPaused(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_media_keep_paused"
            title: qsTr("Keep paused media")
            subtitle: qsTr("So you can pick up where you left off.")
            indent: true
            isNew: true
            stacked: mediaRoot.stacked
            rowEnabled: mediaRoot.controlsEnabled && RavelConfig.mediaMiniPlayer

            SettingsDropdown {
                objectName: "settingsControl_media_keep_paused"
                clampContainer: mediaRoot.clampContainer
                minButtonWidth: 0
                currentValue: RavelConfig.mediaKeepPaused
                model: [
                    { value: "dismissed", label: qsTr("Until Dismissed") },
                    { value: "1h", label: qsTr("For 1 Hour") },
                    { value: "1d", label: qsTr("For 1 Day") },
                    { value: "off", label: qsTr("Don't Keep") }
                ]
                onActivated: function(v) { RavelConfig.setMediaKeepPaused(String(v)) }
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
