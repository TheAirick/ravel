import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Single setting row inside SettingsCard (§2.3, §2.4).
// Adapts between horizontal (wide/medium) and stacked (narrow < 600) with zero overflow down to 280 px.
Item {
    id: rowRoot

    property string title: ""
    property string subtitle: ""
    property string caption: ""
    property bool captionDanger: false
    property string captionActionLabel: ""
    property bool stacked: false
    property bool showDivider: true
    property bool clickableRow: false
    property bool rowEnabled: true
    property real maxControlWidth: 320
    default property alias controlData: controlSlot.data

    signal rowClicked()
    signal captionActionClicked()

    readonly property real availableControlWidth: stacked
        ? Math.max(40, width - 2 * Theme.settingsRowPadX)
        : Math.min(maxControlWidth, Math.max(80, width - 2 * Theme.settingsRowPadX - 140))

    readonly property real contentImplicitWidth: {
        var w = 0
        for (var i = 0; i < controlSlot.children.length; ++i) {
            var c = controlSlot.children[i]
            if (c && c.visible)
                w = Math.max(w, c.implicitWidth > 0 ? c.implicitWidth : c.width)
        }
        return w
    }
    readonly property real contentImplicitHeight: {
        var h = 0
        for (var i = 0; i < controlSlot.children.length; ++i) {
            var c = controlSlot.children[i]
            if (c && c.visible)
                h = Math.max(h, c.implicitHeight > 0 ? c.implicitHeight : c.height)
        }
        return h
    }

    width: parent ? parent.width : 0
    implicitHeight: Math.max(
        (subtitle.length > 0 || caption.length > 0) ? Theme.settingsRowMinHSub : Theme.settingsRowMinHPlain,
        (stacked ? stackedLayout.implicitHeight : wideLayout.implicitHeight) + 2 * Theme.settingsRowPadY)
    height: implicitHeight
    opacity: rowEnabled ? 1.0 : 0.52

    // Inset 16 px left divider
    Rectangle {
        visible: rowRoot.showDivider
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.settingsRowPadX
        height: 1
        color: Theme.settingsRowDivider
    }

    // Hover fill (only on whole-row-clickable rows such as toggles)
    Rectangle {
        anchors.fill: parent
        anchors.topMargin: rowRoot.showDivider ? 1 : 0
        color: (rowRoot.clickableRow && rowRoot.rowEnabled && rowMouse.containsMouse)
            ? Theme.settingsRowHover
            : "transparent"
    }

    MouseArea {
        id: rowMouse
        anchors.fill: parent
        enabled: rowRoot.clickableRow && rowRoot.rowEnabled
        hoverEnabled: rowRoot.clickableRow
        cursorShape: rowRoot.clickableRow && rowRoot.rowEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: rowRoot.rowClicked()
    }

    // Wide/Medium horizontal layout
    RowLayout {
        id: wideLayout
        visible: !rowRoot.stacked
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: Theme.settingsRowPadX
        anchors.rightMargin: Theme.settingsRowPadX
        spacing: 16

        Column {
            id: wideTextCol
            Layout.fillWidth: true
            Layout.minimumWidth: 100
            Layout.alignment: Qt.AlignVCenter
            spacing: 2

            Text {
                width: parent.width
                text: rowRoot.title
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
            }

            Text {
                visible: rowRoot.subtitle.length > 0
                width: parent.width
                text: rowRoot.subtitle
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }

            Flow {
                visible: rowRoot.caption.length > 0 || rowRoot.captionActionLabel.length > 0
                width: parent.width
                spacing: 6
                topPadding: 2

                Text {
                    visible: rowRoot.caption.length > 0
                    width: Math.min(implicitWidth, parent.width)
                    text: rowRoot.caption
                    textFormat: Text.PlainText
                    color: rowRoot.captionDanger ? Theme.danger : Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Text {
                    visible: rowRoot.captionActionLabel.length > 0
                    text: rowRoot.captionActionLabel
                    textFormat: Text.PlainText
                    color: Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.underline: wideCapActionMouse.containsMouse
                    font.hintingPreference: Font.PreferNoHinting

                    MouseArea {
                        id: wideCapActionMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: rowRoot.rowEnabled
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rowRoot.captionActionClicked()
                    }
                }
            }
        }

        Item {
            id: wideControlAnchor
            Layout.alignment: Qt.AlignVCenter | Qt.AlignRight
            Layout.preferredWidth: Math.min(rowRoot.availableControlWidth, Math.max(24, rowRoot.contentImplicitWidth))
            Layout.maximumWidth: rowRoot.availableControlWidth
            Layout.preferredHeight: Math.max(24, rowRoot.contentImplicitHeight)
        }
    }

    // Narrow stacked layout
    ColumnLayout {
        id: stackedLayout
        visible: rowRoot.stacked
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: Theme.settingsRowPadX
        anchors.rightMargin: Theme.settingsRowPadX
        spacing: 8

        Column {
            Layout.fillWidth: true
            spacing: 2

            Text {
                width: parent.width
                text: rowRoot.title
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
            }

            Text {
                visible: rowRoot.subtitle.length > 0
                width: parent.width
                text: rowRoot.subtitle
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }

            Flow {
                visible: rowRoot.caption.length > 0 || rowRoot.captionActionLabel.length > 0
                width: parent.width
                spacing: 6
                topPadding: 2

                Text {
                    visible: rowRoot.caption.length > 0
                    width: Math.min(implicitWidth, parent.width)
                    text: rowRoot.caption
                    textFormat: Text.PlainText
                    color: rowRoot.captionDanger ? Theme.danger : Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Text {
                    visible: rowRoot.captionActionLabel.length > 0
                    text: rowRoot.captionActionLabel
                    textFormat: Text.PlainText
                    color: Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.underline: narrowCapActionMouse.containsMouse
                    font.hintingPreference: Font.PreferNoHinting

                    MouseArea {
                        id: narrowCapActionMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: rowRoot.rowEnabled
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rowRoot.captionActionClicked()
                    }
                }
            }
        }

        Item {
            id: stackedControlAnchor
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(24, rowRoot.contentImplicitHeight)
        }
    }

    // Shared control host reparented cleanly into wide or stacked slot
    Item {
        id: controlSlot
        readonly property real availableWidth: rowRoot.availableControlWidth
        parent: rowRoot.stacked ? stackedControlAnchor : wideControlAnchor
        anchors.fill: parent
        enabled: rowRoot.rowEnabled
        implicitWidth: rowRoot.contentImplicitWidth
        implicitHeight: rowRoot.contentImplicitHeight
    }
}
