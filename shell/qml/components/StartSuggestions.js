.pragma library

function looksLikeWebTarget(rawQuery) {
    var q = String(rawQuery || "").trim()
    if (q.length === 0)
        return false
    if (q.indexOf("://") >= 0 || q.indexOf("ravel:") === 0)
        return true
    if (q.indexOf(" ") >= 0)
        return false
    if (q === "localhost" || q.indexOf("localhost:") === 0 || q.indexOf("localhost/") === 0)
        return true
    var dotIdx = q.indexOf(".")
    return dotIdx > 0 && dotIdx < q.length - 1
}

function buildSuggestions(rawQuery, tabManager, paletteProvider, historyStore, config, options) {
    var opts = options || ({})
    var includeDirect = Boolean(opts.includeDirect)
    var maxItems = opts.maxItems > 0 ? opts.maxItems : 6
    var q = String(rawQuery || "").trim()
    var isPrivate = Boolean(tabManager && tabManager.isWorkspaceSandboxed(tabManager.activeWorkspaceId))
    var out = []
    var seenUrls = ({})

    if (includeDirect && q.length > 0) {
        var isUrl = looksLikeWebTarget(q)
        var engineName = (config && config.searchEngineDisplayName) ? String(config.searchEngineDisplayName) : "Search"
        out.push({
            id: "__commit__",
            kind: isUrl ? "navigate" : "search",
            title: q,
            subtitle: isUrl ? qsTr("Open website") : qsTr("Search with %1").arg(engineName),
            workspace: "",
            workspaceAccent: "",
            favicon: "",
            rightHint: "",
            shortcut: "",
            badges: [],
            commitTarget: q
        })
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

    if (!isPrivate && historyStore && historyStore.search) {
        var hList = historyStore.search(q, 5) || []
        for (var j = 0; j < hList.length; ++j) {
            var h = hList[j]
            if (!h || !h.url)
                continue
            var hUrl = String(h.url)
            if (seenUrls[hUrl])
                continue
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
    }

    if (out.length > maxItems)
        out = out.slice(0, maxItems)
    return out
}
