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
    // RAV-108: Bounded LRU cache of pre-built SpacePagerPage instances (max 4: current + neighbours
    // + recently visited), paused at 0 CPU / 0 GPU FBO when idle, plus a tiny reusable stand-in
    // pool for uncached intermediate pages on multi-Space jumps.
    readonly property int _maxCachedPages: 4
    property int _cacheUseClock: 0
    property var _pageCache: []       // [{ wsId, item, lastUsed }]
    property var _activeAuxItems: []  // items participating in the active transition (for traceSnapshot)
    property var _standInPool: []     // reusable lightweight stand-in items for uncached jump pages
    property var _warmQueue: []       // workspaceIds queued for incremental idle warming
    property bool _usingArrivingProxy: false
    property var _arrivingProxyItem: null
    property bool _destroyed: false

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
        _clearArrivingProxy(true)
        _parkActiveAuxPages()
        _scheduleIdleWarm()
    }

    Component.onCompleted: syncInitialWorkspace()
    onWidthChanged: {
        if (width > 1 && _pageCache.length === 0 && !moving && !swiping)
            _scheduleIdleWarm()
    }
    onTabManagerChanged: {
        releaseCachedPages()
        syncInitialWorkspace()
    }
    Component.onDestruction: {
        _destroyed = true
        warmTimer.stop()
        _destroyAllCachedPages()
    }

    function _canUseArrivingProxy() {
        return strip.activeListItem !== null
            && typeof strip.activeListItem.beginDeferredSpaceArrival === "function"
            && strip.tabManager !== null
            && RavelConfig.newTabPosition !== "top"
            && !strip.tabManager.pinnedCollapsed
            && strip.tabManager.startPageState !== "draft"
    }

    function _clearArrivingProxy(commitLiveList) {
        if (commitLiveList && strip.activeListItem && strip.activeListItem.finishDeferredSpaceArrival)
            strip.activeListItem.finishDeferredSpaceArrival()
        strip._usingArrivingProxy = false
        if (strip._arrivingProxyItem) {
            strip._arrivingProxyItem.isArrivingProxy = false
            if (strip._arrivingProxyItem.parkIdle)
                strip._arrivingProxyItem.parkIdle()
            strip._arrivingProxyItem = null
        }
    }

    function _activateArrivingProxy(wsId, pageIdx, activeTabId, accent) {
        var hit = _findCachedEntry(wsId)
        if (!hit || !hit.item)
            return false
        if (_arrivingProxyItem && _arrivingProxyItem !== hit.item) {
            _arrivingProxyItem.isArrivingProxy = false
            if (_arrivingProxyItem.parkIdle)
                _arrivingProxyItem.parkIdle()
        }
        _cacheUseClock += 1
        hit.lastUsed = _cacheUseClock
        _usingArrivingProxy = true
        _arrivingProxyItem = hit.item
        if (strip.activeListItem && strip.activeListItem.beginDeferredSpaceArrival)
            strip.activeListItem.beginDeferredSpaceArrival()
        hit.item.isArrivingProxy = true
        hit.item.objectName = "spacePagerArrivingProxy"
        hit.item.prepareForDisplay(pageIdx, activeTabId, 0, true, accent)
        return true
    }

    function _parkActiveAuxPages() {
        for (var i = 0; i < _activeAuxItems.length; ++i) {
            var it = _activeAuxItems[i]
            if (it && it !== _arrivingProxyItem && it.parkIdle)
                it.parkIdle()
        }
        _activeAuxItems = []
    }

    function _destroyAllCachedPages() {
        _clearArrivingProxy(false)
        _parkActiveAuxPages()
        for (var i = 0; i < _pageCache.length; ++i) {
            if (_pageCache[i] && _pageCache[i].item)
                _pageCache[i].item.destroy()
        }
        _pageCache = []
        for (var j = 0; j < _standInPool.length; ++j) {
            if (_standInPool[j])
                _standInPool[j].destroy()
        }
        _standInPool = []
        _warmQueue = []
    }

    // Release idle cached pages (e.g. when window hides or under memory pressure).
    function releaseCachedPages() {
        warmTimer.stop()
        _warmQueue = []
        var activeSet = {}
        if (_arrivingProxyItem && _arrivingProxyItem.workspaceId)
            activeSet[_arrivingProxyItem.workspaceId] = true
        for (var i = 0; i < _activeAuxItems.length; ++i) {
            var act = _activeAuxItems[i]
            if (act && act.workspaceId)
                activeSet[act.workspaceId] = true
        }
        var kept = []
        for (var j = 0; j < _pageCache.length; ++j) {
            var entry = _pageCache[j]
            if (!entry || !entry.item)
                continue
            if (activeSet[entry.wsId]) {
                kept.push(entry)
            } else {
                entry.item.parkIdle()
                entry.item.destroy()
            }
        }
        _pageCache = kept
        var keptStandIns = []
        for (var k = 0; k < _standInPool.length; ++k) {
            var st = _standInPool[k]
            if (!st)
                continue
            if (st.cacheActive)
                keptStandIns.push(st)
            else
                st.destroy()
        }
        _standInPool = keptStandIns
    }

    function _evictDeletedWorkspaces() {
        if (!tabManager || _pageCache.length === 0)
            return
        var activeItems = _activeAuxItems
        var kept = []
        for (var i = 0; i < _pageCache.length; ++i) {
            var entry = _pageCache[i]
            if (!entry || !entry.item)
                continue
            var inUse = (entry.item === _arrivingProxyItem) || activeItems.indexOf(entry.item) >= 0
            if (!inUse && spaceIndexForId(entry.wsId) < 0) {
                entry.item.parkIdle()
                entry.item.destroy()
            } else {
                kept.push(entry)
            }
        }
        _pageCache = kept
    }

    function _findCachedEntry(wsId) {
        for (var i = 0; i < _pageCache.length; ++i) {
            if (_pageCache[i] && _pageCache[i].wsId === wsId && _pageCache[i].item)
                return _pageCache[i]
        }
        return null
    }

    function _obtainCachedPage(wsId, reservedWsIds) {
        var existing = _findCachedEntry(wsId)
        if (existing) {
            _cacheUseClock += 1
            existing.lastUsed = _cacheUseClock
            return existing.item
        }
        if (_pageCache.length < _maxCachedPages) {
            var created = pagerPageComponent.createObject(viewport, {
                tabManager: strip.tabManager,
                workspaceId: wsId
            })
            if (!created)
                return null
            _cacheUseClock += 1
            _pageCache.push({ wsId: wsId, item: created, lastUsed: _cacheUseClock })
            return created
        }
        // Reuse the least-recently-used non-reserved cached SpacePagerPage (keeps its ListView
        // and PagerTabRow pool alive instead of destroying & recreating components).
        var victimIdx = -1
        var oldestUse = 1e18
        for (var i = 0; i < _pageCache.length; ++i) {
            var e = _pageCache[i]
            if (!e || !e.item)
                continue
            if (reservedWsIds && reservedWsIds[e.wsId])
                continue
            if (e.lastUsed < oldestUse) {
                oldestUse = e.lastUsed
                victimIdx = i
            }
        }
        if (victimIdx < 0) {
            var extra = pagerPageComponent.createObject(viewport, {
                tabManager: strip.tabManager,
                workspaceId: wsId
            })
            if (!extra)
                return null
            _cacheUseClock += 1
            _pageCache.push({ wsId: wsId, item: extra, lastUsed: _cacheUseClock })
            return extra
        }
        var victim = _pageCache[victimIdx]
        victim.item.parkIdle()
        victim.wsId = wsId
        victim.item.workspaceId = wsId
        _cacheUseClock += 1
        victim.lastUsed = _cacheUseClock
        return victim.item
    }

    function _obtainStandInPage() {
        for (var i = 0; i < _standInPool.length; ++i) {
            var st = _standInPool[i]
            if (st && !st.cacheActive)
                return st
        }
        var created = standInPageComponent.createObject(viewport, {})
        if (created)
            _standInPool.push(created)
        return created
    }

    function _setAuxPages(specs) {
        warmTimer.stop()
        _parkActiveAuxPages()
        if (!specs || specs.length === 0)
            return
        var reserved = {}
        if (_arrivingProxyItem && _arrivingProxyItem.workspaceId)
            reserved[_arrivingProxyItem.workspaceId] = true
        for (var r = 0; r < specs.length; ++r)
            reserved[specs[r].workspaceId] = true
        var active = []
        for (var i = 0; i < specs.length; ++i) {
            var spec = specs[i]
            var pageItem = null
            if (spec.allowStandIn) {
                var hit = _findCachedEntry(spec.workspaceId)
                if (hit) {
                    _cacheUseClock += 1
                    hit.lastUsed = _cacheUseClock
                    pageItem = hit.item
                } else {
                    pageItem = _obtainStandInPage()
                }
            } else {
                pageItem = _obtainCachedPage(spec.workspaceId, reserved)
            }
            if (!pageItem)
                continue
            pageItem.objectName = "spacePagerAuxPage_" + spec.pageIndex
            if (pageItem.isStandIn) {
                var rowHint = 4
                if (tabManager) {
                    rowHint = Math.max(1, Math.min(14,
                        tabManager.workspacePinnedCount(spec.workspaceId)
                        + tabManager.workspaceTodayCount(spec.workspaceId)))
                }
                pageItem.prepareStandIn(spec.pageIndex, spec.workspaceId, spec.accent, rowHint)
            } else {
                pageItem.prepareForDisplay(spec.pageIndex, spec.activeTabId,
                    spec.initialContentY, spec.snapshotMode, spec.accent)
            }
            active.push(pageItem)
        }
        _activeAuxItems = active
    }

    function _scheduleIdleWarm() {
        if (_destroyed || !tabManager || moving || swiping || !visible || width <= 1)
            return
        if (Window.window && !Window.window.visible)
            return
        var q = []
        var curIdx = spaceIndexForId(_lastWsId)
        if (curIdx >= 0) {
            var curInfo = spaceInfoAt(curIdx)
            if (curInfo && curInfo.workspaceId.length > 0)
                q.push(curInfo.workspaceId)
            var leftInfo = spaceInfoAt(curIdx - 1)
            if (leftInfo && leftInfo.workspaceId.length > 0)
                q.push(leftInfo.workspaceId)
            var rightInfo = spaceInfoAt(curIdx + 1)
            if (rightInfo && rightInfo.workspaceId.length > 0)
                q.push(rightInfo.workspaceId)
        }
        _warmQueue = q
        if (q.length > 0)
            warmTimer.restart()
    }

    function _warmNextIdlePage() {
        if (_destroyed || !tabManager || moving || swiping || !visible || width <= 1) {
            _warmQueue = []
            return
        }
        if (Window.window && !Window.window.visible) {
            _warmQueue = []
            return
        }
        if (!_warmQueue || _warmQueue.length === 0)
            return
        var wsId = _warmQueue[0]
        _warmQueue = _warmQueue.slice(1)
        var idx = spaceIndexForId(wsId)
        if (idx >= 0) {
            var info = spaceInfoAt(idx)
            if (info && info.workspaceId.length > 0) {
                var reserved = {}
                if (_lastWsId.length > 0)
                    reserved[_lastWsId] = true
                var pageItem = _obtainCachedPage(info.workspaceId, reserved)
                if (pageItem && !pageItem.cacheActive) {
                    var lastTab = tabManager.workspaceLastActiveTabId(info.workspaceId)
                    if (lastTab < 0 && info.workspaceId === String(tabManager.activeWorkspaceId || ""))
                        lastTab = tabManager.activeTabId
                    pageItem.warmIdle(lastTab, info.accent)
                }
            }
        }
        if (_warmQueue.length > 0)
            warmTimer.restart()
    }

    Timer {
        id: warmTimer
        interval: 0
        repeat: false
        onTriggered: strip._warmNextIdlePage()
    }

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
        // Defer releasing the offscreen viewport layer, swapping back the live SidebarList, and
        // parking auxiliary pages until after the final animation tick so teardown never stalls
        // the last composited frame (RAV-76 / RAV-108).
        if (strip._activeAuxItems.length > 0 || strip._layerHold || strip._usingArrivingProxy) {
            Qt.callLater(function() {
                if (strip && !strip._destroyed && !strip.moving && !strip.swiping) {
                    strip._clearArrivingProxy(true)
                    strip._parkActiveAuxPages()
                    strip._layerHold = false
                    strip._scheduleIdleWarm()
                }
            })
        } else {
            strip._clearArrivingProxy(true)
            strip._scheduleIdleWarm()
        }
    }

    function _buildAuxPages(fromIdx, toIdx, leavingContentY, snapshot) {
        var pages = []
        var lo = Math.min(fromIdx, toIdx)
        var hi = Math.max(fromIdx, toIdx)
        var isJump = Math.abs(toIdx - fromIdx) >= 2
        for (var i = lo; i <= hi; ++i) {
            if (i === toIdx)
                continue
            var info = spaceInfoAt(i)
            if (!info || info.workspaceId.length === 0)
                continue
            var lastTab = tabManager ? tabManager.workspaceLastActiveTabId(info.workspaceId) : -1
            var isLeaving = (i === fromIdx)
            pages.push({
                pageIndex: i,
                workspaceId: info.workspaceId,
                accent: info.accent,
                activeTabId: lastTab,
                initialContentY: isLeaving ? leavingContentY : 0,
                snapshotMode: snapshot,
                allowStandIn: isJump && !isLeaving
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
        _clearArrivingProxy(true)
        _parkActiveAuxPages()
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
        var hasNb = _activeAuxItems.length === 1 && _activeAuxItems[0].pageIndex === nbIdx
        if (nbIdx >= 0 && !hasNb) {
            var info = spaceInfoAt(nbIdx)
            if (info && info.workspaceId.length > 0) {
                var lastTab = tabManager.workspaceLastActiveTabId(info.workspaceId)
                _setAuxPages([{
                    pageIndex: nbIdx,
                    workspaceId: info.workspaceId,
                    accent: info.accent,
                    activeTabId: lastTab,
                    initialContentY: 0,
                    snapshotMode: false,
                    allowStandIn: false
                }])
            }
        } else if (nbIdx < 0 && _activeAuxItems.length > 0) {
            _parkActiveAuxPages()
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

            var committedWsId = String(tabManager.activeWorkspaceId || "")
            _lastWsId = committedWsId
            _lastWsIndex = nextTarget
            _lastWsAccent = tabManager.activeWorkspaceAccent
            activeIndex = nextTarget

            var swipeProxyOk = false
            if (_canUseArrivingProxy()) {
                var swipeTab = tabManager.activeTabId >= 0
                    ? tabManager.activeTabId
                    : tabManager.workspaceLastActiveTabId(committedWsId)
                swipeProxyOk = _activateArrivingProxy(committedWsId, nextTarget, swipeTab, _lastWsAccent)
            }
            if (!swipeProxyOk) {
                _clearArrivingProxy(false)
                if (activeListItem && activeListItem.commitWorkspaceArrival)
                    activeListItem.commitWorkspaceArrival()
                else if (activeListItem && activeListItem.prepareForSpaceArrival)
                    activeListItem.prepareForSpaceArrival()
            }

            if (fromInfo) {
                var fromTab = tabManager.workspaceLastActiveTabId(fromInfo.workspaceId)
                _setAuxPages([{
                    pageIndex: anchor,
                    workspaceId: fromInfo.workspaceId,
                    accent: fromInfo.accent,
                    activeTabId: fromTab,
                    initialContentY: leavingY,
                    snapshotMode: true,
                    allowStandIn: false
                }])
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

            // Workspace not in the visible pager (e.g., hidden Automation Space): snap cleanly
            // rather than falling back to a raw index that includes hidden Spaces.
            if (nextIdx < 0) {
                strip._clearArrivingProxy(false)
                if (strip.activeListItem && strip.activeListItem.commitWorkspaceArrival)
                    strip.activeListItem.commitWorkspaceArrival()
                strip._finishTransition()
                return
            }
            strip._lastWsIndex = nextIdx

            // First init, same index, invisible strip, or Motion Off -> instant snap.
            if (prevWsId.length === 0 || prevIdx === nextIdx || !strip.visible || strip.width <= 1 || !Motion.fadesAllowed) {
                strip._clearArrivingProxy(false)
                if (strip.activeListItem && strip.activeListItem.commitWorkspaceArrival)
                    strip.activeListItem.commitWorkspaceArrival()
                strip.targetIndex = nextIdx
                strip._finishTransition()
                return
            }

            // Reduced motion: 120 ms cross-fade, no horizontal slide.
            if (Motion.reducedMotion) {
                strip._stopAllAnims()
                strip._clearArrivingProxy(false)
                if (strip.activeListItem && strip.activeListItem.commitWorkspaceArrival)
                    strip.activeListItem.commitWorkspaceArrival()
                strip.swiping = false
                strip.activeIndex = nextIdx
                strip.targetIndex = nextIdx
                strip.position = nextIdx
                strip.reducedCrossFading = true
                strip.reducedProgress = 0.0
                strip.moving = true
                var prevInfo = strip.spaceInfoAt(prevIdx)
                if (prevInfo && prevInfo.workspaceId.length > 0) {
                    strip._setAuxPages([{
                        pageIndex: nextIdx, // sits at x = 0 during cross-fade
                        workspaceId: prevInfo.workspaceId,
                        accent: prevInfo.accent,
                        activeTabId: strip.tabManager.workspaceLastActiveTabId(prevInfo.workspaceId),
                        initialContentY: leavingY,
                        snapshotMode: true,
                        allowStandIn: false
                    }])
                } else {
                    strip._parkActiveAuxPages()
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

            // RAV-108: If we already have a warm pixel-identical cached SpacePagerPage for the
            // arriving Space, slide it in with zero TabRow allocations on Frame 0 and swap in the
            // live SidebarList on the first resting tick after the slide settles.
            var usedProxy = false
            if (strip._canUseArrivingProxy()) {
                var nextActiveTab = strip.tabManager.workspaceLastActiveTabId(nextWsId)
                usedProxy = strip._activateArrivingProxy(nextWsId, nextIdx, nextActiveTab, strip._lastWsAccent)
            }
            if (!usedProxy) {
                strip._clearArrivingProxy(false)
                if (strip.activeListItem && strip.activeListItem.commitWorkspaceArrival)
                    strip.activeListItem.commitWorkspaceArrival()
                else if (strip.activeListItem && strip.activeListItem.prepareForSpaceArrival)
                    strip.activeListItem.prepareForSpaceArrival()
            }

            strip._setAuxPages(strip._buildAuxPages(spanFrom, nextIdx, leavingY, true))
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

        function onActiveTabChanged() {
            if (strip._usingArrivingProxy && strip._arrivingProxyItem && strip.tabManager) {
                var tid = strip.tabManager.activeTabId
                if (tid >= 0 && strip._arrivingProxyItem.activeTabId !== tid) {
                    strip._arrivingProxyItem.activeTabId = tid
                    if (strip._arrivingProxyItem.useSnapshot)
                        strip._arrivingProxyItem._scheduleCapture()
                }
            }
        }

        function onWorkspacesChanged() {
            if (strip.moving || strip.swiping)
                return
            strip._syncActiveIndexToModel()
            strip._evictDeletedWorkspaces()
            strip._scheduleIdleWarm()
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
        target: strip.activeListItem
        ignoreUnknownSignals: true
        function onArrivingProxyActiveChanged() {
            if (strip._usingArrivingProxy && strip.activeListItem && !strip.activeListItem.arrivingProxyActive)
                strip._clearArrivingProxy(false)
        }
    }

    Connections {
        target: Motion
        function onModeChanged() {
            if (strip.moving && (Motion.reducedMotion || !Motion.fadesAllowed)) {
                strip._clearArrivingProxy(true)
                strip._finishTransition()
            }
        }
    }

    Connections {
        target: strip.Window.window
        function onAfterAnimating() {
            if (strip._pendingStart)
                Qt.callLater(strip._beginSlideAfterLayout)
        }
        function onVisibleChanged() {
            if (strip.Window.window && !strip.Window.window.visible)
                strip.releaseCachedPages()
            else
                strip._scheduleIdleWarm()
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
        var activeSrc = (strip._usingArrivingProxy && strip._arrivingProxyItem)
            ? strip._arrivingProxyItem
            : activePageSlot
        pages.push({
            index: strip.activeIndex,
            workspaceId: strip._lastWsId,
            x: activeSrc.x,
            opacity: activeSrc.opacity,
            visible: activeSrc.visible,
            isActive: true
        })
        for (var i = 0; i < strip._activeAuxItems.length; ++i) {
            var it = strip._activeAuxItems[i]
            if (!it || it === strip._arrivingProxyItem)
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

    Component {
        id: pagerPageComponent
        SpacePagerPage {
            readonly property bool isStandIn: false
            property bool isArrivingProxy: false
            z: isArrivingProxy ? 2 : 1
            width: viewport.width
            height: viewport.height
            y: 0
            x: !cacheActive
                ? 0
                : (strip.reducedCrossFading ? 0 : strip.snapPx((pageIndex - strip.position) * strip.pagePitch))
            opacity: !cacheActive
                ? 0.0
                : (isArrivingProxy
                    ? (strip.moving ? strip.sliverOpacity(x) : 1.0)
                    : (!strip.moving
                        ? 0.0
                        : (strip.reducedCrossFading ? (1.0 - strip.reducedProgress) : strip.sliverOpacity(x))))
            // Keep visible=true while active in a transition so Qt Quick never destroys and rebuilds
            // the scene-graph subtree mid-slide when opacity crosses 0; idle cached pages stay hidden.
            visible: cacheActive
            enabled: false
        }
    }

    // Lightweight stand-in for uncached intermediate Spaces crossed during a multi-Space jump
    // (on screen ~40-60 ms while flying by): avoids building a full ListView/SidebarListModel
    // during the switch frame (RAV-108).
    Component {
        id: standInPageComponent
        Item {
            id: standIn
            readonly property bool isStandIn: true
            property int pageIndex: -1
            property string workspaceId: ""
            property color spaceAccent: Theme.workspaceAccent
            property int rowHint: 4
            property bool cacheActive: false

            function prepareStandIn(pIdx, wsId, accent, rows) {
                pageIndex = pIdx
                workspaceId = wsId
                spaceAccent = accent
                rowHint = rows
                cacheActive = true
            }

            function parkIdle() {
                cacheActive = false
                pageIndex = -1
                workspaceId = ""
                objectName = ""
            }

            z: 1
            width: viewport.width
            height: viewport.height
            y: 0
            x: !cacheActive
                ? 0
                : (strip.reducedCrossFading ? 0 : strip.snapPx((pageIndex - strip.position) * strip.pagePitch))
            opacity: (!cacheActive || !strip.moving)
                ? 0.0
                : (strip.reducedCrossFading ? (1.0 - strip.reducedProgress) : strip.sliverOpacity(x))
            visible: cacheActive
            enabled: false

            Column {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                spacing: Theme.rowGap

                Repeater {
                    model: 10
                    delegate: Item {
                        required property int index
                        width: standIn.width
                        height: Theme.rowH
                        visible: index < standIn.rowHint

                        Rectangle {
                            x: Theme.rowPadL
                            anchors.verticalCenter: parent.verticalCenter
                            width: Theme.favicon
                            height: Theme.favicon
                            radius: Theme.radiusClose - 1
                            color: index === 0 ? Theme.withA(standIn.spaceAccent, 0.24) : Theme.fillMuted
                        }

                        Rectangle {
                            x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
                            anchors.verticalCenter: parent.verticalCenter
                            width: Math.max(40, Math.min(parent.width - x - Theme.rowPadL,
                                parent.width * (0.48 + ((index * 19) % 28) / 100.0)))
                            height: 9
                            radius: 4.5
                            color: index === 0 ? Theme.withA(standIn.spaceAccent, 0.16) : Theme.fillMuted
                        }
                    }
                }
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

        // Live arriving / resting SidebarList page (z: 2 sits above cached aux pages at z: 1).
        Item {
            id: activePageSlot
            objectName: "spacePagerActivePage"
            z: 2
            width: viewport.width
            height: viewport.height
            y: 0
            x: (strip.moving && !strip.reducedCrossFading)
                ? strip.snapPx((strip.activeIndex - strip.position) * strip.pagePitch)
                : 0
            opacity: strip.reducedCrossFading
                ? strip.reducedProgress
                : (strip.moving ? strip.sliverOpacity(x) : 1.0)
            // Keep visible=true when live so the arriving SidebarList polishes & creates its
            // delegates on the first frame; hidden while the cached arriving proxy slides in.
            visible: !strip._usingArrivingProxy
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
