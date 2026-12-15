import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Category D: Fallback Browser (§2.6 D & §3.9).
Column {
    id: fallbackRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property bool customCommandOpen: false
    property string customCommandError: ""
    property bool confirmReset: false

    readonly property var discoveredBrowsers: (FallbackLauncher.availableBrowsers !== undefined)
        ? FallbackLauncher.availableBrowsers
        : []
    readonly property string autoName: (FallbackLauncher.autoBrowserName !== undefined)
        ? String(FallbackLauncher.autoBrowserName || "")
        : String(FallbackLauncher.resolvedBrowserName() || "")
    readonly property bool isDiscovering: (FallbackLauncher.discovering !== undefined)
        ? Boolean(FallbackLauncher.discovering)
        : false

    readonly property var currentDescription: {
        // Bind to discoveredBrowsers and RavelConfig.fallbackBrowser so description updates live.
        var _dep1 = discoveredBrowsers
        var _dep2 = RavelConfig.fallbackBrowser
        if (FallbackLauncher.describeBrowserValue !== undefined)
            return FallbackLauncher.describeBrowserValue(_dep2)
        var resolved = FallbackLauncher.resolvedBrowserName()
        return { found: resolved.length > 0, name: resolved, commandPreview: "" }
    }

    readonly property var dropdownModel: {
        var list = []
        var autoLabel = autoName.length > 0
            ? qsTr("Auto (%1)").arg(autoName)
            : qsTr("Auto")
        list.push({
            value: "auto",
            label: autoLabel,
            detail: autoName.length > 0 ? qsTr("Follows your default browser") : ""
        })

        var configured = RavelConfig.fallbackBrowser || "auto"
        var matchedConfigured = (configured === "auto")
        var browsers = discoveredBrowsers || []
        for (var i = 0; i < browsers.length; ++i) {
            var b = browsers[i]
            var val = String(b.configValue || "")
            if (val === configured)
                matchedConfigured = true
            var detail = ""
            if (b.autoEligible === false)
                detail = qsTr("Same engine as Ravel")
            else if (b.isSystemDefault)
                detail = qsTr("Default browser")
            else if (b.detail)
                detail = String(b.detail)
            list.push({
                value: val,
                label: String(b.name || val),
                detail: detail
            })
        }

        if (!matchedConfigured && configured.length > 0) {
            var desc = currentDescription || ({})
            if (desc.found) {
                list.push({
                    value: configured,
                    label: String(desc.name || configured),
                    detail: String(desc.commandPreview || configured)
                })
            } else {
                list.push({
                    value: configured,
                    label: qsTr("%1 \u2014 not found").arg(configured),
                    detail: "",
                    stale: true
                })
            }
        }

        list.push({
            value: "__custom__",
            label: qsTr("Custom command\u2026"),
            detail: ""
        })
        return list
    }

    Component.onCompleted: {
        if (FallbackLauncher.ensureDiscovered !== undefined)
            FallbackLauncher.ensureDiscovered()
        else if (FallbackLauncher.refreshBrowsers !== undefined && discoveredBrowsers.length === 0)
            FallbackLauncher.refreshBrowsers()
    }

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: fallbackRoot.confirmReset = false
    }

    function commitCustomCommand() {
        var cmd = customCmdInput.text.trim()
        if (cmd.length === 0) {
            customCommandError = qsTr("Couldn't find that program.")
            return
        }
        if (FallbackLauncher.describeBrowserValue !== undefined) {
            var info = FallbackLauncher.describeBrowserValue(cmd)
            if (!info || !info.found) {
                customCommandError = qsTr("Couldn't find that program.")
                return
            }
        }
        customCommandError = ""
        RavelConfig.setFallbackBrowser(cmd)
        customCommandOpen = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Browser group ----
    SettingsCard {
        groupTitle: qsTr("Browser")

        SettingsRow {
            objectName: "settingsRow_fallback_browser"
            title: qsTr("Fallback Browser")
            caption: {
                if (fallbackRoot.isDiscovering)
                    return ""
                var desc = fallbackRoot.currentDescription || ({})
                if (!desc.found) {
                    if (RavelConfig.fallbackBrowser !== "auto")
                        return qsTr("Can't find this browser. Pick another.")
                    return qsTr("No other browser found on this desktop.")
                }
                if (desc.commandPreview && String(desc.commandPreview).length > 0)
                    return qsTr("Opens with: %1").arg(String(desc.commandPreview))
                return ""
            }
            captionDanger: !fallbackRoot.isDiscovering
                && !(fallbackRoot.currentDescription && fallbackRoot.currentDescription.found)
                && RavelConfig.fallbackBrowser !== "auto"
            stacked: fallbackRoot.stacked
            showDivider: false
            rowEnabled: fallbackRoot.controlsEnabled

            SettingsDropdown {
                id: browserDropdown
                objectName: "settingsControl_fallback_browser"
                clampContainer: fallbackRoot.clampContainer
                model: fallbackRoot.dropdownModel
                currentValue: fallbackRoot.customCommandOpen ? "__custom__" : RavelConfig.fallbackBrowser
                loadingText: fallbackRoot.isDiscovering ? qsTr("Looking for browsers\u2026") : ""
                footerActionLabel: (FallbackLauncher.refreshBrowsers !== undefined) ? qsTr("Rescan") : ""
                onActivated: function(v) {
                    var val = String(v)
                    if (val === "__custom__") {
                        fallbackRoot.customCommandOpen = true
                        fallbackRoot.customCommandError = ""
                        customCmdInput.text = (RavelConfig.fallbackBrowser === "auto") ? "" : RavelConfig.fallbackBrowser
                        Qt.callLater(function() {
                            customCmdInput.forceActiveFocus()
                            customCmdInput.selectAll()
                        })
                    } else {
                        fallbackRoot.customCommandOpen = false
                        fallbackRoot.customCommandError = ""
                        RavelConfig.setFallbackBrowser(val)
                    }
                }
                onFooterTriggered: {
                    if (FallbackLauncher.refreshBrowsers !== undefined)
                        FallbackLauncher.refreshBrowsers()
                }
            }
        }

        // Inline Custom Command editor (visible when user picks "Custom command…")
        SettingsRow {
            objectName: "settingsRow_fallback_custom_command"
            visible: fallbackRoot.customCommandOpen
            title: qsTr("Custom Command")
            subtitle: qsTr("Use a program name, a path, or a full command.")
            caption: fallbackRoot.customCommandError
            captionDanger: fallbackRoot.customCommandError.length > 0
            stacked: true
            rowEnabled: fallbackRoot.controlsEnabled

            RowLayout {
                width: parent.width
                spacing: 8

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 30
                    radius: Theme.radiusControl
                    color: Theme.fillMuted
                    border.width: customCmdInput.activeFocus || fallbackRoot.customCommandError.length > 0 ? 1.5 : 1
                    border.color: fallbackRoot.customCommandError.length > 0
                        ? Theme.danger
                        : (customCmdInput.activeFocus ? Theme.focusRing : Theme.stroke)

                    Text {
                        visible: customCmdInput.text.length === 0
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        text: qsTr("firefox  or  flatpak run org.mozilla.firefox")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    TextInput {
                        id: customCmdInput
                        objectName: "fallbackCustomCommandInput"
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.textPrimary
                        selectionColor: Theme.workspaceAccent
                        selectedTextColor: Theme.accentText
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        selectByMouse: true
                        clip: true
                        onTextEdited: fallbackRoot.customCommandError = ""
                        onAccepted: fallbackRoot.commitCustomCommand()
                        Keys.onEscapePressed: {
                            fallbackRoot.customCommandOpen = false
                            fallbackRoot.customCommandError = ""
                        }
                    }
                }

                Rectangle {
                    Layout.preferredWidth: saveCmdTxt.implicitWidth + 20
                    Layout.preferredHeight: 30
                    radius: Theme.radiusControl
                    color: Theme.workspaceAccent

                    Text {
                        id: saveCmdTxt
                        anchors.centerIn: parent
                        text: qsTr("Save")
                        color: Theme.accentText
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: fallbackRoot.commitCustomCommand()
                    }
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_fallback_auto_redirect"
            title: qsTr("Open Listed Sites Automatically")
            subtitle: qsTr("Sites below skip Ravel and open in your fallback browser.")
            stacked: fallbackRoot.stacked
            clickableRow: true
            rowEnabled: fallbackRoot.controlsEnabled
            onRowClicked: RavelConfig.setFallbackAutoRedirect(!RavelConfig.fallbackAutoRedirect)

            SettingsToggle {
                objectName: "settingsControl_fallback_auto_redirect"
                currentValue: RavelConfig.fallbackAutoRedirect
                onActivated: function(v) { RavelConfig.setFallbackAutoRedirect(Boolean(v)) }
            }
        }
    }

    // ---- Sites group ----
    SettingsCard {
        groupTitle: qsTr("Sites")

        SettingsRow {
            objectName: "settingsRow_fallback_domains"
            title: qsTr("Sites That Always Open in Fallback")
            stacked: true
            showDivider: false
            rowEnabled: fallbackRoot.controlsEnabled

            SettingsDomainChips {
                objectName: "settingsControl_fallback_domains"
                domains: RavelConfig.fallbackDomains
                onDomainAdded: function(dom) { RavelConfig.setFallbackDomainEnabled(dom, true) }
                onDomainRemoved: function(pat) { RavelConfig.removeFallbackDomain(pat) }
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
            text: fallbackRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Fallback Browser")
            color: fallbackRoot.confirmReset
                ? Theme.danger
                : (resetFbMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            opacity: fallbackRoot.controlsEnabled ? 1.0 : 0.45

            MouseArea {
                id: resetFbMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: fallbackRoot.controlsEnabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (fallbackRoot.confirmReset) {
                        resetConfirmTimer.stop()
                        fallbackRoot.confirmReset = false
                        fallbackRoot.customCommandOpen = false
                        RavelConfig.resetCategory("fallback")
                    } else {
                        fallbackRoot.confirmReset = true
                        resetConfirmTimer.restart()
                    }
                }
            }
        }
    }
}
