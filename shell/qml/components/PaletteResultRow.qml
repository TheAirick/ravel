import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Shared suggestion row used by CommandPalette (Ctrl+K / address mode) and StartPage.
Item {
    id: rowItem

    required property var modelData
    required property int index

    property bool isSelected: false
    // RAV-76 / item 7: true inside CommandPalette where one shared highlight glides under the rows.
    property bool externalHighlight: false
    property real rowFade: 1.0
    property real rowShiftY: 0.0

    signal hovered(int rowIndex)
    signal hoverMoved(int rowIndex)
    signal triggered(int rowIndex)

    readonly property string itemKind: String(modelData && modelData.kind || "tab")
    readonly property string itemTitle: String(modelData && modelData.title || "")
    readonly property string itemSubtitle: String(modelData && modelData.subtitle || "")
    readonly property string itemWorkspace: String(modelData && modelData.workspace || "")
    readonly property string itemAccent: String(modelData && modelData.workspaceAccent || "")
    readonly property string itemShortcut: String(modelData && modelData.shortcut || "")
    readonly property string itemFavicon: String(modelData && modelData.favicon || "")
    readonly property string itemRightHint: String(modelData && modelData.rightHint || "")
    readonly property var itemBadges: (modelData && modelData.badges) ? modelData.badges : []

    height: Theme.glassRowHTwoLine
    opacity: rowFade
    transform: Translate { y: rowItem.rowShiftY }

    Rectangle {
        anchors.fill: parent
        anchors.topMargin: 1
        anchors.bottomMargin: 1
        radius: Theme.glassRowRadiusPanel
        color: rowItem.externalHighlight
            ? "transparent"
            : (rowItem.isSelected
                ? Theme.fillStrong
                : (rowMouse.containsMouse ? Theme.fillRowHover : "transparent"))
        border.width: (!rowItem.externalHighlight && rowItem.isSelected) ? 1 : 0
        border.color: (!rowItem.externalHighlight && rowItem.isSelected) ? Theme.stroke : "transparent"

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            spacing: 10

            // Left icon / favicon badge
            Rectangle {
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24
                Layout.alignment: Qt.AlignVCenter
                radius: 6
                color: Theme.fillMuted
                border.width: 1
                border.color: Theme.stroke

                Image {
                    id: favImg
                    anchors.centerIn: parent
                    width: 15
                    height: 15
                    visible: rowItem.itemFavicon.length > 0 && status === Image.Ready
                    source: rowItem.itemFavicon
                    smooth: true
                    mipmap: true
                    sourceSize: Qt.size(32, 32)
                    fillMode: Image.PreserveAspectFit
                }

                Rectangle {
                    visible: !favImg.visible && rowItem.itemKind === "space"
                    anchors.centerIn: parent
                    width: 9
                    height: 9
                    radius: 4.5
                    color: rowItem.itemAccent.length > 0 ? rowItem.itemAccent : Theme.workspaceAccent
                }

                WonderIcon {
                    visible: !favImg.visible && rowItem.itemKind !== "space"
                    anchors.centerIn: parent
                    name: {
                        if (rowItem.itemKind === "action")
                            return "lightning-bolt"
                        if (rowItem.itemKind === "archive")
                            return "archive"
                        if (rowItem.itemKind === "history")
                            return "history"
                        if (rowItem.itemKind === "search")
                            return "search"
                        if (rowItem.itemKind === "navigate")
                            return "corner-down-left"
                        return "globe"
                    }
                    opticalSize: 16
                    color: (rowItem.itemKind === "action" || rowItem.itemKind === "navigate")
                        ? Theme.workspaceAccent
                        : Theme.textSecondary
                }
            }

            // Center title + subtitle
            Column {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
                spacing: 1

                Text {
                    width: parent.width
                    text: rowItem.itemTitle
                    color: rowItem.isSelected ? Theme.textActive : Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: rowItem.isSelected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }

                Text {
                    visible: rowItem.itemSubtitle.length > 0
                    width: parent.width
                    text: rowItem.itemSubtitle
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }
            }

            // Optional first status badge (e.g. Sleeping / Archived / Pinned)
            Rectangle {
                visible: rowItem.itemBadges.length > 0 && String(rowItem.itemBadges[0]) !== "Active"
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: badgeLabel.implicitWidth + 10
                width: implicitWidth
                height: 18
                radius: 9
                color: Theme.fillMuted
                border.width: 1
                border.color: Theme.stroke

                Text {
                    id: badgeLabel
                    anchors.centerIn: parent
                    text: rowItem.itemBadges.length > 0 ? String(rowItem.itemBadges[0]) : ""
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall - 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }
            }

            // Space pill for open tabs
            Rectangle {
                visible: rowItem.itemKind === "tab" && rowItem.itemWorkspace.length > 0
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: Math.min(110, spacePillRow.implicitWidth + 12)
                width: implicitWidth
                height: 20
                radius: 10
                color: Theme.fillMuted
                border.width: 1
                border.color: Theme.stroke

                Row {
                    id: spacePillRow
                    anchors.centerIn: parent
                    spacing: 5

                    Rectangle {
                        width: 6
                        height: 6
                        radius: 3
                        anchors.verticalCenter: parent.verticalCenter
                        color: rowItem.itemAccent.length > 0 ? rowItem.itemAccent : Theme.workspaceAccent
                    }

                    Text {
                        width: Math.min(implicitWidth, 86)
                        text: rowItem.itemWorkspace
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall - 1
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                }
            }

            // Relative timestamp for history suggestions
            Text {
                visible: rowItem.itemRightHint.length > 0 && rowItem.itemShortcut.length === 0
                Layout.alignment: Qt.AlignVCenter
                text: rowItem.itemRightHint
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall - 1
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            // Shortcut keycap for actions
            SettingsKeyCaps {
                visible: rowItem.itemShortcut.length > 0
                Layout.alignment: Qt.AlignVCenter
                sequence: rowItem.itemShortcut
            }
        }

        MouseArea {
            id: rowMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onEntered: rowItem.hovered(rowItem.index)
            onPositionChanged: rowItem.hoverMoved(rowItem.index)
            onClicked: rowItem.triggered(rowItem.index)
        }
    }
}
