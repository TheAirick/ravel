import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Category: Passwords & Autofill (RAV-9).
// Plain-English controls for native password managers with zero technical jargon.
SettingsPasswordsRows {
    id: passwordsRoot

    Component.onCompleted: CredentialManager.refreshProviders()

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    SettingsCard {
        objectName: "settingsCard_credentials"
        groupTitle: qsTr("Passwords & Autofill")

        Repeater { model: 1; delegate: passwordsRoot.row_credentials_enabled }

        Repeater { model: 1; delegate: passwordsRoot.row_credentials_provider }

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
                            if (err.length > 0) // instead of "1Password ready", not after it
                                return err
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

        Repeater { model: 1; delegate: passwordsRoot.row_credentials_inline_popup }

        Repeater { model: 1; delegate: passwordsRoot.row_credentials_fill_totp }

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
