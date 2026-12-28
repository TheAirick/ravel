import QtQuick
import Ravel.Shell

// Category D: Fallback Browser (§2.6 D & §3.9).
SettingsFallbackRows {
    id: fallbackRoot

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
    SettingsResetFooter {
        label: qsTr("Reset Fallback Browser")
        category: "fallback"
        enabledState: fallbackRoot.controlsEnabled
        onResetTriggered: fallbackRoot.customCommandOpen = false
    }
}
