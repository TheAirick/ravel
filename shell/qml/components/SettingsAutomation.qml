import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Automation & per-Space access settings (RAV-37, RAV-42).
// Plain English, zero technical jargon, responsive down to 280 px split/narrow panes.
SettingsAutomationRows {
    id: automationRoot

    WorkspacesModel {
        id: spacesModel
        tabManager: automationRoot.tabManager
        onCountChanged: automationRoot.refreshSandboxState()
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    property var pendingPolicy: null
    function reviewPolicy() {
        pendingPolicy = RavelConfig.localReviews().find(item => item.group === "automation") || null
    }
    onVisibleChanged: if (visible) reviewPolicy()
    Component.onCompleted: reviewPolicy()
    Connections {
        target: RavelConfig
        function onConfigChanged() { automationRoot.reviewPolicy() }
    }
    SettingsBanner {
        width: parent.width
        visible: !!automationRoot.pendingPolicy
        variant: "warning"
        text: automationRoot.pendingPolicy ? automationRoot.pendingPolicy.text : ""
        actionLabel: qsTr("Approve")
        onActionClicked: {
            if (automationRoot.pendingPolicy)
                RavelConfig.approveLocalChange(automationRoot.pendingPolicy.token)
            automationRoot.reviewPolicy()
        }
    }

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
                : qsTr("You can keep logins separate even when scripts and assistants are off.")
            textFormat: Text.PlainText
            color: RavelConfig.automationEnabled ? Theme.textSecondary : Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightRegular
            font.hintingPreference: Font.PreferNoHinting
            wrapMode: Text.WordWrap
        }
    }

    // Space logins remain available when automation is off.
    Column {
        id: perSpaceList
        objectName: "settingsAutomationPerSpaceList"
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
                            ? qsTr("Control site")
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

                Repeater {
                    model: RavelConfig.automationEnabled && spaceCard.isAutomation ? 1 : 0
                    delegate: spaceCard.agentMode
                }

                Repeater {
                    model: RavelConfig.automationEnabled && !spaceCard.isAutomation
                        && spaceCard.currentLogins !== "sandboxed" ? 1 : 0
                    delegate: spaceCard.sharedOnly
                }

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

                SettingsRow {
                    id: liveShares
                    objectName: "settingsShares_" + card.workspaceId
                    title: qsTr("Shared right now")
                    stacked: true
                    visible: shares.length > 0
                    readonly property var shares: {
                        const tabs = automationRoot.tabManager
                        if (!tabs || !RavelConfig.automationEnabled || !card.visible)
                            return []
                        tabs.sharingRevision
                        tabs.activeWorkspaceId
                        return tabs.automationShares(card.workspaceId)
                    }
                    // Keep Stop focused and clickable across timer ticks. Rebuild
                    // only if the identity of an action actually changes.
                    property var actions: []
                    onSharesChanged: {
                        const next = shares.map(s => [s.target, s.generation])
                        if (JSON.stringify(next) !== JSON.stringify(actions))
                            actions = next
                    }

                    Column {
                        width: liveShares.availableControlWidth
                        spacing: Theme.settingsRowPadY
                        Repeater {
                            model: liveShares.actions
                            delegate: RowLayout {
                                id: entry
                                required property var modelData
                                required property int index
                                readonly property var info: liveShares.shares[index] || ({})
                                width: parent.width
                                spacing: Theme.settingsRowGap
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    spacing: Theme.glassPad
                                    Text {
                                        Layout.fillWidth: true
                                        textFormat: Text.PlainText
                                        text: {
                                            const name = entry.info.name || qsTr("Untitled tab")
                                            if (entry.modelData[0].startsWith("folder:"))
                                                return qsTr("Folder · %1").arg(name)
                                            return entry.modelData[0].startsWith("tab:")
                                                ? qsTr("Tab · %1").arg(name) : qsTr("Essential · %1").arg(name)
                                        }
                                        elide: Text.ElideRight
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody
                                        font.weight: Theme.fontWeightMedium
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        objectName: "sharingStatus_" + entry.modelData[0]
                                        textFormat: Text.PlainText
                                        text: {
                                            const s = entry.info
                                            if (!s.target) return ""
                                            const scope = s.site || (s.eligible === 1 ? qsTr("1 tab") : qsTr("%1 tabs").arg(s.eligible))
                                            const level = s.level === "full-control" ? qsTr("Control site")
                                                : s.level === "browse_site" ? qsTr("Browse site") : qsTr("Read page")
                                            const time = s.remainingMs < 0 ? qsTr("Forever")
                                                : s.remainingMs < 60000 ? qsTr("%1s left").arg(Math.ceil(s.remainingMs / 1000))
                                                : qsTr("%1m left").arg(Math.ceil(s.remainingMs / 60000))
                                            return [scope, level, s.paused ? qsTr("Paused") : "", time].filter(Boolean).join(" · ")
                                        }
                                        wrapMode: Text.Wrap
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                    }
                                }
                                SettingsSegmented {
                                    objectName: "sharingLevel_" + entry.modelData[0]
                                    availableWidth: Math.max(Theme.glassRowH, entry.width * 0.48)
                                    currentValue: entry.info.level || ""
                                    model: [
                                        {value: "read-only", label: qsTr("Read page")},
                                        {value: "browse_site", label: qsTr("Browse site")},
                                        {value: "full-control", label: qsTr("Control site")}
                                    ].slice(0, entry.info.fullControlBlocked ? 2 : 3)
                                    onActivated: value => automationRoot.tabManager.manageAutomation(
                                        entry.modelData[0], String(value), entry.modelData[1])
                                }
                                HoverCardAction {
                                    objectName: "sharingStop_" + entry.modelData[0]
                                    text: qsTr("Stop")
                                    danger: true
                                    activeFocusOnTab: true
                                    Accessible.role: Accessible.Button
                                    Accessible.name: qsTr("Stop sharing %1").arg(entry.info.name || "")
                                    Accessible.onPressAction: clicked()
                                    Keys.onReturnPressed: clicked()
                                    Keys.onSpacePressed: clicked()
                                    onClicked: automationRoot.tabManager.manageAutomation(entry.modelData[0], "stop", entry.modelData[1])
                                }
                            }
                        }
                    }
                }

                Repeater { model: 1; delegate: spaceCard.domains }

            }
        }
    }

    // Two-click footer button: Reset Automation
    SettingsResetFooter {
        label: qsTr("Reset Automation")
        category: "automation"
        enabledState: automationRoot.controlsEnabled
    }
}
