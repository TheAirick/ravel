import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import Ravel.Shell

Item {
    id: column
    required property Item board
    required property var space
    readonly property Item sidebarItem: board.sidebarItem
    readonly property string workspaceId: space.workspaceId
    property bool revealed: false
    readonly property bool privateColumn: space.isSandboxed || space.isAutomation
    readonly property bool concealed: privateColumn && !revealed
        && !board.tabManager.privateContext
    onWorkspaceIdChanged: revealed = false
    onVisibleChanged: if (!visible) revealed = false
    Connections {
        target: column.board.tabManager
        function onPrivateSessionReset() { column.revealed = false }
        function onActiveWorkspaceChanged() { column.revealed = false }
    }
    readonly property Item list: tabs
    readonly property bool hasOpenOverlay: tabs.hasOpenOverlay || essentials.hasOpenMenu
    readonly property bool targeted: Boolean(board.drag && board.drag.active && board.drag.targetListKey === tabs.listKey)
    readonly property bool warning: targeted && board.drag.crossState === "confirm"
    objectName: "organizerCard_" + workspaceId

    function closePopovers() {
        tabs.closeContextMenus()
        essentials.closeContextMenu()
    }

    GlassBackground {
        anchors.fill: parent
        radius: Theme.popoutRadius
        sourceItem: column.board.canvas
        // The canvas is underneath the board. Track its sampled region when panning.
        sourceOffsetX: column.space.x - column.board.scrollOffset
        sourceOffsetY: column.board.cardTop
        shadowOpacity: 0.55
        active: column.visible && sourceOffsetX < column.board.width && sourceOffsetX + width > 0
    }
    Rectangle {
        anchors.fill: parent
        radius: Theme.popoutRadius
        color: Theme.withA(column.space.accent, column.targeted ? 0.09 : 0.025)
        border.width: Theme.borderWidth
        border.color: column.targeted || column.board.headerTarget === column.workspaceId ? column.space.accent : Theme.stroke
    }
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.borderWidth
        spacing: Theme.stackGap
        SpaceOrganizerHeader {
            Layout.fillWidth: true
            space: column.space
            board: column.board
        }
        EssentialsGrid {
            id: essentials
            visible: !column.privateColumn
            Layout.fillWidth: true
            Layout.leftMargin: Theme.sidebarPadX
            Layout.rightMargin: Theme.sidebarPadX
            tabManager: column.board.closing ? null : column.board.tabManager
            tabFilter: column.board.filterText
            onEssentialDragStarted: (slot, tid, sid, stack, title, fav, gx, gy) =>
                column.sidebarItem.beginDrag("essential", slot, tid, false, stack, sid, title, fav, gx, gy)
            onEssentialDragMoved: (gx, gy) => column.sidebarItem.updateDragPosition(gx, gy)
            onEssentialDragEnded: (gx, gy) => column.sidebarItem.finishDrag(gx, gy)
            onMoveSpaceRequested: (kind, id, ws, anchor, opts) => column.sidebarItem.requestMove(kind, id, ws, anchor, opts)
            onOpenStackPopoverRequested: (sid, anchor) => column.sidebarItem.showBoardStack(sid, anchor.stackName, anchor, false)
            onRenameStackPopoverRequested: (sid, anchor) => column.sidebarItem.showBoardStack(sid, anchor.stackName, anchor, true)
            onCloseStackPopoverRequested: column.sidebarItem.closeBoardStack()
        }
        Button {
            visible: column.concealed
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Show private tabs")
            onClicked: column.revealed = true
        }
        SidebarList {
            id: tabs
            visible: !column.concealed
            Accessible.ignored: column.concealed
            objectName: "organizerList_" + column.workspaceId
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: Theme.sidebarPadX
            Layout.rightMargin: Theme.sidebarPadX
            tabManager: column.board.tabManager
            modelPaused: column.board.closing
            workspaceId: column.workspaceId
            organizerMode: true
            modelObjectName: "organizerListModel_" + column.workspaceId
            accentOverride: column.space.accent
            dragModel: column.board.drag
            listKey: "board:" + workspaceId
            tabFilter: column.board.filterText
            onOpenStackPopoverRequested: (sid, name, anchor) => column.sidebarItem.showBoardStack(sid, name, anchor, false)
            onRenameStackPopoverRequested: (sid, name, anchor) => column.sidebarItem.showBoardStack(sid, name, anchor, true)
            onCloseStackPopoverRequested: column.sidebarItem.closeBoardStack()
            onMoveSpaceRequested: function(kind, id, wsId, anchor, opts) {
                if (column.sidebarItem && column.sidebarItem.requestMove)
                    column.sidebarItem.requestMove(kind, id, wsId, anchor, opts)
            }
            onRowDragStarted: function(tid, pinned, stacked, sid, ttl, fav, gx, gy) {
                if (column.sidebarItem && column.sidebarItem.beginDragFromList)
                    column.sidebarItem.beginDragFromList(listKey, "row", -1, tid, pinned, stacked, sid, ttl, fav, gx, gy, false)
            }
            onTileDragStarted: function(tid, pinned, stacked, sid, ttl, fav, gx, gy) {
                if (column.sidebarItem && column.sidebarItem.beginDragFromList)
                    column.sidebarItem.beginDragFromList(listKey, "row", -1, tid, pinned, stacked, sid, ttl, fav, gx, gy, true)
            }
            onSplitRowDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                if (column.sidebarItem && column.sidebarItem.beginSplitDragFromList)
                    column.sidebarItem.beginSplitDragFromList(listKey, sgId, leadId, pinned, ttl, fav, gx, gy, false)
            }
            onSplitTileDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                if (column.sidebarItem && column.sidebarItem.beginSplitDragFromList)
                    column.sidebarItem.beginSplitDragFromList(listKey, sgId, leadId, pinned, ttl, fav, gx, gy, true)
            }
            onGroupDragStarted: function(gid, pinned, ttl, gColor, count, gx, gy) {
                if (column.sidebarItem && column.sidebarItem.beginGroupDrag)
                    column.sidebarItem.beginGroupDrag(listKey, gid, pinned, ttl, gColor, count, gx, gy)
            }
            onRowDragMoved: function(gx, gy) {
                if (column.sidebarItem && column.sidebarItem.updateDragPosition)
                    column.sidebarItem.updateDragPosition(gx, gy)
            }
            onRowDragEnded: function(gx, gy) {
                if (column.sidebarItem && column.sidebarItem.finishDrag)
                    column.sidebarItem.finishDrag(gx, gy)
            }
        }

        Rectangle {
            Layout.fillWidth: true
            height: Theme.borderWidth
            color: Theme.glassDivider
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.popoutPad
            Layout.rightMargin: Theme.popoutPad
            Layout.bottomMargin: Theme.stackGap
            Text {
                Layout.fillWidth: true
                text: column.space.tabCount === 1 ? qsTr("1 tab") : qsTr("%1 tabs").arg(column.space.tabCount)
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                elide: Text.ElideRight
            }
            Text {
                visible: !column.space.isActive
                text: qsTr("Switch here")
                color: switchMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                MouseArea {
                    id: switchMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: column.board.tabManager.switchWorkspace(column.workspaceId)
                }
            }
        }
    }
    Text {
        anchors.centerIn: parent
        visible: tabs.rowCount <= 1
        text: column.board.filterText ? qsTr("No matching tabs") : qsTr("Drop tabs or folders here")
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
    }
    Rectangle {
        objectName: "organizerWarningBorder"
        anchors.fill: parent
        visible: column.warning
        radius: Theme.popoutRadius
        color: Theme.settingsWarningFill
        border.width: Theme.borderWidth * 2
        border.color: Theme.settingsWarningTone
    }
}
