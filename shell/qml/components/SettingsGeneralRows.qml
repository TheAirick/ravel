import QtQuick
import QtQuick.Layouts
import Ravel.Shell

SettingsRows {
    id: generalRoot

    property string customSearchError: ""
    property bool _syncingCustomSearch: false

    readonly property var detectedLaunchers: PaletteProvider.detectedLaunchers || []
    readonly property string topDetectedName: String(PaletteProvider.topDetectedLauncherName || "")
    readonly property string effectiveProvider: String(PaletteProvider.effectivePaletteProvider || "builtin")
    readonly property string activeCommand: String(PaletteProvider.activeLauncherCommand || "")
    readonly property bool isExternalActive: effectiveProvider !== "builtin" && effectiveProvider !== "none"
    readonly property var launcherDropdownModel: {
        var list = []
        var shortcutLabel = String(RavelConfig.paletteShortcut || "Ctrl+K")
        list.push({
            value: "builtin",
            label: qsTr("Built-in (%1)").arg(shortcutLabel),
            detail: qsTr("Ravel's built-in command palette")
        })

        var autoDetail = topDetectedName.length > 0
            ? qsTr("Uses %1 when installed").arg(topDetectedName)
            : qsTr("Falls back to Built-in if no desktop launcher is found")
        list.push({
            value: "auto",
            label: topDetectedName.length > 0
                ? qsTr("Auto (%1)").arg(topDetectedName)
                : qsTr("Auto (Built-in)"),
            detail: autoDetail
        })

        var configured = String(RavelConfig.paletteProvider || "builtin")
        var matchedConfigured = (configured === "builtin" || configured === "auto" || configured === "none")
        var detected = detectedLaunchers || []
        for (var i = 0; i < detected.length; ++i) {
            var entry = detected[i]
            var id = String(entry.id || "")
            if (id === configured)
                matchedConfigured = true
            list.push({
                value: id,
                label: String(entry.name || id),
                detail: String(entry.program || "")
            })
        }

        if (!matchedConfigured && configured.length > 0) {
            list.push({
                value: configured,
                label: PaletteProvider.displayNameForProvider(configured),
                detail: qsTr("Not currently detected on this desktop")
            })
        }

        list.push({
            value: "none",
            label: qsTr("Off"),
            detail: qsTr("Disable built-in command palette")
        })
        return list
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            if (searchField && !searchField.activeFocus && searchField.text !== RavelConfig.searchCustomUrl) {
                generalRoot._syncingCustomSearch = true
                searchField.text = RavelConfig.searchCustomUrl
                generalRoot._syncingCustomSearch = false
                generalRoot.customSearchError = (RavelConfig.searchEngine === "custom" && RavelConfig.searchCustomUrl.length > 0)
                    ? RavelConfig.validateSearchCustomUrl(RavelConfig.searchCustomUrl)
                    : ""
            }
        }
    }


    property Item searchField: null

    readonly property Component row_search_engine: SettingsRow {
        objectName: "settingsRow_search_engine"
        title: qsTr("Search engine")
        subtitle: qsTr("Used when you type words into the address bar.")
        stacked: generalRoot.stacked
        showDivider: false
        rowEnabled: generalRoot.controlsEnabled

        SettingsDropdown {
            id: searchEngineDropdown
            objectName: "settingsControl_search_engine"
            clampContainer: generalRoot.clampContainer
            currentValue: RavelConfig.searchEngine
            model: RavelConfig.searchEnginePresets
            onActivated: function(v) {
                var next = String(v)
                RavelConfig.setSearchEngine(next)
                if (next === "custom" && generalRoot.searchField) {
                    generalRoot.customSearchError = generalRoot.searchField.text.trim().length > 0
                        ? RavelConfig.validateSearchCustomUrl(generalRoot.searchField.text)
                        : ""
                    Qt.callLater(function() {
                        generalRoot.searchField.forceActiveFocus()
                        generalRoot.searchField.selectAll()
                    })
                } else {
                    generalRoot.customSearchError = ""
                }
            }
        }
    }

    readonly property Component row_search_custom_url: SettingsRow {
        objectName: "settingsRow_search_custom_url"
        visible: RavelConfig.searchEngine === "custom"
        title: qsTr("Custom search URL")
        subtitle: qsTr("Enter a web address with %s where your search words go.")
        caption: {
            if (generalRoot.customSearchError.length > 0)
                return generalRoot.customSearchError
            if (customSearchUrlInput.text.trim().length === 0)
                return qsTr("Include %s where your search words go")
            return ""
        }
        captionDanger: generalRoot.customSearchError.length > 0
        stacked: true
        rowEnabled: generalRoot.controlsEnabled

        Rectangle {
            width: parent ? parent.width : 0
            height: 30
            radius: Theme.radiusControl
            color: Theme.fillMuted
            border.width: customSearchUrlInput.activeFocus || generalRoot.customSearchError.length > 0 ? 1.5 : 1
            border.color: generalRoot.customSearchError.length > 0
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
                Component.onCompleted: generalRoot.searchField = customSearchUrlInput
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
                    if (generalRoot._syncingCustomSearch)
                        return
                    var trimmed = text.trim()
                    if (trimmed.length === 0) {
                        generalRoot.customSearchError = ""
                        RavelConfig.setSearchCustomUrl("")
                        return
                    }
                    var err = RavelConfig.validateSearchCustomUrl(trimmed)
                    generalRoot.customSearchError = err
                    if (err.length === 0)
                        RavelConfig.setSearchCustomUrl(trimmed)
                }
            }
        }
    }

    readonly property Component row_scrolling_smooth: SettingsRow {
        objectName: "settingsRow_scrolling_smooth"
        title: qsTr("Smooth scrolling")
        subtitle: RavelConfig.effectiveMotionMode !== "full"
            ? qsTr("Turned off while motion is reduced. Your choice comes back with full motion.")
            : qsTr("Mouse wheel scrolling glides instead of jumping.")
        infoTip: qsTr("Turning this off makes mouse wheel clicks jump straight to the spot and stops touchpad flicks from coasting. Two-finger touchpad scrolling stays direct either way. Keyboard scrolling follows your Motion setting, not this switch.")
        stacked: generalRoot.stacked
        showDivider: false
        clickableRow: true
        rowEnabled: generalRoot.controlsEnabled && RavelConfig.effectiveMotionMode === "full"
        onRowClicked: RavelConfig.setScrollingSmooth(!RavelConfig.scrollingSmooth)

        SettingsToggle {
            objectName: "settingsControl_scrolling_smooth"
            currentValue: RavelConfig.effectiveSmoothScrolling
            onActivated: function(v) { RavelConfig.setScrollingSmooth(Boolean(v)) }
        }
    }

    readonly property Component row_palette_provider: SettingsRow {
        objectName: "settingsRow_palette_provider"
        Component.onCompleted: PaletteProvider.refreshLaunchers()
        title: qsTr("Command palette")
        subtitle: qsTr("Ravel's own palette, or hand search to your desktop launcher.")
        stacked: generalRoot.stacked
        showDivider: false
        rowEnabled: generalRoot.controlsEnabled

        SettingsDropdown {
            id: paletteProviderDropdown
            objectName: "settingsControl_palette_provider"
            clampContainer: generalRoot.clampContainer
            enabled: generalRoot.controlsEnabled
            model: generalRoot.launcherDropdownModel
            currentValue: RavelConfig.paletteProvider
            onActivated: function(val) {
                RavelConfig.setPaletteProvider(String(val))
            }
        }
    }

    readonly property Component row_palette_enabled: SettingsRow {
        objectName: "settingsRow_palette_enabled"
        showHelpInSearch: true
        title: qsTr("Let your desktop launcher search Ravel")
        // RAV-57 M5: palette.sock follows only this switch, not local automation.
        subtitle: qsTr("Open tabs, Spaces and actions show up in your launcher. While this is on, any program running as you, AI agents included, can list your tab titles and site names and switch tabs and Spaces. It can't read pages, and Sandboxed Spaces never show up.")
        stacked: generalRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: generalRoot.controlsEnabled
        onRowClicked: RavelConfig.setPaletteEnabled(!RavelConfig.paletteEnabled)

        SettingsToggle {
            objectName: "settingsControl_palette_enabled"
            enabled: generalRoot.controlsEnabled
            currentValue: RavelConfig.paletteEnabled
            onActivated: function(val) {
                RavelConfig.setPaletteEnabled(Boolean(val))
            }
        }
    }

    readonly property Component row_palette_disable_builtin_when_external: SettingsRow {
        objectName: "settingsRow_palette_disable_builtin_when_external"
        title: qsTr("Hide the built-in palette")
        subtitle: qsTr("Only when your desktop launcher is in charge.")
        stacked: generalRoot.stacked
        showDivider: true
        clickableRow: true
        rowEnabled: generalRoot.controlsEnabled && generalRoot.isExternalActive
        onRowClicked: RavelConfig.setPaletteDisableBuiltinWhenExternal(!RavelConfig.paletteDisableBuiltinWhenExternal)

        SettingsToggle {
            objectName: "settingsControl_palette_disable_builtin_when_external"
            enabled: generalRoot.controlsEnabled
            currentValue: RavelConfig.paletteDisableBuiltinWhenExternal
            onActivated: function(val) {
                RavelConfig.setPaletteDisableBuiltinWhenExternal(Boolean(val))
            }
        }
    }

    readonly property Component row_peek_enabled: SettingsRow {
        objectName: "settingsRow_peek_enabled"
        title: qsTr("Use Mini Ravel")
        subtitle: qsTr("A small floating window for quick looks.")
        stacked: generalRoot.stacked
        showDivider: false
        clickableRow: true
        rowEnabled: generalRoot.controlsEnabled
        onRowClicked: RavelConfig.setPeekEnabled(!RavelConfig.peekEnabled)

        Row {
            spacing: 10

            SettingsKeyCaps {
                id: peekKeys
                anchors.verticalCenter: parent.verticalCenter
                sequence: "Ctrl+Shift+L"
            }

            SettingsToggle {
                id: peekToggle
                objectName: "settingsControl_peek_enabled"
                anchors.verticalCenter: parent.verticalCenter
                currentValue: RavelConfig.peekEnabled
                onActivated: function(v) { RavelConfig.setPeekEnabled(Boolean(v)) }
            }
        }
    }

    readonly property Component row_peek_open_external_links_in_peek: SettingsRow {
        objectName: "settingsRow_peek_open_external_links_in_peek"
        title: qsTr("Open links from other apps in Mini Ravel")
        subtitle: qsTr("Links from chat or mail open small, not as tabs.")
        stacked: generalRoot.stacked
        clickableRow: true
        rowEnabled: generalRoot.controlsEnabled && RavelConfig.peekEnabled
        onRowClicked: RavelConfig.setPeekOpenExternalLinks(!RavelConfig.peekOpenExternalLinks)

        SettingsToggle {
            objectName: "settingsControl_peek_open_external_links_in_peek"
            currentValue: RavelConfig.peekOpenExternalLinks
            onActivated: function(v) { RavelConfig.setPeekOpenExternalLinks(Boolean(v)) }
        }
    }

    readonly property Component row_peek_new_tab_links: SettingsRow {
        objectName: "settingsRow_peek_new_tab_links"
        title: qsTr("Open new-tab links in Mini Ravel")
        subtitle: qsTr("Links that ask for a new tab or window open in Mini Ravel instead.")
        stacked: generalRoot.stacked
        clickableRow: true
        rowEnabled: generalRoot.controlsEnabled && RavelConfig.peekEnabled
        onRowClicked: RavelConfig.setPeekNewTabLinks(!RavelConfig.peekNewTabLinks)

        SettingsToggle {
            objectName: "settingsControl_peek_new_tab_links"
            currentValue: RavelConfig.peekNewTabLinks
            onActivated: function(v) { RavelConfig.setPeekNewTabLinks(Boolean(v)) }
        }
    }

    readonly property Component row_peek_pinned_links: SettingsRow {
        objectName: "settingsRow_peek_pinned_links"
        title: qsTr("Links to other sites from Essentials and Pinned tabs")
        infoTip: qsTr("Open links to another website in Mini Ravel instead of leaving your Essential or pinned tab.")
        stacked: generalRoot.stacked
        rowEnabled: generalRoot.controlsEnabled && RavelConfig.peekEnabled

        SettingsDropdown {
            objectName: "settingsControl_peek_pinned_links"
            clampContainer: generalRoot.clampContainer
            enabled: generalRoot.controlsEnabled && RavelConfig.peekEnabled
            currentValue: RavelConfig.peekPinnedLinks
            model: [
                { value: "peek", label: qsTr("Open in Mini Ravel") },
                { value: "normal", label: qsTr("Open normally") }
            ]
            onActivated: function(v) { RavelConfig.setPeekPinnedLinks(String(v)) }
        }
    }

    readonly property Component row_peek_tab_links: SettingsRow {
        objectName: "settingsRow_peek_tab_links"
        title: qsTr("Links to other sites from other tabs")
        infoTip: qsTr("Choose whether links to another website from ordinary tabs open normally or in Mini Ravel.")
        stacked: generalRoot.stacked
        rowEnabled: generalRoot.controlsEnabled && RavelConfig.peekEnabled

        SettingsDropdown {
            objectName: "settingsControl_peek_tab_links"
            clampContainer: generalRoot.clampContainer
            enabled: generalRoot.controlsEnabled && RavelConfig.peekEnabled
            currentValue: RavelConfig.peekTabLinks
            model: [
                { value: "normal", label: qsTr("Open normally") },
                { value: "peek", label: qsTr("Open in Mini Ravel") }
            ]
            onActivated: function(v) { RavelConfig.setPeekTabLinks(String(v)) }
        }
    }
}
