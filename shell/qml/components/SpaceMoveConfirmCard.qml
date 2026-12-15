import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Session-jar boundary confirmation popover card (RAV-47 §3.4).
// Anchored to the triggering row, tile, or Space dot; default focus is Cancel.
Popup {
    id: confirmCard

    property var tabManager: null
    property string pendingKind: ""
    property string pendingId: ""
    property string pendingWorkspaceId: ""
    property var pendingOptions: ({})
    property string destName: ""
    property bool destSandboxed: false
    property bool isFolder: false
    property int tabCount: 1
    property string folderTitle: ""
    property bool unstackBeforeMove: false
    property bool unsplitBeforeMove: false
    property Item backdropSourceItem: null
    property Item _resolvedBackdropSource: null

    signal moveCancelled()

    popupType: Popup.Item
    modal: false
    focus: true
    padding: 0
    margins: 8
    clip: false
    z: 140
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

        pendingKind = String(kind)
        pendingId = String(id)
        pendingWorkspaceId = String(wsId)
        pendingOptions = opts
        destName = String(pre.destName || tabManager.workspaceNameForId(wsId) || wsId)
        destSandboxed = Boolean(pre.destSandboxed)
        isFolder = (pendingKind === "group")
        tabCount = Math.max(1, Number(pre.tabCount || 1))
        folderTitle = String(opts._folderTitle || "")
        unstackBeforeMove = Boolean(opts._unstackBeforeMove)
        unsplitBeforeMove = Boolean(opts._unsplitBeforeMove)

        var anchorWin = (anchorItem && anchorItem.Window) ? anchorItem.Window.window : null
        _resolvedBackdropSource = backdropSourceItem
            ? backdropSourceItem
            : (anchorWin && anchorWin.popoverBackdropSource ? anchorWin.popoverBackdropSource : null)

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
        var px = margin
        var py = margin
        if (anchorItem) {
            var mapped = anchorItem.mapToItem(targetParent, 0, 0)
            px = mapped.x
            var aboveY = mapped.y - cardH - 8
            var belowY = mapped.y + anchorItem.height + 8
            py = (aboveY >= margin) ? aboveY : belowY
        }
        var maxX = Math.max(margin, targetParent.width - cardW - margin)
        var maxY = Math.max(margin, targetParent.height - cardH - margin)
        confirmCard.x = Math.round(Math.max(margin, Math.min(px, maxX)))
        confirmCard.y = Math.round(Math.max(margin, Math.min(py, maxY)))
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
        moveCancelled()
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
        delete opts._folderTitle
        delete opts._unstackBeforeMove
        delete opts._unsplitBeforeMove
        opts.confirmBoundary = true
        var doUnstack = unstackBeforeMove
        var doUnsplit = unsplitBeforeMove
        // N-2: Clear pending payload immediately so a double-click during exit animation cannot re-run the move.
        pendingKind = ""
        pendingId = ""
        pendingWorkspaceId = ""
        pendingOptions = ({})
        unstackBeforeMove = false
        unsplitBeforeMove = false
        close()

        if (doUnstack)
            tabManager.unstackTab(Number(id))
        if (doUnsplit)
            tabManager.unsplitTab(Number(id))

        if (kind === "group")
            tabManager.moveGroupToWorkspace(id, wsId, opts)
        else if (kind === "stack")
            tabManager.moveStackToWorkspace(id, wsId, opts)
        else if (kind === "split")
            tabManager.moveSplitGroupToWorkspace(id, wsId, opts)
        else
            tabManager.moveTabToWorkspace(Number(id), wsId, opts)
    }

    readonly property string bodyText: {
        if (destSandboxed) {
            if (isFolder) {
                var fname = folderTitle.length > 0 ? folderTitle : qsTr("this folder")
                return qsTr("All %n tabs in \u201C%1\u201D will reopen in %2 without your saved logins or cookies. Nothing loads until you open them.", "", tabCount)
                    .arg(fname).arg(destName)
            }
            return qsTr("This tab will reopen in %1 without your saved logins or cookies. Nothing loads until you open it.").arg(destName)
        }
        if (isFolder) {
            var fname2 = folderTitle.length > 0 ? folderTitle : qsTr("this folder")
            return qsTr("All %n tabs in \u201C%1\u201D will reopen in %2 using your normal logins. Nothing from the Sandbox comes with them.", "", tabCount)
                .arg(fname2).arg(destName)
        }
        return qsTr("This tab will reopen in %1 using your normal logins. Nothing from the Sandbox comes with it.").arg(destName)
    }

    enter: Transition {
        enabled: Motion.scale > 0.0
        ParallelAnimation {
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
            ScaleAnimator {
                from: 0.96
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    exit: Transition {
        enabled: Motion.scale > 0.0
        OpacityAnimator {
            from: 1.0
            to: 0.0
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
    }

    background: Item {
        SoftShadow {
            anchors.fill: parent
            radius: Theme.radiusControl
            blurSigma: 14.0
            spread: 28.0
            offsetY: 8.0
            active: confirmCard.visible
        }
        FrostedBackdrop {
            anchors.fill: parent
            sourceItem: confirmCard._resolvedBackdropSource
            active: confirmCard.visible
            sourceOffsetX: confirmCard.x
            sourceOffsetY: confirmCard.y
            radius: Theme.radiusControl
            borderWidth: Theme.borderWidth
        }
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
                    text: qsTr("Move to \u201C%1\u201D?").arg(confirmCard.destName)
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
                            text: confirmCard.destSandboxed ? qsTr("Sandboxed") : qsTr("Shared")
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

                    Keys.onReturnPressed: confirmCard.cancelMove()
                    Keys.onEnterPressed: confirmCard.cancelMove()
                    Keys.onEscapePressed: confirmCard.cancelMove()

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

                    Keys.onReturnPressed: confirmCard.confirmMove()
                    Keys.onEnterPressed: confirmCard.confirmMove()
                    Keys.onEscapePressed: confirmCard.cancelMove()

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
