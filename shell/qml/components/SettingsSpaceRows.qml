import QtQuick
import Ravel.Shell

// Live policy and delegates for one Space. Neither the card nor a search
// result can bypass the reload and saved-login confirmation flow.
Item {
    id: spaceCard
    required property Item host

    function componentFor(id) {
        if (id === "space_trust_" + workspaceId)
            return RavelConfig.automationEnabled ? trust : null
        if (id === "space_agent_mode_" + workspaceId)
            return showsAgentMode ? agentMode : null
        if (id === "space_shared_only_" + workspaceId)
            return RavelConfig.automationEnabled && !isAutomation && currentLogins !== "sandboxed" ? sharedOnly : null
        if (id === "space_public_web_" + workspaceId)
            return RavelConfig.automationEnabled ? publicWeb : null
        if (id === "space_logins_" + workspaceId)
            return logins
        if (id === "space_domains_" + workspaceId)
            return RavelConfig.automationEnabled ? domains : null
        return null
    }

    required property string workspaceId
    required property string name
    required property int tabCount
    required property bool isAutomation

    property string currentTrust: "off"
    property string currentAgentMode: "smart"
    // Any Space agents can use. Automation keeps its row while its access is off.
    readonly property bool showsAgentMode: RavelConfig.automationEnabled && (isAutomation || currentTrust !== "off")
    property string agentModeError: ""
    property string agentModeNotice: ""
    property bool currentAllowAuth: false
    property string currentLogins: "shared"
    property string pendingLogins: ""
    property bool currentPublicWeb: false
    property var currentDomains: []
    readonly property bool spaceInteractive: spaceCard.host.controlsEnabled && RavelConfig.automationEnabled
    readonly property bool spaceAccessActive: currentTrust !== "off"
    // "own" (Automation Space only: its own logins, kept), "sandboxed" (Private there),
    // "shared" (only with allow_agent_auth) or "off".
    property string effectiveLoginsValue: "off"
    // RAV-130: which logins the agents have, and whether they are kept.
    readonly property bool showsAgentLogins: isAutomation && effectiveLoginsValue !== "shared"
    // Also with "Share saved logins", while the agents' own ones are still on disk.
    readonly property bool showsSignOut: showsAgentLogins || (isAutomation && AgentSessionStore.hasSavedLogins)
    property bool confirmSignOut: false
    property string signOutResult: ""
    // What signing out ends: the agents' logins, your Sandboxed Spaces' ones, or both.
    readonly property string signOutQuestion: showsAgentLogins
        ? (spaceCard.host.ownSandboxedSpace
            ? qsTr("This signs out agents and all Sandboxed Spaces. Their open tabs reload and their archived tabs are forgotten.")
            : qsTr("This signs out agents. Open tabs in %1 reload and its archived tabs are forgotten.").arg(name))
        : (spaceCard.host.ownSandboxedSpace
            ? qsTr("This deletes the agents' own logins and signs out all Sandboxed Spaces. Their open tabs reload and their archived tabs are forgotten.")
            : qsTr("This deletes the agents' own logins."))

    function refreshPolicy() {
        currentTrust = RavelConfig.spaceAutomationTrust(workspaceId)
        currentAgentMode = RavelConfig.spaceAgentMode(workspaceId)
        currentAllowAuth = RavelConfig.spaceAutomationAllowAuth(workspaceId)
        currentLogins = RavelConfig.spaceLoginsMode(workspaceId)
        effectiveLoginsValue = RavelConfig.spaceEffectiveLoginsMode(workspaceId)
        currentPublicWeb = RavelConfig.spaceWebMode(workspaceId) === "public"
        currentDomains = RavelConfig.spaceAutomationAllowedDomains(workspaceId)
        if (pendingLogins === effectiveLoginsValue)
            pendingLogins = ""
    }

    function applyAgentModeChoice(nextMode) {
        agentModeError = ""
        agentModeNotice = ""
        if (spaceCard.host && spaceCard.host.tabManager) {
            var res = spaceCard.host.tabManager.setSpaceAgentModeChoice(workspaceId, nextMode)
            if (!res || !res.ok) {
                agentModeError = (res && res.message) ? String(res.message) : qsTr("Couldn't save this choice.")
                currentAgentMode = RavelConfig.spaceAgentMode(workspaceId)
                return
            }
            if (res.appliesNextPage)
                agentModeNotice = res.message ? String(res.message) : qsTr("Applies on the next page.")
            return
        }
        if (!RavelConfig.setSpaceAgentModeName(workspaceId, nextMode)) {
            agentModeError = qsTr("Couldn't save this choice.")
            currentAgentMode = RavelConfig.spaceAgentMode(workspaceId)
        }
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

    readonly property Component trust: SettingsRow {
        objectName: "settingsRow_space_trust_" + spaceCard.workspaceId
        showHelpInSearch: true
        visible: RavelConfig.automationEnabled
        title: qsTr("Access")
        subtitle: spaceCard.currentTrust === "read-only"
            ? (spaceCard.isAutomation
                ? qsTr("Can open, navigate, read, and close its own tabs here. Clicking and typing are blocked.")
                : qsTr("Can read pages in this Space. Clicking and typing are blocked."))
            : (spaceCard.currentTrust === "full-control"
                ? qsTr("Allows reading and interactive tasks in this Space.")
                : qsTr("No scripts or assistants can access this Space."))
        stacked: spaceCard.host.stacked
        showDivider: false
        rowEnabled: spaceCard.spaceInteractive

        SettingsSegmented {
            objectName: "settingsControl_space_trust_" + spaceCard.workspaceId
            clampContainer: spaceCard.host.clampContainer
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

    readonly property Component agentMode: SettingsRow {
        objectName: "settingsRow_space_agent_mode_" + spaceCard.workspaceId
        showHelpInSearch: true
        visible: spaceCard.showsAgentMode
        Accessible.ignored: !visible
        title: qsTr("Agent mode")
        subtitle: (spaceCard.currentAgentMode === "lightweight"
            ? qsTr("Read text and links only.")
            : spaceCard.currentAgentMode === "interactive"
                ? qsTr("Use forms and buttons in the background.")
                : spaceCard.currentAgentMode === "visual"
                    ? qsTr("Show the whole page.")
                    : qsTr("Start with text. Use more when the page needs it."))
            + " " + (spaceCard.isAutomation ? qsTr("Access stays the same.")
                : qsTr("Unloaded tabs start in this mode. Open tabs you're viewing stay Visual."))
        caption: spaceCard.agentModeError.length > 0 ? spaceCard.agentModeError : spaceCard.agentModeNotice
        captionDanger: spaceCard.agentModeError.length > 0
        stacked: spaceCard.host.stacked
        rowEnabled: spaceCard.spaceInteractive && visible

        SettingsDropdown {
            objectName: "settingsControl_space_agent_mode_" + spaceCard.workspaceId
            clampContainer: spaceCard.host.clampContainer
            currentValue: spaceCard.currentAgentMode
            popupMinWidth: 340
            detailLines: 2
            Accessible.name: qsTr("Agent mode")
            Accessible.ignored: !RavelConfig.automationEnabled || !visible
            model: [
                { value: "smart", label: qsTr("Smart"), detail: qsTr("Start with text. Use more when the page needs it.") },
                { value: "lightweight", label: qsTr("Lightweight"), detail: qsTr("Read text and links only.") },
                { value: "interactive", label: qsTr("Interactive"), detail: qsTr("Use forms and buttons in the background.") },
                { value: "visual", label: qsTr("Visual"), detail: qsTr("Show the whole page.") }
            ]
            onActivated: function(v) {
                spaceCard.applyAgentModeChoice(String(v))
            }
        }
    }

    readonly property Component sharedOnly: SettingsRow {
        objectName: "settingsRow_space_shared_only_" + spaceCard.workspaceId
        id: parentRow
        readonly property bool limited: {
            RavelConfig.automationRevision
            return RavelConfig.spaceSharedOnly(spaceCard.workspaceId)
        }
        title: qsTr("Only what I share")
        subtitle: qsTr("Choose Read page, Browse site or Control site when sharing tabs, Pinned folders and Essentials.")
        stacked: spaceCard.host.stacked
        clickableRow: true
        rowEnabled: spaceCard.spaceInteractive
        onRowClicked: RavelConfig.setSpaceSharedOnly(spaceCard.workspaceId, !limited)

        SettingsToggle {
            objectName: "settingsControl_space_shared_only_" + spaceCard.workspaceId
            currentValue: parentRow.limited
            onActivated: v => RavelConfig.setSpaceSharedOnly(spaceCard.workspaceId, Boolean(v))
        }
    }

    readonly property Component publicWeb: SettingsRow {
        objectName: "settingsRow_space_public_web_" + spaceCard.workspaceId
        showHelpInSearch: true
        visible: RavelConfig.automationEnabled && spaceCard.spaceAccessActive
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
        stacked: spaceCard.host.stacked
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

    readonly property Component logins: Column {
        width: parent ? parent.width : 0
        property alias searchResultRow: loginRow.searchResultRow

        SettingsRow {
            id: loginRow
            objectName: "settingsRow_space_logins_" + spaceCard.workspaceId
            showHelpInSearch: true
            title: qsTr("Logins")
            subtitle: [loginsText, spaceCard.isAutomation ? AgentSessionStore.changeLoginsText : ""].filter(t => t.length > 0).join(" ")
            subtitleInFull: spaceCard.isAutomation && AgentSessionStore.changeLoginsText.length > 0
            readonly property string loginsText: spaceCard.effectiveLoginsValue === "shared"
                ? qsTr("Uses your saved logins on allowed websites and tabs you share.")
                : spaceCard.sharedLoginsText.length > 0
                ? (spaceCard.isAutomation ? "" : qsTr("Separate, temporary logins.") + " ") + spaceCard.sharedLoginsText
                : spaceCard.isAutomation
                ? AgentSessionStore.ownLoginsText(spaceCard.effectiveLoginsValue, AgentSessionStore.state)
                : (spaceCard.effectiveLoginsValue === "off"
                    ? qsTr("Off: agents never see pages where you're signed in. Pick Sandboxed to let agents browse signed out here.")
                    : qsTr("Temporary logins shared with other Sandboxed Spaces."))
            infoTip: spaceCard.isAutomation
                ? qsTr("Its own, kept: agents have accounts of their own here and stay signed in between restarts; their logins are saved encrypted on this computer. To sign one in, open its tab in this Space and sign in there. Agents can read every tab in this Space, also the ones you open. Private: the same, but wiped when Ravel closes. Share saved logins: agents use your logins on allowed or shared sites. Agents can only use Essentials you share.")
                : qsTr("Off: agents cannot read, screenshot, or interact with tabs that have your logins. Sandboxed gives this Space a separate, temporary set of logins, which agents in the Automation Space use too. Share saved logins allows your logins on allowed or shared sites. Agents can only use Essentials you share.")
            captionActionLabel: (!spaceCard.isAutomation && spaceCard.currentLogins === "sandboxed" && !spaceCard.host.inSearch && spaceCard.host.tabManager !== null)
                ? (spaceCard.host.confirmClearSandbox
                    ? qsTr("Click again to sign out all Sandboxed Spaces and forget their archived tabs")
                    : qsTr("Clear Sandbox"))
                : ""
            onCaptionActionClicked: spaceCard.host.triggerClearSandbox()
            stacked: spaceCard.host.stacked || width < 600
            maxControlWidth: 420
            rowEnabled: spaceCard.host.controlsEnabled && (!spaceCard.isAutomation || spaceCard.spaceInteractive)

            SettingsSegmented {
                objectName: "settingsControl_space_logins_" + spaceCard.workspaceId
                clampContainer: spaceCard.host.clampContainer
                currentValue: spaceCard.effectiveLoginsValue
                placeholderText: spaceCard.isAutomation ? qsTr("Its own, kept") : qsTr("Off")
                model: spaceCard.isAutomation && spaceCard.spaceInteractive && spaceCard.spaceAccessActive ? [
                    { value: "own", label: qsTr("Its own, kept") },
                    { value: "sandboxed", label: qsTr("Private") },
                    { value: "shared", label: qsTr("Share saved logins") }
                ] : spaceCard.isAutomation ? [
                    { value: "own", label: qsTr("Its own, kept") },
                    { value: "sandboxed", label: qsTr("Private") }
                ] : !spaceCard.spaceInteractive || !spaceCard.spaceAccessActive ? [
                    { value: "off", label: qsTr("Normal browsing") },
                    { value: "sandboxed", label: qsTr("Sandboxed") }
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
            enabled: spaceCard.host.controlsEnabled
            visible: spaceCard.pendingLogins.length > 0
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
                    : qsTr("This puts away %1 %2 in %3.")
                        .arg(spaceCard.tabCount)
                        .arg(spaceCard.tabCount === 1 ? qsTr("tab") : qsTr("tabs"))
                        .arg(spaceCard.name)
                actionLabel: deletesKept ? qsTr("Delete & switch") : qsTr("Switch logins")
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
    }

    readonly property Component domains: SettingsRow {
        objectName: "settingsRow_space_domains_" + spaceCard.workspaceId
        showHelpInSearch: true
        visible: RavelConfig.automationEnabled && spaceCard.spaceAccessActive && (spaceCard.isAutomation || spaceCard.effectiveLoginsValue === "shared")
        title: qsTr("Allowed websites")
        subtitle: spaceCard.currentPublicWeb
            ? qsTr("Signed-in reads only work on websites listed here.")
            : qsTr("Background reads are limited to these sites. Tabs you share work without adding a website here.")
        stacked: true
        rowEnabled: spaceCard.spaceInteractive && visible

        SettingsDomainChips {
            objectName: "settingsControl_space_domains_" + spaceCard.workspaceId
            strictAutomationMode: true
            domains: spaceCard.currentDomains
            placeholderText: qsTr("netflix.com, youtube.com, amazon.com")
            emptyText: qsTr("No websites added for background reads.")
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
