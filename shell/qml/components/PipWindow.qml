import QtQuick
import QtQuick.Layouts
import QtQuick.Shapes
import Ravel.Shell

// Frameless floating Picture-in-Picture window on Wayland (RAV-30).
// Uses standard Wayland zwlr_layer_shell_v1 (LAYER_TOP, exclusive_zone=-1, scope="ravel-pip")
// via PipLayerBridge whenever the compositor advertises it (Hyprland, Sway, Niri, River,
// Wayfire, KDE Plasma) for exact (x, y) position memory and native cross-workspace pinning,
// with automatic xdg_toplevel fallback on compositors without layer-shell (GNOME/Mutter) or
// under offscreen / RAVEL_DISABLE_PIP_LAYER_SHELL=1.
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
    readonly property bool layerShellActive: pipLayerBridge.layerShellActive
    readonly property int layerMarginLeft: pipLayerBridge.marginLeft
    readonly property int layerMarginTop: pipLayerBridge.marginTop
    readonly property bool isPlaying: mediaController !== null && mediaController.pipIsPlaying
    readonly property bool isMuted: mediaController !== null && mediaController.pipIsMuted
    readonly property bool isLiveStream: mediaController !== null && mediaController.pipIsLiveStream
    readonly property bool canSeek: mediaController !== null && mediaController.pipCanSeek
    readonly property real durationSec: mediaController !== null ? Math.max(0, Number(mediaController.pipDurationSec)) : 0
    readonly property real positionSec: mediaController !== null ? Math.max(0, Number(mediaController.pipPositionSec)) : 0
    readonly property bool autoPipEnabled: mediaController !== null && mediaController.autoPipEnabled
    readonly property bool controlsVisible: !pipTransitionExiting && (pipHovered || scrubDragging || pipLayerBridge.dragging || pipLayerBridge.resizing || forceControlsVisibleForTesting)

    property bool pipHovered: false
    property bool scrubDragging: false
    property real scrubDragFraction: 0.0
    property bool forceControlsVisibleForTesting: false
    property bool pipTransitionExiting: false
    property int transitionPipTabId: -1
    property real cardOpacity: 1.0
    property real cardScale: 1.0
    property bool _waitingForEnterFrame: false
    property string _pendingExitAction: ""
    property Item _hostedWebView: null
    property bool _geometryInitialized: false
    property bool _userInteracted: false
    property bool _userPositioned: false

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

    title: qsTr("Ravel \u2014 Picture-in-Picture")
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
    color: "transparent"
    visible: false

    minimumWidth: 280
    minimumHeight: 158
    maximumWidth: pipLayerBridge.maxWidth
    maximumHeight: pipLayerBridge.maxHeight
    width: 420
    height: 236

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
        if (mainWindow && mainWindow.screen && pipWin.screen !== mainWindow.screen)
            pipWin.screen = mainWindow.screen
        var rawW = geometryStore ? geometryStore.width : 420
        var rawH = geometryStore ? geometryStore.height : 236
        var targetW = Math.max(minimumWidth, Math.min(maximumWidth, rawW))
        var targetH = Math.max(minimumHeight, Math.min(maximumHeight, rawH))

        var targetX = 0
        var targetY = 0
        if (pipLayerBridge.layerShellAvailable) {
            if (geometryStore && geometryStore.hasLayerMargins) {
                var clamped = pipLayerBridge.clampPosition(geometryStore.x, geometryStore.y, targetW, targetH)
                targetX = clamped.x
                targetY = clamped.y
            } else {
                var defPos = pipLayerBridge.defaultPosition(targetW, targetH)
                targetX = defPos.x
                targetY = defPos.y
            }
        }

        pipWin.width = targetW
        pipWin.height = targetH

        if (pipLayerBridge.configureForShow(targetX, targetY, targetW, targetH))
            return

        if (!pipLayerBridge.waylandPlatform
                && geometryStore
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
        if (!_geometryInitialized || !geometryStore)
            return
        if (pipLayerBridge.layerShellActive) {
            var persistW = pipLayerBridge.desiredWidth >= minimumWidth ? pipLayerBridge.desiredWidth : pipWin.width
            var persistH = pipLayerBridge.desiredHeight >= minimumHeight ? pipLayerBridge.desiredHeight : pipWin.height
            if (persistW < minimumWidth || persistH < minimumHeight)
                return
            geometryStore.recordGeometry(
                pipLayerBridge.marginLeft,
                pipLayerBridge.marginTop,
                persistW,
                persistH,
                pipWin._userPositioned,
                "layer-margins")
        } else {
            if (pipWin.width < minimumWidth || pipWin.height < minimumHeight)
                return
            // Never record x/y or userPositioned in xdg_toplevel mode on Wayland: QtWayland
            // cannot observe compositor moves and may expose multi-monitor origins (e.g. y=1080).
            var allowWindowCoords = !pipLayerBridge.waylandPlatform && pipWin._userInteracted
            geometryStore.recordGeometry(
                allowWindowCoords ? pipWin.x : 0,
                allowWindowCoords ? pipWin.y : 0,
                pipWin.width,
                pipWin.height,
                allowWindowCoords,
                allowWindowCoords ? "window-coords" : "")
        }
        if (saveImmediately && geometryStore.persistenceEnabled)
            geometryStore.saveNow()
    }

    function syncHostedWebViewRef() {
        var found = null
        var kids = pipVideoHost.children
        for (var i = 0; i < kids.length; ++i) {
            if (kids[i] && kids[i].framePainted !== undefined) {
                found = kids[i]
                break
            }
        }
        _hostedWebView = found
    }

    function revealPipCard() {
        enterFallbackTimer.stop()
        if (!pipWin.visible || pipTransitionExiting)
            return
        _waitingForEnterFrame = false
        if (Motion.reducedMotion) {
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
        var pendingAction = _pendingExitAction
        _pendingExitAction = ""
        if (pipLayerBridge.dragging) {
            if (pipLayerBridge.endDrag())
                pipWin._userPositioned = true
        }
        if (pipLayerBridge.resizing) {
            if (pipLayerBridge.endResize())
                pipWin._userPositioned = true
        }
        geometrySaveDebounce.stop()
        if (_geometryInitialized)
            persistCurrentGeometry(true)
        hoverHideTimer.stop()
        pipHovered = false
        scrubDragging = false
        pipTransitionExiting = false
        transitionPipTabId = -1
        _geometryInitialized = false
        cardOpacity = 0.0
        cardScale = 0.94
        pipWin.visible = false
        if (pipWin.mediaController && pipWin.mediaController.finishPipExitCssRestore)
            pipWin.mediaController.finishPipExitCssRestore()
        if (pendingAction === "return" && pipWin.mediaController)
            pipWin.mediaController.returnToPipTab()
        else if (pendingAction === "dismiss" && pipWin.mediaController)
            pipWin.mediaController.dismissPipManually()
    }

    function beginExitTransition() {
        enterFallbackTimer.stop()
        enterTransitionAnim.stop()
        _waitingForEnterFrame = false
        if (pipLayerBridge.dragging) {
            if (pipLayerBridge.endDrag())
                pipWin._userPositioned = true
        }
        if (pipLayerBridge.resizing) {
            if (pipLayerBridge.endResize())
                pipWin._userPositioned = true
        }
        geometrySaveDebounce.stop()
        persistCurrentGeometry(true)
        hoverHideTimer.stop()
        pipHovered = false
        scrubDragging = false
        if (Motion.reducedMotion || mainWindowClosing || !pipWin.visible) {
            finishExitTransitionImmediately()
            return
        }
        pipTransitionExiting = true
        exitTransitionAnim.restart()
    }

    function requestAnimatedExit(action) {
        if (!pipWin.visible || Motion.reducedMotion || mainWindowClosing) {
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

    function syncPipVisibility() {
        var wantVisible = (mediaController !== null && mediaController.pipActive)
        if (wantVisible) {
            transitionPipTabId = mediaController.pipTabId
            if (pipTransitionExiting) {
                exitTransitionAnim.stop()
                _pendingExitAction = ""
                pipTransitionExiting = false
                revealPipCard()
                return
            }
            if (!pipWin.visible) {
                _geometryInitialized = false
                _userInteracted = false
                _userPositioned = false
                _pendingExitAction = ""
                applyInitialGeometry()
                if (Motion.reducedMotion) {
                    _waitingForEnterFrame = false
                    cardOpacity = 1.0
                    cardScale = 1.0
                } else {
                    _waitingForEnterFrame = true
                    cardOpacity = 0.0
                    cardScale = 0.94
                    enterFallbackTimer.restart()
                }
                pipWin.visible = true
                _geometryInitialized = true
                syncHostedWebViewRef()
            }
        } else if (pipWin.visible) {
            if (Motion.reducedMotion || mainWindowClosing) {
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
        }
    }

    Component.onCompleted: syncPipVisibility()

    PipLayerBridge {
        id: pipLayerBridge
        objectName: "pipLayerBridge"
        targetWindow: pipWin
        onUserPositionChanged: {
            if (pipWin.visible && pipWin._geometryInitialized && layerShellActive) {
                pipWin._userPositioned = true
                geometrySaveDebounce.restart()
            }
        }
    }

    // Keep PiP video CSS applied during the 130ms exit fade so the card fades out cleanly
    // instead of flashing the normal webpage layout mid-fade (RAV-30).
    Binding {
        target: pipWin.mediaController
        property: "deferPipCssRestore"
        value: pipWin.visible && !Motion.reducedMotion && !pipWin.mainWindowClosing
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
        function onFramePainted() {
            if (pipWin._waitingForEnterFrame)
                pipWin.revealPipCard()
        }
    }

    Timer {
        id: enterFallbackTimer
        objectName: "pipEnterFallbackTimer"
        interval: 80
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
            duration: Motion.ms(180)
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            target: pipWin
            property: "cardScale"
            to: 1.0
            duration: Motion.ms(180)
            easing.type: Easing.OutCubic
        }
    }

    ParallelAnimation {
        id: exitTransitionAnim
        objectName: "pipExitAnimation"
        NumberAnimation {
            target: pipWin
            property: "cardOpacity"
            to: 0.0
            duration: Motion.ms(130)
            easing.type: Easing.OutCubic
        }
        NumberAnimation {
            target: pipWin
            property: "cardScale"
            to: 0.94
            duration: Motion.ms(130)
            easing.type: Easing.OutCubic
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
        }
    }

    Timer {
        id: hoverHideTimer
        objectName: "pipHoverHideTimer"
        interval: 400
        repeat: false
        onTriggered: {
            if (!pipPointerTracker.hovered && !pipWin.scrubDragging && !pipLayerBridge.dragging && !pipLayerBridge.resizing)
                pipWin.pipHovered = false
        }
    }

    Timer {
        id: geometrySaveDebounce
        interval: 150
        repeat: false
        onTriggered: {
            if (pipWin.visible && pipWin._geometryInitialized)
                pipWin.persistCurrentGeometry(false)
        }
    }

    onVisibleChanged: {
        if (!visible) {
            geometrySaveDebounce.stop()
            if (_geometryInitialized) {
                persistCurrentGeometry(true)
                _geometryInitialized = false
            }
            hoverHideTimer.stop()
            pipHovered = false
            scrubDragging = false
        }
    }

    onXChanged: {
        if (visible && _geometryInitialized && !pipLayerBridge.layerShellActive && !pipLayerBridge.waylandPlatform) {
            if (x !== 0 || y !== 0)
                _userInteracted = true
            geometrySaveDebounce.restart()
        }
    }

    onYChanged: {
        if (visible && _geometryInitialized && !pipLayerBridge.layerShellActive && !pipLayerBridge.waylandPlatform) {
            if (x !== 0 || y !== 0)
                _userInteracted = true
            geometrySaveDebounce.restart()
        }
    }

    onWidthChanged: {
        if (visible && _geometryInitialized) {
            if (pipLayerBridge.layerShellActive && !pipLayerBridge.resizing)
                pipLayerBridge.syncWindowSize(width, height)
            geometrySaveDebounce.restart()
        }
    }

    onHeightChanged: {
        if (visible && _geometryInitialized) {
            if (pipLayerBridge.layerShellActive && !pipLayerBridge.resizing)
                pipLayerBridge.syncWindowSize(width, height)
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
        radius: 12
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
        MouseArea {
            id: surfaceMoveMouse
            objectName: "pipSurfaceMoveArea"
            anchors.fill: parent
            anchors.margins: 8
            z: 50
            acceptedButtons: Qt.LeftButton
            cursorShape: (pressed && pipLayerBridge.layerShellActive) ? Qt.ClosedHandCursor : Qt.OpenHandCursor
            onPressed: function(mouse) {
                pipWin._userInteracted = true
                if (pipLayerBridge.layerShellActive) {
                    var pt = mapToItem(pipFrame, mouse.x, mouse.y)
                    pipLayerBridge.beginDrag(pt.x, pt.y)
                } else {
                    pipWin.startSystemMove()
                }
            }
            onPositionChanged: function(mouse) {
                if (pressed && pipLayerBridge.layerShellActive && pipLayerBridge.dragging) {
                    var pt = mapToItem(pipFrame, mouse.x, mouse.y)
                    if (pipLayerBridge.updateDrag(pt.x, pt.y)) {
                        pipWin._userPositioned = true
                        geometrySaveDebounce.restart()
                    }
                }
            }
            onReleased: {
                if (pipLayerBridge.dragging) {
                    if (pipLayerBridge.endDrag())
                        pipWin._userPositioned = true
                    pipWin.persistCurrentGeometry(true)
                    if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                        hoverHideTimer.restart()
                }
            }
            onCanceled: {
                if (pipLayerBridge.dragging) {
                    if (pipLayerBridge.endDrag())
                        pipWin._userPositioned = true
                    pipWin.persistCurrentGeometry(true)
                    if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                        hoverHideTimer.restart()
                }
            }
            onDoubleClicked: {
                if (pipLayerBridge.dragging)
                    pipLayerBridge.endDrag()
                pipWin.requestAnimatedExit("return")
            }
        }

        // ---- Hover-Revealed Top Translucent Glass Bar (Back to Tab · Drag Area · Auto-PiP · Close x) ----
        // Strictly rounded to topLeftRadius/topRightRadius = 12 so hovering NEVER paints square corners!
        Rectangle {
            id: topScrim
            objectName: "pipTopOverlay"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 52
            topLeftRadius: 12
            topRightRadius: 12
            bottomLeftRadius: 0
            bottomRightRadius: 0
            antialiasing: true
            z: 100
            opacity: pipWin.controlsVisible ? 1.0 : 0.0
            visible: opacity > 0.005
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(0.03, 0.04, 0.06, 0.68) }
                GradientStop { position: 0.55; color: Qt.rgba(0.03, 0.04, 0.06, 0.28) }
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
            MouseArea {
                objectName: "pipTopDragHandle"
                anchors.fill: parent
                z: 101
                acceptedButtons: Qt.LeftButton
                cursorShape: (pressed && pipLayerBridge.layerShellActive) ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                onPressed: function(mouse) {
                    pipWin._userInteracted = true
                    if (pipLayerBridge.layerShellActive) {
                        var pt = mapToItem(pipFrame, mouse.x, mouse.y)
                        pipLayerBridge.beginDrag(pt.x, pt.y)
                    } else {
                        pipWin.startSystemMove()
                    }
                }
                onPositionChanged: function(mouse) {
                    if (pressed && pipLayerBridge.layerShellActive && pipLayerBridge.dragging) {
                        var pt = mapToItem(pipFrame, mouse.x, mouse.y)
                        if (pipLayerBridge.updateDrag(pt.x, pt.y)) {
                            pipWin._userPositioned = true
                            geometrySaveDebounce.restart()
                        }
                    }
                }
                onReleased: {
                    if (pipLayerBridge.dragging) {
                        if (pipLayerBridge.endDrag())
                            pipWin._userPositioned = true
                        pipWin.persistCurrentGeometry(true)
                        if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                            hoverHideTimer.restart()
                    }
                }
                onCanceled: {
                    if (pipLayerBridge.dragging) {
                        if (pipLayerBridge.endDrag())
                            pipWin._userPositioned = true
                        pipWin.persistCurrentGeometry(true)
                        if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                            hoverHideTimer.restart()
                    }
                }
                onDoubleClicked: {
                    if (pipLayerBridge.dragging)
                        pipLayerBridge.endDrag()
                    pipWin.requestAnimatedExit("return")
                }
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
                    Layout.preferredWidth: backToTabLabel.implicitWidth + 20
                    radius: 13
                    color: backMouse.pressed
                        ? Qt.rgba(1, 1, 1, 0.28)
                        : (backMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.20) : Qt.rgba(0.08, 0.09, 0.13, 0.64))
                    border.width: 1
                    border.color: Qt.rgba(1, 1, 1, backMouse.containsMouse ? 0.30 : 0.18)

                    Text {
                        id: backToTabLabel
                        anchors.centerIn: parent
                        text: qsTr("\u2190 Back to Tab")
                        color: "#F5F7FA"
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: backMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: pipWin.requestAnimatedExit("return")
                    }
                }

                Item { Layout.fillWidth: true }

                // Compact Auto-PiP toggle pill
                Rectangle {
                    id: autoPipToggleBtn
                    objectName: "pipAutoPipToggle"
                    Layout.preferredHeight: 26
                    Layout.preferredWidth: autoPipLabel.implicitWidth + 18
                    radius: 13
                    color: pipWin.autoPipEnabled
                        ? Theme.withA(Theme.workspaceAccent, autoPipToggleMouse.containsMouse ? 0.44 : 0.30)
                        : (autoPipToggleMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.20) : Qt.rgba(0.08, 0.09, 0.13, 0.64))
                    border.width: 1
                    border.color: pipWin.autoPipEnabled
                        ? Theme.withA(Theme.workspaceAccent, 0.72)
                        : Qt.rgba(1, 1, 1, 0.18)

                    Text {
                        id: autoPipLabel
                        anchors.centerIn: parent
                        text: qsTr("Auto-PiP")
                        color: pipWin.autoPipEnabled ? "#FFFFFF" : Qt.rgba(1, 1, 1, 0.78)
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

                // Crisp circular Close PiP button (stroked vector x)
                Rectangle {
                    id: closePipBtn
                    objectName: "pipCloseButton"
                    Layout.preferredWidth: 26
                    Layout.preferredHeight: 26
                    radius: 13
                    color: closePipMouse.pressed
                        ? Qt.rgba(0.95, 0.35, 0.35, 0.50)
                        : (closePipMouse.containsMouse ? Qt.rgba(0.95, 0.35, 0.35, 0.34) : Qt.rgba(0.08, 0.09, 0.13, 0.64))
                    border.width: 1
                    border.color: closePipMouse.containsMouse
                        ? Qt.rgba(1, 0.65, 0.65, 0.45)
                        : Qt.rgba(1, 1, 1, 0.18)

                    Shape {
                        anchors.centerIn: parent
                        width: 12
                        height: 12

                        ShapePath {
                            strokeWidth: 1.7
                            strokeColor: "#F5F7FA"
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            startX: 2.6; startY: 2.6
                            PathLine { x: 9.4; y: 9.4 }
                        }
                        ShapePath {
                            strokeWidth: 1.7
                            strokeColor: "#F5F7FA"
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            startX: 9.4; startY: 2.6
                            PathLine { x: 2.6; y: 9.4 }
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
        // Strictly rounded to bottomLeftRadius/bottomRightRadius = 12 so hovering NEVER paints square corners!
        Rectangle {
            id: bottomScrim
            objectName: "pipBottomOverlay"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 76
            topLeftRadius: 0
            topRightRadius: 0
            bottomLeftRadius: 12
            bottomRightRadius: 12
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
                    Layout.preferredWidth: pipWin.isLiveStream ? 0 : Math.max(32, implicitWidth)
                    visible: !pipWin.isLiveStream
                    horizontalAlignment: Text.AlignRight
                    text: pipWin.durationSec > 0
                        ? ("-" + pipWin.formatTime(Math.max(0, pipWin.durationSec - pipWin.effectivePositionSec)))
                        : "0:00"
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

                        Shape {
                            anchors.centerIn: parent
                            width: 14
                            height: 14
                            visible: !pipWin.isPlaying
                            ShapePath {
                                strokeWidth: 0
                                strokeColor: "transparent"
                                fillColor: "#FFFFFF"
                                startX: 3.6; startY: 2.0
                                PathLine { x: 12.2; y: 7.0 }
                                PathLine { x: 3.6; y: 12.0 }
                                PathLine { x: 3.6; y: 2.0 }
                            }
                        }

                        Row {
                            anchors.centerIn: parent
                            spacing: 3
                            visible: pipWin.isPlaying
                            Rectangle { width: 3; height: 12; radius: 1; color: "#FFFFFF" }
                            Rectangle { width: 3; height: 12; radius: 1; color: "#FFFFFF" }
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

                    Shape {
                        anchors.centerIn: parent
                        width: 14
                        height: 14
                        ShapePath {
                            strokeWidth: 1.3
                            strokeColor: pipWin.isMuted ? Qt.rgba(1, 1, 1, 0.55) : "#F5F7FA"
                            fillColor: pipWin.isMuted ? "transparent" : "#F5F7FA"
                            joinStyle: ShapePath.RoundJoin
                            startX: 2.0; startY: 5.2
                            PathLine { x: 4.5; y: 5.2 }
                            PathLine { x: 7.6; y: 2.8 }
                            PathLine { x: 7.6; y: 11.2 }
                            PathLine { x: 4.5; y: 8.8 }
                            PathLine { x: 2.0; y: 8.8 }
                            PathLine { x: 2.0; y: 5.2 }
                        }
                        ShapePath {
                            strokeWidth: 1.3
                            strokeColor: pipWin.isMuted ? "#F26D6D" : "#F5F7FA"
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            startX: pipWin.isMuted ? 9.5 : 9.8
                            startY: pipWin.isMuted ? 5.0 : 4.8
                            PathLine {
                                x: pipWin.isMuted ? 12.6 : 11.5
                                y: pipWin.isMuted ? 9.0 : 7.0
                            }
                        }
                        ShapePath {
                            strokeWidth: 1.3
                            strokeColor: pipWin.isMuted ? "#F26D6D" : "#F5F7FA"
                            fillColor: "transparent"
                            capStyle: ShapePath.RoundCap
                            startX: pipWin.isMuted ? 12.6 : 11.5
                            startY: pipWin.isMuted ? 5.0 : 7.0
                            PathLine {
                                x: pipWin.isMuted ? 9.5 : 9.8
                                y: pipWin.isMuted ? 9.0 : 9.2
                            }
                        }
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

        // Subtle glass framing rim drawn over the video (non-interactive)
        Rectangle {
            anchors.fill: parent
            z: 120
            radius: 12
            color: "transparent"
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.20)
            enabled: false
        }

        // ---- Frameless Wayland edge & corner resize handles ----
        component PipResizeHandle: MouseArea {
            required property int resizeEdges
            acceptedButtons: Qt.LeftButton
            onPressed: function(mouse) {
                pipWin._userInteracted = true
                if (pipLayerBridge.layerShellActive) {
                    var pt = mapToItem(pipFrame, mouse.x, mouse.y)
                    pipLayerBridge.beginResize(resizeEdges, pt.x, pt.y)
                } else {
                    pipWin.startSystemResize(resizeEdges)
                }
            }
            onPositionChanged: function(mouse) {
                if (pressed && pipLayerBridge.layerShellActive && pipLayerBridge.resizing) {
                    var pt = mapToItem(pipFrame, mouse.x, mouse.y)
                    if (pipLayerBridge.updateResize(pt.x, pt.y)) {
                        if (resizeEdges & (Qt.LeftEdge | Qt.TopEdge))
                            pipWin._userPositioned = true
                        geometrySaveDebounce.restart()
                    }
                }
            }
            onReleased: {
                if (pipLayerBridge.resizing) {
                    if (pipLayerBridge.endResize() && (resizeEdges & (Qt.LeftEdge | Qt.TopEdge)))
                        pipWin._userPositioned = true
                    pipWin.persistCurrentGeometry(true)
                    if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                        hoverHideTimer.restart()
                }
            }
            onCanceled: {
                if (pipLayerBridge.resizing) {
                    if (pipLayerBridge.endResize() && (resizeEdges & (Qt.LeftEdge | Qt.TopEdge)))
                        pipWin._userPositioned = true
                    pipWin.persistCurrentGeometry(true)
                    if (!pipPointerTracker.hovered && !pipWin.scrubDragging)
                        hoverHideTimer.restart()
                }
            }
        }

        PipResizeHandle {
            objectName: "pipResizeTopEdge"
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.leftMargin: 12; anchors.rightMargin: 12; height: 6; z: 130
            cursorShape: Qt.SizeVerCursor
            resizeEdges: Qt.TopEdge
        }
        PipResizeHandle {
            objectName: "pipResizeBottomEdge"
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.leftMargin: 12; anchors.rightMargin: 12; height: 6; z: 130
            cursorShape: Qt.SizeVerCursor
            resizeEdges: Qt.BottomEdge
        }
        PipResizeHandle {
            objectName: "pipResizeLeftEdge"
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.left: parent.left
            anchors.topMargin: 12; anchors.bottomMargin: 12; width: 6; z: 130
            cursorShape: Qt.SizeHorCursor
            resizeEdges: Qt.LeftEdge
        }
        PipResizeHandle {
            objectName: "pipResizeRightEdge"
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.right: parent.right
            anchors.topMargin: 12; anchors.bottomMargin: 12; width: 6; z: 130
            cursorShape: Qt.SizeHorCursor
            resizeEdges: Qt.RightEdge
        }
        PipResizeHandle {
            objectName: "pipResizeTopLeftCorner"
            anchors.left: parent.left; anchors.top: parent.top; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeFDiagCursor
            resizeEdges: Qt.TopEdge | Qt.LeftEdge
        }
        PipResizeHandle {
            objectName: "pipResizeTopRightCorner"
            anchors.right: parent.right; anchors.top: parent.top; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeBDiagCursor
            resizeEdges: Qt.TopEdge | Qt.RightEdge
        }
        PipResizeHandle {
            objectName: "pipResizeBottomLeftCorner"
            anchors.left: parent.left; anchors.bottom: parent.bottom; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeBDiagCursor
            resizeEdges: Qt.BottomEdge | Qt.LeftEdge
        }
        PipResizeHandle {
            objectName: "pipResizeBottomRightCorner"
            anchors.right: parent.right; anchors.bottom: parent.bottom; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeFDiagCursor
            resizeEdges: Qt.BottomEdge | Qt.RightEdge
        }
    }
}
