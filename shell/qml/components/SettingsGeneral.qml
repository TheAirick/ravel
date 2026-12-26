import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// RAV-51 General page: Search, Command Palette, Mini Ravel and Your Data (§1.2, Q2 A).
// The Search card came from Tabs, Command Palette from Shortcuts, Mini Ravel from Media.
SettingsGeneralRows {
    id: generalRoot

    // SettingsPage; page rows call pageHost.navigateTo(route).
    property var pageHost: null
    property bool confirmReset: false
    property bool copiedCommandFeedback: false

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: generalRoot.confirmReset = false
    }

    Timer {
        id: copiedCmdTimer
        interval: 1500
        repeat: false
        onTriggered: generalRoot.copiedCommandFeedback = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Search (RAV-39) ----
    SettingsCard {
        groupTitle: qsTr("Search")

        Repeater { model: 1; delegate: generalRoot.row_search_engine }

        Repeater { model: 1; delegate: generalRoot.row_search_custom_url }
    }

    // ---- Scrolling (RAV-85) ----
    SettingsCard {
        groupTitle: qsTr("Scrolling")

        Repeater { model: 1; delegate: generalRoot.row_scrolling_smooth }
    }

    // ---- Command Palette & Launcher card (RAV-8) ----
    SettingsCard {
        objectName: "settingsCard_palette"
        groupTitle: qsTr("Command Palette")

        Repeater { model: 1; delegate: generalRoot.row_palette_provider }

        Repeater { model: 1; delegate: generalRoot.row_palette_enabled }

        Repeater { model: 1; delegate: generalRoot.row_palette_disable_builtin_when_external }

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
                    visible: !generalRoot.isExternalActive
                    width: parent.width
                    text: generalRoot.effectiveProvider === "none"
                        ? qsTr("Command palette is off. Pick Built-in or a desktop launcher above to turn it back on.")
                        : qsTr("Ready \u2014 press %1 in Ravel to search tabs, Spaces, and actions (Tab switches views).").arg(RavelConfig.paletteShortcut)
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Text {
                    objectName: "settingsText_paletteDisabledHint"
                    visible: generalRoot.isExternalActive && !RavelConfig.paletteEnabled
                    width: parent.width
                    text: qsTr("Turn on \u201CLet your desktop launcher search Ravel\u201D above for this launcher to connect.")
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                RowLayout {
                    visible: generalRoot.isExternalActive && RavelConfig.paletteEnabled && generalRoot.activeCommand.length > 0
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
                            text: generalRoot.activeCommand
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
                            text: generalRoot.copiedCommandFeedback ? qsTr("Copied \u2713") : qsTr("Copy Command")
                            color: generalRoot.copiedCommandFeedback ? Theme.workspaceAccent : Theme.textPrimary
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
                                if (generalRoot.tabManager && generalRoot.tabManager.copyTextToClipboard(generalRoot.activeCommand)) {
                                    generalRoot.copiedCommandFeedback = true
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

    // ---- Mini Ravel ----
    SettingsCard {
        groupTitle: qsTr("Mini Ravel")

        Repeater { model: 1; delegate: generalRoot.row_peek_enabled }

        Repeater { model: 1; delegate: generalRoot.row_peek_open_external_links_in_peek }

        Repeater { model: 1; delegate: generalRoot.row_peek_new_tab_links }

        Repeater { model: 1; delegate: generalRoot.row_peek_pinned_links }

        Repeater { model: 1; delegate: generalRoot.row_peek_tab_links }
    }

    // ---- Your Data ----
    SettingsCard {
        objectName: "settingsCard_your_data"
        groupTitle: qsTr("Your Data")

        SettingsRow {
            objectName: "settingsRow_import"
            title: qsTr("Import from another browser")
            subtitle: qsTr("Bookmarks, pinned tabs and Essentials from Ardia, Chromium, Helium or Firefox.")
            kind: "page"
            stacked: generalRoot.stacked
            showDivider: false
            clickableRow: true
            onRowClicked: if (generalRoot.pageHost) generalRoot.pageHost.navigateTo("general/import")
        }

        SettingsRow {
            objectName: "settingsRow_config_folder"
            title: qsTr("Open the config folder")
            detail: RavelConfig.configDirDisplayPath
            kind: "link"
            stacked: generalRoot.stacked
            clickableRow: true
            onRowClicked: RavelConfig.openConfigFolder()
        }
    }

    SettingsResetFooter {
        label: qsTr("Reset General")
        category: "page:general"
        enabledState: generalRoot.controlsEnabled
    }
}
