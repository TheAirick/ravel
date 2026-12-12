import QtQuick
import Ravel.Shell

// Auto-archive Undo notice bar shown at the top of Today (§4.4):
// "N tabs archived · Undo", 28px tall, 11px / 500 textTertiary, Undo underlines on hover in accent.
Item {
    id: noticeRow

    property int archivedCount: 0

    signal undoRequested()

    height: 28

    Rectangle {
        anchors.fill: parent
        radius: Theme.radiusRow - 1
        color: Theme.inkA(0.04)
    }

    Row {
        anchors.verticalCenter: parent.verticalCenter
        x: Theme.rowPadL
        spacing: 5

        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: noticeRow.archivedCount === 1
                ? qsTr("1 tab archived")
                : qsTr("%1 tabs archived").arg(noticeRow.archivedCount)
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: "\u00B7"
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            id: undoLabel
            objectName: "archiveUndoButton"
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Undo")
            color: undoMouse.containsMouse ? Theme.workspaceAccent : Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightSemiBold
            font.underline: undoMouse.containsMouse
            font.hintingPreference: Font.PreferNoHinting

            MouseArea {
                id: undoMouse
                anchors.fill: parent
                anchors.margins: -4
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: noticeRow.undoRequested()
            }
        }
    }
}
