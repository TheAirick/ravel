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
    property string vimHintCharsError: ""
    property var groups: ShortcutCatalog.shortcutGroups(RavelConfig)

    function refreshShortcutGroups() {
        shortcutsRoot.groups = ShortcutCatalog.shortcutGroups(RavelConfig)
    }

    function applyVimHintChars(rawValue) {
        var trimmed = String(rawValue || "").trim()
        if (RavelConfig.setVimHintChars(trimmed)) {
            shortcutsRoot.vimHintCharsError = ""
            if (vimHintCharsInput.text !== RavelConfig.vimHintChars)
                vimHintCharsInput.text = RavelConfig.vimHintChars
        } else {
            shortcutsRoot.vimHintCharsError = qsTr("Use at least 4 unique letters (a\u2013z).")
        }
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            shortcutsRoot.refreshShortcutGroups()
            if (!vimHintCharsInput.activeFocus && vimHintCharsInput.text !== RavelConfig.vimHintChars) {
                vimHintCharsInput.text = RavelConfig.vimHintChars
                shortcutsRoot.vimHintCharsError = ""
            }
        }
    }

    readonly property var detectedLaunchers: PaletteProvider.detectedLaunchers || []
    readonly property string topDetectedName: String(PaletteProvider.topDetectedLauncherName || "")
    readonly property string effectiveProvider: String(PaletteProvider.effectivePaletteProvider || "builtin")
    readonly property string activeCommand: String(PaletteProvider.activeLauncherCommand || "")
    readonly property bool isExternalActive: effectiveProvider !== "builtin" && effectiveProvider !== "none"
    readonly property var builtinContextActions: ContextActionsManager.builtinActions || []
    readonly property var customContextActions: ContextActionsManager.customActions || []

    function formatActionScopesSubtitle(action) {
        if (!action)
            return ""
        var scopes = action.scopes || []
        var names = []
        for (var i = 0; i < scopes.length; ++i) {
            var s = String(scopes[i])
            if (s === "page")
                names.push(qsTr("Pages"))
            else if (s === "link")
                names.push(qsTr("Links"))
            else if (s === "selection")
                names.push(qsTr("Selection"))
            else if (s === "image")
                names.push(qsTr("Images"))
            else if (s === "video")
                names.push(qsTr("Videos"))
            else
                names.push(s)
        }
        var summary = names.join(", ")
        var prog = String(action.resolvedProgram || "")
        if (prog.length > 0)
            return summary.length > 0 ? (summary + " \u00B7 " + prog) : prog
        return summary
    }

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

    Timer {
        id: copiedCmdTimer
        interval: 1500
        repeat: false
        onTriggered: shortcutsRoot.copiedCommandFeedback = false
    }

    Component.onCompleted: {
        PaletteProvider.refreshLaunchers()
        shortcutsRoot.refreshShortcutGroups()
    }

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

    // ---- Right-Click Actions ("Send To Anything", RAV-10) ----
    SettingsCard {
        objectName: "settingsCard_actions"
        groupTitle: qsTr("Right-Click Actions")

        SettingsRow {
            objectName: "settingsRow_actions_enabled"
            title: qsTr("Enable Right-Click Actions")
            subtitle: qsTr("Show built-in and custom Send-To-Anything actions in web page right-click menus.")
            stacked: shortcutsRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: shortcutsRoot.controlsEnabled
            onRowClicked: RavelConfig.setActionsEnabled(!RavelConfig.actionsEnabled)

            SettingsToggle {
                objectName: "settingsControl_actions_enabled"
                enabled: shortcutsRoot.controlsEnabled
                currentValue: RavelConfig.actionsEnabled
                onActivated: function(val) {
                    RavelConfig.setActionsEnabled(Boolean(val))
                }
            }
        }

        Repeater {
            id: builtinActionsRepeater
            model: shortcutsRoot.builtinContextActions

            delegate: SettingsRow {
                id: builtinActionRow
                required property var modelData
                objectName: "settingsRow_action_" + String(modelData.id || "")
                title: String(modelData.label || modelData.id || "")
                subtitle: shortcutsRoot.formatActionScopesSubtitle(modelData)
                stacked: shortcutsRoot.stacked
                showDivider: true
                clickableRow: true
                rowEnabled: shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled
                onRowClicked: ContextActionsManager.setActionEnabled(String(modelData.id || ""), !Boolean(modelData.enabled))

                SettingsToggle {
                    objectName: "settingsControl_action_" + String(builtinActionRow.modelData.id || "")
                    enabled: shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled
                    currentValue: Boolean(builtinActionRow.modelData.enabled)
                    onActivated: function(val) {
                        ContextActionsManager.setActionEnabled(String(builtinActionRow.modelData.id || ""), Boolean(val))
                    }
                }
            }
        }

        Repeater {
            id: customActionsRepeater
            model: shortcutsRoot.customContextActions

            delegate: SettingsRow {
                id: customActionRow
                required property var modelData
                objectName: "settingsRow_customAction_" + String(modelData.id || "")
                title: String(modelData.label || modelData.id || "")
                subtitle: qsTr("Custom \u00B7 %1").arg(shortcutsRoot.formatActionScopesSubtitle(modelData))
                stacked: shortcutsRoot.stacked
                showDivider: true
                clickableRow: true
                rowEnabled: shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled && Boolean(modelData.tomlEnabled)
                onRowClicked: ContextActionsManager.setActionEnabled(String(modelData.id || ""), !Boolean(modelData.enabled))

                SettingsToggle {
                    objectName: "settingsControl_customAction_" + String(customActionRow.modelData.id || "")
                    enabled: shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled && Boolean(customActionRow.modelData.tomlEnabled)
                    currentValue: Boolean(customActionRow.modelData.enabled)
                    onActivated: function(val) {
                        ContextActionsManager.setActionEnabled(String(customActionRow.modelData.id || ""), Boolean(val))
                    }
                }
            }
        }

        // Actions folder row with Open Actions Folder button
        Item {
            id: actionsFolderRow
            objectName: "settingsRow_actions_folder"
            width: parent ? parent.width : 0
            implicitHeight: actionsFolderLayout.implicitHeight + 22
            height: implicitHeight

            Rectangle {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                height: 1
                color: Theme.settingsRowDivider
            }

            RowLayout {
                id: actionsFolderLayout
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                spacing: 12

                Column {
                    Layout.fillWidth: true
                    spacing: 2

                    Text {
                        width: parent.width
                        text: qsTr("Custom Actions Folder")
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody - 1
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    Text {
                        width: parent.width
                        text: shortcutsRoot.customContextActions.length > 0
                            ? qsTr("%1 custom action(s) loaded from %2")
                                  .arg(shortcutsRoot.customContextActions.length)
                                  .arg(ContextActionsManager.actionsDirDisplayPath)
                            : qsTr("Add action files in %1 to send pages, links, text, or videos straight to your favorite apps and scripts.")
                                  .arg(ContextActionsManager.actionsDirDisplayPath)
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.hintingPreference: Font.PreferNoHinting
                        wrapMode: Text.WordWrap
                    }
                }

                Rectangle {
                    id: openActionsFolderBtn
                    objectName: "settingsButton_openActionsFolder"
                    Layout.preferredWidth: openActionsFolderLabel.implicitWidth + 20
                    Layout.preferredHeight: 28
                    radius: 6
                    color: openActionsFolderMouse.pressed
                        ? Theme.fillPressed
                        : (openActionsFolderMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                    border.width: 1
                    border.color: openActionsFolderBtn.activeFocus ? Theme.focusRing : Theme.stroke
                    activeFocusOnTab: visible

                    Keys.onSpacePressed: ContextActionsManager.openActionsFolder()
                    Keys.onReturnPressed: ContextActionsManager.openActionsFolder()

                    Text {
                        id: openActionsFolderLabel
                        anchors.centerIn: parent
                        text: qsTr("Open Actions Folder")
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: openActionsFolderMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: ContextActionsManager.openActionsFolder()
                    }
                }
            }
        }
    }

    // ---- Vim Link Hints (RAV-12) ----
    SettingsCard {
        objectName: "settingsCard_vim"
        groupTitle: qsTr("Vim Link Hints")

        SettingsRow {
            objectName: "settingsRow_vim_enabled"
            title: qsTr("Enable Vim Link Hints")
            subtitle: qsTr("Press f to follow a link or button, Shift+F to open a link in a background tab, and Esc to cancel.")
            stacked: shortcutsRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: shortcutsRoot.controlsEnabled
            onRowClicked: RavelConfig.setVimEnabled(!RavelConfig.vimEnabled)

            SettingsToggle {
                objectName: "settingsControl_vim_enabled"
                enabled: shortcutsRoot.controlsEnabled
                currentValue: RavelConfig.vimEnabled
                onActivated: function(val) {
                    RavelConfig.setVimEnabled(Boolean(val))
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_vim_hint_chars"
            title: qsTr("Hint Characters")
            subtitle: qsTr("Letters used to label visible links (at least 4 unique letters).")
            caption: shortcutsRoot.vimHintCharsError
            captionActionLabel: (shortcutsRoot.vimHintCharsError.length > 0 || RavelConfig.vimHintChars !== "asdfghjkl")
                ? qsTr("Reset default")
                : ""
            onCaptionActionClicked: {
                shortcutsRoot.vimHintCharsError = ""
                RavelConfig.resetKey("vim", "hint_chars")
                vimHintCharsInput.text = RavelConfig.vimHintChars
            }
            stacked: shortcutsRoot.stacked
            showDivider: true
            rowEnabled: shortcutsRoot.controlsEnabled && RavelConfig.vimEnabled

            Rectangle {
                width: shortcutsRoot.stacked ? Math.min(parent.width, 220) : 168
                height: 30
                radius: 6
                color: Theme.fillMuted
                border.width: 1
                border.color: shortcutsRoot.vimHintCharsError.length > 0
                    ? Theme.danger
                    : (vimHintCharsInput.activeFocus ? Theme.focusRing : Theme.stroke)

                TextInput {
                    id: vimHintCharsInput
                    objectName: "settingsControl_vim_hint_chars"
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    verticalAlignment: TextInput.AlignVCenter
                    text: RavelConfig.vimHintChars
                    color: Theme.textPrimary
                    selectionColor: Theme.workspaceAccent
                    selectedTextColor: Theme.accentText
                    font.family: "monospace"
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    clip: true
                    enabled: shortcutsRoot.controlsEnabled && RavelConfig.vimEnabled
                    onEditingFinished: shortcutsRoot.applyVimHintChars(text)
                    onAccepted: shortcutsRoot.applyVimHintChars(text)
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
                    objectName: "settingsShortcutRow_" + scRow.index
                    required property var modelData
                    required property int index
                    title: String(modelData.label || "")
                    stacked: shortcutsRoot.stacked
                    showDivider: index > 0
                    rowEnabled: true

                    Flow {
                        id: shortcutBadgesFlow
                        objectName: "settingsShortcutBadgesFlow"
                        spacing: 8
                        width: scRow.availableControlWidth
                        anchors.right: shortcutsRoot.stacked ? undefined : parent.right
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
                                id: keyCapsDelegate
                                required property string modelData
                                sequence: keyCapsDelegate.modelData
                            }
                        }
                    }
                }
            }
        }
    }
}
