import QtQuick
import QtQuick.Window
import QtQuick.Layouts
import Ravel.Shell

// Little Arc floating Wayland Peek window (RAV-31).
// Frameless frosted-glass quick-preview window with compact 40 px top chrome bar,
// Back/Forward/Reload, editable URL/host pill, Copy URL with checkmark feedback,
// 1-key Promote to Active/Chosen Space (Ctrl+O), Esc blur-then-dismiss, persistent
// size via PeekGeometryStore, and strict EGL/WebContent teardown on hide/close.
Window {
    id: peekWin
    objectName: "peekWindow"

    property var tabManager: null
    property var geometryStore: null
    property var mainWindow: null
    property bool mainWindowClosing: false
    property bool standaloneMode: false
    property bool supportsPrivateSession: true
    property string sourceWorkspaceId: ""
    property bool peekPrivateSession: false
    property bool peekFromEssential: false

    property bool peekActive: false
    property string internalPage: "" // "" | "settings"
    property string internalSection: ""
    property string targetUrl: ""
    property string _launchInitialUrl: ""
    property bool focusUrlOnOpen: false
    property bool copiedFeedback: false
    property bool spacePickerOpen: false
    property bool _spacePickerClosedOnTogglePress: false
    property bool _geometryInitialized: false
    readonly property Item popoverBackdropSource: peekFrame
    property int _compactToggleRestoreWidth: 960
    property int closeTimeoutMs: 3000
    property bool _comingHere: false
    property bool _besideMain: true // see showHere()
    property bool _heightHeld: false
    property string _pendingCloseAction: ""
    property string _pendingPromoteWorkspaceId: ""
    property string _pendingSettingsUrl: ""
    property bool _pendingSettingsFocusUrl: false
    property bool _pendingClosePromptShowing: false

    // RAV-192: a tab whose live page is showing here. The tab keeps its place in the sidebar's model;
    // this window only borrows its view, so it must never unload or close that page itself.
    readonly property int hostedTabId: linkTabId >= 0 ? (_linkTabLeft ? -1 : linkTabId)
        : (tabManager ? Number(tabManager.miniRavelTabId) : -1)
    // RAV-305: MiniRavels.qml, and the link's tab a window it made is for. The first Mini Ravel has none.
    property var miniRavels: null
    property int linkTabId: -1
    property bool _linkTabLeft: false
    property bool _tabLeaving: false
    property bool _ownPageIsTab: false // the first Mini Ravel's own page became the hosted tab
    // Which row of the list this window is, or -1 for the start page and Settings.
    readonly property int miniRavelId: hostingTab ? hostedTabId
        : (peekActive && !_showsTab && internalPage === "" && _launchInitialUrl.length > 0 ? 0 : -1)
    readonly property bool hostingTab: hostedTabId >= 0
    readonly property Item tabPageHost: peekPageHost
    property Item _hostedTabView: null
    // Stays set until this window shows something else or closes, so its own page and start page never
    // load in the moment between a tab's page leaving and the window going away.
    property bool _showsTab: false
    property int _pendingHostTabId: -1
    property bool _keepOpenWhenTabLeaves: false // something else is about to show here
    property bool _openingInSpace: false
    // Easing in and out around a move. `_leavingPage` keeps the header as it was while easing out.
    property bool exiting: false
    property bool _waitingForPageFrame: false
    property bool _pageFrozen: false
    property var _leavingPage: null
    property real cardOpacity: 1.0
    property real cardScale: 1.0
    readonly property bool pageInputBlocked: Boolean(peekSelectPopup.visible || peekBeforeUnloadBar.visible
        || (peekWin.activeWebView && (peekWin.activeWebView.crashed || peekWin.activeWebView.unresponsive)))
    readonly property bool pageCovered: Boolean(peekWin.spacePickerOpen || spacePickerPopover.visible
        || miniRavelNumber.list.visible
        || peekWebContextMenu.visible || peekWin.downloadPromptVisible || peekWin.downloadNoticeVisible
        || peekWin.pageInputBlocked)

    readonly property bool isSettingsMode: internalPage === "settings"
    // RAV-92: true only when Peek actually owns QGuiApplication::focusWindow() (not merely
    // Window.active via transientParent), preventing Qt Quick Controls WindowShortcut ambiguity.
    readonly property bool isFocusWindow: peekWin.visible && !peekWin.exiting
        && (!peekWin.tabManager || peekWin.tabManager.focusWindow === null || peekWin.tabManager.focusWindow === peekWin)
    readonly property var activeWebView: hostingTab ? _hostedTabView : webViewLoader.item
    // RAV-57 M6: the Peek page's "wants to download multiple files" prompt.
    readonly property var downloadPrompt: peekWin.downloadPromptFor(peekWin.activeWebView, DownloadGuard.revision)
    readonly property bool downloadPromptVisible: Number(peekWin.downloadPrompt.count) > 0
    // Held files the user allowed that couldn't be saved (blob:, data: and POST files, failed requests).
    readonly property bool downloadNoticeVisible: !peekWin.downloadPromptVisible && Number(peekWin.downloadPrompt.notice) > 0

    function downloadPromptFor(view, revision): var {
        if (!view || revision < 0)
            return { count: 0, site: "", more: false, notice: 0, noticeFiles: [] }
        return {
            count: DownloadGuard.promptCount(view),
            site: DownloadGuard.promptSite(view),
            more: DownloadGuard.promptMore(view),
            notice: DownloadGuard.noticeCount(view),
            noticeFiles: DownloadGuard.noticeFiles(view)
        }
    }

    // "<site>" in bold, then "wants to download multiple files · 12 files".
    function downloadPromptSubject(site): string {
        return String(site || "").length > 0 ? String(site) : qsTr("This page")
    }

    function downloadPromptMessage(count, more): string {
        const files = more ? qsTr("%1+ files").arg(Number(count))
            : (Number(count) === 1 ? qsTr("1 file") : qsTr("%1 files").arg(Number(count)))
        return qsTr("wants to download multiple files") + " \u00B7 " + files
    }

    // "2 files from this page couldn't be saved (a.zip, b.zip). Start them again from the page."
    // The names are left out when they don't fit.
    function downloadNoticeMessage(count, files): string {
        const names = (files || []).join(", ")
        const list = names.length > 0 && names.length <= 60 ? " (" + names + ")" : ""
        return Number(count) === 1
            ? qsTr("1 file from this page couldn't be saved%1. Start it again from the page.").arg(list)
            : qsTr("%1 files from this page couldn't be saved%2. Start them again from the page.").arg(Number(count)).arg(list)
    }
    readonly property string currentUrl: {
        if (_leavingPage)
            return _leavingPage.url
        if (isSettingsMode)
            return (peekWin.tabManager && peekWin.tabManager.settingsUrlForRoute)
                ? peekWin.tabManager.settingsUrlForRoute(internalSection)
                : (internalSection.length > 0 ? ("ravel://settings/" + internalSection) : "ravel://settings")
        if (activeWebView && activeWebView.url && activeWebView.url.length > 0)
            return activeWebView.url
        return targetUrl
    }
    readonly property string currentTitle: _leavingPage ? _leavingPage.title : isSettingsMode
        ? qsTr("Settings")
        : (activeWebView && activeWebView.title ? activeWebView.title : "")
    readonly property bool isLoading: isSettingsMode ? false : (activeWebView ? Boolean(activeWebView.isLoading) : false)
    readonly property real loadProgress: isSettingsMode ? 0.0 : (activeWebView ? Number(activeWebView.loadProgress) : 0.0)
    readonly property bool canGoBack: _leavingPage ? _leavingPage.canGoBack : isSettingsMode ? false : (activeWebView ? Boolean(activeWebView.canGoBack) : false)
    readonly property bool canGoForward: _leavingPage ? _leavingPage.canGoForward : isSettingsMode ? false : (activeWebView ? Boolean(activeWebView.canGoForward) : false)
    readonly property string hoveredUrl: isSettingsMode ? "" : (activeWebView && activeWebView.hoveredUrl ? activeWebView.hoveredUrl : "")
    readonly property string presentationMode: activeWebView && activeWebView.presentationMode ? activeWebView.presentationMode : "none"
    readonly property bool urlBarFocused: peekUrlInput.activeFocus
    readonly property string hostLabel: isSettingsMode ? qsTr("Settings") : extractDisplayHost(currentUrl)
    readonly property string editableUrl: {
        var s = currentUrl ? currentUrl.trim() : ""
        if (s.length === 0 || s.toLowerCase() === "about:blank")
            return ""
        return s
    }
    readonly property string searchPlaceholder: qsTr("Search with %1 or enter URL").arg(RavelConfig.searchEngineDisplayName)
    readonly property bool isInsecure: !isSettingsMode && currentUrl.toLowerCase().startsWith("http://")
    readonly property string resolvedSpaceId: sourceWorkspaceId.length > 0
        ? sourceWorkspaceId
        : (tabManager ? tabManager.activeWorkspaceId : "default")
    onResolvedSpaceIdChanged: {
        if (!peekWin.hostingTab && peekWin.activeWebView && peekWin.tabManager && peekWin.tabManager.registerPeekWebView)
            peekWin.tabManager.registerPeekWebView(peekWin.activeWebView, peekWin.resolvedSpaceId, peekWin.peekPrivateSession)
    }
    onPeekPrivateSessionChanged: {
        if (!peekWin.hostingTab && peekWin.activeWebView && peekWin.tabManager && peekWin.tabManager.registerPeekWebView)
            peekWin.tabManager.registerPeekWebView(peekWin.activeWebView, peekWin.resolvedSpaceId, peekWin.peekPrivateSession)
    }
    readonly property string activeSpaceName: {
        if (!tabManager)
            return qsTr("Default")
        if (sourceWorkspaceId.length > 0 && tabManager.workspaceNameForId) {
            var name = tabManager.workspaceNameForId(sourceWorkspaceId)
            if (name && name.length > 0)
                return name
        }
        return tabManager.activeWorkspaceName.length > 0 ? tabManager.activeWorkspaceName : qsTr("Default")
    }
    readonly property string activeSpaceId: resolvedSpaceId
    readonly property color activeSpaceAccent: {
        if (!tabManager)
            return Theme.workspaceAccent
        if (sourceWorkspaceId.length > 0 && tabManager.workspaceAccentForId)
            return tabManager.workspaceAccentForId(sourceWorkspaceId)
        return tabManager.activeWorkspaceAccent
    }

    signal promotedToSpace(string workspaceId, string url, int createdTabId)
    signal pageMovedToTab(int tabId)
    signal dismissed()
    signal gone() // the window has closed for good
    signal restartCheckApproved()
    signal restartCheckCancelled()

    title: isSettingsMode
        ? qsTr("Settings \u2014 Mini Ravel")
        : (currentTitle.length > 0 ? (currentTitle + " \u2014 Mini Ravel") : qsTr("Mini Ravel"))
    flags: Qt.Window | Qt.FramelessWindowHint
    transientParent: peekWin.standaloneMode || !peekWin._besideMain ? null : peekWin.mainWindow
    color: "transparent"
    visible: false

    minimumWidth: 480
    minimumHeight: _heightHeld ? height : 360
    maximumWidth: Math.max(minimumWidth, Math.min(1440, (screen && screen.width > 0) ? Math.round(screen.width * 0.75) : 1440))
    maximumHeight: _heightHeld ? height : Math.max(minimumHeight, Math.min(1000, (screen && screen.height > 0) ? Math.round(screen.height * 0.75) : 1000))
    width: 960
    height: 680

    RavelToolTipHost {}

    WorkspacesModel {
        id: peekWorkspacesModel
        objectName: "peekWorkspacesModel"
        tabManager: peekWin.tabManager
    }

    Connections {
        target: peekWorkspacesModel
        function onCountChanged() {
            if (spacePickerPopover.visible)
                spacePickerPopover.menuItems = peekWin.buildSpacePickerItems()
        }
        function onModelReset() {
            if (spacePickerPopover.visible)
                spacePickerPopover.menuItems = peekWin.buildSpacePickerItems()
        }
    }

    onSpacePickerOpenChanged: {
        if (spacePickerOpen) {
            if (!spacePickerPopover._openIntent)
                peekWin.openSpacePicker()
        } else {
            if (spacePickerPopover._openIntent)
                spacePickerPopover.closeFromHost(false)
        }
    }

    function buildSpacePickerItems() {
        var items = [{ header: qsTr("Open in Space") }]
        for (var i = 0; i < peekWorkspacesModel.count; ++i) {
            var mi = peekWorkspacesModel.index(i, 0)
            var wid = String(peekWorkspacesModel.data(mi, WorkspacesModel.WorkspaceIdRole) || "")
            if (wid.length === 0)
                continue
            var wname = String(peekWorkspacesModel.data(mi, WorkspacesModel.NameRole) || wid)
            var waccent = peekWorkspacesModel.data(mi, WorkspacesModel.AccentRole)
            var isCur = (wid === peekWin.activeSpaceId)
            items.push({
                id: "peek-space:" + wid,
                label: wname,
                dotColor: waccent,
                checked: isCur,
                checkColor: waccent,
                boldChecked: true
            })
        }
        return items
    }

    function openSpacePicker() {
        if (peekWorkspacesModel.count <= 1) {
            peekWin.spacePickerOpen = false
            return
        }
        peekWin._spacePickerClosedOnTogglePress = false
        spacePickerPopover.menuItems = peekWin.buildSpacePickerItems()
        spacePickerPopover.openBelow(spacePickerBtn, 4)
    }

    function closeSpacePicker(immediate) {
        if (immediate)
            spacePickerPopover.closeInternally()
        else if (spacePickerPopover._openIntent)
            spacePickerPopover.closeFromHost(false)
        peekWin.spacePickerOpen = false
    }

    function isInternalSettingsUrl(raw) {
        if (!raw)
            return false
        if (peekWin.tabManager && peekWin.tabManager.internalPageForUrl)
            return peekWin.tabManager.internalPageForUrl(raw) === "settings"
        var s = raw.trim().toLowerCase()
        var hashIdx = s.indexOf("#")
        var base = (hashIdx >= 0 ? s.slice(0, hashIdx) : s)
        var qIdx = base.indexOf("?")
        if (qIdx >= 0)
            base = base.slice(0, qIdx)
        base = base.replace(/\/+$/, "")
        return base === "ravel://settings" || base.indexOf("ravel://settings/") === 0
            || base === "about:settings"
            || base === "about:preferences"
            || base === "chrome://settings"
    }

    function sectionForSettingsUrl(raw) {
        if (peekWin.tabManager && peekWin.tabManager.internalSectionForUrl) {
            var anchor = peekWin.tabManager.internalAnchorForUrl(raw)
            return peekWin.tabManager.internalSectionForUrl(raw) + (anchor.length > 0 ? "#" + anchor : "")
        }
        var hashIdx = raw ? raw.indexOf("#") : -1
        return hashIdx >= 0 ? raw.slice(hashIdx + 1).trim().toLowerCase() : ""
    }

    function extractDisplayHost(raw) {
        if (!raw)
            return ""
        var s = raw.trim()
        if (s.length === 0 || s === "about:blank")
            return ""
        if (isInternalSettingsUrl(s))
            return qsTr("Settings")
        if (s.toLowerCase().indexOf("data:") === 0)
            return "data"
        var schemeEnd = s.indexOf("://")
        var rest = schemeEnd >= 0 ? s.slice(schemeEnd + 3) : s
        var slashIdx = rest.indexOf("/")
        var hostPort = slashIdx >= 0 ? rest.slice(0, slashIdx) : rest
        var atIdx = hostPort.lastIndexOf("@")
        if (atIdx >= 0)
            hostPort = hostPort.slice(atIdx + 1)
        var colonIdx = hostPort.indexOf(":")
        var host = colonIdx >= 0 ? hostPort.slice(0, colonIdx) : hostPort
        if (host.toLowerCase().indexOf("www.") === 0 && host.length > 4)
            host = host.slice(4)
        return host.length > 0 ? host : s
    }

    function applyInitialGeometry() {
        var rawW = geometryStore ? geometryStore.width : 960
        var rawH = geometryStore ? geometryStore.height : 680
        var targetW = Math.max(minimumWidth, Math.min(maximumWidth, rawW))
        var targetH = Math.max(minimumHeight, Math.min(maximumHeight, rawH))
        peekWin.width = targetW
        peekWin.height = targetH
        if (mainWindow && mainWindow.visible) {
            peekWin.x = Math.round(mainWindow.x + Math.max(24, (mainWindow.width - targetW) * 0.5))
            peekWin.y = Math.round(mainWindow.y + Math.max(24, (mainWindow.height - targetH) * 0.5))
        }
    }

    function persistCurrentGeometry(saveImmediately) {
        if (!_geometryInitialized || !geometryStore)
            return
        if (peekWin.width < minimumWidth || peekWin.height < minimumHeight)
            return
        var sw = (screen && screen.width > 0) ? Math.round(screen.width) : 0
        var sh = (screen && screen.height > 0) ? Math.round(screen.height) : 0
        geometryStore.recordSize(peekWin.width, peekWin.height, sw, sh)
        if (saveImmediately && geometryStore.persistenceEnabled)
            geometryStore.saveNow()
    }

    function focusUrlBar() {
        peekWin.spacePickerOpen = false
        peekUrlInput.text = peekWin.editableUrl
        peekUrlInput.forceActiveFocus()
        peekUrlInput.selectAll()
    }

    function blurUrlBarToCanvas() {
        peekUrlInput.text = peekWin.editableUrl
        if (peekWin.activeWebView)
            peekWin.activeWebView.forceActiveFocus()
        else
            peekFrame.forceActiveFocus()
    }

    function navigateTo(rawUrl) {
        var trimmed = rawUrl ? rawUrl.trim() : ""
        if (trimmed.length === 0)
            return
        if (isInternalSettingsUrl(trimmed)) {
            peekWin.blurUrlBarToCanvas()
            requestCloseWithAction("open-settings", "", trimmed, false)
            return
        }
        var resolved = RavelConfig.resolveAddressInput(trimmed)
        if (!resolved || resolved.length === 0)
            return
        var wasInternal = peekWin.internalPage.length > 0
        var wasInternalOrStart = !peekWin.hostingTab && (wasInternal || peekWin._launchInitialUrl.length === 0)
        if (wasInternal && peekWin.sourceWorkspaceId.length === 0 && peekWin.tabManager) {
            var navSpaceId = peekWin.tabManager.activeWorkspaceId
            var navPrivate = Boolean(navSpaceId.length > 0 && peekWin.tabManager.isWorkspaceSandboxed(navSpaceId))
            var canPrivate = peekWin.supportsPrivateSession && peekWin.tabManager.peekSupportsPrivate
            if (navPrivate && !canPrivate) {
                peekWin.tabManager.createTabInWorkspace(navSpaceId, resolved, true)
                if (peekWin.mainWindow) {
                    if (!peekWin.mainWindow.visible)
                        peekWin.mainWindow.visible = true
                    peekWin.mainWindow.raise()
                    peekWin.mainWindow.requestActivate()
                }
                peekWin.dismissPeek()
                return
            }
            peekWin.sourceWorkspaceId = navSpaceId
            peekWin.peekPrivateSession = navPrivate
        }
        peekWin.internalPage = ""
        peekWin.internalSection = ""
        peekWin.targetUrl = resolved
        if (wasInternalOrStart) {
            if (peekWin.tabManager)
                peekWin.tabManager.expectPeekLoadAskedByPerson()
            peekWin._launchInitialUrl = resolved
            Qt.callLater(function() {
                if (peekWin.activeWebView) {
                    if (peekWin.activeWebView.url !== resolved)
                        peekWin.activeWebView.loadUrlFromPerson(resolved)
                    peekWin.activeWebView.forceActiveFocus()
                }
            })
            return
        }
        if (peekWin.activeWebView) {
            peekWin.activeWebView.loadUrlFromPerson(resolved)
            peekWin.activeWebView.forceActiveFocus()
        }
    }

    function copyCurrentUrl() {
        var textToCopy = peekWin.currentUrl
        if (!textToCopy || textToCopy.length === 0)
            return false
        if (peekWin.tabManager && peekWin.tabManager.copyTextToClipboard(textToCopy)) {
            peekWin.copiedFeedback = true
            copiedResetTimer.restart()
            return true
        }
        return false
    }

    function toggleCompactWidth() {
        var compactW = Math.max(minimumWidth, Math.min(maximumWidth, 720))
        var expandedW = Math.max(minimumWidth, Math.min(maximumWidth, 1120))
        if (Math.abs(peekWin.width - compactW) <= 24) {
            peekWin.width = expandedW
        } else {
            peekWin.width = compactW
        }
    }

    function openPeek(url, focusUrl) {
        var isInternal = isInternalSettingsUrl(url)
        var spaceId = (!isInternal && peekWin.tabManager) ? peekWin.tabManager.activeWorkspaceId : ""
        var isPrivate = Boolean(!isInternal && peekWin.tabManager && spaceId.length > 0
            && peekWin.tabManager.isWorkspaceSandboxed(spaceId))
        peekWin.openPeekForSpace(url, focusUrl, spaceId, isPrivate)
    }

    function openPeekForSpace(url, focusUrl, sourceWorkspaceId, isPrivate) {
        var nextUrl = url ? url.trim() : ""
        var nextSpaceId = sourceWorkspaceId ? String(sourceWorkspaceId).trim() : ""
        var nextPrivate = Boolean(isPrivate)
        var isInternal = isInternalSettingsUrl(nextUrl)
        var wantFocusUrl = isInternal ? Boolean(focusUrl) : (Boolean(focusUrl) || nextUrl.length === 0)
        var nextFromEssential = Boolean(peekWin.tabManager
            && peekWin.tabManager.takePendingPeekFromEssential
            && peekWin.tabManager.takePendingPeekFromEssential())
        peekWin.spacePickerOpen = false
        peekWin.copiedFeedback = false
        copiedResetTimer.stop()

        if (isInternal) {
            requestCloseWithAction("open-settings", "", nextUrl, wantFocusUrl)
            return
        }

        // A link clicked in Ravel takes the place of the one before it.
        if (peekWin.hostingTab && peekWin._ownPageIsTab && nextUrl.length > 0 && peekWin.activeWebView
                && peekWin.sourceWorkspaceId === nextSpaceId && peekWin.peekPrivateSession === nextPrivate
                && peekWin.peekFromEssential === nextFromEssential) {
            peekWin.tabManager.setMiniRavelInSight(peekWin.hostedTabId, true)
            peekWin.activeWebView.loadUrl(nextUrl)
            peekWin.bringHere()
            return
        }

        // A tab's page showing here goes back to its own row; it is never replaced or closed.
        peekWin.returnHostedTab()

        var wasSettings = peekWin.isSettingsMode
        var contextChanged = wasSettings
            || peekWin.sourceWorkspaceId !== nextSpaceId
            || peekWin.peekPrivateSession !== nextPrivate
            || peekWin.peekFromEssential !== nextFromEssential

        if (peekWin.peekActive && peekWin.visible && !contextChanged) {
            // Reuse the single clean Peek WebView cleanly without leaking any WebContent process.
            peekWin.internalPage = ""
            peekWin.internalSection = ""
            if (nextUrl.length > 0) {
                // From the start page there is no web view yet: setting the address below creates one,
                // which loads it. Loading it again here would forget which page the link came from.
                var openView = peekWin.activeWebView
                peekWin.targetUrl = nextUrl
                peekWin._launchInitialUrl = nextUrl
                if (openView)
                    openView.loadUrl(nextUrl)
            } else if (peekWin.currentUrl.length === 0) {
                peekWin.targetUrl = ""
                peekWin._launchInitialUrl = ""
            }
            peekWin.raise()
            peekWin.requestActivate()
            if (wantFocusUrl)
                Qt.callLater(peekWin.focusUrlBar)
            else if (peekWin.activeWebView)
                Qt.callLater(function() { if (peekWin.activeWebView) peekWin.activeWebView.forceActiveFocus() })
            return
        }

        if (peekWin.peekActive && contextChanged)
            teardownWebView()

        peekWin.internalPage = ""
        peekWin.internalSection = ""
        peekWin.sourceWorkspaceId = nextSpaceId
        peekWin.peekPrivateSession = nextPrivate
        peekWin.peekFromEssential = nextFromEssential
        peekWin._geometryInitialized = false
        peekWin.targetUrl = nextUrl
        peekWin._launchInitialUrl = nextUrl
        peekWin.focusUrlOnOpen = wantFocusUrl
        peekWin.stopTransitions()
        applyInitialGeometry()
        peekWin.peekActive = true
        peekWin.showHere()
        peekWin._geometryInitialized = true
        peekWin.raise()
        peekWin.requestActivate()
        if (wantFocusUrl)
            Qt.callLater(peekWin.focusUrlBar)
        else if (peekWin.activeWebView)
            Qt.callLater(function() { if (peekWin.activeWebView) peekWin.activeWebView.forceActiveFocus() })
    }

    // ---- A tab's live page in Mini Ravel (RAV-192) ----

    // "Open in Mini Ravel" on a tab. A page of Mini Ravel's own closes first and may ask to stay.
    function openTab(tabId) {
        if (!peekWin.tabManager)
            return
        if (peekWin.hostedTabId === tabId) {
            peekWin.raise()
            peekWin.requestActivate()
            return
        }
        peekWin._pendingHostTabId = tabId
        requestCloseWithAction("host-tab", "", "", false)
    }

    function completeOpenTab(tabId, detachClean) {
        cancelPendingPeekClose()
        if (!peekWin.tabManager || !peekWin.tabManager.canMoveTabToMiniRavel(tabId))
            return
        peekWin.stopTransitions()
        peekWin.closeSpacePicker(true)
        if (peekWebContextMenu.visible || peekWebContextMenu._openIntent)
            peekWebContextMenu.closeInternally()
        copiedResetTimer.stop()
        peekWin.copiedFeedback = false

        var alreadyOpen = peekWin.peekActive && peekWin.visible
        if (webViewLoader.item) {
            if (detachClean && webViewLoader.item.hasLivePage())
                webViewLoader.item.detachForCleanClose(peekWin.closeTimeoutMs)
            if (peekWin.tabManager.clearPeekWebView)
                peekWin.tabManager.clearPeekWebView(webViewLoader.item)
            webViewLoader.item.unloadPageView()
        }
        // The window gets its size first, so the page is laid out once, at the size it will have.
        if (!alreadyOpen) {
            peekWin._geometryInitialized = false
            applyInitialGeometry()
        }
        peekWin._keepOpenWhenTabLeaves = true
        peekWin._showsTab = true
        var hosted = peekWin.tabManager.hostTabInMiniRavel(tabId)
        peekWin._keepOpenWhenTabLeaves = false
        if (!hosted) {
            if (alreadyOpen)
                completeDismissPeek(false)
            peekWin._showsTab = false
            return
        }
        peekWin._ownPageIsTab = false
        peekWin.standaloneMode = false
        peekWin.showHostedTab(alreadyOpen)
    }

    // The window of a link from another app opens. Its page loads here, at the size it will have.
    function openLinkTab() {
        applyInitialGeometry()
        peekWin._showsTab = true
        peekWin.tabManager.setMiniRavelInSight(peekWin.linkTabId, true)
        peekWin.showHostedTab(false)
    }

    function showHostedTab(alreadyOpen) {
        var context = peekWin.tabManager.miniRavelTabContext(peekWin.hostedTabId)
        peekWin.internalPage = ""
        peekWin.internalSection = ""
        peekWin._launchInitialUrl = ""
        peekWin.targetUrl = String(context.url || "")
        peekWin.sourceWorkspaceId = String(context.workspaceId || "")
        peekWin.peekPrivateSession = Boolean(context.isPrivate)
        peekWin.peekFromEssential = Boolean(context.isEssential)
        peekWin.focusUrlOnOpen = false
        peekWin.syncHostedTabView()
        if (!alreadyOpen && Motion.miniRavelFadeIn > 0) {
            peekWin.cardOpacity = 0.0
            peekWin.cardScale = Motion.reducedMotion ? 1.0 : Motion.miniRavelScale
            peekWin._waitingForPageFrame = true
            pageFrameWaitTimer.restart()
        }
        peekWin.peekActive = true
        peekWin.showHere()
        peekWin._geometryInitialized = true
        peekWin.raise()
        peekWin.requestActivate()
        Qt.callLater(function() { if (peekWin.activeWebView) peekWin.activeWebView.forceActiveFocus() })
    }

    // Puts a tab's page back in its own row, without showing it, because Mini Ravel shows something else.
    function returnHostedTab() {
        if (!peekWin.hostingTab || peekWin.linkTabId >= 0)
            return
        persistCurrentGeometry(true)
        peekWin.closeSpacePicker(true)
        if (peekWebContextMenu.visible || peekWebContextMenu._openIntent)
            peekWebContextMenu.closeInternally()
        peekWin._keepOpenWhenTabLeaves = true
        peekWin.tabManager.returnMiniRavelTabQuietly()
        peekWin._keepOpenWhenTabLeaves = false
        peekWin._hostedTabView = null
        peekWin._ownPageIsTab = false
        peekWin.peekActive = false
        peekWin._showsTab = false
    }

    function syncHostedTabView() {
        var found = null
        var kids = peekPageHost.children
        for (var i = 0; i < kids.length; ++i) {
            if (kids[i] && kids[i] !== webViewLoader && kids[i].framePainted !== undefined) {
                found = kids[i]
                break
            }
        }
        peekWin._hostedTabView = found
    }

    // Keeps the page's last picture and the header while this window eases out without the page.
    function freezePage() {
        peekWin._leavingPage = {
            url: peekWin.currentUrl,
            title: peekWin.currentTitle,
            canGoBack: peekWin.canGoBack,
            canGoForward: peekWin.canGoForward
        }
        peekWin._pageFrozen = true
    }

    function revealCard() {
        if (!peekWin._waitingForPageFrame)
            return
        peekWin._waitingForPageFrame = false
        pageFrameWaitTimer.stop()
        cardEnterAnim.restart()
    }

    // Ends any easing at once and puts the window back to its plain, fully shown state.
    function stopTransitions() {
        pageFrameWaitTimer.stop()
        cardEnterAnim.stop()
        cardExitAnim.stop()
        peekWin._waitingForPageFrame = false
        peekWin.exiting = false
        peekWin._pageFrozen = false
        peekWin._leavingPage = null
        peekWin.cardOpacity = 1.0
        peekWin.cardScale = 1.0
    }

    function finishExit() {
        if (!peekWin.exiting)
            return
        cardExitAnim.stop()
        peekWin.exiting = false
        if (peekWin.visible)
            peekWin.visible = false
        peekWin.stopTransitions()
    }

    Connections {
        target: peekWin.tabManager
        ignoreUnknownSignals: true
        function onMiniRavelTabLeaving(tabId, how) {
            peekWin._tabLeaving = tabId === peekWin.hostedTabId
            if (peekWin._tabLeaving && how === "shown" && !peekWin._keepOpenWhenTabLeaves)
                peekWin.freezePage()
        }
        function onMiniRavelTabLeft(tabId, how) {
            if (!peekWin._tabLeaving)
                return
            peekWin._tabLeaving = false
            peekWin._linkTabLeft = peekWin.linkTabId >= 0
            peekWin._ownPageIsTab = false
            peekWin._hostedTabView = null
            if (how === "shown")
                peekWin.pageMovedToTab(tabId)
            if (peekWin._keepOpenWhenTabLeaves || !peekWin.peekActive)
                return
            if (peekWin._openingInSpace)
                peekWin.showMainWindow()
            peekWin._openingInSpace = false
            peekWin.completeDismissPeek(false, how === "shown")
        }
        function onMiniRavelPageMustClose() {
            if (!peekWin.hostingTab && peekWin.peekActive)
                peekWin.completeDismissPeek(false, false)
        }
    }

    // The tab's own view asks this window for its menus, lists and prompts while it is shown here.
    Connections {
        target: peekWin._hostedTabView
        ignoreUnknownSignals: true
        function onContextMenuRequested(ctx) {
            peekWin.openPeekContextMenu(peekWin._hostedTabView, ctx)
        }
        function onSelectDropdownChanged() {
            peekSelectPopup.syncFromView(peekWin._hostedTabView)
        }
        function onBeforeUnloadAnswered(leave) {
            if (!leave)
                peekWin._openingInSpace = false
        }
        function onBeforeUnloadDismissed() {
            peekWin._openingInSpace = false
        }
        function onFramePainted(frameWidth, frameHeight) {
            var view = peekWin._hostedTabView
            if (peekWin._waitingForPageFrame && view && view.frameFitsView(frameWidth, frameHeight))
                peekWin.revealCard()
        }
    }

    Timer {
        id: pageFrameWaitTimer
        interval: Motion.pageFrameWait
        repeat: false
        onTriggered: peekWin.revealCard()
    }

    ParallelAnimation {
        id: cardEnterAnim
        objectName: "miniRavelEnterAnimation"
        NumberAnimation {
            target: peekWin
            property: "cardOpacity"
            to: 1.0
            duration: Motion.miniRavelFadeIn
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
        NumberAnimation {
            target: peekWin
            property: "cardScale"
            to: 1.0
            duration: Motion.miniRavelIn
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    ParallelAnimation {
        id: cardExitAnim
        objectName: "miniRavelExitAnimation"
        NumberAnimation {
            target: peekWin
            property: "cardOpacity"
            to: 0.0
            duration: Motion.miniRavelFadeOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.leaveCurve
        }
        NumberAnimation {
            target: peekWin
            property: "cardScale"
            to: Motion.reducedMotion ? 1.0 : Motion.miniRavelScale
            duration: Motion.miniRavelOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.leaveCurve
        }
        onFinished: peekWin.finishExit()
    }

    function needsLiveBeforeUnloadCheck() {
        // A tab's page asks through its tab, which covers closing it and quitting Ravel.
        return Boolean(!peekWin.isSettingsMode && !peekWin.hostingTab
            && peekWin.peekActive
            && peekWin.activeWebView
            && peekWin.activeWebView.hasLivePage()
            && peekWin.activeWebView.needsBeforeUnloadCheck())
    }

    function cancelPendingPeekClose() {
        peekCloseTimeoutTimer.stop()
        peekWin._pendingCloseAction = ""
        peekWin._pendingPromoteWorkspaceId = ""
        peekWin._pendingSettingsUrl = ""
        peekWin._pendingSettingsFocusUrl = false
        peekWin._pendingHostTabId = -1
        peekWin._pendingClosePromptShowing = false
    }

    function cancelPendingPeekCloseAndNotify() {
        var wasRestart = (peekWin._pendingCloseAction === "restart")
        cancelPendingPeekClose()
        if (wasRestart)
            peekWin.restartCheckCancelled()
    }

    function dismissCleanForRestart() {
        if (peekWin.peekActive) {
            keepForRestart("restart")
            completeDismissPeek(Boolean(!peekWin.isSettingsMode
                && peekWin.activeWebView
                && peekWin.activeWebView.hasLivePage()))
        }
    }

    function completeOpenInternalSettings(settingsUrl, focusUrl, detachClean) {
        cancelPendingPeekClose()
        returnHostedTab()
        peekWin.stopTransitions()
        if (webViewLoader.item) {
            if (detachClean && webViewLoader.item.hasLivePage())
                webViewLoader.item.detachForCleanClose(peekWin.closeTimeoutMs)
            webViewLoader.item.unloadPageView()
        }
        peekWin.internalPage = "settings"
        peekWin.internalSection = sectionForSettingsUrl(settingsUrl)
        peekWin.targetUrl = peekWin.currentUrl
        peekWin._launchInitialUrl = ""
        if (!peekWin.peekActive || !peekWin.visible) {
            peekWin._geometryInitialized = false
            applyInitialGeometry()
            peekWin.peekActive = true
            peekWin.showHere()
            peekWin._geometryInitialized = true
        }
        peekWin.raise()
        peekWin.requestActivate()
        if (focusUrl)
            Qt.callLater(peekWin.focusUrlBar)
        else if (settingsLoader.item)
            Qt.callLater(function() { if (settingsLoader.item) settingsLoader.item.forceActiveFocus() })
    }

    function teardownWebView() {
        cancelPendingPeekClose()
        peekWin.closeSpacePicker(true)
        if (peekWebContextMenu.visible || peekWebContextMenu._openIntent)
            peekWebContextMenu.closeInternally()
        if (webViewLoader.item) {
            if (peekWin.tabManager && peekWin.tabManager.clearPeekWebView)
                peekWin.tabManager.clearPeekWebView(webViewLoader.item)
            webViewLoader.item.unloadPageView()
        }
        returnHostedTab()
        peekWin.peekActive = false
        peekWin._showsTab = false
        peekWin.internalPage = ""
        peekWin.internalSection = ""
        peekWin._launchInitialUrl = ""
        peekWin.sourceWorkspaceId = ""
        peekWin.peekPrivateSession = false
        peekWin.peekFromEssential = false
    }

    // `easeOut` when the page moved into the main window: this window fades with the page's last picture.
    function completeDismissPeek(detachClean, easeOut) {
        cancelPendingPeekClose()
        geometrySaveDebounce.stop()
        if (peekWin._geometryInitialized) {
            persistCurrentGeometry(true)
            peekWin._geometryInitialized = false
        }
        copiedResetTimer.stop()
        peekWin.copiedFeedback = false
        peekWin.closeSpacePicker(true)
        if (peekWebContextMenu.visible || peekWebContextMenu._openIntent)
            peekWebContextMenu.closeInternally()
        var wasStandalone = peekWin.standaloneMode
        if (detachClean && webViewLoader.item && webViewLoader.item.hasLivePage())
            webViewLoader.item.detachForCleanClose(peekWin.closeTimeoutMs)
        teardownWebView()
        if (easeOut && peekWin.visible && !peekWin.mainWindowClosing && Motion.miniRavelFadeOut > 0) {
            pageFrameWaitTimer.stop()
            cardEnterAnim.stop()
            peekWin._waitingForPageFrame = false
            peekWin.exiting = true
            cardExitAnim.restart()
        } else {
            if (peekWin.visible)
                peekWin.visible = false
            peekWin.stopTransitions()
        }
        peekWin.dismissed()
        if (wasStandalone && !peekWin.mainWindowClosing && peekWin.mainWindow && !peekWin.mainWindow.visible) {
            if (!peekWin.miniRavels || !peekWin.miniRavels.hasOtherWindow(peekWin)) {
                peekWin.mainWindow.close()
                Qt.quit()
            }
        } else if (!wasStandalone && peekWin._besideMain && !peekWin.mainWindowClosing && peekWin.mainWindow && peekWin.mainWindow.visible) {
            peekWin.mainWindow.requestActivate()
        }
    }

    // Opens this window on the workspace the person is on. Niri and GNOME open a window that belongs to
    // the main one where the main one is, so it only belongs to it while the person is in it. Without a
    // parent, tiling desktops (Hyprland, Sway, Niri) float a window whose height can't change, so the
    // height is held until the first frame is up.
    function showHere() {
        peekWin._besideMain = !peekWin.tabManager || peekWin.tabManager.focusWindow === peekWin.mainWindow
        peekWin._heightHeld = !peekWin._besideMain
        peekWin.visible = true
    }

    onFrameSwapped: peekWin._heightHeld = false

    // Brings this window to the workspace the person is on. Wayland has no "move to that workspace", but
    // a window that is hidden and shown again is a new one to the desktop, which opens it there. The
    // page stays as it is: only the window's surface is new.
    function comeHere() {
        peekWin._comingHere = true
        peekWin.visible = false
        peekWin.showHere()
        peekWin._comingHere = false
        peekWin.raise()
        peekWin.requestActivate()
        Qt.callLater(function() { if (peekWin.activeWebView) peekWin.activeWebView.forceActiveFocus() })
    }

    // Brings this window to the person, unless they are in it.
    function bringHere() {
        if (!peekWin.peekActive)
            return
        if (peekWin.exiting)
            peekWin.stopTransitions()
        if (peekWin.tabManager.focusWindow === peekWin)
            peekWin.raise()
        else
            comeHere()
    }

    WindowSight {
        id: sight
        window: peekWin
        onInSightChanged: peekWin.noteSight(inSight)
    }

    function noteSight(inSight) {
        if (!peekWin.peekActive)
            return
        // Only a tab can sleep, so the page this window opened itself becomes one.
        if (!inSight && !peekWin.hostingTab && webViewLoader.item && peekWin._pendingCloseAction.length === 0
                && peekWin.tabManager.turnMiniRavelPageIntoTab()) {
            peekWin._ownPageIsTab = true
            peekWin._showsTab = true
            peekWin.syncHostedTabView()
        }
        if (peekWin.hostingTab)
            peekWin.tabManager.setMiniRavelInSight(peekWin.hostedTabId, inSight)
    }

    // The page becomes a tab in its Space, live, without showing it there. False when it can't.
    function settleOwnPage(): bool {
        var view = webViewLoader.item
        if (!view)
            return false
        var url = peekWin.currentUrl
        if (peekWin.tabManager.adoptMiniRavelPage(view, peekWin.activeSpaceId, false) < 0) {
            if (!view.crashed)
                return false
            peekWin.tabManager.createTabInWorkspace(peekWin.activeSpaceId, url, false)
        }
        completeDismissPeek(false)
        return true
    }

    function showNotice(text, canUndo) {
        noticeToast.showToast(text, true, canUndo ? qsTr("Undo") : "", "", "", canUndo ? 10000 : 6000)
    }

    function showMainWindow() {
        if (peekWin.mainWindow) {
            if (!peekWin.mainWindow.visible)
                peekWin.mainWindow.visible = true
            peekWin.mainWindow.raise()
            peekWin.mainWindow.requestActivate()
        }
        peekWin.standaloneMode = false
    }

    function completePromoteToSpace(workspaceId, detachClean) {
        if (!peekWin.tabManager)
            return -1
        var targetSpace = (workspaceId && workspaceId.length > 0)
            ? workspaceId
            : peekWin.activeSpaceId
        var promoteUrl = peekWin.currentUrl
        var wasSettings = peekWin.isSettingsMode
        if (!wasSettings)
            peekWin.freezePage()
        var createdTabId = wasSettings
            ? peekWin.tabManager.openSettings(peekWin.internalSection, targetSpace)
            : peekWin.tabManager.createTabInWorkspace(targetSpace, promoteUrl, true)
        finishPromote(targetSpace, promoteUrl, createdTabId, detachClean, !wasSettings)
        return createdTabId
    }

    // The live page becomes the tab, so nothing reloads and there is nothing to ask about leaving.
    // Returns -1 when it may not (the Space uses different logins, or the page crashed).
    function promoteLivePage(workspaceId) {
        if (peekWin.isSettingsMode || !webViewLoader.item || !peekWin.tabManager
                || peekWin._pendingCloseAction.length > 0)
            return -1
        var targetSpace = (workspaceId && workspaceId.length > 0) ? workspaceId : peekWin.activeSpaceId
        var promoteUrl = peekWin.currentUrl
        peekWin.freezePage()
        var createdTabId = peekWin.tabManager.adoptMiniRavelPage(webViewLoader.item, targetSpace)
        if (createdTabId < 0) {
            peekWin.stopTransitions()
            return -1
        }
        peekWin.pageMovedToTab(createdTabId)
        finishPromote(targetSpace, promoteUrl, createdTabId, false, true)
        return createdTabId
    }

    function finishPromote(targetSpace, promoteUrl, createdTabId, detachClean, easeOut) {
        // Reveal mainWindow first, then transition out of standalone mode before dismissing Peek.
        showMainWindow()
        peekWin.promotedToSpace(targetSpace, promoteUrl, createdTabId)
        peekWin.completeDismissPeek(detachClean, easeOut)
        if (peekWin.tabManager)
            Qt.callLater(function() { if (peekWin.tabManager) peekWin.tabManager.focusActiveWebView() })
    }

    function finishPendingCloseAction(detachClean) {
        var action = peekWin._pendingCloseAction.length > 0 ? peekWin._pendingCloseAction : "dismiss"
        var promoteWs = peekWin._pendingPromoteWorkspaceId
        var settingsUrl = peekWin._pendingSettingsUrl
        var settingsFocus = peekWin._pendingSettingsFocusUrl
        var hostTabId = peekWin._pendingHostTabId
        cancelPendingPeekClose()
        if (action === "host-tab") {
            completeOpenTab(hostTabId, detachClean)
            return
        }
        if (action === "promote") {
            completePromoteToSpace(promoteWs, detachClean)
            return
        }
        if (action === "open-settings") {
            completeOpenInternalSettings(settingsUrl, settingsFocus, detachClean)
            return
        }
        keepForRestart(action)
        completeDismissPeek(detachClean)
        if (action === "restart") {
            peekWin.restartCheckApproved()
            return
        }
        if (action === "main-quit" && peekWin.mainWindow && !peekWin.mainWindowClosing) {
            Qt.callLater(function() {
                if (peekWin.mainWindow)
                    peekWin.mainWindow.close()
            })
        }
    }

    // The page closes because Ravel does, so it is in the list again next time.
    function keepForRestart(action) {
        if (action === "restart" || action === "main-quit")
            peekWin.tabManager.keepMiniRavelPageForRestart()
    }

    function requestCloseWithAction(action, promoteWs, settingsUrl, settingsFocus) {
        if (!peekWin.needsLiveBeforeUnloadCheck()) {
            var cleanLive = Boolean(!peekWin.isSettingsMode && !peekWin.hostingTab && peekWin.activeWebView && peekWin.activeWebView.hasLivePage())
            if (action === "promote")
                return completePromoteToSpace(promoteWs || "", cleanLive)
            if (action === "host-tab") {
                completeOpenTab(peekWin._pendingHostTabId, cleanLive)
                return -1
            }
            if (action === "open-settings") {
                completeOpenInternalSettings(settingsUrl || "ravel://settings", Boolean(settingsFocus), cleanLive)
                return -1
            }
            keepForRestart(action)
            completeDismissPeek(cleanLive)
            if (action === "restart") {
                peekWin.restartCheckApproved()
                return -1
            }
            if (action === "main-quit" && peekWin.mainWindow && !peekWin.mainWindowClosing) {
                Qt.callLater(function() {
                    if (peekWin.mainWindow)
                        peekWin.mainWindow.close()
                })
            }
            return -1
        }

        if (peekWin._pendingCloseAction.length > 0) {
            peekWin._pendingCloseAction = action
            if (action === "promote") {
                peekWin._pendingPromoteWorkspaceId = promoteWs || ""
            } else if (action === "open-settings") {
                peekWin._pendingSettingsUrl = settingsUrl || "ravel://settings"
                peekWin._pendingSettingsFocusUrl = Boolean(settingsFocus)
            }
            if ((peekWin.activeWebView && peekWin.activeWebView.beforeUnloadPending) || peekWin._pendingClosePromptShowing) {
                peekWin.raise()
                peekWin.requestActivate()
                return -1
            }
            if (peekCloseTimeoutTimer.running)
                return -1
            var keptHostTabId = peekWin._pendingHostTabId
            cancelPendingPeekClose()
            peekWin._pendingHostTabId = keptHostTabId
        }

        // If a navigation Leave site prompt is already showing, record this action and wait for
        // that answer rather than starting a second close request or 3 s timeout behind it.
        if (peekWin.activeWebView && peekWin.activeWebView.beforeUnloadPending) {
            peekWin._pendingCloseAction = action
            peekWin._pendingPromoteWorkspaceId = promoteWs || ""
            peekWin._pendingSettingsUrl = settingsUrl || ""
            peekWin._pendingSettingsFocusUrl = Boolean(settingsFocus)
            peekWin._pendingClosePromptShowing = true
            peekWin.raise()
            peekWin.requestActivate()
            return -1
        }

        peekWin._pendingCloseAction = action
        peekWin._pendingPromoteWorkspaceId = promoteWs || ""
        peekWin._pendingSettingsUrl = settingsUrl || ""
        peekWin._pendingSettingsFocusUrl = Boolean(settingsFocus)
        peekWin._pendingClosePromptShowing = false
        peekCloseTimeoutTimer.interval = peekWin.closeTimeoutMs
        peekCloseTimeoutTimer.restart()
        peekWin.activeWebView.requestClose()
        return -1
    }

    function dismissPeek() {
        if (peekWin.exiting) {
            finishExit()
            return
        }
        // A tab closes as a tab (it may ask, and can be reopened); a saved spot takes its page back.
        if (peekWin.hostingTab) {
            peekWin.tabManager.closeMiniRavelTab(peekWin.hostedTabId)
            return
        }
        requestCloseWithAction("dismiss", "", "", false)
    }

    function requestCloseForMainQuit() {
        requestCloseWithAction("main-quit", "", "", false)
    }

    function requestCloseForRestart() {
        requestCloseWithAction("restart", "", "", false)
    }

    function promoteToSpace(workspaceId) {
        if (!peekWin.tabManager)
            return -1
        if (peekWin.hostingTab) {
            var targetSpace = (workspaceId && workspaceId.length > 0) ? workspaceId : peekWin.activeSpaceId
            var movedUrl = peekWin.currentUrl
            peekWin._openingInSpace = true
            var shownTabId = peekWin.tabManager.openMiniRavelTabInSpace(targetSpace, peekWin.hostedTabId)
            if (shownTabId >= 0) {
                peekWin._openingInSpace = false
                peekWin.promotedToSpace(targetSpace, movedUrl, shownTabId)
                Qt.callLater(function() { if (peekWin.tabManager) peekWin.tabManager.focusActiveWebView() })
            }
            return shownTabId
        }
        var liveTabId = promoteLivePage(workspaceId || "")
        if (liveTabId >= 0)
            return liveTabId
        return requestCloseWithAction("promote", workspaceId || "", "", false)
    }

    function hasEscapeAction() {
        if (!peekWin.visible)
            return false
        if (peekSelectPopup.visible)
            return true
        if (peekWebContextMenu.visible || miniRavelNumber.list.visible)
            return true
        if (peekWin.activeWebView && peekWin.activeWebView.beforeUnloadPending)
            return true
        if (spacePickerPopover.visible || peekWin.spacePickerOpen)
            return true
        if (peekWin.urlBarFocused)
            return true
        // RAV-92: When focus is in an editable field inside the Peek page, Escape goes to the
        // page first instead of dismissing Peek (matching Arc and Ardia).
        if (!peekWin.isSettingsMode
                && peekWin.activeWebView
                && peekWin.activeWebView.activeFocus
                && (peekWin.activeWebView.editableFieldFocused
                    || peekWin.activeWebView.htmlFullscreen)) {
            return false
        }
        return true
    }

    function handleEscapeAction() {
        if (peekSelectPopup.visible) {
            peekSelectPopup.dismissByKeyboard()
            return
        }
        if (peekWebContextMenu.visible) {
            peekWebContextMenu.dismissOnEscape()
            return
        }
        if (miniRavelNumber.list.visible) {
            miniRavelNumber.list.close()
            return
        }
        if (peekWin.activeWebView && peekWin.activeWebView.beforeUnloadPending) {
            peekWin.activeWebView.answerBeforeUnload(false)
            return
        }
        if (spacePickerPopover.visible || peekWin.spacePickerOpen) {
            spacePickerPopover.dismissOnEscape()
            peekWin.spacePickerOpen = false
            return
        }
        if (peekWin.urlBarFocused) {
            peekWin.blurUrlBarToCanvas()
            return
        }
        peekWin.dismissPeek()
    }

    Timer {
        id: peekCloseTimeoutTimer
        interval: peekWin.closeTimeoutMs
        repeat: false
        onTriggered: {
            if (peekWin._pendingCloseAction.length === 0)
                return
            if (peekWin.activeWebView)
                peekWin.activeWebView.cancelPendingBeforeUnload(false)
            peekWin.finishPendingCloseAction(false)
        }
    }

    Timer {
        id: copiedResetTimer
        interval: 1400
        repeat: false
        onTriggered: peekWin.copiedFeedback = false
    }

    Timer {
        id: geometrySaveDebounce
        interval: 150
        repeat: false
        onTriggered: {
            if (peekWin.visible && peekWin._geometryInitialized)
                peekWin.persistCurrentGeometry(false)
        }
    }

    onVisibleChanged: {
        if (!visible && !_comingHere) {
            geometrySaveDebounce.stop()
            if (_geometryInitialized) {
                persistCurrentGeometry(true)
                _geometryInitialized = false
            }
            peekWin.closeSpacePicker(true)
            if (peekWebContextMenu.visible || peekWebContextMenu._openIntent)
                peekWebContextMenu.closeInternally()
            if (peekWin.peekActive)
                teardownWebView()
            stopTransitions()
            peekWin.gone()
        }
    }

    onWidthChanged: {
        if (visible && _geometryInitialized)
            geometrySaveDebounce.restart()
    }

    onHeightChanged: {
        if (visible && _geometryInitialized)
            geometrySaveDebounce.restart()
    }

    onClosing: function(close) {
        geometrySaveDebounce.stop()
        persistCurrentGeometry(true)

        // Only intercept WM-initiated close while Peek is open alongside a visible main window.
        // When the main window is closing/hidden or in standalone Peek mode, accept close cleanly
        // so Qt 6 exits with zero lingering WebContent or helper processes.
        if (!peekWin.mainWindowClosing && peekWin.peekActive) {
            if (peekWin.linkTabId >= 0
                    || (!peekWin.standaloneMode && peekWin.mainWindow && peekWin.mainWindow.visible)
                    || peekWin.needsLiveBeforeUnloadCheck()) {
                close.accepted = false
                peekWin.dismissPeek()
                return
            }
        }
        var cleanLive = Boolean(!peekWin.isSettingsMode && !peekWin.hostingTab && peekWin.activeWebView && peekWin.activeWebView.hasLivePage())
        if (cleanLive && webViewLoader.item)
            webViewLoader.item.detachForCleanClose(peekWin.closeTimeoutMs)
        teardownWebView()
        close.accepted = true
        if (peekWin.standaloneMode && !peekWin.mainWindowClosing && peekWin.mainWindow && !peekWin.mainWindow.visible) {
            peekWin.mainWindow.close()
            Qt.quit()
        }
    }

    Component.onDestruction: {
        teardownWebView()
    }

    // Window-scoped shortcuts active inside Little Arc Peek
    Shortcut {
        sequences: ["Ctrl+L", "Alt+D"]
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow
        onActivated: peekWin.focusUrlBar()
    }

    Shortcut {
        sequence: "Ctrl+O"
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow
        onActivated: peekWin.promoteToSpace(peekWin.activeSpaceId)
    }

    Shortcut {
        sequence: "Ctrl+W"
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow
        onActivated: peekWin.dismissPeek()
    }

    Shortcut {
        sequences: ["Ctrl+R", StandardKey.Refresh, "F5"]
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow && peekWin.activeWebView !== null
        onActivated: {
            if (peekWin.activeWebView)
                peekWin.activeWebView.reload()
        }
    }

    Shortcut {
        sequence: "Alt+Left"
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow && peekWin.canGoBack
        onActivated: {
            if (peekWin.activeWebView)
                peekWin.activeWebView.goBack()
        }
    }

    Shortcut {
        sequence: "Alt+Right"
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow && peekWin.canGoForward
        onActivated: {
            if (peekWin.activeWebView)
                peekWin.activeWebView.goForward()
        }
    }

    Shortcut {
        sequence: "Escape"
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow && peekWin.hasEscapeAction()
        onActivated: peekWin.handleEscapeAction()
    }

    // Settings shortcut inside Mini Ravel (§2.1 & §3.3)
    Shortcut {
        sequence: "Ctrl+,"
        context: Qt.WindowShortcut
        enabled: peekWin.isFocusWindow
        onActivated: {
            if (peekWin.isSettingsMode) {
                peekWin.dismissPeek()
            } else if (peekWin.standaloneMode || (peekWin.mainWindow && !peekWin.mainWindow.visible)) {
                peekWin.openPeek("ravel://settings", false)
            } else if (peekWin.mainWindow) {
                if (peekWin.mainWindow.openSettingsTabInMain) {
                    peekWin.mainWindow.openSettingsTabInMain("")
                } else {
                    if (peekWin.tabManager)
                        peekWin.tabManager.openSettings("")
                    peekWin.mainWindow.raise()
                    peekWin.mainWindow.requestActivate()
                }
            }
        }
    }

    Rectangle {
        id: peekFrame
        objectName: "peekWindowFrame"
        anchors.fill: parent
        opacity: peekWin.cardOpacity
        scale: peekWin.cardScale
        radius: RavelConfig.tilingDesktop ? 0 : 14
        color: Theme.glass
        clip: true
        focus: true

        // Active Space subtle glass tint matching Main.qml
        Rectangle {
            id: peekWindowTint
            objectName: "peekWindowTint"
            anchors.fill: parent
            radius: peekFrame.radius
            color: Theme.workspaceTint
            enabled: false
        }

        // ---- Compact Frosted Top Chrome Bar (40 px height) ----
        Item {
            id: topBar
            objectName: "peekTopBar"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 40
            z: 20

            // Draggable empty header area (startSystemMove + double-click compact/expanded toggle)
            MouseArea {
                objectName: "peekHeaderDragArea"
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                onPressed: peekWin.startSystemMove()
                onDoubleClicked: peekWin.toggleCompactWidth()
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 6

                // Left navigation buttons: Back, Forward, Reload/Stop (28x28, radius 7, gap 2)
                Row {
                    spacing: 2
                    Layout.alignment: Qt.AlignVCenter

                    IconButton {
                        id: backBtn
                        objectName: "peekBackButton"
                        implicitWidth: 28
                        implicitHeight: 28
                        buttonRadius: 7
                        enabled: peekWin.canGoBack
                        onClicked: {
                            peekBackIcon.impulse()
                            if (peekWin.activeWebView)
                                peekWin.activeWebView.goBack()
                        }

                        AnimatedNavArrow {
                            id: peekBackIcon
                            objectName: "peekBackButtonIcon"
                            direction: "back"
                            enabled: backBtn.enabled
                            hovered: backBtn.hovered
                            pressed: backBtn.pressed
                            color: backBtn.resolvedIconColor
                        }
                    }

                    IconButton {
                        id: forwardBtn
                        objectName: "peekForwardButton"
                        implicitWidth: 28
                        implicitHeight: 28
                        buttonRadius: 7
                        enabled: peekWin.canGoForward
                        onClicked: {
                            peekForwardIcon.impulse()
                            if (peekWin.activeWebView)
                                peekWin.activeWebView.goForward()
                        }

                        AnimatedNavArrow {
                            id: peekForwardIcon
                            objectName: "peekForwardButtonIcon"
                            direction: "forward"
                            enabled: forwardBtn.enabled
                            hovered: forwardBtn.hovered
                            pressed: forwardBtn.pressed
                            color: forwardBtn.resolvedIconColor
                        }
                    }

                    IconButton {
                        id: reloadBtn
                        objectName: "peekReloadButton"
                        implicitWidth: 28
                        implicitHeight: 28
                        buttonRadius: 7
                        enabled: peekWin.activeWebView !== null
                        onClicked: {
                            if (!peekWin.activeWebView)
                                return
                            if (peekWin.isLoading) {
                                peekWin.activeWebView.stopLoading()
                            } else {
                                peekReloadIcon.impulse()
                                peekWin.activeWebView.reload()
                            }
                        }

                        AnimatedReloadIcon {
                            id: peekReloadIcon
                            objectName: "peekReloadButtonIcon"
                            loading: peekWin.isLoading
                            hovered: reloadBtn.hovered
                            pressed: reloadBtn.pressed
                            color: reloadBtn.resolvedIconColor
                        }
                    }
                }

                // Center interactive URL / Host Pill (28 px tall, radius 8)
                Rectangle {
                    id: peekUrlPill
                    objectName: "peekUrlPill"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    Layout.alignment: Qt.AlignVCenter
                    radius: 8
                    color: peekWin.urlBarFocused
                        ? Theme.fillStrong
                        : (urlPillMouse.containsMouse ? Theme.fillUrlHover : Theme.fillMuted)
                    border.width: Theme.borderWidth
                    border.color: peekWin.urlBarFocused
                        ? Theme.withA(Theme.workspaceAccent, 0.58)
                        : (urlPillMouse.containsMouse ? Theme.strokeHover : Theme.stroke)

                    Behavior on color {
                        enabled: Motion.scale > 0.0
                        ColorAnimation {
                            duration: Motion.fast
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }

                    // Idle host + title display
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 6
                        opacity: peekWin.urlBarFocused ? 0.0 : 1.0
                        visible: opacity > 0.001

                        Behavior on opacity {
                            enabled: Motion.scale > 0.0
                            OpacityAnimator {
                                duration: Motion.fast
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        WonderIcon {
                            visible: peekWin.isSettingsMode
                            name: "settings"
                            opticalSize: 16
                            color: Theme.iconSecondary
                        }

                        WonderIcon {
                            visible: peekWin.isInsecure && peekWin.currentUrl.length > 0
                            name: "warning"
                            opticalSize: 16
                            color: Theme.inkA(0.55)
                        }

                        Text {
                            id: hostText
                            objectName: "peekHostLabel"
                            text: peekWin.hostLabel.length > 0 ? peekWin.hostLabel : peekWin.searchPlaceholder
                            color: peekWin.hostLabel.length > 0 ? Theme.textPrimary : Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: 12
                            font.weight: peekWin.hostLabel.length > 0 ? Theme.fontWeightSemiBold : Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                            Layout.maximumWidth: peekUrlPill.width * 0.48
                        }

                        Text {
                            visible: peekWin.hostLabel.length > 0 && peekWin.currentTitle.length > 0 && peekWin.currentTitle !== peekWin.hostLabel
                            text: "\u00B7"
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: 12
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        Text {
                            id: pageTitleText
                            objectName: "peekTitleLabel"
                            visible: peekWin.hostLabel.length > 0 && peekWin.currentTitle.length > 0 && peekWin.currentTitle !== peekWin.hostLabel
                            Layout.fillWidth: true
                            text: peekWin.currentTitle
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: 12
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

                        Item {
                            Layout.fillWidth: !pageTitleText.visible
                        }
                    }

                    MouseArea {
                        id: urlPillMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: !peekWin.urlBarFocused
                        cursorShape: Qt.IBeamCursor
                        onClicked: peekWin.focusUrlBar()
                    }

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        visible: peekWin.urlBarFocused && peekUrlInput.text.length === 0
                        text: peekWin.searchPlaceholder
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    TextInput {
                        id: peekUrlInput
                        objectName: "peekUrlInput"
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.textPrimary
                        selectionColor: Theme.workspaceAccent
                        selectedTextColor: Theme.accentText
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                        clip: true
                        selectByMouse: true
                        opacity: peekWin.urlBarFocused ? 1.0 : 0.0
                        text: peekWin.editableUrl

                        Behavior on opacity {
                            enabled: Motion.scale > 0.0
                            OpacityAnimator {
                                duration: Motion.fast
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        onActiveFocusChanged: {
                            if (activeFocus) {
                                text = peekWin.editableUrl
                                selectAll()
                            } else {
                                text = peekWin.editableUrl
                            }
                        }

                        onAccepted: {
                            var target = text.trim()
                            if (target.length > 0)
                                peekWin.navigateTo(target)
                            else
                                peekWin.blurUrlBarToCanvas()
                        }

                        Keys.onEscapePressed: {
                            peekWin.blurUrlBarToCanvas()
                        }
                    }

                    Connections {
                        target: peekWin
                        function onCurrentUrlChanged() {
                            if (!peekUrlInput.activeFocus)
                                peekUrlInput.text = peekWin.editableUrl
                        }
                    }
                }

                // Right actions: Copy URL · Promote to <Space> (+ Space Picker Chevron) · Close (x)
                Row {
                    spacing: 4
                    Layout.alignment: Qt.AlignVCenter

                    // RAV-305: the other open Mini Ravels
                    MiniRavelButton {
                        id: miniRavelNumber
                        objectName: "peekMiniRavelButton"
                        width: 38
                        height: 28
                        radius: 7
                        visible: count >= (peekWin.miniRavelId >= 0 ? 2 : 1)
                        miniRavels: peekWin.miniRavels
                        currentId: peekWin.miniRavelId
                        inMiniRavel: true
                    }

                    // Copy URL button with checkmark feedback
                    Rectangle {
                        id: copyUrlBtn
                        objectName: "peekCopyUrlButton"
                        width: peekWin.copiedFeedback ? Math.max(28, copiedRow.implicitWidth + 14) : 28
                        height: 28
                        radius: 7
                        color: peekWin.copiedFeedback
                            ? Theme.withA(Theme.workspaceAccent, 0.24)
                            : (copyMouse.pressed
                                ? Theme.fillPressed
                                : (copyMouse.containsMouse ? Theme.fillButtonHover : "transparent"))
                        border.width: peekWin.copiedFeedback ? 1 : 0
                        border.color: Theme.withA(Theme.workspaceAccent, 0.50)

                        Row {
                            id: copiedRow
                            anchors.centerIn: parent
                            spacing: 4

                            AnimatedCopyIcon {
                                id: peekCopyIcon
                                objectName: "peekCopyButtonIcon"
                                anchors.verticalCenter: parent.verticalCenter
                                copied: peekWin.copiedFeedback
                                hovered: copyMouse.containsMouse
                                pressed: copyMouse.pressed
                                color: Theme.iconPrimary
                                copiedColor: Theme.workspaceAccent
                            }

                            Text {
                                visible: peekWin.copiedFeedback
                                anchors.verticalCenter: parent.verticalCenter
                                text: qsTr("Copied")
                                color: Theme.textPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: 11
                                font.weight: Theme.fontWeightMedium
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }

                        MouseArea {
                            id: copyMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: peekWin.currentUrl.length > 0
                            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: peekWin.copyCurrentUrl()
                        }
                    }

                    // Promote to Space pill (+ optional Space picker chevron if > 1 Space)
                    Rectangle {
                        id: promotePill
                        objectName: "peekPromoteButton"
                        height: 28
                        width: promoteRow.implicitWidth
                        radius: 7
                        color: Theme.withA(peekWin.activeSpaceAccent,
                            promoteMouse.pressed ? 0.34 : (promoteMouse.containsMouse ? 0.26 : 0.18))
                        border.width: 1
                        border.color: Theme.withA(peekWin.activeSpaceAccent, 0.50)

                        Row {
                            id: promoteRow
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom

                            Item {
                                id: promoteMainAction
                                objectName: "peekPromoteAction"
                                width: promoteContent.implicitWidth + 16
                                height: parent.height

                                Row {
                                    id: promoteContent
                                    anchors.centerIn: parent
                                    spacing: 6

                                    Rectangle {
                                        width: 7
                                        height: 7
                                        radius: 3.5
                                        anchors.verticalCenter: parent.verticalCenter
                                        color: peekWin.activeSpaceAccent
                                    }

                                    Text {
                                        id: promoteLabel
                                        objectName: "peekPromoteLabel"
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: qsTr("Open in %1").arg(peekWin.activeSpaceName)
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 11
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                }

                                MouseArea {
                                    id: promoteMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: peekWin.promoteToSpace(peekWin.activeSpaceId)
                                }
                            }

                            // Divider + Space picker chevron when > 1 Space exists
                            Rectangle {
                                visible: peekWorkspacesModel.count > 1
                                width: 1
                                height: 14
                                anchors.verticalCenter: parent.verticalCenter
                                color: Theme.withA(peekWin.activeSpaceAccent, 0.35)
                            }

                            Item {
                                id: spacePickerBtn
                                objectName: "peekSpacePickerButton"
                                visible: peekWorkspacesModel.count > 1
                                width: 22
                                height: parent.height

                                Rectangle {
                                    anchors.fill: parent
                                    anchors.margins: 1
                                    radius: 6
                                    color: pickerBtnMouse.containsMouse || peekWin.spacePickerOpen
                                        ? Theme.withA(peekWin.activeSpaceAccent, 0.26)
                                        : "transparent"
                                }

                                WonderIcon {
                                    anchors.centerIn: parent
                                    name: "chevron-down"
                                    opticalSize: 16
                                    color: Theme.textSecondary
                                    rotation: peekWin.spacePickerOpen ? 180 : 0

                                    Behavior on rotation {
                                        RotationAnimator {
                                            duration: Motion.base
                                            easing.type: Easing.BezierSpline
                                            easing.bezierCurve: Motion.easeInOutCurve
                                        }
                                    }
                                }

                                MouseArea {
                                    id: pickerBtnMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onExited: peekWin._spacePickerClosedOnTogglePress = false
                                    onClicked: {
                                        if (peekWin._spacePickerClosedOnTogglePress) {
                                            peekWin._spacePickerClosedOnTogglePress = false
                                            return
                                        }
                                        peekWin.spacePickerOpen = !peekWin.spacePickerOpen
                                    }
                                }
                            }
                        }
                    }

                    // Close (x) button
                    IconButton {
                        id: closeBtn
                        objectName: "peekCloseButton"
                        implicitWidth: 28
                        implicitHeight: 28
                        buttonRadius: 7
                        iconName: "close"
                        hoverFillColor: Qt.rgba(0.95, 0.35, 0.35, 0.24)
                        pressedFillColor: Qt.rgba(0.95, 0.35, 0.35, 0.38)
                        onClicked: peekWin.dismissPeek()
                    }
                }
            }
        }

        // ---- Inset Zero-Copy Live Web Canvas (6 px inset, 10 px corner radius) ----
        Item {
            id: peekCanvasContainer
            objectName: "peekCanvasContainer"
            property bool problemCardEverShown: false
            readonly property bool pageProblem: Boolean(peekWin.peekActive
                && peekWin.internalPage === ""
                && peekWin.activeWebView
                && (peekWin.activeWebView.crashed || peekWin.activeWebView.unresponsive))
            onPageProblemChanged: {
                if (pageProblem)
                    problemCardEverShown = true
            }
            Connections {
                target: peekWin
                function onPeekActiveChanged() {
                    if (!peekWin.peekActive)
                        peekCanvasContainer.problemCardEverShown = false
                }
            }
            anchors.top: topBar.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: 6
            anchors.rightMargin: 6
            anchors.bottomMargin: 6
            z: 10

            Rectangle {
                id: peekCanvasBackdrop
                objectName: "peekCanvasBackdrop"
                anchors.fill: parent
                radius: Theme.canvasRadius
                color: Theme.canvasBackdrop
            }

            // The page's last picture, shown only while this window eases out after the page itself
            // has moved into the main window (RAV-192). It sits under the live page until then.
            Loader {
                id: pageSnapshotLoader
                anchors.fill: parent
                active: peekWin.visible && !peekWin.isSettingsMode && (peekWin.activeWebView !== null || peekWin._pageFrozen)
                sourceComponent: Component {
                    ShaderEffectSource {
                        objectName: "miniRavelPageSnapshot"
                        sourceItem: peekPageHost
                        live: !peekWin._pageFrozen
                        hideSource: false
                    }
                }
            }

            // Mini Ravel's own page, or a tab's page while it is shown here (WebCanvasFrame moves it in).
            Item {
                id: peekPageHost
                objectName: "peekPageHost"
                anchors.fill: parent
                onChildrenChanged: {
                    if (peekWin.hostingTab)
                        peekWin.syncHostedTabView()
                }

                Loader {
                    id: webViewLoader
                    objectName: "peekWebViewLoader"
                    anchors.fill: parent
                    active: peekWin.peekActive && !peekWin._showsTab && peekWin.internalPage === "" && peekWin._launchInitialUrl.length > 0
                    sourceComponent: peekWebViewComponent
                }
            }

            Loader {
                id: peekStartPageLoader
                objectName: "peekStartPageLoader"
                anchors.fill: parent
                z: 11
                active: peekWin.peekActive && !peekWin._showsTab && peekWin.internalPage === "" && peekWin._launchInitialUrl.length === 0
                sourceComponent: Component {
                    StartPage {
                        objectName: "peekStartPage"
                        compact: true
                        cornerRadius: Theme.canvasRadius
                        tabManager: peekWin.tabManager
                        onUrlSubmitted: function(rawUrl) {
                            peekWin.navigateTo(rawUrl)
                        }
                        onEscapePressed: peekWin.dismissPeek()
                        Component.onCompleted: Qt.callLater(function() { focusSearch(false) })
                    }
                }
            }

            PermissionPromptBar {
                id: peekPasteConfirmBar
                objectName: "peekPasteConfirmBar"
                visible: Boolean(peekWin.activeWebView && peekWin.activeWebView.pasteConfirmationPending)
                compact: true
                anchors.top: parent.top
                anchors.topMargin: Theme.spaceSm
                anchors.horizontalCenter: parent.horizontalCenter
                iconName: "copy"
                message: qsTr("Allow this page to read your clipboard?")
                allowText: qsTr("Allow Paste")
                denyText: qsTr("Deny")
                onAllowClicked: {
                    if (peekWin.activeWebView)
                        peekWin.activeWebView.answerPasteConfirmation(true)
                }
                onDenyClicked: {
                    if (peekWin.activeWebView)
                        peekWin.activeWebView.answerPasteConfirmation(false)
                }
            }

            // RAV-57 M6: the Peek page's "wants to download multiple files" prompt.
            PermissionPromptBar {
                id: peekDownloadPromptBar
                objectName: "peekDownloadPromptBar"
                visible: peekWin.downloadPromptVisible
                compact: true
                anchors.top: parent.top
                anchors.topMargin: Theme.spaceSm + (peekPasteConfirmBar.visible ? peekPasteConfirmBar.height + Theme.spaceSm : 0)
                anchors.horizontalCenter: parent.horizontalCenter
                iconName: "download"
                subject: peekWin.downloadPromptSubject(peekWin.downloadPrompt.site)
                message: peekWin.downloadPromptMessage(peekWin.downloadPrompt.count, peekWin.downloadPrompt.more)
                allowText: qsTr("Allow")
                denyText: qsTr("Block")
                subjectObjectName: "peekDownloadPromptSite"
                onAllowClicked: {
                    if (peekWin.activeWebView)
                        DownloadGuard.answerPrompt(peekWin.activeWebView, true)
                }
                onDenyClicked: {
                    if (peekWin.activeWebView)
                        DownloadGuard.answerPrompt(peekWin.activeWebView, false)
                }
            }

            PermissionPromptBar {
                id: peekDownloadNoticeBar
                objectName: "peekDownloadNoticeBar"
                visible: peekWin.downloadNoticeVisible
                compact: true
                anchors.top: parent.top
                anchors.topMargin: Theme.spaceSm + (peekPasteConfirmBar.visible ? peekPasteConfirmBar.height + Theme.spaceSm : 0)
                anchors.horizontalCenter: parent.horizontalCenter
                iconName: "download"
                message: peekWin.downloadNoticeMessage(peekWin.downloadPrompt.notice, peekWin.downloadPrompt.noticeFiles)
                allowText: qsTr("OK")
                denyText: ""
                onAllowClicked: {
                    if (peekWin.activeWebView)
                        DownloadGuard.dismissNotice(peekWin.activeWebView)
                }
            }

            PermissionPromptBar {
                id: peekBeforeUnloadBar
                objectName: "peekBeforeUnloadBar"
                visible: Boolean(peekWin.activeWebView && peekWin.activeWebView.beforeUnloadPending)
                compact: true
                anchors.top: parent.top
                anchors.topMargin: Theme.spaceSm
                    + (peekPasteConfirmBar.visible ? peekPasteConfirmBar.height + Theme.spaceSm : 0)
                    + ((peekDownloadPromptBar.visible || peekDownloadNoticeBar.visible) ? peekDownloadPromptBar.height + Theme.spaceSm : 0)
                anchors.horizontalCenter: parent.horizontalCenter
                iconName: "warning"
                emphasizeDeny: true
                message: qsTr("This page has changes that may not be saved.")
                allowText: qsTr("Leave")
                denyText: qsTr("Stay")
                messageObjectName: "peekBeforeUnloadMessage"
                allowObjectName: "peekBeforeUnloadLeaveButton"
                denyObjectName: "peekBeforeUnloadStayButton"
                onAllowClicked: {
                    if (peekWin.activeWebView)
                        peekWin.activeWebView.answerBeforeUnload(true)
                }
                onDenyClicked: {
                    if (peekWin.activeWebView)
                        peekWin.activeWebView.answerBeforeUnload(false)
                }
            }

            Loader {
                id: settingsLoader
                objectName: "peekSettingsLoader"
                anchors.fill: parent
                z: 12
                active: peekWin.peekActive && peekWin.internalPage === "settings"
                sourceComponent: Component {
                    SettingsPage {
                        objectName: "peekSettingsPage"
                        tabManager: peekWin.tabManager
                        tabId: -1
                        section: peekWin.internalSection.length > 0 ? peekWin.internalSection : "general"
                        hostMode: "peek"
                        paneActive: true
                        cornerRadius: Theme.canvasRadius
                        onSectionChangedByUser: function(nextSec) {
                            peekWin.internalSection = nextSec
                        }
                    }
                }
            }

            Component {
                id: peekWebViewComponent
                RavelWebViewItem {
                    id: peekWebView
                    objectName: "peekWebView"
                    anchors.fill: parent
                    initialUrl: peekWin._launchInitialUrl
                    skipInitialStartPage: peekWin._launchInitialUrl.length > 0
                    edgeFillColor: Theme.canvasBackdrop
                    cornerRadius: Theme.canvasRadius
                    workspaceProfileKey: peekWin.tabManager
                        ? peekWin.tabManager.profileKeyForWorkspace(peekWin.resolvedSpaceId)
                        : "space-default"
                    workspaceId: peekWin.resolvedSpaceId
                    privateSession: peekWin.peekPrivateSession
                    essentialTab: peekWin.peekFromEssential
                    Component.onCompleted: {
                        if (peekWin.tabManager && peekWin.tabManager.registerPeekWebView)
                            peekWin.tabManager.registerPeekWebView(peekWebView, peekWin.resolvedSpaceId, peekWin.peekPrivateSession)
                    }
                    Component.onDestruction: {
                        if (peekWin.tabManager && peekWin.tabManager.clearPeekWebView)
                            peekWin.tabManager.clearPeekWebView(peekWebView)
                    }
                    overlayCovered: peekWin.pageCovered && usesWaylandSubsurface
                    onContextMenuRequested: function(ctx) {
                        peekWin.openPeekContextMenu(peekWebView, ctx)
                    }
                    // Vim keys stay out of the page while its select list, prompt, or crash card is up.
                    vimInputBlocked: peekWin.pageInputBlocked
                    onSelectDropdownChanged: peekSelectPopup.syncFromView(peekWebView)
                    onBeforeUnloadRequested: {
                        if (peekWin._pendingCloseAction.length > 0) {
                            peekWin._pendingClosePromptShowing = true
                            peekCloseTimeoutTimer.stop()
                            peekWin.raise()
                            peekWin.requestActivate()
                        }
                    }
                    onBeforeUnloadAnswered: function(leave) {
                        if (peekWin._pendingCloseAction.length === 0)
                            return
                        if (!leave) {
                            peekWin.cancelPendingPeekCloseAndNotify()
                        } else {
                            peekWin._pendingClosePromptShowing = false
                            peekCloseTimeoutTimer.interval = peekWin.closeTimeoutMs
                            peekCloseTimeoutTimer.restart()
                        }
                    }
                    onBeforeUnloadDismissed: {
                        if (peekWin._pendingCloseAction.length > 0)
                            peekWin.cancelPendingPeekCloseAndNotify()
                    }
                    onCloseRequested: {
                        Qt.callLater(function() {
                            if (peekWin.peekActive)
                                peekWin.finishPendingCloseAction(false)
                        })
                    }
                    onCrashStateChanged: {
                        if (peekWebView.crashed && peekWin._pendingCloseAction.length > 0)
                            peekWin.finishPendingCloseAction(false)
                    }
                }
            }

            // RAV-144: shared crash / memory / hang card in Mini Ravel, matching the main window.
            Loader {
                id: peekPageProblemLoader
                anchors.fill: parent
                z: 14
                active: peekCanvasContainer.problemCardEverShown
                    && Boolean(peekWin.activeWebView)
                    && peekWin.peekActive
                    && peekWin.internalPage === ""
                sourceComponent: Component {
                    PageProblemCard {
                        objectName: "peekPageProblemCard"
                        webView: peekWin.activeWebView
                        cornerRadius: Theme.canvasRadius
                        visible: (showing || opacity > 0.01) && peekWin.peekActive && peekWin.internalPage === ""
                    }
                }
            }

            // Thin LoadingLine at top edge of the Peek web canvas
            LoadingLine {
                id: peekLoadingLine
                objectName: "peekLoadingLine"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                z: 15
                isLoading: peekWin.isLoading
                loadProgress: peekWin.loadProgress
            }

            // Link hover preview pill at bottom-left of Peek web canvas
            Rectangle {
                id: peekHoverPill
                objectName: "peekHoverPreviewPill"
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.leftMargin: Theme.spaceSm
                anchors.bottomMargin: Theme.spaceSm
                z: 18
                height: Theme.rowHeight - Theme.spaceXs
                width: Math.min(peekHoverText.implicitWidth + Theme.spaceMd, Math.max(24, parent.width - Theme.spaceMd))
                radius: Theme.radiusSm
                color: Theme.popover
                border.width: Theme.borderWidth
                border.color: Theme.popoverStroke
                visible: peekWin.hoveredUrl.length > 0 && peekWin.presentationMode !== "wayland-dmabuf"

                Text {
                    id: peekHoverText
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: Theme.spaceSm
                    anchors.rightMargin: Theme.spaceSm
                    text: peekWin.hoveredUrl
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideMiddle
                }
            }

            // Crisp non-interactive canvas framing rim
            Rectangle {
                id: peekCanvasRim
                objectName: "peekCanvasRim"
                anchors.fill: parent
                z: 20
                radius: Theme.canvasRadius
                color: "transparent"
                border.width: Theme.borderWidth
                border.color: Theme.canvasRim
                enabled: false
            }
        }

        // Subtle outer glass rim (non-interactive; omitted on tiling WMs where the compositor owns outer rounding & border)
        Rectangle {
            id: peekWindowOuterRim
            objectName: "peekWindowOuterRim"
            anchors.fill: parent
            z: 120
            visible: !RavelConfig.tilingDesktop
            radius: peekFrame.radius
            color: "transparent"
            border.width: 1
            border.color: Theme.dark ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(0, 0, 0, 0.14)
            enabled: false
        }

        // ---- Frameless Wayland edge & corner resize handles ----
        MouseArea {
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.leftMargin: 12; anchors.rightMargin: 12; height: 5; z: 130
            cursorShape: Qt.SizeVerCursor
            onPressed: peekWin.startSystemResize(Qt.TopEdge)
        }
        MouseArea {
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.leftMargin: 12; anchors.rightMargin: 12; height: 5; z: 130
            cursorShape: Qt.SizeVerCursor
            onPressed: peekWin.startSystemResize(Qt.BottomEdge)
        }
        MouseArea {
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.left: parent.left
            anchors.topMargin: 12; anchors.bottomMargin: 12; width: 5; z: 130
            cursorShape: Qt.SizeHorCursor
            onPressed: peekWin.startSystemResize(Qt.LeftEdge)
        }
        MouseArea {
            anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.right: parent.right
            anchors.topMargin: 12; anchors.bottomMargin: 12; width: 5; z: 130
            cursorShape: Qt.SizeHorCursor
            onPressed: peekWin.startSystemResize(Qt.RightEdge)
        }
        MouseArea {
            anchors.left: parent.left; anchors.top: parent.top; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeFDiagCursor
            onPressed: peekWin.startSystemResize(Qt.TopEdge | Qt.LeftEdge)
        }
        MouseArea {
            anchors.right: parent.right; anchors.top: parent.top; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeBDiagCursor
            onPressed: peekWin.startSystemResize(Qt.TopEdge | Qt.RightEdge)
        }
        MouseArea {
            anchors.left: parent.left; anchors.bottom: parent.bottom; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeBDiagCursor
            onPressed: peekWin.startSystemResize(Qt.BottomEdge | Qt.LeftEdge)
        }
        MouseArea {
            anchors.right: parent.right; anchors.bottom: parent.bottom; width: 12; height: 12; z: 131
            cursorShape: Qt.SizeFDiagCursor
            onPressed: peekWin.startSystemResize(Qt.BottomEdge | Qt.RightEdge)
        }
    }

    property var _peekContextMenuData: null
    property Item _peekContextMenuView: null

    function _isHttpUrl(raw) {
        if (!raw)
            return false
        if (peekWin.tabManager && peekWin.tabManager.isWebNavigableUrl)
            return peekWin.tabManager.isWebNavigableUrl(String(raw))
        var lower = String(raw).trim().toLowerCase()
        return lower.indexOf("http://") === 0 || lower.indexOf("https://") === 0
    }

    function openPeekContextMenu(webView, ctx) {
        if (!webView || !ctx)
            return
        var items = []
        function pushSep() {
            if (items.length > 0 && !items[items.length - 1].separator)
                items.push({ separator: true })
        }

        var linkUrl = String(ctx.linkUrl || "").trim()
        var imageUrl = String(ctx.imageUrl || "").trim()
        var mediaUrl = String(ctx.mediaUrl || "").trim()
        var pageUrl = String(ctx.pageUrl || "").trim()
        var selectedText = String(ctx.selectedText || "")
        var cleanSelection = RavelConfig.normalizeSearchQuery(selectedText)
        var hasSelection = Boolean(ctx.hasSelection)
        var hasSearchableSelection = (ctx.hasSelection === undefined ? selectedText.length > 0 : hasSelection) && cleanSelection.length > 0
        var selectionWebUrl = hasSearchableSelection ? RavelConfig.extractNavigableWebUrl(selectedText) : ""
        var openAddressLabel = selectionWebUrl.length > 0 ? RavelConfig.formatOpenAddressLabel(selectionWebUrl, 28) : ""

        if (hasSearchableSelection) {
            items.push({
                id: "web:search-selection",
                label: RavelConfig.searchActionLabel(cleanSelection, 24)
            })
            if (RavelConfig.peekEnabled) {
                items.push({
                    id: "web:search-selection-peek",
                    label: qsTr("Search in Mini Ravel")
                })
            }
            if (openAddressLabel.length > 0) {
                items.push({
                    id: "web:open-selection-url",
                    label: openAddressLabel
                })
            }
            pushSep()
        }

        if (linkUrl.length > 0) {
            if (_isHttpUrl(linkUrl))
                items.push({ id: "web:open-link-new-tab", label: qsTr("Open Link in New Tab") })
            items.push({ id: "web:copy-link", label: qsTr("Copy Link Address") })
            pushSep()
        }
        if (imageUrl.length > 0) {
            if (_isHttpUrl(imageUrl))
                items.push({ id: "web:open-image-new-tab", label: qsTr("Open Image in New Tab") })
            if (Boolean(ctx.imageCanBeCopied))
                items.push({ id: "web:copy-image", label: qsTr("Copy Image") })
            items.push({ id: "web:copy-image-address", label: qsTr("Copy Image Address") })
            pushSep()
        }
        if (Boolean(ctx.isVideo) || mediaUrl.length > 0) {
            items.push({ id: "web:media-toggle-play", label: Boolean(ctx.mediaPlaying) ? qsTr("Pause") : qsTr("Play") })
            items.push({ id: "web:media-toggle-mute", label: Boolean(ctx.mediaMuted) ? qsTr("Unmute") : qsTr("Mute") })
            pushSep()
        }
        if (Boolean(ctx.isEditable)) {
            items.push({ id: "web:cut-selection", label: qsTr("Cut"), shortcut: "Ctrl+X", enabled: hasSelection })
            items.push({ id: "web:copy-selection", label: qsTr("Copy"), shortcut: "Ctrl+C", enabled: hasSelection })
            items.push({ id: "web:paste", label: qsTr("Paste"), shortcut: "Ctrl+V" })
            items.push({ id: "web:paste-plain-text", label: qsTr("Paste as Plain Text"), shortcut: "Ctrl+Shift+V" })
            items.push({ id: "web:select-all", label: qsTr("Select All"), shortcut: "Ctrl+A" })
            pushSep()
        } else if (hasSelection) {
            items.push({ id: "web:copy-selection", label: qsTr("Copy"), shortcut: "Ctrl+C" })
            pushSep()
        }
        if (!hasSearchableSelection) {
            items.push({ id: "web:back", label: qsTr("Back"), enabled: Boolean(ctx.canGoBack) })
            items.push({ id: "web:forward", label: qsTr("Forward"), enabled: Boolean(ctx.canGoForward) })
            items.push({ id: "web:reload", label: qsTr("Reload") })
            if (_isHttpUrl(pageUrl)) {
                items.push({ id: "web:open-fallback", label: qsTr("Open in Fallback Browser"), shortcut: "Ctrl+Shift+F" })
            }
        }
        var matched = ContextActionsManager.matchingActions(ctx)
        if (matched && matched.length > 0) {
            pushSep()
            for (var i = 0; i < matched.length; ++i) {
                var act = matched[i]
                var actId = String(act.id || "")
                if (actId.length > 0)
                    items.push({ id: "action:" + actId, label: String(act.label || actId) })
            }
        }
        while (items.length > 0 && items[items.length - 1].separator)
            items.pop()
        _peekContextMenuView = webView
        _peekContextMenuData = ctx
        peekWebContextMenu.menuItems = items
        peekWebContextMenu.openAt(webView, Number(ctx.x || 0), Number(ctx.y || 0))
    }

    function handlePeekContextMenuAction(actionId) {
        var ctx = peekWin._peekContextMenuData
        var view = peekWin._peekContextMenuView
        if (!ctx)
            return
        var linkUrl = String(ctx.linkUrl || "").trim()
        var imageUrl = String(ctx.imageUrl || "").trim()
        var pageUrl = String(ctx.pageUrl || "").trim()
        var selectedText = String(ctx.selectedText || "")
        if (actionId === "web:search-selection") {
            var searchUrl = RavelConfig.searchUrlForQuery(selectedText)
            if (searchUrl.length === 0)
                return
            if (peekWin.mainWindow && peekWin.mainWindow.openUrlFromPeekInMainWindow)
                peekWin.mainWindow.openUrlFromPeekInMainWindow(searchUrl)
            else if (peekWin.tabManager)
                peekWin.tabManager.createTabInWorkspace(peekWin.activeSpaceId, searchUrl, true)
        } else if (actionId === "web:search-selection-peek") {
            var peekSearchUrl = RavelConfig.searchUrlForQuery(selectedText)
            if (peekSearchUrl.length > 0)
                peekWin.navigateTo(peekSearchUrl)
        } else if (actionId === "web:open-selection-url") {
            var navUrl = RavelConfig.extractNavigableWebUrl(selectedText)
            if (navUrl.length === 0 || !peekWin._isHttpUrl(navUrl))
                return
            if (peekWin.mainWindow && peekWin.mainWindow.openUrlFromPeekInMainWindow)
                peekWin.mainWindow.openUrlFromPeekInMainWindow(navUrl)
            else if (peekWin.tabManager)
                peekWin.tabManager.createTabInWorkspace(peekWin.activeSpaceId, navUrl, true)
        } else if (actionId === "web:open-link-new-tab") {
            if (!peekWin._isHttpUrl(linkUrl))
                return
            if (peekWin.mainWindow && peekWin.mainWindow.openUrlFromPeekInMainWindow)
                peekWin.mainWindow.openUrlFromPeekInMainWindow(linkUrl)
            else if (peekWin.tabManager)
                peekWin.tabManager.openUrlFromSource(linkUrl, false, peekWin.tabManager.activeTabId, false)
        } else if (actionId === "web:copy-link" && peekWin.tabManager && linkUrl.length > 0) {
            peekWin.tabManager.copyTextToClipboard(linkUrl)
        } else if (actionId === "web:open-image-new-tab") {
            if (!peekWin._isHttpUrl(imageUrl))
                return
            if (peekWin.mainWindow && peekWin.mainWindow.openUrlFromPeekInMainWindow)
                peekWin.mainWindow.openUrlFromPeekInMainWindow(imageUrl)
            else if (peekWin.tabManager)
                peekWin.tabManager.openUrlFromSource(imageUrl, false, peekWin.tabManager.activeTabId, false)
        } else if (actionId === "web:copy-image" && view && view.copyContextMenuImage) {
            view.copyContextMenuImage()
        } else if (actionId === "web:copy-image-address" && peekWin.tabManager && imageUrl.length > 0) {
            peekWin.tabManager.copyTextToClipboard(imageUrl)
        } else if (actionId === "web:media-toggle-play" && view && view.toggleContextMediaPlay) {
            view.toggleContextMediaPlay()
        } else if (actionId === "web:media-toggle-mute" && view && view.toggleContextMediaMute) {
            view.toggleContextMediaMute()
        } else if (actionId === "web:cut-selection" && view && view.cutSelection) {
            view.cutSelection()
        } else if (actionId === "web:copy-selection" && view && view.copySelection) {
            view.copySelection()
        } else if (actionId === "web:paste" && view && view.pasteFromClipboard) {
            view.pasteFromClipboard(false)
        } else if (actionId === "web:paste-plain-text" && view && view.pasteFromClipboard) {
            view.pasteFromClipboard(true)
        } else if (actionId === "web:select-all" && view && view.selectAll) {
            view.selectAll()
        } else if (actionId === "web:back" && view && view.goBack) {
            view.goBack()
        } else if (actionId === "web:forward" && view && view.goForward) {
            view.goForward()
        } else if (actionId === "web:reload" && view && view.reload) {
            view.reload()
        } else if (actionId === "web:open-fallback" && peekWin._isHttpUrl(pageUrl)) {
            FallbackLauncher.openInFallback(pageUrl)
        } else if (actionId.indexOf("action:") === 0) {
            var actId = actionId.slice("action:".length)
            var basePayload = {
                url: pageUrl,
                title: String(ctx.pageTitle || ""),
                link_url: linkUrl,
                link_text: String(ctx.linkText || ""),
                selection_text: String(ctx.selectedText || ""),
                selection_markdown: String(ctx.selectedText || ""),
                page_markdown: "",
                image_url: imageUrl,
                media_url: String(ctx.mediaUrl || "").trim(),
                space: peekWin.activeSpaceName,
                scopes: ctx.scopes || ["page"]
            }
            var needsDom = ContextActionsManager.actionNeedsDomExtraction(actId)
            var needsEmbedded = ContextActionsManager.actionNeedsJsonPayload(actId)
            if (needsDom && view && view.extractReadabilityPayload) {
                view.extractReadabilityPayload(function(extracted) {
                    if (extracted) {
                        if (extracted.selection_text && String(extracted.selection_text).length > 0)
                            basePayload.selection_text = String(extracted.selection_text)
                        if (extracted.selection_markdown && String(extracted.selection_markdown).length > 0)
                            basePayload.selection_markdown = String(extracted.selection_markdown)
                        if (extracted.page_markdown && String(extracted.page_markdown).length > 0)
                            basePayload.page_markdown = String(extracted.page_markdown)
                        if (extracted.link_text && String(extracted.link_text).length > 0 && basePayload.link_text.length === 0)
                            basePayload.link_text = String(extracted.link_text)
                        if (needsEmbedded && extracted.embedded && typeof extracted.embedded === "object")
                            basePayload.embedded = extracted.embedded
                    }
                    ContextActionsManager.executeAction(actId, basePayload)
                }, Number(ctx.x !== undefined ? ctx.x : -1), Number(ctx.y !== undefined ? ctx.y : -1), needsEmbedded)
            } else {
                ContextActionsManager.executeAction(actId, basePayload)
            }
        }
    }

    ToastBanner {
        id: noticeToast
        objectName: "miniRavelNotice"
        onPrimaryActionClicked: {
            noticeToast.dismiss()
            peekWin.miniRavels.undoClose()
        }
    }

    // The list of a web page's <select> (and an <input list>'s suggestions) in Peek.
    SelectPopup {
        id: peekSelectPopup
        objectName: "peekSelectPopup"
    }

    PopoverCard {
        id: spacePickerPopover
        objectName: "peekSpacePickerPopover"
        cardMinWidth: 210
        cardMaxWidth: 280
        onPopupAboutToShow: peekWin.spacePickerOpen = true
        onAboutToHide: {
            var dismissedOutside = !spacePickerPopover.closedByEscape
                && !spacePickerPopover.closedByAction
                && !spacePickerPopover.closedInternally
                && !spacePickerPopover._closedByHost
            peekWin._spacePickerClosedOnTogglePress = dismissedOutside && pickerBtnMouse.containsMouse
            peekWin.spacePickerOpen = false
        }
        onClosed: peekWin.spacePickerOpen = false
        onMenuItemTriggered: function(actionId) {
            if (actionId.indexOf("peek-space:") === 0) {
                peekWin.spacePickerOpen = false
                peekWin.promoteToSpace(actionId.slice("peek-space:".length))
            }
        }
    }

    PopoverCard {
        id: peekWebContextMenu
        objectName: "peekWebContextMenu"
        cardMinWidth: 216
        cardMaxWidth: 340
        onMenuItemTriggered: function(actionId) {
            peekWin.handlePeekContextMenuAction(actionId)
        }
    }
}
