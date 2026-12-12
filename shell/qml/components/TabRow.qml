import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Shared tab row for Today, Pinned, and collapsed-group Peek children (§2.6 & §2.7).
Item {
    id: tabRow

    property var tabManager: null
    property int tabId: -1
    property string title: ""
    property string url: ""
    property string faviconSource: ""
    property int depth: 0
    property bool isActive: false
    property bool isLoaded: true
    property bool isLoading: false
    property bool isAudible: false
    property bool isMuted: false
    property bool isPinned: false
    property bool isPeek: false
    property bool recentlySpawned: false
    property string groupId: ""

    signal activateRequested(int tabId)
    signal closeRequested(int tabId)
    signal toggleMuteRequested(int tabId)
    signal contextMenuRequested(int tabId, real localX, real localY, Item anchorItem)

    readonly property bool rowHovered: rowHover.hovered || closeMouse.containsMouse || audioMouse.containsMouse
    readonly property bool showClose: tabRow.isActive || tabRow.rowHovered
    readonly property bool showAudio: tabRow.isAudible || tabRow.isMuted
    readonly property int faviconX: Math.round(Theme.rowPadL + depth * Theme.indentStep)
    readonly property real trailingInset: {
        var reserve = 0
        if (showClose)
            reserve += Theme.closeBtnSize + 4
        if (showAudio)
            reserve += Theme.closeBtnSize + 4
        return reserve
    }

    height: isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH

    function triggerLandingGlow() {
        if (Motion.scale > 0.0)
            landingGlowAnim.restart()
    }

    Component.onCompleted: {
        if (tabRow.recentlySpawned)
            triggerLandingGlow()
    }

    onRecentlySpawnedChanged: {
        if (recentlySpawned)
            triggerLandingGlow()
    }

    Connections {
        target: tabRow.tabManager
        function onTabSpawnedInBackground(spawnedId) {
            if (spawnedId === tabRow.tabId)
                tabRow.triggerLandingGlow()
        }
    }

    // Subtle bottom shadow for elevated active pill (zero MultiEffect, §2.7 & §5.3)
    Rectangle {
        visible: tabRow.isActive
        x: 1
        y: 2
        width: parent.width - 2
        height: parent.height
        radius: Theme.radiusRow
        color: Qt.rgba(0, 0, 0, 0.28)
    }

    // Main row pill (elevated dark glass when active, subtle hover fill otherwise)
    Rectangle {
        id: pillSurface
        anchors.fill: parent
        radius: Theme.radiusRow
        color: tabRow.isActive
            ? Theme.elevated
            : (tabRow.rowHovered ? Theme.fillHover : "transparent")
        border.width: tabRow.isActive ? Theme.borderWidth : 0
        border.color: tabRow.isActive ? Theme.elevatedStroke : "transparent"

        Behavior on color {
            ColorAnimation {
                duration: tabRow.rowHovered ? Motion.hoverIn : Motion.hoverOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    // 600 ms landing glow on background smart middle-click spawn (§4.2 & §5.2)
    Rectangle {
        id: landingGlow
        anchors.fill: parent
        radius: Theme.radiusRow
        color: Theme.withA(Theme.accent, 0.12)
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
        }
    }

    HoverHandler {
        id: rowHover
    }

    MouseArea {
        id: rowMouse
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
        cursorShape: Qt.PointingHandCursor
        onClicked: function(mouse) {
            if (mouse.button === Qt.MiddleButton) {
                tabRow.closeRequested(tabRow.tabId)
            } else if (mouse.button === Qt.RightButton) {
                tabRow.contextMenuRequested(tabRow.tabId, mouse.x, mouse.y, tabRow)
            } else {
                tabRow.activateRequested(tabRow.tabId)
            }
        }
    }

    // Favicon (16x16 logical, 32x32 HiDPI sourceSize, §2.6, §2.7, §5.3)
    Item {
        id: faviconSlot
        x: tabRow.faviconX
        width: Theme.favicon
        height: Theme.favicon
        anchors.verticalCenter: parent.verticalCenter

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

        // Quiet monochrome initial badge fallback when no favicon is present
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
    }

    // Peek-child "/" prefix (13px / 400 in textTertiary, 8px after favicon, §2.6)
    Text {
        id: peekSlash
        visible: tabRow.isPeek
        x: tabRow.faviconX + Theme.favicon + 8
        anchors.verticalCenter: parent.verticalCenter
        text: "/"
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
            : Math.round(tabRow.faviconX + Theme.favicon + Theme.iconTextGap)
        width: Math.max(0, tabRow.width - x - Theme.rowPadL)
        height: parent.height
        rightInset: tabRow.trailingInset
        text: tabRow.title.length > 0 ? tabRow.title : qsTr("New Tab")
        color: tabRow.isActive
            ? Theme.textActive
            : (!tabRow.isLoaded ? Theme.textSecondary : (tabRow.isPinned ? Theme.textPrimary : Theme.textRow))
        fontPixelSize: Theme.fontBody
        fontWeight: Theme.fontWeightMedium
    }

    // Audio / mute indicator button (12px speaker glyph, §2.7)
    Rectangle {
        id: audioBtn
        objectName: "tabAudioButton"
        visible: tabRow.showAudio
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        radius: Theme.radiusClose
        anchors.right: parent.right
        anchors.rightMargin: tabRow.showClose ? (Theme.closeBtnInset + Theme.closeBtnSize + 2) : Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        color: audioMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

        Behavior on anchors.rightMargin {
            NumberAnimation {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Shape {
            anchors.centerIn: parent
            width: 12
            height: 12

            // Speaker body
            ShapePath {
                strokeWidth: 1.3
                strokeColor: audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.55)
                fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin
                capStyle: ShapePath.RoundCap
                startX: 1.5; startY: 4.5
                PathLine { x: 3.8; y: 4.5 }
                PathLine { x: 6.5; y: 2.2 }
                PathLine { x: 6.5; y: 9.8 }
                PathLine { x: 3.8; y: 7.5 }
                PathLine { x: 1.5; y: 7.5 }
                PathLine { x: 1.5; y: 4.5 }
            }

            // Sound wave (visible when audible & unmuted)
            ShapePath {
                strokeWidth: 1.3
                strokeColor: tabRow.isMuted
                    ? "transparent"
                    : (audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.55))
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 8.8; startY: 3.8
                PathQuad { x: 8.8; y: 8.2; controlX: 10.6; controlY: 6.0 }
            }

            // Diagonal mute strike-through (visible when muted)
            ShapePath {
                strokeWidth: 1.4
                strokeColor: tabRow.isMuted
                    ? (audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.65))
                    : "transparent"
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 1.5; startY: 1.5
                PathLine { x: 10.5; y: 10.5 }
            }
        }

        MouseArea {
            id: audioMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: tabRow.toggleMuteRequested(tabRow.tabId)
        }
    }

    // Close button (20x20, radius 5, inset 6 from right, §2.7)
    Rectangle {
        id: closeBtn
        objectName: "tabCloseButton"
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        radius: Theme.radiusClose
        anchors.right: parent.right
        anchors.rightMargin: Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        color: closeMouse.containsMouse ? Theme.inkA(0.10) : "transparent"
        opacity: tabRow.showClose ? 1.0 : 0.0
        visible: opacity > 0.001

        Behavior on opacity {
            OpacityAnimator {
                duration: tabRow.showClose ? Motion.hoverIn : Motion.hoverOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Text {
            anchors.centerIn: parent
            text: "\u00D7"
            color: closeMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.55)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.closeGlyphSize + 2
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }

        MouseArea {
            id: closeMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: tabRow.closeRequested(tabRow.tabId)
        }
    }
}
