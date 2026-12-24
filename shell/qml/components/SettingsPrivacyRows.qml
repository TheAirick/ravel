import QtQuick
import Ravel.Shell

SettingsRows {
    id: privacyRoot

    readonly property Component row_privacy_block_ads_and_trackers: SettingsRow {
        objectName: "settingsRow_privacy_block_ads_and_trackers"
        showHelpInSearch: true
        title: qsTr("Block ads and trackers")
        subtitle: qsTr("Blocks ads and tracking scripts as pages load. Reload an open page to update it.")
        infoTip: qsTr("Uses built-in block lists stored offline on your device. No requests leave your computer.")
        stacked: privacyRoot.stacked
        showDivider: false
        clickableRow: true
        rowEnabled: privacyRoot.controlsEnabled
        onRowClicked: RavelConfig.setPrivacyBlockAdsAndTrackers(!RavelConfig.privacyBlockAdsAndTrackers)

        SettingsToggle {
            objectName: "settingsControl_privacy_block_ads_and_trackers"
            enabled: privacyRoot.controlsEnabled
            currentValue: RavelConfig.privacyBlockAdsAndTrackers
            onActivated: function(val) {
                RavelConfig.setPrivacyBlockAdsAndTrackers(Boolean(val))
            }
        }
    }

    readonly property Component row_privacy_hide_cookie_popups: SettingsRow {
        objectName: "settingsRow_privacy_hide_cookie_popups"
        showHelpInSearch: true
        title: qsTr("Hide cookie pop-ups")
        subtitle: qsTr("Hides cookie consent banners on websites that show them.")
        infoTip: qsTr("Applies a built-in cookie notice list locally to keep consent banners out of your way.")
        stacked: privacyRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: privacyRoot.controlsEnabled
        onRowClicked: RavelConfig.setPrivacyHideCookiePopups(!RavelConfig.privacyHideCookiePopups)

        SettingsToggle {
            objectName: "settingsControl_privacy_hide_cookie_popups"
            enabled: privacyRoot.controlsEnabled
            currentValue: RavelConfig.privacyHideCookiePopups
            onActivated: function(val) {
                RavelConfig.setPrivacyHideCookiePopups(Boolean(val))
            }
        }
    }

    readonly property Component row_privacy_update_lists_daily: SettingsRow {
        objectName: "settingsRow_privacy_update_lists_daily"
        showHelpInSearch: true
        title: qsTr("Update block lists daily")
        subtitle: qsTr("Checks for fresher block lists once a day. Off by default — built-in lists update whenever Ravel does.")
        infoTip: qsTr("Off by default so Ravel makes zero network calls for blocking rules. Turn this on for daily updates between releases.")
        stacked: privacyRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: privacyRoot.controlsEnabled
        onRowClicked: RavelConfig.setPrivacyUpdateListsDaily(!RavelConfig.privacyUpdateListsDaily)

        SettingsToggle {
            objectName: "settingsControl_privacy_update_lists_daily"
            enabled: privacyRoot.controlsEnabled
            currentValue: RavelConfig.privacyUpdateListsDaily
            onActivated: function(val) {
                RavelConfig.setPrivacyUpdateListsDaily(Boolean(val))
            }
        }
    }

    readonly property Component row_privacy_allowed_sites: SettingsRow {
        objectName: "settingsRow_privacy_allowed_sites"
        showHelpInSearch: true
        title: qsTr("Allowed sites")
        subtitle: qsTr("Websites listed here load ads, trackers, and cookie banners normally.")
        infoTip: qsTr("You can also turn blocking off for the site you are viewing from its address bar controls.")
        stacked: true
        showDivider: false
        rowEnabled: privacyRoot.controlsEnabled

        SettingsDomainChips {
            objectName: "settingsControl_privacy_allowed_sites"
            enabled: privacyRoot.controlsEnabled
            privacySiteMode: true
            domains: RavelConfig.privacyAllowedSites
            placeholderText: qsTr("example.com or localhost")
            emptyText: qsTr("No allowed sites yet. Add a domain here, or use Site Controls in the address bar.")
            invalidErrorText: qsTr("Enter a valid domain like example.com (no wildcards)")
            onDomainAdded: function(site) {
                RavelConfig.setPrivacySiteAllowed(site, true)
            }
            onDomainRemoved: function(site) {
                RavelConfig.setPrivacySiteAllowed(site, false)
            }
        }
    }
}
