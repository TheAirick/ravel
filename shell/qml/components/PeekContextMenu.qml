import QtQuick
import Ravel.Shell

// The menu a right click on a page opens in Mini Ravel. `mini` is the window (PeekWindow.qml) it belongs to.
PopoverCard {
    id: menu

    required property var mini
    property var _context: null
    property Item _view: null

    cardMinWidth: 216
    cardMaxWidth: 340
    onMenuItemTriggered: function(actionId) { menu.run(actionId) }

    function _isHttpUrl(raw) {
        if (!raw)
            return false
        if (mini.tabManager && mini.tabManager.isWebNavigableUrl)
            return mini.tabManager.isWebNavigableUrl(String(raw))
        var lower = String(raw).trim().toLowerCase()
        return lower.indexOf("http://") === 0 || lower.indexOf("https://") === 0
    }

    function openFor(webView, ctx) {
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
        _view = webView
        _context = ctx
        menuItems = items
        openAt(webView, Number(ctx.x || 0), Number(ctx.y || 0))
    }

    function run(actionId) {
        var ctx = _context
        var view = _view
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
            if (mini.mainWindow && mini.mainWindow.openUrlFromPeekInMainWindow)
                mini.mainWindow.openUrlFromPeekInMainWindow(searchUrl)
            else if (mini.tabManager)
                mini.tabManager.createTabInWorkspace(mini.activeSpaceId, searchUrl, true)
        } else if (actionId === "web:search-selection-peek") {
            var peekSearchUrl = RavelConfig.searchUrlForQuery(selectedText)
            if (peekSearchUrl.length > 0)
                mini.navigateTo(peekSearchUrl)
        } else if (actionId === "web:open-selection-url") {
            var navUrl = RavelConfig.extractNavigableWebUrl(selectedText)
            if (navUrl.length === 0 || !_isHttpUrl(navUrl))
                return
            if (mini.mainWindow && mini.mainWindow.openUrlFromPeekInMainWindow)
                mini.mainWindow.openUrlFromPeekInMainWindow(navUrl)
            else if (mini.tabManager)
                mini.tabManager.createTabInWorkspace(mini.activeSpaceId, navUrl, true)
        } else if (actionId === "web:open-link-new-tab") {
            if (!_isHttpUrl(linkUrl))
                return
            if (mini.mainWindow && mini.mainWindow.openUrlFromPeekInMainWindow)
                mini.mainWindow.openUrlFromPeekInMainWindow(linkUrl)
            else if (mini.tabManager)
                mini.tabManager.openUrlFromSource(linkUrl, false, mini.tabManager.activeTabId, false)
        } else if (actionId === "web:copy-link" && mini.tabManager && linkUrl.length > 0) {
            mini.tabManager.copyTextToClipboard(linkUrl)
        } else if (actionId === "web:open-image-new-tab") {
            if (!_isHttpUrl(imageUrl))
                return
            if (mini.mainWindow && mini.mainWindow.openUrlFromPeekInMainWindow)
                mini.mainWindow.openUrlFromPeekInMainWindow(imageUrl)
            else if (mini.tabManager)
                mini.tabManager.openUrlFromSource(imageUrl, false, mini.tabManager.activeTabId, false)
        } else if (actionId === "web:copy-image" && view && view.copyContextMenuImage) {
            view.copyContextMenuImage()
        } else if (actionId === "web:copy-image-address" && mini.tabManager && imageUrl.length > 0) {
            mini.tabManager.copyTextToClipboard(imageUrl)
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
        } else if (actionId === "web:open-fallback" && _isHttpUrl(pageUrl)) {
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
                space: mini.activeSpaceName,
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
}
