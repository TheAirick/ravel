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
    readonly property bool hasOpenOverlay: autoPipPopup.visible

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

    visible: showing
    implicitHeight: showing ? card.height : 0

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
        onHoveredChanged: {
            if (hovered) {
                collapseDelayTimer.stop()
                playerRoot.expanded = true
            } else if (!playerRoot.scrubDragging && !playerRoot.volumeDragging && !autoPipPopup.visible) {
                collapseDelayTimer.restart()
            }
        }
    }

    Rectangle {
        id: card
        objectName: "miniMediaPlayerCard"
        anchors.left: parent.left
        anchors.right: parent.right
        height: playerRoot.targetCardHeight
        radius: 12
        clip: true
        color: Theme.dark ? Qt.rgba(1, 1, 1, 0.095) : Qt.rgba(0, 0, 0, 0.065)
        border.width: Theme.borderWidth
        border.color: playerRoot.expanded ? Theme.strokeHover : Theme.stroke

        Behavior on height {
            enabled: Motion.scale > 0.0
            NumberAnimation {
                duration: playerRoot.expanded ? Motion.ms(220) : Motion.ms(180)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: playerRoot.expanded ? Motion.emilEaseOut : Motion.easeInOutCurve
            }
        }

        Behavior on border.color {
            enabled: Motion.scale > 0.0
            ColorAnimation {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        // ---- Row 1: Header (40 px compact / 42 px expanded) ----
        // Compact: 28x28 video thumbnail + single-line bold FadeText title + right-aligned tabular remaining time.
        // Expanded: 28x28 video thumbnail + 2-line title & channel + top-right dismiss x.
        Item {
            id: headerRow
            objectName: "miniPlayerHeaderRow"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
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

                            // Crisp geometric note fallback when neither artwork nor favicon is loaded
                            Text {
                                anchors.centerIn: parent
                                visible: primaryArtwork.status !== Image.Ready && faviconFallback.status !== Image.Ready
                                text: "\u266B"
                                color: Theme.iconPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: 13
                                font.hintingPreference: Font.PreferNoHinting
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
                                color: Theme.textActive
                                fontPixelSize: 12
                                fontWeight: Theme.fontWeightSemiBold
                                fadeWidth: 20
                            }

                            FadeText {
                                id: artistLabel
                                objectName: "miniPlayerArtist"
                                width: parent.width
                                height: visible ? 14 : 0
                                visible: playerRoot.expanded
                                text: playerRoot.hasController ? playerRoot.mediaController.artist : ""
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

                // Compact resting trailing readout (NO decoy buttons! Remaining time, LIVE badge, or Paused)
                Item {
                    id: compactReadout
                    objectName: "miniPlayerCompactReadout"
                    visible: !playerRoot.expanded
                    Layout.alignment: Qt.AlignVCenter
                    Layout.preferredWidth: playerRoot.isLiveStream
                        ? compactLiveRow.implicitWidth
                        : compactTimeLabel.implicitWidth
                    Layout.preferredHeight: 18

                    Row {
                        id: compactLiveRow
                        anchors.right: parent.right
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
                        visible: !playerRoot.isLiveStream
                        text: {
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

                    Text {
                        anchors.centerIn: parent
                        text: "\u00D7"
                        color: expDismissMouse.containsMouse ? Theme.textPrimary : Theme.iconMuted
                        font.family: Theme.fontFamily
                        font.pixelSize: 14
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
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
            opacity: playerRoot.expanded ? 1.0 : 0.0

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
            opacity: playerRoot.expanded ? 1.0 : 0.0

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

                Shape {
                    anchors.centerIn: parent
                    width: 15
                    height: 15
                    ShapePath {
                        strokeWidth: 1.3
                        strokeColor: playerRoot.isMuted ? Theme.iconMuted : Theme.iconPrimary
                        fillColor: playerRoot.isMuted ? "transparent" : Theme.iconPrimary
                        joinStyle: ShapePath.RoundJoin
                        startX: 2.2; startY: 5.5
                        PathLine { x: 4.8; y: 5.5 }
                        PathLine { x: 8.0; y: 3.0 }
                        PathLine { x: 8.0; y: 12.0 }
                        PathLine { x: 4.8; y: 9.5 }
                        PathLine { x: 2.2; y: 9.5 }
                        PathLine { x: 2.2; y: 5.5 }
                    }
                    ShapePath {
                        strokeWidth: 1.3
                        strokeColor: playerRoot.isMuted ? Theme.danger : Theme.iconPrimary
                        fillColor: "transparent"
                        capStyle: ShapePath.RoundCap
                        startX: playerRoot.isMuted ? 10.0 : 10.2
                        startY: playerRoot.isMuted ? 5.2 : 4.8
                        PathLine {
                            x: playerRoot.isMuted ? 13.4 : 12.0
                            y: playerRoot.isMuted ? 9.8 : 7.5
                        }
                    }
                    ShapePath {
                        strokeWidth: 1.3
                        strokeColor: playerRoot.isMuted ? Theme.danger : Theme.iconPrimary
                        fillColor: "transparent"
                        capStyle: ShapePath.RoundCap
                        startX: playerRoot.isMuted ? 13.4 : 12.0
                        startY: playerRoot.isMuted ? 5.2 : 7.5
                        PathLine {
                            x: playerRoot.isMuted ? 10.0 : 10.2
                            y: playerRoot.isMuted ? 9.8 : 10.2
                        }
                    }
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

                    Shape {
                        anchors.centerIn: parent
                        width: 13
                        height: 13
                        visible: !playerRoot.isPlaying
                        ShapePath {
                            strokeWidth: 0
                            strokeColor: "transparent"
                            fillColor: Theme.textActive
                            startX: 3.2; startY: 1.6
                            PathLine { x: 11.2; y: 6.5 }
                            PathLine { x: 3.2; y: 11.4 }
                            PathLine { x: 3.2; y: 1.6 }
                        }
                    }

                    Row {
                        anchors.centerIn: parent
                        spacing: 3
                        visible: playerRoot.isPlaying
                        Rectangle { width: 3; height: 11; radius: 1; color: Theme.textActive }
                        Rectangle { width: 3; height: 11; radius: 1; color: Theme.textActive }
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

            // Right: PiP toggle button (left-click toggles PiP, right-click opens Auto-PiP menu)
            Rectangle {
                id: pipBtn
                objectName: "miniPlayerPipButton"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: 26
                height: 26
                radius: 6
                color: {
                    if (playerRoot.pipActive)
                        return Theme.withA(Theme.workspaceAccent, 0.24)
                    if (pipMouse.pressed)
                        return Theme.fillPressed
                    return pipMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                }
                border.width: playerRoot.pipActive ? 1 : 0
                border.color: Theme.withA(Theme.workspaceAccent, 0.55)

                ToolTip.visible: pipMouse.containsMouse
                ToolTip.delay: 500
                ToolTip.text: qsTr("Picture-in-Picture (right-click for Auto-PiP)")

                Item {
                    anchors.centerIn: parent
                    width: 14
                    height: 11

                    Rectangle {
                        anchors.fill: parent
                        radius: 2
                        color: "transparent"
                        border.width: 1.3
                        border.color: playerRoot.pipActive ? Theme.workspaceAccent : Theme.iconPrimary
                    }

                    Rectangle {
                        width: 6
                        height: 4.5
                        radius: 1
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.rightMargin: 2
                        anchors.bottomMargin: 2
                        color: playerRoot.pipActive ? Theme.workspaceAccent : Theme.iconPrimary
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
                        if (mouse.button === Qt.RightButton)
                            playerRoot.openAutoPipMenu()
                        else
                            playerRoot.mediaController.togglePip()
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
            opacity: playerRoot.expanded ? 1.0 : 0.0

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
                Shape {
                    Layout.preferredWidth: 12
                    Layout.preferredHeight: 12
                    Layout.alignment: Qt.AlignVCenter
                    ShapePath {
                        strokeWidth: 1.1
                        strokeColor: Theme.iconMuted
                        fillColor: Theme.iconMuted
                        joinStyle: ShapePath.RoundJoin
                        startX: 2.0; startY: 4.4
                        PathLine { x: 4.4; y: 4.4 }
                        PathLine { x: 7.2; y: 2.2 }
                        PathLine { x: 7.2; y: 9.8 }
                        PathLine { x: 4.4; y: 7.6 }
                        PathLine { x: 2.0; y: 7.6 }
                        PathLine { x: 2.0; y: 4.4 }
                    }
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
                Shape {
                    Layout.preferredWidth: 14
                    Layout.preferredHeight: 12
                    Layout.alignment: Qt.AlignVCenter
                    ShapePath {
                        strokeWidth: 1.1
                        strokeColor: Theme.iconMuted
                        fillColor: Theme.iconMuted
                        joinStyle: ShapePath.RoundJoin
                        startX: 1.5; startY: 4.4
                        PathLine { x: 3.9; y: 4.4 }
                        PathLine { x: 6.7; y: 2.2 }
                        PathLine { x: 6.7; y: 9.8 }
                        PathLine { x: 3.9; y: 7.6 }
                        PathLine { x: 1.5; y: 7.6 }
                        PathLine { x: 1.5; y: 4.4 }
                    }
                    ShapePath {
                        strokeWidth: 1.1
                        strokeColor: Theme.iconMuted
                        fillColor: "transparent"
                        capStyle: ShapePath.RoundCap
                        startX: 8.8; startY: 4.0
                        PathQuad { x: 8.8; y: 8.0; controlX: 10.2; controlY: 6.0 }
                    }
                    ShapePath {
                        strokeWidth: 1.1
                        strokeColor: Theme.iconMuted
                        fillColor: "transparent"
                        capStyle: ShapePath.RoundCap
                        startX: 10.6; startY: 2.6
                        PathQuad { x: 10.6; y: 9.4; controlX: 12.8; controlY: 6.0 }
                    }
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

                Text {
                    text: (playerRoot.hasController && playerRoot.mediaController.autoPipEnabled) ? "\u2713" : ""
                    Layout.preferredWidth: 12
                    color: Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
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
