import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import Ravel.Shell

// Mac Ardia-style Bottom-Tray Mini Media Player hosted inside SidebarTray directly above BottomStrip.
// Compact resting height (40 px): 28x28 video thumbnail + single-line bold FadeText title + right-aligned
// tabular remaining time (-38:43 / LIVE / Paused), with zero unclickable decoy buttons.
// Hover-expanded height (124 px): 4 crisp rows (header + dismiss x, scrub bar with elapsed/total,
// transport row with mute / -15s / play-pause / +15s / PiP, and sleek permanent bottom volume slider).
Item {
    id: playerRoot
    objectName: "miniMediaPlayer"

    property var mediaController: null
    // RAV-62: the strip's SpaceSwitcher (its dots are where the funnel lands) and a value that changes
    // whenever the sidebar's layout moves the tray or the strip, so the funnel's tip is re-mapped.
    property Item spaceSwitcher: null
    property real layoutKey: 0

    readonly property bool hasController: mediaController !== null
    readonly property bool showing: hasController && mediaController.visibleInTray
    readonly property bool isPlaying: hasController && mediaController.isPlaying
    readonly property bool isMuted: hasController && mediaController.isMuted
    readonly property bool isLiveStream: hasController && mediaController.isLiveStream
    readonly property bool hasVideo: hasController && mediaController.hasVideo
    readonly property bool canSeek: hasController && mediaController.canSeek
    readonly property bool pipActive: hasController && mediaController.pipActive
    readonly property real durationSec: hasController ? Math.max(0, Number(mediaController.durationSec)) : 0
    readonly property real positionSec: hasController ? Math.max(0, Number(mediaController.positionSec)) : 0
    readonly property real volumeLevel: hasController ? Math.max(0, Math.min(1, Number(mediaController.volume))) : 1.0
    // RAV-30: "" | "asleep" (Play wakes the tab where it is) | "waking" | "tap-to-resume"
    readonly property string resumeState: hasController ? String(mediaController.resumeState) : ""
    readonly property string resumeHint: hasController ? String(mediaController.resumeHint) : ""
    // A wake in progress or Tap to resume outranks the LIVE badge in the compact readout.
    readonly property bool resumeNotice: resumeState === "tap-to-resume" || resumeState === "waking"
    readonly property bool hasOpenOverlay: autoPipPopup.visible

    // ---- RAV-62: several media across Spaces (design §4) ----
    readonly property int itemCount: hasController ? mediaController.itemCount : 0
    readonly property string frontWorkspaceId: hasController ? String(mediaController.frontWorkspaceId) : ""
    readonly property bool frontFromOtherSpace: hasController && mediaController.frontFromOtherSpace
    readonly property bool frontIsEssential: hasController && mediaController.frontIsEssential
    // Playing, held through a pause shorter than Motion.mediaFunnelPauseHold (the controller's hold).
    readonly property bool frontPlayingHeld: hasController && mediaController.frontPlayingHeld
    readonly property string frontSpaceName: hasController ? String(mediaController.frontSpaceName) : ""
    readonly property color frontSpaceAccent: hasController ? mediaController.frontSpaceAccent : Theme.workspaceAccent
    readonly property bool frontAsleep: resumeState === "asleep"
    readonly property bool frontIsInPip: hasController && mediaController.frontIsInPip
    readonly property bool frontHasSpace: frontFromOtherSpace && frontWorkspaceId.length > 0
    // The tray sits Theme.mediaFunnelLift higher while the front card is from another Space, playing
    // or not, so pausing never moves the tab list above.
    readonly property bool lifted: showing && frontHasSpace
    // The front card's Space, for the strip: its dot is where the funnel lands.
    readonly property string funnelWorkspaceId: frontHasSpace ? frontWorkspaceId : ""
    readonly property bool funnelDotOnScreen: spaceSwitcher !== null && spaceSwitcher.funnelDotOnScreen
        && spaceSwitcher.funnelWorkspaceId === funnelWorkspaceId
    // §4.1: only the front card, only media from another Space, only while it plays, only with its dot
    // in view.
    readonly property bool funnelVisible: showing && frontHasSpace && (frontPlayingHeld || frontIsInPip) && funnelDotOnScreen
    // §4.2: paused or asleep media from another Space (or a dot scrolled out of view) carries the chip.
    readonly property bool frontChipShown: showing && frontHasSpace && !funnelVisible && !expanded
    readonly property bool chipCompact: itemCount >= 3 || card.width < Theme.mediaChipCompactBelow
    readonly property bool showCount: itemCount >= 3
    readonly property int upperCount: Math.max(0, Math.min(3, itemCount - 1))
    readonly property int moreCount: Math.max(0, itemCount - 1 - 3)
    readonly property int peekEdges: Math.max(0, Math.min(2, itemCount - 1))

    // Pointing: an upper card lights its Space's dot; the front card (hovered while it funnels)
    // reaches its tip into the dot. Only one dot is lit at a time. After a swap nothing lights until
    // the pointer moves, so the card now under it doesn't flash its dot.
    property string pointedUpperWorkspaceId: ""
    property bool suppressLit: false
    property point suppressLitAt: Qt.point(0, 0)
    readonly property bool frontReaching: funnelVisible && frontHover.hovered && pointedUpperWorkspaceId.length === 0
        && !suppressLit
    readonly property string pointedWorkspaceId: suppressLit
        ? ""
        : (pointedUpperWorkspaceId.length > 0 ? pointedUpperWorkspaceId : (frontReaching ? frontWorkspaceId : ""))

    // Funnel progress (§6.1): mouth first then neck on the way out, neck first then mouth on the way
    // back; each animates from where it is, so a reversal mid-way never restarts.
    property real funnelMouth: 0.0
    property real funnelNeck: 0.0
    property real funnelReach: 0.0
    property real funnelExtOpacity: 1.0
    property bool funnelGliding: false
    property real funnelTipX: card.width / 2
    property real funnelDotY: card.height + 24
    readonly property real funnelRestTipY: funnelDotY - (spaceSwitcher ? spaceSwitcher.funnelDotHalf : 3) - Theme.mediaFunnelRestGap
    readonly property real funnelTipY: funnelRestTipY + (funnelDotY - funnelRestTipY) * funnelReach
    readonly property real funnelMouthX: funnelTipX
    readonly property point funnelDotInCard: {
        void playerRoot.layoutKey
        void playerRoot.height
        void playerRoot.width
        void card.y
        void card.height
        if (!spaceSwitcher || !funnelDotOnScreen)
            return Qt.point(NaN, NaN)
        return spaceSwitcher.mapToItem(card, spaceSwitcher.funnelDotX, spaceSwitcher.funnelDotY)
    }
    onFunnelDotInCardChanged: {
        if (isFinite(funnelDotInCard.x) && isFinite(funnelDotInCard.y)) {
            funnelTipX = funnelDotInCard.x
            funnelDotY = funnelDotInCard.y
        }
    }
    onFunnelVisibleChanged: runFunnel()
    Component.onCompleted: runFunnel()
    onFrontReachingChanged: {
        reachAnim.stop()
        reachAnim.to = frontReaching ? 1.0 : 0.0
        reachAnim.duration = frontReaching ? Motion.mediaFunnelReach : Motion.hoverOut
        reachAnim.easing.bezierCurve = frontReaching ? Motion.emilEaseOut : Motion.leaveCurve
        if (Motion.scale <= 0.0)
            funnelReach = reachAnim.to
        else
            reachAnim.start()
    }

    function runFunnel() {
        growAnim.stop()
        retractAnim.stop()
        fadeFunnelAnim.stop()
        var show = playerRoot.funnelVisible
        if (Motion.mode === "off") {
            funnelMouth = show ? 1.0 : 0.0
            funnelNeck = show ? 1.0 : 0.0
            funnelExtOpacity = 1.0
            return
        }
        if (Motion.reducedMotion) {
            // Reduced: the funnel appears and leaves at full length with a fade, never grows.
            if (show) {
                if (funnelNeck < 1.0 || funnelMouth < 1.0)
                    funnelExtOpacity = 0.0
                funnelMouth = 1.0
                funnelNeck = 1.0
            }
            fadeFunnelAnim.to = show ? 1.0 : 0.0
            fadeFunnelAnim.start()
            return
        }
        funnelExtOpacity = 1.0
        if (show)
            growAnim.start()
        else
            retractAnim.start()
    }

    // Swap (§4.4): the clicked upper card and the front card trade contents with a cross-fade and a
    // 5 px slide past each other; the funnel glides to the new dot, grows or retracts.
    property real swapFade: 0.0
    property real swapShift: 0.0
    property int swapTabId: -1
    property int swapOldFrontTabId: -1

    function bringToFront(tabId) {
        if (!mediaController || tabId < 0)
            return
        suppressLit = true
        suppressLitAt = cardHover.point.position
        pointedUpperWorkspaceId = ""
        swapTabId = tabId
        swapOldFrontTabId = mediaController.mediaTabId
        if (Motion.mode === "off") {
            mediaController.bringForward(tabId)
            return
        }
        swapAnim.restart()
    }

    function dismissTab(tabId) {
        if (mediaController && tabId >= 0)
            mediaController.dismissItem(tabId)
    }

    readonly property int compactHeight: 40
    readonly property int expandedHeight: 124
    property bool expanded: false
    property bool scrubDragging: false
    property real scrubDragFraction: 0.0
    property bool volumeDragging: false

    readonly property real effectivePositionSec: scrubDragging && durationSec > 0
        ? (scrubDragFraction * durationSec)
        : positionSec
    readonly property real progressFraction: {
        if (scrubDragging)
            return Math.max(0, Math.min(1, scrubDragFraction))
        if (isLiveStream)
            return 1.0
        if (durationSec <= 0.01)
            return 0.0
        return Math.max(0, Math.min(1, positionSec / durationSec))
    }

    readonly property int targetCardHeight: !showing
        ? 0
        : (expanded ? expandedHeight : compactHeight)

    // Above the front card: peek edges at rest, the fanned upper cards on hover.
    property real fanProgress: 0.0
    readonly property real upperRowsHeight: upperCount * (Theme.mediaRowH + 4) + (moreCount > 0 ? 18 : 0)
    readonly property real targetPeekHeight: peekEdges * Theme.mediaPeekH
    property real peekHeight: targetPeekHeight
    Behavior on peekHeight {
        enabled: Motion.scale > 0.0 && !Motion.reducedMotion
        NumberAnimation {
            duration: Motion.rowGrow
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.snappyCurve
        }
    }
    readonly property real stackHeight: showing
        ? Math.max(peekHeight, upperRowsHeight * fanProgress)
        : 0

    visible: showing
    implicitHeight: showing ? card.height + stackHeight : 0

    Binding {
        target: playerRoot.mediaController
        property: "orderFrozen"
        value: playerRoot.expanded && playerRoot.showing
        when: playerRoot.hasController
        restoreMode: Binding.RestoreNone
    }

    onExpandedChanged: {
        fanAnim.stop()
        fanAnim.to = expanded ? 1.0 : 0.0
        fanAnim.duration = expanded ? Motion.listMove : Motion.rowFold
        fanAnim.easing.bezierCurve = expanded ? Motion.snappyCurve : Motion.easeInOutCurve
        if (Motion.scale <= 0.0)
            fanProgress = fanAnim.to
        else
            fanAnim.start()
        if (!expanded)
            pointedUpperWorkspaceId = ""
    }

    NumberAnimation {
        id: fanAnim
        target: playerRoot
        property: "fanProgress"
        easing.type: Easing.BezierSpline
    }

    NumberAnimation {
        id: reachAnim
        target: playerRoot
        property: "funnelReach"
        easing.type: Easing.BezierSpline
    }

    // Grow: mouth (140, emilEaseOut) from 0; after 50 ms the neck (205, drawerCurve). Done at 255 ms.
    ParallelAnimation {
        id: growAnim
        NumberAnimation {
            target: playerRoot; property: "funnelMouth"; to: 1.0
            duration: Motion.mediaFunnelMouth
            easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut
        }
        SequentialAnimation {
            PauseAnimation { duration: playerRoot.funnelNeck > 0.0 ? 0 : Motion.mediaFunnelNeckDelay }
            NumberAnimation {
                target: playerRoot; property: "funnelNeck"; to: 1.0
                duration: Motion.mediaFunnelNeck
                easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.drawerCurve
            }
        }
    }

    // Retract (after the 300 ms hold): neck and tint (200, hideCurve); the mouth from 120 ms (140).
    ParallelAnimation {
        id: retractAnim
        NumberAnimation {
            target: playerRoot; property: "funnelNeck"; to: 0.0
            duration: Motion.mediaFunnelRetract
            easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.hideCurve
        }
        SequentialAnimation {
            PauseAnimation { duration: Motion.mediaFunnelMouthCloseDelay }
            NumberAnimation {
                target: playerRoot; property: "funnelMouth"; to: 0.0
                duration: Motion.mediaFunnelMouthClose
                easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.easeInOutCurve
            }
        }
    }

    SequentialAnimation {
        id: fadeFunnelAnim
        property real to: 1.0
        NumberAnimation {
            target: playerRoot; property: "funnelExtOpacity"; to: fadeFunnelAnim.to
            duration: Motion.mediaFunnelFade
        }
        ScriptAction {
            script: {
                if (!playerRoot.funnelVisible) {
                    playerRoot.funnelMouth = 0.0
                    playerRoot.funnelNeck = 0.0
                    playerRoot.funnelExtOpacity = 1.0
                }
            }
        }
    }

    SequentialAnimation {
        id: swapAnim
        ScriptAction { script: playerRoot.funnelGliding = true }
        ParallelAnimation {
            NumberAnimation {
                target: playerRoot; property: "swapFade"; from: 0.0; to: 1.0
                duration: Math.round(Motion.mediaSwitchFade / 2)
                easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                target: playerRoot; property: "swapShift"; from: 0.0; to: Motion.reducedMotion ? 0 : -5
                duration: Math.round(Motion.mediaSwitch / 2)
                easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut
            }
        }
        ScriptAction {
            script: {
                if (playerRoot.mediaController)
                    playerRoot.mediaController.bringForward(playerRoot.swapTabId)
                playerRoot.swapShift = Motion.reducedMotion ? 0 : 5
            }
        }
        ParallelAnimation {
            NumberAnimation {
                target: playerRoot; property: "swapFade"; to: 0.0
                duration: Math.round(Motion.mediaSwitchFade / 2)
                easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                target: playerRoot; property: "swapShift"; to: 0.0
                duration: Math.round(Motion.mediaSwitch / 2)
                easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut
            }
        }
        PauseAnimation { duration: Motion.mediaFunnelGlide }
        ScriptAction {
            script: {
                playerRoot.funnelGliding = false
                playerRoot.swapTabId = -1
                playerRoot.swapOldFrontTabId = -1
            }
        }
    }

    function formatTime(sec) {
        if (!isFinite(sec) || sec < 0)
            sec = 0
        var total = Math.floor(sec + 0.0001)
        var hrs = Math.floor(total / 3600)
        var mins = Math.floor((total % 3600) / 60)
        var secs = total % 60
        var pad2 = function(n) { return n < 10 ? ("0" + n) : String(n) }
        if (hrs > 0)
            return hrs + ":" + pad2(mins) + ":" + pad2(secs)
        return mins + ":" + pad2(secs)
    }

    function setExpandedForTesting(expand) {
        collapseDelayTimer.stop()
        playerRoot.expanded = Boolean(expand)
    }

    function openAutoPipMenu() {
        var targetParent = Overlay.overlay
        if (!targetParent) {
            var cur = playerRoot
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        if (targetParent)
            autoPipPopup.parent = targetParent
        if (!autoPipPopup.parent)
            return
        var mapped = pipBtn.mapToItem(autoPipPopup.parent, 0, 0)
        var pw = 204
        var ph = 42
        var px = Math.max(6, Math.min(mapped.x + pipBtn.width - pw, autoPipPopup.parent.width - pw - 6))
        var py = Math.max(6, mapped.y - ph - 6)
        autoPipPopup.x = Math.round(px)
        autoPipPopup.y = Math.round(py)
        autoPipPopup.width = pw
        autoPipPopup.height = ph
        autoPipPopup.open()
    }

    Timer {
        id: collapseDelayTimer
        objectName: "miniPlayerCollapseTimer"
        interval: 160
        repeat: false
        onTriggered: {
            if (!cardHover.hovered && !playerRoot.scrubDragging && !playerRoot.volumeDragging && !autoPipPopup.visible)
                playerRoot.expanded = false
        }
    }

    onShowingChanged: {
        if (!showing) {
            collapseDelayTimer.stop()
            expanded = false
            autoPipPopup.close()
        }
    }

    HoverHandler {
        id: cardHover
        onPointChanged: {
            if (!playerRoot.suppressLit)
                return
            var p = cardHover.point.position
            if (Math.abs(p.x - playerRoot.suppressLitAt.x) + Math.abs(p.y - playerRoot.suppressLitAt.y) > 2)
                playerRoot.suppressLit = false
        }
        onHoveredChanged: {
            if (hovered) {
                collapseDelayTimer.stop()
                playerRoot.expanded = true
            } else if (!playerRoot.scrubDragging && !playerRoot.volumeDragging && !autoPipPopup.visible) {
                collapseDelayTimer.restart()
            }
        }
    }

    // Peek cards: up to two full-size rounded cards behind the front card while two or more media
    // wait. Each card keeps full card height (so Qt Quick never clamps the corner radius) and is
    // clipped to its exposed top strip so it never bleeds through the translucent card in front.
    Repeater {
        model: 2
        delegate: Item {
            id: peekClip
            required property int index
            objectName: "miniPlayerPeekEdge_" + index
            readonly property real inset: Theme.mediaPeekInsetStep * (index + 1)
            readonly property real belowHeight: Math.min(Theme.mediaPeekH * index, playerRoot.peekHeight)
            readonly property real exposedHeight: Math.max(0, Math.min(Theme.mediaPeekH, playerRoot.peekHeight - belowHeight))
            x: inset
            width: Math.max(0, card.width - 2 * inset)
            y: card.y - belowHeight - exposedHeight
            height: exposedHeight
            clip: true
            z: -index
            opacity: 1 - playerRoot.fanProgress
            visible: playerRoot.showing && opacity > 0.01 && exposedHeight > 0.5

            Rectangle {
                id: peekCard
                objectName: "miniPlayerPeekCard_" + index
                x: 0
                y: 0
                width: parent.width
                height: Math.max(playerRoot.compactHeight, card.height)
                radius: Math.max(6, Theme.radiusMediaCard - Theme.mediaPeekRadiusStep * (index + 1))
                color: Theme.withA(Theme.mediaCardFill, Theme.mediaCardFill.a * (index === 0 ? 0.8 : 0.55))
                border.width: Theme.borderWidth
                border.color: Theme.withA(Theme.stroke, Theme.stroke.a * (index === 0 ? 0.8 : 0.55))
                antialiasing: true
            }
        }
    }

    // The fanned upper cards (§4.4): at most three, nearest the front card at the bottom, then
    // "N more". They rise from behind the front card on hover.
    Item {
        id: upperStack
        objectName: "miniPlayerUpperStack"
        x: 0
        width: card.width
        y: card.y - height
        height: playerRoot.upperRowsHeight * playerRoot.fanProgress
        clip: true
        visible: playerRoot.showing && playerRoot.fanProgress > 0.001 && playerRoot.upperCount > 0
        opacity: Motion.reducedMotion ? playerRoot.fanProgress : 1.0

        Text {
            objectName: "miniPlayerMoreCount"
            visible: playerRoot.moreCount > 0
            anchors.horizontalCenter: parent.horizontalCenter
            y: parent.height - playerRoot.upperRowsHeight
            height: 18
            verticalAlignment: Text.AlignVCenter
            text: qsTr("%n more", "", playerRoot.moreCount)
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: 11
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }

        Repeater {
            id: upperRepeater
            model: playerRoot.hasController ? playerRoot.mediaController.visibleItems : null
            delegate: MediaStackCard {
                id: upperCard
                required property int index
                required property var model
                readonly property string workspaceId: String(model.workspaceId)

                readonly property bool shown: index >= 1 && index <= 3
                readonly property int slot: index - 1     // 0 = nearest the front card
                visible: shown
                width: upperStack.width
                y: upperStack.height - (slot + 1) * (Theme.mediaRowH + 4)
                   + (1 - playerRoot.fanProgress) * (slot + 1) * Theme.mediaRowH * 0.25
                opacity: (tabId === playerRoot.swapTabId || tabId === playerRoot.swapOldFrontTabId)
                    ? 1 - playerRoot.swapFade
                    : 1.0
                transform: Translate {
                    y: (upperCard.tabId === playerRoot.swapTabId || upperCard.tabId === playerRoot.swapOldFrontTabId)
                        ? -playerRoot.swapShift : 0
                }

                tabId: model.tabId
                title: String(model.title)
                artworkUrl: String(model.artworkUrl)
                faviconSource: String(model.faviconSource)
                playing: Boolean(model.playingHeld)
                spaceName: String(model.spaceName)
                spaceAccent: model.spaceAccent
                isEssential: Boolean(model.isEssential)
                isInPip: Boolean(model.isInPip)
                compactChip: upperStack.width < Theme.mediaChipCompactBelow

                onPointedChanged: {
                    if (pointed && shown)
                        playerRoot.pointedUpperWorkspaceId = workspaceId
                    else if (!pointed && playerRoot.pointedUpperWorkspaceId === workspaceId)
                        playerRoot.pointedUpperWorkspaceId = ""
                }
                onActivated: function(id) { playerRoot.bringToFront(id) }
                onDismissed: function(id) { playerRoot.dismissTab(id) }
                onReturnFromPip: {
                    if (playerRoot.mediaController)
                        playerRoot.mediaController.returnToPipTab()
                }
            }
        }
    }

    // The card's glass: a rounded rectangle whose bottom edge funnels into the Space's dot (§4.1).
    MediaFunnelShape {
        id: funnelShape
        objectName: "miniPlayerFunnelShape"
        x: card.x
        y: card.y
        width: card.width
        height: card.height
        visible: playerRoot.showing
        radius: Theme.radiusMediaCard
        mouth: playerRoot.funnelMouth
        neck: playerRoot.funnelNeck
        reach: playerRoot.funnelReach
        extensionOpacity: playerRoot.funnelExtOpacity
        tipX: playerRoot.funnelTipX
        tipY: playerRoot.funnelTipY
        mouthX: playerRoot.funnelMouthX
        accent: playerRoot.frontSpaceAccent
        fillColor: Theme.mediaCardFill
        strokeColor: playerRoot.expanded ? Theme.strokeHover : Theme.stroke

        Behavior on strokeColor {
            enabled: Motion.scale > 0.0
            ColorAnimation {
                duration: Motion.fast
            }
        }

        Behavior on tipX {
            enabled: playerRoot.funnelGliding && Motion.scale > 0.0
            NumberAnimation {
                duration: Motion.mediaFunnelGlide
                easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut
            }
        }
        Behavior on mouthX {
            enabled: playerRoot.funnelGliding && Motion.scale > 0.0
            SequentialAnimation {
                PauseAnimation { duration: Motion.staggerStep }
                NumberAnimation {
                    duration: Motion.mediaFunnelGlide
                    easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }
    }

    Rectangle {
        id: card
        objectName: "miniMediaPlayerCard"
        anchors.left: parent.left
        anchors.right: parent.right
        y: playerRoot.stackHeight
        height: playerRoot.targetCardHeight
        radius: Theme.radiusMediaCard
        clip: true
        // The glass and the rim are drawn by funnelShape underneath.
        color: "transparent"
        border.width: 0
        readonly property color rimColor: playerRoot.expanded ? Theme.strokeHover : Theme.stroke

        HoverHandler {
            id: frontHover
        }

        Behavior on height {
            enabled: Motion.scale > 0.0
            NumberAnimation {
                duration: playerRoot.expanded ? Motion.ms(220) : Motion.ms(180)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: playerRoot.expanded ? Motion.emilEaseOut : Motion.easeInOutCurve
            }
        }


        // ---- Row 1: Header (40 px compact / 42 px expanded) ----
        // Compact: 28x28 video thumbnail + single-line bold FadeText title + right-aligned tabular remaining time.
        // Expanded: 28x28 video thumbnail + 2-line title & channel + top-right dismiss x.
        Item {
            id: headerRow
            opacity: 1 - playerRoot.swapFade
            objectName: "miniPlayerHeaderRow"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            // The swap's 5 px slide; the rows below are anchored to this one and move with it.
            anchors.topMargin: playerRoot.swapShift
            height: playerRoot.expanded ? 42 : playerRoot.compactHeight

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 6
                anchors.rightMargin: 8
                spacing: 8

                // Clickable Artwork + Title/Artist jumps straight to the playing tab
                Item {
                    id: trackFocusHit
                    objectName: "miniPlayerTrackFocusArea"
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    RowLayout {
                        anchors.fill: parent
                        spacing: 8

                        // 28x28 rounded artwork thumbnail with favicon / music-note fallback
                        Rectangle {
                            id: artworkFrame
                            objectName: "miniPlayerArtwork"
                            Layout.preferredWidth: 28
                            Layout.preferredHeight: 28
                            Layout.alignment: Qt.AlignVCenter
                            radius: 6
                            clip: true
                            color: Theme.fillMuted
                            border.width: 1
                            border.color: Theme.inkA(0.10)
                            // RAV-62 §4.5: sleeping media is dimmed (no marker; the time stays).
                            opacity: playerRoot.frontAsleep ? Theme.mediaSleepDimOpacity : 1.0
                            Behavior on opacity {
                                enabled: Motion.fadesAllowed
                                NumberAnimation { duration: Motion.mediaSleepDim }
                            }

                            Image {
                                id: primaryArtwork
                                objectName: "miniPlayerPrimaryArtwork"
                                anchors.fill: parent
                                source: playerRoot.hasController ? playerRoot.mediaController.artworkUrl : ""
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                cache: true
                                smooth: true
                                sourceSize: Qt.size(96, 96)
                                visible: status === Image.Ready
                            }

                            Image {
                                id: faviconFallback
                                objectName: "miniPlayerFaviconFallback"
                                anchors.centerIn: parent
                                width: 16
                                height: 16
                                source: (primaryArtwork.status !== Image.Ready && playerRoot.hasController)
                                    ? playerRoot.mediaController.faviconSource
                                    : ""
                                fillMode: Image.PreserveAspectFit
                                asynchronous: true
                                cache: true
                                smooth: true
                                visible: primaryArtwork.status !== Image.Ready && status === Image.Ready
                            }

                            // Crisp Wonder music note fallback when neither artwork nor favicon is loaded
                            WonderIcon {
                                anchors.centerIn: parent
                                visible: primaryArtwork.status !== Image.Ready && faviconFallback.status !== Image.Ready
                                name: "music"
                                opticalSize: 16
                                color: Theme.textTertiary
                            }

                            // Crisp hairline framing rim above the thumbnail
                            Rectangle {
                                anchors.fill: parent
                                z: 2
                                radius: 6
                                color: "transparent"
                                border.width: 1
                                border.color: Theme.inkA(0.14)
                                enabled: false
                            }
                        }

                        // Compact: single-line centered bold title; Expanded: 2-line title + artist/channel
                        Column {
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                            spacing: playerRoot.expanded ? 1 : 0

                            FadeText {
                                id: titleLabel
                                objectName: "miniPlayerTitle"
                                width: parent.width
                                height: 16
                                text: playerRoot.hasController ? playerRoot.mediaController.title : ""
                                color: playerRoot.frontAsleep ? Theme.textSecondary : Theme.textActive
                                fontPixelSize: 12
                                fontWeight: Theme.fontWeightSemiBold
                                fadeWidth: 20
                            }

                            // RAV-62: "● Test · Artist" while the front card is from another Space.
                            Item {
                                id: spaceLine
                                objectName: "miniPlayerSpaceLine"
                                width: parent.width
                                height: visible ? 14 : 0
                                visible: playerRoot.expanded && playerRoot.frontHasSpace
                                    && playerRoot.resumeState !== "tap-to-resume"

                                Rectangle {
                                    id: spaceLineDot
                                    width: Theme.mediaChipDot
                                    height: Theme.mediaChipDot
                                    radius: width / 2
                                    anchors.verticalCenter: parent.verticalCenter
                                    color: playerRoot.frontSpaceAccent
                                }

                                FadeText {
                                    objectName: "miniPlayerSpaceLineText"
                                    anchors.left: spaceLineDot.right
                                    anchors.leftMargin: 4
                                    anchors.right: parent.right
                                    height: parent.height
                                    text: playerRoot.frontSpaceName
                                    color: Theme.textSecondary
                                    fontPixelSize: 11
                                    fontWeight: Theme.fontWeightSemiBold
                                    secondaryText: (playerRoot.hasController && String(playerRoot.mediaController.artist).length > 0)
                                        ? "  \u00B7  " + playerRoot.mediaController.artist
                                        : ""
                                    secondaryColor: Theme.textSecondary
                                    fadeWidth: 18
                                }
                            }

                            FadeText {
                                id: artistLabel
                                objectName: "miniPlayerArtist"
                                width: parent.width
                                height: visible ? 14 : 0
                                visible: playerRoot.expanded && !spaceLine.visible
                                text: playerRoot.resumeState === "tap-to-resume"
                                    ? qsTr("Tap to resume")
                                    : (playerRoot.hasController ? playerRoot.mediaController.artist : "")
                                color: Theme.textSecondary
                                fontPixelSize: 11
                                fontWeight: Theme.fontWeightRegular
                                fadeWidth: 18
                            }
                        }
                    }

                    MouseArea {
                        id: focusTabMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (playerRoot.mediaController)
                                playerRoot.mediaController.focusMediaTab()
                        }
                    }
                }

                // RAV-62 §4.2: paused or asleep media from another Space shows where it lives (no
                // funnel then); compact (the dot alone) when the count shows or the card is narrow.
                MediaSpaceChip {
                    id: frontChip
                    objectName: "miniPlayerFrontChip"
                    Layout.alignment: Qt.AlignVCenter
                    Layout.preferredWidth: implicitWidth
                    visible: opacity > 0.01
                    spaceName: playerRoot.frontSpaceName
                    accent: playerRoot.frontSpaceAccent
                    compact: playerRoot.chipCompact
                    readonly property bool wanted: playerRoot.frontChipShown
                    opacity: wanted ? 1.0 : 0.0
                    Behavior on opacity {
                        enabled: Motion.fadesAllowed
                        SequentialAnimation {
                            // On pause the chip comes back once the funnel has retracted (260 ms).
                            PauseAnimation {
                                duration: (frontChip.wanted && !Motion.reducedMotion)
                                    ? Motion.mediaFunnelMouthCloseDelay + Motion.mediaFunnelMouthClose : 0
                            }
                            NumberAnimation {
                                duration: frontChip.wanted ? Motion.rowFadeIn : Motion.rowFadeOut
                            }
                        }
                    }
                }

                // With three or more media, the stack's count.
                Rectangle {
                    id: countBadge
                    objectName: "miniPlayerCount"
                    visible: playerRoot.showCount && !playerRoot.expanded
                    Layout.alignment: Qt.AlignVCenter
                    Layout.preferredWidth: Math.max(Theme.mediaChipH, countText.implicitWidth + 10)
                    Layout.preferredHeight: Theme.mediaChipH
                    radius: Theme.mediaChipH / 2
                    color: Theme.inkA(Theme.mediaChipFill)

                    Text {
                        id: countText
                        anchors.centerIn: parent
                        text: String(playerRoot.itemCount)
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Theme.fontWeightSemiBold
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }

                // Compact resting trailing readout (NO decoy buttons! Remaining time, LIVE badge, or Paused)
                Item {
                    id: compactReadout
                    objectName: "miniPlayerCompactReadout"
                    visible: !playerRoot.expanded
                    Layout.alignment: Qt.AlignVCenter
                    Layout.preferredWidth: (playerRoot.isLiveStream && !playerRoot.resumeNotice)
                        ? compactLiveRow.implicitWidth
                        : compactTimeLabel.implicitWidth
                    Layout.preferredHeight: 18

                    Row {
                        id: compactLiveRow
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4
                        visible: playerRoot.isLiveStream && !playerRoot.resumeNotice

                        Rectangle {
                            width: 6
                            height: 6
                            radius: 3
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#F25C54"
                        }

                        Text {
                            objectName: "miniPlayerCompactLiveBadge"
                            text: qsTr("LIVE")
                            color: "#F25C54"
                            font.family: Theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    Text {
                        id: compactTimeLabel
                        objectName: "miniPlayerCompactTimeLabel"
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        visible: !playerRoot.isLiveStream || playerRoot.resumeNotice
                        text: {
                            if (playerRoot.resumeState === "tap-to-resume")
                                return qsTr("Tap to resume")
                            if (playerRoot.resumeState === "waking")
                                return qsTr("Waking…")
                            if (playerRoot.durationSec > 0)
                                return "-" + playerRoot.formatTime(Math.max(0, playerRoot.durationSec - playerRoot.effectivePositionSec))
                            if (!playerRoot.isPlaying)
                                return qsTr("Paused")
                            return playerRoot.formatTime(playerRoot.effectivePositionSec)
                        }
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: 11
                        font.weight: Theme.fontWeightMedium
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }

                // RAV-62: Picture-in-Picture indicator button — returns the video back to its tab.
                Rectangle {
                    id: pipReturnBtn
                    objectName: "miniPlayerPipReturnButton"
                    visible: playerRoot.frontIsInPip && !playerRoot.expanded
                    Layout.preferredWidth: Theme.closeBtnSize
                    Layout.preferredHeight: Theme.closeBtnSize
                    Layout.alignment: Qt.AlignVCenter
                    radius: Theme.radiusClose + 1
                    readonly property color pipAccent: playerRoot.frontHasSpace ? playerRoot.frontSpaceAccent : Theme.workspaceAccent
                    color: pipReturnMouse.pressed
                        ? Theme.fillPressed
                        : (pipReturnMouse.containsMouse ? Theme.fillButtonHover : Theme.withA(pipAccent, Theme.pipBadgeFill))
                    border.width: 1
                    border.color: Theme.withA(pipAccent, pipReturnMouse.containsMouse ? Math.min(1.0, Theme.pipBadgeRim * 1.5) : Theme.pipBadgeRim)

                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Back to tab")
                    ToolTip.visible: pipReturnMouse.containsMouse
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Back to tab")

                    Item {
                        anchors.centerIn: parent
                        width: 14
                        height: 14
                        scale: (!Motion.reducedMotion && pipReturnMouse.pressed) ? Motion.pressScaleIcon : 1.0

                        Behavior on scale {
                            enabled: !Motion.reducedMotion
                            ScaleAnimator {
                                duration: pipReturnMouse.pressed ? Motion.pressDown : Motion.pressUp
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                        }

                        WonderIcon {
                            anchors.centerIn: parent
                            name: "pip"
                            part: "frame"
                            opticalSize: 14
                            color: pipReturnMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                        }

                        WonderIcon {
                            anchors.centerIn: parent
                            name: "pip"
                            part: "inset"
                            opticalSize: 14
                            color: pipReturnBtn.pipAccent
                        }
                    }

                    MouseArea {
                        id: pipReturnMouse
                        objectName: "miniPlayerPipReturnMouse"
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (playerRoot.mediaController)
                                playerRoot.mediaController.returnToPipTab()
                        }
                    }
                }

                // Dismiss button in header while expanded (Mac Ardia layout)
                Rectangle {
                    id: expandedDismissBtn
                    objectName: "miniPlayerDismissButton"
                    visible: playerRoot.expanded
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24
                    Layout.alignment: Qt.AlignVCenter
                    radius: Theme.radiusClose + 1
                    color: expDismissMouse.containsMouse ? Theme.fillButtonHover : "transparent"

                    WonderIcon {
                        anchors.centerIn: parent
                        name: "close"
                        opticalSize: 16
                        color: expDismissMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                    }

                    MouseArea {
                        id: expDismissMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (playerRoot.mediaController)
                                playerRoot.mediaController.dismissMiniPlayer()
                        }
                    }
                }
            }
        }

        // ---- Row 2: Seek / Scrub Row (20 px) ----
        Item {
            id: seekRow
            objectName: "miniPlayerSeekRow"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: headerRow.bottom
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            height: 20
            opacity: (playerRoot.expanded ? 1.0 : 0.0) * (1 - playerRoot.swapFade)
            visible: opacity > 0.001

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.ms(150)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            RowLayout {
                anchors.fill: parent
                spacing: 6

                // Elapsed time OR red LIVE dot badge
                Item {
                    Layout.preferredWidth: playerRoot.isLiveStream ? 38 : Math.max(28, elapsedLabel.implicitWidth)
                    Layout.fillHeight: true

                    Row {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4
                        visible: playerRoot.isLiveStream

                        Rectangle {
                            width: 6
                            height: 6
                            radius: 3
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#F25C54"
                        }

                        Text {
                            objectName: "miniPlayerLiveBadge"
                            text: qsTr("LIVE")
                            color: "#F25C54"
                            font.family: Theme.fontFamily
                            font.pixelSize: 9
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    Text {
                        id: elapsedLabel
                        objectName: "miniPlayerElapsedLabel"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: !playerRoot.isLiveStream
                        text: playerRoot.formatTime(playerRoot.effectivePositionSec)
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Theme.fontWeightMedium
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }

                // Interactive scrubber bar (4 px track -> 5 px on hover/drag)
                Item {
                    id: scrubBar
                    objectName: "miniPlayerScrubBar"
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    readonly property bool interactive: playerRoot.canSeek && !playerRoot.isLiveStream && playerRoot.durationSec > 0
                    readonly property real trackHeight: (scrubMouse.containsMouse || playerRoot.scrubDragging) ? 5 : 4

                    Rectangle {
                        id: scrubTrack
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.right: parent.right
                        height: scrubBar.trackHeight
                        radius: height / 2
                        color: Theme.inkA(0.18)

                        Behavior on height {
                            NumberAnimation {
                                duration: Motion.fast
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Rectangle {
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: Math.max(0, Math.min(parent.width, parent.width * playerRoot.progressFraction))
                            radius: parent.radius
                            color: playerRoot.isLiveStream ? "#F25C54" : Theme.inkA(0.78)
                        }
                    }

                    Rectangle {
                        visible: scrubBar.interactive
                        width: (scrubMouse.containsMouse || playerRoot.scrubDragging) ? 9 : 6
                        height: width
                        radius: width / 2
                        anchors.verticalCenter: parent.verticalCenter
                        x: Math.max(0, Math.min(parent.width - width, parent.width * playerRoot.progressFraction - width / 2))
                        color: Theme.textActive
                    }

                    MouseArea {
                        id: scrubMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: scrubBar.interactive
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor

                        function fractionForX(mx) {
                            return Math.max(0.0, Math.min(1.0, width > 0 ? (mx / width) : 0.0))
                        }

                        onPressed: function(mouse) {
                            playerRoot.scrubDragging = true
                            playerRoot.scrubDragFraction = fractionForX(mouse.x)
                        }

                        onPositionChanged: function(mouse) {
                            if (pressed && playerRoot.scrubDragging)
                                playerRoot.scrubDragFraction = fractionForX(mouse.x)
                        }

                        onReleased: function(mouse) {
                            if (!playerRoot.scrubDragging)
                                return
                            var frac = fractionForX(mouse.x)
                            playerRoot.scrubDragFraction = frac
                            playerRoot.scrubDragging = false
                            if (playerRoot.mediaController && playerRoot.durationSec > 0)
                                playerRoot.mediaController.seekTo(frac * playerRoot.durationSec)
                            if (!cardHover.hovered && !autoPipPopup.visible)
                                collapseDelayTimer.restart()
                        }

                        onCanceled: {
                            playerRoot.scrubDragging = false
                            if (!cardHover.hovered && !autoPipPopup.visible)
                                collapseDelayTimer.restart()
                        }
                    }
                }

                // Tabular total duration label (matches Mac Ardia Image #11: "38:55")
                Text {
                    id: durationLabel
                    objectName: "miniPlayerDurationLabel"
                    Layout.preferredWidth: playerRoot.isLiveStream ? 0 : Math.max(28, implicitWidth)
                    visible: !playerRoot.isLiveStream
                    horizontalAlignment: Text.AlignRight
                    text: playerRoot.formatTime(playerRoot.durationSec)
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: 10
                    font.weight: Theme.fontWeightMedium
                    font.features: ({ "tnum": 1 })
                    font.hintingPreference: Font.PreferNoHinting
                }
            }
        }

        // ---- Row 3: Transport Controls Row (32 px): Mute · [-15s / Play-Pause / +15s] · PiP ----
        Item {
            id: controlsRow
            objectName: "miniPlayerControlsRow"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: seekRow.bottom
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            height: 32
            opacity: (playerRoot.expanded ? 1.0 : 0.0) * (1 - playerRoot.swapFade)
            visible: opacity > 0.001

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.ms(150)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            // Left: Mute toggle button
            Rectangle {
                id: muteBtn
                objectName: "miniPlayerMuteButton"
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: 26
                height: 26
                radius: 6
                color: muteMouse.pressed
                    ? Theme.fillPressed
                    : (muteMouse.containsMouse ? Theme.fillButtonHover : "transparent")

                AnimatedSoundIcon {
                    id: miniPlayerMuteIcon
                    objectName: "miniPlayerMuteButtonIcon"
                    anchors.centerIn: parent
                    muted: playerRoot.isMuted
                    opticalSize: 16
                    color: Theme.iconPrimary
                    mutedColor: Theme.iconSecondary
                    crossColor: Theme.danger
                    hovered: muteMouse.containsMouse
                    pressed: muteMouse.pressed
                }

                MouseArea {
                    id: muteMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (playerRoot.mediaController)
                            playerRoot.mediaController.toggleMute()
                    }
                }
            }

            // Center: [-15s] [Play / Pause] [+15s]
            Row {
                anchors.centerIn: parent
                spacing: 10

                // -15s button
                Rectangle {
                    id: seekBackBtn
                    objectName: "miniPlayerSeekBackButton"
                    width: 26
                    height: 26
                    radius: 6
                    opacity: playerRoot.canSeek && !playerRoot.isLiveStream ? 1.0 : 0.35
                    color: seekBackMouse.pressed
                        ? Theme.fillPressed
                        : (seekBackMouse.containsMouse ? Theme.fillButtonHover : "transparent")

                    Text {
                        anchors.centerIn: parent
                        text: "-15"
                        color: Theme.iconPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Theme.fontWeightSemiBold
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: seekBackMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: playerRoot.canSeek && !playerRoot.isLiveStream
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: {
                            if (playerRoot.mediaController)
                                playerRoot.mediaController.seekBy(-15.0)
                        }
                    }
                }

                // Play / Pause primary button
                Rectangle {
                    id: playPauseBtn
                    objectName: "miniPlayerPlayPauseButton"
                    width: 28
                    height: 28
                    radius: 14
                    color: playPauseMouse.pressed
                        ? Theme.fillStrong
                        : (playPauseMouse.containsMouse ? Theme.inkA(0.16) : "transparent")

                    ToolTip.visible: playPauseMouse.containsMouse && playerRoot.resumeHint !== ""
                    ToolTip.delay: 500
                    ToolTip.text: playerRoot.resumeHint

                    AnimatedMediaPlayIcon {
                        id: miniPlayerPlayIcon
                        objectName: "miniPlayerPlayPauseButtonIcon"
                        anchors.centerIn: parent
                        playing: playerRoot.isPlaying
                        opticalSize: 16
                        color: Theme.textActive
                        hovered: playPauseMouse.containsMouse
                        pressed: playPauseMouse.pressed
                    }

                    MouseArea {
                        id: playPauseMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (playerRoot.mediaController)
                                playerRoot.mediaController.togglePlayPause()
                        }
                    }
                }

                // +15s button
                Rectangle {
                    id: seekFwdBtn
                    objectName: "miniPlayerSeekForwardButton"
                    width: 26
                    height: 26
                    radius: 6
                    opacity: playerRoot.canSeek && !playerRoot.isLiveStream ? 1.0 : 0.35
                    color: seekFwdMouse.pressed
                        ? Theme.fillPressed
                        : (seekFwdMouse.containsMouse ? Theme.fillButtonHover : "transparent")

                    Text {
                        anchors.centerIn: parent
                        text: "+15"
                        color: Theme.iconPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: 10
                        font.weight: Theme.fontWeightSemiBold
                        font.features: ({ "tnum": 1 })
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: seekFwdMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: playerRoot.canSeek && !playerRoot.isLiveStream
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: {
                            if (playerRoot.mediaController)
                                playerRoot.mediaController.seekBy(15.0)
                        }
                    }
                }
            }

            // Right: PiP toggle / return-to-tab button (right-click opens Auto-PiP menu)
            Rectangle {
                id: pipBtn
                objectName: "miniPlayerPipButton"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: 26
                height: 26
                radius: 6
                readonly property color pipAccent: playerRoot.frontHasSpace ? playerRoot.frontSpaceAccent : Theme.workspaceAccent
                color: {
                    if (pipMouse.pressed)
                        return Theme.fillPressed
                    if (playerRoot.frontIsInPip)
                        return Theme.withA(pipAccent, pipMouse.containsMouse ? Math.min(1.0, Theme.pipBadgeFill * 1.6) : Theme.pipBadgeFill)
                    return pipMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                }
                border.width: playerRoot.frontIsInPip ? 1 : 0
                border.color: Theme.withA(pipAccent, Theme.pipBadgeRim)

                ToolTip.visible: pipMouse.containsMouse
                ToolTip.delay: 500
                ToolTip.text: playerRoot.frontIsInPip
                    ? qsTr("Back to tab (right-click for Auto-PiP)")
                    : qsTr("Picture-in-Picture (right-click for Auto-PiP)")

                Item {
                    anchors.centerIn: parent
                    width: 16
                    height: 16
                    scale: (!Motion.reducedMotion && pipMouse.pressed) ? Motion.pressScaleIcon : 1.0

                    Behavior on scale {
                        enabled: !Motion.reducedMotion
                        ScaleAnimator {
                            duration: pipMouse.pressed ? Motion.pressDown : Motion.pressUp
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    WonderIcon {
                        anchors.centerIn: parent
                        name: "pip"
                        part: "frame"
                        opticalSize: 16
                        color: pipMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                    }

                    WonderIcon {
                        anchors.centerIn: parent
                        name: "pip"
                        part: "inset"
                        opticalSize: 16
                        color: playerRoot.frontIsInPip
                            ? pipBtn.pipAccent
                            : (pipMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary)
                    }
                }

                MouseArea {
                    id: pipMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    cursorShape: Qt.PointingHandCursor
                    onClicked: function(mouse) {
                        if (!playerRoot.mediaController)
                            return
                        if (mouse.button === Qt.RightButton) {
                            playerRoot.openAutoPipMenu()
                        } else if (playerRoot.frontIsInPip) {
                            playerRoot.mediaController.returnToPipTab()
                        } else if (playerRoot.hasVideo && playerRoot.mediaController.mediaTabId >= 0) {
                            playerRoot.mediaController.enterPip(playerRoot.mediaController.mediaTabId)
                        } else {
                            playerRoot.mediaController.togglePip()
                        }
                    }
                }
            }
        }

        // ---- Row 4: Sleek Bottom Volume Slider (24 px, ALWAYS visible when expanded — Mac Ardia Image #11) ----
        Item {
            id: volumeRow
            objectName: "miniPlayerVolumeRow"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: controlsRow.bottom
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            height: 24
            opacity: (playerRoot.expanded ? 1.0 : 0.0) * (1 - playerRoot.swapFade)
            visible: opacity > 0.001

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.ms(150)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            RowLayout {
                anchors.fill: parent
                spacing: 8

                // Small speaker-low icon
                WonderIcon {
                    Layout.alignment: Qt.AlignVCenter
                    name: "sound-low"
                    opticalSize: 16
                    color: Theme.iconMuted
                }

                // Sleek pill 0-100% interactive volume slider bar
                Item {
                    id: volTrackHost
                    objectName: "miniPlayerVolumeSlider"
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    readonly property real displayedVol: playerRoot.isMuted ? 0.0 : playerRoot.volumeLevel

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.right: parent.right
                        height: (volMouse.containsMouse || playerRoot.volumeDragging) ? 6 : 5
                        radius: height / 2
                        color: Theme.inkA(0.18)

                        Behavior on height {
                            NumberAnimation {
                                duration: Motion.fast
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Rectangle {
                            objectName: "miniPlayerVolumeFill"
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: Math.max(0, Math.min(parent.width, parent.width * volTrackHost.displayedVol))
                            radius: parent.radius
                            color: Theme.inkA(0.76)
                        }
                    }

                    MouseArea {
                        id: volMouse
                        objectName: "miniPlayerVolumeMouse"
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor

                        function applyVol(mx) {
                            if (!playerRoot.mediaController || width <= 0)
                                return
                            var v = Math.max(0.0, Math.min(1.0, mx / width))
                            playerRoot.mediaController.setVolume(v)
                        }

                        onPressed: function(mouse) {
                            playerRoot.volumeDragging = true
                            applyVol(mouse.x)
                        }

                        onPositionChanged: function(mouse) {
                            if (pressed && playerRoot.volumeDragging)
                                applyVol(mouse.x)
                        }

                        onReleased: function(mouse) {
                            if (playerRoot.volumeDragging) {
                                applyVol(mouse.x)
                                playerRoot.volumeDragging = false
                            }
                            if (!cardHover.hovered && !autoPipPopup.visible)
                                collapseDelayTimer.restart()
                        }

                        onCanceled: {
                            playerRoot.volumeDragging = false
                            if (!cardHover.hovered && !autoPipPopup.visible)
                                collapseDelayTimer.restart()
                        }
                    }
                }

                // Small speaker-high icon
                WonderIcon {
                    Layout.alignment: Qt.AlignVCenter
                    name: "sound"
                    opticalSize: 16
                    color: Theme.iconMuted
                }
            }
        }
    }

    // Right-click Auto-PiP toggle popover menu
    Popup {
        id: autoPipPopup
        objectName: "miniPlayerAutoPipPopup"
        padding: 4
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        onClosed: {
            if (!cardHover.hovered && !playerRoot.scrubDragging && !playerRoot.volumeDragging)
                collapseDelayTimer.restart()
        }

        background: Rectangle {
            radius: Theme.radiusControl
            color: Theme.popover
            border.width: Theme.borderWidth
            border.color: Theme.popoverStroke
        }

        contentItem: Rectangle {
            id: autoPipToggleRow
            objectName: "miniPlayerAutoPipOption"
            implicitWidth: 196
            implicitHeight: 32
            radius: Theme.radiusRow
            color: autoPipOptionMouse.containsMouse ? Theme.fillHover : "transparent"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                spacing: 8

                Item {
                    Layout.preferredWidth: 16
                    Layout.preferredHeight: 16

                    WonderIcon {
                        anchors.centerIn: parent
                        visible: playerRoot.hasController && playerRoot.mediaController.autoPipEnabled
                        name: "check"
                        opticalSize: 16
                        color: Theme.workspaceAccent
                        scale: visible ? 1.0 : 0.8

                        Behavior on scale {
                            enabled: !Motion.reducedMotion
                            ScaleAnimator {
                                duration: Motion.iconPop
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.popCurve
                            }
                        }
                    }
                }

                Text {
                    Layout.fillWidth: true
                    text: qsTr("Auto-PiP on tab switch")
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            MouseArea {
                id: autoPipOptionMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (playerRoot.mediaController)
                        playerRoot.mediaController.autoPipEnabled = !playerRoot.mediaController.autoPipEnabled
                    autoPipPopup.close()
                }
            }
        }
    }
}
