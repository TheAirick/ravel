import QtQuick
import QtQuick.Controls
import Ravel.Shell

// RAV-264: one quiet button in the hover card's line for a split: plain words, or a small arrow.
Item {
    id: action

    property string text: ""
    property string iconName: ""
    property string tooltipText: ""
    // At the far end of the line, a little fainter than the rest.
    property bool quiet: false
    property bool danger: false

    signal clicked()

    readonly property bool hovered: actionMouse.containsMouse && action.enabled
    readonly property color restingColor: action.danger ? Theme.danger
        : (action.quiet ? Theme.inkA(0.5) : Theme.textSecondary)
    readonly property color shownColor: action.hovered && !action.danger ? Theme.textPrimary : action.restingColor

    implicitWidth: action.iconName.length > 0 ? 26 : Math.ceil(label.implicitWidth) + 14
    implicitHeight: 26
    width: implicitWidth
    height: implicitHeight
    opacity: action.enabled ? 1.0 : 0.3

    HoverHandler { id: actionHover }
    ToolTip.visible: actionHover.hovered && action.tooltipText.length > 0
    ToolTip.delay: 450
    ToolTip.text: action.tooltipText

    Rectangle {
        anchors.fill: parent
        radius: 6
        color: action.danger ? Theme.withA(Theme.danger, action.hovered ? 0.14 : 0.0)
            : Theme.inkA(action.hovered ? 0.08 : 0.0)

        Behavior on color {
            ColorAnimation { duration: action.hovered ? Motion.hoverInMs : Motion.hoverOutMs }
        }
    }

    Text {
        id: label
        anchors.centerIn: parent
        visible: action.iconName.length === 0
        text: action.text
        color: action.shownColor
        scale: actionMouse.pressed ? Motion.pressScaleControl : 1.0
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: Theme.fontWeightMedium
        font.hintingPreference: Font.PreferNoHinting
        textFormat: Text.PlainText
    }

    Loader {
        anchors.centerIn: parent
        active: action.iconName.length > 0
        sourceComponent: WonderIcon {
            name: action.iconName
            opticalSize: 14
            color: action.shownColor
            scale: actionMouse.pressed ? Motion.pressScaleControl : 1.0
        }
    }

    MouseArea {
        id: actionMouse
        anchors.fill: parent
        enabled: action.enabled
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: action.clicked()
    }
}
