import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Frosted inline password & TOTP autofill dropdown anchored beneath login/password/OTP fields (RAV-9).
// Uses Popup.Item so it stays strictly inside the Wayland surface with zero xdg_popup drift.
Popup {
    id: popup

    property var credentials: []
    property string origin: ""
    property string displayHost: ""
    property string fieldKind: "username"
    property string statusMessage: ""
    property int selectedIndex: 0
    property int cardMinWidth: 268
    property int cardMaxWidth: 340
    property Item backdropSourceItem: null
    property Item _resolvedBackdropSource: null
    property bool closedBySelection: false
    property bool closedByEscape: false
    property bool closedInternally: false
    property bool manualFocus: false
    property Item anchorView: null

    readonly property int entryCount: credentials ? credentials.length : 0

    signal credentialSelected(string providerId, string itemId, bool totpOnly)
    signal refreshRequested()

    popupType: Popup.Item
    modal: false
    focus: manualFocus
    padding: 6
    margins: 6
    clip: false
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    z: 102

    Component.onDestruction: {
        popup.enter = null
        popup.exit = null
        if (popup.visible)
            popup.close()
    }

    onAboutToShow: {
        closedBySelection = false
        closedByEscape = false
        closedInternally = false
    }

    onClosed: {
        popup.manualFocus = false
    }

    function closeInternally() {
        closedInternally = true
        var prevExit = popup.exit
        popup.exit = null
        close()
        popup.exit = prevExit
    }

    function selectNext() {
        if (entryCount <= 0)
            return
        selectedIndex = (selectedIndex + 1) % entryCount
    }

    function selectPrevious() {
        if (entryCount <= 0)
            return
        selectedIndex = (selectedIndex - 1 + entryCount) % entryCount
    }

    function activateEntry(idx, totpOnly) {
        if (!credentials || idx < 0 || idx >= credentials.length)
            return false
        var item = credentials[idx]
        if (!item)
            return false
        var pid = String(item.providerId || "")
        var iid = String(item.itemId || "")
        if (iid.length === 0)
            return false
        var useTotp = (Boolean(totpOnly) || (popup.fieldKind === "otp" && Boolean(item.hasTotp))) && RavelConfig.credentialsFillTotp
        popup.closedBySelection = true
        popup.close()
        popup.credentialSelected(pid, iid, useTotp)
        return true
    }

    function activateSelected(totpOnly) {
        return activateEntry(selectedIndex, Boolean(totpOnly))
    }

    function openForField(anchorItem, fieldRect, targetOrigin, targetHost, entries, kind, statusMsg, takeFocus) {
        if (!anchorItem)
            return
        var shouldFocus = Boolean(takeFocus)
        popup.anchorView = anchorItem
        popup.manualFocus = shouldFocus
        popup.origin = String(targetOrigin || "")
        popup.displayHost = String(targetHost || "")
        popup.credentials = entries || []
        popup.fieldKind = String(kind || "username")
        popup.statusMessage = String(statusMsg || "")
        popup.selectedIndex = (popup.credentials.length > 0) ? 0 : -1
        popup.closedBySelection = false
        popup.closedByEscape = false
        popup.closedInternally = false

        var anchorWin = anchorItem.Window ? anchorItem.Window.window : null
        popup._resolvedBackdropSource = popup.backdropSourceItem
            ? popup.backdropSourceItem
            : (anchorWin && anchorWin.popoverBackdropSource ? anchorWin.popoverBackdropSource : null)

        var overlayParent = Overlay.overlay
        if (!overlayParent) {
            var cur = anchorItem
            while (cur && cur.parent)
                cur = cur.parent
            overlayParent = cur
        }
        if (!overlayParent)
            overlayParent = popup.parent
        if (!overlayParent)
            return

        var fx = fieldRect && fieldRect.x !== undefined ? Number(fieldRect.x) : 24
        var fy = fieldRect && fieldRect.y !== undefined ? Number(fieldRect.y) : 24
        var fw = fieldRect && fieldRect.width !== undefined ? Number(fieldRect.width) : 240
        var fh = fieldRect && fieldRect.height !== undefined ? Number(fieldRect.height) : 34

        var mappedTopLeft = anchorItem.mapToItem(overlayParent, fx, fy)
        var margin = popup.margins

        var headerH = 28
        var rowsH = popup.credentials.length > 0
            ? Math.min(220, popup.credentials.length * 46 + Math.max(0, popup.credentials.length - 1) * 2)
            : 44
        var cardW = Math.round(Math.max(popup.cardMinWidth, Math.min(popup.cardMaxWidth, Math.max(fw, popup.cardMinWidth))))
        cardW = Math.min(cardW, Math.max(200, overlayParent.width - 2 * margin))
        var cardH = Math.round(Math.min(headerH + rowsH + popup.topPadding + popup.bottomPadding + 6, Math.max(80, overlayParent.height - 2 * margin)))

        var belowY = mappedTopLeft.y + fh + 4
        var aboveY = mappedTopLeft.y - cardH - 4
        var chosenY = (belowY + cardH <= overlayParent.height - margin)
            ? belowY
            : ((aboveY >= margin) ? aboveY : Math.max(margin, overlayParent.height - cardH - margin))

        var maxX = Math.max(margin, overlayParent.width - cardW - margin)
        var maxY = Math.max(margin, overlayParent.height - cardH - margin)

        popup.parent = overlayParent
        popup.width = cardW
        popup.height = cardH
        popup.x = Math.round(Math.max(margin, Math.min(mappedTopLeft.x, maxX)))
        popup.y = Math.round(Math.max(margin, Math.min(chosenY, maxY)))
        popup.open()
        if (shouldFocus)
            contentFocusScope.forceActiveFocus()
        else if (contentFocusScope.activeFocus && anchorItem)
            anchorItem.forceActiveFocus()
    }

    property Transition _enterTransition: Transition {
        ParallelAnimation {
            OpacityAnimator {
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
            ScaleAnimator {
                from: 0.97
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    property Transition _exitTransition: Transition {
        OpacityAnimator {
            from: 1.0
            to: 0.0
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
    }

    enter: Motion.scale > 0 ? _enterTransition : null
    exit: Motion.scale > 0 ? _exitTransition : null

    background: Item {
        RavelToolTipHost {}
        SoftShadow {
            objectName: "autofillSoftShadow"
            anchors.fill: parent
            radius: Theme.radiusControl
            blurSigma: 12.0
            spread: 26.0
            offsetY: 6.0
            active: popup.visible && popup.opacity > 0.01
        }
        FrostedBackdrop {
            id: frostedBackdrop
            objectName: "autofillFrostedBackdrop"
            anchors.fill: parent
            sourceItem: popup.backdropSourceItem
                ? popup.backdropSourceItem
                : (popup._resolvedBackdropSource
                    ? popup._resolvedBackdropSource
                    : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null))
            active: popup.visible && popup.opacity > 0.01
            sourceOffsetX: popup.x
            sourceOffsetY: popup.y
            radius: Theme.radiusControl
            borderWidth: Theme.borderWidth
        }
    }

    contentItem: FocusScope {
        id: contentFocusScope
        focus: popup.manualFocus
        implicitWidth: popup.cardMinWidth - popup.leftPadding - popup.rightPadding
        implicitHeight: layoutCol.implicitHeight

        Keys.onUpPressed: function(event) {
            popup.selectPrevious()
            event.accepted = true
        }
        Keys.onDownPressed: function(event) {
            popup.selectNext()
            event.accepted = true
        }
        Keys.onReturnPressed: function(event) {
            if (popup.activateSelected(false))
                event.accepted = true
        }
        Keys.onEnterPressed: function(event) {
            if (popup.activateSelected(false))
                event.accepted = true
        }
        Keys.onEscapePressed: function(event) {
            popup.closedByEscape = true
            popup.close()
            event.accepted = true
        }

        Column {
            id: layoutCol
            width: parent.width
            spacing: 4

            // Header row: icon + host + provider + refresh
            RowLayout {
                id: headerRow
                width: parent.width
                height: 24
                spacing: 6

                WonderIcon {
                    Layout.leftMargin: 4
                    Layout.alignment: Qt.AlignVCenter
                    name: "lightning-bolt"
                    opticalSize: 16
                    color: Theme.workspaceAccent
                }

                Text {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    text: popup.displayHost.length > 0
                        ? qsTr("Logins for %1").arg(popup.displayHost)
                        : qsTr("Password Autofill")
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                }

                Rectangle {
                    id: refreshBtn
                    objectName: "autofillRefreshButton"
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22
                    Layout.alignment: Qt.AlignVCenter
                    radius: 6
                    color: refreshMouse.containsMouse ? Theme.fillButtonHover : "transparent"

                    WonderIcon {
                        anchors.centerIn: parent
                        name: "refresh"
                        opticalSize: 16
                        color: refreshMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary
                    }

                    MouseArea {
                        id: refreshMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: popup.refreshRequested()
                    }
                }
            }

            // Hairline divider
            Rectangle {
                width: parent.width
                height: 1
                color: Theme.inkA(0.08)
            }

            // Credential entries list
            Flickable {
                id: entriesFlick
                visible: popup.entryCount > 0
                width: parent.width
                height: Math.min(220, entriesCol.implicitHeight)
                contentWidth: width
                contentHeight: entriesCol.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                Column {
                    id: entriesCol
                    width: entriesFlick.width
                    spacing: 2

                    Repeater {
                        id: entriesRepeater
                        model: popup.credentials

                        delegate: Rectangle {
                            id: credRow
                            required property var modelData
                            required property int index
                            objectName: "autofillRow_" + index

                            readonly property bool isSelected: popup.selectedIndex === index
                            readonly property bool showTotpBtn: Boolean(modelData.hasTotp) && RavelConfig.credentialsFillTotp

                            width: entriesCol.width
                            height: 46
                            radius: Theme.radiusRow - 1
                            color: (isSelected || rowMouse.containsMouse)
                                ? Theme.fillButtonHover
                                : "transparent"
                            border.width: isSelected ? 1 : 0
                            border.color: isSelected ? Theme.withA(Theme.workspaceAccent, 0.35) : "transparent"

                            MouseArea {
                                id: rowMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onEntered: popup.selectedIndex = credRow.index
                                onClicked: popup.activateEntry(credRow.index, false)
                            }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                anchors.rightMargin: 8
                                spacing: 8

                                Column {
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    spacing: 1

                                    RowLayout {
                                        width: parent.width
                                        spacing: 6

                                        Text {
                                            Layout.fillWidth: true
                                            text: String(credRow.modelData.title || popup.displayHost || qsTr("Login"))
                                            color: Theme.textPrimary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontBody - 1
                                            font.weight: Theme.fontWeightSemiBold
                                            font.hintingPreference: Font.PreferNoHinting
                                            elide: Text.ElideRight
                                            textFormat: Text.PlainText
                                        }

                                        Rectangle {
                                            visible: String(credRow.modelData.providerName || "").length > 0
                                            Layout.preferredWidth: providerBadgeText.implicitWidth + 10
                                            Layout.preferredHeight: 16
                                            radius: 8
                                            color: Theme.fillMuted
                                            border.width: 1
                                            border.color: Theme.inkA(0.08)

                                            Text {
                                                id: providerBadgeText
                                                anchors.centerIn: parent
                                                text: String(credRow.modelData.providerName || "")
                                                color: Theme.textTertiary
                                                font.family: Theme.fontFamily
                                                font.pixelSize: Theme.fontSmall - 2
                                                font.weight: Theme.fontWeightMedium
                                                font.hintingPreference: Font.PreferNoHinting
                                                textFormat: Text.PlainText
                                            }
                                        }
                                    }

                                    Text {
                                        width: parent.width
                                        visible: text.length > 0
                                        text: String(credRow.modelData.username || "")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.weight: Theme.fontWeightRegular
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                        textFormat: Text.PlainText
                                    }
                                }

                                // Optional 1-click TOTP / 2FA code fill button
                                Rectangle {
                                    id: totpBtn
                                    objectName: "autofillTotpButton_" + credRow.index
                                    visible: credRow.showTotpBtn
                                    Layout.preferredWidth: totpLabel.implicitWidth + 14
                                    Layout.preferredHeight: 24
                                    Layout.alignment: Qt.AlignVCenter
                                    radius: 6
                                    z: 2
                                    color: totpMouse.pressed
                                        ? Theme.fillPressed
                                        : (totpMouse.containsMouse
                                            ? Theme.withA(Theme.workspaceAccent, 0.24)
                                            : Theme.withA(Theme.workspaceAccent, 0.14))
                                    border.width: 1
                                    border.color: Theme.withA(Theme.workspaceAccent, 0.42)

                                    Text {
                                        id: totpLabel
                                        anchors.centerIn: parent
                                        text: qsTr("Fill Code")
                                        color: Theme.workspaceAccent
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall - 1
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                    }

                                    MouseArea {
                                        id: totpMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: function(mouse) {
                                            mouse.accepted = true
                                            popup.activateEntry(credRow.index, true)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Empty / status caption when no logins match or provider is unavailable
            Item {
                visible: popup.entryCount === 0
                width: parent.width
                height: Math.max(36, emptyCaption.implicitHeight + 12)

                Text {
                    id: emptyCaption
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    text: popup.statusMessage.length > 0
                        ? popup.statusMessage
                        : qsTr("No saved logins for this site.")
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                    textFormat: Text.PlainText
                }
            }
        }
    }
}
