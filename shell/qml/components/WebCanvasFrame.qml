import QtQuick
import QtQuick.Window
import Ravel.Shell
import "SplitReorder.js" as SplitReorder

// Inset web canvas hosting the live multi-tab RavelWebViewItem stack & Multi-Pane Split View (§1.1, §1.6, RAV-29).
// Zero top toolbar above the web canvas; preserves zero-copy qt-dmabuf rounded corners on every split pane.
Item {
    id: canvasFrame

    property var tabManager: null
    property var startPageController: null
    property var mediaController: null
    property Item pipVideoHost: null
    property bool pipControlsVisible: false
    property real pipCornerRadius: RavelConfig.tilingDesktop ? 0 : 12
    property bool pipTransitionExiting: false
    property int pipTransitionTabId: -1
    // RAV-192: where a tab's own web view is shown while its page is in Mini Ravel.
    property Item miniRavelHost: null
    property bool miniRavelOverlayCovered: false
    property bool miniRavelInputBlocked: false
    property real miniRavelCornerRadius: Theme.canvasRadius
    // The page that just came back from Mini Ravel settles into its pane.
    property int settlingTabId: -1
    property real settleScale: 1.0
    property real settleOpacity: 1.0
    property Item _settlingView: null
    property real inset: Theme.canvasInset
    property real cornerRadius: Theme.canvasRadius
    property bool rimVisible: true
    property real rimOpacity: rimVisible ? 1.0 : 0.0
    property bool fullscreenAnimating: false
    property bool viewportLocked: false
    property bool resizeThrottleActive: false
    property bool sidebarPeeking: false
    property bool sidebarHasOpenOverlay: false
    property bool externalOverlayOpen: false
    property bool welcomeIconTravels: false // the welcome's ending draws the start page's icon itself
    readonly property alias startPageItem: mainStartPage
    property bool zoomIndicatorVisible: false
    property bool splitResizing: false
    readonly property bool webContextMenuOpen: webContextMenu.visible
    readonly property var webContextMenuPopup: webContextMenu
    readonly property bool autofillPopupOpen: autofillPopup.visible
    readonly property var autofillPopupItem: autofillPopup
    readonly property bool selectPopupOpen: selectPopup.visible
    readonly property var selectPopupItem: selectPopup
    readonly property bool findBarOpen: findBar.open
    readonly property Item findBarItem: findBar
    readonly property bool pasteConfirmBarVisible: Boolean(canvasFrame.tabManager
        && canvasFrame.tabManager.activeWebView
        && canvasFrame.tabManager.activeWebView.pasteConfirmationPending)
    readonly property bool beforeUnloadBarVisible: Boolean(canvasFrame.tabManager
        && canvasFrame.tabManager.activeWebView
        && canvasFrame.tabManager.activeWebView.beforeUnloadPending
        && String(canvasFrame.tabManager.activeInternalPage || "").length === 0)
    // RAV-57 M6: the active page's "wants to download multiple files" prompt.
    readonly property var downloadPrompt: canvasFrame.downloadPromptFor(
        canvasFrame.tabManager ? canvasFrame.tabManager.activeWebView : null, DownloadGuard.revision)
    readonly property bool downloadPromptVisible: Number(canvasFrame.downloadPrompt.count) > 0
    // Held files the user allowed that couldn't be saved (blob:, data: and POST files, failed requests).
    readonly property bool downloadNoticeVisible: !canvasFrame.downloadPromptVisible && Number(canvasFrame.downloadPrompt.notice) > 0

    signal searchBoxRequested()

    function settlePageIn(tabId) {
        pageSettleAnim.stop()
        pageSettleWaitTimer.stop()
        canvasFrame._settlingView = null
        if (tabId < 0 || Motion.pageSettleFade <= 0) {
            canvasFrame.settlingTabId = -1
            return
        }
        canvasFrame.settleScale = Motion.reducedMotion ? 1.0 : Motion.pageSettleScale
        canvasFrame.settleOpacity = Motion.pageSettleOpacity
        canvasFrame.settlingTabId = tabId
        canvasFrame._settlingView = canvasFrame.tabManager ? canvasFrame.tabManager.activeWebView : null
        pageSettleWaitTimer.restart()
    }

    function _startPageSettle() {
        if (canvasFrame.settlingTabId < 0 || pageSettleAnim.running)
            return
        pageSettleWaitTimer.stop()
        canvasFrame._settlingView = null
        pageSettleAnim.restart()
    }

    Connections {
        target: canvasFrame._settlingView
        ignoreUnknownSignals: true
        // Starts once the page is drawn at its pane's width, not while it still has Mini Ravel's.
        function onFramePainted(frameWidth, frameHeight) {
            var view = canvasFrame._settlingView
            if (view && view.frameFitsView(frameWidth, frameHeight))
                canvasFrame._startPageSettle()
        }
    }

    Timer {
        id: pageSettleWaitTimer
        interval: Motion.pageFrameWait
        repeat: false
        onTriggered: canvasFrame._startPageSettle()
    }

    ParallelAnimation {
        id: pageSettleAnim
        objectName: "pageSettleAnimation"
        NumberAnimation {
            target: canvasFrame
            property: "settleScale"
            to: 1.0
            duration: Motion.pageSettle
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.drawerCurve
        }
        NumberAnimation {
            target: canvasFrame
            property: "settleOpacity"
            to: 1.0
            duration: Motion.pageSettleFade
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
        onFinished: canvasFrame.settlingTabId = -1
    }

    function focusStartPageSearch(selectText) {
        if (mainStartPage && mainStartPage.focusSearch)
            mainStartPage.focusSearch(Boolean(selectText))
    }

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
    property var _activeContextMenuData: null
    property Item _activeContextMenuView: null
    property var _activeAutofillContext: null
    property bool _autofillTryingAgain: false // "Try again" was clicked for the current field
    property Item _activeAutofillView: null

    function openFindBar() {
        findBar.openFind()
    }

    function closeFindBar(restoreFocus) {
        findBar.closeFind(restoreFocus)
    }

    function findNext() {
        findBar.findNext()
    }

    function findPrevious() {
        findBar.findPrevious()
    }

    signal moveSettingsToPeekRequested(int tabId)
    signal webContextToastRequested(string message, bool isInfo)

    function isHttpUrl(raw) {
        if (!raw)
            return false
        if (canvasFrame.tabManager && canvasFrame.tabManager.isWebNavigableUrl)
            return canvasFrame.tabManager.isWebNavigableUrl(String(raw))
        var lower = String(raw).trim().toLowerCase()
        return lower.indexOf("http://") === 0 || lower.indexOf("https://") === 0
    }

    function buildWebContextMenuItems(ctx) {
        if (!ctx)
            return []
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
        var isEditable = Boolean(ctx.isEditable)
        var imageCanBeCopied = Boolean(ctx.imageCanBeCopied)
        var isVideo = Boolean(ctx.isVideo)
        var mediaPlaying = Boolean(ctx.mediaPlaying)
        var mediaMuted = Boolean(ctx.mediaMuted)
        var canGoBack = Boolean(ctx.canGoBack)
        var canGoForward = Boolean(ctx.canGoForward)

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
            if (isHttpUrl(linkUrl)) {
                items.push({ id: "web:open-link-new-tab", label: qsTr("Open Link in New Tab") })
                if (RavelConfig.peekEnabled)
                    items.push({ id: "web:open-link-peek", label: qsTr("Open Link in Mini Ravel") })
            }
            items.push({ id: "web:copy-link", label: qsTr("Copy Link Address") })
            pushSep()
        }

        if (imageUrl.length > 0) {
            if (isHttpUrl(imageUrl))
                items.push({ id: "web:open-image-new-tab", label: qsTr("Open Image in New Tab") })
            if (imageCanBeCopied)
                items.push({ id: "web:copy-image", label: qsTr("Copy Image") })
            items.push({ id: "web:copy-image-address", label: qsTr("Copy Image Address") })
            pushSep()
        }

        if (isVideo || mediaUrl.length > 0) {
            items.push({ id: "web:media-toggle-play", label: mediaPlaying ? qsTr("Pause") : qsTr("Play") })
            items.push({ id: "web:media-toggle-mute", label: mediaMuted ? qsTr("Unmute") : qsTr("Mute") })
            pushSep()
        }

        if (isEditable) {
            items.push({ id: "web:cut-selection", label: qsTr("Cut"), shortcut: "Ctrl+X", enabled: hasSelection })
            items.push({ id: "web:copy-selection", label: qsTr("Copy"), shortcut: "Ctrl+C", enabled: hasSelection })
            items.push({ id: "web:paste", label: qsTr("Paste"), shortcut: "Ctrl+V" })
            items.push({ id: "web:paste-plain-text", label: qsTr("Paste as Plain Text"), shortcut: "Ctrl+Shift+V" })
            items.push({ id: "web:select-all", label: qsTr("Select All"), shortcut: "Ctrl+A" })
            if (RavelConfig.credentialsEnabled && CredentialManager.isOriginEligible(pageUrl)) {
                pushSep()
                items.push({
                    id: "web:fill-password",
                    label: qsTr("Fill Password\u2026"),
                    icon: "lightning-bolt",
                    shortcut: "Ctrl+Shift+\\"
                })
            }
            pushSep()
        } else if (hasSelection) {
            items.push({ id: "web:copy-selection", label: qsTr("Copy"), shortcut: "Ctrl+C" })
            pushSep()
        }

        if (!hasSearchableSelection) {
            items.push({ id: "web:back", label: qsTr("Back"), enabled: canGoBack })
            items.push({ id: "web:forward", label: qsTr("Forward"), enabled: canGoForward })
            items.push({ id: "web:reload", label: qsTr("Reload") })
            if (isHttpUrl(pageUrl)) {
                items.push({
                    id: "web:open-fallback",
                    label: qsTr("Open in Fallback Browser"),
                    shortcut: "Ctrl+Shift+F"
                })
            }
        }

        var matchedActions = ContextActionsManager.matchingActions(ctx)
        if (matchedActions && matchedActions.length > 0) {
            pushSep()
            for (var i = 0; i < matchedActions.length; ++i) {
                var act = matchedActions[i]
                var actId = String(act.id || "")
                if (actId.length === 0)
                    continue
                items.push({
                    id: "action:" + actId,
                    label: String(act.label || actId)
                })
            }
        }

        while (items.length > 0 && items[items.length - 1].separator)
            items.pop()

        return items
    }

    // Why there is nothing to fill, in plain words (RAV-316).
    function _noLoginBoxText(reason, blockedHost) {
        switch (reason) {
        case "otherSite":
            return blockedHost.length > 0
                ? qsTr("The login box on this page belongs to another site (%1), so Ravel won't fill it.").arg(blockedHost)
                : qsTr("The login box on this page belongs to another site, so Ravel won't fill it.")
        case "notSecure":
            return qsTr("The login box on this page isn't on a secure (HTTPS) connection, so Ravel won't fill it.")
        case "unverifiable":
            return qsTr("Ravel can't tell which site the login box on this page belongs to, so it won't fill it.")
        case "hidden":
            return qsTr("The login box on this page is hidden, covered or scrolled away, so Ravel left it alone. If you can see it, click its field, then try again.")
        case "tooMany":
            return qsTr("This page has too many parts for Ravel to search them all. Click the username or password field, then try again.")
        case "loading":
            return qsTr("This page is still loading. Try again in a moment.")
        case "busy":
            return qsTr("This page isn't answering right now. Try again in a moment.")
        case "readOnly":
            return qsTr("The login box is locked until you click it. Click it, then try again.")
        }
        return qsTr("No login or password field found on this page.")
    }

    function handleAutofillFieldDetected(webView, ctx) {
        if (!webView || !ctx)
            return
        if (!RavelConfig.credentialsEnabled)
            return
        var manual = Boolean(ctx.manualTrigger)
        if (webView.privateSession) {
            if (manual)
                canvasFrame.webContextToastRequested(qsTr("Your saved logins are off in this Space."), false)
            else if (autofillPopup.visible && _activeAutofillView === webView)
                autofillPopup.closeInternally()
            return
        }
        var eligible = Boolean(ctx.eligible)
        var origin = String(ctx.origin || "")
        if (!eligible || origin.length === 0) {
            if (manual) {
                var pageUrl = String(ctx.url || webView.url || "")
                if (!CredentialManager.isOriginEligible(pageUrl)) {
                    canvasFrame.webContextToastRequested(qsTr("Password autofill is only available on HTTPS pages."), false)
                } else {
                    var reason = String(ctx.reason || "none")
                    canvasFrame.webContextToastRequested(_noLoginBoxText(reason, String(ctx.blockedHost || "")), reason === "none")
                }
            } else if (autofillPopup.visible && _activeAutofillView === webView) {
                autofillPopup.closeInternally()
            }
            return
        }
        _activeAutofillView = webView
        _activeAutofillContext = ctx
        _autofillTryingAgain = false
        // Use the live document-verified origin from the probe rather than pending webView.url (M1).
        var tabId = Number(ctx.tabId !== undefined ? ctx.tabId : -1)
        // Asked for by hand, a failure from a moment ago isn't the answer: ask again (RAV-270).
        if (manual && !CredentialManager.hasIndex)
            CredentialManager.retryForOrigin(origin, tabId)
        else
            CredentialManager.queryForOrigin(origin, tabId)
    }

    function triggerManualAutofill() {
        if (!RavelConfig.credentialsEnabled) {
            canvasFrame.webContextToastRequested(qsTr("Password autofill is turned off in Settings."), false)
            return false
        }
        var view = canvasFrame.tabManager ? canvasFrame.tabManager.activeWebView : null
        if (!view) {
            canvasFrame.webContextToastRequested(qsTr("Open a web page to autofill logins."), false)
            return false
        }
        if (view.privateSession) {
            canvasFrame.webContextToastRequested(qsTr("Your saved logins are off in this Space."), false)
            return false
        }
        if (!CredentialManager.isOriginEligible(String(view.url || ""))) {
            canvasFrame.webContextToastRequested(qsTr("Password autofill is only available on HTTPS pages."), false)
            return false
        }
        view.probeAutofillField(true)
        return true
    }

    function openWebContextMenu(webView, ctx) {
        if (!webView || !ctx)
            return
        var items = buildWebContextMenuItems(ctx)
        if (!items || items.length === 0)
            return
        _activeContextMenuView = webView
        _activeContextMenuData = ctx
        webContextMenu.menuItems = items
        var lx = Number(ctx.x || 0)
        var ly = Number(ctx.y || 0)
        webContextMenu.openAt(webView, lx, ly)
    }

    function handleWebContextMenuAction(actionId) {
        var ctx = _activeContextMenuData
        var view = _activeContextMenuView
        if (!ctx)
            return

        var tabId = Number(ctx.tabId !== undefined ? ctx.tabId : -1)
        var effectiveTabId = tabId >= 0 ? tabId : (canvasFrame.tabManager ? canvasFrame.tabManager.activeTabId : -1)
        var linkUrl = String(ctx.linkUrl || "").trim()
        var imageUrl = String(ctx.imageUrl || "").trim()
        var pageUrl = String(ctx.pageUrl || "").trim()
        var selectedText = String(ctx.selectedText || "")

        if (actionId === "web:search-selection") {
            var searchUrl = RavelConfig.searchUrlForQuery(selectedText)
            if (canvasFrame.tabManager && searchUrl.length > 0)
                canvasFrame.tabManager.openUrlFromSource(searchUrl, true, effectiveTabId, true)
            return
        }
        if (actionId === "web:search-selection-peek") {
            var peekSearchUrl = RavelConfig.searchUrlForQuery(selectedText)
            if (canvasFrame.tabManager && peekSearchUrl.length > 0)
                canvasFrame.tabManager.openInPeekFromSource(peekSearchUrl, false, effectiveTabId)
            return
        }
        if (actionId === "web:open-selection-url") {
            var navUrl = RavelConfig.extractNavigableWebUrl(selectedText)
            if (canvasFrame.tabManager && navUrl.length > 0 && isHttpUrl(navUrl))
                canvasFrame.tabManager.openUrlFromSource(navUrl, true, effectiveTabId, true)
            return
        }

        if (actionId === "web:open-link-new-tab") {
            if (canvasFrame.tabManager && isHttpUrl(linkUrl))
                canvasFrame.tabManager.openUrlFromSource(linkUrl, false, tabId, false)
            return
        }
        if (actionId === "web:open-link-peek") {
            if (canvasFrame.tabManager && isHttpUrl(linkUrl))
                canvasFrame.tabManager.openInPeekFromSource(linkUrl, false, effectiveTabId)
            return
        }
        if (actionId === "web:copy-link") {
            if (canvasFrame.tabManager && linkUrl.length > 0 && canvasFrame.tabManager.copyTextToClipboard(linkUrl))
                canvasFrame.webContextToastRequested(qsTr("Copied link address"), true)
            return
        }
        if (actionId === "web:open-image-new-tab") {
            if (canvasFrame.tabManager && isHttpUrl(imageUrl))
                canvasFrame.tabManager.openUrlFromSource(imageUrl, false, tabId, false)
            return
        }
        if (actionId === "web:copy-image") {
            if (view && view.copyContextMenuImage) {
                view.copyContextMenuImage()
                canvasFrame.webContextToastRequested(qsTr("Copied image"), true)
            }
            return
        }
        if (actionId === "web:copy-image-address") {
            if (canvasFrame.tabManager && imageUrl.length > 0 && canvasFrame.tabManager.copyTextToClipboard(imageUrl))
                canvasFrame.webContextToastRequested(qsTr("Copied image address"), true)
            return
        }
        if (actionId === "web:media-toggle-play") {
            if (view && view.toggleContextMediaPlay)
                view.toggleContextMediaPlay()
            return
        }
        if (actionId === "web:media-toggle-mute") {
            if (view && view.toggleContextMediaMute)
                view.toggleContextMediaMute()
            return
        }
        if (actionId === "web:cut-selection") {
            if (view && view.cutSelection)
                view.cutSelection()
            return
        }
        if (actionId === "web:copy-selection") {
            if (view && view.copySelection)
                view.copySelection()
            else if (canvasFrame.tabManager && selectedText.length > 0)
                canvasFrame.tabManager.copyTextToClipboard(selectedText)
            canvasFrame.webContextToastRequested(qsTr("Copied selection"), true)
            return
        }
        if (actionId === "web:paste") {
            if (view && view.pasteFromClipboard)
                view.pasteFromClipboard(false)
            return
        }
        if (actionId === "web:paste-plain-text") {
            if (view && view.pasteFromClipboard)
                view.pasteFromClipboard(true)
            return
        }
        if (actionId === "web:select-all") {
            if (view && view.selectAll)
                view.selectAll()
            return
        }
        if (actionId === "web:fill-password") {
            if (canvasFrame.tabManager && tabId >= 0 && canvasFrame.tabManager.activeTabId !== tabId)
                canvasFrame.tabManager.activateTab(tabId)
            canvasFrame.triggerManualAutofill()
            return
        }
        if (actionId === "web:back") {
            if (view && view.goBack)
                view.goBack()
            return
        }
        if (actionId === "web:forward") {
            if (view && view.goForward)
                view.goForward()
            return
        }
        if (actionId === "web:reload") {
            if (view && view.reload)
                view.reload()
            return
        }
        if (actionId === "web:open-fallback") {
            if (isHttpUrl(pageUrl))
                FallbackLauncher.openInFallback(pageUrl)
            return
        }
        if (actionId.indexOf("action:") === 0) {
            var customActionId = actionId.slice("action:".length)
            canvasFrame.runContextAction(customActionId, ctx, view)
            return
        }
    }

    function runContextAction(customActionId, ctx, view) {
        if (!customActionId || customActionId.length === 0)
            return
        var pageUrl = String((ctx && ctx.pageUrl) || "").trim()
        var linkUrl = String((ctx && ctx.linkUrl) || "").trim()
        var imageUrl = String((ctx && ctx.imageUrl) || "").trim()
        var selectedText = String((ctx && ctx.selectedText) || "")
        var spaceName = (canvasFrame.tabManager && canvasFrame.tabManager.activeWorkspaceName)
            ? String(canvasFrame.tabManager.activeWorkspaceName)
            : "Default"
        var basePayload = {
            url: pageUrl,
            title: String((ctx && ctx.pageTitle) || ""),
            link_url: linkUrl,
            link_text: String((ctx && ctx.linkText) || ""),
            selection_text: selectedText,
            selection_markdown: selectedText,
            page_markdown: "",
            image_url: imageUrl,
            media_url: String((ctx && ctx.mediaUrl) || "").trim(),
            space: spaceName,
            scopes: (ctx && ctx.scopes) || ["page"]
        }
        var needsDom = ContextActionsManager.actionNeedsDomExtraction(customActionId)
        var needsEmbedded = ContextActionsManager.actionNeedsJsonPayload(customActionId)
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
                ContextActionsManager.executeAction(customActionId, basePayload)
            }, Number((ctx && ctx.x !== undefined) ? ctx.x : -1), Number((ctx && ctx.y !== undefined) ? ctx.y : -1), needsEmbedded)
        } else {
            ContextActionsManager.executeAction(customActionId, basePayload)
        }
    }

    function runPageContextAction(customActionId) {
        if (!canvasFrame.tabManager)
            return
        var view = canvasFrame.tabManager.activeWebView
        var ctx = {
            pageUrl: String(canvasFrame.tabManager.activeUrl || ""),
            pageTitle: String(canvasFrame.tabManager.activeTitle || ""),
            linkUrl: "",
            linkText: "",
            imageUrl: "",
            mediaUrl: "",
            selectedText: "",
            scopes: ["page"],
            tabId: Number(canvasFrame.tabManager.activeTabId),
            x: -1,
            y: -1
        }
        canvasFrame.runContextAction(customActionId, ctx, view)
    }

    function focusInternalPage(tabId) {
        for (var i = 0; i < tabRepeater.count; ++i) {
            var slot = tabRepeater.itemAt(i)
            if (slot && slot.tabId === tabId && slot.internalPageItem) {
                slot.internalPageItem.forceActiveFocus()
                return true
            }
        }
        return false
    }

    function focusReader(tabId) {
        for (var i = 0; i < tabRepeater.count; ++i) {
            var slot = tabRepeater.itemAt(i)
            if (slot && slot.tabId === tabId && slot.readerOverlayItem) {
                slot.readerOverlayItem.forceActiveFocus()
                return true
            }
        }
        return false
    }

    readonly property var splitPanes: canvasFrame.tabManager ? canvasFrame.tabManager.activeSplitPanes : []
    readonly property var splitPaneIds: canvasFrame.tabManager ? canvasFrame.tabManager.activeSplitPaneIds : []
    readonly property bool isHtmlFullscreen: canvasFrame.tabManager ? Boolean(canvasFrame.tabManager.activeHtmlFullscreen) : false
    // RAV-309: the pages there is room for, usually all of them (SplitReorder.fitting).
    readonly property var frontPanes: SplitReorder.fitting(splitPanes, viewStack.width, viewStack.height)
    readonly property bool splitSqueezed: Boolean(frontPanes && frontPanes.length > 0 && frontPanes[0].squeezed)
    readonly property int visiblePaneCount: (!isHtmlFullscreen && frontPanes && frontPanes.length >= 2) ? frontPanes.length : 1
    readonly property bool isSplitView: visiblePaneCount >= 2
    readonly property int paneGap: Theme.canvasInset
    readonly property bool activePaneReaderCovered: {
        if (canvasFrame.isSplitView || !canvasFrame.tabManager || !canvasFrame.tabManager.activeReaderOn)
            return false
        var tid = canvasFrame.tabManager.activeTabId
        for (var i = 0; i < tabRepeater.count; ++i) {
            var slot = tabRepeater.itemAt(i)
            if (slot && slot.tabId === tid)
                return Boolean(slot.readerCoversWebView)
        }
        return false
    }

    // RAV-264: where the pages of the split are, found by tab and read from splitPanes alone, so a new
    // order moves every page in one step and never gives one another page's size for a moment.
    readonly property var paneRow: !isHtmlFullscreen && frontPanes && frontPanes.length >= 2
        ? SplitReorder.layout(frontPanes, viewStack.width, viewStack.height, paneGap) : null
    readonly property bool pageDragActive: pageHandles.dragging
    readonly property alias pageHandlesItem: pageHandles
    // The frame has room for the handles (none in Zero-Chrome, full screen or a very thin frame).
    readonly property bool pageHandlesShown: isSplitView && paneRow !== null && !splitSqueezed && !fullscreenAnimating
        && inset >= Theme.splitHandleMinFrame

    function cancelPageDrag() {
        pageHandles.cancelDrag()
    }

    function pageBodyForTab(tabId) {
        for (var i = 0; i < tabRepeater.count; ++i) {
            var slot = tabRepeater.itemAt(i)
            if (slot && slot.tabId === tabId)
                return slot.pageBody
        }
        return null
    }

    // RAV-309: a tab dragged from the sidebar is over the pages. "split" when letting go puts it beside the
    // page there, "trade" when a page of this split would trade places with that one, "refused" when it
    // can't go there and the glass says why, "nothing" in the middle of a page, "" when the pointer isn't
    // over the pages. `cannot` names something that never joins a split.
    function aimTabDrop(gx, gy, tabId, title, favicon, cannot) {
        var at = viewStack.mapFromGlobal(gx, gy)
        if (at.x < 0 || at.y < 0 || at.x > viewStack.width || at.y > viewStack.height || canvasFrame.isHtmlFullscreen
                || !canvasFrame.tabManager) {
            pageDropZone.clear()
            return ""
        }
        pageDropZone.aim(at.x, at.y, tabId, title, favicon, Boolean(canvasFrame.tabManager.isTabInActiveSplit(tabId)), cannot)
        if (!pageDropZone.lands)
            return pageDropZone.shown ? "refused" : "nothing"
        return pageDropZone.side === "trade" ? "trade" : "split"
    }

    function dropAimedTab() {
        if (!pageDropZone.drop())
            return false
        canvasFrame.tabManager.focusActiveWebView()
        return true
    }

    function clearTabDrop() {
        if (!canvasFrame.pageDragActive)
            pageDropZone.clear()
    }

    // A page held by its handle is over the sidebar: letting go takes it out of the split.
    readonly property bool pageOverSidebar: pageHandles.leaving

    function paneRectForTab(tabId, totalW, totalH) {
        var row = canvasFrame.paneRow
        if (row && (totalW !== viewStack.width || totalH !== viewStack.height))
            row = SplitReorder.layout(SplitReorder.fitting(canvasFrame.splitPanes, totalW, totalH), totalW, totalH, canvasFrame.paneGap)
        if (!row || row.width[tabId] === undefined)
            return { x: 0, y: 0, width: Math.max(2, totalW), height: Math.max(2, totalH) }
        return SplitReorder.rectOf(row, tabId)
    }

    // The page in front, and the page the pointer is on.
    readonly property var activePaneRect: paneRectForTab(canvasFrame.tabManager ? canvasFrame.tabManager.activeTabId : -1,
        viewStack.width, viewStack.height)
    readonly property var hoveredPaneRect: {
        var hovered = canvasFrame.tabManager ? canvasFrame.tabManager.activeHoveredTabId : -1
        return hovered >= 0 ? paneRectForTab(hovered, viewStack.width, viewStack.height) : activePaneRect
    }

    function syncSplitViewportsToCanvasSize(finalW, finalH) {
        if (!canvasFrame.tabManager)
            return
        if (!canvasFrame.isSplitView) {
            var activeView = canvasFrame.tabManager.activeWebView
            if (activeView)
                activeView.syncViewportToSize(Math.max(2, finalW), Math.max(2, finalH))
            return
        }
        for (var i = 0; i < tabRepeater.count; ++i) {
            var slot = tabRepeater.itemAt(i)
            if (!slot || !slot.paneVisible || !slot.webViewItem)
                continue
            var geom = canvasFrame.paneRectForTab(slot.tabId, finalW, finalH)
            slot.webViewItem.syncViewportToSize(geom.width, geom.height)
        }
    }

    // Single-pane dark opaque canvas backdrop (hidden in Split View so the 6 px gutter lets Wayland glass show,
    // and hidden while a settled opaque ReaderOverlay owns the exact same rounded surface so zero corner fringe bleeds).
    Rectangle {
        anchors.fill: parent
        visible: !canvasFrame.isSplitView && !canvasFrame.activePaneReaderCovered
        radius: canvasFrame.cornerRadius
        color: Theme.canvasBackdrop
    }

    // Live multi-tab stack: hosts 1 (normal/fullscreen) or 2–4 (Split View) simultaneously visible RavelWebViewItems.
    // No opaque full-width backdrop in Split View so the 6 px gutter lets blurred Wayland glass show subtly.
    Item {
        id: viewStack
        anchors.fill: parent
        // A lifted page casts its shadow over the frame.
        clip: !canvasFrame.pageDragActive

        // Hoisted ONCE at viewStack level so never-loaded/imported tabs allocate ZERO QQmlComponent,
        // ZERO Rectangle, ZERO Behavior, ZERO WonderIcon, and ZERO RavelWebViewItem objects (RAV-44 §2.5).
        Component {
            id: paneContentComponent

            Item {
                id: paneBody
                readonly property var tabSlot: parent ? parent.slotItem : null
                readonly property Item webViewItem: webViewLoader.item
                readonly property Item internalPageItem: internalPageLoader.item
                readonly property Item readerOverlayItem: readerLoader.item
                property bool internalEverShown: false
                property bool pipPlaceholderEverShown: false
                property bool agentChromeEverShown: false
                property bool problemCardEverShown: false
                property bool reparentingView: false
                readonly property bool pageProblem: Boolean(paneBody.webViewItem
                    && (paneBody.webViewItem.crashed || paneBody.webViewItem.unresponsive))
                onPageProblemChanged: {
                    if (pageProblem)
                        problemCardEverShown = true
                }
                property bool readerOverlayActive: false

                anchors.fill: parent

                // RAV-264: this page while it is dragged past the others, or slides to its new place. Only the
                // picture moves; the page's own size never changes, so no site lays itself out again.
                property real pageShift: 0.0
                property real pageShiftY: 0.0
                property real pageLift: 0.0
                property bool pageRaised: false
                property bool _pageSettling: false
                // RAV-309: over the other pages the picture is small, and hangs from the pointer.
                property real pageShrink: 0.0
                property real pageHeldX: 0.0

                function _run(anim: NumberAnimation, to: real, duration: int, curve: var): void {
                    anim.to = to
                    anim.duration = duration
                    anim.easing.bezierCurve = curve
                    anim.restart()
                }
                function lift(heldX: real): void {
                    pageRaised = true
                    pageHeldX = heldX
                    _pageSettling = false
                    _run(pageLiftAnim, 1.0, Motion.dragLift, Motion.emilEaseOut)
                }
                function shrink(small: bool): void {
                    _run(pageShrinkAnim, small ? 1.0 : 0.0, Motion.dragLift, Motion.emilEaseOut)
                }
                function settle(): void {
                    _pageSettling = true
                    _run(pageLiftAnim, 0.0, Motion.pageSettle, Motion.drawerCurve)
                    if (pageShrink > 0.0)
                        _run(pageShrinkAnim, 0.0, Motion.pageSettle, Motion.drawerCurve)
                }
                function stopSliding(): void {
                    pageShiftAnim.stop()
                    pageShiftYAnim.stop()
                    pageShift = 0.0
                    pageShiftY = 0.0
                }
                // Drawn away from its place, sliding home.
                function slideFrom(x: real, y: real): void {
                    pageShiftAnim.stop()
                    pageShiftYAnim.stop()
                    pageShift = x
                    pageShiftY = y
                    slideTo(0.0)
                }
                // Along the row; up and down it always goes back to its place.
                function slideTo(to: real): void {
                    const still = Motion.scale === 0.0
                    const far = Math.abs(pageShift - to) >= 0.5
                    const farY = Math.abs(pageShiftY) >= 0.5
                    pageShiftAnim.stop()
                    pageShiftYAnim.stop()
                    const duration = _pageSettling ? Motion.pageSettle : Motion.listMove
                    const curve = _pageSettling ? Motion.drawerCurve : Motion.snappyCurve
                    if (far && !still)
                        _run(pageShiftAnim, to, duration, curve)
                    else
                        pageShift = to
                    if (farY && !still)
                        _run(pageShiftYAnim, 0.0, duration, curve)
                    else
                        pageShiftY = 0.0
                    if (still && (far || farY) && Motion.fadesAllowed)
                        pageMovedFade.restart()
                }

                transform: [
                    Scale {
                        origin.x: paneBody.width * 0.5
                        origin.y: paneBody.height * 0.5
                        xScale: 1.0 - (1.0 - Motion.pageSettleScale) * paneBody.pageLift * Motion.scale
                        yScale: xScale
                    },
                    Scale {
                        origin.x: paneBody.pageHeldX
                        origin.y: 0
                        xScale: 1.0 - (1.0 - Motion.pageHeldScale) * paneBody.pageShrink
                        yScale: xScale
                    },
                    Translate {
                        x: paneBody.pageShift
                        y: paneBody.pageShiftY
                    }
                ]

                NumberAnimation {
                    id: pageShiftAnim
                    target: paneBody
                    property: "pageShift"
                    easing.type: Easing.BezierSpline
                }
                NumberAnimation {
                    id: pageShiftYAnim
                    target: paneBody
                    property: "pageShiftY"
                    easing.type: Easing.BezierSpline
                }
                NumberAnimation {
                    id: pageShrinkAnim
                    target: paneBody
                    property: "pageShrink"
                    easing.type: Easing.BezierSpline
                }
                NumberAnimation {
                    id: pageLiftAnim
                    target: paneBody
                    property: "pageLift"
                    easing.type: Easing.BezierSpline
                    onFinished: {
                        if (paneBody._pageSettling) {
                            paneBody._pageSettling = false
                            paneBody.pageRaised = false
                        }
                    }
                }
                // Reduced motion: the page is in its new place at once and fades in there.
                NumberAnimation {
                    id: pageMovedFade
                    target: paneBody
                    property: "opacity"
                    from: 0.35
                    to: 1.0
                    duration: Motion.fade(Motion.reducedFade)
                    easing.type: Easing.OutCubic
                }

                Loader {
                    objectName: "pageLiftShadow"
                    z: -1
                    anchors.fill: parent
                    active: paneBody.pageRaised
                    sourceComponent: SoftShadow {
                        radius: canvasFrame.cornerRadius
                        opacity: paneBody.pageLift
                    }
                }

                readonly property bool isDraftSplitPane: Boolean(tabSlot && tabSlot.isDraft && tabSlot.url === "")
                readonly property bool readerOn: Boolean(tabSlot && tabSlot.readerOn)
                readonly property bool readerCoversWebView: Boolean(paneBody.readerOn
                    && readerLoader.item
                    && readerLoader.item.settledOpaque)
                onReaderOnChanged: {
                    if (readerOn) {
                        readerOverlayActive = true
                        if (readerLoader.item && readerLoader.item.cancelExitAndShow) {
                            var freshModel = (canvasFrame.tabManager && paneBody.tabSlot)
                                ? canvasFrame.tabManager.readerArticleModel(paneBody.tabSlot.tabId)
                                : null
                            readerLoader.item.cancelExitAndShow(freshModel)
                            if (paneBody.tabSlot && paneBody.tabSlot.isActive)
                                readerLoader.item.forceActiveFocus()
                        }
                    } else if (readerLoader.item && readerLoader.item.startExitAnimation) {
                        readerLoader.item.startExitAnimation()
                    } else {
                        readerOverlayActive = false
                    }
                }

                readonly property bool showAgentChrome: Boolean(tabSlot
                    && RavelConfig.automationEnabled
                    && tabSlot.paneVisible
                    && tabSlot.agentActive
                    && tabSlot.internalPage === "")

                // RAV-192: this tab's page is showing in Mini Ravel, which borrows the view itself.
                readonly property bool isInMiniRavel: Boolean(tabSlot && tabSlot.inMiniRavel && canvasFrame.miniRavelHost)
                readonly property bool settling: Boolean(tabSlot && canvasFrame.settlingTabId === tabSlot.tabId)
                // The other window's item this view is shown in, or null when it is in its own pane.
                readonly property Item borrowedBy: isInMiniRavel ? canvasFrame.miniRavelHost
                    : (isInPip ? canvasFrame.pipVideoHost : null)

                readonly property bool isInPip: Boolean(tabSlot && !isInMiniRavel && (
                    (canvasFrame.mediaController !== null
                        && canvasFrame.mediaController.pipActive
                        && canvasFrame.mediaController.pipTabId === tabSlot.tabId)
                    || (canvasFrame.pipTransitionExiting && canvasFrame.pipTransitionTabId === tabSlot.tabId)))

                onShowAgentChromeChanged: {
                    if (showAgentChrome)
                        agentChromeEverShown = true
                }
                onIsInPipChanged: {
                    if (isInPip)
                        pipPlaceholderEverShown = true
                }
                onBorrowedByChanged: syncViewHost()

                Component.onCompleted: {
                    if (tabSlot && tabSlot.paneVisible && tabSlot.internalPage.length > 0)
                        internalEverShown = true
                    if (showAgentChrome)
                        agentChromeEverShown = true
                    if (isInPip)
                        pipPlaceholderEverShown = true
                    if (readerOn)
                        readerOverlayActive = true
                }

                function syncViewHost() {
                    var view = paneBody.webViewItem
                    if (!view)
                        return
                    var host = paneBody.borrowedBy !== null ? paneBody.borrowedBy : webViewLoader
                    if (view.parent === host)
                        return
                    reparentingView = true
                    view.parent = host
                    reparentingView = false
                }

                Component.onDestruction: {
                    var view = paneBody.webViewItem
                    if (view && view.parent !== webViewLoader)
                        view.parent = webViewLoader
                }

                Connections {
                    target: paneBody.tabSlot
                    ignoreUnknownSignals: true
                    function onPaneVisibleChanged() {
                        if (paneBody.tabSlot && paneBody.tabSlot.paneVisible && paneBody.tabSlot.internalPage.length > 0)
                            paneBody.internalEverShown = true
                    }
                }

                // Per-pane dark opaque canvas backdrop matching the pane's rounded corners
                // (hidden once ReaderOverlay is settled and opaque to prevent Porter-Duff corner fringe)
                Rectangle {
                    anchors.fill: parent
                    visible: !paneBody.readerCoversWebView
                    radius: canvasFrame.cornerRadius
                    color: Theme.canvasBackdrop
                }

                // Web content Loader: inactive for internal pages and never-loaded tabs so zero WebContent processes spawn (§3.2, RAV-44 §2.5).
                // Visually muted via opacity (never tabWebView.visible) once ReaderOverlay is settled and opaque so the bright
                // underlying webview quad cannot leak a 1px anti-aliased fringe along curved corners while WebContent stays live.
                // Deliberately omit explicit width/height/anchors.fill on Loader: QQuickLoaderPrivate::_q_updateSize()
                // imperatively calls item->setWidth()/setHeight() whenever a Loader has an explicit size, which permanently
                // breaks QML width/height bindings on tabWebView so reparenting into pipVideoHost leaves it stuck at the
                // full main-canvas dimensions (RAV-30).
                Loader {
                    id: webViewLoader
                    x: 0
                    y: 0
                    active: Boolean(paneBody.tabSlot
                        && !paneBody.isDraftSplitPane
                        && paneBody.tabSlot.internalPage === ""
                        && (paneBody.tabSlot.isLoaded || paneBody.tabSlot.everLoaded))
                    opacity: (paneBody.readerCoversWebView && !paneBody.isInPip) ? 0.0
                        : (paneBody.settling ? canvasFrame.settleOpacity : 1.0)
                    transform: Scale {
                        origin.x: paneBody.width * 0.5
                        origin.y: paneBody.height * 0.5
                        xScale: paneBody.settling ? canvasFrame.settleScale : 1.0
                        yScale: xScale
                    }
                    onLoaded: {
                        paneBody.syncViewHost()
                        if (paneBody.tabSlot && paneBody.tabSlot.isActive
                                && canvasFrame.tabManager
                                && canvasFrame.tabManager.startPageState === "handoff"
                                && item) {
                            var w = canvasFrame.Window ? canvasFrame.Window.window : null
                            var af = w ? w.activeFocusItem : null
                            if (!af || (af.objectName !== "urlInput" && af.objectName !== "paletteSearchInput"))
                                item.forceActiveFocus()
                        }
                    }
                    sourceComponent: Component {
                        RavelWebViewItem {
                            id: tabWebView
                            objectName: (paneBody.tabSlot && paneBody.tabSlot.isActive) ? "webView" : ("webView_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1))
                            x: 0
                            y: 0
                            width: paneBody.borrowedBy !== null ? paneBody.borrowedBy.width : paneBody.width
                            height: paneBody.borrowedBy !== null ? paneBody.borrowedBy.height : paneBody.height
                            tabId: paneBody.tabSlot ? paneBody.tabSlot.tabId : -1
                            workspaceProfileKey: paneBody.tabSlot ? paneBody.tabSlot.workspaceProfileKey : ""
                            workspaceId: paneBody.tabSlot ? paneBody.tabSlot.workspaceId : ""
                            privateSession: paneBody.tabSlot ? paneBody.tabSlot.workspaceSandboxed : false
                            essentialTab: paneBody.tabSlot ? paneBody.tabSlot.isEssential : false
                            agentLive: Boolean(paneBody.tabSlot
                                && RavelConfig.automationEnabled
                                && paneBody.tabSlot.agentActive
                                && paneBody.tabSlot.agentLive
                                && !paneBody.tabSlot.agentPaused
                                && !paneBody.tabSlot.paneVisible
                                && !paneBody.isInMiniRavel)
                            initialUrl: paneBody.tabSlot ? paneBody.tabSlot.initialUrl : ""
                            skipInitialStartPage: paneBody.tabSlot ? paneBody.tabSlot.skipStartPage : false
                            deferredLoad: paneBody.tabSlot ? !paneBody.tabSlot.isLoaded : true
                            pipHosted: paneBody.isInPip
                            visible: Boolean(paneBody.tabSlot && (paneBody.tabSlot.paneVisible || paneBody.borrowedBy !== null))
                            viewportLocked: paneBody.reparentingView || (canvasFrame.viewportLocked && paneBody.borrowedBy === null)
                            resizeThrottleActive: (canvasFrame.resizeThrottleActive || canvasFrame.splitResizing) && paneBody.borrowedBy === null
                            edgeFillColor: Theme.canvasBackdrop
                            cornerRadius: paneBody.isInMiniRavel ? canvasFrame.miniRavelCornerRadius
                                : (paneBody.isInPip ? canvasFrame.pipCornerRadius : canvasFrame.cornerRadius)
                            vimInputBlocked: paneBody.isInMiniRavel ? canvasFrame.miniRavelInputBlocked : (canvasFrame.sidebarPeeking
                                || canvasFrame.sidebarHasOpenOverlay
                                || canvasFrame.externalOverlayOpen
                                || canvasFrame.webContextMenuOpen
                                || canvasFrame.autofillPopupOpen
                                || canvasFrame.selectPopupOpen
                                || canvasFrame.findBarOpen
                                || canvasFrame.pasteConfirmBarVisible
                                || canvasFrame.beforeUnloadBarVisible
                                || canvasFrame.downloadPromptVisible
                                || canvasFrame.downloadNoticeVisible
                                || paneBody.readerOn
                                || paneBody.readerOverlayActive)
                            overlayCovered: (paneBody.isInMiniRavel
                                    ? canvasFrame.miniRavelOverlayCovered
                                    : paneBody.isInPip
                                    ? canvasFrame.pipControlsVisible
                                    : (canvasFrame.sidebarPeeking
                                        || canvasFrame.sidebarHasOpenOverlay
                                        || canvasFrame.externalOverlayOpen
                                        || canvasFrame.zoomIndicatorVisible
                                        || canvasFrame.webContextMenuOpen
                                        || canvasFrame.autofillPopupOpen
                                        || canvasFrame.selectPopupOpen
                                        || canvasFrame.findBarOpen
                                        || canvasFrame.pasteConfirmBarVisible
                                        || canvasFrame.beforeUnloadBarVisible
                                        || canvasFrame.downloadPromptVisible
                                        || canvasFrame.downloadNoticeVisible
                                        || mainStartPage.visible
                                        || VimHintController.active
                                        || canvasFrame.isSplitView
                                        || paneBody.showAgentChrome
                                        || paneBody.readerOn
                                        || paneBody.readerOverlayActive
                                        || tabWebView.crashed
                                        || tabWebView.unresponsive))
                                && tabWebView.usesWaylandSubsurface

                            // While the page is in Mini Ravel, that window shows its menus and lists.
                            onContextMenuRequested: function(ctx) {
                                if (paneBody.isInMiniRavel)
                                    return
                                if (autofillPopup.visible)
                                    autofillPopup.closeInternally()
                                canvasFrame.openWebContextMenu(tabWebView, ctx)
                            }

                            // A <select>'s list (or an <input list>'s suggestions) the page asks for.
                            onSelectDropdownChanged: {
                                if (!paneBody.isInMiniRavel)
                                    selectPopup.syncFromView(tabWebView)
                            }

                            onAutofillFieldDetected: function(ctx) {
                                if (!paneBody.isInMiniRavel)
                                    canvasFrame.handleAutofillFieldDetected(tabWebView, ctx)
                            }

                            onInlineAutofillDismissRequested: {
                                if (autofillPopup.visible && !autofillPopup.manualFocus
                                        && (autofillPopup.anchorView === tabWebView || canvasFrame._activeAutofillView === tabWebView)) {
                                    autofillPopup.closeInternally()
                                }
                                if (canvasFrame._activeAutofillView === tabWebView
                                        && canvasFrame._activeAutofillContext
                                        && !Boolean(canvasFrame._activeAutofillContext.manualTrigger)) {
                                    canvasFrame._activeAutofillContext = null
                                }
                            }

                            onNavigationStarted: {
                                if (canvasFrame._activeAutofillView === tabWebView && autofillPopup.visible)
                                    autofillPopup.closeInternally()
                            }

                            // RAV-56: a crashed page can't keep playing in Picture-in-Picture; bring
                            // it back to its tab, where the crash card offers Reload.
                            onCrashedChanged: {
                                if (tabWebView.crashed && paneBody.isInPip && canvasFrame.mediaController)
                                    canvasFrame.mediaController.exitPip(false)
                            }

                            onHasFrameChanged: {
                                if (tabWebView.hasFrame
                                        && paneBody.tabSlot
                                        && paneBody.tabSlot.isActive
                                        && canvasFrame.tabManager
                                        && canvasFrame.tabManager.startPageState === "handoff") {
                                    canvasFrame.tabManager.finishStartPageHandoff()
                                }
                            }

                            Component.onCompleted: {
                                if (canvasFrame.tabManager && paneBody.tabSlot)
                                    canvasFrame.tabManager.attachWebView(paneBody.tabSlot.tabId, tabWebView)
                            }

                            Component.onDestruction: {
                                if (canvasFrame.tabManager && paneBody.tabSlot)
                                    canvasFrame.tabManager.detachWebView(paneBody.tabSlot.tabId, tabWebView)
                            }
                        }
                    }
                }

                // Split-pane compact StartPage for "Split with new tab" draft panes (RAV-67)
                Loader {
                    id: splitDraftStartLoader
                    objectName: "splitDraftStartLoader_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                    anchors.fill: parent
                    z: 5
                    active: paneBody.isDraftSplitPane && Boolean(paneBody.tabSlot && paneBody.tabSlot.paneVisible)
                    sourceComponent: Component {
                        StartPage {
                            id: splitDraftStart
                            objectName: "splitDraftStartPage_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                            compact: true
                            tabManager: canvasFrame.tabManager
                            startPageController: canvasFrame.startPageController
                            onUrlSubmitted: function(rawUrl) {
                                var tid = paneBody.tabSlot ? paneBody.tabSlot.tabId : -1
                                if (canvasFrame.tabManager && tid >= 0) {
                                    canvasFrame.tabManager.activateTab(tid)
                                    canvasFrame.tabManager.navigateActive(rawUrl)
                                }
                            }
                            onEscapePressed: {
                                if (canvasFrame.tabManager && canvasFrame.tabManager.startPageState === "draft") {
                                    canvasFrame.tabManager.cancelDraft()
                                    return
                                }
                                var tid = paneBody.tabSlot ? paneBody.tabSlot.tabId : -1
                                if (canvasFrame.tabManager && tid >= 0)
                                    canvasFrame.tabManager.closeTab(tid)
                            }
                            Component.onCompleted: {
                                if (paneBody.tabSlot && paneBody.tabSlot.isActive) {
                                    Qt.callLater(function() {
                                        if (!splitDraftStart)
                                            return
                                        var w = splitDraftStart.Window ? splitDraftStart.Window.window : null
                                        var af = w ? w.activeFocusItem : null
                                        if (af && (af.objectName === "urlInput" || af.objectName === "paletteSearchInput"))
                                            return
                                        splitDraftStart.focusSearch(false)
                                    })
                                }
                            }
                        }
                    }
                }

                // Native Reader Mode overlay (RAV-45): sits above webViewLoader without touching the live page
                Loader {
                    id: readerLoader
                    anchors.fill: parent
                    z: 2
                    active: paneBody.readerOverlayActive && Boolean(paneBody.tabSlot && paneBody.tabSlot.internalPage === "")
                    onLoaded: {
                        if (item && paneBody.tabSlot && paneBody.tabSlot.isActive && paneBody.readerOn)
                            item.forceActiveFocus()
                    }
                    sourceComponent: Component {
                        ReaderOverlay {
                            tabManager: canvasFrame.tabManager
                            tabId: paneBody.tabSlot ? paneBody.tabSlot.tabId : -1
                            isActivePane: Boolean(paneBody.tabSlot && paneBody.tabSlot.isActive)
                            agentBlocked: Boolean(paneBody.tabSlot && (paneBody.tabSlot.agentOpened || paneBody.tabSlot.agentActive))
                            cornerRadius: canvasFrame.cornerRadius
                            articleModel: (canvasFrame.tabManager && paneBody.tabSlot)
                                ? canvasFrame.tabManager.readerArticleModel(paneBody.tabSlot.tabId)
                                : null
                            onExitFinished: {
                                if (!paneBody.readerOn)
                                    paneBody.readerOverlayActive = false
                            }
                        }
                    }
                }

                // Native QML internal page host (e.g. ravel://settings, §3.2)
                Loader {
                    id: internalPageLoader
                    anchors.fill: parent
                    z: 3
                    active: Boolean(paneBody.tabSlot && paneBody.tabSlot.internalPage === "settings" && (paneBody.tabSlot.paneVisible || paneBody.internalEverShown))
                    sourceComponent: Component {
                        SettingsPage {
                            objectName: "settingsPage_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                            tabManager: canvasFrame.tabManager
                            tabId: paneBody.tabSlot ? paneBody.tabSlot.tabId : -1
                            // Route path plus the #setting anchor (RAV-51 deep links).
                            section: (canvasFrame.tabManager && paneBody.tabSlot)
                                ? (canvasFrame.tabManager.internalSectionForUrl(paneBody.tabSlot.url)
                                    + (canvasFrame.tabManager.internalAnchorForUrl(paneBody.tabSlot.url).length > 0
                                        ? "#" + canvasFrame.tabManager.internalAnchorForUrl(paneBody.tabSlot.url) : ""))
                                : "general"
                            hostMode: "tab"
                            paneActive: paneBody.tabSlot ? paneBody.tabSlot.isActive : false
                            cornerRadius: canvasFrame.cornerRadius
                            onMoveToPeekRequested: function(tid) {
                                canvasFrame.moveSettingsToPeekRequested(tid)
                            }
                        }
                    }
                }

                // Clean lightweight sleeping-tab placeholder when the active sole tab or a split pane is unloaded (RAV-32)
                Loader {
                    id: sleepingPlaceholderLoader
                    anchors.fill: parent
                    z: 4
                    active: Boolean(paneBody.tabSlot && paneBody.tabSlot.paneVisible && !paneBody.tabSlot.isLoaded && paneBody.tabSlot.internalPage === "")
                    sourceComponent: Component {
                        Rectangle {
                            id: sleepingPlaceholder
                            objectName: "sleepingTabPlaceholder_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                            anchors.fill: parent
                            visible: Boolean(paneBody.tabSlot && paneBody.tabSlot.paneVisible && !paneBody.tabSlot.isLoaded && paneBody.tabSlot.internalPage === "")
                            radius: canvasFrame.cornerRadius
                            color: Theme.canvasBackdrop

                            Column {
                                anchors.centerIn: parent
                                spacing: 8
                                width: Math.min(340, Math.max(120, parent.width - 32))

                                Text {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    text: (paneBody.tabSlot && paneBody.tabSlot.title.length > 0) ? paneBody.tabSlot.title : qsTr("Unloaded Tab")
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody + 2
                                    font.weight: Theme.fontWeightSemiBold
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }

                                Text {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    text: qsTr("Unloaded to save memory \u00B7 Click anywhere to reload")
                                    color: Theme.textSecondary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall + 1
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                }
                            }

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    if (canvasFrame.tabManager && paneBody.tabSlot)
                                        canvasFrame.tabManager.activateTab(paneBody.tabSlot.tabId)
                                }
                            }
                        }
                    }
                }

                // RAV-56: crash card / "not responding" notice over a page whose renderer crashed,
                // was ended for its memory use, or stopped answering.
                Loader {
                    id: pageProblemLoader
                    anchors.fill: parent
                    z: 5
                    active: paneBody.problemCardEverShown && Boolean(paneBody.webViewItem)
                    sourceComponent: Component {
                        PageProblemCard {
                            objectName: "pageProblemCard_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                            webView: paneBody.webViewItem
                            cornerRadius: canvasFrame.cornerRadius
                            visible: (showing || opacity > 0.01) && paneBody.borrowedBy === null
                        }
                    }
                }

                // Sleek glass placeholder when this tab's live video is currently playing in floating PiP (RAV-30)
                Loader {
                    id: pipSourcePlaceholderLoader
                    anchors.fill: parent
                    z: 4
                    active: paneBody.pipPlaceholderEverShown
                        || Boolean(paneBody.tabSlot && paneBody.tabSlot.paneVisible && paneBody.tabSlot.isLoaded && paneBody.isInPip && paneBody.tabSlot.internalPage === "")
                    sourceComponent: Component {
                        Rectangle {
                            id: pipSourcePlaceholder
                            objectName: "pipSourcePlaceholder_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                            anchors.fill: parent
                            visible: Boolean(paneBody.tabSlot && paneBody.tabSlot.paneVisible && paneBody.tabSlot.isLoaded && paneBody.isInPip && paneBody.tabSlot.internalPage === "")
                            radius: canvasFrame.cornerRadius
                            color: Theme.canvasBackdrop

                            Column {
                                anchors.centerIn: parent
                                spacing: 12
                                width: Math.min(340, Math.max(160, parent.width - 32))

                                Item {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    width: 44
                                    height: 34

                                    Rectangle {
                                        anchors.fill: parent
                                        radius: 6
                                        color: Theme.withA(Theme.workspaceAccent, 0.14)
                                        border.width: 1.5
                                        border.color: Theme.withA(Theme.workspaceAccent, 0.55)
                                    }
                                    Rectangle {
                                        width: 18
                                        height: 12
                                        radius: 3
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        anchors.rightMargin: 5
                                        anchors.bottomMargin: 5
                                        color: Theme.workspaceAccent
                                    }
                                }

                                Text {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    text: qsTr("Playing in Picture-in-Picture")
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody + 2
                                    font.weight: Theme.fontWeightSemiBold
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                }

                                Text {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    visible: Boolean(paneBody.tabSlot && paneBody.tabSlot.title.length > 0)
                                    text: paneBody.tabSlot ? paneBody.tabSlot.title : ""
                                    color: Theme.textSecondary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall + 1
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }

                                Rectangle {
                                    id: returnFromPipBtn
                                    objectName: "pipReturnToTabButton_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    width: returnFromPipLabel.implicitWidth + 24
                                    height: 30
                                    radius: Theme.radiusButton
                                    color: returnFromPipMouse.containsMouse
                                        ? Theme.withA(Theme.workspaceAccent, 0.26)
                                        : Theme.withA(Theme.workspaceAccent, 0.16)
                                    border.width: 1
                                    border.color: Theme.withA(Theme.workspaceAccent, 0.50)

                                    Text {
                                        id: returnFromPipLabel
                                        anchors.centerIn: parent
                                        text: qsTr("Return to tab")
                                        color: Theme.workspaceAccent
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                    }

                                    MouseArea {
                                        id: returnFromPipMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            if (canvasFrame.mediaController)
                                                canvasFrame.mediaController.returnToPipTab()
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Per-pane framing rim drawn above the web canvas; enabled: false so it never eats input (§1.1, RAV-29, RAV-32).
                Rectangle {
                    objectName: "paneRim_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                    anchors.fill: parent
                    z: 5
                    opacity: canvasFrame.rimOpacity
                    visible: opacity > 0.001 && !paneBody.showAgentChrome
                    color: "transparent"
                    radius: canvasFrame.cornerRadius
                    border.width: (canvasFrame.isSplitView && paneBody.tabSlot && paneBody.tabSlot.isActive) ? 1.5 : Theme.borderWidth
                    border.color: (canvasFrame.isSplitView && paneBody.tabSlot && paneBody.tabSlot.isActive)
                        ? Theme.withA(Theme.workspaceAccent, 0.55)
                        : Theme.canvasRim
                    enabled: false
                }

                // Visible colored agent rim glow + control pill ONLY instantiated when an assistant drives this tab (RAV-11b).
                Loader {
                    id: agentChromeLoader
                    anchors.fill: parent
                    z: 6
                    active: paneBody.agentChromeEverShown || paneBody.showAgentChrome
                    sourceComponent: Component {
                        Item {
                            anchors.fill: parent

                            Rectangle {
                                id: agentRim
                                objectName: "agentRim_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                                anchors.fill: parent
                                visible: paneBody.showAgentChrome
                                color: "transparent"
                                radius: canvasFrame.cornerRadius
                                border.width: 2
                                border.color: (paneBody.tabSlot && paneBody.tabSlot.agentPaused)
                                    ? Theme.withA(Theme.workspaceAccent, 0.48)
                                    : Theme.withA(Qt.tint(Theme.workspaceAccent, "#3838BDF8"), 0.90)
                                enabled: false

                                Rectangle {
                                    anchors.fill: parent
                                    anchors.margins: 2
                                    radius: Math.max(0, canvasFrame.cornerRadius - 2)
                                    color: "transparent"
                                    border.width: 1
                                    border.color: (paneBody.tabSlot && paneBody.tabSlot.agentPaused)
                                        ? Theme.withA(Theme.workspaceAccent, 0.16)
                                        : Theme.withA(Qt.tint(Theme.workspaceAccent, "#3838BDF8"), 0.28)
                                    enabled: false
                                }
                            }

                            Rectangle {
                                id: agentControlPill
                                objectName: "agentControlPill_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                                visible: paneBody.showAgentChrome
                                z: 18
                                anchors.top: parent.top
                                anchors.topMargin: 10
                                anchors.horizontalCenter: parent.horizontalCenter
                                height: 32
                                width: Math.min(Math.max(120, parent.width - 24), agentControlRow.implicitWidth + 18)
                                radius: height / 2
                                color: Theme.popover
                                border.width: 1
                                border.color: (paneBody.tabSlot && paneBody.tabSlot.agentPaused)
                                    ? Theme.withA(Theme.workspaceAccent, 0.42)
                                    : Theme.withA(Qt.tint(Theme.workspaceAccent, "#3838BDF8"), 0.72)

                                Row {
                                    id: agentControlRow
                                    anchors.centerIn: parent
                                    spacing: 8

                                    Rectangle {
                                        width: 7
                                        height: 7
                                        radius: 3.5
                                        anchors.verticalCenter: parent.verticalCenter
                                        color: (paneBody.tabSlot && paneBody.tabSlot.agentPaused)
                                            ? Theme.withA(Theme.workspaceAccent, 0.55)
                                            : Qt.tint(Theme.workspaceAccent, "#3838BDF8")
                                    }

                                    WonderIcon {
                                        anchors.verticalCenter: parent.verticalCenter
                                        name: "sparkle"
                                        opticalSize: 16
                                        color: (paneBody.tabSlot && paneBody.tabSlot.agentPaused) ? Theme.textSecondary : Theme.workspaceAccent
                                    }

                                    Text {
                                        objectName: "agentStatusLabel_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: (paneBody.tabSlot && paneBody.tabSlot.agentPaused) ? qsTr("Assistant paused") : qsTr("Assistant active")
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.weight: Theme.fontWeightMedium
                                        font.hintingPreference: Font.PreferNoHinting
                                    }

                                    Rectangle {
                                        id: agentPauseBtn
                                        objectName: "agentPauseButton_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                                        anchors.verticalCenter: parent.verticalCenter
                                        height: 22
                                        width: agentPauseRow.implicitWidth + 14
                                        radius: height / 2
                                        color: agentPauseMouse.containsMouse ? Theme.fillHover : Theme.fillMuted
                                        border.width: Theme.borderWidth
                                        border.color: Theme.stroke

                                        Row {
                                            id: agentPauseRow
                                            anchors.centerIn: parent
                                            spacing: 4

                                            WonderIcon {
                                                anchors.verticalCenter: parent.verticalCenter
                                                name: (paneBody.tabSlot && paneBody.tabSlot.agentPaused) ? "play" : "pause"
                                                opticalSize: 16
                                                color: Theme.textPrimary
                                            }

                                            Text {
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: (paneBody.tabSlot && paneBody.tabSlot.agentPaused) ? qsTr("Resume") : qsTr("Pause")
                                                color: Theme.textPrimary
                                                font.family: Theme.fontFamily
                                                font.pixelSize: Theme.fontSmall
                                                font.weight: Theme.fontWeightMedium
                                                font.hintingPreference: Font.PreferNoHinting
                                            }
                                        }

                                        MouseArea {
                                            id: agentPauseMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                if (!canvasFrame.tabManager || !paneBody.tabSlot)
                                                    return
                                                if (paneBody.tabSlot.agentPaused)
                                                    canvasFrame.tabManager.resumeAgentOnTab(paneBody.tabSlot.tabId)
                                                else
                                                    canvasFrame.tabManager.pauseAgentOnTab(paneBody.tabSlot.tabId)
                                            }
                                        }
                                    }

                                    Rectangle {
                                        id: agentTakeOverBtn
                                        objectName: "agentTakeOverButton_" + (paneBody.tabSlot ? paneBody.tabSlot.tabId : -1)
                                        anchors.verticalCenter: parent.verticalCenter
                                        height: 22
                                        width: agentTakeOverLabel.implicitWidth + 14
                                        radius: height / 2
                                        color: agentTakeOverMouse.containsMouse
                                            ? Theme.withA(Theme.workspaceAccent, 0.28)
                                            : Theme.withA(Theme.workspaceAccent, 0.18)
                                        border.width: Theme.borderWidth
                                        border.color: Theme.withA(Theme.workspaceAccent, 0.55)

                                        Text {
                                            id: agentTakeOverLabel
                                            anchors.centerIn: parent
                                            text: qsTr("Take Over")
                                            color: Theme.textPrimary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontSmall
                                            font.weight: Theme.fontWeightSemiBold
                                            font.hintingPreference: Font.PreferNoHinting
                                        }

                                        MouseArea {
                                            id: agentTakeOverMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                if (canvasFrame.tabManager && paneBody.tabSlot)
                                                    canvasFrame.tabManager.takeOverAgentTab(paneBody.tabSlot.tabId)
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        Repeater {
            id: tabRepeater
            model: canvasFrame.tabManager

            delegate: Item {
                id: tabSlot
                objectName: "webCanvasPane_" + tabSlot.tabId

                required property int tabId
                required property string title
                required property string url
                required property string initialUrl
                required property string internalPage
                required property bool skipStartPage
                required property bool isDraft
                required property bool isActive
                required property bool isLoaded
                required property bool agentActive
                required property bool agentPaused
                required property bool agentOpened
                required property bool agentLive
                required property bool isEssential
                required property bool workspaceSandboxed
                required property string workspaceId
                required property string workspaceProfileKey
                required property int paneIndex
                required property string readerState
                required property bool readerOn
                required property bool inMiniRavel

                readonly property bool paneVisible: paneIndex >= 0 && (!canvasFrame.splitSqueezed
                    || canvasFrame.frontPanes.some(function(pane) { return Number(pane.tabId) === tabSlot.tabId }))
                // True one-way latches (initialized to false, latched imperatively so discarding
                // an already-loaded tab never destroys its RavelWebViewItem / paneBody).
                property bool everLoaded: false
                property bool slotMaterialized: false

                Component.onCompleted: {
                    if (tabSlot.isLoaded)
                        everLoaded = true
                    if (tabSlot.isLoaded || tabSlot.paneVisible)
                        slotMaterialized = true
                }
                onIsLoadedChanged: {
                    if (isLoaded) {
                        everLoaded = true
                        slotMaterialized = true
                    }
                }
                onPaneVisibleChanged: {
                    if (paneVisible)
                        slotMaterialized = true
                }

                readonly property var paneGeom: paneVisible
                    ? canvasFrame.paneRectForTab(tabId, viewStack.width, viewStack.height)
                    : ({ x: 0, y: 0, width: Math.max(2, viewStack.width), height: viewStack.height })
                readonly property Item pageBody: paneContentLoader.item
                readonly property Item webViewItem: paneContentLoader.item ? paneContentLoader.item.webViewItem : null
                readonly property Item internalPageItem: paneContentLoader.item ? paneContentLoader.item.internalPageItem : null
                readonly property Item readerOverlayItem: paneContentLoader.item ? paneContentLoader.item.readerOverlayItem : null
                readonly property bool readerCoversWebView: Boolean(paneContentLoader.item && paneContentLoader.item.readerCoversWebView)

                x: paneGeom.x
                y: paneGeom.y
                width: paneGeom.width
                height: paneGeom.height
                visible: paneVisible
                z: pageBody && pageBody.pageRaised ? 10 : 0

                Behavior on x {
                    enabled: canvasFrame.fullscreenAnimating && Motion.scale > 0
                    NumberAnimation {
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Behavior on y {
                    enabled: canvasFrame.fullscreenAnimating && Motion.scale > 0
                    NumberAnimation {
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Behavior on width {
                    enabled: canvasFrame.fullscreenAnimating && Motion.scale > 0
                    NumberAnimation {
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Behavior on height {
                    enabled: canvasFrame.fullscreenAnimating && Motion.scale > 0
                    NumberAnimation {
                        duration: Motion.fullscreenMs
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

                Loader {
                    id: paneContentLoader
                    readonly property Item slotItem: tabSlot
                    anchors.fill: parent
                    active: tabSlot.slotMaterialized
                    sourceComponent: paneContentComponent
                }
            }
        }

        PageDropZone {
            id: pageDropZone
            objectName: "pageDropZone"
            anchors.fill: parent
            z: 5
            tabManager: canvasFrame.tabManager
            row: canvasFrame.paneRow ? canvasFrame.paneRow
                : SplitReorder.layout(canvasFrame.frontPanes, viewStack.width, viewStack.height, canvasFrame.paneGap)
            gap: canvasFrame.paneGap
            squeezed: canvasFrame.splitSqueezed
            cornerRadius: canvasFrame.cornerRadius
            bodyForTab: canvasFrame.pageBodyForTab
        }

        // Draggable Split View dividers centered on each 6 px transparent gutter (RAV-29), between pages and
        // between the two lines of pages (RAV-309).
        Repeater {
            id: dividerRepeater
            model: canvasFrame.paneRow && !canvasFrame.splitSqueezed ? canvasFrame.paneRow.gaps.length : 0

            delegate: Item {
                id: splitDivider
                required property int index
                objectName: "splitDivider_" + index

                readonly property var between: canvasFrame.paneRow && index < canvasFrame.paneRow.gaps.length
                    ? canvasFrame.paneRow.gaps[index] : null
                readonly property bool upright: !between || between.vertical
                readonly property int grabSize: 10

                x: !between ? 0 : (upright ? Math.round(between.x + (between.width - grabSize) * 0.5) : between.x)
                y: !between ? 0 : (upright ? between.y : Math.round(between.y + (between.height - grabSize) * 0.5))
                width: !between ? 0 : (upright ? grabSize : between.width)
                height: !between ? 0 : (upright ? between.height : grabSize)
                z: 15
                visible: !canvasFrame.pageDragActive && !pageDropZone.shown

                Rectangle {
                    id: dividerPill
                    objectName: "splitDividerPill_" + splitDivider.index
                    // In a gap that lies flat the middle is the handle of the page below, so the grip goes with
                    // the pointer.
                    x: splitDivider.upright ? Math.round((parent.width - width) * 0.5)
                        : Math.round(Math.max(4, Math.min(parent.width - width - 4, dividerMouse.mouseX - width * 0.5)))
                    y: Math.round((parent.height - height) * 0.5)
                    width: splitDivider.upright ? Theme.resizeGripWidth : Theme.resizeGripHeight
                    height: splitDivider.upright ? Theme.resizeGripHeight : Theme.resizeGripWidth
                    radius: 1
                    color: dividerMouse.dragging
                        ? Theme.withA(Theme.workspaceAccent, 0.65)
                        : Theme.resizeGrip
                    opacity: (dividerMouse.containsMouse || dividerMouse.dragging) ? 1.0 : 0.0

                    Behavior on opacity {
                        OpacityAnimator {
                            duration: Motion.fast
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }

                    Behavior on color {
                        ColorAnimation {
                            duration: Motion.fast
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }
                }

                MouseArea {
                    id: dividerMouse
                    objectName: "splitDividerMouse_" + splitDivider.index
                    anchors.fill: parent
                    hoverEnabled: true
                    preventStealing: true
                    cursorShape: splitDivider.upright ? Qt.SplitHCursor : Qt.SplitVCursor

                    property real startAt: 0
                    // The size of what is on each side when the press began.
                    property real sizeBefore: 0
                    property real sizeAfter: 0
                    property bool dragging: false

                    function along(mouse) {
                        var at = mapToGlobal(mouse.x, mouse.y)
                        return splitDivider.upright ? at.x : at.y
                    }

                    function finish() {
                        var wasDragging = dragging
                        dragging = false
                        canvasFrame.splitResizing = false
                        if (wasDragging && canvasFrame.tabManager)
                            canvasFrame.tabManager.commitSplitPaneRatios()
                    }

                    onPressed: function(mouse) {
                        if (!splitDivider.between)
                            return
                        startAt = along(mouse)
                        var sizes = splitDivider.upright ? canvasFrame.paneRow.width : canvasFrame.paneRow.height
                        sizeBefore = sizes[splitDivider.between.before]
                        sizeAfter = sizes[splitDivider.between.after]
                        dragging = true
                        canvasFrame.splitResizing = true
                    }

                    onPositionChanged: function(mouse) {
                        if (!pressed || !dragging || !canvasFrame.tabManager || !splitDivider.between)
                            return
                        canvasFrame.tabManager.resizeSplit(canvasFrame.tabManager.activeSplitGroupId,
                            splitDivider.between.before, splitDivider.between.after,
                            (sizeBefore + along(mouse) - startAt) / (sizeBefore + sizeAfter), false)
                    }

                    onReleased: finish()
                    onCanceled: finish()

                    onDoubleClicked: {
                        dragging = false
                        canvasFrame.splitResizing = false
                        if (canvasFrame.tabManager && canvasFrame.tabManager.activeSplitGroupId.length > 0)
                            canvasFrame.tabManager.resetSplitPaneRatios(canvasFrame.tabManager.activeSplitGroupId)
                    }
                }
            }
        }

        // Inline clipboard read confirmation bar (only shown for scripted navigator.clipboard.read*())
        PermissionPromptBar {
            id: pasteConfirmBar
            objectName: "pasteConfirmBar"
            visible: canvasFrame.pasteConfirmBarVisible
            anchors.top: parent.top
            anchors.topMargin: Theme.spaceSm
            anchors.horizontalCenter: parent.horizontalCenter
            iconName: "copy"
            message: qsTr("Allow this page to read your clipboard?")
            allowText: qsTr("Allow Paste")
            denyText: qsTr("Deny")
            allowObjectName: "pasteConfirmAllowButton"
            denyObjectName: "pasteConfirmDenyButton"
            onAllowClicked: {
                if (canvasFrame.tabManager && canvasFrame.tabManager.activeWebView)
                    canvasFrame.tabManager.activeWebView.answerPasteConfirmation(true)
            }
            onDenyClicked: {
                if (canvasFrame.tabManager && canvasFrame.tabManager.activeWebView)
                    canvasFrame.tabManager.activeWebView.answerPasteConfirmation(false)
            }
        }

        // RAV-57 M6: a page started more downloads without a fresh click; they wait here.
        PermissionPromptBar {
            id: downloadPromptBar
            objectName: "downloadPromptBar"
            visible: canvasFrame.downloadPromptVisible
            anchors.top: parent.top
            anchors.topMargin: Theme.spaceSm + (pasteConfirmBar.visible ? pasteConfirmBar.height + Theme.spaceSm : 0)
            anchors.horizontalCenter: parent.horizontalCenter
            iconName: "download"
            subject: canvasFrame.downloadPromptSubject(canvasFrame.downloadPrompt.site)
            message: canvasFrame.downloadPromptMessage(canvasFrame.downloadPrompt.count, canvasFrame.downloadPrompt.more)
            allowText: qsTr("Allow")
            denyText: qsTr("Block")
            subjectObjectName: "downloadPromptSite"
            messageObjectName: "downloadPromptMessage"
            allowObjectName: "downloadPromptAllowButton"
            denyObjectName: "downloadPromptBlockButton"
            onAllowClicked: {
                if (canvasFrame.tabManager && canvasFrame.tabManager.activeWebView)
                    DownloadGuard.answerPrompt(canvasFrame.tabManager.activeWebView, true)
            }
            onDenyClicked: {
                if (canvasFrame.tabManager && canvasFrame.tabManager.activeWebView)
                    DownloadGuard.answerPrompt(canvasFrame.tabManager.activeWebView, false)
            }
        }

        // RAV-57: files the person allowed that couldn't be fetched again (blob: or data:
        // addresses, or a request that failed); the page has to start them again.
        PermissionPromptBar {
            id: downloadNoticeBar
            objectName: "downloadNoticeBar"
            visible: canvasFrame.downloadNoticeVisible
            anchors.top: parent.top
            anchors.topMargin: Theme.spaceSm + (pasteConfirmBar.visible ? pasteConfirmBar.height + Theme.spaceSm : 0)
            anchors.horizontalCenter: parent.horizontalCenter
            iconName: "download"
            message: canvasFrame.downloadNoticeMessage(canvasFrame.downloadPrompt.notice, canvasFrame.downloadPrompt.noticeFiles)
            allowText: qsTr("OK")
            denyText: ""
            messageObjectName: "downloadNoticeMessage"
            allowObjectName: "downloadNoticeOkButton"
            onAllowClicked: {
                if (canvasFrame.tabManager && canvasFrame.tabManager.activeWebView)
                    DownloadGuard.dismissNotice(canvasFrame.tabManager.activeWebView)
            }
        }

        // RAV-73: in-canvas Leave / Stay confirmation when a page asks beforeunload on close or quit.
        PermissionPromptBar {
            id: beforeUnloadBar
            objectName: "beforeUnloadBar"
            visible: canvasFrame.beforeUnloadBarVisible
            anchors.top: parent.top
            anchors.topMargin: Theme.spaceSm
                + (pasteConfirmBar.visible ? pasteConfirmBar.height + Theme.spaceSm : 0)
                + ((downloadPromptBar.visible || downloadNoticeBar.visible) ? downloadPromptBar.height + Theme.spaceSm : 0)
            anchors.horizontalCenter: parent.horizontalCenter
            iconName: "warning"
            emphasizeDeny: true
            message: qsTr("This page has changes that may not be saved.")
            allowText: qsTr("Leave")
            denyText: qsTr("Stay")
            messageObjectName: "beforeUnloadMessage"
            allowObjectName: "beforeUnloadLeaveButton"
            denyObjectName: "beforeUnloadStayButton"
            onAllowClicked: {
                if (canvasFrame.tabManager && canvasFrame.tabManager.activeWebView)
                    canvasFrame.tabManager.activeWebView.answerBeforeUnload(true)
            }
            onDenyClicked: {
                if (canvasFrame.tabManager && canvasFrame.tabManager.activeWebView)
                    canvasFrame.tabManager.activeWebView.answerBeforeUnload(false)
            }
        }

        // Link hover preview pill (composites natively above the rounded web canvas in
        // qt-dmabuf and qsg-texture modes; only hidden in wayland-dmabuf fallback mode where
        // RavelWebViewItem renders the pill on a Wayland wl_shm overlay subsurface).
        Rectangle {
            id: hoverPreviewPill
            objectName: "hoverPreviewPill"
            x: canvasFrame.hoveredPaneRect.x + Theme.spaceSm
            y: canvasFrame.hoveredPaneRect.y + canvasFrame.hoveredPaneRect.height - height - Theme.spaceSm
            z: 20
            height: Theme.rowHeight - Theme.spaceXs
            width: Math.min(hoverText.implicitWidth + Theme.spaceMd, Math.max(24, canvasFrame.hoveredPaneRect.width - Theme.spaceMd))
            radius: Theme.radiusSm
            color: Theme.popover
            border.width: Theme.borderWidth
            border.color: Theme.popoverStroke
            visible: canvasFrame.tabManager !== null
                && canvasFrame.tabManager.activeHoveredUrl.length > 0
                && canvasFrame.tabManager.activePresentationMode !== "wayland-dmabuf"
                && !canvasFrame.tabManager.activeReaderOn
                && !mainStartPage.startPageShown

            Text {
                id: hoverText
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.spaceSm
                anchors.rightMargin: Theme.spaceSm
                text: canvasFrame.tabManager ? canvasFrame.tabManager.activeHoveredUrl : ""
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideMiddle
            }
        }
    }

    // The handles in the frame above the pages of a split (RAV-264).
    SplitPageHandles {
        id: pageHandles
        objectName: "splitPageHandles"
        anchors.fill: parent
        z: 11
        visible: canvasFrame.pageHandlesShown
        tabManager: canvasFrame.tabManager
        splitGroupId: canvasFrame.tabManager ? canvasFrame.tabManager.activeSplitGroupId : ""
        row: canvasFrame.paneRow
        gap: canvasFrame.paneGap
        dropZone: pageDropZone
        pages: canvasFrame.splitPanes
        frameHeight: canvasFrame.inset
        bodyForTab: canvasFrame.pageBodyForTab
        hintBlocked: canvasFrame.splitResizing || canvasFrame.sidebarPeeking || canvasFrame.sidebarHasOpenOverlay
            || canvasFrame.externalOverlayOpen || canvasFrame.webContextMenuOpen
    }

    function computeStartPageSearchRect() {
        if (mainStartPage.visible && mainStartPage.showsSetupDone)
            return mainStartPage.searchFieldRect
        var w = Math.min(560, Math.max(260, canvasFrame.width - 48))
        var sx = Math.round((canvasFrame.width - w) * 0.5)
        var headerOffset = mainStartPage ? mainStartPage.searchSlotOffsetY : 32
        var sy = Math.max(48, Math.round(canvasFrame.height * 0.23)) + headerOffset
        return Qt.rect(sx, sy, w, 48)
    }

    // Calm Ravel-drawn Start Page overlay (RAV-67): zero WebContent process until user commits.
    // Width/height short-circuit to 0 while hidden so QML unsubscribes from parent geometry
    // during canvas resize animations (e.g. sidebar-dock).
    StartPage {
        id: mainStartPage
        objectName: "startPageRoot"
        x: 0
        y: 0
        width: visible ? parent.width : 0
        height: visible ? parent.height : 0
        z: 12
        tabManager: canvasFrame.tabManager
        startPageController: canvasFrame.startPageController
        searchBoxOnlyMode: RavelConfig.newTabPage === "search-box"
        searchBoxPopupOpen: canvasFrame.externalOverlayOpen
        afterSetup: OnboardingManager.justFinished
        iconTravels: canvasFrame.welcomeIconTravels
        onVisibleChanged: if (!visible) OnboardingManager.justFinished = false
        cornerRadius: canvasFrame.cornerRadius

        readonly property string _spState: canvasFrame.startPageController
            ? String(canvasFrame.startPageController.startPageState || "none")
            : (canvasFrame.tabManager ? String(canvasFrame.tabManager.startPageState || "none") : "none")
        readonly property int _spActiveTab: canvasFrame.startPageController
            ? Number(canvasFrame.startPageController.windowActiveTabId)
            : (canvasFrame.tabManager ? Number(canvasFrame.tabManager.activeTabId) : -1)
        readonly property bool startPageShown: _spState !== "none" && (_spActiveTab < 0 || _spState === "handoff")

        opacity: startPageShown ? 1.0 : 0.0
        visible: opacity > 0.001 || startPageShown
        enabled: startPageShown && _spState !== "handoff"
        onSearchBoxRequested: canvasFrame.searchBoxRequested()

        Behavior on opacity {
            enabled: Motion.fadesAllowed
            NumberAnimation {
                duration: mainStartPage.startPageShown ? Motion.base : Motion.loadHandoff
                easing.type: Easing.BezierSpline
                easing.bezierCurve: mainStartPage.startPageShown ? Motion.easeOutCurve : Motion.easeInCurve
            }
        }
    }

    // Native frosted web-page right-click context menu (RAV-10).
    PopoverCard {
        id: webContextMenu
        objectName: "webContextMenu"
        cardMinWidth: 216
        cardMaxWidth: 340
        onMenuItemTriggered: function(actionId) {
            canvasFrame.handleWebContextMenuAction(actionId)
        }
    }

    // Native frosted inline password & TOTP autofill dropdown (RAV-9).
    AutofillPopup {
        id: autofillPopup
        objectName: "autofillPopup"
        onCredentialSelected: function(providerId, itemId, totpOnly) {
            var ctx = canvasFrame._activeAutofillContext
            if (!ctx)
                return
            var tid = Number(ctx.tabId !== undefined ? ctx.tabId : -1)
            var origin = String(ctx.origin || "")
            var kind = String(ctx.fieldKind || "")
            CredentialManager.fillCredential(tid, origin, providerId, itemId, Boolean(totpOnly), kind, String(ctx.fieldToken || ""))
            if (canvasFrame.tabManager)
                canvasFrame.tabManager.focusActiveWebView()
        }
        onRefreshRequested: {
            var ctx = canvasFrame._activeAutofillContext
            if (!ctx)
                return
            canvasFrame._autofillTryingAgain = true
            CredentialManager.retryForOrigin(String(ctx.origin || ""), Number(ctx.tabId !== undefined ? ctx.tabId : -1))
        }
        onAboutToHide: {
            if (!closedInternally && !closedBySelection && (closedByEscape || manualFocus) && canvasFrame.tabManager)
                canvasFrame.tabManager.focusActiveWebView()
        }
    }

    // The list of a web page's <select> (and an <input list>'s suggestions), for every pane.
    SelectPopup {
        id: selectPopup
        objectName: "selectPopup"
    }

    Connections {
        target: canvasFrame.tabManager
        function onActiveTabChanged() {
            if (autofillPopup.visible)
                autofillPopup.closeInternally()
        }
    }

    Connections {
        target: CredentialManager
        function onOriginQueryReady(tabId, origin, entries, statusMessage) {
            var ctx = canvasFrame._activeAutofillContext
            var view = canvasFrame._activeAutofillView
            if (!ctx || !view)
                return
            var ctxTabId = Number(ctx.tabId !== undefined ? ctx.tabId : -1)
            if (ctxTabId !== tabId || String(ctx.origin || "") !== String(origin || ""))
                return
            if (canvasFrame.tabManager && canvasFrame.tabManager.activeTabId !== tabId)
                return
            var hasEntries = entries && entries.length > 0
            var manual = Boolean(ctx.manualTrigger)
            // "Try again" always gets its answer in the pop-out, unless it was closed meanwhile.
            var tryingAgain = canvasFrame._autofillTryingAgain
            if (tryingAgain && !autofillPopup.visible)
                return
            if (!hasEntries && !manual && !tryingAgain) {
                if (autofillPopup.visible)
                    autofillPopup.closeInternally()
                return
            }
            var kind = String(ctx.fieldKind || "username")
            if (!manual && !tryingAgain && kind === "otp") {
                var anyTotp = false
                if (RavelConfig.credentialsFillTotp && entries) {
                    for (var i = 0; i < entries.length; ++i) {
                        if (entries[i] && Boolean(entries[i].hasTotp)) {
                            anyTotp = true
                            break
                        }
                    }
                }
                if (!anyTotp) {
                    if (autofillPopup.visible)
                        autofillPopup.closeInternally()
                    return
                }
            }
            var rect = {
                x: Number(ctx.x || 0),
                y: Number(ctx.y || 0),
                width: Number(ctx.width || 240),
                height: Number(ctx.height || 34)
            }
            // The site of the login box, which may be in a frame of the page.
            var host = CredentialManager.displayHostForUrl(String(origin))
            autofillPopup.openForField(view, rect, origin, host, entries, kind, String(statusMessage || ""), manual)
        }
    }

    // Built-in Vim link hints overlay anchored to the active web pane (RAV-12).
    VimHintOverlay {
        id: vimHintOverlay
        objectName: "vimHintOverlay"
        z: 25
        tabManager: canvasFrame.tabManager
        x: canvasFrame.activePaneRect.x
        y: canvasFrame.activePaneRect.y
        width: canvasFrame.activePaneRect.width
        height: canvasFrame.activePaneRect.height
    }

    Connections {
        target: VimHintController
        function onHintRejectedToast(message) {
            canvasFrame.webContextToastRequested(String(message || ""), false)
        }
    }

    // Floating frosted Find-in-Page capsule anchored top-right inside active pane (RAV-35).
    FindBar {
        id: findBar
        objectName: "findBar"
        tabManager: canvasFrame.tabManager
        backdropSourceItem: viewStack
        x: Math.max(12, Math.round(canvasFrame.activePaneRect.x + canvasFrame.activePaneRect.width - width - 14))
        y: canvasFrame.activePaneRect.y + 12
    }
}
