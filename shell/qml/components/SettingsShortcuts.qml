import QtQuick
import QtQuick.Layouts
import Ravel.Shell
import "SettingsShortcutCatalog.js" as ShortcutCatalog

// Category E: Command Palette & Launcher settings (RAV-8) + Shortcuts reference (§2.6 E).
SettingsShortcutsRows {
    id: shortcutsRoot

    property var groups: ShortcutCatalog.shortcutGroups(RavelConfig)

    function refreshShortcutGroups() {
        shortcutsRoot.groups = ShortcutCatalog.shortcutGroups(RavelConfig)
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() { shortcutsRoot.refreshShortcutGroups() }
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

        Repeater { model: 1; delegate: shortcutsRoot.row_actions_enabled }

        Repeater {
            id: builtinActionsRepeater
            model: shortcutsRoot.builtinContextActions

            delegate: shortcutsRoot.row_action_
        }

        Repeater {
            id: customActionsRepeater
            model: shortcutsRoot.customContextActions

            delegate: shortcutsRoot.row_customAction_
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

        Repeater { model: 1; delegate: shortcutsRoot.row_vim_enabled }

        Repeater { model: 1; delegate: shortcutsRoot.row_vim_hint_chars }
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
                                color: Theme.settingsWarningText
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
