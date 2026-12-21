import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Automation & per-Space access settings (RAV-37, RAV-42).
// Plain English, zero technical jargon, responsive down to 280 px split/narrow panes.
Column {
    id: automationRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var tabManager: null
    property bool confirmReset: false
    property bool confirmClearSandbox: false

    function refreshSandboxState() {
        if (!tabManager || !tabManager.hasAnySandboxedSpace())
            confirmClearSandbox = false
    }

    function setAutomationMaster(enabled) {
        var nextVal = Boolean(enabled)
        RavelConfig.setAutomationEnabled(nextVal)
        if (nextVal && RavelConfig.automationSpaceEnabled && automationRoot.tabManager)
            automationRoot.tabManager.ensureAutomationSpace()
    }

    function setDedicatedAutomationSpace(enabled) {
        var nextVal = Boolean(enabled)
        RavelConfig.setAutomationSpaceEnabled(nextVal)
        if (nextVal && RavelConfig.automationEnabled && automationRoot.tabManager)
            automationRoot.tabManager.ensureAutomationSpace()
    }

    function triggerClearSandbox() {
        if (!automationRoot.controlsEnabled || !automationRoot.tabManager)
            return
        if (automationRoot.confirmClearSandbox) {
            clearSandboxConfirmTimer.stop()
            automationRoot.confirmClearSandbox = false
            automationRoot.tabManager.clearSandbox()
        } else {
            automationRoot.confirmClearSandbox = true
            clearSandboxConfirmTimer.restart()
        }
    }

    Component.onCompleted: refreshSandboxState()
    onTabManagerChanged: refreshSandboxState()

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            automationRoot.refreshSandboxState()
        }
    }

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

    Timer {
        id: clearSandboxConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: automationRoot.confirmClearSandbox = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Master Kill Switch & Dedicated Automation Space toggle ----
    SettingsCard {
        groupTitle: qsTr("Local Access")

        SettingsRow {
            objectName: "settingsRow_automation_enabled"
            title: qsTr("Allow local scripts & assistants")
            subtitle: RavelConfig.configEditable
                ? qsTr("Off by default. Turn this on to let local scripts or desktop assistants read pages from spaces you choose.")
                : qsTr("Off while config.toml has an error. Fix the file to turn this on.")
            stacked: automationRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: automationRoot.controlsEnabled
            onRowClicked: automationRoot.setAutomationMaster(!RavelConfig.automationEnabled)

            SettingsToggle {
                objectName: "settingsControl_automation_enabled"
                currentValue: RavelConfig.automationEnabled
                onActivated: function(v) { automationRoot.setAutomationMaster(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_automation_space_enabled"
            title: qsTr("Dedicated Automation Space")
            subtitle: qsTr("Keep a separate background Space for scripts and assistants so your tabs stay untouched. Turn off to hide it from your sidebar.")
            stacked: automationRoot.stacked
            showDivider: true
            clickableRow: true
            rowEnabled: automationRoot.controlsEnabled && RavelConfig.automationEnabled
            onRowClicked: automationRoot.setDedicatedAutomationSpace(!RavelConfig.automationSpaceEnabled)

            SettingsToggle {
                objectName: "settingsControl_automation_space_enabled"
                currentValue: RavelConfig.automationSpaceEnabled
                onActivated: function(v) { automationRoot.setDedicatedAutomationSpace(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_automation_upload_folders"
            title: qsTr("Folders agents may upload from")
            subtitle: qsTr("Agents can only upload regular files inside these folders. Hidden files, keys, browser profiles, and system folders are always blocked.")
            stacked: true
            showDivider: true
            rowEnabled: automationRoot.controlsEnabled && RavelConfig.automationEnabled

            SettingsDomainChips {
                objectName: "settingsControl_automation_upload_folders"
                uploadFolderMode: true
                domains: RavelConfig.automationUploadFolders
                placeholderText: qsTr("~/Pictures, ~/Downloads, or /home/you/uploads")
                emptyText: qsTr("No folders allowed. Agents cannot upload any files until you add a folder.")
                invalidErrorText: qsTr("Enter a folder like ~/Pictures or /home/you/uploads (no hidden or system folders)")
                onDomainAdded: function(folder) {
                    RavelConfig.addAutomationUploadFolder(folder)
                }
                onDomainRemoved: function(folder) {
                    RavelConfig.removeAutomationUploadFolder(folder)
                }
            }
        }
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
                id: spaceCard
                objectName: "settingsAutomationSpaceCard_" + workspaceId

                required property string workspaceId
                required property string name
                required property string icon
                required property color accent
                required property int tabCount
                required property bool isAutomation

                property string currentTrust: "off"
                property bool currentAllowAuth: false
                property string currentLogins: "shared"
                property string pendingLogins: ""
                property bool currentPublicWeb: false
                property var currentDomains: []
                readonly property bool spaceInteractive: automationRoot.controlsEnabled && RavelConfig.automationEnabled
                readonly property bool spaceAccessActive: currentTrust !== "off"
                readonly property bool hasIcon: icon.length > 0
                // Truthful 3-way mapping: sandboxed -> "sandboxed", shared + allow_agent_auth -> "shared",
                // otherwise "off". Never show "Share saved logins" unless allow_agent_auth is true.
                readonly property string effectiveLoginsValue: currentLogins === "sandboxed"
                    ? "sandboxed"
                    : (currentAllowAuth ? "shared" : "off")

                function refreshPolicy() {
                    currentTrust = RavelConfig.spaceAutomationTrust(workspaceId)
                    currentAllowAuth = RavelConfig.spaceAutomationAllowAuth(workspaceId)
                    currentLogins = RavelConfig.spaceLoginsMode(workspaceId)
                    currentPublicWeb = RavelConfig.spaceWebMode(workspaceId) === "public"
                    currentDomains = RavelConfig.spaceAutomationAllowedDomains(workspaceId)
                    if (pendingLogins === effectiveLoginsValue)
                        pendingLogins = ""
                }

                function applyLoginsChoice(nextMode) {
                    var targetConfigLogins = (nextMode === "sandboxed") ? "sandboxed" : "shared"
                    var targetAllowAuth = (nextMode === "shared")
                    if (!targetAllowAuth) {
                        RavelConfig.setSpaceAutomationAllowAuth(workspaceId, false)
                        if (currentLogins !== targetConfigLogins)
                            RavelConfig.setSpaceLoginsMode(workspaceId, targetConfigLogins)
                    } else {
                        if (currentLogins !== targetConfigLogins)
                            RavelConfig.setSpaceLoginsMode(workspaceId, targetConfigLogins)
                        RavelConfig.setSpaceAutomationAllowAuth(workspaceId, true)
                    }
                }

                function requestLoginsChange(nextMode) {
                    if (nextMode === effectiveLoginsValue) {
                        pendingLogins = ""
                        return
                    }
                    var targetConfigLogins = (nextMode === "sandboxed") ? "sandboxed" : "shared"
                    var changesSpaceJar = (targetConfigLogins !== currentLogins)
                    if (changesSpaceJar && tabCount > 0) {
                        pendingLogins = nextMode
                    } else {
                        pendingLogins = ""
                        applyLoginsChoice(nextMode)
                    }
                }

                Component.onCompleted: refreshPolicy()
                onWorkspaceIdChanged: refreshPolicy()

                Connections {
                    target: RavelConfig
                    function onConfigChanged() {
                        spaceCard.refreshPolicy()
                    }
                }

                groupTitle: ""

                // Space identity header: soft Space colour wash + dot (or glyph) + bold name + badge + status
                SpaceTintHeader {
                    id: spaceHeader
                    objectName: "settingsAutomationSpaceHeader_" + spaceCard.workspaceId
                    spaceColor: spaceCard.accent
                    title: spaceCard.name
                    icon: spaceCard.icon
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

                SettingsRow {
                    objectName: "settingsRow_space_trust_" + spaceCard.workspaceId
                    title: qsTr("Access")
                    subtitle: spaceCard.currentTrust === "read-only"
                        ? (spaceCard.isAutomation
                            ? qsTr("Can open, navigate, read, and close its own tabs here. Clicking and typing are blocked.")
                            : qsTr("Can read pages in this Space. Clicking and typing are blocked."))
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
                    objectName: "settingsRow_space_public_web_" + spaceCard.workspaceId
                    visible: spaceCard.spaceAccessActive
                    title: qsTr("Let agents browse public websites")
                    subtitle: spaceCard.currentPublicWeb
                        ? qsTr("Agents can read any public website signed out, in a fresh private session, and nothing the page loads can reach your computer or home network. Live agent tabs open public sites whenever logins are Sandboxed or off in the Automation Space. Signed-in reads still need Allowed websites.")
                        : (spaceCard.effectiveLoginsValue === "shared"
                            ? qsTr("Off: agents can only open the Allowed websites below.")
                            : qsTr("Off: turn this on to let agents browse public websites signed out."))
                    stacked: automationRoot.stacked
                    clickableRow: true
                    rowEnabled: spaceCard.spaceInteractive && spaceCard.spaceAccessActive
                    onRowClicked: RavelConfig.setSpaceWebMode(spaceCard.workspaceId, spaceCard.currentPublicWeb ? "allowed-only" : "public")

                    SettingsToggle {
                        objectName: "settingsControl_space_public_web_" + spaceCard.workspaceId
                        currentValue: spaceCard.currentPublicWeb
                        onActivated: function(v) {
                            RavelConfig.setSpaceWebMode(spaceCard.workspaceId, Boolean(v) ? "public" : "allowed-only")
                        }
                    }
                }

                SettingsRow {
                    objectName: "settingsRow_space_logins_" + spaceCard.workspaceId
                    visible: spaceCard.spaceAccessActive
                    title: qsTr("Logins")
                    subtitle: spaceCard.currentLogins === "sandboxed"
                        ? qsTr("Isolated temporary session \u2014 no saved logins or cookies.")
                        : (spaceCard.currentAllowAuth
                            ? qsTr("Uses your saved Ravel logins strictly for the allowed websites below.")
                            : (spaceCard.isAutomation
                                ? qsTr("Off: agents can browse the web, but never see pages where you're signed in.")
                                : qsTr("Off: agents never see pages where you're signed in. Pick Sandboxed to let agents browse signed out here.")))
                    infoTip: qsTr("Off: agents cannot read, screenshot, or interact with tabs that have your logins (in the Automation Space, tabs agents open run signed out so they can still browse the web). Sandboxed keeps every tab in this Space signed out. Share saved logins allows your logins only on Allowed websites. Your Essentials are never accessible to agents.")
                    captionActionLabel: (spaceCard.currentLogins === "sandboxed" && automationRoot.tabManager !== null)
                        ? (automationRoot.confirmClearSandbox
                            ? qsTr("Click again to clear sandbox & reload tabs")
                            : qsTr("Clear Sandbox"))
                        : ""
                    onCaptionActionClicked: automationRoot.triggerClearSandbox()
                    stacked: automationRoot.stacked || automationRoot.width < 600
                    maxControlWidth: 420
                    rowEnabled: spaceCard.spaceInteractive && spaceCard.spaceAccessActive

                    SettingsSegmented {
                        objectName: "settingsControl_space_logins_" + spaceCard.workspaceId
                        clampContainer: automationRoot.clampContainer
                        currentValue: spaceCard.effectiveLoginsValue
                        placeholderText: qsTr("Off")
                        model: [
                            { value: "off", label: qsTr("Off") },
                            { value: "sandboxed", label: qsTr("Sandboxed (no logins)") },
                            { value: "shared", label: qsTr("Share saved logins") }
                        ]
                        onActivated: function(v) {
                            spaceCard.requestLoginsChange(String(v))
                        }
                    }
                }

                Item {
                    visible: spaceCard.spaceAccessActive && spaceCard.pendingLogins.length > 0
                    width: parent ? parent.width : 0
                    implicitHeight: visible ? loginsReloadBanner.implicitHeight + 12 : 0
                    height: implicitHeight

                    SettingsBanner {
                        id: loginsReloadBanner
                        objectName: "settingsBanner_space_logins_reload_" + spaceCard.workspaceId
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: Theme.settingsRowPadX
                        anchors.rightMargin: Theme.settingsRowPadX
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "warning"
                        text: qsTr("This reloads %1 %2 in %3.")
                            .arg(spaceCard.tabCount)
                            .arg(spaceCard.tabCount === 1 ? qsTr("tab") : qsTr("tabs"))
                            .arg(spaceCard.name)
                        actionLabel: qsTr("Reload & switch")
                        secondaryActionLabel: qsTr("Cancel")
                        onActionClicked: {
                            var targetMode = spaceCard.pendingLogins
                            spaceCard.pendingLogins = ""
                            if (targetMode.length > 0)
                                spaceCard.applyLoginsChoice(targetMode)
                        }
                        onSecondaryActionClicked: {
                            spaceCard.pendingLogins = ""
                        }
                    }
                }

                SettingsRow {
                    objectName: "settingsRow_space_domains_" + spaceCard.workspaceId
                    visible: spaceCard.spaceAccessActive && spaceCard.effectiveLoginsValue === "shared"
                    title: qsTr("Allowed websites")
                    subtitle: spaceCard.currentPublicWeb
                        ? qsTr("Signed-in reads only work on websites listed here.")
                        : qsTr("Only websites listed here can be read in the background. Everything else is blocked.")
                    stacked: true
                    rowEnabled: spaceCard.spaceInteractive && spaceCard.spaceAccessActive && spaceCard.effectiveLoginsValue === "shared"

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
