import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Zen / Mac-Ardia Tab Group folder row (34px tall, §2.6, RAV-32).
Item {
    id: groupRow

    property string rowKey: ""
    property string groupId: ""
    property string title: ""
    property var sharing: null
    readonly property var shareInfo: sharing && isPinned && !pooled ? sharing.summary("folder:" + groupId) : null
    readonly property string detailKey: shareInfo && sharing && (shareInfo.shared || shareInfo.agentCreated
        || sharing.hasReply(shareInfo) || sharing.attention(shareInfo)) ? shareInfo.target : ""
    readonly property bool alert: !!(shareInfo && sharing && sharing.attention(shareInfo))
    readonly property bool glowing: alert || !!(shareInfo && shareInfo.working && !shareInfo.paused)
    Accessible.role: Accessible.Button
    Accessible.name: title
    Accessible.description: sharing && shareInfo ? sharing.description(shareInfo) : ""

    property int depth: 0
    property bool isPinned: false
    property bool isExpanded: true
    property string viewMode: "list"
    property color groupColor: "transparent"
    property int childCount: 0
    property bool renaming: false
    property bool dropTargetActive: false
    property real dragDisplacementY: 0.0
    // RAV-53: true while a drop settles for a row the drop slot already pushed to its new place:
    // the slot closes on it at once, in the same frame the list moves it, so it stays still.
    property bool dragDisplacementSnap: false
    property bool suppressHoverHighlight: false
    // #if RAVEL_BUILD_TESTS
    property bool forceHoverForTesting: false
    // #endif
    property bool isBeingDragged: false
    property color accentOverride: "transparent"
    // RAV-53 items 5 and 6 (see TabRow): list motion and delegate reuse.
    property real listFade: 1.0
    property real listShiftX: 0.0
    property real listShiftY: 0.0
    property bool pooled: false

    readonly property color effectiveAccent: (accentOverride !== undefined && accentOverride.a > 0.01)
        ? accentOverride
        : Theme.workspaceAccent

    signal toggleRequested(string groupId)
    signal viewModeToggleRequested(string groupId)
    signal renameCommitted(string groupId, string newName)
    signal renameCancelled(string groupId)
    signal contextMenuRequested(string groupId, real localX, real localY, Item anchorItem)
    signal focusedGroupChanged(string groupId)
    signal focusPageRequested()
    signal hoverStateChanged(bool hovered)
    // Came back from the reuse pool with (possibly) another folder's data.
    signal reusedFromPool()
    signal groupDragStarted(string groupId, bool isPinned, string title, color groupColor, int childCount, real globalX, real globalY)
    signal groupDragMoved(real globalX, real globalY)
    signal groupDragEnded(real globalX, real globalY)

    readonly property bool hasGroupColor: groupColor !== undefined
        && groupColor.a > 0.01
        && !Qt.colorEqual(groupColor, "#000000")
    readonly property color iconColor: hasGroupColor ? groupColor : Theme.iconPrimary
    readonly property int iconX: Math.round(Theme.rowPadL + depth * Theme.indentStep)
    readonly property int nameX: iconX + Theme.favicon + Theme.iconTextGap
    readonly property real pillX: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property real pillWidth: Math.max(0, width - pillX - (depth > 0 ? 6 : 0))
    readonly property bool rowHovered:
    // #if RAVEL_BUILD_TESTS
        forceHoverForTesting ||
    // #endif
        groupHover.hovered || viewToggle.hovered

    height: Theme.rowH
    activeFocusOnTab: !pooled
    visible: !pooled || groupHeaderMouse.dragging
    opacity: pooled ? 0.0 : ((isBeingDragged ? 0.35 : 1.0) * listFade)
    scale: (dropTargetActive && !isExpanded) ? 1.015 : 1.0

    Behavior on scale {
        enabled: Motion.scale > 0.0 && !groupRow.pooled
        // Not an Animator: the row may be shifted by the drag (see PressSpring).
        NumberAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    transform: [
        Translate {
            y: groupRow.dragDisplacementY
            Behavior on y {
                enabled: Motion.scale > 0.0 && !groupRow.pooled && !groupRow.dragDisplacementSnap
                NumberAnimation {
                    duration: Motion.gapSlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.outCubicCurve
                }
            }
        },
        Translate {
            x: groupRow.listShiftX
            y: groupRow.listShiftY
        }
    ]

    onRowHoveredChanged: {
        if (!groupRow.pooled)
            groupRow.hoverStateChanged(rowHovered)
    }
    Component.onDestruction: {
        if (groupHeaderMouse.dragging) {
            groupHeaderMouse.dragging = false
            groupHeaderMouse.dragEligible = false
            groupRow.groupDragEnded(-1, -1)
        }
        if (rowHovered && !groupRow.pooled)
            groupRow.hoverStateChanged(false)
    }

    // RAV-53 step 0: reused delegates (see TabRow). A rename in progress ends quietly when the row
    // is pooled; SidebarList starts it again if the row comes back for the folder being renamed.
    ListView.onPooled: {
        if (groupRow.pooled)
            return
        if (rowHovered)
            groupRow.hoverStateChanged(false)
        groupRow.pooled = true
        groupRow.renaming = false
        groupRow.resetTransientState()
    }
    ListView.onReused: {
        groupRow.resetTransientState()
        groupRow.pooled = false
        groupHoverWakePill.opacity = groupHoverWakePill.activeHover ? 1.0 : 0.0
        if (rowHovered)
            groupRow.hoverStateChanged(true)
        groupRow.reusedFromPool()
    }

    function resetTransientState() {
        groupHoverWakeAnim.stop()
        groupHoverWakePill.opacity = 0.0
        viewTogglePopAnim.stop()
        viewToggle.scale = 1.0
        // A drop-target lift caught mid-way snaps to its rest: the Behavior is off while pooled, so
        // this write stops its animation too.
        groupRow.scale = Qt.binding(function() { return (groupRow.dropTargetActive && !groupRow.isExpanded) ? 1.015 : 1.0 })
        // Focus belongs to the folder the row showed: a reused header must not ring another one.
        if (groupRow.activeFocus)
            groupRow.focus = false
        groupRow.keyboardFocus = false
        groupRow._pointerFocus = false
        groupRow.stopListMotion()
    }

    function stopListMotion() {
        groupRow.listFade = 1.0
        groupRow.listShiftX = 0.0
        groupRow.listShiftY = 0.0
    }

    function startRename() {
        renameInput.text = groupRow.title
        groupRow.renaming = true
        renameInput.forceActiveFocus()
        renameInput.selectAll()
    }

    function commitRename() {
        if (!groupRow.renaming)
            return
        var next = renameInput.text.trim()
        groupRow.renaming = false
        if (next.length > 0 && next !== groupRow.title)
            groupRow.renameCommitted(groupRow.groupId, next)
        else
            groupRow.renameCancelled(groupRow.groupId)
    }

    function cancelRename() {
        if (!groupRow.renaming)
            return
        groupRow.renaming = false
        groupRow.renameCancelled(groupRow.groupId)
    }

    // Keyboard-only focus ring: Tab/keyboard focus shows the ring while pointer clicks clear it
    // and return focus to the page rather than focusing the header.
    property bool _pointerFocus: false
    property bool keyboardFocus: false

    onActiveFocusChanged: {
        groupRow.keyboardFocus = activeFocus && !groupRow._pointerFocus
        groupRow._pointerFocus = false
        if (activeFocus)
            groupRow.focusedGroupChanged(groupRow.groupId)
    }

    Keys.onPressed: function(event) {
        if (!renaming && event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) {
            contextMenuRequested(groupId, iconX, height, groupRow)
            event.accepted = true
        }
        if (!renaming && event.key === Qt.Key_Right && detailKey) {
            sharing.show(groupRow, true)
            event.accepted = true
        }
        if (event.key === Qt.Key_F2 && !groupRow.renaming) {
            startRename()
            event.accepted = true
        }
    }

    // Per-row Ardia velvety hover wake pill for folder headers (50ms OutCubic in / 200ms OutCubic out, RAV-32).
    // RAV-53: only a collapsed folder's header takes the hover fill. An open folder's header is the
    // folder's title, not a row: moving down through its tabs, the fill goes tab to tab and never
    // jumps up to the header (as in Arc). Opening or closing under the pointer fades the fill on the
    // same hover tokens, so it doesn't pop.
    Rectangle {
        id: groupHoverWakePill
        objectName: "groupRowHoverPill"
        readonly property bool activeHover: groupRow.rowHovered
            && !groupRow.isExpanded
            && !groupRow.suppressHoverHighlight
            && !groupRow.dropTargetActive

        x: groupRow.pillX
        y: 0
        width: groupRow.pillWidth
        height: parent.height
        radius: Theme.radiusRow
        color: Theme.fillRowHover
        opacity: 0.0
        visible: opacity > 0.001
        enabled: false

        function syncHoverWake() {
            groupHoverWakeAnim.stop()
            var targetOpacity = activeHover ? 1.0 : 0.0
            var dur = activeHover ? Motion.hoverInMs : Motion.hoverOutMs
            if (dur <= 0 || Motion.scale === 0.0) {
                opacity = targetOpacity
                return
            }
            groupHoverWakeAnim.to = targetOpacity
            groupHoverWakeAnim.duration = dur
            groupHoverWakeAnim.restart()
        }

        Component.onCompleted: opacity = activeHover ? 1.0 : 0.0
        onActiveHoverChanged: {
            if (!groupRow.pooled)
                syncHoverWake()
        }

        NumberAnimation {
            id: groupHoverWakeAnim
            target: groupHoverWakePill
            property: "opacity"
            easing.type: Easing.OutCubic
        }
    }

    // Keyboard-only focus ring (§2.12): Tab onto a folder header shows where focus is; a click or hover never does.
    Rectangle {
        objectName: "groupRowFocusRing"
        x: groupRow.pillX + 1
        y: 1
        width: Math.max(0, groupRow.pillWidth - 2)
        height: parent.height - 2
        radius: Theme.radiusRow - 1
        color: "transparent"
        border.width: 2
        border.color: Theme.focusRing
        visible: groupRow.activeFocus && groupRow.keyboardFocus && !groupRow.renaming
    }

    // Collapsed folder drop highlight (expanded folders use SidebarList's unified whole-folder drop halo, RAV-32)
    Rectangle {
        objectName: "collapsedFolderDropRing"
        visible: groupRow.dropTargetActive && !groupRow.isExpanded
        x: groupRow.pillX - 1
        y: -1
        width: groupRow.pillWidth + 2
        height: parent.height + 2
        radius: Theme.radiusRow + 1
        color: Theme.withA(groupRow.effectiveAccent, Theme.dark ? 0.14 : 0.11)
        border.width: 1.5
        border.color: Theme.withA(groupRow.shareInfo && groupRow.shareInfo.shared ? Theme.sharingViolet : groupRow.effectiveAccent, 0.85)
    }

    HoverHandler {
        id: groupHover
        enabled: !groupRow.pooled
    }

    MouseArea {
        id: groupHeaderMouse
        objectName: "tabGroupMouse_" + groupRow.groupId
        anchors.fill: parent
        enabled: (!groupRow.renaming) && (!groupRow.pooled || dragging)
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        preventStealing: true
        cursorShape: Qt.PointingHandCursor
        property real pressX: 0
        property real pressY: 0
        property bool dragging: false
        property bool dragEligible: false

        function _isOverChevron(mx, my) {
            return chevronBox.visible
                && mx >= chevronBox.x - 4 && mx <= chevronBox.x + chevronBox.width + 4
                && my >= chevronBox.y - 6 && my <= chevronBox.y + chevronBox.height + 6
        }

        onPressed: function(mouse) {
            if (groupRow.pooled && !dragging)
                return
            groupRow._pointerFocus = false
            groupRow.keyboardFocus = false
            dragging = false
            dragEligible = (mouse.button === Qt.LeftButton) && !_isOverChevron(mouse.x, mouse.y)
            pressX = mouse.x
            pressY = mouse.y
        }

        onPositionChanged: function(mouse) {
            if (groupRow.pooled && !dragging)
                return
            if (!dragEligible || !(mouse.buttons & Qt.LeftButton))
                return
            var dist = Math.hypot(mouse.x - pressX, mouse.y - pressY)
            if (!dragging && dist >= Qt.styleHints.startDragDistance) {
                dragging = true
                var gStart = groupRow.mapToGlobal(mouse.x, mouse.y)
                groupRow.groupDragStarted(
                    groupRow.groupId,
                    groupRow.isPinned,
                    groupRow.title,
                    groupRow.groupColor,
                    groupRow.childCount,
                    gStart.x,
                    gStart.y)
            } else if (dragging) {
                var gMove = groupRow.mapToGlobal(mouse.x, mouse.y)
                groupRow.groupDragMoved(gMove.x, gMove.y)
            }
        }

        onReleased: function(mouse) {
            if (groupRow.pooled && !dragging)
                return
            if (dragging) {
                dragging = false
                dragEligible = false
                var gEnd = groupRow.mapToGlobal(mouse.x, mouse.y)
                groupRow.groupDragEnded(gEnd.x, gEnd.y)
                return
            }
            dragEligible = false
            groupRow.focusedGroupChanged(groupRow.groupId)
            if (mouse.button === Qt.RightButton) {
                groupRow.contextMenuRequested(groupRow.groupId, mouse.x, mouse.y, groupRow)
            } else if (mouse.button === Qt.LeftButton) {
                if (groupRow.detailKey && Math.abs(pressX - groupRow.iconX - Theme.favicon / 2) < Theme.favicon
                        && Math.abs(mouse.x - pressX) < Qt.styleHints.startDragDistance) {
                    groupRow.sharing.show(groupRow, false)
                    return
                }
                groupRow.toggleRequested(groupRow.groupId)
                groupRow.focusPageRequested()
            }
        }

        onCanceled: {
            if (dragging) {
                dragging = false
                dragEligible = false
                groupRow.groupDragEnded(-1, -1)
            }
        }
    }

    Loader {
        active: groupRow.glowing && !groupRow.pooled && groupRow.visible
        x: groupRow.iconX - Theme.hoverCardPad / 2
        anchors.verticalCenter: parent.verticalCenter
        sourceComponent: Rectangle {
            width: Theme.favicon + Theme.hoverCardPad
            height: width
            radius: width / 2
            color: groupRow.alert ? Theme.agentAttention : Theme.sharingViolet
            opacity: 0.16
            SequentialAnimation on opacity {
                running: !Motion.reducedMotion && Motion.scale > 0 && groupRow.visible && !groupRow.pooled
                loops: Animation.Infinite
                NumberAnimation { from: 0.10; to: 0.26; duration: Motion.sharingBreath; easing.type: Easing.InOutSine }
                NumberAnimation { from: 0.26; to: 0.10; duration: Motion.sharingBreath; easing.type: Easing.InOutSine }
            }
        }
    }

    // 18x18 monochrome Lucide folder with hinged lid animation, centered on the 16px favicon column (RAV-34 §6.1)
    AnimatedFolderIcon {
        id: folderIcon
        objectName: "groupFolderIcon_" + groupRow.groupId
        x: groupRow.iconX - 1
        anchors.verticalCenter: parent.verticalCenter
        opticalSize: 18
        open: groupRow.isExpanded
        color: groupRow.shareInfo && groupRow.shareInfo.shared
            ? Qt.tint(groupRow.iconColor, Theme.withA(Theme.sharingViolet, groupRow.shareInfo.paused ? 0.5 : 0.86))
            : groupRow.iconColor
    }

    Rectangle {
        objectName: "sharingFolderDot_" + groupRow.groupId
        visible: groupRow.glowing
        x: groupRow.iconX + Theme.favicon - width / 2
        y: folderIcon.y - height / 2
        width: Theme.sharingDot
        height: width
        radius: width / 2
        color: groupRow.alert ? Theme.agentAttention : Theme.sharingViolet
    }

    // Group title (13px / 600, FadeText, §2.6; reserves fixed 27px right lane for view toggle, RAV-43 §3.4)
    FadeText {
        id: nameLabel
        visible: !groupRow.renaming
        x: groupRow.nameX
        width: Math.max(0, groupRow.width - x - 26 - 27)
        height: parent.height
        text: groupRow.title
        color: Theme.textPrimary
        fontPixelSize: Theme.fontBody
        fontWeight: Theme.fontWeightSemiBold
    }

    // Rotating chevron (› -> ⌄, 0° -> 90° over Motion.base, 8px after name, §2.6)
    Item {
        id: chevronBox
        visible: !groupRow.renaming
        x: Math.round(Math.min(nameLabel.x + nameLabel.contentImplicitWidth + 8, groupRow.width - 18 - 27))
        width: 10
        height: 10
        anchors.verticalCenter: parent.verticalCenter
        rotation: groupRow.isExpanded ? 90 : 0

        Behavior on rotation {
            enabled: Motion.scale > 0.0 && !groupRow.pooled
            RotationAnimator {
                duration: Motion.base
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInOutCurve
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "chevron-right"
            opticalSize: 16
            color: Theme.iconSecondary
        }
    }

    // Hover-revealed List <-> Tile Grid layout toggle button (RAV-43 §4.1)
    IconButton {
        id: viewToggle
        objectName: "groupViewToggle_" + groupRow.groupId
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        anchors.right: parent.right
        anchors.rightMargin: (groupRow.depth > 0 ? 6 : 0) + Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        z: 2
        enabled: !groupRow.pooled
        activeFocusOnTab: !groupRow.pooled
        Accessible.role: Accessible.Button
        Accessible.name: tooltipText
        iconName: groupRow.viewMode === "grid" ? "list" : "layout-grid"
        iconOpticalSize: 16
        tooltipText: groupRow.viewMode === "grid" ? qsTr("Switch to List View") : qsTr("Switch to Tile Grid")
        ToolTip.visible: hovered && tooltipText.length > 0
        ToolTip.delay: 450
        ToolTip.text: tooltipText
        visible: opacity > 0.001
        opacity: (groupRow.rowHovered || activeFocus) && !groupRow.renaming && !groupRow.suppressHoverHighlight ? 1.0 : 0.0

        Behavior on opacity {
            enabled: Motion.scale > 0.0 && !groupRow.pooled
            OpacityAnimator {
                duration: viewToggle.opacity < 0.5 ? Motion.hoverInMs : Motion.hoverOutMs
                easing.type: Easing.OutCubic
            }
        }

        ScaleAnimator {
            id: viewTogglePopAnim
            target: viewToggle
            from: 0.85
            to: 1.0
            duration: Motion.iconPop
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }

        Connections {
            target: groupRow
            function onViewModeChanged() {
                if (Motion.scale > 0.0 && viewToggle.visible && !groupRow.pooled)
                    viewTogglePopAnim.restart()
            }
        }

        onClicked: groupRow.viewModeToggleRequested(groupRow.groupId)
    }

    // Inline group rename editor (F2 or context menu "Rename")
    Rectangle {
        visible: groupRow.renaming
        x: groupRow.nameX - 4
        width: Math.max(40, groupRow.width - x - Theme.rowPadL)
        height: 24
        anchors.verticalCenter: parent.verticalCenter
        radius: Theme.radiusClose
        color: Theme.fillStrong
        border.width: Theme.borderWidth
        border.color: Theme.focusRing

        TextInput {
            id: renameInput
            objectName: "groupRenameInput"
            anchors.fill: parent
            anchors.leftMargin: 5
            anchors.rightMargin: 5
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.textPrimary
            selectionColor: visible ? Theme.withA(Theme.workspaceAccent, 0.35) : "transparent"
            selectedTextColor: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
            clip: true

            onAccepted: groupRow.commitRename()
            Keys.onEscapePressed: groupRow.cancelRename()
            onActiveFocusChanged: {
                if (!activeFocus && groupRow.renaming)
                    groupRow.commitRename()
            }
        }
    }
}
