import QtQuick
import Ravel.Shell

// One row of a PopoverCard menu or submenu (RAV-48 step 4, docs/design/rav-48-sleep-levels.md §2.1).
// Row kinds, by model field:
//   { separator: true }                       9 px hairline
//   { header: "Sleep level" }                 22 px, 11/600 textTertiary
//   { caption: "2 tabs have their own level" } 22 px, 11/400 textTertiary, not interactive
//   { swatches: [...], activeColor }          30 px colour swatches (folder colours)
//   { chips: [{id, label, checked, inherited, custom}], customAction, rowId, checkGroup }
//                                             30 px chips; the `custom` chip swaps in a duration field
//   an action row: { id, label, icon?, dotColor?, indent?, alignIcon?, shortcut?, detail?,
//                    checked?, inherited?, checkGroup?, confirmClose?, keepOpen?, enabled?,
//                    destructive?, submenu? }
Item {
    id: row

    required property var modelData
    // The PopoverCard this row belongs to (named menuCard: a property called `card` would shadow
    // the PopoverCard's own id where the delegate is declared).
    property var menuCard: null
    property bool inSubmenu: false
    // The row Item the submenu opens next to (the action rectangle).
    readonly property Item anchorRow: actionRow

    readonly property bool isSeparator: Boolean(modelData && modelData.separator)
    readonly property bool isHeader: Boolean(modelData && modelData.header)
    readonly property bool isCaption: Boolean(modelData && modelData.caption)
    readonly property bool isSwatches: Boolean(modelData && modelData.swatches)
    readonly property bool isChips: Boolean(modelData && modelData.chips)
    readonly property bool isAction: !isSeparator && !isHeader && !isCaption && !isSwatches && !isChips
    readonly property bool isDestructive: Boolean(modelData && modelData.destructive)
    readonly property string rowId: modelData && modelData.id ? String(modelData.id) : ""
    readonly property string checkGroup: modelData && modelData.checkGroup ? String(modelData.checkGroup) : ""
    // A level picked in this menu shows its check at once, before the model is rebuilt (§2.0).
    readonly property bool pendingInGroup: menuCard !== null && checkGroup.length > 0 && menuCard.pendingCheckGroup === checkGroup
    readonly property bool isChecked: pendingInGroup ? (menuCard.pendingCheckId === rowId) : Boolean(modelData && modelData.checked)
    readonly property bool isInherited: !isChecked && Boolean(modelData && modelData.inherited)
    readonly property bool hasSubmenu: Boolean(modelData && modelData.submenu && modelData.submenu.length > 0)
    readonly property bool isSubmenuOpen: !inSubmenu && hasSubmenu && menuCard !== null && menuCard.hasOpenSubmenu
        && menuCard.activeSubmenuId === rowId
    readonly property bool isEnabled: !modelData || modelData.enabled === undefined ? true : Boolean(modelData.enabled)
    readonly property string labelText: actionLabel.text
    readonly property string detailText: hintLabel.text
    readonly property color checkColor: checkMark.color
    readonly property bool hasCheckSlot: isChecked || Boolean(modelData && (modelData.inherited || modelData.checkGroup))
    property bool editing: false

    width: parent ? parent.width : 0
    height: isCaption && modelData.wrap ? Math.ceil(caption.implicitHeight) + Theme.glassPad * 2
        : menuCard ? menuCard.rowHeightFor(modelData) : Theme.glassRowH

    // ---- Separator ----
    Rectangle {
        visible: row.isSeparator
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 10
        anchors.rightMargin: 10
        height: 1
        color: Theme.glassDivider
    }

    // ---- Header / caption ----
    Text {
        id: caption
        visible: row.isHeader || row.isCaption
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 10
        anchors.right: parent.right
        anchors.rightMargin: 10
        wrapMode: row.modelData && row.modelData.wrap ? Text.Wrap : Text.NoWrap
        maximumLineCount: row.modelData && row.modelData.wrap ? 4 : 1
        text: row.modelData && row.modelData.liveTime ? row.modelData.liveTime.menuTime
            : row.isHeader ? String(row.modelData.header) : (row.isCaption ? String(row.modelData.caption) : "")
        textFormat: Text.PlainText
        color: Theme.textTertiary
        elide: Text.ElideRight
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: row.isHeader ? Theme.fontWeightSemiBold : Theme.fontWeightRegular
        font.hintingPreference: Font.PreferNoHinting
    }

    // ---- Colour swatches (folder colours) ----
    Row {
        visible: row.isSwatches
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 10
        spacing: 7

        HoverHandler {
            onHoveredChanged: {
                if (hovered && row.menuCard)
                    row.menuCard.clearHoveredRow(null, row.inSubmenu)
            }
        }

        Repeater {
            model: row.isSwatches ? row.modelData.swatches : []

            delegate: Rectangle {
                id: swatchBtn
                required property var modelData
                readonly property bool isDefaultSwatch: !modelData.color || String(modelData.color).length === 0
                readonly property bool isSelected: {
                    var active = row.modelData.activeColor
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
                        if (!row.menuCard)
                            return
                        row.menuCard.closedByAction = true
                        row.menuCard.swatchSelected(swatchBtn.isDefaultSwatch ? Qt.rgba(0, 0, 0, 0) : Qt.color(swatchBtn.modelData.color))
                        row.menuCard.close()
                    }
                }
            }
        }
    }

    // ---- Chips (Unload after: 15m 30m 1h 2h 4h …) and the inline duration field ----
    Item {
        id: chipsArea
        visible: row.isChips
        anchors.fill: parent

        HoverHandler {
            onHoveredChanged: {
                if (hovered && row.menuCard)
                    row.menuCard.clearHoveredRow(null, row.inSubmenu)
            }
        }

        Row {
            id: chipsRow
            objectName: "menuChips_" + row.rowId
            x: row.isChips && row.modelData.keepOpen ? Theme.settingsRowPadY : 32
            anchors.verticalCenter: parent.verticalCenter
            spacing: Theme.menuChipGap
            opacity: row.editing ? 0.0 : 1.0
            visible: opacity > 0.01
            Behavior on opacity {
                enabled: !Motion.reducedMotion
                OpacityAnimator { duration: Motion.fast }
            }

            Repeater {
                model: row.isChips ? row.modelData.chips : []

                delegate: Rectangle {
                    id: chip
                    required property var modelData
                    readonly property string chipId: String(modelData.id || "")
                    readonly property bool selected: row.pendingInGroup
                        ? (row.menuCard.pendingChipId === chipId)
                        : Boolean(modelData.checked)
                    readonly property bool inherited: !selected && !row.pendingInGroup && Boolean(modelData.inherited)
                    objectName: "menuChip_" + chipId
                    enabled: row.isEnabled && modelData.enabled !== false
                    opacity: enabled ? 1 : 0.45
                    Accessible.role: row.modelData.keepOpen ? Accessible.RadioButton : Accessible.Button
                    Accessible.name: chipText.text
                    Accessible.checked: selected
                    Accessible.onPressAction: {
                        if (enabled && row.menuCard) {
                            if (modelData.custom) row.startEditing()
                            else row.menuCard.triggerChip(row.modelData, modelData)
                        }
                    }
                    width: chipText.implicitWidth + 2 * Theme.menuChipPadX
                    height: Theme.menuChipH
                    radius: Theme.menuChipRadius
                    color: selected ? Theme.menuChipSelFill
                        : (inherited ? "transparent" : (chipMouse.containsMouse ? Theme.menuChipFillHover : Theme.menuChipFill))
                    border.width: (selected || inherited) ? 1 : 0
                    border.color: selected ? Theme.menuChipSelStroke : Theme.inkA(0.22)

                    Behavior on color {
                        enabled: !Motion.reducedMotion
                        ColorAnimation { duration: Motion.chipSelect; easing.type: Easing.BezierSpline; easing.bezierCurve: Motion.easeOutCurve }
                    }

                    Text {
                        id: chipText
                        anchors.centerIn: parent
                        text: String(chip.modelData.label || "")
                        textFormat: Text.PlainText
                        color: chip.selected ? Theme.workspaceAccent : Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: chipMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: row.isEnabled
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (Boolean(chip.modelData.custom)) {
                                row.startEditing()
                                return
                            }
                            if (row.menuCard)
                                row.menuCard.triggerChip(row.modelData, chip.modelData)
                        }
                    }
                }
            }
        }

        Rectangle {
            id: durationField
            objectName: "menuDurationField_" + row.rowId
            x: 32
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(80, parent.width - x - 10 - (invalidHint.visible ? invalidHint.implicitWidth + 8 : 0))
            height: Theme.menuChipH
            radius: Theme.menuChipRadius
            color: Theme.menuChipFill
            border.width: 1
            border.color: row.durationInvalid ? Theme.danger : Theme.withA(Theme.accent, durationInput.activeFocus ? 0.55 : 0.30)
            opacity: row.editing ? 1.0 : 0.0
            visible: opacity > 0.01
            Behavior on opacity {
                enabled: !Motion.reducedMotion
                OpacityAnimator { duration: Motion.fast }
            }

            TextInput {
                id: durationInput
                objectName: "menuDurationInput"
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                verticalAlignment: TextInput.AlignVCenter
                color: Theme.textPrimary
                selectionColor: Theme.withA(Theme.accent, 0.35)
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody - 1
                font.hintingPreference: Font.PreferNoHinting
                clip: true
                onTextChanged: row.durationInvalid = false
                Keys.onReturnPressed: function(event) { event.accepted = true; row.submitDuration() }
                Keys.onEnterPressed: function(event) { event.accepted = true; row.submitDuration() }
                Keys.onEscapePressed: function(event) { event.accepted = true; row.stopEditing() }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: durationInput.text.length === 0
                    text: qsTr("e.g. 45m, 3h, 1d")
                    color: Theme.textTertiary
                    font: durationInput.font
                }
            }
        }

        Text {
            id: invalidHint
            visible: row.editing && row.durationInvalid
            anchors.verticalCenter: parent.verticalCenter
            anchors.right: parent.right
            anchors.rightMargin: 10
            text: qsTr("1 min – 7 days")
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.hintingPreference: Font.PreferNoHinting
        }
    }

    property bool durationInvalid: false

    function startEditing() {
        row.editing = true
        row.durationInvalid = false
        durationInput.text = ""
        durationInput.forceActiveFocus()
    }

    function stopEditing() {
        row.editing = false
        row.durationInvalid = false
    }

    // "45m" | "3h" | "1d", 1 minute to 7 days (the config.toml / rules.toml grammar).
    function normalizeDuration(raw) {
        var m = String(raw || "").trim().toLowerCase().match(/^(\d{1,6})\s*(m|min|mins|minutes?|h|hours?|d|days?)$/)
        if (!m)
            return ""
        var n = Number(m[1])
        var unit = m[2].charAt(0)
        var minutes = unit === "m" ? n : (unit === "h" ? n * 60 : n * 1440)
        if (n <= 0 || minutes < 1 || minutes > 7 * 1440)
            return ""
        return String(n) + unit
    }

    function submitDuration() {
        var v = row.normalizeDuration(durationInput.text)
        if (v.length === 0) {
            row.durationInvalid = true
            return false
        }
        row.editing = false
        if (row.menuCard)
            row.menuCard.triggerChip(row.modelData, { id: String(row.modelData.customAction || "") + v, custom: false })
        return true
    }

    // ---- Action row ----
    Rectangle {
        id: actionRow
        objectName: row.rowId.length > 0 ? ((row.inSubmenu ? "submenuRow_" : "menuRow_") + row.rowId) : ""
        visible: row.isAction
        anchors.fill: parent
        radius: Theme.glassRowRadius
        // RAV-76 / item 16: PopoverCard draws one gliding highlight Rectangle under the rows.
        readonly property bool primary: Boolean(row.modelData && row.modelData.primary)
        color: !primary ? "transparent" : row.isEnabled ? Theme.sharingViolet : Theme.menuChipFill

        // Optional colour dot ("Move to folder")
        Rectangle {
            id: groupDot
            visible: row.isAction && Boolean(row.modelData.dotColor)
            x: row.modelData.indent ? 18 : 10
            anchors.verticalCenter: parent.verticalCenter
            width: 8
            height: 8
            radius: 4
            color: {
                var c = row.modelData.dotColor
                return (c && c.a !== undefined && c.a > 0.01 && !Qt.colorEqual(c, "#000000")) ? c : Theme.iconPrimary
            }
        }

        // Optional Lucide icon
        Loader {
            id: actionIconLoader
            active: row.isAction && !groupDot.visible && Boolean(row.modelData.icon)
            visible: active
            x: row.modelData.indent ? 18 : 10
            width: active ? 16 : 0
            height: active ? 16 : 0
            anchors.verticalCenter: parent.verticalCenter
            sourceComponent: WonderIcon {
                name: row.modelData.icon ? String(row.modelData.icon) : ""
                opticalSize: 16
                color: !row.isEnabled
                    ? Theme.textDisabled
                    : (row.isDestructive ? Theme.danger : Theme.iconSecondary)
            }
        }

        Text {
            id: actionLabel
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: subtitle.visible ? -subtitle.implicitHeight / 2 : 0
            x: {
                if (groupDot.visible)
                    return groupDot.x + groupDot.width + 7
                if (actionIconLoader.active)
                    return actionIconLoader.x + actionIconLoader.width + 6
                if (row.isAction && row.modelData.alignIcon)
                    return 32
                return row.isAction && row.modelData.indent ? 18 : 10
            }
            width: Math.max(0, parent.width - x - rightBlock.width - 10)
            horizontalAlignment: actionRow.primary ? Text.AlignHCenter : Text.AlignLeft
            text: row.isAction && row.modelData.label ? String(row.modelData.label) : ""
            textFormat: Text.PlainText
            color: !row.isEnabled
                ? Theme.textDisabled
                : actionRow.primary ? Theme.accentText : (row.isDestructive ? Theme.danger : Theme.textPrimary)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody - 1
            font.weight: actionRow.primary || ((row.inSubmenu && row.isChecked && !row.checkGroup) || (row.isChecked && Boolean(row.modelData.boldChecked)))
                ? Theme.fontWeightSemiBold
                : Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            elide: Text.ElideRight
        }

        Text {
            id: subtitle
            visible: text.length > 0
            anchors.top: actionLabel.bottom
            x: actionLabel.x
            width: actionLabel.width
            text: row.isAction && row.modelData.subtitle ? String(row.modelData.subtitle) : ""
            textFormat: Text.PlainText
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.hintingPreference: Font.PreferNoHinting
            color: row.isEnabled ? Theme.textSecondary : Theme.textDisabled
            elide: Text.ElideRight
        }

        // Right side, right to left: chevron | check slot (check or inherited ring), then the
        // hint / detail text.
        Row {
            id: rightBlock
            anchors.verticalCenter: parent.verticalCenter
            anchors.right: parent.right
            anchors.rightMargin: 8
            layoutDirection: Qt.RightToLeft
            spacing: 6

            WonderIcon {
                id: submenuChevron
                visible: row.hasSubmenu
                anchors.verticalCenter: parent.verticalCenter
                name: "chevron-right"
                opticalSize: 16
                color: row.isSubmenuOpen ? Theme.textPrimary : Theme.textSecondary
            }

            Item {
                id: checkSlot
                visible: !row.hasSubmenu && row.hasCheckSlot
                anchors.verticalCenter: parent.verticalCenter
                width: 16
                height: 16

                WonderIcon {
                    id: checkMark
                    objectName: row.inSubmenu ? "submenuCheckMark" : "menuCheckMark"
                    visible: row.isChecked
                    anchors.centerIn: parent
                    name: "check"
                    opticalSize: 16
                    color: !row.hasCheckSlot ? "transparent"
                        : (row.isAction && row.modelData.checkColor) ? row.modelData.checkColor : Theme.workspaceAccent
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

                // Inherited marker: what applies here, set somewhere else (§2.1).
                Rectangle {
                    objectName: "menuInheritedMarker"
                    visible: row.isInherited
                    anchors.centerIn: parent
                    width: 6
                    height: 6
                    radius: 3
                    color: "transparent"
                    border.width: 1.5
                    border.color: Theme.textTertiary
                }
            }

            Text {
                id: hintLabel
                visible: text.length > 0
                anchors.verticalCenter: parent.verticalCenter
                rightPadding: row.hasSubmenu ? 0 : 2
                text: {
                    if (!row.isAction)
                        return ""
                    if (row.hasSubmenu && row.modelData.liveDetail)
                        return row.modelData.liveDetail.menuDetail
                    if (row.hasSubmenu)
                        return row.modelData.detail ? String(row.modelData.detail) : ""
                    return row.modelData.shortcut ? String(row.modelData.shortcut) : ""
                }
                textFormat: Text.PlainText
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        MouseArea {
            id: actionMouse
            anchors.fill: parent
            hoverEnabled: true
            enabled: row.isAction && row.isEnabled
            cursorShape: row.isEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor

            onEntered: {
                if (!row.menuCard)
                    return
                if (!row.menuCard.pointerEnteredRow(row, row.inSubmenu))
                    return
                if (row.inSubmenu) {
                    row.menuCard.cancelSubmenuClose()
                    return
                }
                if (row.hasSubmenu)
                    row.menuCard.scheduleOpenSubmenu(row.modelData, actionRow)
                else
                    row.menuCard.scheduleCloseSubmenu()
            }

            onPositionChanged: function(mouse) {
                if (!row.menuCard)
                    return
                if (!row.menuCard.pointerMovedOnRow(row, row.inSubmenu, mouse.x, mouse.y))
                    return
                if (row.inSubmenu) {
                    row.menuCard.cancelSubmenuClose()
                    return
                }
                if (row.hasSubmenu)
                    row.menuCard.scheduleOpenSubmenu(row.modelData, actionRow)
                else
                    row.menuCard.scheduleCloseSubmenu()
            }

            onExited: {
                if (!row.menuCard)
                    return
                // Qt can enter the next row before delivering this exit.
                // Do not cancel its pending flyout when crossing rows directly.
                if (!row.inSubmenu && row.hasSubmenu && (!row.menuCard._hoveredRowItem || row.menuCard._hoveredRowItem === row))
                    row.menuCard.scheduleCloseSubmenu()
            }

            onClicked: {
                if (row.menuCard)
                    row.menuCard.triggerRow(row.modelData, actionRow, row.inSubmenu)
            }
        }
    }
}
