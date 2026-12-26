import QtQuick
import Ravel.Shell
import "SplitWords.js" as SplitWords

// RAV-264: the line under a split half's hover card: change places or move, make the sizes even, and
// close the split. Close split asks in place: the line turns into "Close both tabs" and "Keep them",
// with Keep them under the pointer, so a double click keeps the tabs.
Item {
    id: line

    // TabManager.splitInfo() of the tab.
    property var info: ({})
    readonly property int count: Number(info.count || 2)
    readonly property string shape: String(info.shape || "row")
    // Sidebar on the right: Close split stays furthest from the sidebar.
    property bool mirrored: false
    property bool asking: false

    signal moveRequested(string side)
    signal swapRequested()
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
            text: SplitWords.swap(line.shape)
            onClicked: line.swapRequested()
        }

        // Left stays left, whichever side the sidebar is on.
        Row {
            visible: !line.asking && line.count > 2

            HoverCardAction {
                objectName: "splitLine_left"
                iconName: IconSet.moveLeft
                tooltipText: qsTr("Move left")
                enabled: Boolean(line.info.left)
                onClicked: line.moveRequested("left")
            }
            HoverCardAction {
                objectName: "splitLine_up"
                visible: line.shape === "both"
                iconName: IconSet.moveUp
                tooltipText: qsTr("Move up")
                enabled: Boolean(line.info.up)
                onClicked: line.moveRequested("up")
            }
            HoverCardAction {
                objectName: "splitLine_down"
                visible: line.shape === "both"
                iconName: IconSet.moveDown
                tooltipText: qsTr("Move down")
                enabled: Boolean(line.info.down)
                onClicked: line.moveRequested("down")
            }
            Text {
                // Four arrows say it themselves.
                visible: line.shape !== "both"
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
                enabled: Boolean(line.info.right)
                onClicked: line.moveRequested("right")
            }
        }

        HoverCardAction {
            objectName: "splitLine_even"
            visible: !line.asking && Boolean(line.info.uneven)
            text: SplitWords.even(line.shape)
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
