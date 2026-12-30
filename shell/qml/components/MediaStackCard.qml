import QtQuick
import QtQuick.Controls
import Ravel.Shell

// RAV-62 §4.4: an upper card of the fanned media stack. 34 px: 22 px art, the title, a 12 px
// audio-lines glyph while it plays (paused and sleeping cards are dimmed), the Space chip at the
// right (always, also for the current Space, so the column reads evenly) and a × on hover.
// Pointing at it lights its Space's dot; clicking brings it to the front (the player swaps them).
Rectangle {
    id: stackCard
    objectName: "mediaStackCard_" + tabId

    property int tabId: -1
    property string title: ""
    property string artworkUrl: ""
    property string faviconSource: ""
    property bool playing: false          // held through a short pause, like the dot
    property string spaceName: ""
    property color spaceAccent: Theme.workspaceAccent
    property bool isInPip: false
    property bool compactChip: false

    readonly property bool pointed: cardMouse.containsMouse || dismissMouse.containsMouse || pipMouse.containsMouse

    signal activated(int tabId)
    signal dismissed(int tabId)
    signal returnFromPip()

    implicitHeight: Theme.mediaRowH
    height: Theme.mediaRowH
    radius: Theme.radiusMediaCard - 2
    color: pointed ? Theme.withA(Theme.mediaCardFill, Math.min(1, Theme.mediaCardFill.a * 1.6)) : Theme.mediaCardFill
    border.width: Theme.borderWidth
    border.color: pointed ? Theme.strokeHover : Theme.stroke

    Behavior on color {
        enabled: Motion.scale > 0.0
        ColorAnimation { duration: Motion.quick; easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.emilEaseOut }
    }

    Accessible.role: Accessible.Button
    Accessible.name: title + (spaceName.length > 0 ? ", " + spaceName : "")

    MouseArea {
        id: cardMouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: stackCard.activated(stackCard.tabId)
    }

    Rectangle {
        id: art
        objectName: "mediaStackCardArt"
        x: 6
        anchors.verticalCenter: parent.verticalCenter
        width: Theme.mediaRowArt
        height: Theme.mediaRowArt
        radius: 5
        clip: true
        color: Theme.fillMuted
        opacity: stackCard.playing ? 1.0 : Theme.mediaSleepDimOpacity

        Behavior on opacity {
            enabled: Motion.fadesAllowed
            NumberAnimation { duration: Motion.mediaSleepDim }
        }

        Image {
            id: artImage
            anchors.fill: parent
            source: stackCard.artworkUrl.startsWith("data:image/png;base64,")
                ? stackCard.artworkUrl : ""
            fillMode: Image.PreserveAspectCrop
            asynchronous: true
            cache: false
            sourceSize: Qt.size(64, 64)
            visible: status === Image.Ready
        }

        Image {
            cache: false
            id: favImage
            anchors.centerIn: parent
            width: 14
            height: 14
            source: artImage.status !== Image.Ready ? stackCard.faviconSource : ""
            fillMode: Image.PreserveAspectFit
            asynchronous: true
            visible: artImage.status !== Image.Ready && status === Image.Ready
        }

        WonderIcon {
            anchors.centerIn: parent
            visible: artImage.status !== Image.Ready && favImage.status !== Image.Ready
            name: "music"
            opticalSize: 12
            color: Theme.textTertiary
        }
    }

    Row {
        id: trailing
        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        spacing: 6

        WonderIcon {
            objectName: "mediaStackCardPlayingGlyph"
            anchors.verticalCenter: parent.verticalCenter
            visible: stackCard.playing
            name: "audio-lines"
            opticalSize: 12
            strokeWeight: 2.2
            color: Theme.textTertiary
        }

        MediaSpaceChip {
            id: chip
            objectName: "mediaStackCardChip"
            anchors.verticalCenter: parent.verticalCenter
            visible: stackCard.spaceName.length > 0
            spaceName: stackCard.spaceName
            accent: stackCard.spaceAccent
            compact: stackCard.compactChip
        }

        // PiP return-to-tab indicator button when this item is in Picture-in-Picture.
        Rectangle {
            id: stackCardPipReturn
            objectName: "mediaStackCardPipReturn"
            anchors.verticalCenter: parent.verticalCenter
            visible: stackCard.isInPip
            width: Theme.mediaChipH
            height: Theme.mediaChipH
            radius: Theme.radiusClose
            readonly property color pipAccent: stackCard.spaceName.length > 0
                ? stackCard.spaceAccent
                : Theme.workspaceAccent
            color: pipMouse.pressed
                ? Theme.fillPressed
                : (pipMouse.containsMouse ? Theme.fillButtonHover : Theme.withA(stackCardPipReturn.pipAccent, Theme.pipBadgeFill))
            border.width: 1
            border.color: Theme.withA(stackCardPipReturn.pipAccent, pipMouse.containsMouse ? Math.min(1.0, Theme.pipBadgeRim * 1.5) : Theme.pipBadgeRim)

            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Back to tab")
            ToolTip.visible: pipMouse.containsMouse
            ToolTip.delay: 500
            ToolTip.text: qsTr("Back to tab")

            WonderIcon {
                anchors.centerIn: parent
                name: "pip"
                part: "frame"
                opticalSize: 12
                color: pipMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
            }

            WonderIcon {
                anchors.centerIn: parent
                name: "pip"
                part: "inset"
                opticalSize: 12
                color: stackCardPipReturn.pipAccent
            }

            MouseArea {
                id: pipMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: stackCard.returnFromPip()
            }
        }

        // × hides this item (pausing it first if it plays); only while you point at the card.
        Rectangle {
            objectName: "mediaStackCardDismiss"
            anchors.verticalCenter: parent.verticalCenter
            visible: stackCard.pointed
            width: 18
            height: 18
            radius: Theme.radiusClose
            color: dismissMouse.containsMouse ? Theme.fillButtonHover : "transparent"

            WonderIcon {
                anchors.centerIn: parent
                name: "close"
                opticalSize: 12
                color: dismissMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
            }

            MouseArea {
                id: dismissMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: stackCard.dismissed(stackCard.tabId)
            }
        }
    }

    FadeText {
        objectName: "mediaStackCardTitle"
        anchors.left: art.right
        anchors.leftMargin: 8
        anchors.right: trailing.left
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        height: 16
        text: stackCard.title
        color: stackCard.playing ? Theme.textActive : Theme.textSecondary
        fontPixelSize: 11
        fontWeight: Theme.fontWeightMedium
        fadeWidth: 16
    }
}
