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

    property var sharing: null
    readonly property var actionsViewport: shareLoader.item
    property string detailKey: ""
    readonly property bool folderDetails: detailKey.startsWith("folder:")
    property int usageRevision: 0
    readonly property var usage: {
        usageRevision
        return visible && folderDetails && tabManager ? tabManager.folderUsage(detailKey.slice(7)) : ({})
    }
    signal archiveRequested(string key)
    readonly property bool details: detailKey.length > 0
    readonly property var info: !sharing ? null : details ? sharing.summary(detailKey)
        : tabId >= 0 ? sharing.tab(tabId) : null
    readonly property var agentModeInfo: RavelConfig.automationEnabled && sharing && !details && tabId >= 0
        ? sharing.agentModeInfo("tab:" + tabId) : ({})
    readonly property var folderModeInfo: RavelConfig.automationEnabled && sharing && folderDetails
        ? sharing.agentModeInfo(detailKey) : ({})
    readonly property bool isAgentManagedTab: Boolean(RavelConfig.automationEnabled && !details && !isSplitCard
        && agentModeInfo && agentModeInfo.agentManaged && !agentModeInfo.takenOver)
    // RAV-581: a shared tab of yours that an assistant reads asleep or without pictures. Its own
    // tiles stay, with Show full page and Agent mode below them.
    readonly property bool isSharedAgentTab: Boolean(RavelConfig.automationEnabled && !details && !isSplitCard && !isAgentManagedTab
        && agentModeInfo && agentModeInfo.canChooseMode && agentModeInfo.canShowFullPage && !agentModeInfo.isAutomationSpace)
    readonly property bool hasAgentTiles: isAgentManagedTab || isSharedAgentTab
    readonly property bool waiting: !!(info && info.waitingTabId >= 0 && !info.paused)
    readonly property bool showAgentStatusRow: Boolean(RavelConfig.automationEnabled && !details && !waiting
        && agentModeInfo && String(agentModeInfo.statusText || "").length > 0)
    property bool modePickerOpen: false
    readonly property bool agentTileFocused: agentTilesRow.visible
        && (showFullPageTile.activeFocus || agentModeTile.activeFocus || agentControlTile.activeFocus)
    readonly property real sharedTilesExtraH: isSharedAgentTab ? (Theme.hoverTileH + tilesRow.spacing) : 0
    readonly property real agentStatusExtraH: showAgentStatusRow ? (Theme.hoverMeterH + 4) : 0
    readonly property real modePickerExtraH: (!details && modePickerOpen && tabModePickerLoader.active)
        ? (tabModePickerLoader.implicitHeight + Theme.glassPad) : 0
    readonly property bool reply: !!(info && sharing && sharing.hasReply(info))
    readonly property bool showStrip: !!(info && (waiting || reply || info.shared || info.excluded
        || ((info.agentCreated || info.isAutomationSpace) && details)))
    readonly property real stripHeight: shareLoader.active ? shareLoader.implicitHeight + Theme.hoverCardPad : 0
    readonly property string actionIdentity: info ? JSON.stringify([detailKey, tabId, info.target,
        info.generation, info.waitingTabId, info.comments && info.comments.threadId]) : ""
    onShowStripChanged: if (!showStrip && details && visible) Qt.callLater(checkTarget)
    function isRowHovered(r) {
        return Boolean(r && (r.rowHovered || r.isHovered))
    }
    function loginsLabel(mode) {
        if (mode === "shared")
            return qsTr("Personal logins")
        if (mode === "own")
            return qsTr("Agent logins")
        if (mode === "sandboxed")
            return qsTr("Sandboxed logins")
        return qsTr("Logins off")
    }
    function attentionCopy(reason) {
        const r = String(reason || "")
        if (r === "login" || r === "login_required")
            return qsTr("Sign in to continue.")
        if (r === "captcha")
            return qsTr("Complete the security check to continue.")
        if (r === "switch")
            return qsTr("Open this tab to continue.")
        return qsTr("Check this tab to continue.")
    }
    function firstEnabledAgentTile() {
        return [showFullPageTile, agentModeTile, agentControlTile].find(t => t && t.visible && t.enabled) || null
    }
    function checkTarget() {
        if (visible && details && (!targetRowItem || !showStrip || !targetRowItem.visible
                || (targetRowItem.detailKey !== undefined && targetRowItem.detailKey !== detailKey)))
            dismiss(true)
    }
    function enterDetails() {
        if (shareLoader.item) {
            shareLoader.item.focusFirst()
        } else if (hoverCard.hasAgentTiles) {
            const tile = hoverCard.firstEnabledAgentTile()
            if (tile)
                tile.forceActiveFocus(Qt.TabFocusReason)
        }
    }
    function closeModePicker() {
        hoverCard.modePickerOpen = false
        if (hoverCard.folderDetails) {
            if (shareLoader.item)
                shareLoader.item.focusModeToggle()
        } else if (agentModeTile.visible) {
            agentModeTile.forceActiveFocus(Qt.BacktabFocusReason)
        }
    }
    function chooseAgentMode(target, value, isFolder) {
        if (!hoverCard.sharing)
            return
        hoverCard.modePickerOpen = false
        if (isFolder) {
            if (shareLoader.item)
                shareLoader.item.focusModeToggle()
        } else if (agentModeTile.visible) {
            agentModeTile.forceActiveFocus(Qt.BacktabFocusReason)
        }
        hoverCard.sharing.applyMode(target, value)
    }
    function reveal(thread) {
        if (!sharing || !tabManager)
            return
        const fresh = details ? sharing.summary(detailKey) : sharing.tab(tabId)
        if (!fresh)
            return
        const id = thread ? Number(fresh.comments && fresh.comments.tabId) : fresh.waitingTabId
        if (!(id >= 0) || (thread && !fresh.comments.threadId))
            return
        dismiss(true)
        if (fresh.target && fresh.target.startsWith("folder:"))
            tabManager.setGroupExpanded(fresh.target.slice(7), true)
        if (tabManager.activateTab(id) && thread)
            tabManager.commentThreadRequested(String(fresh.comments.threadId), id)
    }

    component ShareText: Text {
        width: parent.width
        color: Theme.textSecondary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall + 1
        font.hintingPreference: Font.PreferNoHinting
        textFormat: Text.PlainText
        elide: Text.ElideRight
    }

    component ShareAction: T.AbstractButton {
        id: action
        required property var card
        property bool inViewport: true
        property var customViewport: null
        property string pressedFor: ""
        signal chosen()
        height: Theme.glassRowH
        implicitWidth: label.implicitWidth + Theme.glassPad * 3
        width: Math.min(parent.width, implicitWidth)
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        Accessible.name: text
        onActiveFocusChanged: {
            if (!activeFocus) return
            // In a short window bring a keyboard-selected action into view without
            // scrolling an unrelated sibling Flickable.
            const viewport = customViewport || (inViewport ? card.actionsViewport : null)
            if (!viewport || !viewport.contentItem) return
            const top = mapToItem(viewport.contentItem, 0, 0).y
            if (top < viewport.contentY)
                viewport.contentY = top
            else if (top + height > viewport.contentY + viewport.height)
                viewport.contentY = top + height - viewport.height
        }
        onPressed: pressedFor = card.actionIdentity + text
        onCanceled: pressedFor = ""
        onClicked: {
            const ok = card.visible && card.sharing && pressedFor === card.actionIdentity + text
            pressedFor = ""
            if (ok)
                chosen()
        }
        function activateFromKey() {
            if (!card.visible || !card.sharing)
                return
            pressedFor = card.actionIdentity + text
            click()
        }
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) { activateFromKey(); event.accepted = true } }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) { activateFromKey(); event.accepted = true } }
        Keys.onSpacePressed: event => { if (!event.isAutoRepeat) { activateFromKey(); event.accepted = true } }
        contentItem: Text {
            id: label
            text: action.text
            textFormat: Text.PlainText
            color: action.palette.buttonText
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightMedium
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        palette.buttonText: Theme.textPrimary
        background: Rectangle {
            radius: Theme.hoverTileRadius
            color: action.down ? Theme.fillPressed : action.hovered ? Theme.fillButtonHover : Theme.fillHover
            border.color: action.activeFocus ? Theme.focusRing : Theme.stroke
        }
        HoverHandler { cursorShape: Qt.PointingHandCursor }
    }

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
    readonly property string meterGlyph: {
        if (hoverCard.hasAgentTiles && hoverCard.sharing) {
            const b = String(hoverCard.agentModeInfo.backing || "")
            if (b.length > 0)
                return hoverCard.sharing.modeIcon(b)
        }
        return String(hoverCard.meterInfo.glyph || IconSet.awake)
    }
    readonly property bool agentTabLoaded: hoverCard.agentModeInfo && hoverCard.agentModeInfo.isLoaded !== undefined
        ? Boolean(hoverCard.agentModeInfo.isLoaded)
        : hoverCard.tabIsLoaded
    readonly property string meterNumber: {
        if (hoverCard.isAgentManagedTab) {
            const b = String(hoverCard.agentModeInfo.backing || "")
            if (!hoverCard.agentTabLoaded || b === "lightweight")
                return ""
            return hoverCard.meterMemory.known ? String(hoverCard.meterMemory.text || "") : ""
        }
        if (hoverCard.isSharedAgentTab && !hoverCard.agentTabLoaded)
            return ""
        return hoverCard.meterState === "unloaded"
            ? "0 MB"
            : (hoverCard.meterMemory.known ? String(hoverCard.meterMemory.text || "") : "")
    }
    readonly property string meterCpu: hoverCard.isAgentManagedTab
        ? ""
        : (hoverCard.meterState === "awake" || hoverCard.meterState === "dozing"
            ? String(hoverCard.meterMemory.cpuText || "")
            : "")
    readonly property string meterStateText: {
        if (hoverCard.isAgentManagedTab) {
            const b = String(hoverCard.agentModeInfo.backing || "")
            const running = (b.length > 0 && hoverCard.sharing) ? hoverCard.sharing.modeLabel(b) : ""
            if (!hoverCard.agentTabLoaded)
                return running.length > 0 ? (qsTr("Unloaded") + " \u00B7 " + running) : qsTr("Unloaded")
            if (!hoverCard.meterMemory.known)
                return running.length > 0 ? (qsTr("Measuring...") + " \u00B7 " + running) : qsTr("Measuring...")
            return running.length > 0 ? running : qsTr("Visual")
        }
        if (hoverCard.isSharedAgentTab && hoverCard.sharing)
            return hoverCard.agentTabLoaded ? hoverCard.sharing.modeLabel(hoverCard.agentModeInfo.backing)
                : qsTr("Unloaded") + " \u00B7 " + hoverCard.sharing.modeLabel(hoverCard.agentModeInfo.resolved)
        var t = String(hoverCard.meterInfo.stateWord || qsTr("Awake"))
        if (hoverCard.meterCpu.length > 0)
            t += " \u00B7 " + hoverCard.meterCpu
        return t
    }
    readonly property string meterLeftText: hoverCard.meterNumber.length > 0
        ? hoverCard.meterNumber + " \u00B7 " + hoverCard.meterStateText
        : hoverCard.meterStateText
    readonly property string meterRightText: {
        if (hoverCard.isAgentManagedTab) {
            if (hoverCard.info && hoverCard.info.shared && Number(hoverCard.info.remainingMs) >= 0) {
                const ms = Number(hoverCard.info.remainingMs)
                return ms < 60000 ? qsTr("%1s left").arg(Math.ceil(ms / 1000))
                    : qsTr("%1m left").arg(Math.ceil(ms / 60000))
            }
            return ""
        }
        return String(hoverCard.meterInfo.nextStep || "")
    }

    signal focusUrlBarRequested()

    useGlassTransitions: false
    wantsFocus: false
    padding: 0
    margins: 0
    z: 111
    closePolicy: Popup.NoAutoClose

    property real roomWidth: Theme.tabHoverCardW
    width: Math.min(roomWidth, Theme.tabHoverCardW)
    readonly property int zoomFooterExtraH: hoverCard.showZoomReadout ? (Theme.hoverMeterH + 4) : 0
    height: Math.min(canvasItem ? Math.max(0, canvasItem.height - Theme.popoutGap * 2) : baseHeight + stripHeight,
        (details ? Theme.hoverCardPad : baseHeight) + stripHeight)
    readonly property real baseHeight: Theme.hoverCardPad * 2 + 18 + 2 + 15 + 8 + Theme.hoverTileH + Theme.hoverMeterGap + Theme.hoverMeterH + hoverCard.sharedTilesExtraH + hoverCard.agentStatusExtraH + hoverCard.modePickerExtraH + hoverCard.zoomFooterExtraH + hoverCard.splitLineExtraH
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
        const other = hoverCard.tabId !== Number(rowItem.tabId) || !!rowItem.detailKey
        if (other) {
            hoverCard.modePickerOpen = false
            miniButton.pressedTab = -1
            if (miniButton.activeFocus)
                miniButton.focus = false
        }
        hoverCard.targetRowItem = rowItem
        hoverCard.detailKey = rowItem.detailKey || ""
        hoverCard.askingToClose = false
        hoverCard.tabId = !hoverCard.details && rowItem.tabId !== undefined ? Number(rowItem.tabId) : -1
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
        if ((!hoverCard.isSplitCard && !hoverCard.showStrip) || hoverCard._aimX < 0)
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
        if ((!hoverCard.isSplitCard && !hoverCard.showStrip) || !half)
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
        } else if (hoverCard.tabManager.splitInfo(activeId).count >= 4) {
            hoverCard.canSplitTab = false
            hoverCard.splitDisabledReason = qsTr("Split View holds up to 4 tabs")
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
        const inside = hoverCard.side === "right"
            ? Math.min(canvasRect.x + canvasRect.width, sidebarEdgeX) - canvasRect.x
            : canvasRect.x + canvasRect.width - Math.max(canvasRect.x, sidebarEdgeX)
        hoverCard.roomWidth = Math.max(0, Math.floor(inside - 2 * Theme.popoutGap))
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
        if (rowItem && rowItem.detailKey !== undefined && !rowItem.detailKey) return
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
        if (rowItem.detailKey !== undefined && !rowItem.detailKey)
            return
        if (!rowItem.detailKey && rowItem.isStack !== undefined && Boolean(rowItem.isStack))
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
        if ((shareLoader.activeFocus || tabModePickerLoader.activeFocus
                || hoverCard.agentTileFocused || miniButton.activeFocus)
                && targetRowItem && targetRowItem.visible)
            targetRowItem.forceActiveFocus(Qt.BacktabFocusReason)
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
            hoverCard.forgetTab()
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

    Connections {
        target: hoverCard.visible && hoverCard.details ? hoverCard.targetRowItem : null
        ignoreUnknownSignals: true
        function onDetailKeyChanged() { Qt.callLater(hoverCard.checkTarget) }
        function onVisibleChanged() { Qt.callLater(hoverCard.checkTarget) }
        function onYChanged() { hoverCard.updatePlacement() }
    }
    onTargetRowItemChanged: if (!targetRowItem && visible && details) Qt.callLater(checkTarget)

    onSideChanged: hoverCard.dismiss(true)

    function forgetTab(): void {
        detailKey = ""
        modePickerOpen = false
        tabId = -1
        tabTitle = ""
        tabUrl = ""
        tabFaviconSource = ""
        targetRowItem = null
        splitInfo = ({})
        meterInfo = ({})
        meterMemory = ({})
    }

    onClosed: {
        hoverCard.forgetTab()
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
        function onSampled() {
            if (hoverCard.folderDetails)
                hoverCard.usageRevision++
            else
                hoverCard.meterMemory = TabMemorySampler.tabMemory(hoverCard.tabId)
        }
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
            if (hoverCard.folderDetails)
                hoverCard.usageRevision++
            if (changedTabId === hoverCard.tabId)
                hoverCard.refreshMeter()
        }
        function onSleepLevelsChanged() { hoverCard.refreshMeter() }
        function onStructureChanged() {
            if (hoverCard.folderDetails)
                hoverCard.usageRevision++
            hoverCard.refreshSplitInfo()
        }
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
            hoverCard.refreshSplitEligibility()
        }
        function onActiveSplitPanesChanged() { hoverCard.refreshSplitEligibility() }
        function onPrivateSessionReset() { hoverCard.dismiss(true) }
        function onBrowsingDataCleared() { hoverCard.dismiss(true) }
        function onActiveWorkspaceChanged() {
            const nextWs = hoverCard.tabManager && hoverCard.tabManager.activeWorkspaceId !== undefined
                ? String(hoverCard.tabManager.activeWorkspaceId || "")
                : ""
            if (nextWs !== hoverCard._openWorkspaceId)
                hoverCard.dismiss(true)
        }
    }

    Timer {
        id: meterMinuteTimer
        interval: 15000
        repeat: true
        running: hoverCard.visible && !hoverCard.details && hoverCard.tabId >= 0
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
            if ((hoverCard.details || hoverCard.isSplitCard) && (hoverCard._pointerInsideCard || cardHover.hovered))
                return
            if (hoverCard.isRowHovered(r) && hoverCard.visible && !hoverCard.suppressed) {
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
            if (hoverCard.stateName === "grace" && !shareLoader.activeFocus && !tabModePickerLoader.activeFocus
                    && !hoverCard.agentTileFocused && !hoverCard._pointerInsideCard && !cardHover.hovered)
                hoverCard.dismiss(false)
        }
    }

    Timer {
        id: bridgeMaxTimer
        interval: Motion.tabHoverBridgeMaxDelay
        repeat: false
        onTriggered: {
            if (hoverCard.stateName === "grace" && !shareLoader.activeFocus && !tabModePickerLoader.activeFocus
                    && !hoverCard.agentTileFocused && !hoverCard._pointerInsideCard && !cardHover.hovered)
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
        target: ((hoverCard.visible || hoverCard.stateName === "arming") && hoverCard.pointerTracker) ? hoverCard.pointerTracker : null
        ignoreUnknownSignals: true
        function onKeyPressed(key, modifiers) {
            if (hoverCard.modePickerOpen && key === Qt.Key_Escape) {
                if (shareLoader.activeFocus || tabModePickerLoader.activeFocus)
                    return
                hoverCard.modePickerOpen = false
                if (hoverCard.folderDetails)
                    Qt.callLater(function() {
                        if (hoverCard && hoverCard.visible && shareLoader.item)
                            shareLoader.item.focusModeToggle()
                    })
                else if (agentModeTile.visible)
                    Qt.callLater(function() {
                        if (hoverCard && hoverCard.visible && agentModeTile.visible)
                            agentModeTile.forceActiveFocus(Qt.BacktabFocusReason)
                    })
                return
            }
            if ((shareLoader.activeFocus || tabModePickerLoader.activeFocus) && key !== Qt.Key_Escape)
                return
            if (hoverCard.agentTileFocused && (key === Qt.Key_Return || key === Qt.Key_Enter
                    || key === Qt.Key_Space || key === Qt.Key_Tab || key === Qt.Key_Backtab))
                return
            // Only an explicit Tab over the card moves focus away from the page.
            if (hoverCard.visible && key === Qt.Key_Tab && !modifiers && cardHover.hovered) {
                if (miniButton.enabled && !miniButton.activeFocus && !hoverCard.agentTileFocused) {
                    miniButton.forceActiveFocus(Qt.TabFocusReason)
                    return
                }
                if (hoverCard.hasAgentTiles && !hoverCard.agentTileFocused) {
                    const tile = hoverCard.firstEnabledAgentTile()
                    if (tile) {
                        tile.forceActiveFocus(Qt.TabFocusReason)
                        return
                    }
                }
            }
            if (miniButton.activeFocus && (key === Qt.Key_Return || key === Qt.Key_Enter
                    || key === Qt.Key_Space || key === Qt.Key_Escape
                    || (key === Qt.Key_Tab && hoverCard.hasAgentTiles)))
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
        readonly property real availBelowHeader: Math.max(0, height - (Theme.hoverCardPad + 40) - Theme.hoverCardPad)
        readonly property real stripAllocatedH: (!hoverCard.details && hoverCard.showStrip)
            ? Math.min(hoverCard.stripHeight,
                Math.max(0, availBelowHeader - Math.min(tabBodyCol.implicitHeight, Math.floor(availBelowHeader * 0.55))))
            : 0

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
                    if (!hoverCard.isRowHovered(hoverCard.targetRowItem))
                        hoverCard.enterGrace()
                }
            }
        }

        // A click on an empty spot or a dimmed button stays on the card: the page under it never gets it.
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
        }

        Loader {
            id: shareLoader
            objectName: "sharingStrip"
            active: hoverCard.showStrip
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: Theme.hoverCardPad
            y: hoverCard.details ? Theme.hoverCardPad
                : Math.max(Theme.hoverCardPad + 40, cardBody.height - cardBody.stripAllocatedH)
            height: Math.max(0, parent.height - y - Theme.hoverCardPad)
            sourceComponent: Flickable {
                id: scroll
                implicitHeight: column.implicitHeight
                contentHeight: column.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                readonly property var dataMap: hoverCard.info || ({})
                readonly property bool full: hoverCard.details
                readonly property bool showReply: hoverCard.reply && (full || !hoverCard.waiting)
                function focusFirst() {
                    const first = [jump, thread, manage, levels.itemAt(0), folderModeTile, folderArchiveTile, extend, pause, stop].find(b => b && b.visible)
                    if (first) first.forceActiveFocus(Qt.TabFocusReason)
                }
                function focusModeToggle() {
                    if (folderModeTile && folderModeTile.visible)
                        folderModeTile.forceActiveFocus(Qt.BacktabFocusReason)
                }
                function focusFirstModeOption() {
                    const firstOpt = folderModeRepeater.itemAt(0)
                    if (firstOpt && firstOpt.visible)
                        firstOpt.forceActiveFocus(Qt.TabFocusReason)
                }
                Keys.onEscapePressed: function(event) {
                    if (hoverCard.modePickerOpen) {
                        hoverCard.modePickerOpen = false
                        scroll.focusModeToggle()
                        event.accepted = true
                        return
                    }
                    hoverCard.dismiss(true)
                    event.accepted = true
                }
                Column {
                    id: column
                    width: scroll.width
                    spacing: Theme.glassPad
                    Row {
                        visible: scroll.full
                        width: parent.width
                        spacing: Theme.hoverCardPad
                        WonderIcon {
                            objectName: "sharingIcon"
                            name: hoverCard.folderDetails ? IconSet.folder : IconSet.layoutGrid
                            opticalSize: Theme.favicon
                            color: hoverCard.folderDetails ? scroll.dataMap.folderTint || Theme.workspaceAccent : Theme.sharingViolet
                        }
                        ShareText {
                            objectName: "sharingTitle"
                            width: Math.max(0, parent.width - Theme.favicon - Theme.hoverCardPad)
                            text: scroll.dataMap.name || qsTr("Untitled tab")
                            color: Theme.textPrimary
                            font.pixelSize: Theme.fontBody
                            font.weight: Theme.fontWeightSemiBold
                        }
                    }
                    ShareText {
                        objectName: "sharingSubtitle"
                        visible: hoverCard.folderDetails || scroll.full && !!scroll.dataMap.shared
                        wrapMode: Text.Wrap
                        readonly property int count: hoverCard.usage.count || 0
                        text: !visible || !hoverCard.sharing ? "" : (hoverCard.folderDetails
                            ? (count === 1 ? qsTr("1 tab") : qsTr("%1 tabs").arg(count))
                            : hoverCard.sharing.count(scroll.dataMap))
                            + " · " + hoverCard.loginsLabel(scroll.dataMap.logins)
                    }
                    ShareText {
                        visible: scroll.full && !!scroll.dataMap.agentCreated
                        text: qsTr("Started by %1").arg(scroll.dataMap.creator || "")
                    }
                    Row {
                        id: accessTiles
                        visible: scroll.full && !!scroll.dataMap.shared
                        width: parent.width
                        spacing: Theme.glassPadPanel
                        Repeater {
                            id: levels
                            model: ["read-only", "browse_site", "full-control"]
                            delegate: PopoutTile {
                                required property string modelData
                                required property int index
                                objectName: "sharingLevel_" + modelData
                                width: Math.floor((accessTiles.width - 2 * accessTiles.spacing) / 3)
                                radius: Theme.hoverTileRadius
                                label: hoverCard.sharing ? hoverCard.sharing.access(modelData) : ""
                                iconName: [IconSet.backgroundReads, IconSet.webPage, IconSet.interactive][index]
                                active: scroll.dataMap.level === modelData
                                activeColor: Theme.sharingViolet
                                enabled: index !== 2 || !scroll.dataMap.fullControlBlocked
                                tooltipText: enabled ? label : scroll.dataMap.fullControlBlocked || ""
                                actionIdentity: hoverCard.actionIdentity + modelData
                                onActiveFocusChanged: if (activeFocus) scroll.contentY = 0
                                onClicked: if (hoverCard.visible && hoverCard.sharing)
                                    hoverCard.sharing.manage(scroll.dataMap, modelData)
                            }
                        }
                    }
                    Row {
                        id: folderAgentTiles
                        objectName: "folderHoverAgentTiles"
                        readonly property bool canChooseMode: hoverCard.folderDetails && RavelConfig.automationEnabled
                            && Boolean(hoverCard.folderModeInfo && hoverCard.folderModeInfo.canChooseMode)
                        readonly property bool canArchive: scroll.full && !!scroll.dataMap.agentCreated && !scroll.dataMap.shared
                        visible: canChooseMode || canArchive
                        Accessible.ignored: !visible
                        width: parent.width
                        spacing: Theme.glassPadPanel

                        PopoutTile {
                            id: folderModeTile
                            objectName: "folderHoverAgentMode"
                            visible: folderAgentTiles.canChooseMode
                            readonly property string text: qsTr("Agent mode \u00B7 %1").arg(label)
                            width: folderArchiveTile.visible
                                ? Math.floor((folderAgentTiles.width - folderAgentTiles.spacing) / 2)
                                : folderAgentTiles.width
                            height: Theme.hoverTileH
                            radius: Theme.hoverTileRadius
                            iconName: hoverCard.sharing && hoverCard.folderModeInfo
                                ? hoverCard.sharing.modeIcon(hoverCard.folderModeInfo.resolved) : IconSet.assistant
                            label: hoverCard.sharing && hoverCard.folderModeInfo
                                ? hoverCard.sharing.modeLabel(hoverCard.folderModeInfo.resolved) : qsTr("Smart")
                            active: hoverCard.modePickerOpen || Boolean(hoverCard.folderModeInfo && hoverCard.folderModeInfo.override)
                            activeColor: Theme.sharingViolet
                            actionIdentity: hoverCard.actionIdentity + "|folder-mode"
                            tooltipText: qsTr("Choose Agent mode for this folder")
                            onActiveFocusChanged: if (activeFocus) scroll.contentY = 0
                            onClicked: {
                                hoverCard.modePickerOpen = !hoverCard.modePickerOpen
                                if (hoverCard.modePickerOpen) {
                                    Qt.callLater(function() {
                                        if (hoverCard && hoverCard.visible && shareLoader.item)
                                            shareLoader.item.focusFirstModeOption()
                                    })
                                } else if (shareLoader.item) {
                                    shareLoader.item.focusModeToggle()
                                }
                            }
                        }

                        PopoutTile {
                            id: folderArchiveTile
                            objectName: "sharingArchive"
                            visible: folderAgentTiles.canArchive
                            width: folderModeTile.visible
                                ? (folderAgentTiles.width - folderModeTile.width - folderAgentTiles.spacing)
                                : folderAgentTiles.width
                            height: Theme.hoverTileH
                            radius: Theme.hoverTileRadius
                            iconName: IconSet.archived
                            label: qsTr("Done & archive")
                            actionIdentity: hoverCard.actionIdentity + "|folder-archive"
                            tooltipText: qsTr("Finish and archive this folder")
                            onActiveFocusChanged: if (activeFocus) scroll.contentY = 0
                            onClicked: hoverCard.archiveRequested(hoverCard.detailKey)
                        }
                    }
                    Column {
                        id: folderModePicker
                        objectName: "folderHoverModePicker"
                        visible: hoverCard.modePickerOpen && folderModeTile.visible
                        Accessible.ignored: !visible
                        width: parent.width
                        spacing: 2

                        Repeater {
                            id: folderModeRepeater
                            model: folderModePicker.visible && hoverCard.sharing ? [
                                { value: "", label: qsTr("Use Space setting (%1)").arg(hoverCard.sharing.modeLabel(hoverCard.folderModeInfo.inherited)),
                                  checked: !hoverCard.folderModeInfo.override },
                                { value: "smart", label: qsTr("Smart"), checked: hoverCard.folderModeInfo.override === "smart" },
                                { value: "lightweight", label: qsTr("Lightweight"), checked: hoverCard.folderModeInfo.override === "lightweight" },
                                { value: "interactive", label: qsTr("Interactive"), checked: hoverCard.folderModeInfo.override === "interactive" },
                                { value: "visual", label: qsTr("Visual"), checked: hoverCard.folderModeInfo.override === "visual" }
                            ] : []
                            delegate: ShareAction {
                                required property var modelData
                                card: hoverCard
                                objectName: "folderHoverModeOption_" + (modelData.value || "inherit")
                                width: folderModePicker.width
                                text: (modelData.checked ? "\u2713 " : "") + modelData.label
                                onChosen: hoverCard.chooseAgentMode(hoverCard.detailKey, String(modelData.value), true)
                            }
                        }

                        ShareText {
                            text: qsTr("Access stays the same.")
                            font.pixelSize: Theme.fontSmall
                            color: Theme.textTertiary
                        }
                    }
                    Row {
                        visible: hoverCard.folderDetails
                        width: parent.width
                        spacing: Theme.hoverCardPad
                        Item {
                            width: Theme.favicon
                            height: Theme.hoverMeterH
                            WonderIcon {
                                anchors.centerIn: parent
                                opticalSize: Theme.sleepGlyph
                                name: hoverCard.usage.awake ? IconSet.awake : hoverCard.usage.sleeping ? IconSet.asleep : IconSet.unload
                                color: Theme.textTertiary
                            }
                        }
                        ShareText {
                            objectName: "sharingMemory"
                            anchors.verticalCenter: parent.verticalCenter
                            width: Math.max(0, parent.width - Theme.favicon - Theme.hoverCardPad)
                            text: TabMemorySampler.formatBytes(Number(hoverCard.usage.bytes || 0)) + (hoverCard.usage.states ? " · " + hoverCard.usage.states : "")
                            font.pixelSize: Theme.fontSmall
                            font.features: ({ "tnum": 1 })
                            color: Theme.textSecondary
                            wrapMode: Text.Wrap
                        }
                    }
                    ShareText {
                        objectName: "sharingTime"
                        visible: !!scroll.dataMap.shared && (scroll.full || !hoverCard.waiting && !scroll.showReply)
                        text: hoverCard.sharing ? hoverCard.sharing.status(scroll.dataMap) : ""
                        font.pixelSize: Theme.fontSmall
                        font.features: ({ "tnum": 1 })
                        color: scroll.dataMap.remainingMs >= 0 && scroll.dataMap.remainingMs < 60000
                            ? Theme.agentAttention : Theme.textSecondary
                        wrapMode: Text.Wrap
                    }
                    ShareText {
                        visible: !scroll.full && !!scroll.dataMap.excluded && !scroll.showReply
                        text: qsTr("Only you can see this tab.")
                    }
                    Flow {
                        id: controls
                        readonly property real extra: Math.floor(Math.max(0, width - pause.implicitWidth
                            - stop.implicitWidth - spacing - (extend.visible ? extend.implicitWidth + spacing : 0))
                            / (extend.visible ? 3 : 2))
                        visible: scroll.full && !!scroll.dataMap.shared
                        width: parent.width
                        spacing: Theme.glassPad
                        ShareAction {
                            id: extend
                            width: Math.min(parent.width, implicitWidth + controls.extra)
                            card: hoverCard
                            objectName: "sharingExtend"
                            visible: scroll.dataMap.remainingMs > 0
                            text: qsTr("+15m")
                            onChosen: hoverCard.sharing.manage(scroll.dataMap, "extend")
                        }
                        ShareAction {
                            id: pause
                            width: Math.min(parent.width, implicitWidth + controls.extra)
                            card: hoverCard
                            objectName: "sharingPause"
                            text: scroll.dataMap.paused ? qsTr("Resume") : qsTr("Pause")
                            onChosen: hoverCard.sharing.manage(scroll.dataMap, scroll.dataMap.paused ? "resume" : "pause")
                        }
                        ShareAction {
                            id: stop
                            width: Math.min(parent.width, implicitWidth + controls.extra)
                            card: hoverCard
                            objectName: "sharingStop"
                            text: qsTr("Stop sharing")
                            palette.buttonText: Theme.danger
                            onChosen: hoverCard.sharing.manage(scroll.dataMap, "stop")
                        }
                    }
                    Rectangle {
                        visible: hoverCard.waiting
                        width: parent.width
                        height: request.implicitHeight + Theme.glassPad * 2
                        radius: Theme.hoverTileRadius
                        color: Theme.withA(Theme.agentAttention, 0.10)
                        Column {
                            id: request
                            x: Theme.glassPad
                            y: x
                            width: parent.width - 2 * x
                            spacing: Theme.glassPad
                            ShareText {
                                text: qsTr("Needs you")
                                color: Theme.agentAttention
                                font.weight: Theme.fontWeightSemiBold
                            }
                            ShareText {
                                objectName: "sharingAttention"
                                text: hoverCard.attentionCopy(scroll.dataMap.attention)
                                wrapMode: Text.Wrap
                                maximumLineCount: 2
                            }
                            ShareAction {
                                id: jump
                                objectName: "sharingJump"
                                card: hoverCard
                                text: qsTr("Jump to tab")
                                onChosen: hoverCard.reveal(false)
                            }
                        }
                    }
                    Column {
                        visible: scroll.showReply
                        width: parent.width
                        spacing: Theme.glassPad
                        readonly property var comment: scroll.dataMap.comments || ({})
                        ShareText {
                            objectName: "sharingReply"
                            text: String(parent.comment.preview || "").slice(0, 240)
                            maximumLineCount: 1
                        }
                        Flow {
                            width: parent.width
                            spacing: Theme.glassPad
                            Row {
                                height: Theme.glassRowH
                                spacing: Theme.glassPad
                                WonderIcon {
                                    anchors.verticalCenter: parent.verticalCenter
                                    name: IconSet.reply
                                    opticalSize: Theme.favicon
                                    color: Theme.agentAttention
                                }
                                ShareText {
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: Math.min(implicitWidth, scroll.width - Theme.favicon - Theme.glassPad)
                                    text: scroll.dataMap.comments && scroll.dataMap.comments.count > 1
                                        ? qsTr("%1 replies").arg(scroll.dataMap.comments.count) : qsTr("1 reply")
                                }
                            }
                            ShareAction {
                                id: thread
                                card: hoverCard
                                text: qsTr("Open thread")
                                onChosen: hoverCard.reveal(true)
                            }
                        }
                    }
                    ShareAction {
                        id: manage
                        card: hoverCard
                        visible: !scroll.full && !!scroll.dataMap.shared && !hoverCard.waiting && !scroll.showReply
                        text: qsTr("Manage")
                        onChosen: hoverCard.detailKey = scroll.dataMap.target
                    }
                }
            }
        }

        // ---- Header: favicon + fading bold title + muted domain + status pills (§4.1) ----
        Item {
            id: headerArea
            visible: !hoverCard.details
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
                    cache: false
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
                visible: hoverCard.visible && !hoverCard.details && canMove()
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
                Keys.onTabPressed: event => {
                    if (hoverCard.hasAgentTiles) {
                        const tile = hoverCard.firstEnabledAgentTile()
                        if (tile) {
                            tile.forceActiveFocus(Qt.TabFocusReason)
                            event.accepted = true
                            return
                        }
                    }
                    event.accepted = true
                }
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
                    elide: Text.ElideLeft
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
                            name: String(statusPillItem.modelData.kind) === "muted" ? IconSet.soundMuted : IconSet.sound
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

        // ---- Non-details body below header: clipped & scrollable in short windows so tiles never overlap header (M4) ----
        Flickable {
            id: tabBodyFlick
            objectName: "tabHoverBodyFlick"
            visible: !hoverCard.details
            anchors.top: headerArea.bottom
            anchors.topMargin: 5
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.bottomMargin: cardBody.stripAllocatedH + Theme.hoverCardPad
            contentWidth: width
            contentHeight: tabBodyCol.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: tabBodyCol
                width: tabBodyFlick.width

                // Room for the 3px outer keyboard focus ring on PopoutTile without clipping at y=0.
                Item {
                    width: 1
                    height: 3
                }

                Item {
                    id: tilesHost
                    x: Theme.hoverCardPad
                    width: Math.max(0, parent.width - Theme.hoverCardPad * 2)
                    height: Theme.hoverTileH + hoverCard.sharedTilesExtraH

                    // ---- 3 quick-action tiles: Pin · Essential · Split (§4.5) ----
                    Row {
                        id: tilesRow
                        visible: !hoverCard.isSplitCard && !hoverCard.details && !hoverCard.isAgentManagedTab
                        width: parent.width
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
                                ? (hoverCard.tabIsActive ? qsTr("Add a tab in Split View") : qsTr("Split with current tab"))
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

                    // ---- RAV-568: active Automation tab tiles: Show full page · <Mode> · Pause/Resume/Close ----
                    // A shared tab has the first two, and pauses from its sharing controls below.
                    Row {
                        id: agentTilesRow
                        objectName: "tabHoverAgentTiles"
                        visible: hoverCard.hasAgentTiles
                        Accessible.ignored: !visible
                        y: hoverCard.sharedTilesExtraH
                        width: parent.width
                        height: Theme.hoverTileH
                        spacing: tilesRow.spacing

                        readonly property int tileCount: agentControlTile.visible ? 3 : 2
                        readonly property int tileW: Math.floor((width - (tileCount - 1) * spacing) / tileCount)

                        PopoutTile {
                            id: showFullPageTile
                            objectName: "tabHoverTile_showFullPage"
                            width: agentTilesRow.tileW
                            height: Theme.hoverTileH
                            radius: Theme.hoverTileRadius
                            iconName: IconSet.backgroundReads
                            label: qsTr("Show full page")
                            enabled: Boolean(hoverCard.agentModeInfo && hoverCard.agentModeInfo.canShowFullPage)
                            actionIdentity: hoverCard.actionIdentity + "|show-full"
                            tooltipText: enabled
                                ? qsTr("Show the full page while the agent keeps working")
                                : qsTr("Already showing full page")
                            onActiveFocusChanged: if (activeFocus) tabBodyFlick.contentY = 0
                            Keys.onEscapePressed: function(event) { hoverCard.dismiss(true); event.accepted = true }
                            onClicked: {
                                if (!hoverCard.tabManager || hoverCard.tabId < 0 || !enabled)
                                    return
                                showFullPageTile.pulseConfirm()
                                hoverCard.tabManager.showFullPageForTab(hoverCard.tabId)
                                hoverCard.finishTileAction()
                            }
                        }

                        PopoutTile {
                            id: agentModeTile
                            objectName: "tabHoverTile_agentMode"
                            width: agentControlTile.visible ? agentTilesRow.tileW
                                : agentTilesRow.width - agentTilesRow.tileW - agentTilesRow.spacing
                            height: Theme.hoverTileH
                            radius: Theme.hoverTileRadius
                            iconName: hoverCard.sharing && hoverCard.agentModeInfo
                                ? hoverCard.sharing.modeIcon(hoverCard.agentModeInfo.resolved) : IconSet.assistant
                            label: hoverCard.sharing && hoverCard.agentModeInfo
                                ? hoverCard.sharing.modeLabel(hoverCard.agentModeInfo.resolved) : qsTr("Smart")
                            active: hoverCard.modePickerOpen || Boolean(hoverCard.agentModeInfo && hoverCard.agentModeInfo.override)
                            activeColor: Theme.sharingViolet
                            actionIdentity: hoverCard.actionIdentity + "|agent-mode"
                            tooltipText: qsTr("Choose Agent mode for this tab")
                            onActiveFocusChanged: if (activeFocus) tabBodyFlick.contentY = 0
                            Keys.onEscapePressed: function(event) {
                                if (hoverCard.modePickerOpen)
                                    hoverCard.closeModePicker()
                                else
                                    hoverCard.dismiss(true)
                                event.accepted = true
                            }
                            onClicked: {
                                hoverCard.modePickerOpen = !hoverCard.modePickerOpen
                                if (hoverCard.modePickerOpen && tabModePickerLoader.item)
                                    tabModePickerLoader.item.focusFirst()
                            }
                        }

                        PopoutTile {
                            id: agentControlTile
                            objectName: "tabHoverTile_agentControl"
                            visible: hoverCard.isAgentManagedTab
                            readonly property bool attentionClose: Boolean(hoverCard.agentModeInfo && hoverCard.agentModeInfo.needsAttention)
                            readonly property bool paused: Boolean(hoverCard.agentModeInfo && hoverCard.agentModeInfo.paused)
                            width: Math.max(agentTilesRow.tileW, agentTilesRow.width - 2 * (agentTilesRow.tileW + agentTilesRow.spacing))
                            height: Theme.hoverTileH
                            radius: Theme.hoverTileRadius
                            iconName: attentionClose ? IconSet.close : (paused ? IconSet.play : IconSet.pause)
                            label: attentionClose ? qsTr("Close") : (paused ? qsTr("Resume") : qsTr("Pause"))
                            actionIdentity: hoverCard.actionIdentity + "|" + label
                            tooltipText: attentionClose ? qsTr("Close tab") : (paused ? qsTr("Resume agent") : qsTr("Pause agent"))
                            onActiveFocusChanged: if (activeFocus) tabBodyFlick.contentY = 0
                            Keys.onEscapePressed: function(event) { hoverCard.dismiss(true); event.accepted = true }
                            onClicked: {
                                if (!hoverCard.tabManager || hoverCard.tabId < 0)
                                    return
                                agentControlTile.pulseConfirm()
                                if (attentionClose) {
                                    hoverCard.tabManager.requestCloseTab(hoverCard.tabId)
                                    hoverCard.finishTileAction()
                                } else if (paused) {
                                    hoverCard.tabManager.resumeAgentOnTab(hoverCard.tabId)
                                } else {
                                    hoverCard.tabManager.pauseAgentOnTab(hoverCard.tabId)
                                }
                            }
                        }
                    }

                    // ---- RAV-264: a split half's tiles: Pin split · Add a tab · Take out ----
                    Row {
                        id: splitTilesRow
                        visible: hoverCard.isSplitCard
                        anchors.fill: parent
                        spacing: tilesRow.spacing

                        readonly property bool roomForTab: Number(hoverCard.splitInfo.count) < 4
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
                                if (!hoverCard.tabManager || hoverCard.tabId < 0)
                                    return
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
                                if (!hoverCard.tabManager || hoverCard.tabId < 0)
                                    return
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
                                if (!hoverCard.tabManager || hoverCard.tabId < 0)
                                    return
                                splitOutTile.pulseConfirm()
                                hoverCard.finishTileAction()
                                hoverCard.tabManager.unsplitTab(hoverCard.tabId)
                            }
                        }
                    }
                }

                Item {
                    width: 1
                    height: Theme.hoverMeterGap
                }

                // ---- RAV-48 §2.5 memory meter: glyph · number · state ............ what happens next ----
                Item {
                    id: meterRow
                    visible: !hoverCard.details
                    objectName: "tabHoverMeter"
                    x: Theme.hoverCardPad
                    width: Math.max(0, parent.width - Theme.hoverCardPad * 2)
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
                            && meterRow.shownGlyph === hoverCard.meterGlyph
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
                        function onMeterGlyphChanged() { meterRow.sync() }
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

                Item {
                    visible: hoverCard.showAgentStatusRow
                    width: 1
                    height: 4
                }

                // ---- RAV-568: plain status/reason directly under meter (active Automation & post-takeover tabs) ----
                Item {
                    id: agentStatusRow
                    objectName: "tabHoverAgentStatusRow"
                    visible: hoverCard.showAgentStatusRow
                    Accessible.ignored: !visible
                    x: Theme.hoverCardPad
                    width: Math.max(0, parent.width - Theme.hoverCardPad * 2)
                    height: Theme.hoverMeterH

                    Text {
                        id: agentStatusText
                        objectName: "tabHoverAgentStatus"
                        x: Theme.favicon + 7
                        width: Math.max(0, parent.width - x)
                        anchors.verticalCenter: parent.verticalCenter
                        text: hoverCard.agentModeInfo ? String(hoverCard.agentModeInfo.statusText || "") : ""
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        color: (hoverCard.agentModeInfo && hoverCard.agentModeInfo.needsAttention)
                            ? Theme.agentAttention : Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: (hoverCard.agentModeInfo && hoverCard.agentModeInfo.needsAttention)
                            ? Theme.fontWeightMedium : Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                }

                Item {
                    visible: tabModePickerLoader.active
                    width: 1
                    height: Theme.glassPad
                }

                // ---- RAV-568: inline frosted Agent Mode picker inside TabHoverPopover ----
                Loader {
                    id: tabModePickerLoader
                    objectName: "tabHoverModePickerLoader"
                    active: hoverCard.hasAgentTiles && hoverCard.modePickerOpen
                    visible: active
                    onLoaded: Qt.callLater(function() {
                        if (hoverCard && hoverCard.visible && hoverCard.modePickerOpen && tabModePickerLoader.item)
                            tabModePickerLoader.item.focusFirst()
                    })
                    x: Theme.hoverCardPad
                    width: Math.max(0, parent.width - Theme.hoverCardPad * 2)
                    sourceComponent: Column {
                        id: tabModeCol
                        objectName: "tabHoverModePicker"
                        width: parent ? parent.width : 0
                        spacing: 2

                        function focusFirst() {
                            const first = tabModeRepeater.itemAt(0)
                            if (first)
                                first.forceActiveFocus(Qt.TabFocusReason)
                        }

                        Keys.onEscapePressed: function(event) {
                            event.accepted = true
                            hoverCard.closeModePicker()
                        }

                        Repeater {
                            id: tabModeRepeater
                            model: hoverCard.sharing && hoverCard.agentModeInfo ? [
                                { value: "",
                                  label: hoverCard.agentModeInfo.inheritedFrom === "folder"
                                      ? qsTr("Use folder setting (%1)").arg(hoverCard.sharing.modeLabel(hoverCard.agentModeInfo.inherited))
                                      : qsTr("Use Space setting (%1)").arg(hoverCard.sharing.modeLabel(hoverCard.agentModeInfo.inherited)),
                                  checked: !hoverCard.agentModeInfo.override },
                                { value: "smart", label: qsTr("Smart"), checked: hoverCard.agentModeInfo.override === "smart" },
                                { value: "lightweight", label: qsTr("Lightweight"), checked: hoverCard.agentModeInfo.override === "lightweight" },
                                { value: "interactive", label: qsTr("Interactive"), checked: hoverCard.agentModeInfo.override === "interactive" },
                                { value: "visual", label: qsTr("Visual"), checked: hoverCard.agentModeInfo.override === "visual" }
                            ] : []
                            delegate: ShareAction {
                                required property var modelData
                                card: hoverCard
                                inViewport: false
                                customViewport: tabBodyFlick
                                objectName: "tabHoverModeOption_" + (modelData.value || "inherit")
                                width: tabModeCol.width
                                text: (modelData.checked ? "\u2713 " : "") + modelData.label
                                onChosen: hoverCard.chooseAgentMode("tab:" + hoverCard.tabId, String(modelData.value), false)
                            }
                        }

                        ShareText {
                            text: qsTr("Access stays the same.")
                            font.pixelSize: Theme.fontSmall
                            color: Theme.textTertiary
                        }
                    }
                }

                Item {
                    visible: hoverCard.showZoomReadout
                    width: 1
                    height: 4
                }

                // ---- RAV-116 zoom footer row (shown only when zoom != 100%, keeps sleep countdown visible) ----
                Item {
                    id: zoomFooterRow
                    objectName: "tabHoverZoomRow"
                    visible: hoverCard.showZoomReadout
                    x: Theme.hoverCardPad
                    width: Math.max(0, parent.width - Theme.hoverCardPad * 2)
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

                Item {
                    visible: hoverCard.isSplitCard
                    width: 1
                    height: 4
                }

                // The card stays open for everything on this line but closing the split.
                HoverCardSplitLine {
                    id: splitLine
                    objectName: "hoverCardSplitLine"
                    visible: hoverCard.isSplitCard
                    x: Math.max(0, Theme.hoverCardPad - 4)
                    width: Math.max(0, parent.width - x * 2)
                    info: hoverCard.splitInfo
                    mirrored: hoverCard.side === "right"
                    onMoveRequested: function(side) {
                        if (hoverCard.tabManager && hoverCard.tabId >= 0)
                            hoverCard.tabManager.moveSplitPane(hoverCard.tabId, side)
                    }
                    onSwapRequested: {
                        if (hoverCard.tabManager && hoverCard.splitInfo.id)
                            hoverCard.tabManager.swapSplitPanes(hoverCard.splitInfo.id)
                    }
                    onEvenRequested: {
                        if (hoverCard.tabManager && hoverCard.splitInfo.id)
                            hoverCard.tabManager.resetSplitPaneRatios(hoverCard.splitInfo.id)
                    }
                    onCloseRequested: {
                        if (!hoverCard.tabManager || !hoverCard.splitInfo.id)
                            return
                        const split = hoverCard.splitInfo.id
                        hoverCard.finishTileAction()
                        hoverCard.tabManager.requestCloseSplitGroup(split)
                    }
                }
            }
        }
    }
}
