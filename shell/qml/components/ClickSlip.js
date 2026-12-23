.pragma library

// RAV-263: rows and tiles open their tab when the button is let go, not on the press, so a drag
// never opens the tab it carries. A hand that moves a little while clicking must still get a click.

// A press and release shorter than this is a click, however far the hand slipped on the row itself.
var CLICK_MS = 250

function _inside(x, y, width, height) {
    return x >= 0 && y >= 0 && x <= width && y <= height
}

// No drag started. The release counts when it is on the item, or hardly moved (a press near the
// edge may slip off it); a release somewhere else cancels the click.
function isClick(x, y, pressX, pressY, width, height, dragDistance) {
    return _inside(x, y, width, height) || Math.hypot(x - pressX, y - pressY) < dragDistance
}

// The pointer moved far enough to start a drag, but it was let go at once and where the item was
// pressed: a fast click with a slip, not a drop. A drag to anywhere else is never one. The way the
// pointer went is measured on the screen (`from`, `to`), because the item itself may move during the
// drag: a tile slides along to the slot it would drop into.
function dragWasClick(heldMs, from, to, pressX, pressY, width, height) {
    return heldMs < CLICK_MS && _inside(pressX + to.x - from.x, pressY + to.y - from.y, width, height)
}
