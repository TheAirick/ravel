import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Side-by-side Space Organizer companion column (RAV-47 §4.2–§4.5).
// Loaded lazily via ChromeHost.organizerLoader ONLY while open or closing (zero idle overhead).
Item {
    id: column

    property var tabManager: null
    property Item sidebarItem: null
    property string workspaceId: ""
    property bool isRightSidebar: false
    property bool open: false

    readonly property Item list: organizerSidebarList
    readonly property var dragModel: sidebarItem ? sidebarItem.dragModel : null
    readonly property bool hasOpenOverlay: spacePickerMenu.visible
        || spacePickerMenu.hasOpenSubmenu
        || organizerSidebarList.hasOpenOverlay
    readonly property bool hasEnoughSpaces: tabManager ? (tabManager.nonAutomationWorkspaceCount() >= 2) : false
    readonly property bool isEmptySpace: hasEnoughSpaces && workspaceId.length > 0 && organizerSidebarList.rowCount <= 1
    readonly property string spaceName: (tabManager && workspaceId.length > 0)
        ? String(tabManager.workspaceNameForId(workspaceId) || "")
        : ""
    readonly property color spaceAccent: (tabManager && workspaceId.length > 0)
        ? tabManager.workspaceAccentForId(workspaceId)
        : Theme.workspaceAccent
    readonly property bool isSandboxed: (tabManager && workspaceId.length > 0)
        ? Boolean(tabManager.isWorkspaceSandboxed(workspaceId))
        : false
    readonly property bool jarDiffersFromActive: (tabManager && workspaceId.length > 0)
        ? (tabManager.sessionJarForWorkspace(workspaceId) !== tabManager.sessionJarForWorkspace(tabManager.activeWorkspaceId))
        : false
    readonly property bool dragTargetingThis: Boolean(dragModel && dragModel.active && dragModel.targetListKey === "organizer")
    readonly property bool showWarningBorder: dragTargetingThis && String(dragModel.crossState || "") === "confirm"
    readonly property bool showBlockedChip: dragTargetingThis && String(dragModel.crossState || "") === "blocked"

    signal closeRequested()
    signal workspaceSelected(string workspaceId)
    signal newSpaceRequested()
    signal focusWebViewRequested()
    signal workspaceMissingDetected()

    function closePopovers() {
        if (spacePickerMenu.visible)
            spacePickerMenu.close()
        organizerSidebarList.closeContextMenus()
    }

    function openSpacePicker() {
        if (!column.tabManager)
            return
        var activeId = String(column.tabManager.activeWorkspaceId || "")
        var items = []
        for (var i = 0; i < pickerWorkspacesModel.count; ++i) {
            var mi = pickerWorkspacesModel.index(i, 0)
            var wid = String(pickerWorkspacesModel.data(mi, WorkspacesModel.WorkspaceIdRole) || "")
            var isAuto = Boolean(pickerWorkspacesModel.data(mi, WorkspacesModel.IsAutomationRole))
            if (wid.length === 0 || wid === activeId || isAuto)
                continue
            var wname = String(pickerWorkspacesModel.data(mi, WorkspacesModel.NameRole) || wid)
            var wicon = String(pickerWorkspacesModel.data(mi, WorkspacesModel.IconRole) || "")
            var waccent = pickerWorkspacesModel.data(mi, WorkspacesModel.AccentRole)
            var wsb = Boolean(pickerWorkspacesModel.data(mi, WorkspacesModel.IsSandboxedRole))
            items.push({
                id: "org-space:" + wid,
                label: wname,
                dotColor: waccent,
                icon: wicon.length > 0 ? wicon : undefined,
                checked: wid === column.workspaceId,
                shortcut: wsb ? qsTr("Sandboxed") : ""
            })
        }
        if (items.length > 0)
            items.push({ separator: true })
        items.push({ id: "new-space", label: qsTr("New Space\u2026") })
        spacePickerMenu.menuItems = items
        spacePickerMenu.openAt(spacePillBtn, 0, spacePillBtn.height + 4)
    }

    onShowWarningBorderChanged: {
        if (showWarningBorder && Motion.scale > 0.0 && jarChip.visible)
            jarChipPulseAnim.restart()
    }

    WorkspacesModel {
        id: pickerWorkspacesModel
        tabManager: column.tabManager
    }

    // 1px hairline gutter on the sidebar-facing edge (§4.3)
    Rectangle {
        objectName: "organizerGutter"
        x: column.isRightSidebar ? (parent.width - 1) : 0
        y: Theme.sidebarPadTop
        width: 1
        height: Math.max(0, parent.height - Theme.sidebarPadTop - Theme.sidebarPadBottom)
        color: Theme.inkA(0.06)
        enabled: false
    }

    // 1px warning inset border while dragging across cookie jars (§4.6)
    Rectangle {
        id: warningBorder
        objectName: "organizerWarningBorder"
        anchors.fill: parent
        anchors.margins: 2
        radius: Theme.radiusControl
        color: "transparent"
        border.width: 1
        border.color: Theme.settingsWarningStroke
        opacity: column.showWarningBorder ? 1.0 : 0.0
        visible: opacity > 0.01
        z: 5
        enabled: false

        Behavior on opacity {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    // Content fade wrapper: 0->1 after 90ms delay on open; 1->0 over Motion.fast on close; instant under reducedMotion (§4.3)
    Item {
        id: contentHost
        anchors.fill: parent
        anchors.leftMargin: Theme.sidebarPadX
        anchors.rightMargin: Theme.sidebarPadX
        anchors.topMargin: Theme.sidebarPadTop
        anchors.bottomMargin: Theme.sidebarPadBottom
        opacity: (Motion.scale === 0.0) ? (column.open ? 1.0 : 0.0) : 0.0

        SequentialAnimation {
            id: fadeInAnim
            PauseAnimation { duration: Motion.ms(90) }
            OpacityAnimator {
                target: contentHost
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        OpacityAnimator {
            id: fadeOutAnim
            target: contentHost
            to: 0.0
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }

        function syncFade() {
            fadeInAnim.stop()
            fadeOutAnim.stop()
            if (Motion.scale === 0.0) {
                contentHost.opacity = column.open ? 1.0 : 0.0
                return
            }
            if (column.open)
                fadeInAnim.restart()
            else
                fadeOutAnim.restart()
        }

        Component.onCompleted: syncFade()

        Connections {
            target: column
            function onOpenChanged() {
                contentHost.syncFade()
            }
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: Theme.stackGap

            // Organizer Header (36px = Theme.rowH + 2, §4.4)
            Item {
                id: organizerHeader
                objectName: "organizerHeader"
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.rowH + 2

                RowLayout {
                    anchors.fill: parent
                    spacing: 4

                    // Space pill + dropdown picker
                    Rectangle {
                        id: spacePillBtn
                        objectName: "organizerSpacePill"
                        Layout.fillWidth: true
                        Layout.preferredHeight: Theme.rowH - 2
                        Layout.alignment: Qt.AlignVCenter
                        radius: Theme.radiusButton
                        color: pillMouse.pressed
                            ? Theme.fillPressed
                            : ((pillMouse.containsMouse || spacePickerMenu.visible) ? Theme.fillButtonHover : "transparent")
                        visible: column.hasEnoughSpaces

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 6
                            spacing: 6

                            Rectangle {
                                width: 8
                                height: 8
                                radius: 4
                                color: column.spaceAccent
                                Layout.alignment: Qt.AlignVCenter
                            }

                            Text {
                                Layout.fillWidth: true
                                text: column.spaceName.length > 0 ? column.spaceName : qsTr("Spaces")
                                textFormat: Text.PlainText
                                color: Theme.textPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                                elide: Text.ElideRight
                                Layout.alignment: Qt.AlignVCenter
                            }

                            WonderIcon {
                                name: "chevron-down"
                                opticalSize: 14
                                color: Theme.iconSecondary
                                Layout.alignment: Qt.AlignVCenter
                            }
                        }

                        MouseArea {
                            id: pillMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (spacePickerMenu.visible)
                                    spacePickerMenu.close()
                                else
                                    column.openSpacePicker()
                            }
                        }
                    }

                    // Fallback title when <2 Spaces exist
                    Text {
                        visible: !column.hasEnoughSpaces
                        Layout.fillWidth: true
                        Layout.leftMargin: 6
                        text: qsTr("Organize Spaces")
                        textFormat: Text.PlainText
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                        Layout.alignment: Qt.AlignVCenter
                    }

                    // Jar / blocked chip (§4.4 & §4.6)
                    Rectangle {
                        id: jarChip
                        objectName: "organizerJarChip"
                        visible: column.showBlockedChip || (column.hasEnoughSpaces && column.jarDiffersFromActive)
                        Layout.preferredWidth: chipInner.implicitWidth + 10
                        Layout.preferredHeight: 20
                        Layout.alignment: Qt.AlignVCenter
                        radius: 5
                        color: column.showBlockedChip ? Theme.settingsDangerFill : Theme.settingsWarningFill
                        border.width: 1
                        border.color: column.showBlockedChip ? Theme.settingsDangerStroke : Theme.settingsWarningStroke

                        SequentialAnimation {
                            id: jarChipPulseAnim
                            ScaleAnimator {
                                target: jarChip
                                from: 1.0
                                to: 1.08
                                duration: Math.max(1, Math.round(Motion.quick * 0.5))
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.popCurve
                            }
                            ScaleAnimator {
                                target: jarChip
                                from: 1.08
                                to: 1.0
                                duration: Math.max(1, Math.round(Motion.quick * 0.5))
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Row {
                            id: chipInner
                            anchors.centerIn: parent
                            spacing: 3

                            WonderIcon {
                                visible: !column.showBlockedChip
                                name: "lock"
                                opticalSize: 11
                                color: Theme.settingsWarningTone
                                anchors.verticalCenter: parent.verticalCenter
                            }

                            Text {
                                text: column.showBlockedChip
                                    ? qsTr("Can't move here")
                                    : (column.isSandboxed ? qsTr("Sandboxed") : qsTr("Shared"))
                                textFormat: Text.PlainText
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall - 1
                                font.weight: Theme.fontWeightMedium
                                font.hintingPreference: Font.PreferNoHinting
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }
                    }

                    // Close button
                    IconButton {
                        id: closeBtn
                        objectName: "organizerCloseButton"
                        Layout.alignment: Qt.AlignVCenter
                        tooltipText: qsTr("Close Organizer")
                        iconName: "close"
                        iconOpticalSize: 16
                        onClicked: column.closeRequested()
                    }
                }
            }

            // Companion list & empty states (§4.5)
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                SidebarList {
                    id: organizerSidebarList
                    objectName: "organizerSidebarList"
                    anchors.fill: parent
                    visible: column.hasEnoughSpaces && column.workspaceId.length > 0
                    tabManager: column.tabManager
                    workspaceId: column.workspaceId
                    organizerMode: true
                    modelObjectName: "organizerListModel"
                    accentOverride: column.spaceAccent

                    draggingTabId: (column.dragModel && column.dragModel.active
                        && column.dragModel.sourceListKey === "organizer"
                        && column.dragModel.sourceKind === "row"
                        && !column.dragModel.isStack && !column.dragModel.isSplit)
                        ? column.dragModel.tabId : -1
                    draggingStackId: (column.dragModel && column.dragModel.active
                        && column.dragModel.sourceListKey === "organizer"
                        && column.dragModel.sourceKind === "row"
                        && column.dragModel.isStack)
                        ? column.dragModel.stackId : ""
                    draggingSplitGroupId: (column.dragModel && column.dragModel.active
                        && column.dragModel.sourceListKey === "organizer"
                        && column.dragModel.sourceKind === "row"
                        && column.dragModel.isSplit)
                        ? column.dragModel.splitGroupId : ""
                    draggingGroupId: (column.dragModel && column.dragModel.active
                        && column.dragModel.sourceListKey === "organizer"
                        && column.dragModel.isGroup)
                        ? column.dragModel.groupId : ""

                    dropTargetRowKey: (column.dragModel && column.dragModel.active
                        && column.dragModel.targetListKey === "organizer"
                        && ((column.dragModel.dwellReady
                            && (column.dragModel.dwellKind === "pinnedStack" || column.dragModel.dwellKind === "folder"))
                            || String(column.dragModel.dropInsertEdge || "").length > 0))
                        ? String(column.dragModel.dwellTargetRowKey || "")
                        : ""
                    dropInsertEdge: (column.dragModel && column.dragModel.active && column.dragModel.targetListKey === "organizer")
                        ? String(column.dragModel.dropInsertEdge || "")
                        : ""
                    dropBlocked: Boolean(column.dragModel && column.dragModel.active
                        && column.dragModel.targetListKey === "organizer"
                        && String(column.dragModel.crossState || "") === "blocked")
                    splitDropTargetRowKey: (column.dragModel && column.dragModel.active
                        && column.dragModel.targetListKey === "organizer"
                        && column.dragModel.dwellReady && column.dragModel.dwellKind === "splitTab")
                        ? String(column.dragModel.dwellTargetRowKey || "")
                        : ""
                    splitDropInsertLeft: column.dragModel ? Boolean(column.dragModel.dwellInsertLeft) : false
                    dragTargetFolderId: (column.dragModel && column.dragModel.active && column.dragModel.targetListKey === "organizer")
                        ? String(column.dragModel.dragTargetFolderId || "")
                        : ""
                    dragFolderInsertIndex: (column.dragModel && column.dragModel.active && column.dragModel.targetListKey === "organizer")
                        ? Number(column.dragModel.dragFolderInsertIndex)
                        : -1
                    gridReorderRowKey: (column.dragModel && column.dragModel.active && column.dragModel.targetListKey === "organizer")
                        ? String(column.dragModel.gridReorderRowKey || "")
                        : ""
                    gridReorderEdge: (column.dragModel && column.dragModel.active && column.dragModel.targetListKey === "organizer")
                        ? String(column.dragModel.gridReorderEdge || "")
                        : ""
                    gridSlotIndex: (column.dragModel && column.dragModel.active && column.dragModel.targetListKey === "organizer"
                        && String(column.dragModel.dragTargetFolderId || "").length > 0
                        && String(column.dragModel.gridSlotOwner || "") === "folder:" + String(column.dragModel.dragTargetFolderId || ""))
                        ? Number(column.dragModel.gridSlotIndex)
                        : -1

                    onWorkspaceMissingChanged: {
                        if (workspaceMissing)
                            column.workspaceMissingDetected()
                    }
                    onFocusWebViewRequested: column.focusWebViewRequested()
                    onMoveSpaceRequested: function(kind, id, wsId, anchor, opts) {
                        if (column.sidebarItem && column.sidebarItem.requestMove)
                            column.sidebarItem.requestMove(kind, id, wsId, anchor, opts)
                    }
                    onRowDragStarted: function(tid, pinned, stacked, sid, ttl, fav, gx, gy) {
                        if (column.sidebarItem && column.sidebarItem.beginDragFromList)
                            column.sidebarItem.beginDragFromList("organizer", "row", -1, tid, pinned, stacked, sid, ttl, fav, gx, gy, false)
                    }
                    onTileDragStarted: function(tid, pinned, stacked, sid, ttl, fav, gx, gy) {
                        if (column.sidebarItem && column.sidebarItem.beginDragFromList)
                            column.sidebarItem.beginDragFromList("organizer", "row", -1, tid, pinned, stacked, sid, ttl, fav, gx, gy, true)
                    }
                    onSplitRowDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                        if (column.sidebarItem && column.sidebarItem.beginSplitDragFromList)
                            column.sidebarItem.beginSplitDragFromList("organizer", sgId, leadId, pinned, ttl, fav, gx, gy, false)
                    }
                    onSplitTileDragStarted: function(sgId, leadId, pinned, ttl, fav, gx, gy) {
                        if (column.sidebarItem && column.sidebarItem.beginSplitDragFromList)
                            column.sidebarItem.beginSplitDragFromList("organizer", sgId, leadId, pinned, ttl, fav, gx, gy, true)
                    }
                    onGroupDragStarted: function(gid, pinned, ttl, gColor, count, gx, gy) {
                        if (column.sidebarItem && column.sidebarItem.beginGroupDrag)
                            column.sidebarItem.beginGroupDrag("organizer", gid, pinned, ttl, gColor, count, gx, gy)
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

                // Empty companion Space caption (non-blocking drop zone, §4.5)
                Text {
                    objectName: "organizerEmptySpaceHint"
                    visible: column.isEmptySpace
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.top: parent.top
                    anchors.topMargin: 32
                    width: Math.max(40, parent.width - 24)
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: qsTr("Drop tabs or folders here")
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting
                    enabled: false
                }

                // Fewer than 2 Spaces empty state (§4.5)
                ColumnLayout {
                    objectName: "organizerNeedSpacesState"
                    visible: !column.hasEnoughSpaces
                    anchors.centerIn: parent
                    width: Math.max(80, parent.width - 24)
                    spacing: 10

                    Text {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.WordWrap
                        text: qsTr("Create a second Space to organize")
                        textFormat: Text.PlainText
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    Rectangle {
                        id: createSpaceBtn
                        objectName: "organizerNewSpaceButton"
                        Layout.alignment: Qt.AlignHCenter
                        Layout.preferredWidth: createSpaceLbl.implicitWidth + 20
                        Layout.preferredHeight: 28
                        radius: Theme.radiusButton
                        color: createSpaceMouse.pressed
                            ? Theme.fillPressed
                            : (createSpaceMouse.containsMouse ? Theme.fillButtonHover : Theme.fillHover)
                        border.width: 1
                        border.color: Theme.stroke

                        Text {
                            id: createSpaceLbl
                            anchors.centerIn: parent
                            text: qsTr("New Space")
                            textFormat: Text.PlainText
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: createSpaceMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: column.newSpaceRequested()
                        }
                    }
                }
            }
        }
    }

    PopoverCard {
        id: spacePickerMenu
        objectName: "organizerSpacePickerMenu"
        cardMinWidth: 196
        onMenuItemTriggered: function(actionId) {
            if (actionId === "new-space") {
                column.newSpaceRequested()
            } else if (actionId.indexOf("org-space:") === 0) {
                column.workspaceSelected(actionId.slice("org-space:".length))
            }
        }
    }
}
