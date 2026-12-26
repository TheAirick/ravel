import QtQuick
import Ravel.Shell

// Tabs page (RAV-51 §1.2): Essentials, Opening, Closing, Tidying.
SettingsTabsRows {
    id: tabsRoot

    property var pageHost: null
    property bool confirmReset: false

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: tabsRoot.confirmReset = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Essentials ----
    SettingsCard {
        groupTitle: qsTr("Essentials")

        Repeater { model: 1; delegate: tabsRoot.row_tabs_essential_glow }
    }

    // ---- Start page (RAV-67) ----
    SettingsCard {
        objectName: "settingsCard_tabs_start_page"
        groupTitle: qsTr("Start page")

        Repeater { model: 1; delegate: tabsRoot.row_tabs_new_tab_page }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_new_tab_url }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_start_page_layout }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_start_page_shortcut_labels }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_start_page_shortcuts }
    }

    // ---- Closing ----
    SettingsCard {
        groupTitle: qsTr("Closing")

        Repeater { model: 1; delegate: tabsRoot.row_tabs_close_button_behavior }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_show_close_on_active }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_hover_cards }
    }

    // ---- Opening ----
    SettingsCard {
        groupTitle: qsTr("Opening")

        Repeater { model: 1; delegate: tabsRoot.row_tabs_link_open_position }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_switch_on_middle_click }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_inherit_folder }

        Repeater { model: 1; delegate: tabsRoot.row_sidebar_new_tab_position }
    }

    // ---- Tidying ----
    SettingsCard {
        groupTitle: qsTr("Tidying")

        Repeater { model: 1; delegate: tabsRoot.row_tabs_archive_after }

        Repeater { model: 1; delegate: tabsRoot.row_sidebar_stack_popover_trigger }

        Repeater { model: 1; delegate: tabsRoot.row_tabs_collapsed_group_shows }
    }

    // ---- Sleep & Memory: moved to Performance (RAV-51 §1.2) ----
    SettingsCard {
        groupTitle: qsTr("Sleep & Memory")

        SettingsRow {
            objectName: "settingsRow_tabs_sleep_moved"
            title: qsTr("Sleep and memory settings moved to Performance")
            kind: "page"
            stacked: tabsRoot.stacked
            showDivider: false
            clickableRow: true
            onRowClicked: if (tabsRoot.pageHost) tabsRoot.pageHost.navigateTo("performance")
        }
    }

    // Two-click footer reset button
    Item {
        width: parent.width
        height: 28

        Text {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: tabsRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Tabs")
            color: tabsRoot.confirmReset
                ? Theme.danger
                : (resetTabsMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            opacity: tabsRoot.controlsEnabled ? 1.0 : 0.45

            MouseArea {
                id: resetTabsMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: tabsRoot.controlsEnabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (tabsRoot.confirmReset) {
                        resetConfirmTimer.stop()
                        tabsRoot.confirmReset = false
                        RavelConfig.resetCategory("page:tabs")
                    } else {
                        tabsRoot.confirmReset = true
                        resetConfirmTimer.restart()
                    }
                }
            }
        }
    }
}
