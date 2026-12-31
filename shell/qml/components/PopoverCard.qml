import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Shared in-window frosted-glass popup card (§2.11) with hover/click flyout submenu support.
// Uses Popup.Item (via GlassPopup) so menus and popovers stay inside the Wayland surface with zero xdg_popup drift.
GlassPopup {
    id: card

    component MenuReducedEnterTransition: Transition {
        NumberAnimation {
            property: "opacity"
            from: 0.0
            to: 1.0
            duration: Motion.menuFadeIn
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    component MenuExitFullTransition: Transition {
        id: exitFullTrans
        property var owner: null
        ParallelAnimation {
            onStarted: if (exitFullTrans.owner) exitFullTrans.owner._openIntent = false
            NumberAnimation {
                property: "opacity"
                from: 1.0
                to: 0.0
                duration: Motion.menuOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.menuOutCurve
            }
            NumberAnimation {
                property: "scale"
                from: 1.0
                to: Motion.menuLeaveScale
                duration: Motion.menuOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.menuOutCurve
            }
        }
    }

    component MenuExitReducedTransition: Transition {
        id: exitReducedTrans
        property var owner: null
        NumberAnimation {
            onStarted: if (exitReducedTrans.owner) exitReducedTrans.owner._openIntent = false
            property: "opacity"
            from: 1.0
            to: 0.0
            duration: Motion.menuFadeOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.menuOutCurve
        }
    }

    function _syncMenuTransitions(popup, fullEnter, reducedEnter, fullExit, reducedExit) {
        if (popup.visible)
            return
        if (!Motion.fadesAllowed) {
            popup.enter = null
            popup.exit = null
            // An interrupted exit can leave a reused menu partly transparent
            // when the next open has no transition to restore its final state.
            popup.opacity = 1
            popup.scale = 1
        } else if (Motion.reducedMotion) {
            popup.enter = reducedEnter
            popup.exit = reducedExit
        } else {
            popup.enter = fullEnter
            popup.exit = fullExit
        }
    }

    property var menuItems: []
    property int cardMinWidth: 210
    property int cardMaxWidth: 340
    property bool closedByAction: false
    property bool closedByEscape: false
    property bool closedInternally: false
    property bool _closedByHost: false
    property Item _triggerItem: null
    property bool _toggleOnTriggerClick: false
    property bool _pendingKeyboardSeed: false
    property string activeSubmenuId: ""
    property var _pendingSubmenuData: null
    property Item _pendingSubmenuRow: null
    property Item _anchorItem: null
    property real _anchorLocalX: 0
    property real _anchorLocalY: 0
    property Item _overlayParent: null
    property bool _hasAnchor: false
    property bool _anchorIsButton: false
    // RAV-76: shared critically-damped GlassHighlight state with keyboard/mouse handoff.
    property Item _hoveredRowItem: null
    property Item _submenuOpenRowItem: null
    property Item _submenuHoveredRowItem: null
    property bool _keyboardActive: false
    property int _keyboardRowIndex: -1
    property int _submenuKeyboardRowIndex: -1
    property point _keyboardLastPointerScene: Qt.point(-1, -1)
    property bool _hasKeyboardPointerOrigin: false
    readonly property Item _effectiveHighlightRow: {
        if (_keyboardActive) {
            if (submenuPopup._openIntent)
                return _submenuOpenRowItem
            if (_keyboardRowIndex >= 0) {
                var kbRow = menuRepeater.itemAt(_keyboardRowIndex)
                if (kbRow && kbRow.isAction && kbRow.isEnabled)
                    return kbRow
            }
            return null
        }
        if (_hoveredRowItem)
            return _hoveredRowItem
        return submenuPopup._openIntent ? _submenuOpenRowItem : null
    }
    readonly property Item _effectiveSubmenuHighlightRow: {
        if (_keyboardActive && submenuPopup._openIntent && _submenuKeyboardRowIndex >= 0) {
            var kbSub = submenuRepeater.itemAt(_submenuKeyboardRowIndex)
            if (_isRowEnabledAction(kbSub))
                return kbSub
        }
        return _submenuHoveredRowItem
    }
    // RAV-48 §2.0: a level picked in a menu shows its check (and chip) at once, then the menu
    // closes after Motion.tileConfirm.
    property string pendingCheckGroup: ""
    property string pendingCheckId: ""
    property string pendingChipId: ""

    readonly property bool hasOpenSubmenu: submenuPopup._openIntent
    readonly property var submenuPopupItem: submenuPopup

    signal menuItemTriggered(string actionId)
    signal swatchSelected(color swatchColor)

    glassSize: "card"
    // Preserve RAV-76's menu grow-in/close timing (200/120 ms, scale 0.88, criticalCurve).
    useGlassTransitions: false
    includeToolTipHost: true
    modal: false
    enabled: _openIntent
    wantsFocus: _openIntent
    padding: Theme.glassPad
    margins: 6
    clip: false
    closePolicy: submenuPopup.visible
        ? Popup.CloseOnEscape
        : (hostPopupItem ? (Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent) : (Popup.CloseOnEscape | Popup.CloseOnPressOutside))

    z: zMenu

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
        _hoveredRowItem = null
        _submenuOpenRowItem = null
        _keyboardActive = false
        _keyboardRowIndex = -1
        _submenuKeyboardRowIndex = -1
        _hasKeyboardPointerOrigin = false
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

    onPopupAboutToShow: {
        closedByAction = false
        closedByEscape = false
        closedInternally = false
        _closedByHost = false
        pendingCheckGroup = ""
        pendingCheckId = ""
        pendingChipId = ""
        _hoveredRowItem = null
        _submenuOpenRowItem = null
        _keyboardActive = false
        _keyboardRowIndex = -1
        _submenuKeyboardRowIndex = -1
        _hasKeyboardPointerOrigin = false
        menuHighlight.resetGlide()
    }

    onPopupOpened: {
        if (card.hostPopup && card._openIntent && card.contentItem === menuScroll && !menuScroll.activeFocus)
            menuScroll.forceActiveFocus()
    }

    onAboutToHide: {
        _openIntent = false
        submenuOpenTimer.stop()
        submenuCloseTimer.stop()
        if (submenuPopup.visible || submenuPopup._openIntent) {
            submenuPopup._openIntent = false
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
        if (card.hostPopup) {
            if (card.hostPopup._hostedFlyoutStateChanged)
                card.hostPopup._hostedFlyoutStateChanged(card)
            var dismissedOutsideHost = !card.closedByAction && !card.closedByEscape
                && !card.closedInternally && !card._closedByHost
            if (dismissedOutsideHost && card.hostPopup.visible && card.hostPopup._openIntent)
                card.hostPopup.close()
        }
    }

    onClosed: {
        var returnTrigger = card._triggerItem
        var wasAction = card.closedByAction
        var wasEscape = card.closedByEscape
        _openIntent = false
        submenuOpenTimer.stop()
        submenuCloseTimer.stop()
        confirmCloseTimer.stop()
        pendingCheckGroup = ""
        pendingCheckId = ""
        pendingChipId = ""
        _pendingSubmenuData = null
        _pendingSubmenuRow = null
        _anchorItem = null
        _overlayParent = null
        _hasAnchor = false
        _anchorIsButton = false
        _triggerItem = null
        _toggleOnTriggerClick = false
        _closedByHost = false
        _pendingKeyboardSeed = false
        closedInternally = false
        activeSubmenuId = ""
        _hoveredRowItem = null
        _submenuOpenRowItem = null
        _submenuHoveredRowItem = null
        _keyboardActive = false
        _keyboardRowIndex = -1
        _submenuKeyboardRowIndex = -1
        _hasKeyboardPointerOrigin = false
        menuHighlight.resetGlide()
        submenuHighlight.resetGlide()
        if (submenuPopup.visible || submenuPopup._openIntent) {
            submenuPopup._openIntent = false
            submenuPopup.closedBySelection = true
            submenuPopup.visible = false
        }
        syncCardTransitions()
        card.opacity = 1.0
        card.scale = 1.0
        if (card.hostPopup && card.hostPopup.visible && card.hostPopup._openIntent && !card.hostPopup.hasOpenHostedFlyout) {
            var hostContent = card.hostPopup.contentItem
            if (hostContent && !hostContent.activeFocus)
                card._restoreHostFocus(wasEscape || wasAction, returnTrigger)
        }
    }

    function _isRowEnabledAction(rowItem) {
        return Boolean(rowItem && (rowItem.isAction || (rowItem.isChips && rowItem.modelData.keepOpen)) && rowItem.isEnabled)
    }

    function _indexForRowItem(rowItem, inSubmenu) {
        if (!rowItem)
            return -1
        var repeater = inSubmenu ? submenuRepeater : menuRepeater
        for (var i = 0; i < repeater.count; ++i) {
            if (repeater.itemAt(i) === rowItem)
                return i
        }
        return -1
    }

    function _firstEnabledActionIndexInModel(items) {
        if (!items)
            return -1
        for (var i = 0; i < items.length; ++i) {
            var m = items[i]
            if (!m || m.separator || m.header || m.caption || m.swatches || (m.chips && !m.keepOpen))
                continue
            if (m.enabled !== undefined && !Boolean(m.enabled))
                continue
            return i
        }
        return -1
    }

    function _captureKeyboardPointerOrigin() {
        if (submenuPopup._openIntent && submenuHover.hovered) {
            _keyboardLastPointerScene = submenuHover.point.scenePosition
            _hasKeyboardPointerOrigin = true
        } else if (cardHover.hovered) {
            _keyboardLastPointerScene = cardHover.point.scenePosition
            _hasKeyboardPointerOrigin = true
        } else {
            _hasKeyboardPointerOrigin = false
        }
    }

    function _stepKeyboardRow(delta, inSubmenu) {
        var repeater = inSubmenu ? submenuRepeater : menuRepeater
        var count = repeater.count
        if (count <= 0)
            return
        var curIdx = inSubmenu ? _submenuKeyboardRowIndex : _keyboardRowIndex
        if (!_keyboardActive || curIdx < 0 || curIdx >= count) {
            var seedRow = inSubmenu
                ? _submenuHoveredRowItem
                : (_hoveredRowItem ? _hoveredRowItem : (submenuPopup._openIntent ? _submenuOpenRowItem : null))
            curIdx = _indexForRowItem(seedRow, inSubmenu)
        }
        var nextIdx = -1
        if (curIdx < 0) {
            var start = delta >= 0 ? 0 : count - 1
            for (var k = 0; k < count; ++k) {
                var idx0 = (start + k * delta + count) % count
                if (_isRowEnabledAction(repeater.itemAt(idx0))) {
                    nextIdx = idx0
                    break
                }
            }
        } else {
            for (var step = 1; step <= count; ++step) {
                var cand = (curIdx + step * delta + count) % count
                if (_isRowEnabledAction(repeater.itemAt(cand))) {
                    nextIdx = cand
                    break
                }
            }
        }
        if (nextIdx < 0)
            return
        _captureKeyboardPointerOrigin()
        _keyboardActive = true
        _hoveredRowItem = null
        _submenuHoveredRowItem = null
        if (inSubmenu) {
            _submenuKeyboardRowIndex = nextIdx
            const row = submenuRepeater.itemAt(nextIdx)
            const view = submenuPopup.contentItem
            if (row && row.y < view.contentY)
                view.contentY = row.y
            else if (row && row.y + row.height > view.contentY + view.height)
                view.contentY = row.y + row.height - view.height
        } else {
            _keyboardRowIndex = nextIdx
            if (card.contentItem === menuScroll) {
                var rowItem = repeater.itemAt(nextIdx)
                if (rowItem) {
                    var top = rowItem.y
                    var bottom = rowItem.y + rowItem.height
                    if (top < menuScroll.contentY)
                        menuScroll.contentY = top
                    else if (bottom > menuScroll.contentY + menuScroll.height)
                        menuScroll.contentY = Math.max(0, bottom - menuScroll.height)
                }
            }
        }
    }

    function _openSubmenuFromKeyboard(rowItem) {
        if (!rowItem || !rowItem.hasSubmenu)
            return false
        var idx = _indexForRowItem(rowItem, false)
        _captureKeyboardPointerOrigin()
        _keyboardActive = true
        _hoveredRowItem = null
        _submenuHoveredRowItem = null
        _keyboardRowIndex = idx
        openSubmenuForRow(rowItem.modelData, rowItem.anchorRow)
        _submenuKeyboardRowIndex = _firstEnabledActionIndexInModel(rowItem.modelData.submenu)
        return true
    }

    function _activateKeyboardRow() {
        var activeRow = submenuPopup._openIntent ? _effectiveSubmenuHighlightRow : _effectiveHighlightRow
        if (!_isRowEnabledAction(activeRow))
            return false
        if (!submenuPopup._openIntent && activeRow.hasSubmenu)
            return _openSubmenuFromKeyboard(activeRow)
        triggerRow(activeRow.modelData, activeRow.anchorRow, submenuPopup._openIntent)
        return true
    }

    function _releaseKeyboardToMouse(rowItem, inSubmenu) {
        _keyboardActive = false
        _keyboardRowIndex = -1
        _submenuKeyboardRowIndex = -1
        _hasKeyboardPointerOrigin = false
        if (inSubmenu)
            _submenuHoveredRowItem = rowItem
        else
            _hoveredRowItem = rowItem
    }

    function setHoveredRow(rowItem, inSubmenu) {
        if (inSubmenu ? !submenuPopup._openIntent : !card._openIntent)
            return
        _releaseKeyboardToMouse(rowItem, inSubmenu)
    }

    function pointerEnteredRow(rowItem, inSubmenu) {
        if (inSubmenu ? !submenuPopup._openIntent : !card._openIntent)
            return false
        if (_keyboardActive)
            return false
        if (inSubmenu)
            _submenuHoveredRowItem = rowItem
        else
            _hoveredRowItem = rowItem
        return true
    }

    function pointerMovedOnRow(rowItem, inSubmenu, localX, localY) {
        if (inSubmenu ? !submenuPopup._openIntent : !card._openIntent)
            return false
        if (_keyboardActive) {
            var scenePt = rowItem.mapToItem(null, localX, localY)
            if (_hasKeyboardPointerOrigin) {
                var dx = scenePt.x - _keyboardLastPointerScene.x
                var dy = scenePt.y - _keyboardLastPointerScene.y
                if (dx * dx + dy * dy < 4.0)
                    return false
            }
            _releaseKeyboardToMouse(rowItem, inSubmenu)
            return true
        }
        var current = inSubmenu ? _submenuHoveredRowItem : _hoveredRowItem
        if (current === rowItem)
            return false
        if (inSubmenu)
            _submenuHoveredRowItem = rowItem
        else
            _hoveredRowItem = rowItem
        return true
    }

    function clearHoveredRow(rowItem, inSubmenu) {
        if (inSubmenu) {
            if (!rowItem || _submenuHoveredRowItem === rowItem)
                _submenuHoveredRowItem = null
        } else {
            if (!rowItem || _hoveredRowItem === rowItem)
                _hoveredRowItem = null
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
        id: chipMetrics
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: Theme.fontWeightMedium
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

    function rowHeightFor(m) {
        if (!m)
            return Theme.glassRowH
        if (m.separator)
            return 9
        if (m.header || m.caption)
            return 22
        if (m.subtitle)
            return Theme.glassRowH + Theme.fontSmall + Theme.glassPad
        if (m.swatches || m.chips)
            return 30
        return Theme.glassRowH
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
            } else if (m.caption) {
                rowW = m.wrap ? Theme.glassRowH * 9 : 20 + measureTextWidth(shortcutMetrics, m.caption)
            } else if (m.swatches) {
                var sc = m.swatches.length || 0
                rowW = 20 + sc * 18 + Math.max(0, sc - 1) * 7
            } else if (m.chips) {
                rowW = 32 + 10
                for (var c = 0; c < m.chips.length; ++c)
                    rowW += measureTextWidth(chipMetrics, m.chips[c].label) + 2 * Theme.menuChipPadX + (c > 0 ? Theme.menuChipGap : 0)
            } else {
                var leftX = m.indent ? 18 : 10
                if (m.dotColor)
                    leftX += 15
                else if (m.icon)
                    leftX += 22
                else if (m.alignIcon)
                    leftX = 32
                var lblW = measureTextWidth(labelMetrics, m.label)
                var hasSub = Boolean(m.submenu && m.submenu.length > 0)
                var rightPad = 14
                if (hasSub) {
                    rightPad = 32
                    if (m.detail)
                        rightPad += measureTextWidth(shortcutMetrics, m.detail) + 10
                } else {
                    var slot = (m.checked || m.inherited || m.checkGroup) ? 22 : 0
                    var hint = m.shortcut ? measureTextWidth(shortcutMetrics, m.shortcut) + 22 : 0
                    rightPad = Math.max(14, slot + hint + 10)
                    if (m.checked && !m.shortcut)
                        rightPad = Math.max(rightPad, 30)
                }
                rowW = leftX + lblW + rightPad
                if (m.subtitle)
                    rowW = Math.max(rowW, leftX + measureTextWidth(shortcutMetrics, m.subtitle) + rightPad)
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
            if (i > 0)
                itemsH += spacing
            itemsH += card.rowHeightFor(card.menuItems[i])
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

        var posX = mapped.x
        var originRight = false
        var posY = mapped.y
        var originBottom = false
        if (card._anchorIsButton) {
            var btnTopLeft = anchorItem.mapToItem(overlayParent, 0, 0)
            var btnBottomRight = anchorItem.mapToItem(overlayParent, anchorItem.width, anchorItem.height)
            var btnRight = btnBottomRight.x
            var btnTop = btnTopLeft.y
            var btnCenterX = (btnTopLeft.x + btnRight) * 0.5
            var btnGap = Math.max(0, card._anchorLocalY - anchorItem.height)

            if (mapped.x + cardW <= overlayParent.width - margin) {
                posX = Math.max(margin, mapped.x)
                originRight = false
            } else {
                posX = Math.max(margin, Math.min(btnRight - cardW, maxX))
                originRight = (btnCenterX - posX) > (cardW * 0.5)
            }

            if (mapped.y + cardH <= overlayParent.height - margin) {
                posY = Math.max(margin, mapped.y)
                originBottom = false
            } else if (btnTop - btnGap - cardH >= margin) {
                posY = btnTop - btnGap - cardH
                originBottom = true
            } else {
                posY = Math.max(margin, Math.min(mapped.y, maxY))
                originBottom = ((btnTop + btnBottomRight.y) * 0.5 - posY) > (cardH * 0.5)
            }
        } else {
            if (mapped.x + cardW <= overlayParent.width - margin) {
                posX = Math.max(margin, mapped.x)
                originRight = false
            } else if (mapped.x - cardW >= margin) {
                posX = mapped.x - cardW
                originRight = true
            } else {
                posX = Math.max(margin, Math.min(mapped.x, maxX))
                originRight = (mapped.x - posX) > (cardW * 0.5)
            }

            if (mapped.y + cardH <= overlayParent.height - margin) {
                posY = Math.max(margin, mapped.y)
                originBottom = false
            } else if (mapped.y - cardH >= margin) {
                posY = mapped.y - cardH
                originBottom = true
            } else {
                posY = Math.max(margin, Math.min(mapped.y, maxY))
                originBottom = (mapped.y - posY) > (cardH * 0.5)
            }
        }

        var clampedX = Math.round(Math.max(margin, Math.min(posX, maxX)))
        var clampedY = Math.round(Math.max(margin, Math.min(posY, maxY)))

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
        card.syncBackdropOffset()

        // RAV-76: PopoverCard.transformOrigin always follows the click/anchor corner, including
        // when the menu flips left or upward to stay inside the window.
        card.transformOrigin = originBottom
            ? (originRight ? Item.BottomRight : Item.BottomLeft)
            : (originRight ? Item.TopRight : Item.TopLeft)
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
        closeImmediately()
    }

    function _restoreHostFocus(preferTrigger, savedTrigger) {
        if (!card.hostPopup || !card.hostPopup.visible || !card.hostPopup._openIntent || card.hostPopup.hasOpenHostedFlyout)
            return
        var trig = savedTrigger !== undefined ? savedTrigger : card._triggerItem
        var target = (preferTrigger && trig && trig.visible && trig.enabled && trig.activeFocusOnTab)
            ? trig
            : card.hostPopup.contentItem
        if (target && target.forceActiveFocus)
            target.forceActiveFocus()
    }

    function isPointInToggleTrigger(sourceItem, localX, localY) {
        if (!card._toggleOnTriggerClick || !card._triggerItem || !card._triggerItem.visible || !sourceItem)
            return false
        var hitItem = (card._triggerItem.hitArea !== undefined && card._triggerItem.hitArea)
            ? card._triggerItem.hitArea
            : card._triggerItem
        var pt = sourceItem.mapToItem(hitItem, localX, localY)
        return pt.x >= 0 && pt.x <= hitItem.width && pt.y >= 0 && pt.y <= hitItem.height
    }

    function closeFromHost(immediate) {
        var wasOpen = card._openIntent
        card._closedByHost = true
        if (immediate) {
            if (submenuPopup.visible) {
                submenuPopup.closedBySelection = true
                submenuPopup.closeImmediately()
            }
            card.closeImmediately()
        } else if (card.visible || card._openIntent) {
            card.close()
        }
        if (wasOpen && !immediate)
            card._restoreHostFocus(false)
    }

    function dismissByKeyboard() {
        var returnTrigger = card._triggerItem
        card.closedByEscape = true
        if (card.visible || card._openIntent)
            card.close()
        card._restoreHostFocus(true, returnTrigger)
    }

    function dismissOnEscape() {
        if (submenuPopup._openIntent || submenuPopup.visible) {
            var parentIdx = card._indexForRowItem(card._submenuOpenRowItem, false)
            submenuPopup.closedBySelection = true
            submenuPopup.close()
            if (card._keyboardActive && parentIdx >= 0)
                card._keyboardRowIndex = parentIdx
            return true
        }
        if (card.visible || card._openIntent) {
            if (card.hostPopup) {
                card.dismissByKeyboard()
            } else {
                card.closedByEscape = true
                card.close()
            }
            return true
        }
        return false
    }

    function openAt(anchorItem, localX, localY) {
        var isButton = Boolean(anchorItem && localX === 0 && anchorItem.width > 0 && anchorItem.height > 0 && localY >= anchorItem.height)
        card._triggerItem = anchorItem
        card._toggleOnTriggerClick = false
        card._pendingKeyboardSeed = false
        _openAnchored(anchorItem, localX, localY, isButton)
    }

    function openBelow(buttonItem, gap) {
        if (!buttonItem)
            return
        var offset = (gap === undefined) ? 4 : Number(gap)
        card._triggerItem = buttonItem
        card._toggleOnTriggerClick = false
        card._pendingKeyboardSeed = false
        _openAnchored(buttonItem, 0, buttonItem.height + offset, true)
    }

    function toggleAt(anchorItem, localX, localY, triggerItem, fromKeyboard) {
        if (!anchorItem)
            return false
        var trig = triggerItem || anchorItem
        if (card._openIntent && (!trig || card._triggerItem === trig)) {
            if (fromKeyboard)
                card.dismissByKeyboard()
            else
                card.closeFromHost(false)
            return false
        }
        var isButton = Boolean(anchorItem && localX === 0 && anchorItem.width > 0 && anchorItem.height > 0 && localY >= anchorItem.height)
        card._triggerItem = trig
        card._toggleOnTriggerClick = true
        card._pendingKeyboardSeed = Boolean(fromKeyboard)
        _openAnchored(anchorItem, localX, localY, isButton)
        return true
    }

    function toggleBelow(buttonItem, gap, triggerItem, fromKeyboard) {
        if (!buttonItem)
            return false
        var trig = triggerItem || buttonItem
        if (card._openIntent && (!trig || card._triggerItem === trig)) {
            if (fromKeyboard)
                card.dismissByKeyboard()
            else
                card.closeFromHost(false)
            return false
        }
        var offset = (gap === undefined) ? 4 : Number(gap)
        card._triggerItem = trig
        card._toggleOnTriggerClick = true
        card._pendingKeyboardSeed = Boolean(fromKeyboard)
        _openAnchored(buttonItem, 0, buttonItem.height + offset, true)
        return true
    }

    function _openAnchored(anchorItem, localX, localY, isButtonAnchor) {
        if (!anchorItem)
            return
        if (card.hostPopup && card.hostPopup._prepareHostedFlyoutOpen)
            card.hostPopup._prepareHostedFlyoutOpen(card)
        if (card.visible && !card._openIntent) {
            var savedTrigger = card._triggerItem
            var savedToggle = card._toggleOnTriggerClick
            var savedKbSeed = card._pendingKeyboardSeed
            card.closeImmediately()
            card._triggerItem = savedTrigger
            card._toggleOnTriggerClick = savedToggle
            card._pendingKeyboardSeed = savedKbSeed
        }
        if (submenuPopup.visible) {
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
        activeSubmenuId = ""
        card.closedByAction = false
        card.closedByEscape = false
        card.closedInternally = false
        card._closedByHost = false

        card.resolveBackdropFrom(anchorItem)

        var overlayParent = (anchorItem && anchorItem.Overlay && anchorItem.Overlay.overlay)
            ? anchorItem.Overlay.overlay
            : Overlay.overlay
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
        card._anchorIsButton = Boolean(isButtonAnchor)
        if (card.contentItem === menuScroll)
            menuScroll.contentY = 0

        if (card.hostPopupItem)
            card.parent = card.hostPopupItem
        else
            card.parent = overlayParent

        card.updateCardGeometry()
        if (!card.visible)
            card.syncCardTransitions()
        card.open()
        menuColumn.forceLayout()
        if (card.hostPopup && card.contentItem === menuScroll)
            menuScroll.forceActiveFocus()
        if (card._pendingKeyboardSeed) {
            card._pendingKeyboardSeed = false
            var firstIdx = card._firstEnabledActionIndexInModel(card.menuItems)
            if (firstIdx >= 0) {
                card._captureKeyboardPointerOrigin()
                card._keyboardActive = true
                card._hoveredRowItem = null
                card._submenuHoveredRowItem = null
                card._keyboardRowIndex = firstIdx
            }
        }
    }

    // Keep keyboard focus and the original anchor while a choice changes
    // the rows of the open flyout (including the named Essential picker).
    function replaceSubmenu(id, rows) {
        if (activeSubmenuId !== id || !_submenuOpenRowItem)
            return
        const entry = menuItems.find(m => m.id === id)
        if (!entry)
            return
        entry.submenu = rows
        const previous = _submenuKeyboardRowIndex
        openSubmenuForRow(entry, _submenuOpenRowItem.anchorRow)
        if (_keyboardActive)
            _submenuKeyboardRowIndex = previous >= 0 && previous < rows.length && rows[previous].id
                ? previous : _firstEnabledActionIndexInModel(rows)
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
        submenuPopup.contentItem.contentY = 0
        card.activeSubmenuId = rowData.id ? String(rowData.id) : ""

        var margin = card.margins
        var maxWidth = rowData.submenu.some(item => item.subtitle)
            ? Math.max(card.cardMaxWidth, Theme.glassRowH * 14) : card.cardMaxWidth
        var subMaxW = Math.min(maxWidth, Math.max(156, targetParent.width - 2 * margin))
        var subMeasuredW = card.estimatedItemsWidth(rowData.submenu) + submenuPopup.leftPadding + submenuPopup.rightPadding
        var subW = Math.max(156, Math.min(subMaxW, subMeasuredW))
        // Lay out wrapped captions at the final width before clamping the flyout.
        submenuPopup.width = Math.round(subW)
        submenuColumn.forceLayout()
        var subH = Math.min(Math.max(submenuColumn.implicitHeight + submenuPopup.topPadding + submenuPopup.bottomPadding, 36), Math.max(40, targetParent.height - 2 * margin))

        var rowPos = rowItem.mapToItem(targetParent, 0, 0)
        var rightX = card.x + card.width + Theme.glassPadPanel
        var leftX = card.x - subW - Theme.glassPadPanel
        var opensRight = (rightX + subW <= targetParent.width - margin)
        var chosenX = opensRight ? rightX : leftX
        var maxX = Math.max(margin, targetParent.width - subW - margin)
        var maxY = Math.max(margin, targetParent.height - subH - margin)

        var clampedWinX = Math.round(Math.max(margin, Math.min(chosenX, maxX)))
        var subRawY = rowPos.y - 4
        var subY = subRawY
        var subOriginBottom = false
        if (subRawY + subH <= targetParent.height - margin) {
            subY = Math.max(margin, subRawY)
            subOriginBottom = false
        } else if (rowPos.y + rowItem.height - subH >= margin) {
            subY = rowPos.y + rowItem.height - subH
            subOriginBottom = true
        } else {
            subY = Math.max(margin, Math.min(subRawY, maxY))
            subOriginBottom = (rowPos.y - subY) > (subH * 0.5)
        }
        var clampedWinY = Math.round(subY)
        // RAV-76: submenus slide in from x +/- Motion.menuSubmenuSlidePx and grow from the matching corner.
        submenuPopup.slideFromX = opensRight ? -Motion.menuSubmenuSlidePx : Motion.menuSubmenuSlidePx
        // An already visible Popup does not run enter again. Reapplying
        // slideFromX here used to leave the next card shifted toward its parent.
        if (submenuPopup.visible)
            submenuPopup.slideOffsetX = 0
        submenuPopup.transformOrigin = subOriginBottom
            ? (opensRight ? Item.BottomLeft : Item.BottomRight)
            : (opensRight ? Item.TopLeft : Item.TopRight)
        card._submenuOpenRowItem = rowItem ? rowItem.parent : null
        submenuPopup.height = Math.round(subH)
        submenuPopup.x = clampedWinX - card.x
        submenuPopup.y = clampedWinY - card.y
        submenuPopup.syncBackdropOffset()
        if (!submenuPopup.visible)
            submenuPopup.syncSubmenuTransitions()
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

    function cancelSubmenuClose() {
        submenuCloseTimer.stop()
    }

    function finishConfirmedSelection() {
        if (Motion.reducedMotion || Motion.tileConfirm <= 0) {
            confirmCloseTimer.stop()
            card.closeAfterSelection()
            return
        }
        confirmCloseTimer.restart()
    }

    function closeAfterSelection() {
        var returnTrigger = card._triggerItem
        var wasKb = card._keyboardActive
        if (submenuPopup.visible) {
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
        card.closedByAction = true
        if (card.visible)
            card.close()
        if (card.hostPopup)
            card._restoreHostFocus(wasKb, returnTrigger)
    }

    // A click on an action row (menu or submenu).
    function triggerRow(rowData, rowItem, inSubmenu) {
        if (!rowData || rowData.enabled === false)
            return
        if (rowData.chips && rowData.keepOpen) {
            cycleChoice(rowData, 1)
            return
        }
        var hasSub = Boolean(rowData.submenu && rowData.submenu.length > 0)
        if (!inSubmenu && hasSub) {
            card.openSubmenuForRow(rowData, rowItem)
            return
        }
        var rowId = rowData.id ? String(rowData.id) : ""
        var actionId = rowData.actionId ? String(rowData.actionId) : rowId
        if (Boolean(rowData.confirmClose)) {
            card.pendingCheckGroup = rowData.checkGroup ? String(rowData.checkGroup) : ""
            card.pendingCheckId = rowId
            card.pendingChipId = rowData.chipId ? String(rowData.chipId) : ""
            if (actionId.length > 0)
                card.menuItemTriggered(actionId)
            card.finishConfirmedSelection()
            return
        }
        if (!inSubmenu && submenuPopup.visible) {
            submenuPopup.closedBySelection = true
            submenuPopup.close()
        }
        if (!Boolean(rowData.keepOpen))
            card.closeAfterSelection()
        if (actionId.length > 0)
            card.menuItemTriggered(actionId)
    }

    function cycleChoice(data, direction) {
        const options = data.chips.filter(chip => chip.enabled !== false)
        if (options.length > 1) {
            const selected = options.findIndex(chip => chip.checked)
            triggerChip(data, options[(selected + direction + options.length) % options.length])
        }
    }

    // A click on a chip (or Enter in the inline duration field).
    function triggerChip(chipsRowData, chip) {
        if (!chipsRowData || !chip || chip.enabled === false)
            return
        if (chipsRowData.keepOpen) {
            card.menuItemTriggered(chip.id)
            return
        }
        var chipId = String(chip.id || "")
        card.pendingCheckGroup = chipsRowData.checkGroup ? String(chipsRowData.checkGroup) : ""
        card.pendingCheckId = chipsRowData.rowId ? String(chipsRowData.rowId) : ""
        card.pendingChipId = chipId
        if (chipId.length > 0)
            card.menuItemTriggered(chipId)
        card.finishConfirmedSelection()
    }

    Timer {
        id: confirmCloseTimer
        interval: Math.max(1, Motion.tileConfirm)
        repeat: false
        onTriggered: card.closeAfterSelection()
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
            NumberAnimation {
                property: "opacity"
                from: 0.0
                to: 1.0
                duration: Motion.menuIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                property: "scale"
                from: Motion.menuFromScale
                to: 1.0
                duration: Motion.menuIn
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.menuInCurve
            }
        }
    }

    property Transition _cardReducedEnterTransition: MenuReducedEnterTransition {}
    property Transition _cardExitTransition: MenuExitFullTransition { owner: card }
    property Transition _cardReducedExitTransition: MenuExitReducedTransition { owner: card }

    function syncCardTransitions() {
        _syncMenuTransitions(card, _cardEnterTransition, _cardReducedEnterTransition,
            _cardExitTransition, _cardReducedExitTransition)
    }

    Component.onCompleted: syncCardTransitions()

    Connections {
        target: Motion
        function onModeChanged() {
            if (!card.visible) {
                card.syncCardTransitions()
            } else if (!card._openIntent) {
                card.visible = false
                card.syncCardTransitions()
            }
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
            if (card.dismissOnEscape())
                event.accepted = true
        }

        Keys.onDownPressed: function(event) {
            card._stepKeyboardRow(1, submenuPopup._openIntent)
            event.accepted = true
        }

        Keys.onUpPressed: function(event) {
            card._stepKeyboardRow(-1, submenuPopup._openIntent)
            event.accepted = true
        }

        Keys.onRightPressed: function(event) {
            const row = card._effectiveSubmenuHighlightRow
            if (card._keyboardActive && row && row.isChips && row.modelData.keepOpen) {
                card.cycleChoice(row.modelData, 1)
                event.accepted = true
                return
            }
            if (submenuPopup._openIntent) {
                if (!card._keyboardActive || card._submenuKeyboardRowIndex < 0) {
                    var subIdx = card._indexForRowItem(card._submenuHoveredRowItem, true)
                    if (subIdx < 0)
                        subIdx = card._firstEnabledActionIndexInModel(submenuPopup.submenuItems)
                    var parentIdx = card._indexForRowItem(card._submenuOpenRowItem, false)
                    card._captureKeyboardPointerOrigin()
                    card._keyboardActive = true
                    card._hoveredRowItem = null
                    card._submenuHoveredRowItem = null
                    if (parentIdx >= 0)
                        card._keyboardRowIndex = parentIdx
                    if (subIdx >= 0)
                        card._submenuKeyboardRowIndex = subIdx
                }
                event.accepted = true
                return
            }
            if (card._openSubmenuFromKeyboard(card._effectiveHighlightRow))
                event.accepted = true
        }

        Keys.onLeftPressed: function(event) {
            const row = card._effectiveSubmenuHighlightRow
            if (card._keyboardActive && row && row.isChips && row.modelData.keepOpen) {
                card.cycleChoice(row.modelData, -1)
                event.accepted = true
                return
            }
            if (submenuPopup._openIntent) {
                var parentIdx = card._indexForRowItem(card._submenuOpenRowItem, false)
                submenuPopup.closedBySelection = true
                submenuPopup.close()
                if (card._keyboardActive && parentIdx >= 0)
                    card._keyboardRowIndex = parentIdx
                event.accepted = true
                return
            }
            if (card.hostPopup && card._openIntent) {
                card.dismissByKeyboard()
                event.accepted = true
            }
        }

        Keys.onReturnPressed: function(event) {
            if (card._activateKeyboardRow())
                event.accepted = true
        }

        Keys.onEnterPressed: function(event) {
            if (card._activateKeyboardRow())
                event.accepted = true
        }

        HoverHandler {
            id: cardHover
            onHoveredChanged: {
                if (!hovered)
                    card.clearHoveredRow(null, false)
            }
        }

        // RAV-76: shared critically-damped GlassHighlight pill (never jumps to y=0 on gaps/exit).
        GlassHighlight {
            id: menuHighlight
            objectName: "popoverMenuHighlight"
            targetItem: card._effectiveHighlightRow
            size: "card"
            targetWidth: menuColumn.width
            highlighted: card._effectiveHighlightRow !== null
            current: false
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

                delegate: PopoverMenuRow {
                    menuCard: card
                    inSubmenu: false
                    width: menuColumn.width
                }
            }
        }
    }

    // Flyout submenu popup inheriting parent PopoverCard's shared frosted glass & clamping
    GlassPopup {
        id: submenuPopup
        objectName: card.objectName.length > 0 ? (card.objectName + "_submenu") : "popoverSubmenu"

        property var submenuItems: []
        property bool closedBySelection: false
        property real slideFromX: -Motion.menuSubmenuSlidePx
        property real slideOffsetX: 0.0

        glassSize: "card"
        useGlassTransitions: false
        includeToolTipHost: false
        backdropSourceItem: card.effectiveBackdropSource
        glassTranslateX: slideOffsetX
        modal: false
        wantsFocus: false
        padding: Theme.glassPad
        margins: 6
        clip: false
        z: zSubmenu
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

        onPopupAboutToShow: {
            card._submenuHoveredRowItem = null
            card._submenuKeyboardRowIndex = -1
            submenuHighlight.resetGlide()
            slideOffsetX = Motion.reducedMotion ? 0.0 : slideFromX
        }

        onAboutToHide: {
            _openIntent = false
        }

        onClosed: {
            _openIntent = false
            var bySelection = closedBySelection
            closedBySelection = false
            if (card.activeSubmenuId === "sharing")
                submenuItems = []
            card.activeSubmenuId = ""
            card._submenuOpenRowItem = null
            card._submenuHoveredRowItem = null
            card._submenuKeyboardRowIndex = -1
            submenuHighlight.resetGlide()
            slideOffsetX = 0.0
            syncSubmenuTransitions()
            submenuPopup.opacity = 1.0
            submenuPopup.scale = 1.0
            // CloseOnPressOutsideParent fires only when pressing outside both submenu and parent card.
            if (!bySelection && card.visible)
                card.close()
        }

        property Transition _subEnterFull: Transition {
            ParallelAnimation {
                NumberAnimation {
                    property: "opacity"
                    from: 0.0
                    to: 1.0
                    duration: Motion.menuIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
                NumberAnimation {
                    property: "scale"
                    from: Motion.menuFromScale
                    to: 1.0
                    duration: Motion.menuIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.menuInCurve
                }
                NumberAnimation {
                    target: submenuPopup
                    property: "slideOffsetX"
                    from: submenuPopup.slideFromX
                    to: 0.0
                    duration: Motion.menuIn
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.menuInCurve
                }
            }
        }

        property Transition _subEnterReduced: MenuReducedEnterTransition {}
        property Transition _subExitFull: MenuExitFullTransition { owner: submenuPopup }
        property Transition _subExitReduced: MenuExitReducedTransition { owner: submenuPopup }

        function syncSubmenuTransitions() {
            card._syncMenuTransitions(submenuPopup, _subEnterFull, _subEnterReduced,
                _subExitFull, _subExitReduced)
        }

        Component.onCompleted: syncSubmenuTransitions()

        Connections {
            target: Motion
            function onModeChanged() {
                if (!submenuPopup.visible)
                    submenuPopup.syncSubmenuTransitions()
                else if (!Motion.fadesAllowed)
                    submenuPopup.visible = false
            }
        }

        contentItem: Flickable {
            contentWidth: width
            clip: contentHeight > height
            contentHeight: submenuColumn.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            implicitWidth: submenuColumn.implicitWidth
            implicitHeight: submenuColumn.implicitHeight
            transform: Translate { x: submenuPopup.slideOffsetX }

            HoverHandler {
                id: submenuHover
                onHoveredChanged: {
                    if (hovered) {
                        submenuCloseTimer.stop()
                    } else {
                        card.clearHoveredRow(null, true)
                        card.scheduleCloseSubmenu()
                    }
                }
            }

            GlassHighlight {
                id: submenuHighlight
                objectName: "popoverSubmenuHighlight"
                targetItem: card._effectiveSubmenuHighlightRow
                size: "card"
                targetWidth: submenuColumn.width
                highlighted: card._effectiveSubmenuHighlightRow !== null
                current: false
            }

            Column {
                id: submenuColumn
                width: Math.max(148, parent.width)
                spacing: 2

                Repeater {
                    id: submenuRepeater
                    model: submenuPopup.submenuItems

                    delegate: PopoverMenuRow {
                        menuCard: card
                        inSubmenu: true
                        width: submenuColumn.width
                    }
                }
            }
        }
    }
}
