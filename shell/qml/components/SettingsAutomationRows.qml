import QtQuick
import QtQuick.Layouts
import Ravel.Shell

SettingsRows {
    id: automationRoot

    property bool confirmClearSandbox: false
    // One of the person's own Spaces is Sandboxed.
    property bool ownSandboxedSpace: false

    function refreshSandboxState() {
        ownSandboxedSpace = Boolean(tabManager && tabManager.hasSandboxedSpaceBesidesAutomation())
        if (!tabManager || !tabManager.hasAnySandboxedSpace())
            confirmClearSandbox = false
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

    Timer {
        id: clearSandboxConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: automationRoot.confirmClearSandbox = false
    }

    // The live model supplies the tab count used by login-change confirmations.
    Instantiator {
        id: policies
        active: automationRoot.inSearch
        model: WorkspacesModel { tabManager: automationRoot.inSearch ? automationRoot.tabManager : null }
        delegate: SettingsSpaceRows { host: automationRoot }
    }

    function componentFor(entry) {
        if (entry.id.startsWith("space_")) {
            for (var i = 0; i < policies.count; ++i) {
                var policy = policies.objectAt(i)
                if (policy && policy.componentFor(entry.id))
                    return policy.componentFor(entry.id)
            }
            return null
        }
        return this["row_" + entry.id] || null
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

    readonly property Component row_automation_enabled: SettingsRow {
        objectName: "settingsRow_automation_enabled"
        showHelpInSearch: true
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

    readonly property Component row_automation_space_enabled: SettingsRow {
        objectName: "settingsRow_automation_space_enabled"
        showHelpInSearch: true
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

    readonly property Component row_automation_upload_folders: SettingsRow {
        objectName: "settingsRow_automation_upload_folders"
        showHelpInSearch: true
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
