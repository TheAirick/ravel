import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Mac-Ardia sidebar chrome (§1.1, §1.4, §2.1–2.4, §2.6–§2.9).
Item {
    id: sidebar

    property var tabManager: null
    property var targetWindow: null
    property bool collapsed: false
    property bool peekMode: false
    property string side: RavelConfig.sidebarSide
    property string newTabPosition: RavelConfig.newTabPosition
    property int maxAllowedWidth: Theme.sidebarMaxWidth

    readonly property bool urlBarFocused: urlPill.editing
    readonly property bool resizing: resizeMouse.pressed
    readonly property bool hasOpenOverlay: sidebarList.hasOpenOverlay

    signal toggleCollapsed()
    signal resizeWidthRequested(int newWidth)
    signal resetWidthRequested()
    signal newTabRequested()
    signal focusWebViewRequested()

    function focusUrlBar() {
        urlPill.focusAndSelect()
    }

    function renameFocusedGroup() {
        sidebarList.renameFocusedGroup()
    }

    readonly property bool isRightSide: side === "right"

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.sidebarPadX
        anchors.rightMargin: Theme.sidebarPadX
        anchors.topMargin: Theme.sidebarPadTop
        anchors.bottomMargin: Theme.sidebarPadBottom
        spacing: Theme.stackGap

        TopUtilityRow {
            id: utilityRow
            Layout.fillWidth: true
            canGoBack: sidebar.tabManager ? sidebar.tabManager.activeCanGoBack : false
            canGoForward: sidebar.tabManager ? sidebar.tabManager.activeCanGoForward : false
            isLoading: sidebar.tabManager ? sidebar.tabManager.activeIsLoading : false
            sidebarCollapsed: sidebar.collapsed
            targetWindow: sidebar.targetWindow
            onToggleSidebar: sidebar.toggleCollapsed()
            onBack: {
                if (sidebar.tabManager)
                    sidebar.tabManager.goBack()
            }
            onForward: {
                if (sidebar.tabManager)
                    sidebar.tabManager.goForward()
            }
            onReload: {
                if (sidebar.tabManager)
                    sidebar.tabManager.reload()
            }
            onStop: {
                if (sidebar.tabManager)
                    sidebar.tabManager.stop()
            }
        }

        UrlPill {
            id: urlPill
            objectName: "urlPill"
            Layout.fillWidth: true
            url: sidebar.tabManager ? sidebar.tabManager.activeUrl : ""
            isLoading: sidebar.tabManager ? sidebar.tabManager.activeIsLoading : false
            loadProgress: sidebar.tabManager ? sidebar.tabManager.activeLoadProgress : 0.0
            onNavigate: function(rawUrl) {
                if (sidebar.tabManager)
                    sidebar.tabManager.navigateActive(rawUrl)
            }
            onCancelEdit: sidebar.focusWebViewRequested()
        }

        // Unified Pinned -> Divider -> Today -> New Tab scrolling list (§2.6–§2.9, §4.1)
        SidebarList {
            id: sidebarList
            objectName: "sidebarList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            tabManager: sidebar.tabManager
            newTabPosition: sidebar.newTabPosition
            onNewTabRequested: sidebar.newTabRequested()
            onFocusWebViewRequested: sidebar.focusWebViewRequested()
        }
    }

    // Sidebar resize handle on the canvas-facing edge (§1.4; hidden while floating in peek mode)
    Item {
        id: resizeZone
        visible: !sidebar.peekMode
        width: Theme.resizeHandleWidth
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        x: sidebar.isRightSide ? -(width / 2) : (sidebar.width - width / 2)
        z: 10

        Rectangle {
            anchors.centerIn: parent
            width: Theme.resizeGripWidth
            height: Theme.resizeGripHeight
            radius: 1
            color: Theme.resizeGrip
            opacity: resizeMouse.pressed ? 1.0 : 0.0

            Behavior on opacity {
                OpacityAnimator {
                    duration: Motion.fast
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        MouseArea {
            id: resizeMouse
            anchors.fill: parent
            cursorShape: Qt.SplitHCursor
            property real startGlobalX: 0
            property int startWidth: Theme.sidebarDefaultWidth

            onPressed: function(mouse) {
                startGlobalX = mapToGlobal(mouse.x, mouse.y).x
                startWidth = Math.round(sidebar.width)
            }

            onPositionChanged: function(mouse) {
                if (!pressed)
                    return
                var currentGlobalX = mapToGlobal(mouse.x, mouse.y).x
                var delta = sidebar.isRightSide ? (startGlobalX - currentGlobalX) : (currentGlobalX - startGlobalX)
                var proposed = Math.round(startWidth + delta)
                var clamped = Math.max(Theme.sidebarMinWidth, Math.min(sidebar.maxAllowedWidth, proposed))
                sidebar.resizeWidthRequested(clamped)
            }

            onReleased: function(mouse) {
                var currentGlobalX = mapToGlobal(mouse.x, mouse.y).x
                var delta = sidebar.isRightSide ? (startGlobalX - currentGlobalX) : (currentGlobalX - startGlobalX)
                if (startWidth + delta < Theme.sidebarCollapseSnap)
                    sidebar.toggleCollapsed()
            }

            onDoubleClicked: sidebar.resetWidthRequested()
        }
    }
}
