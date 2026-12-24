import QtQuick
import Ravel.Shell

// Tabs page (RAV-51 §1.2): Essentials, Opening, Closing, Tidying.
Column {
    id: tabsRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var pageHost: null
    property string newTabUrlError: ""
    property bool confirmReset: false

    function applyNewTabUrlText(rawText) {
        var trimmed = String(rawText || "").trim()
        if (trimmed.length === 0) {
            newTabUrlError = ""
            RavelConfig.setNewTabUrl("")
            return
        }
        var err = RavelConfig.validateNewTabUrl(trimmed)
        newTabUrlError = err
        if (err.length === 0)
            RavelConfig.setNewTabUrl(trimmed)
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            if (!newTabUrlInput.activeFocus && newTabUrlInput.text !== RavelConfig.newTabUrl) {
                newTabUrlInput.text = RavelConfig.newTabUrl
                tabsRoot.newTabUrlError = RavelConfig.newTabUrlError
            }
        }
    }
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

        SettingsRow {
            objectName: "settingsRow_tabs_essential_glow"
            title: qsTr("Essential tab glow")
            subtitle: qsTr("The glow around your active Essential.")
            stacked: tabsRoot.stacked
            showDivider: false
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_tabs_essential_glow"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.essentialGlow
                model: [
                    { value: "favicon", label: qsTr("Site Colors") },
                    { value: "workspace", label: qsTr("Space Accent") },
                    { value: "os-theme", label: qsTr("Desktop Accent") },
                    { value: "none", label: qsTr("None") }
                ]
                onActivated: function(v) { RavelConfig.setEssentialGlow(String(v)) }
            }
        }
    }

    // ---- Start page (RAV-67) ----
    SettingsCard {
        objectName: "settingsCard_tabs_start_page"
        groupTitle: qsTr("Start page")

        SettingsRow {
            objectName: "settingsRow_tabs_new_tab_page"
            title: qsTr("New tabs open")
            subtitle: qsTr("Also used when closing your last tab.")
            infoTip: qsTr("Start page uses no web memory. A website opens your address as a draft. Closing your last tab never wakes a sleeping tab.")
            stacked: tabsRoot.stacked
            showDivider: false
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_tabs_new_tab_page"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.newTabPage
                model: [
                    { value: "start-page", label: qsTr("Start page") },
                    { value: "website", label: qsTr("A website") },
                    { value: "search-box", label: qsTr("Just the search box") }
                ]
                onActivated: function(v) { RavelConfig.setNewTabPage(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_new_tab_url"
            title: qsTr("Website address")
            subtitle: qsTr("Opens as a draft until you interact with it.")
            caption: tabsRoot.newTabUrlError.length > 0 ? qsTr("That doesn't look like a web address.") : ""
            captionDanger: tabsRoot.newTabUrlError.length > 0
            indent: true
            rowExpanded: RavelConfig.newTabPage === "website"
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled

            Rectangle {
                implicitWidth: Math.min(280, parent && parent.availableWidth !== undefined ? parent.availableWidth : (parent ? parent.width : 280))
                implicitHeight: 30
                width: implicitWidth
                height: implicitHeight
                radius: Theme.radiusControl
                color: Theme.fillMuted
                border.width: newTabUrlInput.activeFocus || tabsRoot.newTabUrlError.length > 0 ? 1.5 : 1
                border.color: tabsRoot.newTabUrlError.length > 0
                    ? Theme.danger
                    : (newTabUrlInput.activeFocus ? Theme.focusRing : Theme.stroke)

                WonderIcon {
                    id: newTabUrlGlobe
                    anchors.left: parent.left
                    anchors.leftMargin: 9
                    anchors.verticalCenter: parent.verticalCenter
                    name: "globe"
                    opticalSize: 14
                    color: Theme.textSecondary
                }

                WonderIcon {
                    id: newTabUrlValidIcon
                    objectName: "settingsNewTabUrlValidIcon"
                    visible: tabsRoot.newTabUrlError.length === 0
                        && RavelConfig.newTabUrlValid
                        && newTabUrlInput.text.trim().length > 0
                    anchors.right: parent.right
                    anchors.rightMargin: 9
                    anchors.verticalCenter: parent.verticalCenter
                    name: "check"
                    opticalSize: 14
                    color: Theme.success
                }

                Text {
                    visible: newTabUrlInput.text.length === 0
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: newTabUrlGlobe.right
                    anchors.right: newTabUrlValidIcon.visible ? newTabUrlValidIcon.left : parent.right
                    anchors.leftMargin: 7
                    anchors.rightMargin: 8
                    text: qsTr("kagi.com or https://example.com")
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }

                TextInput {
                    id: newTabUrlInput
                    objectName: "settingsControl_tabs_new_tab_url"
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.left: newTabUrlGlobe.right
                    anchors.right: newTabUrlValidIcon.visible ? newTabUrlValidIcon.left : parent.right
                    anchors.leftMargin: 7
                    anchors.rightMargin: 8
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.textPrimary
                    selectionColor: Theme.workspaceAccent
                    selectedTextColor: Theme.accentText
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    clip: true
                    selectByMouse: true
                    text: RavelConfig.newTabUrl

                    onTextEdited: tabsRoot.applyNewTabUrlText(text)
                    onAccepted: tabsRoot.applyNewTabUrlText(text)
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_start_page_layout"
            title: qsTr("Start page layout")
            subtitle: qsTr("Choose what appears on your start page.")
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled

            SettingsDropdown {
                objectName: "settingsControl_tabs_start_page_layout"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.startPageLayout
                model: [
                    { value: "search-only", label: qsTr("Search only") },
                    { value: "search-and-shortcuts", label: qsTr("Search and shortcuts") },
                    { value: "full", label: qsTr("Search, shortcuts and recently closed") }
                ]
                onActivated: function(v) { RavelConfig.setStartPageLayout(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_start_page_shortcut_labels"
            title: qsTr("Shortcut labels")
            subtitle: qsTr("Show site names under shortcut icons.")
            indent: true
            rowExpanded: RavelConfig.startPageLayout !== "search-only"
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setStartPageShortcutLabels(!RavelConfig.startPageShortcutLabels)

            SettingsToggle {
                objectName: "settingsControl_tabs_start_page_shortcut_labels"
                currentValue: RavelConfig.startPageShortcutLabels
                onActivated: function(v) { RavelConfig.setStartPageShortcutLabels(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_start_page_shortcuts"
            title: qsTr("Shortcuts show")
            subtitle: qsTr("Which shortcut tiles appear below the search box.")
            infoTip: qsTr("Your own shortcuts are stored per Space. Add tiles with the + button or right-click a tab and pick Add to start page.")
            indent: true
            rowExpanded: RavelConfig.startPageLayout !== "search-only"
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_tabs_start_page_shortcuts"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.startPageShortcuts
                model: [
                    { value: "essentials", label: qsTr("Your Essentials") },
                    { value: "custom", label: qsTr("Your own") },
                    { value: "both", label: qsTr("Both") }
                ]
                onActivated: function(v) { RavelConfig.setStartPageShortcuts(String(v)) }
            }
        }
    }

    // ---- Closing ----
    SettingsCard {
        groupTitle: qsTr("Closing")

        SettingsRow {
            objectName: "settingsRow_tabs_close_button_behavior"
            title: qsTr("Hover close button")
            subtitle: qsTr("What the \u00D7 on a tab does first.")
            stacked: tabsRoot.stacked
            showDivider: false
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_tabs_close_button_behavior"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.closeButtonBehavior
                model: [
                    { value: "unload-then-close", label: qsTr("Unload, then Close") },
                    { value: "close", label: qsTr("Close Immediately") }
                ]
                onActivated: function(v) { RavelConfig.setCloseButtonBehavior(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_show_close_on_active"
            title: qsTr("Always show close on the active tab")
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setShowCloseOnActive(!RavelConfig.showCloseOnActive)

            SettingsToggle {
                objectName: "settingsControl_tabs_show_close_on_active"
                currentValue: RavelConfig.showCloseOnActive
                onActivated: function(v) { RavelConfig.setShowCloseOnActive(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_hover_cards"
            title: qsTr("Show tab hover cards")
            subtitle: qsTr("Pause on a tab to see its title and quick actions.")
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setTabHoverCards(!RavelConfig.tabHoverCards)

            SettingsToggle {
                objectName: "settingsControl_tabs_hover_cards"
                currentValue: RavelConfig.tabHoverCards
                onActivated: function(v) { RavelConfig.setTabHoverCards(Boolean(v)) }
            }
        }
    }

    // ---- Opening ----
    SettingsCard {
        groupTitle: qsTr("Opening")

        SettingsRow {
            objectName: "settingsRow_tabs_link_open_position"
            title: qsTr("Middle-clicked links open")
            subtitle: qsTr("Where new tabs from links appear.")
            stacked: tabsRoot.stacked
            showDivider: false
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_tabs_link_open_position"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.linkOpenPosition
                model: [
                    { value: "below-active", label: qsTr("Below Active Tab") },
                    { value: "bottom", label: qsTr("Bottom of List") },
                    { value: "top", label: qsTr("Top of List") }
                ]
                onActivated: function(v) { RavelConfig.setLinkOpenPosition(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_switch_on_middle_click"
            title: qsTr("Switch to the new tab on middle-click")
            subtitle: qsTr("Leave this off to keep reading the current page when you middle-click a link.")
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setSwitchOnMiddleClick(!RavelConfig.switchOnMiddleClick)

            SettingsToggle {
                objectName: "settingsControl_tabs_switch_on_middle_click"
                currentValue: RavelConfig.switchOnMiddleClick
                onActivated: function(v) { RavelConfig.setSwitchOnMiddleClick(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_inherit_folder"
            title: qsTr("Keep folder links in their folder")
            subtitle: qsTr("Links from a tab in a folder open in that folder.")
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setInheritFolder(!RavelConfig.inheritFolder)

            SettingsToggle {
                objectName: "settingsControl_tabs_inherit_folder"
                currentValue: RavelConfig.inheritFolder
                onActivated: function(v) { RavelConfig.setInheritFolder(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_sidebar_new_tab_position"
            title: qsTr("New tab position")
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_sidebar_new_tab_position"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.newTabPosition
                model: [
                    { value: "bottom", label: qsTr("Bottom") },
                    { value: "top", label: qsTr("Top") }
                ]
                onActivated: function(v) { RavelConfig.setNewTabPosition(String(v)) }
            }
        }
    }

    // ---- Tidying ----
    SettingsCard {
        groupTitle: qsTr("Tidying")

        SettingsRow {
            objectName: "settingsRow_tabs_archive_after"
            title: qsTr("Auto-archive idle tabs")
            subtitle: qsTr("Unused Today tabs move to the Archive.")
            stacked: tabsRoot.stacked
            showDivider: false
            rowEnabled: tabsRoot.controlsEnabled

            SettingsDropdown {
                objectName: "settingsControl_tabs_archive_after"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.archiveAfter
                model: [
                    { value: "12h", label: qsTr("12 hours") },
                    { value: "24h", label: qsTr("24 hours") },
                    { value: "7d", label: qsTr("7 days") },
                    { value: "30d", label: qsTr("30 days") },
                    { value: "never", label: qsTr("Never") }
                ]
                onActivated: function(v) { RavelConfig.setArchiveAfter(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_sidebar_stack_popover_trigger"
            title: qsTr("Stacked tabs open on")
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_sidebar_stack_popover_trigger"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.stackPopoverTrigger
                model: [
                    { value: "click", label: qsTr("Click") },
                    { value: "hover", label: qsTr("Hover") }
                ]
                onActivated: function(v) { RavelConfig.setStackPopoverTrigger(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_tabs_collapsed_group_shows"
            title: qsTr("Collapsed folder shows")
            subtitle: qsTr("Which tabs stay visible when a folder is closed.")
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_tabs_collapsed_group_shows"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.collapsedGroupShows
                model: [
                    { value: "active", label: qsTr("Active Tab") },
                    { value: "active-and-loaded", label: qsTr("Active & Loaded") },
                    { value: "none", label: qsTr("Hide All") }
                ]
                onActivated: function(v) { RavelConfig.setCollapsedGroupShows(String(v)) }
            }
        }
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
