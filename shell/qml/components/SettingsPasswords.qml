import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Category: Passwords & Autofill (RAV-9).
// Plain-English controls for native password managers with zero technical jargon.
Column {
    id: passwordsRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null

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

    Component.onCompleted: CredentialManager.refreshProviders()

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    SettingsCard {
        objectName: "settingsCard_credentials"
        groupTitle: qsTr("Passwords & Autofill")

        SettingsRow {
            objectName: "settingsRow_credentials_enabled"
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

        SettingsRow {
            objectName: "settingsRow_credentials_provider"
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

        // Quiet live provider status + Refresh button
        Item {
            id: statusRow
            objectName: "settingsRow_credentials_status"
            width: parent ? parent.width : 0
            implicitHeight: statusContent.implicitHeight + 22
            height: implicitHeight

            Rectangle {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                height: 1
                color: Theme.settingsRowDivider
            }

            Column {
                id: statusContent
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                spacing: 8

                RowLayout {
                    width: parent.width
                    spacing: 10

                    Text {
                        objectName: "settingsText_credentialsStatus"
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        text: {
                            if (CredentialManager.indexing)
                                return qsTr("Refreshing saved logins...")
                            var base = String(CredentialManager.providerStatusText || "")
                            var err = String(CredentialManager.lastIndexError || "")
                            if (err.length > 0 && err !== base)
                                return base.length > 0 ? (base + " \u00B7 " + err) : err
                            if (CredentialManager.hasIndex) {
                                var count = Number(CredentialManager.indexedCount)
                                var countText = count === 1
                                    ? qsTr("1 saved login indexed")
                                    : qsTr("%1 saved logins indexed").arg(count)
                                return base.length > 0 ? (base + " \u00B7 " + countText) : countText
                            }
                            return base
                        }
                        color: (!CredentialManager.indexing && String(CredentialManager.lastIndexError || "").length > 0)
                            ? Theme.danger
                            : Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        wrapMode: Text.WordWrap
                        textFormat: Text.PlainText
                    }

                    Rectangle {
                        id: refreshBtn
                        objectName: "settingsButton_refreshCredentials"
                        Layout.preferredWidth: refreshLabel.implicitWidth + 18
                        Layout.preferredHeight: 28
                        Layout.alignment: Qt.AlignVCenter
                        radius: 6
                        color: refreshMouse.pressed
                            ? Theme.fillPressed
                            : (refreshMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: refreshBtn.activeFocus ? Theme.focusRing : Theme.stroke
                        activeFocusOnTab: visible
                        enabled: passwordsRoot.controlsEnabled

                        Keys.onSpacePressed: refreshMouse.triggerRefresh()
                        Keys.onReturnPressed: refreshMouse.triggerRefresh()

                        Text {
                            id: refreshLabel
                            anchors.centerIn: parent
                            text: qsTr("Refresh")
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: refreshMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: passwordsRoot.controlsEnabled
                            cursorShape: Qt.PointingHandCursor
                            function triggerRefresh() {
                                CredentialManager.refreshProviders()
                                CredentialManager.refreshIndex()
                            }
                            onClicked: triggerRefresh()
                        }
                    }
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_credentials_inline_popup"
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

        SettingsRow {
            objectName: "settingsRow_credentials_fill_totp"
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

        // Plain-English privacy note
        Item {
            objectName: "settingsRow_credentials_privacyNote"
            width: parent ? parent.width : 0
            implicitHeight: privacyText.implicitHeight + 20
            height: implicitHeight

            Rectangle {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                height: 1
                color: Theme.settingsRowDivider
            }

            Text {
                id: privacyText
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                text: qsTr("Ravel never saves passwords to disk and only fetches a secret when you explicitly select a login. Press Ctrl+Shift+\\ anytime to open autofill.")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
            }
        }
    }
}
