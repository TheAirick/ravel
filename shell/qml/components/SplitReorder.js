.pragma library

// RAV-264: how the pages of a split lie side by side, and how one of them is dragged past the others.
// Used by the pages themselves (WebCanvasFrame, SplitPageHandles) and by the halves in the sidebar row
// (SplitTabRow). Every page has its own width and takes it along, so moving never resizes anything.

var RUBBER = 0.15      // past the ends the dragged page follows the pointer this much ...
var RUBBER_MAX = 16    // ... and never further than this

// Where each page goes: { ids, x: {id: x}, width: {id: width} }. Widths are whole pixels and depend on
// the page's share only, never on its place, so a new order gives every page the width it had.
function layout(panes, totalWidth, gap) {
    var out = { ids: [], x: {}, width: {} }
    var n = panes ? panes.length : 0
    if (n < 1)
        return out
    var whole = Math.floor(totalWidth)
    var usable = Math.max(2 * n, whole - (n - 1) * gap)
    var shares = []
    var left = usable
    for (var i = 0; i < n; ++i) {
        var exact = Math.max(2, Number(panes[i].ratio || 0) * usable)
        var px = Math.floor(exact + 1e-6)
        shares.push({ id: Number(panes[i].tabId), ratio: Number(panes[i].ratio || 0), px: px, rest: Math.round((exact - px) * 1e6) })
        left -= px
        out.ids.push(Number(panes[i].tabId))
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
    var x = 0
    for (var s = 0; s < n; ++s) {
        out.x[shares[s].id] = x
        out.width[shares[s].id] = shares[s].px
        x += shares[s].px + gap
    }
    // While the window is being resized its width may have a fraction: the last page reaches the edge.
    out.width[shares[n - 1].id] += totalWidth - whole
    return out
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
