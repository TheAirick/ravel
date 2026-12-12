import QtQuick
import Ravel.Shell
import "components"

Window {
    id: root

    property string initialUrl: ""

    readonly property bool isZeroChrome: RavelConfig.chromeMode === "none"
    readonly property var chromeHost: chromeHostLoader.item
    readonly property bool sidebarCollapsed: chromeHost ? Boolean(chromeHost.sidebarCollapsed) : RavelConfig.sidebarCollapsed
    readonly property bool sidebarPeeking: chromeHost ? Boolean(chromeHost.sidebarPeeking) : false
    readonly property bool peekSurfaceVisible: chromeHost ? Boolean(chromeHost.peekSurfaceVisible) : false
    readonly property int sidebarWidth: chromeHost ? Number(chromeHost.sidebarWidth) : RavelConfig.sidebarWidth
    readonly property bool canvasAnimating: chromeHost ? Boolean(chromeHost.canvasAnimating) : false
    readonly property bool isRightSidebar: RavelConfig.sidebarSide === "right"
    readonly property bool isFullscreen: visibility === Window.FullScreen
    readonly property bool isMaximized: visibility === Window.Maximized

    width: Theme.windowDefaultWidth
    height: Theme.windowDefaultHeight
    minimumWidth: Theme.windowMinWidth
    minimumHeight: Theme.windowMinHeight
    visible: true
    flags: Qt.Window | Qt.FramelessWindowHint
    color: isZeroChrome ? Theme.canvasBackdrop : "transparent"
    title: tabManager.activeTitle.length > 0 ? (tabManager.activeTitle + " — Ravel") : qsTr("Ravel")

    function setSidebarCollapsedAnimated(nextCollapsed) {
        if (chromeHost && chromeHost.setSidebarCollapsedAnimated)
            chromeHost.setSidebarCollapsedAnimated(nextCollapsed)
    }

    function openSidebarPeek(focusUrl) {
        if (chromeHost && chromeHost.openSidebarPeek)
            chromeHost.openSidebarPeek(focusUrl)
    }

    function dismissSidebarPeek() {
        if (chromeHost && chromeHost.dismissSidebarPeek)
            chromeHost.dismissSidebarPeek()
    }

    function openNewTabAndFocusUrl() {
        if (chromeHost && chromeHost.openNewTabAndFocusUrl)
            chromeHost.openNewTabAndFocusUrl()
    }

    function focusUrlBarAndReveal() {
        if (chromeHost && chromeHost.focusUrlBarAndReveal)
            chromeHost.focusUrlBarAndReveal()
    }

    function isItemInside(item, ancestor) {
        var cur = item
        while (cur) {
            if (cur === ancestor)
                return true
            cur = cur.parent
        }
        return false
    }

    function canRenameFocusedSidebarGroup() {
        if (root.isZeroChrome || !chromeHost || !chromeHost.sidebarItem)
            return false
        return (!root.sidebarCollapsed || root.sidebarPeeking)
            && !chromeHost.sidebarUrlBarFocused
            && root.isItemInside(root.activeFocusItem, chromeHost.sidebarItem)
    }

    function renameFocusedSidebarGroup() {
        if (chromeHost && chromeHost.renameFocusedSidebarGroup)
            chromeHost.renameFocusedSidebarGroup()
    }

    function hasEscapeAction() {
        if (!chromeHost)
            return false
        if (chromeHost.zeroChromeBarOpen)
            return true
        if (chromeHost.sidebarDragActive)
            return true
        return !root.isZeroChrome && root.sidebarCollapsed && root.sidebarPeeking
            && !chromeHost.sidebarUrlBarFocused && !chromeHost.sidebarHasOpenOverlay
    }

    function handleEscapeAction() {
        if (!chromeHost)
            return
        if (chromeHost.zeroChromeBarOpen) {
            chromeHost.closeZeroChromeCommandBar()
            return
        }
        if (chromeHost.sidebarDragActive) {
            chromeHost.cancelActiveSidebarDrag()
            return
        }
        if (root.sidebarCollapsed && root.sidebarPeeking) {
            root.dismissSidebarPeek()
            tabManager.focusActiveWebView()
        }
    }

    TabManager {
        id: tabManager
        objectName: "tabManager"
    }

    // Bind Theme.workspaceAccent dynamically so switching Spaces smoothly cross-fades glass tint,
    // loading line, focus ring, and active tile rings (§4.3).
    Binding {
        target: Theme
        property: "workspaceAccent"
        value: tabManager.activeWorkspaceAccent
    }

    Component.onCompleted: {
        tabManager.bindToWebApplication()
        tabManager.createTab(root.initialUrl, true)
        if (Chrome.lastError.length > 0)
            chromeToast.showMessage(Chrome.lastError)
    }

    // Global keyboard shortcuts active in ALL chrome modes ("sidebar" and "none", §6.1 & §6.3)
    CoreShortcuts {
        id: coreShortcuts
        objectName: "coreShortcuts"
        targetRoot: root
        tabManager: tabManager
    }

    // Tier-2 overridable ChromeHost (reloads ChromeHost ONLY when ChromeHost.qml override changes,
    // keeping TabManager intact across hot reloads).
    property int trackedChromeHostGen: Chrome.slotGeneration("ChromeHost")

    Loader {
        id: chromeHostLoader
        objectName: "chromeHostLoader"
        anchors.fill: parent
        asynchronous: false
        source: Chrome.resolveComponent("ChromeHost")

        onLoaded: {
            if (!item)
                return
            item.objectName = "chromeHost"
        }

        Binding {
            target: chromeHostLoader.item
            property: "tabManager"
            value: tabManager
            when: chromeHostLoader.item !== null
        }
        Binding {
            target: chromeHostLoader.item
            property: "targetWindow"
            value: root
            when: chromeHostLoader.item !== null
        }
    }

    Connections {
        target: Chrome
        function onChromeReloaded() {
            var nextGen = Chrome.slotGeneration("ChromeHost")
            if (nextGen !== root.trackedChromeHostGen) {
                root.trackedChromeHostGen = nextGen
                chromeHostLoader.source = ""
                chromeHostLoader.source = Chrome.resolveComponent("ChromeHost")
            }
        }
        function onErrorOccurred(message) {
            chromeToast.showMessage(message)
        }
    }

    // Non-blocking dark-glass fallback toast banner for custom chrome compile errors (§6.2)
    ToastBanner {
        id: chromeToast
        objectName: "chromeToastBanner"
    }
}
