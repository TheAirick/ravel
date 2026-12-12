import QtQuick
import Ravel.Shell

// Tier-2 / Tier-3 layout host (§6.1–§6.3).
// Switches cleanly between full Mac-Ardia sidebar chrome (`chrome = "sidebar"`) and
// Zero-Chrome (`chrome = "none"`), resolves per-slot custom QML overrides via `Chrome`,
// and coordinates silky 120 fps sidebar collapse/expand, floating frosted-glass peek,
// and resize-once viewport locking.
//
// The single persistent `WebCanvasFrame` is owned by `Main.qml` (outside the hot-reloaded
// `ChromeHost` Loader) so hot-reloading `ChromeHost.qml` never destroys or reloads live
// `RavelWebViewItem` tabs; `ChromeHost` drives the canvas slot geometry and flags cleanly.
Item {
    id: host

    property var tabManager: null
    property var targetWindow: null
    property Item webCanvas: null
    property bool externalCanvasAnimating: false

    property bool sidebarCollapsed: RavelConfig.sidebarCollapsed
    property bool sidebarPeeking: false
    property bool peekSurfaceVisible: false
    property int sidebarWidth: RavelConfig.sidebarWidth
    property bool canvasAnimating: false
    property bool dockedAnimating: false
    property bool peekAnimating: false
    property bool pinFromPeekAnimating: false
    property bool _transitionGuard: false
    // 0 = idle, 1 = dockedCollapse, 2 = dockedExpand, 3 = peekIn, 4 = peekOut, 5 = pinFromPeek
    property int lastSidebarTransition: 0

    readonly property bool isZeroChrome: RavelConfig.chromeMode === "none"
    readonly property bool isRightSidebar: RavelConfig.sidebarSide === "right"
    readonly property bool isFullscreen: targetWindow ? (targetWindow.visibility === Window.FullScreen) : false
    readonly property bool isMaximized: targetWindow ? (targetWindow.visibility === Window.Maximized) : false
    readonly property bool floatingResizeEnabled: !isZeroChrome
        && RavelConfig.effectiveWindowControls !== "none"
        && !isFullscreen && !isMaximized
    readonly property int effectiveInset: (isZeroChrome || isFullscreen) ? 0 : Theme.canvasInset
    readonly property int effectiveRadius: (isZeroChrome || isFullscreen) ? 0 : Theme.canvasRadius
    readonly property int effectiveSidebarWidth: (isZeroChrome || sidebarCollapsed) ? 0 : sidebarWidth

    // Canvas slot geometry & presentation contract consumed by persistent WebCanvasFrame in Main.qml
    readonly property real canvasTargetX: isZeroChrome
        ? 0
        : (isRightSidebar
            ? effectiveInset
            : (sidebarCollapsed ? effectiveInset : effectiveSidebarWidth))
    readonly property real canvasTargetY: effectiveInset
    readonly property real canvasTargetWidth: isZeroChrome
        ? Math.max(2, host.width)
        : Math.max(2, host.width - (sidebarCollapsed ? (2 * effectiveInset) : (effectiveSidebarWidth + effectiveInset)))
    readonly property real canvasTargetHeight: Math.max(2, host.height - 2 * effectiveInset)
    readonly property bool canvasRimVisible: !isZeroChrome && !isFullscreen
    readonly property bool canvasHasOpenOverlay: sidebarHasOpenOverlay || zeroChromeBarOpen

    readonly property Item sidebarItem: sidebarLoader.item
    readonly property bool sidebarUrlBarFocused: sidebarItem ? Boolean(sidebarItem.urlBarFocused) : false
    readonly property bool sidebarResizing: sidebarItem ? Boolean(sidebarItem.resizing) : false
    readonly property bool sidebarDragActive: sidebarItem ? Boolean(sidebarItem.dragActive) : false
    readonly property bool sidebarHasOpenOverlay: sidebarItem ? Boolean(sidebarItem.hasOpenOverlay) : false
    readonly property bool zeroChromeBarOpen: zeroChromeCommandBar.open

    anchors.fill: parent

    function settleAnimationsIfIdle() {
        if (host._transitionGuard)
            return
        var sidebarAnimsRunning = sidebarXAnim.running || sidebarYAnim.running
            || sidebarHAnim.running || peekCardFadeAnim.running || peekShadowFadeAnim.running
        if (!sidebarAnimsRunning) {
            if (!host.sidebarPeeking && (!host.pinFromPeekAnimating || sidebarPeekCard.opacity <= 0.01))
                host.peekSurfaceVisible = false
            host.dockedAnimating = false
            host.peekAnimating = false
            host.pinFromPeekAnimating = false
        }
        if (!host.externalCanvasAnimating) {
            host.canvasAnimating = false
            if (!host.sidebarPeeking && !sidebarAnimsRunning
                && (!host.pinFromPeekAnimating || sidebarPeekCard.opacity <= 0.01)) {
                host.peekSurfaceVisible = false
                host.pinFromPeekAnimating = false
            }
        }
    }

    function notifyCanvasAnimationSettled() {
        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function setSidebarCollapsedAnimated(nextCollapsed) {
        if (host.isZeroChrome)
            return
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()

        if (host.sidebarCollapsed === nextCollapsed) {
            if (host.sidebarPeeking)
                dismissSidebarPeek()
            return
        }

        var wasPeeking = host.sidebarPeeking && host.peekSurfaceVisible
        var activeView = host.tabManager ? host.tabManager.activeWebView : null

        if (nextCollapsed && activeView) {
            // Canvas growing (§1.6): resize Ladybird viewport ONCE at animation start to final size.
            var finalWidth = Math.max(2, host.width - 2 * host.effectiveInset)
            var finalHeight = Math.max(2, host.height - 2 * host.effectiveInset)
            activeView.syncViewportToSize(finalWidth, finalHeight)
        }

        host._transitionGuard = true
        if (Motion.scale === 0.0) {
            host.lastSidebarTransition = 0
            host.canvasAnimating = false
            host.dockedAnimating = false
            host.peekAnimating = false
            host.pinFromPeekAnimating = false
            host.sidebarPeeking = false
            host.peekSurfaceVisible = false
            host.sidebarCollapsed = nextCollapsed
            RavelConfig.sidebarCollapsed = nextCollapsed
            host._transitionGuard = false
            return
        }

        if (nextCollapsed) {
            // Docked -> Collapsed (220 ms, easeInOut, opacity 1.0 -> 0.6)
            host.lastSidebarTransition = 1
            host.sidebarPeeking = false
            host.peekSurfaceVisible = false
            host.peekAnimating = false
            host.pinFromPeekAnimating = false
            host.canvasAnimating = true
            host.dockedAnimating = true
            host.sidebarCollapsed = true
            RavelConfig.sidebarCollapsed = true
        } else if (wasPeeking) {
            // Pinning from Peek -> Docked (260 ms, easeOut): glides seamlessly from (6, 6) -> (0, 0)
            // while cross-fading the frosted peek surface & shadow smoothly into the docked glass.
            host.lastSidebarTransition = 5
            host.peekAnimating = false
            host.canvasAnimating = true
            host.dockedAnimating = true
            host.pinFromPeekAnimating = true
            host.sidebarPeeking = false
            host.sidebarCollapsed = false
            RavelConfig.sidebarCollapsed = false
        } else {
            // Collapsed -> Docked (260 ms, easeOut, opacity 0.6 -> 1.0)
            host.peekSurfaceVisible = false
            host.sidebarPeeking = false
            host.peekAnimating = false
            host.pinFromPeekAnimating = false
            host.lastSidebarTransition = 2
            host.canvasAnimating = true
            host.dockedAnimating = true
            host.sidebarCollapsed = false
            RavelConfig.sidebarCollapsed = false
        }
        host._transitionGuard = false

        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function openSidebarPeek(focusUrl) {
        if (host.isZeroChrome) {
            if (focusUrl)
                zeroChromeCommandBar.openBar()
            return
        }
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        if (!host.sidebarCollapsed) {
            if (focusUrl && host.sidebarItem)
                host.sidebarItem.focusUrlBar()
            return
        }
        if (host.sidebarPeeking) {
            if (focusUrl && host.sidebarItem)
                host.sidebarItem.focusUrlBar()
            return
        }

        host._transitionGuard = true
        if (Motion.scale === 0.0) {
            host.lastSidebarTransition = 0
            host.peekAnimating = false
            host.dockedAnimating = false
            host.pinFromPeekAnimating = false
            host.peekSurfaceVisible = true
            host.sidebarPeeking = true
        } else {
            // Keep Behavior enabled if already mid-slide so we smoothly reverse instead of snapping;
            // if hidden off-edge, set peekSurfaceVisible before arming peekAnimating so we glide from -w-12.
            if (!sidebarContainer.visible) {
                host.peekAnimating = false
                host.dockedAnimating = false
                host.pinFromPeekAnimating = false
                host.peekSurfaceVisible = true
            } else {
                host.pinFromPeekAnimating = false
                host.peekSurfaceVisible = true
            }
            host.lastSidebarTransition = 3
            host.peekAnimating = true
            host.sidebarPeeking = true
        }
        host._transitionGuard = false

        if (Motion.scale > 0.0)
            Qt.callLater(host.settleAnimationsIfIdle)

        if (focusUrl && host.sidebarItem)
            host.sidebarItem.focusUrlBar()
    }

    function dismissSidebarPeek() {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        if (!host.sidebarPeeking) {
            if (!host.peekAnimating && !host.pinFromPeekAnimating)
                host.peekSurfaceVisible = false
            return
        }
        host._transitionGuard = true
        if (Motion.scale === 0.0) {
            host.lastSidebarTransition = 0
            host.peekAnimating = false
            host.sidebarPeeking = false
            host.peekSurfaceVisible = false
            host._transitionGuard = false
            return
        }
        host.lastSidebarTransition = 4
        host.peekAnimating = true
        host.sidebarPeeking = false
        host._transitionGuard = false
        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function scheduleSidebarPeekDismiss() {
        if (!host.sidebarPeeking || host.sidebarUrlBarFocused || host.sidebarResizing || host.sidebarHasOpenOverlay
            || sidebarPeekHotZoneMouse.containsMouse || sidebarPeekHover.hovered) {
            sidebarPeekCloseTimer.stop()
            return
        }
        sidebarPeekCloseTimer.restart()
    }

    function openNewTabAndFocusUrl() {
        if (host.tabManager)
            host.tabManager.createTab("", true)
        focusUrlBarAndReveal()
    }

    function focusUrlBarAndReveal() {
        if (host.isZeroChrome) {
            zeroChromeCommandBar.openBar()
            return
        }
        if (host.sidebarCollapsed)
            openSidebarPeek(true)
        else if (host.sidebarItem)
            host.sidebarItem.focusUrlBar()
    }

    function closeZeroChromeCommandBar() {
        zeroChromeCommandBar.closeBar()
    }

    function cancelActiveSidebarDrag() {
        if (host.sidebarItem)
            host.sidebarItem.cancelActiveDrag()
    }

    function renameFocusedSidebarGroup() {
        if (host.sidebarItem)
            host.sidebarItem.renameFocusedGroup()
    }

    onIsZeroChromeChanged: {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        if (isZeroChrome) {
            host.sidebarPeeking = false
            host.peekSurfaceVisible = false
            host.canvasAnimating = false
            host.dockedAnimating = false
            host.peekAnimating = false
            host.pinFromPeekAnimating = false
        } else {
            zeroChromeCommandBar.open = false
        }
    }

    Connections {
        target: RavelConfig
        function onSidebarWidthChanged() {
            host.sidebarWidth = RavelConfig.sidebarWidth
        }
        function onSidebarCollapsedChanged() {
            if (host.sidebarCollapsed !== RavelConfig.sidebarCollapsed) {
                host.sidebarCollapsed = RavelConfig.sidebarCollapsed
                if (!host.sidebarCollapsed)
                    host.dismissSidebarPeek()
            }
        }
        function onConfigChanged() {
            if (!RavelConfig.zeroChromeCommandBar && zeroChromeCommandBar.open)
                zeroChromeCommandBar.closeBar()
        }
    }

    // Per-slot Tier-2 custom QML hot reload for Sidebar without recreating WebCanvasFrame or open web views!
    property int trackedSidebarGen: Chrome.slotGeneration("Sidebar")
    Connections {
        target: Chrome
        function onChromeReloaded() {
            var nextSidebarGen = Chrome.slotGeneration("Sidebar")
            if (nextSidebarGen !== host.trackedSidebarGen) {
                host.trackedSidebarGen = nextSidebarGen
                if (sidebarLoader.active) {
                    sidebarLoader.source = ""
                    sidebarLoader.source = Chrome.resolveComponent("Sidebar")
                }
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
            if (!host.isZeroChrome && host.sidebarCollapsed && !host.sidebarPeeking)
                host.openSidebarPeek(false)
        }
    }

    Timer {
        id: sidebarPeekCloseTimer
        objectName: "sidebarPeekCloseTimer"
        interval: Motion.peekCloseDelay
        repeat: false
        onTriggered: {
            if (!host.isZeroChrome && host.sidebarCollapsed && host.sidebarPeeking
                && !host.sidebarUrlBarFocused && !host.sidebarResizing && !host.sidebarHasOpenOverlay
                && !sidebarPeekHotZoneMouse.containsMouse && !sidebarPeekHover.hovered) {
                host.dismissSidebarPeek()
            }
        }
    }

    // Click anywhere on the web canvas outside the floating peek card to dismiss peek immediately (§1.5).
    MouseArea {
        id: peekDismissBackdrop
        objectName: "peekDismissBackdrop"
        x: host.canvasTargetX
        y: host.canvasTargetY
        width: host.canvasTargetWidth
        height: host.canvasTargetHeight
        z: 20
        visible: !host.isZeroChrome && host.sidebarCollapsed && host.sidebarPeeking
        acceptedButtons: Qt.AllButtons
        onPressed: {
            host.dismissSidebarPeek()
            if (host.tabManager)
                host.tabManager.focusActiveWebView()
        }
    }

    // Single Mac-Ardia sidebar container transitioning cleanly between docked mode and
    // floating frosted-glass hover-peek overlay card (§1.5, §5.2). Always stacked above webCanvas (z: 25).
    Item {
        id: sidebarContainer
        objectName: "sidebarContainer"
        z: 25

        readonly property bool isFloatingPeek: !host.isZeroChrome && host.peekSurfaceVisible
        readonly property bool usePeekGeometry: !host.isZeroChrome && host.sidebarCollapsed && host.peekSurfaceVisible
        readonly property int peekInset: Theme.canvasInset
        readonly property int activeAnimDuration: {
            if (host.lastSidebarTransition === 1)
                return Motion.sidebarCollapse
            if (host.lastSidebarTransition === 3)
                return Motion.peekIn
            if (host.lastSidebarTransition === 4)
                return Motion.peekOut
            return Motion.sidebarExpand
        }
        readonly property var activeAnimCurve: {
            if (host.lastSidebarTransition === 1)
                return Motion.easeInOutCurve
            if (host.lastSidebarTransition === 4)
                return Motion.easeInCurve
            return Motion.easeOutCurve
        }

        width: host.sidebarWidth
        y: usePeekGeometry ? peekInset : 0
        height: usePeekGeometry
            ? Math.max(2, host.height - 2 * peekInset)
            : host.height
        x: {
            if (!host.sidebarCollapsed)
                return host.isRightSidebar ? (host.width - width) : 0
            if (host.sidebarPeeking)
                return host.isRightSidebar ? (host.width - width - peekInset) : peekInset
            if (host.peekSurfaceVisible)
                return host.isRightSidebar ? (host.width + 12) : (-width - 12)
            return host.isRightSidebar ? host.width : (-width)
        }
        opacity: {
            if (!host.sidebarCollapsed || host.sidebarPeeking)
                return 1.0
            return host.peekSurfaceVisible ? 0.0 : 0.6
        }
        visible: !host.isZeroChrome
            && (!host.sidebarCollapsed || host.sidebarPeeking || host.dockedAnimating || host.peekAnimating || sidebarXAnim.running)

        Behavior on x {
            enabled: (host.dockedAnimating || host.peekAnimating) && !host.sidebarResizing && !host.isZeroChrome && Motion.scale > 0
            NumberAnimation {
                id: sidebarXAnim
                duration: sidebarContainer.activeAnimDuration
                easing.type: Easing.BezierSpline
                easing.bezierCurve: sidebarContainer.activeAnimCurve
                onRunningChanged: {
                    if (!running)
                        Qt.callLater(host.settleAnimationsIfIdle)
                }
            }
        }

        Behavior on y {
            enabled: host.pinFromPeekAnimating && Motion.scale > 0
            NumberAnimation {
                id: sidebarYAnim
                duration: Motion.sidebarExpand
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
                onRunningChanged: {
                    if (!running)
                        Qt.callLater(host.settleAnimationsIfIdle)
                }
            }
        }

        Behavior on height {
            enabled: host.pinFromPeekAnimating && Motion.scale > 0
            NumberAnimation {
                id: sidebarHAnim
                duration: Motion.sidebarExpand
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
                onRunningChanged: {
                    if (!running)
                        Qt.callLater(host.settleAnimationsIfIdle)
                }
            }
        }

        Behavior on opacity {
            enabled: (host.dockedAnimating || host.peekAnimating) && !host.isZeroChrome && Motion.scale > 0
            OpacityAnimator {
                duration: sidebarContainer.activeAnimDuration
                easing.type: Easing.BezierSpline
                easing.bezierCurve: sidebarContainer.activeAnimCurve
            }
        }

        // Subtle layered drop shadow for floating peek card (§1.5, 0 12 32 black α0.45 feel, zero FBO).
        // Cross-fades out smoothly during pin-from-peek; bound to sidebarCollapsed so clearing
        // pinFromPeekAnimating on landing never snaps opacity back to 1.0.
        Item {
            id: peekShadow
            objectName: "sidebarPeekShadow"
            anchors.fill: parent
            visible: sidebarContainer.isFloatingPeek
            opacity: host.sidebarCollapsed ? 1.0 : 0.0
            z: -2

            Behavior on opacity {
                enabled: host.pinFromPeekAnimating && Motion.scale > 0
                NumberAnimation {
                    id: peekShadowFadeAnim
                    duration: Motion.sidebarExpand
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                    onRunningChanged: {
                        if (!running)
                            Qt.callLater(host.settleAnimationsIfIdle)
                    }
                }
            }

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

        // Floating GPU frosted-glass peek card surface + 1 px hairline rim (§1.5, §2.11).
        // Bound to sidebarCollapsed so cross-fading 1.0 -> 0.0 over Motion.sidebarExpand during
        // pin-from-peek lands cleanly at 0.0 before peekSurfaceVisible turns off (zero flicker).
        Item {
            id: sidebarPeekCard
            objectName: "sidebarPeekCard"
            anchors.fill: parent
            visible: sidebarContainer.isFloatingPeek
            opacity: host.sidebarCollapsed ? 1.0 : 0.0
            z: -1

            Behavior on opacity {
                enabled: host.pinFromPeekAnimating && Motion.scale > 0
                NumberAnimation {
                    id: peekCardFadeAnim
                    duration: Motion.sidebarExpand
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                    onRunningChanged: {
                        if (!running)
                            Qt.callLater(host.settleAnimationsIfIdle)
                    }
                }
            }

            FrostedBackdrop {
                id: frostedBackdrop
                objectName: "frostedBackdrop"
                anchors.fill: parent
                sourceItem: (host.targetWindow && host.targetWindow.canvasBackdropSource)
                    ? host.targetWindow.canvasBackdropSource
                    : host.webCanvas
                active: sidebarContainer.isFloatingPeek
                sourceOffsetX: (host.targetWindow && host.targetWindow.canvasBackdropSource)
                    ? sidebarContainer.x
                    : (host.webCanvas ? (sidebarContainer.x - host.webCanvas.x) : 0)
                sourceOffsetY: (host.targetWindow && host.targetWindow.canvasBackdropSource)
                    ? sidebarContainer.y
                    : (host.webCanvas ? (sidebarContainer.y - host.webCanvas.y) : 0)
                radius: Theme.radiusControl
                borderWidth: Theme.borderWidth
            }
        }

        // Passive pointer hover tracker over the floating peek card (never steals child input)
        HoverHandler {
            id: sidebarPeekHover
            enabled: !host.isZeroChrome && host.sidebarCollapsed && host.sidebarPeeking
            onHoveredChanged: {
                if (hovered)
                    sidebarPeekCloseTimer.stop()
                else
                    host.scheduleSidebarPeekDismiss()
            }
        }

        // Tier-2 overridable Sidebar slot (resolved via ChromeResolver; unloaded in Zero-Chrome mode)
        Loader {
            id: sidebarLoader
            objectName: "sidebarLoader"
            anchors.fill: parent
            active: !host.isZeroChrome
            asynchronous: false
            source: Chrome.resolveComponent("Sidebar")

            onLoaded: {
                if (!item)
                    return
                item.objectName = "sidebar"
            }

            Binding {
                target: sidebarLoader.item
                property: "tabManager"
                value: host.tabManager
                when: sidebarLoader.item !== null
            }
            Binding {
                target: sidebarLoader.item
                property: "targetWindow"
                value: host.targetWindow
                when: sidebarLoader.item !== null
            }
            Binding {
                target: sidebarLoader.item
                property: "collapsed"
                value: host.sidebarCollapsed
                when: sidebarLoader.item !== null
            }
            Binding {
                target: sidebarLoader.item
                property: "peekMode"
                value: sidebarContainer.isFloatingPeek
                when: sidebarLoader.item !== null
            }
            Binding {
                target: sidebarLoader.item
                property: "maxAllowedWidth"
                value: Math.min(Theme.sidebarMaxWidth, Math.floor(host.width * 0.4))
                when: sidebarLoader.item !== null
            }

            Connections {
                target: sidebarLoader.item
                ignoreUnknownSignals: true

                function onUrlBarFocusedChanged() {
                    if (host.sidebarUrlBarFocused)
                        sidebarPeekCloseTimer.stop()
                    else if (host.sidebarPeeking)
                        host.scheduleSidebarPeekDismiss()
                }
                function onHasOpenOverlayChanged() {
                    if (host.sidebarHasOpenOverlay)
                        sidebarPeekCloseTimer.stop()
                    else if (host.sidebarPeeking)
                        host.scheduleSidebarPeekDismiss()
                }
                function onToggleCollapsed() {
                    host.setSidebarCollapsedAnimated(!host.sidebarCollapsed)
                }
                function onResizeWidthRequested(newWidth) {
                    host.sidebarWidth = newWidth
                    RavelConfig.sidebarWidth = newWidth
                }
                function onResetWidthRequested() {
                    var defW = RavelConfig.defaultSidebarWidthForDensity()
                    host.sidebarWidth = defW
                    RavelConfig.sidebarWidth = defW
                }
                function onNewTabRequested() {
                    host.openNewTabAndFocusUrl()
                }
                function onFocusWebViewRequested() {
                    if (host.sidebarPeeking)
                        host.dismissSidebarPeek()
                    if (host.tabManager)
                        host.tabManager.focusActiveWebView()
                }
            }
        }
    }

    // Collapsed sidebar edge hot-zone (8 px along sidebar-side window edge, §1.5).
    Item {
        id: sidebarPeekHotZone
        objectName: "sidebarPeekHotZone"
        visible: !host.isZeroChrome && host.sidebarCollapsed
        x: host.isRightSidebar ? (host.width - width) : 0
        y: 0
        width: Theme.sidebarPeekHotZoneWidth
        height: host.height
        z: host.sidebarPeeking ? 22 : 32

        MouseArea {
            id: sidebarPeekHotZoneMouse
            objectName: "sidebarPeekHotZoneMouse"
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            cursorShape: host.floatingResizeEnabled ? Qt.SizeHorCursor : Qt.PointingHandCursor
            property real pressX: 0
            property real pressY: 0
            property bool startedSystemResize: false

            onContainsMouseChanged: {
                if (containsMouse) {
                    sidebarPeekCloseTimer.stop()
                    if (!host.sidebarPeeking && !pressed)
                        sidebarPeekOpenTimer.restart()
                } else {
                    sidebarPeekOpenTimer.stop()
                    if (host.sidebarPeeking)
                        host.scheduleSidebarPeekDismiss()
                }
            }

            onPressed: function(mouse) {
                pressX = mouse.x
                pressY = mouse.y
                startedSystemResize = false
                sidebarPeekOpenTimer.stop()
            }

            onPositionChanged: function(mouse) {
                if (!pressed || startedSystemResize || !host.floatingResizeEnabled || !host.targetWindow)
                    return
                var dx = Math.abs(mouse.x - pressX)
                var dy = Math.abs(mouse.y - pressY)
                var onOuterResizeStrip = host.isRightSidebar
                    ? (pressX >= width - Theme.windowResizeEdge)
                    : (pressX <= Theme.windowResizeEdge)
                if (onOuterResizeStrip && (dx >= 4 || dy >= 4)) {
                    startedSystemResize = true
                    host.targetWindow.startSystemResize(host.isRightSidebar ? Qt.RightEdge : Qt.LeftEdge)
                }
            }

            onClicked: {
                if (!startedSystemResize)
                    host.openSidebarPeek(false)
            }
        }
    }

    // Tier-3 Zero-Chrome transient command bar (§6.3)
    ZeroChromeCommandBar {
        id: zeroChromeCommandBar
        objectName: "zeroChromeCommandBar"
        tabManager: host.tabManager
        backdropSourceItem: (host.targetWindow && host.targetWindow.canvasBackdropSource)
            ? host.targetWindow.canvasBackdropSource
            : host.webCanvas
        onDismissed: {
            if (host.tabManager)
                host.tabManager.focusActiveWebView()
        }
    }

    // Floating desktop window resize edges (disabled on tiling WMs, maximized, fullscreen, or Zero-Chrome)
    MouseArea {
        visible: host.floatingResizeEnabled && !(host.sidebarCollapsed && !host.isRightSidebar)
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.topMargin: Theme.windowResizeCorner
        anchors.bottomMargin: Theme.windowResizeCorner
        width: Theme.windowResizeEdge
        cursorShape: Qt.SizeHorCursor
        z: 30
        onPressed: if (host.targetWindow) host.targetWindow.startSystemResize(Qt.LeftEdge)
    }

    MouseArea {
        visible: host.floatingResizeEnabled && !(host.sidebarCollapsed && host.isRightSidebar)
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.topMargin: Theme.windowResizeCorner
        anchors.bottomMargin: Theme.windowResizeCorner
        width: Theme.windowResizeEdge
        cursorShape: Qt.SizeHorCursor
        z: 30
        onPressed: if (host.targetWindow) host.targetWindow.startSystemResize(Qt.RightEdge)
    }

    MouseArea {
        visible: host.floatingResizeEnabled
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.windowResizeCorner
        anchors.rightMargin: Theme.windowResizeCorner
        height: Theme.windowResizeEdge
        cursorShape: Qt.SizeVerCursor
        z: 30
        onPressed: if (host.targetWindow) host.targetWindow.startSystemResize(Qt.TopEdge)
    }

    MouseArea {
        visible: host.floatingResizeEnabled
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.windowResizeCorner
        anchors.rightMargin: Theme.windowResizeCorner
        height: Theme.windowResizeEdge
        cursorShape: Qt.SizeVerCursor
        z: 30
        onPressed: if (host.targetWindow) host.targetWindow.startSystemResize(Qt.BottomEdge)
    }
}
