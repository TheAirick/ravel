import QtQuick
import QtQuick.Controls
import QtQuick.Shapes
import Ravel.Shell

// Shared tab row for Today, Pinned, Stacked Pinned (§3.5), and collapsed-group Peek children (§2.6, §2.7, §4.4, RAV-32).
Item {
    id: tabRow

    property var tabManager: null
    property int tabId: -1
    property string rowKey: ""
    property string title: ""
    property string url: ""
    property string faviconSource: ""
    property int depth: 0
    property bool isActive: false
    property bool isLoaded: true
    // RAV-56: SidebarListModel's canUnload (TabManager::canUnloadEntry). False for a tab that can
    // never be unloaded (a Ravel page such as Settings): its button is then the close ×, not −.
    property bool canUnload: true
    property bool isLoading: false
    property string lifecycleState: "awake"
    property bool agentActive: false
    property bool agentPaused: false
    property bool leftForUser: false
    property string leftByAgent: ""
    property bool isAudible: false
    property bool isMuted: false
    property bool isPinned: false
    property bool isPeek: false
    property bool isDraft: false
    property bool recentlySpawned: false
    property string groupId: ""
    // Stacked Pinned Tab roles (§3.5)
    property bool isStack: false
    property string stackId: ""
    property string stackName: "Stack"
    property int stackCount: 0
    property var stackFavicons: []
    // Auto-archive final-hour warning roles (§4.4)
    property real archiveSoonFraction: 0.0
    property int archiveMinutesRemaining: -1
    // Drag-and-drop & live folder displacement states (§3.6, RAV-29, RAV-32)
    property bool dropTargetActive: false
    property bool splitDropTargetActive: false
    property bool splitDropInsertLeft: false
    property bool isBeingDragged: false
    property real dragDisplacementY: 0.0
    // RAV-53: true while a drop settles for a row the drop slot already pushed to its new place:
    // the slot closes on it at once, in the same frame the list moves it, so it stays still.
    property bool dragDisplacementSnap: false
    property bool suppressHoverHighlight: false
    property bool forceHoverForTesting: false
    // RAV-53 item 2 (Q3): a plain left press opens the tab on the press. Off where opening the tab
    // replaces the list under the pointer (the Space organizer opens the tab in its Space).
    property bool openOnPress: true
    // RAV-53 item 8: the tab travelling to this row right now (TravelGhost) and how much of the row
    // shows meanwhile (0 while the ghost flies, fades 0 -> 1 under Reduced). Set by SidebarList.
    property int travelHiddenTabId: -1
    property real travelReveal: 1.0
    readonly property real travelOpacity: (travelHiddenTabId >= 0 && travelHiddenTabId === tabId) ? travelReveal : 1.0
    // RAV-53 items 5 and 6: list motion driven by SidebarList's add/remove transitions. listFade and
    // listShift* are the row's own entrance/exit (so the opacity binding below survives them).
    // Rows keep their height: the room opens and closes by moving the rows below (the design's
    // "displaced" variant of item 6).
    property real listFade: 1.0
    property real listShiftX: 0.0
    property real listShiftY: 0.0
    // RAV-53 step 0 (RAV-55 finding 3): SidebarList's ListView reuses delegates. While pooled, the
    // row reports nothing and its Behaviors are off, so taking on another tab's data on reuse snaps
    // instead of animating from the old tab's state.
    property bool pooled: false

    // focusPage: also focus the page (and dismiss a hover sidebar). False when the tab opens on
    // the press (RAV-53 item 2): the page is focused on a release that didn't become a drag
    // (focusPageRequested), so the hover sidebar stays while the press may still turn into a drag.
    signal activateRequested(int tabId, bool focusPage)
    signal activateStackRequested(string stackId, bool focusPage)
    signal focusPageRequested()
    // The row is held down / let go (SidebarList counts these: the hover sidebar stays up under a press).
    signal pressHeldChanged(bool held)
    signal unloadRequested(int tabId)
    signal closeRequested(int tabId)
    signal closeStackRequested(string stackId)
    signal openStackRequested(string stackId, string stackName, Item anchorItem)
    signal toggleMuteRequested(int tabId)
    signal contextMenuRequested(int tabId, bool isStack, string stackId, real localX, real localY, Item anchorItem)
    signal dragStarted(int tabId, bool isPinned, bool isStack, string stackId, string title, string faviconSource, real globalX, real globalY)
    signal dragMoved(real globalX, real globalY)
    signal dragEnded(real globalX, real globalY)
    signal hoverStateChanged(bool hovered)
    signal pressedForHoverCard()
    // RAV-53 item 1: tells SidebarList's shared active pill (ActiveRowPill) that this row became
    // active or stopped being active (also when its delegate is created or destroyed while active).
    // `fresh`: the delegate was just created (the ListView may not have placed it yet).
    signal activeRowChanged(bool active, bool fresh)

    // Indented child pill geometry inside expanded folders (RAV-32, Ardia parity)
    readonly property int pillLeftInset: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property int pillRightInset: depth > 0 ? 6 : 0
    readonly property real pillX: pillLeftInset
    readonly property real pillWidth: Math.max(0, width - pillLeftInset - pillRightInset)
    // Live drag displacement (the Translate below), so the shared pill follows it.
    readonly property real shiftY: rowShift.y
    readonly property real pillOpacity: isDraft ? 0.50 : 1.0
    // RAV-53 item 2: the row is held down (left button, not dragging). Drives the press spring,
    // the pressed fill, and the shared pill's press.
    property bool _pressCancelled: false
    readonly property bool pressVisual: !tabRow._pressCancelled && rowMouse.pressed && (rowMouse.pressedButtons & Qt.LeftButton) && !rowMouse.dragging

    function cancelHeldPress() {
        if (rowMouse.dragging)
            return
        tabRow._pressCancelled = true
        rowMouse.openedOnPress = false
        rowMouse.focusOnRelease = false
        if (pressSpringLoader.item)
            pressSpringLoader.item.rest()
        else
            tabRow.scale = 1.0
    }

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool rowHovered: forceHoverForTesting || rowHover.hovered || closeMouse.containsMouse || (audioBtnLoader.item ? audioBtnLoader.item.audioHovered : false) || (leftForYouLoader.item ? leftForYouLoader.item.markerHovered : false)
    readonly property bool showClose: tabRow.rowHovered || (RavelConfig.showCloseOnActive && tabRow.isActive)
    readonly property bool unloadActionActive: !tabRow.isStack && tabRow.isLoaded && tabRow.canUnload
        && RavelConfig.closeButtonBehavior === "unload-then-close"
    readonly property bool showStackChip: tabRow.isStack && tabRow.stackCount > 1 && !tabRow.rowHovered
    readonly property bool showAudio: !tabRow.isStack && (tabRow.isAudible || tabRow.isMuted)
    readonly property bool showLeftForYou: RavelConfig.automationEnabled && !tabRow.isStack && tabRow.leftForUser
    readonly property string leftForYouLabel: tabRow.leftByAgent.length > 0
        ? qsTr("Left for you by %1").arg(tabRow.leftByAgent)
        : qsTr("Left for you by your agent")
    readonly property bool isFrozen: !tabRow.isStack && tabRow.isLoaded && tabRow.lifecycleState === "frozen"
    readonly property bool archiveSoon: !tabRow.isPinned && !tabRow.isActive && tabRow.archiveSoonFraction > 0.0
    readonly property int faviconX: depth > 0
        ? Math.round(pillLeftInset + Theme.rowPadL)
        : Math.round(Theme.rowPadL)
    readonly property int stackClusterWidth: {
        if (!isStack)
            return Theme.favicon
        var count = Math.min(3, Math.max(2, stackFavicons ? stackFavicons.length : 2))
        return Theme.favicon + (count - 1) * 10
    }
    readonly property real trailingInset: {
        var reserve = 0
        if (showClose || showStackChip)
            reserve += Theme.closeBtnSize + 4
        if (showAudio)
            reserve += Theme.closeBtnSize + 4
        if (showLeftForYou)
            reserve += Theme.closeBtnSize + 4
        return reserve
    }

    height: isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH
    // Qt 6.12 ListView with reuseItems + a remove Transition can leave pooled delegates unculled
    // (e.g. multi-range Space-switch diffs or an interrupted remove fade). Hide pooled rows
    // outright; keep visible only while a live drag grab rides the row (RAV-53) with opacity 0.
    visible: !pooled || rowMouse.dragging
    opacity: pooled ? 0.0 : ((isBeingDragged ? 0.35 : 1.0) * listFade * travelOpacity)

    transform: [
        Translate {
            id: rowShift
            y: tabRow.dragDisplacementY
            // RAV-53 item 12: drag gaps and the insertion nudge open and close on gapSlide (125 ms ease-out).
            Behavior on y {
                enabled: Motion.scale > 0.0 && !tabRow.pooled && !tabRow.dragDisplacementSnap
                NumberAnimation {
                    duration: Motion.gapSlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.outCubicCurve
                }
            }
        },
        Translate {
            x: tabRow.listShiftX
            y: tabRow.listShiftY
        }
    ]

    onRowHoveredChanged: {
        if (!tabRow.pooled)
            tabRow.hoverStateChanged(rowHovered)
    }
    onIsActiveChanged: {
        if (!tabRow.pooled)
            tabRow.activeRowChanged(isActive, false)
    }
    onPressVisualChanged: {
        if (pressVisual)
            _pressSpringActive = true
        if (!tabRow.pooled)
            tabRow.pressHeldChanged(pressVisual)
    }
    Component.onDestruction: {
        // The view let go of the row that holds a drag (its pool was drained): end the drag as a
        // cancel, so it glides home instead of hanging with no row to report the release.
        if (rowMouse.dragging) {
            rowMouse.dragging = false
            tabRow.dragEnded(-1, -1)
        }
        if (tabRow.pooled)
            return
        if (pressVisual)
            tabRow.pressHeldChanged(false)
        if (rowHovered)
            tabRow.hoverStateChanged(false)
        if (isActive)
            tabRow.activeRowChanged(false, false)
    }

    // Into the pool: report what a destruction would (press, hover, the shared pill), then drop every
    // per-row state that isn't bound to model data.
    ListView.onPooled: {
        if (tabRow.pooled)
            return
        if (pressVisual)
            tabRow.pressHeldChanged(false)
        if (rowHovered)
            tabRow.hoverStateChanged(false)
        if (isActive)
            tabRow.activeRowChanged(false, false)
        tabRow.pooled = true
        tabRow.resetTransientState()
    }
    // Out of the pool with another row's data: start clean, as a new delegate would
    // (Component.onCompleted below).
    ListView.onReused: {
        tabRow.resetTransientState()
        tabRow.pooled = false
        hoverWakePill.opacity = hoverWakePill.activeHover ? 1.0 : 0.0
        if (rowHovered)
            tabRow.hoverStateChanged(true)
        if (pressVisual)
            tabRow.pressHeldChanged(true)
        if (tabRow.recentlySpawned)
            triggerLandingGlow()
        if (tabRow.isActive)
            tabRow.activeRowChanged(true, true)
    }

    property bool _landingGlowActive: false
    property bool _pressSpringActive: false

    function resetTransientState() {
        tabRow._landingGlowActive = false
        tabRow._pressSpringActive = false
        hoverWakeOpacityAnim.stop()
        hoverWakePill.opacity = 0.0
        if (pressSpringLoader.item)
            pressSpringLoader.item.rest()
        else
            tabRow.scale = 1.0
        // A drag under way keeps going: the pooled (or reused) row keeps its mouse grab, and its
        // release ends the drag where the pointer lets go (FolderTile, SplitTabRow and the folder
        // header do the same). Clearing it here dropped the grab with no dragEnded, and the drag
        // hung until Escape (a far auto-scroll, a Space switch or a closed tab mid-drag).
        if (!rowMouse.dragging) {
            tabRow._pressCancelled = false
            rowMouse.openedOnPress = false
            rowMouse.focusOnRelease = false
        }
        tabRow.stopListMotion()
    }

    // Ends any add/remove motion at its rest state (a row that was mid-transition when pooled).
    function stopListMotion() {
        tabRow.listFade = 1.0
        tabRow.listShiftX = 0.0
        tabRow.listShiftY = 0.0
    }

    // Lazy-loaded press spring so unpressed rows pay zero animation allocation on Space switch (RAV-108).
    Loader {
        id: pressSpringLoader
        active: tabRow._pressSpringActive
        sourceComponent: PressSpring {
            target: tabRow
            pressed: tabRow.pressVisual
            pressedScale: Motion.pressScaleRow
            onRunningChanged: {
                if (!running && !tabRow.pressVisual && Math.abs(tabRow.scale - 1.0) < 0.0005)
                    Qt.callLater(function() {
                        if (tabRow && !tabRow.pressVisual && Math.abs(tabRow.scale - 1.0) < 0.0005)
                            tabRow._pressSpringActive = false
                    })
            }
        }
    }

    function triggerLandingGlow() {
        if (Motion.scale > 0.0) {
            tabRow._landingGlowActive = true
            if (underlayFxLoader.item)
                underlayFxLoader.item.restartGlow()
        }
    }

    Component.onCompleted: {
        if (tabRow.recentlySpawned)
            triggerLandingGlow()
        if (tabRow.isActive)
            tabRow.activeRowChanged(true, true)
    }

    onRecentlySpawnedChanged: {
        if (recentlySpawned && !tabRow.pooled)
            triggerLandingGlow()
    }

    onDropTargetActiveChanged: {
        if (dropTargetActive && Motion.scale > 0.0 && !tabRow.pooled && underlayFxLoader.item)
            underlayFxLoader.item.triggerDropPop()
    }

    onSplitDropTargetActiveChanged: {
        if (splitDropTargetActive && Motion.scale > 0.0 && !tabRow.pooled && underlayFxLoader.item)
            underlayFxLoader.item.triggerDropPop()
    }

    // Lazy underlay (no z, declared before favicon & title) for stack-drop dwell ring, drop pop,
    // and landing glow so they paint underneath the row's favicon and text just like the original
    // static items while costing zero allocations on resting rows (RAV-108).
    Loader {
        id: underlayFxLoader
        active: tabRow.dropTargetActive || tabRow.splitDropTargetActive || tabRow._landingGlowActive
        anchors.fill: parent
        sourceComponent: Item {
            function triggerDropPop() {
                if (Motion.scale > 0.0 && !tabRow.pooled)
                    rowDropPopAnim.restart()
            }
            function restartGlow() {
                landingGlowAnim.restart()
            }

            Component.onCompleted: {
                if (tabRow._landingGlowActive)
                    landingGlowAnim.restart()
                if ((tabRow.dropTargetActive || tabRow.splitDropTargetActive) && Motion.scale > 0.0 && !tabRow.pooled)
                    rowDropPopAnim.restart()
            }

            SequentialAnimation {
                id: rowDropPopAnim
                ScaleAnimator {
                    target: tabRow
                    from: 1.0
                    to: 1.03
                    duration: Math.max(1, Math.round(Motion.quick * 0.5))
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.popCurve
                }
                ScaleAnimator {
                    target: tabRow
                    from: 1.03
                    to: 1.0
                    duration: Math.max(1, Math.round(Motion.quick * 0.5))
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            // Outer 2px accent drop ring during 220ms stack dwell (§3.6)
            Rectangle {
                visible: tabRow.dropTargetActive && !tabRow.splitDropTargetActive
                x: tabRow.pillX - 2
                y: -2
                width: tabRow.pillWidth + 4
                height: parent.height + 4
                radius: Theme.radiusRow + 2
                color: visible ? Theme.withA(Theme.workspaceAccent, 0.14) : "transparent"
                border.width: 2
                border.color: visible ? Theme.workspaceAccent : "transparent"
            }

            // 600 ms landing glow on background smart middle-click spawn (§4.2 & §5.2)
            Rectangle {
                id: landingGlow
                x: tabRow.pillX
                y: 0
                width: tabRow.pillWidth
                height: parent.height
                radius: Theme.radiusRow
                color: visible ? Theme.withA(Theme.workspaceAccent, 0.12) : "transparent"
                opacity: 0.0
                visible: opacity > 0.001

                SequentialAnimation {
                    id: landingGlowAnim
                    PropertyAction { target: landingGlow; property: "opacity"; value: 1.0 }
                    NumberAnimation {
                        target: landingGlow
                        property: "opacity"
                        from: 1.0
                        to: 0.0
                        duration: Motion.ms(600)
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeOutCurve
                    }
                    onFinished: tabRow._landingGlowActive = false
                }
            }
        }
    }

    // Crisp 1.5px rounded outline + sliding left/right split drop slot preview at z: 8 (RAV-29)
    Loader {
        id: splitDropOverlayLoader
        active: tabRow.splitDropTargetActive
        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        z: 8
        sourceComponent: Item {
            objectName: "tabRowSplitDropOutline"

            Rectangle {
                x: -1
                y: -1
                width: parent.width + 2
                height: parent.height + 2
                radius: Theme.radiusRow + 1
                color: Theme.withA(Theme.workspaceAccent, 0.10)
                border.width: 1.5
                border.color: Theme.withA(Theme.workspaceAccent, 0.85)
            }

            Rectangle {
                readonly property real slotW: Math.max(20, (parent.width - 9) * 0.5)
                x: tabRow.splitDropInsertLeft ? 3 : (3 + slotW + 3)
                y: 3
                width: slotW
                height: Math.max(12, parent.height - 6)
                radius: Math.max(4, Theme.radiusRow - 2)
                color: Theme.withA(Theme.workspaceAccent, 0.22)
                border.width: 1
                border.color: Theme.withA(Theme.workspaceAccent, 0.55)

                Behavior on x {
                    enabled: tabRow.splitDropTargetActive && Motion.scale > 0.0 && !tabRow.pooled
                    NumberAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeOutCurve
                    }
                }
            }

            WonderIcon {
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                name: IconSet.split
                opticalSize: 16
                color: Theme.withA(Theme.workspaceAccent, 0.92)
                opacity: tabRow.splitDropTargetActive ? 1.0 : 0.0

                Behavior on opacity {
                    enabled: !Motion.reducedMotion && !tabRow.pooled
                    OpacityAnimator {
                        duration: Motion.iconFadeIn
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
            }
        }
    }

    // Per-row Ardia velvety hover wake pill (50ms OutCubic in / 200ms OutCubic out, RAV-32).
    // Each row owns its own trailing pill so sweeping the cursor down the sidebar leaves a soft
    // 4-6 row fading wake (100% -> 70% -> 40% -> 15% -> 0%), cleanly indented inside folders.
    Rectangle {
        id: hoverWakePill
        objectName: "tabRowHoverPill"
        readonly property bool activeHover: tabRow.rowHovered
            && !tabRow.isActive
            && !tabRow.suppressHoverHighlight
            && !tabRow.splitDropTargetActive
            && !tabRow.dropTargetActive
        readonly property int fadeInDuration: Motion.hoverInMs
        readonly property int fadeOutDuration: Motion.hoverOutMs

        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        radius: Theme.radiusRow
        color: Theme.fillRowHover
        opacity: 0.0
        visible: opacity > 0.001
        enabled: false

        function syncHoverWake() {
            hoverWakeOpacityAnim.stop()
            var targetOpacity = activeHover ? 1.0 : 0.0
            var dur = activeHover ? Motion.hoverInMs : Motion.hoverOutMs
            if (dur <= 0 || Motion.scale === 0.0) {
                opacity = targetOpacity
                return
            }
            hoverWakeOpacityAnim.to = targetOpacity
            hoverWakeOpacityAnim.duration = dur
            hoverWakeOpacityAnim.restart()
        }

        Component.onCompleted: opacity = activeHover ? 1.0 : 0.0
        onActiveHoverChanged: {
            if (!tabRow.pooled)
                syncHoverWake()
        }

        NumberAnimation {
            id: hoverWakeOpacityAnim
            target: hoverWakePill
            property: "opacity"
            easing.type: Easing.OutCubic
        }
    }

    // Pressed fill (RAV-53 item 2). The active fill is SidebarList's shared ActiveRowPill
    // (item 1), drawn under the rows; this shows the press in every motion mode, also under
    // Reduced and Off where nothing scales.
    Rectangle {
        id: pillSurface
        objectName: "tabRowPillSurface"
        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        radius: Theme.radiusRow
        color: tabRow.pressVisual ? Theme.fillPressed : "transparent"
        enabled: false
    }

    HoverHandler {
        id: rowHover
        enabled: !tabRow.pooled
    }

    MouseArea {
        id: rowMouse
        // Off while the row waits in the list's pool (RAV-53 step 0): a pooled row stays in the scene
        // and must not catch presses. A press it already held keeps its grab, so the handlers ignore
        // it too: letting go after a Space switch must not click whatever tab the row showed.
        enabled: !tabRow.pooled || dragging
        objectName: "tabRowMouse_" + tabRow.tabId
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
        preventStealing: true
        cursorShape: Qt.PointingHandCursor
        property real pressX: 0
        property real pressY: 0
        property bool dragging: false
        // RAV-53 item 2 (Q3): the press already opened the tab, so the release does nothing more.
        property bool openedOnPress: false
        property bool focusOnRelease: false

        onPressed: function(mouse) {
            if (tabRow.pooled && !dragging)
                return
            tabRow._pressCancelled = false
            tabRow.pressedForHoverCard()
            openedOnPress = false
            focusOnRelease = false
            if (mouse.button !== Qt.LeftButton)
                return
            pressX = mouse.x
            pressY = mouse.y
            dragging = false
            // A plain single press opens the tab now, as Arc does (Q3). Ctrl/Shift/Alt/Meta picks
            // keep acting on release. If the press then becomes a drag, the tab stays open: the
            // dragged tab is the one the press picked (the design is silent here; see RAV-53 §2
            // build notes). An active stack row opens its picker on release, as before.
            if (!tabRow.openOnPress || mouse.modifiers !== Qt.NoModifier)
                return
            if (tabRow.isStack) {
                if (!tabRow.isActive && tabRow.tabManager) {
                    openedOnPress = true
                    focusOnRelease = true
                    tabRow.activateStackRequested(tabRow.stackId, false)
                }
            } else {
                openedOnPress = true
                focusOnRelease = true
                tabRow.activateRequested(tabRow.tabId, false)
            }
        }

        onPositionChanged: function(mouse) {
            if (tabRow.pooled && !dragging)
                return
            if (!(mouse.buttons & Qt.LeftButton))
                return
            var dist = Math.hypot(mouse.x - pressX, mouse.y - pressY)
            if (!dragging && dist >= Qt.styleHints.startDragDistance) {
                dragging = true
                var gStart = tabRow.mapToGlobal(mouse.x, mouse.y)
                tabRow.dragStarted(
                    tabRow.tabId,
                    tabRow.isPinned,
                    tabRow.isStack,
                    tabRow.stackId,
                    tabRow.isStack ? tabRow.stackName : tabRow.title,
                    tabRow.faviconSource,
                    gStart.x,
                    gStart.y)
            } else if (dragging) {
                var gMove = tabRow.mapToGlobal(mouse.x, mouse.y)
                tabRow.dragMoved(gMove.x, gMove.y)
            }
        }

        onReleased: function(mouse) {
            if (tabRow._pressCancelled && !dragging) {
                tabRow._pressCancelled = false
                openedOnPress = false
                focusOnRelease = false
                return
            }
            if (tabRow.pooled && !dragging)
                return
            if (dragging) {
                dragging = false
                openedOnPress = false
                focusOnRelease = false
                var gEnd = tabRow.mapToGlobal(mouse.x, mouse.y)
                tabRow.dragEnded(gEnd.x, gEnd.y)
                return
            }
            if (mouse.button === Qt.MiddleButton) {
                if (tabRow.isStack)
                    tabRow.closeStackRequested(tabRow.stackId)
                else
                    tabRow.closeRequested(tabRow.tabId)
            } else if (mouse.button === Qt.RightButton) {
                tabRow.contextMenuRequested(tabRow.tabId, tabRow.isStack, tabRow.stackId, mouse.x, mouse.y, tabRow)
            } else if (mouse.button === Qt.LeftButton) {
                if (openedOnPress) {
                    openedOnPress = false
                    if (focusOnRelease) {
                        focusOnRelease = false
                        tabRow.focusPageRequested()
                    }
                    return
                }
                // Releasing outside the row cancels the click (the visual press springs back).
                if (mouse.x < 0 || mouse.y < 0 || mouse.x > width || mouse.y > height)
                    return
                // §3.5: Stacked Pinned row clicks follow §3.1 (inactive -> activate MRU; active -> open StackPopover)
                if (tabRow.isStack) {
                    if (tabRow.isActive) {
                        tabRow.openStackRequested(tabRow.stackId, tabRow.stackName, tabRow)
                    } else {
                        tabRow.activateStackRequested(tabRow.stackId, true)
                    }
                } else {
                    tabRow.activateRequested(tabRow.tabId, true)
                }
            }
        }

        onCanceled: {
            openedOnPress = false
            focusOnRelease = false
            if (dragging) {
                dragging = false
                tabRow.dragEnded(-1, -1)
            }
        }
    }

    // Standard single favicon (16x16 logical, 32x32 HiDPI sourceSize, dimmed when frozen/unloaded)
    Item {
        id: faviconSlot
        visible: !tabRow.isStack
        x: tabRow.faviconX
        width: Theme.favicon
        height: Theme.favicon
        anchors.verticalCenter: parent.verticalCenter
        opacity: tabRow.isDraft ? 0.55 : (!tabRow.isLoaded ? 0.55 : (tabRow.archiveSoon ? 0.60 : 1.0))

        Behavior on opacity {
            enabled: Motion.scale > 0.0 && !tabRow.pooled
            OpacityAnimator {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        Image {
            id: faviconImage
            anchors.fill: parent
            source: tabRow.faviconSource
            asynchronous: true
            cache: true
            smooth: true
            sourceSize: Qt.size(32, 32)
            fillMode: Image.PreserveAspectFit
            visible: status === Image.Ready
        }

        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusClose - 1
            color: Theme.fillMuted
            visible: faviconImage.status !== Image.Ready

            Text {
                anchors.centerIn: parent
                text: tabRow.isLoading
                    ? "\u2022"
                    : (tabRow.title.length > 0 ? tabRow.title.charAt(0).toUpperCase() : "R")
                color: tabRow.isLoaded ? Theme.textSecondary : Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall - 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }
        }


        // Quiet assistant-active dot on sidebar tab row ONLY when automation is enabled and active on this tab (RAV-11b).
        Rectangle {
            id: agentActiveDot
            objectName: "tabAgentDot_" + tabRow.tabId
            visible: RavelConfig.automationEnabled && tabRow.agentActive
            width: 6
            height: 6
            radius: 3
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.rightMargin: -2
            anchors.topMargin: -2
            color: visible ? Qt.tint(Theme.workspaceAccent, "#3838BDF8") : "transparent"
            opacity: tabRow.agentPaused ? 0.50 : 0.95
        }
    }

    // Stacked Pinned overlapping favicon cluster (up to 3 favicons overlapping by 6px with 1.5px glass border, §3.5)
    // Lazy-loaded so plain tabs never instantiate the cluster Repeater (RAV-108).
    Loader {
        id: stackFaviconClusterLoader
        active: tabRow.isStack
        x: tabRow.faviconX
        width: tabRow.stackClusterWidth
        height: Theme.favicon + 3
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Item {
            objectName: "stackedPinnedFavicons"

            Repeater {
                model: tabRow.isStack ? Math.min(3, Math.max(2, tabRow.stackFavicons ? tabRow.stackFavicons.length : 2)) : 0

                delegate: Rectangle {
                    id: clusterChip
                    required property int index
                    readonly property string src: (tabRow.stackFavicons && index < tabRow.stackFavicons.length)
                        ? String(tabRow.stackFavicons[index] || "")
                        : ""

                    x: index * 10
                    anchors.verticalCenter: parent.verticalCenter
                    width: Theme.favicon + 2
                    height: Theme.favicon + 2
                    radius: 5
                    color: tabRow.isActive ? Theme.tabActiveFill : Theme.glass
                    border.width: 1.5
                    border.color: tabRow.isActive ? Theme.tabActiveBorder : Theme.glass
                    z: index

                    Image {
                        id: cImg
                        anchors.fill: parent
                        anchors.margins: 1
                        source: clusterChip.src
                        asynchronous: true
                        cache: true
                        smooth: true
                        sourceSize: Qt.size(32, 32)
                        fillMode: Image.PreserveAspectFit
                        visible: status === Image.Ready
                    }

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: 1
                        radius: 3
                        color: Theme.fillMuted
                        visible: cImg.status !== Image.Ready

                        Text {
                            anchors.centerIn: parent
                            text: String(clusterChip.index + 1)
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }
                }
            }
        }
    }

    // Peek-child "/" prefix (13px / 400 in textTertiary, 8px after favicon, §2.6)
    Text {
        id: peekSlash
        visible: tabRow.isPeek
        x: tabRow.faviconX + tabRow.stackClusterWidth + 8
        anchors.verticalCenter: parent.verticalCenter
        text: tabRow.isPeek ? "/" : ""
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody
        font.weight: Theme.fontWeightRegular
        font.hintingPreference: Font.PreferNoHinting
    }

    // Single-line title with 24px right-edge alpha fade and zero ellipsis (§2.7)
    FadeText {
        id: titleFade
        x: tabRow.isPeek
            ? Math.round(peekSlash.x + peekSlash.implicitWidth + 5)
            : Math.round(tabRow.faviconX + tabRow.stackClusterWidth + Theme.iconTextGap)
        width: Math.max(0, tabRow.width - x - Theme.rowPadL - tabRow.pillRightInset)
        height: parent.height
        rightInset: tabRow.trailingInset
        text: tabRow.title.length > 0 ? tabRow.title : qsTr("New Tab")
        color: tabRow.isDraft
            ? Theme.inkA(0.60)
            : (tabRow.isActive
                ? (tabRow.isLoaded ? Theme.textActive : Theme.textSecondary)
                : (!tabRow.isLoaded
                    ? Theme.inkA(Theme.dark ? 0.50 : 0.48)
                    : (tabRow.archiveSoon
                        ? Theme.inkA(0.55)
                        : (tabRow.isPinned ? Theme.textPrimary : Theme.textRow))))
        fontPixelSize: Theme.fontBody
        fontWeight: Theme.fontWeightMedium
    }

    // Stacked Pinned count chip ("N", 11px / 600, ink α0.45, inset 8 from right, swaps to close on hover, §3.5)
    Text {
        id: stackCountChip
        objectName: "stackedPinnedCountChip"
        visible: tabRow.showStackChip
        anchors.right: parent.right
        anchors.rightMargin: tabRow.pillRightInset + 8
        anchors.verticalCenter: parent.verticalCenter
        text: tabRow.showStackChip ? String(tabRow.stackCount) : ""
        color: Theme.inkA(0.45)
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: Theme.fontWeightSemiBold
        font.hintingPreference: Font.PreferNoHinting
    }

    // "Left for you" marker (RAV-146): lazy-loaded, styled like tab hover pop-out tiles,
    // hidden when automation is off. HoverHandler never steals row clicks.
    Loader {
        id: leftForYouLoader
        active: tabRow.showLeftForYou
        width: Theme.closeBtnSize - 2
        height: Theme.closeBtnSize - 2
        anchors.right: parent.right
        anchors.rightMargin: tabRow.pillRightInset + Theme.closeBtnInset
            + (tabRow.showClose ? (Theme.closeBtnSize + 2) : 0)
            + (tabRow.showAudio ? (Theme.closeBtnSize + 2) : 0)
        anchors.verticalCenter: parent.verticalCenter

        Behavior on anchors.rightMargin {
            enabled: tabRow.showLeftForYou && Motion.scale > 0.0 && !tabRow.pooled
            NumberAnimation {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        sourceComponent: Rectangle {
            id: leftMarker
            objectName: "tabLeftForYouMarker_" + tabRow.tabId
            readonly property bool markerHovered: leftHover.hovered
            radius: Theme.menuChipRadius
            color: leftHover.hovered ? Theme.popoutTileFillHover : Theme.popoutTileFill
            border.width: Theme.borderWidth
            border.color: Theme.popoutTileStroke

            Accessible.role: Accessible.Indicator
            Accessible.name: tabRow.leftForYouLabel

            HoverHandler {
                id: leftHover
            }

            ToolTip.visible: leftHover.hovered
            ToolTip.delay: 450
            ToolTip.text: tabRow.leftForYouLabel

            WonderIcon {
                objectName: "tabLeftForYouIcon_" + tabRow.tabId
                anchors.centerIn: parent
                name: IconSet.leftForYou
                opticalSize: 12
                color: leftHover.hovered ? Theme.iconPrimary : Theme.iconSecondary
                animateColor: !tabRow.pooled
            }
        }
    }

    // Audio / mute indicator button (12px speaker glyph, §2.7).
    // Lazy-loaded so silent rows never allocate AnimatedSoundIcon's 3 WonderIcon Shapes (RAV-108).
    Loader {
        id: audioBtnLoader
        active: tabRow.showAudio
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        anchors.right: parent.right
        anchors.rightMargin: tabRow.pillRightInset + (tabRow.showClose ? (Theme.closeBtnInset + Theme.closeBtnSize + 2) : Theme.closeBtnInset)
        anchors.verticalCenter: parent.verticalCenter

        Behavior on anchors.rightMargin {
            enabled: tabRow.showAudio && Motion.scale > 0.0 && !tabRow.pooled
            NumberAnimation {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        sourceComponent: Rectangle {
            id: audioBtn
            objectName: "tabAudioButton"
            readonly property bool audioHovered: audioMouse.containsMouse
            radius: Theme.radiusClose
            color: audioMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

            AnimatedSoundIcon {
                anchors.centerIn: parent
                muted: tabRow.isMuted
                opticalSize: 16
                color: audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.58)
                mutedColor: audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.58)
                crossColor: audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.65)
                hovered: audioMouse.containsMouse
                pressed: audioMouse.pressed
            }

            MouseArea {
                id: audioMouse
                enabled: !tabRow.pooled
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (tabRow.pooled)
                        return
                    tabRow.toggleMuteRequested(tabRow.tabId)
                }
            }
        }
    }

    // Hover-only trailing action button: crisp 22x22 circular target with 14px stroked vector "–" (Unload) -> "×" (Close) (RAV-32)
    Rectangle {
        id: closeBtn
        objectName: "tabCloseButton"
        readonly property string actionKind: tabRow.unloadActionActive ? "unload" : "close"

        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        radius: width / 2
        anchors.right: parent.right
        anchors.rightMargin: tabRow.pillRightInset + Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        color: closeMouse.containsMouse ? Theme.inkA(0.14) : "transparent"
        opacity: (tabRow.showClose && !tabRow.showStackChip) ? 1.0 : 0.0
        visible: opacity > 0.001
        scale: closeMouse.pressed ? Motion.pressScaleIcon : 1.0

        Behavior on opacity {
            enabled: Motion.scale > 0.0 && !tabRow.pooled
            OpacityAnimator {
                duration: tabRow.showClose ? Motion.hoverInMs : Motion.hoverOutMs
                easing.type: Easing.OutCubic
            }
        }

        // Single lazy Loader for close icon + close/archive ToolTips (RAV-108).
        Loader {
            anchors.fill: parent
            active: tabRow.rowHovered || (tabRow.showClose && !tabRow.showStackChip) || closeBtn.visible
            sourceComponent: Item {
                AnimatedCloseIcon {
                    id: actionGlyph
                    objectName: "tabActionGlyph"
                    anchors.centerIn: parent
                    mode: tabRow.unloadActionActive ? "minus" : "close"
                    opticalSize: 16
                    color: closeMouse.containsMouse ? Theme.inkA(0.95) : Theme.inkA(0.72)
                    hovered: closeMouse.containsMouse
                    pressed: closeMouse.pressed
                }

                Item {
                    anchors.fill: parent
                    ToolTip.visible: closeMouse.containsMouse
                    ToolTip.delay: 450
                    ToolTip.text: tabRow.unloadActionActive
                        ? qsTr("Unload tab")
                        : (tabRow.isStack ? qsTr("Close stack") : qsTr("Close tab"))
                }

                Item {
                    x: -closeBtn.x
                    y: -closeBtn.y
                    width: tabRow.width
                    height: tabRow.height
                    ToolTip.visible: tabRow.rowHovered && !closeMouse.containsMouse
                        && tabRow.archiveMinutesRemaining > 0 && !tabRow.isPinned
                        && !tabRow.isActive && !RavelConfig.tabHoverCards
                    ToolTip.delay: 600
                    ToolTip.text: qsTr("Archives in %1 min \u00B7 Pin to keep").arg(tabRow.archiveMinutesRemaining)
                }
            }
        }

        MouseArea {
            id: closeMouse
            enabled: !tabRow.pooled
            objectName: "tabCloseMouse_" + tabRow.tabId
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: function(mouse) {
                if (tabRow.pooled)
                    return
                if (tabRow.isStack) {
                    tabRow.closeStackRequested(tabRow.stackId)
                } else if (tabRow.unloadActionActive && !(mouse.modifiers & Qt.ShiftModifier)) {
                    tabRow.unloadRequested(tabRow.tabId)
                } else {
                    tabRow.closeRequested(tabRow.tabId)
                }
            }
        }
    }
}
