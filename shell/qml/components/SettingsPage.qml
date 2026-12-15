import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Native in-tab & Mini Ravel Settings page (RAV-33 §2.2–§2.8).
// Adapts strictly to its own width: Wide (>=820), Medium (600-819), Narrow (<600 down to 280 px).
Rectangle {
    id: settingsPage

    property var tabManager: null
    property int tabId: -1
    property string section: "appearance"
    property string hostMode: "tab" // "tab" | "peek"
    property bool paneActive: true
    property real cornerRadius: Theme.canvasRadius

    signal moveToPeekRequested(int tabId)
    signal sectionChangedByUser(string nextSection)

    readonly property string effectiveSection: {
        var s = (section || "").trim().toLowerCase()
        if (s === "search")
            return "tabs"
        if (s === "appearance" || s === "tabs" || s === "import" || s === "media" || s === "passwords" || s === "fallback" || s === "automation" || s === "shortcuts")
            return s
        return "appearance"
    }
    readonly property string layoutMode: width >= 820 ? "wide" : (width >= 600 ? "medium" : "narrow")
    readonly property bool isNarrow: layoutMode === "narrow"
    readonly property real pagePadX: isNarrow ? 16 : Theme.settingsPagePadX
    readonly property bool controlsEditable: RavelConfig.configEditable

    property string activeCategory: effectiveSection
    property bool copiedTomlFeedback: false
    property real categoryTransitionY: 0
    property real categoryTransitionOpacity: 1.0

    readonly property var categoryMeta: ({
        "appearance": {
            title: qsTr("Appearance & Glass"),
            subtitle: qsTr("How Ravel looks. Changes apply instantly.")
        },
        "tabs": {
            title: qsTr("Tabs & Folders"),
            subtitle: qsTr("How tabs open, close, and tidy up.")
        },
        "import": {
            title: qsTr("Import from Browser"),
            subtitle: qsTr("Bring your bookmarks and folders over from another browser. Passwords, cookies and history stay where they are.")
        },
        "media": {
            title: qsTr("Media & Mini Ravel"),
            subtitle: qsTr("Video, music, and the small floating window.")
        },
        "passwords": {
            title: qsTr("Passwords & Autofill"),
            subtitle: qsTr("Fill saved logins and verification codes straight from your Linux password manager.")
        },
        "fallback": {
            title: qsTr("Fallback Browser"),
            subtitle: qsTr("For the odd site that doesn't work in Ravel yet. Ctrl+Shift+F opens the current page there.")
        },
        "automation": {
            title: qsTr("Automation"),
            subtitle: qsTr("Choose whether local scripts and assistants can read pages from specific spaces.")
        },
        "shortcuts": {
            title: qsTr("Shortcuts"),
            subtitle: qsTr("Keyboard shortcuts. Ones marked \u2018custom\u2019 can be changed in config.toml.")
        }
    })

    readonly property var currentMeta: categoryMeta[activeCategory] || categoryMeta["appearance"]

    function selectCategory(nextId) {
        var clean = String(nextId || "").trim().toLowerCase()
        if (clean !== "appearance" && clean !== "tabs" && clean !== "import" && clean !== "media"
            && clean !== "passwords" && clean !== "fallback" && clean !== "automation" && clean !== "shortcuts") {
            return
        }
        if (activeCategory === clean)
            return
        activeCategory = clean
        contentFlick.contentY = 0
        if (Motion.scale > 0) {
            categoryTransitionAnim.stop()
            categoryTransitionY = 6
            categoryTransitionOpacity = 0.0
            categoryTransitionAnim.start()
        } else {
            categoryTransitionY = 0
            categoryTransitionOpacity = 1.0
        }
        if (hostMode === "tab" && tabManager && tabId >= 0)
            tabManager.setInternalPageSection(tabId, clean)
        sectionChangedByUser(clean)
    }

    onEffectiveSectionChanged: {
        if (effectiveSection !== activeCategory)
            activeCategory = effectiveSection
    }

    radius: cornerRadius
    color: Theme.settingsPageBg
    clip: true
    focus: true

    Timer {
        id: copiedTomlTimer
        interval: 1500
        repeat: false
        onTriggered: settingsPage.copiedTomlFeedback = false
    }

    ParallelAnimation {
        id: categoryTransitionAnim
        NumberAnimation {
            target: settingsPage
            property: "categoryTransitionY"
            from: 6
            to: 0
            duration: Motion.ms(120)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            target: settingsPage
            property: "categoryTransitionOpacity"
            from: 0.0
            to: 1.0
            duration: Motion.ms(120)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // Wide (208 px) or Medium (56 px) left navigation rail
        SettingsRail {
            id: sideRail
            visible: !settingsPage.isNarrow
            Layout.preferredWidth: implicitWidth
            Layout.fillHeight: true
            layoutMode: settingsPage.layoutMode
            currentSection: settingsPage.activeCategory
            onSectionSelected: function(secId) { settingsPage.selectCategory(secId) }
        }

        // Main content column (header + sticky narrow pill bar + scrollable category view)
        Item {
            id: contentPane
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            Flickable {
                id: contentFlick
                objectName: "settingsContentFlickable"
                anchors.fill: parent
                contentWidth: width
                contentHeight: centerColumn.implicitHeight + Theme.settingsPagePadTop + 40
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                HoverHandler {
                    id: flickHover
                }

                ScrollBar.vertical: ScrollBar {
                    id: vScroll
                    objectName: "settingsVerticalScrollBar"
                    readonly property bool needsScroll: contentFlick.contentHeight > contentFlick.height + 1
                    anchors.right: parent.right
                    anchors.rightMargin: 3
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    topPadding: Math.max(6, settingsPage.cornerRadius)
                    bottomPadding: Math.max(6, settingsPage.cornerRadius)
                    width: 6
                    policy: ScrollBar.AsNeeded
                    visible: needsScroll
                    opacity: (needsScroll && (flickHover.hovered || active)) ? 0.85 : 0.0
                    Behavior on opacity {
                        OpacityAnimator { duration: Motion.fast }
                    }
                    contentItem: Rectangle {
                        implicitWidth: 6
                        radius: 3
                        color: Theme.inkA(0.28)
                    }
                    background: Item {}
                }

                Item {
                    id: centerWrapper
                    width: Math.min(680, Math.max(0, contentFlick.width - 2 * settingsPage.pagePadX))
                    x: Math.round((contentFlick.width - width) * 0.5)
                    y: Theme.settingsPagePadTop
                    height: centerColumn.implicitHeight

                    Column {
                        id: centerColumn
                        width: parent.width
                        spacing: 16

                        // ---- Header row: Title + Save-status pill + Open in Mini Ravel button ----
                        Column {
                            width: parent.width
                            spacing: 6

                            RowLayout {
                                width: parent.width
                                spacing: 8

                                Text {
                                    id: categoryTitleText
                                    objectName: "settingsCategoryTitle"
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    text: settingsPage.currentMeta.title
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.settingsPageTitleSize
                                    font.weight: Theme.fontWeightSemiBold
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                }

                                SettingsSaveStatus {
                                    id: saveStatusPill
                                    objectName: "settingsSaveStatus"
                                    Layout.alignment: Qt.AlignVCenter
                                    tabManager: settingsPage.tabManager
                                }

                                // [↗] Open in Mini Ravel (tab mode only, when peekEnabled)
                                Rectangle {
                                    id: openInPeekBtn
                                    objectName: "settingsOpenInPeekButton"
                                    visible: settingsPage.hostMode === "tab" && RavelConfig.peekEnabled
                                    Layout.preferredWidth: 26
                                    Layout.preferredHeight: 24
                                    Layout.alignment: Qt.AlignVCenter
                                    radius: 6
                                    color: peekBtnMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted
                                    border.width: 1
                                    border.color: openInPeekBtn.activeFocus ? Theme.focusRing : Theme.stroke
                                    activeFocusOnTab: visible

                                    Keys.onSpacePressed: settingsPage.moveToPeekRequested(settingsPage.tabId)
                                    Keys.onReturnPressed: settingsPage.moveToPeekRequested(settingsPage.tabId)

                                    WonderIcon {
                                        anchors.centerIn: parent
                                        name: "external-link"
                                        opticalSize: 16
                                        color: peekBtnMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                                    }

                                    ToolTip.visible: peekBtnMouse.containsMouse
                                    ToolTip.delay: 400
                                    ToolTip.text: qsTr("Open in Mini Ravel")

                                    MouseArea {
                                        id: peekBtnMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: settingsPage.moveToPeekRequested(settingsPage.tabId)
                                    }
                                }
                            }

                            Text {
                                width: parent.width
                                text: settingsPage.currentMeta.subtitle
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody
                                font.weight: Theme.fontWeightRegular
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.WordWrap
                            }
                        }

                        // Narrow (< 600 px) wrapping pill bar under title (§2.3)
                        SettingsRail {
                            id: narrowRail
                            visible: settingsPage.isNarrow
                            width: parent.width
                            height: implicitHeight
                            layoutMode: "narrow"
                            currentSection: settingsPage.activeCategory
                            onSectionSelected: function(secId) { settingsPage.selectCategory(secId) }
                        }

                        // ---- Global state banners (§2.7) ----
                        // 1. Invalid config.toml (read-only page until fixed)
                        SettingsBanner {
                            id: invalidConfigBanner
                            objectName: "settingsInvalidConfigBanner"
                            visible: !RavelConfig.configEditable
                            width: parent.width
                            variant: "danger"
                            text: qsTr("config.toml has a problem: %1. Fix it to save changes here.")
                                .arg(RavelConfig.lastConfigError)
                            actionLabel: qsTr("Open config.toml")
                            onActionClicked: RavelConfig.openConfigFile()
                        }

                        // 1b. Newer-version settings this build does not know (ignored, never fatal)
                        SettingsBanner {
                            id: unknownConfigBanner
                            objectName: "settingsUnknownConfigBanner"
                            visible: RavelConfig.configEditable && RavelConfig.configWarnings.length > 0
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Ignoring settings this version of Ravel doesn't know: %1. They may come from a newer Ravel; everything else still works.")
                                .arg(RavelConfig.configWarnings.join(", "))
                        }

                        // 2. Read-only symlink / managed file (session-only + Copy as TOML)
                        SettingsBanner {
                            id: readOnlyBanner
                            objectName: "settingsReadOnlyBanner"
                            visible: RavelConfig.configEditable
                                && RavelConfig.saveState === "session-only"
                                && RavelConfig.readOnlyConfig
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Your config.toml is read-only (managed by another tool). Changes last until you quit.")
                            actionLabel: settingsPage.copiedTomlFeedback ? qsTr("Copied \u2713") : qsTr("Copy as TOML")
                            onActionClicked: {
                                var snippet = RavelConfig.pendingTomlSnippet()
                                if (settingsPage.tabManager && settingsPage.tabManager.copyTextToClipboard(snippet)) {
                                    settingsPage.copiedTomlFeedback = true
                                    copiedTomlTimer.restart()
                                }
                            }
                        }

                        // 3. Persistence off (tests / RAVEL_NO_SESSION)
                        SettingsBanner {
                            id: persistenceOffBanner
                            objectName: "settingsPersistenceOffBanner"
                            visible: RavelConfig.configEditable
                                && RavelConfig.saveState === "session-only"
                                && !RavelConfig.readOnlyConfig
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Saving is off for this session.")
                        }

                        // 4. Invalid theme.toml warning (controls stay enabled)
                        SettingsBanner {
                            id: invalidThemeBanner
                            objectName: "settingsInvalidThemeBanner"
                            visible: RavelConfig.lastThemeError.length > 0
                            width: parent.width
                            variant: "danger"
                            text: qsTr("theme.toml has a problem: %1. Using your last good theme.")
                                .arg(RavelConfig.lastThemeError)
                            actionLabel: RavelConfig.themeFilePath.length > 0 ? qsTr("Open theme file") : ""
                            onActionClicked: RavelConfig.openThemeFile()
                        }

                        // ---- Per-category lazy-kept Loaders (§2.2) ----
                        Item {
                            id: categoryHost
                            width: parent.width
                            implicitHeight: {
                                if (settingsPage.activeCategory === "appearance" && appearanceLoader.item)
                                    return appearanceLoader.item.implicitHeight
                                if (settingsPage.activeCategory === "tabs" && tabsLoader.item)
                                    return tabsLoader.item.implicitHeight
                                if (settingsPage.activeCategory === "import" && importLoader.item)
                                    return importLoader.item.implicitHeight
                                if (settingsPage.activeCategory === "media" && mediaLoader.item)
                                    return mediaLoader.item.implicitHeight
                                if (settingsPage.activeCategory === "passwords" && passwordsLoader.item)
                                    return passwordsLoader.item.implicitHeight
                                if (settingsPage.activeCategory === "fallback" && fallbackLoader.item)
                                    return fallbackLoader.item.implicitHeight
                                if (settingsPage.activeCategory === "automation" && automationLoader.item)
                                    return automationLoader.item.implicitHeight
                                if (settingsPage.activeCategory === "shortcuts" && shortcutsLoader.item)
                                    return shortcutsLoader.item.implicitHeight
                                return 0
                            }
                            height: implicitHeight
                            opacity: settingsPage.categoryTransitionOpacity
                            transform: Translate { y: settingsPage.categoryTransitionY }

                            property bool appearanceVisited: false
                            property bool tabsVisited: false
                            property bool importVisited: false
                            property bool mediaVisited: false
                            property bool passwordsVisited: false
                            property bool fallbackVisited: false
                            property bool automationVisited: false
                            property bool shortcutsVisited: false

                            function markVisited(cat) {
                                if (cat === "appearance") appearanceVisited = true
                                else if (cat === "tabs") tabsVisited = true
                                else if (cat === "import") importVisited = true
                                else if (cat === "media") mediaVisited = true
                                else if (cat === "passwords") passwordsVisited = true
                                else if (cat === "fallback") fallbackVisited = true
                                else if (cat === "automation") automationVisited = true
                                else if (cat === "shortcuts") shortcutsVisited = true
                            }

                            Component.onCompleted: markVisited(settingsPage.activeCategory)
                            Connections {
                                target: settingsPage
                                function onActiveCategoryChanged() {
                                    categoryHost.markVisited(settingsPage.activeCategory)
                                }
                            }

                            Loader {
                                id: appearanceLoader
                                width: parent.width
                                active: categoryHost.appearanceVisited || settingsPage.activeCategory === "appearance"
                                visible: settingsPage.activeCategory === "appearance"
                                sourceComponent: Component {
                                    SettingsAppearance {
                                        objectName: "settingsCategory_appearance"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: settingsPage.controlsEditable
                                        clampContainer: settingsPage
                                    }
                                }
                            }

                            Loader {
                                id: tabsLoader
                                width: parent.width
                                active: categoryHost.tabsVisited || settingsPage.activeCategory === "tabs"
                                visible: settingsPage.activeCategory === "tabs"
                                sourceComponent: Component {
                                    SettingsTabs {
                                        objectName: "settingsCategory_tabs"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: settingsPage.controlsEditable
                                        clampContainer: settingsPage
                                    }
                                }
                            }

                            Loader {
                                id: importLoader
                                width: parent.width
                                active: categoryHost.importVisited || settingsPage.activeCategory === "import"
                                visible: settingsPage.activeCategory === "import"
                                sourceComponent: Component {
                                    SettingsImport {
                                        objectName: "settingsCategory_import"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: true
                                        clampContainer: settingsPage
                                        tabManager: settingsPage.tabManager
                                    }
                                }
                            }

                            Loader {
                                id: mediaLoader
                                width: parent.width
                                active: categoryHost.mediaVisited || settingsPage.activeCategory === "media"
                                visible: settingsPage.activeCategory === "media"
                                sourceComponent: Component {
                                    SettingsMedia {
                                        objectName: "settingsCategory_media"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: settingsPage.controlsEditable
                                        clampContainer: settingsPage
                                    }
                                }
                            }

                            Loader {
                                id: passwordsLoader
                                width: parent.width
                                active: categoryHost.passwordsVisited || settingsPage.activeCategory === "passwords"
                                visible: settingsPage.activeCategory === "passwords"
                                sourceComponent: Component {
                                    SettingsPasswords {
                                        objectName: "settingsCategory_passwords"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: settingsPage.controlsEditable
                                        clampContainer: settingsPage
                                    }
                                }
                            }

                            Loader {
                                id: fallbackLoader
                                width: parent.width
                                active: categoryHost.fallbackVisited || settingsPage.activeCategory === "fallback"
                                visible: settingsPage.activeCategory === "fallback"
                                sourceComponent: Component {
                                    SettingsFallback {
                                        objectName: "settingsCategory_fallback"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: settingsPage.controlsEditable
                                        clampContainer: settingsPage
                                    }
                                }
                            }

                            Loader {
                                id: automationLoader
                                width: parent.width
                                active: categoryHost.automationVisited || settingsPage.activeCategory === "automation"
                                visible: settingsPage.activeCategory === "automation"
                                sourceComponent: Component {
                                    SettingsAutomation {
                                        objectName: "settingsCategory_automation"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: settingsPage.controlsEditable
                                        clampContainer: settingsPage
                                        tabManager: settingsPage.tabManager
                                    }
                                }
                            }

                            Loader {
                                id: shortcutsLoader
                                width: parent.width
                                active: categoryHost.shortcutsVisited || settingsPage.activeCategory === "shortcuts"
                                visible: settingsPage.activeCategory === "shortcuts"
                                sourceComponent: Component {
                                    SettingsShortcuts {
                                        objectName: "settingsCategory_shortcuts"
                                        stacked: settingsPage.isNarrow
                                        controlsEnabled: settingsPage.controlsEditable
                                        clampContainer: settingsPage
                                        tabManager: settingsPage.tabManager
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
