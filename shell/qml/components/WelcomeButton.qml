import QtQuick
import QtQuick.Templates as T
import Ravel.Shell

// RAV-182: the welcome's buttons. Plain words, or filled when `primary`.
T.AbstractButton {
    id: button

    property bool primary: false
    property bool large: false

    implicitWidth: label.implicitWidth + leftPadding + rightPadding
    implicitHeight: large ? 42 : 36
    leftPadding: primary ? (large ? 26 : 20) : 12
    rightPadding: leftPadding
    focusPolicy: Qt.StrongFocus
    scale: down ? Motion.pressScaleControl : 1
    HoverHandler { cursorShape: Qt.PointingHandCursor }
    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) click() }
    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) click() }
    Accessible.role: Accessible.Button
    Accessible.name: text

    contentItem: Text {
        id: label
        text: button.text
        textFormat: Text.PlainText
        font.family: Theme.fontFamily
        font.pixelSize: button.large ? 14 : 13
        font.weight: 550
        font.hintingPreference: Font.PreferNoHinting
        verticalAlignment: Text.AlignVCenter
        horizontalAlignment: Text.AlignHCenter
        color: button.primary ? Theme.welcomeButtonText : (button.hovered ? Theme.textPrimary : Theme.textSecondary)
        Behavior on color { ColorAnimation { duration: Motion.fade(150) } }
    }
    background: Rectangle {
        radius: button.large ? 10 : 8
        color: button.primary
            ? (button.hovered ? Theme.welcomeButtonHover : Theme.welcomeButton)
            : (button.hovered ? Theme.fillButtonHover : Theme.inkA(0))
        opacity: button.enabled ? 1 : .6
        Behavior on color { ColorAnimation { duration: Motion.fade(150) } }
        Rectangle {
            visible: button.visualFocus
            anchors.fill: parent
            anchors.margins: -4
            radius: parent.radius + 4
            color: "transparent"
            border.width: 2
            border.color: Theme.inkA(.8)
        }
    }
}
