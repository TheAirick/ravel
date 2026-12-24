.pragma library

// RAV-264: how the pages of a split stand, and how one of them is dragged past the others. Used by the
// pages themselves (WebCanvasFrame, SplitPageHandles) and by the halves in the sidebar row (SplitTabRow).
// In a row every page has its own width and takes it along, so moving never resizes anything.

var RUBBER = 0.15      // past the ends the dragged page follows the pointer this much ...
var RUBBER_MAX = 16    // ... and never further than this

// RAV-309: the smallest canvas that holds two pages beside each other, or one above the other, and the
// smallest page a drop may leave.
var MIN_SIDE_BY_SIDE = 620
var MIN_STACKED = 360
var MIN_PAGE_W = 240
var MIN_PAGE_H = 150

// `items` ({ id, ratio }) share `total`, `gap` apart, in whole pixels. A size depends on the share only,
// never on the place, so a new order gives every page the size it had.
function spread(items, total, gap) {
    var out = { at: {}, size: {} }
    var n = items.length
    var whole = Math.floor(total)
    var usable = Math.max(2 * n, whole - (n - 1) * gap)
    var shares = []
    var left = usable
    for (var i = 0; i < n; ++i) {
        var exact = Math.max(2, items[i].ratio * usable)
        var px = Math.floor(exact + 1e-6)
        shares.push({ id: items[i].id, ratio: items[i].ratio, px: px, rest: Math.round((exact - px) * 1e6) })
        left -= px
    }
    // The pixels rounding left over go to the pages that lost the most to it.
    var byRest = shares.slice().sort(function(a, b) {
        return b.rest - a.rest || b.ratio - a.ratio || a.id - b.id
    })
    for (var k = 0; left > 0; k = (k + 1) % n, --left)
        byRest[k].px += 1
    for (var w = n - 1; left < 0 && w >= 0; --w) {
        var cut = Math.min(-left, Math.max(0, byRest[w].px - 2))
        byRest[w].px -= cut
        left += cut
    }
    var at = 0
    for (var s = 0; s < n; ++s) {
        out.at[shares[s].id] = at
        out.size[shares[s].id] = shares[s].px
        at += shares[s].px + gap
    }
    // While the window is being resized its size may have a fraction: the last one reaches the edge.
    out.size[shares[n - 1].id] += total - whole
    return out
}

// Where each page goes: { ids, x, y, width, height (each by id), columns, lines: [ids], gaps }. `panes` as
// TabManager.activeSplitPanes: the share of its line, its line, the line's share of the split. A gap is
// between two pages of a line (across: false) or between two lines (across: true), with a page of each side.
function layout(panes, totalWidth, totalHeight, gap) {
    var out = { ids: [], x: {}, y: {}, width: {}, height: {}, columns: false, lines: [], gaps: [] }
    var n = panes ? panes.length : 0
    if (n < 1)
        return out
    var columns = Boolean(panes[0].columns)
    var lines = []
    for (var i = 0; i < n; ++i) {
        var id = Number(panes[i].tabId)
        var line = Number(panes[i].line || 0)
        out.ids.push(id)
        if (!lines[line])
            lines[line] = { id: line, ratio: panes[i].lineRatio === undefined ? 1 : Number(panes[i].lineRatio), items: [] }
        lines[line].items.push({ id: id, ratio: Number(panes[i].ratio || 0) })
    }
    out.columns = columns
    var along = columns ? totalHeight : totalWidth
    var across = columns ? totalWidth : totalHeight
    var bands = spread(lines, across, gap)
    for (var l = 0; l < lines.length; ++l) {
        var items = lines[l].items
        var bandAt = bands.at[l]
        var bandSize = bands.size[l]
        var places = spread(items, along, gap)
        out.lines.push(items.map(function(item) { return item.id }))
        if (l > 0)
            out.gaps.push(gapRect(columns, true, lines[l - 1].items[0].id, items[0].id, bandAt - gap, 0, gap, along))
        for (var k = 0; k < items.length; ++k) {
            var page = items[k].id
            out[columns ? "x" : "y"][page] = bandAt
            out[columns ? "width" : "height"][page] = bandSize
            out[columns ? "y" : "x"][page] = places.at[page]
            out[columns ? "height" : "width"][page] = places.size[page]
            if (k > 0)
                out.gaps.push(gapRect(!columns, false, items[k - 1].id, page, places.at[page] - gap, bandAt, gap, bandSize))
        }
    }
    return out
}

