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
    // One of the person's own Spaces is Sandboxed.
    property bool ownSandboxedSpace: false

    function refreshSandboxState() {
        ownSandboxedSpace = Boolean(tabManager && tabManager.hasSandboxedSpaceBesidesAutomation())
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
            subtitle: !RavelConfig.configEditable
                ? qsTr("Off while config.toml has an error. Fix the file to turn this on.")
                : AgentSessionStore.sharedLoginsText.length > 0
                ? qsTr("Local scripts and assistants can read pages from spaces you choose.") + " " + AgentSessionStore.switchOffText
                : qsTr("Off by default. Turn this on to let local scripts or desktop assistants read pages from spaces you choose.")
                    + (AgentSessionStore.aiOnText.length > 0 ? " " + AgentSessionStore.aiOnText : "")
            subtitleInFull: AgentSessionStore.switchOffText.length > 0 || AgentSessionStore.aiOnText.length > 0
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
                + (signsOutText.length > 0 ? " " + signsOutText : "")
            subtitleInFull: signsOutText.length > 0
            readonly property string signsOutText: RavelConfig.automationSpaceEnabled ? AgentSessionStore.switchOffText : AgentSessionStore.showSpaceText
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
                // "own" (Automation Space only: its own logins, kept), "sandboxed" (Private there),
                // "shared" (only with allow_agent_auth) or "off".
                property string effectiveLoginsValue: "off"
                // RAV-130: which logins the agents have, and whether they are kept.
                readonly property bool showsAgentLogins: isAutomation && spaceAccessActive && effectiveLoginsValue !== "shared"
                // Also with "Share saved logins", while the agents' own ones are still on disk.
                readonly property bool showsSignOut: showsAgentLogins || (isAutomation && spaceAccessActive && AgentSessionStore.hasSavedLogins)
                property bool confirmSignOut: false
                property string signOutResult: ""
                // What signing out ends: the agents' logins, your Sandboxed Spaces' ones, or both.
                readonly property string signOutQuestion: showsAgentLogins
                    ? (automationRoot.ownSandboxedSpace
                        ? qsTr("This signs out agents and all Sandboxed Spaces. Their open tabs reload and their archived tabs are forgotten.")
                        : qsTr("This signs out agents. Open tabs in %1 reload and its archived tabs are forgotten.").arg(name))
                    : (automationRoot.ownSandboxedSpace
                        ? qsTr("This deletes the agents' own logins and signs out all Sandboxed Spaces. Their open tabs reload and their archived tabs are forgotten.")
                        : qsTr("This deletes the agents' own logins."))

                function refreshPolicy() {
                    currentTrust = RavelConfig.spaceAutomationTrust(workspaceId)
                    currentAllowAuth = RavelConfig.spaceAutomationAllowAuth(workspaceId)
                    currentLogins = RavelConfig.spaceLoginsMode(workspaceId)
                    effectiveLoginsValue = RavelConfig.spaceEffectiveLoginsMode(workspaceId)
                    currentPublicWeb = RavelConfig.spaceWebMode(workspaceId) === "public"
                    currentDomains = RavelConfig.spaceAutomationAllowedDomains(workspaceId)
                    if (pendingLogins === effectiveLoginsValue)
                        pendingLogins = ""
                }

                function applyLoginsChoice(nextMode) {
                    var targetConfigLogins = nextMode === "off" ? "shared" : nextMode
                    var targetAllowAuth = (nextMode === "shared")
                    if (!targetAllowAuth) {
                        RavelConfig.setSpaceAutomationAllowAuth(workspaceId, false)
                        if (currentLogins !== targetConfigLogins || isAutomation)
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
                    var targetSeparate = nextMode === "sandboxed" || nextMode === "own"
                    var changesSpaceJar = targetSeparate !== (currentLogins === "sandboxed")
                    // From "own" to Private deletes what was kept, so that asks first too.
                    if ((changesSpaceJar && tabCount > 0) || (nextMode === "sandboxed" && effectiveLoginsValue === "own")) {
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

                // Empty unless agents and a Sandboxed Space use the same logins right now.
                readonly property string sharedLoginsText: (showsAgentLogins || (!isAutomation && currentLogins === "sandboxed"))
                    ? AgentSessionStore.sharedLoginsText : ""

                // Why the agents' logins are not kept right now; empty while they are.
                readonly property string notKeptText: {
                    if (!showsAgentLogins)
                        return ""
                    if (AgentSessionStore.state === "not-deleted")
                        return qsTr("Ravel couldn't delete the agents' saved logins from this computer.")
                    if (effectiveLoginsValue !== "own")
                        return ""
                    switch (AgentSessionStore.state) {
                    case "no-keyring":
                        return qsTr("Not kept right now: this computer has no password keyring running. Agents are signed out when Ravel closes.")
                    case "locked":
                        return qsTr("Not kept right now: your password keyring is locked. Unlock it, then try again. Until then, agents are signed out when Ravel closes.")
                    case "no-answer":
                        return qsTr("Not kept right now: your password keyring doesn't answer. Agents are signed out when Ravel closes.")
                    case "keyring-error":
                        return qsTr("Not kept right now: your password keyring refused Ravel's key. Agents are signed out when Ravel closes.")
                    case "file-error":
                        return qsTr("Not kept right now: Ravel couldn't read or write its file with the agents' logins. Agents are signed out when Ravel closes.")
                    case "other-space":
                        return qsTr("Paused while another Space is Sandboxed. The agents' saved logins are put away for now and come back when no other Space is Sandboxed.")
                    case "not-saving":
                        return qsTr("Not kept: this Ravel window saves nothing when it closes.")
                    }
                    return ""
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
                        ? (spaceCard.isAutomation
                            ? qsTr("Agents can read any public website signed out, in a fresh private session, and nothing the page loads can reach your computer or home network. Tabs agents open here can go to public sites too, unless Logins is Share saved logins. Signed-in reads in the background still need Allowed websites.")
                            : qsTr("Agents can read any public website signed out, in a fresh private session, and nothing the page loads can reach your computer or home network. Live agent tabs open public sites only when Logins is Sandboxed. Signed-in reads still need Allowed websites."))
                        : (spaceCard.effectiveLoginsValue === "shared"
                            ? qsTr("Off: agents can only open the Allowed websites below.")
                            : (spaceCard.isAutomation
                                ? qsTr("Off: turn this on to let agents browse public websites.")
                                : qsTr("Off: turn this on to let agents browse public websites signed out.")))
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
                    subtitle: [loginsText, spaceCard.isAutomation ? AgentSessionStore.changeLoginsText : ""].filter(t => t.length > 0).join(" ")
                    subtitleInFull: spaceCard.isAutomation && AgentSessionStore.changeLoginsText.length > 0
                    readonly property string loginsText: spaceCard.effectiveLoginsValue === "shared"
                        ? qsTr("Uses your saved Ravel logins strictly for the allowed websites below.")
                        : spaceCard.sharedLoginsText.length > 0
                        ? (spaceCard.isAutomation ? "" : qsTr("Separate, temporary logins.") + " ") + spaceCard.sharedLoginsText
                        : spaceCard.isAutomation
                        ? AgentSessionStore.ownLoginsText(spaceCard.effectiveLoginsValue, AgentSessionStore.state)
                        : (spaceCard.effectiveLoginsValue === "off"
                            ? qsTr("Off: agents never see pages where you're signed in. Pick Sandboxed to let agents browse signed out here.")
                            : qsTr("Isolated temporary session \u2014 no saved logins or cookies."))
                    infoTip: spaceCard.isAutomation
                        ? qsTr("Its own, kept: agents have accounts of their own here and stay signed in between restarts; their logins are saved encrypted on this computer. To sign one in, open its tab in this Space and sign in there. Agents can read every tab in this Space, also the ones you open. Private: the same, but wiped when Ravel closes. Share saved logins: agents use your logins, only on Allowed websites. Your Essentials are never accessible to agents.")
                        : qsTr("Off: agents cannot read, screenshot, or interact with tabs that have your logins. Sandboxed gives this Space a separate, temporary set of logins, which agents in the Automation Space use too. Share saved logins allows your logins only on Allowed websites. Your Essentials are never accessible to agents.")
                    captionActionLabel: (!spaceCard.isAutomation && spaceCard.currentLogins === "sandboxed" && automationRoot.tabManager !== null)
                        ? (automationRoot.confirmClearSandbox
                            ? qsTr("Click again to sign out all Sandboxed Spaces and forget their archived tabs")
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
                        placeholderText: spaceCard.isAutomation ? qsTr("Its own, kept") : qsTr("Off")
                        model: spaceCard.isAutomation ? [
                            { value: "own", label: qsTr("Its own, kept") },
                            { value: "sandboxed", label: qsTr("Private") },
                            { value: "shared", label: qsTr("Share saved logins") }
                        ] : [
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
                        readonly property bool deletesKept: spaceCard.pendingLogins === "sandboxed" && spaceCard.effectiveLoginsValue === "own"
                        text: deletesKept
                            ? qsTr("This deletes the agents' saved logins now. They stay signed in until Ravel closes.")
                            : qsTr("This reloads %1 %2 in %3.")
                                .arg(spaceCard.tabCount)
                                .arg(spaceCard.tabCount === 1 ? qsTr("tab") : qsTr("tabs"))
                                .arg(spaceCard.name)
                        actionLabel: deletesKept ? qsTr("Delete & switch") : qsTr("Reload & switch")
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

                // RAV-130: say plainly when the agents' logins are not kept, and why.
                Item {
                    visible: spaceCard.notKeptText.length > 0
                    width: parent ? parent.width : 0
                    implicitHeight: visible ? notKeptBanner.implicitHeight + 12 : 0
                    height: implicitHeight

                    SettingsBanner {
                        id: notKeptBanner
                        objectName: "settingsBanner_agent_logins_not_kept_" + spaceCard.workspaceId
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: Theme.settingsRowPadX
                        anchors.rightMargin: Theme.settingsRowPadX
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "warning"
                        text: spaceCard.notKeptText
                        actionLabel: AgentSessionStore.canTryAgain ? qsTr("Try again") : ""
                        onActionClicked: AgentSessionStore.tryAgain()
                    }
                }

                Item {
                    visible: spaceCard.showsAgentLogins && spaceCard.effectiveLoginsValue === "own" && AgentSessionStore.previousUnreadable
                    width: parent ? parent.width : 0
                    implicitHeight: visible ? unreadableBanner.implicitHeight + 12 : 0
                    height: implicitHeight

                    SettingsBanner {
                        id: unreadableBanner
                        objectName: "settingsBanner_agent_logins_unreadable_" + spaceCard.workspaceId
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: Theme.settingsRowPadX
                        anchors.rightMargin: Theme.settingsRowPadX
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "warning"
                        text: qsTr("The agents' saved logins couldn't be opened, so they need to sign in again. Ravel kept the old file and tries it again at the next start.")
                    }
                }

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
                    objectName: "settingsRow_space_domains_" + spaceCard.workspaceId
                    visible: spaceCard.spaceAccessActive && (spaceCard.isAutomation || spaceCard.effectiveLoginsValue === "shared")
                    title: qsTr("Allowed websites")
                    subtitle: spaceCard.currentPublicWeb
                        ? qsTr("Signed-in reads only work on websites listed here.")
                        : qsTr("Only websites listed here can be read in the background. Everything else is blocked.")
                    stacked: true
                    rowEnabled: spaceCard.spaceInteractive && visible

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
