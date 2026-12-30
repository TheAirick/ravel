import QtQuick
import Ravel.Shell

// Shared web-page right-click context menu for both the main browser canvas (WebCanvasFrame.qml)
// and Mini Ravel (PeekWindow.qml). Pass `mini` for Mini Ravel mode or `tabManager` for main window.
PopoverCard {
    id: menu

    property var mini: null
    property var tabManager: null
    readonly property bool isMiniRavel: mini !== null
    readonly property var resolvedTabManager: tabManager ? tabManager : (mini ? mini.tabManager : null)
    property var _context: null
    property Item _view: null

    signal toastRequested(string message, bool isInfo)
    signal fillPasswordRequested(int tabId)

    cardMinWidth: 216
    cardMaxWidth: 340
    onMenuItemTriggered: function(actionId) { menu.run(actionId) }

    function isHttpUrl(raw) {
        if (!raw)
            return false
        var tm = menu.resolvedTabManager
        if (tm && tm.isWebNavigableUrl)
            return tm.isWebNavigableUrl(String(raw))
        var lower = String(raw).trim().toLowerCase()
        return lower.indexOf("http://") === 0 || lower.indexOf("https://") === 0
    }

    function buildItems(ctx) {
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
                if (!menu.isMiniRavel && RavelConfig.peekEnabled)
                    items.push({ id: "web:open-link-peek", label: qsTr("Open Link in Mini Ravel") })
            }
            items.push({ id: "web:copy-link", label: qsTr("Copy Link Address") })
            pushSep()
        }
        if (imageUrl.length > 0) {
            if (isHttpUrl(imageUrl))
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
            if (!menu.isMiniRavel && RavelConfig.credentialsEnabled && CredentialManager.isOriginEligible(pageUrl)) {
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
            items.push({ id: "web:back", label: qsTr("Back"), enabled: Boolean(ctx.canGoBack) })
            items.push({ id: "web:forward", label: qsTr("Forward"), enabled: Boolean(ctx.canGoForward) })
            items.push({ id: "web:reload", label: qsTr("Reload") })
            if (isHttpUrl(pageUrl)) {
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
        return items
    }

    function openFor(webView, ctx) {
        if (!webView || !ctx)
            return
        ctx.isPrivate = Boolean(webView.privateSession)
        var items = buildItems(ctx)
        if (!items || items.length === 0)
            return
        _view = webView
        _context = ctx
        menuItems = items
        openAt(webView, Number(ctx.x || 0), Number(ctx.y || 0))
    }

    function _openInMainFromMini(url, foreground) {
        if (menu.mini.mainWindow && menu.mini.mainWindow.openUrlFromPeekInMainWindow) {
            menu.mini.mainWindow.openUrlFromPeekInMainWindow(url, menu.mini.activeSpaceId)
        } else if (menu.resolvedTabManager) {
            if (menu.mini.activeSpaceId && menu.resolvedTabManager.workspaceNameForId(menu.mini.activeSpaceId))
                menu.resolvedTabManager.createTabInWorkspace(menu.mini.activeSpaceId, url, foreground)
        }
    }

    function executeContextAction(customActionId, ctx, view) {
        if (!customActionId || customActionId.length === 0)
            return
        var tm = menu.resolvedTabManager
        var pageUrl = String((ctx && ctx.pageUrl) || "").trim()
        var linkUrl = String((ctx && ctx.linkUrl) || "").trim()
        var imageUrl = String((ctx && ctx.imageUrl) || "").trim()
        var selectedText = String((ctx && ctx.selectedText) || "")
        var spaceName = menu.isMiniRavel
            ? String(menu.mini.activeSpaceName || "Default")
            : ((tm && tm.activeWorkspaceName) ? String(tm.activeWorkspaceName) : "Default")
        var basePayload = {
            isPrivate: Boolean(ctx.isPrivate || !view || view.privateSession),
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
                if (view && !view.privateSession && String(view.url) === pageUrl)
                    ContextActionsManager.executeAction(customActionId, basePayload)
            }, Number((ctx && ctx.x !== undefined) ? ctx.x : -1), Number((ctx && ctx.y !== undefined) ? ctx.y : -1), needsEmbedded)
        } else {
            ContextActionsManager.executeAction(customActionId, basePayload)
        }
    }

    function run(actionId) {
        var ctx = _context
        var view = _view
        if (!ctx)
            return
        var tm = menu.resolvedTabManager
        var tabId = Number(ctx.tabId !== undefined ? ctx.tabId : -1)
        var effectiveTabId = tabId >= 0 ? tabId : (tm ? tm.activeTabId : -1)
        var linkUrl = String(ctx.linkUrl || "").trim()
        var imageUrl = String(ctx.imageUrl || "").trim()
        var pageUrl = String(ctx.pageUrl || "").trim()
        var selectedText = String(ctx.selectedText || "")

        if (actionId === "web:search-selection") {
            var searchUrl = RavelConfig.searchUrlForQuery(selectedText)
            if (searchUrl.length === 0)
                return
            if (menu.isMiniRavel)
                _openInMainFromMini(searchUrl, true)
            else if (tm)
                tm.openUrlFromSource(searchUrl, true, effectiveTabId, true)
        } else if (actionId === "web:search-selection-peek") {
            var peekSearchUrl = RavelConfig.searchUrlForQuery(selectedText)
            if (peekSearchUrl.length === 0)
                return
            if (menu.isMiniRavel)
                menu.mini.navigateTo(peekSearchUrl)
            else if (tm)
                tm.openInPeekFromSource(peekSearchUrl, false, effectiveTabId)
        } else if (actionId === "web:open-selection-url") {
            var navUrl = RavelConfig.extractNavigableWebUrl(selectedText)
            if (navUrl.length === 0 || !isHttpUrl(navUrl))
                return
            if (menu.isMiniRavel)
                _openInMainFromMini(navUrl, true)
            else if (tm)
                tm.openUrlFromSource(navUrl, true, effectiveTabId, true)
        } else if (actionId === "web:open-link-new-tab") {
            if (!isHttpUrl(linkUrl))
                return
            if (menu.isMiniRavel)
                _openInMainFromMini(linkUrl, false)
            else if (tm)
                tm.openUrlFromSource(linkUrl, false, effectiveTabId, false)
        } else if (actionId === "web:open-link-peek") {
            if (!menu.isMiniRavel && tm && isHttpUrl(linkUrl))
                tm.openInPeekFromSource(linkUrl, false, effectiveTabId)
        } else if (actionId === "web:copy-link") {
            if (tm && linkUrl.length > 0 && tm.copyTextToClipboard(linkUrl))
                menu.toastRequested(qsTr("Copied link address"), true)
        } else if (actionId === "web:open-image-new-tab") {
            if (!isHttpUrl(imageUrl))
                return
            if (menu.isMiniRavel)
                _openInMainFromMini(imageUrl, false)
            else if (tm)
                tm.openUrlFromSource(imageUrl, false, effectiveTabId, false)
        } else if (actionId === "web:copy-image") {
            if (view && view.copyContextMenuImage) {
                view.copyContextMenuImage()
                menu.toastRequested(qsTr("Copied image"), true)
            }
        } else if (actionId === "web:copy-image-address") {
            if (tm && imageUrl.length > 0 && tm.copyTextToClipboard(imageUrl))
                menu.toastRequested(qsTr("Copied image address"), true)
        } else if (actionId === "web:media-toggle-play" && view && view.toggleContextMediaPlay) {
            view.toggleContextMediaPlay()
        } else if (actionId === "web:media-toggle-mute" && view && view.toggleContextMediaMute) {
            view.toggleContextMediaMute()
        } else if (actionId === "web:cut-selection" && view && view.cutSelection) {
            view.cutSelection()
        } else if (actionId === "web:copy-selection") {
            if (view && view.copySelection)
                view.copySelection()
            else if (tm && selectedText.length > 0)
                tm.copyTextToClipboard(selectedText)
            menu.toastRequested(qsTr("Copied selection"), true)
        } else if (actionId === "web:paste" && view && view.pasteFromClipboard) {
            view.pasteFromClipboard(false)
        } else if (actionId === "web:paste-plain-text" && view && view.pasteFromClipboard) {
            view.pasteFromClipboard(true)
        } else if (actionId === "web:select-all" && view && view.selectAll) {
            view.selectAll()
        } else if (actionId === "web:fill-password") {
            if (!menu.isMiniRavel)
                menu.fillPasswordRequested(tabId)
        } else if (actionId === "web:back" && view && view.goBack) {
            view.goBack()
        } else if (actionId === "web:forward" && view && view.goForward) {
            view.goForward()
        } else if (actionId === "web:reload" && view && view.reload) {
            view.reload()
        } else if (actionId === "web:open-fallback" && isHttpUrl(pageUrl)) {
            FallbackLauncher.openInFallback(pageUrl, Boolean(ctx.isPrivate || !view || view.privateSession))
        } else if (actionId.indexOf("action:") === 0) {
            executeContextAction(actionId.slice("action:".length), ctx, view)
        }
    }
}
