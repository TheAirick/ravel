import QtQuick
import Ravel.Shell

// A page asks for something only the user can grant (reading the clipboard, saving several
// files at once): a small popover-coloured bar at the top centre of the page with one accent
// button that grants and one muted button that refuses. Shared by the clipboard and
// multiple-downloads prompts in the main window and in Peek (compact). An optional subject (the
// site asking) is shown in bold before the message and shortened from the left, so the end of a
// long host name, the part that says whose it is, always shows. With no deny text the bar has one
// button (a notice the user acknowledges).
Rectangle {
    id: promptBar

    property string iconName: ""
    property string subject: ""
    property string message: ""
    property string allowText: qsTr("Allow")
    property string denyText: qsTr("Deny")
    property bool compact: false
    property bool emphasizeDeny: false
    property string subjectObjectName: ""
    property string messageObjectName: ""
    property string allowObjectName: ""
    property string denyObjectName: ""
    // Where the message doesn't fit in one line, show all of it on more lines with the buttons below.
    property bool wraps: false
    // The widest the bar may get (the message is shortened in the middle past that).
    property real maxWidth: parent ? parent.width - (promptBar.compact ? 20 : 24) : 480

    signal allowClicked()
    signal denyClicked()

    readonly property int buttonHeight: promptBar.compact ? 24 : 26
    readonly property int sidePadding: promptBar.compact ? 10 : 12
    readonly property int spacing: promptBar.compact ? 8 : 10
    readonly property real fixedWidth: promptIcon.width + buttons.width + 2 * promptBar.spacing + 2 * promptBar.sidePadding
    readonly property real textRoom: Math.max(80, promptBar.maxWidth - promptBar.fixedWidth
        - (promptSubject.visible ? textBlock.columnSpacing : 0))
    readonly property bool wrapped: promptBar.wraps && promptBar.textRoom
        < promptMessage.implicitWidth + (promptSubject.visible ? Math.min(60, promptSubject.implicitWidth) : 0)
    readonly property real wrappedRoom: Math.max(80, promptBar.maxWidth - promptIcon.width - promptBar.spacing - 2 * promptBar.sidePadding)

    z: 25
    height: promptBar.wrapped ? textBlock.height + buttons.height + 26 : (promptBar.compact ? 36 : 38)
    width: Math.min(promptBar.maxWidth, promptBar.wrapped
        ? Math.max(buttons.width, textBlock.x - promptBar.sidePadding + textBlock.width) + 2 * promptBar.sidePadding
        : promptBar.fixedWidth + textBlock.width)
    radius: Theme.radiusControl
    color: Theme.popover
    border.width: Theme.borderWidth
    border.color: Theme.popoverStroke

    WonderIcon {
        id: promptIcon
        x: promptBar.sidePadding
        y: promptBar.wrapped ? textBlock.y : Math.round((promptBar.height - height) / 2)
        name: promptBar.iconName
        opticalSize: 16
        color: Theme.iconSecondary
    }

    Grid {
        id: textBlock
        x: promptIcon.x + promptIcon.width + promptBar.spacing
        y: promptBar.wrapped ? 10 : Math.round((promptBar.height - height) / 2)
        columns: promptBar.wrapped ? 1 : 2
        columnSpacing: 4
        verticalItemAlignment: Grid.AlignVCenter

        Text {
            id: promptSubject
            objectName: promptBar.subjectObjectName
            visible: promptBar.subject.length > 0
            width: Math.min(implicitWidth, promptBar.wrapped ? promptBar.wrappedRoom
                : Math.max(60, promptBar.textRoom - promptMessage.implicitWidth))
            text: promptBar.subject
            elide: Text.ElideLeft
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            id: promptMessage
            objectName: promptBar.messageObjectName
            width: Math.min(implicitWidth, promptBar.wrapped ? promptBar.wrappedRoom
                : Math.max(80, promptBar.textRoom - (promptSubject.visible ? promptSubject.width : 0)))
            text: promptBar.message
            wrapMode: promptBar.wrapped ? Text.Wrap : Text.NoWrap
            elide: promptBar.wrapped ? Text.ElideNone : (promptSubject.visible ? Text.ElideRight : Text.ElideMiddle)
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }
    }

    Row {
        id: buttons
        x: promptBar.wrapped ? promptBar.width - width - promptBar.sidePadding : textBlock.x + textBlock.width + promptBar.spacing
        y: promptBar.wrapped ? textBlock.y + textBlock.height + 8 : Math.round((promptBar.height - height) / 2)
        spacing: promptBar.spacing

        Rectangle {
            id: allowBtn
            objectName: promptBar.allowObjectName
            height: promptBar.buttonHeight
            width: allowLabel.implicitWidth + (promptBar.emphasizeDeny ? (promptBar.compact ? 14 : 16) : (promptBar.compact ? 16 : 18))
            radius: Theme.radiusButton
            color: promptBar.emphasizeDeny
                ? (allowMouse.containsMouse ? Theme.fillHover : Theme.fillMuted)
                : (allowMouse.containsMouse
                    ? Theme.withA(Theme.workspaceAccent, 0.28)
                    : Theme.withA(Theme.workspaceAccent, 0.18))
            border.width: Theme.borderWidth
            border.color: promptBar.emphasizeDeny ? Theme.stroke : Theme.withA(Theme.workspaceAccent, 0.55)

            Text {
                id: allowLabel
                anchors.centerIn: parent
                text: promptBar.allowText
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: promptBar.emphasizeDeny ? Theme.fontWeightMedium : Theme.fontWeightSemiBold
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
            visible: promptBar.denyText.length > 0
            height: promptBar.buttonHeight
            width: denyLabel.implicitWidth + (promptBar.emphasizeDeny ? (promptBar.compact ? 16 : 18) : (promptBar.compact ? 14 : 16))
            radius: Theme.radiusButton
            color: promptBar.emphasizeDeny
                ? (denyMouse.containsMouse
                    ? Theme.withA(Theme.workspaceAccent, 0.28)
                    : Theme.withA(Theme.workspaceAccent, 0.18))
                : (denyMouse.containsMouse ? Theme.fillHover : Theme.fillMuted)
            border.width: Theme.borderWidth
            border.color: promptBar.emphasizeDeny ? Theme.withA(Theme.workspaceAccent, 0.55) : Theme.stroke

            Text {
                id: denyLabel
                anchors.centerIn: parent
                text: promptBar.denyText
                textFormat: Text.PlainText
                color: promptBar.emphasizeDeny ? Theme.textPrimary : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: promptBar.emphasizeDeny ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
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