// A `vertical` gap has pages to its left and right.
function gapRect(vertical, across, before, after, at, start, gap, length) {
    return { vertical: vertical, across: across, before: before, after: after,
        x: vertical ? at : start, y: vertical ? start : at,
        width: vertical ? gap : length, height: vertical ? length : gap }
}

// The same places with even sizes: the small map of a split in the sidebar.
function evenPanes(panes) {
    var counts = []
    for (var i = 0; panes && i < panes.length; ++i) {
        var line = Number(panes[i].line || 0)
        counts[line] = (counts[line] || 0) + 1
    }
    return (panes || []).map(function(pane) {
        return { tabId: Number(pane.tabId), columns: Boolean(pane.columns), line: Number(pane.line || 0),
            lineRatio: 1 / counts.length, ratio: 1 / counts[Number(pane.line || 0)] }
    })
}

// Some page stands above another.
function isStacked(panes) {
    return Boolean(panes && panes.length > 1 && (panes[0].columns || Number(panes[panes.length - 1].line || 0) > 0))
}

// The page under a point, or -1.
function pageAt(row, px, py) {
    for (var i = 0; row && i < row.ids.length; ++i) {
        var r = rectOf(row, row.ids[i])
        if (px >= r.x && px < r.x + r.width && py >= r.y && py < r.y + r.height)
            return row.ids[i]
    }
    return -1
}

// The pages this much room can show. A split needs MIN_SIDE_BY_SIDE for pages beside each other and
// MIN_STACKED for pages above each other. With too little, the page in front and the one used last before
// it stand the way that fits, or the page in front is alone; the others stay in the split and its row.
function fitting(panes, totalWidth, totalHeight) {
    var n = panes ? panes.length : 0
    if (n < 2)
        return panes
    var columns = Boolean(panes[0].columns)
    var lines = Number(panes[n - 1].line || 0) + 1
    var beside = columns ? lines > 1 : n > lines
    var stacked = columns ? n > lines : lines > 1
    if (!(beside && totalWidth < MIN_SIDE_BY_SIDE) && !(stacked && totalHeight < MIN_STACKED))
        return panes
    var front = null
    var other = null
    for (var i = 0; i < n; ++i) {
        if (panes[i].isActivePane)
            front = panes[i]
        else if (!other || Number(panes[i].lastUsed || 0) > Number(other.lastUsed || 0))
            other = panes[i]
    }
    if (!front)
        return panes
    var stack = totalHeight >= MIN_STACKED
    var shown = !stack && totalWidth < MIN_SIDE_BY_SIDE ? [front] : [front, other]
    return panes.filter(function(pane) { return shown.indexOf(pane) >= 0 }).map(function(pane) {
        return Object.assign({}, pane, { line: 0, lineRatio: 1, columns: stack, ratio: 1 / shown.length, squeezed: true })
    })
}

// A drop has to leave every page a usable size, in a window the shape fits.
function roomFor(panes, totalWidth, totalHeight, gap) {
    if (fitting(panes, totalWidth, totalHeight) !== panes)
        return false
    var made = layout(panes, totalWidth, totalHeight, gap)
    return made.ids.every(function(id) { return made.width[id] >= MIN_PAGE_W && made.height[id] >= MIN_PAGE_H })
}

