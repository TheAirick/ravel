import QtQuick

// RAV-263: the left button held down on a row, tile or split pane, and the click it becomes. Rows and
// tiles open their tab when the button is let go, not on the press, so a drag never opens the tab it
// carries. Between the two the list can change: a tab arrives or closes above, the row slides away
// under the pointer, or its delegate is thrown away and made again. The click still belongs to the
// tab that was pressed. So what was pressed is remembered here, one per list, not in the row, and the
// hand's movement is measured on the screen, never against the row.
//
// The row or tile reports the press (begin), asks whether the pointer has moved far enough to drag
// (isDrag), and takes the click when the button is let go (take). When it can't do that any more
// because its delegate went away, it says so (rowGone), and this item sees the release itself and
// hands the click to the list (releasedElsewhere).
Item {
    id: held

    // Letting go this soon is a click, even when the slip was long enough to start a drag, as long as
    // the hand stayed where the row was pressed.
    readonly property int clickMs: 250

    // The button is down and it isn't a drag.
    readonly property bool holding: _press !== null && !dragging
    property bool dragging: false
    readonly property int pressedTabId: _press !== null ? _press.tabId : -1

    // { tabId, stackId }: stackId is "" unless a stack was pressed; tabId is then the tab it showed.
    signal releasedElsewhere(var target)

    property var _press: null
    property bool _rowGone: false

    // Over the list, so its handler hears of a press the row under it takes. It takes nothing itself.
    anchors.fill: parent
    z: 100

    function begin(item, x, y, tabId, stackId) {
        var at = item.mapToGlobal(x, y)
        held._rowGone = false
        held.dragging = false
        held._press = {
            tabId: tabId, stackId: stackId, atMs: Date.now(), at: at,
            // How far the pointer can go from there and still be where the item was.
            left: -x, top: -y, right: item.width - x, bottom: item.height - y
        }
    }

    function moved(to) {
        return held._press ? Qt.point(to.x - held._press.at.x, to.y - held._press.at.y) : Qt.point(0, 0)
    }

    function isDrag(to) {
        var d = held.moved(to)
        return held._press !== null && Math.hypot(d.x, d.y) >= Qt.styleHints.startDragDistance
    }

    // The button was let go at `to` (on the screen): what was pressed, or null when it isn't a click.
    function take(to) {
        var press = held._press
        var wasDrag = held.dragging
        var d = held.moved(to)
        held.drop()
        if (!press)
            return null
        var inside = d.x >= press.left && d.x <= press.right && d.y >= press.top && d.y <= press.bottom
        var click = wasDrag
            ? inside && Date.now() - press.atMs < held.clickMs
            : inside || Math.hypot(d.x, d.y) < Qt.styleHints.startDragDistance
        return click ? { tabId: press.tabId, stackId: press.stackId } : null
    }

    // The press opens nothing any more.
    function drop() {
        held._press = null
        held._rowGone = false
        held.dragging = false
    }

    // The pressed item was thrown away or hidden with the button still down.
    function rowGone() {
        held._rowGone = held.holding
    }

    PointHandler {
        acceptedButtons: Qt.LeftButton
        onGrabChanged: function(transition, point) {
            if (!held._rowGone)
                return
            if (transition === PointerDevice.CancelGrabPassive) {
                held.drop()
            } else if (transition === PointerDevice.UngrabPassive) {
                var at = held.mapFromItem(null, point.scenePosition.x, point.scenePosition.y)
                var target = held.take(held.mapToGlobal(at.x, at.y))
                if (target)
                    held.releasedElsewhere(target)
            }
        }
    }
}
