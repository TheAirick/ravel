import QtQuick
import Ravel.Shell
import "SplitReorder.js" as SplitReorder

// RAV-264: the handle in the window frame above each page of a split. Dragging it left or right moves
// the page past the others; a plain click goes to that page. It is never on a page, so it can't cover
// a site's own top bar or take a click from it, and no page is resized while one moves.
// Fills the web canvas; the handles themselves sit above its top edge.
Item {
    id: handles

    property var tabManager: null
    property string splitGroupId: ""
    // SplitReorder.layout() of the pages on screen.
    property var row: null
    property int gap: 0
    property real frameHeight: 0
    // The page's Item for a tab (WebCanvasFrame.pageBodyForTab), which draws the shift and the lift.
    property var bodyForTab: null
    // Something else is on top or being resized: no hint. A drag that already runs goes on.
    property bool hintBlocked: false

    readonly property int pageCount: row ? row.ids.length : 0
    readonly property bool dragging: dragTabId >= 0
    property int dragTabId: -1
    property var _drag: null
    property var _lastRow: null
    // The page whose top the pointer is near, or -1.
    property int nearTabId: -1

    // The page Items of a split are made and their widths settled by the time this runs.
    onRowChanged: handles.rowChangedFrom(handles._lastRow)
    onVisibleChanged: if (!visible) handles.cancelDrag()

    // A new order from anywhere (the handle, the card, a key, the palette, the sidebar): each page
    // slides from where it was drawn to its new place.
    function rowChangedFrom(before: var): void {
        const now = handles.row
        handles._lastRow = now
        if (handles._drag) {
            const d = handles._drag
            const same = now && SplitReorder.sameOrder(now.ids, d.ids)
                && d.ids.every(function(id) { return now.width[id] === d.width[id] })
            if (!same)
                handles.cancelDrag()
        }
        if (!before || !now || !SplitReorder.sameMembers(before.ids, now.ids) || SplitReorder.sameOrder(before.ids, now.ids))
            return
        for (let i = 0; i < now.ids.length; ++i) {
            const id = now.ids[i]
            const body = handles.bodyForTab ? handles.bodyForTab(id) : null
            const by = before.x[id] - now.x[id]
            if (body && by !== 0)
                body.slideFrom(body.pageShift + by)
        }
    }

    function updateNear(px: real, py: real): void {
        let near = -1
        if (handles.visible && !handles.hintBlocked && !handles.dragging && handles.row && px >= 0) {
            const at = handles.mapFromItem(null, px, py)
            if (at.y >= -handles.frameHeight && at.y <= Theme.splitHandleNear) {
                for (let i = 0; i < handles.row.ids.length; ++i) {
                    const id = handles.row.ids[i]
                    if (at.x >= handles.row.x[id] && at.x <= handles.row.x[id] + handles.row.width[id])
                        near = id
                }
            }
        }
        handles.nearTabId = near
    }

    function beginDrag(tabId: int): bool {
        if (!handles.row || handles.row.ids.indexOf(tabId) < 0)
            return false
        handles._drag = SplitReorder.begin(tabId, handles.row, handles.gap)
        handles.dragTabId = tabId
        handles.nearTabId = -1
        for (let i = 0; i < handles._drag.ids.length; ++i) {
            const body = handles.bodyForTab(handles._drag.ids[i])
            if (body)
                body.stopSliding()
        }
        const page = handles.bodyForTab(tabId)
        if (page)
            page.lift()
        return true
    }

    function moveDrag(dx: real): void {
        const d = handles._drag
        if (!d)
            return
        const changed = SplitReorder.move(d, dx)
        const page = handles.bodyForTab(d.id)
        if (page)
            page.pageShift = d.pos - d.home[d.id]
        if (!changed)
            return
        for (let i = 0; i < d.ids.length; ++i) {
            const id = d.ids[i]
            const body = id === d.id ? null : handles.bodyForTab(id)
            if (body)
                body.slideTo(d.place[id] - d.home[id])
        }
    }

    function endDrag(): void {
        const d = handles._drag
        if (!d)
            return
        handles._drag = null
        handles.dragTabId = -1
        const page = handles.bodyForTab(d.id)
        if (page)
            page.settle()
        // The pages are already where they go: the new order only takes over from the shift.
        const kept = !SplitReorder.sameOrder(d.order, d.ids) && handles.tabManager
            && handles.tabManager.setSplitPaneOrder(handles.splitGroupId, d.order)
        if (!kept)
            handles.putBack(d)
    }

    function cancelDrag(): void {
        const d = handles._drag
        if (!d)
            return
        handles._drag = null
        handles.dragTabId = -1
        const page = handles.bodyForTab(d.id)
        if (page)
            page.settle()
        handles.putBack(d)
    }

    function putBack(d: var): void {
        for (let i = 0; i < d.ids.length; ++i) {
            const body = handles.bodyForTab(d.ids[i])
            if (body)
                body.slideTo(0)
        }
    }

    onHintBlockedChanged: handles.updateNear(tracker.pointerX, tracker.pointerY)

    WindowPointerTracker {
        id: tracker
        targetWindow: handles.Window.window
        enabled: handles.visible
        onPointerMoved: function(x, y) { handles.updateNear(x, y) }
        onHoveredChanged: {
            if (!tracker.hovered)
                handles.nearTabId = -1
        }
    }

    // While a page moves, the pages get nothing: no wheel, no other button. (The handle that is pressed
    // already gets every move.)
    MouseArea {
        objectName: "splitPageDragShield"
        anchors.fill: parent
        visible: handles.dragging
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        cursorShape: Qt.ClosedHandCursor
        onWheel: function(wheel) { wheel.accepted = true }
    }

    Repeater {
        model: handles.visible ? handles.pageCount : 0

        delegate: Item {
            id: handle

            required property int index
            readonly property int tabId: handles.row && index < handles.row.ids.length ? handles.row.ids[index] : -1
            readonly property Item page: tabId >= 0 && handles.bodyForTab ? handles.bodyForTab(tabId) : null
            readonly property bool held: tabId >= 0 && handles.dragTabId === tabId
            readonly property bool over: grab.containsMouse && !handles.dragging && !handles.hintBlocked
            readonly property bool wide: held || over
            readonly property bool shown: held || (!handles.dragging && (over || (tabId >= 0 && handles.nearTabId === tabId)))

            objectName: "splitPageHandle_" + tabId
            x: (tabId >= 0 ? handles.row.x[tabId] : 0) + (page ? page.pageShift : 0)
            y: -handles.frameHeight
            width: tabId >= 0 ? handles.row.width[tabId] : 0
            height: handles.frameHeight

            Rectangle {
                id: bar
                objectName: "splitPageHandleBar"
                anchors.centerIn: parent
                width: Math.min(handle.wide ? 64 : 44, Math.max(0, handle.width - 24))
                height: handle.wide ? 4 : 3
                radius: height / 2
                color: handle.held ? Theme.workspaceAccent : Theme.inkA(handle.over ? 0.62 : 0.36)
                opacity: handle.shown ? 1.0 : 0.0
                visible: opacity > 0.001

                Behavior on opacity {
                    NumberAnimation {
                        duration: handle.shown ? Motion.splitHandleIn : Motion.splitHandleOut
                        easing.type: Easing.OutCubic
                    }
                }
                Behavior on width {
                    enabled: !Motion.reducedMotion
                    NumberAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
                Behavior on height {
                    enabled: !Motion.reducedMotion
                    NumberAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
            }

            MouseArea {
                id: grab
                objectName: "splitPageHandleMouse_" + handle.tabId
                anchors.fill: parent
                anchors.leftMargin: Theme.splitHandleCorner
                anchors.rightMargin: Theme.splitHandleCorner
                hoverEnabled: true
                preventStealing: true
                cursorShape: handles.dragging ? Qt.ClosedHandCursor : Qt.OpenHandCursor

                property int pressTabId: -1
                property real pressX: 0
                // Escape, or a page that went away, ended the drag: the rest of the press does nothing.
                property bool spent: false

                onPressed: function(mouse) {
                    pressTabId = handle.tabId
                    pressX = grab.mapToItem(handles, mouse.x, mouse.y).x
                    spent = false
                }
                onPositionChanged: function(mouse) {
                    if (!pressed || pressTabId < 0 || spent)
                        return
                    const dx = grab.mapToItem(handles, mouse.x, mouse.y).x - pressX
                    if (!handles.dragging) {
                        if (Math.abs(dx) < Theme.splitDragStart)
                            return
                        if (!handles.beginDrag(pressTabId)) {
                            spent = true
                            return
                        }
                    }
                    handles.moveDrag(dx)
                }
                onReleased: function(mouse) {
                    const id = pressTabId
                    pressTabId = -1
                    if (handles.dragging) {
                        handles.endDrag()
                    } else if (!spent && id >= 0 && handles.tabManager && grab.contains(Qt.point(mouse.x, mouse.y))) {
                        handles.tabManager.activateTab(id)
                        handles.tabManager.focusActiveWebView()
                    }
                }
                onCanceled: {
                    pressTabId = -1
                    handles.cancelDrag()
                }

                Connections {
                    target: handles
                    function onDraggingChanged() {
                        if (!handles.dragging && grab.pressTabId >= 0)
                            grab.spent = true
                    }
                }
                Component.onDestruction: {
                    if (pressTabId >= 0 && handles)
                        handles.cancelDrag()
                }
            }
        }
    }
}