// The page under a point and the side of it that is nearest, or "middle" further in than 30%.
function sideAt(row, px, py) {
    for (var i = 0; i < row.ids.length; ++i) {
        var id = row.ids[i]
        var fx = (px - row.x[id]) / row.width[id]
        var fy = (py - row.y[id]) / row.height[id]
        if (fx < 0 || fx > 1 || fy < 0 || fy > 1)
            continue
        var side = "left"
        var near = fx
        var others = { right: 1 - fx, top: fy, bottom: 1 - fy }
        for (var name in others) {
            if (others[name] < near) {
                near = others[name]
                side = name
            }
        }
        return { tabId: id, side: near < 0.3 ? side : "middle" }
    }
    return null
}

function rectOf(row, id) {
    return { x: row.x[id], y: row.y[id], width: row.width[id], height: row.height[id] }
}

// The half of a page a side stands for.
function halfOf(rect, side) {
    var w = rect.width
    var h = rect.height
    if (side === "left" || side === "right")
        return { x: rect.x + (side === "right" ? Math.ceil(w / 2) : 0), y: rect.y, width: Math.floor(w / 2), height: h }
    if (side === "top" || side === "bottom")
        return { x: rect.x, y: rect.y + (side === "bottom" ? Math.ceil(h / 2) : 0), width: w, height: Math.floor(h / 2) }
    return rect
}

function sameOrder(a, b) {
    if (!a || !b || a.length !== b.length)
        return false
    for (var i = 0; i < a.length; ++i) {
        if (a[i] !== b[i])
            return false
    }
    return true
}

// The same pages on the same places; only sizes may differ.
function samePlaces(a, b) {
    if (!a || !b || a.columns !== b.columns || a.lines.length !== b.lines.length)
        return false
    for (var i = 0; i < a.lines.length; ++i) {
        if (!sameOrder(a.lines[i], b.lines[i]))
            return false
    }
    return true
}

function sameMembers(a, b) {
    if (!a || !b || a.length !== b.length)
        return false
    for (var i = 0; i < a.length; ++i) {
        if (b.indexOf(a[i]) < 0)
            return false
    }
    return true
}

function placesFor(order, width, first, gap) {
    var x = first
    var out = {}
    for (var i = 0; i < order.length; ++i) {
        out[order[i]] = x
        x += width[order[i]] + gap
    }
    return out
}

// Starts moving `id` in a row laid out as `row` ({ ids, x, width }).
function begin(id, row, gap) {
    var ids = row.ids.slice()
    var first = row.x[ids[0]]
    var last = ids[ids.length - 1]
    var end = row.x[last] + row.width[last]
    var home = {}
    var width = {}
    for (var i = 0; i < ids.length; ++i) {
        home[ids[i]] = row.x[ids[i]]
        width[ids[i]] = row.width[ids[i]]
    }
    return {
        id: id, ids: ids, order: ids.slice(), home: home, width: width, gap: gap,
        first: first, lo: first, hi: end - width[id],
        place: placesFor(ids, width, first, gap), pos: home[id]
    }
}

// The pointer is `dx` from where it was pressed. A neighbour makes room once the dragged page's edge
// passes its middle. True when the order changed.
function move(d, dx) {
    var raw = d.home[d.id] + dx
    if (raw < d.lo)
        d.pos = d.lo - Math.min(RUBBER_MAX, (d.lo - raw) * RUBBER)
    else if (raw > d.hi)
        d.pos = d.hi + Math.min(RUBBER_MAX, (raw - d.hi) * RUBBER)
    else
        d.pos = raw
    var changed = false
    for (var guard = 0; guard < 2 * d.order.length; ++guard) {
        var i = d.order.indexOf(d.id)
        var right = d.order[i + 1]
        var left = d.order[i - 1]
        var to = -1
        if (right !== undefined && d.pos + d.width[d.id] > d.place[right] + d.width[right] / 2)
            to = i + 1
        else if (left !== undefined && d.pos < d.place[left] + d.width[left] / 2)
            to = i - 1
        if (to < 0)
            break
        d.order[i] = d.order[to]
        d.order[to] = d.id
        d.place = placesFor(d.order, d.width, d.first, d.gap)
        changed = true
    }
    return changed
}
