import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Shared in-window frosted-glass popup card (§2.11) with hover/click flyout submenu support.
// Uses Popup.Item so menus and popovers stay inside the Wayland surface with zero xdg_popup drift.
Popup {
    id: card

    property var menuItems: []
    property int cardMinWidth: 210
    property int cardMaxWidth: 340
    property Item backdropSourceItem: null
    property Item _resolvedBackdropSource: null
    property Item hostPopupItem: null
    property bool closedByAction: false
    property bool closedByEscape: false
    property bool closedInternally: false
    property real _backdropOffsetX: 0
    property real _backdropOffsetY: 0
    property string activeSubmenuId: ""
    property var _pendingSubmenuData: null
    property Item _pendingSubmenuRow: null
    property Item _anchorItem: null
    property real _anchorLocalX: 0
    property real _anchorLocalY: 0
    property Item _overlayParent: null
    property bool _hasAnchor: false

    readonly property bool hasOpenSubmenu: submenuPopup.visible
    readonly property var submenuPopupItem: submenuPopup
    readonly property bool pointerHovered: cardHover.hovered || submenuHover.hovered

    signal menuItemTriggered(string actionId)
    signal swatchSelected(color swatchColor)

    popupType: Popup.Item
    modal: false
    focus: true
    padding: 4
    margins: 6
    clip: false
    closePolicy: submenuPopup.visible
        ? Popup.CloseOnEscape
        : (hostPopupItem ? (Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent) : (Popup.CloseOnEscape | Popup.CloseOnPressOutside))

    z: 100

    Component.onDestruction: {
        submenuOpenTimer.stop()
        submenuCloseTimer.stop()
        submenuPopup.enter = null
        submenuPopup.exit = null
        if (submenuPopup.visible) {
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
        card.enter = null
        card.exit = null
        if (card.visible)
            card.close()
    }

    onMenuItemsChanged: {
        if (card.contentItem === menuScroll)
            menuScroll.contentY = 0
        if (card.visible && card._hasAnchor)
            card.updateCardGeometry()
        if (!submenuPopup.visible || card.activeSubmenuId.length === 0 || !card.menuItems)
            return
        for (var i = 0; i < card.menuItems.length; ++i) {
            var entry = card.menuItems[i]
            if (entry && String(entry.id || "") === card.activeSubmenuId && entry.submenu) {
                submenuPopup.submenuItems = entry.submenu
                break
            }
        }
    }

    onAboutToShow: {
        closedByAction = false
        closedByEscape = false
        closedInternally = false
    }

    onAboutToHide: {
        submenuOpenTimer.stop()
        submenuCloseTimer.stop()
        if (submenuPopup.visible) {
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
    }

    onClosed: {
        submenuOpenTimer.stop()
        submenuCloseTimer.stop()
        _pendingSubmenuData = null
        _pendingSubmenuRow = null
        _anchorItem = null
        _overlayParent = null
        _hasAnchor = false
        activeSubmenuId = ""
        if (submenuPopup.visible) {
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
    }

    TextMetrics {
        id: labelMetrics
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody - 1
        font.weight: Theme.fontWeightMedium
    }

    TextMetrics {
        id: shortcutMetrics
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: Theme.fontWeightRegular
    }

    TextMetrics {
        id: headerMetrics
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: Theme.fontWeightSemiBold
    }

    function measureTextWidth(metrics, rawText) {
        var s = rawText ? String(rawText) : ""
        if (s.length === 0)
            return 0
        metrics.text = s
        return Math.ceil(Math.max(metrics.advanceWidth, metrics.boundingRect.width))
    }

    function estimatedItemsWidth(items) {
        if (!items || items.length === 0)
            return 0
        var maxRowW = 0
        for (var i = 0; i < items.length; ++i) {
            var m = items[i]
            if (!m || m.separator)
                continue
            var rowW = 0
            if (m.header) {
                rowW = 20 + measureTextWidth(headerMetrics, m.header)
            } else if (m.swatches) {
                var sc = m.swatches.length || 0
                rowW = 20 + sc * 18 + Math.max(0, sc - 1) * 7
            } else {
                var leftX = m.indent ? 18 : 10
                if (m.dotColor)
                    leftX += 15
                else if (m.icon)
                    leftX += 22
                var lblW = measureTextWidth(labelMetrics, m.label)
                var hasSub = Boolean(m.submenu && m.submenu.length > 0)
                var rightPad = 14
                if (hasSub)
                    rightPad = 32
                else if (m.shortcut)
                    rightPad = measureTextWidth(shortcutMetrics, m.shortcut) + 28
                else if (m.checked)
                    rightPad = 30
                rowW = leftX + lblW + rightPad
            }
            if (rowW > maxRowW)
                maxRowW = rowW
        }
        return maxRowW
    }

    function estimatedMenuHeight() {
        if (!card.menuItems || card.menuItems.length === 0)
            return 0
        var itemsH = 0
        var spacing = menuColumn.spacing
        for (var i = 0; i < card.menuItems.length; ++i) {
            var m = card.menuItems[i]
            if (i > 0)
                itemsH += spacing
            if (!m)
                itemsH += 28
            else if (m.separator)
                itemsH += 9
            else if (m.header)
                itemsH += 22
            else if (m.swatches)
                itemsH += 30
            else
                itemsH += 28
        }
        return itemsH
    }

    function updateCardGeometry() {
        var anchorItem = card._anchorItem
        var overlayParent = card._overlayParent
        if (!anchorItem || !overlayParent)
            return

        var mapped = anchorItem.mapToItem(overlayParent, card._anchorLocalX, card._anchorLocalY)
        var margin = card.margins
        var hasMenuItems = Boolean(card.menuItems && card.menuItems.length > 0)
        var contentH = hasMenuItems
            ? card.estimatedMenuHeight()
            : (card.contentItem ? card.contentItem.implicitHeight : menuColumn.implicitHeight)
        var contentW = (card.contentItem && card.contentItem !== menuScroll)
            ? card.contentItem.implicitWidth
            : (hasMenuItems ? card.estimatedItemsWidth(card.menuItems) : menuColumn.implicitWidth)
        var maxAllowedH = Math.max(40, overlayParent.height - 2 * margin)
        var maxAllowedW = Math.min(card.cardMaxWidth, Math.max(120, overlayParent.width - 2 * margin))
        var minAllowedW = Math.min(card.cardMinWidth, maxAllowedW)
        var naturalW = Math.max(contentW + card.leftPadding + card.rightPadding, minAllowedW)
        var naturalH = Math.max(contentH + card.topPadding + card.bottomPadding, 40)
        var cardW = Math.min(naturalW, maxAllowedW)
        var cardH = Math.min(naturalH, maxAllowedH)
        var maxX = Math.max(margin, overlayParent.width - cardW - margin)
        var maxY = Math.max(margin, overlayParent.height - cardH - margin)

        var clampedX = Math.round(Math.max(margin, Math.min(mapped.x, maxX)))
        var clampedY = Math.round(Math.max(margin, Math.min(mapped.y, maxY)))
        card._backdropOffsetX = clampedX
        card._backdropOffsetY = clampedY

        if (card.hostPopupItem) {
            var hostOrigin = card.hostPopupItem.mapToItem(overlayParent, 0, 0)
            card.x = Math.round(clampedX - hostOrigin.x)
            card.y = Math.round(clampedY - hostOrigin.y)
        } else {
            card.x = clampedX
            card.y = clampedY
        }

        card.width = Math.round(cardW)
        card.height = Math.round(cardH)
    }

    Connections {
        target: card.contentItem
        function onImplicitHeightChanged() {
            if (card.visible && card._hasAnchor)
                card.updateCardGeometry()
        }
    }

    function closeInternally() {
        closedInternally = true
        var prevExit = card.exit
        card.exit = null
        close()
        card.exit = prevExit
    }

    function openAt(anchorItem, localX, localY) {
        if (!anchorItem)
            return
        if (submenuPopup.visible) {
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
        activeSubmenuId = ""
        card.closedByAction = false
        card.closedByEscape = false
        card.closedInternally = false

        var anchorWin = anchorItem.Window ? anchorItem.Window.window : null
        card._resolvedBackdropSource = card.backdropSourceItem
            ? card.backdropSourceItem
            : (anchorWin && anchorWin.popoverBackdropSource ? anchorWin.popoverBackdropSource : null)

        var overlayParent = Overlay.overlay
        if (!overlayParent) {
            var cur = anchorItem
            while (cur && cur.parent)
                cur = cur.parent
            overlayParent = cur
        }
        if (!overlayParent)
            overlayParent = card.parent
        if (!overlayParent)
            return

        card._anchorItem = anchorItem
        card._anchorLocalX = localX
        card._anchorLocalY = localY
        card._overlayParent = overlayParent
        card._hasAnchor = true
        if (card.contentItem === menuScroll)
            menuScroll.contentY = 0

        if (card.hostPopupItem)
            card.parent = card.hostPopupItem
        else
            card.parent = overlayParent

        card.updateCardGeometry()
        card.open()
        menuColumn.forceLayout()
    }

    function openSubmenuForRow(rowData, rowItem) {
        if (!rowData || !rowData.submenu || rowData.submenu.length === 0 || !rowItem)
            return
        submenuOpenTimer.stop()
        submenuCloseTimer.stop()

        var targetParent = card.parent
        if (!targetParent)
            return

        submenuPopup.parent = card.background
        submenuPopup.closedBySelection = false
        submenuPopup.submenuItems = rowData.submenu
        card.activeSubmenuId = rowData.id ? String(rowData.id) : ""

        var subItemsH = 0
        for (var i = 0; i < rowData.submenu.length; ++i) {
            var sm = rowData.submenu[i]
            if (i > 0)
                subItemsH += 2
            subItemsH += sm.separator ? 9 : (sm.header ? 22 : 28)
        }
        var margin = card.margins
        var subMaxW = Math.min(card.cardMaxWidth, Math.max(156, targetParent.width - 2 * margin))
        var subMeasuredW = card.estimatedItemsWidth(rowData.submenu) + submenuPopup.leftPadding + submenuPopup.rightPadding
        var subW = Math.max(156, Math.min(subMaxW, Math.max(subMeasuredW, submenuColumn.implicitWidth + submenuPopup.leftPadding + submenuPopup.rightPadding)))
        var subH = Math.min(Math.max(subItemsH + submenuPopup.topPadding + submenuPopup.bottomPadding, 36), Math.max(40, targetParent.height - 2 * margin))

        var rowPos = rowItem.mapToItem(targetParent, 0, 0)
        var rightX = card.x + card.width + 2
        var leftX = card.x - subW - 2
        var chosenX = (rightX + subW <= targetParent.width - margin) ? rightX : leftX
        var maxX = Math.max(margin, targetParent.width - subW - margin)
        var maxY = Math.max(margin, targetParent.height - subH - margin)

        var clampedWinX = Math.round(Math.max(margin, Math.min(chosenX, maxX)))
        var clampedWinY = Math.round(Math.max(margin, Math.min(rowPos.y - 4, maxY)))
        submenuPopup.width = Math.round(subW)
        submenuPopup.height = Math.round(subH)
        submenuPopup.x = clampedWinX - card.x
        submenuPopup.y = clampedWinY - card.y
        submenuPopup.open()
        submenuColumn.forceLayout()
    }

    function scheduleOpenSubmenu(rowData, rowItem) {
        submenuCloseTimer.stop()
        if (submenuPopup.visible && activeSubmenuId === String(rowData.id || ""))
            return
        _pendingSubmenuData = rowData
        _pendingSubmenuRow = rowItem
        submenuOpenTimer.restart()
    }

    function scheduleCloseSubmenu() {
        submenuOpenTimer.stop()
        if (submenuPopup.visible)
            submenuCloseTimer.restart()
    }

    function submenuItemAt(idx) {
        return submenuRepeater.itemAt(idx)
    }

    function rowItemAt(idx) {
        return menuRepeater.itemAt(idx)
    }

    function findRowById(actionId) {
        for (var i = 0; i < menuRepeater.count; ++i) {
            var it = menuRepeater.itemAt(i)
            if (it && it.modelData && String(it.modelData.id || "") === actionId)
                return it
        }
        return null
    }

    function findSubmenuRowById(actionId) {
        for (var i = 0; i < submenuRepeater.count; ++i) {
            var it = submenuRepeater.itemAt(i)
            if (it && it.modelData && String(it.modelData.id || "") === actionId)
                return it
        }
        return null
    }

    Timer {
        id: submenuOpenTimer
        interval: 120
        repeat: false
        onTriggered: {
            if (card.visible && card._pendingSubmenuData && card._pendingSubmenuRow)
                card.openSubmenuForRow(card._pendingSubmenuData, card._pendingSubmenuRow)
        }
    }

    Timer {
        id: submenuCloseTimer
        interval: 220
        repeat: false
        onTriggered: {
            if (submenuPopup.visible && !submenuHover.hovered) {
                submenuPopup.closedBySelection = true
                submenuPopup.close()
                card.activeSubmenuId = ""
            }
        }
    }

    property Transition _cardEnterTransition: Transition {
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

    property Transition _cardExitTransition: Transition {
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

    enter: Motion.scale > 0 ? _cardEnterTransition : null
    exit: Motion.scale > 0 ? _cardExitTransition : null

    background: Item {
        RavelToolTipHost {}
        SoftShadow {
            objectName: "popoverSoftShadow"
            anchors.fill: parent
            radius: Theme.radiusControl
            blurSigma: 12.0
            spread: 28.0
            offsetY: 6.0
            active: card.visible && card.opacity > 0.01
        }
        FrostedBackdrop {
            id: cardFrostedBackdrop
            objectName: "popoverFrostedBackdrop"
            anchors.fill: parent
            sourceItem: card.backdropSourceItem
                ? card.backdropSourceItem
                : (card._resolvedBackdropSource
                    ? card._resolvedBackdropSource
                    : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null))
            active: card.visible && card.opacity > 0.01
            sourceOffsetX: card.hostPopupItem ? card._backdropOffsetX : card.x
            sourceOffsetY: card.hostPopupItem ? card._backdropOffsetY : card.y
            radius: Theme.radiusControl
            borderWidth: Theme.borderWidth
        }
    }

    contentItem: Flickable {
        id: menuScroll
        objectName: "popoverMenuScroll"
        focus: true
        implicitWidth: menuColumn.implicitWidth
        implicitHeight: (card.menuItems && card.menuItems.length > 0)
            ? card.estimatedMenuHeight()
            : menuColumn.implicitHeight
        clip: true
        contentWidth: width
        contentHeight: (card.menuItems && card.menuItems.length > 0)
            ? card.estimatedMenuHeight()
            : menuColumn.implicitHeight
        boundsBehavior: Flickable.StopAtBounds

        Keys.onEscapePressed: function(event) {
            if (submenuPopup.visible) {
                submenuPopup.closedBySelection = true
                submenuPopup.close()
                event.accepted = true
                return
            }
            card.closedByEscape = true
            card.close()
            event.accepted = true
        }

        HoverHandler {
            id: cardHover
        }

        Column {
            id: menuColumn
            width: Math.max(1, menuScroll.width)
            spacing: 2

            onImplicitHeightChanged: {
                if (card.visible && card._hasAnchor)
                    card.updateCardGeometry()
            }

            Repeater {
                id: menuRepeater
                model: card.menuItems

                delegate: Item {
                    id: menuEntry

                    required property var modelData
                    readonly property bool isSeparator: Boolean(modelData.separator)
                    readonly property bool isHeader: Boolean(modelData.header)
                    readonly property bool isSwatches: Boolean(modelData.swatches)
                    readonly property bool isDestructive: Boolean(modelData.destructive)
                    readonly property bool isChecked: Boolean(modelData.checked)
                    readonly property bool hasSubmenu: Boolean(modelData.submenu && modelData.submenu.length > 0)
                    readonly property bool isSubmenuOpen: hasSubmenu && card.hasOpenSubmenu && card.activeSubmenuId === String(modelData.id || "")
                    readonly property bool isEnabled: modelData.enabled === undefined ? true : Boolean(modelData.enabled)
                    readonly property string labelText: actionLabel.text
                    readonly property color checkColor: checkMark.color

                    width: menuColumn.width
                    height: isSeparator ? 9 : (isHeader ? 22 : (isSwatches ? 30 : 28))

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
                                        card.closedByAction = true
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
                        objectName: menuEntry.modelData.id ? ("menuRow_" + String(menuEntry.modelData.id)) : ""
                        visible: !menuEntry.isSeparator && !menuEntry.isHeader && !menuEntry.isSwatches
                        anchors.fill: parent
                        radius: Theme.radiusRow - 2
                        color: ((actionMouse.containsMouse || menuEntry.isSubmenuOpen) && menuEntry.isEnabled)
                            ? Theme.fillButtonHover
                            : "transparent"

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
                                return (c && c.a !== undefined && c.a > 0.01 && !Qt.colorEqual(c, "#000000")) ? c : Theme.iconPrimary
                            }
                        }

                        // Optional Lucide icon for menu items (e.g. Fill Password…)
                        Loader {
                            id: actionIconLoader
                            active: !groupDot.visible && Boolean(menuEntry.modelData.icon)
                            visible: active
                            x: menuEntry.modelData.indent ? 18 : 10
                            width: active ? 16 : 0
                            height: active ? 16 : 0
                            anchors.verticalCenter: parent.verticalCenter
                            sourceComponent: WonderIcon {
                                name: menuEntry.modelData.icon ? String(menuEntry.modelData.icon) : ""
                                opticalSize: 16
                                color: !menuEntry.isEnabled
                                    ? Theme.textDisabled
                                    : (menuEntry.isDestructive ? Theme.danger : Theme.iconSecondary)
                            }
                        }

                        Text {
                            id: actionLabel
                            anchors.verticalCenter: parent.verticalCenter
                            x: {
                                if (groupDot.visible)
                                    return groupDot.x + groupDot.width + 7
                                if (actionIconLoader.active)
                                    return actionIconLoader.x + actionIconLoader.width + 6
                                return menuEntry.modelData.indent ? 18 : 10
                            }
                            width: Math.max(0, parent.width - x - (submenuChevron.visible ? 26 : (shortcutLabel.visible ? (shortcutLabel.implicitWidth + 18) : (checkMark.visible ? 26 : 10))))
                            text: menuEntry.modelData.label ? String(menuEntry.modelData.label) : ""
                            textFormat: Text.PlainText
                            color: !menuEntry.isEnabled
                                ? Theme.textDisabled
                                : (menuEntry.isDestructive ? Theme.danger : Theme.textPrimary)
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody - 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

                        WonderIcon {
                            id: submenuChevron
                            visible: menuEntry.hasSubmenu
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.right: parent.right
                            anchors.rightMargin: 8
                            name: "chevron-right"
                            opticalSize: 16
                            color: menuEntry.isSubmenuOpen ? Theme.textPrimary : Theme.textSecondary
                        }

                        Text {
                            id: shortcutLabel
                            visible: !menuEntry.hasSubmenu && Boolean(menuEntry.modelData.shortcut)
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.right: parent.right
                            anchors.rightMargin: 10
                            text: menuEntry.modelData.shortcut ? String(menuEntry.modelData.shortcut) : ""
                            textFormat: Text.PlainText
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        WonderIcon {
                            id: checkMark
                            objectName: "menuCheckMark"
                            visible: menuEntry.isChecked && !submenuChevron.visible && !shortcutLabel.visible
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.right: parent.right
                            anchors.rightMargin: 8
                            name: "check"
                            opticalSize: 16
                            color: Theme.workspaceAccent
                            scale: visible ? 1.0 : 0.8

                            Behavior on scale {
                                enabled: !Motion.reducedMotion
                                ScaleAnimator {
                                    duration: Motion.iconPop
                                    easing.type: Easing.BezierSpline
                                    easing.bezierCurve: Motion.popCurve
                                }
                            }
                        }

                        MouseArea {
                            id: actionMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: menuEntry.isEnabled
                            cursorShape: menuEntry.isEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor

                            onEntered: {
                                if (menuEntry.hasSubmenu)
                                    card.scheduleOpenSubmenu(menuEntry.modelData, actionRow)
                                else
                                    card.scheduleCloseSubmenu()
                            }

                            onExited: {
                                if (menuEntry.hasSubmenu)
                                    card.scheduleCloseSubmenu()
                            }

                            onClicked: {
                                if (menuEntry.hasSubmenu) {
                                    card.openSubmenuForRow(menuEntry.modelData, actionRow)
                                    return
                                }
                                if (submenuPopup.visible) {
                                    submenuPopup.closedBySelection = true
                                    submenuPopup.close()
                                }
                                var actionId = menuEntry.modelData.id ? String(menuEntry.modelData.id) : ""
                                var keepOpen = Boolean(menuEntry.modelData.keepOpen)
                                if (!keepOpen) {
                                    card.closedByAction = true
                                    card.close()
                                }
                                if (actionId.length > 0)
                                    card.menuItemTriggered(actionId)
                            }
                        }
                    }
                }
            }
        }
    }

    // Flyout submenu popup matching parent PopoverCard's creamy frosted glass & clamping
    Popup {
        id: submenuPopup
        objectName: card.objectName.length > 0 ? (card.objectName + "_submenu") : "popoverSubmenu"

        property var submenuItems: []
        property bool closedBySelection: false

        popupType: Popup.Item
        modal: false
        focus: false
        padding: 4
        margins: 6
        clip: false
        z: 105
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

        onAboutToShow: {
        closedByAction = false
        closedByEscape = false
        closedInternally = false
    }

    onClosed: {
            var bySelection = closedBySelection
            closedBySelection = false
            card.activeSubmenuId = ""
            // CloseOnPressOutsideParent fires only when pressing outside both submenu and parent card.
            if (!bySelection && card.visible)
                card.close()
        }

        enter: Transition {
            ParallelAnimation {
                OpacityAnimator {
                    from: 0.0
                    to: 1.0
                    duration: Motion.fast
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
                ScaleAnimator {
                    from: 0.96
                    to: 1.0
                    duration: Motion.fast
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        exit: Transition {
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
                objectName: "submenuSoftShadow"
                anchors.fill: parent
                radius: Theme.radiusControl
                blurSigma: 11.0
                spread: 26.0
                offsetY: 5.0
                active: submenuPopup.visible && submenuPopup.opacity > 0.01
            }
            FrostedBackdrop {
                id: submenuFrostedBackdrop
                objectName: "submenuFrostedBackdrop"
                anchors.fill: parent
                sourceItem: card.backdropSourceItem
                    ? card.backdropSourceItem
                    : (card._resolvedBackdropSource
                        ? card._resolvedBackdropSource
                        : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null))
                active: submenuPopup.visible && submenuPopup.opacity > 0.01
                sourceOffsetX: card.x + submenuPopup.x
                sourceOffsetY: card.y + submenuPopup.y
                radius: Theme.radiusControl
                borderWidth: Theme.borderWidth
            }
        }

        contentItem: Item {
            implicitWidth: submenuColumn.implicitWidth
            implicitHeight: submenuColumn.implicitHeight

            HoverHandler {
                id: submenuHover
                onHoveredChanged: {
                    if (hovered)
                        submenuCloseTimer.stop()
                    else
                        card.scheduleCloseSubmenu()
                }
            }

            Column {
                id: submenuColumn
                width: Math.max(148, parent.width)
                spacing: 2

                Repeater {
                    id: submenuRepeater
                    model: submenuPopup.submenuItems

                    delegate: Rectangle {
                        id: subRow
                        required property var modelData
                        readonly property bool isChecked: Boolean(modelData.checked)
                        readonly property bool isEnabled: modelData.enabled === undefined ? true : Boolean(modelData.enabled)
                        readonly property string labelText: subLabel.text
                        readonly property color checkColor: subCheckMark.color
                        objectName: modelData.id ? ("submenuRow_" + String(modelData.id)) : ""

                        width: submenuColumn.width
                        height: 28
                        radius: Theme.radiusRow - 2
                        color: (subMouse.containsMouse && isEnabled) ? Theme.fillButtonHover : "transparent"

                        Text {
                            id: subLabel
                            anchors.verticalCenter: parent.verticalCenter
                            x: 10
                            width: Math.max(0, parent.width - x - 24)
                            text: subRow.modelData.label ? String(subRow.modelData.label) : ""
                            textFormat: Text.PlainText
                            color: subRow.isEnabled ? Theme.textPrimary : Theme.textDisabled
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody - 1
                            font.weight: subRow.isChecked ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

                        WonderIcon {
                            id: subCheckMark
                            objectName: "submenuCheckMark"
                            visible: subRow.isChecked
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.right: parent.right
                            anchors.rightMargin: 8
                            name: "check"
                            opticalSize: 16
                            color: Theme.workspaceAccent
                            scale: visible ? 1.0 : 0.8

                            Behavior on scale {
                                enabled: !Motion.reducedMotion
                                ScaleAnimator {
                                    duration: Motion.iconPop
                                    easing.type: Easing.BezierSpline
                                    easing.bezierCurve: Motion.popCurve
                                }
                            }
                        }

                        MouseArea {
                            id: subMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: subRow.isEnabled
                            cursorShape: subRow.isEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onEntered: submenuCloseTimer.stop()
                            onClicked: {
                                var subActionId = subRow.modelData.id ? String(subRow.modelData.id) : ""
                                var keepOpen = Boolean(subRow.modelData.keepOpen)
                                if (!keepOpen) {
                                    submenuPopup.closedBySelection = true
                                    submenuPopup.close()
                                    card.closedByAction = true
                                    card.close()
                                }
                                if (subActionId.length > 0)
                                    card.menuItemTriggered(subActionId)
                            }
                        }
                    }
                }
            }
        }
    }
}
