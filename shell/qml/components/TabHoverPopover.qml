import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T
import Ravel.Shell
import "PopoutGeometry.js" as PopoutGeometry

// Part C: Sidebar tab hover quick-action pop-out card & state machine (RAV-40 §4).
// Initially unfocused frosted card nested inside the web canvas edge beside the hovered tab row,
// with 420 ms dwell, instant y-glide retargeting, 180 ms grace + bridge triangle, and 320 ms warm window.
GlassPopup {
    id: hoverCard
    objectName: "tabHoverPopover"

    property var tabManager: null
    property Item canvasItem: null
    property Item sidebarItem: null
    property string side: RavelConfig.sidebarSide
    property var pointerTracker: null
    property bool suppressed: false

    // Observability for tests (§7.1 steps 14–19)
    property int openCount: 0
    readonly property real titleCenterOffset: Theme.hoverCardPad + 9
    readonly property real titleCenterYInOverlay: hoverCard.y + hoverCard.titleCenterOffset
    readonly property int cardRadius: Theme.glassRadius
    readonly property int radius: cardRadius

    // Controller state machine: "idle" | "arming" | "open" | "grace"
    property string stateName: "idle"
    property var targetRowItem: null
    property var _pendingRowItem: null
    property var _pendingRetarget: null
    property bool _warmActive: false
    property bool _glideEnabled: false
    property bool _skipExitTransition: false
    property bool _pointerInsideCard: false
    property real _leaveX: -1
    property real _leaveY: -1
    property real _lastSampleX: -1
    property real _lastSampleY: -1
    property real _lastMoveDx: 0
    property string _openWorkspaceId: ""

    // Bound tab metadata
    property int tabId: -1
    property string tabTitle: ""
    property string tabUrl: ""
    property string tabFaviconSource: ""
    property bool tabIsPinned: false
    property bool tabIsActive: false
    property bool tabIsLoaded: true
    property string tabLifecycleState: "awake"
    property bool tabIsAudible: false
    property bool tabIsMuted: false
    property int tabArchiveMinutesRemaining: -1
    property real tabZoomLevel: 1.0
    readonly property int tabZoomPercent: Math.round(hoverCard.tabZoomLevel * 100)
    readonly property bool tabIsInternal: String(RavelConfig.urlDisplayParts(hoverCard.tabUrl).kind || "") === "internal"
    readonly property bool showZoomReadout: hoverCard.tabId >= 0 && !hoverCard.tabIsInternal && hoverCard.tabZoomPercent !== 100
    property bool canSplitTab: true
    property string splitDisabledReason: ""

    // RAV-264: the card is about one half of a split: other tiles, and a line for the split itself.
    property bool isSplitCard: false
    property var splitInfo: ({})
    readonly property int splitLineExtraH: hoverCard.isSplitCard ? 35 : 0
    property alias askingToClose: splitLine.asking
    // The last pointer position on the half the card is about, and how far it got toward the card since.
    property real _aimX: -1
    property real _aimY: -1
    property real _aimReachedX: -1

    // RAV-48 §2.5 memory meter. meterInfo comes from TabLifecycleManager.tabSleepInfo(), meterMemory
    // from TabMemorySampler.tabMemory(); both refresh on a new sample, a lifecycle change, or once a
    // minute (times are whole minutes, so the text never changes faster than that).
    property var meterInfo: ({})
    property var meterMemory: ({})
    readonly property string meterState: String(hoverCard.meterInfo.state || "awake")
    readonly property string meterGlyph: String(hoverCard.meterInfo.glyph || IconSet.awake)
    readonly property bool meterNumberKnown: hoverCard.meterState === "unloaded" || Boolean(hoverCard.meterMemory.known)
    readonly property string meterNumber: hoverCard.meterState === "unloaded"
        ? "0 MB"
        : (hoverCard.meterMemory.known ? String(hoverCard.meterMemory.text || "") : "")
    readonly property string meterCpu: hoverCard.meterState === "awake" || hoverCard.meterState === "dozing"
        ? String(hoverCard.meterMemory.cpuText || "")
        : ""
    readonly property string meterStateText: {
        var t = String(hoverCard.meterInfo.stateWord || qsTr("Awake"))
        if (hoverCard.meterCpu.length > 0)
            t += " \u00B7 " + hoverCard.meterCpu
        return t
    }
    readonly property string meterLeftText: hoverCard.meterNumber.length > 0
        ? hoverCard.meterNumber + " \u00B7 " + hoverCard.meterStateText
        : hoverCard.meterStateText
    readonly property string meterRightText: String(hoverCard.meterInfo.nextStep || "")

    signal focusUrlBarRequested()

    useGlassTransitions: false
    wantsFocus: false
    padding: 0
    margins: 0
    z: 111
    closePolicy: Popup.NoAutoClose

    width: Theme.tabHoverCardW
    readonly property int zoomFooterExtraH: hoverCard.showZoomReadout ? (Theme.hoverMeterH + 4) : 0
    height: Theme.hoverCardPad * 2 + 18 + 2 + 15 + 8 + Theme.hoverTileH + Theme.hoverMeterGap + Theme.hoverMeterH + hoverCard.zoomFooterExtraH + hoverCard.splitLineExtraH
    onHeightChanged: if (hoverCard.visible) hoverCard.updatePlacement()
    transformOrigin: hoverCard.side === "right" ? Item.Right : Item.Left

    readonly property string displayDomain: {
        const parts = RavelConfig.urlDisplayParts(hoverCard.tabUrl)
        if (String(parts.kind || "") === "internal")
            return qsTr("Ravel \u00B7 %1").arg(String(parts.host || qsTr("Page")))
        const host = RavelConfig.displayHostForUrl(hoverCard.tabUrl)
        return host.length > 0 ? host : qsTr("New Tab")
    }
    readonly property string displayTitle: hoverCard.tabTitle.length > 0
        ? hoverCard.tabTitle
        : hoverCard.displayDomain

    // Build up to 2 compact status pills (§4.1)
    readonly property var statusPills: {
        // The lifecycle state lives only in the memory meter now (RAV-48 §2.5).
        var list = []
        if (hoverCard.tabIsMuted && list.length < 2)
            list.push({ kind: "muted", text: qsTr("Muted") })
        else if (hoverCard.tabIsAudible && list.length < 2)
            list.push({ kind: "playing", text: qsTr("Playing") })
        if (hoverCard.tabArchiveMinutesRemaining > 0 && !hoverCard.tabIsPinned && !hoverCard.tabIsActive && list.length < 2)
            list.push({ kind: "archive", text: qsTr("Archives in %1 min").arg(hoverCard.tabArchiveMinutesRemaining) })
        return list
    }

    readonly property string subtitleSummary: {
        var s = hoverCard.displayDomain
        const pills = hoverCard.statusPills
        for (let i = 0; i < pills.length; ++i)
            s += " \u00B7 " + String(pills[i].text)
        return s
    }

    Behavior on y {
        enabled: hoverCard._glideEnabled && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.tabHoverGlide
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    function bindFromRow(rowItem: Item): void {
        if (!rowItem)
            return
        const splitBefore = hoverCard.visible && hoverCard.isSplitCard ? hoverCard.splitInfo : null
        const other = hoverCard.tabId !== Number(rowItem.tabId)
        if (other) {
            miniButton.pressedTab = -1
            if (miniButton.activeFocus)
                miniButton.focus = false
        }
        hoverCard.targetRowItem = rowItem
        hoverCard.askingToClose = false
        hoverCard.tabId = rowItem.tabId !== undefined ? Number(rowItem.tabId) : -1
        hoverCard.tabTitle = rowItem.title !== undefined ? String(rowItem.title || "") : ""
        hoverCard.tabUrl = rowItem.url !== undefined ? String(rowItem.url || "") : ""
        hoverCard.tabFaviconSource = rowItem.faviconSource !== undefined ? String(rowItem.faviconSource || "") : ""
        hoverCard.tabIsPinned = rowItem.isPinned !== undefined ? Boolean(rowItem.isPinned) : false
        hoverCard.tabIsActive = rowItem.isActive !== undefined ? Boolean(rowItem.isActive) : false
        hoverCard.tabIsLoaded = rowItem.isLoaded !== undefined ? Boolean(rowItem.isLoaded) : true
        hoverCard.tabLifecycleState = rowItem.lifecycleState !== undefined ? String(rowItem.lifecycleState || "awake") : "awake"
        hoverCard.tabIsAudible = rowItem.isAudible !== undefined ? Boolean(rowItem.isAudible) : false
        hoverCard.tabIsMuted = rowItem.isMuted !== undefined ? Boolean(rowItem.isMuted) : false
        hoverCard.tabArchiveMinutesRemaining = rowItem.archiveMinutesRemaining !== undefined ? Number(rowItem.archiveMinutesRemaining) : -1
        hoverCard.refreshSplitEligibility()
        hoverCard.refreshMeter()
        hoverCard.refreshZoom()
        hoverCard._aimX = -1
        hoverCard._pendingRetarget = null
        hoverCard.isSplitCard = rowItem.isSplitHalf !== undefined && Boolean(rowItem.isSplitHalf)
        hoverCard.splitInfo = hoverCard.isSplitCard && hoverCard.tabManager ? hoverCard.tabManager.splitInfo(hoverCard.tabId) : ({})
        // From half to half the card stays where it is; only its name slides along with the pointer.
        if (other && splitBefore && hoverCard.isSplitCard && splitBefore.id === hoverCard.splitInfo.id)
            headerArea.slideAcross(hoverCard.splitInfo.index > splitBefore.index ? 1 : -1)
        if (hoverCard.pointerTracker)
            hoverCard.noteAim(Number(hoverCard.pointerTracker.pointerX), Number(hoverCard.pointerTracker.pointerY))
    }

    // What the card says about the split. A card that is closing keeps what it said.
    function refreshSplitInfo(): void {
        if (!hoverCard.isSplitCard || hoverCard.stateName === "idle" || !hoverCard.tabManager)
            return
        const next = hoverCard.tabManager.splitInfo(hoverCard.tabId)
        if (next.id !== undefined)
            hoverCard.splitInfo = next
    }

    // The line under a split's card sits low, so on the way to it the pointer crosses the other half or
    // the rows below. The card holds while the pointer keeps heading for it.
    function headingForCard(px: real, py: real): bool {
        if (!hoverCard.isSplitCard || hoverCard._aimX < 0)
            return false
        const right = hoverCard.side === "right"
        const edgeX = right ? hoverCard.x + hoverCard.width : hoverCard.x
        return PopoutGeometry.pointInTriangle(
            px, py,
            hoverCard._aimX, hoverCard._aimY,
            edgeX, Math.min(hoverCard.y, hoverCard._aimY - 17),
            edgeX, hoverCard.y + hoverCard.height + 8)
    }

    function noteAim(px: real, py: real): void {
        const half = hoverCard.targetRowItem
        if (!hoverCard.isSplitCard || !half)
            return
        const at = half.mapFromItem(null, px, py)
        if (at.x >= 0 && at.y >= 0 && at.x < half.width && at.y < half.height) {
            hoverCard._aimX = px
            hoverCard._aimY = py
            hoverCard._aimReachedX = px
            return
        }
        const step = hoverCard.side === "right" ? hoverCard._aimReachedX - px : px - hoverCard._aimReachedX
        if (step < 1.0)
            return
        hoverCard._aimReachedX = px
        if (hoverCard._pendingRetarget && hoverCard.headingForCard(px, py))
            retargetTimer.restart()
    }

    function refreshZoom(): void {
        if (!hoverCard.tabManager || hoverCard.tabId < 0) {
            hoverCard.tabZoomLevel = 1.0
            return
        }
        if (typeof hoverCard.tabManager.tabZoomLevel === "function")
            hoverCard.tabZoomLevel = Number(hoverCard.tabManager.tabZoomLevel(hoverCard.tabId))
        else if (hoverCard.tabIsActive && hoverCard.tabManager.activeZoomLevel !== undefined)
            hoverCard.tabZoomLevel = Number(hoverCard.tabManager.activeZoomLevel)
        else
            hoverCard.tabZoomLevel = 1.0
    }

    function refreshMeter(): void {
        if (hoverCard.tabId < 0) {
            hoverCard.meterInfo = ({})
            hoverCard.meterMemory = ({})
            return
        }
        hoverCard.meterInfo = TabLifecycleManager.tabSleepInfo(hoverCard.tabId)
        hoverCard.meterMemory = TabMemorySampler.tabMemory(hoverCard.tabId)
    }

    function refreshSplitEligibility(): void {
        if (!hoverCard.tabManager || hoverCard.tabId < 0) {
            hoverCard.canSplitTab = false
            hoverCard.splitDisabledReason = qsTr("Split View unavailable")
            return
        }
        const panes = hoverCard.tabManager.activeSplitPanes !== undefined ? hoverCard.tabManager.activeSplitPanes : []
        const activeId = hoverCard.tabManager.activeTabId !== undefined ? Number(hoverCard.tabManager.activeTabId) : -1
        const activeIsEss = (activeId >= 0 && typeof hoverCard.tabManager.isTabEssential === "function")
            ? Boolean(hoverCard.tabManager.isTabEssential(activeId))
            : false
        const activeIsStack = (activeId >= 0 && typeof hoverCard.tabManager.isTabStacked === "function")
            ? Boolean(hoverCard.tabManager.isTabStacked(activeId))
            : false
        const inActiveSplit = (typeof hoverCard.tabManager.isTabInActiveSplit === "function")
            ? Boolean(hoverCard.tabManager.isTabInActiveSplit(hoverCard.tabId))
            : false
        if (inActiveSplit) {
            hoverCard.canSplitTab = false
            hoverCard.splitDisabledReason = qsTr("Already in Split View")
        } else if (panes.length >= 3) {
            hoverCard.canSplitTab = false
            hoverCard.splitDisabledReason = qsTr("Split View holds up to 3 tabs")
        } else if (activeIsEss) {
            hoverCard.canSplitTab = false
            hoverCard.splitDisabledReason = qsTr("Can't split with an Essential tab")
        } else if (activeIsStack) {
            hoverCard.canSplitTab = false
            hoverCard.splitDisabledReason = qsTr("Can't split with a tab stack")
        } else {
            hoverCard.canSplitTab = true
            hoverCard.splitDisabledReason = ""
        }
    }

    function resolveOverlayParent(anchor: Item): Item {
        let targetParent = Overlay.overlay
        if (!targetParent) {
            let cur = anchor || hoverCard.sidebarItem || hoverCard.canvasItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        return targetParent
    }

    function computeRectForRow(rowItem: Item, targetParent: Item): var {
        let canvasRect = { x: 0, y: 0, width: targetParent.width, height: targetParent.height }
        if (hoverCard.canvasItem) {
            const cTopLeft = hoverCard.canvasItem.mapToItem(targetParent, 0, 0)
            canvasRect = {
                x: cTopLeft.x,
                y: cTopLeft.y,
                width: hoverCard.canvasItem.width,
                height: hoverCard.canvasItem.height
            }
        }
        let sidebarEdgeX = hoverCard.side === "right"
            ? (canvasRect.x + canvasRect.width)
            : canvasRect.x
        if (hoverCard.sidebarItem) {
            sidebarEdgeX = hoverCard.side === "right"
                ? hoverCard.sidebarItem.mapToItem(targetParent, 0, 0).x
                : hoverCard.sidebarItem.mapToItem(targetParent, hoverCard.sidebarItem.width, 0).x
        }
        const rowCenterY = rowItem.mapToItem(targetParent, 0, rowItem.height / 2).y
        return PopoutGeometry.tabHoverRect(
            canvasRect,
            sidebarEdgeX,
            hoverCard.side,
            hoverCard.width,
            hoverCard.height,
            Theme.popoutGap,
            rowCenterY,
            hoverCard.titleCenterOffset)
    }

    function updatePlacement(): void {
        if (!hoverCard.parent || !hoverCard.targetRowItem)
            return
        const rect = hoverCard.computeRectForRow(hoverCard.targetRowItem, hoverCard.parent)
        hoverCard.x = rect.x
        hoverCard.y = rect.y
    }

    function openForRow(rowItem: var): void {
        if (!rowItem || hoverCard.suppressed)
            return
        const targetParent = hoverCard.resolveOverlayParent(rowItem)
        if (!targetParent)
            return
        hoverCard.parent = targetParent

        hoverCard.resolveBackdropFrom(rowItem)

        hoverCard._glideEnabled = false
        hoverCard._skipExitTransition = false
        hoverCard._lastMoveDx = 0
        if (hoverCard.pointerTracker && Number(hoverCard.pointerTracker.pointerX) >= 0) {
            hoverCard._lastSampleX = Number(hoverCard.pointerTracker.pointerX)
            hoverCard._lastSampleY = Number(hoverCard.pointerTracker.pointerY)
        }
        hoverCard.bindFromRow(rowItem)
        const rect = hoverCard.computeRectForRow(rowItem, targetParent)
        hoverCard.x = rect.x
        hoverCard.y = rect.y
        hoverCard.stateName = "open"
        hoverCard._openWorkspaceId = hoverCard.tabManager && hoverCard.tabManager.activeWorkspaceId !== undefined
            ? String(hoverCard.tabManager.activeWorkspaceId || "")
            : ""
        hoverCard.openCount += 1
        hoverCard.open()
        Qt.callLater(function() {
            if (hoverCard && hoverCard.visible)
                hoverCard._glideEnabled = true
        })
    }

    function hoverRow(rowItem: var): void {
        if (hoverCard.suppressed || !rowItem)
            return
        if (rowItem.isStack !== undefined && Boolean(rowItem.isStack))
            return

        if (hoverCard.visible && hoverCard.stateName !== "idle") {
            // RAV-43 §4.3: Sideways tile retarget guard — when moving across same-line tiles toward
            // the hover card, hold retargeting for tabHoverTileRetargetDelay (110ms) so the user can
            // reach the card's action tiles without accidental swaps.
            // Do NOT stop graceTimer/bridgeMaxTimer before returning here, so leaving the transient
            // tile before 110ms never leaves the card stranded open in "grace".
            const sameLine = rowItem.tileLineKey !== undefined
                && hoverCard.targetRowItem
                && hoverCard.targetRowItem.tileLineKey === rowItem.tileLineKey
                && rowItem !== hoverCard.targetRowItem
            let dx = hoverCard._lastMoveDx
            if (hoverCard.pointerTracker && hoverCard._lastSampleX >= 0) {
                const liveDelta = Number(hoverCard.pointerTracker.pointerX) - hoverCard._lastSampleX
                if (Math.abs(liveDelta) >= 0.5)
                    dx = liveDelta
            }
            const movingTowardCard = hoverCard.pointerTracker
                && (hoverCard.side === "right" ? (-dx >= 1.0) : (dx >= 1.0))
            const aiming = rowItem !== hoverCard.targetRowItem && hoverCard.pointerTracker
                && (hoverCard.side === "right" ? dx <= -0.5 : dx >= 0.5)
                && hoverCard.headingForCard(Number(hoverCard.pointerTracker.pointerX), Number(hoverCard.pointerTracker.pointerY))
            if (aiming) {
                graceTimer.stop()
                bridgeMaxTimer.stop()
                hoverCard.stateName = "open"
            }
            if (aiming || (sameLine && movingTowardCard)) {
                hoverCard._pendingRetarget = rowItem
                retargetTimer.restart()
                return
            }

            graceTimer.stop()
            bridgeMaxTimer.stop()
            confirmCloseTimer.stop()
            retargetTimer.stop()
            hoverCard._pendingRetarget = null
            // Instant retarget while already open: glide y only, never close/reopen (§4.3)
            hoverCard.stateName = "open"
            hoverCard._pendingRowItem = null
            hoverCard.bindFromRow(rowItem)
            hoverCard.updatePlacement()
            return
        }

        graceTimer.stop()
        bridgeMaxTimer.stop()
        confirmCloseTimer.stop()

        if (hoverCard._warmActive) {
            warmTimer.stop()
            hoverCard._warmActive = false
            hoverCard._pendingRowItem = null
            hoverCard.openForRow(rowItem)
            return
        }

        hoverCard._pendingRowItem = rowItem
        hoverCard.stateName = "arming"
        openTimer.restart()
    }

    function leaveRow(rowItem: var): void {
        if (rowItem && rowItem === hoverCard._pendingRetarget) {
            retargetTimer.stop()
            hoverCard._pendingRetarget = null
            if ((hoverCard.stateName === "grace" || (hoverCard.isSplitCard && hoverCard.stateName === "open"))
                    && !hoverCard._pointerInsideCard && !cardHover.hovered)
                hoverCard.enterGrace()
        }
        if (hoverCard.stateName === "arming") {
            if (!rowItem || rowItem === hoverCard._pendingRowItem) {
                openTimer.stop()
                hoverCard._pendingRowItem = null
                hoverCard.stateName = "idle"
            }
            return
        }

        if (hoverCard.stateName === "open" && (!rowItem || rowItem === hoverCard.targetRowItem)) {
            if (hoverCard._pointerInsideCard || cardHover.hovered)
                return
            // Already over another half or row, and held (see headingForCard).
            if (hoverCard.isSplitCard && hoverCard._pendingRetarget)
                return
            hoverCard.enterGrace()
        }
    }

    function enterGrace(): void {
        hoverCard.stateName = "grace"
        let snapX = -1
        let snapY = -1
        if (hoverCard.pointerTracker && Number(hoverCard.pointerTracker.pointerX) >= 0) {
            snapX = Number(hoverCard.pointerTracker.pointerX)
            snapY = Number(hoverCard.pointerTracker.pointerY)
        } else if (hoverCard.targetRowItem && hoverCard.parent) {
            const p = hoverCard.targetRowItem.mapToItem(
                hoverCard.parent,
                hoverCard.side === "right" ? 0 : hoverCard.targetRowItem.width,
                hoverCard.targetRowItem.height / 2)
            snapX = p.x
            snapY = p.y
        }
        hoverCard._leaveX = snapX
        hoverCard._leaveY = snapY
        hoverCard._lastSampleX = snapX
        hoverCard._lastSampleY = snapY
        graceTimer.restart()
        bridgeMaxTimer.restart()
    }

    function handlePointerSample(px: real, py: real): void {
        if (hoverCard.visible)
            hoverCard.noteAim(px, py)
        if (hoverCard.stateName !== "grace" || !hoverCard.visible) {
            if (hoverCard._lastSampleX >= 0 && Math.abs(px - hoverCard._lastSampleX) >= 0.5)
                hoverCard._lastMoveDx = px - hoverCard._lastSampleX
            hoverCard._lastSampleX = px
            hoverCard._lastSampleY = py
            return
        }

        // Pointer arrived inside the card bounds: cancel grace and keep open.
        if (px >= hoverCard.x && px <= hoverCard.x + hoverCard.width
            && py >= hoverCard.y && py <= hoverCard.y + hoverCard.height) {
            hoverCard._pointerInsideCard = true
            hoverCard.stateName = "open"
            graceTimer.stop()
            bridgeMaxTimer.stop()
            return
        }

        if (hoverCard._leaveX < 0 || !bridgeMaxTimer.running)
            return

        const nearEdgeX = hoverCard.side === "right"
            ? (hoverCard.x + hoverCard.width)
            : hoverCard.x
        const movedToward = hoverCard.side === "right"
            ? (hoverCard._lastSampleX - px >= 1.0)
            : (px - hoverCard._lastSampleX >= 1.0)
        const inTri = PopoutGeometry.pointInTriangle(
            px, py,
            hoverCard._leaveX, hoverCard._leaveY,
            nearEdgeX, hoverCard.y,
            nearEdgeX, hoverCard.y + hoverCard.height)
        if (inTri && movedToward)
            graceTimer.restart()

        if (hoverCard._lastSampleX >= 0 && Math.abs(px - hoverCard._lastSampleX) >= 0.5)
            hoverCard._lastMoveDx = px - hoverCard._lastSampleX
        hoverCard._lastSampleX = px
        hoverCard._lastSampleY = py
    }

    // A sidebar row went into the list's reuse pool (RAV-53 step 0): it will come back showing
    // another tab, so a card shown or arming for it (or a tile inside it) closes at once.
    function forgetRow(rowItem: var): void {
        if (!rowItem)
            return
        const within = function(item) {
            for (let it = item; it; it = it.parent) {
                if (it === rowItem)
                    return true
            }
            return false
        }
        // The card's own button took the half away: let it close as it always does.
        if (hoverCard.isSplitCard && confirmCloseTimer.running && within(hoverCard.targetRowItem)) {
            hoverCard.targetRowItem = null
            return
        }
        if (within(hoverCard.targetRowItem) || within(hoverCard._pendingRowItem) || within(hoverCard._pendingRetarget))
            hoverCard.dismiss(true)
    }

    function dismiss(immediate: bool): void {
        openTimer.stop()
        retargetTimer.stop()
        graceTimer.stop()
        bridgeMaxTimer.stop()
        confirmCloseTimer.stop()
        hoverCard._pendingRowItem = null
        hoverCard._pendingRetarget = null
        hoverCard._lastMoveDx = 0
        hoverCard._pointerInsideCard = false
        hoverCard.stateName = "idle"
        if (immediate) {
            warmTimer.stop()
            hoverCard._warmActive = false
            hoverCard._glideEnabled = false
            if (hoverCard.visible) {
                hoverCard._skipExitTransition = true
                hoverCard.close()
                hoverCard._skipExitTransition = false
            }
        } else {
            hoverCard._warmActive = true
            warmTimer.restart()
            if (hoverCard.visible)
                hoverCard.close()
        }
    }

    function finishTileAction(): void {
        hoverCard._warmActive = false
        warmTimer.stop()
        openTimer.stop()
        graceTimer.stop()
        bridgeMaxTimer.stop()
        hoverCard.stateName = "idle"
        if (Motion.reducedMotion) {
            if (hoverCard.visible)
                hoverCard.close()
        } else {
            confirmCloseTimer.restart()
        }
    }

    onSuppressedChanged: {
        if (hoverCard.suppressed)
            hoverCard.dismiss(true)
    }

    onSideChanged: hoverCard.dismiss(true)

    onClosed: {
        hoverCard.askingToClose = false
        hoverCard._glideEnabled = false
        hoverCard._pointerInsideCard = false
    }

    // Sample memory only while the card is on screen (§2.8). Each window has its own card, so each
    // registers under its own name: closing one never stops another's samples.
    readonly property string _viewerKey: TabMemorySampler.newViewerKey("hover-card")
    onVisibleChanged: {
        if (hoverCard.visible) {
            TabMemorySampler.addViewer(hoverCard._viewerKey)
            hoverCard.refreshMeter()
        } else {
            TabMemorySampler.removeViewer(hoverCard._viewerKey)
        }
    }
    Component.onDestruction: TabMemorySampler.removeViewer(hoverCard._viewerKey)

    Connections {
        target: hoverCard.visible ? TabMemorySampler : null
        function onSampled() { hoverCard.meterMemory = TabMemorySampler.tabMemory(hoverCard.tabId) }
    }

    // A saved rules.toml can change this tab's level or the rule named for it.
    Connections {
        target: hoverCard.visible ? RulesManager : null
        function onRulesChanged() { hoverCard.refreshMeter() }
    }

    Connections {
        target: hoverCard.visible ? hoverCard.tabManager : null
        ignoreUnknownSignals: true
        function onTabLifecycleStateChanged(changedTabId, state) {
            if (changedTabId === hoverCard.tabId)
                hoverCard.refreshMeter()
        }
        function onSleepLevelsChanged() { hoverCard.refreshMeter() }
        function onStructureChanged() { hoverCard.refreshSplitInfo() }
        function onSplitRatiosChanged() { hoverCard.refreshSplitInfo() }
        function onTabUnloaded(changedTabId) {
            if (changedTabId === hoverCard.tabId)
                hoverCard.refreshMeter()
        }
        function onTabZoomChanged(changedTabId, level) {
            if (changedTabId === hoverCard.tabId)
                hoverCard.tabZoomLevel = Number(level)
        }
        function onActiveTabStateChanged() {
            hoverCard.refreshZoom()
        }
    }

    Timer {
        id: meterMinuteTimer
        interval: 15000
        repeat: true
        running: hoverCard.visible
        onTriggered: hoverCard.meterInfo = TabLifecycleManager.tabSleepInfo(hoverCard.tabId)
    }

    Timer {
        id: openTimer
        interval: Motion.tabHoverOpenDelay
        repeat: false
        onTriggered: {
            if (hoverCard.stateName === "arming" && hoverCard._pendingRowItem && !hoverCard.suppressed) {
                const row = hoverCard._pendingRowItem
                hoverCard._pendingRowItem = null
                hoverCard.openForRow(row)
            }
        }
    }

    Timer {
        id: retargetTimer
        interval: Motion.tabHoverTileRetargetDelay
        repeat: false
        onTriggered: {
            const r = hoverCard._pendingRetarget
            hoverCard._pendingRetarget = null
            if (hoverCard.isSplitCard && (hoverCard._pointerInsideCard || cardHover.hovered))
                return
            if (r && r.isHovered && hoverCard.visible && !hoverCard.suppressed) {
                graceTimer.stop()
                bridgeMaxTimer.stop()
                confirmCloseTimer.stop()
                hoverCard.stateName = "open"
                hoverCard.bindFromRow(r)
                hoverCard.updatePlacement()
            }
        }
    }

    Timer {
        id: graceTimer
        interval: Motion.tabHoverGraceDelay
        repeat: false
        onTriggered: {
            if (hoverCard.stateName === "grace" && !hoverCard._pointerInsideCard && !cardHover.hovered)
                hoverCard.dismiss(false)
        }
    }

    Timer {
        id: bridgeMaxTimer
        interval: Motion.tabHoverBridgeMaxDelay
        repeat: false
        onTriggered: {
            if (hoverCard.stateName === "grace" && !hoverCard._pointerInsideCard && !cardHover.hovered)
                hoverCard.dismiss(false)
        }
    }

    Timer {
        id: warmTimer
        interval: Motion.tabHoverWarmWindow
        repeat: false
        onTriggered: hoverCard._warmActive = false
    }

    Timer {
        id: confirmCloseTimer
        interval: Math.max(1, Motion.tileConfirm)
        repeat: false
        onTriggered: {
            if (hoverCard.visible)
                hoverCard.close()
        }
    }

    Connections {
        target: (hoverCard.visible && hoverCard.pointerTracker) ? hoverCard.pointerTracker : null
        ignoreUnknownSignals: true
        function onKeyPressed(key, modifiers) {
            // Only an explicit Tab over the card moves focus away from the page.
            if (key === Qt.Key_Tab && !modifiers && miniButton.enabled
                    && cardHover.hovered && !miniButton.activeFocus) {
                miniButton.forceActiveFocus(Qt.TabFocusReason)
                return
            }
            if (miniButton.activeFocus && (key === Qt.Key_Return || key === Qt.Key_Enter
                    || key === Qt.Key_Space || key === Qt.Key_Escape))
                return
            hoverCard.dismiss(true)
        }
    }

    Connections {
        target: ((hoverCard.visible || hoverCard.stateName !== "idle") && hoverCard.pointerTracker) ? hoverCard.pointerTracker : null
        ignoreUnknownSignals: true
        function onPointerMoved(px, py) {
            hoverCard.handlePointerSample(px, py)
        }
        function onPointerChanged() {
            if (hoverCard.pointerTracker)
                hoverCard.handlePointerSample(hoverCard.pointerTracker.pointerX, hoverCard.pointerTracker.pointerY)
        }
    }

    Connections {
        target: hoverCard.visible ? hoverCard.tabManager : null
        ignoreUnknownSignals: true
        function onActiveTabStateChanged() { hoverCard.refreshSplitEligibility() }
        function onActiveSplitPanesChanged() { hoverCard.refreshSplitEligibility() }
        function onActiveWorkspaceChanged() {
            const nextWs = hoverCard.tabManager && hoverCard.tabManager.activeWorkspaceId !== undefined
                ? String(hoverCard.tabManager.activeWorkspaceId || "")
                : ""
            if (nextWs !== hoverCard._openWorkspaceId)
                hoverCard.dismiss(true)
        }
    }

    Connections {
        target: hoverCard.visible ? hoverCard.canvasItem : null
        function onWidthChanged() { hoverCard.updatePlacement() }
        function onHeightChanged() { hoverCard.updatePlacement() }
    }

    Connections {
        target: hoverCard.visible ? hoverCard.sidebarItem : null
        function onWidthChanged() { hoverCard.updatePlacement() }
    }

    enter: Motion.scale > 0.0 ? enterTrans : null
    exit: (!hoverCard._skipExitTransition && Motion.scale > 0.0) ? exitTrans : null

    Transition {
        id: enterTrans
        ParallelAnimation {
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.popoutIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            ScaleAnimator {
                from: 0.97
                to: 1.0
                duration: Motion.popoutIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            XAnimator {
                target: cardBody
                from: hoverCard.side === "right" ? 6 : -6
                to: 0
                duration: Motion.popoutIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            SequentialAnimation {
                PropertyAction { target: meterRow; property: "opacity"; value: 0.0 }
                PauseAnimation { duration: Motion.meterDelay }
                OpacityAnimator {
                    target: meterRow
                    from: 0.0
                    to: 1.0
                    duration: Motion.meterIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }
    }

    Transition {
        id: exitTrans
        ParallelAnimation {
            OpacityAnimator {
                from: 1.0
                to: 0.0
                duration: Motion.popoutOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
            ScaleAnimator {
                from: 1.0
                to: 0.98
                duration: Motion.popoutOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }
    }

    contentItem: Item {
        id: cardBody
        anchors.fill: parent

        HoverHandler {
            id: cardHover
            onHoveredChanged: {
                hoverCard._pointerInsideCard = hovered
                if (!hovered)
                    hoverCard.askingToClose = false
                if (hovered) {
                    if (hoverCard.stateName === "grace") {
                        hoverCard.stateName = "open"
                        graceTimer.stop()
                        bridgeMaxTimer.stop()
                    }
                } else if (hoverCard.stateName === "open") {
                    const rowStillHovered = hoverCard.targetRowItem
                        && hoverCard.targetRowItem.rowHovered !== undefined
                        && Boolean(hoverCard.targetRowItem.rowHovered)
                    if (!rowStillHovered)
                        hoverCard.enterGrace()
                }
            }
        }

        // A click on an empty spot or a dimmed button stays on the card: the page under it never gets it.
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
        }

        // ---- Header: favicon + fading bold title + muted domain + status pills (§4.1) ----
        Item {
            id: headerArea
            anchors.top: parent.top
            anchors.topMargin: Theme.hoverCardPad
            anchors.left: parent.left
            anchors.leftMargin: Theme.hoverCardPad
            anchors.right: parent.right
            anchors.rightMargin: Theme.hoverCardPad
            height: 35

            property real slideX: 0.0
            transform: Translate { x: headerArea.slideX }
            // toward: 1 when the pointer went right, -1 when it went left; the name comes in the same way.
            function slideAcross(toward: int): void {
                headerSlide.stop()
                headerArea.slideX = Motion.reducedMotion ? 0.0 : -12.0 * toward
                headerArea.opacity = 0.0
                headerSlide.start()
            }
            ParallelAnimation {
                id: headerSlide
                NumberAnimation {
                    target: headerArea
                    property: "slideX"
                    to: 0.0
                    duration: Motion.tabHoverGlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
                NumberAnimation {
                    target: headerArea
                    property: "opacity"
                    to: 1.0
                    duration: Motion.fade(95)
                    easing.type: Easing.OutCubic
                }
            }

            // Favicon 16x16 aligned to the title line (18 px line -> center at y=9)
            Item {
                id: favBox
                x: 0
                y: 1
                width: Theme.favicon
                height: Theme.favicon

                Image {
                    id: favImg
                    anchors.fill: parent
                    source: hoverCard.tabFaviconSource
                    asynchronous: true
                    cache: true
                    smooth: true
                    sourceSize: Qt.size(32, 32)
                    fillMode: Image.PreserveAspectFit
                    visible: status === Image.Ready
                }

                WonderIcon {
                    anchors.centerIn: parent
                    visible: favImg.status !== Image.Ready
                    name: IconSet.webPage
                    opticalSize: 15
                    color: Theme.iconMuted
                }
            }

            readonly property real textRight: miniButton.visible ? miniButton.x - 4 : width

            T.AbstractButton {
                id: miniButton
                objectName: "tabHoverMiniRavel"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: Theme.utilityBtn
                height: width
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                text: qsTr("Open in Mini Ravel")
                Accessible.name: text
                ToolTip.text: text
                ToolTip.delay: 450
                ToolTip.visible: visible && (hovered || activeFocus)
                HoverHandler { cursorShape: Qt.PointingHandCursor }

                // Check the live page again on release. Never fall back to opening its URL.
                property int pressedTab: -1
                function canMove(): bool {
                    const row = hoverCard.targetRowItem
                    const tabs = hoverCard.tabManager
                    const id = hoverCard.tabId
                    if (!RavelConfig.peekEnabled || !tabs || !row || row.tabId !== id
                            || row.isLoaded === false || hoverCard.isSplitCard || row.isStack
                            || !tabs.canMoveTabToMiniRavel(id) || tabs.isTabInMiniRavel(id))
                        return false
                    const view = tabs.webViewForTab(id)
                    return !!view && view.hasLivePage()
                }
                visible: hoverCard.visible && canMove()
                enabled: visible && hoverCard.stateName === "open" && !hoverCard.suppressed
                onPressed: pressedTab = hoverCard.tabId
                onCanceled: pressedTab = -1
                onClicked: {
                    const target = pressedTab
                    pressedTab = -1
                    if (enabled && target === hoverCard.tabId && canMove()) {
                        hoverCard.dismiss(true)
                        hoverCard.tabManager.requestMoveTabToMiniRavel(target)
                    }
                }

                Keys.onEscapePressed: hoverCard.dismiss(true)
                Keys.onTabPressed: event => { event.accepted = true }
                Keys.onReturnPressed: event => { if (!event.isAutoRepeat) click() }
                Keys.onEnterPressed: event => { if (!event.isAutoRepeat) click() }

                background: Rectangle {
                    radius: Theme.radiusButton
                    color: miniButton.down ? Theme.fillPressed
                        : (miniButton.hovered || miniButton.activeFocus ? Theme.fillButtonHover : "transparent")
                    border.width: miniButton.activeFocus ? 2 : 0
                    border.color: Theme.focusRing
                }
                contentItem: Item {
                    WonderIcon {
                        anchors.centerIn: parent
                        name: IconSet.miniRavel
                        opticalSize: 16
                        color: miniButton.hovered || miniButton.activeFocus ? Theme.iconPrimary : Theme.iconMuted
                    }
                }
            }

            FadeText {
                id: titleText
                objectName: "tabHoverTitle"
                x: favBox.width + 7
                y: 0
                width: Math.max(0, headerArea.textRight - x)
                height: 18
                text: hoverCard.displayTitle
                elideRightOnSoftware: miniButton.visible
                color: Theme.textPrimary
                fontPixelSize: Theme.fontBody
                fontWeight: Theme.fontWeightSemiBold
            }

            // Subtitle: domain + up to 2 compact status pills
            Row {
                id: subtitleRow
                objectName: "tabHoverSubtitle"
                property string text: hoverCard.subtitleSummary
                x: favBox.width + 7
                y: 20
                width: Math.max(0, headerArea.textRight - x)
                height: 15
                spacing: 0
                clip: true

                Text {
                    id: domainText
                    anchors.verticalCenter: parent.verticalCenter
                    text: hoverCard.displayDomain
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightRegular
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    width: {
                        let space = subtitleRow.width
                        for (let i = 0; i < statusRepeater.count; ++i) {
                            const pill = statusRepeater.itemAt(i)
                            if (pill)
                                space -= pill.implicitWidth
                        }
                        return Math.min(implicitWidth, Math.max(0, space))
                    }
                }

                Repeater {
                    id: statusRepeater
                    model: hoverCard.statusPills

                    delegate: Row {
                        id: statusPillItem
                        required property var modelData
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: " \u00B7 "
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            textFormat: Text.PlainText
                        }

                        WonderIcon {
                            visible: String(statusPillItem.modelData.kind) === "playing" || String(statusPillItem.modelData.kind) === "muted"
                            anchors.verticalCenter: parent.verticalCenter
                            name: String(statusPillItem.modelData.kind) === "muted" ? "sound-muted" : "sound"
                            opticalSize: 12
                            color: Theme.textSecondary
                        }

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: String(statusPillItem.modelData.text || "")
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            textFormat: Text.PlainText
                        }
                    }
                }
            }
        }

        // ---- 3 quick-action tiles: Pin · Essential · Split (§4.5) ----
        Row {
            id: tilesRow
            visible: !hoverCard.isSplitCard
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: Theme.hoverCardPad
            anchors.rightMargin: Theme.hoverCardPad
            anchors.bottomMargin: Theme.hoverCardPad + Theme.hoverMeterH + Theme.hoverMeterGap + hoverCard.zoomFooterExtraH + hoverCard.splitLineExtraH
            height: Theme.hoverTileH
            spacing: 6

            readonly property int tileW: Math.floor((width - 2 * spacing) / 3)

            PopoutTile {
                id: pinTile
                objectName: "tabHoverTile_pin"
                width: tilesRow.tileW
                height: Theme.hoverTileH
                radius: Theme.hoverTileRadius
                iconName: hoverCard.tabIsPinned ? IconSet.unpinned : IconSet.pinned
                label: hoverCard.tabIsPinned ? qsTr("Unpin") : qsTr("Pin")
                active: hoverCard.tabIsPinned
                keyboardFocusable: false
                tooltipText: hoverCard.tabIsPinned ? qsTr("Unpin tab") : qsTr("Pin tab")
                onClicked: {
                    if (!hoverCard.tabManager || hoverCard.tabId < 0)
                        return
                    pinTile.pulseConfirm()
                    hoverCard.tabManager.setTabPinned(hoverCard.tabId, !hoverCard.tabIsPinned)
                    hoverCard.finishTileAction()
                }
            }

            PopoutTile {
                id: essentialTile
                objectName: "tabHoverTile_essential"
                width: tilesRow.tileW
                height: Theme.hoverTileH
                radius: Theme.hoverTileRadius
                iconName: IconSet.essential
                label: qsTr("Essential")
                keyboardFocusable: false
                tooltipText: qsTr("Add to Essentials")
                onClicked: {
                    if (!hoverCard.tabManager || hoverCard.tabId < 0)
                        return
                    essentialTile.pulseConfirm()
                    hoverCard.tabManager.setTabEssential(hoverCard.tabId, true)
                    hoverCard.finishTileAction()
                }
            }

            PopoutTile {
                id: splitTile
                objectName: "tabHoverTile_split"
                width: Math.max(tilesRow.tileW, tilesRow.width - 2 * (tilesRow.tileW + tilesRow.spacing))
                height: Theme.hoverTileH
                radius: Theme.hoverTileRadius
                iconName: IconSet.split
                label: qsTr("Split")
                enabled: hoverCard.canSplitTab
                keyboardFocusable: false
                tooltipText: hoverCard.canSplitTab
                    ? (hoverCard.tabIsActive ? qsTr("Split with new tab") : qsTr("Split with current tab"))
                    : hoverCard.splitDisabledReason
                onClicked: {
                    if (!hoverCard.tabManager || hoverCard.tabId < 0 || !hoverCard.canSplitTab)
                        return
                    splitTile.pulseConfirm()
                    if (hoverCard.tabIsActive) {
                        hoverCard.tabManager.createSplitWithNewTab(hoverCard.tabId)
                        hoverCard.finishTileAction()
                        hoverCard.focusUrlBarRequested()
                    } else {
                        hoverCard.tabManager.splitTabs(hoverCard.tabManager.activeTabId, hoverCard.tabId)
                        hoverCard.tabManager.activateTab(hoverCard.tabId)
                        hoverCard.finishTileAction()
                    }
                }
            }
        }

        // ---- RAV-264: a split half's tiles: Pin split · Add a tab · Take out ----
        Row {
            id: splitTilesRow
            visible: hoverCard.isSplitCard
            anchors.fill: tilesRow
            spacing: tilesRow.spacing

            readonly property bool roomForTab: Number(hoverCard.splitInfo.count) < 3
            readonly property int tileCount: roomForTab ? 3 : 2
            readonly property int tileW: Math.floor((width - (tileCount - 1) * spacing) / tileCount)

            PopoutTile {
                id: splitPinTile
                objectName: "splitCardTile_pin"
                width: splitTilesRow.tileW
                height: Theme.hoverTileH
                radius: Theme.hoverTileRadius
                iconName: hoverCard.tabIsPinned ? IconSet.unpinned : IconSet.pinned
                label: hoverCard.tabIsPinned ? qsTr("Unpin split") : qsTr("Pin split")
                active: hoverCard.tabIsPinned
                keyboardFocusable: false
                tooltipText: hoverCard.tabIsPinned ? qsTr("Unpin these tabs") : qsTr("Pin these tabs together")
                onClicked: {
                    const pinned = hoverCard.tabIsPinned
                    splitPinTile.pulseConfirm()
                    hoverCard.finishTileAction()
                    hoverCard.tabManager.setTabPinned(hoverCard.tabId, !pinned)
                }
            }

            PopoutTile {
                id: splitAddTile
                objectName: "splitCardTile_add"
                visible: splitTilesRow.roomForTab
                width: splitTilesRow.tileW
                height: Theme.hoverTileH
                radius: Theme.hoverTileRadius
                iconName: IconSet.addTab
                label: qsTr("Add a tab")
                keyboardFocusable: false
                tooltipText: qsTr("Add a tab to this split  Ctrl+Alt+S")
                onClicked: {
                    splitAddTile.pulseConfirm()
                    hoverCard.finishTileAction()
                    hoverCard.tabManager.createSplitWithNewTab(hoverCard.tabId)
                    hoverCard.focusUrlBarRequested()
                }
            }

            PopoutTile {
                id: splitOutTile
                objectName: "splitCardTile_out"
                width: splitTilesRow.width - (splitTilesRow.tileCount - 1) * (splitTilesRow.tileW + splitTilesRow.spacing)
                height: Theme.hoverTileH
                radius: Theme.hoverTileRadius
                iconName: IconSet.takeOut
                label: qsTr("Take out")
                keyboardFocusable: false
                tooltipText: qsTr("Take this tab out of the split")
                onClicked: {
                    splitOutTile.pulseConfirm()
                    hoverCard.finishTileAction()
                    hoverCard.tabManager.unsplitTab(hoverCard.tabId)
                }
            }
        }

        // The card stays open for everything on this line but closing the split.
        HoverCardSplitLine {
            id: splitLine
            objectName: "hoverCardSplitLine"
            visible: hoverCard.isSplitCard
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: Math.max(0, Theme.hoverCardPad - 4)
            anchors.rightMargin: Math.max(0, Theme.hoverCardPad - 4)
            anchors.bottomMargin: 4
            count: Number(hoverCard.splitInfo.count || 2)
            place: Number(hoverCard.splitInfo.index || 0)
            uneven: Boolean(hoverCard.splitInfo.uneven)
            mirrored: hoverCard.side === "right"
            onMoveRequested: function(step) { hoverCard.tabManager.moveSplitPane(hoverCard.tabId, step) }
            onEvenRequested: hoverCard.tabManager.resetSplitPaneRatios(hoverCard.splitInfo.id)
            onCloseRequested: {
                const split = hoverCard.splitInfo.id
                hoverCard.finishTileAction()
                hoverCard.tabManager.requestCloseSplitGroup(split)
            }
        }

        // ---- RAV-48 §2.5 memory meter: glyph · number · state ............ what happens next ----
        Item {
            id: meterRow
            objectName: "tabHoverMeter"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: Theme.hoverCardPad
            anchors.rightMargin: Theme.hoverCardPad
            anchors.bottomMargin: Theme.hoverCardPad + hoverCard.zoomFooterExtraH + hoverCard.splitLineExtraH
            height: Theme.hoverMeterH

            // What is on screen; swapped mid cross-fade so the old text fades out first.
            property string shownState: hoverCard.meterState
            property string shownGlyph: hoverCard.meterGlyph
            property string shownNumber: hoverCard.meterNumber
            property string shownStateText: hoverCard.meterStateText
            property string shownRight: hoverCard.meterRightText
            property int shownTabId: hoverCard.tabId
            readonly property string leftText: meterRow.shownNumber.length > 0
                ? meterRow.shownNumber + " \u00B7 " + meterRow.shownStateText
                : meterRow.shownStateText
            readonly property string rightText: meterRow.shownRight

            function sync(): void {
                const stateChanged = meterRow.shownState !== hoverCard.meterState
                const retarget = meterRow.shownTabId !== hoverCard.tabId
                const firstNumber = meterRow.shownNumber.length === 0 && hoverCard.meterNumber.length > 0
                const same = !stateChanged && !retarget
                    && meterRow.shownNumber === hoverCard.meterNumber
                    && meterRow.shownStateText === hoverCard.meterStateText
                    && meterRow.shownRight === hoverCard.meterRightText
                if (same)
                    return
                if (!hoverCard.visible || Motion.reducedMotion || hoverCard.opacity < 0.99) {
                    meterRow.apply()
                    return
                }
                if (firstNumber && !stateChanged && !retarget) {
                    // First sample arriving: the number fades in, the rest stays put.
                    meterRow.apply()
                    numberFadeIn.restart()
                    return
                }
                meterSwap.popGlyph = stateChanged && !retarget
                meterSwap.restart()
            }
            function apply(): void {
                meterRow.shownState = hoverCard.meterState
                meterRow.shownGlyph = hoverCard.meterGlyph
                meterRow.shownNumber = hoverCard.meterNumber
                meterRow.shownStateText = hoverCard.meterStateText
                meterRow.shownRight = hoverCard.meterRightText
                meterRow.shownTabId = hoverCard.tabId
            }
            Component.onCompleted: {
                // Break the initial bindings; from here on sync() decides when the text changes.
                meterRow.apply()
            }

            Connections {
                target: hoverCard
                function onMeterLeftTextChanged() { meterRow.sync() }
                function onMeterRightTextChanged() { meterRow.sync() }
                function onMeterStateChanged() { meterRow.sync() }
                function onTabIdChanged() { meterRow.sync() }
            }

            SequentialAnimation {
                id: meterSwap
                property bool popGlyph: false
                ParallelAnimation {
                    OpacityAnimator { target: meterContent; to: 0.0; duration: Math.round(Motion.meterSwap / 2); easing.type: Easing.OutCubic }
                }
                ScriptAction { script: meterRow.apply() }
                ParallelAnimation {
                    OpacityAnimator { target: meterContent; from: 0.0; to: 1.0; duration: Math.round(Motion.meterSwap / 2); easing.type: Easing.OutCubic }
                    ScaleAnimator {
                        target: meterGlyphIcon
                        from: meterSwap.popGlyph ? 0.85 : 1.0
                        to: 1.0
                        duration: meterSwap.popGlyph ? Motion.iconPop : 0
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.popCurve
                    }
                }
            }

            OpacityAnimator {
                id: numberFadeIn
                target: meterNumberText
                from: 0.0
                to: 1.0
                duration: Motion.meterSwap
                easing.type: Easing.OutCubic
            }

            Item {
                id: meterContent
                anchors.fill: parent

                WonderIcon {
                    id: meterGlyphIcon
                    objectName: "tabHoverMeterGlyph"
                    property string glyph: meterRow.shownGlyph
                    x: Math.round((Theme.favicon - Theme.sleepGlyph) / 2)
                    anchors.verticalCenter: parent.verticalCenter
                    name: meterRow.shownGlyph
                    opticalSize: Theme.sleepGlyph
                    animateColor: false
                    color: meterRow.shownState === "frozen" ? Theme.sleepFrozenTone : Theme.textTertiary
                }

                Row {
                    id: meterLeft
                    objectName: "tabHoverMeterLeft"
                    property string text: meterRow.leftText
                    x: Theme.favicon + 7
                    width: Math.min(implicitWidth, Math.max(40, meterContent.width - x))
                    clip: true
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 0

                    Text {
                        id: meterNumberText
                        objectName: "tabHoverMeterNumber"
                        visible: meterRow.shownNumber.length > 0
                        text: meterRow.shownNumber
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Font.Medium
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                        textFormat: Text.PlainText
                    }
                    Text {
                        objectName: "tabHoverMeterState"
                        text: (meterRow.shownNumber.length > 0 ? " \u00B7 " : "") + meterRow.shownStateText
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightRegular
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                        textFormat: Text.PlainText
                    }
                }

                FadeText {
                    id: meterRight
                    objectName: "tabHoverMeterRight"
                    readonly property real room: Math.max(0, meterContent.width - (meterLeft.x + meterLeft.width + 10))
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(contentImplicitWidth, room)
                    height: Theme.hoverMeterH
                    visible: text.length > 0
                    text: meterRow.rightText
                    color: Theme.textTertiary
                    fontPixelSize: Theme.fontSmall
                    fontWeight: Theme.fontWeightRegular
                }
            }
        }

        // ---- RAV-116 zoom footer row (shown only when zoom != 100%, keeps sleep countdown visible) ----
        Item {
            id: zoomFooterRow
            objectName: "tabHoverZoomRow"
            visible: hoverCard.showZoomReadout
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: Theme.hoverCardPad
            anchors.rightMargin: Theme.hoverCardPad
            anchors.bottomMargin: Theme.hoverCardPad + hoverCard.splitLineExtraH
            height: Theme.hoverMeterH

            WonderIcon {
                x: Math.round((Theme.favicon - Theme.sleepGlyph) / 2)
                anchors.verticalCenter: parent.verticalCenter
                name: IconSet.zoom
                opticalSize: Theme.sleepGlyph
                animateColor: false
                color: Theme.textTertiary
            }

            Row {
                x: Theme.favicon + 7
                anchors.verticalCenter: parent.verticalCenter
                spacing: 0

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Zoom") + " \u00B7 "
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightRegular
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }

                Text {
                    objectName: "tabHoverZoomPercent"
                    anchors.verticalCenter: parent.verticalCenter
                    text: hoverCard.tabZoomPercent + "%"
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Font.Medium
                    font.features: ({ "tnum": 1 })
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }
            }

            Item {
                id: zoomFooterResetBtn
                objectName: "tabHoverZoomReset"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: zoomFooterResetLabel.implicitWidth + 6
                height: Theme.hoverMeterH

                function triggerReset(): void {
                    if (!hoverCard.tabManager || hoverCard.tabId < 0)
                        return
                    if (typeof hoverCard.tabManager.resetZoomForTab === "function")
                        hoverCard.tabManager.resetZoomForTab(hoverCard.tabId, "hover")
                    else if (hoverCard.tabManager.resetZoomActive)
                        hoverCard.tabManager.resetZoomActive("hover")
                    hoverCard.refreshZoom()
                }

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radiusClose
                    color: zoomFooterResetMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                }

                Text {
                    id: zoomFooterResetLabel
                    anchors.centerIn: parent
                    text: qsTr("Reset")
                    color: zoomFooterResetMouse.containsMouse ? Theme.textPrimary : Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }

                MouseArea {
                    id: zoomFooterResetMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: zoomFooterResetBtn.triggerReset()
                }
            }
        }
    }
}
