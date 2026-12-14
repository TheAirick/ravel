import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "PopoutGeometry.js" as PopoutGeometry

// Part C: Sidebar tab hover quick-action pop-out card & state machine (RAV-40 §4).
// Focus-less frosted card nested inside the web canvas edge beside the hovered tab row,
// with 420 ms dwell, instant y-glide retargeting, 180 ms grace + bridge triangle, and 320 ms warm window.
Popup {
    id: hoverCard
    objectName: "tabHoverPopover"

    property var tabManager: null
    property Item canvasItem: null
    property Item sidebarItem: null
    property string side: RavelConfig.sidebarSide
    property var pointerTracker: null
    property bool suppressed: false
    property Item backdropSourceItem: null
    property Item _resolvedBackdropSource: null

    // Observability for tests (§7.1 steps 14–19)
    property int openCount: 0
    readonly property real titleCenterOffset: Theme.hoverCardPad + 9
    readonly property real titleCenterYInOverlay: hoverCard.y + hoverCard.titleCenterOffset
    readonly property int cardRadius: Theme.popoutRadius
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
    property bool canSplitTab: true
    property string splitDisabledReason: ""

    signal focusUrlBarRequested()

    popupType: Popup.Item
    modal: false
    focus: false
    padding: 0
    margins: 0
    clip: false
    z: 111
    closePolicy: Popup.NoAutoClose

    width: Theme.tabHoverCardW
    height: Theme.hoverCardPad * 2 + 18 + 2 + 15 + 8 + Theme.hoverTileH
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
        var list = []
        if (hoverCard.tabIsLoaded && hoverCard.tabLifecycleState === "frozen")
            list.push({ kind: "paused", text: qsTr("Paused") })
        if (!hoverCard.tabIsLoaded && list.length < 2)
            list.push({ kind: "unloaded", text: qsTr("Unloaded") })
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
        for (var i = 0; i < pills.length; ++i)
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
        hoverCard.targetRowItem = rowItem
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

    function resolveBackdropFromWindow(win: var): Item {
        return (win && win.popoverBackdropSource) ? win.popoverBackdropSource : null
    }

    function openForRow(rowItem: var): void {
        if (!rowItem || hoverCard.suppressed)
            return
        const targetParent = hoverCard.resolveOverlayParent(rowItem)
        if (!targetParent)
            return
        hoverCard.parent = targetParent

        const refWin = rowItem.Window ? rowItem.Window.window : null
        hoverCard._resolvedBackdropSource = hoverCard.backdropSourceItem
            ? hoverCard.backdropSourceItem
            : hoverCard.resolveBackdropFromWindow(refWin)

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
            if (sameLine && movingTowardCard) {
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
            if (hoverCard.stateName === "grace" && !hoverCard._pointerInsideCard && !cardHover.hovered)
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
        hoverCard._glideEnabled = false
        hoverCard._pointerInsideCard = false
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
        function onKeyPressed() {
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

    background: Item {
        RavelToolTipHost {}
        SoftShadow {
            objectName: "tabHoverSoftShadow"
            anchors.fill: parent
            radius: hoverCard.cardRadius
            blurSigma: 12.0
            spread: 28.0
            offsetY: 6.0
            active: hoverCard.visible && hoverCard.opacity > 0.01
        }
        FrostedBackdrop {
            objectName: "tabHoverFrostedBackdrop"
            anchors.fill: parent
            sourceItem: hoverCard.backdropSourceItem
                ? hoverCard.backdropSourceItem
                : (hoverCard._resolvedBackdropSource
                    ? hoverCard._resolvedBackdropSource
                    : hoverCard.resolveBackdropFromWindow(Window.window))
            active: hoverCard.visible && hoverCard.opacity > 0.01
            sourceOffsetX: hoverCard.x
            sourceOffsetY: hoverCard.y
            radius: hoverCard.cardRadius
            borderWidth: Theme.borderWidth
        }
    }

    contentItem: Item {
        id: cardBody
        anchors.fill: parent

        HoverHandler {
            id: cardHover
            onHoveredChanged: {
                hoverCard._pointerInsideCard = hovered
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
                    name: "globe"
                    opticalSize: 15
                    color: Theme.iconMuted
                }
            }

            FadeText {
                id: titleText
                objectName: "tabHoverTitle"
                x: favBox.width + 7
                y: 0
                width: Math.max(0, headerArea.width - x)
                height: 18
                text: hoverCard.displayTitle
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
                width: Math.max(0, headerArea.width - x)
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
                    width: Math.min(implicitWidth, Math.max(40, subtitleRow.width - (hoverCard.statusPills.length > 0 ? 70 : 0)))
                }

                Repeater {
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

                        Rectangle {
                            visible: String(statusPillItem.modelData.kind) === "paused"
                            anchors.verticalCenter: parent.verticalCenter
                            width: 6
                            height: 6
                            radius: 3
                            color: Theme.tabFrozenDot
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
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: Theme.hoverCardPad
            anchors.rightMargin: Theme.hoverCardPad
            anchors.bottomMargin: Theme.hoverCardPad
            height: Theme.hoverTileH
            spacing: 6

            readonly property int tileW: Math.floor((width - 2 * spacing) / 3)

            PopoutTile {
                id: pinTile
                objectName: "tabHoverTile_pin"
                width: tilesRow.tileW
                height: Theme.hoverTileH
                radius: Theme.hoverTileRadius
                iconName: hoverCard.tabIsPinned ? "pin-off" : "pin"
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
                iconName: "star"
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
                iconName: "split-view"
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
    }
}
