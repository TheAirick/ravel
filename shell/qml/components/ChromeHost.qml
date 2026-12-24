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
    property var mediaController: null
    property var targetWindow: null
    property Item webCanvas: null
    property bool externalCanvasAnimating: false
    property bool externalOverlayOpen: false

    property bool sidebarCollapsed: RavelConfig.sidebarCollapsed
    property bool sidebarPeeking: false
    property bool peekSurfaceVisible: false
    property int sidebarWidth: RavelConfig.sidebarWidth
    // Side-by-side Space Organizer transient state (RAV-47 §4.1 — NEVER persisted)
    property bool organizerOpen: false
    property string organizerWorkspaceId: ""
    property bool organizerAnimating: false
    property string _lastActiveWorkspaceId: ""
    property bool _pendingNewSpaceForOrganizer: false
    property var _knownWorkspaceIdsBeforeCreate: []
    property bool canvasAnimating: false
    property bool dockedAnimating: false
    property bool fullscreenAnimating: false
    property bool fullscreenChromeActive: false
    property bool htmlFullscreenChromeActive: false
    property bool peekAnimating: false
    property bool pinFromPeekAnimating: false
    property bool _transitionGuard: false
    property bool _searchBoxAutoOpenedForResting: false
    // 0 = idle, 1 = dockedCollapse, 2 = dockedExpand, 3 = peekIn, 4 = peekOut, 5 = pinFromPeek, 6 = fullscreenTransition, 7 = organizerOpen, 8 = organizerClose
    property int lastSidebarTransition: 0
    property real lastWindowPointerX: -1
    property real lastWindowPointerY: -1
    property bool _hotZoneArmedForOuterSlam: false
    property var windowActiveOverride: undefined

    readonly property bool windowActive: windowActiveOverride !== undefined
        ? Boolean(windowActiveOverride)
        : (targetWindow ? Boolean(targetWindow.active) : true)
    readonly property bool windowPointerInside: windowHover.hovered
    readonly property bool exitedSidebarOuterEdge: !windowHover.hovered
        && lastWindowPointerX >= 0
        && lastWindowPointerY > 4
        && lastWindowPointerY < (host.height - 4)
        && (isRightSidebar
            ? (lastWindowPointerX >= host.width - (Theme.peekEdgeWidth + 6))
            : (lastWindowPointerX <= (Theme.peekEdgeWidth + 6)))

    readonly property bool isZeroChrome: RavelConfig.chromeMode === "none"
    readonly property bool isRightSidebar: RavelConfig.sidebarSide === "right"
    readonly property bool isHtmlFullscreen: tabManager ? Boolean(tabManager.activeHtmlFullscreen) : false
    readonly property bool isFullscreen: targetWindow ? (targetWindow.visibility === Window.FullScreen) : false
    readonly property bool isAnyFullscreen: isFullscreen || isHtmlFullscreen
    readonly property bool isMaximized: targetWindow ? (targetWindow.visibility === Window.Maximized) : false
    readonly property bool floatingResizeEnabled: !isZeroChrome
        && RavelConfig.effectiveWindowControls !== "none"
        && !isAnyFullscreen && !isMaximized
    readonly property int effectiveInset: (isZeroChrome || fullscreenChromeActive) ? 0 : Theme.canvasInset
    readonly property int effectiveRadius: (isZeroChrome || fullscreenChromeActive) ? 0 : Theme.canvasRadius
    readonly property int effectiveSidebarWidth: (isZeroChrome || htmlFullscreenChromeActive || sidebarCollapsed) ? 0 : sidebarWidth
    readonly property int organizerLaneWidth: (organizerOpen && !isZeroChrome && !sidebarCollapsed && !htmlFullscreenChromeActive)
        ? Theme.organizerWidth
        : 0
    readonly property int effectiveChromeLaneWidth: effectiveSidebarWidth + organizerLaneWidth
    readonly property real liveOrganizerLane: organizerLoader.active
        ? Math.max(0, isRightSidebar
            ? (host.width - host.liveCanvasRight - host.sidebarWidth)
            : (host.liveCanvasX - host.sidebarWidth))
        : 0

    // Canvas slot geometry & presentation contract consumed by persistent WebCanvasFrame in Main.qml
    readonly property real canvasTargetX: (isZeroChrome || htmlFullscreenChromeActive)
        ? 0
        : (isRightSidebar
            ? effectiveInset
            : (sidebarCollapsed ? effectiveInset : effectiveChromeLaneWidth))
    readonly property real canvasTargetY: effectiveInset
    readonly property real canvasTargetWidth: (isZeroChrome || htmlFullscreenChromeActive)
        ? Math.max(2, host.width)
        : Math.max(2, host.width - (sidebarCollapsed ? (2 * effectiveInset) : (effectiveChromeLaneWidth + effectiveInset)))
    readonly property real canvasTargetHeight: Math.max(2, host.height - 2 * effectiveInset)
    readonly property bool canvasRimVisible: !isZeroChrome && !fullscreenChromeActive
    readonly property real canvasRimOpacity: canvasRimVisible ? 1.0 : 0.0
    readonly property bool organizerHasOpenOverlay: organizerLoader.item !== null && Boolean(organizerLoader.item.hasOpenOverlay)
    readonly property bool canvasHasOpenOverlay: sidebarHasOpenOverlay || zeroChromeBarOpen || organizerHasOpenOverlay
    readonly property int canvasAnimDuration: lastSidebarTransition === 6
        ? Motion.fullscreenMs
        : ((lastSidebarTransition === 1 || lastSidebarTransition === 8) ? Motion.sidebarCollapse : Motion.sidebarExpand)
    // RAV-53 item 3: docked hide/show (1, 2) run on slideCurve, a strong ease-out with no tail.
    readonly property var canvasAnimCurve: lastSidebarTransition === 6
        ? Motion.emilEaseOut
        : ((lastSidebarTransition === 1 || lastSidebarTransition === 2)
            ? Motion.slideCurve
            : (lastSidebarTransition === 8 ? Motion.easeInOutCurve : Motion.easeOutCurve))
    readonly property real liveCanvasX: host.webCanvas ? host.webCanvas.x : host.canvasTargetX
    readonly property real liveCanvasRight: host.webCanvas
        ? (host.webCanvas.x + host.webCanvas.width)
        : (host.canvasTargetX + host.canvasTargetWidth)

    readonly property Item sidebarItem: sidebarLoader.item
    readonly property bool sidebarUrlBarFocused: sidebarItem ? Boolean(sidebarItem.urlBarFocused) : false
    readonly property bool sidebarResizing: sidebarItem ? Boolean(sidebarItem.resizing) : false
    readonly property bool sidebarDragActive: sidebarItem ? Boolean(sidebarItem.dragActive) : false
    // RAV-53 item 2: a row or tile is held down on the sidebar (the press may still become a drag).
    // The hover sidebar is not dismissed under it.
    readonly property bool sidebarPointerHeld: sidebarItem ? Boolean(sidebarItem.pointerHeld) : false
    // A dismissal asked for while a press was held runs when it is released (unless it became a drag).
    property bool _peekDismissAfterPress: false

    onSidebarPointerHeldChanged: {
        if (host.sidebarPointerHeld || !host._peekDismissAfterPress)
            return
        host._peekDismissAfterPress = false
        if (!host.sidebarDragActive)
            Qt.callLater(host.dismissSidebarPeek)
    }
    onSidebarDragActiveChanged: {
        if (host.sidebarDragActive) {
            host._peekDismissAfterPress = false
            return
        }
        // A drag from the hover sidebar ended: leave it if the pointer is no longer over it.
        Qt.callLater(host.scheduleSidebarPeekDismiss)
    }
    readonly property bool sidebarSiteControlsOpen: sidebarItem && sidebarItem.siteControlsOpen !== undefined
        ? Boolean(sidebarItem.siteControlsOpen)
        : false
    readonly property bool sidebarHasOpenOverlay: sidebarItem ? Boolean(sidebarItem.hasOpenOverlay) : false
    readonly property bool sidebarInteractiveOverlay: sidebarItem ? Boolean(sidebarItem.hasInteractiveOverlay) : false
    readonly property bool sidebarHasRenameTarget: sidebarItem ? Boolean(sidebarItem.hasRenameTarget) : false
    readonly property bool sidebarSwipeTintActive: sidebarItem ? Boolean(sidebarItem.swipeTintActive) : false
    readonly property color sidebarSwipeTintColor: sidebarItem ? sidebarItem.swipeTintColor : Theme.accent
    readonly property bool zeroChromeBarOpen: zeroChromeCommandBar.open

    anchors.fill: parent

    Component.onCompleted: {
        fullscreenChromeActive = isAnyFullscreen
        htmlFullscreenChromeActive = isHtmlFullscreen
        if (tabManager)
            _lastActiveWorkspaceId = String(tabManager.activeWorkspaceId || "")
    }

    function pickDefaultOrganizerWorkspace(preferredId) {
        if (!host.tabManager)
            return ""
        var activeId = String(host.tabManager.activeWorkspaceId || "")
        if (preferredId && preferredId.length > 0 && preferredId !== activeId
            && !host.tabManager.isAutomationWorkspace(preferredId)
            && host.tabManager.workspaceNameForId(preferredId).length > 0) {
            return preferredId
        }
        var activeIdx = host.tabManager.activeWorkspaceIndex
        var count = host.tabManager.workspaceCount
        if (count < 2)
            return ""
        var ordered = []
        if (host.tabManager.activeTabId >= 0) {
            var dests = host.tabManager.moveDestinationsFor("tab", String(host.tabManager.activeTabId))
            for (var i = 0; i < dests.length; ++i) {
                var wid = String(dests[i].workspaceId || "")
                if (wid.length > 0 && wid !== activeId && !host.tabManager.isAutomationWorkspace(wid))
                    ordered.push(wid)
            }
        }
        if (ordered.length === 0)
            return ""
        var wrapIdx = (activeIdx >= 0 && activeIdx < ordered.length) ? activeIdx : 0
        return ordered[wrapIdx] || ordered[0]
    }

    function openOrganizer() {
        if (host.isZeroChrome || host.isAnyFullscreen || host.sidebarCollapsed)
            return false
        var avail = host.width - host.effectiveSidebarWidth - Theme.organizerWidth - host.effectiveInset
        if (avail < Theme.organizerMinCanvasWidth) {
            if (host.targetWindow && host.targetWindow.showActionToast)
                host.targetWindow.showActionToast(qsTr("Make the window wider to organize Spaces side by side."), false)
            return false
        }
        host.organizerWorkspaceId = host.pickDefaultOrganizerWorkspace(host.organizerWorkspaceId)
        if (host.organizerOpen && !host.organizerAnimating)
            return true
        host._transitionGuard = true
        if (Motion.scale === 0.0) {
            host.lastSidebarTransition = 0
            host.canvasAnimating = false
            host.organizerAnimating = false
            host.organizerOpen = true
            host._transitionGuard = false
            return true
        }
        host.lastSidebarTransition = 7
        host.canvasAnimating = true
        host.organizerAnimating = true
        host.organizerOpen = true
        host._transitionGuard = false
        Qt.callLater(host.settleAnimationsIfIdle)
        return true
    }

    function closeOrganizer(instant) {
        if (!host.organizerOpen && !host.organizerAnimating)
            return
        if (organizerLoader.item && organizerLoader.item.closePopovers)
            organizerLoader.item.closePopovers()
        if (instant || Motion.scale === 0.0) {
            host._transitionGuard = true
            host.lastSidebarTransition = 0
            host.canvasAnimating = false
            host.organizerAnimating = false
            host.organizerOpen = false
            host._transitionGuard = false
            return
        }
        var finalWidth = Math.max(2, host.width - (host.sidebarCollapsed ? (2 * host.effectiveInset) : (host.effectiveSidebarWidth + host.effectiveInset)))
        var finalHeight = Math.max(2, host.height - 2 * host.effectiveInset)
        var activeView = host.tabManager ? host.tabManager.activeWebView : null
        if (host.webCanvas && host.webCanvas.syncSplitViewportsToCanvasSize)
            host.webCanvas.syncSplitViewportsToCanvasSize(finalWidth, finalHeight)
        else if (activeView)
            activeView.syncViewportToSize(finalWidth, finalHeight)

        host._transitionGuard = true
        host.lastSidebarTransition = 8
        host.canvasAnimating = true
        host.organizerAnimating = true
        host.organizerOpen = false
        host._transitionGuard = false
        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function toggleOrganizer() {
        if (host.organizerOpen)
            host.closeOrganizer(false)
        else
            host.openOrganizer()
    }

    function closeOrganizerPopovers() {
        if (organizerLoader.item && organizerLoader.item.closePopovers)
            organizerLoader.item.closePopovers()
    }

    onSidebarCollapsedChanged: {
        if (sidebarCollapsed && (organizerOpen || organizerAnimating))
            closeOrganizer(true)
    }

    onWidthChanged: {
        if (organizerOpen && !isZeroChrome && !sidebarCollapsed) {
            var avail = host.width - host.effectiveSidebarWidth - Theme.organizerWidth - host.effectiveInset
            if (avail < Theme.organizerMinCanvasWidth)
                closeOrganizer(false)
        }
    }

    Connections {
        target: host.tabManager
        function onActiveWorkspaceChanged() {
            var nextWs = host.tabManager ? String(host.tabManager.activeWorkspaceId || "") : ""
            var prevWs = host._lastActiveWorkspaceId
            host._lastActiveWorkspaceId = nextWs
            if (host.organizerOpen && nextWs.length > 0 && nextWs === host.organizerWorkspaceId) {
                if (prevWs.length > 0 && prevWs !== nextWs
                    && !host.tabManager.isAutomationWorkspace(prevWs)
                    && host.tabManager.workspaceNameForId(prevWs).length > 0) {
                    host.organizerWorkspaceId = prevWs
                } else {
                    host.organizerWorkspaceId = host.pickDefaultOrganizerWorkspace("")
                }
            }
        }
        function onWorkspacesChanged() {
            if (!host.tabManager)
                return
            if (host._pendingNewSpaceForOrganizer) {
                // Find the newly added workspace id and target it in the organizer.
                var prevSet = host._knownWorkspaceIdsBeforeCreate || []
                var dests = host.tabManager.activeTabId >= 0
                    ? host.tabManager.moveDestinationsFor("tab", String(host.tabManager.activeTabId))
                    : []
                for (var i = 0; i < dests.length; ++i) {
                    var wid = String(dests[i].workspaceId || "")
                    if (wid.length > 0 && prevSet.indexOf(wid) < 0) {
                        host._pendingNewSpaceForOrganizer = false
                        host.organizerWorkspaceId = wid
                        break
                    }
                }
            }
            if (host.organizerOpen && host.organizerWorkspaceId.length > 0
                && host.tabManager.workspaceNameForId(host.organizerWorkspaceId).length === 0) {
                var fallback = host.pickDefaultOrganizerWorkspace("")
                host.organizerWorkspaceId = fallback
                if (fallback.length === 0)
                    host.closeOrganizer(false)
            }
        }
    }

    Timer {
        id: fullscreenSettleTimer
        interval: Math.max(40, Motion.fullscreenMs + 60)
        repeat: false
        onTriggered: {
            if (!host.externalCanvasAnimating) {
                host.fullscreenAnimating = false
                host.canvasAnimating = false
                host.dockedAnimating = false
            }
        }
    }

    function syncFullscreenChromeState() {
        var nextAnyFs = host.isAnyFullscreen
        var nextHtmlFs = host.isHtmlFullscreen
        if (host.isZeroChrome || Motion.scale === 0.0) {
            fullscreenSettleTimer.stop()
            host._transitionGuard = true
            host.fullscreenAnimating = false
            host.fullscreenChromeActive = nextAnyFs
            host.htmlFullscreenChromeActive = nextHtmlFs
            if (nextHtmlFs || nextAnyFs) {
                host.organizerOpen = false
                host.organizerAnimating = false
            }
            if (nextHtmlFs) {
                host.sidebarPeeking = false
                host.peekSurfaceVisible = false
                host.canvasAnimating = false
                host.dockedAnimating = false
                host.peekAnimating = false
                host.pinFromPeekAnimating = false
                zeroChromeCommandBar.open = false
            }
            host._transitionGuard = false
            return
        }

        if (host.fullscreenChromeActive === nextAnyFs && host.htmlFullscreenChromeActive === nextHtmlFs)
            return

        if (nextHtmlFs) {
            sidebarPeekOpenTimer.stop()
            sidebarPeekCloseTimer.stop()
            host._hotZoneArmedForOuterSlam = false
            zeroChromeCommandBar.open = false
            if (host.sidebarItem && host.sidebarItem.closeTransientPopovers)
                host.sidebarItem.closeTransientPopovers()
        }

        host._transitionGuard = true
        host.lastSidebarTransition = 6
        host.sidebarPeeking = false
        host.peekSurfaceVisible = false
        host.peekAnimating = false
        host.pinFromPeekAnimating = false
        host.fullscreenAnimating = true
        host.canvasAnimating = true
        host.organizerOpen = false
        host.organizerAnimating = false
        host.dockedAnimating = !host.sidebarCollapsed || host.dockedAnimating
        host.fullscreenChromeActive = nextAnyFs
        host.htmlFullscreenChromeActive = nextHtmlFs
        host._transitionGuard = false
        fullscreenSettleTimer.restart()
        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function settleAnimationsIfIdle() {
        if (host._transitionGuard)
            return
        var sidebarAnimsRunning = sidebarXAnim.running || sidebarYAnim.running
            || sidebarHAnim.running || peekCardFadeAnim.running || peekShadowFadeAnim.running
            || (sidebarContainer.fadeOnlyPeek && sidebarOpacityAnim.running)
        var anyCanvasRunning = host.externalCanvasAnimating
        if (!sidebarAnimsRunning && !anyCanvasRunning) {
            var hidePeek = !host.sidebarPeeking && (!host.pinFromPeekAnimating || sidebarPeekCard.opacity <= 0.01)
            fullscreenSettleTimer.stop()
            host.dockedAnimating = false
            host.fullscreenAnimating = false
            host.peekAnimating = false
            host.pinFromPeekAnimating = false
            host.organizerAnimating = false
            host.canvasAnimating = false
            if (hidePeek)
                host.peekSurfaceVisible = false
        } else if (!sidebarAnimsRunning && !host.canvasAnimating) {
            var hidePeekOnly = !host.sidebarPeeking && (!host.pinFromPeekAnimating || sidebarPeekCard.opacity <= 0.01)
            host.peekAnimating = false
            host.pinFromPeekAnimating = false
            if (hidePeekOnly)
                host.peekSurfaceVisible = false
        }
    }

    function notifyCanvasAnimationSettled() {
        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function setSidebarCollapsedTransient(nextCollapsed) {
        if (host.isZeroChrome)
            return
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        fullscreenSettleTimer.stop()
        host._hotZoneArmedForOuterSlam = false
        host._transitionGuard = true
        host.lastSidebarTransition = 0
        host.canvasAnimating = false
        host.dockedAnimating = false
        host.fullscreenAnimating = false
        host.peekAnimating = false
        host.pinFromPeekAnimating = false
        host.sidebarPeeking = false
        host.peekSurfaceVisible = false
        host.sidebarCollapsed = nextCollapsed
        host._transitionGuard = false
    }

    function setSidebarCollapsedForFullscreen(nextCollapsed) {
        if (host.isZeroChrome)
            return
        if (Motion.scale === 0.0) {
            setSidebarCollapsedTransient(nextCollapsed)
            return
        }
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        host._hotZoneArmedForOuterSlam = false
        host._transitionGuard = true
        host.lastSidebarTransition = 6
        host.sidebarPeeking = false
        host.peekSurfaceVisible = false
        host.peekAnimating = false
        host.pinFromPeekAnimating = false
        host.fullscreenAnimating = true
        host.canvasAnimating = true
        host.dockedAnimating = true
        host.sidebarCollapsed = nextCollapsed
        host._transitionGuard = false
        fullscreenSettleTimer.restart()
        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function setSidebarCollapsedAnimated(nextCollapsed) {
        if (host.isZeroChrome || host.isHtmlFullscreen)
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

        if (nextCollapsed) {
            // Canvas growing (§1.6): resize Ladybird viewport(s) ONCE at animation start to final size.
            var finalWidth = Math.max(2, host.width - 2 * host.effectiveInset)
            var finalHeight = Math.max(2, host.height - 2 * host.effectiveInset)
            if (host.webCanvas && host.webCanvas.syncSplitViewportsToCanvasSize)
                host.webCanvas.syncSplitViewportsToCanvasSize(finalWidth, finalHeight)
            else if (activeView)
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
            // Pinning from Peek -> Docked (260 ms, easeOut): keep sidebar stationary in place while
            // gliding the tiny 6 px inset delta (6, 6) -> (0, 0) and cross-fading the frosted peek
            // card & shadow smoothly into the docked glass as webCanvas glides out from behind it.
            // Keep dockedAnimating = false (no docked clip, no opacity dip) and flip
            // sidebarCollapsed = false BEFORE sidebarPeeking = false so sidebarContainer.x and
            // opacity NEVER observe the transient (collapsed=true, peeking=false) state.
            host.lastSidebarTransition = 5
            host.peekAnimating = false
            host.dockedAnimating = false
            host.canvasAnimating = true
            host.pinFromPeekAnimating = true
            host.sidebarCollapsed = false
            host.sidebarPeeking = false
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
        if (host.isHtmlFullscreen)
            return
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
        if (Motion.scale === 0.0 && Motion.fadesAllowed) {
            // RAV-53 item 3, Reduced: no slide; the card fades in over 120 ms where it lands.
            host.dockedAnimating = false
            host.pinFromPeekAnimating = false
            host.peekAnimating = false
            host.peekSurfaceVisible = true
            host.lastSidebarTransition = 3
            host.peekAnimating = true
            host.sidebarPeeking = true
        } else if (Motion.scale === 0.0) {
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

        if (host.peekAnimating)
            Qt.callLater(host.settleAnimationsIfIdle)

        if (focusUrl && host.sidebarItem)
            host.sidebarItem.focusUrlBar()
    }

    function dismissSidebarPeek() {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        // Never under a held press or a drag from the card: hiding it would take the pointer grab
        // from the row and cancel the drag. A held press gets the dismissal on its release.
        if (host.sidebarPeeking && (host.sidebarDragActive || host.sidebarPointerHeld)) {
            host._peekDismissAfterPress = !host.sidebarDragActive
            return
        }
        if (!host.sidebarPeeking) {
            if (!host.peekAnimating && !host.pinFromPeekAnimating)
                host.peekSurfaceVisible = false
            return
        }
        host._transitionGuard = true
        if (Motion.scale === 0.0 && !Motion.fadesAllowed) {
            host.lastSidebarTransition = 0
            host.peekAnimating = false
            host.sidebarPeeking = false
            host.peekSurfaceVisible = false
            host._transitionGuard = false
            return
        }
        // Full: slips away in 110 ms on hideCurve. Reduced: fades out in place over 120 ms.
        host.lastSidebarTransition = 4
        host.peekAnimating = true
        host.sidebarPeeking = false
        host._transitionGuard = false
        Qt.callLater(host.settleAnimationsIfIdle)
    }

    function isOuterEdgeSlamExit(px, py, wasHotZoneArmed) {
        if (px < 0 || host.width <= 0)
            return false
        var awayFromTopBottom = py >= 6 && py <= (host.height - 6)
        // Fast 125 Hz leftward/rightward flick across outer tiling WM padding (<= 48 px)
        var nearFastSlamX = host.isRightSidebar
            ? (px >= host.width - 48)
            : (px <= 48)
        if (nearFastSlamX && awayFromTopBottom)
            return true
        var nearDirectEdge = wasHotZoneArmed && (host.isRightSidebar
            ? (px >= host.width - 8)
            : (px <= 8))
        return nearDirectEdge
    }

    function handleWindowPointerLeft() {
        var wasHotZoneArmed = host._hotZoneArmedForOuterSlam
        host._hotZoneArmedForOuterSlam = false
        if (host.isZeroChrome || host.isHtmlFullscreen)
            return

        // Behavior A — Slam-to-Edge Open: cursor flicked/crossed out the sidebar-side outer
        // border into tiling WM padding while Ravel stays active.
        if (host.sidebarCollapsed && !host.sidebarPeeking && host.windowActive
            && !sidebarPeekHotZoneMouse.pressed && !sidebarPeekHotZoneMouse.startedSystemResize
            && host.isOuterEdgeSlamExit(host.lastWindowPointerX, host.lastWindowPointerY, wasHotZoneArmed)) {
            sidebarPeekOpenTimer.stop()
            host.openSidebarPeek(false)
            return
        }

        // Behavior B — Hold Open in Outer Gap: keep an already-open floating peek sidebar
        // open while the cursor rests in the tiling WM outer gap and Ravel remains active.
        if (host.sidebarPeeking) {
            if (host.exitedSidebarOuterEdge && host.windowActive)
                sidebarPeekCloseTimer.stop()
            else
                host.scheduleSidebarPeekDismiss()
        }
    }

    function scheduleSidebarPeekDismiss() {
        if (!host.sidebarPeeking || host.sidebarUrlBarFocused || host.sidebarResizing || host.sidebarHasOpenOverlay
            || sidebarPeekHotZoneMouse.containsMouse || sidebarPeekHover.hovered
            || (host.exitedSidebarOuterEdge && host.windowActive)) {
            sidebarPeekCloseTimer.stop()
            return
        }
        sidebarPeekCloseTimer.restart()
    }

    function openNewTabAndFocusUrl() {
        if (!host.tabManager)
            return
        host.tabManager.beginDraft()
        if (RavelConfig.newTabPage === "search-box") {
            if (host.targetWindow && host.targetWindow.openAddressSearchBox)
                host.targetWindow.openAddressSearchBox()
            return
        }
        if (RavelConfig.newTabPage === "website" && host.tabManager.activeTabId >= 0) {
            host.tabManager.focusActiveWebView()
            return
        }
        if (host.webCanvas && host.webCanvas.focusStartPageSearch)
            host.webCanvas.focusStartPageSearch(true)
    }

    function focusUrlBarAndReveal() {
        if (host.tabManager && host.tabManager.activeTabId < 0) {
            if (RavelConfig.newTabPage === "search-box") {
                if (host.targetWindow && host.targetWindow.openAddressSearchBox)
                    host.targetWindow.openAddressSearchBox()
            } else if (host.webCanvas && host.webCanvas.focusStartPageSearch) {
                host.webCanvas.focusStartPageSearch(true)
            }
            return
        }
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

    function clearClickedSidebarRenameTarget() {
        if (host.sidebarItem && host.sidebarItem.clearLastRenameTarget)
            host.sidebarItem.clearLastRenameTarget()
    }

    function openArchiveDrawer() {
        if (host.isZeroChrome)
            return
        if (host.sidebarCollapsed)
            openSidebarPeek(false)
        if (host.sidebarItem && host.sidebarItem.openArchiveDrawer)
            host.sidebarItem.openArchiveDrawer()
    }

    onWindowActiveChanged: {
        if (!windowActive) {
            sidebarPeekOpenTimer.stop()
            host._hotZoneArmedForOuterSlam = false
            if (host.sidebarPeeking) {
                if (host.sidebarUrlBarFocused || host.sidebarResizing || host.sidebarHasOpenOverlay)
                    host.scheduleSidebarPeekDismiss()
                else
                    host.dismissSidebarPeek()
            }
        }
    }

    onIsAnyFullscreenChanged: host.syncFullscreenChromeState()

    onIsHtmlFullscreenChanged: {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        host._hotZoneArmedForOuterSlam = false
        host.syncFullscreenChromeState()
    }

    onIsZeroChromeChanged: {
        sidebarPeekOpenTimer.stop()
        sidebarPeekCloseTimer.stop()
        if (isZeroChrome) {
            if (host.organizerOpen || host.organizerAnimating)
                host.closeOrganizer(true)
            if (host.sidebarItem && host.sidebarItem.closeTransientPopovers)
                host.sidebarItem.closeTransientPopovers()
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

    // Truly passive window-level pointer observer (QObject eventFilter returning false on every
    // event) for Fitts's-law outer-edge peek handling across tiling WM window gaps. Never blocks
    // or short-circuits Qt Quick hover/cursor delivery to RavelWebViewItem beneath ChromeHost.
    WindowPointerTracker {
        id: windowHover
        objectName: "chromeWindowHover"
        targetWindow: host.targetWindow
        enabled: !host.isZeroChrome && !host.isHtmlFullscreen
        onHoveredChanged: {
            if (hovered) {
                host.lastWindowPointerX = pointerX
                host.lastWindowPointerY = pointerY
                var movedInwardPastHotZone = host.isRightSidebar
                    ? (pointerX < host.width - Theme.peekEdgeWidth)
                    : (pointerX > Theme.peekEdgeWidth)
                if (movedInwardPastHotZone)
                    host._hotZoneArmedForOuterSlam = false
                if (host.sidebarPeeking && !sidebarPeekHover.hovered && !sidebarPeekHotZoneMouse.containsMouse
                    && !sidebarPeekCloseTimer.running)
                    host.scheduleSidebarPeekDismiss()
            } else {
                host.handleWindowPointerLeft()
            }
        }
        onPointerMoved: function(px, py) {
            host.lastWindowPointerX = px
            host.lastWindowPointerY = py
            var movedInwardPastHotZone = host.isRightSidebar
                ? (px < host.width - Theme.peekEdgeWidth)
                : (px > Theme.peekEdgeWidth)
            if (movedInwardPastHotZone) {
                host._hotZoneArmedForOuterSlam = false
                if (host.sidebarPeeking && !sidebarPeekHover.hovered && !sidebarPeekHotZoneMouse.containsMouse
                    && !sidebarPeekCloseTimer.running)
                    host.scheduleSidebarPeekDismiss()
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
            if (!host.isZeroChrome && !host.isHtmlFullscreen && host.sidebarCollapsed && !host.sidebarPeeking)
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
                && !sidebarPeekHotZoneMouse.containsMouse && !sidebarPeekHover.hovered
                && !(host.exitedSidebarOuterEdge && host.windowActive)) {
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
        visible: !host.isZeroChrome && !host.isHtmlFullscreen && host.sidebarCollapsed && host.sidebarPeeking
        acceptedButtons: Qt.AllButtons
        onPressed: {
            host.dismissSidebarPeek()
            if (host.tabManager)
                host.tabManager.focusActiveWebView()
        }
    }

    // Docked slide clip host: while docked or animating docked collapse/expand, strictly clips
    // the sidebar to the canvas-excluded sidebar lane so sidebar chrome can NEVER spill over webCanvas.
    // Unclipped full-window while floating in peek or pin-from-peek so FrostedBackdrop + SoftShadow
    // composite cleanly above webCanvas (§1.5, §5.2).
    Item {
        id: sidebarClipHost
        objectName: "sidebarClipHost"
        z: 25
        x: (!sidebarContainer.isFloatingPeek && host.isRightSidebar) ? host.liveCanvasRight : 0
        y: 0
        width: {
            if (sidebarContainer.isFloatingPeek)
                return host.width
            if (host.isRightSidebar)
                return Math.max(0, host.width - host.liveCanvasRight)
            return Math.max(0, host.liveCanvasX)
        }
        height: host.height
        clip: !sidebarContainer.isFloatingPeek && (host.dockedAnimating || host.fullscreenAnimating || host.sidebarCollapsed || host.organizerAnimating)

        // Side-by-side Space Organizer column Loader (z 24, glides out from under main sidebar, zero idle overhead, RAV-47 §4.2–§4.3)
        Loader {
            id: organizerLoader
            objectName: "organizerLoader"
            z: 24
            active: host.organizerOpen || host.organizerAnimating
            visible: active
            asynchronous: false
            source: "SpaceOrganizerColumn.qml"
            x: host.isRightSidebar ? 0 : (host.liveCanvasX - Theme.organizerWidth)
            y: 0
            width: Theme.organizerWidth
            height: host.height

            onLoaded: {
                if (!item)
                    return
                item.objectName = "spaceOrganizerColumn"
            }

            Binding {
                target: organizerLoader.item
                property: "tabManager"
                value: host.tabManager
                when: organizerLoader.item !== null
            }
            Binding {
                target: organizerLoader.item
                property: "sidebarItem"
                value: sidebarLoader.item
                when: organizerLoader.item !== null
            }
            Binding {
                target: organizerLoader.item
                property: "workspaceId"
                value: host.organizerWorkspaceId
                when: organizerLoader.item !== null
            }
            Binding {
                target: organizerLoader.item
                property: "isRightSidebar"
                value: host.isRightSidebar
                when: organizerLoader.item !== null
            }
            Binding {
                target: organizerLoader.item
                property: "open"
                value: host.organizerOpen
                when: organizerLoader.item !== null
            }

            Connections {
                target: organizerLoader.item
                ignoreUnknownSignals: true

                function onCloseRequested() {
                    host.closeOrganizer(false)
                }
                function onWorkspaceSelected(wsId) {
                    host.organizerWorkspaceId = wsId
                }
                function onNewSpaceRequested() {
                    var known = []
                    if (host.tabManager && host.tabManager.activeTabId >= 0) {
                        var ds = host.tabManager.moveDestinationsFor("tab", String(host.tabManager.activeTabId))
                        for (var i = 0; i < ds.length; ++i)
                            known.push(String(ds[i].workspaceId || ""))
                    }
                    host._knownWorkspaceIdsBeforeCreate = known
                    host._pendingNewSpaceForOrganizer = true
                    if (sidebarLoader.item && sidebarLoader.item.openNewSpacePopover)
                        sidebarLoader.item.openNewSpacePopover()
                }
                function onFocusWebViewRequested() {
                    if (host.tabManager)
                        host.tabManager.focusActiveWebView()
                }
                function onWorkspaceMissingDetected() {
                    var nextWs = host.pickDefaultOrganizerWorkspace("")
                    host.organizerWorkspaceId = nextWs
                    if (nextWs.length === 0 && host.organizerOpen)
                        host.closeOrganizer(false)
                }
            }
        }

        // Single Mac-Ardia sidebar container transitioning cleanly between docked mode and
        // floating frosted-glass hover-peek overlay card (§1.5, §5.2).
        Item {
            id: sidebarContainer
            objectName: "sidebarContainer"
            z: 25

            readonly property bool isFloatingPeek: !host.isZeroChrome && host.peekSurfaceVisible
            readonly property bool usePeekGeometry: !host.isZeroChrome && host.sidebarCollapsed && host.peekSurfaceVisible
            readonly property int peekInset: Theme.canvasInset
            // RAV-53 item 3: the hover sidebar springs out (Motion.springReveal, follows Bounce)
            // and slips away in 110 ms on hideCurve; docked hide/show is 160 ms on slideCurve.
            // Under Reduced the hover card only fades (sidebarRevealFade, 120 ms).
            readonly property bool fadeOnlyPeek: Motion.reducedMotion && Motion.fadesAllowed
                && (host.lastSidebarTransition === 3 || host.lastSidebarTransition === 4)
            readonly property int activeAnimDuration: {
                if (fadeOnlyPeek)
                    return Motion.sidebarRevealFade
                if (host.lastSidebarTransition === 1 || host.lastSidebarTransition === 2)
                    return Motion.sidebarDock
                if (host.lastSidebarTransition === 3)
                    return Motion.springReveal
                if (host.lastSidebarTransition === 4)
                    return Motion.sidebarHide
                return Motion.sidebarExpand
            }
            // The hover card is solid as it springs out (mockup 03): its opacity comes up in
            // Motion.fast on emilEaseOut instead of riding the reveal spring. Hide (4) and the
            // Reduced fade keep the shared timing.
            readonly property bool solidReveal: host.lastSidebarTransition === 3 && !fadeOnlyPeek
            readonly property int opacityAnimDuration: solidReveal ? Motion.fast : activeAnimDuration
            readonly property var opacityAnimCurve: solidReveal ? Motion.emilEaseOut : activeAnimCurve
            readonly property var activeAnimCurve: {
                if (fadeOnlyPeek)
                    return Motion.emilEaseOut
                if (host.lastSidebarTransition === 1 || host.lastSidebarTransition === 2)
                    return Motion.slideCurve
                if (host.lastSidebarTransition === 3)
                    return Motion.springRevealCurve
                if (host.lastSidebarTransition === 4)
                    return Motion.hideCurve
                return Motion.easeOutCurve
            }

            width: host.sidebarWidth
            y: usePeekGeometry ? peekInset : 0
            height: usePeekGeometry
                ? Math.max(2, host.height - 2 * peekInset)
                : host.height
            x: {
                // Floating peek & pin-from-peek animate independently above webCanvas.
                if (isFloatingPeek) {
                    if (!host.sidebarCollapsed)
                        return host.isRightSidebar ? (host.width - width) : 0
                    // Reduced: the card fades out where it is instead of sliding away.
                    if (host.sidebarPeeking || (fadeOnlyPeek && host.peekAnimating))
                        return host.isRightSidebar ? (host.width - width - peekInset) : peekInset
                    return host.isRightSidebar ? (host.width + 12) : (-width - 12)
                }
                // Docked steady state and docked collapse/expand stay locked 1:1 to webCanvas's
                // live animated edge (zero desync, zero overlap over the page).
                // Main sidebar stays stationary while the organizer lane opens/closes (RAV-47 §4.3).
                if (host.isRightSidebar)
                    return host.liveOrganizerLane
                return host.liveCanvasX - width - host.liveOrganizerLane
            }
            opacity: {
                if (host.fullscreenAnimating)
                    return host.htmlFullscreenChromeActive ? 0.65 : 1.0
                if (!host.sidebarCollapsed || host.sidebarPeeking)
                    return 1.0
                return host.peekSurfaceVisible ? 0.0 : 0.6
            }
            visible: !host.isZeroChrome && (!host.htmlFullscreenChromeActive || host.fullscreenAnimating)
                && (!host.sidebarCollapsed || host.sidebarPeeking || host.dockedAnimating || host.fullscreenAnimating || host.peekAnimating || sidebarXAnim.running)

            Behavior on x {
                enabled: (host.peekAnimating || host.pinFromPeekAnimating) && !host.sidebarResizing && !host.isZeroChrome && Motion.scale > 0
                NumberAnimation {
                    id: sidebarXAnim
                    objectName: "sidebarXAnim"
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
                enabled: (host.dockedAnimating || host.peekAnimating) && !host.isZeroChrome
                    && (Motion.scale > 0 || sidebarContainer.fadeOnlyPeek)
                OpacityAnimator {
                    id: sidebarOpacityAnim
                    objectName: "sidebarOpacityAnim"
                    duration: sidebarContainer.opacityAnimDuration
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: sidebarContainer.opacityAnimCurve
                    onRunningChanged: {
                        if (!running && sidebarContainer.fadeOnlyPeek)
                            Qt.callLater(host.settleAnimationsIfIdle)
                    }
                }
            }

            // Silky analytic Gaussian drop shadow for floating peek card (§1.5, 0 12 32 black α0.45 feel, zero FBO).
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

                SoftShadow {
                    objectName: "sidebarPeekSoftShadow"
                    anchors.fill: parent
                    radius: Theme.radiusControl
                    blurSigma: 14.0
                    spread: 32.0
                    offsetY: 10.0
                    shadowColor: Qt.rgba(0, 0, 0, Theme.dark ? 0.50 : 0.28)
                    active: sidebarContainer.isFloatingPeek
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
                    if (hovered) {
                        host.lastWindowPointerX = sidebarClipHost.x + sidebarContainer.x + point.position.x
                        host.lastWindowPointerY = sidebarClipHost.y + sidebarContainer.y + point.position.y
                        sidebarPeekCloseTimer.stop()
                    } else {
                        host.scheduleSidebarPeekDismiss()
                    }
                }
                onPointChanged: {
                    if (hovered) {
                        host.lastWindowPointerX = sidebarClipHost.x + sidebarContainer.x + point.position.x
                        host.lastWindowPointerY = sidebarClipHost.y + sidebarContainer.y + point.position.y
                    }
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
                    property: "mediaController"
                    value: host.mediaController
                    when: sidebarLoader.item !== null && sidebarLoader.item.mediaController !== undefined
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
                Binding {
                    target: sidebarLoader.item
                    property: "canvasItem"
                    value: host.webCanvas
                    when: sidebarLoader.item !== null && sidebarLoader.item.canvasItem !== undefined
                }
                Binding {
                    target: sidebarLoader.item
                    property: "pointerTracker"
                    value: windowHover
                    when: sidebarLoader.item !== null && sidebarLoader.item.pointerTracker !== undefined
                }
                Binding {
                    target: sidebarLoader.item
                    property: "externalOverlayOpen"
                    value: host.externalOverlayOpen
                    when: sidebarLoader.item !== null && sidebarLoader.item.externalOverlayOpen !== undefined
                }
                Binding {
                    target: sidebarLoader.item
                    property: "canvasMenuOpen"
                    value: host.webCanvas ? Boolean(host.webCanvas.webContextMenuOpen || host.webCanvas.autofillPopupOpen) : false
                    when: sidebarLoader.item !== null && sidebarLoader.item.canvasMenuOpen !== undefined
                }
                Binding {
                    target: sidebarLoader.item
                    property: "windowActive"
                    value: host.windowActive
                    when: sidebarLoader.item !== null && sidebarLoader.item.windowActive !== undefined
                }
                Binding {
                    target: sidebarLoader.item
                    property: "organizerColumn"
                    value: organizerLoader.item
                    when: sidebarLoader.item !== null && sidebarLoader.item.organizerColumn !== undefined
                }
                Binding {
                    target: sidebarLoader.item
                    property: "organizerOpen"
                    value: host.organizerOpen
                    when: sidebarLoader.item !== null && sidebarLoader.item.organizerOpen !== undefined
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
                    function onStartPageFocusRequested() {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.webCanvas && host.webCanvas.focusStartPageSearch)
                            host.webCanvas.focusStartPageSearch(true)
                    }
                    function onFocusUrlBarRequested() {
                        host.focusUrlBarAndReveal()
                    }
                    function onFocusWebViewRequested() {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.tabManager)
                            host.tabManager.focusActiveWebView()
                    }
                    function onSettingsRequested(section) {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.targetWindow) {
                            if (section && section.length > 0 && host.targetWindow.openSettings)
                                host.targetWindow.openSettings(section)
                            else if (host.targetWindow.toggleSettings)
                                host.targetWindow.toggleSettings("")
                        }
                    }
                    function onMoveSettingsToPeekRequested(tabId) {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.targetWindow && host.targetWindow.moveSettingsToPeek)
                            host.targetWindow.moveSettingsToPeek(tabId)
                    }
                    function onCommandPaletteRequested() {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.targetWindow && host.targetWindow.openCommandPalette)
                            host.targetWindow.openCommandPalette()
                    }
                    function onMiniRavelRequested() {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.targetWindow && host.targetWindow.openPeekWindow)
                            host.targetWindow.openPeekWindow("", true)
                    }
                    function onHistoryRequested() {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.targetWindow && host.targetWindow.openHistoryPopover)
                            host.targetWindow.openHistoryPopover()
                    }
                    function onAutofillRequested() {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.webCanvas && host.webCanvas.triggerManualAutofill)
                            host.webCanvas.triggerManualAutofill()
                    }
                    function onSendToRequested(actionId) {
                        if (host.sidebarPeeking)
                            host.dismissSidebarPeek()
                        if (host.webCanvas && host.webCanvas.runPageContextAction)
                            host.webCanvas.runPageContextAction(actionId)
                    }
                    function onBoostCreatedToastRequested(domain) {
                        if (host.targetWindow && host.targetWindow.showBoostCreatedToast)
                            host.targetWindow.showBoostCreatedToast(domain)
                    }
                    function onToastRequested(message, isInfo) {
                        if (host.targetWindow && host.targetWindow.showActionToast)
                            host.targetWindow.showActionToast(message, Boolean(isInfo))
                    }
                    function onToggleOrganizerRequested() {
                        host.toggleOrganizer()
                    }
                }
            }
        }
    }

    // Collapsed sidebar edge hot-zone (18 px forgiving strip along sidebar-side window edge, §1.5)
    // plus a whisper-quiet 3x44 px gutter handle pill tucked inside the 6 px sidebar-side window
    // gutter so the window edge stays visually anchored even with tiling WM outer gaps.
    Item {
        id: sidebarPeekHotZone
        objectName: "sidebarPeekHotZone"
        visible: !host.isZeroChrome && !host.isHtmlFullscreen && host.sidebarCollapsed
        x: host.isRightSidebar ? (host.width - width) : 0
        y: 0
        width: Theme.sidebarPeekHotZoneWidth
        height: host.height
        z: host.sidebarPeeking ? 22 : 32

        // Guard against stale QCursor::pos() synthetic HoverEnter when the hot-zone becomes visible
        // while WindowPointerTracker already knows the pointer is away from the edge (RAV-47 I-4).
        readonly property bool pointerInsideHotZone: !windowHover.hovered
            || (host.isRightSidebar
                ? (windowHover.pointerX >= host.width - Theme.sidebarPeekHotZoneWidth)
                : (windowHover.pointerX <= Theme.sidebarPeekHotZoneWidth))

        Rectangle {
            id: collapsedEdgePill
            objectName: "collapsedEdgePill"
            readonly property bool pillHovered: sidebarPeekHotZoneMouse.containsMouse && sidebarPeekHotZone.pointerInsideHotZone
            visible: !host.isZeroChrome && !host.isHtmlFullscreen && host.sidebarCollapsed
                && !host.sidebarPeeking && !host.peekSurfaceVisible && !host.dockedAnimating
            width: pillHovered ? 4 : 3
            height: pillHovered ? 56 : 44
            radius: 2
            x: host.isRightSidebar
                ? (parent.width - 3.0 - width * 0.5)
                : (3.0 - width * 0.5)
            anchors.verticalCenter: parent.verticalCenter
            color: pillHovered ? Theme.inkA(0.55) : Theme.inkA(0.22)

            Behavior on width {
                NumberAnimation {
                    duration: collapsedEdgePill.pillHovered ? Motion.hoverIn : Motion.hoverOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
            Behavior on height {
                NumberAnimation {
                    duration: collapsedEdgePill.pillHovered ? Motion.hoverIn : Motion.hoverOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
            Behavior on color {
                ColorAnimation {
                    duration: collapsedEdgePill.pillHovered ? Motion.hoverIn : Motion.hoverOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        MouseArea {
            id: sidebarPeekHotZoneMouse
            objectName: "sidebarPeekHotZoneMouse"
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton
            property real hoverX: -1
            property real pressX: 0
            property real pressY: 0
            property bool startedSystemResize: false

            function isOnOuterResizeStrip(px) {
                if (px < 0)
                    return false
                return host.isRightSidebar
                    ? (px >= width - Theme.windowResizeEdge)
                    : (px <= Theme.windowResizeEdge)
            }

            cursorShape: (host.floatingResizeEnabled && isOnOuterResizeStrip(hoverX))
                ? Qt.SizeHorCursor
                : Qt.PointingHandCursor

            onContainsMouseChanged: {
                if (containsMouse && sidebarPeekHotZone.pointerInsideHotZone) {
                    host._hotZoneArmedForOuterSlam = true
                    if (mouseX >= 0) {
                        host.lastWindowPointerX = sidebarPeekHotZone.x + mouseX
                        host.lastWindowPointerY = sidebarPeekHotZone.y + mouseY
                    }
                    sidebarPeekCloseTimer.stop()
                    if (!host.sidebarPeeking && !pressed)
                        sidebarPeekOpenTimer.restart()
                } else {
                    hoverX = -1
                    sidebarPeekOpenTimer.stop()
                    if (host.sidebarPeeking)
                        host.scheduleSidebarPeekDismiss()
                }
            }

            onPressed: function(mouse) {
                hoverX = mouse.x
                pressX = mouse.x
                pressY = mouse.y
                startedSystemResize = false
                sidebarPeekOpenTimer.stop()
            }

            onPositionChanged: function(mouse) {
                hoverX = mouse.x
                host._hotZoneArmedForOuterSlam = true
                host.lastWindowPointerX = sidebarPeekHotZone.x + mouse.x
                host.lastWindowPointerY = sidebarPeekHotZone.y + mouse.y
                if (!pressed || startedSystemResize || !host.floatingResizeEnabled || !host.targetWindow)
                    return
                var dx = Math.abs(mouse.x - pressX)
                var dy = Math.abs(mouse.y - pressY)
                if (isOnOuterResizeStrip(pressX) && (dx >= 4 || dy >= 4)) {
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

    Connections {
        target: host.webCanvas
        ignoreUnknownSignals: true
        function onSearchBoxRequested() {
            if (host.targetWindow && host.targetWindow.openAddressSearchBox)
                host.targetWindow.openAddressSearchBox()
        }
    }

    Connections {
        target: host.tabManager
        ignoreUnknownSignals: true
        function onDraftFocusRequested() {
            if (RavelConfig.newTabPage === "search-box") {
                if (host.targetWindow && host.targetWindow.openAddressSearchBox)
                    host.targetWindow.openAddressSearchBox()
            } else if (host.webCanvas && host.webCanvas.focusStartPageSearch) {
                host.webCanvas.focusStartPageSearch(true)
            }
        }
        function onStartPageStateChanged() {
            if (!host.tabManager)
                return
            var st = String(host.tabManager.startPageState || "none")
            if (st === "resting") {
                if (!host.tabManager.quietResting
                        && RavelConfig.newTabPage === "search-box"
                        && !host._searchBoxAutoOpenedForResting) {
                    host._searchBoxAutoOpenedForResting = true
                    Qt.callLater(function() {
                        if (host && host.tabManager
                                && host.tabManager.startPageState === "resting"
                                && !host.tabManager.quietResting
                                && RavelConfig.newTabPage === "search-box"
                                && host.targetWindow && host.targetWindow.openAddressSearchBox) {
                            host.targetWindow.openAddressSearchBox()
                        }
                    })
                }
            } else {
                host._searchBoxAutoOpenedForResting = false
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
        id: topResizeEdge
        objectName: "topResizeEdge"
        visible: host.floatingResizeEnabled
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.windowResizeCorner
        anchors.rightMargin: Theme.windowResizeCorner
        height: Theme.windowResizeEdge
        cursorShape: Qt.SizeVerCursor
        z: 30
        // RAV-264: above the pages of a split the frame is mostly their handle; the outermost pixels
        // still resize the window.
        containmentMask: QtObject {
            function contains(point: point): bool {
                const inside = point.x >= 0 && point.x <= topResizeEdge.width && point.y >= 0 && point.y <= topResizeEdge.height
                const canvas = host.webCanvas
                if (!inside || !canvas || !canvas.pageHandlesShown)
                    return inside
                const x = topResizeEdge.x + point.x
                return point.y < Theme.splitHandleResizeEdge || x < canvas.x || x > canvas.x + canvas.width
            }
        }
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
