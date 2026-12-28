.pragma library

// RAV-53 (Erik): tiles reflow around a drop slot, in the Essentials grid and in folder tile grids.
// The list's slot opens a gap between rows; a grid's slot is a tile-sized gap between tiles, and the
// other tiles take the cells around it (left to right, then down the rows).
//
// Terms. n tiles in the model. src: the model index of the dragged tile when it comes from this
// grid, else -1. The others, in order, are the "rest" (m of them: n - 1 or n). slot: where in the
// rest the dragged tile will land (0..m), which is also its index in the model after the drop; -1
// when no slot is open. A tile from this grid opens its slot at its own place (slot = src) as soon
// as the pointer is over the grid, so lifting a tile leaves its ghost behind.

// The cell a tile is drawn in.
function cellOf(index, src, slot) {
    if (slot < 0)
        return index
    if (index === src)
        return slot
    var k = (src >= 0 && index > src) ? index - 1 : index
    return k < slot ? k : k + 1
}

// How many cells are drawn: one more than the tiles when a tile from outside has a slot.
function shownCount(n, src, slot) {
    return (slot >= 0 && src < 0) ? n + 1 : n
}

// What is drawn in cell `cell`: { kind: "tile", index } (model index), "slot", or "empty".
function shownAt(cell, n, src, slot) {
    if (cell < 0)
        return { kind: "empty", index: -1 }
    if (slot < 0)
        return cell < n ? { kind: "tile", index: cell } : { kind: "empty", index: -1 }
    if (cell === slot)
        return { kind: "slot", index: -1 }
    var k = cell < slot ? cell : cell - 1
    var index = (src >= 0 && k >= src) ? k + 1 : k
    return index < n && index !== src ? { kind: "tile", index: index } : { kind: "empty", index: -1 }
}

// The pointer is over what is drawn in a cell (shownAt) at zone "left" | "center" | "right".
// The rule (the same one the list uses between rows): the left quarter of a tile puts the slot
// before it, the right quarter after it, the middle half stacks onto it; over the slot, nothing
// changes; past the last tile, the slot goes to the end. Returns { slot, stackIndex } (stackIndex:
// the model index of the tile to stack onto, or -1). It is stable: the tile the pointer is over
// keeps its cell when the slot moves next to it, or the pointer ends up over the slot itself.
function hit(shown, zone, n, src, slot) {
    var m = src >= 0 ? n - 1 : n
    var cur = slot >= 0 ? slot : src
    if (shown.kind === "slot" || (shown.kind === "tile" && src >= 0 && shown.index === src))
        return { slot: cur, stackIndex: -1 }
    if (shown.kind !== "tile")
        return { slot: m, stackIndex: -1 }
    if (zone === "center")
        return { slot: cur, stackIndex: shown.index }
    var k = (src >= 0 && shown.index > src) ? shown.index - 1 : shown.index
    return { slot: zone === "left" ? k : k + 1, stackIndex: -1 }
}

// The model index of the tile the dragged one lands next to, for drops that place it relative to a
// neighbour: { index, after } (the tile before the slot, after it; else the one after the slot,
// before it), or null when the dragged tile is alone.
function anchorFor(slot, n, src) {
    var m = src >= 0 ? n - 1 : n
    if (slot < 0 || m <= 0)
        return null
    var toModel = function(k) { return (src >= 0 && k >= src) ? k + 1 : k }
    if (slot > 0)
        return { index: toModel(Math.min(slot, m) - 1), after: true }
    return { index: toModel(0), after: false }
}

// Hit-test a point (gx, gy) relative to a tile grid's content origin using the 25/50/25 horizontal
// zone split (left quarter / center half / right quarter) around reflowed tiles.
function hitCell(gx, gy, cols, rows, tileW, tileH, gap, count, src, slot) {
    var col = Math.floor(gx / (tileW + gap))
    var row = Math.floor(gy / (tileH + gap))
    var cell = (col < 0 || col >= cols || row < 0 || row >= rows) ? -1 : row * cols + col
    var shown = shownAt(cell, count, src, slot)
    if (shown.kind !== "tile") {
        return {
            shownKind: shown.kind,
            index: -1,
            zone: shown.kind === "slot" ? "slot" : "empty",
            cell: cell,
            relX: 0.5,
            relY: 0.5
        }
    }
    var rawRelX = (gx - col * (tileW + gap)) / Math.max(1, tileW)
    var rawRelY = (gy - row * (tileH + gap)) / Math.max(1, tileH)
    var relX = Math.max(0.0, Math.min(1.0, rawRelX))
    var relY = Math.max(0.0, Math.min(1.0, rawRelY))
    var zone = "center"
    if (rawRelX < 0.25)
        zone = "left"
    else if (rawRelX > 0.75)
        zone = "right"
    return {
        shownKind: "tile",
        index: shown.index,
        zone: zone,
        cell: cell,
        relX: relX,
        relY: relY
    }
}
