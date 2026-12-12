import QtQuick
import Qt.labs.qmlmodels
import Ravel.Shell

// Unified scrolling sidebar list (Pinned -> Divider -> Today -> New Tab, §2.2, §2.6–§2.9, §4.1, §5.3).
// Holds the single clipping ListView in the sidebar and shared unclipped PopoverCard context menus.
Item {
    id: sidebarList

    property var tabManager: null
    property string newTabPosition: RavelConfig.newTabPosition
    property string renamingGroupId: ""
    property string lastFocusedGroupId: ""

    readonly property bool hasOpenOverlay: tabContextMenu.visible
        || groupContextMenu.visible
        || todayMenu.visible
        || renamingGroupId.length > 0
    readonly property int estimatedContentHeight: listModel.count * (Theme.rowH + Theme.rowGap)
    readonly property bool listOverflows: height > 0
        && (estimatedContentHeight + Theme.rowH + Theme.rowGap) > height
    readonly property int rowCount: listModel.count

    signal newTabRequested()
    signal focusWebViewRequested()

    function renameFocusedGroup() {
        if (lastFocusedGroupId.length > 0 && listModel.rowIndexForGroup(lastFocusedGroupId) >= 0)
            renamingGroupId = lastFocusedGroupId
    }

    function clearStaleRenamingGroup() {
        if (renamingGroupId.length > 0 && listModel.rowIndexForGroup(renamingGroupId) < 0)
            renamingGroupId = ""
    }

    function openTabContextMenu(tabId, localX, localY, anchorItem) {
        if (!sidebarList.tabManager)
            return
        var idx = listModel.rowIndexForTab(tabId)
        var isPinned = false
        var isMuted = false
        var currentGroupId = ""
        if (idx >= 0) {
            var modelIdx = listModel.index(idx, 0)
            isPinned = Boolean(listModel.data(modelIdx, SidebarListModel.IsPinnedRole))
            isMuted = Boolean(listModel.data(modelIdx, SidebarListModel.IsMutedRole))
            currentGroupId = String(listModel.data(modelIdx, SidebarListModel.GroupIdRole) || "")
        }

        var items = []
        items.push({ id: "pin", label: isPinned ? qsTr("Unpin tab") : qsTr("Pin tab") })
        items.push({ id: "new-group", label: qsTr("Add to new group"), shortcut: "Ctrl+G" })

        var groups = sidebarList.tabManager.groupsForPicker()
        var moveChoices = []
        for (var i = 0; i < groups.length; ++i) {
            var g = groups[i]
            if (g.groupId === currentGroupId)
                continue
            moveChoices.push({
                id: "move:" + g.groupId,
                label: g.name,
                dotColor: g.color,
                indent: true
            })
        }
        if (moveChoices.length > 0) {
            items.push({ separator: true })
            items.push({ header: qsTr("Move to group") })
            for (var j = 0; j < moveChoices.length; ++j)
                items.push(moveChoices[j])
        }

        if (currentGroupId.length > 0)
            items.push({ id: "remove-from-group", label: qsTr("Remove from group") })

        items.push({ separator: true })
        items.push({ id: "duplicate", label: qsTr("Duplicate tab") })
        items.push({ id: "mute", label: isMuted ? qsTr("Unmute tab") : qsTr("Mute tab") })
        items.push({ separator: true })
        items.push({ id: "close", label: qsTr("Close tab"), destructive: true })

        tabContextMenu.targetTabId = tabId
        tabContextMenu.targetPinned = isPinned
        tabContextMenu.menuItems = items
        tabContextMenu.openAt(anchorItem, localX, localY)
    }

    function openGroupContextMenu(groupId, localX, localY, anchorItem) {
        if (!sidebarList.tabManager)
            return
        var idx = listModel.rowIndexForGroup(groupId)
        var isPinned = false
        var activeColor = Qt.rgba(0, 0, 0, 0)
        if (idx >= 0) {
            var modelIdx = listModel.index(idx, 0)
            isPinned = Boolean(listModel.data(modelIdx, SidebarListModel.IsPinnedRole))
            var c = listModel.data(modelIdx, SidebarListModel.GroupColorRole)
            if (c)
                activeColor = c
        }

        var items = [
            { id: "rename", label: qsTr("Rename"), shortcut: "F2" },
            { separator: true },
            { header: qsTr("Color") },
            {
                swatches: [
                    { color: "", label: qsTr("Default") },
                    { color: "#7AA2F7", label: qsTr("Blue") },
                    { color: "#9ECE6A", label: qsTr("Green") },
                    { color: "#E0AF68", label: qsTr("Amber") },
                    { color: "#F7768E", label: qsTr("Rose") },
                    { color: "#BB9AF7", label: qsTr("Purple") },
                    { color: "#7DCFFF", label: qsTr("Teal") }
                ],
                activeColor: activeColor
            },
            { separator: true },
            { id: "new-tab-in-group", label: qsTr("New tab in group") },
            { id: "pin-group", label: isPinned ? qsTr("Unpin group") : qsTr("Pin group") },
            { separator: true },
            { id: "close-group", label: qsTr("Close group"), destructive: true }
        ]

        groupContextMenu.targetGroupId = groupId
        groupContextMenu.targetPinned = isPinned
        groupContextMenu.menuItems = items
        groupContextMenu.openAt(anchorItem, localX, localY)
    }

    function openTodayMenu(localX, localY, anchorItem) {
        if (!sidebarList.tabManager)
            return
        var sortMode = sidebarList.tabManager.todaySortMode
        todayMenu.menuItems = [
            { id: "new-group", label: qsTr("New Tab Group"), shortcut: "Ctrl+G" },
            { id: "tidy", label: qsTr("Tidy Today tabs") },
            { id: "clear", label: qsTr("Clear unpinned tabs"), destructive: true },
            { separator: true },
            { header: qsTr("Sort by") },
            { id: "sort:manual", label: qsTr("Manual"), checked: sortMode === "manual" },
            { id: "sort:recent", label: qsTr("Recent"), checked: sortMode === "recent" },
            { id: "sort:domain", label: qsTr("Domain"), checked: sortMode === "domain" }
        ]
        todayMenu.openAt(anchorItem, localX, localY)
    }

    SidebarListModel {
        id: listModel
        objectName: "sidebarListModel"
        tabManager: sidebarList.tabManager
    }

    Connections {
        target: listModel
        function onRowsRemoved() {
            sidebarList.clearStaleRenamingGroup()
        }
        function onModelReset() {
            sidebarList.clearStaleRenamingGroup()
        }
    }

    // Single clipping container in the sidebar (§5.3)
    ListView {
        id: listView
        objectName: "tabList"
        anchors.fill: parent
        anchors.bottomMargin: stickyBottomNewTabRow.visible ? (Theme.rowH + Theme.rowGap) : 0
        model: listModel
        spacing: Theme.rowGap
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        cacheBuffer: 400

        // Double-click empty list space below the last tab opens a new tab (§2.9)
        MouseArea {
            anchors.fill: parent
            z: -1
            onDoubleClicked: sidebarList.newTabRequested()
        }

        add: Transition {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        remove: Transition {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                to: 0.0
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }

        displaced: Transition {
            enabled: Motion.scale > 0.0
            NumberAnimation {
                property: "y"
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInOutCurve
            }
        }

        delegate: DelegateChooser {
            role: "kind"

            DelegateChoice {
                roleValue: "tab"
                TabRow {
                    id: tabDelegate
                    required property int tabId
                    required property string title
                    required property string url
                    required property string faviconSource
                    required property int depth
                    required property bool isActive
                    required property bool isLoaded
                    required property bool isLoading
                    required property bool isAudible
                    required property bool isMuted
                    required property bool isPinned
                    required property bool isPeek
                    required property bool recentlySpawned
                    required property string groupId

                    width: listView.width
                    tabManager: sidebarList.tabManager

                    onActivateRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.activateTab(id)
                        sidebarList.focusWebViewRequested()
                    }
                    onCloseRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.closeTab(id)
                    }
                    onToggleMuteRequested: function(id) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.toggleTabMuted(id)
                    }
                    onContextMenuRequested: function(id, lx, ly, anchor) {
                        sidebarList.openTabContextMenu(id, lx, ly, anchor)
                    }
                }
            }

            DelegateChoice {
                roleValue: "group"
                TabGroupSection {
                    id: groupDelegate
                    required property string groupId
                    required property string title
                    required property int depth
                    required property bool isPinned
                    required property bool isExpanded
                    required property color groupColor
                    required property int childCount
                    required property bool activeInGroup

                    width: listView.width

                    Connections {
                        target: sidebarList
                        function onRenamingGroupIdChanged() {
                            if (sidebarList.renamingGroupId === groupDelegate.groupId && !groupDelegate.renaming)
                                groupDelegate.startRename()
                            else if (groupDelegate.renaming && sidebarList.renamingGroupId !== groupDelegate.groupId)
                                groupDelegate.cancelRename()
                        }
                    }

                    Component.onCompleted: {
                        if (sidebarList.renamingGroupId === groupDelegate.groupId)
                            groupDelegate.startRename()
                    }

                    onToggleRequested: function(gid) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.toggleGroupExpanded(gid)
                    }
                    onRenameCommitted: function(gid, nextName) {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.renameGroup(gid, nextName)
                        if (sidebarList.renamingGroupId === gid)
                            sidebarList.renamingGroupId = ""
                    }
                    onRenameCancelled: function(gid) {
                        if (sidebarList.renamingGroupId === gid)
                            sidebarList.renamingGroupId = ""
                    }
                    onContextMenuRequested: function(gid, lx, ly, anchor) {
                        sidebarList.lastFocusedGroupId = gid
                        sidebarList.openGroupContextMenu(gid, lx, ly, anchor)
                    }
                    onFocusedGroupChanged: function(gid) {
                        sidebarList.lastFocusedGroupId = gid
                    }
                }
            }

            DelegateChoice {
                roleValue: "divider"
                SectionDivider {
                    objectName: "sectionDivider"
                    width: listView.width
                    pinnedCollapsed: sidebarList.tabManager ? sidebarList.tabManager.pinnedCollapsed : false
                    pinnedCount: sidebarList.tabManager ? sidebarList.tabManager.pinnedCount : 0
                    todayCount: sidebarList.tabManager ? sidebarList.tabManager.todayCount : 0
                    onTogglePinnedCollapsed: {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.togglePinnedCollapsed()
                    }
                    onTidyToday: {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.tidyTodayTabs()
                    }
                    onClearToday: {
                        if (sidebarList.tabManager)
                            sidebarList.tabManager.clearTodayTabs()
                    }
                }
            }

            DelegateChoice {
                roleValue: "newTab"
                NewTabRow {
                    objectName: "newTabRowTop"
                    width: listView.width
                    onNewTabRequested: sidebarList.newTabRequested()
                    onTodayMenuRequested: function(lx, ly, anchor) {
                        sidebarList.openTodayMenu(lx, ly, anchor)
                    }
                }
            }
        }

        // Inline bottom "+ New Tab" row when list does not overflow (Mac Ardia §2.9)
        footer: Item {
            width: listView.width
            height: (sidebarList.newTabPosition === "bottom" && !sidebarList.listOverflows)
                ? (Theme.rowH + Theme.rowGap)
                : 0
            visible: height > 0

            NewTabRow {
                objectName: "newTabRowInline"
                y: Theme.rowGap
                width: parent.width
                onNewTabRequested: sidebarList.newTabRequested()
                onTodayMenuRequested: function(lx, ly, anchor) {
                    sidebarList.openTodayMenu(lx, ly, anchor)
                }
            }
        }
    }

    // Sticky footer "+ New Tab" row when list overflows (§2.9)
    NewTabRow {
        id: stickyBottomNewTabRow
        objectName: "newTabRowSticky"
        visible: sidebarList.newTabPosition === "bottom" && sidebarList.listOverflows
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        onNewTabRequested: sidebarList.newTabRequested()
        onTodayMenuRequested: function(lx, ly, anchor) {
            sidebarList.openTodayMenu(lx, ly, anchor)
        }
    }

    // Shared in-window PopoverCard for TabRow right-click context menus
    PopoverCard {
        id: tabContextMenu
        objectName: "tabContextMenu"
        property int targetTabId: -1
        property bool targetPinned: false

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager || targetTabId < 0)
                return
            if (actionId === "pin") {
                sidebarList.tabManager.setTabPinned(targetTabId, !targetPinned)
            } else if (actionId === "new-group") {
                var gid = sidebarList.tabManager.addTabToNewGroup(targetTabId)
                if (gid.length > 0)
                    sidebarList.lastFocusedGroupId = gid
            } else if (actionId.startsWith("move:")) {
                sidebarList.tabManager.setTabGroup(targetTabId, actionId.slice(5))
            } else if (actionId === "remove-from-group") {
                sidebarList.tabManager.setTabGroup(targetTabId, "")
            } else if (actionId === "duplicate") {
                sidebarList.tabManager.duplicateTab(targetTabId)
            } else if (actionId === "mute") {
                sidebarList.tabManager.toggleTabMuted(targetTabId)
            } else if (actionId === "close") {
                sidebarList.tabManager.closeTab(targetTabId)
            }
        }
    }

    // Shared in-window PopoverCard for TabGroupSection right-click context menus
    PopoverCard {
        id: groupContextMenu
        objectName: "groupContextMenu"
        property string targetGroupId: ""
        property bool targetPinned: false

        onSwatchSelected: function(swatchColor) {
            if (sidebarList.tabManager && targetGroupId.length > 0)
                sidebarList.tabManager.setGroupColor(targetGroupId, swatchColor)
        }

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager || targetGroupId.length === 0)
                return
            if (actionId === "rename") {
                sidebarList.renamingGroupId = targetGroupId
            } else if (actionId === "new-tab-in-group") {
                sidebarList.tabManager.createTabInGroup(targetGroupId, "", true)
            } else if (actionId === "pin-group") {
                sidebarList.tabManager.setGroupPinned(targetGroupId, !targetPinned)
            } else if (actionId === "close-group") {
                sidebarList.tabManager.closeGroup(targetGroupId)
            }
        }
    }

    // Shared in-window PopoverCard for "+ New Tab" Today Menu (§2.9)
    PopoverCard {
        id: todayMenu
        objectName: "todayMenu"

        onMenuItemTriggered: function(actionId) {
            if (!sidebarList.tabManager)
                return
            if (actionId === "new-group") {
                if (sidebarList.tabManager.activeTabId >= 0) {
                    var gid = sidebarList.tabManager.addTabToNewGroup(sidebarList.tabManager.activeTabId)
                    if (gid.length > 0)
                        sidebarList.lastFocusedGroupId = gid
                } else {
                    sidebarList.tabManager.createGroup(qsTr("New Group"), false)
                }
            } else if (actionId === "tidy") {
                sidebarList.tabManager.tidyTodayTabs()
            } else if (actionId === "clear") {
                sidebarList.tabManager.clearTodayTabs()
            } else if (actionId.startsWith("sort:")) {
                sidebarList.tabManager.sortTodayTabs(actionId.slice(5))
            }
        }
    }
}
