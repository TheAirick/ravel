import QtQuick
import Ravel.Shell

// Category B: Tabs & Folders (§2.6 B).
Column {
    id: tabsRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property bool confirmReset: false
    property string customSearchError: ""
    property bool _syncingCustomSearch: false

    Timer {
        id: resetConfirmTimer
        interval: 3000
        repeat: false
        onTriggered: tabsRoot.confirmReset = false
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            if (!customSearchUrlInput.activeFocus && customSearchUrlInput.text !== RavelConfig.searchCustomUrl) {
                tabsRoot._syncingCustomSearch = true
                customSearchUrlInput.text = RavelConfig.searchCustomUrl
                tabsRoot._syncingCustomSearch = false
                tabsRoot.customSearchError = (RavelConfig.searchEngine === "custom" && RavelConfig.searchCustomUrl.length > 0)
                    ? RavelConfig.validateSearchCustomUrl(RavelConfig.searchCustomUrl)
                    : ""
            }
        }
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Search (RAV-39) ----
    SettingsCard {
        groupTitle: qsTr("Search")

        SettingsRow {
            objectName: "settingsRow_search_engine"
            title: qsTr("Default search engine")
            subtitle: qsTr("Used when you type search words into the address bar.")
            stacked: tabsRoot.stacked
            showDivider: false
            rowEnabled: tabsRoot.controlsEnabled

            SettingsDropdown {
                id: searchEngineDropdown
                objectName: "settingsControl_search_engine"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.searchEngine
                model: RavelConfig.searchEnginePresets
                onActivated: function(v) {
                    var next = String(v)
                    RavelConfig.setSearchEngine(next)
                    if (next === "custom") {
                        tabsRoot.customSearchError = customSearchUrlInput.text.trim().length > 0
                            ? RavelConfig.validateSearchCustomUrl(customSearchUrlInput.text)
                            : ""
                        Qt.callLater(function() {
                            customSearchUrlInput.forceActiveFocus()
                            customSearchUrlInput.selectAll()
                        })
                    } else {
                        tabsRoot.customSearchError = ""
                    }
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_search_custom_url"
            visible: RavelConfig.searchEngine === "custom"
            title: qsTr("Custom search URL")
            subtitle: qsTr("Enter a web address with %s where your search words go.")
            caption: {
                if (tabsRoot.customSearchError.length > 0)
                    return tabsRoot.customSearchError
                if (customSearchUrlInput.text.trim().length === 0)
                    return qsTr("Include %s where your search words go")
                return ""
            }
            captionDanger: tabsRoot.customSearchError.length > 0
            stacked: true
            rowEnabled: tabsRoot.controlsEnabled

            Rectangle {
                width: parent ? parent.width : 0
                height: 30
                radius: Theme.radiusControl
                color: Theme.fillMuted
                border.width: customSearchUrlInput.activeFocus || tabsRoot.customSearchError.length > 0 ? 1.5 : 1
                border.color: tabsRoot.customSearchError.length > 0
                    ? Theme.danger
                    : (customSearchUrlInput.activeFocus ? Theme.focusRing : Theme.stroke)

                Text {
                    visible: customSearchUrlInput.text.length === 0
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    text: "https://example.com/search?q=%s"
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                }

                TextInput {
                    id: customSearchUrlInput
                    objectName: "settingsControl_search_custom_url"
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.textPrimary
                    selectionColor: Theme.workspaceAccent
                    selectedTextColor: Theme.accentText
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    clip: true
                    selectByMouse: true
                    text: RavelConfig.searchCustomUrl

                    onTextEdited: {
                        if (tabsRoot._syncingCustomSearch)
                            return
                        var trimmed = text.trim()
                        if (trimmed.length === 0) {
                            tabsRoot.customSearchError = ""
                            RavelConfig.setSearchCustomUrl("")
                            return
                        }
                        var err = RavelConfig.validateSearchCustomUrl(trimmed)
                        tabsRoot.customSearchError = err
                        if (err.length === 0)
                            RavelConfig.setSearchCustomUrl(trimmed)
                    }

                    onAccepted: {
                        var trimmed = text.trim()
                        if (trimmed.length === 0) {
                            tabsRoot.customSearchError = ""
                            RavelConfig.setSearchCustomUrl("")
                            return
                        }
                        var err = RavelConfig.validateSearchCustomUrl(trimmed)
                        tabsRoot.customSearchError = err
                        if (err.length === 0)
                            RavelConfig.setSearchCustomUrl(trimmed)
                    }
                }
            }
        }
    }

    // ---- Essentials ----
    SettingsCard {
        groupTitle: qsTr("Essentials")

        SettingsRow {
            objectName: "settingsRow_tabs_essential_glow"
            title: qsTr("Essential Tab Glow")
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

    // ---- Closing ----
    SettingsCard {
        groupTitle: qsTr("Closing")

        SettingsRow {
            objectName: "settingsRow_tabs_close_button_behavior"
            title: qsTr("Hover Close Button")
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
            title: qsTr("Always Show Close on Active Tab")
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
            title: qsTr("Middle-Click Links Open")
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
            objectName: "settingsRow_tabs_inherit_folder"
            title: qsTr("Keep Folder Links in Their Folder")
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
            title: qsTr("New Tab Position")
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
            title: qsTr("Auto-Archive Idle Tabs")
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
            title: qsTr("Stacked Tabs Open On")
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
            title: qsTr("Collapsed Folder Shows")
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

    // ---- Memory & Power (RAV-7) ----
    SettingsCard {
        groupTitle: qsTr("Memory & Power")

        SettingsRow {
            objectName: "settingsRow_lifecycle_enabled"
            title: qsTr("Automatic Tab Freezing")
            subtitle: qsTr("Pause idle background tabs to save battery and memory.")
            stacked: tabsRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setLifecycleEnabled(!RavelConfig.lifecycleEnabled)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_enabled"
                currentValue: RavelConfig.lifecycleEnabled
                onActivated: function(v) { RavelConfig.setLifecycleEnabled(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_freeze_after"
            title: qsTr("Pause Idle Tabs After")
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled && RavelConfig.lifecycleEnabled

            SettingsDropdown {
                objectName: "settingsControl_lifecycle_freeze_after"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.lifecycleFreezeAfter
                model: [
                    { value: "30s", label: qsTr("30 seconds") },
                    { value: "1m", label: qsTr("1 minute") },
                    { value: "2m", label: qsTr("2 minutes") },
                    { value: "5m", label: qsTr("5 minutes") },
                    { value: "10m", label: qsTr("10 minutes") },
                    { value: "30m", label: qsTr("30 minutes") },
                    { value: "never", label: qsTr("Never") }
                ]
                onActivated: function(v) { RavelConfig.setLifecycleFreezeAfter(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_discard_after"
            title: qsTr("Unload Inactive Tabs After")
            stacked: tabsRoot.stacked
            rowEnabled: tabsRoot.controlsEnabled && RavelConfig.lifecycleEnabled

            SettingsDropdown {
                objectName: "settingsControl_lifecycle_discard_after"
                clampContainer: tabsRoot.clampContainer
                currentValue: RavelConfig.lifecycleDiscardAfter
                model: [
                    { value: "5m", label: qsTr("5 minutes") },
                    { value: "15m", label: qsTr("15 minutes") },
                    { value: "30m", label: qsTr("30 minutes") },
                    { value: "1h", label: qsTr("1 hour") },
                    { value: "2h", label: qsTr("2 hours") },
                    { value: "never", label: qsTr("Never") }
                ]
                onActivated: function(v) { RavelConfig.setLifecycleDiscardAfter(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_psi_discard"
            title: qsTr("Free Memory Under Pressure")
            subtitle: qsTr("Automatically unload idle tabs when system memory runs low.")
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled && RavelConfig.lifecycleEnabled
            onRowClicked: RavelConfig.setLifecyclePsiDiscard(!RavelConfig.lifecyclePsiDiscard)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_psi_discard"
                currentValue: RavelConfig.lifecyclePsiDiscard
                onActivated: function(v) { RavelConfig.setLifecyclePsiDiscard(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_exempt_pinned"
            title: qsTr("Keep Pinned & Essential Tabs Awake")
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setLifecycleExemptPinned(!RavelConfig.lifecycleExemptPinned)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_exempt_pinned"
                currentValue: RavelConfig.lifecycleExemptPinned
                onActivated: function(v) { RavelConfig.setLifecycleExemptPinned(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_exempt_audio"
            title: qsTr("Keep Tabs Playing Audio Awake")
            stacked: tabsRoot.stacked
            clickableRow: true
            rowEnabled: tabsRoot.controlsEnabled
            onRowClicked: RavelConfig.setLifecycleExemptAudio(!RavelConfig.lifecycleExemptAudio)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_exempt_audio"
                currentValue: RavelConfig.lifecycleExemptAudio
                onActivated: function(v) { RavelConfig.setLifecycleExemptAudio(Boolean(v)) }
            }
        }

        Item {
            width: parent.width
            implicitHeight: statusCaption.implicitHeight + 18
            height: implicitHeight

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                anchors.top: parent.top
                height: 1
                color: Theme.settingsRowDivider
            }

            Text {
                id: statusCaption
                objectName: "settingsLifecycleStatusCaption"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                anchors.verticalCenter: parent.verticalCenter
                text: {
                    if (!RavelConfig.lifecycleEnabled)
                        return qsTr("Automatic tab freezing is off")
                    if (TabLifecycleManager.freezeAvailable) {
                        return qsTr("Pausing on \u00B7 %1 paused \u00B7 %2 unloaded")
                            .arg(TabLifecycleManager.frozenTabCount)
                            .arg(TabLifecycleManager.discardedTabCount)
                    }
                    return qsTr("Unloading only (pausing isn't supported here) \u00B7 %1 unloaded")
                        .arg(TabLifecycleManager.discardedTabCount)
                }
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
            }
        }
    }

    // Two-click footer reset button
    Item {
        width: parent.width
        height: 28

        Text {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: tabsRoot.confirmReset ? qsTr("Click again to reset") : qsTr("Reset Tabs & Folders")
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
                        RavelConfig.resetCategory("tabs")
                    } else {
                        tabsRoot.confirmReset = true
                        resetConfirmTimer.restart()
                    }
                }
            }
        }
    }
}
