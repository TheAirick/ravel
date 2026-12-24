import QtQuick
import QtQuick.Controls
import Ravel.Shell

// The list of open Mini Ravels (RAV-305), the last used first. MiniRavels.qml does what its rows ask.
GlassPopup {
    id: list

    property var miniRavels: null
    property bool inMiniRavel: false
    property int currentId: -1 // the row this list's own window is, if any
    readonly property var rows: miniRavels ? miniRavels.rows : []
    readonly property int rowHeight: 44
    readonly property int listHeight: Math.min(330, rows.length * rowHeight)
    property int askingId: -1 // "Close it anyway?" shows in this row
    property Item _anchor: null

    glassSize: "card"
    wantsFocus: _openIntent
    enabled: _openIntent
    padding: Theme.glassPad
    z: zPopover
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    transformOrigin: inMiniRavel ? Item.TopRight : Item.BottomLeft
    width: inMiniRavel ? 330 : 296 // as wide as the sidebar's rows
    height: 2 * padding + header.height + listHeight + (footer.visible ? footer.height : 0)

    // Above the sidebar's button, below the one in a Mini Ravel.
    function openAt(item) {
        list._anchor = item
        list.askingId = -1
        list.parent = Overlay.overlay || item.Window.contentItem
        list._place()
        list.open()
    }

    function _place() {
        if (!list._anchor || !list.parent)
            return
        var at = list._anchor.mapToItem(list.parent, 0, 0)
        var left = list.inMiniRavel ? at.x + list._anchor.width - list.width : at.x
        var top = list.inMiniRavel ? at.y + list._anchor.height + 6 : at.y - list.height - 6
        list.x = Math.round(Math.max(6, Math.min(left, list.parent.width - list.width - 6)))
        list.y = Math.round(Math.max(6, Math.min(top, list.parent.height - list.height - 6)))
        list.syncBackdropOffset()
    }

    function _close(id) {
        if (list.miniRavels.hasUnsentText(id))
            list.askingId = id
        else
            list.miniRavels.closeThese([id], list._hostWindow)
    }

    onHeightChanged: _place()
    onRowsChanged: {
        if (rows.length === 0)
            close()
    }
    onClosed: {
        askingId = -1
        if (miniRavels)
            miniRavels.keptIds = []
    }

    component RowText: Text {
        textFormat: Text.PlainText
        font.family: Theme.fontFamily
        font.pixelSize: 11
        font.hintingPreference: Font.PreferNoHinting
        color: Theme.textTertiary
        elide: Text.ElideRight
    }

    component RowButton: Rectangle {
        id: rowButton
        property string text: ""
        property bool strong: false
        signal clicked()
        width: label.implicitWidth + 14
        height: 22
        radius: Theme.radiusClose
        color: buttonMouse.pressed ? Theme.fillPressed
            : ((buttonMouse.containsMouse || strong) ? Theme.fillButtonHover : "transparent")
        Accessible.role: Accessible.Button
        Accessible.name: text
        Accessible.onPressAction: clicked()

        RowText {
            id: label
            anchors.centerIn: parent
            text: rowButton.text
            color: buttonMouse.containsMouse || rowButton.strong ? Theme.textPrimary : Theme.textSecondary
            font.weight: Theme.fontWeightMedium
        }
        MouseArea {
            id: buttonMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: rowButton.clicked()
        }
    }

    contentItem: Column {
        Item {
            id: header
            width: parent.width
            height: 28

            RowText {
                anchors.left: parent.left
                anchors.leftMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Mini Ravel")
                color: Theme.textPrimary
                font.pixelSize: 12
                font.weight: Theme.fontWeightSemiBold
            }
            RowText {
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("%1 open").arg(list.rows.length)
            }
        }

        ListView {
            id: listView
            objectName: "miniRavelListView"
            width: parent.width
            height: list.listHeight
            clip: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            model: list.rows

            delegate: Rectangle {
                id: row
                required property int index
                required property var modelData
                readonly property int miniId: Number(modelData.id)
                readonly property bool isThisOne: miniId === list.currentId
                readonly property bool asking: miniId === list.askingId
                readonly property bool kept: Boolean(list.miniRavels && list.miniRavels.keptIds.indexOf(miniId) >= 0)
                readonly property bool hovered: rowHover.hovered

                objectName: "miniRavelRow_" + miniId
                width: listView.width
                height: list.rowHeight
                radius: Theme.glassRowRadius
                color: rowMouse.pressed ? Theme.fillPressed : (hovered ? Theme.fillButtonHover : "transparent")

                Accessible.role: Accessible.ListItem
                Accessible.name: String(modelData.title)

                HoverHandler { id: rowHover }

                MouseArea {
                    id: rowMouse
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        list.close()
                        list.miniRavels.show(row.miniId)
                    }
                }

                TileFavicon {
                    id: icon
                    anchors.left: parent.left
                    anchors.leftMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    opacity: row.modelData.asleep ? 0.66 : 1
                    faviconSource: String(row.modelData.faviconSource || "")
                    title: String(row.modelData.title)
                }

                Column {
                    anchors.left: icon.right
                    anchors.leftMargin: 9
                    anchors.right: tools.visible ? tools.left : parent.right
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2
                    opacity: row.modelData.asleep ? 0.66 : 1

                    RowText {
                        width: parent.width
                        text: row.asking ? qsTr("Close it anyway?") : String(row.modelData.title)
                        color: Theme.textPrimary
                        font.pixelSize: 12
                        font.weight: Theme.fontWeightMedium
                    }

                    RowText {
                        width: parent.width
                        visible: row.asking || row.kept
                        objectName: "miniRavelRowNote"
                        text: row.asking ? qsTr("Text you haven't sent") : qsTr("Kept open: text you haven't sent")
                        color: Theme.settingsWarningTone
                    }

                    // The site, then whose logins it uses.
                    Row {
                        visible: !row.asking && !row.kept
                        spacing: 5

                        RowText {
                            text: String(row.modelData.site)
                            width: Math.min(implicitWidth, icon.parent.width * 0.45)
                        }
                        RowText { text: "\u00B7" }
                        Rectangle {
                            width: 6
                            height: 6
                            radius: 3
                            color: row.modelData.spaceAccent
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        RowText {
                            objectName: "miniRavelRowSpace"
                            text: String(row.modelData.spaceName)
                        }
                        WonderIcon {
                            visible: Boolean(row.modelData.ownLogins)
                            name: "lock"
                            opticalSize: 11
                            color: Theme.textTertiary
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                }

                Row {
                    id: tools
                    anchors.right: parent.right
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 4
                    visible: row.hovered || row.asking || row.isThisOne

                    RowText {
                        visible: row.isThisOne && !row.hovered && !row.asking
                        text: qsTr("This one")
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    RowButton {
                        objectName: "miniRavelRowOpenAsTab"
                        visible: row.hovered && !row.asking
                        text: qsTr("Open as tab")
                        onClicked: {
                            list.close()
                            list.miniRavels.openAsTab(row.miniId)
                        }
                    }
                    IconButton {
                        objectName: "miniRavelRowClose"
                        visible: row.hovered && !row.asking
                        width: 22
                        height: 22
                        buttonRadius: Theme.radiusClose
                        iconName: "close"
                        iconOpticalSize: 14
                        tooltipText: qsTr("Close")
                        onClicked: list._close(row.miniId)
                    }
                    RowButton {
                        objectName: "miniRavelRowKeep"
                        visible: row.asking
                        strong: true
                        text: qsTr("Keep")
                        onClicked: list.askingId = -1
                    }
                    RowButton {
                        objectName: "miniRavelRowCloseAnyway"
                        visible: row.asking
                        text: qsTr("Close")
                        onClicked: {
                            list.askingId = -1
                            list.miniRavels.closeThese([row.miniId], list._hostWindow)
                        }
                    }
                }
            }
        }

        Item {
            id: footer
            width: parent.width
            height: 38
            visible: list.rows.length > 1

            Rectangle {
                width: parent.width
                height: 1
                y: 4
                color: Theme.glassDivider
            }
            RowButton {
                objectName: "miniRavelsOpenAsTabs"
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 2
                height: 26
                text: list.currentId >= 0 ? qsTr("Open others as tabs") : qsTr("Open all as tabs")
                onClicked: {
                    list.close()
                    list.miniRavels.openAllAsTabs(list.currentId, list._hostWindow)
                }
            }
            RowButton {
                objectName: "miniRavelsClose"
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 2
                height: 26
                text: list.currentId >= 0 ? qsTr("Close others") : qsTr("Close all")
                onClicked: list.miniRavels.closeAll(list.currentId, list._hostWindow)
            }
        }
    }
}
