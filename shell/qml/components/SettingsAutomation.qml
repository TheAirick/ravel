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
    property bool confirmClearSandbox: false
    property bool hasSandboxedSpace: false

    function refreshSandboxFooter() {
        hasSandboxedSpace = tabManager ? Boolean(tabManager.hasAnySandboxedSpace()) : false
        if (!hasSandboxedSpace)
            confirmClearSandbox = false
    }

    Component.onCompleted: refreshSandboxFooter()
    onTabManagerChanged: refreshSandboxFooter()

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            automationRoot.refreshSandboxFooter()
        }
    }

    WorkspacesModel {
        id: spacesModel
        tabManager: automationRoot.tabManager
        onCountChanged: automationRoot.refreshSandboxFooter()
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

    Timer {
        id: clearSandboxConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: automationRoot.confirmClearSandbox = false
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
            property string currentLogins: "shared"
            property string pendingLogins: ""
            property var currentDomains: []
            readonly property bool spaceInteractive: automationRoot.controlsEnabled && RavelConfig.automationEnabled
            readonly property bool spaceAccessActive: currentTrust !== "off"

            function refreshPolicy() {
                currentTrust = RavelConfig.spaceAutomationTrust(workspaceId)
                currentAllowAuth = RavelConfig.spaceAutomationAllowAuth(workspaceId)
                currentLogins = RavelConfig.spaceLoginsMode(workspaceId)
                currentDomains = RavelConfig.spaceAutomationAllowedDomains(workspaceId)
                if (pendingLogins === currentLogins)
                    pendingLogins = ""
            }

            function requestLoginsChange(nextMode) {
                if (nextMode === currentLogins) {
                    pendingLogins = ""
                    return
                }
                if (tabCount > 0) {
                    pendingLogins = nextMode
                } else {
                    pendingLogins = ""
                    RavelConfig.setSpaceLoginsMode(workspaceId, nextMode)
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
                objectName: "settingsRow_space_logins_" + spaceCard.workspaceId
                title: qsTr("Logins")
                subtitle: spaceCard.currentLogins === "sandboxed"
                    ? qsTr("Starts signed out. Nothing here touches your saved logins. Sandboxed Spaces share one temporary sign-in jar that clears when their last tab closes or Ravel quits.")
                    : qsTr("Uses your saved logins, but only on the websites you allow below.")
                stacked: automationRoot.stacked || automationRoot.width < 460
                rowEnabled: automationRoot.controlsEnabled

                SettingsSegmented {
                    objectName: "settingsControl_space_logins_" + spaceCard.workspaceId
                    clampContainer: automationRoot.clampContainer
                    currentValue: spaceCard.currentLogins
                    model: [
                        { value: "sandboxed", label: qsTr("Sandboxed (no saved logins)") },
                        { value: "shared", label: qsTr("Share saved logins (allowed websites only)") }
                    ]
                    onActivated: function(v) {
                        spaceCard.requestLoginsChange(String(v))
                    }
                }
            }

            Item {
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
                            RavelConfig.setSpaceLoginsMode(spaceCard.workspaceId, targetMode)
                    }
                    onSecondaryActionClicked: {
                        spaceCard.pendingLogins = ""
                    }
                }
            }

            SettingsRow {
                objectName: "settingsRow_space_allow_auth_" + spaceCard.workspaceId
                visible: spaceCard.currentLogins !== "sandboxed"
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

    // Two-click footer buttons: Clear sandbox (when any Space is sandboxed) + Reset Automation
    Item {
        width: parent.width
        height: 28

        Text {
            id: clearSandboxBtn
            objectName: "settingsButton_clear_sandbox"
            visible: automationRoot.hasSandboxedSpace && automationRoot.tabManager !== null
            anchors.left: parent.left
            anchors.right: resetAutoLabel.left
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            text: automationRoot.confirmClearSandbox
                ? qsTr("Click again — signs out of Sandboxed Spaces & reloads tabs")
                : qsTr("Clear sandbox")
            color: automationRoot.confirmClearSandbox
                ? Theme.danger
                : (clearSandboxMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            opacity: automationRoot.controlsEnabled ? 1.0 : 0.45

            MouseArea {
                id: clearSandboxMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: automationRoot.controlsEnabled && clearSandboxBtn.visible
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (automationRoot.confirmClearSandbox) {
                        clearSandboxConfirmTimer.stop()
                        automationRoot.confirmClearSandbox = false
                        if (automationRoot.tabManager)
                            automationRoot.tabManager.clearSandbox()
                    } else {
                        automationRoot.confirmClearSandbox = true
                        clearSandboxConfirmTimer.restart()
                    }
                }
            }
        }

        Text {
            id: resetAutoLabel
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
