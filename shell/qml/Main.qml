import "components/DisplayText.js" as DisplayText
import QtQuick
import Ravel.Shell
import "components"

Window {
    id: root
    readonly property var captureViews: webCanvas.captureViews

    SpaceMoveConfirmCard {
        id: boundaryCard
        tabManager: tabManager
        objectName: "boundaryCard"
    }
    Connections {
        target: tabManager
        function onWorkspaceMoveUndoChanged() {
            if (boundaryCard.pendingKind === "undo")
                boundaryCard.cancelMove()
        }
        function onBoundaryConfirmationRequested(operation, tid, destination) {
            boundaryCard.openForOperation(operation, tid, destination, windowContentLayer)
        }
    }

    property string initialUrl: ""
    property bool startInPeekMode: false
    property string initialPeekUrl: ""
    property bool sessionPersistenceEnabled: false
    property bool resetSession: false
    property bool initialShowOnboarding: false
    // This start shows only Mini Ravel (RAV-304). True until the main window opens, if it ever does.
    property bool onlyMiniRavel: false
    property bool welcomeWaits: false // a first run: the welcome comes with the main window

    readonly property bool isZeroChrome: RavelConfig.chromeMode === "none"
    property QtObject activeSidebarMenu: null
    readonly property Item popoverBackdropSource: windowContentLayer
    readonly property Item canvasBackdropSource: pageBackdropLayer
    readonly property var chromeHost: chromeHostLoader.item
    readonly property bool sidebarCollapsed: chromeHost && chromeHost.sidebarCollapsed !== undefined
        ? Boolean(chromeHost.sidebarCollapsed)
        : RavelConfig.sidebarCollapsed
    readonly property bool sidebarPeeking: chromeHost && chromeHost.sidebarPeeking !== undefined
        ? Boolean(chromeHost.sidebarPeeking)
        : false
    readonly property bool peekSurfaceVisible: chromeHost && chromeHost.peekSurfaceVisible !== undefined
        ? Boolean(chromeHost.peekSurfaceVisible)
        : false
    readonly property int sidebarWidth: chromeHost && chromeHost.sidebarWidth !== undefined
        ? Number(chromeHost.sidebarWidth)
        : RavelConfig.sidebarWidth
    readonly property bool canvasAnimating: chromeHost && chromeHost.canvasAnimating !== undefined
        ? Boolean(chromeHost.canvasAnimating)
        : false
    readonly property bool fullscreenAnimating: chromeHost && chromeHost.fullscreenAnimating !== undefined
        ? Boolean(chromeHost.fullscreenAnimating)
        : false
    readonly property bool isRightSidebar: RavelConfig.sidebarSide === "right"
    property bool browserFullscreen: false
    readonly property bool isHtmlFullscreen: tabManager.activeHtmlFullscreen
    readonly property bool isFullscreen: visibility === Window.FullScreen
    readonly property bool isAnyFullscreen: isFullscreen || isHtmlFullscreen
    readonly property bool isMaximized: visibility === Window.Maximized
    readonly property int fallbackInset: (isZeroChrome || isAnyFullscreen) ? 0 : Theme.canvasInset
    readonly property int fallbackRadius: (isZeroChrome || isAnyFullscreen) ? 0 : Theme.canvasRadius

    property int _preBrowserFullscreenVisibility: Window.Windowed
    property bool _preBrowserFullscreenSidebarCollapsed: false
    property bool _sawWindowFullScreenDuringBrowserFs: false
    property int _preHtmlFullscreenVisibility: Window.Windowed
    property bool _preHtmlFullscreenSidebarCollapsed: false
    property bool _htmlFullscreenWindowManaged: false
    property bool _sawWindowFullScreenDuringHtmlFs: false
    property bool _exitingFullscreenToTiled: false
    property int _tiledRestoreAttempts: 0
    property bool _windowCloseApproved: false

    Timer {
        id: fullscreenTiledRestoreTimer
        interval: 600
        repeat: false
        onTriggered: {
            root._exitingFullscreenToTiled = false
            root._tiledRestoreAttempts = 0
        }
    }

    width: Theme.windowDefaultWidth
    height: Theme.windowDefaultHeight
    minimumWidth: Theme.windowMinWidth
    minimumHeight: Theme.windowMinHeight
    // Decided once, at the start: the "Use Mini Ravel" switch must not open or hide this window later.
    visible: !startInPeekMode
    flags: Qt.Window | Qt.FramelessWindowHint
    color: isZeroChrome ? Theme.canvasBackdrop : "transparent"
    title: !tabManager.privateContext && tabManager.activeTitle.length > 0 ? (tabManager.activeTitle + " — Ravel") : qsTr("Ravel")

    RavelToolTipHost {}

    function setSidebarCollapsedAnimated(nextCollapsed) {
        if (chromeHost && chromeHost.setSidebarCollapsedAnimated)
            chromeHost.setSidebarCollapsedAnimated(nextCollapsed)
    }

    function openSidebarPeek(focusUrl) {
        if (chromeHost && chromeHost.openSidebarPeek)
            chromeHost.openSidebarPeek(focusUrl)
    }

    function dismissSidebarPeek() {
        if (chromeHost && chromeHost.dismissSidebarPeek)
            chromeHost.dismissSidebarPeek()
    }

    function openNewTabAndFocusUrl() {
        if (chromeHost && chromeHost.openNewTabAndFocusUrl)
            chromeHost.openNewTabAndFocusUrl()
    }

    function focusUrlBarAndReveal() {
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem)
            webCanvas.autofillPopupItem.closeInternally()
        if (root.isHtmlFullscreen)
            tabManager.exitActiveHtmlFullscreen()
        if (chromeHost && chromeHost.focusUrlBarAndReveal)
            chromeHost.focusUrlBarAndReveal()
    }

    // RAV-92: actual focus window (unlike Window.active, does not stay true when main has focus).
    readonly property bool peekWindowFocused: miniRavels.focused
    readonly property alias miniRavels: miniRavels // RAV-305

    // A link from another app. It opens in a Mini Ravel of its own, or brings the one that has it.
    function openLinkInMiniRavel(url) {
        if (!RavelConfig.peekEnabled)
            root.openExternalUrlInMainWindow(url)
        else
            miniRavels.openLink(url)
    }

    function openPeekWindow(url, focusUrl) {
        var isInternal = Boolean(tabManager && url && tabManager.internalPageForUrl
            && tabManager.internalPageForUrl(url).length > 0)
        var spaceId = (!isInternal && tabManager) ? tabManager.activeWorkspaceId : ""
        var isPrivate = Boolean(!isInternal && tabManager && spaceId.length > 0
            && tabManager.isWorkspaceSandboxed(spaceId))
        root.openPeekWindowForSpace(url, focusUrl, spaceId, isPrivate)
    }

    function openPeekWindowForSpace(url, focusUrl, sourceWorkspaceId, isPrivate) {
        var wantPrivate = Boolean(isPrivate)
        var spaceId = sourceWorkspaceId ? String(sourceWorkspaceId).trim() : ""
        var canPrivate = peekWindow.supportsPrivateSession && (!tabManager || tabManager.peekSupportsPrivate)
        if (!RavelConfig.peekEnabled || (wantPrivate && !canPrivate)) {
            if (url && url.length > 0) {
                if (spaceId.length > 0 && tabManager) {
                    peekWindow.standaloneMode = false
                    if (!root.visible)
                        root.visible = true
                    tabManager.createTabInWorkspace(spaceId, url.trim(), true)
                    root.raise()
                    root.requestActivate()
                } else {
                    openExternalUrlInMainWindow(url)
                }
            }
            return
        }
        if (commandPalette.activeOpen)
            commandPalette.openedPeekThisRun = true
        // The start page and Settings are not in the list.
        peekWindow.openPeekForSpace(url || "", Boolean(focusUrl), spaceId, wantPrivate)
    }

    function dismissPeekWindow() {
        peekWindow.dismissPeek()
    }

    function _openOrToggleSettings(section, toggle) {
        var sec = section ? String(section).trim() : ""
        VimHintController.dismiss()
        if (commandPalette.isOpen)
            commandPalette.closePalette()
        if (historyPopover.isOpen)
            historyPopover.closeHistory()
        if (webCanvas.webContextMenuOpen && webCanvas.webContextMenuPopup)
            webCanvas.webContextMenuPopup.closeInternally()
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem)
            webCanvas.autofillPopupItem.closeInternally()
        if (root.isHtmlFullscreen) {
            tabManager.exitActiveHtmlFullscreen()
            root.exitHtmlFullscreenUi(true)
        }
        if (root.isZeroChrome && RavelConfig.peekEnabled) {
            if (toggle && peekWindow.visible && peekWindow.internalPage === "settings" && sec.length === 0) {
                peekWindow.dismissPeek()
            } else {
                var targetUrl = tabManager.settingsUrlForRoute(sec)
                root.openPeekWindow(targetUrl, false)
            }
            return
        }
        if (toggle)
            tabManager.toggleSettings(sec)
        else
            tabManager.openSettings(sec)
    }

    function toggleSettings(section) {
        _openOrToggleSettings(section, true)
    }

    function openSettings(section) {
        _openOrToggleSettings(section, false)
    }

    function openSettingsTabInMain(section) {
        var sec = section ? String(section).trim() : ""
        if (root.isHtmlFullscreen) {
            tabManager.exitActiveHtmlFullscreen()
            root.exitHtmlFullscreenUi(true)
        }
        tabManager.openSettings(sec)
        if (!root.visible)
            root.visible = true
        root.raise()
        root.requestActivate()
    }

    function moveSettingsToPeek(tabId) {
        if (!RavelConfig.peekEnabled)
            return
        var sec = ""
        var row = tabManager.indexOfTab(tabId)
        if (row >= 0) {
            var idx = tabManager.index(row, 0)
            var tabUrl = String(tabManager.data(idx, TabManager.UrlRole) || "")
            sec = tabManager.internalSectionForUrl(tabUrl)
        }
        tabManager.closeTab(tabId)
        var targetUrl = tabManager.settingsUrlForRoute(sec)
        root.openPeekWindow(targetUrl, false)
    }

    function openActiveTabInFallback() {
        var activeUrl = tabManager ? String(tabManager.activeUrl || "").trim() : ""
        if (activeUrl.length === 0) {
            fallbackToast.showToast(qsTr("No web page open to launch in fallback browser."), false, "", "")
            return false
        }
        return FallbackLauncher.openInFallback(activeUrl, tabManager.isActiveContextSandboxed())
    }

    function triggerAutofill() {
        return webCanvas.triggerManualAutofill()
    }

    function openCommandPalette() {
        if (!PaletteProvider.builtinPaletteActive)
            return
        VimHintController.dismiss()
        if (webCanvas.webContextMenuOpen && webCanvas.webContextMenuPopup)
            webCanvas.webContextMenuPopup.closeInternally()
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem)
            webCanvas.autofillPopupItem.closeInternally()
        if (chromeHost && chromeHost.sidebarItem && chromeHost.sidebarItem.closeTransientPopovers)
            chromeHost.sidebarItem.closeTransientPopovers()
        if (root.isHtmlFullscreen) {
            tabManager.exitActiveHtmlFullscreen()
            root.exitHtmlFullscreenUi(true)
        }
        var selView = (tabManager && tabManager.activeInternalPage === "" && !tabManager.activeReaderOn)
            ? tabManager.activeWebView
            : null
        commandPalette.openPalette()
        if (selView && selView.requestSelectedText) {
            var reqEpoch = commandPalette.openEpoch
            selView.requestSelectedText(function(selectedText) {
                var clean = RavelConfig.normalizeSearchQuery(selectedText, 500)
                if (clean.length > 0)
                    commandPalette.prefillSelectionQuery(clean, reqEpoch)
            })
        }
    }

    function openAddressSearchBox() {
        VimHintController.dismiss()
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem)
            webCanvas.autofillPopupItem.closeInternally()
        if (chromeHost && chromeHost.sidebarItem && chromeHost.sidebarItem.closeTransientPopovers)
            chromeHost.sidebarItem.closeTransientPopovers()
        if (root.isHtmlFullscreen) {
            tabManager.exitActiveHtmlFullscreen()
            root.exitHtmlFullscreenUi(true)
        }
        commandPalette.openForAddress(tabManager)
    }

    function closeCommandPalette() {
        commandPalette.closePalette()
    }

    function toggleCommandPalette() {
        if (commandPalette.isOpen)
            commandPalette.closePalette()
        else
            openCommandPalette()
    }

    function openHistoryPopover() {
        VimHintController.dismiss()
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem)
            webCanvas.autofillPopupItem.closeInternally()
        if (chromeHost && chromeHost.sidebarItem && chromeHost.sidebarItem.closeTransientPopovers)
            chromeHost.sidebarItem.closeTransientPopovers()
        if (root.isHtmlFullscreen) {
            tabManager.exitActiveHtmlFullscreen()
            root.exitHtmlFullscreenUi(true)
        }
        if (commandPalette.isOpen)
            commandPalette.closePalette()
        historyPopover.openHistory()
    }

    function closeHistoryPopover() {
        historyPopover.closeHistory()
    }

    function toggleHistoryPopover() {
        if (historyPopover.isOpen)
            historyPopover.closeHistory()
        else
            openHistoryPopover()
    }

    // RAV-51 §2: Ctrl+F in a Settings tab focuses Settings search.
    signal settingsSearchFocusRequested(int tabId)

    function openFindBar() {
        if (tabManager && tabManager.activeInternalPage === "settings") {
            root.settingsSearchFocusRequested(tabManager.activeTabId)
            return
        }
        if (!tabManager || tabManager.activeInternalPage.length > 0)
            return
        if (tabManager.activeReaderOn) {
            tabManager.exitReaderMode(tabManager.activeTabId)
            Qt.callLater(function() {
                if (root && !root.mainWindowClosing)
                    root.openFindBar()
            })
            return
        }
        VimHintController.dismiss()
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem)
            webCanvas.autofillPopupItem.closeInternally()
        if (root.isHtmlFullscreen) {
            tabManager.exitActiveHtmlFullscreen()
            root.exitHtmlFullscreenUi(true)
        }
        webCanvas.openFindBar()
    }

    function closeFindBar() {
        webCanvas.closeFindBar(true)
    }

    function findNextInPage() {
        if (webCanvas.findBarOpen)
            webCanvas.findNext()
    }

    function findPreviousInPage() {
        if (webCanvas.findBarOpen)
            webCanvas.findPrevious()
    }

    function toggleReaderMode() {
        if (!tabManager)
            return false
        if (historyPopover.isOpen)
            historyPopover.closeHistory()
        if (commandPalette.isOpen)
            commandPalette.closePalette()
        return tabManager.toggleReaderModeActive()
    }

    function showReaderTextSizeToast() {
        actionToast.pendingPrimaryAction = ""
        actionToast.showToast(qsTr("Text size %1").arg(RavelConfig.readerFontSize), true, "", "", "")
    }

    function zoomInActiveTab() {
        if (!tabManager || tabManager.activeInternalPage.length > 0)
            return 1.0
        if (tabManager.activeReaderOn) {
            RavelConfig.stepReaderFontSize(1)
            showReaderTextSizeToast()
            return tabManager.activeZoomLevel
        }
        return tabManager.zoomInActive("shortcut")
    }

    function zoomOutActiveTab() {
        if (!tabManager || tabManager.activeInternalPage.length > 0)
            return 1.0
        if (tabManager.activeReaderOn) {
            RavelConfig.stepReaderFontSize(-1)
            showReaderTextSizeToast()
            return tabManager.activeZoomLevel
        }
        return tabManager.zoomOutActive("shortcut")
    }

    function resetZoomActiveTab() {
        if (!tabManager || tabManager.activeInternalPage.length > 0)
            return 1.0
        if (tabManager.activeReaderOn) {
            RavelConfig.setReaderFontSize(18)
            showReaderTextSizeToast()
            return tabManager.activeZoomLevel
        }
        return tabManager.resetZoomActive("shortcut")
    }

    function copyActiveUrlWithToast() {
        if (!tabManager)
            return false
        if (!tabManager.copyActiveUrl())
            return false
        actionToast.pendingPrimaryAction = ""
        actionToast.showToast(qsTr("Copied URL"), true, "", "", "check")
        return true
    }

    function showBoostCreatedToast(domain) {
        var dom = String(domain || "")
        if (dom.length === 0)
            return
        actionToast.pendingPrimaryAction = "open-boost:" + dom
        actionToast.pendingSecondaryAction = ""
        actionToast.showToast(qsTr("Created boost %1").arg(dom), true, qsTr("Open"), "", "check")
    }

    function showActionToast(message, isInfo) {
        var msg = String(message || "").trim()
        if (msg.length === 0)
            return
        actionToast.pendingPrimaryAction = ""
        actionToast.pendingSecondaryAction = ""
        actionToast.showToast(msg, Boolean(isInfo), "", "", "")
    }

    function _elideToastTitle(raw, maxLen) {
        var s = DisplayText.clean(raw).trim()
        if (s.length <= maxLen)
            return s
        return s.slice(0, Math.max(1, maxLen - 1)) + "\u2026"
    }

    function openExternalUrlInMainWindow(url) {
        peekWindow.standaloneMode = false
        if (!root.visible)
            root.visible = true
        if (url && url.trim().length > 0) {
            var shared = tabManager.defaultSharedWorkspaceId()
            if (!shared)
                return
            tabManager.createTabInWorkspace(shared, url.trim(), true)
        }
        root.raise()
        root.requestActivate()
    }

    function openUrlFromPeekInMainWindow(url, sourceSpaceId) {
        if (!url || !tabManager || !tabManager.isWebNavigableUrl(url))
            return -1
        var targetSpace = String(sourceSpaceId || "")
        if (!targetSpace || !tabManager.workspaceNameForId(targetSpace))
            return -1
        if (tabManager.openNewTabInMiniRavel(url.trim(), targetSpace))
            return -1
        peekWindow.standaloneMode = false
        if (!root.visible)
            root.visible = true
        var createdId = (targetSpace !== tabManager.activeWorkspaceId || tabManager.isWorkspaceSandboxed(targetSpace))
            ? tabManager.createTabInWorkspace(targetSpace, url.trim(), false)
            : tabManager.openUrlFromSource(url.trim(), false, tabManager.activeTabId, false)
        root.raise()
        root.requestActivate()
        return createdId
    }

    function sanitizePreFullscreenVisibility(vis) {
        // On tiling desktops (Hyprland/Sway/Niri), NEVER capture or restore Window.Maximized
        // (showMaximized sends xdg_toplevel::set_maximized which locks Hyprland into monocle mode
        // covering tiled sibling windows, RAV-24).
        if (RavelConfig.tilingDesktop)
            return Window.Windowed
        if (vis === Window.FullScreen)
            return Window.Windowed
        return vis
    }

    function restoreWindowVisibility(targetVis) {
        var tiling = RavelConfig.tilingDesktop
        if (targetVis === Window.FullScreen) {
            fullscreenTiledRestoreTimer.stop()
            root._exitingFullscreenToTiled = false
            root._tiledRestoreAttempts = 0
            if (root.visibility !== Window.FullScreen)
                root.showFullScreen()
        } else if (targetVis === Window.Maximized && !tiling) {
            fullscreenTiledRestoreTimer.stop()
            root._exitingFullscreenToTiled = false
            root._tiledRestoreAttempts = 0
            root.showMaximized()
        } else {
            // Explicitly strip both WindowFullScreen and WindowMaximized and guard against
            // asynchronous Hyprland fullscreen=2 -> fullscreen=1 (Maximized) bounces so tiling
            // WMs reliably settle back to normal tiled fullscreen=0 (RAV-24).
            if (tiling) {
                root._exitingFullscreenToTiled = true
                root._tiledRestoreAttempts = 0
                fullscreenTiledRestoreTimer.restart()
            } else {
                fullscreenTiledRestoreTimer.stop()
                root._exitingFullscreenToTiled = false
                root._tiledRestoreAttempts = 0
            }
            RavelConfig.ensureNormalTiledWindow(root)
        }
    }

    function enterHtmlFullscreenUi() {
        if (root._htmlFullscreenWindowManaged)
            return
        root._preHtmlFullscreenVisibility = root.browserFullscreen
            ? Window.FullScreen
            : root.sanitizePreFullscreenVisibility(root.visibility)
        root._preHtmlFullscreenSidebarCollapsed = root.sidebarCollapsed
        root._htmlFullscreenWindowManaged = true
        root._sawWindowFullScreenDuringHtmlFs = (root.visibility === Window.FullScreen)
        if (chromeHost) {
            if (chromeHost.zeroChromeBarOpen && chromeHost.closeZeroChromeCommandBar)
                chromeHost.closeZeroChromeCommandBar()
            if (chromeHost.sidebarDragActive && chromeHost.cancelActiveSidebarDrag)
                chromeHost.cancelActiveSidebarDrag()
            if (chromeHost.dismissSidebarPeek)
                chromeHost.dismissSidebarPeek()
        }
        fullscreenExitToast.showToast()
        if (root.visibility !== Window.FullScreen)
            root.showFullScreen()
        tabManager.focusActiveWebView()
    }

    function exitHtmlFullscreenUi(restoreWindow) {
        fullscreenExitToast.dismiss()
        if (!root._htmlFullscreenWindowManaged)
            return
        var targetVis = root._preHtmlFullscreenVisibility
        var restoreCollapsed = root._preHtmlFullscreenSidebarCollapsed
        root._htmlFullscreenWindowManaged = false
        root._sawWindowFullScreenDuringHtmlFs = false
        if (restoreWindow) {
            if (root.browserFullscreen)
                targetVis = Window.FullScreen
            else
                targetVis = root.sanitizePreFullscreenVisibility(targetVis)
            root.restoreWindowVisibility(targetVis)
        }
        if (chromeHost && chromeHost.setSidebarCollapsedForFullscreen)
            chromeHost.setSidebarCollapsedForFullscreen(restoreCollapsed)
        else if (chromeHost && chromeHost.setSidebarCollapsedTransient)
            chromeHost.setSidebarCollapsedTransient(restoreCollapsed)
    }

    function toggleBrowserFullscreen() {
        if (root.isHtmlFullscreen) {
            if (root.browserFullscreen) {
                root.browserFullscreen = false
                root._sawWindowFullScreenDuringBrowserFs = false
                root._preHtmlFullscreenVisibility = root.sanitizePreFullscreenVisibility(root._preBrowserFullscreenVisibility)
                root._preHtmlFullscreenSidebarCollapsed = root._preBrowserFullscreenSidebarCollapsed
            }
            tabManager.exitActiveHtmlFullscreen()
            return
        }

        if (root.browserFullscreen) {
            var targetVis = root.sanitizePreFullscreenVisibility(root._preBrowserFullscreenVisibility)
            var restoreCollapsed = root._preBrowserFullscreenSidebarCollapsed
            root.browserFullscreen = false
            root._sawWindowFullScreenDuringBrowserFs = false
            root.restoreWindowVisibility(targetVis)
            if (chromeHost && chromeHost.setSidebarCollapsedForFullscreen)
                chromeHost.setSidebarCollapsedForFullscreen(restoreCollapsed)
            else if (chromeHost && chromeHost.setSidebarCollapsedTransient)
                chromeHost.setSidebarCollapsedTransient(restoreCollapsed)
            return
        }

        if (root.visibility === Window.FullScreen) {
            root.restoreWindowVisibility(Window.Windowed)
            return
        }

        root._preBrowserFullscreenVisibility = root.sanitizePreFullscreenVisibility(root.visibility)
        root._preBrowserFullscreenSidebarCollapsed = root.sidebarCollapsed
        root.browserFullscreen = true
        root._sawWindowFullScreenDuringBrowserFs = false
        if (chromeHost && chromeHost.setSidebarCollapsedForFullscreen)
            chromeHost.setSidebarCollapsedForFullscreen(true)
        else if (chromeHost && chromeHost.setSidebarCollapsedTransient)
            chromeHost.setSidebarCollapsedTransient(true)
        root.showFullScreen()
    }

    onIsHtmlFullscreenChanged: {
        if (root.isHtmlFullscreen)
            root.enterHtmlFullscreenUi()
        else
            root.exitHtmlFullscreenUi(true)
    }

    onVisibilityChanged: {
        if (root.visibility === Window.FullScreen) {
            fullscreenTiledRestoreTimer.stop()
            root._exitingFullscreenToTiled = false
            root._tiledRestoreAttempts = 0
            if (root.isHtmlFullscreen)
                root._sawWindowFullScreenDuringHtmlFs = true
            if (root.browserFullscreen)
                root._sawWindowFullScreenDuringBrowserFs = true
            return
        }
        if (root.visibility === Window.Maximized
                && RavelConfig.tilingDesktop
                && root._exitingFullscreenToTiled
                && root._tiledRestoreAttempts < 3) {
            root._tiledRestoreAttempts += 1
            Qt.callLater(function() {
                if (root.visibility === Window.Maximized && RavelConfig.tilingDesktop && root._exitingFullscreenToTiled)
                    RavelConfig.ensureNormalTiledWindow(root)
            })
        }
        if (root.isHtmlFullscreen && root._sawWindowFullScreenDuringHtmlFs) {
            root._sawWindowFullScreenDuringHtmlFs = false
            var restoreCollapsed = root.browserFullscreen
                ? root._preBrowserFullscreenSidebarCollapsed
                : root._preHtmlFullscreenSidebarCollapsed
            root._htmlFullscreenWindowManaged = false
            root.browserFullscreen = false
            root._sawWindowFullScreenDuringBrowserFs = false
            fullscreenExitToast.dismiss()
            if (RavelConfig.tilingDesktop && root.visibility === Window.Maximized)
                root.restoreWindowVisibility(Window.Windowed)
            if (chromeHost && chromeHost.setSidebarCollapsedTransient)
                chromeHost.setSidebarCollapsedTransient(restoreCollapsed)
            tabManager.exitActiveHtmlFullscreen()
            return
        }
        if (root.browserFullscreen && root._sawWindowFullScreenDuringBrowserFs) {
            root._sawWindowFullScreenDuringBrowserFs = false
            root.browserFullscreen = false
            if (RavelConfig.tilingDesktop && root.visibility === Window.Maximized)
                root.restoreWindowVisibility(Window.Windowed)
            if (chromeHost && chromeHost.setSidebarCollapsedTransient)
                chromeHost.setSidebarCollapsedTransient(root._preBrowserFullscreenSidebarCollapsed)
        }
    }

    function isItemInside(item, ancestor) {
        var cur = item
        while (cur) {
            if (cur === ancestor)
                return true
            cur = cur.parent
        }
        return false
    }

    function isTextInputFocused() {
        var focused = root.activeFocusItem
        if (!focused || !focused.visible || !focused.enabled)
            return false
        return typeof focused.selectAll === "function" && focused.readOnly === false
    }

    function isFocusInSidebar() {
        var focused = root.activeFocusItem
        if (!focused || !chromeHost || !chromeHost.sidebarItem)
            return false
        return root.isItemInside(focused, chromeHost.sidebarItem)
    }

    function hasBlockingOverlayForPageFocus() {
        if (OnboardingManager.open || commandPalette.isOpen || historyPopover.isOpen)
            return true
        if (webCanvas.findBarOpen || webCanvas.webContextMenuOpen
                || webCanvas.autofillPopupOpen || webCanvas.selectPopupOpen)
            return true
        if (webCanvas.startPageItem && webCanvas.startPageItem.hasOpenOverlay)
            return true
        if (chromeHost) {
            if (chromeHost.zeroChromeBarOpen || chromeHost.sidebarSiteControlsOpen
                    || chromeHost.sidebarInteractiveOverlay || chromeHost.organizerOpen
                    || chromeHost.organizerHasOpenOverlay)
                return true
        }
        return false
    }

    function focusActivePageOrStartPage() {
        if (!tabManager)
            return
        if (tabManager.activeTabId >= 0) {
            tabManager.focusActiveWebView()
            return
        }
        if (tabManager.startPageState !== "none"
                && tabManager.startPageState !== "handoff"
                && RavelConfig.newTabPage !== "search-box"
                && webCanvas && webCanvas.focusStartPageSearch) {
            webCanvas.focusStartPageSearch(false)
        }
    }

    function restorePageFocusIfIdle(includeSidebar) {
        if (!root || !tabManager || root.mainWindowClosing || !root.visible || !root.active)
            return
        if (tabManager.activeTabId < 0
                && (tabManager.startPageState === "none"
                    || tabManager.startPageState === "handoff"
                    || RavelConfig.newTabPage === "search-box"))
            return
        if (root.hasBlockingOverlayForPageFocus())
            return
        if (root.isTextInputFocused())
            return
        var checkSidebar = (includeSidebar === undefined) ? true : Boolean(includeSidebar)
        var focused = root.activeFocusItem
        if (!focused || !focused.visible || !focused.enabled
                || focused === root.contentItem
                || (tabManager.activeTabId < 0 && (focused === webCanvas || focused === webCanvas.startPageItem))
                || (checkSidebar && root.isFocusInSidebar())) {
            root.focusActivePageOrStartPage()
        }
    }

    function restoreFocusAfterOverlayClosed(fromSidebarBackdrop) {
        if (!root || !tabManager || root.mainWindowClosing || !root.visible || !root.active)
            return
        if (root.hasBlockingOverlayForPageFocus())
            return
        if (tabManager.activeTabId >= 0) {
            if (!root.isTextInputFocused() || (Boolean(fromSidebarBackdrop) && root.isFocusInSidebar()))
                tabManager.focusActiveWebView()
            return
        }
        Qt.callLater(root.restorePageFocusIfIdle)
    }

    function canRenameFocusedSidebarGroup() {
        if (root.isZeroChrome || root.isAnyFullscreen || !chromeHost || !chromeHost.sidebarItem)
            return false
        if (root.sidebarCollapsed && !root.sidebarPeeking)
            return false
        if (chromeHost.sidebarUrlBarFocused || root.isTextInputFocused())
            return false
        if (root.hasBlockingOverlayForPageFocus())
            return false
        return chromeHost.sidebarHasRenameTarget
    }

    function renameFocusedSidebarGroup() {
        if (chromeHost && chromeHost.renameFocusedSidebarGroup)
            chromeHost.renameFocusedSidebarGroup()
    }

    function toggleOrganizer() {
        if (chromeHost && chromeHost.toggleOrganizer)
            chromeHost.toggleOrganizer()
    }

    function openActiveTabMoveMenu() {
        if (chromeHost && chromeHost.sidebarItem && chromeHost.sidebarItem.openActiveTabMoveMenu) {
            if (root.sidebarCollapsed && !root.sidebarPeeking && chromeHost.openSidebarPeek)
                chromeHost.openSidebarPeek(false)
            chromeHost.sidebarItem.openActiveTabMoveMenu()
        }
    }

    function dismissPageQuestion(answer) {
        const page = tabManager.activeWebView
        if (!page || page.pipHosted || !page.visible)
            return false
        if (page.pasteConfirmationPending) {
            if (answer) page.answerPasteConfirmation(false)
        } else if (DownloadGuard.promptCount(page) > 0) {
            if (answer) DownloadGuard.answerPrompt(page, false)
        } else if (DownloadGuard.noticeCount(page) > 0) {
            if (answer) DownloadGuard.dismissNotice(page)
        } else if (page.pageDialog.kind) {
            if (answer) page.answerPageDialog(false, "")
        } else {
            return false
        }
        return true
    }

    function canDismissActionToastOnEscape() {
        if (!actionToast.showing)
            return false
        if (root.isItemInside(root.activeFocusItem, actionToast))
            return true
        if (OnboardingManager.open)
            return false
        if (webCanvas.startPageItem && webCanvas.startPageItem.hasOpenOverlay)
            return false
        if (root.isTextInputFocused())
            return false
        if (chromeHost && (chromeHost.sidebarUrlBarFocused || chromeHost.sidebarHasOpenOverlay))
            return false
        return true
    }

    function hasEscapeAction() {
        if (root.dismissPageQuestion(false))
            return true
        if (webCanvas.pageDragActive)
            return true
        if (webCanvas.selectPopupOpen)
            return true
        if (webCanvas.beforeUnloadBarVisible)
            return true
        if (webCanvas.externalAppBarVisible)
            return true
        if (VimHintController.active)
            return true
        if (webCanvas.autofillPopupOpen)
            return true
        if (webCanvas.webContextMenuOpen)
            return true
        if (webCanvas.findBarOpen)
            return true
        if (historyPopover.isOpen)
            return true
        if (commandPalette.isOpen)
            return true
        if (tabManager.startPageState === "draft")
            return true
        if (tabManager.activeHtmlFullscreen)
            return true
        if (chromeHost) {
            if (chromeHost.zeroChromeBarOpen)
                return true
            if (chromeHost.sidebarSiteControlsOpen)
                return true
            if (chromeHost.sidebarDragActive)
                return true
            if (chromeHost.organizerHasOpenOverlay)
                return true
            if (chromeHost.organizerOpen)
                return true
            if (tabManager.activeReaderOn
                    && !chromeHost.sidebarUrlBarFocused
                    && root.isItemInside(root.activeFocusItem, webCanvas))
                return true
            if (!root.isZeroChrome && root.sidebarCollapsed && root.sidebarPeeking
                    && !chromeHost.sidebarUrlBarFocused && !chromeHost.sidebarHasOpenOverlay)
                return true
        }
        if (root.canDismissActionToastOnEscape())
            return true
        if (!chromeHost)
            return false
        return !root.isZeroChrome
            && !chromeHost.sidebarUrlBarFocused
            && !chromeHost.sidebarInteractiveOverlay
            && !root.isTextInputFocused()
            && root.isFocusInSidebar()
            && (tabManager.activeTabId >= 0 || tabManager.startPageState !== "none")
    }

    function handleEscapeAction() {
        // Resolve the foreground board before anything hidden underneath it.
        if (chromeHost && chromeHost.organizerOpen && !historyPopover.isOpen && !commandPalette.isOpen) {
            if (chromeHost.sidebarDragActive)
                chromeHost.cancelActiveSidebarDrag()
            else if (chromeHost.organizerHasOpenOverlay)
                chromeHost.closeOrganizerPopovers()
            else if (chromeHost.sidebarSiteControlsOpen)
                chromeHost.sidebarItem.dismissSiteControlsOnEscape()
            else
                chromeHost.closeOrganizer(false)
            return
        }
        if (webCanvas.pageDragActive) {
            webCanvas.cancelPageDrag()
            return
        }
        if (root.dismissPageQuestion(true))
            return
        if (webCanvas.selectPopupOpen && webCanvas.selectPopupItem) {
            webCanvas.selectPopupItem.dismissByKeyboard()
            return
        }
        if (webCanvas.beforeUnloadBarVisible && tabManager && tabManager.activeWebView) {
            tabManager.activeWebView.answerBeforeUnload(false)
            return
        }
        if (webCanvas.externalAppBarVisible && tabManager && tabManager.activeWebView) {
            tabManager.activeWebView.answerExternalAppPrompt(false, false)
            return
        }
        if (VimHintController.active) {
            VimHintController.dismiss()
            tabManager.focusActiveWebView()
            return
        }
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem) {
            webCanvas.autofillPopupItem.closedByEscape = true
            webCanvas.autofillPopupItem.close()
            tabManager.focusActiveWebView()
            return
        }
        if (webCanvas.webContextMenuOpen && webCanvas.webContextMenuPopup) {
            webCanvas.webContextMenuPopup.close()
            return
        }
        if (webCanvas.findBarOpen) {
            webCanvas.closeFindBar(true)
            return
        }
        if (historyPopover.isOpen) {
            historyPopover.closeHistory()
            return
        }
        if (commandPalette.isOpen) {
            commandPalette.closePalette()
            return
        }
        if (tabManager.startPageState === "draft") {
            tabManager.cancelDraft()
            return
        }
        if (tabManager.activeHtmlFullscreen) {
            tabManager.exitActiveHtmlFullscreen()
            return
        }
        if (chromeHost) {
            if (chromeHost.zeroChromeBarOpen) {
                chromeHost.closeZeroChromeCommandBar()
                return
            }
            if (chromeHost.sidebarSiteControlsOpen && chromeHost.sidebarItem && chromeHost.sidebarItem.dismissSiteControlsOnEscape) {
                chromeHost.sidebarItem.dismissSiteControlsOnEscape()
                return
            }
            if (chromeHost.sidebarDragActive) {
                chromeHost.cancelActiveSidebarDrag()
                return
            }
            if (tabManager.activeReaderOn
                    && !chromeHost.sidebarUrlBarFocused
                    && root.isItemInside(root.activeFocusItem, webCanvas)) {
                tabManager.exitReaderMode(tabManager.activeTabId)
                return
            }
            if (root.sidebarCollapsed && root.sidebarPeeking) {
                root.dismissSidebarPeek()
                root.restoreFocusAfterOverlayClosed()
                return
            }
        }
        if (root.canDismissActionToastOnEscape()) {
            var toastFocused = root.isItemInside(root.activeFocusItem, actionToast)
            actionToast.dismiss()
            if (toastFocused)
                root.restoreFocusAfterOverlayClosed()
            return
        }
        if (!chromeHost)
            return
        if (root.isFocusInSidebar() && !root.isTextInputFocused()
                && (tabManager.activeTabId >= 0 || tabManager.startPageState !== "none")) {
            root.restoreFocusAfterOverlayClosed()
        }
    }

    TabManager {
        id: tabManager
        objectName: "tabManager"
        onlyMiniRavel: root.onlyMiniRavel
        onOpenInPeekRequested: function(url, focusUrl) {
            root.openPeekWindow(url, focusUrl)
        }
        onOpenInPeekForSpaceRequested: function(url, focusUrl, workspaceId, isPrivate) {
            root.openPeekWindowForSpace(url, focusUrl, workspaceId, isPrivate)
        }
        onMoveTabToMiniRavelRequested: function(tabId) {
            // With Mini Ravel switched off, the page just shows in its own tab.
            if (RavelConfig.peekEnabled)
                miniRavels.openTab(tabId)
            else
                tabManager.activateTab(tabId)
        }
        onInternalPageFocusRequested: function(tabId) {
            Qt.callLater(function() { webCanvas.focusInternalPage(tabId) })
        }
        onReaderFocusRequested: function(tabId) {
            Qt.callLater(function() { webCanvas.focusReader(tabId) })
        }
        onReaderUnavailable: function(tabId, reason) {
            actionToast.pendingPrimaryAction = ""
            if (reason === "not-article")
                actionToast.showToast(qsTr("Reader Mode isn't available for this page"), true, "", "", "")
            else if (reason === "timeout")
                actionToast.showToast(qsTr("This page took too long to prepare for Reader Mode"), true, "", "", "")
            else
                actionToast.showToast(qsTr("Couldn't open Reader Mode on this page"), true, "", "", "")
        }
        onProblemReportOpened: root.openExternalUrlInMainWindow("")
        onInternalPageErrorToast: function(message) {
            chromeToast.showMessage(message)
        }
        onTabsMovedToWorkspace: function(workspaceId, tabIds, title, crossedBoundary) {
            var destName = tabManager.workspaceNameForId(workspaceId) || workspaceId
            var isFolder = (tabManager.lastWorkspaceMoveKind === "group")
            var count = (tabIds && tabIds.length !== undefined) ? Number(tabIds.length) : 0
            var leadId = count > 0 ? Number(tabIds[0]) : -1
            var line1 = ""
            if (isFolder) {
                line1 = DisplayText.format(qsTr("Moved folder \u201C%1\u201D to %2"), root._elideToastTitle(title || qsTr("Folder"), 32), destName)
            } else if (count > 1) {
                line1 = qsTr("Moved %n tabs to %1", "", count).arg(destName)
            } else {
                line1 = DisplayText.format(qsTr("Moved \u201C%1\u201D to %2"), root._elideToastTitle(title || qsTr("Tab"), 32), destName)
            }
            var fullMsg = crossedBoundary
                ? (line1 + "\n" + qsTr("It will reopen without the old Space's cookies."))
                : line1
            actionToast.pendingPrimaryAction = "undo-space-move"
            actionToast.pendingSecondaryAction = "go-space-move:" + workspaceId + ":" + leadId
            actionToast.showToast(fullMsg, true, qsTr("Undo"), qsTr("Go"), "")
        }
        onSessionBoundaryUnloaded: function(tabId, fromSandboxed) {
            actionToast.pendingPrimaryAction = ""
            actionToast.pendingSecondaryAction = ""
            var msg = fromSandboxed
                ? qsTr("Opened from a Space with separate logins \u2014 reopens without them when you click it.")
                : qsTr("Moved to a Space with separate logins \u2014 reopens without yours when you click it.")
            actionToast.showToast(msg, true, "", "", "")
        }
        onActiveTabChanged: Qt.callLater(root.restorePageFocusIfIdle)
        onActiveWorkspaceChanged: Qt.callLater(root.restorePageFocusIfIdle)
        onTabClosed: Qt.callLater(root.restorePageFocusIfIdle)
        onStartPageStateChanged: {
            if (tabManager.startPageState === "resting" || tabManager.startPageState === "draft")
                Qt.callLater(root.restorePageFocusIfIdle)
        }
    }

    // Ensure keyboard focus never stays stranded after navigation/load finishes or overlay dismissal.
    // On background/page load finish, preserve intentional Tab focus inside the sidebar (RAV-74 review nit 2).
    Connections {
        target: tabManager.activeWebView
        ignoreUnknownSignals: true
        function onLoadFinished() {
            Qt.callLater(function() { root.restorePageFocusIfIdle(false) })
        }
        function onPointerPressed() {
            if (root.chromeHost && root.chromeHost.clearClickedSidebarRenameTarget)
                root.chromeHost.clearClickedSidebarRenameTarget()
        }
    }

    Connections {
        target: root.chromeHost
        ignoreUnknownSignals: true
        function onSidebarInteractiveOverlayChanged() {
            if (root.chromeHost && !root.chromeHost.sidebarInteractiveOverlay)
                Qt.callLater(root.restorePageFocusIfIdle)
        }
        function onOrganizerHasOpenOverlayChanged() {
            if (root.chromeHost && !root.chromeHost.organizerHasOpenOverlay)
                Qt.callLater(root.restorePageFocusIfIdle)
        }
    }

    Connections {
        target: webCanvas
        ignoreUnknownSignals: true
        function onWebContextMenuOpenChanged() {
            if (!webCanvas.webContextMenuOpen)
                Qt.callLater(root.restorePageFocusIfIdle)
        }
    }

    MediaController {
        id: mediaController
        objectName: "mediaController"
        tabManager: tabManager
        onRaiseWindowRequested: {
            root.raise()
            root.requestActivate()
        }
    }

    MprisService {
        id: mprisService
        objectName: "mprisService"
        mediaController: mediaController
    }

    PipGeometryStore {
        id: pipGeometryStore
        objectName: "pipGeometryStore"
        persistenceEnabled: root.sessionPersistenceEnabled
    }

    PeekGeometryStore {
        id: peekGeometryStore
        objectName: "peekGeometryStore"
        persistenceEnabled: root.sessionPersistenceEnabled
    }

    SitePrefsStore {
        id: sitePrefsStore
        objectName: "sitePrefsStore"
        persistenceEnabled: root.sessionPersistenceEnabled
        tabManager: tabManager
    }

    property bool mainWindowClosing: false

    onVisibleChanged: {
        if (visible) {
            root.mainWindowClosing = false
            root.becomeFullRavel()
        }
    }

    Binding {
        target: DownloadsManager
        property: "finishBeforeRavelEnds"
        value: root.onlyMiniRavel
    }

    Connections {
        target: ExternalProtocolHandler
        function onRevocationSaveFailed(message) {
            actionToast.pendingPrimaryAction = ""
            actionToast.pendingSecondaryAction = ""
            actionToast.showToast(message, false, "", "", "error")
        }
    }

    // The main window opens after a start with only Mini Ravel: from here on it is a full start.
    function becomeFullRavel() {
        if (!root.onlyMiniRavel)
            return
        root.onlyMiniRavel = false
        peekWindow.standaloneMode = false
        tabManager.leaveSavedSessionAlone(false)
        root.showStartNotices()
        if (root.welcomeWaits)
            OnboardingManager.show()
        // Later, because whoever opened the window may be about to show a page of its own in it.
        Qt.callLater(function() { tabManager.loadActiveTabLeftAsleep() })
    }

    function showStartNotices() {
        if (Chrome.lastError.length > 0)
            chromeToast.showMessage(Chrome.lastError)
        if (tabManager.sessionNotice.length > 0) {
            actionToast.pendingPrimaryAction = ""
            actionToast.pendingSecondaryAction = ""
            actionToast.showToast(tabManager.sessionNotice, true, "", "", "info")
            tabManager.clearSessionNotice()
        } else {
            root.showLocalReviews()
        }
    }

    property string lastLocalReview: ""
    function showLocalReviews() {
        const pending = RavelConfig.localReviews()
        const signature = pending.map(item => item.token).join(",")
        if (signature === root.lastLocalReview)
            return
        root.lastLocalReview = signature
        if (pending.length === 0)
            return
        const first = pending[0]
        const message = first.notice ? first.text : qsTr("Changes from your settings files need approval before they can run.")
        actionToast.pendingPrimaryAction = "open-rules"
        actionToast.pendingSecondaryAction = ""
        actionToast.showToast(message, true, qsTr("Review"), "", "info")
    }

    PipWindow {
        id: pipWindow
        mediaController: mediaController
        geometryStore: pipGeometryStore
        mainWindow: root
        mainWindowClosing: root.mainWindowClosing
    }

    PeekWindow {
        id: peekWindow
        tabManager: tabManager
        geometryStore: peekGeometryStore
        mainWindow: root
        mainWindowClosing: root.mainWindowClosing
        standaloneMode: root.startInPeekMode
        miniRavels: miniRavels
        onPageMovedToTab: function(tabId) {
            webCanvas.settlePageIn(tabId)
        }
    }

    MiniRavels {
        id: miniRavels
        objectName: "miniRavels"
        tabManager: tabManager
        primary: peekWindow
        mainWindow: root
        onlyMiniRavel: root.onlyMiniRavel
        windowComponent: Component {
            PeekWindow {
                tabManager: miniRavels.tabManager
                geometryStore: peekGeometryStore
                mainWindow: root
                mainWindowClosing: root.mainWindowClosing
                miniRavels: root.miniRavels
                onPageMovedToTab: function(tabId) {
                    webCanvas.settlePageIn(tabId)
                }
            }
        }
        property int sidebarUndo: 0
        onUndoEnded: {
            sidebarUndo = 0
            if (actionToast.pendingPrimaryAction === "undo-close-mini-ravels") {
                actionToast.pendingPrimaryAction = ""
                actionToast.dismiss()
            }
        }
        onNoticeRequested: function(text, batch) {
            sidebarUndo = batch
            actionToast.pendingPrimaryAction = batch ? "undo-close-mini-ravels" : ""
            actionToast.pendingSecondaryAction = ""
            actionToast.showToast(text, true, batch ? qsTr("Undo") : "", "", "", batch ? 10000 : 6000)
        }
    }

    onClosing: function(close) {
        if (!root._windowCloseApproved) {
            if (peekWindow.visible && peekWindow.needsLiveBeforeUnloadCheck()) {
                close.accepted = false
                peekWindow.requestCloseForMainQuit()
                return
            }
            if (tabManager && !tabManager.prepareWindowClose()) {
                close.accepted = false
                return
            }
        }
        root._windowCloseApproved = false
        root.mainWindowClosing = true
        BrowserImportService.closeActiveFileDialog()
        if (webCanvas.autofillPopupOpen && webCanvas.autofillPopupItem)
            webCanvas.autofillPopupItem.closeInternally()
        if (webCanvas.webContextMenuOpen && webCanvas.webContextMenuPopup)
            webCanvas.webContextMenuPopup.closeInternally()
        TabLifecycleManager.thawAllAndShutdown()
        DownloadsManager.detachFromWebApplication()
        DownloadGuard.detachFromWebApplication()
        ExternalProtocolHandler.detachFromWebApplication()
        mediaController.exitPip(false)
        tabManager.keepMiniRavelPageForRestart()
        miniRavels.closeWindowsForQuit()
        if (peekWindow.peekActive) {
            peekWindow.completeDismissPeek(Boolean(!peekWindow.isSettingsMode
                && peekWindow.activeWebView
                && peekWindow.activeWebView.hasLivePage()))
        } else {
            peekWindow.teardownWebView()
        }
        if (root.sessionPersistenceEnabled) {
            pipGeometryStore.saveNow()
            peekGeometryStore.saveNow()
            sitePrefsStore.saveNow()
            HistoryStore.saveNow()
        }
        pipWindow.close()
        peekWindow.close()
        close.accepted = true
        if (!root.onlyMiniRavel)
            Qt.callLater(Qt.quit)
    }

    Component.onDestruction: {
        TabLifecycleManager.thawAllAndShutdown()
        DownloadsManager.detachFromWebApplication()
        DownloadGuard.detachFromWebApplication()
        ExternalProtocolHandler.detachFromWebApplication()
        mediaController.exitPip(false)
        peekWindow.teardownWebView()
    }

    // Bind Theme.workspaceAccent dynamically so switching Spaces smoothly cross-fades glass tint,
    // loading line, focus ring, and active tile rings (§4.3, RAV-76 item 4). During a live finger
    // swipe, the tint tracks swipe progress 1:1 and settles on Motion.springPager on release.
    Binding {
        target: Theme
        property: "workspaceAccentImmediate"
        value: Boolean(chromeHostLoader.item && chromeHostLoader.item.sidebarSwipeTintActive)
    }
    Binding {
        target: Theme
        property: "workspaceAccent"
        value: tabManager.activeWorkspaceAccent
    }
    Binding {
        target: Theme
        property: "workspaceAccentAnimated"
        value: (chromeHostLoader.item && chromeHostLoader.item.sidebarSwipeTintActive)
            ? chromeHostLoader.item.sidebarSwipeTintColor
            : tabManager.activeWorkspaceAccent
    }

    Component.onCompleted: {
        HistoryStore.persistenceEnabled = root.sessionPersistenceEnabled
        if (root.sessionPersistenceEnabled) {
            pipGeometryStore.load()
            peekGeometryStore.load()
            sitePrefsStore.load()
            HistoryStore.load()
        }
        tabManager.bindToWebApplication()
        DownloadsManager.attachToWebApplication()
        DownloadGuard.tabManager = tabManager
        DownloadGuard.sitePrefsStore = sitePrefsStore
        DownloadGuard.attachToWebApplication()
        ExternalProtocolHandler.tabManager = tabManager
        ExternalProtocolHandler.sitePrefsStore = sitePrefsStore
        ExternalProtocolHandler.attachToWebApplication()
        HistoryStore.bindTabManager(tabManager)
        BoostsManager.bindTabManager(tabManager)
        VimHintController.bindTabManager(tabManager)
        BrowserImportService.bindTabManager(tabManager)
        TabLifecycleManager.bind(tabManager, mediaController)
        PaletteProvider.bind(tabManager, RavelConfig, TabLifecycleManager, FallbackLauncher, null, HistoryStore)
        var restored = false
        var startPeek = root.startInPeekMode
        if (root.sessionPersistenceEnabled && !root.resetSession)
            restored = tabManager.loadSession(startPeek || root.initialUrl.length > 0)
        if (!startPeek) {
            if (restored) {
                if (root.initialUrl.length > 0)
                    tabManager.createTab(root.initialUrl, true)
            } else if (root.initialUrl.length > 0) {
                tabManager.createTab(root.initialUrl, true)
            } else {
                tabManager.enterRestingStartPage(true)
            }
        } else {
            root.onlyMiniRavel = true
            if (!restored)
                tabManager.enterRestingStartPage(true)
            if (root.sessionPersistenceEnabled && !root.resetSession)
                tabManager.leaveSavedSessionAlone(true)
        }
        if (root.sessionPersistenceEnabled) {
            tabManager.setAutoSaveEnabled(true)
            if (root.resetSession)
                tabManager.saveSessionNow()
        }
        if (startPeek) {
            peekWindow.standaloneMode = true
            var startIsInternal = Boolean(tabManager && root.initialPeekUrl
                && tabManager.internalPageForUrl && tabManager.internalPageForUrl(root.initialPeekUrl).length > 0)
            var startSpaceId = (!startIsInternal && tabManager) ? tabManager.activeWorkspaceId : ""
            var startPrivate = Boolean(!startIsInternal && tabManager && startSpaceId.length > 0
                && tabManager.isWorkspaceSandboxed(startSpaceId))
            if (root.initialPeekUrl.length > 0 && !startIsInternal)
                miniRavels.openLink(root.initialPeekUrl)
            else
                peekWindow.openPeekForSpace(root.initialPeekUrl, root.initialPeekUrl.length === 0, startSpaceId, startPrivate)
        }
        if (!startPeek)
            root.showStartNotices()
        if (root.initialShowOnboarding)
            OnboardingManager.show()
    }

    // Global keyboard shortcuts active in ALL chrome modes ("sidebar" and "none", §6.1 & §6.3)
    CoreShortcuts {
        id: coreShortcuts
        objectName: "coreShortcuts"
        targetRoot: root
        tabManager: tabManager
        mediaController: mediaController
    }

    // Unified content layer sitting beneath Overlay.overlay popups so PopoverCard,
    // StackPopover, and BottomStrip popups can capture creamy frosted-glass backdrop
    // over both the live web page and the docked sidebar with zero ShaderEffectSource recursion.
    Item {
        id: windowContentLayer
        objectName: "windowContentLayer"
        anchors.fill: parent
        z: 0
        opacity: welcomeLoader.item && welcomeLoader.item.coversBrowser ? 0 : 1 // not drawn under the welcome

        // Backdrop + persistent WebCanvasFrame layer captured by ChromeHost overlays
        // (floating peek sidebar & ZeroChromeCommandBar) without self-recursion.
        Item {
            id: pageBackdropLayer
            objectName: "pageBackdropLayer"
            anchors.fill: parent
            z: 0

            // Window backdrop sits beneath the persistent WebCanvasFrame (z: 0).
            // Opaque canvasBackdrop in Zero-Chrome (§6.3), glass + Space tint in sidebar mode (§1.2).
            Rectangle {
                id: windowBackdrop
                objectName: "windowBackdrop"
                anchors.fill: parent
                z: 0
                color: root.isZeroChrome ? Theme.canvasBackdrop : Theme.glass

                Rectangle {
                    anchors.fill: parent
                    visible: !root.isZeroChrome
                    color: Theme.workspaceTint
                }
            }

            // Single persistent WebCanvasFrame owned directly by Main.qml (outside chromeHostLoader, z: 10).
            // Hot-reloading ChromeHost.qml never destroys WebCanvasFrame or live RavelWebViewItem tabs (M1).
            StartPageController {
                id: mainStartPageController
                objectName: "startPageController"
                tabManager: tabManager
                windowKey: "main"
                isPrimaryWindow: true
            }

            WebCanvasFrame {
                id: webCanvas
                objectName: "webCanvasFrame"
                z: 10
                tabManager: tabManager
                startPageController: mainStartPageController
                mediaController: mediaController
                pipVideoHost: pipWindow.videoHost
                pipControlsVisible: pipWindow.controlsVisible
                pipTransitioning: pipWindow.pipSurfaceTransitioning
                pipCornerRadius: pipWindow.effectiveCornerRadius
                pipTransitionExiting: pipWindow.pipTransitionExiting
                pipTransitionTabId: pipWindow.transitionPipTabId
                miniRavels: root.miniRavels
                inset: chromeHost && chromeHost.effectiveInset !== undefined ? Number(chromeHost.effectiveInset) : root.fallbackInset
                cornerRadius: chromeHost && chromeHost.effectiveRadius !== undefined ? Number(chromeHost.effectiveRadius) : root.fallbackRadius
                rimVisible: chromeHost && chromeHost.canvasRimVisible !== undefined ? Boolean(chromeHost.canvasRimVisible) : (!root.isZeroChrome && !root.isAnyFullscreen)
                rimOpacity: chromeHost && chromeHost.canvasRimOpacity !== undefined ? Number(chromeHost.canvasRimOpacity) : (rimVisible ? 1.0 : 0.0)
                fullscreenAnimating: root.fullscreenAnimating
                viewportLocked: root.canvasAnimating || root.fullscreenAnimating
                resizeThrottleActive: chromeHost && chromeHost.sidebarResizing !== undefined ? Boolean(chromeHost.sidebarResizing) : false
                sidebarPeeking: root.sidebarPeeking
                sidebarHasOpenOverlay: chromeHost && chromeHost.canvasHasOpenOverlay !== undefined ? Boolean(chromeHost.canvasHasOpenOverlay) : false
                externalOverlayOpen: commandPalette.isOpen || historyPopover.isOpen || OnboardingManager.open
                    || fullscreenExitToast.visible || fallbackToast.visible || actionToast.visible || chromeToast.visible
                    || backgroundCapture.visible
                welcomeIconTravels: Boolean(welcomeLoader.item && welcomeLoader.item.iconTravels)
                zoomIndicatorVisible: zoomIndicator.visible
                onMoveSettingsToPeekRequested: function(tid) {
                    root.moveSettingsToPeek(tid)
                }
                onWebContextToastRequested: function(message, isInfo) {
                    actionToast.pendingPrimaryAction = ""
                    actionToast.showToast(message, Boolean(isInfo), "", "", "")
                }

                x: chromeHost && chromeHost.canvasTargetX !== undefined
                    ? Number(chromeHost.canvasTargetX)
                    : ((root.isZeroChrome || root.isHtmlFullscreen) ? 0 : (root.isRightSidebar ? root.fallbackInset : (root.sidebarCollapsed ? root.fallbackInset : root.sidebarWidth)))
                y: chromeHost && chromeHost.canvasTargetY !== undefined
                    ? Number(chromeHost.canvasTargetY)
                    : root.fallbackInset
                width: chromeHost && chromeHost.canvasTargetWidth !== undefined
                    ? Number(chromeHost.canvasTargetWidth)
                    : ((root.isZeroChrome || root.isHtmlFullscreen) ? Math.max(2, root.width) : Math.max(2, root.width - (root.sidebarCollapsed ? (2 * root.fallbackInset) : (root.sidebarWidth + root.fallbackInset))))
                height: chromeHost && chromeHost.canvasTargetHeight !== undefined
                    ? Number(chromeHost.canvasTargetHeight)
                    : Math.max(2, root.height - 2 * root.fallbackInset)

                Behavior on inset {
                    enabled: root.fullscreenAnimating && !root.isZeroChrome && Motion.scale > 0
                    NumberAnimation {
                        id: webCanvasInsetAnim
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                        onRunningChanged: {
                            if (!running && chromeHost && chromeHost.notifyCanvasAnimationSettled)
                                chromeHost.notifyCanvasAnimationSettled()
                        }
                    }
                }

                Behavior on cornerRadius {
                    enabled: root.fullscreenAnimating && !root.isZeroChrome && Motion.scale > 0
                    NumberAnimation {
                        id: webCanvasRadiusAnim
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                        onRunningChanged: {
                            if (!running && chromeHost && chromeHost.notifyCanvasAnimationSettled)
                                chromeHost.notifyCanvasAnimationSettled()
                        }
                    }
                }

                Behavior on rimOpacity {
                    enabled: root.fullscreenAnimating && !root.isZeroChrome && Motion.scale > 0
                    NumberAnimation {
                        id: webCanvasRimAnim
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                        onRunningChanged: {
                            if (!running && chromeHost && chromeHost.notifyCanvasAnimationSettled)
                                chromeHost.notifyCanvasAnimationSettled()
                        }
                    }
                }

                Behavior on x {
                    enabled: (root.canvasAnimating || root.fullscreenAnimating) && !root.isZeroChrome && Motion.scale > 0
                    NumberAnimation {
                        id: webCanvasXAnim
                        duration: chromeHost && chromeHost.canvasAnimDuration !== undefined
                            ? Number(chromeHost.canvasAnimDuration)
                            : (root.sidebarCollapsed ? Motion.sidebarCollapse : Motion.sidebarExpand)
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: chromeHost && chromeHost.canvasAnimCurve !== undefined
                            ? chromeHost.canvasAnimCurve
                            : (root.sidebarCollapsed ? Motion.easeInOutCurve : Motion.easeOutCurve)
                        onRunningChanged: {
                            if (!running && chromeHost && chromeHost.notifyCanvasAnimationSettled)
                                chromeHost.notifyCanvasAnimationSettled()
                        }
                    }
                }

                Behavior on y {
                    enabled: root.fullscreenAnimating && !root.isZeroChrome && Motion.scale > 0
                    NumberAnimation {
                        id: webCanvasYAnim
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                        onRunningChanged: {
                            if (!running && chromeHost && chromeHost.notifyCanvasAnimationSettled)
                                chromeHost.notifyCanvasAnimationSettled()
                        }
                    }
                }

                Behavior on width {
                    enabled: (root.canvasAnimating || root.fullscreenAnimating) && !root.isZeroChrome && Motion.scale > 0
                    NumberAnimation {
                        id: webCanvasWidthAnim
                        duration: chromeHost && chromeHost.canvasAnimDuration !== undefined
                            ? Number(chromeHost.canvasAnimDuration)
                            : (root.sidebarCollapsed ? Motion.sidebarCollapse : Motion.sidebarExpand)
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: chromeHost && chromeHost.canvasAnimCurve !== undefined
                            ? chromeHost.canvasAnimCurve
                            : (root.sidebarCollapsed ? Motion.easeInOutCurve : Motion.easeOutCurve)
                        onRunningChanged: {
                            if (!running && chromeHost && chromeHost.notifyCanvasAnimationSettled)
                                chromeHost.notifyCanvasAnimationSettled()
                        }
                    }
                }

                Behavior on height {
                    enabled: root.fullscreenAnimating && !root.isZeroChrome && Motion.scale > 0
                    NumberAnimation {
                        id: webCanvasHeightAnim
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                        onRunningChanged: {
                            if (!running && chromeHost && chromeHost.notifyCanvasAnimationSettled)
                                chromeHost.notifyCanvasAnimationSettled()
                        }
                    }
                }
            }
        }

        // Tier-2 overridable ChromeHost layered above webCanvas (z: 20) so floating peek,
        // FrostedBackdrop, popovers, and ZeroChromeCommandBar composite cleanly over the live page.
        // Reloads ChromeHost ONLY when ChromeHost.qml override changes, preserving WebCanvasFrame & live tabs!
        Loader {
            id: chromeHostLoader
            objectName: "chromeHostLoader"
            anchors.fill: parent
            z: 20
            asynchronous: false
            sourceComponent: Chrome.loadComponent("ChromeHost")

            onLoaded: {
                if (!item)
                    return
                item.objectName = "chromeHost"
                if (root.browserFullscreen && !root.isHtmlFullscreen && item.setSidebarCollapsedTransient)
                    item.setSidebarCollapsedTransient(true)
            }

            Binding {
                target: chromeHostLoader.item
                property: "tabManager"
                value: tabManager
                when: chromeHostLoader.item !== null
            }
            Binding {
                target: chromeHostLoader.item
                property: "mediaController"
                value: mediaController
                when: chromeHostLoader.item !== null && chromeHostLoader.item.mediaController !== undefined
            }
            Binding {
                target: chromeHostLoader.item
                property: "targetWindow"
                value: root
                when: chromeHostLoader.item !== null
            }
            Binding {
                target: chromeHostLoader.item
                property: "webCanvas"
                value: webCanvas
                when: chromeHostLoader.item !== null
            }
            Binding {
                target: chromeHostLoader.item
                property: "externalCanvasAnimating"
                value: webCanvasXAnim.running || webCanvasYAnim.running
                    || webCanvasWidthAnim.running || webCanvasHeightAnim.running
                    || webCanvasInsetAnim.running || webCanvasRadiusAnim.running
                    || webCanvasRimAnim.running
                when: chromeHostLoader.item !== null
            }
            Binding {
                target: chromeHostLoader.item
                property: "externalOverlayOpen"
                value: commandPalette.isOpen || historyPopover.isOpen || OnboardingManager.open
                when: chromeHostLoader.item !== null && chromeHostLoader.item.externalOverlayOpen !== undefined
            }
        }
    }

    property int trackedChromeHostGen: Chrome.slotGeneration("ChromeHost")

    Connections {
        target: Chrome
        function onChromeReloaded() {
            var nextGen = Chrome.slotGeneration("ChromeHost")
            if (nextGen !== root.trackedChromeHostGen) {
                root.trackedChromeHostGen = nextGen
                chromeHostLoader.sourceComponent = null
                chromeHostLoader.sourceComponent = Chrome.loadComponent("ChromeHost")
            }
        }
        function onErrorOccurred(message) {
            chromeToast.showMessage(message)
        }
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() { Qt.callLater(root.showLocalReviews) }
        function onConfigReloadWarning(message) {
            chromeToast.showMessage(message)
        }
    }

    Connections {
        target: FallbackLauncher
        function onFallbackLaunched(host, browserName, url, wasAutoRedirect, fromNewTab, sourceTabId, activateNewTab) {
            fallbackToast.lastFallbackHost = host
            fallbackToast.lastFallbackUrl = url
            fallbackToast.lastFallbackFromNewTab = Boolean(fromNewTab)
            fallbackToast.lastFallbackSourceTabId = Number(sourceTabId)
            fallbackToast.lastFallbackActivateNewTab = Boolean(activateNewTab)
            var text = DisplayText.format(qsTr("Opened %1 in %2"), host, browserName)
            if (wasAutoRedirect) {
                fallbackToast.showToast(text, true, qsTr("Keep in Ravel"), qsTr("Disable for site"))
            } else {
                fallbackToast.showToast(text, true, "", "")
            }
        }
        function onFallbackFailed(message) {
            fallbackToast.lastFallbackHost = ""
            fallbackToast.lastFallbackUrl = ""
            fallbackToast.lastFallbackFromNewTab = false
            fallbackToast.lastFallbackSourceTabId = -1
            fallbackToast.lastFallbackActivateNewTab = true
            fallbackToast.showToast(message, false, qsTr("Choose Browser"), "")
        }
    }

    // Non-blocking dark-glass fallback toast banner for custom chrome compile errors (§6.2).
    // In sidebar mode, SidebarTray hosts the visible banner cleanly; ToastBanner remains
    // visually shown in Zero-Chrome or when sidebar is collapsed while still tracking state.
    ToastBanner {
        id: chromeToast
        objectName: "chromeToastBanner"
        suppressVisual: !root.isZeroChrome && !root.sidebarCollapsed
    }

    // Fallback browser confirmation & auto-redirect action toast (RAV-6).
    ToastBanner {
        id: fallbackToast
        objectName: "fallbackToastBanner"
        property string lastFallbackHost: ""
        property string lastFallbackUrl: ""
        property bool lastFallbackFromNewTab: false
        property int lastFallbackSourceTabId: -1
        property bool lastFallbackActivateNewTab: true
        z: 205
        onPrimaryActionClicked: {
            if (lastFallbackUrl.length > 0) {
                FallbackLauncher.allowUrlOnce(lastFallbackUrl)
                if (lastFallbackFromNewTab)
                    tabManager.openUrlFromSource(lastFallbackUrl, lastFallbackActivateNewTab, lastFallbackSourceTabId, false)
                else
                    tabManager.navigateActive(lastFallbackUrl)
            } else {
                root.openSettings("fallback")
            }
        }
        onSecondaryActionClicked: {
            if (lastFallbackHost.length > 0) {
                FallbackLauncher.disableDomainForSite(lastFallbackHost)
                if (lastFallbackUrl.length > 0) {
                    if (lastFallbackFromNewTab)
                        tabManager.openUrlFromSource(lastFallbackUrl, lastFallbackActivateNewTab, lastFallbackSourceTabId, false)
                    else
                        tabManager.navigateActive(lastFallbackUrl)
                }
            }
        }
    }

    // Brief top-center frosted dark-glass pill for HTML5 fullscreen exit hint (RAV-24).
    PermissionPromptBar {
        id: backgroundCapture
        readonly property var page: Object.values(root.captureViews).find(function(view) {
            return view && (!view.visible || view.pipHosted) && view.sharingDisplay
        }) || null
        visible: page !== null
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spaceMd
        z: fullscreenExitToast.z
        subject: page ? String(RavelConfig.urlDisplayParts(page.url).host || "") : ""
        message: qsTr("Sharing screen")
        allowText: qsTr("Stop")
        denyText: ""
        iconName: "warning"
        activationDwellMs: 0
        onAllowClicked: if (page) page.stopScreenSharing()
    }

    FullscreenToast {
        id: fullscreenExitToast
        originLabel: String(RavelConfig.urlDisplayParts(tabManager.activeUrl).host || "")
        objectName: "fullscreenExitToast"
    }

    // RAV-116: Glass zoom indicator pill (shown on Ctrl+wheel, shortcuts, hover reset, and pill buttons).
    ZoomIndicator {
        id: zoomIndicator
        objectName: "zoomIndicator"
        tabManager: tabManager
        canvasItem: webCanvas
        sidebarItem: (chromeHost && chromeHost.sidebarItem) ? chromeHost.sidebarItem : null
        sidebarVisible: !root.isZeroChrome && !root.isHtmlFullscreen && (!root.sidebarCollapsed || root.sidebarPeeking)
        side: RavelConfig.sidebarSide
    }

    Connections {
        target: tabManager
        function onTabZoomActionCompleted(tabId, level, source) {
            if (String(source) === "panel")
                return
            if (chromeHost && chromeHost.sidebarSiteControlsOpen)
                return
            var tid = Number(tabId)
            if (tid !== Number(tabManager.activeTabId) && !tabManager.isTabInActiveSplit(tid))
                return
            zoomIndicator.showForTab(tid, level)
        }
    }

    Connections {
        target: chromeHost
        ignoreUnknownSignals: true
        function onSidebarSiteControlsOpenChanged() {
            if (chromeHost && chromeHost.sidebarSiteControlsOpen && zoomIndicator.visible)
                zoomIndicator.dismissNow()
        }
    }

    // Subtle frosted toast for web context menu, copy URL, & Send-To-Anything actions (RAV-10 & RAV-35).
    ToastBanner {
        id: actionToast
        objectName: "actionToastBanner"
        suppressVisual: Boolean(root.chromeHost && root.chromeHost.organizerConfirming)
        property string pendingPrimaryAction: ""
        property string pendingSecondaryAction: ""
        property string pendingPicksFolderId: ""
        property int pendingPicksTabId: -1
        z: 206
        function revealVisualPicks() {
            if (!RavelConfig.automationEnabled || !tabManager)
                return
            var fid = pendingPicksFolderId
            var tid = pendingPicksTabId
            pendingPrimaryAction = ""
            pendingSecondaryAction = ""
            pendingPicksFolderId = ""
            pendingPicksTabId = -1
            var targetWs = tid >= 0 ? String(tabManager.workspaceIdForTab(tid) || "") : ""
            if (targetWs.length === 0 && fid.length > 0)
                targetWs = String(tabManager.groupWorkspaceId(fid) || "")
            if (targetWs.length > 0)
                tabManager.switchWorkspace(targetWs)
            if (fid.length > 0)
                tabManager.setGroupExpanded(fid, true)
            if (tid >= 0)
                tabManager.activateTab(tid)
        }
        onShowingChanged: {
            if (!showing) {
                clickableBody = false
                if (pendingPrimaryAction === "open-visual-picks") {
                    pendingPrimaryAction = ""
                    pendingPicksFolderId = ""
                    pendingPicksTabId = -1
                }
            }
            if (!showing && pendingPrimaryAction === "undo-space-move") {
                pendingPrimaryAction = ""
                pendingSecondaryAction = ""
                if (tabManager)
                    tabManager.dismissWorkspaceMoveUndo()
            }
        }
        onBodyClicked: {
            if (pendingPrimaryAction === "open-visual-picks")
                revealVisualPicks()
        }
        onPrimaryActionClicked: {
            if (pendingPrimaryAction === "open-visual-picks") {
                revealVisualPicks()
                actionToast.dismiss()
            } else if (pendingPrimaryAction.indexOf("open-boost:") === 0) {
                var boostDomain = pendingPrimaryAction.slice("open-boost:".length)
                pendingPrimaryAction = ""
                BoostsManager.openBoostFile(boostDomain)
            } else if (pendingPrimaryAction === "open-rules") {
                pendingPrimaryAction = ""
                root.openSettings("rules")
                actionToast.dismiss()
            } else if (pendingPrimaryAction === "undo-close-mini-ravels") {
                pendingPrimaryAction = ""
                actionToast.dismiss()
                miniRavels.undoClose(miniRavels.sidebarUndo)
            } else if (pendingPrimaryAction === "undo-space-move") {
                pendingPrimaryAction = ""
                pendingSecondaryAction = ""
                if (tabManager)
                    tabManager.undoLastWorkspaceMove()
                actionToast.dismiss()
            }
        }
        onSecondaryActionClicked: {
            if (pendingSecondaryAction.indexOf("go-space-move:") === 0) {
                var payload = pendingSecondaryAction.slice("go-space-move:".length)
                var sepIdx = payload.lastIndexOf(":")
                var targetWs = sepIdx >= 0 ? payload.slice(0, sepIdx) : payload
                var leadTid = sepIdx >= 0 ? Number(payload.slice(sepIdx + 1)) : -1
                pendingPrimaryAction = ""
                pendingSecondaryAction = ""
                if (tabManager) {
                    tabManager.switchWorkspace(targetWs)
                    if (leadTid >= 0)
                        tabManager.openTabInSpace(leadTid)
                }
                actionToast.dismiss()
            }
        }
    }

    Connections {
        target: tabManager
        function onVisualPicksNoticeReady(count, folderId, folderName, firstTabId) {
            if (!RavelConfig.automationEnabled || count <= 0)
                return
            var base = count === 3 ? qsTr("Three picks ready")
                : (count === 2 ? qsTr("2 picks ready") : qsTr("1 pick ready"))
            var cleanFolder = String(folderName || "").trim()
            var msg = cleanFolder.length > 0 ? (base + " \u00B7 " + cleanFolder) : base
            actionToast.pendingPrimaryAction = "open-visual-picks"
            actionToast.pendingSecondaryAction = ""
            actionToast.pendingPicksFolderId = String(folderId || "")
            actionToast.pendingPicksTabId = Number(firstTabId)
            actionToast.showToast(msg, true, qsTr("Show"), "", IconSet.assistant, 8000)
            actionToast.clickableBody = true
        }
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            if (!RavelConfig.automationEnabled && actionToast.pendingPrimaryAction === "open-visual-picks") {
                actionToast.pendingPrimaryAction = ""
                actionToast.pendingPicksFolderId = ""
                actionToast.pendingPicksTabId = -1
                actionToast.dismiss()
            }
        }
    }

    // RAV-48 step 5: one toast when a saved rules file has a new problem, one when it's fixed.
    Connections {
        target: RulesManager
        function onToastRequested(message, problem) {
            actionToast.pendingSecondaryAction = ""
            actionToast.pendingPrimaryAction = problem ? "open-rules" : ""
            actionToast.showToast(message, !problem, problem ? qsTr("Show") : "", "", problem ? "" : "check")
        }
    }

    Connections {
        target: UpdateWatcher
        function onRestartFailed(message) {
            actionToast.pendingPrimaryAction = ""
            actionToast.pendingSecondaryAction = ""
            actionToast.showToast(String(message || qsTr("Couldn't restart Ravel to finish the update. Your tabs are still open.")), false, "", "", "")
        }
    }

    Connections {
        target: ContextActionsManager
        function onActionSucceeded(actionId, label, toastMessage) {
            actionToast.pendingPrimaryAction = ""
            actionToast.showToast(toastMessage, true, "", "", "check")
        }
        function onActionFailed(actionId, label, errorMessage) {
            actionToast.pendingPrimaryAction = ""
            actionToast.showToast(errorMessage, false, "", "", "")
        }
    }

    Connections {
        target: CredentialManager
        function onAutofillSucceeded(tabId, displayHost, totpOnly) {
            var hostText = String(displayHost || "").trim()
            var msg = totpOnly
                ? (hostText.length > 0 ? qsTr("Filled one-time code for %1").arg(hostText) : qsTr("Filled one-time code"))
                : (hostText.length > 0 ? qsTr("Filled login for %1").arg(hostText) : qsTr("Filled login"))
            actionToast.showToast(msg, true, "", "")
        }
        function onAutofillFailed(tabId, errorMessage) {
            actionToast.showToast(String(errorMessage || qsTr("Could not autofill login.")), false, "", "")
        }
        function onAutofillAborted(tabId, reason) {
            actionToast.showToast(String(reason || qsTr("Autofill canceled because the page changed.")), false, "", "")
        }
    }

    // Built-in Arc-style frosted Command Palette (Ctrl+K, RAV-8).
    CommandPalette {
        id: commandPalette
        objectName: "commandPalette"
        parent: root.contentItem
        tabManager: tabManager
        backdropSourceItem: windowContentLayer
        addressAnchorRect: {
            if ((!commandPalette.isOpen && !commandPalette.visible) || commandPalette.mode !== "address")
                return Qt.rect(0, 0, 0, 0)
            var r = webCanvas.computeStartPageSearchRect()
            return Qt.rect(webCanvas.x + r.x, webCanvas.y + r.y, r.width, r.height)
        }
        onClosed: {
            var skipFocus = commandPalette.openedPeekThisRun
            commandPalette.openedPeekThisRun = false
            if (!skipFocus)
                root.restoreFocusAfterOverlayClosed()
        }
    }

    // Sleek frosted Browsing History popover (Ctrl+H, RAV-35).
    HistoryPopover {
        id: historyPopover
        objectName: "historyPopover"
        parent: root.contentItem
        tabManager: tabManager
        backdropSourceItem: windowContentLayer
        onClosed: root.restoreFocusAfterOverlayClosed()
    }

    // The welcome (RAV-182): over everything on a first run, and from Settings.
    Loader {
        id: welcomeLoader
        objectName: "welcomeLoader"
        readonly property bool wanted: OnboardingManager.open
        onWantedChanged: {
            if (wanted) { // by address, so that a normal start doesn't even read the file
                setSource("components/Welcome.qml", { tabManager: tabManager, targetWindow: root, startPage: webCanvas.startPageItem })
            } else {
                source = ""
                root.restoreFocusAfterOverlayClosed()
            }
        }
    }

    Connections {
        target: tabManager
        function onWindowCloseApproved() {
            root._windowCloseApproved = true
            root.close()
        }
    }

    Connections {
        target: PaletteProvider
        function onNewTabRequested() {
            Qt.callLater(root.openNewTabAndFocusUrl)
        }
        function onOpenSettingsRequested(section) {
            root.openSettings(section)
        }
        function onOpenPeekRequested() {
            root.openPeekWindow("", true)
        }
        function onToggleSidebarRequested() {
            root.setSidebarCollapsedAnimated(!root.sidebarCollapsed)
        }
        function onOpenArchiveRequested() {
            if (chromeHost && chromeHost.openArchiveDrawer)
                chromeHost.openArchiveDrawer()
        }
        function onNewSpaceRequested() {
            var nextNum = tabManager.workspaceCount + 1
            var newId = tabManager.createWorkspace(qsTr("Space %1").arg(nextNum))
            if (newId && newId.length > 0)
                tabManager.switchWorkspace(newId)
        }
        function onOrganizeSpacesRequested() {
            root.toggleOrganizer()
        }
        function onMoveActiveTabToSpaceRequested() {
            root.openActiveTabMoveMenu()
        }
        function onOpenFallbackRequested() {
            root.openActiveTabInFallback()
        }
        function onOpenSiteControlsRequested() {
            if (chromeHost && chromeHost.sidebarItem && chromeHost.sidebarItem.openSiteControls) {
                if (root.sidebarCollapsed && !root.sidebarPeeking && chromeHost.openSidebarPeek)
                    chromeHost.openSidebarPeek(false)
                chromeHost.sidebarItem.openSiteControls()
            }
        }
        function onRaiseMainWindowRequested() {
            if (!root.visible)
                root.visible = true
            root.raise()
            root.requestActivate()
        }
    }
}
