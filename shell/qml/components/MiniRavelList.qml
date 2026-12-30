pragma ComponentBehavior: Bound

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
    function openAt(item, byKeyboard) {
        keyboardRow = byKeyboard ? 0 : -1
        keyboardAction = 0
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

    // The list can be longer than the popup. Keep the selected row on
    // screen and expose the same controls that appear under the pointer.
    property int keyboardRow: -1
    property int keyboardAction: 0
    function select(row, action) {
        if (!rows.length)
            return
        var count = rows.length + (footer.visible ? 1 : 0)
        if (row !== keyboardRow && askingId >= 0 && (!rows[row] || rows[row].id !== askingId))
            askingId = -1
        keyboardRow = (row + count) % count
        keyboardAction = action
        if (keyboardRow < rows.length) {
            listView.currentIndex = keyboardRow
            listView.positionViewAtIndex(keyboardRow, ListView.Contain)
        }
        keyboardHost.forceActiveFocus()
    }

    function moveAction(delta) {
        if (keyboardRow < 0) {
            select(0, 0)
            return
        }
        if (askingId >= 0) {
            keyboardAction = keyboardAction === 1 ? 2 : 1
            return
        }
        var last = keyboardRow === rows.length ? 1 : 2
        if (keyboardAction + delta > last)
            select(keyboardRow + 1, 0)
        else if (keyboardAction + delta < 0)
            select(keyboardRow - 1, keyboardRow === 0 && footer.visible ? 1 : 2)
        else
            select(keyboardRow, keyboardAction + delta)
    }

    function activate() {
        if (keyboardRow < 0)
            select(0, 0)
        if (keyboardRow === rows.length && footer.visible) {
            if (keyboardAction === 0)
                openAll.clicked()
            else
                closeAll.clicked()
            return
        }
        if (rows[keyboardRow])
            activateRow(rows[keyboardRow].id, keyboardAction)
    }

    function activateRow(id, action) {
        if (askingId === id) {
            askingId = -1
            if (action === 2)
                miniRavels.closeThese([id], _hostWindow)
            else
                select(keyboardRow, 0)
        } else if (action === 2) {
            _close(id)
        } else {
            close()
            if (action === 1)
                miniRavels.openAsTab(id)
            else
                miniRavels.show(id)
        }
    }

    function _close(id) {
        if (list.miniRavels.inUse(id)) {
            list.askingId = id
            select(rows.findIndex(function(r) { return r.id === id }), 1)
        } else
            list.miniRavels.closeThese([id], list._hostWindow)
    }

    onPopupOpened: {
        if (keyboardRow >= 0)
            select(keyboardRow, 0)
        else
            keyboardHost.forceActiveFocus()
    }
    onHeightChanged: _place()
    onRowsChanged: {
        if (rows.length === 0)
            close()
        else if (_openIntent && keyboardRow >= 0) {
            const askingRow = rows.findIndex(function(r) { return r.id === askingId })
            if (askingRow >= 0)
                select(askingRow, keyboardAction)
            else {
                askingId = -1
                select(Math.min(keyboardRow, rows.length - 1), 0)
            }
        }
    }
    onClosed: {
        keyboardRow = -1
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
        property bool selected: false
        border.width: selected ? 1 : 0
        border.color: Theme.workspaceAccent
        Accessible.focused: selected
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
        id: keyboardHost
        Keys.onDownPressed: list.select(list.keyboardRow + 1, 0)
        Keys.onUpPressed: list.select(Math.max(0, list.keyboardRow) - 1, 0)
        Keys.onLeftPressed: list.moveAction(-1)
        Keys.onRightPressed: list.moveAction(1)
        Keys.onTabPressed: list.moveAction(1)
        Keys.onBacktabPressed: list.moveAction(-1)
        Keys.onSpacePressed: list.activate()
        Keys.onReturnPressed: list.activate()
        Keys.onEnterPressed: list.activate()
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
                readonly property bool selected: list.keyboardRow === index
                readonly property bool hovered: rowHover.hovered || selected
                border.width: selected && list.keyboardAction === 0 ? 1 : 0
                border.color: Theme.workspaceAccent
                Accessible.focused: selected && list.keyboardAction === 0
                Accessible.onPressAction: list.activateRow(miniId, 0)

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
                    onClicked: list.activateRow(row.miniId, 0)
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
                        text: row.asking ? qsTr("This page is in use") : qsTr("Kept open because it is in use")
                        color: Theme.settingsWarningTone
                    }

                    // The site, then whose logins it uses.
                    Row {
                        visible: !row.asking && !row.kept
                        spacing: 5

                        RowText {
                            text: String(row.modelData.site)
                            elide: Text.ElideLeft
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
                        selected: row.selected && list.keyboardAction === 1
                        objectName: "miniRavelRowOpenAsTab"
                        visible: row.hovered && !row.asking
                        text: qsTr("Open as tab")
                        onClicked: list.activateRow(row.miniId, 1)
                    }
                    IconButton {
                        active: row.selected && list.keyboardAction === 2
                        Accessible.role: Accessible.Button
                        Accessible.name: qsTr("Close")
                        Accessible.focused: active
                        Accessible.onPressAction: clicked()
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
                        selected: row.selected && list.keyboardAction === 1
                        objectName: "miniRavelRowKeep"
                        visible: row.asking
                        strong: true
                        text: qsTr("Keep")
                        onClicked: list.activateRow(row.miniId, 1)
                    }
                    RowButton {
                        selected: row.selected && list.keyboardAction === 2
                        objectName: "miniRavelRowCloseAnyway"
                        visible: row.asking
                        text: qsTr("Close")
                        onClicked: list.activateRow(row.miniId, 2)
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
                id: openAll
                selected: list.keyboardRow === list.rows.length && list.keyboardAction === 0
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
                id: closeAll
                selected: list.keyboardRow === list.rows.length && list.keyboardAction === 1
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
