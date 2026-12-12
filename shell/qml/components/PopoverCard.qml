import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Shared in-window dark-glass popup card (§2.11).
// Uses Popup.Item so menus and popovers stay inside the Wayland surface with zero xdg_popup drift.
Popup {
    id: card

    property var menuItems: []
    property int cardMinWidth: 196
    property int cardMaxWidth: 248

    signal menuItemTriggered(string actionId)
    signal swatchSelected(color swatchColor)

    popupType: Popup.Item
    modal: false
    focus: true
    padding: 4
    margins: 6
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    z: 100

    function openAt(anchorItem, localX, localY) {
        if (!anchorItem)
            return
        var targetParent = Overlay.overlay
        if (!targetParent) {
            var cur = anchorItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        if (targetParent)
            card.parent = targetParent
        else
            targetParent = card.parent
        if (!targetParent)
            return

        var mapped = anchorItem.mapToItem(targetParent, localX, localY)
        var margin = card.margins
        var itemsH = 0
        if (card.menuItems && card.menuItems.length > 0) {
            for (var i = 0; i < card.menuItems.length; ++i) {
                var m = card.menuItems[i]
                if (i > 0)
                    itemsH += 2
                itemsH += m.separator ? 9 : (m.header ? 22 : (m.swatches ? 30 : 28))
            }
        }
        var maxAllowedH = Math.max(40, targetParent.height - 2 * margin)
        var naturalW = Math.max(menuColumn.implicitWidth + card.leftPadding + card.rightPadding, card.cardMinWidth)
        var naturalH = Math.max(Math.max(menuColumn.implicitHeight, itemsH) + card.topPadding + card.bottomPadding, 40)
        var cardW = Math.min(naturalW, Math.max(card.cardMinWidth, targetParent.width - 2 * margin))
        var cardH = Math.min(naturalH, maxAllowedH)
        var maxX = Math.max(margin, targetParent.width - cardW - margin)
        var maxY = Math.max(margin, targetParent.height - cardH - margin)

        card.width = Math.round(cardW)
        card.height = Math.round(cardH)
        card.x = Math.round(Math.max(margin, Math.min(mapped.x, maxX)))
        card.y = Math.round(Math.max(margin, Math.min(mapped.y, maxY)))
        card.open()
    }

    enter: Transition {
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
        ParallelAnimation {
            OpacityAnimator {
                from: 1.0
                to: 0.0
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
            ScaleAnimator {
                from: 1.0
                to: 0.98
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }
    }

    background: Item {
        // Subtle layered drop shadow (zero MultiEffect / FBO, per §2.11 & §5.3)
        Rectangle {
            x: -8
            y: 4
            width: parent.width + 16
            height: parent.height + 14
            radius: Theme.radiusControl + 6
            color: Qt.rgba(0, 0, 0, 0.14)
        }
        Rectangle {
            x: -4
            y: 2
            width: parent.width + 8
            height: parent.height + 8
            radius: Theme.radiusControl + 3
            color: Qt.rgba(0, 0, 0, 0.22)
        }
        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusControl
            color: Theme.popover
            border.width: Theme.borderWidth
            border.color: Theme.popoverStroke
        }
    }

    contentItem: Flickable {
        id: menuScroll
        implicitWidth: menuColumn.implicitWidth
        implicitHeight: menuColumn.implicitHeight
        clip: true
        contentWidth: width
        contentHeight: menuColumn.implicitHeight
        boundsBehavior: Flickable.StopAtBounds

        ColumnLayout {
            id: menuColumn
            width: Math.max(card.cardMinWidth, menuScroll.width)
            spacing: 2

        Repeater {
            model: card.menuItems

            delegate: Item {
                id: menuEntry

                required property var modelData
                readonly property bool isSeparator: Boolean(modelData.separator)
                readonly property bool isHeader: Boolean(modelData.header)
                readonly property bool isSwatches: Boolean(modelData.swatches)
                readonly property bool isDestructive: Boolean(modelData.destructive)
                readonly property bool isChecked: Boolean(modelData.checked)
                readonly property bool isEnabled: modelData.enabled === undefined ? true : Boolean(modelData.enabled)

                Layout.fillWidth: true
                Layout.minimumWidth: card.cardMinWidth
                Layout.maximumWidth: card.cardMaxWidth
                Layout.preferredHeight: isSeparator ? 9 : (isHeader ? 22 : (isSwatches ? 30 : 28))

                // Separator line
                Rectangle {
                    visible: menuEntry.isSeparator
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    height: 1
                    color: Theme.inkA(0.10)
                }

                // Section header
                Text {
                    visible: menuEntry.isHeader
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    text: menuEntry.isHeader ? String(menuEntry.modelData.header) : ""
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }

                // Color swatch picker row (for Tab Group colors)
                Row {
                    visible: menuEntry.isSwatches
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    spacing: 7

                    Repeater {
                        model: menuEntry.isSwatches ? menuEntry.modelData.swatches : []

                        delegate: Rectangle {
                            id: swatchBtn
                            required property var modelData
                            readonly property bool isDefaultSwatch: !modelData.color || String(modelData.color).length === 0
                            readonly property bool isSelected: {
                                var active = menuEntry.modelData.activeColor
                                if (isDefaultSwatch)
                                    return !active || active.a === 0
                                return active && active.a > 0 && Qt.colorEqual(active, modelData.color)
                            }

                            width: 18
                            height: 18
                            radius: 9
                            color: isDefaultSwatch ? Theme.fillStrong : modelData.color
                            border.width: isSelected ? 2 : 1
                            border.color: isSelected ? Theme.inkA(0.90) : Theme.inkA(0.22)

                            // Subtle diagonal slash on the "Default" swatch
                            Rectangle {
                                visible: swatchBtn.isDefaultSwatch
                                anchors.centerIn: parent
                                width: 10
                                height: 1.5
                                rotation: -45
                                color: Theme.iconPrimary
                            }

                            MouseArea {
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    card.swatchSelected(swatchBtn.isDefaultSwatch ? Qt.rgba(0, 0, 0, 0) : Qt.color(swatchBtn.modelData.color))
                                    card.close()
                                }
                            }
                        }
                    }
                }

                // Interactive action row
                Rectangle {
                    id: actionRow
                    visible: !menuEntry.isSeparator && !menuEntry.isHeader && !menuEntry.isSwatches
                    anchors.fill: parent
                    radius: Theme.radiusRow - 2
                    color: (actionMouse.containsMouse && menuEntry.isEnabled) ? Theme.fillButtonHover : "transparent"

                    Behavior on color {
                        ColorAnimation {
                            duration: actionMouse.containsMouse ? Motion.hoverIn : Motion.hoverOut
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }

                    // Optional color dot for "Move to group" items
                    Rectangle {
                        id: groupDot
                        visible: Boolean(menuEntry.modelData.dotColor)
                        x: menuEntry.modelData.indent ? 18 : 10
                        anchors.verticalCenter: parent.verticalCenter
                        width: 8
                        height: 8
                        radius: 4
                        color: {
                            var c = menuEntry.modelData.dotColor
                            return (c && c.a !== undefined && c.a > 0) ? c : Theme.iconPrimary
                        }
                    }

                    Text {
                        id: actionLabel
                        anchors.verticalCenter: parent.verticalCenter
                        x: {
                            if (groupDot.visible)
                                return groupDot.x + groupDot.width + 7
                            return menuEntry.modelData.indent ? 18 : 10
                        }
                        width: Math.max(0, parent.width - x - (shortcutLabel.visible ? (shortcutLabel.implicitWidth + 16) : (checkMark.visible ? 24 : 10)))
                        text: menuEntry.modelData.label ? String(menuEntry.modelData.label) : ""
                        color: !menuEntry.isEnabled
                            ? Theme.textDisabled
                            : (menuEntry.isDestructive ? Theme.danger : Theme.textPrimary)
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody - 1
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    Text {
                        id: shortcutLabel
                        visible: Boolean(menuEntry.modelData.shortcut)
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        anchors.rightMargin: 10
                        text: visible ? String(menuEntry.modelData.shortcut) : ""
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    Text {
                        id: checkMark
                        visible: menuEntry.isChecked && !shortcutLabel.visible
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        anchors.rightMargin: 10
                        text: "\u2713"
                        color: Theme.accent
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody - 1
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: actionMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: menuEntry.isEnabled
                        cursorShape: menuEntry.isEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: {
                            var actionId = menuEntry.modelData.id ? String(menuEntry.modelData.id) : ""
                            card.close()
                            if (actionId.length > 0)
                                card.menuItemTriggered(actionId)
                        }
                    }
                }
            }
        }
        }
    }
}
