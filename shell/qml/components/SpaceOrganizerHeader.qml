import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Shared by the live sidebar and every card. Keep the mouse grab on the
// original header until release, even when the board scrolls beneath it.
Rectangle {
    id: header
    required property var space
    required property Item board
    readonly property bool own: Boolean(space && space.isSandboxed
        && RavelConfig.spaceKeepsLogins(space.workspaceId))
    readonly property string badge: own ? qsTr("Own logins")
        : space && space.isSandboxed ? qsTr("Sandboxed") : space && space.isActive ? qsTr("Current") : ""
    readonly property color accent: space ? space.accent : Theme.workspaceAccent
    readonly property color badgeColor: own ? Theme.agentTint(accent)
        : space && space.isSandboxed ? Theme.settingsWarningText : accent
    readonly property bool targeted: Boolean(space && board && board.headerTarget === space.workspaceId)
    objectName: "organizerHeader_" + (space ? space.workspaceId : "")
    implicitHeight: line.implicitHeight + Theme.stackGap * 2
    radius: Theme.radiusControl
    gradient: Gradient {
        orientation: Gradient.Horizontal
        GradientStop { position: 0; color: Theme.withA(header.accent, header.targeted ? 0.38 : 0.20) }
        GradientStop { position: 1; color: Theme.withA(header.accent, handle.containsMouse ? 0.12 : 0.035) }
    }
    border.width: Theme.borderWidth
    border.color: targeted ? accent : Theme.stroke
    opacity: board && space && board.headerSource === space.workspaceId ? 0.5 : 1
    MouseArea {
        id: handle
        anchors.fill: parent
        hoverEnabled: true
        preventStealing: true
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        property point start
        property bool armed: false
        onPressed: mouse => {
            start = mapToGlobal(mouse.x, mouse.y)
            armed = true
        }
        onPositionChanged: mouse => {
            if (!pressed || !header.board || !header.space)
                return
            let point = mapToGlobal(mouse.x, mouse.y)
            if (armed && Math.abs(point.x - start.x) + Math.abs(point.y - start.y) >= Qt.styleHints.startDragDistance) {
                armed = false
                header.board.headerSource = header.space.workspaceId
            }
            if (header.board.headerSource)
                header.board.updateHeader(point.x, point.y)
        }
        onReleased: mouse => {
            if (header.board && header.board.headerSource) {
                let point = mapToGlobal(mouse.x, mouse.y)
                header.board.dropHeader(point.x, point.y)
            }
        }
        onCanceled: if (header.board) header.board.cancelHeader()
    }
    ColumnLayout {
        id: line
        anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; margins: Theme.sidebarPadX }
        spacing: Theme.rowGap
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.stackGap
            WonderIcon {
                name: "more"
                rotation: 90
                opticalSize: Theme.favicon
                color: Theme.iconMuted
            }
            Rectangle {
                width: Theme.fontBody
                height: width
                radius: width / 2
                color: header.accent
                border.width: Theme.borderWidth * 2
                border.color: Theme.withA(Theme.glassTint, 0.45)
                visible: !header.space || !header.space.icon
            }
            Text {
                visible: text.length > 0
                text: header.space ? header.space.icon : ""
                textFormat: Text.PlainText
                color: header.accent
                font.pixelSize: Theme.favicon
                elide: Text.ElideRight
                Layout.maximumWidth: Theme.utilityBtn
            }
            Text {
                Layout.fillWidth: true
                text: header.space ? header.space.name : ""
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.weight: Theme.fontWeightSemiBold
                font.pixelSize: Theme.fontBody
                elide: Text.ElideRight
            }
            Text {
                text: header.space ? header.space.tabCount : ""
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
            }
            IconButton {
                id: edit
                iconName: "more"
                iconOpticalSize: Theme.favicon
                tooltipText: qsTr("Edit Space")
                onClicked: header.board.sidebarItem.editOrganizerSpace(header.space, edit)
            }
        }
        Rectangle {
            visible: header.badge !== ""
            Layout.leftMargin: Theme.favicon + Theme.stackGap
            implicitWidth: badgeLine.implicitWidth + Theme.stackGap * 2
            implicitHeight: badgeLine.implicitHeight + Theme.rowGap * 2
            radius: Theme.radiusClose
            color: Theme.withA(header.badgeColor, 0.12)
            border.width: Theme.borderWidth
            border.color: Theme.withA(header.badgeColor, 0.4)
            Row {
                id: badgeLine
                anchors.centerIn: parent
                spacing: Theme.rowGap
                WonderIcon {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: Boolean(header.space && header.space.isSandboxed)
                    name: header.own ? "sparkle" : "lock"
                    opticalSize: Theme.fontBody
                    color: header.badgeColor
                }
                Text {
                    text: header.badge
                    color: header.badgeColor
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                }
            }
        }
    }
}
