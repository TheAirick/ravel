import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Frameless floating Picture-in-Picture window on Wayland (RAV-30).
// Always runs as a native floating xdg_toplevel so compositor-native startSystemMove() and
// startSystemResize() handle 100% of dragging and resizing with zero rubber-banding and
// effortless multi-monitor dragging. On Hyprland, optional HyprlandPipPlacement IPC adds
// cross-workspace pinning and exact global (x, y, w, h) memory across monitors and restarts
// (clean zero-overhead no-op on GNOME/KDE/Sway/offscreen or RAVEL_DISABLE_HYPRLAND_PIP_IPC=1).
// Hosts the live RavelWebViewItem cleanly (zero cross-context GL sharing hazards because
// each QQuickWindow imports the Linux dma-buf into its own EGL/GL context), uses a passive
// C++ WindowPointerTracker eventFilter so hovering anywhere over the live video reliably
// reveals translucent frosted glass controls (never blocked by RavelWebViewItem!), and
// faithfully remembers exact position & resized size (up to 1600x900 / 75% screen) across reopens.
Window {
    id: pipWin
    objectName: "pipWindow"

    property var mediaController: null
    property var geometryStore: null
    property var mainWindow: null
    property bool mainWindowClosing: false

    readonly property Item videoHost: pipVideoHost
    readonly property real effectiveCornerRadius: RavelConfig.tilingDesktop ? 0 : 12
    readonly property bool hyprlandPlacementActive: hyprlandPlacement.hyprlandActive
    readonly property bool isPlaying: mediaController !== null && mediaController.pipIsPlaying
    readonly property bool isMuted: mediaController !== null && mediaController.pipIsMuted
    readonly property bool isLiveStream: mediaController !== null && mediaController.pipIsLiveStream
    readonly property bool canSeek: mediaController !== null && mediaController.pipCanSeek
    readonly property real durationSec: mediaController !== null ? Math.max(0, Number(mediaController.pipDurationSec)) : 0
    readonly property real positionSec: mediaController !== null ? Math.max(0, Number(mediaController.pipPositionSec)) : 0
    readonly property string resumeState: mediaController !== null ? String(mediaController.pipResumeState) : ""
    readonly property bool resumeNotice: resumeState === "tap-to-resume" || resumeState === "waking"
    readonly property bool autoPipEnabled: mediaController !== null && mediaController.autoPipEnabled
    readonly property bool controlsVisible: !pipTransitionExiting && (pipHovered || scrubDragging
    // #if RAVEL_BUILD_TESTS
        || forceControlsVisibleForTesting
    // #endif
        )

    property bool pipHovered: false
    property bool scrubDragging: false
    property real scrubDragFraction: 0.0
    // #if RAVEL_BUILD_TESTS
    property bool forceControlsVisibleForTesting: false
    // #endif
    property bool pipTransitionExiting: false
    property int transitionPipTabId: -1
    property real cardOpacity: 1.0
    property real cardScale: 1.0
    property bool _waitingForEnterFrame: false
    property bool _enterFrameReady: false
    property Item _fittedFrameView: null
    property int _fittedFramePixelW: -1
    property int _fittedFramePixelH: -1
    property var _activePipSessionGen: 0
    readonly property bool pipSurfaceTransitioning: _waitingForEnterFrame
        || enterTransitionAnim.running
        || pipTransitionExiting
        || exitTransitionAnim.running
        || cardOpacity < 0.995
    readonly property bool _waitingForPlacement: hyprlandPlacement.hyprlandActive
        && (!externallyDocked || externalRect.width > 0)
        && (!hyprlandPlacement.placementApplied
            || (hyprlandPlacement.placedRect.width > 0
                && (Math.abs(pipWin.width - hyprlandPlacement.placedRect.width) > 2
                    || Math.abs(pipWin.height - hyprlandPlacement.placedRect.height) > 2)))
    property string _pendingExitAction: ""
    property Item _hostedWebView: null
    // Keep the shown window's policy through the exit fade. The controller
    // resets immediately, while this surface can still receive resize events.
    property bool externallyDocked: false
    property bool noFocus: false
    property rect externalRect: Qt.rect(0, 0, 0, 0)
    property bool _geometryInitialized: false
    property bool _userInteracted: false

    readonly property real effectivePositionSec: scrubDragging && durationSec > 0
        ? (scrubDragFraction * durationSec)
        : positionSec
    readonly property real progressFraction: {
        if (scrubDragging)
            return Math.max(0, Math.min(1, scrubDragFraction))
        if (isLiveStream)
            return 1.0
        if (durationSec <= 0.01)
            return 0.0
        return Math.max(0, Math.min(1, positionSec / durationSec))
    }

    title: qsTr("Picture-in-Picture \u2014 Ravel")
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
           | ((noFocus || externallyDocked) ? Qt.WindowDoesNotAcceptFocus : 0)
    transientParent: externallyDocked ? null : pipWin.mainWindow
    color: "transparent"
    visible: false

    minimumWidth: 280
    minimumHeight: 158
    maximumWidth: externallyDocked ? 7680 : hyprlandPlacement.maxWidth
    maximumHeight: externallyDocked ? 4320 : hyprlandPlacement.maxHeight
    width: 420
    height: 236

    RavelToolTipHost {}

    function formatTime(sec) {
        if (!isFinite(sec) || sec < 0)
            sec = 0
        var total = Math.floor(sec + 0.0001)
        var hrs = Math.floor(total / 3600)
        var mins = Math.floor((total % 3600) / 60)
        var secs = total % 60
        var pad2 = function(n) { return n < 10 ? ("0" + n) : String(n) }
        if (hrs > 0)
            return hrs + ":" + pad2(mins) + ":" + pad2(secs)
        return mins + ":" + pad2(secs)
    }

    function applyInitialGeometry() {
        if (externallyDocked) {
            if (externalRect.width > 0) {
                pipWin.width = externalRect.width
                pipWin.height = externalRect.height
                if (!hyprlandPlacement.waylandPlatform) {
                    pipWin.x = externalRect.x
                    pipWin.y = externalRect.y
                }
            }
            return
        }
        if (mainWindow && mainWindow.screen && pipWin.screen !== mainWindow.screen)
            pipWin.screen = mainWindow.screen
        var rawW = geometryStore ? geometryStore.width : 420
        var rawH = geometryStore ? geometryStore.height : 236
        var targetW = Math.max(minimumWidth, Math.min(maximumWidth, rawW))
        var targetH = Math.max(minimumHeight, Math.min(maximumHeight, rawH))

        pipWin.width = targetW
        pipWin.height = targetH

        if (hyprlandPlacement.waylandPlatform)
            return

        if (geometryStore
                && geometryStore.userPositioned
                && geometryStore.positionSpace === "window-coords"
                && (geometryStore.x !== 0 || geometryStore.y !== 0)) {
            pipWin.x = geometryStore.x
            pipWin.y = geometryStore.y
        } else if (mainWindow) {
            pipWin.x = Math.round(mainWindow.x + Math.max(24, mainWindow.width - targetW - 24))
            pipWin.y = Math.round(mainWindow.y + Math.max(24, mainWindow.height - targetH - 24))
        }
    }

    function persistCurrentGeometry(saveImmediately) {
        if (externallyDocked || !_geometryInitialized || !geometryStore)
            return
        if (hyprlandPlacement.hyprlandActive && pipWin.visible) {
            if (hyprlandPlacement.captureGeometryBeforeHide(Boolean(saveImmediately)))
                return
        }
        if (pipWin.width < minimumWidth || pipWin.height < minimumHeight)
            return
        // Never record x/y or userPositioned in plain xdg_toplevel mode on Wayland: QtWayland
        // cannot observe compositor moves and may expose multi-monitor origins (e.g. y=1080).
        var allowWindowCoords = !hyprlandPlacement.waylandPlatform && pipWin._userInteracted
        geometryStore.recordGeometry(
            allowWindowCoords ? pipWin.x : 0,
            allowWindowCoords ? pipWin.y : 0,
            pipWin.width,
            pipWin.height,
            allowWindowCoords,
            allowWindowCoords ? "window-coords" : "")
        if (saveImmediately && geometryStore.persistenceEnabled)
            geometryStore.saveNow()
    }

    function syncHostedWebViewRef() {
        var found = null
        var kids = pipVideoHost.children
        for (var i = 0; i < kids.length; ++i) {
            var child = kids[i]
            if (child && child.framePainted !== undefined
                    && (pipWin.transitionPipTabId < 0 || child.tabId === pipWin.transitionPipTabId)) {
                found = child
                break
            }
        }
        if (_hostedWebView !== found) {
            _hostedWebView = found
            invalidateFittedFrame()
        }
    }

    function invalidateFittedFrame() {
        _enterFrameReady = false
        _fittedFrameView = null
        _fittedFramePixelW = -1
        _fittedFramePixelH = -1
    }

    function hasValidFittedFrame() {
        return _hostedWebView !== null
            && _fittedFrameView === _hostedWebView
            && _fittedFramePixelW > 0
            && _fittedFramePixelH > 0
            && _hostedWebView.frameFitsView(_fittedFramePixelW, _fittedFramePixelH)
    }

    function recordFittedFrame(view, pixelW, pixelH) {
        _fittedFrameView = view
        _fittedFramePixelW = pixelW
        _fittedFramePixelH = pixelH
    }

    function beginEnterWait() {
        enterTransitionAnim.stop()
        exitTransitionAnim.stop()
        pipTransitionExiting = false
        _pendingExitAction = ""
        invalidateFittedFrame()
        if (!Motion.fadesAllowed) {
            enterFallbackTimer.stop()
            _waitingForEnterFrame = false
            _enterFrameReady = true
            cardOpacity = 1.0
            cardScale = 1.0
            return
        }
        _waitingForEnterFrame = true
        _enterFrameReady = false
        cardOpacity = 0.0
        cardScale = Motion.reducedMotion ? 1.0 : Motion.pipScale
        enterFallbackTimer.restart()
    }

    function tryRevealPipCard() {
        if (!pipWin._waitingForEnterFrame || !pipWin.visible || pipTransitionExiting)
            return
        if (!pipWin._enterFrameReady || pipWin._waitingForPlacement)
            return
        if (!pipWin.hasValidFittedFrame()) {
            pipWin.invalidateFittedFrame()
            return
        }
        pipWin.revealPipCard()
    }

    function revealPipCard() {
        enterFallbackTimer.stop()
        if (!pipWin.visible || pipTransitionExiting)
            return
        _waitingForEnterFrame = false
        _enterFrameReady = false
        if (!Motion.fadesAllowed) {
            enterTransitionAnim.stop()
            cardOpacity = 1.0
            cardScale = 1.0
            return
        }
        if (cardOpacity >= 0.99 && cardScale >= 0.999) {
            cardOpacity = 1.0
            cardScale = 1.0
            return
        }
        enterTransitionAnim.restart()
    }

    function finishExitTransitionImmediately() {
        enterFallbackTimer.stop()
        enterTransitionAnim.stop()
        exitTransitionAnim.stop()
        _waitingForEnterFrame = false
        _enterFrameReady = false
        invalidateFittedFrame()
        var pendingAction = _pendingExitAction
        _pendingExitAction = ""
        geometrySaveDebounce.stop()
        if (_geometryInitialized)
            persistCurrentGeometry(true)
        hoverHideTimer.stop()
        pipHovered = false
        scrubDragging = false
        // RAV-491: Send CSS teardown BEFORE reparenting tabWebView back to MainWindow so
        // WebContent removes PiP fullscreen styles prior to laying out the full-tab viewport.
        if (pipWin.mediaController && pipWin.mediaController.finishPipExitCssRestore)
            pipWin.mediaController.finishPipExitCssRestore()
        pipTransitionExiting = false
        transitionPipTabId = -1
        _geometryInitialized = false
        cardOpacity = 0.0
        cardScale = Motion.reducedMotion ? 1.0 : Motion.pipScale
        pipWin.visible = false
        hyprlandPlacement.onPipHidden()
        if (pendingAction === "return" && pipWin.mediaController)
            pipWin.mediaController.returnToPipTab()
        else if (pendingAction === "dismiss" && pipWin.mediaController)
            pipWin.mediaController.dismissPipManually()
    }

    function beginExitTransition() {
        enterFallbackTimer.stop()
        enterTransitionAnim.stop()
        _waitingForEnterFrame = false
        _enterFrameReady = false
        geometrySaveDebounce.stop()
        persistCurrentGeometry(true)
        hoverHideTimer.stop()
        pipHovered = false
        scrubDragging = false
        if (!Motion.fadesAllowed || mainWindowClosing || !pipWin.visible) {
            finishExitTransitionImmediately()
            return
        }
        pipTransitionExiting = true
        exitTransitionAnim.restart()
    }

    function requestAnimatedExit(action) {
        if (!pipWin.visible || !Motion.fadesAllowed || mainWindowClosing) {
            _pendingExitAction = ""
            if (action === "return" && pipWin.mediaController)
                pipWin.mediaController.returnToPipTab()
            else if (action === "dismiss" && pipWin.mediaController)
                pipWin.mediaController.dismissPipManually()
            return
        }
        if (pipTransitionExiting)
            return
        _pendingExitAction = action
        beginExitTransition()
    }

    function startPlacement() {
        _geometryInitialized = true
        hyprlandPlacement.onPipShown(
            pipWin.width, pipWin.height,
            Boolean(!externallyDocked && geometryStore && geometryStore.hasHyprlandGlobalPosition),
            geometryStore ? geometryStore.x : 0,
            geometryStore ? geometryStore.y : 0,
            externallyDocked, externalRect)
    }

    function syncPipVisibility() {
        var wantVisible = (mediaController !== null && mediaController.pipActive)
        if (wantVisible) {
            var prevTabId = transitionPipTabId
            var nextTabId = mediaController.pipTabId
            var sessionGen = mediaController.pipSessionGeneration
            var rect = mediaController.pipExternalRect
            var reposition = externallyDocked !== mediaController.pipExternallyDocked
                || externalRect.x !== rect.x || externalRect.y !== rect.y
                || externalRect.width !== rect.width || externalRect.height !== rect.height
            var tabChanged = (prevTabId !== nextTabId)
            var sameSessionUpdate = (sessionGen === _activePipSessionGen) && !tabChanged && !reposition

            // RAV-491: A routine media probe / playback update emits pipStateChanged for the
            // same session; never let it cancel an in-progress user Back-to-Tab or Close exit.
            if (pipTransitionExiting && _pendingExitAction.length > 0 && sameSessionUpdate)
                return

            transitionPipTabId = nextTabId
            _activePipSessionGen = sessionGen
            if (reposition || !pipWin.visible) {
                geometrySaveDebounce.stop()
                _geometryInitialized = false
                _userInteracted = false
                externallyDocked = mediaController.pipExternallyDocked
                externalRect = rect
                applyInitialGeometry()
                if (pipWin.visible) {
                    invalidateFittedFrame()
                    startPlacement()
                }
            }
            noFocus = mediaController.pipNoFocus
            if (pipTransitionExiting) {
                var canReverseFade = !tabChanged && !reposition && hasValidFittedFrame() && !pipWin._waitingForPlacement
                if (canReverseFade) {
                    exitTransitionAnim.stop()
                    _pendingExitAction = ""
                    pipTransitionExiting = false
                    revealPipCard()
                } else {
                    beginEnterWait()
                    syncHostedWebViewRef()
                }
                return
            }
            if (!pipWin.visible) {
                beginEnterWait()
                pipWin.visible = true
                startPlacement()
                syncHostedWebViewRef()
            } else if (tabChanged) {
                beginEnterWait()
                syncHostedWebViewRef()
            } else if (reposition && (_waitingForEnterFrame || enterTransitionAnim.running || cardOpacity < 0.995)) {
                beginEnterWait()
                syncHostedWebViewRef()
            }
        } else if (pipWin.visible) {
            if (!Motion.fadesAllowed || mainWindowClosing) {
                finishExitTransitionImmediately()
                return
            }
            if (pipTransitionExiting)
                return
            _pendingExitAction = ""
            beginExitTransition()
        } else {
            pipTransitionExiting = false
            transitionPipTabId = -1
            _pendingExitAction = ""
            invalidateFittedFrame()
        }
    }

    Component.onCompleted: syncPipVisibility()

    HyprlandPipPlacement {
        id: hyprlandPlacement
        objectName: "hyprlandPipPlacement"
        targetWindow: pipWin
        geometryStore: pipWin.geometryStore
        onPlacementAppliedChanged: {
            if (placementApplied && pipWin._waitingForEnterFrame)
                pipWin.tryRevealPipCard()
        }
    }

    // Keep PiP video CSS applied during the exit fade so the card fades out cleanly
    // instead of flashing the normal webpage layout mid-fade (RAV-30, RAV-491).
    Binding {
        target: pipWin.mediaController
        property: "deferPipCssRestore"
        value: pipWin.visible && Motion.fadesAllowed && !pipWin.mainWindowClosing
        when: pipWin.mediaController !== null
    }

    Connections {
        target: pipWin.mediaController
        function onPipStateChanged() {
            pipWin.syncPipVisibility()
        }
    }

    Connections {
        target: pipWin._hostedWebView
        ignoreUnknownSignals: true
        // RAV-491: Reveal only after a frame matching PipWindow's viewport pixel size arrives
        // (ignoring stale full-tab frames still in flight from before reparent/CSS).
        function onFramePainted(frameWidth, frameHeight) {
            var view = pipWin._hostedWebView
            if (!view || !view.frameFitsView(frameWidth, frameHeight))
                return
            pipWin.recordFittedFrame(view, frameWidth, frameHeight)
            if (pipWin._waitingForEnterFrame) {
                pipWin._enterFrameReady = true
                pipWin.tryRevealPipCard()
            }
        }
        function onPageViewUnloaded() {
            pipWin.invalidateFittedFrame()
        }
    }

    Timer {
        id: enterFallbackTimer
        objectName: "pipEnterFallbackTimer"
        interval: Motion.pipEnterFrameWait
        repeat: false
        onTriggered: {
            if (pipWin._waitingForEnterFrame)
                pipWin.revealPipCard()
        }
    }

    ParallelAnimation {
        id: enterTransitionAnim
        objectName: "pipEnterAnimation"
        NumberAnimation {
            target: pipWin
            property: "cardOpacity"
            to: 1.0
            duration: Motion.pipEnterFade
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
        NumberAnimation {
            target: pipWin
            property: "cardScale"
            to: 1.0
            duration: Motion.pipEnter
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    ParallelAnimation {
        id: exitTransitionAnim
        objectName: "pipExitAnimation"
        NumberAnimation {
            target: pipWin
            property: "cardOpacity"
            to: 0.0
            duration: Motion.pipExitFade
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.leaveCurve
        }
        NumberAnimation {
            target: pipWin
            property: "cardScale"
            to: Motion.reducedMotion ? 1.0 : Motion.pipScale
            duration: Motion.pipExit
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.leaveCurve
        }
        onFinished: {
            if (pipWin.pipTransitionExiting)
                pipWin.finishExitTransitionImmediately()
        }
    }

    // Passive window-level C++ eventFilter so hovering anywhere over the live RavelWebViewItem
    // immediately reveals PiP controls without ever stealing or blocking input events.
    WindowPointerTracker {
        id: pipPointerTracker
        objectName: "pipPointerTracker"
        targetWindow: pipWin
        enabled: pipWin.visible
        onHoveredChanged: {
            if (hovered) {
                hoverHideTimer.stop()
                pipWin.pipHovered = true
            } else if (!pipWin.scrubDragging) {
                hoverHideTimer.restart()
            }
        }
        onPointerMoved: {
            hoverHideTimer.stop()
            pipWin.pipHovered = true
            if (pipWin._userInteracted && hyprlandPlacement.hyprlandActive)
                hyprlandPlacement.scheduleGeometryCapture()
        }
    }

    Timer {
        id: hoverHideTimer
        objectName: "pipHoverHideTimer"
        interval: 400
        repeat: false
        onTriggered: {
            if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                pipWin.pipHovered = false
        }
    }

    Timer {
        id: geometrySaveDebounce
        interval: 150
        repeat: false
        onTriggered: {
            if (pipWin.visible && pipWin._geometryInitialized) {
                if (hyprlandPlacement.hyprlandActive)
                    hyprlandPlacement.scheduleGeometryCapture()
                else
                    pipWin.persistCurrentGeometry(false)
            }
        }
    }

    onVisibleChanged: {
        if (!visible) {
            enterFallbackTimer.stop()
            _waitingForEnterFrame = false
            _enterFrameReady = false
            invalidateFittedFrame()
            geometrySaveDebounce.stop()
            if (_geometryInitialized) {
                persistCurrentGeometry(true)
                _geometryInitialized = false
            }
            hyprlandPlacement.onPipHidden()
            externallyDocked = false
            noFocus = false
            externalRect = Qt.rect(0, 0, 0, 0)
            hoverHideTimer.stop()
            pipHovered = false
            scrubDragging = false
        }
    }

    onXChanged: {
        if (visible && _geometryInitialized && !hyprlandPlacement.waylandPlatform) {
            if (x !== 0 || y !== 0)
                _userInteracted = true
            geometrySaveDebounce.restart()
        }
    }

    onYChanged: {
        if (visible && _geometryInitialized && !hyprlandPlacement.waylandPlatform) {
            if (x !== 0 || y !== 0)
                _userInteracted = true
            geometrySaveDebounce.restart()
        }
    }

    onScreenChanged: {
        if (!hasValidFittedFrame())
            invalidateFittedFrame()
    }

    onWidthChanged: {
        if (!hasValidFittedFrame())
            invalidateFittedFrame()
        if (visible && _waitingForEnterFrame)
            tryRevealPipCard()
        if (visible && _geometryInitialized) {
            if (hyprlandPlacement.hyprlandActive)
                hyprlandPlacement.scheduleGeometryCapture()
            geometrySaveDebounce.restart()
        }
    }

    onHeightChanged: {
        if (!hasValidFittedFrame())
            invalidateFittedFrame()
        if (visible && _waitingForEnterFrame)
            tryRevealPipCard()
        if (visible && _geometryInitialized) {
            if (hyprlandPlacement.hyprlandActive)
                hyprlandPlacement.scheduleGeometryCapture()
            geometrySaveDebounce.restart()
        }
    }

    onClosing: function(close) {
        // Persist latest geometry before closing or dismissing PiP.
        geometrySaveDebounce.stop()
        persistCurrentGeometry(true)

        // Only intercept WM-initiated close of the floating PiP window while PiP is actively open
        // and the main browser window is still open/visible. When the main window is closing/hidden
        // or PiP is inactive, accept close so Qt 6 exits cleanly with zero lingering processes.
        if (!pipWin.mainWindowClosing
                && pipWin.mainWindow
                && pipWin.mainWindow.visible
                && pipWin.mediaController
                && pipWin.mediaController.pipActive) {
            close.accepted = false
            pipWin.requestAnimatedExit("dismiss")
            return
        }
        close.accepted = true
    }

    Rectangle {
        id: pipFrame
        objectName: "pipWindowFrame"
        anchors.fill: parent
        radius: pipWin.effectiveCornerRadius
        color: "#0A0B0E"
        clip: true
        antialiasing: true
        opacity: pipWin.cardOpacity
        scale: pipWin.cardScale
        transformOrigin: Item.Center

        // Live RavelWebViewItem host (reparented here while in PiP, returned cleanly on exit)
        Item {
            id: pipVideoHost
            objectName: "pipVideoHost"
            anchors.fill: parent
            z: 1
            onChildrenChanged: pipWin.syncHostedWebViewRef()
        }

        // Surface drag-to-move & double-click back-to-tab layer (sits below hover control bars)
        PipMoveHandle {
            id: surfaceMoveMouse
            objectName: "pipSurfaceMoveArea"
            anchors.fill: parent
            anchors.margins: 8
            z: 50
        }

        // ---- Hover-Revealed Top Translucent Glass Bar (Back to Tab · Drag Area · Auto-PiP · Close x) ----
        // Matches pipWin.effectiveCornerRadius (0 on tiling WMs where the compositor owns outer rounding,
        // 12 on floating desktops) so hovering NEVER paints square corners or double-rim bleed.
        Rectangle {
            id: topScrim
            objectName: "pipTopOverlay"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 52
            topLeftRadius: pipWin.effectiveCornerRadius
            topRightRadius: pipWin.effectiveCornerRadius
            bottomLeftRadius: 0
            bottomRightRadius: 0
            antialiasing: true
            z: 100
            opacity: pipWin.controlsVisible ? 1.0 : 0.0
            visible: opacity > 0.005
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(0.03, 0.04, 0.06, 0.80) }
                GradientStop { position: 0.55; color: Qt.rgba(0.03, 0.04, 0.06, 0.36) }
                GradientStop { position: 1.0; color: Qt.rgba(0.03, 0.04, 0.06, 0.0) }
            }

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.ms(150)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            // Top bar drag handle underneath the buttons so dragging the empty header moves PiP
            PipMoveHandle {
                objectName: "pipTopDragHandle"
                anchors.fill: parent
                z: 101
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.topMargin: 10
                anchors.bottomMargin: 10
                spacing: 6
                z: 110

                // Sleek frosted glass pill: Back to Tab
                Rectangle {
                    id: backToTabBtn
                    objectName: "pipBackToTabButton"
                    Layout.preferredHeight: 26
                    Layout.preferredWidth: backToTabRow.implicitWidth + 18
                    radius: 13
                    color: backMouse.pressed
                        ? Qt.rgba(0.08, 0.09, 0.13, 0.94)
                        : (backMouse.containsMouse ? Qt.rgba(0.10, 0.12, 0.17, 0.88) : Qt.rgba(0.05, 0.06, 0.09, 0.82))
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, backMouse.containsMouse ? 0.36 : 0.24)

                    Row {
                        id: backToTabRow
                        anchors.centerIn: parent
                        spacing: 6

                        AnimatedNavArrow {
                            id: pipBackArrowIcon
                            objectName: "pipBackToTabButtonIcon"
                            anchors.verticalCenter: parent.verticalCenter
                            direction: "back"
                            variant: "arrow"
                            opticalSize: 16
                            hovered: backMouse.containsMouse
                            pressed: backMouse.pressed
                            color: Theme.iconOnMedia
                        }

                        Text {
                            id: backToTabLabel
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Back to Tab")
                            color: Theme.iconOnMedia
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    MouseArea {
                        id: backMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            pipBackArrowIcon.impulse()
                            pipWin.requestAnimatedExit("return")
                        }
                    }
                }

                Text {
                    objectName: "pipOrigin"
                    Layout.fillWidth: true
                    text: pipWin._hostedWebView ? String(RavelConfig.urlDisplayParts(pipWin._hostedWebView.url).host || "") : ""
                    textFormat: Text.PlainText
                    elide: Text.ElideLeft
                    color: Theme.iconOnMedia
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    horizontalAlignment: Text.AlignHCenter
                }

                // Compact Auto-PiP toggle pill (dark frosted scrim backing ensures legibility on bright white frames)
                Rectangle {
                    id: autoPipToggleBtn
                    objectName: "pipAutoPipToggle"
                    Layout.preferredHeight: 26
                    Layout.preferredWidth: autoPipLabel.implicitWidth + 18
                    radius: 13
                    color: Qt.rgba(0.05, 0.06, 0.09, 0.82)
                    border.width: 1
                    border.color: pipWin.autoPipEnabled
                        ? Theme.withA(Theme.workspaceAccent, 0.85)
                        : Qt.rgba(1, 1, 1, autoPipToggleMouse.containsMouse ? 0.36 : 0.24)

                    Rectangle {
                        anchors.fill: parent
                        radius: parent.radius
                        color: pipWin.autoPipEnabled
                            ? Theme.withA(Theme.workspaceAccent, autoPipToggleMouse.containsMouse ? 0.42 : 0.28)
                            : (autoPipToggleMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.12) : "transparent")
                    }

                    Text {
                        id: autoPipLabel
                        anchors.centerIn: parent
                        text: qsTr("Auto-PiP")
                        color: pipWin.autoPipEnabled ? "#FFFFFF" : Qt.rgba(1, 1, 1, 0.88)
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: autoPipToggleMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (pipWin.mediaController)
                                pipWin.mediaController.autoPipEnabled = !pipWin.mediaController.autoPipEnabled
                        }
                    }
                }

                // Crisp circular Close PiP button (high-contrast dark frosted scrim + bright white stroked vector x)
                Rectangle {
                    id: closePipBtn
                    objectName: "pipCloseButton"
                    Layout.preferredWidth: 26
                    Layout.preferredHeight: 26
                    radius: 13
                    color: closePipMouse.pressed
                        ? Qt.rgba(0.86, 0.22, 0.24, 0.92)
                        : (closePipMouse.containsMouse ? Qt.rgba(0.82, 0.24, 0.26, 0.86) : Qt.rgba(0.05, 0.06, 0.09, 0.86))
                    border.width: 1
                    border.color: closePipMouse.containsMouse
                        ? Qt.rgba(1, 0.72, 0.72, 0.60)
                        : Qt.rgba(1, 1, 1, 0.32)

                    WonderIcon {
                        id: closePipIcon
                        objectName: "pipCloseButtonIcon"
                        anchors.centerIn: parent
                        name: "close"
                        opticalSize: 16
                        strokeWeight: 2.2
                        color: "#FFFFFF"
                        scale: (!Motion.reducedMotion && closePipMouse.pressed) ? Motion.pressScaleIcon : 1.0

                        Behavior on scale {
                            enabled: !Motion.reducedMotion
                            ScaleAnimator {
                                duration: closePipMouse.pressed ? Motion.pressDown : Motion.pressUp
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                        }
                    }

                    MouseArea {
                        id: closePipMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: pipWin.requestAnimatedExit("dismiss")
                    }
                }
            }
        }

        // ---- Hover-Revealed Bottom Translucent Glass Bar (Scrub Bar + -15s · Play/Pause · +15s · Mute) ----
        // Matches pipWin.effectiveCornerRadius so hovering NEVER paints square corners or double-rim bleed.
        Rectangle {
            id: bottomScrim
            objectName: "pipBottomOverlay"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 76
            topLeftRadius: 0
            topRightRadius: 0
            bottomLeftRadius: pipWin.effectiveCornerRadius
            bottomRightRadius: pipWin.effectiveCornerRadius
            antialiasing: true
            z: 100
            opacity: pipWin.controlsVisible ? 1.0 : 0.0
            visible: opacity > 0.005
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(0.03, 0.04, 0.06, 0.0) }
                GradientStop { position: 0.42; color: Qt.rgba(0.03, 0.04, 0.06, 0.46) }
                GradientStop { position: 1.0; color: Qt.rgba(0.03, 0.04, 0.06, 0.78) }
            }

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.ms(150)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            // Sub-row 1: Interactive progress / scrub bar with elapsed & remaining timestamps
            RowLayout {
                id: pipScrubRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.topMargin: 8
                height: 18
                spacing: 6
                z: 110

                // Elapsed time OR LIVE badge
                Item {
                    Layout.preferredWidth: pipWin.isLiveStream ? 36 : Math.max(28, pipElapsedLabel.implicitWidth)
                    Layout.fillHeight: true

                    Row {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4
                        visible: pipWin.isLiveStream

                        Rectangle {
                            width: 6
                            height: 6
                            radius: 3
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#F25C54"
                        }

                        Text {
                            text: qsTr("LIVE")
                            color: "#F25C54"
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    Text {
                        id: pipElapsedLabel
                        objectName: "pipElapsedLabel"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: !pipWin.isLiveStream
                        text: pipWin.formatTime(pipWin.effectivePositionSec)
                        color: Qt.rgba(1, 1, 1, 0.86)
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Theme.fontWeightMedium
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }

                // Scrub track
                Item {
                    id: pipScrubBar
                    objectName: "pipScrubBar"
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    readonly property bool interactive: pipWin.canSeek && !pipWin.isLiveStream && pipWin.durationSec > 0

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.right: parent.right
                        height: (pipScrubMouse.containsMouse || pipWin.scrubDragging) ? 5 : 3
                        radius: height / 2
                        color: Qt.rgba(1, 1, 1, 0.24)

                        Behavior on height {
                            enabled: Motion.scale > 0.0
                            NumberAnimation { duration: Motion.fast; easing.type: Easing.OutCubic }
                        }

                        Rectangle {
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: Math.max(0, Math.min(parent.width, parent.width * pipWin.progressFraction))
                            radius: parent.radius
                            color: pipWin.isLiveStream ? "#F25C54" : Theme.workspaceAccent
                        }
                    }

                    Rectangle {
                        visible: pipScrubBar.interactive
                        width: (pipScrubMouse.containsMouse || pipWin.scrubDragging) ? 10 : 7
                        height: width
                        radius: width / 2
                        anchors.verticalCenter: parent.verticalCenter
                        x: Math.max(0, Math.min(parent.width - width, parent.width * pipWin.progressFraction - width / 2))
                        color: "#FFFFFF"
                    }

                    MouseArea {
                        id: pipScrubMouse
                        objectName: "pipScrubMouse"
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: pipScrubBar.interactive
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor

                        function fracForX(mx) {
                            return Math.max(0.0, Math.min(1.0, width > 0 ? (mx / width) : 0.0))
                        }

                        onPressed: function(mouse) {
                            hoverHideTimer.stop()
                            pipWin.scrubDragging = true
                            pipWin.scrubDragFraction = fracForX(mouse.x)
                        }

                        onPositionChanged: function(mouse) {
                            if (pressed && pipWin.scrubDragging)
                                pipWin.scrubDragFraction = fracForX(mouse.x)
                        }

                        onReleased: function(mouse) {
                            if (!pipWin.scrubDragging)
                                return
                            var frac = fracForX(mouse.x)
                            pipWin.scrubDragFraction = frac
                            pipWin.scrubDragging = false
                            if (pipWin.mediaController && pipWin.durationSec > 0)
                                pipWin.mediaController.pipSeekTo(frac * pipWin.durationSec)
                            if (!pipPointerTracker.hovered)
                                hoverHideTimer.restart()
                        }

                        onCanceled: {
                            pipWin.scrubDragging = false
                            if (!pipPointerTracker.hovered)
                                hoverHideTimer.restart()
                        }
                    }
                }

                // Remaining time label
                Text {
                    id: pipRemainingLabel
                    objectName: "pipRemainingLabel"
                    Layout.preferredWidth: (pipWin.isLiveStream && !pipWin.resumeNotice) ? 0 : Math.max(32, implicitWidth)
                    visible: !pipWin.isLiveStream || pipWin.resumeNotice
                    horizontalAlignment: Text.AlignRight
                    // RAV-30: a sleeping tab that wouldn't start says so (Play then opens the tab).
                    text: pipWin.resumeState === "tap-to-resume"
                        ? qsTr("Tap to resume")
                        : (pipWin.resumeState === "waking"
                            ? qsTr("Waking…")
                            : (pipWin.durationSec > 0
                                ? ("-" + pipWin.formatTime(Math.max(0, pipWin.durationSec - pipWin.effectivePositionSec)))
                                : "0:00"))
                    color: Qt.rgba(1, 1, 1, 0.80)
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    font.weight: Theme.fontWeightMedium
                    font.features: ({ "tnum": 1 })
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            // Sub-row 2: Transport controls (-15s · Play/Pause · +15s · Mute)
            Item {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.bottomMargin: 8
                height: 34
                z: 110

                // Centered transport pills: -15s · Play/Pause · +15s
                Row {
                    anchors.centerIn: parent
                    spacing: 10

                    Rectangle {
                        objectName: "pipSeekBackButton"
                        width: 30
                        height: 28
                        anchors.verticalCenter: parent.verticalCenter
                        radius: 14
                        opacity: pipWin.canSeek && !pipWin.isLiveStream ? 1.0 : 0.38
                        color: pipSeekBackMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(0.08, 0.09, 0.13, 0.62)
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, pipSeekBackMouse.containsMouse ? 0.28 : 0.16)

                        Text {
                            anchors.centerIn: parent
                            text: "-15"
                            color: "#F5F7FA"
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Theme.fontWeightSemiBold
                            font.features: ({ "tnum": 1 })
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: pipSeekBackMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: pipWin.canSeek && !pipWin.isLiveStream
                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: {
                                if (pipWin.mediaController)
                                    pipWin.mediaController.pipSeekBy(-15.0)
                            }
                        }
                    }

                    Rectangle {
                        objectName: "pipPlayPauseButton"
                        width: 34
                        height: 34
                        radius: 17
                        anchors.verticalCenter: parent.verticalCenter
                        color: pipPlayMouse.pressed
                            ? Qt.rgba(1, 1, 1, 0.36)
                            : (pipPlayMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.28) : Qt.rgba(1, 1, 1, 0.20))
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, 0.26)

                        AnimatedMediaPlayIcon {
                            id: pipPlayIcon
                            objectName: "pipPlayPauseButtonIcon"
                            anchors.centerIn: parent
                            playing: pipWin.isPlaying
                            opticalSize: 20
                            color: Theme.iconOnMedia
                            hovered: pipPlayMouse.containsMouse
                            pressed: pipPlayMouse.pressed
                        }

                        MouseArea {
                            id: pipPlayMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (pipWin.mediaController)
                                    pipWin.mediaController.pipTogglePlayPause()
                            }
                        }
                    }

                    Rectangle {
                        objectName: "pipSeekForwardButton"
                        width: 30
                        height: 28
                        anchors.verticalCenter: parent.verticalCenter
                        radius: 14
                        opacity: pipWin.canSeek && !pipWin.isLiveStream ? 1.0 : 0.38
                        color: pipSeekFwdMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(0.08, 0.09, 0.13, 0.62)
                        border.width: 1
                        border.color: Qt.rgba(1, 1, 1, pipSeekFwdMouse.containsMouse ? 0.28 : 0.16)

                        Text {
                            anchors.centerIn: parent
                            text: "+15"
                            color: "#F5F7FA"
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Theme.fontWeightSemiBold
                            font.features: ({ "tnum": 1 })
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: pipSeekFwdMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: pipWin.canSeek && !pipWin.isLiveStream
                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: {
                                if (pipWin.mediaController)
                                    pipWin.mediaController.pipSeekBy(15.0)
                            }
                        }
                    }
                }

                // Trailing circular Mute toggle
                Rectangle {
                    objectName: "pipMuteButton"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: 28
                    height: 28
                    radius: 14
                    color: pipMuteMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(0.08, 0.09, 0.13, 0.62)
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, pipMuteMouse.containsMouse ? 0.28 : 0.16)

                    AnimatedSoundIcon {
                        id: pipMuteIcon
                        objectName: "pipMuteButtonIcon"
                        anchors.centerIn: parent
                        muted: pipWin.isMuted
                        opticalSize: 20
                        color: Theme.iconOnMedia
                        mutedColor: Theme.iconOnMediaMuted
                        crossColor: "#F26D6D"
                        hovered: pipMuteMouse.containsMouse
                        pressed: pipMuteMouse.pressed
                    }

                    MouseArea {
                        id: pipMuteMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (pipWin.mediaController)
                                pipWin.mediaController.pipToggleMute()
                        }
                    }
                }
            }
        }

        // Subtle glass framing rim drawn over the video (non-interactive; omitted on tiling WMs
        // where the compositor already owns outer window rounding & border so there is zero double-rim).
        Rectangle {
            id: pipWindowOuterRim
            objectName: "pipWindowOuterRim"
            anchors.fill: parent
            z: 120
            visible: !RavelConfig.tilingDesktop
            radius: pipWin.effectiveCornerRadius
            color: "transparent"
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.20)
            enabled: false
        }

        function finishWindowInteraction() {
            hyprlandPlacement.scheduleGeometryCapture()
            if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                hoverHideTimer.restart()
        }

        component PipMoveHandle: MouseArea {
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.OpenHandCursor
            onPressed: {
                pipWin._userInteracted = true
                hyprlandPlacement.notifyUserInteractionStarted()
                pipWin.startSystemMove()
            }
            onReleased: pipContainer.finishWindowInteraction()
            onCanceled: pipContainer.finishWindowInteraction()
            onDoubleClicked: pipWin.requestAnimatedExit("return")
        }

        // ---- Frameless Wayland edge & corner resize handles (zero overlap with Back, x, or Mute) ----
        component PipResizeHandle: MouseArea {
            required property int resizeEdges
            acceptedButtons: Qt.LeftButton
            onPressed: {
                pipWin._userInteracted = true
                hyprlandPlacement.notifyUserInteractionStarted()
                pipWin.startSystemResize(resizeEdges)
            }
            onReleased: pipContainer.finishWindowInteraction()
            onCanceled: pipContainer.finishWindowInteraction()
        }

        PipResizeHandle {
            objectName: "pipResizeTopEdge"
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.leftMargin: 10; anchors.rightMargin: 10; height: 6; z: 130
            cursorShape: Qt.SizeVerCursor
            resizeEdges: Qt.TopEdge
        }
        PipResizeHandle {
            objectName: "pipResizeBottomEdge"
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.leftMargin: 10; anchors.rightMargin: 10; height: 6; z: 130
            cursorShape: Qt.SizeVerCursor
            resizeEdges: Qt.BottomEdge
        }
        PipResizeHandle {
            objectName: "pipResizeLeftEdge"
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.left: parent.left
            anchors.topMargin: 10; anchors.bottomMargin: 10; width: 6; z: 130
            cursorShape: Qt.SizeHorCursor
            resizeEdges: Qt.LeftEdge
        }
        PipResizeHandle {
            objectName: "pipResizeRightEdge"
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.right: parent.right
            anchors.topMargin: 10; anchors.bottomMargin: 10; width: 6; z: 130
            cursorShape: Qt.SizeHorCursor
            resizeEdges: Qt.RightEdge
        }
        PipResizeHandle {
            objectName: "pipResizeTopLeftCorner"
            anchors.left: parent.left; anchors.top: parent.top; width: 10; height: 10; z: 131
            cursorShape: Qt.SizeFDiagCursor
            resizeEdges: Qt.TopEdge | Qt.LeftEdge
        }
        PipResizeHandle {
            objectName: "pipResizeTopRightCorner"
            anchors.right: parent.right; anchors.top: parent.top; width: 10; height: 10; z: 131
            cursorShape: Qt.SizeBDiagCursor
            resizeEdges: Qt.TopEdge | Qt.RightEdge
        }
        PipResizeHandle {
            objectName: "pipResizeBottomLeftCorner"
            anchors.left: parent.left; anchors.bottom: parent.bottom; width: 10; height: 10; z: 131
            cursorShape: Qt.SizeBDiagCursor
            resizeEdges: Qt.BottomEdge | Qt.LeftEdge
        }
        PipResizeHandle {
            objectName: "pipResizeBottomRightCorner"
            anchors.right: parent.right; anchors.bottom: parent.bottom; width: 10; height: 10; z: 131
            cursorShape: Qt.SizeFDiagCursor
            resizeEdges: Qt.BottomEdge | Qt.RightEdge
        }
    }
}
