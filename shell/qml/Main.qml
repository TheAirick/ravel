import QtQuick
import Ravel.Shell
import "components"

Window {
    id: root

    property string initialUrl: ""
    property bool sidebarCollapsed: RavelConfig.sidebarCollapsed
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

    function openNewTabAndFocusUrl() {
        tabManager.createTab("", true)
        if (root.sidebarCollapsed)
            setSidebarCollapsedAnimated(false)
        sidebar.focusUrlBar()
    }

    function focusUrlBarAndReveal() {
        if (root.sidebarCollapsed)
            setSidebarCollapsedAnimated(false)
        sidebar.focusUrlBar()
    }

    TabManager {
        id: tabManager
        objectName: "tabManager"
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
            if (root.sidebarCollapsed !== RavelConfig.sidebarCollapsed)
                root.sidebarCollapsed = RavelConfig.sidebarCollapsed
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
        sequence: RavelConfig.toggleSidebarKey
        onActivated: root.setSidebarCollapsedAnimated(!root.sidebarCollapsed)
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

    // Mac-Ardia collapsible sidebar
    Sidebar {
        id: sidebar
        objectName: "sidebar"
        tabManager: tabManager
        targetWindow: root
        collapsed: root.sidebarCollapsed
        width: root.sidebarWidth
        height: root.height
        x: root.isRightSidebar
            ? (root.sidebarCollapsed ? root.width : (root.width - width))
            : (root.sidebarCollapsed ? -width : 0)
        opacity: root.sidebarCollapsed ? 0.6 : 1.0
        visible: !root.sidebarCollapsed || root.canvasAnimating
        maxAllowedWidth: Math.min(Theme.sidebarMaxWidth, Math.floor(root.width * 0.4))

        Behavior on x {
            NumberAnimation {
                duration: root.sidebarCollapsed ? Motion.sidebarCollapse : Motion.sidebarExpand
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.sidebarCollapsed ? Motion.easeInOutCurve : Motion.easeOutCurve
            }
        }

        Behavior on opacity {
            OpacityAnimator {
                duration: root.sidebarCollapsed ? Motion.sidebarCollapse : Motion.sidebarExpand
                easing.type: Easing.BezierSpline
                easing.bezierCurve: root.sidebarCollapsed ? Motion.easeInOutCurve : Motion.easeOutCurve
            }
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
        onFocusWebViewRequested: tabManager.focusActiveWebView()
    }

    // Floating button to re-open the sidebar when collapsed
    IconButton {
        id: collapsedExpandBtn
        objectName: "collapsedExpandButton"
        visible: root.sidebarCollapsed && !root.canvasAnimating
        x: root.isRightSidebar ? (root.width - width - Theme.sidebarPadX) : Theme.sidebarPadX
        y: Theme.sidebarPadTop + Math.round((Theme.utilityRowH - height) / 2)
        z: 20
        glyph: "\u25EB"
        tooltipText: qsTr("Show Sidebar")
        onClicked: root.setSidebarCollapsedAnimated(false)
    }

    // Web canvas frame: inset 6 px top/right/bottom, flush against sidebar (zero top toolbar!)
    WebCanvasFrame {
        id: webCanvas
        objectName: "webCanvasFrame"
        tabManager: tabManager
        inset: root.effectiveInset
        cornerRadius: root.effectiveRadius
        rimVisible: !root.isFullscreen
        viewportLocked: root.canvasAnimating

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

    // Floating desktop window resize edges (disabled on tiling WMs, maximized, or fullscreen, per §1.3)
    MouseArea {
        visible: root.floatingResizeEnabled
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
        visible: root.floatingResizeEnabled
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
