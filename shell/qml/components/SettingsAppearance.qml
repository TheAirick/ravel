import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Category A: Appearance & Glass (§2.6 A & §3.8) + Site Boosts (RAV-12).
Column {
    id: appearanceRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null

    readonly property var themeVals: RavelConfig.themeFileValues || ({})
    readonly property bool hasThemeFile: RavelConfig.themeFilePath.length > 0
    readonly property bool themeHasMode: themeVals.mode !== undefined && String(themeVals.mode).length > 0
    readonly property bool themeHasAccent: themeVals.accent !== undefined && String(themeVals.accent).length > 0
    readonly property bool themeHasGlassOpacity: themeVals.glassOpacity !== undefined
    readonly property bool themeHasGlassColor: themeVals.glassColor !== undefined && String(themeVals.glassColor).length > 0
    readonly property var boostDomains: BoostsManager.discoveredDomains || []

    property bool confirmReset: false
    property string boostCreateFeedback: ""
    property bool boostCreateFeedbackError: false

    function formatBoostKinds(entry) {
        if (!entry)
            return ""
        var hasCss = Boolean(entry.hasCss)
        var hasJs = Boolean(entry.hasJs)
        if (hasCss && hasJs)
            return qsTr("Style \u00B7 Script")
        if (hasCss)
            return qsTr("Style")
        if (hasJs)
            return qsTr("Script")
        return ""
    }

    function submitCreateBoost() {
        var res = BoostsManager.createStarterBoost(boostDomainInput.text)
        if (res && res.ok) {
            boostDomainInput.text = ""
            boostCreateFeedbackError = false
            boostCreateFeedback = res.created
                ? qsTr("Created boost for %1").arg(String(res.domain || ""))
                : qsTr("Boost for %1 already exists").arg(String(res.domain || ""))
        } else {
            boostCreateFeedbackError = true
            boostCreateFeedback = (res && res.error)
                ? String(res.error)
                : qsTr("Enter a valid website domain.")
        }
    }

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

        SettingsRow {
            objectName: "settingsRow_theme_mode"
            title: qsTr("Theme")
            subtitle: qsTr("Match your desktop, or pick one.")
            caption: (!RavelConfig.themeModeExplicit && appearanceRoot.themeHasMode)
                ? qsTr("From your theme file")
                : ((RavelConfig.themeModeExplicit && appearanceRoot.themeHasMode) ? qsTr("Overrides your theme file") : "")
            captionActionLabel: (RavelConfig.themeModeExplicit && appearanceRoot.themeHasMode) ? qsTr("Use theme file") : ""
            onCaptionActionClicked: RavelConfig.resetKey("theme", "mode")
            stacked: appearanceRoot.stacked
            showDivider: false
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_theme_mode"
                clampContainer: appearanceRoot.clampContainer
                currentValue: RavelConfig.themeMode
                model: [
                    { value: "system", label: qsTr("System") },
                    { value: "dark", label: qsTr("Dark") },
                    { value: "light", label: qsTr("Light") }
                ]
                onActivated: function(v) { RavelConfig.setThemeMode(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_theme_accent"
            title: qsTr("Accent Color")
            subtitle: qsTr("Used for focus, selection, and Spaces without a color.")
            caption: {
                if (RavelConfig.themeAccent === "system" && appearanceRoot.themeHasAccent)
                    return qsTr("Your theme file sets the accent to %1, so System uses that.").arg(String(appearanceRoot.themeVals.accent))
                if (RavelConfig.themeAccentExplicit && RavelConfig.themeAccent !== "system" && appearanceRoot.themeHasAccent)
                    return qsTr("Overrides your theme file")
                return ""
            }
            captionActionLabel: {
                if (RavelConfig.themeAccent === "system" && appearanceRoot.themeHasAccent)
                    return qsTr("Open theme file")
                if (RavelConfig.themeAccentExplicit && RavelConfig.themeAccent !== "system" && appearanceRoot.themeHasAccent)
                    return qsTr("Use theme file")
                return ""
            }
            onCaptionActionClicked: {
                if (RavelConfig.themeAccent === "system")
                    RavelConfig.openThemeFile()
                else
                    RavelConfig.resetKey("theme", "accent")
            }
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSwatches {
                objectName: "settingsControl_theme_accent"
                showSystemSwatch: true
                currentValue: RavelConfig.themeAccent
                swatches: ["#7AA2F7", "#9ECE6A", "#E0AF68", "#F7768E", "#BB9AF7", "#7DCFFF"]
                onActivated: function(v) { RavelConfig.setThemeAccent(v) }
            }
        }
    }

    // ---- App Icon group ----
    SettingsCard {
        objectName: "settingsCard_app_icon"
        groupTitle: qsTr("App Icon")

        AppIconPicker {
            objectName: "settingsControl_appearance_app_icon"
            width: parent.width
            enabled: appearanceRoot.controlsEnabled
            currentValue: RavelConfig.appIcon
            onActivated: function(v) { RavelConfig.setAppIcon(String(v)) }
        }

        SettingsRow {
            objectName: "settingsRow_appearance_app_icon_desktop"
            title: qsTr("Use in Dock and App Launcher")
            subtitle: qsTr("Shows this icon outside Ravel too. Switching back to Carbon restores the default.")
            caption: AppIconManager.desktopStatusText
            stacked: appearanceRoot.stacked
            clickableRow: true
            rowEnabled: appearanceRoot.controlsEnabled && AppIconManager.desktopStatus !== "unavailable-flatpak"
            onRowClicked: RavelConfig.setAppIconDesktop(!RavelConfig.appIconDesktop)

            SettingsToggle {
                objectName: "settingsControl_appearance_app_icon_desktop"
                enabled: appearanceRoot.controlsEnabled && AppIconManager.desktopStatus !== "unavailable-flatpak"
                currentValue: RavelConfig.appIconDesktop
                onActivated: function(v) { RavelConfig.setAppIconDesktop(Boolean(v)) }
            }
        }
    }

    // ---- Glass group ----
    SettingsCard {
        groupTitle: qsTr("Glass")

        SettingsRow {
            objectName: "settingsRow_window_glass"
            title: qsTr("Glass Effect")
            subtitle: qsTr("Frosted, see-through sidebar. Auto uses it when your desktop supports blur.")
            caption: RavelConfig.glassRestartRequired ? qsTr("Restart Ravel to turn glass back on") : ""
            stacked: appearanceRoot.stacked
            showDivider: false
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_window_glass"
                clampContainer: appearanceRoot.clampContainer
                currentValue: RavelConfig.glassMode
                model: [
                    { value: "auto", label: qsTr("Auto") },
                    { value: "on", label: qsTr("On") },
                    { value: "off", label: qsTr("Off") }
                ]
                onActivated: function(v) { RavelConfig.setGlassMode(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_theme_glass_opacity"
            title: qsTr("Glass Opacity")
            subtitle: qsTr("How solid the sidebar looks.")
            caption: {
                if (!RavelConfig.glassAvailable)
                    return qsTr("Glass is off right now.")
                if (!RavelConfig.themeGlassOpacityExplicit && appearanceRoot.themeHasGlassOpacity)
                    return qsTr("From your theme file (%1%)").arg(Math.round(Number(appearanceRoot.themeVals.glassOpacity) * 100))
                if (RavelConfig.themeGlassOpacityExplicit && appearanceRoot.themeHasGlassOpacity)
                    return qsTr("Overrides your theme file")
                return ""
            }
            captionActionLabel: (RavelConfig.glassAvailable && RavelConfig.themeGlassOpacityExplicit && appearanceRoot.themeHasGlassOpacity)
                ? qsTr("Use theme file")
                : ""
            onCaptionActionClicked: RavelConfig.resetKey("theme", "glass_opacity")
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled && RavelConfig.glassAvailable

            SettingsSlider {
                objectName: "settingsControl_theme_glass_opacity"
                sourceValue: RavelConfig.glassOpacity
                minValue: 0.35
                maxValue: 1.0
                stepSize: 0.01
                defaultValue: RavelConfig.darkMode ? 0.78 : 0.80
                displayMultiplier: 100.0
                suffix: "%"
                onActivated: function(v) { RavelConfig.setThemeGlassOpacity(v) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_theme_glass_tint"
            title: qsTr("Glass Tint")
            subtitle: qsTr("A soft color behind the glass. Clear follows light or dark mode.")
            caption: {
                if (RavelConfig.themeGlassTintExplicit && appearanceRoot.themeHasGlassColor)
                    return qsTr("Overrides your theme file")
                if (!RavelConfig.themeGlassTintExplicit && appearanceRoot.themeHasGlassColor)
                    return qsTr("From your theme file (%1)").arg(String(appearanceRoot.themeVals.glassColor))
                if (RavelConfig.themeGlassTintExplicit && RavelConfig.themeMode === "system")
                    return qsTr("This tint is used in both light and dark mode.")
                return ""
            }
            captionActionLabel: (RavelConfig.themeGlassTintExplicit && appearanceRoot.themeHasGlassColor)
                ? qsTr("Use theme file")
                : ""
            onCaptionActionClicked: RavelConfig.resetKey("theme", "glass_tint")
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSwatches {
                objectName: "settingsControl_theme_glass_tint"
                showClearSwatch: true
                currentValue: RavelConfig.themeGlassTint
                swatches: Theme.dark
                    ? ["#161B26", "#211A26", "#17201C", "#232323", "#14202A"]
                    : ["#EEF2F7", "#F6EEF0", "#EEF3EE", "#F5F1EA", "#EAF2F8"]
                onActivated: function(v) { RavelConfig.setThemeGlassTint(v) }
            }
        }
    }

    // ---- Layout group ----
    SettingsCard {
        groupTitle: qsTr("Layout")

        SettingsRow {
            objectName: "settingsRow_chrome_mode"
            title: qsTr("Layout")
            subtitle: qsTr("Show the sidebar, or hide all browser controls (Zero-Chrome).")
            stacked: appearanceRoot.stacked
            showDivider: false
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_chrome_mode"
                clampContainer: appearanceRoot.clampContainer
                currentValue: RavelConfig.chromeMode
                model: [
                    { value: "sidebar", label: qsTr("Sidebar") },
                    { value: "none", label: qsTr("Zero-Chrome") }
                ]
                onActivated: function(v) { RavelConfig.setChromeMode(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_sidebar_side"
            title: qsTr("Sidebar Side")
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_sidebar_side"
                clampContainer: appearanceRoot.clampContainer
                currentValue: RavelConfig.sidebarSide
                model: [
                    { value: "left", label: qsTr("Left") },
                    { value: "right", label: qsTr("Right") }
                ]
                onActivated: function(v) { RavelConfig.setSidebarSide(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_sidebar_density"
            title: qsTr("Density")
            subtitle: qsTr("Spacing of tabs and controls.")
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_sidebar_density"
                clampContainer: appearanceRoot.clampContainer
                currentValue: RavelConfig.density
                model: [
                    { value: "compact", label: qsTr("Compact") },
                    { value: "default", label: qsTr("Default") },
                    { value: "comfortable", label: qsTr("Comfortable") }
                ]
                onActivated: function(v) { RavelConfig.setDensity(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_window_inset"
            title: qsTr("Window Inset")
            subtitle: qsTr("Gap between the page and the window edge.")
            caption: RavelConfig.chromeMode === "none" ? qsTr("Not used in Zero-Chrome.") : ""
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSlider {
                objectName: "settingsControl_window_inset"
                sourceValue: RavelConfig.windowInset
                minValue: 0
                maxValue: 32
                stepSize: 1
                defaultValue: 6
                integerOutput: true
                suffix: " px"
                onActivated: function(v) { RavelConfig.setWindowInset(Math.round(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_window_radius"
            title: qsTr("Corner Radius")
            subtitle: qsTr("Roundness of the page corners.")
            caption: RavelConfig.chromeMode === "none" ? qsTr("Not used in Zero-Chrome.") : ""
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSlider {
                objectName: "settingsControl_window_radius"
                sourceValue: RavelConfig.windowRadius
                minValue: 0
                maxValue: 32
                stepSize: 1
                defaultValue: 10
                integerOutput: true
                suffix: " px"
                onActivated: function(v) { RavelConfig.setWindowRadius(Math.round(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_window_controls"
            title: qsTr("Window Controls")
            subtitle: qsTr("Close and minimize buttons. Auto hides them on tiling desktops.")
            caption: RavelConfig.windowControls === "auto"
                ? (RavelConfig.effectiveWindowControls === "none"
                    ? qsTr("Auto: hidden on this desktop")
                    : qsTr("Auto: shown on the %1").arg(RavelConfig.effectiveWindowControls))
                : ""
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_window_controls"
                clampContainer: appearanceRoot.clampContainer
                currentValue: RavelConfig.windowControls
                model: [
                    { value: "auto", label: qsTr("Auto") },
                    { value: "none", label: qsTr("None") },
                    { value: "left", label: qsTr("Left") },
                    { value: "right", label: qsTr("Right") }
                ]
                onActivated: function(v) { RavelConfig.setWindowControls(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_motion_mode"
            title: qsTr("Motion")
            subtitle: qsTr("Turn animations down.")
            stacked: appearanceRoot.stacked
            rowEnabled: appearanceRoot.controlsEnabled

            SettingsSegmented {
                objectName: "settingsControl_motion_mode"
                clampContainer: appearanceRoot.clampContainer
                // File value "off" displays as "reduced" and is never overwritten unless clicked (§1, §2.6 A).
                currentValue: RavelConfig.motionMode === "full" ? "full" : "reduced"
                model: [
                    { value: "full", label: qsTr("Full") },
                    { value: "reduced", label: qsTr("Reduced") }
                ]
                onActivated: function(v) { RavelConfig.setMotionMode(String(v)) }
            }
        }
    }

    // ---- Site Boosts group (RAV-12) ----
    SettingsCard {
        objectName: "settingsCard_boosts"
        groupTitle: qsTr("Site Boosts")

        SettingsRow {
            objectName: "settingsRow_boosts_enabled"
            title: qsTr("Enable Site Boosts")
            subtitle: qsTr("Apply your custom per-site styles automatically with live reload.")
            stacked: appearanceRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: appearanceRoot.controlsEnabled
            onRowClicked: RavelConfig.setBoostsEnabled(!RavelConfig.boostsEnabled)

            SettingsToggle {
                objectName: "settingsControl_boosts_enabled"
                enabled: appearanceRoot.controlsEnabled
                currentValue: RavelConfig.boostsEnabled
                onActivated: function(val) {
                    RavelConfig.setBoostsEnabled(Boolean(val))
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_boosts_allow_js"
            title: qsTr("Allow Custom Scripts")
            subtitle: qsTr("Off by default for safety. Lets matching script files run when a page finishes loading.")
            stacked: appearanceRoot.stacked
            showDivider: true
            clickableRow: true
            rowEnabled: appearanceRoot.controlsEnabled && RavelConfig.boostsEnabled
            onRowClicked: RavelConfig.setBoostsAllowJs(!RavelConfig.boostsAllowJs)

            SettingsToggle {
                objectName: "settingsControl_boosts_allow_js"
                enabled: appearanceRoot.controlsEnabled && RavelConfig.boostsEnabled
                currentValue: RavelConfig.boostsAllowJs
                onActivated: function(val) {
                    RavelConfig.setBoostsAllowJs(Boolean(val))
                }
            }
        }

        Repeater {
            id: boostDomainsRepeater
            model: appearanceRoot.boostDomains

            delegate: SettingsRow {
                id: boostDomainRow
                required property var modelData
                objectName: "settingsRow_boost_" + String(modelData.domain || "")
                title: String(modelData.domain || "")
                subtitle: appearanceRoot.formatBoostKinds(modelData)
                stacked: appearanceRoot.stacked
                showDivider: true
                clickableRow: true
                rowEnabled: appearanceRoot.controlsEnabled && RavelConfig.boostsEnabled
                onRowClicked: BoostsManager.setDomainEnabled(String(modelData.domain || ""), !Boolean(modelData.enabled))

                SettingsToggle {
                    objectName: "settingsControl_boost_" + String(boostDomainRow.modelData.domain || "")
                    enabled: appearanceRoot.controlsEnabled && RavelConfig.boostsEnabled
                    currentValue: Boolean(boostDomainRow.modelData.enabled)
                    onActivated: function(val) {
                        BoostsManager.setDomainEnabled(String(boostDomainRow.modelData.domain || ""), Boolean(val))
                    }
                }
            }
        }

        // Create starter boost & open boosts folder row (responsive down to 280 px)
        Item {
            id: boostsManageRow
            objectName: "settingsRow_boosts_manage"
            width: parent ? parent.width : 0
            implicitHeight: boostsManageCol.implicitHeight + 24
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
                id: boostsManageCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                spacing: 8

                Text {
                    width: parent.width
                    text: appearanceRoot.boostDomains.length > 0
                        ? qsTr("Add another site boost or edit files in %1").arg(BoostsManager.boostsDirDisplayPath)
                        : qsTr("No site boosts yet. Create one below or add files in %1").arg(BoostsManager.boostsDirDisplayPath)
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Flow {
                    width: parent.width
                    spacing: 8

                    Rectangle {
                        id: boostInputBox
                        width: appearanceRoot.stacked
                            ? parent.width
                            : Math.max(160, Math.min(240, parent.width - createBoostBtn.width - openBoostsBtn.width - 16))
                        height: 30
                        radius: 6
                        color: Theme.fillMuted
                        border.width: 1
                        border.color: boostDomainInput.activeFocus ? Theme.focusRing : Theme.stroke

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            visible: boostDomainInput.text.length === 0
                            text: qsTr("example.com or paste URL")
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

                        TextInput {
                            id: boostDomainInput
                            objectName: "settingsInput_boostDomain"
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.textPrimary
                            selectionColor: Theme.workspaceAccent
                            selectedTextColor: Theme.accentText
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            clip: true
                            enabled: appearanceRoot.controlsEnabled
                            onAccepted: appearanceRoot.submitCreateBoost()
                        }
                    }

                    Rectangle {
                        id: createBoostBtn
                        objectName: "settingsButton_createBoost"
                        width: createBoostLabel.implicitWidth + 18
                        height: 30
                        radius: 6
                        color: createBoostMouse.pressed
                            ? Theme.fillPressed
                            : (createBoostMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: createBoostBtn.activeFocus ? Theme.focusRing : Theme.stroke
                        opacity: appearanceRoot.controlsEnabled ? 1.0 : 0.45
                        activeFocusOnTab: visible && appearanceRoot.controlsEnabled

                        Keys.onSpacePressed: appearanceRoot.submitCreateBoost()
                        Keys.onReturnPressed: appearanceRoot.submitCreateBoost()

                        Text {
                            id: createBoostLabel
                            anchors.centerIn: parent
                            text: qsTr("Create Boost")
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: createBoostMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: appearanceRoot.controlsEnabled
                            cursorShape: Qt.PointingHandCursor
                            onClicked: appearanceRoot.submitCreateBoost()
                        }
                    }

                    Rectangle {
                        id: openBoostsBtn
                        objectName: "settingsButton_openBoostsFolder"
                        width: openBoostsLabel.implicitWidth + 18
                        height: 30
                        radius: 6
                        color: openBoostsMouse.pressed
                            ? Theme.fillPressed
                            : (openBoostsMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: openBoostsBtn.activeFocus ? Theme.focusRing : Theme.stroke
                        activeFocusOnTab: visible

                        Keys.onSpacePressed: BoostsManager.openBoostsFolder()
                        Keys.onReturnPressed: BoostsManager.openBoostsFolder()

                        Text {
                            id: openBoostsLabel
                            anchors.centerIn: parent
                            text: qsTr("Open Boosts Folder")
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: openBoostsMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: BoostsManager.openBoostsFolder()
                        }
                    }
                }

                Text {
                    objectName: "settingsText_boostFeedback"
                    visible: appearanceRoot.boostCreateFeedback.length > 0
                    width: parent.width
                    text: appearanceRoot.boostCreateFeedback
                    color: appearanceRoot.boostCreateFeedbackError ? Theme.danger : Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }
            }
        }
    }

    // Two-click footer reset button + Run setup wizard (§2.6 A & RAV-12)
    Item {
        width: parent.width
        height: 28

        Text {
            objectName: "settingsButton_runSetupWizard"
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Run setup wizard")
            color: runWizardMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting

            MouseArea {
                id: runWizardMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: OnboardingManager.openWizard()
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
}
