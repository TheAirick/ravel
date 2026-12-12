import QtQuick
import Ravel.Shell
import "components"

Window {
    id: root

    property string initialUrl: ""
    property bool sidebarCollapsed: RavelConfig.sidebarCollapsed
    property bool sidebarPeeking: false
    property bool peekSurfaceVisible: false
    property int sidebarWidth: RavelConfig.sidebarWidth
    property bool canvasAnimating: false

    readonly property bool isRightSidebar: RavelConfig.sidebarSide === "right"
    readonly property bool isFullscreen: visibility === Window.FullScreen
    readonly property bool isMaximized: visibility === Window.Maximized
    readonly property bool floatingResizeEnabled: RavelConfig.effectiveWindowControls !== "none"
        && !isFullscreen && !isMaximized
    readonly property int effectiveInset: isFullscreen ? 0 : Theme.canvasInset
    readonly property int effectiveRadius: isFullscreen ? 0 : Theme.canvasRadius
    readonly property int effectiveSidebarWidth: sidebarCollapsed ? 0 : sidebarWidth

    width: Theme.windowDefaultWidth
    height: Theme.windowDefaultHeight
    minimumWidth: Theme.windowMinWidth
    minimumHeight: Theme.windowMinHeight
    visible: true
    flags: Qt.Window | Qt.FramelessWindowHint
    color: "transparent"
    title: tabManager.activeTitle.length > 0 ? (tabManager.activeTitle + " — Ravel") : qsTr("Ravel")

    function setSidebarCollapsedAnimated(nextCollapsed) {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        root.sidebarPeeking = false
        root.peekSurfaceVisible = false
        if (root.sidebarCollapsed === nextCollapsed)
            return
        var activeView = tabManager.activeWebView
        if (nextCollapsed && activeView) {
            // Canvas growing (§1.6): resize Ladybird viewport ONCE at animation start to final size.
            var finalWidth = Math.max(2, root.width - 2 * root.effectiveInset)
            var finalHeight = Math.max(2, root.height - 2 * root.effectiveInset)
            activeView.syncViewportToSize(finalWidth, finalHeight)
        }
        root.canvasAnimating = true
        root.sidebarCollapsed = nextCollapsed
        RavelConfig.sidebarCollapsed = nextCollapsed
        if (Motion.scale === 0.0)
            root.canvasAnimating = false
    }

    function openSidebarPeek(focusUrl) {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        if (!root.sidebarCollapsed) {
            if (focusUrl)
                sidebar.focusUrlBar()
            return
        }
        root.peekSurfaceVisible = true
        root.sidebarPeeking = true
        if (focusUrl)
            sidebar.focusUrlBar()
    }

    function dismissSidebarPeek() {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        root.sidebarPeeking = false
        if (Motion.scale === 0.0)
            root.peekSurfaceVisible = false
    }

    function scheduleSidebarPeekDismiss() {
        if (!root.sidebarPeeking || sidebar.urlBarFocused || sidebar.resizing || sidebar.hasOpenOverlay
            || sidebarPeekHotZoneMouse.containsMouse || sidebarPeekHover.hovered) {
            sidebarPeekCloseTimer.stop()
            return
        }
        sidebarPeekCloseTimer.restart()
    }

    function openNewTabAndFocusUrl() {
        tabManager.createTab("", true)
        if (root.sidebarCollapsed)
            openSidebarPeek(true)
        else
            sidebar.focusUrlBar()
    }

    function focusUrlBarAndReveal() {
        if (root.sidebarCollapsed)
            openSidebarPeek(true)
        else
            sidebar.focusUrlBar()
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
    }

    Connections {
        target: RavelConfig
        function onSidebarWidthChanged() {
            root.sidebarWidth = RavelConfig.sidebarWidth
        }
        function onSidebarCollapsedChanged() {
            if (root.sidebarCollapsed !== RavelConfig.sidebarCollapsed) {
                root.sidebarCollapsed = RavelConfig.sidebarCollapsed
                if (!root.sidebarCollapsed)
                    root.dismissSidebarPeek()
            }
        }
    }

    // §1.5 Hover-peek dwell (100 ms) and dismiss (250 ms) timers
    Timer {
        id: sidebarPeekOpenTimer
        objectName: "sidebarPeekOpenTimer"
        interval: Motion.peekOpenDelay
        repeat: false
        onTriggered: {
            if (root.sidebarCollapsed && !root.sidebarPeeking)
                root.openSidebarPeek(false)
        }
    }

    Timer {
        id: sidebarPeekCloseTimer
        objectName: "sidebarPeekCloseTimer"
        interval: Motion.peekCloseDelay
        repeat: false
        onTriggered: {
            if (root.sidebarCollapsed && root.sidebarPeeking
                && !sidebar.urlBarFocused && !sidebar.resizing && !sidebar.hasOpenOverlay
                && !sidebarPeekHotZoneMouse.containsMouse && !sidebarPeekHover.hovered) {
                root.dismissSidebarPeek()
            }
        }
    }

    // ---- Global Keyboard Shortcuts ----
    Shortcut {
        sequences: ["Ctrl+L", "Alt+D"]
        onActivated: root.focusUrlBarAndReveal()
    }

    Shortcut {
        sequence: "Ctrl+T"
        onActivated: root.openNewTabAndFocusUrl()
    }

    Shortcut {
        sequence: "Ctrl+W"
        onActivated: tabManager.closeTab(tabManager.activeTabId)
    }

    Shortcut {
        sequence: "Alt+Left"
        onActivated: tabManager.goBack()
    }

    Shortcut {
        sequence: "Alt+Right"
        onActivated: tabManager.goForward()
    }

    Shortcut {
        sequences: ["Ctrl+R", StandardKey.Refresh, "F5"]
        onActivated: tabManager.reload()
    }

    Shortcut {
        sequence: "Ctrl+Tab"
        onActivated: tabManager.cycleNextTab()
    }

    Shortcut {
        sequences: ["Ctrl+Shift+Tab", "Ctrl+Backtab"]
        onActivated: tabManager.cyclePreviousTab()
    }

    Shortcut {
        sequence: "Ctrl+G"
        onActivated: {
            if (tabManager.activeTabId >= 0)
                tabManager.addTabToNewGroup(tabManager.activeTabId)
        }
    }

    Shortcut {
        sequence: "F2"
        enabled: (!root.sidebarCollapsed || root.sidebarPeeking)
            && !sidebar.urlBarFocused
            && root.isItemInside(root.activeFocusItem, sidebar)
        onActivated: sidebar.renameFocusedGroup()
    }

    Shortcut {
        sequence: RavelConfig.toggleSidebarKey
        onActivated: root.setSidebarCollapsedAnimated(!root.sidebarCollapsed)
    }

    // Workspace / Space switching shortcuts (§4.3)
    Shortcut {
        sequence: RavelConfig.workspacePrevKey
        onActivated: tabManager.previousWorkspace()
    }
    Shortcut {
        sequence: RavelConfig.workspaceNextKey
        onActivated: tabManager.nextWorkspace()
    }
    Shortcut { sequence: "Alt+1"; onActivated: tabManager.switchWorkspaceByIndex(0) }
    Shortcut { sequence: "Alt+2"; onActivated: tabManager.switchWorkspaceByIndex(1) }
    Shortcut { sequence: "Alt+3"; onActivated: tabManager.switchWorkspaceByIndex(2) }
    Shortcut { sequence: "Alt+4"; onActivated: tabManager.switchWorkspaceByIndex(3) }
    Shortcut { sequence: "Alt+5"; onActivated: tabManager.switchWorkspaceByIndex(4) }
    Shortcut { sequence: "Alt+6"; onActivated: tabManager.switchWorkspaceByIndex(5) }
    Shortcut { sequence: "Alt+7"; onActivated: tabManager.switchWorkspaceByIndex(6) }
    Shortcut { sequence: "Alt+8"; onActivated: tabManager.switchWorkspaceByIndex(7) }
    Shortcut { sequence: "Alt+9"; onActivated: tabManager.switchWorkspaceByIndex(8) }

    Shortcut {
        sequence: "Escape"
        enabled: sidebar.dragActive
        onActivated: sidebar.cancelActiveDrag()
    }

    Shortcut {
        sequence: "Escape"
        enabled: root.sidebarCollapsed && root.sidebarPeeking && !sidebar.urlBarFocused && !sidebar.hasOpenOverlay
        onActivated: {
            root.dismissSidebarPeek()
            tabManager.focusActiveWebView()
        }
    }

    // Window glass backdrop (translucent on blur-capable Wayland compositors, opaque fallback otherwise)
    Rectangle {
        id: windowBackdrop
        anchors.fill: parent
        color: Theme.glass

        Rectangle {
            anchors.fill: parent
            color: Theme.workspaceTint
        }
    }

    // Web canvas frame: inset 6 px top/right/bottom, flush against sidebar (zero top toolbar!).
    // Geometry never changes while sidebarPeeking toggles (floating peek card never reflows canvas).
    WebCanvasFrame {
        id: webCanvas
        objectName: "webCanvasFrame"
        z: 10
        tabManager: tabManager
        inset: root.effectiveInset
        cornerRadius: root.effectiveRadius
        rimVisible: !root.isFullscreen
        viewportLocked: root.canvasAnimating
        sidebarPeeking: root.sidebarPeeking
        sidebarHasOpenOverlay: sidebar.hasOpenOverlay

        x: root.isRightSidebar
            ? root.effectiveInset
            : (root.sidebarCollapsed ? root.effectiveInset : root.effectiveSidebarWidth)
        y: root.effectiveInset
        width: Math.max(2, root.width - (root.sidebarCollapsed ? (2 * root.effectiveInset) : (root.effectiveSidebarWidth + root.effectiveInset)))
        height: Math.max(2, root.height - 2 * root.effectiveInset)

        Behavior on x {
            NumberAnimation {
                duration: root.sidebarCollapsed ? Motion.sidebarCollapse : Motion.sidebarExpand
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.sidebarCollapsed ? Motion.easeInOutCurve : Motion.easeOutCurve
                onRunningChanged: {
                    if (!running)
                        root.canvasAnimating = false
                }
            }
        }

        Behavior on width {
            NumberAnimation {
                duration: root.sidebarCollapsed ? Motion.sidebarCollapse : Motion.sidebarExpand
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.sidebarCollapsed ? Motion.easeInOutCurve : Motion.easeOutCurve
                onRunningChanged: {
                    if (!running)
                        root.canvasAnimating = false
                }
            }
        }
    }

    // Click anywhere on the web canvas outside the floating peek card to dismiss peek immediately (§1.5).
    MouseArea {
        id: peekDismissBackdrop
        objectName: "peekDismissBackdrop"
        anchors.fill: webCanvas
        z: 20
        visible: root.sidebarCollapsed && root.sidebarPeeking
        acceptedButtons: Qt.AllButtons
        onPressed: {
            root.dismissSidebarPeek()
            tabManager.focusActiveWebView()
        }
    }

    // Single Mac-Ardia sidebar instance transitioning cleanly between docked mode and
    // floating hover-peek overlay card (§1.5). Always stacked above webCanvas (z: 25).
    Item {
        id: sidebarContainer
        objectName: "sidebarContainer"
        z: 25

        // Stays false during docked -> collapsed slide-out so the departing docked sidebar
        // never briefly flashes the floating peek card shadow or y=6 inset.
        readonly property bool isFloatingPeek: root.peekSurfaceVisible
        readonly property int peekInset: Theme.canvasInset

        width: root.sidebarWidth
        y: isFloatingPeek ? peekInset : 0
        height: isFloatingPeek ? Math.max(2, root.height - 2 * peekInset) : root.height
        x: {
            if (!root.sidebarCollapsed)
                return root.isRightSidebar ? (root.width - width) : 0
            if (root.sidebarPeeking)
                return root.isRightSidebar ? (root.width - width - peekInset) : peekInset
            return root.isRightSidebar ? (root.width + 12) : (-width - 12)
        }
        opacity: (!root.sidebarCollapsed || root.sidebarPeeking) ? 1.0 : 0.0
        visible: !root.sidebarCollapsed || root.sidebarPeeking || root.canvasAnimating || sidebarXAnim.running

        Behavior on x {
            NumberAnimation {
                id: sidebarXAnim
                duration: (!root.sidebarCollapsed || root.sidebarPeeking) ? Motion.sidebarExpand : Motion.sidebarCollapse
                easing.type: Easing.BezierSpline
                easing.bezierCurve: (!root.sidebarCollapsed || root.sidebarPeeking) ? Motion.easeOutCurve : Motion.easeInOutCurve
                onRunningChanged: {
                    if (!running && !root.sidebarPeeking)
                        root.peekSurfaceVisible = false
                }
            }
        }

        Behavior on opacity {
            OpacityAnimator {
                duration: (!root.sidebarCollapsed || root.sidebarPeeking) ? Motion.sidebarExpand : Motion.sidebarCollapse
                easing.type: Easing.BezierSpline
                easing.bezierCurve: (!root.sidebarCollapsed || root.sidebarPeeking) ? Motion.easeOutCurve : Motion.easeInOutCurve
            }
        }

        // Subtle layered drop shadow for floating peek card (§1.5, 0 12 32 black α0.45 feel, zero FBO)
        Item {
            anchors.fill: parent
            visible: sidebarContainer.isFloatingPeek
            z: -2

            Rectangle {
                x: -10
                y: 4
                width: parent.width + 20
                height: parent.height + 20
                radius: Theme.radiusControl + 8
                color: Qt.rgba(0, 0, 0, 0.14)
            }
            Rectangle {
                x: -5
                y: 3
                width: parent.width + 10
                height: parent.height + 10
                radius: Theme.radiusControl + 4
                color: Qt.rgba(0, 0, 0, 0.20)
            }
            Rectangle {
                x: -1
                y: 1
                width: parent.width + 2
                height: parent.height + 3
                radius: Theme.radiusControl + 1
                color: Qt.rgba(0, 0, 0, 0.25)
            }
        }

        // Floating glass peek card surface + 1 px hairline rim (§1.5, §2.11)
        Rectangle {
            id: sidebarPeekCard
            objectName: "sidebarPeekCard"
            anchors.fill: parent
            visible: sidebarContainer.isFloatingPeek
            z: -1
            radius: Theme.radiusControl
            color: Theme.popover
            border.width: Theme.borderWidth
            border.color: Theme.popoverStroke
        }

        // Passive pointer hover tracker over the floating peek card (never steals child input)
        HoverHandler {
            id: sidebarPeekHover
            enabled: root.sidebarCollapsed && root.sidebarPeeking
            onHoveredChanged: {
                if (hovered)
                    sidebarPeekCloseTimer.stop()
                else
                    root.scheduleSidebarPeekDismiss()
            }
        }

        Sidebar {
            id: sidebar
            objectName: "sidebar"
            anchors.fill: parent
            tabManager: tabManager
            targetWindow: root
            collapsed: root.sidebarCollapsed
            peekMode: sidebarContainer.isFloatingPeek
            maxAllowedWidth: Math.min(Theme.sidebarMaxWidth, Math.floor(root.width * 0.4))

            onUrlBarFocusedChanged: {
                if (urlBarFocused)
                    sidebarPeekCloseTimer.stop()
                else if (root.sidebarPeeking)
                    root.scheduleSidebarPeekDismiss()
            }
            onHasOpenOverlayChanged: {
                if (hasOpenOverlay)
                    sidebarPeekCloseTimer.stop()
                else if (root.sidebarPeeking)
                    root.scheduleSidebarPeekDismiss()
            }
            onToggleCollapsed: root.setSidebarCollapsedAnimated(!root.sidebarCollapsed)
            onResizeWidthRequested: function(newWidth) {
                root.sidebarWidth = newWidth
                RavelConfig.sidebarWidth = newWidth
            }
            onResetWidthRequested: {
                var defW = RavelConfig.defaultSidebarWidthForDensity()
                root.sidebarWidth = defW
                RavelConfig.sidebarWidth = defW
            }
            onNewTabRequested: root.openNewTabAndFocusUrl()
            onFocusWebViewRequested: {
                if (root.sidebarPeeking)
                    root.dismissSidebarPeek()
                tabManager.focusActiveWebView()
            }
        }
    }

    // Collapsed sidebar edge hot-zone (8 px along sidebar-side window edge, §1.5).
    // Hovering for 100 ms or clicking immediately opens the floating peek card.
    // On floating WMs, press-dragging the outer 6 px edge still triggers startSystemResize.
    Item {
        id: sidebarPeekHotZone
        objectName: "sidebarPeekHotZone"
        visible: root.sidebarCollapsed
        x: root.isRightSidebar ? (root.width - width) : 0
        y: 0
        width: Theme.sidebarPeekHotZoneWidth
        height: root.height
        z: root.sidebarPeeking ? 22 : 32

        MouseArea {
            id: sidebarPeekHotZoneMouse
            objectName: "sidebarPeekHotZoneMouse"
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            cursorShape: root.floatingResizeEnabled ? Qt.SizeHorCursor : Qt.PointingHandCursor
            property real pressX: 0
            property real pressY: 0
            property bool startedSystemResize: false

            onContainsMouseChanged: {
                if (containsMouse) {
                    sidebarPeekCloseTimer.stop()
                    if (!root.sidebarPeeking && !pressed)
                        sidebarPeekOpenTimer.restart()
                } else {
                    sidebarPeekOpenTimer.stop()
                    if (root.sidebarPeeking)
                        root.scheduleSidebarPeekDismiss()
                }
            }

            onPressed: function(mouse) {
                pressX = mouse.x
                pressY = mouse.y
                startedSystemResize = false
                sidebarPeekOpenTimer.stop()
            }

            onPositionChanged: function(mouse) {
                if (!pressed || startedSystemResize || !root.floatingResizeEnabled)
                    return
                var dx = Math.abs(mouse.x - pressX)
                var dy = Math.abs(mouse.y - pressY)
                var onOuterResizeStrip = root.isRightSidebar
                    ? (pressX >= width - Theme.windowResizeEdge)
                    : (pressX <= Theme.windowResizeEdge)
                if (onOuterResizeStrip && (dx >= 4 || dy >= 4)) {
                    startedSystemResize = true
                    root.startSystemResize(root.isRightSidebar ? Qt.RightEdge : Qt.LeftEdge)
                }
            }

            onClicked: {
                if (!startedSystemResize)
                    root.openSidebarPeek(false)
            }
        }
    }

    // Floating desktop window resize edges (disabled on tiling WMs, maximized, or fullscreen, per §1.3)
    MouseArea {
        visible: root.floatingResizeEnabled && !(root.sidebarCollapsed && !root.isRightSidebar)
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.topMargin: Theme.windowResizeCorner
        anchors.bottomMargin: Theme.windowResizeCorner
        width: Theme.windowResizeEdge
        cursorShape: Qt.SizeHorCursor
        z: 30
        onPressed: root.startSystemResize(Qt.LeftEdge)
    }

    MouseArea {
        visible: root.floatingResizeEnabled && !(root.sidebarCollapsed && root.isRightSidebar)
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.topMargin: Theme.windowResizeCorner
        anchors.bottomMargin: Theme.windowResizeCorner
        width: Theme.windowResizeEdge
        cursorShape: Qt.SizeHorCursor
        z: 30
        onPressed: root.startSystemResize(Qt.RightEdge)
    }

    MouseArea {
        visible: root.floatingResizeEnabled
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.windowResizeCorner
        anchors.rightMargin: Theme.windowResizeCorner
        height: Theme.windowResizeEdge
        cursorShape: Qt.SizeVerCursor
        z: 30
        onPressed: root.startSystemResize(Qt.TopEdge)
    }

    MouseArea {
        visible: root.floatingResizeEnabled
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.windowResizeCorner
        anchors.rightMargin: Theme.windowResizeCorner
        height: Theme.windowResizeEdge
        cursorShape: Qt.SizeVerCursor
        z: 30
        onPressed: root.startSystemResize(Qt.BottomEdge)
    }
}
