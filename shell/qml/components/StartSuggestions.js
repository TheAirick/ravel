.pragma library

// FIX-04 (ROUTE-01): Must match RavelConfig.judgeTypedText() InternalAddress rules exactly so
// javascript: or arbitrary chrome:// URLs never display "Open website" while submitting to search.
function opensAsWritten(q) {
    var lower = String(q || "").trim().toLowerCase()
    if (lower.indexOf("file://") === 0 || lower.indexOf("file:/") === 0 || lower.indexOf("data:") === 0)
        return true
    if (lower.indexOf(" ") >= 0)
        return false
    return lower.indexOf("ravel://") === 0
        || lower.indexOf("about:") === 0
        || lower === "chrome://settings"
        || lower.indexOf("chrome://settings/") === 0
        || lower.indexOf("chrome://settings#") === 0
}

// Go to and search rows for typed text, decided by the same rule as the address bar and the command
// palette (RavelConfig.judgeTypedText): the first one is what Enter does.
function directRows(q, paletteProvider, config) {
    var engineName = (config && config.searchEngineDisplayName) ? String(config.searchEngineDisplayName) : "Search"
    var goTo = (paletteProvider && paletteProvider.buildGoToItem) ? paletteProvider.buildGoToItem(q) : ({})
    var isAddress = Boolean(goTo.isAddress)
    var isInternal = Boolean(goTo.isInternal)
    var isSensitive = Boolean(config && config.isSensitiveNonSearchInput && config.isSensitiveNonSearchInput(q))
    if (isInternal || opensAsWritten(q)) {
        return [{
            id: "__direct__",
            kind: "navigate",
            title: q,
            subtitle: qsTr("Open website"),
            workspace: "",
            workspaceAccent: "",
            favicon: "",
            rightHint: "",
            shortcut: "",
            badges: [],
            commitTarget: q
        }]
    }
    var rows = isSensitive ? [] : [{
        id: "__search__",
        kind: "search",
        title: q,
        subtitle: qsTr("Search with %1").arg(engineName),
        workspace: "",
        workspaceAccent: "",
        favicon: "",
        rightHint: "",
        shortcut: "",
        badges: [],
        commitTarget: (isAddress && config) ? config.searchUrlForQuery(q) : q
    }]
    if (!goTo.url)
        return rows
    goTo.subtitle = goTo.plainName ? qsTr("%1 \u00B7 Open website").arg(goTo.plainName) : qsTr("Open website")
    goTo.rightHint = ""
    goTo.commitTarget = String(goTo.url)
    if (!isAddress)
        return rows.concat([goTo])
    var openTab = paletteProvider.openTabItemForAddress(q)
    return (openTab.id ? [goTo, openTab] : [goTo]).concat(rows)
}

function buildSuggestions(rawQuery, tabManager, paletteProvider, historyStore, config, options) {
    var opts = options || ({})
    var includeDirect = Boolean(opts.includeDirect)
    var maxItems = opts.maxItems > 0 ? opts.maxItems : 6
    var q = String(rawQuery || "").trim()
    var isPrivate = Boolean(tabManager && tabManager.isWorkspaceSandboxed(tabManager.activeWorkspaceId))
    var out = []
    var seenUrls = ({})

    var history = []
    if (!isPrivate && historyStore) {
        history = (q.length > 0 && historyStore.suggestions
            ? historyStore.suggestions(q, 5)
            : (historyStore.search ? historyStore.search(q, 5) : [])) || []
    }
    function pushHistory(h) {
        var hUrl = String(h && h.url || "")
        if (hUrl.length === 0 || seenUrls[hUrl])
            return
        seenUrls[hUrl] = true
        out.push({
            id: "history:" + hUrl,
            kind: "history",
            title: String(h.title || h.host || hUrl),
            subtitle: String(h.host || hUrl),
            workspace: "",
            workspaceAccent: "",
            favicon: String(h.faviconSource || ""),
            rightHint: String(h.relativeTime || ""),
            shortcut: "",
            badges: [],
            commitTarget: hUrl
        })
    }

    var switchTabId = ""
    if (includeDirect && q.length > 0) {
        out = directRows(q, paletteProvider, config)
        if (out[1] && out[1].kind === "tab")
            switchTabId = String(out[1].id)
        // The typed address itself, if it was visited, before everything that only matches it.
        for (var e = 0; e < history.length; ++e) {
            if (history[e] && history[e].exactAddress)
                pushHistory(history[e])
        }
    }

    if (paletteProvider && paletteProvider.search) {
        var kindFilter = (q.length > 0 && opts.includeActions) ? "all" : "tabs"
        var pList = paletteProvider.search(q, kindFilter, 8) || []
        for (var i = 0; i < pList.length; ++i) {
            var item = pList[i]
            if (!item)
                continue
            var k = String(item.kind || "tab")
            if (!opts.includeActions && k === "action")
                continue
            var sub = String(item.subtitle || "")
            if (isPrivate && k === "archive")
                continue
            if (switchTabId.length > 0 && String(item.id || "") === switchTabId)
                continue
            if (sub.length > 0)
                seenUrls[sub] = true
            out.push({
                id: String(item.id || ""),
                kind: k,
                title: String(item.title || ""),
                subtitle: sub,
                workspace: String(item.workspace || ""),
                workspaceAccent: String(item.workspaceAccent || ""),
                favicon: String(item.favicon || ""),
                rightHint: "",
                shortcut: String(item.shortcut || ""),
                badges: item.badges || [],
                isActive: Boolean(item.isActive),
                isPinned: Boolean(item.isPinned),
                isEssential: Boolean(item.isEssential),
                isAsleep: Boolean(item.isAsleep),
                commitTarget: sub
            })
        }
    }

    for (var j = 0; j < history.length; ++j)
        pushHistory(history[j])

    if (out.length > maxItems)
        out = out.slice(0, maxItems)
    return out
}
