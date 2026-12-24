import QtQuick
import Ravel.Shell
import "SplitReorder.js" as SplitReorder

// RAV-264: the handle in the window frame above each page of a split; for a page under another it is the
// middle of the gap between them (RAV-309). In a row, dragging it left or right moves the page past the
// others. Further down, and in the other shapes, the page is carried over the others: on another page it
// trades places, on an edge it goes next to it, over the sidebar it leaves the split. A plain click goes to
// that page. A handle is never on a page, so it can't cover a site's own top bar or take a click from it, and
// no page is resized while one moves. Fills the web canvas.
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
    property PageDropZone dropZone: null
    // TabManager.activeSplitPanes, for the name and icon on the glass.
    property var pages: []
    // Something else is on top or being resized: no hint. A drag that already runs goes on.
    property bool hintBlocked: false

    readonly property int pageCount: row ? row.ids.length : 0
    readonly property bool dragging: dragTabId >= 0
    property int dragTabId: -1
    // The page that is held: { id, row (the pages when it was picked up), slide (SplitReorder.begin, in a
    // row only), carried (away from its row) }.
    property var _drag: null
    // It is over the sidebar.
    property bool leaving: false
    property var _lastRow: null
    // The page whose top the pointer is near, or -1.
    property int nearTabId: -1

    // The page Items of a split are made and their widths settled by the time this runs.
    onRowChanged: handles.rowChangedFrom(handles._lastRow)
    onVisibleChanged: if (!visible) handles.cancelDrag()

    // New places from anywhere (the handle, the card, a key, the palette, the sidebar): each page slides
    // from where it was drawn.
    function rowChangedFrom(before: var): void {
        const now = handles.row
        handles._lastRow = now
        if (handles._drag) {
            const d = handles._drag
            const same = now && SplitReorder.samePlaces(now, d.row)
                && now.ids.every(function(id) { return now.width[id] === d.row.width[id] && now.height[id] === d.row.height[id] })
            if (!same)
                handles.cancelDrag()
        }
        if (!before || !now || !SplitReorder.sameMembers(before.ids, now.ids) || SplitReorder.samePlaces(before, now))
            return
        for (let i = 0; i < now.ids.length; ++i) {
            const id = now.ids[i]
            const body = handles.bodyForTab ? handles.bodyForTab(id) : null
            const byX = before.x[id] - now.x[id]
            const byY = before.y[id] - now.y[id]
            if (body && (byX !== 0 || byY !== 0 || body.pageShift !== 0 || body.pageShiftY !== 0))
                body.slideFrom(body.pageShift + byX, body.pageShiftY + byY)
        }
    }

    function updateNear(px: real, py: real): void {
        let near = -1
        if (handles.visible && !handles.hintBlocked && !handles.dragging && handles.row && px >= 0) {
            const at = handles.mapFromItem(null, px, py)
            for (let i = 0; i < handles.row.ids.length; ++i) {
                const page = SplitReorder.rectOf(handles.row, handles.row.ids[i])
                const above = page.y > 0 ? handles.gap : handles.frameHeight
                if (at.x >= page.x && at.x <= page.x + page.width && at.y >= page.y - above && at.y <= page.y + Theme.splitHandleNear)
                    near = handles.row.ids[i]
            }
        }
        handles.nearTabId = near
    }

    // Held at x, y of this item.
    function beginDrag(tabId: int, x: real): bool {
        if (!handles.row || handles.row.ids.indexOf(tabId) < 0)
            return false
        const inRow = !handles.row.columns && handles.row.lines.length === 1
        handles._drag = {
            id: tabId, row: handles.row, carried: false,
            slide: inRow ? SplitReorder.begin(tabId, handles.row, handles.gap) : null
        }
        handles.dragTabId = tabId
        handles.nearTabId = -1
        for (let i = 0; i < handles.row.ids.length; ++i) {
            const body = handles.bodyForTab(handles.row.ids[i])
            if (body)
                body.stopSliding()
        }
        const page = handles.bodyForTab(tabId)
        if (page)
            page.lift(x - handles.row.x[tabId])
        return true
    }

    // The pointer is at x, y, dx, dy from where it was pressed.
    function moveDrag(x: real, y: real, dx: real, dy: real): void {
        const d = handles._drag
        if (!d)
            return
        const page = handles.bodyForTab(d.id)
        const carried = !d.slide || Math.abs(dy) > Theme.splitDragFree || handles._overSidebar(x)
        if (carried !== d.carried) {
            d.carried = carried
            if (page)
                page.shrink(carried)
            if (d.slide) {
                // Back to the row as it was: what is under the carried page never shuffles.
                d.slide = SplitReorder.begin(d.id, d.row, handles.gap)
                handles._slideOthers(d)
            }
        }
        if (carried) {
            if (page) {
                page.pageShift = dx
                page.pageShiftY = dy
            }
            handles.leaving = handles._overSidebar(x)
            if (!handles.dropZone)
                return
            if (handles.leaving) {
                handles.dropZone.clear()
                return
            }
            const tab = handles.pages.find(function(pane) { return Number(pane.tabId) === d.id }) || ({})
            handles.dropZone.aim(x, y, d.id, String(tab.title || ""), String(tab.faviconSource || ""), true, "")
            return
        }
        handles.leaving = false
        if (handles.dropZone)
            handles.dropZone.clear()
        const changed = SplitReorder.move(d.slide, dx)
        if (page) {
            page.pageShift = d.slide.pos - d.slide.home[d.id]
            page.pageShiftY = 0
        }
        if (changed)
            handles._slideOthers(d)
    }

    function _slideOthers(d: var): void {
        for (let i = 0; i < d.slide.ids.length; ++i) {
            const id = d.slide.ids[i]
            const body = id === d.id ? null : handles.bodyForTab(id)
            if (body)
                body.slideTo(d.slide.place[id] - d.slide.home[id])
        }
    }

    // Beside the pages, on the side where the window has more than its frame.
    function _overSidebar(x: real): bool {
        const frame = handles.parent
        const lane = handles.frameHeight + 1
        if (!frame || !frame.parent)
            return false
        return (x < -handles.frameHeight && frame.x > lane)
            || (x > handles.width + handles.frameHeight && frame.parent.width - frame.x - frame.width > lane)
    }

    function _letGo(): var {
        const d = handles._drag
        handles._drag = null
        handles.dragTabId = -1
        const page = d ? handles.bodyForTab(d.id) : null
        if (page)
            page.settle()
        return d
    }

    function endDrag(): void {
        const leaving = handles.leaving
        const d = handles._letGo()
        handles.leaving = false
        if (!d)
            return
        let done = false
        if (leaving)
            done = handles.tabManager && handles.tabManager.unsplitTab(d.id)
        else if (d.carried)
            done = handles.dropZone && handles.dropZone.drop()
        else if (!SplitReorder.sameOrder(d.slide.order, d.slide.ids))
            // The pages are already where they go: the new order only takes over from the shift.
            done = handles.tabManager && handles.tabManager.setSplitPaneOrder(handles.splitGroupId, d.slide.order)
        if (!done || leaving)
            handles.putBack(d)
    }

    function cancelDrag(): void {
        const d = handles._letGo()
        handles.leaving = false
        if (!d)
            return
        if (handles.dropZone)
            handles.dropZone.clear()
        handles.putBack(d)
    }

    function putBack(d: var): void {
        for (let i = 0; i < d.row.ids.length; ++i) {
            const body = handles.bodyForTab(d.row.ids[i])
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

            // Under another page: the middle of the gap, the rest of it resizes. On top: the whole frame above.
            readonly property bool low: tabId >= 0 && handles.row.y[tabId] > 0
            readonly property real pageWidth: tabId >= 0 ? handles.row.width[tabId] : 0
            // A page that is carried has no bar: its picture hangs from the pointer.
            readonly property bool carried: held && page && page.pageShrink > 0

            objectName: "splitPageHandle_" + tabId
            x: (tabId >= 0 ? handles.row.x[tabId] : 0) + (low ? Math.round((pageWidth - width) * 0.5) : 0)
                + (page && !carried ? page.pageShift : 0)
            y: low ? handles.row.y[tabId] - handles.gap - 2 : -handles.frameHeight
            width: low ? Math.min(pageWidth, Theme.splitHandleLowWidth) : pageWidth
            height: low ? handles.gap + 4 : handles.frameHeight

            Rectangle {
                id: bar
                objectName: "splitPageHandleBar"
                anchors.centerIn: parent
                width: Math.min(handle.wide ? 64 : 44, Math.max(0, handle.width - 24))
                height: handle.wide ? 4 : 3
                radius: height / 2
                visible: opacity > 0.001 && !handle.carried
                color: handle.held ? Theme.workspaceAccent : Theme.inkA(handle.over ? 0.62 : 0.36)
                opacity: handle.shown ? 1.0 : 0.0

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
                anchors.leftMargin: handle.low ? 0 : Theme.splitHandleCorner
                anchors.rightMargin: handle.low ? 0 : Theme.splitHandleCorner
                hoverEnabled: true
                preventStealing: true
                cursorShape: handles.dragging ? Qt.ClosedHandCursor : Qt.OpenHandCursor

                property int pressTabId: -1
                property point pressAt: Qt.point(0, 0)
                // Escape, or a page that went away, ended the drag: the rest of the press does nothing.
                property bool spent: false

                onPressed: function(mouse) {
                    pressTabId = handle.tabId
                    pressAt = grab.mapToItem(handles, mouse.x, mouse.y)
                    spent = false
                }
                onPositionChanged: function(mouse) {
                    if (!pressed || pressTabId < 0 || spent)
                        return
                    const at = grab.mapToItem(handles, mouse.x, mouse.y)
                    const dx = at.x - pressAt.x
                    const dy = at.y - pressAt.y
                    if (!handles.dragging) {
                        if (Math.hypot(dx, dy) < Theme.splitDragStart)
                            return
                        if (!handles.beginDrag(pressTabId, pressAt.x)) {
                            spent = true
                            return
                        }
                    }
                    handles.moveDrag(at.x, at.y, dx, dy)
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
