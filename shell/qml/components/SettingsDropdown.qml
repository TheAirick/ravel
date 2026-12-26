import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Settings dropdown button + Split-View-clamped frosted popup (§2.5).
// Popup is always clamped inside clampContainer (SettingsPage bounds) so it never
// overlaps a neighbouring web pane's Wayland subsurface.
Item {
    id: dropdown

    property var model: [] // [{value, label, detail?, disabled?, stale?}]
    property var currentValue: ""
    property string placeholderText: qsTr("Select\u2026")
    property string loadingText: ""
    property string footerActionLabel: ""
    property Item clampContainer: null
    property real minButtonWidth: 160
    property real maxButtonWidth: 320
    // RAV-62: a wider menu whose option details wrap onto a second line (Playing Media).
    property real popupMinWidth: 210
    property int detailLines: 1
    readonly property real detailRowH: 44 + Math.max(0, detailLines - 1) * Math.ceil(Theme.fontSmall * 1.35)

    signal activated(var value)
    signal footerTriggered()

    function activate(val) {
        activated(val)
    }

    readonly property var selectedEntry: {
        if (!model)
            return null
        for (var i = 0; i < model.length; ++i) {
            if (String(model[i].value) === String(currentValue))
                return model[i]
        }
        return null
    }
    readonly property string displayLabel: loadingText.length > 0
        ? loadingText
        : (selectedEntry ? String(selectedEntry.label || "") : placeholderText)

    // Margins 10 + 8, spacing 6, the chevron's real width, and a pixel of slack so the label never elides.
    implicitWidth: Math.min(maxButtonWidth, Math.max(minButtonWidth,
        Math.ceil(buttonLabel.implicitWidth) + 10 + 8 + 6 + Math.max(12, chevronIcon.implicitWidth) + 1))
    implicitHeight: Theme.settingsDropdownH
    width: parent ? Math.min(parent.width, implicitWidth) : implicitWidth
    height: Theme.settingsDropdownH

    function resolveHost() {
        var host = dropdown.clampContainer
        if (!host) {
            var cur = dropdown.parent
            while (cur && cur.parent) {
                if (cur.objectName && String(cur.objectName).indexOf("settingsPage_") === 0) {
                    host = cur
                    break
                }
                cur = cur.parent
            }
            if (!host)
                host = Overlay.overlay || cur
        }
        return host
    }

    function estimatedContentHeight() {
        var rows = dropdown.model
        var count = (rows && rows.length) ? rows.length : 0
        var hasFooter = dropdown.footerActionLabel.length > 0
        var spacing = 2
        var colH = 0
        var visibleItems = 0
        for (var i = 0; i < count; ++i) {
            var entry = rows[i]
            var hasDetail = entry && entry.detail && String(entry.detail).length > 0
            colH += hasDetail ? dropdown.detailRowH : 30
            visibleItems += 1
        }
        if (hasFooter) {
            colH += 1 + 30
            visibleItems += 2
        }
        if (visibleItems > 1)
            colH += (visibleItems - 1) * spacing
        var pad = menuPopup.topPadding + menuPopup.bottomPadding + 4
        return colH + pad
    }

    function updatePopupGeometry(host, preferMeasured) {
        if (!host)
            return
        var mapped = dropdown.mapToItem(host, 0, 0)
        var margin = 6
        var maxAllowedW = Math.max(120, host.width - 2 * margin)
        var desiredW = Math.min(maxAllowedW, Math.max(dropdown.width, dropdown.popupMinWidth))
        var maxAllowedH = Math.max(80, host.height - 2 * margin)
        var pad = menuPopup.topPadding + menuPopup.bottomPadding + 4
        var estimatedH = estimatedContentHeight()
        var contentH = (preferMeasured && menuColumn.implicitHeight > 0)
            ? Math.max(estimatedH, menuColumn.implicitHeight + pad)
            : estimatedH
        var desiredH = Math.min(maxAllowedH, Math.max(44, contentH))

        var px = Math.max(margin, Math.min(mapped.x, host.width - desiredW - margin))
        var belowY = mapped.y + dropdown.height + 4
        var aboveY = mapped.y - desiredH - 4
        var py = (belowY + desiredH + margin <= host.height)
            ? belowY
            : Math.max(margin, Math.min(aboveY, host.height - desiredH - margin))

        menuPopup.width = Math.round(desiredW)
        menuPopup.height = Math.round(desiredH)
        menuPopup.x = Math.round(px)
        menuPopup.y = Math.round(py)
    }

    function openMenu() {
        if (!dropdown.enabled || loadingText.length > 0)
            return
        var host = resolveHost()
        if (!host)
            return

        triggerBtn.forceActiveFocus()
        menuPopup.parent = host
        updatePopupGeometry(host, false)
        menuPopup.open()
    }

    onEnabledChanged: if (!enabled) menuPopup.close()
    onVisibleChanged: if (!visible) menuPopup.close()

    onModelChanged: {
        if (menuPopup.visible && menuPopup.parent)
            updatePopupGeometry(menuPopup.parent, false)
    }

    onFooterActionLabelChanged: {
        if (menuPopup.visible && menuPopup.parent)
            updatePopupGeometry(menuPopup.parent, false)
    }

    Rectangle {
        id: triggerBtn
        anchors.fill: parent
        radius: Theme.settingsControlRadius
        color: triggerMouse.pressed
            ? Theme.fillPressed
            : ((triggerMouse.containsMouse || menuPopup.visible) ? Theme.settingsControlFillHover : Theme.settingsControlFill)
        border.width: triggerBtn.activeFocus ? 2 : 1
        border.color: triggerBtn.activeFocus
            ? Theme.focusRing
            : (selectedEntry && selectedEntry.stale ? Theme.danger : Theme.settingsControlRim)
        activeFocusOnTab: true

        Keys.onSpacePressed: dropdown.openMenu()
        Keys.onReturnPressed: dropdown.openMenu()
        Keys.onDownPressed: dropdown.openMenu()

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 8
            spacing: 6

            Text {
                id: buttonLabel
                Layout.fillWidth: true
                text: dropdown.displayLabel
                textFormat: Text.PlainText
                color: (selectedEntry && selectedEntry.stale)
                    ? Theme.danger
                    : (dropdown.loadingText.length > 0 ? Theme.textTertiary : Theme.textPrimary)
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 2
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
            }

            WonderIcon {
                id: chevronIcon
                name: "chevron-down"
                opticalSize: 12
                color: Theme.textSecondary
                rotation: menuPopup.visible ? 180 : 0

                Behavior on rotation {
                    RotationAnimator {
                        duration: Motion.base
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeInOutCurve
                    }
                }
            }
        }

        MouseArea {
            id: triggerMouse
            anchors.fill: parent
            hoverEnabled: true
            enabled: dropdown.enabled
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                if (menuPopup.visible)
                    menuPopup.close()
                else
                    dropdown.openMenu()
            }
        }
    }

    Popup {
        id: menuPopup
        objectName: dropdown.objectName.length > 0 ? (dropdown.objectName + "_popup") : "settingsDropdownPopup"
        popupType: Popup.Item
        modal: false
        focus: true
        padding: 4
        margins: 0
        clip: true
        z: 140
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: FrostedBackdrop {
            active: menuPopup.visible
            sourceItem: menuPopup.parent
            sourceOffsetX: menuPopup.x
            sourceOffsetY: menuPopup.y
            radius: Theme.radiusControl
            opaqueFallbackColor: Theme.popover
        }

        onOpened: {
            list.forceActiveFocus()
            list.current = -1
            for (var i = 0; i < choices.count; ++i) {
                if (choices.itemAt(i).isSelected && !choices.itemAt(i).isDisabled) {
                    list.select(i)
                    return
                }
            }
            list.move(1)
        }

        contentItem: Flickable {
            id: list
            property int current: -1
            readonly property int count: choices.count + (footer.visible ? 1 : 0)

            function select(index) {
                var row = index === choices.count ? footer : choices.itemAt(index)
                if (!row || !row.visible || row.isDisabled)
                    return false
                current = index
                contentY = Math.max(0, Math.min(row.y, Math.max(contentY, row.y + row.height - height)))
                return true
            }

            function move(delta) {
                for (var i = 1; i <= count; ++i)
                    if (select((current + i * delta + count) % count))
                        return
            }

            Keys.onPressed: function(event) {
                if (event.key === Qt.Key_Down || event.key === Qt.Key_Up) {
                    move(event.key === Qt.Key_Down ? 1 : -1)
                } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                    if (current === choices.count && footer.visible)
                        footer.choose()
                    else if (choices.itemAt(current))
                        choices.itemAt(current).choose()
                } else if (event.key === Qt.Key_Escape) {
                    menuPopup.close()
                } else if (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab) {
                    menuPopup.close()
                    triggerBtn.nextItemInFocusChain(event.key === Qt.Key_Tab).forceActiveFocus(Qt.TabFocusReason)
                } else {
                    return
                }
                event.accepted = true
            }

            clip: true
            contentWidth: width
            contentHeight: menuColumn.implicitHeight
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: menuColumn
                width: parent.width
                spacing: 2

                onImplicitHeightChanged: {
                    if (menuPopup.visible && menuPopup.parent)
                        dropdown.updatePopupGeometry(menuPopup.parent, true)
                }

                Repeater {
                    id: choices
                    model: dropdown.model

                    delegate: Rectangle {
                        id: optRow
                        required property int index
                        border.width: list.current === index ? 1 : 0
                        border.color: Theme.focusRing
                        Accessible.role: Accessible.MenuItem
                        Accessible.name: String(modelData.label || "")
                        Accessible.onPressAction: choose()

                        function choose() {
                            if (!dropdown.enabled || isDisabled || !menuPopup.visible)
                                return
                            menuPopup.close()
                            dropdown.activated(modelData.value)
                        }

                        required property var modelData
                        readonly property bool isSelected: String(modelData.value) === String(dropdown.currentValue)
                        readonly property bool isDisabled: Boolean(modelData.disabled)
                        readonly property bool isStale: Boolean(modelData.stale)
                        readonly property string detailText: modelData.detail ? String(modelData.detail) : ""

                        width: menuColumn.width
                        height: detailText.length > 0 ? dropdown.detailRowH : 30
                        radius: 6
                        color: (!isDisabled && optMouse.containsMouse)
                            ? Theme.fillRowHover
                            : (isSelected ? Theme.settingsRailSelFill : "transparent")

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 6

                            Item {
                                Layout.preferredWidth: 16
                                Layout.preferredHeight: 16

                                WonderIcon {
                                    anchors.centerIn: parent
                                    visible: optRow.isSelected
                                    name: "check"
                                    opticalSize: 16
                                    color: Theme.workspaceAccent
                                }
                            }

                            Column {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignVCenter
                                spacing: 1

                                Text {
                                    width: parent.width
                                    text: String(optRow.modelData.label || "")
                                    textFormat: Text.PlainText
                                    color: optRow.isStale
                                        ? Theme.danger
                                        : (optRow.isDisabled ? Theme.textDisabled : (optRow.isSelected ? Theme.textActive : Theme.textPrimary))
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall + 1
                                    font.weight: optRow.isSelected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                }

                                Text {
                                    visible: optRow.detailText.length > 0
                                    width: parent.width
                                    text: optRow.detailText
                                    textFormat: Text.PlainText
                                    color: Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall
                                    font.hintingPreference: Font.PreferNoHinting
                                    wrapMode: dropdown.detailLines > 1 ? Text.WordWrap : Text.NoWrap
                                    maximumLineCount: dropdown.detailLines
                                    elide: dropdown.detailLines > 1 ? Text.ElideRight : Text.ElideMiddle
                                }
                            }
                        }

                        MouseArea {
                            id: optMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: !optRow.isDisabled
                            cursorShape: optRow.isDisabled ? Qt.ArrowCursor : Qt.PointingHandCursor
                            onClicked: optRow.choose()
                        }
                    }
                }

                Rectangle {
                    visible: dropdown.footerActionLabel.length > 0
                    width: menuColumn.width - 12
                    x: 6
                    height: 1
                    color: Theme.settingsRowDivider
                }

                Rectangle {
                    id: footer
                    visible: dropdown.footerActionLabel.length > 0
                    border.width: list.current === choices.count ? 1 : 0
                    border.color: Theme.focusRing
                    function choose() {
                        menuPopup.close()
                        dropdown.footerTriggered()
                    }
                    width: menuColumn.width
                    height: 30
                    radius: 6
                    color: footerMouse.containsMouse ? Theme.fillRowHover : "transparent"

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: 28
                        anchors.right: parent.right
                        anchors.rightMargin: 8
                        text: dropdown.footerActionLabel
                        textFormat: Text.PlainText
                        color: Theme.workspaceAccent
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    MouseArea {
                        id: footerMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: footer.choose()
                    }
                }
            }
        }
    }
}
