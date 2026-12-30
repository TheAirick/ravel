import QtQuick
import QtQuick.Controls
import Ravel.Shell

// RAV-71 Privacy & built-in ad, tracker, and cookie-banner blocking Settings page.
SettingsPrivacyRows {
    id: privacyRoot

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    property bool confirmingClear: false
    property string confirmingSite: ""
    property string resultText: ""

    Connections {
        target: privacyRoot.tabManager
        function onBrowsingDataClearFinished(success) {
            privacyRoot.resultText = success ? qsTr("Browsing data cleared.") : qsTr("Some data could not be cleared. Try again.")
        }
    }

    SettingsCard {
        groupTitle: qsTr("Browsing data")
        SettingsRow {
            objectName: "settingsClearBrowsingData"
            title: qsTr("Clear browsing data")
            subtitle: qsTr("Remove all history, closed and archived tabs, cookies, site data, permissions, cached files and download records. This signs you out. Files you downloaded stay on your computer.")
            subtitleInFull: true
            captionActionLabel: privacyRoot.confirmingClear ? qsTr("Click again to clear everything") : qsTr("Clear browsing data")
            onCaptionActionClicked: {
                if (!privacyRoot.confirmingClear) {
                    privacyRoot.confirmingClear = true
                    return
                }
                privacyRoot.confirmingClear = false
                privacyRoot.resultText = privacyRoot.tabManager.clearBrowsingData()
                    ? qsTr("Clearing browsing data…") : qsTr("Some data could not be cleared. Try again.")
            }
        }
        SettingsRow {
            title: qsTr("Forget this site")
            subtitle: qsTr("Enter a full site address to remove its history, cookies, permissions and site data. Some security and sign-in settings can only be cleared for all sites.")
            subtitleInFull: true
            stacked: true
            captionActionLabel: !siteAddress.text.trim() ? "" : privacyRoot.confirmingSite === siteAddress.text
                ? qsTr("Click again to forget this site") : qsTr("Forget this site")
            onCaptionActionClicked: {
                if (privacyRoot.confirmingSite !== siteAddress.text) {
                    privacyRoot.confirmingSite = siteAddress.text
                    return
                }
                privacyRoot.resultText = privacyRoot.tabManager.forgetOrigin(siteAddress.text)
                    ? qsTr("Site data removed.") : qsTr("Could not forget this site. Check the address and try again.")
                siteAddress.clear()
            }
            TextField {
                id: siteAddress
                objectName: "settingsForgetSiteAddress"
                placeholderText: qsTr("https://example.com")
                onTextChanged: privacyRoot.confirmingSite = ""
            }
        }
        SettingsRow {
            visible: privacyRoot.resultText.length > 0
            title: privacyRoot.resultText
        }
    }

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
