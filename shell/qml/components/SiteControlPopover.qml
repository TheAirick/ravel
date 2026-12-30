import "DisplayText.js" as DisplayText
import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "PopoutGeometry.js" as PopoutGeometry

// Part B: Sidebar-adjacent frosted Site Controls pop-out card (RAV-40 §3).
// Nested inside the web canvas corner at Theme.popoutGap from both the canvas edge and the
// sidebar inner edge (mirrored on right sidebar, beside floating peek card in peek mode).
GlassPopup {
    id: siteControls
    objectName: "siteControlsPopover"

    property var tabManager: null
    property Item canvasItem: null
    property Item sidebarItem: null
    property string side: RavelConfig.sidebarSide

    // AOT-safe merged site snapshot refreshed via Connections + refresh().
    property var site: ({
        url: "",
        parts: { host: "", path: "", kind: "blank", secure: false, showMore: false },
        boost: { eligible: false, host: "", exists: false, domain: "", hasCss: false, hasJs: false, enabled: false, fileLabel: "" },
        fallbackHost: "",
        fallbackBrowser: "",
        fallbackOn: false,
        fallbackPattern: "",
        readsTrust: "off",
        readsPattern: "",
        spaceId: "",
        spaceName: "",
        autofillEligible: false,
        activeTabIsSplit: false,
        activeSplitCount: 0,
        activeTabIsEssential: false,
        activeTabIsPinned: false,
        activeInternalPage: "",
        sendTo: []
    })
    property real zoomLevel: 1.0
    property bool zoomStepperOpen: false
    property bool _copied: false
    property double lastCloseTimestamp: 0
    property bool _suppressFocusReturnOnClose: false
    property bool _isOpenTransitionDone: false
    property real _maxHeight: 600
    property bool _scrollToThisSiteOnOpen: false
    property string _openWorkspaceId: ""

    readonly property int radius: Theme.glassRadius
    readonly property bool hasSubmenuOpen: siteControls.hasOpenHostedFlyout
    readonly property int contentW: Math.max(180, Theme.siteControlsW - 2 * Theme.popoutPad)
    readonly property int tileGap: 6
    readonly property int tileW: Math.floor((contentW - 3 * tileGap) / 4)

    readonly property string urlKind: String(siteControls.site.parts ? siteControls.site.parts.kind : "blank")
    readonly property bool isVerifiedSecure: siteControls.urlKind === "web"
        && Boolean(siteControls.site.parts && siteControls.site.parts.secure)
        && Boolean(siteControls.tabManager && siteControls.tabManager.activeWebView
            && siteControls.tabManager.activeWebView.connectionSecure)
    readonly property bool isNotSecureStatus: siteControls.urlKind !== "file"
        && siteControls.urlKind !== "internal"
        && !siteControls.isVerifiedSecure
    readonly property bool isInternalPage: siteControls.urlKind === "internal"
        || String(siteControls.site.activeInternalPage || "").length > 0
    readonly property bool isWebUrl: siteControls.urlKind === "web" || siteControls.urlKind === "insecure"
    readonly property int zoomPercent: Math.round(siteControls.zoomLevel * 100)
    readonly property bool showReaderRow: !siteControls.isInternalPage && siteControls.isWebUrl
    readonly property string readerState: siteControls.tabManager
        ? String(siteControls.tabManager.activeReaderState || "off")
        : "off"
    readonly property bool readerAvailable: siteControls.tabManager
        ? Boolean(siteControls.tabManager.activeReaderAvailable)
        : false
    readonly property bool readerUnavailableHere: siteControls.tabManager
        ? Boolean(siteControls.tabManager.activeReaderUnavailableHere)
        : false
    readonly property int readerMinutes: siteControls.tabManager
        ? Number(siteControls.tabManager.activeReaderMinutes || 0)
        : 0

    function readerUnavailableReasonText(): string {
        const code = siteControls.tabManager ? String(siteControls.tabManager.activeReaderUnavailableReason || "") : ""
        if (code === "pip")
            return qsTr("Not available during Picture-in-Picture")
        if (code === "fullscreen")
            return qsTr("Exit full screen to use Reader Mode")
        if (code === "agent")
            return qsTr("Paused while the assistant is working")
        if (code === "unloaded")
            return qsTr("Tab is asleep")
        return qsTr("Works on web pages")
    }

    function toggleReader(): void {
        if (!siteControls.tabManager)
            return
        siteControls._suppressFocusReturnOnClose = true
        const wasOff = siteControls.readerState === "off"
        siteControls.tabManager.toggleReaderMode(Number(siteControls.tabManager.activeTabId))
        if (wasOff)
            siteControls.close()
    }

    readonly property bool showAutofillTool: !siteControls.isInternalPage && siteControls.isWebUrl && RavelConfig.credentialsEnabled
    readonly property bool showBoostTool: !siteControls.downloadsPrivate && !siteControls.isInternalPage && RavelConfig.boostsEnabled && Boolean(siteControls.site.boost && siteControls.site.boost.eligible)
    readonly property bool showSendToTool: !siteControls.isInternalPage && RavelConfig.actionsEnabled && Boolean(siteControls.site.sendTo && siteControls.site.sendTo.length > 0)
    readonly property bool showToolsSection: siteControls.showAutofillTool || siteControls.showBoostTool || siteControls.showSendToTool

    readonly property bool showBoostRow: siteControls.showBoostTool
    function createStarterBoost(): void {
        if (siteControls.downloadsPrivate)
            return
        const b = siteControls.site.boost
        if (!b)
            return
        const res = BoostsManager.createStarterBoost(String(b.host || ""))
        if (res && res.ok)
            siteControls.boostCreatedToastRequested(String(res.domain || b.host || ""))
        siteControls.refresh()
    }
    function openAutomationSettings(): void {
        siteControls._suppressFocusReturnOnClose = true
        siteControls.close()
        siteControls.settingsRequested("automation")
    }
    function setBackgroundReadsAllowed(allow: bool): void {
        if (siteControls.downloadsPrivate)
            return
        if (siteControls.readsIsWiderRule)
            return
        const sid = String(siteControls.site.spaceId || "")
        if (allow)
            RavelConfig.addSpaceAutomationDomain(sid, siteControls.readsHost)
        else
            RavelConfig.removeSpaceAutomationDomain(sid, siteControls.readsPattern)
    }
    readonly property string privacyHost: RavelConfig.privacySiteHostForUrl(String(siteControls.site.url || ""))
    readonly property bool showContentBlockerRow: !siteControls.downloadsPrivate && !siteControls.isInternalPage && siteControls.isWebUrl
        && siteControls.privacyHost.length > 0
    readonly property bool contentBlockerGlobalOn: RavelConfig.privacyBlockAdsAndTrackers || RavelConfig.privacyHideCookiePopups
    readonly property bool contentBlockerSiteAllowed: siteControls.privacyHost.length > 0
        && RavelConfig.privacyAllowedSites.indexOf(siteControls.privacyHost) >= 0
    readonly property bool contentBlockerOnHere: siteControls.contentBlockerGlobalOn && !siteControls.contentBlockerSiteAllowed
    readonly property int blockedSiteCount: (siteControls.tabManager && siteControls.tabManager.activeWebView)
        ? Number(siteControls.tabManager.activeWebView.blockedSiteCount || 0)
        : 0
    readonly property bool blockedSitesCapped: Boolean(siteControls.tabManager && siteControls.tabManager.activeWebView
        && siteControls.tabManager.activeWebView.blockedSitesCapped)

    function toggleSiteContentBlocker(): void {
        if (siteControls.downloadsPrivate)
            return
        if (siteControls.privacyHost.length === 0)
            return
        if (!siteControls.contentBlockerGlobalOn) {
            siteControls._suppressFocusReturnOnClose = true
            siteControls.close()
            siteControls.settingsRequested("privacy")
            return
        }
        const wasBlockingOn = siteControls.contentBlockerOnHere
        if (RavelConfig.setPrivacySiteAllowed(siteControls.privacyHost, wasBlockingOn)) {
            if (siteControls.tabManager)
                siteControls.tabManager.reload()
        }
    }

    readonly property bool showFallbackRow: !siteControls.downloadsPrivate && !siteControls.isInternalPage && String(siteControls.site.fallbackHost || "").length > 0
    readonly property bool showReadsRow: !siteControls.downloadsPrivate && !siteControls.isInternalPage && RavelConfig.automationEnabled && Boolean(siteControls.site.boost && siteControls.site.boost.eligible)
    // RAV-57 M6: this site's "Automatic Downloads" permission (Ask / Allow / Block).
    readonly property string downloadsSiteKey: DownloadGuard.siteKeyForUrl(String(siteControls.site.url || ""))
    readonly property bool activeTabPrivate: Boolean(tabManager && ((tabManager.activeWebView
        && tabManager.activeWebView.privateSession) || tabManager.isTabInSandboxedSpace(tabManager.activeTabId)))
    readonly property bool activeSpaceSandboxed: Boolean(tabManager && tabManager.isWorkspaceSandboxed(tabManager.activeWorkspaceId))
    readonly property bool downloadsPrivate: activeTabPrivate || activeSpaceSandboxed
        || Boolean(tabManager && tabManager.isWorkspaceSandboxed(downloadsSpaceId))
    readonly property string downloadsSpaceId: (siteControls.tabManager && siteControls.tabManager.activeWebView
        && String(siteControls.tabManager.activeWebView.workspaceId || "").length > 0)
        ? String(siteControls.tabManager.activeWebView.workspaceId)
        : (siteControls.tabManager ? String(siteControls.tabManager.activeWorkspaceId || "") : "")
    readonly property string downloadsPermission: siteControls.downloadsPermissionFor(
        siteControls.downloadsSiteKey, siteControls.downloadsPrivate, DownloadGuard.permissionsRevision)
    readonly property bool showDownloadsRow: !siteControls.isInternalPage && siteControls.isWebUrl
        && siteControls.downloadsSiteKey.length > 0

    function downloadsPermissionFor(siteKey, isPrivate, revision): string {
        if (String(siteKey || "").length === 0 || revision < 0)
            return "ask"
        return String(DownloadGuard.sitePermission(siteKey, isPrivate))
    }

    function _toggleDownloadsMenu(fromKeyboard): void {
        const current = siteControls.downloadsPermission
        downloadsFlyout.menuItems = [
            { id: "ask", label: qsTr("Ask First"), checkGroup: "automatic-downloads", checked: current === "ask" },
            { id: "allow", label: qsTr("Allow"), checkGroup: "automatic-downloads", checked: current === "allow" },
            { id: "block", label: qsTr("Block"), checkGroup: "automatic-downloads", checked: current === "block" }
        ]
        downloadsFlyout.toggleAt(downloadsRow, downloadsRow.width - 4, 0, downloadsRow, Boolean(fromKeyboard))
    }

    function openDownloadsMenu(): void {
        siteControls._toggleDownloadsMenu(false)
    }

    readonly property string peekSiteKey: RavelConfig.peekSiteKeyForUrl(String(siteControls.site.url || ""))
    readonly property string peekSiteOverride: {
        // Touch the Q_PROPERTY so QML re-evaluates immediately on configChanged.
        void(RavelConfig.peekSiteOverrides)
        return siteControls.peekSiteKey.length > 0
            ? RavelConfig.peekSiteOverrideForUrl(String(siteControls.site.url || ""))
            : ""
    }
    readonly property bool showPeekLinksRow: !siteControls.downloadsPrivate && !siteControls.isInternalPage && siteControls.isWebUrl
        && siteControls.peekSiteKey.length > 0 && RavelConfig.peekEnabled

    function _togglePeekLinksMenu(fromKeyboard): void {
        const current = siteControls.peekSiteOverride.length > 0 ? siteControls.peekSiteOverride : "default"
        peekLinksFlyout.menuItems = [
            { id: "default", label: qsTr("Default"), checkGroup: "peek-links", checked: current === "default" },
            { id: "peek", label: qsTr("Mini Ravel"), checkGroup: "peek-links", checked: current === "peek" },
            { id: "normal", label: qsTr("Open normally"), checkGroup: "peek-links", checked: current === "normal" }
        ]
        peekLinksFlyout.toggleAt(peekLinksRow, peekLinksRow.width - 4, 0, peekLinksRow, Boolean(fromKeyboard))
    }

    function openPeekLinksMenu(): void {
        siteControls._togglePeekLinksMenu(false)
    }

    function _toggleSendToMenu(fromKeyboard): void {
        const list = siteControls.site.sendTo || []
        var items = []
        for (var i = 0; i < list.length; ++i) {
            items.push({
                id: String(list[i].id || ""),
                label: String(list[i].label || "")
            })
        }
        sendToFlyout.menuItems = items
        sendToFlyout.toggleBelow(sendToToolTile, 4, sendToToolTile, Boolean(fromKeyboard))
    }

    function _toggleMoreMenu(fromKeyboard): void {
        var items = [
            { id: "settings", label: qsTr("Settings\u2026"), shortcut: "Ctrl+," }
        ]
        if (RavelConfig.boostsEnabled)
            items.push({ id: "open-boosts", label: qsTr("Open Boosts Folder") })
        if (RavelConfig.actionsEnabled)
            items.push({ id: "open-actions", label: qsTr("Open Send-To Actions Folder") })
        if (siteControls.showDownloadsRow)
            items.push({ id: "reset-permissions", label: qsTr("Reset Site Permissions") })
        moreFlyout.menuItems = items
        moreFlyout.toggleBelow(moreBtn, 4, moreBtn, Boolean(fromKeyboard))
    }

    readonly property bool showThisSiteSection: siteControls.showContentBlockerRow || siteControls.showBoostRow || siteControls.showFallbackRow || siteControls.showReadsRow
        || siteControls.showDownloadsRow || siteControls.showPeekLinksRow

    readonly property string fallbackPatternRaw: String(siteControls.site.fallbackPattern || "")
    readonly property string fallbackDisplayPattern: siteControls.fallbackPatternRaw.indexOf("*.") === 0
        ? siteControls.fallbackPatternRaw.slice(2)
        : siteControls.fallbackPatternRaw
    readonly property bool fallbackIsWiderRule: Boolean(siteControls.site.fallbackOn)
        && siteControls.fallbackPatternRaw.length > 0
        && siteControls.fallbackPatternRaw.toLowerCase() !== String(siteControls.site.fallbackHost || "").toLowerCase()

    readonly property string readsTrust: String(siteControls.site.readsTrust || "off")
    readonly property string readsPattern: String(siteControls.site.readsPattern || "")
    readonly property string readsHost: String(siteControls.site.boost ? siteControls.site.boost.host : "")
    readonly property bool readsAllowed: siteControls.readsPattern.length > 0
    readonly property bool readsIsWiderRule: siteControls.readsAllowed
        && siteControls.readsPattern.toLowerCase() !== siteControls.readsHost.toLowerCase()

    readonly property int footerBlockH: 1 + 8 + 28
    readonly property int desiredHeight: Math.round(Theme.popoutPad + bodyCol.implicitHeight + 10 + footerBlockH + Theme.popoutPad)

    signal autofillRequested()
    signal sendToRequested(string actionId)
    signal settingsRequested(string section)
    signal focusUrlBarRequested()
    signal focusWebViewRequested()
    signal boostCreatedToastRequested(string domain)

    useGlassTransitions: false
    wantsFocus: true
    padding: 0
    margins: 0
    z: zPopout

    width: Theme.siteControlsW
    height: Math.min(siteControls.desiredHeight, Math.max(120, Math.round(siteControls._maxHeight)))
    transformOrigin: siteControls.side === "right" ? Item.TopRight : Item.TopLeft

    Behavior on height {
        enabled: siteControls._isOpenTransitionDone && !Motion.reducedMotion
        NumberAnimation {
            duration: Motion.base
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    function pageCtx(url: string): var {
        const title = (siteControls.tabManager && siteControls.tabManager.activeTitle !== undefined)
            ? String(siteControls.tabManager.activeTitle || "")
            : ""
        const tid = (siteControls.tabManager && siteControls.tabManager.activeTabId !== undefined)
            ? Number(siteControls.tabManager.activeTabId)
            : -1
        return {
            isPrivate: siteControls.downloadsPrivate,
            pageUrl: url,
            pageTitle: title,
            scopes: ["page"],
            tabId: tid,
            x: -1,
            y: -1,
            hasSelection: false,
            isEditable: false
        }
    }

    function refresh(): void {
        if (!siteControls.tabManager)
            return
        const url = String(siteControls.tabManager.activeUrl || "")
        const parts = RavelConfig.urlDisplayParts(url)
        const boost = BoostsManager.boostStateForUrl(url)
        const spaceId = siteControls.tabManager.activeWorkspaceId !== undefined
            ? String(siteControls.tabManager.activeWorkspaceId || "")
            : ""
        const spaceName = siteControls.tabManager.activeWorkspaceName !== undefined
            ? String(siteControls.tabManager.activeWorkspaceName || "")
            : ""
        const tid = siteControls.tabManager.activeTabId !== undefined
            ? Number(siteControls.tabManager.activeTabId)
            : -1
        const isSplit = siteControls.tabManager.activeTabIsSplit !== undefined
            ? Boolean(siteControls.tabManager.activeTabIsSplit)
            : false
        const splitPanes = siteControls.tabManager.activeSplitPanes !== undefined
            ? siteControls.tabManager.activeSplitPanes
            : []
        const isEss = (tid >= 0 && typeof siteControls.tabManager.isTabEssential === "function")
            ? Boolean(siteControls.tabManager.isTabEssential(tid))
            : false
        const isPin = (tid >= 0 && typeof siteControls.tabManager.isTabPinned === "function")
            ? Boolean(siteControls.tabManager.isTabPinned(tid))
            : false
        const internalPg = siteControls.tabManager.activeInternalPage !== undefined
            ? String(siteControls.tabManager.activeInternalPage || "")
            : ""
        const sendToList = (RavelConfig.actionsEnabled && url.length > 0 && String(parts.kind || "") !== "internal")
            ? ContextActionsManager.matchingActions(siteControls.pageCtx(url))
            : []

        siteControls.site = {
            url: url,
            parts: parts,
            boost: boost,
            fallbackHost: FallbackLauncher.hostForUrl(url),
            fallbackBrowser: FallbackLauncher.resolvedBrowserName(),
            fallbackOn: FallbackLauncher.matchesConfiguredDomain(url),
            fallbackPattern: FallbackLauncher.fallbackMatchingDomain(url),
            readsTrust: spaceId.length > 0 ? RavelConfig.spaceAutomationTrust(spaceId, spaceName) : "off",
            readsPattern: spaceId.length > 0 ? RavelConfig.spaceAutomationMatchingDomain(spaceId, url, spaceName) : "",
            spaceId: spaceId,
            spaceName: spaceName,
            autofillEligible: RavelConfig.credentialsEnabled && url.length > 0 && CredentialManager.isOriginEligible(url),
            activeTabIsSplit: isSplit,
            activeSplitCount: splitPanes ? Number(splitPanes.length) : 0,
            activeTabIsEssential: isEss,
            activeTabIsPinned: isPin,
            activeInternalPage: internalPg,
            sendTo: sendToList
        }
        siteControls.zoomLevel = siteControls.tabManager.activeZoomLevel !== undefined
            ? Number(siteControls.tabManager.activeZoomLevel)
            : 1.0
    }

    function resolveOverlayParent(anchor: Item): Item {
        let targetParent = Overlay.overlay
        if (!targetParent) {
            let cur = anchor || siteControls.sidebarItem || siteControls.canvasItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        return targetParent
    }

    function updatePlacement(): void {
        const targetParent = siteControls.parent
        if (!targetParent)
            return
        let canvasRect = { x: 0, y: 0, width: targetParent.width, height: targetParent.height }
        if (siteControls.canvasItem) {
            const cTopLeft = siteControls.canvasItem.mapToItem(targetParent, 0, 0)
            canvasRect = {
                x: cTopLeft.x,
                y: cTopLeft.y,
                width: siteControls.canvasItem.width,
                height: siteControls.canvasItem.height
            }
        }
        let sidebarEdgeX = siteControls.side === "right"
            ? (canvasRect.x + canvasRect.width)
            : canvasRect.x
        if (siteControls.sidebarItem) {
            sidebarEdgeX = siteControls.side === "right"
                ? siteControls.sidebarItem.mapToItem(targetParent, 0, 0).x
                : siteControls.sidebarItem.mapToItem(targetParent, siteControls.sidebarItem.width, 0).x
        }
        const rect = PopoutGeometry.siteControlsRect(
            canvasRect,
            sidebarEdgeX,
            siteControls.side,
            Theme.siteControlsW,
            siteControls.desiredHeight,
            Theme.popoutGap)
        siteControls.x = rect.x
        siteControls.y = rect.y
        siteControls._maxHeight = Math.max(120, canvasRect.height - 2 * Theme.popoutGap)
    }

    function toggle(anchor: Item): void {
        if (siteControls.visible) {
            siteControls.close()
            return
        }
        if ((Date.now() - siteControls.lastCloseTimestamp) < 220)
            return
        siteControls.openNear(anchor, false)
    }

    function openNear(anchor: Item, scrollToThisSite: bool): void {
        if (!siteControls.tabManager)
            return
        const url = String(siteControls.tabManager.activeUrl || "")
        const parts = RavelConfig.urlDisplayParts(url)
        const kind = String(parts.kind || "blank")
        if (!parts.showMore || kind === "blank" || kind === "data" || kind === "unknown")
            return

        siteControls.closeHostedFlyouts(true)
        const targetParent = siteControls.resolveOverlayParent(anchor)
        if (!targetParent)
            return
        siteControls.parent = targetParent

        const refItem = anchor || siteControls.sidebarItem || siteControls.canvasItem
        siteControls.resolveBackdropFrom(refItem)

        siteControls.zoomStepperOpen = false
        siteControls._copied = false
        siteControls._suppressFocusReturnOnClose = false
        siteControls._isOpenTransitionDone = false
        siteControls._scrollToThisSiteOnOpen = Boolean(scrollToThisSite)

        siteControls.refresh()
        siteControls._openWorkspaceId = siteControls.tabManager && siteControls.tabManager.activeWorkspaceId !== undefined
            ? String(siteControls.tabManager.activeWorkspaceId || "")
            : ""
        siteControls.updatePlacement()
        siteControls.open()
        cardContent.forceActiveFocus()
        Qt.callLater(function() {
            if (!siteControls || !siteControls.visible)
                return
            siteControls._isOpenTransitionDone = true
            if (siteControls._scrollToThisSiteOnOpen && bodyFlickable.contentHeight > bodyFlickable.height)
                bodyFlickable.contentY = Math.max(0, bodyFlickable.contentHeight - bodyFlickable.height)
            siteControls._scrollToThisSiteOnOpen = false
        })
    }

    onPopupOpened: cardContent.forceActiveFocus()

    onClosed: {
        siteControls.lastCloseTimestamp = Date.now()
        siteControls.zoomStepperOpen = false
        siteControls._isOpenTransitionDone = false
        siteControls._copied = false
        copyTimer.stop()
        if (!siteControls._suppressFocusReturnOnClose)
            siteControls.focusWebViewRequested()
        siteControls._suppressFocusReturnOnClose = false
    }

    onSideChanged: {
        if (siteControls.visible)
            siteControls.close()
    }

    Timer {
        id: copyTimer
        interval: 1200
        repeat: false
        onTriggered: siteControls._copied = false
    }

    Connections {
        target: siteControls.visible ? siteControls.tabManager : null
        ignoreUnknownSignals: true
        function onActiveTabStateChanged() { siteControls.refresh() }
        function onActiveSplitPanesChanged() { siteControls.refresh() }
        function onActiveWorkspaceChanged() {
            const nextWs = siteControls.tabManager && siteControls.tabManager.activeWorkspaceId !== undefined
                ? String(siteControls.tabManager.activeWorkspaceId || "")
                : ""
            if (nextWs !== siteControls._openWorkspaceId)
                siteControls.close()
            else
                siteControls.refresh()
        }
        function onActiveTabChanged() { siteControls.close() }
    }

    Connections {
        target: siteControls.visible ? RavelConfig : null
        function onConfigChanged() { siteControls.refresh() }
    }

    Connections {
        target: siteControls.visible ? BoostsManager : null
        function onBoostsChanged() { siteControls.refresh() }
    }

    Connections {
        target: siteControls.visible ? ContextActionsManager : null
        function onActionsChanged() { siteControls.refresh() }
    }

    Connections {
        target: siteControls.visible ? siteControls.canvasItem : null
        function onXChanged() { siteControls.updatePlacement() }
        function onYChanged() { siteControls.updatePlacement() }
        function onWidthChanged() { siteControls.updatePlacement() }
        function onHeightChanged() { siteControls.updatePlacement() }
    }

    Connections {
        target: siteControls.visible ? siteControls.sidebarItem : null
        function onXChanged() { siteControls.updatePlacement() }
        function onWidthChanged() { siteControls.updatePlacement() }
    }

    Connections {
        target: (siteControls.visible && siteControls.canvasItem && siteControls.canvasItem.Window)
            ? siteControls.canvasItem.Window.window
            : null
        function onWidthChanged() { siteControls.updatePlacement() }
        function onHeightChanged() { siteControls.updatePlacement() }
    }

    enter: Motion.scale > 0.0 ? enterTransition : null
    exit: Motion.scale > 0.0 ? exitTransition : null

    Transition {
        id: enterTransition
        ParallelAnimation {
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.popoutIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            ScaleAnimator {
                from: 0.96
                to: 1.0
                duration: Motion.popoutIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            XAnimator {
                target: cardContent
                from: siteControls.side === "right" ? 6 : -6
                to: 0
                duration: Motion.popoutIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
    }

    Transition {
        id: exitTransition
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

    contentItem: FocusScope {
        id: cardContent
        objectName: "siteControlsContent"
        anchors.fill: parent
        focus: siteControls.focus

        Keys.onEscapePressed: function(event) {
            if (siteControls.dismissOnEscape())
                event.accepted = true
        }

        // Scrollable body when viewport is tight; footer stays pinned below (§3.1)
        Flickable {
            id: bodyFlickable
            anchors.top: parent.top
            anchors.topMargin: Theme.popoutPad
            anchors.left: parent.left
            anchors.leftMargin: Theme.popoutPad
            anchors.right: parent.right
            anchors.rightMargin: Theme.popoutPad
            anchors.bottom: footerBlock.top
            anchors.bottomMargin: 10
            contentWidth: width
            contentHeight: bodyCol.implicitHeight
            clip: contentHeight > height + 1
            interactive: contentHeight > height + 1
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: bodyCol
                width: bodyFlickable.width
                spacing: 0

                // ---- Top 4 quick-action tiles (§3.3) ----
                Row {
                    id: topTilesRow
                    width: parent.width
                    spacing: siteControls.tileGap

                    PopoutTile {
                        id: copyTile
                        objectName: "siteControlsTile_copy"
                        width: siteControls.tileW
                        height: Theme.popoutTileH
                        enabled: String(siteControls.site.url || "").length > 0
                        tooltipText: qsTr("Copy URL  Ctrl+Shift+C")
                        KeyNavigation.right: zoomTile
                        onClicked: {
                            if (siteControls.tabManager && siteControls.tabManager.copyActiveUrl)
                                siteControls.tabManager.copyActiveUrl()
                            siteControls._copied = true
                            copyTimer.restart()
                        }

                        AnimatedCopyIcon {
                            anchors.centerIn: parent
                            opticalSize: 18
                            copied: siteControls._copied
                            hovered: copyTile.hovered
                            color: copyTile.resolvedGlyphColor
                        }
                    }

                    PopoutTile {
                        id: zoomTile
                        objectName: "siteControlsTile_zoom"
                        width: siteControls.tileW
                        height: Theme.popoutTileH
                        enabled: !siteControls.isInternalPage && siteControls.readerState !== "on"
                        iconName: siteControls.zoomPercent === 100 ? IconSet.zoom : ""
                        valueText: siteControls.zoomPercent === 100 ? "" : (siteControls.zoomPercent + "%")
                        active: siteControls.zoomStepperOpen || siteControls.zoomPercent !== 100
                        tooltipText: siteControls.readerState === "on"
                            ? qsTr("Use A\u2212 / A+ in Reader Mode")
                            : qsTr("Zoom")
                        KeyNavigation.left: copyTile
                        KeyNavigation.right: splitTile
                        onClicked: siteControls.zoomStepperOpen = !siteControls.zoomStepperOpen
                        onWheel: function(steps) {
                            if (!siteControls.tabManager || siteControls.isInternalPage || siteControls.readerState === "on")
                                return
                            if (steps > 0 && siteControls.tabManager.zoomInActive)
                                siteControls.tabManager.zoomInActive("panel")
                            else if (steps < 0 && siteControls.tabManager.zoomOutActive)
                                siteControls.tabManager.zoomOutActive("panel")
                            siteControls.refresh()
                        }
                    }

                    PopoutTile {
                        id: splitTile
                        objectName: "siteControlsTile_split"
                        width: siteControls.tileW
                        height: Theme.popoutTileH
                        iconName: IconSet.split
                        active: Boolean(siteControls.site.activeTabIsSplit)
                        enabled: !Boolean(siteControls.site.activeTabIsEssential)
                            && (Boolean(siteControls.site.activeTabIsSplit) || Number(siteControls.site.activeSplitCount) < 4)
                        tooltipText: Boolean(siteControls.site.activeTabIsSplit)
                            ? qsTr("Exit Split View")
                            : qsTr("Split View  Ctrl+Alt+S")
                        KeyNavigation.left: zoomTile
                        KeyNavigation.right: fallbackTile
                        onClicked: {
                            if (!siteControls.tabManager)
                                return
                            const tid = Number(siteControls.tabManager.activeTabId)
                            if (Boolean(siteControls.site.activeTabIsSplit)) {
                                // The page you are in fills the window (RAV-264).
                                siteControls.tabManager.unsplitTab(tid, true)
                                siteControls.refresh()
                            } else {
                                siteControls._suppressFocusReturnOnClose = true
                                siteControls.tabManager.createSplitWithNewTab(tid)
                                siteControls.close()
                                siteControls.focusUrlBarRequested()
                            }
                        }
                    }

                    PopoutTile {
                        id: fallbackTile
                        objectName: "siteControlsTile_fallback"
                        width: Math.max(siteControls.tileW, topTilesRow.width - 3 * (siteControls.tileW + siteControls.tileGap))
                        height: Theme.popoutTileH
                        iconName: IconSet.fallback
                        enabled: String(siteControls.site.fallbackHost || "").length > 0
                        tooltipText: String(siteControls.site.fallbackBrowser || "").length > 0
                            ? qsTr("Open in %1  Ctrl+Shift+F").arg(String(siteControls.site.fallbackBrowser))
                            : qsTr("Open in Fallback Browser  Ctrl+Shift+F")
                        KeyNavigation.left: splitTile
                        onClicked: {
                            siteControls._suppressFocusReturnOnClose = true
                            FallbackLauncher.openInFallback(String(siteControls.site.url || ""), siteControls.downloadsPrivate)
                            siteControls.close()
                        }
                    }
                }

                // ---- Expandable Zoom stepper row (§3.3) ----
                Item {
                    id: zoomStepperWrap
                    objectName: "siteControlsZoomStepper"
                    width: parent.width
                    height: (siteControls.zoomStepperOpen && !siteControls.isInternalPage && siteControls.readerState !== "on") ? 38 : 0
                    opacity: (siteControls.zoomStepperOpen && !siteControls.isInternalPage && siteControls.readerState !== "on") ? 1.0 : 0.0
                    visible: height > 0.5 || opacity > 0.01
                    clip: true

                    Behavior on height {
                        enabled: !Motion.reducedMotion
                        NumberAnimation {
                            duration: Motion.base
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    Behavior on opacity {
                        enabled: !Motion.reducedMotion
                        OpacityAnimator {
                            duration: Motion.base
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 32
                        radius: Theme.popoutTileRadius
                        color: Theme.popoutTileFill
                        border.width: Theme.borderWidth
                        border.color: Theme.popoutTileStroke

                        IconButton {
                            id: zoomOutBtn
                            objectName: "siteControlsZoomOut"
                            anchors.left: parent.left
                            anchors.leftMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            implicitWidth: 24
                            implicitHeight: 24
                            iconOpticalSize: 15
                            iconName: "minus"
                            enabled: siteControls.zoomPercent > 50
                            activeFocusOnTab: siteControls.zoomStepperOpen
                            onClicked: {
                                if (siteControls.tabManager && siteControls.tabManager.zoomOutActive) {
                                    siteControls.tabManager.zoomOutActive("panel")
                                    siteControls.refresh()
                                }
                            }
                        }

                        Item {
                            id: zoomResetBtn
                            objectName: "siteControlsZoomReset"
                            anchors.centerIn: parent
                            width: zoomResetLabel.implicitWidth + 16
                            height: 24
                            activeFocusOnTab: siteControls.zoomStepperOpen

                            ToolTip.visible: zoomResetMouse.containsMouse
                            ToolTip.delay: 450
                            ToolTip.text: qsTr("Reset to 100%")

                            Keys.onReturnPressed: zoomResetBtn.triggerReset()
                            Keys.onSpacePressed: zoomResetBtn.triggerReset()

                            function triggerReset(): void {
                                if (siteControls.tabManager && siteControls.tabManager.resetZoomActive) {
                                    siteControls.tabManager.resetZoomActive("panel")
                                    siteControls.refresh()
                                }
                            }

                            Rectangle {
                                anchors.fill: parent
                                radius: Theme.radiusButton
                                color: zoomResetMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                            }

                            Text {
                                id: zoomResetLabel
                                anchors.centerIn: parent
                                text: siteControls.zoomPercent + "%"
                                color: Theme.textPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody
                                font.weight: Theme.fontWeightSemiBold
                                font.features: ({ "tnum": 1 })
                                font.hintingPreference: Font.PreferNoHinting
                                textFormat: Text.PlainText
                            }

                            MouseArea {
                                id: zoomResetMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: zoomResetBtn.triggerReset()
                            }
                        }

                        IconButton {
                            id: zoomInBtn
                            objectName: "siteControlsZoomIn"
                            anchors.right: parent.right
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            implicitWidth: 24
                            implicitHeight: 24
                            iconOpticalSize: 15
                            iconName: "plus"
                            enabled: siteControls.zoomPercent < 300
                            activeFocusOnTab: siteControls.zoomStepperOpen
                            onClicked: {
                                if (siteControls.tabManager && siteControls.tabManager.zoomInActive) {
                                    siteControls.tabManager.zoomInActive("panel")
                                    siteControls.refresh()
                                }
                            }
                        }
                    }
                }

                // ---- Reader Mode row (RAV-45 §6.1) ----
                Column {
                    id: readerRowWrap
                    width: parent.width
                    visible: siteControls.showReaderRow
                    topPadding: Theme.popoutSectionGap

                    SiteControlRow {
                        id: readerRow
                        objectName: "siteControlRow_reader"
                        visible: siteControls.showReaderRow
                        iconName: IconSet.reader
                        active: siteControls.readerState === "on"
                        title: qsTr("Reader Mode")
                        subtitle: siteControls.readerState === "on"
                            ? qsTr("On \u00B7 %1 min read").arg(siteControls.readerMinutes)
                            : (siteControls.readerState === "loading"
                                ? qsTr("Preparing\u2026")
                                : (!siteControls.readerAvailable
                                    ? siteControls.readerUnavailableReasonText()
                                    : (siteControls.readerUnavailableHere
                                        ? qsTr("This page doesn't look like an article")
                                        : qsTr("Ctrl+Alt+R"))))
                        clickableRow: siteControls.readerAvailable || siteControls.readerState !== "off"
                        rowEnabled: clickableRow
                        onRowClicked: siteControls.toggleReader()

                        SettingsToggle {
                            id: readerToggle
                            objectName: "siteControlsReaderToggle"
                            currentValue: siteControls.readerState !== "off"
                            enabled: readerRow.rowEnabled
                            opacity: enabled ? 1.0 : 0.45
                            onActivated: siteControls.toggleReader()
                        }
                    }
                }

                // ---- Tools section (§3.4) ----
                Column {
                    id: toolsSection
                    objectName: "siteControlsToolsSection"
                    width: parent.width
                    visible: siteControls.showToolsSection
                    topPadding: Theme.popoutSectionGap
                    spacing: 6

                    Item {
                        width: parent.width
                        height: 18

                        Text {
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Tools")
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                            textFormat: Text.PlainText
                        }

                        Text {
                            id: manageLink
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Manage")
                            color: manageMouse.containsMouse ? Theme.textPrimary : Theme.workspaceAccent
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                            textFormat: Text.PlainText

                            MouseArea {
                                id: manageMouse
                                anchors.fill: parent
                                anchors.margins: -4
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    const onlyAutofill = siteControls.showAutofillTool
                                        && !siteControls.showBoostTool
                                        && !siteControls.showSendToTool
                                    siteControls._suppressFocusReturnOnClose = true
                                    siteControls.close()
                                    siteControls.settingsRequested(onlyAutofill ? "passwords" : "")
                                }
                            }
                        }
                    }

                    Row {
                        width: parent.width
                        spacing: siteControls.tileGap

                        PopoutTile {
                            id: autofillToolTile
                            objectName: "siteControlsTool_autofill"
                            visible: siteControls.showAutofillTool
                            width: siteControls.tileW
                            height: Theme.popoutTileH
                            iconName: IconSet.passwords
                            enabled: Boolean(siteControls.site.autofillEligible)
                            tooltipText: Boolean(siteControls.site.autofillEligible)
                                ? qsTr("Fill Password  Ctrl+Shift+\\")
                                : qsTr("Autofill works on HTTPS pages")
                            onClicked: {
                                siteControls._suppressFocusReturnOnClose = true
                                siteControls.close()
                                Qt.callLater(function() { siteControls.autofillRequested() })
                            }
                        }

                        PopoutTile {
                            id: boostToolTile
                            objectName: "siteControlsTool_boost"
                            visible: siteControls.showBoostTool
                            width: siteControls.tileW
                            height: Theme.popoutTileH
                            iconName: IconSet.boost
                            active: Boolean(siteControls.site.boost && siteControls.site.boost.exists && siteControls.site.boost.enabled)
                            tooltipText: Boolean(siteControls.site.boost && siteControls.site.boost.exists)
                                ? qsTr("Edit Boost (%1)").arg(String(siteControls.site.boost.fileLabel))
                                : qsTr("Create Boost for %1").arg(String(siteControls.site.boost ? siteControls.site.boost.host : ""))
                            onClicked: {
                                const b = siteControls.site.boost
                                if (!b)
                                    return
                                if (!b.exists)
                                    siteControls.createStarterBoost()
                                else
                                    BoostsManager.openBoostFile(String(b.domain || ""))
                            }
                        }

                        PopoutTile {
                            id: sendToToolTile
                            objectName: "siteControlsTool_sendTo"
                            visible: siteControls.showSendToTool
                            width: siteControls.tileW
                            height: Theme.popoutTileH
                            iconName: IconSet.sendTo
                            active: sendToFlyout.isOpen
                            tooltipText: qsTr("Send To\u2026")
                            onClicked: siteControls._toggleSendToMenu(sendToToolTile.activeFocus)
                            Keys.onRightPressed: function(event) {
                                if (!sendToToolTile.enabled)
                                    return
                                siteControls._toggleSendToMenu(true)
                                event.accepted = true
                            }
                        }
                    }
                }

                // ---- This Site section (§3.5) ----
                Column {
                    id: thisSiteSection
                    objectName: "siteControlsThisSiteSection"
                    width: parent.width
                    visible: siteControls.showThisSiteSection
                    topPadding: Theme.popoutSectionGap
                    spacing: 2

                    Text {
                        width: parent.width
                        height: 20
                        verticalAlignment: Text.AlignVCenter
                        text: qsTr("This Site")
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                        textFormat: Text.PlainText
                    }

                    // 0. Block ads on this site row (RAV-71)
                    SiteControlRow {
                        id: contentBlockerRow
                        objectName: "siteControlRow_contentBlocker"
                        visible: siteControls.showContentBlockerRow
                        iconName: IconSet.privacy
                        active: siteControls.contentBlockerOnHere
                        title: qsTr("Block ads on this site")
                        infoTip: qsTr("Blocks ads, trackers, and cookie pop-ups on this site. Turning it off reloads the page and saves it to Allowed sites.")
                        infoTipObjectName: "siteControlsContentBlockerInfoButton"
                        subtitle: {
                            if (!siteControls.contentBlockerGlobalOn)
                                return qsTr("Turned off in Settings")
                            if (siteControls.contentBlockerSiteAllowed)
                                return qsTr("Off for %1").arg(siteControls.privacyHost)
                            if (siteControls.blockedSiteCount > 0) {
                                if (siteControls.blockedSitesCapped)
                                    return qsTr("Blocked from %1+ sites").arg(siteControls.blockedSiteCount)
                                return siteControls.blockedSiteCount === 1
                                    ? qsTr("Blocked from 1 site")
                                    : qsTr("Blocked from %1 sites").arg(siteControls.blockedSiteCount)
                            }
                            return qsTr("On for %1").arg(siteControls.privacyHost)
                        }
                        clickableRow: true
                        onRowClicked: siteControls.toggleSiteContentBlocker()

                        SettingsToggle {
                            id: contentBlockerToggle
                            objectName: "siteControlsContentBlockerToggle"
                            currentValue: siteControls.contentBlockerOnHere
                            enabled: siteControls.contentBlockerGlobalOn
                            opacity: enabled ? 1.0 : 0.45
                            onActivated: function() {
                                siteControls.toggleSiteContentBlocker()
                            }
                        }
                    }

                    // 1. Boost row
                    SiteControlRow {
                        id: boostRow
                        objectName: "siteControlRow_boost"
                        visible: siteControls.showBoostRow
                        iconName: IconSet.boost
                        active: Boolean(siteControls.site.boost && siteControls.site.boost.exists && siteControls.site.boost.enabled)
                        title: qsTr("Boost")
                        subtitle: {
                            const b = siteControls.site.boost
                            if (!b || !b.exists)
                                return qsTr("No boost for this site")
                            return (b.enabled ? qsTr("On") : qsTr("Off")) + " \u00B7 " + String(b.fileLabel || "")
                        }
                        clickableRow: Boolean(siteControls.site.boost && siteControls.site.boost.exists)
                        onRowClicked: {
                            const b = siteControls.site.boost
                            if (!siteControls.downloadsPrivate && b && b.exists)
                                BoostsManager.setDomainEnabled(String(b.domain || ""), !Boolean(b.enabled))
                        }

                        SettingsToggle {
                            id: boostToggle
                            objectName: "siteControlsBoostToggle"
                            visible: Boolean(siteControls.site.boost && siteControls.site.boost.exists)
                            currentValue: Boolean(siteControls.site.boost && siteControls.site.boost.enabled)
                            onActivated: function(v) {
                                const b = siteControls.site.boost
                                if (!siteControls.downloadsPrivate && b && b.exists)
                                    BoostsManager.setDomainEnabled(String(b.domain || ""), Boolean(v))
                            }
                        }

                        Rectangle {
                            id: boostCreateBtn
                            objectName: "siteControlsBoostCreateButton"
                            visible: !Boolean(siteControls.site.boost && siteControls.site.boost.exists)
                            width: boostCreateText.implicitWidth + 16
                            height: 24
                            radius: Theme.radiusButton
                            color: boostCreateMouse.containsMouse
                                ? Theme.withA(Theme.workspaceAccent, 0.20)
                                : Theme.withA(Theme.workspaceAccent, 0.12)
                            activeFocusOnTab: visible

                            Keys.onReturnPressed: boostCreateBtn.createNow()
                            Keys.onSpacePressed: boostCreateBtn.createNow()

                            function createNow(): void {
                                siteControls.createStarterBoost()
                            }

                            Text {
                                id: boostCreateText
                                anchors.centerIn: parent
                                text: qsTr("Create")
                                color: Theme.workspaceAccent
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                                textFormat: Text.PlainText
                            }

                            MouseArea {
                                id: boostCreateMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: boostCreateBtn.createNow()
                            }
                        }
                    }

                    // 2. Always Open in Fallback row
                    SiteControlRow {
                        id: fallbackRow
                        objectName: "siteControlRow_fallback"
                        visible: siteControls.showFallbackRow
                        iconName: IconSet.fallback
                        active: Boolean(siteControls.site.fallbackOn)
                        title: qsTr("Always Open in Fallback")
                        subtitle: {
                            if (siteControls.fallbackIsWiderRule)
                                return qsTr("On via %1").arg(siteControls.fallbackDisplayPattern)
                            if (Boolean(siteControls.site.fallbackOn)) {
                                const b = String(siteControls.site.fallbackBrowser || "")
                                return b.length > 0 ? qsTr("On \u00B7 %1").arg(b) : qsTr("On")
                            }
                            return qsTr("Off")
                        }
                        clickableRow: !siteControls.fallbackIsWiderRule
                        rowEnabled: !siteControls.fallbackIsWiderRule
                        tooltipText: siteControls.fallbackIsWiderRule
                            ? qsTr("Set by a wider rule in Settings \u2192 Fallback")
                            : ""
                        onRowClicked: {
                            if (!siteControls.downloadsPrivate && !siteControls.fallbackIsWiderRule)
                                FallbackLauncher.toggleDomainFallback(String(siteControls.site.url || ""))
                        }

                        SettingsToggle {
                            id: fallbackToggle
                            objectName: "siteControlsFallbackToggle"
                            currentValue: Boolean(siteControls.site.fallbackOn)
                            enabled: !siteControls.fallbackIsWiderRule
                            opacity: enabled ? 1.0 : 0.45
                            onActivated: function() {
                                if (!siteControls.downloadsPrivate && !siteControls.fallbackIsWiderRule)
                                    FallbackLauncher.toggleDomainFallback(String(siteControls.site.url || ""))
                            }
                        }
                    }

                    // 3. Background Reads row (only when automation.enabled == true)
                    SiteControlRow {
                        id: readsRow
                        objectName: "siteControlRow_backgroundReads"
                        visible: siteControls.showReadsRow
                        iconName: IconSet.backgroundReads
                        active: siteControls.readsTrust !== "off" && siteControls.readsAllowed
                        title: qsTr("Background Reads")
                        subtitle: {
                            if (siteControls.readsTrust === "off")
                                return qsTr("Space access is Off")
                            const sp = String(siteControls.site.spaceName || qsTr("Space"))
                            if (siteControls.readsIsWiderRule)
                                return DisplayText.format(qsTr("Allowed via %1 in %2"), siteControls.readsPattern, sp)
                            if (siteControls.readsAllowed)
                                return qsTr("Allowed in %1").arg(sp)
                            return qsTr("Blocked in %1").arg(sp)
                        }
                        clickableRow: siteControls.readsTrust === "off" || !siteControls.readsIsWiderRule
                        rowEnabled: siteControls.readsTrust === "off" || !siteControls.readsIsWiderRule
                        tooltipText: siteControls.readsIsWiderRule
                            ? qsTr("Set by a wider rule in Settings \u2192 Automation")
                            : ""
                        onRowClicked: {
                            if (siteControls.readsTrust === "off") {
                                siteControls.openAutomationSettings()
                                return
                            }
                            siteControls.setBackgroundReadsAllowed(!siteControls.readsAllowed)
                        }

                        IconButton {
                            id: readsSettingsChevron
                            objectName: "siteControlsReadsSettingsButton"
                            visible: siteControls.readsTrust === "off"
                            implicitWidth: 24
                            implicitHeight: 24
                            iconOpticalSize: 15
                            iconName: "chevron-right"
                            activeGlyphColor: Theme.iconSecondary
                            hoverGlyphColor: Theme.iconPrimary
                            onClicked: siteControls.openAutomationSettings()
                        }

                        SettingsToggle {
                            id: readsToggle
                            objectName: "siteControlsReadsToggle"
                            visible: siteControls.readsTrust !== "off"
                            currentValue: siteControls.readsAllowed
                            enabled: !siteControls.readsIsWiderRule
                            opacity: enabled ? 1.0 : 0.45
                            onActivated: function(v) {
                                siteControls.setBackgroundReadsAllowed(Boolean(v))
                            }
                        }
                    }

                    // 4. Automatic Downloads row (RAV-57 M6): may the site save several files at once?
                    SiteControlRow {
                        id: downloadsRow
                        objectName: "siteControlRow_automaticDownloads"
                        visible: siteControls.showDownloadsRow
                        iconName: IconSet.download
                        active: siteControls.downloadsPermission === "allow"
                        title: qsTr("Automatic Downloads")
                        subtitle: {
                            if (siteControls.downloadsPermission === "allow")
                                return qsTr("Allowed")
                            if (siteControls.downloadsPermission === "block")
                                return qsTr("Blocked")
                            return qsTr("Ask first")
                        }
                        clickableRow: true
                        hasSubmenu: true
                        onRowClicked: siteControls._toggleDownloadsMenu(false)
                        onSubmenuKeyboardRequested: siteControls._toggleDownloadsMenu(true)

                        IconButton {
                            id: downloadsMenuChevron
                            objectName: "siteControlsDownloadsMenuButton"
                            implicitWidth: 24
                            implicitHeight: 24
                            iconOpticalSize: 15
                            iconName: "chevron-right"
                            active: downloadsFlyout.isOpen
                            activeGlyphColor: Theme.iconSecondary
                            hoverGlyphColor: Theme.iconPrimary
                            tooltipText: qsTr("Ask first, Allow or Block")
                            onClicked: siteControls._toggleDownloadsMenu(false)
                        }
                    }

                    // 5. Links to other sites row (RAV-113): per-site Mini Ravel override.
                    SiteControlRow {
                        id: peekLinksRow
                        objectName: "siteControlPeekLinksRow"
                        visible: siteControls.showPeekLinksRow
                        iconName: IconSet.miniRavel
                        active: siteControls.peekSiteOverride === "peek"
                        title: qsTr("Links to other sites")
                        subtitle: {
                            if (siteControls.peekSiteOverride === "peek")
                                return qsTr("Mini Ravel")
                            if (siteControls.peekSiteOverride === "normal")
                                return qsTr("Open normally")
                            const isPinOrEss = Boolean(siteControls.site.activeTabIsEssential || siteControls.site.activeTabIsPinned)
                            const eff = isPinOrEss ? RavelConfig.peekPinnedLinks : RavelConfig.peekTabLinks
                            return eff === "peek"
                                ? qsTr("Default \u00B7 Mini Ravel")
                                : qsTr("Default \u00B7 Open normally")
                        }
                        clickableRow: true
                        hasSubmenu: true
                        onRowClicked: siteControls._togglePeekLinksMenu(false)
                        onSubmenuKeyboardRequested: siteControls._togglePeekLinksMenu(true)

                        IconButton {
                            id: peekLinksMenuChevron
                            objectName: "siteControlsPeekLinksMenuButton"
                            implicitWidth: 24
                            implicitHeight: 24
                            iconOpticalSize: 15
                            iconName: "chevron-right"
                            active: peekLinksFlyout.isOpen
                            activeGlyphColor: Theme.iconSecondary
                            hoverGlyphColor: Theme.iconPrimary
                            tooltipText: qsTr("Default, Mini Ravel or Open normally")
                            onClicked: siteControls._togglePeekLinksMenu(false)
                        }
                    }
                }
            }
        }

        // ---- Pinned Footer (§3.6) ----
        Item {
            id: footerBlock
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: Theme.popoutPad
            anchors.rightMargin: Theme.popoutPad
            anchors.bottomMargin: Theme.popoutPad
            height: siteControls.footerBlockH

            Rectangle {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                height: 1
                color: Theme.popoutDivider
            }

            Item {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 28

                // Status pill
                Rectangle {
                    id: statusPill
                    objectName: "siteControlsStatusPill"
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    height: 24
                    width: statusRow.implicitWidth + 16
                    radius: Theme.radiusButton
                    color: Theme.inkA(0.06)

                    Row {
                        id: statusRow
                        anchors.centerIn: parent
                        spacing: 5

                        WonderIcon {
                            objectName: "siteControlsStatusIcon"
                            anchors.verticalCenter: parent.verticalCenter
                            opticalSize: 14
                            name: {
                                if (siteControls.urlKind === "file")
                                    return "globe"
                                if (siteControls.urlKind === "internal")
                                    return "shield-check"
                                if (siteControls.isVerifiedSecure)
                                    return "lock"
                                return "warning"
                            }
                            color: siteControls.isNotSecureStatus
                                ? Theme.settingsWarningTone
                                : Theme.textSecondary
                        }

                        Text {
                            id: statusText
                            objectName: "siteControlsStatusText"
                            anchors.verticalCenter: parent.verticalCenter
                            text: {
                                if (siteControls.urlKind === "file")
                                    return qsTr("Local File")
                                if (siteControls.urlKind === "internal")
                                    return qsTr("Ravel Page")
                                if (siteControls.isVerifiedSecure)
                                    return qsTr("Secure")
                                return qsTr("Not Secure")
                            }
                            color: siteControls.isNotSecureStatus
                                ? Theme.settingsWarningTone
                                : Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                            textFormat: Text.PlainText
                        }
                    }
                }

                // More ("...") flyout button
                IconButton {
                    id: moreBtn
                    objectName: "siteControlsMoreButton"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    implicitWidth: 28
                    implicitHeight: 28
                    buttonRadius: 14
                    iconOpticalSize: 16
                    iconName: "more"
                    active: moreFlyout.isOpen
                    activeGlyphColor: Theme.iconSecondary
                    hoverGlyphColor: Theme.iconPrimary
                    activeFocusOnTab: true
                    tooltipText: qsTr("More options")
                    onClicked: siteControls._toggleMoreMenu(false)
                    function activateMoreFromKeyboard(event) {
                        siteControls._toggleMoreMenu(true)
                        event.accepted = true
                    }
                    Keys.onReturnPressed: function(event) { activateMoreFromKeyboard(event) }
                    Keys.onEnterPressed: function(event) { activateMoreFromKeyboard(event) }
                    Keys.onSpacePressed: function(event) { activateMoreFromKeyboard(event) }
                    Keys.onRightPressed: function(event) { activateMoreFromKeyboard(event) }
                }
            }
        }
    }

    // Send-To flyout anchored to the Send To tile (§3.4)
    PopoverCard {
        id: sendToFlyout
        objectName: "siteControlsSendToFlyout"
        hostPopup: siteControls
        z: 120
        onMenuItemTriggered: function(actionId) {
            if (sendToFlyout.isOpen)
                sendToFlyout.closeInternally()
            siteControls._suppressFocusReturnOnClose = true
            siteControls.close()
            siteControls.sendToRequested(actionId)
        }
    }

    // Footer "..." flyout (§3.6)
    PopoverCard {
        id: moreFlyout
        objectName: "siteControlsMoreFlyout"
        hostPopup: siteControls
        z: 120
        onMenuItemTriggered: function(actionId) {
            if (moreFlyout.isOpen)
                moreFlyout.closeInternally()
            if (actionId === "settings") {
                siteControls._suppressFocusReturnOnClose = true
                siteControls.close()
                siteControls.settingsRequested("")
            } else if (actionId === "open-boosts") {
                BoostsManager.openBoostsFolder()
                siteControls.close()
            } else if (actionId === "open-actions") {
                ContextActionsManager.openActionsFolder()
                siteControls.close()
            } else if (actionId === "reset-permissions") {
                DownloadGuard.resetSitePermissions(siteControls.downloadsSiteKey, siteControls.downloadsPrivate)
                ExternalProtocolHandler.resetSitePermissions(String(siteControls.site.url || ""), siteControls.downloadsPrivate, siteControls.downloadsSpaceId)
            }
        }
    }

    // "Automatic Downloads" choices (RAV-57 M6)
    PopoverCard {
        id: downloadsFlyout
        objectName: "siteControlsDownloadsFlyout"
        hostPopup: siteControls
        z: 120
        onMenuItemTriggered: function(actionId) {
            if (downloadsFlyout.isOpen)
                downloadsFlyout.closeInternally()
            DownloadGuard.setSitePermission(siteControls.downloadsSiteKey, actionId, siteControls.downloadsPrivate)
        }
    }

    // "Links to other sites" choices (RAV-113)
    PopoverCard {
        id: peekLinksFlyout
        objectName: "siteControlPeekLinksFlyout"
        hostPopup: siteControls
        z: 120
        onMenuItemTriggered: function(actionId) {
            if (peekLinksFlyout.isOpen)
                peekLinksFlyout.closeInternally()
            if (siteControls.downloadsPrivate)
                return
            RavelConfig.setPeekSiteOverrideForUrl(String(siteControls.site.url || ""), String(actionId || "default"))
        }
    }
}
