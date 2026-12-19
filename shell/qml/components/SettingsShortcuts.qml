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

    Component.onCompleted: {
        shortcutsRoot.refreshShortcutGroups()
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Right-Click Actions ("Send To Anything", RAV-10) ----
    SettingsCard {
        objectName: "settingsCard_actions"
        groupTitle: qsTr("Right-Click Actions")

        SettingsRow {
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

        SettingsRow {
            objectName: "settingsRow_vim_hint_chars"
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
