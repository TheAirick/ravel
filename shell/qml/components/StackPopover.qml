import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "SleepMenu.js" as SleepMenu

// S3 Stack Picker Popover (§3.4 & §3.5).
// In-window Popup.Item styled as PopoverCard, full sidebar content width, anchored 6px below
// the tile row or Pinned stack row (flipping above if fewer than 2 rows fit below).
Popup {
    id: stackPopover

    property var tabManager: null
    property string stackId: ""
    property string stackName: "Stack"
    property var members: []
    property int highlightedIndex: 0
    property bool renaming: false
    property bool dragOutActive: false
    property double lastCloseTimestamp: 0
    property string lastClosedStackId: ""
    property int sidebarContentWidth: 292
    property Item sidebarContentRef: null
    property Item lastAnchorItem: null
    property Item backdropSourceItem: null
    property Item _resolvedBackdropSource: null

    readonly property bool pointerHovered: cardHover.hovered || headerMenu.visible || rowContextMenu.visible
    readonly property bool hasSubmenuOpen: headerMenu.visible || rowContextMenu.visible

    signal memberActivated(int tabId)
    signal memberDragOutStarted(int tabId, string stackId, string title, string faviconSource, real globalX, real globalY)
    signal memberDragOutMoved(real globalX, real globalY)
    signal memberDragOutEnded(real globalX, real globalY)
    signal moveSpaceRequested(string kind, string id, string workspaceId, Item anchorItem, var options)

    popupType: Popup.Item
    modal: false
    focus: true
    padding: 0
    margins: 6
    clip: false
    z: 110
    closePolicy: (dragOutActive || hasSubmenuOpen) ? Popup.NoAutoClose : (Popup.CloseOnEscape | Popup.CloseOnPressOutside)

    readonly property int headerH: 31
    readonly property int rowPitch: 37
    readonly property int maxVisibleRows: 8
    readonly property int visibleRowCount: Math.min(maxVisibleRows, members ? members.length : 0)
    readonly property int desiredHeight: headerH + visibleRowCount * rowPitch + 5

    width: Math.max(200, sidebarContentWidth)
    height: Math.max(headerH + rowPitch + 5, desiredHeight)

    function memberRowAt(idx) {
        return memberList.itemAtIndex(idx)
    }

    function finishDragOut(gx, gy) {
        memberDragOutEnded(gx, gy)
        // Keep dragOutActive == true while closing so opacity stays 0 until onClosed clears it (zero flash).
        if (visible)
            close()
        else
            dragOutActive = false
    }

    function refreshMembers() {
        if (!tabManager || stackId.length === 0) {
            members = []
            return
        }
        var next = tabManager.stackMembers(stackId)
        if (!next || next.length <= 1) {
            // Stack dissolved or closed -> close popover cleanly.
            members = []
            if (stackPopover.visible)
                stackPopover.close()
            return
        }
        members = next
        if (highlightedIndex < 0 || highlightedIndex >= members.length)
            highlightedIndex = 0
    }

    function toggleOrOpenForStack(sid, sname, anchorItem, startInRename) {
        if (!sid || sid.length === 0)
            return
        if (stackPopover.visible && !stackPopover.dragOutActive && stackPopover.stackId === sid) {
            stackPopover.close()
            return
        }
        // Guard against S3 click-to-close race (Polish 2): if CloseOnPressOutside just dismissed
        // this exact stack on the current mouse press, do not immediately reopen on release.
        if (sid === stackPopover.lastClosedStackId && (Date.now() - stackPopover.lastCloseTimestamp) < 220)
            return
        openForStack(sid, sname, anchorItem, startInRename)
    }

    function openForStack(sid, sname, anchorItem, startInRename) {
        if (!tabManager || sid.length === 0 || !anchorItem)
            return
        closeSubmenusInternally()
        stackId = sid
        stackName = (sname && sname.length > 0) ? sname : qsTr("Stack")
        lastAnchorItem = anchorItem
        renaming = false
        dragOutActive = false

        var list = tabManager.stackMembers(sid)
        if (!list || list.length <= 1)
            return
        members = list

        // Highlight active member (or first row, §3.4)
        highlightedIndex = 0
        for (var i = 0; i < members.length; ++i) {
            if (members[i].isActive) {
                highlightedIndex = i
                break
            }
        }

        var anchorWin = anchorItem.Window ? anchorItem.Window.window : null
        stackPopover._resolvedBackdropSource = stackPopover.backdropSourceItem
            ? stackPopover.backdropSourceItem
            : (anchorWin && anchorWin.popoverBackdropSource ? anchorWin.popoverBackdropSource : null)

        var targetParent = Overlay.overlay
        if (!targetParent) {
            var cur = anchorItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        if (targetParent)
            stackPopover.parent = targetParent
        else
            targetParent = stackPopover.parent
        if (!targetParent)
            return

        var cardW = Math.max(200, stackPopover.sidebarContentWidth)
        var cardH = Math.max(headerH + rowPitch + 5, headerH + Math.min(maxVisibleRows, members.length) * rowPitch + 5)
        var margin = stackPopover.margins

        // Anchor to the unscaled geometry (RAV-53 item 2): rows and tiles scale while pressed, and a
        // press must never move a popover's anchor.
        var anchorTopLeft = anchorItem.parent
            ? anchorItem.parent.mapToItem(targetParent, anchorItem.x, anchorItem.y)
            : anchorItem.mapToItem(targetParent, 0, 0)
        var xRef = anchorTopLeft.x
        if (sidebarContentRef) {
            var contentTopLeft = sidebarContentRef.mapToItem(targetParent, 0, 0)
            xRef = contentTopLeft.x
        }

        var belowY = anchorTopLeft.y + anchorItem.height + 6
        var minSpaceBelow = headerH + Math.min(2, members.length) * rowPitch + 5
        var spaceBelow = targetParent.height - margin - belowY
        var finalY = belowY
        if (spaceBelow < minSpaceBelow) {
            // Flip above anchor (§3.4)
            finalY = anchorTopLeft.y - 6 - cardH
        }

        var maxX = Math.max(margin, targetParent.width - cardW - margin)
        var maxY = Math.max(margin, targetParent.height - cardH - margin)
        stackPopover.x = Math.round(Math.max(margin, Math.min(xRef, maxX)))
        stackPopover.y = Math.round(Math.max(margin, Math.min(finalY, maxY)))
        stackPopover.open()

        if (startInRename)
            startRename()
        else
            keyScope.forceActiveFocus()
    }

    function startRename() {
        renameField.text = stackPopover.stackName
        stackPopover.renaming = true
        renameField.forceActiveFocus()
        renameField.selectAll()
    }

    function commitRename() {
        if (!stackPopover.renaming)
            return
        var next = renameField.text.trim()
        stackPopover.renaming = false
        if (next.length > 0 && tabManager && stackId.length > 0) {
            tabManager.renameStack(stackId, next)
            stackName = next
        }
        keyScope.forceActiveFocus()
    }

    function cancelRename() {
        stackPopover.renaming = false
        keyScope.forceActiveFocus()
    }

    function closeSubmenusInternally() {
        if (headerMenu.visible)
            headerMenu.closeInternally()
        if (rowContextMenu.visible)
            rowContextMenu.closeInternally()
    }

    onClosed: {
        closeSubmenusInternally()
        lastCloseTimestamp = Date.now()
        lastClosedStackId = stackId
        renaming = false
        dragOutActive = false
        if (lastAnchorItem && lastAnchorItem.visible)
            lastAnchorItem.forceActiveFocus()
    }

    Connections {
        target: stackPopover.tabManager
        function onStructureChanged() {
            if (stackPopover.visible && stackPopover.stackId.length > 0)
                stackPopover.refreshMembers()
        }
    }

    enter: Transition {
        ParallelAnimation {
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.ms(180)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
            ScaleAnimator {
                from: 0.96
                to: 1.0
                duration: Motion.ms(180)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    exit: Transition {
        ParallelAnimation {
            OpacityAnimator {
                from: 1.0
                to: 0.0
                duration: Motion.ms(120)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
            ScaleAnimator {
                from: 1.0
                to: 0.98
                duration: Motion.ms(120)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }
    }

    background: Item {
        opacity: stackPopover.dragOutActive ? 0.0 : 1.0
        Behavior on opacity {
            OpacityAnimator {
                duration: Motion.ms(120)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }
        SoftShadow {
            objectName: "stackPopoverSoftShadow"
            anchors.fill: parent
            radius: Theme.radiusControl
            blurSigma: 12.0
            spread: 28.0
            offsetY: 6.0
            active: stackPopover.visible && !stackPopover.dragOutActive && stackPopover.opacity > 0.01
        }
        FrostedBackdrop {
            id: stackFrostedBackdrop
            objectName: "stackPopoverFrostedBackdrop"
            anchors.fill: parent
            sourceItem: stackPopover.backdropSourceItem
                ? stackPopover.backdropSourceItem
                : (stackPopover._resolvedBackdropSource
                    ? stackPopover._resolvedBackdropSource
                    : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null))
            active: stackPopover.visible && !stackPopover.dragOutActive && stackPopover.opacity > 0.01
            sourceOffsetX: stackPopover.x
            sourceOffsetY: stackPopover.y
            radius: Theme.radiusControl
            borderWidth: Theme.borderWidth
        }
    }

    contentItem: FocusScope {
        id: keyScope
        anchors.fill: parent
        focus: true
        opacity: stackPopover.dragOutActive ? 0.0 : 1.0
        Behavior on opacity {
            OpacityAnimator {
                duration: Motion.ms(120)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }

        HoverHandler {
            id: cardHover
        }

        Keys.onPressed: function(event) {
            if (stackPopover.renaming)
                return
            var n = stackPopover.members ? stackPopover.members.length : 0
            if (event.key === Qt.Key_Up) {
                if (n > 0)
                    stackPopover.highlightedIndex = (stackPopover.highlightedIndex - 1 + n) % n
                event.accepted = true
            } else if (event.key === Qt.Key_Down) {
                if (n > 0)
                    stackPopover.highlightedIndex = (stackPopover.highlightedIndex + 1) % n
                event.accepted = true
            } else if (event.key === Qt.Key_Home) {
                if (n > 0)
                    stackPopover.highlightedIndex = 0
                event.accepted = true
            } else if (event.key === Qt.Key_End) {
                if (n > 0)
                    stackPopover.highlightedIndex = n - 1
                event.accepted = true
            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                if (n > 0 && stackPopover.highlightedIndex < n) {
                    var tid = stackPopover.members[stackPopover.highlightedIndex].tabId
                    stackPopover.close()
                    if (stackPopover.tabManager)
                        stackPopover.tabManager.activateTab(tid)
                    stackPopover.memberActivated(tid)
                }
                event.accepted = true
            } else if (event.key === Qt.Key_Escape) {
                stackPopover.close()
                event.accepted = true
            } else if (event.key === Qt.Key_F2) {
                stackPopover.startRename()
                event.accepted = true
            } else if (event.key === Qt.Key_Delete) {
                if (n > 0 && stackPopover.highlightedIndex < n && stackPopover.tabManager)
                    stackPopover.tabManager.requestCloseTab(stackPopover.members[stackPopover.highlightedIndex].tabId)
                event.accepted = true
            } else if (event.key === Qt.Key_U
                       && (event.modifiers & Qt.ControlModifier)
                       && (event.modifiers & Qt.ShiftModifier)) {
                if (n > 0 && stackPopover.highlightedIndex < n && stackPopover.tabManager)
                    stackPopover.tabManager.unstackTab(stackPopover.members[stackPopover.highlightedIndex].tabId)
                event.accepted = true
            }
        }

        // Header (31px tall, §3.4)
        Item {
            id: headerBar
            enabled: !stackPopover.dragOutActive
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: stackPopover.headerH

            Text {
                visible: !stackPopover.renaming
                x: 14
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 44
                text: stackPopover.stackName + " \u00B7 " + (stackPopover.members ? stackPopover.members.length : 0) + " " + qsTr("tabs")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
            }

            Rectangle {
                visible: stackPopover.renaming
                x: 10
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 42
                height: 22
                radius: Theme.radiusClose
                color: Theme.fillStrong
                border.width: 1
                border.color: Theme.focusRing

                TextInput {
                    id: renameField
                    objectName: "stackRenameInput"
                    anchors.fill: parent
                    anchors.leftMargin: 5
                    anchors.rightMargin: 5
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.textPrimary
                    selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                    selectedTextColor: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    clip: true

                    onAccepted: stackPopover.commitRename()
                    Keys.onEscapePressed: stackPopover.cancelRename()
                    onActiveFocusChanged: {
                        if (!activeFocus && stackPopover.renaming)
                            stackPopover.commitRename()
                    }
                }
            }

            // "⋯" header menu button (20x20, §3.4)
            Rectangle {
                id: moreBtn
                objectName: "stackHeaderMenuButton"
                width: 20
                height: 20
                radius: Theme.radiusClose
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                color: moreMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

                WonderIcon {
                    anchors.centerIn: parent
                    name: "more"
                    opticalSize: 16
                    color: moreMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                }

                MouseArea {
                    id: moreMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (headerMenu.visible) {
                            stackPopover.closeSubmenusInternally()
                            return
                        }
                        stackPopover.closeSubmenusInternally()
                        headerMenu.menuItems = [
                            { id: "rename", label: qsTr("Rename"), shortcut: "F2" },
                            { id: "unstack-all", label: qsTr("Unstack all") },
                            { separator: true },
                            { id: "close-all", label: qsTr("Close all"), destructive: true }
                        ]
                        headerMenu.openAt(moreBtn, 0, moreBtn.height + 4)
                    }
                }
            }
        }

        // Scrollable member list (up to 8 visible rows, 37px pitch, §3.4)
        ListView {
            id: memberList
            objectName: "stackMemberList"
            anchors.top: headerBar.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: 4
            anchors.rightMargin: 4
            anchors.bottomMargin: 5
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: stackPopover.members

            delegate: Item {
                id: memberRow
                required property int index
                required property var modelData

                readonly property int rowTabId: Number(modelData.tabId)
                readonly property string rowTitle: String(modelData.title || qsTr("New Tab"))
                readonly property string rowFavicon: String(modelData.faviconSource || "")
                readonly property bool rowActive: Boolean(modelData.isActive)
                readonly property bool rowHighlighted: stackPopover.highlightedIndex === index
                readonly property bool rowHovered: rowHoverHandler.hovered || rowCloseMouse.containsMouse

                width: memberList.width
                height: stackPopover.rowPitch

                Rectangle {
                    anchors.fill: parent
                    anchors.topMargin: 1
                    anchors.bottomMargin: 2
                    radius: Theme.radiusRow
                    color: memberRow.rowActive
                        ? Theme.inkA(0.10)
                        : ((memberRow.rowHovered || memberRow.rowHighlighted) ? Theme.inkA(0.06) : "transparent")
                }

                HoverHandler {
                    id: rowHoverHandler
                    onHoveredChanged: {
                        if (hovered)
                            stackPopover.highlightedIndex = memberRow.index
                    }
                }

                MouseArea {
                    id: rowMouse
                    objectName: "stackMemberMouse_" + memberRow.index
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
                    preventStealing: true
                    cursorShape: Qt.PointingHandCursor
                    property real pressX: 0
                    property real pressY: 0
                    property bool draggingOut: false

                    onPressed: function(mouse) {
                        if (stackPopover.hasSubmenuOpen)
                            stackPopover.closeSubmenusInternally()
                        pressX = mouse.x
                        pressY = mouse.y
                        draggingOut = false
                    }

                    onPositionChanged: function(mouse) {
                        if (!(mouse.buttons & Qt.LeftButton))
                            return
                        var g = memberRow.mapToGlobal(mouse.x, mouse.y)
                        if (!draggingOut) {
                            // §3.6 & M1: once pointer is > 8px outside the card, fade card out WITHOUT
                            // closing the Popup so this MouseArea keeps its grab until release/cancel!
                            var localInCard = memberRow.mapToItem(keyScope, mouse.x, mouse.y)
                            var outside = localInCard.x < -8 || localInCard.x > keyScope.width + 8
                                || localInCard.y < -8 || localInCard.y > keyScope.height + 8
                            if (outside) {
                                draggingOut = true
                                stackPopover.dragOutActive = true
                                stackPopover.memberDragOutStarted(
                                    memberRow.rowTabId,
                                    stackPopover.stackId,
                                    memberRow.rowTitle,
                                    memberRow.rowFavicon,
                                    g.x,
                                    g.y)
                            }
                        } else {
                            stackPopover.memberDragOutMoved(g.x, g.y)
                        }
                    }

                    onReleased: function(mouse) {
                        if (draggingOut) {
                            draggingOut = false
                            var g = memberRow.mapToGlobal(mouse.x, mouse.y)
                            stackPopover.finishDragOut(g.x, g.y)
                            return
                        }
                        if (mouse.button === Qt.MiddleButton) {
                            if (stackPopover.tabManager)
                                stackPopover.tabManager.requestCloseTab(memberRow.rowTabId)
                        } else if (mouse.button === Qt.RightButton) {
                            rowContextMenu.targetTabId = memberRow.rowTabId
                            rowContextMenu.targetAnchor = memberRow
                            var mItems = [
                                { id: "open", label: qsTr("Open") },
                                { id: "unstack", label: qsTr("Remove from stack"), shortcut: "Ctrl+Shift+U" }
                            ]
                            if (stackPopover.tabManager) {
                                var mDests = stackPopover.tabManager.moveDestinationsFor("tab", String(memberRow.rowTabId))
                                if (mDests && mDests.length > 0) {
                                    var mSub = []
                                    for (var mi = 0; mi < mDests.length; ++mi) {
                                        var md = mDests[mi]
                                        var mBlocked = String(md.blockedReason || "").length > 0
                                        mSub.push({
                                            id: "move-space:" + md.workspaceId,
                                            label: md.name,
                                            dotColor: md.accent,
                                            icon: (md.icon && String(md.icon).length > 0) ? String(md.icon) : undefined,
                                            enabled: !mBlocked,
                                            shortcut: mBlocked
                                                ? qsTr("Assistant busy")
                                                : (md.needsConfirm ? (md.isSandboxed ? qsTr("Sandboxed") : qsTr("Shared")) : "")
                                        })
                                    }
                                    mItems.push({ id: "move-member-space", label: qsTr("Move this tab to Space"), submenu: mSub })
                                }
                            }
                            mItems.push({ separator: true })
                            mItems.push(SleepMenu.parentRow("tab", memberRow.rowTabId,
                                                            TabLifecycleManager.tabSleepInfo(memberRow.rowTabId)))
                            mItems.push({ separator: true })
                            mItems.push({ id: "close", label: qsTr("Close tab"), destructive: true })
                            rowContextMenu.menuItems = mItems
                            rowContextMenu.openAt(memberRow, mouse.x, mouse.y)
                        } else if (mouse.button === Qt.LeftButton) {
                            var tid = memberRow.rowTabId
                            stackPopover.close()
                            if (stackPopover.tabManager)
                                stackPopover.tabManager.activateTab(tid)
                            stackPopover.memberActivated(tid)
                        }
                    }

                    onCanceled: {
                        if (draggingOut) {
                            draggingOut = false
                            stackPopover.finishDragOut(-1, -1)
                        }
                    }
                }

                // 16px favicon at x = 12 inside 4px-padded list (= 16px from card edge, §3.4)
                Item {
                    x: 12
                    width: Theme.favicon
                    height: Theme.favicon
                    anchors.verticalCenter: parent.verticalCenter

                    Image {
                        id: memberImg
                        anchors.fill: parent
                        source: memberRow.rowFavicon
                        asynchronous: true
                        cache: true
                        smooth: true
                        sourceSize: Qt.size(32, 32)
                        fillMode: Image.PreserveAspectFit
                        visible: status === Image.Ready
                    }

                    Rectangle {
                        anchors.fill: parent
                        radius: 4
                        color: Theme.fillMuted
                        visible: memberImg.status !== Image.Ready

                        Text {
                            anchors.centerIn: parent
                            text: memberRow.rowTitle.length > 0 ? memberRow.rowTitle.charAt(0).toUpperCase() : "R"
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall - 1
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }
                }

                // Title at x = 36 inside 4px-padded list (= 40px from card edge, 28px fade, §3.4)
                FadeText {
                    x: 36
                    width: Math.max(0, memberRow.width - x - 8)
                    height: parent.height
                    fadeWidth: 28
                    rightInset: memberRow.rowHovered ? (Theme.closeBtnSize + 6) : 0
                    text: memberRow.rowTitle
                    color: memberRow.rowActive ? Theme.textPrimary : Theme.inkA(0.80)
                    fontPixelSize: Theme.fontBody
                    fontWeight: Theme.fontWeightMedium
                }

                // Hover close button
                Rectangle {
                    width: Theme.closeBtnSize
                    height: Theme.closeBtnSize
                    radius: Theme.radiusClose
                    anchors.right: parent.right
                    anchors.rightMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    color: rowCloseMouse.containsMouse ? Theme.inkA(0.12) : "transparent"
                    visible: memberRow.rowHovered

                    WonderIcon {
                        anchors.centerIn: parent
                        name: "close"
                        opticalSize: 16
                        color: rowCloseMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                    }

                    MouseArea {
                        id: rowCloseMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (stackPopover.tabManager)
                                stackPopover.tabManager.requestCloseTab(memberRow.rowTabId)
                        }
                    }
                }
            }
        }
    }

    PopoverCard {
        id: headerMenu
        objectName: "stackHeaderMenu"
        z: 130
        hostPopupItem: keyScope
        onClosed: {
            var dismissedOutside = !closedByAction && !closedByEscape && !closedInternally
            closedInternally = false
            if (dismissedOutside && stackPopover.visible)
                stackPopover.close()
            else if (stackPopover.visible && !stackPopover.renaming && !stackPopover.hasSubmenuOpen)
                keyScope.forceActiveFocus()
        }
        onMenuItemTriggered: function(actionId) {
            if (!stackPopover.tabManager || stackPopover.stackId.length === 0)
                return
            if (actionId === "rename") {
                stackPopover.startRename()
            } else if (actionId === "unstack-all") {
                var sid = stackPopover.stackId
                stackPopover.close()
                stackPopover.tabManager.unstackAll(sid)
            } else if (actionId === "close-all") {
                var csid = stackPopover.stackId
                stackPopover.close()
                stackPopover.tabManager.requestCloseStack(csid)
            }
        }
    }

    PopoverCard {
        id: rowContextMenu
        objectName: "stackRowContextMenu"
        z: 130
        hostPopupItem: keyScope
        property int targetTabId: -1
        property Item targetAnchor: null
        onClosed: {
            var dismissedOutside = !closedByAction && !closedByEscape && !closedInternally
            closedInternally = false
            if (dismissedOutside && stackPopover.visible)
                stackPopover.close()
            else if (stackPopover.visible && !stackPopover.renaming && !stackPopover.hasSubmenuOpen)
                keyScope.forceActiveFocus()
        }
        onMenuItemTriggered: function(actionId) {
            if (!stackPopover.tabManager || targetTabId < 0)
                return
            if (SleepMenu.handle(actionId, stackPopover.tabManager, TabLifecycleManager))
                return
            if (actionId === "open") {
                var tid = targetTabId
                stackPopover.close()
                stackPopover.tabManager.activateTab(tid)
                stackPopover.memberActivated(tid)
            } else if (actionId === "unstack") {
                stackPopover.tabManager.unstackTab(targetTabId)
            } else if (actionId.indexOf("move-space:") === 0) {
                var moveTid = targetTabId
                var moveWs = actionId.slice("move-space:".length)
                var moveAnchor = stackPopover.lastAnchorItem || targetAnchor
                stackPopover.close()
                stackPopover.moveSpaceRequested("tab", String(moveTid), moveWs, moveAnchor, { _unstackBeforeMove: true })
            } else if (actionId === "close") {
                stackPopover.tabManager.requestCloseTab(targetTabId)
            }
        }
    }
}
