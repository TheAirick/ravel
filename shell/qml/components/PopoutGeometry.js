.pragma library

// RAV-40 pure pop-out card geometry and concentric corner radius helpers.
// All rects are in Overlay.overlay coordinates. side: "left" | "right" (RavelConfig.sidebarSide).
//
// Concentric radius math:
// An outer arc of radius R (the canvas) and an inner arc of radius r, offset by gap g on both
// axes, are separated along the 45-degree diagonal by:
//   d = sqrt(2) * (g + (r - R) * (1 - 1 / sqrt(2)))
// When r = R - g, d = g exactly (true concentric).
// When r > R - g, the corner is slightly roomier (acceptable).
// When r < R - g, the corner pinches (never allowed).
// Clamping r = min(rMax, max(rMin, R - g)) guarantees d >= g while preventing very round
// windows from turning pop-out cards into pills.

function concentricRadius(R, g, rMin, rMax) {
    return Math.min(rMax, Math.max(rMin, R - g))
}

function siteControlsRect(canvas, sidebarEdgeX, side, w, h, g) {
    var x = side === "right"
        ? Math.min(canvas.x + canvas.width - g - w, sidebarEdgeX - g - w)
        : Math.max(canvas.x + g, sidebarEdgeX + g)
    var maxH = Math.max(120, canvas.height - 2 * g)
    return {
        x: Math.round(x),
        y: Math.round(canvas.y + g),
        width: w,
        height: Math.min(h, maxH),
        origin: side === "right" ? "topRight" : "topLeft"
    }
}

function tabHoverRect(canvas, sidebarEdgeX, side, w, h, g, rowCenterY, titleCenterOffset) {
    var x = side === "right"
        ? Math.min(canvas.x + canvas.width - g - w, sidebarEdgeX - g - w)
        : Math.max(canvas.x + g, sidebarEdgeX + g)
    var y = rowCenterY - titleCenterOffset
    var minY = canvas.y + g
    var maxY = Math.max(minY, canvas.y + canvas.height - g - h)
    return {
        x: Math.round(x),
        y: Math.round(Math.max(minY, Math.min(y, maxY))),
        width: w,
        height: h,
        origin: side === "right" ? "right" : "left"
    }
}

function zoomIndicatorRect(canvas, sidebarEdgeX, side, sidebarVisible, w, h, g) {
    var onRight = Boolean(sidebarVisible) && side === "right"
    var x
    if (!sidebarVisible) {
        x = canvas.x + g
    } else if (onRight) {
        x = Math.min(canvas.x + canvas.width - g - w, sidebarEdgeX - g - w)
    } else {
        x = Math.max(canvas.x + g, sidebarEdgeX + g)
    }
    var maxX = Math.max(canvas.x + g, canvas.x + canvas.width - g - w)
    x = Math.max(canvas.x + g, Math.min(x, maxX))
    return {
        x: Math.round(x),
        y: Math.round(canvas.y + g),
        width: w,
        height: h,
        origin: onRight ? "topRight" : "topLeft"
    }
}

// Point-in-triangle safe-area bridge test for moving diagonally from a sidebar tab row
// across gap g into the floating TabHoverPopover without premature dismissal.
function pointInTriangle(px, py, ax, ay, bx, by, cx, cy) {
    var d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by)
    var d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy)
    var d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay)
    var hasNeg = (d1 < 0) || (d2 < 0) || (d3 < 0)
    var hasPos = (d1 > 0) || (d2 > 0) || (d3 > 0)
    return !(hasNeg && hasPos)
}
