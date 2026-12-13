import QtQuick
import QtQuick.Layouts
import Ravel.Shell
import "SettingsShortcutCatalog.js" as ShortcutCatalog

// Category E: Command Palette & Launcher settings (RAV-8) + Shortcuts reference (§2.6 E).
Column {
    id: shortcutsRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var tabManager: null
    property bool copiedCommandFeedback: false

    readonly property var detectedLaunchers: PaletteProvider.detectedLaunchers || []
    readonly property string topDetectedName: String(PaletteProvider.topDetectedLauncherName || "")
    readonly property string effectiveProvider: String(PaletteProvider.effectivePaletteProvider || "builtin")
    readonly property string activeCommand: String(PaletteProvider.activeLauncherCommand || "")
    readonly property bool isExternalActive: effectiveProvider !== "builtin" && effectiveProvider !== "none"

    readonly property var launcherDropdownModel: {
        var list = []
        var shortcutLabel = String(RavelConfig.paletteShortcut || "Ctrl+K")
        list.push({
            value: "builtin",
            label: qsTr("Built-in (%1)").arg(shortcutLabel),
            detail: qsTr("Ravel's built-in command palette")
        })

        var autoDetail = topDetectedName.length > 0
            ? qsTr("Uses %1 when installed").arg(topDetectedName)
            : qsTr("Falls back to Built-in if no desktop launcher is found")
        list.push({
            value: "auto",
            label: topDetectedName.length > 0
                ? qsTr("Auto (%1)").arg(topDetectedName)
                : qsTr("Auto (Built-in)"),
            detail: autoDetail
        })

        var configured = String(RavelConfig.paletteProvider || "builtin")
        var matchedConfigured = (configured === "builtin" || configured === "auto" || configured === "none")
        var detected = detectedLaunchers || []
        for (var i = 0; i < detected.length; ++i) {
            var entry = detected[i]
            var id = String(entry.id || "")
            if (id === configured)
                matchedConfigured = true
            list.push({
                value: id,
                label: String(entry.name || id),
                detail: String(entry.program || "")
            })
        }

        if (!matchedConfigured && configured.length > 0) {
            list.push({
                value: configured,
                label: PaletteProvider.displayNameForProvider(configured),
                detail: qsTr("Not currently detected on this desktop")
            })
        }

        list.push({
            value: "none",
            label: qsTr("Off"),
            detail: qsTr("Disable built-in command palette")
        })
        return list
    }

    readonly property var groups: {
        // Explicit dependencies so live custom shortcuts, peekEnabled, and palette state stay reactive.
        var _k1 = RavelConfig.toggleSidebarKey
        var _k2 = RavelConfig.workspacePrevKey
        var _k3 = RavelConfig.workspaceNextKey
        var _k4 = RavelConfig.paletteShortcut
        var _pb = RavelConfig.builtinPaletteActive
        var _p = RavelConfig.peekEnabled
        return ShortcutCatalog.shortcutGroups(RavelConfig)
    }

    Timer {
        id: copiedCmdTimer
        interval: 1500
        repeat: false
        onTriggered: shortcutsRoot.copiedCommandFeedback = false
    }

    Component.onCompleted: PaletteProvider.refreshLaunchers()

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Command Palette & Launcher card (RAV-8) ----
    SettingsCard {
        objectName: "settingsCard_palette"
        groupTitle: qsTr("Command Palette & Launcher")

        SettingsRow {
            objectName: "settingsRow_palette_provider"
            title: qsTr("Command Palette")
            subtitle: qsTr("Choose Ravel's built-in palette or hand search off to your desktop launcher.")
            stacked: shortcutsRoot.stacked
            showDivider: false
            rowEnabled: shortcutsRoot.controlsEnabled

            SettingsDropdown {
                id: paletteProviderDropdown
                objectName: "settingsControl_palette_provider"
                clampContainer: shortcutsRoot.clampContainer
                enabled: shortcutsRoot.controlsEnabled
                model: shortcutsRoot.launcherDropdownModel
                currentValue: RavelConfig.paletteProvider
                onActivated: function(val) {
                    RavelConfig.setPaletteProvider(String(val))
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_palette_disable_builtin_when_external"
            title: qsTr("Hide Built-in Palette When Using OS Launcher")
            subtitle: qsTr("Avoid juggling two palettes when using your desktop launcher.")
            stacked: shortcutsRoot.stacked
            showDivider: true
            clickableRow: true
            rowEnabled: shortcutsRoot.controlsEnabled
            onRowClicked: RavelConfig.setPaletteDisableBuiltinWhenExternal(!RavelConfig.paletteDisableBuiltinWhenExternal)

            SettingsToggle {
                objectName: "settingsControl_palette_disable_builtin_when_external"
                enabled: shortcutsRoot.controlsEnabled
                currentValue: RavelConfig.paletteDisableBuiltinWhenExternal
                onActivated: function(val) {
                    RavelConfig.setPaletteDisableBuiltinWhenExternal(Boolean(val))
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_palette_enabled"
            title: qsTr("Allow Desktop Launcher Search")
            subtitle: qsTr("Let your desktop launcher search open tabs, Spaces, and actions.")
            stacked: shortcutsRoot.stacked
            showDivider: true
            clickableRow: true
            rowEnabled: shortcutsRoot.controlsEnabled
            onRowClicked: RavelConfig.setPaletteEnabled(!RavelConfig.paletteEnabled)

            SettingsToggle {
                objectName: "settingsControl_palette_enabled"
                enabled: shortcutsRoot.controlsEnabled
                currentValue: RavelConfig.paletteEnabled
                onActivated: function(val) {
                    RavelConfig.setPaletteEnabled(Boolean(val))
                }
            }
        }

        // Clean 1-line helper / Copy Launcher Command row
        Item {
            id: helperRow
            objectName: "settingsRow_palette_helper"
            width: parent ? parent.width : 0
            implicitHeight: helperLayout.implicitHeight + 22
            height: implicitHeight

            Rectangle {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                height: 1
                color: Theme.settingsRowDivider
            }

            Column {
                id: helperLayout
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                spacing: 8

                Text {
                    visible: !shortcutsRoot.isExternalActive
                    width: parent.width
                    text: shortcutsRoot.effectiveProvider === "none"
                        ? qsTr("Command palette is off. Pick Built-in or a desktop launcher above to turn it back on.")
                        : qsTr("Ready \u2014 press %1 in Ravel to search tabs, Spaces, and actions.").arg(RavelConfig.paletteShortcut)
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "settingsText_paletteDisabledHint"
                    visible: shortcutsRoot.isExternalActive && !RavelConfig.paletteEnabled
                    width: parent.width
                    text: qsTr("Turn on Allow Desktop Launcher Search above for this launcher to connect.")
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                RowLayout {
                    visible: shortcutsRoot.isExternalActive && RavelConfig.paletteEnabled && shortcutsRoot.activeCommand.length > 0
                    width: parent.width
                    spacing: 8

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 60
                        height: 28
                        radius: 6
                        color: Theme.fillMuted
                        border.width: 1
                        border.color: Theme.stroke

                        Text {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            verticalAlignment: Text.AlignVCenter
                            text: shortcutsRoot.activeCommand
                            color: Theme.textSecondary
                            font.family: "monospace"
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                        }
                    }

                    Rectangle {
                        id: copyCmdBtn
                        objectName: "settingsButton_copyLauncherCommand"
                        Layout.preferredWidth: copyCmdLabel.implicitWidth + 18
                        Layout.preferredHeight: 28
                        radius: 6
                        color: copyCmdMouse.pressed
                            ? Theme.fillPressed
                            : (copyCmdMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: copyCmdBtn.activeFocus ? Theme.focusRing : Theme.stroke
                        activeFocusOnTab: visible

                        Keys.onSpacePressed: copyCmdMouse.copyNow()
                        Keys.onReturnPressed: copyCmdMouse.copyNow()

                        Text {
                            id: copyCmdLabel
                            anchors.centerIn: parent
                            text: shortcutsRoot.copiedCommandFeedback ? qsTr("Copied \u2713") : qsTr("Copy Command")
                            color: shortcutsRoot.copiedCommandFeedback ? Theme.workspaceAccent : Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: copyCmdMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor

                            function copyNow() {
                                if (shortcutsRoot.tabManager && shortcutsRoot.tabManager.copyTextToClipboard(shortcutsRoot.activeCommand)) {
                                    shortcutsRoot.copiedCommandFeedback = true
                                    copiedCmdTimer.restart()
                                }
                            }

                            onClicked: copyNow()
                        }
                    }
                }
            }
        }
    }

    // ---- Keyboard Shortcuts Reference ----
    Repeater {
        model: shortcutsRoot.groups

        delegate: SettingsCard {
            id: scGroup
            required property var modelData
            groupTitle: String(modelData.title || "")

            Repeater {
                model: scGroup.modelData.items || []

                delegate: SettingsRow {
                    id: scRow
                    required property var modelData
                    required property int index
                    title: String(modelData.label || "")
                    stacked: shortcutsRoot.stacked
                    showDivider: index > 0
                    rowEnabled: true

                    Flow {
                        spacing: 8
                        width: scRow.availableControlWidth
                        layoutDirection: shortcutsRoot.stacked ? Qt.LeftToRight : Qt.RightToLeft

                        // Small "Off" tag when Mini Ravel or built-in Command Palette is disabled
                        Rectangle {
                            visible: Boolean(scRow.modelData.off)
                            implicitWidth: offTagText.implicitWidth + 10
                            width: implicitWidth
                            height: 18
                            radius: 9
                            color: Theme.settingsWarningFill
                            border.width: 1
                            border.color: Theme.settingsWarningStroke

                            Text {
                                id: offTagText
                                anchors.centerIn: parent
                                text: qsTr("Off")
                                color: "#E0AF68"
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall - 1
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }

                        // Small "custom" tag for configurable keys
                        Rectangle {
                            visible: Boolean(scRow.modelData.custom)
                            implicitWidth: customTagText.implicitWidth + 10
                            width: implicitWidth
                            height: 18
                            radius: 9
                            color: Theme.settingsInfoFill
                            border.width: 1
                            border.color: Theme.settingsInfoStroke

                            Text {
                                id: customTagText
                                anchors.centerIn: parent
                                text: qsTr("custom")
                                color: Theme.workspaceAccent
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall - 1
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }

                        Repeater {
                            model: scRow.modelData.sequences || []
                            delegate: SettingsKeyCaps {
                                required property string modelData
                                sequence: modelData
                            }
                        }
                    }
                }
            }
        }
    }
}
