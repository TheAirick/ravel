import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "SplitReorder.js" as SplitReorder

// One rounded capsule with a mini tab for each page of a split: a small map of how they stand (RAV-29, RAV-32,
// RAV-309). Side by side is one line; with a page above another it is two.
Item {
    id: splitRow

    property var tabManager: null
    property string rowKey: ""
    property string splitGroupId: ""
    property var splitPanes: []
    property int depth: 0
    property bool isActive: false
    property bool isPinned: false
    property bool isPeek: false
    property string groupId: ""
    property bool splitDropTargetActive: false
    property bool isBeingDragged: false
    property real dragDisplacementY: 0.0
    // RAV-53: true while a drop settles for a row the drop slot already pushed to its new place:
    // the slot closes on it at once, in the same frame the list moves it, so it stays still.
    property bool dragDisplacementSnap: false
    property bool suppressHoverHighlight: false
    // #if RAVEL_BUILD_TESTS
    property bool forceHoverForTesting: false
    // #endif
    // RAV-264: a half dragged sideways moves past the others, as the pages do. Where it started and
    // where it would land now, or -1.
    property int intraDragPaneIndex: -1
    property int intraDragTargetIndex: -1
    property var _halfDrag: null
    readonly property bool halfDragging: intraDragPaneIndex >= 0
    // The tab an open hover card is about: its half stays lit.
    property int cardTabId: -1
    // RAV-53 item 2: a pane is held down with the left button and hasn't become a drag. The whole
    // capsule presses on the spring; the pane still opens on release (Q3: "inside a split, wait
    // for release").
    property bool panePressed: false

    // A Space switch: the pane that is held down lets go (SidebarList.beginDeferredSpaceArrival).
    function cancelHeldPress() {
        splitRow.panePressed = false
    }

    // RAV-53 items 5, 6 and 8 (see TabRow): list motion, travel hiding, and delegate reuse.
    property int travelHiddenTabId: -1
    property real travelReveal: 1.0
    property real listFade: 1.0
    property real listShiftX: 0.0
    property real listShiftY: 0.0
    property bool pooled: false
    // The list's record of what is held down (RAV-263).
    property HeldClick heldClick: null
    property int _activeDragCount: 0
    property bool _destroying: false
    readonly property bool holdingDrag: _activeDragCount > 0
    readonly property real travelOpacity: {
        if (travelHiddenTabId < 0 || !splitPanes)
            return 1.0
        for (var i = 0; i < splitPanes.length; ++i) {
            if (splitPanes[i] && Number(splitPanes[i].tabId) === travelHiddenTabId)
                return travelReveal
        }
        return 1.0
    }

    signal activatePaneRequested(int tabId)
    signal unloadPaneRequested(int tabId)
    signal closePaneRequested(int tabId)
    signal contextMenuRequested(string splitGroupId, int paneTabId, int paneIndex, real localX, real localY, Item anchorItem)
    signal dragStarted(string splitGroupId, int leadTabId, bool isPinned, string title, string faviconSource, real globalX, real globalY)
    signal dragMoved(real globalX, real globalY)
    signal dragEnded(real globalX, real globalY)
    signal hoverStateChanged(bool hovered)
    // One half, for the hover card: what TabRow is to a tab (RAV-264).
    signal halfHoverChanged(Item half, bool hovered)
    signal halfGone(Item half)
    signal pressedForHoverCard()

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property int paneCount: splitPanes ? splitPanes.length : 0
    readonly property bool stacked: SplitReorder.isStacked(splitPanes)
    readonly property int pillLeftInset: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property int pillRightInset: depth > 0 ? 6 : 0
    readonly property real pillX: pillLeftInset
    readonly property real pillWidth: Math.max(0, width - pillLeftInset - pillRightInset)
    readonly property bool rowHovered:
    // #if RAVEL_BUILD_TESTS
        forceHoverForTesting ||
    // #endif
        splitRowHover.hovered

    height: Theme.splitRowH(isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH, stacked)
    visible: !pooled || holdingDrag
    opacity: pooled ? 0.0 : ((isBeingDragged ? 0.35 : 1.0) * listFade * travelOpacity)

    transform: [
        Translate {
            y: splitRow.dragDisplacementY
            Behavior on y {
                enabled: Motion.scale > 0.0 && !splitRow.pooled && !splitRow.dragDisplacementSnap
                NumberAnimation {
                    duration: Motion.gapSlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.outCubicCurve
                }
            }
        },
        Translate {
            x: splitRow.listShiftX
            y: splitRow.listShiftY
        }
    ]

    onRowHoveredChanged: {
        if (!splitRow.pooled)
            splitRow.hoverStateChanged(rowHovered)
    }

    PressSpring {
        id: splitPressSpring
        target: splitRow
        pressed: splitRow.panePressed
        pressedScale: Motion.pressScaleRow
        targetShifts: true
    }
    Component.onDestruction: {
        _destroying = true
        if (panePressed && splitRow.heldClick)
            splitRow.heldClick.rowGone()
        panePressed = false
        var hadExternalDrag = _activeDragCount > 0 && intraDragPaneIndex < 0
        intraDragPaneIndex = -1
        intraDragTargetIndex = -1
        if (_activeDragCount > 0)
            _activeDragCount = 0
        if (hadExternalDrag)
            splitRow.dragEnded(-1, -1)
        if (rowHovered && !splitRow.pooled)
            splitRow.hoverStateChanged(false)
    }

    // RAV-53 step 0: reused delegates (see TabRow).
    ListView.onPooled: {
        if (splitRow.pooled)
            return
        if (rowHovered)
            splitRow.hoverStateChanged(false)
        if (splitRow.panePressed && splitRow.heldClick)
            splitRow.heldClick.rowGone()
        splitRow.pooled = true
        splitRow.resetTransientState()
    }
    ListView.onReused: {
        splitRow.resetTransientState()
        splitRow.pooled = false
        splitHoverWakePill.opacity = splitHoverWakePill.activeHover ? 1.0 : 0.0
        if (rowHovered)
            splitRow.hoverStateChanged(true)
    }

    function resetTransientState() {
        splitDropPopAnim.stop()
        splitHoverWakeAnim.stop()
        splitHoverWakePill.opacity = 0.0
        splitRow.panePressed = false
        splitPressSpring.rest()
        splitRow.cancelHalfDrag()
        splitRow.stopHalves()
        splitRow.stopListMotion()
    }

    // ---- RAV-264: the halves ----
    // One delegate per tab for as long as the tab is in this split: it is moved, not made again, when
    // the order or a title changes, so a press, a drag and an open hover card keep their half.
    readonly property var paneById: {
        var out = ({})
        for (var i = 0; splitPanes && i < splitPanes.length; ++i)
            out[Number(splitPanes[i].tabId)] = splitPanes[i]
        return out
    }
    readonly property var halves: {
        return splitPanes && splitPanes.length > 0
            ? SplitReorder.layout(SplitReorder.evenPanes(splitPanes), halvesArea.width, halvesArea.height, halvesArea.gap) : null
    }
    property var _lastHalves: null

    onSplitPanesChanged: splitRow.syncHalves()
    onHalvesChanged: splitRow.halvesChangedFrom(splitRow._lastHalves)
    Component.onCompleted: splitRow.syncHalves()

    function syncHalves() {
        var ids = []
        for (var i = 0; splitPanes && i < splitPanes.length; ++i)
            ids.push(Number(splitPanes[i].tabId))
        for (var k = halfModel.count - 1; k >= 0; --k) {
            if (ids.indexOf(halfModel.get(k).paneTabId) < 0)
                halfModel.remove(k)
        }
        for (var at = 0; at < ids.length; ++at) {
            var from = -1
            for (var j = at; j < halfModel.count && from < 0; ++j) {
                if (halfModel.get(j).paneTabId === ids[at])
                    from = j
            }
            if (from < 0)
                halfModel.insert(at, { paneTabId: ids[at] })
            else if (from !== at)
                halfModel.move(from, at, 1)
        }
    }

    function halfForTab(tabId) {
        for (var i = 0; i < paneRepeater.count; ++i) {
            var half = paneRepeater.itemAt(i)
            if (half && half.paneTabId === tabId)
                return half
        }
        return null
    }

    function halvesChangedFrom(before) {
        var now = splitRow.halves
        splitRow._lastHalves = now
        if (splitRow._halfDrag && (!now || !SplitReorder.samePlaces(now, splitRow._halfDrag.row)))
            splitRow.cancelHalfDrag()
        if (splitRow.pooled || !before || !now || !SplitReorder.sameMembers(before.ids, now.ids) || SplitReorder.samePlaces(before, now))
            return
        for (var i = 0; i < now.ids.length; ++i) {
            var half = splitRow.halfForTab(now.ids[i])
            if (half)
                half.slideFrom(half.shift + before.x[now.ids[i]] - now.x[now.ids[i]],
                    half.shiftY + before.y[now.ids[i]] - now.y[now.ids[i]])
        }
    }

    function stopHalves() {
        for (var i = 0; i < paneRepeater.count; ++i) {
            if (paneRepeater.itemAt(i))
                paneRepeater.itemAt(i).stopSliding()
        }
    }

    function beginHalfDrag(tabId) {
        if (!splitRow.halves || splitRow.halves.ids.indexOf(tabId) < 0)
            return false
        splitRow.stopHalves()
        // On one line the halves make room for each other; on two lines the held one trades places with the
        // one it is let go on.
        splitRow._halfDrag = {
            id: tabId, row: splitRow.halves, over: -1,
            slide: splitRow.stacked ? null : SplitReorder.begin(tabId, splitRow.halves, halvesArea.gap)
        }
        splitRow.intraDragTargetIndex = splitRow.halves.ids.indexOf(tabId)
        splitRow.intraDragPaneIndex = splitRow.intraDragTargetIndex
        return true
    }

    // Moved by dx, dy since the press; the pointer is at px, py of the halves.
    function moveHalfDrag(dx, dy, px, py) {
        var held = splitRow._halfDrag
        if (!held)
            return
        var item = splitRow.halfForTab(held.id)
        if (!held.slide) {
            if (item) {
                item.shift = dx
                item.shiftY = dy
            }
            var over = SplitReorder.pageAt(held.row, px, py)
            held.over = over === held.id ? -1 : over
            splitRow.intraDragTargetIndex = held.row.ids.indexOf(held.over >= 0 ? held.over : held.id)
            return
        }
        var d = held.slide
        var changed = SplitReorder.move(d, dx)
        if (item)
            item.shift = d.pos - d.home[d.id]
        if (!changed)
            return
        splitRow.intraDragTargetIndex = d.order.indexOf(d.id)
        for (var i = 0; i < d.ids.length; ++i) {
            var half = d.ids[i] === d.id ? null : splitRow.halfForTab(d.ids[i])
            if (half)
                half.slideTo(d.place[d.ids[i]] - d.home[d.ids[i]])
        }
    }

    // Keeps the new order; Escape, a click after all, or a pull out of the row puts the halves back.
    function endHalfDrag(keep) {
        var d = splitRow._halfDrag
        splitRow._halfDrag = null
        splitRow.intraDragPaneIndex = -1
        splitRow.intraDragTargetIndex = -1
        if (!d)
            return
        if (keep && splitRow.tabManager) {
            if (d.slide ? (!SplitReorder.sameOrder(d.slide.order, d.slide.ids)
                    && splitRow.tabManager.setSplitPaneOrder(splitRow.splitGroupId, d.slide.order))
                    : (d.over >= 0 && splitRow.tabManager.tradeSplitPanes(d.id, d.over)))
                return
        }
        for (var i = 0; i < d.row.ids.length; ++i) {
            var half = splitRow.halfForTab(d.row.ids[i])
            if (half)
                half.slideTo(0)
        }
    }

    function cancelHalfDrag() {
        splitRow.endHalfDrag(false)
    }

    ListModel { id: halfModel }

    function stopListMotion() {
        splitRow.listFade = 1.0
        splitRow.listShiftX = 0.0
        splitRow.listShiftY = 0.0
    }

    HoverHandler {
        id: splitRowHover
        enabled: !splitRow.pooled
    }

    onSplitDropTargetActiveChanged: {
        if (splitDropTargetActive && Motion.scale > 0.0 && !splitRow.pooled)
            splitDropPopAnim.restart()
    }

    // On the property, not an Animator: the row may be shifted by the drag (see PressSpring).
    SequentialAnimation {
        id: splitDropPopAnim
        NumberAnimation {
            target: splitRow
            property: "scale"
            from: 1.0
            to: 1.03
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }
        NumberAnimation {
            target: splitRow
            property: "scale"
            from: 1.03
            to: 1.0
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    // Crisp 1.5px rounded outline when dragging another tab over a split with room for it
    Rectangle {
        objectName: "splitRowDropOutline"
        visible: splitRow.splitDropTargetActive
        x: splitRow.pillX - 2
        y: -2
        width: splitRow.pillWidth + 4
        height: splitRow.height + 4
        radius: Theme.radiusRow + 2
        color: Theme.withA(Theme.workspaceAccent, 0.12)
        border.width: 1.5
        border.color: Theme.withA(Theme.workspaceAccent, 0.85)
    }

    // Active split row subtle ambient glow (clean Workspace-accent soft halo, zero dark bleed, RAV-32)
    Item {
        objectName: "splitRowActiveGlow"
        visible: splitRow.isActive
        x: splitRow.pillX
        y: 0
        width: splitRow.pillWidth
        height: splitRow.height
        enabled: false

        SoftShadow {
            anchors.fill: parent
            radius: Theme.radiusRow
            // Within the sidebar's side padding, like the active pill's halo (RAV-53).
            spread: Math.min(10.0, Theme.sidebarPadX)
            blurSigma: 0.7 * spread
            offsetY: 0.0
            shadowColor: Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.20 : 0.16)
            active: splitRow.isActive && !splitRow.isSoftwareRenderer
        }
    }

    // Per-row Ardia velvety hover wake pill for split rows (50ms OutCubic in / 200ms OutCubic out, RAV-32)
    Rectangle {
        id: splitHoverWakePill
        objectName: "splitRowHoverPill"
        readonly property bool activeHover: splitRow.rowHovered
            && !splitRow.isActive
            && !splitRow.suppressHoverHighlight
            && !splitRow.splitDropTargetActive

        x: splitRow.pillX
        y: 0
        width: splitRow.pillWidth
        height: splitRow.height
        radius: Theme.radiusRow
        color: Theme.fillRowHover
        opacity: 0.0
        visible: opacity > 0.001
        enabled: false

        function syncHoverWake() {
            splitHoverWakeAnim.stop()
            var targetOpacity = activeHover ? 1.0 : 0.0
            var dur = activeHover ? Motion.hoverInMs : Motion.hoverOutMs
            if (dur <= 0 || Motion.scale === 0.0) {
                opacity = targetOpacity
                return
            }
            splitHoverWakeAnim.to = targetOpacity
            splitHoverWakeAnim.duration = dur
            splitHoverWakeAnim.restart()
        }

        Component.onCompleted: opacity = activeHover ? 1.0 : 0.0
        onActiveHoverChanged: {
            if (!splitRow.pooled)
                syncHoverWake()
        }

        NumberAnimation {
            id: splitHoverWakeAnim
            target: splitHoverWakePill
            property: "opacity"
            easing.type: Easing.OutCubic
        }
    }

    // Outer split capsule
    Rectangle {
        id: capsule
        objectName: "splitCapsule_" + splitRow.splitGroupId
        x: splitRow.pillX
        y: 0
        width: splitRow.pillWidth
        height: splitRow.height
        radius: Theme.radiusRow
        color: splitRow.isActive
            ? Theme.splitActiveCapsuleFill
            : Theme.inkA(0.06)
        border.width: 1
        border.color: splitRow.isActive
            ? Qt.tint(Theme.tabActiveBorder, Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.22 : 0.18))
            : Theme.inkA(0.10)

        Item {
            id: halvesArea
            readonly property int gap: 3
            anchors.fill: parent
            anchors.margins: 3

            Repeater {
                id: paneRepeater
                model: halfModel

                delegate: Rectangle {
                    id: miniPill

                    required property int index
                    required property int paneTabId
                    readonly property var pane: splitRow.paneById[paneTabId] || ({})

                    readonly property string paneTitle: String(pane.title || "")
                    readonly property string paneFavicon: String(pane.faviconSource || "")
                    readonly property bool paneActive: Boolean(pane.isActive)
                    readonly property bool paneLoading: Boolean(pane.isLoading)
                    readonly property bool paneLoaded: pane.isLoaded !== undefined ? Boolean(pane.isLoaded) : true
                    readonly property bool paneAgentActive: Boolean(pane.agentActive)
                    readonly property bool paneAgentPaused: Boolean(pane.agentPaused)
                    readonly property bool pillHovered: pillHover.hovered || closeBtnMouse.containsMouse
                    // RAV-56: a pane that can never be unloaded (Settings) shows the close ×.
                    readonly property bool paneCanUnload: pane.canUnload !== undefined ? Boolean(pane.canUnload) : paneLoaded
                    readonly property bool paneUnloadActive: paneLoaded && paneCanUnload && RavelConfig.closeButtonBehavior === "unload-then-close"
                    readonly property bool showPaneAction: pillHovered || (RavelConfig.showCloseOnActive && paneActive)
                    readonly property bool held: splitRow._halfDrag !== null && splitRow._halfDrag.id === paneTabId

                    // What the hover card reads from a row (TabHoverPopover.bindFromRow).
                    readonly property bool isSplitHalf: true
                    readonly property string splitGroupId: splitRow.splitGroupId
                    readonly property int tabId: paneTabId
                    readonly property string title: paneTitle
                    readonly property string url: String(pane.url || "")
                    readonly property string faviconSource: paneFavicon
                    readonly property bool isPinned: splitRow.isPinned
                    readonly property bool isActive: paneActive
                    readonly property bool isLoaded: paneLoaded
                    readonly property string lifecycleState: String(pane.lifecycleState || "awake")
                    readonly property bool isAudible: Boolean(pane.isAudible)
                    readonly property bool isMuted: Boolean(pane.isMuted)
                    readonly property bool rowHovered: pillHovered
                    readonly property bool isHovered: pillHovered

                    onPillHoveredChanged: splitRow.halfHoverChanged(miniPill, pillHovered)
                    Component.onDestruction: {
                        if (splitRow && !splitRow._destroying)
                            splitRow.halfGone(miniPill)
                    }

                    // Drawn this far from its place while it is dragged or slides there.
                    property real shift: 0.0
                    property real shiftY: 0.0
                    function stopSliding(): void {
                        shiftAnim.stop()
                        shift = 0.0
                        shiftY = 0.0
                    }
                    function slideFrom(x: real, y: real): void {
                        shiftAnim.stop()
                        shift = x
                        shiftY = y
                        slideTo(0.0)
                    }
                    // Along the line; up and down it always goes back to its place.
                    function slideTo(to: real): void {
                        shiftAnim.stop()
                        const moved = Math.abs(shift - to) >= 0.5 || Math.abs(shiftY) >= 0.5
                        if (!moved || Motion.scale === 0.0 || splitRow.pooled) {
                            shift = to
                            shiftY = 0.0
                            if (moved && Motion.fadesAllowed && !splitRow.pooled)
                                movedFade.restart()
                            return
                        }
                        shiftXAnim.to = to
                        shiftAnim.restart()
                    }
                    ParallelAnimation {
                        id: shiftAnim
                        NumberAnimation {
                            id: shiftXAnim
                            target: miniPill
                            property: "shift"
                            duration: Motion.listMove
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.snappyCurve
                        }
                        NumberAnimation {
                            target: miniPill
                            property: "shiftY"
                            to: 0.0
                            duration: Motion.listMove
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.snappyCurve
                        }
                    }
                    NumberAnimation {
                        id: movedFade
                        target: miniPill
                        property: "opacity"
                        from: 0.35
                        to: 1.0
                        duration: Motion.fade(Motion.reducedFade)
                        easing.type: Easing.OutCubic
                    }

                    objectName: "splitMiniTab_" + paneTabId
                    z: held ? 5 : 0
                    x: (splitRow.halves && splitRow.halves.x[paneTabId] !== undefined ? splitRow.halves.x[paneTabId] : 0) + shift
                    width: splitRow.halves && splitRow.halves.width[paneTabId] !== undefined ? Math.max(20, splitRow.halves.width[paneTabId]) : 20
                    y: (splitRow.halves && splitRow.halves.y[paneTabId] !== undefined ? splitRow.halves.y[paneTabId] : 0) + shiftY
                    height: splitRow.halves && splitRow.halves.height[paneTabId] !== undefined ? splitRow.halves.height[paneTabId] : halvesArea.height
                    // Two lines high: its name may take both.
                    readonly property bool tall: splitRow.stacked && height > halvesArea.height * 0.75
                    readonly property bool tradeTarget: splitRow.halfDragging && splitRow.stacked && splitRow.halves
                        && splitRow.intraDragTargetIndex !== splitRow.intraDragPaneIndex
                        && splitRow.halves.ids[splitRow.intraDragTargetIndex] === paneTabId
                    radius: Math.max(4, Theme.radiusRow - 2)
                    readonly property color restingColor: paneActive
                        ? Theme.splitActivePaneFill
                        : ((pillMouse.pressed && splitRow.panePressed)
                            ? Theme.inkA(0.13)
                            : ((pillHovered || splitRow.cardTabId === paneTabId) ? Theme.inkA(0.10) : Theme.inkA(0.06)))
                    // Solid while it is dragged: it passes over the other halves.
                    color: held ? Theme.over(restingColor, Theme.glassSolid) : restingColor
                    border.width: held || tradeTarget ? 1.5 : (paneActive ? 1 : 0)
                    border.color: held || tradeTarget
                        ? Theme.withA(Theme.workspaceAccent, 0.85)
                        : (paneActive ? Theme.withA(Theme.workspaceAccent, 0.55) : "transparent")

                    Behavior on color {
                        ColorAnimation {
                            duration: miniPill.pillHovered ? Motion.hoverInMs : Motion.hoverOutMs
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    HoverHandler {
                        id: pillHover
                        enabled: !splitRow.pooled
                    }

                    MouseArea {
                        id: pillMouse
                        // Off while the row waits in the list's pool (RAV-53 step 0): a pooled row stays in the scene
                        // and must not catch presses. A press it already held keeps its grab, so the handlers ignore
                        // it too: letting go after a Space switch must not click whatever tab the row showed.
                        enabled: !splitRow.pooled || dragMode !== "none"
                        objectName: "splitMiniTabMouse_" + miniPill.paneTabId
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
                        preventStealing: true
                        cursorShape: dragMode === "halves" ? Qt.ClosedHandCursor : Qt.PointingHandCursor
                        property real pressCapsuleY: 0
                        property string dragMode: "none" // "none" | "halves" | "external"
                        property bool _countedDrag: false

                        // Escape, or a change of the split itself, ended the drag under the pointer: the rest of
                        // this press does nothing.
                        Connections {
                            target: splitRow
                            function onHalfDraggingChanged() {
                                if (!splitRow.halfDragging && pillMouse.dragMode === "halves")
                                    pillMouse.dragMode = "over"
                            }
                        }

                        onPressed: function(mouse) {
                            if (splitRow.pooled && dragMode === "none")
                                return
                            splitRow.pressedForHoverCard()
                            if (mouse.button !== Qt.LeftButton)
                                return
                            pressCapsuleY = miniPill.mapToItem(capsule, mouse.x, mouse.y).y
                            dragMode = "none"
                            splitRow.panePressed = true
                            if (splitRow.heldClick)
                                splitRow.heldClick.begin(miniPill, mouse.x, mouse.y, miniPill.paneTabId, "")
                        }
                        // A press that becomes a drag (swap or move) springs back at once.
                        onDragModeChanged: {
                            var active = dragMode !== "none"
                            if (active && splitRow) {
                                splitRow.panePressed = false
                                if (splitRow.heldClick)
                                    splitRow.heldClick.dragging = true
                            }
                            if (active !== _countedDrag) {
                                _countedDrag = active
                                if (splitRow)
                                    splitRow._activeDragCount = Math.max(0, splitRow._activeDragCount + (active ? 1 : -1))
                            }
                        }
                        Component.onDestruction: {
                            var mode = dragMode
                            // The tab left the split under the press, or its row went away.
                            if (mode === "none" && pressed && splitRow && splitRow.panePressed) {
                                if (splitRow.heldClick)
                                    splitRow.heldClick.rowGone()
                                splitRow.panePressed = false
                            }
                            if (mode !== "none")
                                dragMode = "none"
                            if (_countedDrag) {
                                _countedDrag = false
                                if (splitRow)
                                    splitRow._activeDragCount = Math.max(0, splitRow._activeDragCount - 1)
                            }
                            if (!splitRow || splitRow._destroying)
                                return
                            if (mode === "halves")
                                splitRow.cancelHalfDrag()
                            else if (mode === "external")
                                splitRow.dragEnded(-1, -1)
                        }

                        onPositionChanged: function(mouse) {
                            if (splitRow.pooled && dragMode === "none")
                                return
                            if (!(mouse.buttons & Qt.LeftButton))
                                return
                            if (!splitRow.heldClick)
                                return
                            var at = miniPill.mapToGlobal(mouse.x, mouse.y)
                            // How far the hand moved; the row itself may have slid since the press.
                            var hand = splitRow.heldClick.moved(at)
                            if (dragMode === "none" && splitRow.heldClick.isDrag(at)) {
                                // Sideways moves the half past the others; up or down moves the whole split,
                                // once it leaves the row if the row has two lines.
                                if (splitRow.paneCount >= 2 && (splitRow.stacked || Math.abs(hand.x) >= Math.abs(hand.y))) {
                                    dragMode = splitRow.beginHalfDrag(miniPill.paneTabId) ? "halves" : "over"
                                } else {
                                    dragMode = "external"
                                    splitRow.dragStarted(
                                        splitRow.splitGroupId,
                                        miniPill.paneTabId,
                                        splitRow.isPinned,
                                        miniPill.paneTitle,
                                        miniPill.paneFavicon,
                                        at.x,
                                        at.y)
                                    return
                                }
                            }
                            if (dragMode === "halves") {
                                var handY = pressCapsuleY + hand.y
                                var inCapsule = capsule.mapFromGlobal(at.x, at.y)
                                if (handY < -14 || handY > capsule.height + 14 || inCapsule.x < -24 || inCapsule.x > capsule.width + 24) {
                                    // Out of the capsule: from here on it is the sidebar's drag, of the whole split
                                    // in the list and of this one tab over the pages (RAV-309).
                                    dragMode = "external"
                                    splitRow.cancelHalfDrag()
                                    splitRow.dragStarted(
                                        splitRow.splitGroupId,
                                        miniPill.paneTabId,
                                        splitRow.isPinned,
                                        miniPill.paneTitle,
                                        miniPill.paneFavicon,
                                        at.x,
                                        at.y)
                                    return
                                }
                                var inHalves = halvesArea.mapFromGlobal(at.x, at.y)
                                splitRow.moveHalfDrag(hand.x, hand.y, inHalves.x, inHalves.y)
                            } else if (dragMode === "external") {
                                splitRow.dragMoved(at.x, at.y)
                            }
                        }

                        onReleased: function(mouse) {
                            if (splitRow.pooled && dragMode === "none")
                                return
                            splitRow.panePressed = false
                            var at = miniPill.mapToGlobal(mouse.x, mouse.y)
                            var target = mouse.button === Qt.LeftButton && splitRow.heldClick ? splitRow.heldClick.take(at) : null
                            // A fast click whose slip started a swap or a drag, let go where the pane was
                            // pressed: still a click. (Escape has already ended the drag: then nothing.)
                            if (target && !splitRow.pooled && dragMode === "halves") {
                                dragMode = "none"
                                splitRow.cancelHalfDrag()
                                splitRow.activatePaneRequested(target.tabId)
                                return
                            }
                            if (target && !splitRow.pooled && dragMode === "external" && splitRow.isBeingDragged) {
                                dragMode = "none"
                                splitRow.dragEnded(-1, -1)
                                splitRow.activatePaneRequested(target.tabId)
                                return
                            }
                            if (dragMode === "halves") {
                                dragMode = "none"
                                splitRow.endHalfDrag(true)
                                return
                            }
                            if (dragMode === "over") {
                                dragMode = "none"
                                return
                            }
                            if (dragMode === "external") {
                                dragMode = "none"
                                splitRow.dragEnded(at.x, at.y)
                                return
                            }
                            if (mouse.button === Qt.MiddleButton) {
                                splitRow.closePaneRequested(miniPill.paneTabId)
                            } else if (mouse.button === Qt.RightButton) {
                                var pt = miniPill.mapToItem(splitRow, mouse.x, mouse.y)
                                splitRow.contextMenuRequested(
                                    splitRow.splitGroupId,
                                    miniPill.paneTabId,
                                    miniPill.index,
                                    pt.x,
                                    pt.y,
                                    splitRow)
                            } else if (target) {
                                // Letting go somewhere else cancels the click, as on rows and tiles.
                                splitRow.activatePaneRequested(target.tabId)
                            }
                        }

                        onCanceled: {
                            splitRow.panePressed = false
                            if (dragMode === "halves" || dragMode === "over") {
                                dragMode = "none"
                                splitRow.cancelHalfDrag()
                            } else if (dragMode === "external") {
                                dragMode = "none"
                                splitRow.dragEnded(-1, -1)
                            } else if (splitRow.heldClick) {
                                splitRow.heldClick.rowGone()
                            }
                        }
                    }

                    // 14px favicon (Ardia split pane metric, dimmed when pane is frozen/unloaded)
                    Item {
                        id: miniFavicon
                        CaptureBadge {
                            tabId: miniPill.tabId
                            anchors.bottom: parent.bottom
                            anchors.right: parent.right
                        }
                        x: 6
                        width: 14
                        height: 14
                        anchors.verticalCenter: parent.verticalCenter
                        opacity: !miniPill.paneLoaded ? 0.55 : 1.0

                        Image {
                            id: miniFavImg
                            anchors.fill: parent
                            source: miniPill.paneFavicon
                            asynchronous: true
                            cache: false
                            smooth: true
                            sourceSize: Qt.size(28, 28)
                            fillMode: Image.PreserveAspectFit
                            visible: status === Image.Ready
                        }

                        Rectangle {
                            anchors.fill: parent
                            radius: 3
                            color: Theme.fillMuted
                            visible: miniFavImg.status !== Image.Ready

                            Text {
                                anchors.centerIn: parent
                                text: miniPill.paneLoading
                                    ? "\u2022"
                                    : (miniPill.paneTitle.length > 0 ? miniPill.paneTitle.charAt(0).toUpperCase() : "R")
                                color: miniPill.paneLoaded ? Theme.textSecondary : Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: 9
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }

                        Rectangle {
                            objectName: "splitPaneAgentDot_" + miniPill.paneTabId
                            visible: RavelConfig.automationEnabled && miniPill.paneAgentActive
                            width: 5
                            height: 5
                            radius: 2.5
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.rightMargin: -1
                            anchors.topMargin: -1
                            color: Theme.agentTint(Theme.workspaceAccent)
                            opacity: miniPill.paneAgentPaused ? 0.50 : 0.95
                        }
                    }

                    // FadeText title (zero ellipsis!)
                    FadeText {
                        visible: !miniPill.tall
                        x: 6 + 14 + 6
                        width: Math.max(0, miniPill.width - x - 5)
                        height: parent.height
                        rightInset: miniPill.showPaneAction ? 23 : 0
                        text: miniPill.paneTitle.length > 0 ? miniPill.paneTitle : qsTr("New Tab")
                        color: miniPill.paneActive
                            ? (miniPill.paneLoaded ? Theme.textActive : Theme.textSecondary)
                            : (miniPill.paneLoaded ? Theme.textRow : Theme.inkA(Theme.dark ? 0.50 : 0.48))
                        fontPixelSize: Math.max(11, Theme.fontBody - 1)
                        fontWeight: Theme.fontWeightMedium
                    }

                    Text {
                        objectName: "splitMiniTallTitle"
                        visible: miniPill.tall
                        anchors.verticalCenter: parent.verticalCenter
                        x: 6 + 14 + 6
                        width: Math.max(0, miniPill.width - x - (miniPill.showPaneAction ? 25 : 5))
                        text: miniPill.paneTitle.length > 0 ? miniPill.paneTitle : qsTr("New Tab")
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        color: miniPill.paneActive
                            ? (miniPill.paneLoaded ? Theme.textActive : Theme.textSecondary)
                            : (miniPill.paneLoaded ? Theme.textRow : Theme.inkA(Theme.dark ? 0.50 : 0.48))
                        font.family: Theme.fontFamily
                        font.pixelSize: Math.max(11, Theme.fontBody - 1)
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    // Crisp 22x22 circular hover-only unload ("–") -> close ("×") button with 13px stroked vector icon (RAV-32)
                    Rectangle {
                        id: miniCloseBtn
                        objectName: "splitMiniClose_" + miniPill.paneTabId
                        readonly property string actionKind: miniPill.paneUnloadActive ? "unload" : "close"

                        width: Math.min(Theme.closeBtnSize, Math.max(18, Math.min(miniPill.height, Theme.rowH - 6) - 2))
                        height: width
                        radius: width / 2
                        anchors.right: parent.right
                        anchors.rightMargin: 2
                        anchors.verticalCenter: parent.verticalCenter
                        color: closeBtnMouse.containsMouse ? Theme.inkA(0.16) : "transparent"
                        opacity: miniPill.showPaneAction ? 1.0 : 0.0
                        visible: opacity > 0.001
                        scale: closeBtnMouse.pressed ? Motion.pressScaleIcon : 1.0

                        Behavior on opacity {
                            enabled: Motion.scale > 0.0 && !splitRow.pooled
                            OpacityAnimator {
                                duration: miniPill.showPaneAction ? Motion.hoverInMs : Motion.hoverOutMs
                                easing.type: Easing.OutCubic
                            }
                        }

                        ToolTip.visible: closeBtnMouse.containsMouse
                        ToolTip.delay: 450
                        ToolTip.text: miniPill.paneUnloadActive ? qsTr("Unload tab") : qsTr("Close tab")

                        AnimatedCloseIcon {
                            id: splitActionGlyph
                            objectName: "splitActionGlyph"
                            anchors.centerIn: parent
                            mode: miniPill.paneUnloadActive ? "minus" : "close"
                            opticalSize: 16
                            color: closeBtnMouse.containsMouse ? Theme.inkA(0.95) : Theme.inkA(0.72)
                            hovered: closeBtnMouse.containsMouse
                            pressed: closeBtnMouse.pressed
                        }

                        MouseArea {
                            id: closeBtnMouse
                            enabled: !splitRow.pooled
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: function(mouse) {
                                if (splitRow.pooled)
                                    return
                                if (miniPill.paneUnloadActive && !(mouse.modifiers & Qt.ShiftModifier))
                                    splitRow.unloadPaneRequested(miniPill.paneTabId)
                                else
                                    splitRow.closePaneRequested(miniPill.paneTabId)
                            }
                        }
                    }
                }
            }
        }

        // Subtle split badge shown on the right when dragging another tab over a split with room for it
        WonderIcon {
            visible: opacity > 0.001
            opacity: splitRow.splitDropTargetActive ? 1.0 : 0.0
            anchors.right: parent.right
            anchors.rightMargin: 7
            anchors.verticalCenter: parent.verticalCenter
            name: IconSet.split
            opticalSize: 16
            color: Theme.withA(Theme.workspaceAccent, 0.90)
            z: 10

            Behavior on opacity {
                enabled: !Motion.reducedMotion && !splitRow.pooled
                OpacityAnimator {
                    duration: Motion.iconFadeIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }
    }
}
