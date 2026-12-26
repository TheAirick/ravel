import QtQuick
import QtQuick.Layouts
import Ravel.Shell

SettingsRows {
    id: passwordsRoot

    readonly property string autoDetectedName: String(CredentialManager.autoDetectedProviderName || "")
    readonly property var providerDropdownModel: {
        var autoLabel = autoDetectedName.length > 0
            ? qsTr("Auto (%1)").arg(autoDetectedName)
            : qsTr("Auto (None detected)")
        var autoDetail = autoDetectedName.length > 0
            ? qsTr("Automatically uses %1").arg(autoDetectedName)
            : qsTr("Picks the first installed password manager")
        return [
            { value: "auto", label: autoLabel, detail: autoDetail },
            { value: "1password", label: qsTr("1Password"), detail: qsTr("1Password CLI (op) with Desktop App integration") },
            { value: "secret-service", label: qsTr("Linux Secret Store"), detail: qsTr("GNOME Keyring or KWallet") },
            { value: "bitwarden", label: qsTr("Bitwarden"), detail: qsTr("Bitwarden CLI (rbw)") },
            { value: "keepassxc", label: qsTr("KeePassXC"), detail: qsTr("KeePassXC command-line helper") },
            { value: "pass", label: qsTr("pass"), detail: qsTr("Standard Unix password store") },
            { value: "none", label: qsTr("Off"), detail: qsTr("Do not connect to any password manager") }
        ]
    }

    readonly property Component row_credentials_enabled: SettingsRow {
        objectName: "settingsRow_credentials_enabled"
        showHelpInSearch: true
        title: qsTr("Enable password autofill")
        subtitle: qsTr("Offer saved logins and verification codes from your password manager.")
        stacked: passwordsRoot.stacked
        showDivider: false
        clickableRow: true
        rowEnabled: passwordsRoot.controlsEnabled
        onRowClicked: RavelConfig.setCredentialsEnabled(!RavelConfig.credentialsEnabled)

        SettingsToggle {
            objectName: "settingsControl_credentials_enabled"
            enabled: passwordsRoot.controlsEnabled
            currentValue: RavelConfig.credentialsEnabled
            onActivated: function(val) {
                RavelConfig.setCredentialsEnabled(Boolean(val))
            }
        }
    }

    readonly property Component row_credentials_provider: SettingsRow {
        objectName: "settingsRow_credentials_provider"
        showHelpInSearch: true
        title: qsTr("Password manager")
        subtitle: qsTr("Choose where Ravel looks up saved logins when you ask to fill a form.")
        stacked: passwordsRoot.stacked
        showDivider: true
        rowEnabled: passwordsRoot.controlsEnabled && RavelConfig.credentialsEnabled

        SettingsDropdown {
            objectName: "settingsControl_credentials_provider"
            clampContainer: passwordsRoot.clampContainer
            enabled: passwordsRoot.controlsEnabled && RavelConfig.credentialsEnabled
            model: passwordsRoot.providerDropdownModel
            currentValue: RavelConfig.credentialsProvider
            onActivated: function(val) {
                RavelConfig.setCredentialsProvider(String(val))
            }
        }
    }

    readonly property Component row_credentials_inline_popup: SettingsRow {
        objectName: "settingsRow_credentials_inline_popup"
        showHelpInSearch: true
        title: qsTr("Show autofill dropdown on login fields")
        subtitle: qsTr("Open a dropdown under login, password, and verification fields when you click them.")
        stacked: passwordsRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: passwordsRoot.controlsEnabled && RavelConfig.credentialsEnabled
        onRowClicked: RavelConfig.setCredentialsInlinePopup(!RavelConfig.credentialsInlinePopup)

        SettingsToggle {
            objectName: "settingsControl_credentials_inline_popup"
            enabled: passwordsRoot.controlsEnabled && RavelConfig.credentialsEnabled
            currentValue: RavelConfig.credentialsInlinePopup
            onActivated: function(val) {
                RavelConfig.setCredentialsInlinePopup(Boolean(val))
            }
        }
    }

    readonly property Component row_credentials_fill_totp: SettingsRow {
        objectName: "settingsRow_credentials_fill_totp"
        showHelpInSearch: true
        title: qsTr("Offer one-time codes (2FA)")
        subtitle: qsTr("Show a quick Fill Code button when a saved login includes a one-time code.")
        stacked: passwordsRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: passwordsRoot.controlsEnabled && RavelConfig.credentialsEnabled
        onRowClicked: RavelConfig.setCredentialsFillTotp(!RavelConfig.credentialsFillTotp)

        SettingsToggle {
            objectName: "settingsControl_credentials_fill_totp"
            enabled: passwordsRoot.controlsEnabled && RavelConfig.credentialsEnabled
            currentValue: RavelConfig.credentialsFillTotp
            onActivated: function(val) {
                RavelConfig.setCredentialsFillTotp(Boolean(val))
            }
        }
    }
}
