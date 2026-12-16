import QtQuick
import Ravel.Shell

// A page asks for something only the user can grant (reading the clipboard, saving several
// files at once): a small popover-coloured bar at the top centre of the page with one accent
// button that grants and one muted button that refuses. Shared by the clipboard and
// multiple-downloads prompts in the main window and in Peek (compact).
Rectangle {
    id: promptBar

    property string iconName: ""
    property string message: ""
    property string allowText: qsTr("Allow")
    property string denyText: qsTr("Deny")
    property bool compact: false
    property string messageObjectName: ""
    property string allowObjectName: ""
    property string denyObjectName: ""
    // The widest the bar may get (the message is shortened in the middle past that).
    property real maxWidth: parent ? parent.width - (promptBar.compact ? 20 : 24) : 480

    signal allowClicked()
    signal denyClicked()

    readonly property int buttonHeight: promptBar.compact ? 24 : 26
    readonly property int sidePadding: promptBar.compact ? 10 : 12
    readonly property real fixedWidth: promptIcon.width + allowBtn.width + denyBtn.width
        + 3 * promptRow.spacing + 2 * promptBar.sidePadding

    z: 25
    height: promptBar.compact ? 36 : 38
    width: Math.min(promptBar.maxWidth, promptRow.implicitWidth + 2 * promptBar.sidePadding)
    radius: Theme.radiusControl
    color: Theme.popover
    border.width: Theme.borderWidth
    border.color: Theme.popoverStroke

    Row {
        id: promptRow
        anchors.centerIn: parent
        spacing: promptBar.compact ? 8 : 10

        WonderIcon {
            id: promptIcon
            anchors.verticalCenter: parent.verticalCenter
            name: promptBar.iconName
            opticalSize: 16
            color: Theme.iconSecondary
        }

        Text {
            id: promptMessage
            objectName: promptBar.messageObjectName
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, Math.max(80, promptBar.maxWidth - promptBar.fixedWidth))
            text: promptBar.message
            elide: Text.ElideMiddle
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }

        Rectangle {
            id: allowBtn
            objectName: promptBar.allowObjectName
            anchors.verticalCenter: parent.verticalCenter
            height: promptBar.buttonHeight
            width: allowLabel.implicitWidth + (promptBar.compact ? 16 : 18)
            radius: Theme.radiusButton
            color: allowMouse.containsMouse
                ? Theme.withA(Theme.workspaceAccent, 0.28)
                : Theme.withA(Theme.workspaceAccent, 0.18)
            border.width: Theme.borderWidth
            border.color: Theme.withA(Theme.workspaceAccent, 0.55)

            Text {
                id: allowLabel
                anchors.centerIn: parent
                text: promptBar.allowText
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: allowMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: promptBar.allowClicked()
            }
        }

        Rectangle {
            id: denyBtn
            objectName: promptBar.denyObjectName
            anchors.verticalCenter: parent.verticalCenter
            height: promptBar.buttonHeight
            width: denyLabel.implicitWidth + (promptBar.compact ? 14 : 16)
            radius: Theme.radiusButton
            color: denyMouse.containsMouse ? Theme.fillHover : Theme.fillMuted
            border.width: Theme.borderWidth
            border.color: Theme.stroke

            Text {
                id: denyLabel
                anchors.centerIn: parent
                text: promptBar.denyText
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: denyMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: promptBar.denyClicked()
            }
        }
    }
}
