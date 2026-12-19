import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Minimal Sidebar bottom strip (§2.10, §4.3 & RAV-36):
// At rest only the centered SpaceSwitcher dots are visible.
// Hovering anywhere along BottomStrip smoothly reveals [⤓ Downloads] on the left and
// [+ New Workspace] on the right inside fixed-width slots without shifting SpaceSwitcher.
Item {
    id: bottomStrip

    property var tabManager: null
    property Item backdropSourceItem: null
    property bool hasUntouchedDownloads: DownloadsManager.hasUntouched || DownloadsManager.activeCount > 0
    property bool hoveredForTesting: false
    property string spaceDropTargetWorkspaceId: ""
    property string spaceDropState: ""
    property string spaceDropBlockedReason: ""
    property bool dragActive: false
    property bool organizerOpen: false
    // RAV-62: the sidebar media player's marks on the Space dots (see SpaceSwitcher).
    property var mediaPlayingWorkspaceIds: []
    property string mediaLitWorkspaceId: ""
    property string funnelWorkspaceId: ""
    readonly property Item spaceSwitcherItem: spaceSwitcher
    readonly property bool reordering: spaceSwitcher.reordering
    readonly property bool pressHeld: spaceSwitcher.pressHeld

    signal toggleOrganizerRequested()

    readonly property Item effectiveBackdropSource: backdropSourceItem
        ? backdropSourceItem
        : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null)
    readonly property bool hasOpenOverlay: downloadsPopup._openIntent || workspaceEditorPopup.visible
    readonly property bool showOrganizerToggle: Boolean(tabManager && tabManager.workspaceCount >= 2 && tabManager.nonAutomationWorkspaceCount() >= 2)
    readonly property int sideSlotWidth: showOrganizerToggle ? (2 * Theme.utilityBtn + 4) : Theme.utilityBtn
    readonly property bool stripHovered: bottomStripHover.hovered || dlMouse.containsMouse || addWsMouse.containsMouse || orgMouse.containsMouse || hoveredForTesting
    readonly property bool downloadsRevealed: hasUntouchedDownloads || stripHovered || downloadsPopup.visible
    readonly property bool newWorkspaceRevealed: stripHovered || workspaceEditorPopup.visible
    readonly property bool organizerRevealed: showOrganizerToggle && (stripHovered || organizerOpen || workspaceEditorPopup.visible)

    implicitHeight: Theme.bottomStripH

    readonly property var accentSwatches: [
        "#7AA2F7",
        "#9ECE6A",
        "#E0AF68",
        "#F7768E",
        "#BB9AF7",
        "#7DCFFF"
    ]

    function spaceSwitcherHit(globalX, globalY) {
        return spaceSwitcher.hitTestDot(globalX, globalY)
    }

    function spaceDotItemFor(workspaceId) {
        return spaceSwitcher.dotItemFor(workspaceId)
    }

    function pulseSpaceDotAbsorb(workspaceId) {
        spaceSwitcher.pulseAbsorb(workspaceId)
    }

    function cancelSpaceReorder() {
        spaceSwitcher.cancelReorder()
    }

    function positionUpwardPopup(popupObj, anchorItem, desiredW, desiredH) {
        if (!anchorItem)
            return false
        var targetParent = Overlay.overlay
        if (!targetParent) {
            var cur = anchorItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        if (targetParent)
            popupObj.parent = targetParent
        else
            targetParent = popupObj.parent
        if (!targetParent)
            return false

        var mapped = anchorItem.mapToItem(targetParent, 0, 0)
        var margin = 6
        var px = mapped.x
        var py = mapped.y - desiredH - 6
        var maxX = Math.max(margin, targetParent.width - desiredW - margin)
        var maxY = Math.max(margin, targetParent.height - desiredH - margin)

        popupObj.width = desiredW
        popupObj.height = desiredH
        popupObj.x = Math.round(Math.max(margin, Math.min(px, maxX)))
        popupObj.y = Math.round(Math.max(margin, Math.min(py, maxY)))
        return true
    }

    function openUpwardPopup(popupObj, anchorItem, desiredW, desiredH) {
        if (positionUpwardPopup(popupObj, anchorItem, desiredW, desiredH))
            popupObj.open()
    }

    function formatDownloadBytes(bytes) {
        var b = Number(bytes)
        if (!isFinite(b) || b < 0)
            return ""
        if (b < 1024)
            return Math.round(b) + " B"
        if (b < 1024 * 1024)
            return (b / 1024).toFixed(1) + " KB"
        if (b < 1024 * 1024 * 1024)
            return (b / (1024 * 1024)).toFixed(1) + " MB"
        return (b / (1024 * 1024 * 1024)).toFixed(2) + " GB"
    }

    function friendlyDownloadError(rawError) {
        var lower = String(rawError || "").trim().toLowerCase()
        if (lower.length === 0)
            return qsTr("Download failed")
        if (lower.indexOf("cancel") >= 0)
            return qsTr("Cancelled")
        if (lower.indexOf("timeout") >= 0 || lower.indexOf("timed out") >= 0)
            return qsTr("Connection timed out")
        if (lower.indexOf("dns") >= 0 || lower.indexOf("resolve") >= 0 || lower.indexOf("host") >= 0)
            return qsTr("Server not found")
        if (lower.indexOf("tls") >= 0 || lower.indexOf("ssl") >= 0 || lower.indexOf("cert") >= 0)
            return qsTr("Secure connection failed")
        if (lower.indexOf("network") >= 0 || lower.indexOf("connect") >= 0 || lower.indexOf("reset") >= 0 || lower.indexOf("refused") >= 0)
            return qsTr("Network error")
        if (lower.indexOf("space") >= 0 || lower.indexOf("disk") >= 0 || lower.indexOf("enospc") >= 0)
            return qsTr("Not enough disk space")
        if (lower.indexOf("permission") >= 0 || lower.indexOf("denied") >= 0 || lower.indexOf("read-only") >= 0)
            return qsTr("Could not save file")
        return qsTr("Download failed")
    }

    function downloadStatusText(item) {
        if (!item)
            return ""
        var st = String(item.state || "")
        var rx = Number(item.receivedBytes || 0)
        var tot = Number(item.totalBytes !== undefined ? item.totalBytes : -1)
        if (st === "downloading") {
            if (tot > 0)
                return formatDownloadBytes(rx) + " / " + formatDownloadBytes(tot)
            return rx > 0 ? formatDownloadBytes(rx) : qsTr("Downloading\u2026")
        }
        if (st === "completed") {
            var sizeStr = tot > 0 ? formatDownloadBytes(tot) : (rx > 0 ? formatDownloadBytes(rx) : "")
            return sizeStr.length > 0 ? (sizeStr + " \u00B7 " + qsTr("Completed")) : qsTr("Completed")
        }
        if (st === "cancelled")
            return qsTr("Cancelled")
        if (st === "failed")
            return friendlyDownloadError(item.error)
        return st
    }

    function desiredDownloadsPopupHeight() {
        var count = DownloadsManager.items ? DownloadsManager.items.length : 0
        if (count === 0)
            return 92
        return Math.min(340, 52 + count * 56)
    }

    function openDownloadsPopover() {
        DownloadsManager.markAllTouched()
        var w = (DownloadsManager.items && DownloadsManager.items.length > 0) ? 296 : 244
        openUpwardPopup(downloadsPopup, downloadsSlot, w, desiredDownloadsPopupHeight())
    }

    function openCreateWorkspacePopover() {
        workspaceEditorPopup.editingWorkspaceId = ""
        wsNameInput.text = ""
        wsIconInput.text = ""
        workspaceEditorPopup.selectedAccent = bottomStrip.accentSwatches[0]
        openUpwardPopup(workspaceEditorPopup, newWorkspaceSlot, 236, 178)
        wsNameInput.forceActiveFocus()
    }

    function openEditWorkspacePopover(wsId, wsName, wsIcon, wsAccent, anchorItem) {
        workspaceEditorPopup.editingWorkspaceId = wsId
        wsNameInput.text = wsName
        wsIconInput.text = wsIcon
        workspaceEditorPopup.selectedAccent = wsAccent ? String(wsAccent) : bottomStrip.accentSwatches[0]
        openUpwardPopup(workspaceEditorPopup, anchorItem || newWorkspaceSlot, 236, 228)
        wsNameInput.forceActiveFocus()
        wsNameInput.selectAll()
    }

    // Floating Space-dot drop chip above the hovered dot (RAV-47 §3.3)
    Item {
        id: spaceDropChipLayer
        anchors.fill: parent
        z: 50
        enabled: false

        readonly property var targetInfo: bottomStrip.spaceDropTargetWorkspaceId.length > 0
            ? spaceSwitcher.dotInfoFor(bottomStrip.spaceDropTargetWorkspaceId)
            : null
        readonly property bool chipActive: targetInfo !== null && bottomStrip.spaceDropState.length > 0

        Rectangle {
            id: spaceDropChip
            objectName: "spaceDotDropChip"
            visible: opacity > 0.01
            opacity: spaceDropChipLayer.chipActive ? 1.0 : 0.0
            height: 22
            width: Math.min(bottomStrip.width, chipRow.implicitWidth + 14)
            radius: 6
            color: bottomStrip.spaceDropState === "confirm" ? Theme.settingsWarningFill : Theme.popover
            border.width: 1
            border.color: bottomStrip.spaceDropState === "confirm"
                ? Theme.settingsWarningStroke
                : (bottomStrip.spaceDropState === "blocked" ? Theme.settingsDangerStroke : Theme.popoverStroke)
            y: -height - 6
            x: {
                var info = spaceDropChipLayer.targetInfo
                if (!info || !info.item)
                    return Math.round((bottomStrip.width - width) * 0.5)
                var mapped = info.item.mapToItem(bottomStrip, info.item.width * 0.5, 0)
                return Math.round(Math.max(0, Math.min(mapped.x - width * 0.5, bottomStrip.width - width)))
            }

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.hoverInMs
                    easing.type: Easing.OutCubic
                }
            }

            Row {
                id: chipRow
                anchors.centerIn: parent
                spacing: 4

                WonderIcon {
                    visible: bottomStrip.spaceDropState === "confirm"
                    name: "lock"
                    opticalSize: 12
                    color: Theme.settingsWarningTone
                    anchors.verticalCenter: parent.verticalCenter
                }

                Text {
                    text: {
                        var info = spaceDropChipLayer.targetInfo
                        if (!info)
                            return ""
                        if (bottomStrip.spaceDropState === "blocked") {
                            return bottomStrip.spaceDropBlockedReason === "assistant-active"
                                ? qsTr("Assistant busy")
                                : qsTr("Can't move here")
                        }
                        if (bottomStrip.spaceDropState === "confirm") {
                            return qsTr("Move to %1").arg(info.name) + " \u00B7 "
                                + (info.isSandboxed ? qsTr("Sandboxed") : qsTr("Shared"))
                        }
                        return qsTr("Move to %1").arg(info.name)
                    }
                    textFormat: Text.PlainText
                    color: bottomStrip.spaceDropState === "confirm" ? Theme.textSecondary : Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
        }
    }

    HoverHandler {
        id: bottomStripHover
        objectName: "bottomStripHover"
    }

    RowLayout {
        anchors.fill: parent
        spacing: 4

        // Symmetrical outer slot keeps SpaceSwitcher strictly centered whether [⤓] or organizer toggle is hidden/revealed (§4.1).
        Item {
            id: downloadsSlot
            Layout.preferredWidth: bottomStrip.sideSlotWidth
            Layout.preferredHeight: Theme.utilityBtn

            Rectangle {
                id: downloadsBtn
                objectName: "downloadsButton"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: Theme.utilityBtn
                height: Theme.utilityBtn
                radius: Theme.radiusButton
                opacity: bottomStrip.downloadsRevealed ? 1.0 : 0.0
                visible: opacity > 0.01
                enabled: bottomStrip.downloadsRevealed
                color: dlMouse.pressed
                    ? Theme.fillPressed
                    : ((dlMouse.containsMouse || downloadsPopup.visible) ? Theme.fillButtonHover : "transparent")

                Behavior on opacity {
                    enabled: !Motion.reducedMotion
                    NumberAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeOutCurve
                    }
                }

                AnimatedDownloadIcon {
                    id: downloadsBtnIcon
                    objectName: "downloadsButtonIcon"
                    anchors.centerIn: parent
                    hovered: dlMouse.containsMouse
                    pressed: dlMouse.pressed
                    open: downloadsPopup.visible
                    color: (dlMouse.containsMouse || downloadsPopup.visible) ? Theme.iconPrimary : Theme.iconSecondary
                }

                // Subtle accent dot badge while untouched or active downloads exist (RAV-35)
                Rectangle {
                    id: downloadsUntouchedBadge
                    objectName: "downloadsUntouchedBadge"
                    visible: bottomStrip.hasUntouchedDownloads
                    width: 6
                    height: 6
                    radius: 3
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.topMargin: 3
                    anchors.rightMargin: 3
                    color: Theme.workspaceAccent
                }

                MouseArea {
                    id: dlMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: downloadsBtn.enabled
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (downloadsPopup.visible)
                            downloadsPopup.close()
                        else
                            bottomStrip.openDownloadsPopover()
                    }
                }
            }
        }

        // Centered SpaceSwitcher (§4.3 & RAV-47 §3.3)
        SpaceSwitcher {
            id: spaceSwitcher
            objectName: "spaceSwitcher"
            Layout.fillWidth: true
            Layout.preferredHeight: 24
            tabManager: bottomStrip.tabManager
            dropTargetWorkspaceId: bottomStrip.spaceDropTargetWorkspaceId
            dropState: bottomStrip.spaceDropState
            dropBlockedReason: bottomStrip.spaceDropBlockedReason
            dragActive: bottomStrip.dragActive
            suppressTooltips: workspaceEditorPopup.visible || downloadsPopup.visible
            mediaPlayingWorkspaceIds: bottomStrip.mediaPlayingWorkspaceIds
            mediaLitWorkspaceId: bottomStrip.mediaLitWorkspaceId
            funnelWorkspaceId: bottomStrip.funnelWorkspaceId
            onEditWorkspaceRequested: function(wsId, wsName, wsIcon, wsAccent, anchor) {
                bottomStrip.openEditWorkspacePopover(wsId, wsName, wsIcon, wsAccent, anchor)
            }
        }

        // Symmetrical right slot holds [Organize Spaces] (left of +) and [+ New Workspace] (§4.1).
        Item {
            id: newWorkspaceSlot
            Layout.preferredWidth: bottomStrip.sideSlotWidth
            Layout.preferredHeight: Theme.utilityBtn

            Rectangle {
                id: organizeSpacesBtn
                objectName: "organizeSpacesButton"
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: Theme.utilityBtn
                height: Theme.utilityBtn
                radius: Theme.radiusButton
                opacity: bottomStrip.organizerRevealed ? 1.0 : 0.0
                visible: bottomStrip.showOrganizerToggle && opacity > 0.01
                enabled: bottomStrip.organizerRevealed
                color: orgMouse.pressed
                    ? Theme.fillPressed
                    : (bottomStrip.organizerOpen
                        ? Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.22 : 0.16)
                        : (orgMouse.containsMouse ? Theme.fillButtonHover : "transparent"))

                Behavior on opacity {
                    enabled: !Motion.reducedMotion
                    NumberAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeOutCurve
                    }
                }

                AnimatedSidebarIcon {
                    id: organizeSpacesIcon
                    objectName: "organizeSpacesButtonIcon"
                    anchors.centerIn: parent
                    opticalSize: 16
                    dual: true
                    dualActive: bottomStrip.organizerOpen
                    side: RavelConfig.sidebarSide
                    hovered: orgMouse.containsMouse
                    pressed: orgMouse.pressed
                    color: bottomStrip.organizerOpen
                        ? Theme.workspaceAccent
                        : (orgMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary)
                }

                MouseArea {
                    id: orgMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: organizeSpacesBtn.enabled
                    cursorShape: Qt.PointingHandCursor
                    onClicked: bottomStrip.toggleOrganizerRequested()
                }
            }

            Rectangle {
                id: newWorkspaceBtn
                objectName: "newWorkspaceButton"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: Theme.utilityBtn
                height: Theme.utilityBtn
                radius: Theme.radiusButton
                opacity: bottomStrip.newWorkspaceRevealed ? 1.0 : 0.0
                visible: opacity > 0.01
                enabled: bottomStrip.newWorkspaceRevealed
                color: addWsMouse.pressed
                    ? Theme.fillPressed
                    : ((addWsMouse.containsMouse || workspaceEditorPopup.visible) ? Theme.fillButtonHover : "transparent")

                Behavior on opacity {
                    enabled: !Motion.reducedMotion
                    NumberAnimation {
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeOutCurve
                    }
                }

                AnimatedPlusIcon {
                    id: newWorkspaceBtnIcon
                    objectName: "newWorkspaceButtonIcon"
                    anchors.centerIn: parent
                    hovered: addWsMouse.containsMouse
                    pressed: addWsMouse.pressed
                    color: (addWsMouse.containsMouse || workspaceEditorPopup.visible) ? Theme.iconPrimary : Theme.iconSecondary
                }

                MouseArea {
                    id: addWsMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: newWorkspaceBtn.enabled
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    cursorShape: Qt.PointingHandCursor
                    onClicked: function(mouse) {
                        if (mouse.button === Qt.RightButton && bottomStrip.tabManager) {
                            bottomStrip.openEditWorkspacePopover(
                                bottomStrip.tabManager.activeWorkspaceId,
                                bottomStrip.tabManager.activeWorkspaceName,
                                "",
                                bottomStrip.tabManager.activeWorkspaceAccent,
                                newWorkspaceSlot)
                        } else {
                            newWorkspaceBtnIcon.impulse()
                            bottomStrip.openCreateWorkspacePopover()
                        }
                    }
                }
            }
        }
    }

    // Upward-opening Downloads PopoverCard backed by real DownloadsManager (RAV-35)
    Popup {
        id: downloadsPopup
        objectName: "downloadsPopover"
        popupType: Popup.Item
        modal: false
        enabled: _openIntent
        focus: _openIntent
        padding: 10
        margins: 6
        clip: false
        z: 110
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        transformOrigin: Item.BottomLeft
        property int openEpoch: 0
        property bool _openIntent: false

        function syncTransitions() {
            if (visible)
                return
            if (!Motion.fadesAllowed) {
                enter = null
                exit = null
            } else if (Motion.reducedMotion) {
                dlEnterReducedOpAnim.duration = Motion.fade(Motion.reducedFade)
                dlExitReducedOpAnim.duration = Motion.fade(90)
                enter = _dlEnterReduced
                exit = _dlExitReduced
            } else {
                dlEnterFullOpAnim.duration = Motion.quick
                dlEnterFullScaleAnim.duration = Motion.quick
                dlExitFullOpAnim.duration = Motion.fast
                dlExitFullScaleAnim.duration = Motion.fast
                enter = _dlEnterFull
                exit = _dlExitFull
            }
        }

        Component.onCompleted: syncTransitions()
        onAboutToShow: {
            openEpoch += 1
            _openIntent = true
        }
        onAboutToHide: _openIntent = false
        onClosed: {
            _openIntent = false
            syncTransitions()
        }

        Connections {
            target: Motion
            function onModeChanged() {
                if (!downloadsPopup.visible) {
                    downloadsPopup.syncTransitions()
                } else if (!downloadsPopup._openIntent) {
                    downloadsPopup.visible = false
                    downloadsPopup.syncTransitions()
                }
            }
        }

        property Transition _dlEnterFull: Transition {
            ParallelAnimation {
                NumberAnimation {
                    id: dlEnterFullOpAnim
                    property: "opacity"
                    from: 0.0
                    to: 1.0
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
                NumberAnimation {
                    id: dlEnterFullScaleAnim
                    property: "scale"
                    from: 0.96
                    to: 1.0
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }
        property Transition _dlEnterReduced: Transition {
            NumberAnimation {
                id: dlEnterReducedOpAnim
                property: "opacity"
                from: 0.0
                to: 1.0
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
        property Transition _dlExitFull: Transition {
            ParallelAnimation {
                onStarted: downloadsPopup._openIntent = false
                NumberAnimation {
                    id: dlExitFullOpAnim
                    property: "opacity"
                    from: 1.0
                    to: 0.0
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeInCurve
                }
                NumberAnimation {
                    id: dlExitFullScaleAnim
                    property: "scale"
                    from: 1.0
                    to: 0.98
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeInCurve
                }
            }
        }
        property Transition _dlExitReduced: Transition {
            NumberAnimation {
                id: dlExitReducedOpAnim
                onStarted: downloadsPopup._openIntent = false
                property: "opacity"
                from: 1.0
                to: 0.0
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }
        // enter/exit are synced by syncTransitions() only when !visible so changing
        // Motion.mode mid-exit never cancels QQuickPopup's exit transition.

        readonly property var downloadItems: DownloadsManager.items || []
        readonly property bool hasClearableItems: {
            for (var i = 0; i < downloadItems.length; ++i) {
                if (String(downloadItems[i].state) !== "downloading")
                    return true
            }
            return false
        }

        Connections {
            target: DownloadsManager
            function onDownloadsChanged() {
                if (downloadsPopup._openIntent) {
                    var nextH = bottomStrip.desiredDownloadsPopupHeight()
                    var nextW = (DownloadsManager.items && DownloadsManager.items.length > 0) ? 296 : 244
                    if (Math.abs(downloadsPopup.height - nextH) > 1 || Math.abs(downloadsPopup.width - nextW) > 1)
                        bottomStrip.positionUpwardPopup(downloadsPopup, downloadsSlot, nextW, nextH)
                }
            }
        }

        background: Item {
            SoftShadow {
                objectName: "downloadsSoftShadow"
                anchors.fill: parent
                radius: Theme.radiusControl
                blurSigma: 12.0
                spread: 28.0
                offsetY: 6.0
                active: downloadsPopup.visible && downloadsPopup.opacity > 0.01
            }
            FrostedBackdrop {
                id: downloadsFrostedBackdrop
                objectName: "downloadsFrostedBackdrop"
                anchors.fill: parent
                sourceItem: bottomStrip.effectiveBackdropSource
                active: downloadsPopup.visible && downloadsPopup.opacity > 0.01
                sourceOffsetX: downloadsPopup.x
                sourceOffsetY: downloadsPopup.y
                radius: Theme.radiusControl
                borderWidth: Theme.borderWidth
            }
        }

        contentItem: ColumnLayout {
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Text {
                    text: qsTr("Downloads")
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    Layout.fillWidth: true
                }

                Rectangle {
                    id: clearDownloadsBtn
                    objectName: "downloadsClearButton"
                    visible: downloadsPopup.hasClearableItems
                    Layout.preferredWidth: clearDlLabel.implicitWidth + 12
                    Layout.preferredHeight: 20
                    radius: Theme.radiusClose
                    color: clearDlMouse.containsMouse ? Theme.fillButtonHover : "transparent"

                    Text {
                        id: clearDlLabel
                        anchors.centerIn: parent
                        text: qsTr("Clear")
                        color: clearDlMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: clearDlMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: DownloadsManager.clearCompleted()
                    }
                }
            }

            Text {
                objectName: "downloadsEmptyText"
                visible: downloadsPopup.downloadItems.length === 0
                Layout.fillWidth: true
                text: qsTr("No recent downloads.")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
            }

            ListView {
                id: downloadsListView
                objectName: "downloadsListView"
                visible: downloadsPopup.downloadItems.length > 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                boundsBehavior: Flickable.StopAtBounds
                model: downloadsPopup.downloadItems

                delegate: Rectangle {
                    id: dlRow
                    required property int index
                    required property var modelData
                    objectName: "downloadRow_" + index

                    readonly property string dlId: String(modelData.id || "")
                    readonly property string dlState: String(modelData.state || "")
                    readonly property bool isDownloading: dlState === "downloading"
                    readonly property bool isCompleted: dlState === "completed"
                    readonly property real dlProgress: Math.max(0.0, Math.min(1.0, Number(modelData.progress || 0)))

                    width: downloadsListView.width
                    height: 50
                    radius: Theme.radiusRow
                    color: dlRowMouse.containsMouse ? Theme.fillHover : Theme.fillMuted

                    // RAV-76 / item 16: Downloads list rows rise 5 px, 25 ms apart, bottom first (Arc).
                    property real staggerOpacity: 1.0
                    property real staggerY: 0.0
                    opacity: staggerOpacity
                    transform: Translate { y: dlRow.staggerY }

                    function playStagger() {
                        dlStaggerAnim.stop()
                        if (!downloadsPopup.visible || !Motion.fadesAllowed) {
                            dlRow.staggerOpacity = 1.0
                            dlRow.staggerY = 0.0
                            return
                        }
                        var visibleCount = Math.min(downloadsListView.count, 6)
                        if (dlRow.index >= visibleCount) {
                            dlRow.staggerOpacity = 1.0
                            dlRow.staggerY = 0.0
                            return
                        }
                        var fromBottom = Math.max(0, visibleCount - 1 - dlRow.index)
                        dlStaggerPause.duration = Motion.reducedMotion ? 0 : Math.min(fromBottom * 25, 150)
                        dlRow.staggerOpacity = 0.0
                        dlRow.staggerY = Motion.reducedMotion ? 0.0 : 5.0
                        dlStaggerAnim.start()
                    }

                    Component.onCompleted: playStagger()
                    Connections {
                        target: downloadsPopup
                        function onOpenEpochChanged() { dlRow.playStagger() }
                    }

                    SequentialAnimation {
                        id: dlStaggerAnim
                        PauseAnimation { id: dlStaggerPause; duration: 0 }
                        ParallelAnimation {
                            NumberAnimation {
                                target: dlRow
                                property: "staggerOpacity"
                                from: 0.0
                                to: 1.0
                                duration: Motion.reducedMotion ? Motion.fade(Motion.reducedFade) : Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                            NumberAnimation {
                                target: dlRow
                                property: "staggerY"
                                from: Motion.reducedMotion ? 0.0 : 5.0
                                to: 0.0
                                duration: Motion.reducedMotion ? 0 : Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                        }
                    }

                    MouseArea {
                        id: dlRowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.NoButton
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 6
                        anchors.topMargin: 6
                        anchors.bottomMargin: 6
                        spacing: 3

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 4

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 1

                                Text {
                                    Layout.fillWidth: true
                                    text: String(dlRow.modelData.filename || qsTr("download"))
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall + 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideMiddle
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: bottomStrip.downloadStatusText(dlRow.modelData)
                                    color: dlRow.dlState === "failed" ? Theme.danger : Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall - 1
                                    font.weight: Theme.fontWeightRegular
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                }
                            }

                            // Cancel button while active
                            Rectangle {
                                objectName: "downloadCancelButton_" + dlRow.index
                                visible: dlRow.isDownloading
                                Layout.preferredWidth: 22
                                Layout.preferredHeight: 22
                                radius: Theme.radiusClose
                                color: cancelDlMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                                Accessible.role: Accessible.Button
                                Accessible.name: qsTr("Cancel download")

                                WonderIcon {
                                    anchors.centerIn: parent
                                    name: "close"
                                    opticalSize: 16
                                    color: cancelDlMouse.containsMouse ? Theme.danger : Theme.iconSecondary
                                }

                                ToolTip.visible: cancelDlMouse.containsMouse
                                ToolTip.delay: 450
                                ToolTip.text: qsTr("Cancel download")

                                MouseArea {
                                    id: cancelDlMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: DownloadsManager.cancelDownload(dlRow.dlId)
                                }
                            }

                            // Open file button when completed
                            Rectangle {
                                objectName: "downloadOpenButton_" + dlRow.index
                                visible: dlRow.isCompleted
                                Layout.preferredWidth: 22
                                Layout.preferredHeight: 22
                                radius: Theme.radiusClose
                                color: openDlMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                                Accessible.role: Accessible.Button
                                Accessible.name: qsTr("Open file")

                                WonderIcon {
                                    anchors.centerIn: parent
                                    name: "external-link"
                                    opticalSize: 16
                                    color: openDlMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                                }

                                ToolTip.visible: openDlMouse.containsMouse
                                ToolTip.delay: 450
                                ToolTip.text: qsTr("Open file")

                                MouseArea {
                                    id: openDlMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: DownloadsManager.openDownload(dlRow.dlId)
                                }
                            }

                            // Reveal containing folder button when completed
                            Rectangle {
                                objectName: "downloadRevealButton_" + dlRow.index
                                visible: dlRow.isCompleted
                                Layout.preferredWidth: 22
                                Layout.preferredHeight: 22
                                radius: Theme.radiusClose
                                color: revealDlMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                                Accessible.role: Accessible.Button
                                Accessible.name: qsTr("Show in folder")

                                WonderIcon {
                                    anchors.centerIn: parent
                                    name: "folder-open"
                                    opticalSize: 16
                                    color: revealDlMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                                }

                                ToolTip.visible: revealDlMouse.containsMouse
                                ToolTip.delay: 450
                                ToolTip.text: qsTr("Show in folder")

                                MouseArea {
                                    id: revealDlMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: DownloadsManager.revealDownload(dlRow.dlId)
                                }
                            }
                        }

                        // Thin progress bar while downloading
                        Rectangle {
                            visible: dlRow.isDownloading
                            Layout.fillWidth: true
                            Layout.preferredHeight: 3
                            radius: 1.5
                            color: Theme.stroke

                            Rectangle {
                                width: Math.max(4, Math.round(parent.width * dlRow.dlProgress))
                                height: parent.height
                                radius: 1.5
                                color: Theme.workspaceAccent
                            }
                        }
                    }
                }
            }
        }
    }

    // Upward-opening Create / Edit Workspace PopoverCard (§2.10 & §4.3)
    Popup {
        id: workspaceEditorPopup
        objectName: "workspaceEditorPopover"
        property string editingWorkspaceId: ""
        property color selectedAccent: "#7AA2F7"
        property int _orderRev: 0

        readonly property bool isEditing: editingWorkspaceId.length > 0
        readonly property int editingVisibleIndex: {
            void workspaceEditorPopup._orderRev
            return (isEditing && bottomStrip.tabManager)
                ? bottomStrip.tabManager.workspaceVisibleIndex(editingWorkspaceId)
                : -1
        }
        readonly property int visibleSpaceCount: {
            void workspaceEditorPopup._orderRev
            return bottomStrip.tabManager ? bottomStrip.tabManager.visibleWorkspaceCount() : 0
        }
        readonly property bool canMoveLeft: isEditing && editingVisibleIndex > 0
        readonly property bool canMoveRight: isEditing && editingVisibleIndex >= 0 && editingVisibleIndex < visibleSpaceCount - 1

        Connections {
            target: bottomStrip.tabManager
            ignoreUnknownSignals: true
            function onWorkspacesChanged() {
                workspaceEditorPopup._orderRev++
            }
        }

        popupType: Popup.Item
        modal: false
        focus: true
        padding: 10
        margins: 6
        clip: false
        z: 110
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        function saveWorkspace() {
            if (!bottomStrip.tabManager)
                return
            var name = wsNameInput.text.trim()
            var icon = wsIconInput.text.trim()
            if (isEditing) {
                bottomStrip.tabManager.updateWorkspace(editingWorkspaceId, name, icon, selectedAccent)
            } else {
                var newId = bottomStrip.tabManager.createWorkspace(name, icon, selectedAccent)
                if (newId.length > 0)
                    bottomStrip.tabManager.switchWorkspace(newId)
            }
            workspaceEditorPopup.close()
        }

        background: Item {
            SoftShadow {
                objectName: "workspaceEditorSoftShadow"
                anchors.fill: parent
                radius: Theme.radiusControl
                blurSigma: 12.0
                spread: 28.0
                offsetY: 6.0
                active: workspaceEditorPopup.visible && workspaceEditorPopup.opacity > 0.01
            }
            FrostedBackdrop {
                id: workspaceEditorFrostedBackdrop
                objectName: "workspaceEditorFrostedBackdrop"
                anchors.fill: parent
                sourceItem: bottomStrip.effectiveBackdropSource
                active: workspaceEditorPopup.visible && workspaceEditorPopup.opacity > 0.01
                sourceOffsetX: workspaceEditorPopup.x
                sourceOffsetY: workspaceEditorPopup.y
                radius: Theme.radiusControl
                borderWidth: Theme.borderWidth
            }
        }

        contentItem: ColumnLayout {
            spacing: 8

            Text {
                text: workspaceEditorPopup.isEditing ? qsTr("Edit Space") : qsTr("New Space")
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            // Name & optional icon inputs
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    Layout.preferredWidth: 36
                    Layout.preferredHeight: 28
                    radius: Theme.radiusRow - 1
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: wsIconInput.activeFocus ? Theme.focusRing : Theme.stroke

                    Text {
                        anchors.centerIn: parent
                        text: "\u25CF"
                        color: Theme.textTertiary
                        font.pixelSize: 10
                        visible: wsIconInput.text.length === 0
                    }

                    TextInput {
                        id: wsIconInput
                        objectName: "workspaceIconInput"
                        anchors.fill: parent
                        horizontalAlignment: TextInput.AlignHCenter
                        verticalAlignment: TextInput.AlignVCenter
                        maximumLength: 2
                        color: Theme.textPrimary
                        selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                        font.family: Theme.fontFamily
                        font.pixelSize: 13
                        font.hintingPreference: Font.PreferNoHinting
                        onAccepted: workspaceEditorPopup.saveWorkspace()
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: Theme.radiusRow - 1
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: wsNameInput.activeFocus ? Theme.focusRing : Theme.stroke

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: 8
                        text: qsTr("Space name")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        visible: wsNameInput.text.length === 0
                    }

                    TextInput {
                        id: wsNameInput
                        objectName: "workspaceNameInput"
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.textPrimary
                        selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        clip: true
                        onAccepted: workspaceEditorPopup.saveWorkspace()
                    }
                }
            }

            // Accent color swatches
            Row {
                spacing: 8
                Repeater {
                    model: bottomStrip.accentSwatches
                    delegate: Rectangle {
                        required property string modelData
                        readonly property bool chosen: Qt.colorEqual(workspaceEditorPopup.selectedAccent, modelData)
                        width: 20
                        height: 20
                        radius: 10
                        color: modelData
                        border.width: chosen ? 2 : 1
                        border.color: chosen ? Theme.inkA(0.92) : Theme.inkA(0.22)

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: workspaceEditorPopup.selectedAccent = Qt.color(modelData)
                        }
                    }
                }
            }

            // Reorder Space buttons (editing only, keyboard reachable, disabled at ends)
            RowLayout {
                visible: workspaceEditorPopup.isEditing
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    id: moveLeftBtn
                    objectName: "workspaceMoveLeftButton"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: Theme.radiusRow - 1
                    enabled: workspaceEditorPopup.canMoveLeft
                    activeFocusOnTab: enabled
                    color: !enabled
                        ? Theme.fillMuted
                        : (moveLeftMouse.pressed
                            ? Theme.fillPressed
                            : (moveLeftMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted))
                    border.width: activeFocus ? 2 : 1
                    border.color: activeFocus ? Theme.focusRing : Theme.stroke
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Move left")

                    function triggerMove() {
                        if (!enabled || !bottomStrip.tabManager)
                            return
                        var hadFocus = activeFocus
                        bottomStrip.tabManager.moveWorkspaceByDelta(workspaceEditorPopup.editingWorkspaceId, -1)
                        if (hadFocus && !enabled) {
                            if (moveRightBtn.enabled)
                                moveRightBtn.forceActiveFocus()
                            else
                                wsNameInput.forceActiveFocus()
                        }
                    }

                    Keys.onReturnPressed: triggerMove()
                    Keys.onEnterPressed: triggerMove()
                    Keys.onSpacePressed: triggerMove()

                    Row {
                        anchors.centerIn: parent
                        spacing: 4

                        WonderIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            name: "chevron-left"
                            opticalSize: 14
                            color: moveLeftBtn.enabled ? Theme.iconPrimary : Theme.iconDisabled
                        }

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Move left")
                            color: moveLeftBtn.enabled ? Theme.textPrimary : Theme.textDisabled
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    MouseArea {
                        id: moveLeftMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: moveLeftBtn.enabled
                        cursorShape: moveLeftBtn.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: moveLeftBtn.triggerMove()
                    }
                }

                Rectangle {
                    id: moveRightBtn
                    objectName: "workspaceMoveRightButton"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: Theme.radiusRow - 1
                    enabled: workspaceEditorPopup.canMoveRight
                    activeFocusOnTab: enabled
                    color: !enabled
                        ? Theme.fillMuted
                        : (moveRightMouse.pressed
                            ? Theme.fillPressed
                            : (moveRightMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted))
                    border.width: activeFocus ? 2 : 1
                    border.color: activeFocus ? Theme.focusRing : Theme.stroke
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Move right")

                    function triggerMove() {
                        if (!enabled || !bottomStrip.tabManager)
                            return
                        var hadFocus = activeFocus
                        bottomStrip.tabManager.moveWorkspaceByDelta(workspaceEditorPopup.editingWorkspaceId, 1)
                        if (hadFocus && !enabled) {
                            if (moveLeftBtn.enabled)
                                moveLeftBtn.forceActiveFocus()
                            else
                                wsNameInput.forceActiveFocus()
                        }
                    }

                    Keys.onReturnPressed: triggerMove()
                    Keys.onEnterPressed: triggerMove()
                    Keys.onSpacePressed: triggerMove()

                    Row {
                        anchors.centerIn: parent
                        spacing: 4

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Move right")
                            color: moveRightBtn.enabled ? Theme.textPrimary : Theme.textDisabled
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        WonderIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            name: "chevron-right"
                            opticalSize: 14
                            color: moveRightBtn.enabled ? Theme.iconPrimary : Theme.iconDisabled
                        }
                    }

                    MouseArea {
                        id: moveRightMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: moveRightBtn.enabled
                        cursorShape: moveRightBtn.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: moveRightBtn.triggerMove()
                    }
                }
            }

            // Save / Cancel buttons
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Item { Layout.fillWidth: true }

                Rectangle {
                    id: cancelWsBtn
                    Layout.preferredWidth: 64
                    Layout.preferredHeight: 26
                    radius: Theme.radiusClose + 1
                    activeFocusOnTab: true
                    color: cancelWsMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted
                    border.width: activeFocus ? 2 : 0
                    border.color: Theme.focusRing
                    Keys.onReturnPressed: workspaceEditorPopup.close()
                    Keys.onEnterPressed: workspaceEditorPopup.close()
                    Keys.onSpacePressed: workspaceEditorPopup.close()

                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Cancel")
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: cancelWsMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: workspaceEditorPopup.close()
                    }
                }

                Rectangle {
                    id: saveWsBtn
                    objectName: "workspaceSaveButton"
                    Layout.preferredWidth: 64
                    Layout.preferredHeight: 26
                    radius: Theme.radiusClose + 1
                    activeFocusOnTab: true
                    color: workspaceEditorPopup.selectedAccent
                    border.width: activeFocus ? 2 : 0
                    border.color: Theme.focusRing
                    Keys.onReturnPressed: workspaceEditorPopup.saveWorkspace()
                    Keys.onEnterPressed: workspaceEditorPopup.saveWorkspace()
                    Keys.onSpacePressed: workspaceEditorPopup.saveWorkspace()

                    Text {
                        anchors.centerIn: parent
                        text: workspaceEditorPopup.isEditing ? qsTr("Save") : qsTr("Create")
                        color: Theme.accentText
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: workspaceEditorPopup.saveWorkspace()
                    }
                }
            }

            // Delete Workspace row (editing only, disabled when only 1 workspace remains)
            Rectangle {
                id: delWsBtn
                visible: workspaceEditorPopup.isEditing
                Layout.fillWidth: true
                Layout.preferredHeight: 26
                radius: Theme.radiusClose + 1
                activeFocusOnTab: visible && canDelete
                color: (delWsMouse.containsMouse && canDelete) ? Theme.withA(Theme.danger, 0.16) : "transparent"
                border.width: activeFocus ? 2 : 0
                border.color: Theme.focusRing
                readonly property bool canDelete: spaceSwitcher.count > 1
                    && bottomStrip.tabManager !== null
                    && !(workspaceEditorPopup.editingWorkspaceId.length > 0
                        && !bottomStrip.tabManager.isAutomationWorkspace(workspaceEditorPopup.editingWorkspaceId)
                        && bottomStrip.tabManager.nonAutomationWorkspaceCount() <= 1)
                function triggerDelete() {
                    if (!canDelete)
                        return
                    if (bottomStrip.tabManager)
                        bottomStrip.tabManager.requestDeleteWorkspace(workspaceEditorPopup.editingWorkspaceId)
                    workspaceEditorPopup.close()
                }
                Keys.onReturnPressed: triggerDelete()
                Keys.onEnterPressed: triggerDelete()
                Keys.onSpacePressed: triggerDelete()

                Text {
                    anchors.centerIn: parent
                    text: qsTr("Delete Space")
                    color: parent.canDelete ? Theme.danger : Theme.textDisabled
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: delWsMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: parent.canDelete
                    cursorShape: parent.canDelete ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: delWsBtn.triggerDelete()
                }
            }
        }
    }
}
