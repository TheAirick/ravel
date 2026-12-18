import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Top utility row inside the sidebar (§2.3 & RAV-36):
// [window controls if left] [··· menu] [▤ toggle] · drag spacer · [‹ Back] [› Forward] [↻ Reload/Stop] [window controls if right]
Item {
    id: utilityRow

    property bool canGoBack: false
    property bool canGoForward: false
    property bool canReload: true
    property bool isLoading: false
    property bool sidebarCollapsed: false
    property bool organizerOpen: false
    property string windowControlsSide: RavelConfig.effectiveWindowControls
    property var targetWindow: null

    readonly property bool hasOpenOverlay: appMenuPopover.visible || appMenuPopover.hasOpenSubmenu

    signal toggleSidebar()
    signal back()
    signal forward()
    signal reload()
    signal stop()
    signal settingsRequested(string section)
    signal commandPaletteRequested()
    signal miniRavelRequested()
    signal newSpaceRequested()
    signal toggleOrganizerRequested()
    signal archiveRequested()
    signal historyRequested()
    signal downloadsRequested()

    implicitHeight: Theme.utilityRowH
    height: Theme.utilityRowH

    function themeModeDisplayName() {
        if (RavelConfig.themeMode === "dark")
            return qsTr("Dark")
        if (RavelConfig.themeMode === "light")
            return qsTr("Light")
        return qsTr("System")
    }

    function buildAppMenuItems() {
        var mode = RavelConfig.themeMode
        var items = [
            { id: "settings", label: qsTr("Settings"), shortcut: "Ctrl+," },
            {
                id: "theme",
                label: qsTr("Theme · %1").arg(themeModeDisplayName()),
                submenu: [
                    { id: "theme-system", label: qsTr("System"), checked: mode === "system", keepOpen: true },
                    { id: "theme-dark", label: qsTr("Dark"), checked: mode === "dark", keepOpen: true },
                    { id: "theme-light", label: qsTr("Light"), checked: mode === "light", keepOpen: true }
                ]
            },
            { separator: true }
        ]
        if (PaletteProvider.builtinPaletteActive) {
            var shortcut = RavelConfig.paletteShortcut && RavelConfig.paletteShortcut.length > 0
                ? RavelConfig.paletteShortcut
                : "Ctrl+K"
            items.push({ id: "command-palette", label: qsTr("Command Palette"), shortcut: shortcut })
        }
        if (RavelConfig.peekEnabled) {
            items.push({ id: "mini-ravel", label: qsTr("Open Mini Ravel"), shortcut: "Ctrl+Shift+L" })
        }
        items.push({ id: "new-space", label: qsTr("New Space") })
        if (RavelConfig.chromeMode !== "none") {
            items.push({
                id: "organize-spaces",
                label: qsTr("Organize Spaces"),
                shortcut: "Ctrl+Shift+O",
                checked: utilityRow.organizerOpen
            })
        }
        items.push({ separator: true })
        items.push({ id: "archive", label: qsTr("Archive") })
        items.push({ id: "history", label: qsTr("History"), shortcut: "Ctrl+H" })
        items.push({ id: "downloads", label: qsTr("Downloads") })
        items.push({ separator: true })
        items.push({ id: "setup-wizard", label: qsTr("Run setup wizard") })
        return items
    }

    function openAppMenu() {
        appMenuPopover.menuItems = buildAppMenuItems()
        appMenuPopover.openAt(appMenuBtn, 0, appMenuBtn.height + 4)
    }

    function closeAppMenu() {
        if (appMenuPopover.visible)
            appMenuPopover.close()
    }

    function toggleAppMenu() {
        if (appMenuPopover.visible)
            appMenuPopover.close()
        else
            openAppMenu()
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            if (appMenuPopover.visible)
                appMenuPopover.menuItems = utilityRow.buildAppMenuItems()
        }
    }

    Connections {
        target: PaletteProvider
        function onStateChanged() {
            if (appMenuPopover.visible)
                appMenuPopover.menuItems = utilityRow.buildAppMenuItems()
        }
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.utilityRowInsetX
        anchors.rightMargin: Theme.utilityRowInsetX
        spacing: 0

        WindowControls {
            visible: utilityRow.windowControlsSide === "left"
            targetWindow: utilityRow.targetWindow
            reverseOrder: true
            Layout.alignment: Qt.AlignVCenter
            Layout.rightMargin: Theme.windowControlGroupGap
        }

        Row {
            Layout.alignment: Qt.AlignVCenter
            spacing: Theme.utilityBtnGap

            IconButton {
                id: appMenuBtn
                objectName: "appMenuButton"
                active: appMenuPopover.visible
                acceptRightClick: true
                activeGlyphColor: Theme.iconSecondary
                hoverGlyphColor: Theme.iconPrimary
                tooltipText: qsTr("Menu")
                onClicked: utilityRow.toggleAppMenu()
                onRightClicked: utilityRow.openAppMenu()

                WonderIcon {
                    id: appMenuBtnIcon
                    objectName: "appMenuButtonIcon"
                    name: "more"
                    opticalSize: 18
                    color: appMenuBtn.resolvedIconColor
                }
            }

            IconButton {
                id: sidebarToggleBtn
                objectName: "sidebarToggleButton"
                tooltipText: utilityRow.sidebarCollapsed ? qsTr("Pin Sidebar") : qsTr("Hide Sidebar")
                onClicked: utilityRow.toggleSidebar()

                AnimatedSidebarIcon {
                    id: sidebarToggleIcon
                    objectName: "sidebarToggleButtonIcon"
                    side: RavelConfig.sidebarSide
                    collapsed: utilityRow.sidebarCollapsed
                    hovered: sidebarToggleBtn.hovered
                    pressed: sidebarToggleBtn.pressed
                    color: sidebarToggleBtn.resolvedIconColor
                }
            }
        }

        // Window drag + double-click maximize spacer (§1.3)
        Item {
            id: dragSpacer
            Layout.fillWidth: true
            Layout.fillHeight: true

            DragHandler {
                target: null
                onActiveChanged: {
                    if (active && utilityRow.targetWindow)
                        utilityRow.targetWindow.startSystemMove()
                }
            }

            TapHandler {
                onDoubleTapped: {
                    if (!utilityRow.targetWindow)
                        return
                    if (RavelConfig.tilingDesktop)
                        return
                    if (utilityRow.targetWindow.visibility === Window.Maximized)
                        utilityRow.targetWindow.showNormal()
                    else
                        utilityRow.targetWindow.showMaximized()
                }
            }
        }

        Row {
            Layout.alignment: Qt.AlignVCenter
            spacing: Theme.utilityBtnGap

            IconButton {
                id: backBtn
                objectName: "backButton"
                enabled: utilityRow.canGoBack
                tooltipText: qsTr("Back")
                onClicked: {
                    backBtnIcon.impulse()
                    utilityRow.back()
                }

                AnimatedNavArrow {
                    id: backBtnIcon
                    objectName: "backButtonIcon"
                    direction: "back"
                    enabled: backBtn.enabled
                    hovered: backBtn.hovered
                    pressed: backBtn.pressed
                    color: backBtn.resolvedIconColor
                }
            }

            IconButton {
                id: forwardBtn
                objectName: "forwardButton"
                enabled: utilityRow.canGoForward
                tooltipText: qsTr("Forward")
                onClicked: {
                    forwardBtnIcon.impulse()
                    utilityRow.forward()
                }

                AnimatedNavArrow {
                    id: forwardBtnIcon
                    objectName: "forwardButtonIcon"
                    direction: "forward"
                    enabled: forwardBtn.enabled
                    hovered: forwardBtn.hovered
                    pressed: forwardBtn.pressed
                    color: forwardBtn.resolvedIconColor
                }
            }

            IconButton {
                id: reloadBtn
                objectName: "reloadButton"
                enabled: utilityRow.canReload
                tooltipText: utilityRow.isLoading ? qsTr("Stop") : qsTr("Reload")
                onClicked: {
                    if (utilityRow.isLoading) {
                        utilityRow.stop()
                    } else {
                        reloadBtnIcon.impulse()
                        utilityRow.reload()
                    }
                }

                AnimatedReloadIcon {
                    id: reloadBtnIcon
                    objectName: "reloadButtonIcon"
                    loading: utilityRow.isLoading
                    hovered: reloadBtn.hovered
                    pressed: reloadBtn.pressed
                    color: reloadBtn.resolvedIconColor
                }
            }
        }

        WindowControls {
            visible: utilityRow.windowControlsSide === "right"
            targetWindow: utilityRow.targetWindow
            reverseOrder: false
            Layout.alignment: Qt.AlignVCenter
            Layout.leftMargin: Theme.windowControlGroupGap
        }
    }

    PopoverCard {
        id: appMenuPopover
        objectName: "appMenuPopover"
        cardMinWidth: 214
        onMenuItemTriggered: function(actionId) {
            if (actionId === "settings") {
                utilityRow.settingsRequested("")
            } else if (actionId === "theme-system") {
                RavelConfig.setThemeMode("system")
                appMenuPopover.menuItems = utilityRow.buildAppMenuItems()
            } else if (actionId === "theme-dark") {
                RavelConfig.setThemeMode("dark")
                appMenuPopover.menuItems = utilityRow.buildAppMenuItems()
            } else if (actionId === "theme-light") {
                RavelConfig.setThemeMode("light")
                appMenuPopover.menuItems = utilityRow.buildAppMenuItems()
            } else if (actionId === "command-palette") {
                utilityRow.commandPaletteRequested()
            } else if (actionId === "mini-ravel") {
                utilityRow.miniRavelRequested()
            } else if (actionId === "new-space") {
                utilityRow.newSpaceRequested()
            } else if (actionId === "organize-spaces") {
                utilityRow.toggleOrganizerRequested()
            } else if (actionId === "archive") {
                utilityRow.archiveRequested()
            } else if (actionId === "history") {
                utilityRow.historyRequested()
            } else if (actionId === "downloads") {
                utilityRow.downloadsRequested()
            } else if (actionId === "setup-wizard") {
                OnboardingManager.openWizard()
            }
        }
    }
}
