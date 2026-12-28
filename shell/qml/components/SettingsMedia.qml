import QtQuick
import Ravel.Shell

// Category C: Media & Mini Ravel (§2.6 C).
SettingsMediaRows {
    id: mediaRoot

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
    SettingsResetFooter {
        label: qsTr("Reset Media")
        category: "page:media"
        enabledState: mediaRoot.controlsEnabled
    }
}
