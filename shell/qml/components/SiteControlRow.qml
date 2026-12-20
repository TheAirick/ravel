import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Shared settings row inside SiteControlPopover (RAV-40 §3.2):
// 28 px icon puck, title + subtitle, trailing toggle or action control, and inset hover pill.
Item {
    id: row

    property string iconName: ""
    property bool active: false
    property string title: ""
    property string subtitle: ""
    property bool clickableRow: false
    property bool rowEnabled: true
    property bool hasSubmenu: false
    property string tooltipText: ""
    property string infoTip: ""
    property string infoTipObjectName: ""

    readonly property Item hitArea: rowMouse

    default property alias trailing: trailingSlot.data

    signal rowClicked()
    signal submenuKeyboardRequested()

    implicitHeight: Theme.popoutRowH
    height: Theme.popoutRowH
    width: parent ? parent.width : 268
    activeFocusOnTab: row.visible && row.clickableRow && row.rowEnabled

    Keys.onReturnPressed: function(event) {
        if (!row.clickableRow || !row.rowEnabled)
            return
        if (row.hasSubmenu)
            row.submenuKeyboardRequested()
        else
            row.rowClicked()
        event.accepted = true
    }
    Keys.onEnterPressed: function(event) {
        if (!row.clickableRow || !row.rowEnabled)
            return
        if (row.hasSubmenu)
            row.submenuKeyboardRequested()
        else
            row.rowClicked()
        event.accepted = true
    }
    Keys.onSpacePressed: function(event) {
        if (!row.clickableRow || !row.rowEnabled)
            return
        if (row.hasSubmenu)
            row.submenuKeyboardRequested()
        else
            row.rowClicked()
        event.accepted = true
    }
    Keys.onRightPressed: function(event) {
        if (!row.hasSubmenu || !row.clickableRow || !row.rowEnabled)
            return
        row.submenuKeyboardRequested()
        event.accepted = true
    }

    HoverHandler {
        id: rowHover
    }

    ToolTip.visible: rowHover.hovered && row.tooltipText.length > 0
    ToolTip.delay: 450
    ToolTip.text: row.tooltipText

    // Hover pill inset -6 px horizontally so it sits inside the card's pad without clipping (§3.2).
    Rectangle {
        x: -6
        y: 0
        width: parent.width + 12
        height: parent.height
        radius: Theme.popoutTileRadius
        color: (row.clickableRow && row.rowEnabled && (rowMouse.containsMouse || row.activeFocus))
            ? Theme.fillRowHover
            : "transparent"
        border.width: row.activeFocus ? 2 : 0
        border.color: Theme.focusRing

        Behavior on color {
            enabled: !Motion.reducedMotion
            ColorAnimation {
                duration: rowMouse.containsMouse ? Motion.hoverIn : Motion.hoverOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    MouseArea {
        id: rowMouse
        x: -6
        y: 0
        width: parent.width + 12
        height: parent.height
        hoverEnabled: true
        enabled: row.clickableRow && row.rowEnabled
        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: row.rowClicked()
    }

    // 28 px circular icon puck
    Rectangle {
        id: iconPuck
        width: 28
        height: 28
        radius: 14
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
        color: row.active
            ? Theme.withA(Theme.workspaceAccent, 0.16)
            : Theme.inkA(0.08)

        WonderIcon {
            anchors.centerIn: parent
            name: row.iconName
            opticalSize: 16
            color: row.active ? Theme.workspaceAccent : Theme.iconPrimary
        }
    }

    Column {
        anchors.left: iconPuck.right
        anchors.leftMargin: 10
        anchors.right: trailingSlot.left
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        spacing: 1
        z: 1

        Item {
            width: parent.width
            height: titleText.implicitHeight

            Text {
                id: titleText
                width: Math.min(
                    implicitWidth,
                    Math.max(40, parent.width - (rowInfoTip.visible ? rowInfoTip.width + 6 : 0)))
                text: row.title
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
                textFormat: Text.PlainText
            }

            InfoTip {
                id: rowInfoTip
                objectName: row.infoTipObjectName
                text: row.infoTip
                accessibleName: row.title.length > 0
                    ? qsTr("More information about %1").arg(row.title)
                    : qsTr("More information")
                buttonSize: 18
                iconSize: 12
                enabled: row.rowEnabled
                x: titleText.width + 6
                y: Math.max(0, (titleText.implicitHeight - height) / 2)
            }
        }

        Text {
            visible: row.subtitle.length > 0
            width: parent.width
            text: row.subtitle
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightRegular
            font.hintingPreference: Font.PreferNoHinting
            elide: Text.ElideRight
            textFormat: Text.PlainText
        }
    }

    Row {
        id: trailingSlot
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        spacing: 6
        z: 2
    }
}
