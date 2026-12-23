import QtQuick
import QtQuick.Controls
import QtQuick.Shapes
import Ravel.Shell

// Single rounded capsule row showing 2–3 split-view mini-tabs side-by-side (RAV-29, RAV-32).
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
    property bool forceHoverForTesting: false
    // Intra-capsule horizontal drag-to-swap state (RAV-29)
    property int intraDragPaneIndex: -1
    property int intraDragTargetIndex: -1
    property real intraDragOffsetX: 0.0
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

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property int paneCount: splitPanes ? splitPanes.length : 0
    readonly property int pillLeftInset: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property int pillRightInset: depth > 0 ? 6 : 0
    readonly property real pillX: pillLeftInset
    readonly property real pillWidth: Math.max(0, width - pillLeftInset - pillRightInset)
    readonly property bool rowHovered: forceHoverForTesting || splitRowHover.hovered

    height: isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH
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
        if (intraDragPaneIndex >= 0) {
            intraDragPaneIndex = -1
            intraDragTargetIndex = -1
            intraDragOffsetX = 0.0
        }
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
        splitRow.intraDragPaneIndex = -1
        splitRow.intraDragTargetIndex = -1
        splitRow.intraDragOffsetX = 0.0
        splitRow.stopListMotion()
    }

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

    // Crisp 1.5px rounded outline when dragging a 3rd tab over a 2-pane SplitTabRow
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

        Row {
            id: pillsRow
            anchors.fill: parent
            anchors.margins: 3
            spacing: 3

            Repeater {
                id: paneRepeater
                model: splitRow.splitPanes

                delegate: Rectangle {
                    id: miniPill

                    required property int index
                    required property var modelData

                    readonly property int paneTabId: Number(modelData.tabId !== undefined ? modelData.tabId : -1)
                    readonly property string paneTitle: String(modelData.title || "")
                    readonly property string paneFavicon: String(modelData.faviconSource || "")
                    readonly property bool paneActive: Boolean(modelData.isActive)
                    readonly property bool paneLoading: Boolean(modelData.isLoading)
                    readonly property bool paneLoaded: modelData.isLoaded !== undefined ? Boolean(modelData.isLoaded) : true
                    readonly property bool paneAgentActive: Boolean(modelData.agentActive)
                    readonly property bool paneAgentPaused: Boolean(modelData.agentPaused)
                    readonly property bool pillHovered: pillHover.hovered || closeBtnMouse.containsMouse
                    // RAV-56: a pane that can never be unloaded (Settings) shows the close ×.
                    readonly property bool paneCanUnload: modelData.canUnload !== undefined ? Boolean(modelData.canUnload) : paneLoaded
                    readonly property bool paneUnloadActive: paneLoaded && paneCanUnload && RavelConfig.closeButtonBehavior === "unload-then-close"
                    readonly property bool showPaneAction: pillHovered || (RavelConfig.showCloseOnActive && paneActive)

                    readonly property bool isIntraDragged: splitRow.intraDragPaneIndex === index
                    readonly property bool isIntraSwapTarget: splitRow.intraDragPaneIndex >= 0
                        && splitRow.intraDragTargetIndex === index
                        && splitRow.intraDragPaneIndex !== index

                    objectName: "splitMiniTab_" + paneTabId
                    z: isIntraDragged ? 5 : 0
                    opacity: isIntraDragged ? 0.90 : 1.0
                    width: {
                        var n = Math.max(1, splitRow.paneCount)
                        var totalGaps = Math.max(0, n - 1) * pillsRow.spacing
                        var baseW = Math.floor((pillsRow.width - totalGaps) / n)
                        if (index === n - 1)
                            return Math.max(20, pillsRow.width - totalGaps - baseW * (n - 1))
                        return Math.max(20, baseW)
                    }
                    height: pillsRow.height
                    radius: Math.max(4, Theme.radiusRow - 2)
                    color: isIntraSwapTarget
                        ? Theme.withA(Theme.workspaceAccent, 0.22)
                        : (paneActive
                            ? Theme.splitActivePaneFill
                            : ((pillMouse.pressed && splitRow.panePressed)
                                ? Theme.inkA(0.13)
                                : (pillHovered ? Theme.inkA(0.10) : Theme.inkA(0.06))))
                    border.width: (isIntraSwapTarget || isIntraDragged) ? 1.5 : (paneActive ? 1 : 0)
                    border.color: isIntraSwapTarget
                        ? Theme.withA(Theme.workspaceAccent, 0.85)
                        : (isIntraDragged
                            ? Theme.withA(Theme.workspaceAccent, 0.70)
                            : (paneActive ? Theme.withA(Theme.workspaceAccent, 0.55) : "transparent"))

                    transform: Translate {
                        x: miniPill.isIntraDragged ? Math.round(splitRow.intraDragOffsetX * 0.35) : 0
                    }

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
                        cursorShape: dragMode === "intraSwap" ? Qt.ClosedHandCursor : Qt.PointingHandCursor
                        property real pressCapsuleX: 0
                        property real pressCapsuleY: 0
                        property string dragMode: "none" // "none" | "intraSwap" | "external"
                        property bool _countedDrag: false

                        function resetIntraSwap() {
                            splitRow.intraDragPaneIndex = -1
                            splitRow.intraDragTargetIndex = -1
                            splitRow.intraDragOffsetX = 0.0
                        }

                        onPressed: function(mouse) {
                            if (splitRow.pooled && dragMode === "none")
                                return
                            if (mouse.button !== Qt.LeftButton)
                                return
                            var inCapsule = miniPill.mapToItem(capsule, mouse.x, mouse.y)
                            pressCapsuleX = inCapsule.x
                            pressCapsuleY = inCapsule.y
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
                            // The pane is made again whenever anything about the split changes (a title
                            // that arrives is enough), also under a press.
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
                            if (mode === "intraSwap")
                                resetIntraSwap()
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
                                // Predominantly horizontal drag inside a multi-pane SplitTabRow swaps pane order;
                                // vertical drag out of the capsule moves/reorders the split row in the sidebar.
                                if (splitRow.paneCount >= 2 && Math.abs(hand.x) >= Math.abs(hand.y)) {
                                    dragMode = "intraSwap"
                                    splitRow.intraDragPaneIndex = miniPill.index
                                    splitRow.intraDragTargetIndex = miniPill.index
                                    splitRow.intraDragOffsetX = 0.0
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
                            if (dragMode === "intraSwap") {
                                var pt = miniPill.mapToItem(capsule, mouse.x, mouse.y)
                                var handY = pressCapsuleY + hand.y
                                if (handY < -14 || handY > capsule.height + 14) {
                                    // Dragged vertically out of the split capsule -> hand off to sidebar row drag!
                                    resetIntraSwap()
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
                                var n = Math.max(1, splitRow.paneCount)
                                var slotW = Math.max(1, pillsRow.width / n)
                                var targetIdx = Math.max(0, Math.min(n - 1, Math.floor((pt.x - 3) / slotW)))
                                splitRow.intraDragTargetIndex = targetIdx
                                splitRow.intraDragOffsetX = Math.max(-pillsRow.width, Math.min(pillsRow.width, pt.x - pressCapsuleX))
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
                            if (target && !splitRow.pooled && dragMode === "intraSwap") {
                                dragMode = "none"
                                resetIntraSwap()
                                splitRow.activatePaneRequested(target.tabId)
                                return
                            }
                            if (target && !splitRow.pooled && dragMode === "external" && splitRow.isBeingDragged) {
                                dragMode = "none"
                                splitRow.dragEnded(-1, -1)
                                splitRow.activatePaneRequested(target.tabId)
                                return
                            }
                            if (dragMode === "intraSwap") {
                                var fromIdx = splitRow.intraDragPaneIndex
                                var toIdx = splitRow.intraDragTargetIndex
                                dragMode = "none"
                                resetIntraSwap()
                                if (fromIdx >= 0 && toIdx >= 0 && fromIdx !== toIdx && splitRow.tabManager)
                                    splitRow.tabManager.swapSplitPanes(splitRow.splitGroupId, fromIdx, toIdx)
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
                            if (dragMode === "intraSwap") {
                                dragMode = "none"
                                resetIntraSwap()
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
                            cache: true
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
                            color: Qt.tint(Theme.workspaceAccent, "#3838BDF8")
                            opacity: miniPill.paneAgentPaused ? 0.50 : 0.95
                        }
                    }

                    // FadeText title (zero ellipsis!)
                    FadeText {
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

                    // Crisp 22x22 circular hover-only unload ("–") -> close ("×") button with 13px stroked vector icon (RAV-32)
                    Rectangle {
                        id: miniCloseBtn
                        objectName: "splitMiniClose_" + miniPill.paneTabId
                        readonly property string actionKind: miniPill.paneUnloadActive ? "unload" : "close"

                        width: Math.min(Theme.closeBtnSize, Math.max(18, miniPill.height - 2))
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
                        ToolTip.text: miniPill.paneUnloadActive ? qsTr("Unload pane") : qsTr("Close pane")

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

        // Subtle split badge shown on the right when dragging a 3rd tab over a 2-pane split row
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
