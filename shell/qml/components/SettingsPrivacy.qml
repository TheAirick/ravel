import QtQuick
import Ravel.Shell

// RAV-71 Privacy & built-in ad, tracker, and cookie-banner blocking Settings page.
SettingsPrivacyRows {
    id: privacyRoot

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Blocking rules ----
    SettingsCard {
        objectName: "settingsCard_privacy_blocking"
        groupTitle: qsTr("Blocking")

        Repeater { model: 1; delegate: privacyRoot.row_privacy_block_ads_and_trackers }

        Repeater { model: 1; delegate: privacyRoot.row_privacy_hide_cookie_popups }

        Repeater { model: 1; delegate: privacyRoot.row_privacy_update_lists_daily }
    }

    // ---- Per-site allow list ----
    SettingsCard {
        objectName: "settingsCard_privacy_allowed_sites"
        groupTitle: qsTr("Allowed sites")

        Repeater { model: 1; delegate: privacyRoot.row_privacy_allowed_sites }
    }

    SettingsResetFooter {
        label: qsTr("Reset Privacy defaults")
        category: "page:privacy"
        enabledState: privacyRoot.controlsEnabled
    }
}
