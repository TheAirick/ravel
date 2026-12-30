.pragma library

// FIX-04 (UI-04 / ROUTE-01): Derive direct suggestions directly from RavelConfig.classifyTypedInput()
// (the exact same C++ decision as RavelConfig::judgeTypedText + isSensitiveNonSearchInput) so QML
// and C++ never diverge on whitespace, scheme, or Settings boundaries.
function directRows(q, paletteProvider, config) {
    var engineName = (config && config.searchEngineDisplayName) ? String(config.searchEngineDisplayName) : "Search"
    var classified = (config && config.classifyTypedInput)
        ? config.classifyTypedInput(q)
        : ({ kind: "search", url: "" })
    var kind = String(classified.kind || "search")
    if (kind === "blocked")
        return []
    if (kind === "internal") {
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
    var goTo = (paletteProvider && paletteProvider.buildGoToItem) ? paletteProvider.buildGoToItem(q) : ({})
    var isAddress = (kind === "address")
    var rows = [{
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
    var isPrivate = Boolean(tabManager && tabManager.privateContext)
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
        out = directRows(q, paletteProvider, config).filter(item => !tabManager || tabManager.suggestionAllowed(item.id))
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
            if (!item || (tabManager && !tabManager.suggestionAllowed(String(item.id || ""))))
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
