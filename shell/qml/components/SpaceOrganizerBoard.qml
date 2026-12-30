import "DisplayText.js" as DisplayText
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// One overlay over the live canvas. WorkspacesModel is also the source of the
// Space dots, including their visibility rules and move notifications.
FocusScope {
    id: board
    objectName: "spaceOrganizerBoard"
    property var tabManager
    property bool closing: false
    property Item sidebarItem
    property Item canvas
    property bool sidebarHidden
    signal closeRequested()
    signal toggleSidebarRequested()

    readonly property string filterText: filter.text.trim()
    readonly property var drag: sidebarItem ? sidebarItem.dragModel : null
    readonly property real pad: Theme.sidebarPadX * 2
    readonly property real stride: Math.min(Theme.organizerWidth, Math.max(Theme.rowH, width - pad * 2)) + Theme.popoutSectionGap
    readonly property int cardCount: Math.max(0, spaces.count - (sidebarHidden ? 0 : 1))
    readonly property var current: {
        // Re-evaluate when an existing delegate moves, too.
        for (let i = 0; i < cards.count; ++i) {
            let slot = cards.itemAt(i)
            if (slot && slot.isActive)
                return slot
        }
        return null
    }
    readonly property bool hasOpenOverlay: pending !== null || headerSource !== "" || menusOpen
    readonly property bool menusOpen: {
        for (let i = 0; i < cards.count; ++i) {
            let slot = cards.itemAt(i)
            if (slot && slot.item && slot.item.hasOpenOverlay)
                return true
        }
        return false
    }
    property var pending: null
    property string headerSource: ""
    property string headerTarget: ""
    property point headerPoint
    readonly property bool panning: pan.pressed
    readonly property real cardTop: track.y + pad
    readonly property real scrollOffset: track.contentX
    readonly property real maxScroll: Math.max(0, track.contentWidth - track.width)
    onSidebarHiddenChanged: track.contentX = 0
    onMaxScrollChanged: track.contentX = Math.min(track.contentX, maxScroll)
    clip: true

    function closePopovers() {
        pending = null
        cancelHeader()
        for (let i = 0; i < cards.count; ++i) {
            let slot = cards.itemAt(i)
            if (slot && slot.item)
                slot.item.closePopovers()
        }
    }

    function askMove(kind, id, ws, opts, pre) {
        pending = { kind, id, ws, opts, pre }
        cancel.forceActiveFocus()
    }

    function confirmMove() {
        let move = pending
        pending = null
        if (!move || !sidebarItem)
            return
        // Ask again if the destination, login settings or group changed.
        let pre = tabManager.checkMoveToWorkspace(move.kind, move.id, move.ws)
        let same = pre.needsConfirm && pre.fromJar === move.pre.fromJar && pre.toJar === move.pre.toJar
            && pre.destName === move.pre.destName && pre.tabCount === move.pre.tabCount
            && pre.destOwnLogins === move.pre.destOwnLogins && pre.sourceWorkspaceId === move.pre.sourceWorkspaceId
            && pre.memberIds.join(",") === move.pre.memberIds.join(",")
        if (!pre.ok || same)
            sidebarItem.requestMove(move.kind, move.id, move.ws, board, move.opts, null, same)
        else if (pre.needsConfirm)
            askMove(move.kind, move.id, move.ws, move.opts, pre)
    }

    function cardFor(ws) {
        for (let i = 0; i < cards.count; ++i) {
            let slot = cards.itemAt(i)
            if (slot && slot.workspaceId === ws)
                return slot.item
        }
        return null
    }

    function cardAt(gx, gy) {
        if (!track.contains(track.mapFromGlobal(gx, gy)))
            return null
        for (let i = 0; i < cards.count; ++i) {
            let slot = cards.itemAt(i)
            if (slot && slot.item && slot.contains(slot.mapFromGlobal(gx, gy)))
                return slot.item
        }
        return null
    }

    function updateHeader(gx, gy) {
        headerPoint = board.mapFromGlobal(gx, gy)
        let card = cardAt(gx, gy)
        headerTarget = card ? card.workspaceId : (!sidebarHidden && sidebarItem
            && sidebarItem.contains(sidebarItem.mapFromGlobal(gx, gy)) ? tabManager.activeWorkspaceId : "")
    }

    function cancelHeader() {
        headerSource = ""
        headerTarget = ""
    }

    function dropHeader(gx, gy) {
        updateHeader(gx, gy)
        let from = headerSource
        let to = headerTarget
        cancelHeader()
        if (from && to && from !== to)
            tabManager.moveWorkspace(from, tabManager.workspaceVisibleIndex(to))
    }

    function scrollBy(dx) {
        track.contentX = Math.max(0, Math.min(maxScroll, track.contentX + dx))
    }

    // Carry a held tab or header beyond the initially visible cards.
    FrameAnimation {
        running: board.maxScroll > 0 && (board.headerSource !== "" || Boolean(board.drag && board.drag.active))
        onTriggered: {
            let header = board.headerSource !== ""
            let p = header ? board.headerPoint : board.mapFromGlobal(board.drag.lastGlobalX, board.drag.lastGlobalY)
            if (!track.contains(track.mapFromItem(board, p.x, p.y)))
                return
            let edge = Theme.rowH
            let step = Math.min(0, p.x - edge) + Math.max(0, p.x - board.width + edge)
            let before = track.contentX
            board.scrollBy(step * frameTime * 16)
            if (track.contentX === before)
                return
            let g = board.mapToGlobal(p.x, p.y)
            if (header)
                board.updateHeader(g.x, g.y)
            else
                board.sidebarItem.updateDragPosition(g.x, g.y)
        }
    }

    component Caption: Text {
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        textFormat: Text.PlainText
        elide: Text.ElideRight
    }

    component Action: Rectangle {
        id: action
        property string label: ""
        property string glyph: ""
        property string shortcut: ""
        property bool warn: false
        signal clicked()
        implicitHeight: Theme.utilityRowH
        implicitWidth: Math.max(implicitHeight, contents.implicitWidth + Theme.popoutPad * 2)
        radius: Theme.radiusButton
        color: hit.pressed ? Theme.fillPressed : hit.containsMouse ? Theme.fillButtonHover
            : warn ? Theme.settingsWarningFill : Theme.fillHover
        border.width: Theme.borderWidth
        border.color: activeFocus ? Theme.focusRing : warn ? Theme.settingsWarningStroke : Theme.stroke
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: label
        Accessible.onPressAction: clicked()
        Keys.onReturnPressed: function(event) { if (!event.isAutoRepeat) clicked() }
        Keys.onSpacePressed: function(event) { if (!event.isAutoRepeat) clicked() }
        Row {
            id: contents
            anchors.centerIn: parent
            spacing: Theme.stackGap
            WonderIcon {
                anchors.verticalCenter: parent.verticalCenter
                visible: action.glyph !== ""
                name: action.glyph
                opticalSize: Theme.favicon
            }
            Caption {
                anchors.verticalCenter: parent.verticalCenter
                text: action.label
                color: Theme.textPrimary
                font.weight: Theme.fontWeightSemiBold
                font.pixelSize: Theme.fontBody
            }
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                visible: action.shortcut !== ""
                color: Theme.fillButtonHover
                radius: Theme.radiusClose
                implicitWidth: key.implicitWidth + Theme.stackGap * 2
                implicitHeight: key.implicitHeight + Theme.rowGap
                Caption { id: key; anchors.centerIn: parent; text: action.shortcut }
            }
        }
        MouseArea {
            id: hit
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: action.clicked()
        }
    }

    WorkspacesModel { id: spaces; tabManager: board.tabManager }

    GlassBackground {
        id: glass
        anchors.fill: parent
        sourceItem: board.canvas
        showShadow: false
        radius: board.canvas ? board.canvas.cornerRadius : Theme.canvasRadius
    }
    // Consume clicks and wheel events before they reach the page underneath.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = true
        onPressed: board.forceActiveFocus()
    }

    Item {
        id: content
        anchors.fill: parent
        RowLayout {
            id: topBar
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: board.pad }
            spacing: Theme.sidebarPadX
            WonderIcon {
                name: "layout-grid"
                opticalSize: Theme.favicon
                color: Theme.workspaceAccent
                visible: topBar.width > Theme.organizerWidth * 2
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: Theme.rowGap
                visible: topBar.width > Theme.organizerWidth + Theme.rowH * 3
                Caption {
                    Layout.fillWidth: true
                    text: qsTr("Organize Spaces")
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightSemiBold
                    color: Theme.textPrimary
                }
                Caption {
                    Layout.fillWidth: true
                    visible: topBar.width > Theme.organizerWidth * 3
                    text: qsTr("Drag tabs between Spaces · Drag headers to reorder")
                }
            }
            Rectangle {
                Layout.preferredWidth: Theme.organizerFilterWidth
                Layout.fillWidth: topBar.width <= Theme.organizerWidth + Theme.rowH * 3
                implicitHeight: Theme.utilityRowH
                radius: Theme.radiusButton
                color: Theme.fillHover
                border.width: Theme.borderWidth
                border.color: filter.activeFocus ? Theme.focusRing : Theme.stroke
                WonderIcon {
                    id: magnifier
                    name: "search"
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.sidebarPadX
                    anchors.verticalCenter: parent.verticalCenter
                    opticalSize: Theme.favicon
                    color: Theme.iconMuted
                }
                TextInput {
                    id: filter
                    objectName: "organizerFilter"
                    anchors { left: magnifier.right; right: parent.right; verticalCenter: parent.verticalCenter; margins: Theme.sidebarPadX }
                    clip: true
                    selectByMouse: true
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    Accessible.name: qsTr("Filter tabs")
                    Caption {
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Filter tabs…")
                        font: filter.font
                        visible: !filter.text && !filter.preeditText
                    }
                }
            }
            Action {
                objectName: "organizerToggleSidebar"
                glyph: "sidebar"
                Accessible.name: board.sidebarHidden ? qsTr("Show sidebar") : qsTr("Hide sidebar")
                onClicked: board.toggleSidebarRequested()
            }
            Action {
                objectName: "organizerDone"
                label: qsTr("Done")
                shortcut: topBar.width > Theme.organizerWidth * 2 ? qsTr("Esc") : ""
                onClicked: board.closeRequested()
            }
        }
        Rectangle {
            anchors { top: topBar.bottom; topMargin: Theme.popoutPad; left: parent.left; right: parent.right }
            height: Theme.borderWidth
            color: Theme.glassDivider
        }
        Flickable {
            id: track
            objectName: "organizerTrack"
            anchors { top: topBar.bottom; topMargin: Theme.popoutPad; bottom: status.top; left: parent.left; right: parent.right }
            clip: true
            interactive: false
            contentWidth: board.pad * 2 + (board.cardCount + 1) * board.stride - Theme.popoutSectionGap
            contentHeight: height
            boundsBehavior: Flickable.StopAtBounds
            MouseArea {
                id: pan
                objectName: "organizerPan"
                width: Math.max(track.width, track.contentWidth)
                height: track.height
                property real startX
                property real startOffset
                cursorShape: !board.maxScroll ? Qt.ArrowCursor : pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                preventStealing: true
                onPressed: mouse => {
                    startX = mapToItem(track, mouse.x, mouse.y).x
                    startOffset = track.contentX
                    board.forceActiveFocus()
                }
                onPositionChanged: mouse => {
                    if (pressed)
                        track.contentX = Math.max(0, Math.min(board.maxScroll, startOffset + startX - mapToItem(track, mouse.x, mouse.y).x))
                }
            }
            Repeater {
                id: cards
                model: spaces
                delegate: Loader {
                    id: slot
                    required property int index
                    required property string workspaceId
                    required property string name
                    required property string icon
                    required property color accent
                    required property int tabCount
                    required property bool isActive
                    required property bool isSandboxed
                    required property bool isAutomation
                    readonly property int position: isActive ? 0 : index + (board.sidebarHidden ? 1 : 0)
                        - (board.current && index > board.current.index ? 1 : 0)
                    active: !isActive || board.sidebarHidden
                    x: board.pad + position * board.stride
                    y: board.pad
                    width: board.stride - Theme.popoutSectionGap
                    height: Math.max(0, track.height - board.pad * 2)
                    sourceComponent: SpaceOrganizerColumn {
                        board: slot.boardRoot
                        space: slot
                    }
                    readonly property Item boardRoot: board
                }
            }
            Rectangle {
                id: create
                objectName: "organizerNewSpaceButton"
                x: board.pad + board.cardCount * board.stride
                y: board.pad
                width: board.stride - Theme.popoutSectionGap
                height: Math.max(0, track.height - board.pad * 2)
                radius: Theme.popoutRadius
                color: addHover.hovered ? Theme.fillHover : Theme.settingsRowHover
                border.width: Theme.borderWidth
                border.color: Theme.stroke
                HoverHandler { id: addHover }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: board.sidebarItem.openNewSpacePopover(create)
                }
                Action {
                    anchors.centerIn: parent
                    glyph: "plus"
                    label: qsTr("New Space")
                    onClicked: board.sidebarItem.openNewSpacePopover(create)
                }
            }
            ScrollBar.horizontal: ScrollBar {
                id: rail
                objectName: "organizerScrollBar"
                parent: status
                anchors.left: parent.left
                anchors.leftMargin: board.pad
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(Theme.organizerFilterWidth, parent.width / 3)
                policy: board.maxScroll > 0 ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                contentItem: Rectangle { radius: height / 2; color: rail.pressed ? Theme.iconPrimary : Theme.iconMuted }
                background: Rectangle { radius: height / 2; color: Theme.fillHover }
                implicitHeight: Theme.stackGap
            }
        }
        MouseArea {
            anchors.fill: track
            acceptedButtons: Qt.NoButton
            onWheel: wheel => {
                let dx = wheel.pixelDelta.x || wheel.angleDelta.x
                let dy = wheel.pixelDelta.y || wheel.angleDelta.y
                let side = Math.abs(dx) > Math.abs(dy)
                let delta = side ? dx : dy
                let point = mapToGlobal(wheel.x, wheel.y)
                let card = board.cardAt(point.x, point.y)
                if (!side && card && card.list.listOverflows && !(wheel.modifiers & Qt.ShiftModifier)) {
                    wheel.accepted = false
                    return
                }
                board.scrollBy(-(side ? wheel.pixelDelta.x : wheel.pixelDelta.y) || -delta * board.stride / 360)
                wheel.accepted = true
            }
        }
        Repeater {
            model: 2
            delegate: Rectangle {
                required property int index
                width: Theme.rowH
                height: track.height
                x: index ? board.width - width : 0
                y: track.y
                visible: index ? track.contentX < board.maxScroll : track.contentX > 0
                rotation: index ? 180 : 0
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: Theme.glassTintColor }
                    GradientStop { position: 1; color: "transparent" }
                }
            }
        }
        Item {
            id: status
            anchors { bottom: parent.bottom; left: parent.left; right: parent.right }
            height: Theme.rowH
            Rectangle { width: parent.width; height: Theme.borderWidth; color: Theme.glassDivider }
            Caption {
                anchors { left: parent.left; leftMargin: board.pad + rail.width + Theme.popoutPad; right: count.left; verticalCenter: parent.verticalCenter }
                text: qsTr("Drag empty space or scroll to pan")
                visible: board.maxScroll > 0 && width > implicitWidth
            }
            Caption {
                id: count
                anchors { right: parent.right; rightMargin: board.pad; verticalCenter: parent.verticalCenter }
                text: (spaces.count === 1 ? qsTr("1 Space") : qsTr("%1 Spaces").arg(spaces.count))
                    + (status.width > Theme.organizerWidth * 2 ? "   ·   Ctrl+Shift+O" : "")
            }
        }
    }

    DragGhost {
        active: board.headerSource !== ""
        title: active ? board.tabManager.workspaceNameForId(board.headerSource) : ""
        pointerX: board.headerPoint.x
        pointerY: board.headerPoint.y
    }

    // The approval belongs to this board, so closing it drops the payload too.
    Item {
        id: bar
        objectName: "organizerConfirmBar"
        visible: board.pending !== null
        anchors { bottom: parent.bottom; left: parent.left; right: parent.right; margins: board.pad }
        height: confirmGrid.implicitHeight + board.pad * 2
        GlassBackground {
            anchors.fill: parent
            size: "panel"
            sourceItem: content
            sourceOffsetX: bar.x
            sourceOffsetY: bar.y
        }
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }
        GridLayout {
            id: confirmGrid
            anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; margins: board.pad }
            columns: width > Theme.organizerWidth * 2 ? 2 : 1
            columnSpacing: Theme.popoutPad
            rowSpacing: Theme.popoutPad
            RowLayout {
                Layout.fillWidth: true
                WonderIcon { name: "lock"; color: Theme.settingsWarningTone; opticalSize: Theme.favicon }
                Caption {
                    objectName: "organizerConfirmText"
                    Layout.fillWidth: true
                    font.pixelSize: Theme.fontBody
                    color: Theme.textPrimary
                    wrapMode: Text.Wrap
                    maximumLineCount: 5
                    text: {
                        if (!board.pending)
                            return ""
                        let pre = board.pending.pre
                        if (pre.destOwnLogins)
                            return pre.tabCount === 1
                                ? qsTr("%1 has its own logins for assistants. This tab will reopen signed out of your personal accounts.").arg(pre.destName)
                                : DisplayText.format(qsTr("%1 has its own logins for assistants. These %2 tabs will reopen signed out of your personal accounts."), pre.destName, pre.tabCount)
                        if (pre.destSandboxed)
                            return pre.tabCount === 1
                                ? qsTr("This tab will reopen in %1 without your personal logins or cookies. It won’t load until you open it.").arg(pre.destName)
                                : DisplayText.format(qsTr("These %1 tabs will reopen in %2 without your personal logins or cookies. Nothing loads until you open them."), pre.tabCount, pre.destName)
                        return pre.tabCount === 1
                            ? qsTr("This tab will reopen in %1 with your normal logins. Its separate logins stay behind.").arg(pre.destName)
                            : DisplayText.format(qsTr("These %1 tabs will reopen in %2 with your normal logins. Their separate logins stay behind."), pre.tabCount, pre.destName)
                    }
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: Theme.stackGap
                Action {
                    id: cancel
                    objectName: "organizerCancel"
                    label: qsTr("Cancel")
                    onClicked: board.pending = null
                }
                Action {
                    objectName: "organizerApprove"
                    label: qsTr("Move & reopen")
                    warn: true
                    onClicked: board.confirmMove()
                }
            }
        }
    }
}
