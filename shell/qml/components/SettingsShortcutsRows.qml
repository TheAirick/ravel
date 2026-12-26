import QtQuick
import QtQuick.Layouts
import Ravel.Shell

SettingsRows {
    id: shortcutsRoot

    property string vimHintCharsError: ""

    function applyVimHintChars(rawValue) {
        var trimmed = String(rawValue || "").trim()
        if (RavelConfig.setVimHintChars(trimmed)) {
            shortcutsRoot.vimHintCharsError = ""
            if (hintField.text !== RavelConfig.vimHintChars)
                hintField.text = RavelConfig.vimHintChars
        } else {
            shortcutsRoot.vimHintCharsError = qsTr("Use at least 4 unique letters (a\u2013z).")
        }
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            if (hintField && !hintField.activeFocus && hintField.text !== RavelConfig.vimHintChars) {
                hintField.text = RavelConfig.vimHintChars
                shortcutsRoot.vimHintCharsError = ""
            }
        }
    }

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

    property Item hintField: null
    function componentFor(entry) {
        if (entry.id.startsWith("action_"))
            return row_action_
        if (entry.id.startsWith("customAction_"))
            return row_customAction_
        return this["row_" + entry.id] || null
    }

    readonly property Component row_actions_enabled: SettingsRow {
        objectName: "settingsRow_actions_enabled"
        title: qsTr("Enable right-click actions")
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

    readonly property Component row_action_: SettingsRow {
        id: builtinActionRow
        required property var modelData
        readonly property var source: shortcutsRoot.inSearch
            ? (shortcutsRoot.builtinContextActions.find(item => String(item.id) === modelData.id.slice(7)) || ({}))
            : modelData
        objectName: "settingsRow_action_" + String(source.id || "")
        title: String(source.label || source.id || "")
        subtitle: shortcutsRoot.formatActionScopesSubtitle(source)
        stacked: shortcutsRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: Boolean(source.id) && shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled
        onRowClicked: ContextActionsManager.setActionEnabled(String(source.id || ""), !Boolean(source.enabled))

        SettingsToggle {
            objectName: "settingsControl_action_" + String(builtinActionRow.source.id || "")
            enabled: shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled
            currentValue: Boolean(builtinActionRow.source.enabled)
            onActivated: function(val) {
                ContextActionsManager.setActionEnabled(String(builtinActionRow.source.id || ""), Boolean(val))
            }
        }
    }

    readonly property Component row_customAction_: SettingsRow {
        id: customActionRow
        required property var modelData
        readonly property var source: shortcutsRoot.inSearch
            ? (shortcutsRoot.customContextActions.find(item => String(item.id) === modelData.id.slice(13)) || ({}))
            : modelData
        objectName: "settingsRow_customAction_" + String(source.id || "")
        title: String(source.label || source.id || "")
        subtitle: qsTr("Custom \u00B7 %1").arg(shortcutsRoot.formatActionScopesSubtitle(source))
        stacked: shortcutsRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: Boolean(source.id) && shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled && Boolean(source.tomlEnabled)
        onRowClicked: ContextActionsManager.setActionEnabled(String(source.id || ""), !Boolean(source.enabled))

        SettingsToggle {
            objectName: "settingsControl_customAction_" + String(customActionRow.source.id || "")
            enabled: shortcutsRoot.controlsEnabled && RavelConfig.actionsEnabled && Boolean(customActionRow.source.tomlEnabled)
            currentValue: Boolean(customActionRow.source.enabled)
            onActivated: function(val) {
                ContextActionsManager.setActionEnabled(String(customActionRow.source.id || ""), Boolean(val))
            }
        }
    }

    readonly property Component row_vim_enabled: SettingsRow {
        objectName: "settingsRow_vim_enabled"
        title: qsTr("Enable Vim link hints")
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

    readonly property Component row_vim_hint_chars: SettingsRow {
        objectName: "settingsRow_vim_hint_chars"
        showHelpInSearch: true
        title: qsTr("Hint characters")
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
                Component.onCompleted: shortcutsRoot.hintField = vimHintCharsInput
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
                // Also when the saved letters are typed again: that clears an earlier error and writes nothing.
                onEditingFinished: if (enabled) shortcutsRoot.applyVimHintChars(text)
            }
        }
    }
}
