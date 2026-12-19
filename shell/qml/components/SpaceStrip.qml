import QtQuick
import Ravel.Shell

// RAV-76 / RAV-53 item 4 (Q7: B, Arc's full-width pager).
// Fixed viewport at the sidebar's content column; hosts the live SidebarList as the active page
// and creates lightweight snapshots ONLY for pages on screen during a switch (leaving, intermediate
// on a jump, or live neighbour during a swipe).
//
// Invariants enforced here and checked per-frame by --verify-motion / --record-motion:
//  1. At rest: active page sits at x === 0 inside the content column, layer is OFF, clip is OFF
//     (so ActiveRowPill's halo is never cut at the sides; SidebarList's tabListClip clips top/bottom).
//  2. While moving: viewport clips to the content column and runs shaders/spaceviewport.frag
//     (8 px corner radius + moving-only left/right edge feather = min(16, lead)).
//  3. Every page x is snapped to whole device pixels (Math.round(raw * dpr) / dpr).
//  4. Slivers (< 24 px visible) have opacity 0, ramping linearly to 1 at 80 px.
//  5. Reduced motion: 120 ms cross-fade, no horizontal slide. Off: instant.
//  6. Swipe: live neighbour 1 page away, 1:1 tracking, 0.15 rubber band past ends, tint blends with
//     swipe progress, and release settles on Arc's critically damped spring (omega = 2*pi/0.205,
//     zeta = 1.0) preserving finger velocity.
Item {
    id: strip
    objectName: "spaceStrip"

    property var tabManager: null
    property Item activeListItem: null
    default property alias activePageContent: activePageSlot.data

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    property bool _shaderFailed: false
    readonly property bool useSoftwareScrims: isSoftwareRenderer || _shaderFailed
    readonly property real dpr: (Window.window && Window.window.devicePixelRatio > 0)
        ? Window.window.devicePixelRatio : 1.0
    // Full sidebar-wide page pitch: content column + left & right sidebar insets (308 px at default).
    readonly property real viewportWidth: Math.max(1, width)
    readonly property real pagePitch: Math.max(1, viewportWidth + 2 * Theme.sidebarPadX)

    // Strip state (in page units: 0, 1, 2, ...).
    property real position: 0.0
    property int activeIndex: 0
    property int targetIndex: 0
    property bool moving: false
    property bool _layerHold: false
    property bool swiping: false
    property bool reducedCrossFading: false
    property real reducedProgress: 1.0
    property bool _pendingStart: false
    property bool _swipeCommitting: false
    property int _swipeAnchorIndex: 0
    property string _swipeAnchorWsId: ""
    property color _swipeAnchorAccent: Theme.workspaceAccent
    property real _swipeRawDeltaPx: 0.0
    property real _swipeVelocityPagesPerSec: 0.0
    property string _lastWsId: ""
    property int _lastWsIndex: 0
    property color _lastWsAccent: Theme.workspaceAccent
    property var _auxPagesData: []

    // Swipe tint blending exposed to Sidebar -> ChromeHost -> Main -> Theme.
    readonly property bool swipeTintActive: swiping && _swipeNeighbourIndex >= 0 && _swipeNeighbourIndex !== _swipeAnchorIndex
    readonly property int _swipeNeighbourIndex: {
        if (!swiping || pagerSpaces.count <= 1)
            return -1
        var d = position - _swipeAnchorIndex
        if (d > 0.0001 && _swipeAnchorIndex + 1 < pagerSpaces.count)
            return _swipeAnchorIndex + 1
        if (d < -0.0001 && _swipeAnchorIndex - 1 >= 0)
            return _swipeAnchorIndex - 1
        return -1
    }
    readonly property color swipeTintColor: {
        if (!swipeTintActive)
            return tabManager ? tabManager.activeWorkspaceAccent : Theme.accent
        var nb = spaceInfoAt(_swipeNeighbourIndex)
        var cA = _swipeAnchorAccent
        var cB = nb ? nb.accent : cA
        var u = Math.max(0.0, Math.min(1.0, Math.abs(position - _swipeAnchorIndex)))
        return Qt.rgba(cA.r + (cB.r - cA.r) * u,
                       cA.g + (cB.g - cA.g) * u,
                       cA.b + (cB.b - cA.b) * u,
                       1.0)
    }

    // Distance (px) governing the moving-only edge feather.
    readonly property real leadPx: {
        if (!moving || reducedCrossFading || Motion.reducedMotion)
            return 0.0
        if (swiping)
            return Math.abs(position - Math.round(position)) * pagePitch
        return Math.abs(targetIndex - position) * pagePitch
    }
    readonly property real featherPx: (moving && !reducedCrossFading && !Motion.reducedMotion)
        ? Math.min(Motion.pagerFeatherPx, leadPx)
        : 0.0

    // Critically damped velocity-preserving settle parameters (Arc: response 0.205 s, zeta 1.0).
    readonly property real _springOmega: (2.0 * Math.PI) / 0.205
    property real _velStartPos: 0.0
    property real _velTargetPos: 0.0
    property real _velInitV: 0.0
    property real _velElapsedMs: 0.0
    property int _velDurationMs: 277

    on_VelElapsedMsChanged: {
        if (!velSettleAnim.running)
            return
        var t = _velElapsedMs / 1000.0
        var d0 = _velStartPos - _velTargetPos
        var w = _springOmega
        strip.position = _velTargetPos + (d0 + (_velInitV + w * d0) * t) * Math.exp(-w * t)
    }

    function snapPx(rawX) {
        return Math.round(rawX * dpr) / dpr
    }

    function sliverOpacity(pageX) {
        var absX = Math.abs(pageX)
        if (absX >= pagePitch)
            return 0.0
        var vis = viewportWidth - absX
        var span = Math.max(1.0, Motion.pagerSliverFullPx - Motion.pagerSliverHidePx)
        return Math.max(0.0, Math.min(1.0, (vis - Motion.pagerSliverHidePx) / span))
    }

    WorkspacesModel {
        id: pagerSpaces
        tabManager: strip.tabManager
    }

    function spaceIndexForId(wsId) {
        if (!wsId || wsId.length === 0)
            return -1
        for (var i = 0; i < pagerSpaces.count; ++i) {
            var mi = pagerSpaces.index(i, 0)
            if (String(pagerSpaces.data(mi, WorkspacesModel.WorkspaceIdRole) || "") === wsId)
                return i
        }
        return -1
    }

    function spaceInfoAt(idx) {
        if (idx < 0 || idx >= pagerSpaces.count)
            return null
        var mi = pagerSpaces.index(idx, 0)
        return {
            index: idx,
            workspaceId: String(pagerSpaces.data(mi, WorkspacesModel.WorkspaceIdRole) || ""),
            accent: pagerSpaces.data(mi, WorkspacesModel.AccentRole) || Theme.accent
        }
    }

    function syncInitialWorkspace() {
        if (!tabManager)
            return
        var curId = String(tabManager.activeWorkspaceId || "")
        var idx = spaceIndexForId(curId)
        if (idx < 0)
            idx = 0
        _lastWsId = curId
        _lastWsIndex = idx
        _lastWsAccent = tabManager.activeWorkspaceAccent
        activeIndex = idx
        targetIndex = idx
        position = idx
        moving = false
        _layerHold = false
        swiping = false
        reducedCrossFading = false
        reducedProgress = 1.0
        _pendingStart = false
        _auxPagesData = []
    }

    Component.onCompleted: syncInitialWorkspace()
    onTabManagerChanged: syncInitialWorkspace()

    function _stopAllAnims() {
        pendingStartFallbackTimer.stop()
        pickAnim.stop()
        velSettleAnim.stop()
        reducedFadeAnim.stop()
        _pendingStart = false
    }

    function _finishTransition() {
        _stopAllAnims()
        // Re-derive index from the current workspace ID so a Space reorder or deletion mid-slide
        // never leaves stale indices for the next switch.
        var resolvedIdx = strip.targetIndex
        if (strip.tabManager) {
            var curId = String(strip.tabManager.activeWorkspaceId || "")
            if (curId.length > 0) {
                strip._lastWsId = curId
                strip._lastWsAccent = strip.tabManager.activeWorkspaceAccent
                var found = strip.spaceIndexForId(curId)
                if (found >= 0)
                    resolvedIdx = found
            }
        }
        strip._lastWsIndex = resolvedIdx
        strip.targetIndex = resolvedIdx
        strip.position = resolvedIdx
        strip.activeIndex = resolvedIdx
        strip.moving = false
        strip.swiping = false
        strip.reducedCrossFading = false
        strip.reducedProgress = 1.0
        // Defer releasing the offscreen viewport layer and destroying auxiliary SpacePagerPages
        // until after the final animation tick so multi-Space jump teardown never stalls the last
        // composited frame (RAV-76).
        if (strip._auxPagesData.length > 0 || strip._layerHold) {
            Qt.callLater(function() {
                if (strip && !strip.moving && !strip.swiping) {
                    if (strip._auxPagesData.length > 0)
                        strip._auxPagesData = []
                    strip._layerHold = false
                }
            })
        }
    }

    function _buildAuxPages(fromIdx, toIdx, leavingContentY, snapshot) {
        var pages = []
        var lo = Math.min(fromIdx, toIdx)
        var hi = Math.max(fromIdx, toIdx)
        for (var i = lo; i <= hi; ++i) {
            if (i === toIdx)
                continue
            var info = spaceInfoAt(i)
            if (!info || info.workspaceId.length === 0)
                continue
            var lastTab = tabManager ? tabManager.workspaceLastActiveTabId(info.workspaceId) : -1
            pages.push({
                pageIndex: i,
                workspaceId: info.workspaceId,
                accent: info.accent,
                activeTabId: lastTab,
                initialContentY: (i === fromIdx) ? leavingContentY : 0,
                snapshotMode: snapshot
            })
        }
        return pages
    }

    function _beginSlideAfterLayout() {
        pendingStartFallbackTimer.stop()
        if (!strip._pendingStart || !strip.moving || strip.swiping)
            return
        strip._pendingStart = false
        if (strip.activeListItem && strip.activeListItem.rescanActivePill)
            strip.activeListItem.rescanActivePill()
        if (Motion.springPager <= 0 || Math.abs(strip.targetIndex - strip.position) < 0.0001) {
            strip._finishTransition()
            return
        }
        pickAnim.from = strip.position
        pickAnim.to = strip.targetIndex
        pickAnim.duration = Motion.springPager
        pickAnim.start()
    }

    function _startVelocitySettle(targetIdx, velocityPagesPerSec) {
        _stopAllAnims()
        strip.swiping = false
        strip.targetIndex = targetIdx
        strip.reducedCrossFading = false
        strip.reducedProgress = 1.0

        var d0 = strip.position - targetIdx
        if (Motion.reducedMotion || Motion.springPager <= 0
                || (Math.abs(d0) < 0.0005 && Math.abs(velocityPagesPerSec) < 0.01)) {
            strip._finishTransition()
            return
        }
        strip.moving = true
        strip._layerHold = true
        strip._velStartPos = strip.position
        strip._velTargetPos = targetIdx
        strip._velInitV = velocityPagesPerSec
        // Settle time: at least Motion.springPager (277 ms); extend slightly if high initial speed
        // needs extra time to decay below 0.0005 pages (< 0.15 px).
        var w = strip._springOmega
        var durMs = Motion.springPager
        for (var probeMs = Motion.springPager; probeMs <= 420; probeMs += 10) {
            var t = probeMs / 1000.0
            var rem = Math.abs((d0 + (velocityPagesPerSec + w * d0) * t) * Math.exp(-w * t))
            durMs = probeMs
            if (rem < 0.0005)
                break
        }
        strip._velDurationMs = durMs
        strip._velElapsedMs = 0.0
        velSettleAnim.from = 0.0
        velSettleAnim.to = durMs
        velSettleAnim.duration = durMs
        velSettleAnim.start()
    }

    // ---- Swipe API (called by Sidebar's WheelHandler and MotionHarness) ----
    function beginSwipe() {
        if (!tabManager || pagerSpaces.count <= 1)
            return false
        if (swiping)
            return true
        _stopAllAnims()
        var curId = String(tabManager.activeWorkspaceId || "")
        var curIdx = spaceIndexForId(curId)
        if (curIdx < 0)
            return false
        _swipeAnchorIndex = curIdx
        _swipeAnchorWsId = curId
        _swipeAnchorAccent = tabManager.activeWorkspaceAccent
        _swipeRawDeltaPx = 0.0
        _swipeVelocityPagesPerSec = 0.0
        activeIndex = curIdx
        targetIndex = curIdx
        position = curIdx
        swiping = true
        moving = !Motion.reducedMotion
        _layerHold = !Motion.reducedMotion
        reducedCrossFading = false
        reducedProgress = 1.0
        _auxPagesData = []
        return true
    }

    // deltaPx: finger/wheel pixel delta (+ right -> reveal prev Space, - left -> reveal next Space).
    function updateSwipe(deltaPx, dtMs) {
        if (!swiping && !beginSwipe())
            return
        if (!tabManager || pagerSpaces.count <= 1)
            return

        _swipeRawDeltaPx += deltaPx
        var rawPages = -_swipeRawDeltaPx / pagePitch
        var maxIdx = pagerSpaces.count - 1
        var unclamped = _swipeAnchorIndex + rawPages
        var nextPos = unclamped

        // Rubber band 0.15 past ends (Ardia, item 4 spec).
        if (unclamped < 0) {
            nextPos = Math.max(-0.25, unclamped * 0.15)
        } else if (unclamped > maxIdx) {
            nextPos = maxIdx + Math.min(0.25, (unclamped - maxIdx) * 0.15)
        } else {
            // Clamp single swipe gesture to ±1 neighbour page.
            nextPos = Math.max(_swipeAnchorIndex - 1.0, Math.min(_swipeAnchorIndex + 1.0, unclamped))
        }

        if (dtMs !== undefined && dtMs > 0.5) {
            var instVel = (nextPos - strip.position) / (dtMs / 1000.0)
            _swipeVelocityPagesPerSec = _swipeVelocityPagesPerSec * 0.55 + instVel * 0.45
        }

        if (Motion.reducedMotion) {
            // Reduced motion: track threshold internally, no horizontal page slide.
            strip.position = _swipeAnchorIndex
            return
        }

        strip.position = nextPos
        strip.moving = true
        strip._layerHold = true

        // Ensure the neighbour page on the revealed side is drawn live 1 page away.
        var nbIdx = _swipeNeighbourIndex
        var hasNb = _auxPagesData.length === 1 && _auxPagesData[0].pageIndex === nbIdx
        if (nbIdx >= 0 && !hasNb) {
            var info = spaceInfoAt(nbIdx)
            if (info && info.workspaceId.length > 0) {
                var lastTab = tabManager.workspaceLastActiveTabId(info.workspaceId)
                _auxPagesData = [{
                    pageIndex: nbIdx,
                    workspaceId: info.workspaceId,
                    accent: info.accent,
                    activeTabId: lastTab,
                    initialContentY: 0,
                    snapshotMode: false
                }]
            }
        } else if (nbIdx < 0 && _auxPagesData.length > 0) {
            _auxPagesData = []
        }
    }

    function endSwipe(overrideVelocityPagesPerSec) {
        var vel = (overrideVelocityPagesPerSec !== undefined && isFinite(overrideVelocityPagesPerSec))
            ? Number(overrideVelocityPagesPerSec)
            : _swipeVelocityPagesPerSec
        _endSwipeImpl(vel)
    }

    function endSwipeWithIdle(idleMs) {
        var vel = _swipeVelocityPagesPerSec
        if (idleMs !== undefined && idleMs > 0)
            vel *= Math.exp(-idleMs / 60.0)
        _endSwipeImpl(vel)
    }

    function _endSwipeImpl(vel) {
        if (!swiping)
            return
        var anchor = _swipeAnchorIndex
        var maxIdx = pagerSpaces.count - 1
        var rawPages = -_swipeRawDeltaPx / pagePitch
        var deltaPages = Motion.reducedMotion ? rawPages : (strip.position - anchor)

        // Commit rule (Cra / item 4 spec): past half a page OR flick over 0.8 pages/s.
        var nextTarget = anchor
        if (anchor < maxIdx && (deltaPages > 0.5 || (vel > 0.8 && deltaPages > 0.01)))
            nextTarget = anchor + 1
        else if (anchor > 0 && (deltaPages < -0.5 || (vel < -0.8 && deltaPages < -0.01)))
            nextTarget = anchor - 1

        if (nextTarget !== anchor && tabManager) {
            if (Motion.reducedMotion) {
                swiping = false
                tabManager.switchWorkspaceByIndex(nextTarget)
                return
            }
            var leavingY = (activeListItem && activeListItem.currentScrollY) ? activeListItem.currentScrollY() : 0
            var fromInfo = spaceInfoAt(anchor)

            _swipeCommitting = true
            tabManager.switchWorkspaceByIndex(nextTarget)
            _swipeCommitting = false

            if (activeListItem && activeListItem.prepareForSpaceArrival)
                activeListItem.prepareForSpaceArrival()

            _lastWsId = String(tabManager.activeWorkspaceId || "")
            _lastWsIndex = nextTarget
            _lastWsAccent = tabManager.activeWorkspaceAccent
            activeIndex = nextTarget
            if (fromInfo) {
                var fromTab = tabManager.workspaceLastActiveTabId(fromInfo.workspaceId)
                _auxPagesData = [{
                    pageIndex: anchor,
                    workspaceId: fromInfo.workspaceId,
                    accent: fromInfo.accent,
                    activeTabId: fromTab,
                    initialContentY: leavingY,
                    snapshotMode: true
                }]
            }
            _startVelocitySettle(nextTarget, vel)
        } else {
            if (Motion.reducedMotion) {
                _finishTransition()
                return
            }
            _startVelocitySettle(anchor, vel)
        }
    }

    // ---- Workspace switch handler (pick, dot click, keyboard shortcut, jump) ----
    Connections {
        target: strip.tabManager
        ignoreUnknownSignals: true
        function onActiveWorkspaceChanged() {
            if (!strip.tabManager || strip._swipeCommitting)
                return
            var nextWsId = String(strip.tabManager.activeWorkspaceId || "")
            if (nextWsId.length === 0 || nextWsId === strip._lastWsId)
                return

            var nextIdx = strip.spaceIndexForId(nextWsId)
            var prevWsId = strip._lastWsId
            var prevIdx = strip._lastWsIndex
            var leavingY = (strip.activeListItem && strip.activeListItem.currentScrollY)
                ? strip.activeListItem.currentScrollY() : 0

            strip._lastWsId = nextWsId
            strip._lastWsAccent = strip.tabManager.activeWorkspaceAccent

            if (strip.activeListItem && strip.activeListItem.prepareForSpaceArrival)
                strip.activeListItem.prepareForSpaceArrival()

            // Workspace not in the visible pager (e.g., hidden Automation Space): snap cleanly
            // rather than falling back to a raw index that includes hidden Spaces.
            if (nextIdx < 0) {
                strip._finishTransition()
                return
            }
            strip._lastWsIndex = nextIdx

            // First init, same index, invisible strip, or Motion Off -> instant snap.
            if (prevWsId.length === 0 || prevIdx === nextIdx || !strip.visible || strip.width <= 1 || !Motion.fadesAllowed) {
                strip.targetIndex = nextIdx
                strip._finishTransition()
                return
            }

            // Reduced motion: 120 ms cross-fade, no horizontal slide.
            if (Motion.reducedMotion) {
                strip._stopAllAnims()
                strip.swiping = false
                strip.activeIndex = nextIdx
                strip.targetIndex = nextIdx
                strip.position = nextIdx
                strip.reducedCrossFading = true
                strip.reducedProgress = 0.0
                strip.moving = true
                var prevInfo = strip.spaceInfoAt(prevIdx)
                if (prevInfo && prevInfo.workspaceId.length > 0) {
                    strip._auxPagesData = [{
                        pageIndex: nextIdx, // sits at x = 0 during cross-fade
                        workspaceId: prevInfo.workspaceId,
                        accent: prevInfo.accent,
                        activeTabId: strip.tabManager.workspaceLastActiveTabId(prevInfo.workspaceId),
                        initialContentY: leavingY,
                        snapshotMode: true
                    }]
                } else {
                    strip._auxPagesData = []
                }
                reducedFadeAnim.duration = Motion.fade(Motion.reducedFade)
                reducedFadeAnim.restart()
                return
            }

            // Full motion: Arc full-width pager (item 4).
            var wasMoving = strip.moving && !strip.reducedCrossFading
            var startPos = wasMoving ? strip.position : prevIdx
            var spanFrom = wasMoving
                ? (nextIdx > startPos ? Math.floor(startPos) : Math.ceil(startPos))
                : prevIdx
            strip._stopAllAnims()
            strip.swiping = false
            strip.reducedCrossFading = false
            strip.reducedProgress = 1.0
            strip.activeIndex = nextIdx
            strip.targetIndex = nextIdx
            strip.position = startPos
            strip._auxPagesData = strip._buildAuxPages(spanFrom, nextIdx, leavingY, true)
            strip.moving = true
            strip._layerHold = true
            // Wait until the arriving page's delegates are built and its first frame syncs
            // before starting the slide (Cra's beginSpaceSettle). On a mid-slide interrupt,
            // resume immediately via Qt.callLater so rapid switches don't freeze a frame.
            strip._pendingStart = true
            if (wasMoving || !strip.Window.window || !strip.Window.window.visible)
                Qt.callLater(strip._beginSlideAfterLayout)
            else
                pendingStartFallbackTimer.restart()
        }

        function onWorkspacesChanged() {
            strip._syncActiveIndexToModel()
        }
    }

    function _syncActiveIndexToModel() {
        if (!strip.tabManager || strip.moving || strip.swiping)
            return
        var curId = String(strip.tabManager.activeWorkspaceId || "")
        var idx = strip.spaceIndexForId(curId)
        if (idx >= 0 && (idx !== strip.activeIndex || idx !== strip._lastWsIndex || Math.abs(strip.position - idx) > 0.0001)) {
            strip._lastWsIndex = idx
            strip.activeIndex = idx
            strip.targetIndex = idx
            strip.position = idx
        }
    }

    Connections {
        target: pagerSpaces
        function onModelReset() {
            strip._syncActiveIndexToModel()
        }
        function onRowsMoved() {
            strip._syncActiveIndexToModel()
        }
    }

    Timer {
        id: pendingStartFallbackTimer
        interval: 25
        repeat: false
        onTriggered: strip._beginSlideAfterLayout()
    }

    Connections {
        target: Motion
        function onModeChanged() {
            if (strip.moving && (Motion.reducedMotion || !Motion.fadesAllowed))
                strip._finishTransition()
        }
    }

    Connections {
        target: strip.Window.window
        enabled: strip._pendingStart
        function onAfterAnimating() {
            if (strip._pendingStart)
                Qt.callLater(strip._beginSlideAfterLayout)
        }
    }

    NumberAnimation {
        id: pickAnim
        objectName: "spacePagerPickAnim"
        target: strip
        property: "position"
        duration: Motion.springPager
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.criticalCurve
        onStopped: {
            if (strip.moving && !strip.swiping && !strip._pendingStart && !velSettleAnim.running && !reducedFadeAnim.running)
                strip._finishTransition()
        }
    }

    NumberAnimation {
        id: velSettleAnim
        objectName: "spacePagerSwipeSettleAnim"
        target: strip
        property: "_velElapsedMs"
        easing.type: Easing.Linear
        onStopped: {
            if (strip.moving && !strip.swiping && !pickAnim.running && !reducedFadeAnim.running)
                strip._finishTransition()
        }
    }

    NumberAnimation {
        id: reducedFadeAnim
        objectName: "spacePagerReducedFadeAnim"
        target: strip
        property: "reducedProgress"
        from: 0.0
        to: 1.0
        duration: Motion.fade(Motion.reducedFade)
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
        onStopped: {
            if (strip.reducedCrossFading)
                strip._finishTransition()
        }
    }

    // Introspection for --verify-motion / --record-motion trace checks (item 4 #7).
    function traceSnapshot() {
        var pages = []
        pages.push({
            index: strip.activeIndex,
            workspaceId: strip._lastWsId,
            x: activePageSlot.x,
            opacity: activePageSlot.opacity,
            visible: activePageSlot.visible,
            isActive: true
        })
        for (var i = 0; i < auxRepeater.count; ++i) {
            var it = auxRepeater.itemAt(i)
            if (!it)
                continue
            pages.push({
                index: it.pageIndex,
                workspaceId: it.workspaceId,
                x: it.x,
                opacity: it.opacity,
                visible: it.visible,
                isActive: false
            })
        }
        return {
            moving: strip.moving,
            swiping: strip.swiping,
            reducedCrossFading: strip.reducedCrossFading,
            position: strip.position,
            activeIndex: strip.activeIndex,
            targetIndex: strip.targetIndex,
            viewportWidth: strip.viewportWidth,
            pagePitch: strip.pagePitch,
            dpr: strip.dpr,
            leadPx: strip.leadPx,
            featherPx: strip.featherPx,
            layerEnabled: viewport.layer.enabled,
            layerHold: strip._layerHold,
            pages: pages
        }
    }

    Component {
        id: spaceViewportShaderEffect
        ShaderEffect {
            readonly property size itemSize: Qt.size(Math.max(1, viewport.width), Math.max(1, viewport.height))
            readonly property real radius: Theme.radiusRow
            readonly property real featherPx: strip.featherPx
            fragmentShader: "qrc:/ravel/shaders/spaceviewport.frag.qsb"
            onStatusChanged: {
                if (status === ShaderEffect.Error)
                    strip._shaderFailed = true
            }
        }
    }

    // Fixed viewport at the content column. Never moves.
    // At rest: clip = false and layer = false so ActiveRowPill's glow stays unclipped.
    // While moving: clip = true and layer is enabled. On GPU it runs shaders/spaceviewport.frag
    // (8 px corners + 16 px moving-only edge feather); on QSGSoftwareRenderer (offscreen tests &
    // clips) or shader load error, layer.effect drops to null so QQuickShape icons stay strictly
    // clipped inside the viewport while edge-feather scrims mirror the shader's 16 px feather.
    Item {
        id: viewport
        objectName: "spaceStripViewport"
        anchors.fill: parent
        clip: strip.moving || strip._layerHold

        layer.enabled: (strip.moving || strip._layerHold) && !strip.reducedCrossFading && !Motion.reducedMotion && Motion.fadesAllowed
        layer.smooth: true
        layer.effect: strip.useSoftwareScrims ? null : spaceViewportShaderEffect

        // Auxiliary pages (leaving snapshot, intermediate jump snapshots, or live swipe neighbour).
        Repeater {
            id: auxRepeater
            model: strip._auxPagesData

            delegate: SpacePagerPage {
                id: auxPage
                required property var modelData
                objectName: "spacePagerAuxPage_" + modelData.pageIndex
                tabManager: strip.tabManager
                workspaceId: modelData.workspaceId
                pageIndex: modelData.pageIndex
                activeTabId: modelData.activeTabId
                spaceAccent: modelData.accent
                initialContentY: modelData.initialContentY
                snapshotMode: modelData.snapshotMode
                width: viewport.width
                height: viewport.height
                y: 0
                x: strip.reducedCrossFading ? 0 : strip.snapPx((pageIndex - strip.position) * strip.pagePitch)
                opacity: !strip.moving ? 0.0 : (strip.reducedCrossFading ? (1.0 - strip.reducedProgress) : strip.sliverOpacity(x))
                // Keep visible=true while aux pages exist so Qt Quick never destroys and rebuilds
                // entire SpacePagerPage scene-graph subtrees mid-slide when opacity crosses 0;
                // opacity=0 already culls rendering and Qt.callLater clears _auxPagesData at rest.
                visible: true
                enabled: false
            }
        }

        // Live arriving / resting SidebarList page.
        Item {
            id: activePageSlot
            objectName: "spacePagerActivePage"
            width: viewport.width
            height: viewport.height
            y: 0
            x: (strip.moving && !strip.reducedCrossFading)
                ? strip.snapPx((strip.activeIndex - strip.position) * strip.pagePitch)
                : 0
            opacity: strip.reducedCrossFading
                ? strip.reducedProgress
                : (strip.moving ? strip.sliverOpacity(x) : 1.0)
            // Keep visible=true so the arriving SidebarList polishes & creates its delegates on the
            // very first frame before the slide starts (opacity=0 already hides slivers completely).
            visible: true
        }
    }

    // Software-renderer fallback for the moving-only left/right edge feather (mirrors
    // spaceviewport.frag on GPU when running offscreen under QSGSoftwareRenderer).
    readonly property color _softwareBackdropColor: Qt.tint(Theme.glass, Theme.workspaceTint)

    Rectangle {
        visible: strip.useSoftwareScrims && strip.featherPx > 0.5
        z: 10
        enabled: false
        x: 0
        y: 0
        width: Math.min(strip.width * 0.5, Math.ceil(strip.featherPx))
        height: strip.height
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: strip._softwareBackdropColor }
            GradientStop { position: 1.0; color: Theme.withA(strip._softwareBackdropColor, 0.0) }
        }
    }

    Rectangle {
        visible: strip.useSoftwareScrims && strip.featherPx > 0.5
        z: 10
        enabled: false
        x: strip.width - width
        y: 0
        width: Math.min(strip.width * 0.5, Math.ceil(strip.featherPx))
        height: strip.height
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: Theme.withA(strip._softwareBackdropColor, 0.0) }
            GradientStop { position: 1.0; color: strip._softwareBackdropColor }
        }
    }
}
