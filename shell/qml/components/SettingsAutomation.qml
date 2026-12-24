import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Automation & per-Space access settings (RAV-37, RAV-42).
// Plain English, zero technical jargon, responsive down to 280 px split/narrow panes.
SettingsAutomationRows {
    id: automationRoot

    property bool confirmReset: false
    WorkspacesModel {
        id: spacesModel
        tabManager: automationRoot.tabManager
        onCountChanged: automationRoot.refreshSandboxState()
    }

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: automationRoot.confirmReset = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Master Kill Switch & Dedicated Automation Space toggle ----
    SettingsCard {
        groupTitle: qsTr("Local Access")

        Repeater { model: 1; delegate: automationRoot.row_automation_enabled }

        Repeater { model: 1; delegate: automationRoot.row_automation_space_enabled }

        Repeater { model: 1; delegate: automationRoot.row_automation_upload_folders }
    }

    // ---- Per-Space Controls section header ----
    Column {
        id: perSpaceHeader
        objectName: "settingsAutomationPerSpaceHeader"
        width: parent.width
        spacing: 3

        Text {
            objectName: "settingsAutomationPerSpaceTitle"
            width: parent.width
            leftPadding: 2
            text: qsTr("Per-Space Controls")
            textFormat: Text.PlainText
            color: RavelConfig.automationEnabled ? Theme.textPrimary : Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody + 1
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
            wrapMode: Text.WordWrap
        }

        Text {
            objectName: "settingsAutomationPerSpaceSubtitle"
            width: parent.width
            leftPadding: 2
            text: RavelConfig.automationEnabled
                ? qsTr("Choose which of your Spaces scripts and assistants can access.")
                : qsTr("Turn on \"Allow local scripts & assistants\" above to configure per-Space access.")
            textFormat: Text.PlainText
            color: RavelConfig.automationEnabled ? Theme.textSecondary : Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightRegular
            font.hintingPreference: Font.PreferNoHinting
            wrapMode: Text.WordWrap
        }
    }

    // ---- Per-Space Access Controls (collapsed cleanly when master automation is Off) ----
    Column {
        id: perSpaceList
        objectName: "settingsAutomationPerSpaceList"
        visible: RavelConfig.automationEnabled
        width: parent.width
        spacing: Math.max(12, Theme.settingsGroupGap - 8)

        Repeater {
            id: spacesRepeater
            objectName: "settingsAutomationSpacesRepeater"
            model: spacesModel

            delegate: SettingsCard {
                id: card
                required property string workspaceId
                required property string name
                required property string icon
                required property color accent
                required property int tabCount
                required property bool isAutomation
                readonly property alias currentTrust: spaceCard.currentTrust

                SettingsSpaceRows {
                    id: spaceCard
                    host: automationRoot
                    workspaceId: card.workspaceId
                    name: card.name
                    tabCount: card.tabCount
                    isAutomation: card.isAutomation
                }
                objectName: "settingsAutomationSpaceCard_" + workspaceId

                groupTitle: ""

                // Space identity header: soft Space colour wash + dot (or glyph) + bold name + badge + status
                SpaceTintHeader {
                    id: spaceHeader
                    objectName: "settingsAutomationSpaceHeader_" + spaceCard.workspaceId
                    spaceColor: card.accent
                    title: spaceCard.name
                    icon: card.icon
                    dotObjectName: "settingsAutomationSpaceDot_" + spaceCard.workspaceId
                    iconObjectName: "settingsAutomationSpaceIcon_" + spaceCard.workspaceId
                    titleObjectName: "settingsAutomationSpaceName_" + spaceCard.workspaceId

                    Rectangle {
                        id: spaceTypePill
                        objectName: "settingsAutomationSpaceBadge_" + spaceCard.workspaceId
                        visible: spaceHeader.width >= 220
                        Layout.preferredWidth: Math.min(spaceTypeLabel.implicitWidth + 12, Math.max(44, spaceHeader.width * 0.42))
                        Layout.preferredHeight: 19
                        Layout.alignment: Qt.AlignVCenter
                        radius: 9.5
                        color: spaceCard.isAutomation
                            ? Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.16 : 0.12)
                            : Theme.fillMuted
                        border.width: 1
                        border.color: spaceCard.isAutomation
                            ? Theme.withA(Theme.workspaceAccent, 0.30)
                            : Theme.settingsRowDivider

                        Text {
                            id: spaceTypeLabel
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 6
                            anchors.rightMargin: 6
                            horizontalAlignment: Text.AlignHCenter
                            text: spaceCard.isAutomation ? qsTr("Automation Space") : qsTr("Space")
                            textFormat: Text.PlainText
                            color: spaceCard.isAutomation ? Theme.workspaceAccent : Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall - 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }
                    }

                    Text {
                        objectName: "settingsAutomationSpaceStatus_" + spaceCard.workspaceId
                        Layout.alignment: Qt.AlignVCenter
                        text: spaceCard.currentTrust === "full-control"
                            ? qsTr("Full control")
                            : (spaceCard.currentTrust === "read-only"
                                ? qsTr("Read-only")
                                : qsTr("Off"))
                        textFormat: Text.PlainText
                        color: spaceCard.spaceAccessActive ? Theme.workspaceAccent : Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }

                Repeater { model: 1; delegate: spaceCard.trust }

                Repeater { model: 1; delegate: spaceCard.publicWeb }

                Repeater { model: 1; delegate: spaceCard.logins }
                SettingsRow {
                    objectName: "settingsRow_space_sign_out_" + spaceCard.workspaceId
                    visible: spaceCard.showsSignOut
                    title: qsTr("Sign out agents")
                    subtitle: (spaceCard.showsAgentLogins
                            ? qsTr("Signs agents out of every website and deletes their saved logins.")
                            : qsTr("Deletes the saved logins agents had of their own.")) + " "
                        + (automationRoot.ownSandboxedSpace
                            ? qsTr("Your Sandboxed Spaces are signed out too.")
                            : qsTr("Your own logins stay as they are."))
                    captionActionLabel: spaceCard.confirmSignOut ? "" : qsTr("Sign out agents\u2026")
                    stacked: automationRoot.stacked
                    rowEnabled: spaceCard.spaceInteractive && spaceCard.spaceAccessActive
                    onCaptionActionClicked: {
                        spaceCard.signOutResult = ""
                        spaceCard.confirmSignOut = true
                    }
                }

                Item {
                    visible: (spaceCard.showsSignOut && spaceCard.confirmSignOut) || (spaceCard.isAutomation && spaceCard.spaceAccessActive && spaceCard.signOutResult.length > 0)
                    width: parent ? parent.width : 0
                    implicitHeight: visible ? signOutBanner.implicitHeight + 12 : 0
                    height: implicitHeight

                    SettingsBanner {
                        id: signOutBanner
                        objectName: "settingsBanner_space_sign_out_" + spaceCard.workspaceId
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: Theme.settingsRowPadX
                        anchors.rightMargin: Theme.settingsRowPadX
                        anchors.verticalCenter: parent.verticalCenter
                        variant: spaceCard.confirmSignOut ? "warning" : (spaceCard.signOutResult === "failed" ? "danger" : "info")
                        text: spaceCard.confirmSignOut
                            ? spaceCard.signOutQuestion
                            : (spaceCard.signOutResult === "failed"
                                ? qsTr("Agents are signed out in this window, but Ravel couldn't delete their saved logins from this computer. Try again.")
                                : qsTr("Agents are signed out everywhere."))
                        actionLabel: spaceCard.confirmSignOut ? qsTr("Sign out agents") : qsTr("OK")
                        secondaryActionLabel: spaceCard.confirmSignOut ? qsTr("Cancel") : ""
                        onActionClicked: {
                            if (!spaceCard.confirmSignOut) {
                                spaceCard.signOutResult = ""
                                return
                            }
                            spaceCard.confirmSignOut = false
                            spaceCard.signOutResult = AgentSessionStore.signOutAgents() ? "done" : "failed"
                        }
                        onSecondaryActionClicked: spaceCard.confirmSignOut = false
                    }
                }

                Repeater { model: 1; delegate: spaceCard.domains }

            }
        }
    }

    // Two-click footer button: Reset Automation
    Item {
        width: parent.width
        height: 28

        Text {
            id: resetAutoLabel
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: automationRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Automation")
            textFormat: Text.PlainText
            color: automationRoot.confirmReset
                ? Theme.danger
                : (resetAutoMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            opacity: automationRoot.controlsEnabled ? 1.0 : 0.45

            MouseArea {
                id: resetAutoMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: automationRoot.controlsEnabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (automationRoot.confirmReset) {
                        resetConfirmTimer.stop()
                        automationRoot.confirmReset = false
                        RavelConfig.resetCategory("automation")
                    } else {
                        automationRoot.confirmReset = true
                        resetConfirmTimer.restart()
                    }
                }
            }
        }
    }
}
