import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Automation & per-Space access settings (RAV-37).
// Plain English, zero technical jargon, responsive down to 280 px split/narrow panes.
Column {
    id: automationRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var tabManager: null
    property bool confirmReset: false

    WorkspacesModel {
        id: spacesModel
        tabManager: automationRoot.tabManager
    }

    readonly property bool hasAutomationSpace: automationRoot.tabManager
        ? Boolean(automationRoot.tabManager.hasAutomationSpace)
        : false

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: automationRoot.confirmReset = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Master Kill Switch & Automation Space quick setup ----
    SettingsCard {
        groupTitle: qsTr("Local Access")

        SettingsRow {
            objectName: "settingsRow_automation_enabled"
            title: qsTr("Allow local scripts & assistants")
            subtitle: qsTr("Off by default. Turn this on to let local scripts or desktop assistants read pages from spaces you choose.")
            stacked: automationRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: automationRoot.controlsEnabled
            onRowClicked: RavelConfig.setAutomationEnabled(!RavelConfig.automationEnabled)

            SettingsToggle {
                objectName: "settingsControl_automation_enabled"
                currentValue: RavelConfig.automationEnabled
                onActivated: function(v) { RavelConfig.setAutomationEnabled(Boolean(v)) }
            }
        }

        // Quick 1-click "Create Automation Space" row (shown until an Automation Space exists)
        SettingsRow {
            objectName: "settingsRow_create_automation_space"
            visible: automationRoot.tabManager !== null && !automationRoot.hasAutomationSpace
            title: qsTr("Dedicated Automation Space")
            subtitle: qsTr("Creates a read-only Space named Automation to keep background-read tabs neatly out of your main tabs while reusing your signed-in Ravel sessions for allowed websites.")
            stacked: automationRoot.stacked || automationRoot.width < 460
            rowEnabled: automationRoot.controlsEnabled

            Rectangle {
                id: createAutoSpaceBtn
                objectName: "settingsButton_create_automation_space"
                implicitWidth: createAutoSpaceIcon.implicitWidth + createAutoSpaceInner.spacing + createAutoSpaceLabel.implicitWidth + 24
                Layout.preferredWidth: implicitWidth
                width: (parent && parent.width > 0) ? Math.min(parent.width, implicitWidth) : implicitWidth
                implicitHeight: 30
                height: 30
                clip: true
                radius: Theme.radiusControl
                color: createAutoSpaceMouse.pressed
                    ? Theme.withA(Theme.workspaceAccent, 0.85)
                    : (createAutoSpaceMouse.containsMouse
                        ? Theme.withA(Theme.workspaceAccent, 0.92)
                        : Theme.workspaceAccent)
                border.width: createAutoSpaceBtn.activeFocus ? 2 : 0
                border.color: Theme.focusRing
                activeFocusOnTab: visible && automationRoot.controlsEnabled
                opacity: automationRoot.controlsEnabled ? 1.0 : 0.45

                Behavior on color {
                    ColorAnimation { duration: Motion.ms(110) }
                }

                Keys.onSpacePressed: {
                    if (automationRoot.controlsEnabled && automationRoot.tabManager)
                        automationRoot.tabManager.ensureAutomationSpace()
                }
                Keys.onReturnPressed: {
                    if (automationRoot.controlsEnabled && automationRoot.tabManager)
                        automationRoot.tabManager.ensureAutomationSpace()
                }

                Row {
                    id: createAutoSpaceInner
                    anchors.centerIn: parent
                    spacing: 6

                    WonderIcon {
                        id: createAutoSpaceIcon
                        anchors.verticalCenter: parent.verticalCenter
                        name: "sparkle"
                        opticalSize: 16
                        color: Theme.accentText
                    }

                    Text {
                        id: createAutoSpaceLabel
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, Math.max(0, createAutoSpaceBtn.width - 24 - createAutoSpaceIcon.width - createAutoSpaceInner.spacing))
                        text: qsTr("Create Automation Space")
                        color: Theme.accentText
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }
                }

                MouseArea {
                    id: createAutoSpaceMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: automationRoot.controlsEnabled
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (automationRoot.tabManager)
                            automationRoot.tabManager.ensureAutomationSpace()
                    }
                }
            }
        }
    }

    // ---- Per-Space Access Controls ----
    Repeater {
        id: spacesRepeater
        objectName: "settingsAutomationSpacesRepeater"
        model: spacesModel

        delegate: SettingsCard {
            id: spaceCard
            objectName: "settingsAutomationSpaceCard_" + workspaceId

            required property string workspaceId
            required property string name
            required property color accent
            required property int tabCount

            property string currentTrust: "off"
            property bool currentAllowAuth: false
            property var currentDomains: []
            readonly property bool spaceInteractive: automationRoot.controlsEnabled && RavelConfig.automationEnabled
            readonly property bool spaceAccessActive: currentTrust !== "off"

            function refreshPolicy() {
                currentTrust = RavelConfig.spaceAutomationTrust(workspaceId)
                currentAllowAuth = RavelConfig.spaceAutomationAllowAuth(workspaceId)
                currentDomains = RavelConfig.spaceAutomationAllowedDomains(workspaceId)
            }

            Component.onCompleted: refreshPolicy()
            onWorkspaceIdChanged: refreshPolicy()

            Connections {
                target: RavelConfig
                function onConfigChanged() {
                    spaceCard.refreshPolicy()
                }
            }

            groupTitle: name

            SettingsRow {
                objectName: "settingsRow_space_trust_" + spaceCard.workspaceId
                title: qsTr("Access")
                subtitle: spaceCard.currentTrust === "read-only"
                    ? qsTr("Can read pages in this Space. Clicking and typing are blocked.")
                    : (spaceCard.currentTrust === "full-control"
                        ? qsTr("Allows reading and interactive tasks in this Space.")
                        : qsTr("No scripts or assistants can access this Space."))
                stacked: automationRoot.stacked
                showDivider: false
                rowEnabled: spaceCard.spaceInteractive

                SettingsSegmented {
                    objectName: "settingsControl_space_trust_" + spaceCard.workspaceId
                    clampContainer: automationRoot.clampContainer
                    currentValue: spaceCard.currentTrust
                    model: [
                        { value: "off", label: qsTr("Off") },
                        { value: "read-only", label: qsTr("Read-only") },
                        { value: "full-control", label: qsTr("Full") }
                    ]
                    onActivated: function(v) {
                        RavelConfig.setSpaceAutomationTrust(spaceCard.workspaceId, String(v))
                    }
                }
            }

            SettingsRow {
                objectName: "settingsRow_space_allow_auth_" + spaceCard.workspaceId
                title: qsTr("Use signed-in Ravel sessions")
                subtitle: qsTr("Lets background reads reuse your signed-in Ravel sessions, strictly limited to the websites you allow below.")
                stacked: automationRoot.stacked
                clickableRow: true
                rowEnabled: spaceCard.spaceInteractive && spaceCard.spaceAccessActive
                onRowClicked: RavelConfig.setSpaceAutomationAllowAuth(spaceCard.workspaceId, !spaceCard.currentAllowAuth)

                SettingsToggle {
                    objectName: "settingsControl_space_allow_auth_" + spaceCard.workspaceId
                    currentValue: spaceCard.currentAllowAuth
                    onActivated: function(v) {
                        RavelConfig.setSpaceAutomationAllowAuth(spaceCard.workspaceId, Boolean(v))
                    }
                }
            }

            SettingsRow {
                objectName: "settingsRow_space_domains_" + spaceCard.workspaceId
                title: qsTr("Allowed websites")
                subtitle: qsTr("Only websites listed here can be read in the background. Everything else is blocked.")
                stacked: true
                rowEnabled: spaceCard.spaceInteractive && spaceCard.spaceAccessActive

                SettingsDomainChips {
                    objectName: "settingsControl_space_domains_" + spaceCard.workspaceId
                    strictAutomationMode: true
                    domains: spaceCard.currentDomains
                    placeholderText: qsTr("netflix.com, youtube.com, amazon.com")
                    emptyText: qsTr("No websites allowed yet. Add a website above to allow background reads in this Space.")
                    invalidErrorText: qsTr("Enter a website like netflix.com or youtube.com")
                    onDomainAdded: function(dom) {
                        RavelConfig.addSpaceAutomationDomain(spaceCard.workspaceId, dom)
                    }
                    onDomainRemoved: function(pat) {
                        RavelConfig.removeSpaceAutomationDomain(spaceCard.workspaceId, pat)
                    }
                }
            }
        }
    }

    // Two-click footer reset button
    Item {
        width: parent.width
        height: 28

        Text {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: automationRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Automation")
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
