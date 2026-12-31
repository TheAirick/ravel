import "DisplayText.js" as DisplayText
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Session-jar boundary confirmation popover card (RAV-47 §3.4).
// Anchored to the triggering row, tile, or Space dot; default focus is Cancel.
GlassPopup {
    id: confirmCard

    property var tabManager: null
    signal feedback(string message, bool ok)
    readonly property bool automationMove: isFolder && pendingWorkspaceId === "automation"
    property Item ownerSidebar: null
    readonly property bool exposed: automationMove && opened && activeFocus && ownerSidebar !== null
        && ownerSidebar.windowActive && !ownerSidebar.externalOverlayOpen && !ownerSidebar.canvasMenuOpen
    property bool settled: false
    function restartDwell() {
        settled = false
        if (exposed)
            delay.restart()
    }
    Timer {
        id: delay
        interval: Motion.consentDwell
        onTriggered: confirmCard.settled = confirmCard.exposed && confirmCard.ownerSidebar.uncovered(confirmCard)
    }
    FrameAnimation {
        running: confirmCard.exposed
        onTriggered: if (!confirmCard.ownerSidebar.uncovered(confirmCard)) confirmCard.restartDwell()
    }
    onExposedChanged: restartDwell()
    onXChanged: if (automationMove) restartDwell()
    onYChanged: if (automationMove) restartDwell()
    onHeightChanged: if (automationMove) restartDwell()
    Connections {
        target: confirmCard.exposed ? confirmCard._hostWindow : null
        function onXChanged() { confirmCard.restartDwell() }
        function onYChanged() { confirmCard.restartDwell() }
    }

    property string pendingKind: ""
    property string sourceJar: ""
    property string targetJar: ""
    property string sourceSpace: ""
    property string sourceMembers: ""
    property string pendingId: ""
    property string pendingWorkspaceId: ""
    property var pendingOptions: ({})
    property string destName: ""
    property bool destOwnLogins: false
    property bool destSandboxed: false
    property bool isFolder: false
    property int tabCount: 1
    property string folderTitle: ""
    property bool unstackBeforeMove: false
    property bool unsplitBeforeMove: false

    wantsFocus: true
    padding: 0
    margins: 8
    z: zDropdown
    includeToolTipHost: false
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    width: 288
    height: Math.max(118, contentCol.implicitHeight + 24)

    function openFor(kind, id, wsId, anchorItem, options) {
        if (!tabManager || !wsId || wsId.length === 0)
            return
        var opts = options ? Object.assign({}, options) : {}
        var pre = tabManager.checkMoveToWorkspace(kind, String(id), wsId)
        if (!pre.ok)
            return

        sourceSpace = pre.sourceWorkspaceId
        sourceMembers = pre.memberIds.join(",")
        sourceJar = pre.fromJar
        targetJar = pre.toJar
        pendingKind = String(kind)
        pendingId = String(id)
        pendingWorkspaceId = String(wsId)
        pendingOptions = opts
        destName = String(pre.destName || tabManager.workspaceNameForId(wsId) || wsId)
        destSandboxed = Boolean(pre.destSandboxed)
        destOwnLogins = Boolean(pre.destOwnLogins)
        isFolder = (pendingKind === "group")
        tabCount = Math.max(1, Number(pre.tabCount || 1))
        folderTitle = String(opts._folderTitle || "")
        unstackBeforeMove = Boolean(opts._unstackBeforeMove)
        unsplitBeforeMove = Boolean(opts._unsplitBeforeMove)

        showAt(anchorItem, false)
    }

    function openForOperation(operation, tabId, destination, anchorItem) {
        if (!tabManager || !destination)
            return
        pendingKind = operation
        pendingId = String(tabId)
        pendingWorkspaceId = destination
        pendingOptions = ({})
        sourceSpace = tabManager.workspaceIdForTab(tabId)
        sourceJar = tabManager.sessionJarForWorkspace(sourceSpace)
        targetJar = tabManager.sessionJarForWorkspace(destination)
        destName = operation === "promote" ? qsTr("Essentials") : tabManager.workspaceNameForId(destination)
        destSandboxed = tabManager.isWorkspaceSandboxed(destination)
        destOwnLogins = Boolean(RavelConfig.spaceKeepsLogins(destination))
        isFolder = false
        tabCount = 1
        folderTitle = ""
        unstackBeforeMove = false
        unsplitBeforeMove = false
        showAt(anchorItem, true)
    }

    function showAt(anchorItem, centered) {
        confirmCard.resolveBackdropFrom(anchorItem)

        var targetParent = Overlay.overlay
        if (!targetParent && anchorItem) {
            var cur = anchorItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        if (targetParent)
            confirmCard.parent = targetParent
        else
            targetParent = confirmCard.parent
        if (!targetParent)
            return

        var cardW = confirmCard.width
        var cardH = confirmCard.height
        var margin = confirmCard.margins
        var px = centered ? (targetParent.width - cardW) / 2 : margin
        var py = centered ? (targetParent.height - cardH) / 2 : margin
        var mapped = !centered && anchorItem ? anchorItem.mapToItem(targetParent, 0, 0) : null
        if (mapped) {
            px = mapped.x
            var aboveY = mapped.y - cardH - 8
            var belowY = mapped.y + anchorItem.height + 8
            py = (aboveY >= margin) ? aboveY : belowY
        }
        var maxX = Math.max(margin, targetParent.width - cardW - margin)
        var maxY = Math.max(margin, targetParent.height - cardH - margin)
        confirmCard.x = Math.round(Math.max(margin, Math.min(px, maxX)))
        confirmCard.y = Math.round(Math.max(margin, Math.min(py, maxY)))
        var ax = mapped ? (mapped.x + anchorItem.width * 0.5) : (confirmCard.x + cardW * 0.5)
        var ay = mapped ? ((confirmCard.y < mapped.y) ? mapped.y : (mapped.y + anchorItem.height)) : (confirmCard.y + cardH * 0.5)
        confirmCard.updateAnchorOrigin(ax, ay, confirmCard.x, confirmCard.y)
        confirmCard.open()
        cancelBtn.forceActiveFocus()
    }

    function cancelMove() {
        pendingKind = ""
        pendingId = ""
        pendingWorkspaceId = ""
        pendingOptions = ({})
        unstackBeforeMove = false
        unsplitBeforeMove = false
        if (visible)
            close()
    }

    function executeMove(kind, id, wsId, options) {
        if (!tabManager || !wsId || wsId.length === 0)
            return false
        var opts = options ? Object.assign({}, options) : {}
        var doUnstack = Boolean(opts._unstackBeforeMove)
        var doUnsplit = Boolean(opts._unsplitBeforeMove)
        delete opts._folderTitle
        delete opts._unstackBeforeMove
        delete opts._unsplitBeforeMove
        if (doUnstack)
            tabManager.unstackTab(Number(id))
        if (doUnsplit)
            tabManager.unsplitTab(Number(id))
        var res
        if (kind === "group")
            res = tabManager.moveGroupToWorkspace(String(id), wsId, opts)
        else if (kind === "stack")
            res = tabManager.moveStackToWorkspace(String(id), wsId, opts)
        else if (kind === "split")
            res = tabManager.moveSplitGroupToWorkspace(String(id), wsId, opts)
        else
            res = tabManager.moveTabToWorkspace(Number(id), wsId, opts)
        if (kind === "group" && res && res.code === "assistant-active")
            feedback(qsTr("Pause agents before moving this folder."), false)
        if (kind === "group" && wsId === "automation" && res && res.ok)
            feedback(qsTr("Moved to Automation · Sharing is off"), true)
        return Boolean(res && res.ok)
    }

    function confirmMove() {
        if (!tabManager || pendingWorkspaceId.length === 0) {
            close()
            return
        }
        var kind = pendingKind
        var id = pendingId
        var wsId = pendingWorkspaceId
        var opts = pendingOptions ? Object.assign({}, pendingOptions) : {}
        if (["promote", "demote", "pin", "unpin", "undo"].includes(kind)) {
            var valid = tabManager.sessionJarForWorkspace(wsId) === targetJar
                && (kind === "undo" || (tabManager.workspaceIdForTab(Number(id)) === sourceSpace
                    && tabManager.sessionJarForWorkspace(sourceSpace) === sourceJar
                    && (kind === "promote" ? tabManager.defaultSharedWorkspaceId() : tabManager.activeWorkspaceId) === wsId))
            cancelMove()
            if (!valid)
                return
            if (kind === "undo")
                tabManager.undoLastWorkspaceMove(true)
            else if (kind === "pin" || kind === "unpin")
                tabManager.setTabPinned(Number(id), kind === "pin", true)
            else
                tabManager.setTabEssential(Number(id), kind === "promote", true)
            return
        }
        delete opts.confirmBoundary
        var pre = tabManager.checkMoveToWorkspace(kind, id, wsId, opts)
        if (!pre.ok && kind === "group" && pre.code === "assistant-active")
            feedback(qsTr("Pause agents before moving this folder."), false)
        if (automationMove && (!RavelConfig.automationSpaceEffectiveEnabled || !exposed || !settled
                || !ownerSidebar.uncovered(confirmCard))) {
            cancelMove()
            return
        }
        if (!pre.ok || pre.sourceWorkspaceId !== sourceSpace || pre.memberIds.join(",") !== sourceMembers
                || pre.destName !== destName || Boolean(pre.destOwnLogins) !== destOwnLogins
                || pre.fromJar !== sourceJar || pre.toJar !== targetJar
                || Math.max(1, Number(pre.tabCount || 1)) !== tabCount) {
            cancelMove()
            return
        }
        opts.confirmBoundary = true
        if (unstackBeforeMove)
            opts._unstackBeforeMove = true
        if (unsplitBeforeMove)
            opts._unsplitBeforeMove = true
        // N-2: Clear pending payload immediately so a double-click during exit animation cannot re-run the move.
        pendingKind = ""
        pendingId = ""
        pendingWorkspaceId = ""
        pendingOptions = ({})
        unstackBeforeMove = false
        unsplitBeforeMove = false
        close()

        executeMove(kind, id, wsId, opts)
    }

    readonly property string bodyText: {
        if (pendingKind === "promote")
            return qsTr("This tab will use your normal logins and appear in Essentials in all shared Spaces.")
        if (pendingKind === "undo")
            return qsTr("Move these tabs back and put their pages away? They will use the logins of their original Space.")
        if (automationMove && targetJar !== "shared")
            return qsTr("These tabs will reopen with separate logins. You may need to sign in again. Sharing will stop. Unsaved changes may be lost.")
        if (destOwnLogins)
            return qsTr("%1 has its own logins for assistants. Your personal logins stay behind.").arg(destName)
        if (destSandboxed) {
            if (isFolder) {
                var fname = folderTitle.length > 0 ? folderTitle : qsTr("this folder")
                return DisplayText.format(qsTr("All %n tabs in \u201C%1\u201D will reopen in %2 without your saved logins or cookies. Nothing loads until you open them.", "", tabCount), fname, destName)
            }
            return qsTr("This tab will reopen in %1 without your saved logins or cookies. Nothing loads until you open it.").arg(destName)
        }
        if (isFolder) {
            var fname2 = folderTitle.length > 0 ? folderTitle : qsTr("this folder")
            return DisplayText.format(qsTr("All %n tabs in \u201C%1\u201D will reopen in %2 using your normal logins. Nothing from the Sandbox comes with them.", "", tabCount), fname2, destName)
        }
        return qsTr("This tab will reopen in %1 using your normal logins. Nothing from the Sandbox comes with it.").arg(destName)
    }

    contentItem: Item {
        implicitWidth: confirmCard.width
        implicitHeight: contentCol.implicitHeight + 24

        ColumnLayout {
            id: contentCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 12
            spacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    text: confirmCard.automationMove ? qsTr("Move %1 to Automation?").arg(confirmCard.folderTitle)
                        : qsTr("Move to \u201C%1\u201D?").arg(confirmCard.destName)
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                }

                Rectangle {
                    Layout.preferredWidth: jarChipRow.implicitWidth + 10
                    Layout.preferredHeight: 20
                    radius: 5
                    color: Theme.settingsWarningFill
                    border.width: 1
                    border.color: Theme.settingsWarningStroke

                    Row {
                        id: jarChipRow
                        anchors.centerIn: parent
                        spacing: 4

                        WonderIcon {
                            name: "lock"
                            opticalSize: 12
                            color: Theme.settingsWarningTone
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        Text {
                            text: confirmCard.destOwnLogins ? qsTr("Own logins") : confirmCard.destSandboxed ? qsTr("Sandboxed") : qsTr("Shared")
                            textFormat: Text.PlainText
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                }
            }

            Text {
                Layout.fillWidth: true
                text: confirmCard.bodyText
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
                lineHeight: 1.32
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 6

                Item { Layout.fillWidth: true }

                Rectangle {
                    id: cancelBtn
                    objectName: "spaceMoveCancelButton"
                    focus: true
                    activeFocusOnTab: true
                    Layout.preferredWidth: cancelLabel.implicitWidth + 18
                    Layout.preferredHeight: 26
                    radius: Theme.radiusButton
                    color: cancelMouse.pressed
                        ? Theme.fillPressed
                        : (cancelMouse.containsMouse ? Theme.fillButtonHover : Theme.fillHover)
                    border.width: activeFocus ? 1.5 : 1
                    border.color: activeFocus ? Theme.focusRing : Theme.stroke

                    Keys.onReturnPressed: function(event) { if (!event.isAutoRepeat) confirmCard.cancelMove() }
                    Keys.onEnterPressed: function(event) { if (!event.isAutoRepeat) confirmCard.cancelMove() }
                    Keys.onEscapePressed: function(event) { if (!event.isAutoRepeat) confirmCard.cancelMove() }

                    Text {
                        id: cancelLabel
                        anchors.centerIn: parent
                        text: qsTr("Cancel")
                        textFormat: Text.PlainText
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: cancelMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: confirmCard.cancelMove()
                    }
                }

                Rectangle {
                    id: moveBtn
                    enabled: !confirmCard.automationMove || confirmCard.settled
                    property int pressedKey: 0
                    onActiveFocusChanged: pressedKey = 0
                    onEnabledChanged: pressedKey = 0
                    opacity: enabled ? 1 : 0.55
                    objectName: "spaceMoveConfirmButton"
                    activeFocusOnTab: true
                    Layout.preferredWidth: moveLabel.implicitWidth + 18
                    Layout.preferredHeight: 26
                    radius: Theme.radiusButton
                    color: moveMouse.pressed
                        ? Theme.withA(Theme.settingsWarningTone, 0.28)
                        : (moveMouse.containsMouse ? Theme.withA(Theme.settingsWarningTone, 0.22) : Theme.settingsWarningFill)
                    border.width: activeFocus ? 1.5 : 1
                    border.color: activeFocus ? Theme.focusRing : Theme.settingsWarningStroke

                    Keys.onPressed: event => {
                        if ([Qt.Key_Return, Qt.Key_Enter].includes(event.key)) {
                            event.accepted = true
                            if (!event.isAutoRepeat)
                                pressedKey = event.key
                        }
                    }
                    Keys.onReleased: event => {
                        if (event.key === pressedKey && !event.isAutoRepeat) {
                            pressedKey = 0
                            event.accepted = true
                            confirmCard.confirmMove()
                        }
                    }
                    Keys.onEscapePressed: function(event) { if (!event.isAutoRepeat) confirmCard.cancelMove() }

                    Text {
                        id: moveLabel
                        anchors.centerIn: parent
                        text: qsTr("Move & reopen")
                        textFormat: Text.PlainText
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: moveMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: confirmCard.confirmMove()
                    }
                }
            }
        }
    }
}
