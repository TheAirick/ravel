import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "TileReflow.js" as TileReflow

// Centered Workspace / Space switcher strip (§4.3).
// Renders icon Spaces (14px glyph in 24x24 button) and dot Spaces (6px dot morphing to 16x6 active pill
// in workspaceAccent over Motion.quick), with horizontal overflow scrolling and drag-to-reorder.
Item {
    id: switcher

    property var tabManager: null
    property string dropTargetWorkspaceId: ""
    property string dropState: "" // "" | "accept" | "confirm" | "blocked"
    property string dropBlockedReason: ""
    property bool dragActive: false
    property bool suppressTooltips: false
    // RAV-62 §4.3: Spaces where media plays (their dots wear the Space's colour), the one dot a
    // media card points at (8 px, full colour, soft glow) and the dot the front card funnels to.
    property var mediaPlayingWorkspaceIds: []
    property string mediaLitWorkspaceId: ""
    property string funnelWorkspaceId: ""

    // RAV-87: Space dot drag-to-reorder state (reuses TileReflow.js, DropSlot, and Motion gap/lift/release tokens).
    property bool reordering: false
    property bool landing: false
    property string dragWorkspaceId: ""
    property string landingWorkspaceId: ""
    property int dropSlotIndex: -1
    property string dragName: ""
    property string dragIcon: ""
    property color dragAccent: Theme.workspaceAccent
    property bool dragHasIcon: false
    property bool dragIsActive: false
    property real dragWidth: 14
    property real dragPointerX: 0
    property real dragGrabOffsetX: 0
    property real liftK: 1.0
    property int _modelRev: 0
    property int _widthRev: 0
    property int _pressHeldCount: 0
    readonly property bool pressHeld: _pressHeldCount > 0
    readonly property int dotGap: 4
    property bool _settling: false
    property bool _glideActive: false

    readonly property int count: workspacesModel.count
    readonly property int dragSourceIndex: {
        void switcher._modelRev
        if (!switcher.reordering || switcher.dragWorkspaceId.length === 0)
            return -1
        for (var i = 0; i < workspacesModel.count; ++i) {
            var mi = workspacesModel.index(i, 0)
            if (String(workspacesModel.data(mi, WorkspacesModel.WorkspaceIdRole) || "") === switcher.dragWorkspaceId)
                return i
        }
        return -1
    }

    // The funnel's dot, live: bound to the dot's own geometry and the strip's scroll, so the tip
    // follows the dot while the pager or the active pill moves. In this item's coordinates.
    readonly property Item funnelDotItem: {
        void switcher._modelRev
        void spaceRepeater.count
        return dotItemFor(funnelWorkspaceId)
    }
    readonly property real funnelDotX: {
        if (switcher.reordering && switcher.funnelWorkspaceId.length > 0 && switcher.dragWorkspaceId === switcher.funnelWorkspaceId)
            return dragDotProxy.x + dragDotProxy.width * 0.5
        return funnelDotItem
            ? rowLayout.x + funnelDotItem.x + funnelDotItem.width * 0.5 - scrollHost.contentX
            : NaN
    }
    readonly property real funnelDotY: funnelDotItem
        ? rowLayout.y + funnelDotItem.y + funnelDotItem.height * 0.5 - scrollHost.contentY
        : NaN
    // Half the dot's resting height: the funnel stops Theme.mediaFunnelRestGap above its top edge.
    readonly property real funnelDotHalf: 3
    readonly property bool funnelDotOnScreen: funnelDotItem !== null && funnelDotItem.visible
        && funnelDotX >= 0 && funnelDotX <= width

    function dotCenterX(workspaceId) {
        if (switcher.reordering && workspaceId.length > 0 && switcher.dragWorkspaceId === workspaceId)
            return dragDotProxy.x + dragDotProxy.width * 0.5
        var item = dotItemFor(workspaceId)
        if (!item)
            return NaN
        var cx = rowLayout.x + item.x + item.width * 0.5 - scrollHost.contentX
        return (cx < 0 || cx > width) ? NaN : cx
    }
    readonly property bool dragTargeting: dropTargetWorkspaceId.length > 0

    signal editWorkspaceRequested(string workspaceId, string name, string icon, color accent, Item anchorItem)

    function _restWidthAt(i) {
        if (i < 0 || i >= workspacesModel.count)
            return 14
        var mi = workspacesModel.index(i, 0)
        var iconStr = String(workspacesModel.data(mi, WorkspacesModel.IconRole) || "")
        if (iconStr.length > 0)
            return 24
        return Boolean(workspacesModel.data(mi, WorkspacesModel.IsActiveRole)) ? 22 : 14
    }

    function _liveWidthAt(i) {
        var it = spaceRepeater.itemAt(i)
        if (it && it.width > 0)
            return it.width
        return _restWidthAt(i)
    }

    readonly property var _slotLayout: {
        void switcher._modelRev
        void switcher._widthRev
        var n = spaceRepeater.count
        var xs = []
        if (n <= 0)
            return { total: 0, xs: xs }
        var src = switcher.dragSourceIndex
        var slot = switcher.dropSlotIndex
        var xPos = 0
        for (var c = 0; c < n; ++c) {
            xs.push(xPos)
            var w = 14
            if (slot >= 0) {
                var shown = TileReflow.shownAt(c, n, src, slot)
                if (shown.kind === "slot")
                    w = switcher.dragWidth
                else if (shown.kind === "tile")
                    w = switcher._liveWidthAt(shown.index)
            } else {
                w = switcher._liveWidthAt(c)
            }
            xPos += w + (c + 1 < n ? switcher.dotGap : 0)
        }
        return { total: xPos, xs: xs }
    }

    function slotXForCell(targetCell) {
        var xs = switcher._slotLayout.xs
        if (targetCell >= 0 && targetCell < xs.length)
            return xs[targetCell]
        return 0
    }

    function _slotIndexForRowX(rowX) {
        var n = workspacesModel.count
        var src = switcher.dragSourceIndex
        if (n <= 1 || src < 0)
            return Math.max(0, src)
        var restWidths = []
        for (var i = 0; i < n; ++i) {
            if (i !== src)
                restWidths.push(_liveWidthAt(i))
        }
        var m = restWidths.length
        var prefix = 0
        var bestSlot = 0
        var bestDist = 1e18
        for (var k = 0; k <= m; ++k) {
            var center = prefix + switcher.dragWidth * 0.5
            var dist = Math.abs(rowX - center)
            if (dist < bestDist) {
                bestDist = dist
                bestSlot = k
            }
            if (k < m)
                prefix += restWidths[k] + switcher.dotGap
        }
        return bestSlot
    }

    function _beginSettle() {
        switcher._settling = true
        settleTimer.restart()
    }

    function _finishLanding() {
        landAnim.stop()
        liftAnim.stop()
        switcher.landing = false
        switcher.landingWorkspaceId = ""
        switcher.dragWorkspaceId = ""
        switcher.liftK = 1.0
    }

    function _beginReorder(wsId, idx, name, icon, accent, hasIcon, isActive, itemW, grabOffsetX, switcherX) {
        if (!switcher.tabManager || workspacesModel.count < 2)
            return
        if (switcher.landing)
            _finishLanding()
        glideOffTimer.stop()
        switcher._glideActive = true
        switcher.dragWorkspaceId = wsId
        switcher.dragName = name
        switcher.dragIcon = icon
        switcher.dragAccent = accent
        switcher.dragHasIcon = hasIcon
        switcher.dragIsActive = isActive
        switcher.dragWidth = itemW > 0 ? itemW : (hasIcon ? 24 : (isActive ? 22 : 14))
        switcher.dragGrabOffsetX = grabOffsetX
        switcher.dragPointerX = switcherX
        switcher.dropSlotIndex = idx
        switcher.reordering = true
        if (Motion.reducedMotion || Motion.scale === 0.0) {
            liftAnim.stop()
            switcher.liftK = 1.0
        } else {
            switcher.liftK = 0.0
            liftAnim.restart()
        }
    }

    function _updateReorder(switcherX) {
        if (!switcher.reordering)
            return
        switcher.dragPointerX = switcherX
        var maxScroll = Math.max(0, scrollHost.contentWidth - scrollHost.width)
        if (maxScroll > 0) {
            if (switcherX < 20 && scrollHost.contentX > 0)
                scrollHost.contentX = Math.max(0, scrollHost.contentX - 6)
            else if (switcherX > switcher.width - 20 && scrollHost.contentX < maxScroll)
                scrollHost.contentX = Math.min(maxScroll, scrollHost.contentX + 6)
        }
        var rowCenterX = switcherX - dragGrabOffsetX - rowLayout.x + scrollHost.contentX
        var nextSlot = _slotIndexForRowX(rowCenterX)
        if (nextSlot !== switcher.dropSlotIndex)
            switcher.dropSlotIndex = nextSlot
    }

    function _startProxyLanding(targetX, wsId) {
        if (Motion.reducedMotion || Motion.scale === 0.0) {
            switcher.reordering = false
            switcher.dropSlotIndex = -1
            switcher.landing = false
            switcher.landingWorkspaceId = ""
            switcher.dragWorkspaceId = ""
            return
        }
        var startX = dragDotProxy.x
        var startScale = dragDotProxy.scale
        switcher.landingWorkspaceId = wsId
        switcher.landing = true
        switcher.reordering = false
        switcher.dropSlotIndex = -1
        dragDotProxy.x = startX
        dragDotProxy.scale = startScale
        landXAnim.from = startX
        landXAnim.to = targetX
        landScaleAnim.from = startScale
        landScaleAnim.to = 1.0
        landAnim.restart()
    }

    function _finishReorder(switcherX) {
        if (!switcher.reordering)
            return
        _updateReorder(switcherX)
        var movedId = switcher.dragWorkspaceId
        var srcIdx = switcher.dragSourceIndex
        var finalSlot = switcher.dropSlotIndex >= 0 ? switcher.dropSlotIndex : srcIdx
        var targetX = rowLayout.x + slotXForCell(finalSlot) + switcher.dragWidth * 0.5 - scrollHost.contentX - dragDotProxy.width * 0.5

        if (switcher.tabManager && movedId.length > 0 && srcIdx >= 0 && finalSlot >= 0 && finalSlot !== srcIdx) {
            _beginSettle()
            switcher.tabManager.moveWorkspace(movedId, finalSlot)
        }
        switcher._glideActive = false
        _startProxyLanding(targetX, movedId)
    }

    function cancelReorder() {
        if (!switcher.reordering)
            return
        var movedId = switcher.dragWorkspaceId
        var srcIdx = switcher.dragSourceIndex
        var restX = 0
        for (var i = 0; i < srcIdx; ++i)
            restX += _liveWidthAt(i) + switcher.dotGap
        var targetX = rowLayout.x + restX + switcher.dragWidth * 0.5 - scrollHost.contentX - dragDotProxy.width * 0.5
        glideOffTimer.restart()
        _startProxyLanding(targetX, movedId)
    }

    function hitTestDot(globalX, globalY) {
        var empty = { workspaceId: "", index: -1, isActive: false, name: "", accent: Theme.workspaceAccent, isSandboxed: false, isAutomation: false }
        if (!switcher.tabManager || switcher.tabManager.nonAutomationWorkspaceCount() < 2)
            return empty
        var slop = Theme.spaceDotDropSlop
        var best = null
        var bestDistSq = 1e18
        for (var i = 0; i < spaceRepeater.count; ++i) {
            var item = spaceRepeater.itemAt(i)
            if (!item || !item.visible)
                continue
            var p = item.mapFromGlobal(globalX, globalY)
            var effW = Math.max(24, item.width + 2 * slop)
            var effH = Math.max(32, item.height + 2 * slop)
            var cx = item.width * 0.5
            var cy = item.height * 0.5
            var dx = p.x - cx
            var dy = p.y - cy
            if (Math.abs(dx) <= effW * 0.5 && Math.abs(dy) <= effH * 0.5) {
                var distSq = dx * dx + dy * dy
                if (distSq < bestDistSq) {
                    bestDistSq = distSq
                    best = item
                }
            }
        }
        if (!best || best.isActive)
            return empty
        return {
            workspaceId: best.workspaceId,
            index: best.index,
            isActive: best.isActive,
            name: best.name,
            accent: best.accent,
            isSandboxed: best.isSandboxed,
            isAutomation: best.isAutomation
        }
    }

    function dotItemFor(workspaceId) {
        if (!workspaceId || workspaceId.length === 0)
            return null
        for (var i = 0; i < spaceRepeater.count; ++i) {
            var item = spaceRepeater.itemAt(i)
            if (item && item.workspaceId === workspaceId)
                return item
        }
        return null
    }

    function dotInfoFor(workspaceId) {
        var item = dotItemFor(workspaceId)
        if (!item)
            return null
        return {
            workspaceId: item.workspaceId,
            name: item.name,
            accent: item.accent,
            isSandboxed: item.isSandboxed,
            isAutomation: item.isAutomation,
            item: item
        }
    }

    function pulseAbsorb(workspaceId) {
        var item = dotItemFor(workspaceId)
        if (item && typeof item.triggerAbsorbPulse === "function")
            item.triggerAbsorbPulse()
    }

    implicitHeight: 24

    WorkspacesModel {
        id: workspacesModel
        objectName: "workspacesModel"
        tabManager: switcher.tabManager
        onModelReset: {
            switcher._modelRev++
            if (switcher.reordering)
                switcher.cancelReorder()
        }
        onRowsAboutToBeMoved: {
            if (!switcher._settling && !switcher.reordering && !Motion.reducedMotion) {
                switcher._glideActive = true
                glideOffTimer.restart()
            }
        }
        onRowsMoved: switcher._modelRev++
    }

    Timer {
        id: settleTimer
        interval: 100
        onTriggered: switcher._settling = false
    }

    Timer {
        id: glideOffTimer
        interval: Math.max(1, Motion.gapSlide + 60)
        onTriggered: {
            if (!switcher.reordering)
                switcher._glideActive = false
        }
    }

    NumberAnimation {
        id: liftAnim
        target: switcher
        property: "liftK"
        from: 0.0
        to: 1.0
        duration: Motion.dragLift
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
    }

    ParallelAnimation {
        id: landAnim
        NumberAnimation {
            id: landXAnim
            target: dragDotProxy
            property: "x"
            duration: Motion.springRelease
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springReleaseCurve
        }
        NumberAnimation {
            id: landScaleAnim
            target: dragDotProxy
            property: "scale"
            duration: Motion.springRelease
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springReleaseCurve
        }
        onStopped: {
            if (switcher.landing)
                switcher._finishLanding()
        }
    }

    Flickable {
        id: scrollHost
        anchors.fill: parent
        contentWidth: Math.max(width, rowLayout.implicitWidth)
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Item {
            id: rowLayout
            height: parent.height
            implicitWidth: switcher._slotLayout.total
            width: implicitWidth
            x: Math.max(0, Math.round((scrollHost.width - width) * 0.5))

            DropSlot {
                id: spaceDropSlot
                objectName: "spaceDropSlot"
                z: -1
                shown: switcher.reordering && switcher.dropSlotIndex >= 0
                accent: switcher.dragAccent
                width: switcher.dragHasIcon ? 24 : (switcher.dragIsActive ? 20 : 12)
                height: switcher.dragHasIcon ? 24 : 12
                radius: 6
                slotX: switcher.dropSlotIndex >= 0
                    ? Math.round(switcher.slotXForCell(switcher.dropSlotIndex) + (switcher.dragWidth - width) * 0.5)
                    : 0
                slotY: Math.round((rowLayout.height - height) * 0.5)
            }

            Repeater {
                id: spaceRepeater
                model: workspacesModel

                delegate: Item {
                    id: spaceBtn
                    objectName: "spaceItem_" + index

                    required property int index
                    required property string workspaceId
                    required property string name
                    required property string icon
                    required property color accent
                    required property bool isActive
                    required property int tabCount
                    required property bool agentBusy
                    required property bool needsAttention
                    required property bool isSandboxed
                    required property bool isAutomation

                    readonly property bool hasIcon: icon.length > 0
                    readonly property bool isBeingDragged: switcher.reordering && switcher.dragWorkspaceId === workspaceId
                    readonly property bool isLandingHidden: switcher.landing && switcher.landingWorkspaceId === workspaceId
                    readonly property int visualCell: TileReflow.cellOf(index, switcher.dragSourceIndex, switcher.dropSlotIndex)
                    readonly property bool isDropTarget: !isActive
                        && switcher.dropTargetWorkspaceId.length > 0
                        && switcher.dropTargetWorkspaceId === workspaceId
                    readonly property string localDropState: isDropTarget ? switcher.dropState : ""
                    readonly property bool showAgentIndicator: RavelConfig.automationEnabled && !isActive && (agentBusy || needsAttention)
                    readonly property bool showAttention: RavelConfig.automationEnabled && !isActive && needsAttention
                    readonly property bool showBusyOnly: RavelConfig.automationEnabled && !isActive && agentBusy && !needsAttention
                    readonly property color agentColor: showAttention ? Theme.agentAttention : Theme.agentTint(accent)
                    // RAV-62 §4.3: never on the current Space (its pill has the colour), a Sandboxed Space
                    // (that would tell anyone watching that something plays there) or the Automation Space.
                    readonly property bool mediaEligible: !isActive && !isSandboxed && !isAutomation
                    readonly property bool mediaPlaying: mediaEligible
                        && switcher.mediaPlayingWorkspaceIds !== undefined && switcher.mediaPlayingWorkspaceIds !== null
                        && Array.prototype.indexOf.call(switcher.mediaPlayingWorkspaceIds, workspaceId) >= 0
                    readonly property bool mediaLit: mediaEligible && switcher.mediaLitWorkspaceId.length > 0
                        && switcher.mediaLitWorkspaceId === workspaceId
                    readonly property bool mediaColoured: mediaPlaying || mediaLit
                    property bool mediaFadeArmed: false
                    onMediaColouredChanged: {
                        mediaFadeArmed = true
                        mediaFadeDisarm.restart()
                    }
                    Timer {
                        id: mediaFadeDisarm
                        interval: Math.max(1, Motion.mediaDotTint + 40)
                        onTriggered: spaceBtn.mediaFadeArmed = false
                    }
                    readonly property string tooltipText: {
                        var base = spaceBtn.name
                        if (base.length === 0)
                            return ""
                        if (RavelConfig.automationEnabled && spaceBtn.needsAttention)
                            return qsTr("%1 \u00B7 Needs you \u00B7 Right-click to edit").arg(base)
                        if (RavelConfig.automationEnabled && spaceBtn.agentBusy)
                            return qsTr("%1 \u00B7 Working \u00B7 Right-click to edit").arg(base)
                        return qsTr("%1 \u00B7 Right-click to edit").arg(base)
                    }

                    ToolTip.visible: spaceBtn.visible
                        && spaceMouse.containsMouse
                        && !switcher.dragActive
                        && !switcher.reordering
                        && !switcher.suppressTooltips
                        && spaceBtn.tooltipText.length > 0
                    ToolTip.delay: 300
                    ToolTip.text: spaceBtn.tooltipText

                    function triggerAbsorbPulse() {
                        if (Motion.scale === 0.0)
                            return
                        absorbPulseAnim.restart()
                    }

                    Accessible.role: Accessible.Button
                    Accessible.name: spaceBtn.name
                        + (spaceBtn.agentBusy ? qsTr(", assistant working") : "")
                        + (spaceBtn.needsAttention ? qsTr(", needs you") : "")

                    opacity: (spaceBtn.isBeingDragged || spaceBtn.isLandingHidden) ? 0.0 : 1.0
                    width: hasIcon ? 24 : (isActive ? 22 : 14)
                    height: 24
                    x: switcher.slotXForCell(spaceBtn.visualCell)
                    anchors.verticalCenter: parent.verticalCenter
                    onWidthChanged: switcher._widthRev++

                    PressSpring {
                        id: spacePressSpring
                        target: spaceBtn
                        pressed: spaceMouse.pressVisual
                        pressedScale: Motion.pressScaleIcon
                    }

                    Behavior on x {
                        enabled: Motion.scale > 0.0 && !switcher._settling && (switcher.reordering || switcher._glideActive)
                        NumberAnimation {
                            duration: Motion.gapSlide
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.outCubicCurve
                        }
                    }

                    Behavior on width {
                        enabled: Motion.scale > 0.0
                        NumberAnimation {
                            duration: Motion.springPager
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.criticalCurve
                        }
                    }

                    // Icon-space pill background (§4.3 & RAV-47 §3.3)
                    Rectangle {
                        visible: spaceBtn.hasIcon
                        anchors.fill: parent
                        radius: 6
                        color: (spaceBtn.localDropState === "accept" || (spaceBtn.mediaLit && spaceBtn.localDropState === ""))
                            ? Theme.withA(spaceBtn.accent, 0.18)
                            : (spaceBtn.localDropState === "confirm"
                                ? Theme.settingsWarningFill
                                : (spaceBtn.isActive
                                    ? Theme.inkA(0.10)
                                    : (spaceMouse.containsMouse ? Theme.inkA(0.06) : "transparent")))
                        border.width: (spaceBtn.localDropState === "accept" || spaceBtn.localDropState === "confirm") ? 1.5
                            : (spaceBtn.localDropState === "blocked" ? 1 : 0)
                        border.color: spaceBtn.localDropState === "accept"
                            ? spaceBtn.accent
                            : (spaceBtn.localDropState === "confirm"
                                ? Theme.settingsWarningTone
                                : (spaceBtn.localDropState === "blocked" ? Theme.withA(Theme.danger, 0.5) : "transparent"))
                    }

                    Text {
                        visible: spaceBtn.hasIcon
                        anchors.centerIn: parent
                        text: spaceBtn.icon
                        textFormat: Text.PlainText
                        // RAV-62: an icon Space takes the media colour as the icon's tint.
                        color: (spaceBtn.mediaPlaying && !spaceBtn.mediaLit && spaceBtn.localDropState === "" && !spaceBtn.showAgentIndicator)
                            ? spaceBtn.accent
                            : Theme.textPrimary
                        opacity: spaceBtn.localDropState === "blocked"
                            ? 0.35
                            : (spaceBtn.isActive
                                ? 1.0
                                : ((spaceBtn.localDropState === "accept" || spaceBtn.localDropState === "confirm" || spaceBtn.mediaLit)
                                    ? 1.0
                                    : ((spaceBtn.mediaPlaying && !spaceBtn.showAgentIndicator)
                                        ? Theme.mediaDotTint
                                        : (switcher.dragActive ? 0.70 : (spaceMouse.containsMouse ? 0.75 : 0.45)))))
                        font.family: Theme.fontFamily
                        font.pixelSize: 14
                        font.hintingPreference: Font.PreferNoHinting

                        Behavior on opacity {
                            enabled: Motion.scale > 0.0
                            OpacityAnimator {
                                duration: Motion.fast
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }
                    }

                    // Icon-space background assistant badge (5x5 at top-right of 24x24 pill; RAV-42 §5.1)
                    Item {
                        anchors.fill: parent
                        opacity: spaceBtn.showAgentIndicator ? 1.0 : 0.0
                        Behavior on opacity {
                            OpacityAnimator { duration: Motion.quick }
                        }

                        Rectangle {
                            id: spaceAgentBadge
                            objectName: "spaceAgentBadge_" + spaceBtn.index
                            visible: spaceBtn.hasIcon && spaceBtn.showAgentIndicator
                            x: 17
                            y: 3
                            width: 5
                            height: 5
                            radius: 2.5
                            color: spaceBtn.agentColor
                            opacity: spaceBtn.showAttention ? 1.0 : (Motion.reducedMotion ? 0.35 : 0.55)

                            SequentialAnimation on opacity {
                                loops: Animation.Infinite
                                running: spaceBtn.hasIcon && spaceBtn.showBusyOnly && !Motion.reducedMotion
                                NumberAnimation { from: 0.15; to: 0.55; duration: 900; easing.type: Easing.InOutSine }
                                NumberAnimation { from: 0.55; to: 0.15; duration: 900; easing.type: Easing.InOutSine }
                            }
                        }
                    }

                    // Dot-space background assistant halo (12x12 ring centered on 6px dot; RAV-42 §5.1)
                    Item {
                        anchors.fill: parent
                        opacity: spaceBtn.showAgentIndicator ? 1.0 : 0.0
                        Behavior on opacity {
                            OpacityAnimator { duration: Motion.quick }
                        }

                        Rectangle {
                            id: spaceAgentHalo
                            objectName: "spaceAgentHalo_" + spaceBtn.index
                            visible: !spaceBtn.hasIcon && spaceBtn.showAgentIndicator
                            anchors.centerIn: parent
                            width: 12
                            height: 12
                            radius: 6
                            color: "transparent"
                            border.width: 1.5
                            border.color: spaceBtn.agentColor
                            opacity: spaceBtn.showAttention ? 0.90 : (Motion.reducedMotion ? 0.35 : 0.55)

                            SequentialAnimation on opacity {
                                loops: Animation.Infinite
                                running: !spaceBtn.hasIcon && spaceBtn.showBusyOnly && !Motion.reducedMotion
                                NumberAnimation { from: 0.15; to: 0.55; duration: 900; easing.type: Easing.InOutSine }
                                NumberAnimation { from: 0.55; to: 0.15; duration: 900; easing.type: Easing.InOutSine }
                            }
                        }
                    }

                    // Dot-space drop ring (16x16 ring on accept/confirm/blocked, RAV-47 §3.3)
                    Rectangle {
                        objectName: "spaceDropRing_" + spaceBtn.index
                        visible: !spaceBtn.hasIcon && opacity > 0.01
                        anchors.centerIn: parent
                        width: 16
                        height: 16
                        radius: 8
                        color: "transparent"
                        border.width: spaceBtn.localDropState === "blocked" ? 1 : 1.5
                        border.color: spaceBtn.localDropState === "confirm"
                            ? Theme.settingsWarningTone
                            : (spaceBtn.localDropState === "blocked" ? Theme.danger : spaceBtn.accent)
                        opacity: spaceBtn.localDropState === "blocked"
                            ? 0.5
                            : ((spaceBtn.localDropState === "accept" || spaceBtn.localDropState === "confirm") ? 0.9 : 0.0)

                        Behavior on opacity {
                            enabled: Motion.scale > 0.0
                            OpacityAnimator {
                                duration: Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }
                    }

                    // RAV-62: the soft glow around a dot a media card points at.
                    Rectangle {
                        objectName: "spaceMediaGlow_" + spaceBtn.index
                        visible: !spaceBtn.hasIcon && opacity > 0.01
                        anchors.centerIn: parent
                        width: 16
                        height: 16
                        radius: 8
                        color: Theme.withA(spaceBtn.accent, 0.28)
                        opacity: (spaceBtn.mediaLit && spaceBtn.localDropState === "" && !spaceBtn.showAgentIndicator) ? 1.0 : 0.0
                        Behavior on opacity {
                            enabled: Motion.fadesAllowed
                            NumberAnimation { duration: Motion.fade(140) }
                        }
                    }

                    // Dot-space indicator: 6px dot -> 16x6 pill in workspaceAccent (§4.3 & RAV-47 §3.3)
                    Rectangle {
                        id: spaceDotIndicator
                        objectName: "spaceDot_" + spaceBtn.index
                        visible: !spaceBtn.hasIcon
                        anchors.centerIn: parent
                        readonly property bool litSize: spaceBtn.mediaLit && spaceBtn.localDropState === "" && !spaceBtn.showAgentIndicator
                        width: spaceBtn.isActive
                            ? 16
                            : ((spaceBtn.localDropState === "accept" || spaceBtn.localDropState === "confirm") ? 10
                                : (litSize ? Theme.mediaDotLit : 6))
                        height: (spaceBtn.localDropState === "accept" || spaceBtn.localDropState === "confirm") ? 10
                            : (!spaceBtn.isActive && litSize ? Theme.mediaDotLit : 6)
                        radius: height * 0.5
                        color: spaceBtn.isActive
                            ? spaceBtn.accent
                            : ((spaceBtn.localDropState === "accept" || spaceBtn.localDropState === "confirm")
                                ? spaceBtn.accent
                                : (spaceBtn.localDropState === "blocked"
                                    ? Theme.inkA(0.25)
                                    : (spaceBtn.showAgentIndicator
                                        ? spaceBtn.agentColor
                                        : (spaceBtn.mediaLit
                                            ? spaceBtn.accent
                                            : (spaceBtn.mediaPlaying
                                                ? Theme.withA(spaceBtn.accent, Theme.mediaDotTint)
                                                : (switcher.dragActive
                                                    ? Theme.inkA(0.55)
                                                    : (spaceMouse.containsMouse ? Theme.inkA(0.60) : Theme.inkA(0.35))))))))

                        SequentialAnimation {
                            id: absorbPulseAnim
                            ScaleAnimator {
                                target: spaceDotIndicator
                                from: 1.5
                                to: 1.0
                                duration: Motion.base
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.popCurve
                            }
                        }

                        Behavior on width {
                            enabled: Motion.scale > 0.0
                            NumberAnimation {
                                duration: Motion.springPager
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.criticalCurve
                            }
                        }

                        Behavior on height {
                            enabled: Motion.scale > 0.0
                            NumberAnimation {
                                duration: Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Behavior on color {
                            enabled: Motion.scale > 0.0 || Motion.fadesAllowed
                            ColorAnimation {
                                duration: spaceBtn.mediaFadeArmed
                                    ? Motion.mediaDotTint
                                    : (Motion.reducedMotion ? Motion.fade(Motion.reducedFade) : Motion.springPager)
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: (spaceBtn.mediaFadeArmed || Motion.reducedMotion)
                                    ? Motion.easeOutCurve
                                    : Motion.criticalCurve
                            }
                        }
                    }

                    MouseArea {
                        id: spaceMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        preventStealing: switcher.count >= 2
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        cursorShape: spaceMouse.dragging ? Qt.ClosedHandCursor : Qt.PointingHandCursor

                        property real pressSwitcherX: 0
                        property real pressSwitcherY: 0
                        property real pressGrabOffsetX: 0
                        property bool dragging: false
                        readonly property bool pressVisual: pressed && (pressedButtons & Qt.LeftButton) && !dragging

                        onPressVisualChanged: {
                            switcher._pressHeldCount = Math.max(0, switcher._pressHeldCount + (pressVisual ? 1 : -1))
                        }
                        Component.onDestruction: {
                            if (pressVisual)
                                switcher._pressHeldCount = Math.max(0, switcher._pressHeldCount - 1)
                        }

                        onPressed: function(mouse) {
                            dragging = false
                            if (mouse.button !== Qt.LeftButton)
                                return
                            var pt = spaceBtn.mapToItem(switcher, mouse.x, mouse.y)
                            pressSwitcherX = pt.x
                            pressSwitcherY = pt.y
                            pressGrabOffsetX = mouse.x - spaceBtn.width * 0.5
                        }

                        onPositionChanged: function(mouse) {
                            if (!(mouse.buttons & Qt.LeftButton) || switcher.count < 2)
                                return
                            var pt = spaceBtn.mapToItem(switcher, mouse.x, mouse.y)
                            var dist = Math.hypot(pt.x - pressSwitcherX, pt.y - pressSwitcherY)
                            if (!dragging && dist >= Qt.styleHints.startDragDistance) {
                                dragging = true
                                switcher._beginReorder(
                                    spaceBtn.workspaceId,
                                    spaceBtn.index,
                                    spaceBtn.name,
                                    spaceBtn.icon,
                                    spaceBtn.accent,
                                    spaceBtn.hasIcon,
                                    spaceBtn.isActive,
                                    spaceBtn.width,
                                    pressGrabOffsetX,
                                    pt.x)
                            } else if (dragging) {
                                switcher._updateReorder(pt.x)
                            }
                        }

                        onReleased: function(mouse) {
                            if (dragging) {
                                dragging = false
                                var pt = spaceBtn.mapToItem(switcher, mouse.x, mouse.y)
                                switcher._finishReorder(pt.x)
                                return
                            }
                            if (mouse.button === Qt.RightButton) {
                                switcher.editWorkspaceRequested(
                                    spaceBtn.workspaceId,
                                    spaceBtn.name,
                                    spaceBtn.icon,
                                    spaceBtn.accent,
                                    spaceBtn)
                            } else if (mouse.button === Qt.LeftButton
                                && mouse.x >= 0 && mouse.x <= width
                                && mouse.y >= 0 && mouse.y <= height
                                && switcher.tabManager) {
                                switcher.tabManager.switchWorkspace(spaceBtn.workspaceId)
                            }
                        }

                        onCanceled: {
                            if (dragging) {
                                dragging = false
                                switcher.cancelReorder()
                            }
                        }
                    }
                }
            }
        }
    }

    // Lifted floating proxy following the pointer while reordering a Space dot (RAV-87).
    Item {
        id: dragDotProxy
        objectName: "spaceDragProxy"
        z: 30
        enabled: false
        visible: switcher.reordering || switcher.landing
        width: switcher.dragHasIcon ? 24 : (switcher.dragIsActive ? 22 : 16)
        height: switcher.dragHasIcon ? 24 : 16
        y: Math.round((switcher.height - height) * 0.5)

        Binding {
            target: dragDotProxy
            property: "scale"
            value: 1.0 + (Motion.dragLiftScale - 1.0) * switcher.liftK
            when: switcher.reordering
        }
        Binding {
            target: dragDotProxy
            property: "x"
            value: {
                var minX = rowLayout.x - scrollHost.contentX
                var maxX = Math.max(minX, rowLayout.x + rowLayout.width - scrollHost.contentX - dragDotProxy.width)
                var rawX = switcher.dragPointerX - switcher.dragGrabOffsetX - dragDotProxy.width * 0.5
                return Math.round(Math.max(minX, Math.min(rawX, maxX)))
            }
            when: switcher.reordering
        }

        SoftShadow {
            anchors.fill: parent
            radius: switcher.dragHasIcon ? 6 : Math.round(dragDotProxy.height * 0.5)
            blurSigma: 8.0
            spread: 14.0
            offsetY: 3.0
            opacity: switcher.reordering ? switcher.liftK : 0.0
            active: dragDotProxy.visible && opacity > 0.01
        }

        Rectangle {
            anchors.fill: parent
            radius: switcher.dragHasIcon ? 6 : Math.round(height * 0.5)
            color: Theme.withA(switcher.dragAccent, Theme.dark ? 0.22 : 0.16)
            border.width: 1
            border.color: Theme.withA(switcher.dragAccent, 0.55)

            Text {
                visible: switcher.dragHasIcon
                anchors.centerIn: parent
                text: switcher.dragIcon
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: 14
                font.hintingPreference: Font.PreferNoHinting
            }

            Rectangle {
                visible: !switcher.dragHasIcon
                anchors.centerIn: parent
                width: switcher.dragIsActive ? 16 : Theme.mediaDotLit
                height: switcher.dragIsActive ? 6 : Theme.mediaDotLit
                radius: height * 0.5
                color: switcher.dragAccent
            }
        }
    }
}
