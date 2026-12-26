import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Appearance page (RAV-51 §1.2): Theme, App Icon, Glass, Layout, Motion. Site Boosts moved to its own page.
SettingsAppearanceRows {
    id: appearanceRoot

    property bool confirmReset: false

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: appearanceRoot.confirmReset = false
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // Info banner when a theme file is active (§2.6 A)
    SettingsBanner {
        objectName: "settingsThemeFileBanner"
        visible: appearanceRoot.hasThemeFile
        width: parent.width
        variant: "info"
        text: qsTr("Your theme file is in use. Choices here take priority over it.")
        actionLabel: qsTr("Open theme file")
        onActionClicked: RavelConfig.openThemeFile()
    }

    // ---- Theme group ----
    SettingsCard {
        groupTitle: qsTr("Theme")

        Repeater { model: 1; delegate: appearanceRoot.row_theme_mode }

        Repeater { model: 1; delegate: appearanceRoot.row_theme_accent }
    }

    // ---- App Icon group ----
    SettingsCard {
        objectName: "settingsCard_app_icon"
        groupTitle: qsTr("App Icon")

        Repeater { model: 1; delegate: appearanceRoot.row_appearance_app_icon }

        Repeater { model: 1; delegate: appearanceRoot.row_appearance_app_icon_desktop }
    }

    // ---- Glass group ----
    SettingsCard {
        groupTitle: qsTr("Glass")

        Repeater { model: 1; delegate: appearanceRoot.row_window_glass }

        Repeater { model: 1; delegate: appearanceRoot.row_theme_glass_opacity }

        Repeater { model: 1; delegate: appearanceRoot.row_theme_glass_tint }
    }

    // ---- Layout group ----
    SettingsCard {
        groupTitle: qsTr("Layout")

        Repeater { model: 1; delegate: appearanceRoot.row_chrome_mode }

        Repeater { model: 1; delegate: appearanceRoot.row_sidebar_side }

        Repeater { model: 1; delegate: appearanceRoot.row_sidebar_density }

        Repeater { model: 1; delegate: appearanceRoot.row_window_inset }

        Repeater { model: 1; delegate: appearanceRoot.row_window_radius }

        Repeater { model: 1; delegate: appearanceRoot.row_window_controls }

    }

    // Two-click footer reset button + the welcome again (§2.6 A & RAV-182)
    Item {
        width: parent.width
        height: 28

        Text {
            objectName: "settingsButton_showWelcome"
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Show the welcome again")
            color: showWelcomeMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting

            MouseArea {
                id: showWelcomeMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: OnboardingManager.show()
            }
        }

        Text {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: appearanceRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Appearance")
            color: appearanceRoot.confirmReset
                ? Theme.danger
                : (resetAppMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            opacity: appearanceRoot.controlsEnabled ? 1.0 : 0.45

            MouseArea {
                id: resetAppMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: appearanceRoot.controlsEnabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (appearanceRoot.confirmReset) {
                        resetConfirmTimer.stop()
                        appearanceRoot.confirmReset = false
                        RavelConfig.resetCategory("appearance")
                    } else {
                        appearanceRoot.confirmReset = true
                        resetConfirmTimer.restart()
                    }
                }
            }
        }
    }

    // ---- Motion ----
    SettingsCard {
        groupTitle: qsTr("Motion")

        Repeater { model: 1; delegate: appearanceRoot.row_motion_mode }

        // RAV-53 Q4: how much springs overshoot. Off (but still showing the saved level) while
        // motion is reduced, picked or from the desktop.
        Repeater { model: 1; delegate: appearanceRoot.row_motion_bounce }
    }
}
