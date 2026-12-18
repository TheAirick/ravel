import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Centered Workspace / Space switcher strip (§4.3).
// Renders icon Spaces (14px glyph in 24x24 button) and dot Spaces (6px dot morphing to 16x6 active pill
// in workspaceAccent over Motion.quick), with horizontal overflow scrolling.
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

    readonly property int count: workspacesModel.count

    // The funnel's dot, live: bound to the dot's own geometry and the strip's scroll, so the tip
    // follows the dot while the pager or the active pill moves. In this item's coordinates.
    readonly property Item funnelDotItem: {
        void spaceRepeater.count
        return dotItemFor(funnelWorkspaceId)
    }
    readonly property real funnelDotX: funnelDotItem
        ? rowLayout.x + funnelDotItem.x + funnelDotItem.width * 0.5 - scrollHost.contentX
        : NaN
    readonly property real funnelDotY: funnelDotItem
        ? rowLayout.y + funnelDotItem.y + funnelDotItem.height * 0.5 - scrollHost.contentY
        : NaN
    // Half the dot's resting height: the funnel stops Theme.mediaFunnelRestGap above its top edge.
    readonly property real funnelDotHalf: 3
    readonly property bool funnelDotOnScreen: funnelDotItem !== null && funnelDotItem.visible
        && funnelDotX >= 0 && funnelDotX <= width

    function dotCenterX(workspaceId) {
        var item = dotItemFor(workspaceId)
        if (!item)
            return NaN
        var cx = rowLayout.x + item.x + item.width * 0.5 - scrollHost.contentX
        return (cx < 0 || cx > width) ? NaN : cx
    }
    readonly property bool dragTargeting: dropTargetWorkspaceId.length > 0

    signal editWorkspaceRequested(string workspaceId, string name, string icon, color accent, Item anchorItem)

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
    }

    Flickable {
        id: scrollHost
        anchors.fill: parent
        contentWidth: Math.max(width, rowLayout.implicitWidth)
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Row {
            id: rowLayout
            height: parent.height
            x: Math.max(0, Math.round((scrollHost.width - implicitWidth) * 0.5))
            spacing: 4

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

                    width: hasIcon ? 24 : (isActive ? 22 : 14)
                    height: 24
                    anchors.verticalCenter: parent.verticalCenter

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
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        cursorShape: Qt.PointingHandCursor
                        onClicked: function(mouse) {
                            if (mouse.button === Qt.RightButton) {
                                switcher.editWorkspaceRequested(
                                    spaceBtn.workspaceId,
                                    spaceBtn.name,
                                    spaceBtn.icon,
                                    spaceBtn.accent,
                                    spaceBtn)
                            } else if (switcher.tabManager) {
                                switcher.tabManager.switchWorkspace(spaceBtn.workspaceId)
                            }
                        }
                    }
                }
            }
        }
    }
}
