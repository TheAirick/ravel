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
    property bool hasSandboxedSpace: false

    function refreshSandboxFooter() {
        hasSandboxedSpace = tabManager ? Boolean(tabManager.hasAnySandboxedSpace()) : false
        if (!hasSandboxedSpace)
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
                // Truthful display for legacy/default (shared, allow_agent_auth=false) Spaces:
                // NEVER display "Share saved logins" unless allow_agent_auth is actually true!
                readonly property string effectiveLoginsValue: currentLogins === "sandboxed"
                    ? "sandboxed"
                    : (currentAllowAuth ? "shared" : "")

                function refreshPolicy() {
                    currentTrust = RavelConfig.spaceAutomationTrust(workspaceId)
                    currentAllowAuth = RavelConfig.spaceAutomationAllowAuth(workspaceId)
                    currentLogins = RavelConfig.spaceLoginsMode(workspaceId)
                    currentPublicWeb = RavelConfig.spaceWebMode(workspaceId) === "public"
                    currentDomains = RavelConfig.spaceAutomationAllowedDomains(workspaceId)
                    if (pendingLogins === currentLogins)
                        pendingLogins = ""
                }

                function applyLoginsChoice(nextMode) {
                    RavelConfig.setSpaceLoginsMode(workspaceId, nextMode)
                    RavelConfig.setSpaceAutomationAllowAuth(workspaceId, nextMode === "shared")
                }

                function requestLoginsChange(nextMode) {
                    if (nextMode === currentLogins) {
                        pendingLogins = ""
                        var expectedAuth = (nextMode === "shared")
                        if (currentAllowAuth !== expectedAuth)
                            RavelConfig.setSpaceAutomationAllowAuth(workspaceId, expectedAuth)
                        return
                    }
                    if (tabCount > 0) {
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

                // Space identity header: accent dot (or glyph) + bold Space name + badge + status
                Item {
                    id: spaceHeader
                    objectName: "settingsAutomationSpaceHeader_" + spaceCard.workspaceId
                    width: parent ? parent.width : 0
                    implicitHeight: Math.max(40, headerRow.implicitHeight + 18)
                    height: implicitHeight

                    Rectangle {
                        anchors.fill: parent
                        color: Theme.dark ? Qt.rgba(1, 1, 1, 0.02) : Qt.rgba(0, 0, 0, 0.018)
                    }

                    RowLayout {
                        id: headerRow
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: Theme.settingsRowPadX
                        anchors.rightMargin: Theme.settingsRowPadX
                        spacing: 8

                        // Accent color dot or configured emoji/icon glyph
                        Item {
                            Layout.preferredWidth: spaceCard.hasIcon ? 18 : 10
                            Layout.preferredHeight: 18
                            Layout.alignment: Qt.AlignVCenter

                            Rectangle {
                                objectName: "settingsAutomationSpaceDot_" + spaceCard.workspaceId
                                visible: !spaceCard.hasIcon
                                anchors.centerIn: parent
                                width: 10
                                height: 10
                                radius: 5
                                color: spaceCard.accent
                            }

                            Text {
                                objectName: "settingsAutomationSpaceIcon_" + spaceCard.workspaceId
                                visible: spaceCard.hasIcon
                                anchors.centerIn: parent
                                text: spaceCard.icon
                                textFormat: Text.PlainText
                                color: Theme.textPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: 14
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }

                        Text {
                            objectName: "settingsAutomationSpaceName_" + spaceCard.workspaceId
                            Layout.fillWidth: true
                            Layout.minimumWidth: 32
                            Layout.alignment: Qt.AlignVCenter
                            text: spaceCard.name
                            textFormat: Text.PlainText
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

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

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: Theme.settingsRowDivider
                    }
                }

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
                    objectName: "settingsRow_space_public_web_" + spaceCard.workspaceId
                    visible: spaceCard.spaceAccessActive
                    title: qsTr("Let agents browse public websites")
                    subtitle: spaceCard.currentPublicWeb
                        ? qsTr("Agents can read any public website signed out, in a fresh private session, and nothing the page loads can reach your computer or home network. Live agent tabs open public sites only when logins are Sandboxed; they keep this Space's sandboxed cookies, and Ravel checks the address they open but not what the page loads. Signed-in reads still need Allowed websites.")
                        : qsTr("Off: agents can only open the Allowed websites below.")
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
                            : qsTr("Saved logins are off. Choose Share saved logins or Sandboxed (no logins)."))
                    captionActionLabel: (spaceCard.currentLogins === "sandboxed" && automationRoot.tabManager !== null)
                        ? (automationRoot.confirmClearSandbox
                            ? qsTr("Click again to clear sandbox & reload tabs")
                            : qsTr("Clear Sandbox"))
                        : ""
                    onCaptionActionClicked: automationRoot.triggerClearSandbox()
                    stacked: automationRoot.stacked || automationRoot.width < 520
                    maxControlWidth: 360
                    rowEnabled: spaceCard.spaceInteractive && spaceCard.spaceAccessActive

                    SettingsSegmented {
                        objectName: "settingsControl_space_logins_" + spaceCard.workspaceId
                        clampContainer: automationRoot.clampContainer
                        currentValue: spaceCard.effectiveLoginsValue
                        placeholderText: qsTr("Off (no saved logins)")
                        model: [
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
                    visible: spaceCard.spaceAccessActive
                    title: qsTr("Allowed websites")
                    subtitle: spaceCard.currentPublicWeb
                        ? qsTr("Signed-in reads only work on websites listed here.")
                        : qsTr("Only websites listed here can be read in the background. Everything else is blocked.")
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
    }

    // Two-click footer buttons: Clear sandbox (when any Space is sandboxed) + Reset Automation
    Item {
        width: parent.width
        height: 28

        Text {
            id: clearSandboxBtn
            objectName: "settingsButton_clear_sandbox"
            visible: RavelConfig.automationEnabled && automationRoot.hasSandboxedSpace && automationRoot.tabManager !== null
            anchors.left: parent.left
            anchors.right: resetAutoLabel.left
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            text: automationRoot.confirmClearSandbox
                ? qsTr("Click again \u2014 signs out of Sandboxed Spaces & reloads tabs")
                : qsTr("Clear Sandbox")
            textFormat: Text.PlainText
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
                onClicked: automationRoot.triggerClearSandbox()
            }
        }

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
