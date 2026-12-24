import QtQuick
import Ravel.Shell

// RAV-264: the line under a split half's hover card: change sides or move, make the widths even, and
// close the split. Close split asks in place: the line turns into "Close both tabs" and "Keep them",
// with Keep them under the pointer, so a double click keeps the tabs.
Item {
    id: line

    property int count: 2
    property int place: 0
    property bool uneven: false
    // Sidebar on the right: Close split stays furthest from the sidebar.
    property bool mirrored: false
    property bool asking: false

    signal moveRequested(int step)
    signal evenRequested()
    signal closeRequested()

    implicitHeight: 31
    height: implicitHeight
    onCountChanged: asking = false

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 4
        anchors.rightMargin: 4
        height: 1
        color: Theme.glassDivider
    }

    // The near end: the side the sidebar is on.
    Row {
        id: nearEnd
        x: line.mirrored ? line.width - width : 0
        anchors.bottom: parent.bottom
        layoutDirection: line.mirrored ? Qt.RightToLeft : Qt.LeftToRight

        HoverCardAction {
            objectName: "splitLine_swap"
            visible: !line.asking && line.count === 2
            text: qsTr("Swap sides")
            onClicked: line.moveRequested(line.place > 0 ? -1 : 1)
        }

        // Left stays left, whichever side the sidebar is on.
        Row {
            visible: !line.asking && line.count > 2

            HoverCardAction {
                objectName: "splitLine_left"
                iconName: IconSet.moveLeft
                tooltipText: qsTr("Move left")
                enabled: line.place > 0
                onClicked: line.moveRequested(-1)
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Move")
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }
            HoverCardAction {
                objectName: "splitLine_right"
                iconName: IconSet.moveRight
                tooltipText: qsTr("Move right")
                enabled: line.place < line.count - 1
                onClicked: line.moveRequested(1)
            }
        }

        HoverCardAction {
            objectName: "splitLine_even"
            visible: !line.asking && line.uneven
            text: qsTr("Even widths")
            onClicked: line.evenRequested()
        }

        HoverCardAction {
            objectName: "splitLine_closeAll"
            visible: line.asking
            danger: true
            text: line.count === 2 ? qsTr("Close both tabs") : qsTr("Close all %1 tabs").arg(line.count)
            onClicked: line.closeRequested()
        }
    }

    HoverCardAction {
        id: closeButton
        objectName: "splitLine_close"
        x: line.mirrored ? 0 : line.width - width
        anchors.bottom: parent.bottom
        visible: !line.asking
        quiet: true
        text: qsTr("Close split")
        onClicked: line.asking = true
    }

    HoverCardAction {
        objectName: "splitLine_keep"
        x: line.mirrored ? 0 : line.width - width
        anchors.bottom: parent.bottom
        visible: line.asking
        // Never narrower than the button it takes over from.
        width: Math.max(implicitWidth, closeButton.width)
        text: qsTr("Keep them")
        onClicked: line.asking = false
    }
}
