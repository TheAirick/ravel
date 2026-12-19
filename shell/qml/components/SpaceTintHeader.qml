import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Reusable Space identity header with a soft left-to-right wash of the Space's colour (RAV-86).
// Keeps the dot (or configured icon), bold Space name, optional trailing badges/status, and a
// crisp bottom divider. Uses Theme tokens only and stays neatly inside SettingsCard's border.
Item {
    id: headerRoot

    property color spaceColor: Theme.workspaceAccent
    property string title: ""
    property string icon: ""
    property bool showDot: icon.length === 0
    property bool showBottomDivider: true
    property real topRadius: Math.max(0, Theme.settingsCardRadius - 1)
    property real bottomRadius: 0
    property real insetMargins: 1
    property real washAlpha: Theme.spaceHeaderWashAlpha
    property real washFadeStop: Theme.spaceHeaderWashFadeStop
    property string dotObjectName: ""
    property string iconObjectName: ""
    property string titleObjectName: ""

    default property alias trailingData: trailingRow.data

    readonly property bool hasIcon: icon.length > 0

    width: parent ? parent.width : 0
    implicitHeight: Math.max(40, headerRow.implicitHeight + 18)
    height: implicitHeight

    Rectangle {
        objectName: "spaceTintHeaderBase"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.topMargin: headerRoot.insetMargins
        anchors.leftMargin: headerRoot.insetMargins
        anchors.rightMargin: headerRoot.insetMargins
        anchors.bottomMargin: headerRoot.showBottomDivider ? 1 : headerRoot.insetMargins
        topLeftRadius: headerRoot.topRadius
        topRightRadius: headerRoot.topRadius
        bottomLeftRadius: headerRoot.bottomRadius
        bottomRightRadius: headerRoot.bottomRadius
        color: Theme.spaceHeaderBaseFill
    }

    Rectangle {
        objectName: "spaceTintHeaderWash"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.topMargin: headerRoot.insetMargins
        anchors.leftMargin: headerRoot.insetMargins
        anchors.rightMargin: headerRoot.insetMargins
        anchors.bottomMargin: headerRoot.showBottomDivider ? 1 : headerRoot.insetMargins
        topLeftRadius: headerRoot.topRadius
        topRightRadius: headerRoot.topRadius
        bottomLeftRadius: headerRoot.bottomRadius
        bottomRightRadius: headerRoot.bottomRadius
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: Theme.withA(headerRoot.spaceColor, headerRoot.washAlpha) }
            GradientStop { position: headerRoot.washFadeStop * 0.40; color: Theme.withA(headerRoot.spaceColor, headerRoot.washAlpha * 0.62) }
            GradientStop { position: headerRoot.washFadeStop * 0.75; color: Theme.withA(headerRoot.spaceColor, headerRoot.washAlpha * 0.22) }
            GradientStop { position: headerRoot.washFadeStop; color: Theme.withA(headerRoot.spaceColor, 0.0) }
            GradientStop { position: 1.0; color: Theme.withA(headerRoot.spaceColor, 0.0) }
        }
    }

    RowLayout {
        id: headerRow
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: Theme.settingsRowPadX
        anchors.rightMargin: Theme.settingsRowPadX
        spacing: 8

        Item {
            visible: headerRoot.showDot || headerRoot.hasIcon
            Layout.preferredWidth: headerRoot.hasIcon ? 18 : 10
            Layout.preferredHeight: 18
            Layout.alignment: Qt.AlignVCenter

            Rectangle {
                objectName: headerRoot.dotObjectName
                visible: headerRoot.showDot && !headerRoot.hasIcon
                anchors.centerIn: parent
                width: 10
                height: 10
                radius: 5
                color: headerRoot.spaceColor
            }

            Text {
                objectName: headerRoot.iconObjectName
                visible: headerRoot.hasIcon
                anchors.centerIn: parent
                text: headerRoot.icon
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: 14
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        Text {
            objectName: headerRoot.titleObjectName
            Layout.fillWidth: true
            Layout.minimumWidth: 32
            Layout.alignment: Qt.AlignVCenter
            text: headerRoot.title
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
            elide: Text.ElideRight
        }

        RowLayout {
            id: trailingRow
            Layout.alignment: Qt.AlignVCenter
            spacing: 8
        }
    }

    Rectangle {
        visible: headerRoot.showBottomDivider
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Theme.settingsRowDivider
    }
}
