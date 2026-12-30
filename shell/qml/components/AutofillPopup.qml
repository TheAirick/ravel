import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Frosted inline password & TOTP autofill dropdown anchored beneath login/password/OTP fields (RAV-9).
// Uses Popup.Item so it stays strictly inside the Wayland surface with zero xdg_popup drift.
GlassPopup {
    id: popup

    clip: true
    property var credentials: []
    property string displayHost: ""
    property string fieldKind: "username"
    property string statusMessage: ""
    property bool canTryAgain: false // the message is about something that went wrong
    property real statusWidth: cardMinWidth - leftPadding - rightPadding - 16
    property int selectedIndex: 0
    property int cardMinWidth: 268
    property int cardMaxWidth: 340
    property bool closedBySelection: false
    property bool closedByEscape: false
    property bool closedInternally: false
    property bool manualFocus: false
    property Item anchorView: null

    readonly property int entryCount: credentials ? credentials.length : 0

    signal credentialSelected(string providerId, string itemId, bool totpOnly)
    signal refreshRequested()

    wantsFocus: manualFocus
    padding: 6
    margins: 6
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    z: zAutofill

    onPopupAboutToShow: {
        dwell.restart()
        closedBySelection = false
        closedByEscape = false
        closedInternally = false
    }

    Connections {
        target: popup.visible ? popup.anchorView : null
        function onWidthChanged() { popup.closeInternally() }
        function onHeightChanged() { popup.closeInternally() }
    }

    onClosed: {
        popup.manualFocus = false
    }

    // RAV-270: asks the password manager again. Without logins to show, says so while it waits.
    function tryAgain() {
        if (popup.entryCount === 0) {
            popup.canTryAgain = false
            popup.statusMessage = CredentialManager.activeProviderId === "none"
                ? qsTr("Looking for your password manager\u2026")
                : qsTr("Asking %1\u2026").arg(CredentialManager.activeProviderName)
        }
        popup.refreshRequested()
    }

    function closeInternally() {
        closedInternally = true
        closeImmediately()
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

    property int activationDwellMs: 500
    readonly property bool ready: visible && (activationDwellMs === 0 || !dwell.running)
    property int fieldRevision: 0
    Timer { id: dwell; interval: popup.activationDwellMs; repeat: false }

    function activateEntry(idx, totpOnly) {
        if (!popup.ready)
            return false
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

    function activateSelectedOrTryAgain() {
        if (popup.entryCount === 0 && popup.canTryAgain) {
            popup.tryAgain()
            return true
        }
        return activateEntry(selectedIndex, false)
    }

    function openForField(anchorItem, fieldRect, targetOrigin, targetHost, entries, kind, statusMsg, takeFocus) {
        if (!anchorItem)
            return
        var shouldFocus = Boolean(takeFocus)
        popup.anchorView = anchorItem
        popup.manualFocus = shouldFocus
        ++fieldRevision
        dwell.restart()
        popup.displayHost = String(targetOrigin || targetHost || "")
        popup.credentials = entries || []
        popup.fieldKind = String(kind || "username")
        popup.statusMessage = String(statusMsg || "")
        popup.canTryAgain = CredentialManager.lastIndexError.length > 0
            || (CredentialManager.activeProviderId === "none" && RavelConfig.credentialsProvider !== "none")
        popup.selectedIndex = (popup.credentials.length > 0) ? 0 : -1
        popup.closedBySelection = false
        popup.closedByEscape = false
        popup.closedInternally = false

        popup.resolveBackdropFrom(anchorItem)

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
        var pane = anchorItem.mapToItem(overlayParent, 0, 0, anchorItem.width, anchorItem.height)
        var left = Math.ceil(Math.max(0, pane.x) + margin)
        var top = Math.ceil(Math.max(0, pane.y) + margin)
        var right = Math.floor(Math.min(overlayParent.width, pane.x + pane.width) - margin)
        var bottom = Math.floor(Math.min(overlayParent.height, pane.y + pane.height) - margin)
        if (![fx, fy, fw, fh, mappedTopLeft.x, mappedTopLeft.y].every(Number.isFinite)
                || right - left < Theme.settingsControlH * 4 || bottom - top < Theme.settingsControlH * 3) {
            popup.closeInternally()
            return
        }

        var headerH = 28
        var cardW = Math.round(Math.max(popup.cardMinWidth, Math.min(popup.cardMaxWidth, Math.max(fw, popup.cardMinWidth))))
        cardW = Math.min(cardW, right - left)
        // Before reading statusItem.height: the card is as tall as the whole message needs.
        popup.statusWidth = cardW - popup.leftPadding - popup.rightPadding - 16
        var rowsH = popup.credentials.length > 0
            ? Math.min(220, popup.credentials.length * Theme.glassRowHTwoLine + Math.max(0, popup.credentials.length - 1) * 2)
            : Math.max(Theme.glassRowHTwoLine, statusItem.height)
        var cardH = Math.round(Math.min(headerH + rowsH + popup.topPadding + popup.bottomPadding + 6, bottom - top))

        var belowY = mappedTopLeft.y + fh + 4
        var aboveY = mappedTopLeft.y - cardH - 4
        var chosenY = (belowY + cardH <= bottom)
            ? belowY
            : ((aboveY >= top) ? aboveY : bottom - cardH)

        var maxX = right - cardW
        var maxY = bottom - cardH

        popup.parent = overlayParent
        popup.width = cardW
        popup.height = cardH
        popup.x = Math.round(Math.max(left, Math.min(mappedTopLeft.x, maxX)))
        popup.y = Math.round(Math.max(top, Math.min(chosenY, maxY)))
        popup.updateAnchorOrigin(
            mappedTopLeft.x + Math.min(fw, cardW) * 0.5,
            (chosenY >= mappedTopLeft.y) ? (mappedTopLeft.y + fh) : mappedTopLeft.y,
            popup.x,
            popup.y)
        autofillHighlight.resetGlide()
        popup.open()
        if (shouldFocus)
            contentFocusScope.forceActiveFocus()
        else if (contentFocusScope.activeFocus && anchorItem)
            anchorItem.forceActiveFocus()
    }

    contentItem: FocusScope {
        id: contentFocusScope
        focus: popup.focus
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
            event.accepted = true
            if (!event.isAutoRepeat && popup.ready)
                popup.activateSelectedOrTryAgain()
        }
        Keys.onEnterPressed: function(event) {
            event.accepted = true
            if (!event.isAutoRepeat && popup.ready)
                popup.activateSelectedOrTryAgain()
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
                    textFormat: Text.PlainText
                    text: popup.displayHost.length > 0
                        ? qsTr("Logins for %1").arg(popup.displayHost)
                        : qsTr("Password Autofill")
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideLeft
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
                        onClicked: popup.tryAgain()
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

                Item {
                    id: entriesWrap
                    width: entriesFlick.width
                    height: entriesCol.implicitHeight

                    GlassHighlight {
                        id: autofillHighlight
                        objectName: "autofillHighlight"
                        targetIndex: popup.selectedIndex
                        rowHeight: Theme.glassRowHTwoLine
                        rowGap: entriesCol.spacing
                        size: "card"
                        highlighted: popup.selectedIndex >= 0 && popup.selectedIndex < popup.entryCount
                        current: false
                    }

                    Column {
                        id: entriesCol
                        width: entriesWrap.width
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
                                height: Theme.glassRowHTwoLine
                                radius: Theme.glassRowRadius
                                color: "transparent"

                                MouseArea {
                                    id: rowMouse
                                    property int pressedField: -1
                                    onPressed: pressedField = popup.ready ? popup.fieldRevision : -1
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onEntered: popup.selectedIndex = credRow.index
                                    onClicked: if (pressedField === popup.fieldRevision) popup.activateEntry(credRow.index, false)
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
                                                Accessible.ignored: true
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
                                                    Accessible.ignored: true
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
                                            Accessible.ignored: true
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
                                            property int pressedField: -1
                                            onPressed: pressedField = popup.ready ? popup.fieldRevision : -1
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: function(mouse) {
                                                mouse.accepted = true
                                                if (pressedField === popup.fieldRevision)
                                                    popup.activateEntry(credRow.index, true)
                                            }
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
                id: statusItem
                objectName: "autofillStatus"
                visible: popup.entryCount === 0
                width: parent.width
                // Added up here: a Column only knows its height a frame later, after the card got its size.
                height: Math.max(36, emptyCaption.implicitHeight + 12
                    + (popup.canTryAgain ? statusCol.spacing + tryAgainBtn.height : 0))

                Column {
                    id: statusCol
                    anchors.verticalCenter: parent.verticalCenter
                    x: 8
                    spacing: 8

                    Text {
                        id: emptyCaption
                        objectName: "autofillStatusText"
                        width: popup.statusWidth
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

                    Rectangle {
                        id: tryAgainBtn
                        objectName: "autofillTryAgainButton"
                        visible: popup.canTryAgain
                        width: tryAgainLabel.implicitWidth + 18
                        height: 26
                        radius: 6
                        color: tryAgainMouse.pressed
                            ? Theme.fillPressed
                            : (tryAgainMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: contentFocusScope.activeFocus ? Theme.focusRing : Theme.stroke // Enter presses it

                        Text {
                            id: tryAgainLabel
                            anchors.centerIn: parent
                            text: qsTr("Try again")
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: tryAgainMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: popup.tryAgain()
                        }
                    }
                }
            }
        }
    }
}
