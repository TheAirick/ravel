import QtQuick
import QtQuick.Layouts
import Ravel.Shell
import "SettingsShortcutCatalog.js" as ShortcutCatalog

// Category E: Read-only Shortcuts reference (§2.6 E).
Column {
    id: shortcutsRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null

    readonly property var groups: {
        // Explicit dependencies so live custom shortcuts and peekEnabled tag stay reactive.
        var _k1 = RavelConfig.toggleSidebarKey
        var _k2 = RavelConfig.workspacePrevKey
        var _k3 = RavelConfig.workspaceNextKey
        var _p = RavelConfig.peekEnabled
        return ShortcutCatalog.shortcutGroups(RavelConfig)
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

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
                        width: parent ? parent.width : implicitWidth
                        layoutDirection: shortcutsRoot.stacked ? Qt.LeftToRight : Qt.RightToLeft

                        // Small "Off" tag when Mini Ravel is disabled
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
