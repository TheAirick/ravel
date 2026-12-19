import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Single setting row inside SettingsCard (§2.3, §2.4).
// Adapts between horizontal (wide/medium) and stacked (narrow < 600) with zero overflow down to 280 px.
Item {
    id: rowRoot

    property string title: ""
    property string subtitle: ""
    property string caption: ""
    property bool captionDanger: false
    property string captionActionLabel: ""
    property bool stacked: false
    // Link and page rows have no control, so they never stack.
    readonly property bool effectiveStacked: stacked && kind.length === 0
    property bool showDivider: true
    property bool clickableRow: false
    property bool rowEnabled: true
    property real maxControlWidth: 320
    // RAV-51 §4.3 row types: "" (control row), "link" (leaves Settings, ↗), "page" (stays in Settings, ›).
    property string kind: ""
    // Mono detail line under the label (paths, TOML keys).
    property string detail: ""
    // RAV-62: a child row of the row above it (indented), and a NEW tag after the title.
    property bool indent: false
    property bool isNew: false
    property string infoTip: ""
    property bool rowExpanded: true
    property bool _motionReady: false
    readonly property real indentX: indent ? Theme.settingsRowIndent : 0
    readonly property string rowId: objectName.indexOf("settingsRow_") === 0 ? objectName.slice(12) : ""
    readonly property string trailingGlyph: kind === "link" ? "arrow-up-right" : (kind === "page" ? "chevron-right" : "")
    default property alias controlData: controlSlot.data

    signal rowClicked()
    signal captionActionClicked()

    // RAV-51 §5.4: "you landed here" highlight after a search jump or #setting deep link.
    property real hitOpacity: 0.0
    readonly property bool highlighted: hitOpacity > 0.01
    property bool _hitHolding: false

    function flashHighlight() {
        hitInAnim.stop()
        hitOutAnim.stop()
        hitHoldTimer.stop()
        if (Motion.scale <= 0) {
            // Reduced motion: static for 1.5 s, then gone.
            rowRoot.hitOpacity = 1.0
            rowRoot._hitHolding = true
            hitHoldTimer.interval = 1500
            hitHoldTimer.start()
            return
        }
        hitHoldTimer.interval = Motion.settingsHitHold
        hitInAnim.start()
    }

    function fadeHighlight() {
        rowRoot._hitHolding = false
        if (Motion.scale <= 0)
            rowRoot.hitOpacity = 0.0
        else
            hitOutAnim.start()
    }

    // Focus the row's control (Space then flips a toggle right away); link/page/clickable rows take focus themselves.
    function focusControl() {
        var target = rowRoot.firstFocusable(controlSlot)
        if (target) {
            target.forceActiveFocus()
            return true
        }
        if (rowRoot.activeFocusOnTab) {
            rowRoot.forceActiveFocus()
            return true
        }
        if (rowRoot.visible && rowRoot.rowEnabled) {
            rowRoot.forceActiveFocus()
            return true
        }
        return false
    }

    function isFocusableControl(k) {
        return Boolean(k && k.visible && k.enabled
            && (k.activeFocusOnTab || (k.cursorVisible !== undefined && k.readOnly === false)))
    }

    function firstFocusable(item) {
        if (!item)
            return null
        var kids = item.children
        for (var i = 0; i < kids.length; ++i) {
            var k = kids[i]
            if (!k || !k.visible)
                continue
            if (rowRoot.isFocusableControl(k))
                return k
            var deeper = rowRoot.firstFocusable(k)
            if (deeper)
                return deeper
        }
        return null
    }

    NumberAnimation {
        id: hitInAnim
        target: rowRoot
        property: "hitOpacity"
        to: 1.0
        duration: Motion.settingsHitIn
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
        onFinished: {
            rowRoot._hitHolding = true
            hitHoldTimer.start()
        }
    }

    Timer {
        id: hitHoldTimer
        repeat: false
        onTriggered: {
            // Hovering the row keeps the highlight until the pointer leaves.
            if (!hitHover.hovered)
                rowRoot.fadeHighlight()
        }
    }

    NumberAnimation {
        id: hitOutAnim
        target: rowRoot
        property: "hitOpacity"
        to: 0.0
        duration: Motion.settingsHitOut
        easing.type: Easing.OutCubic
    }

    HoverHandler {
        id: hitHover
        onHoveredChanged: {
            if (!hovered && rowRoot._hitHolding && !hitHoldTimer.running)
                rowRoot.fadeHighlight()
            else if (hovered && hitOutAnim.running) {
                hitOutAnim.stop()
                rowRoot.hitOpacity = 1.0
                rowRoot._hitHolding = true
            }
        }
    }

    readonly property real availableControlWidth: effectiveStacked
        ? Math.max(40, width - 2 * Theme.settingsRowPadX - indentX)
        : Math.min(maxControlWidth, Math.max(80, width - 2 * Theme.settingsRowPadX - indentX - 140))

    readonly property real contentImplicitWidth: {
        var w = 0
        for (var i = 0; i < controlSlot.children.length; ++i) {
            var c = controlSlot.children[i]
            if (c && c.visible)
                w = Math.max(w, c.implicitWidth > 0 ? c.implicitWidth : c.width)
        }
        return w
    }
    readonly property real contentImplicitHeight: {
        var h = 0
        for (var i = 0; i < controlSlot.children.length; ++i) {
            var c = controlSlot.children[i]
            if (c && c.visible)
                h = Math.max(h, c.implicitHeight > 0 ? c.implicitHeight : c.height)
        }
        return h
    }

    width: parent ? parent.width : 0
    readonly property real naturalRowHeight: Math.max(
        (subtitle.length > 0 || caption.length > 0 || detail.length > 0) ? Theme.settingsRowMinHSub : Theme.settingsRowMinHPlain,
        (effectiveStacked ? stackedLayout.implicitHeight : wideLayout.implicitHeight) + 2 * Theme.settingsRowPadY)
    implicitHeight: rowExpanded ? naturalRowHeight : 0
    height: implicitHeight
    visible: rowExpanded || height > 0.5
    opacity: rowExpanded ? (rowEnabled ? 1.0 : 0.45) : 0.0
    clip: !rowExpanded || height < naturalRowHeight - 0.5

    Component.onCompleted: _motionReady = true

    Behavior on height {
        enabled: !Motion.reducedMotion && rowRoot.indent && rowRoot._motionReady
        NumberAnimation {
            duration: rowRoot.rowExpanded ? Motion.rowGrow : Motion.rowFold
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    // Cards don't clip (§4.1), so the first and last rows round their own hover/press fill.
    readonly property bool firstInCard: !showDivider
    readonly property bool lastInCard: {
        var p = rowRoot.parent
        if (!p || !p.children)
            return false
        var kids = p.children
        for (var i = kids.length - 1; i >= 0; --i) {
            var k = kids[i]
            if (k && k.visible && k.height > 0)
                return k === rowRoot
        }
        return false
    }
    readonly property real innerRadius: Math.max(0, Theme.settingsCardRadius - 1)
    readonly property bool wholeRowTarget: (clickableRow || kind.length > 0) && rowEnabled

    // Full-width divider, inset 1 px so it doesn't paint over the card rim.
    Rectangle {
        objectName: "settingsRowDivider"
        visible: rowRoot.showDivider && !rowRoot.highlighted
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 1
        anchors.rightMargin: 1
        height: 1
        color: Theme.settingsRowDivider
    }

    // Hover and press fill, only on rows where the whole row is a target.
    Rectangle {
        objectName: "settingsRowHoverFill"
        anchors.fill: parent
        anchors.topMargin: rowRoot.showDivider ? 1 : 0
        anchors.leftMargin: 1
        anchors.rightMargin: 1
        topLeftRadius: rowRoot.firstInCard ? rowRoot.innerRadius : 0
        topRightRadius: rowRoot.firstInCard ? rowRoot.innerRadius : 0
        bottomLeftRadius: rowRoot.lastInCard ? rowRoot.innerRadius : 0
        bottomRightRadius: rowRoot.lastInCard ? rowRoot.innerRadius : 0
        color: !rowRoot.wholeRowTarget ? "transparent"
            : (rowMouse.pressed ? Theme.settingsRowPress
                : (rowMouse.containsMouse ? Theme.settingsRowHover : Theme.withA(Theme.settingsRowHover, 0)))
        Behavior on color {
            ColorAnimation {
                duration: rowMouse.pressed ? Motion.pressDown : (rowMouse.containsMouse ? Motion.hoverIn : Motion.hoverOut)
                easing.type: Easing.OutCubic
            }
        }
    }

    // Jump highlight (settingsHitFill + 1 px settingsHitRim, radius 10, over the dividers).
    Rectangle {
        objectName: "settingsRowHitHighlight"
        anchors.fill: parent
        radius: 10
        visible: rowRoot.hitOpacity > 0.001
        opacity: rowRoot.hitOpacity
        color: Theme.settingsHitFill
        border.width: 1
        border.color: Theme.settingsHitRim
    }

    MouseArea {
        id: rowMouse
        anchors.fill: parent
        enabled: rowRoot.clickableRow && rowRoot.rowEnabled
        hoverEnabled: rowRoot.clickableRow
        cursorShape: rowRoot.clickableRow && rowRoot.rowEnabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: rowRoot.rowClicked()
    }

    readonly property bool rowHandlesActivation: rowRoot.kind.length > 0
        || (rowRoot.clickableRow && rowRoot.rowEnabled && !rowRoot.firstFocusable(controlSlot))
    activeFocusOnTab: rowRoot.kind.length > 0 && rowRoot.rowEnabled
    Keys.onReturnPressed: if (rowRoot.rowHandlesActivation) rowRoot.rowClicked()
    Keys.onSpacePressed: if (rowRoot.rowHandlesActivation) rowRoot.rowClicked()

    Rectangle {
        anchors.fill: parent
        anchors.margins: 1
        visible: rowRoot.activeFocus && rowRoot.rowHandlesActivation
        color: "transparent"
        radius: (rowRoot.firstInCard || rowRoot.lastInCard) ? Math.max(0, Theme.settingsCardRadius - 2) : 0
        border.width: 2
        border.color: Theme.focusRing
    }

    // Wide/Medium horizontal layout
    RowLayout {
        id: wideLayout
        visible: !rowRoot.effectiveStacked
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: Theme.settingsRowPadX + rowRoot.indentX
        anchors.rightMargin: Theme.settingsRowPadX
        spacing: Theme.settingsRowGap

        Column {
            id: wideTextCol
            Layout.fillWidth: true
            Layout.minimumWidth: 100
            Layout.alignment: Qt.AlignVCenter
            spacing: 2

            TitleLine {
                row: rowRoot
                labelName: "settingsRowLabel"
                width: parent.width
            }

            Text {
                visible: rowRoot.subtitle.length > 0
                width: parent.width
                text: rowRoot.subtitle
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }

            Text {
                visible: rowRoot.detail.length > 0
                width: parent.width
                text: rowRoot.detail
                textFormat: Text.PlainText
                color: Theme.textTertiary
                font.family: "monospace"
                font.pixelSize: Theme.fontSmall + 0.5
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideMiddle
            }

            Flow {
                visible: rowRoot.caption.length > 0 || rowRoot.captionActionLabel.length > 0
                width: parent.width
                spacing: 6
                topPadding: 2

                Text {
                    visible: rowRoot.caption.length > 0
                    width: Math.min(implicitWidth, parent.width)
                    text: rowRoot.caption
                    textFormat: Text.PlainText
                    color: rowRoot.captionDanger ? Theme.danger : Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Text {
                    visible: rowRoot.captionActionLabel.length > 0
                    text: rowRoot.captionActionLabel
                    textFormat: Text.PlainText
                    color: Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.underline: wideCapActionMouse.containsMouse
                    font.hintingPreference: Font.PreferNoHinting

                    MouseArea {
                        id: wideCapActionMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: rowRoot.rowEnabled
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rowRoot.captionActionClicked()
                    }
                }
            }
        }

        Item {
            id: wideControlAnchor
            Layout.alignment: Qt.AlignVCenter | Qt.AlignRight
            Layout.preferredWidth: Math.min(rowRoot.availableControlWidth, Math.max(24, rowRoot.contentImplicitWidth))
            Layout.maximumWidth: rowRoot.availableControlWidth
            Layout.preferredHeight: Math.max(24, rowRoot.contentImplicitHeight)
            visible: rowRoot.contentImplicitWidth > 0 || rowRoot.trailingGlyph.length === 0
        }

        WonderIcon {
            objectName: "settingsRowTrailingGlyph"
            visible: rowRoot.trailingGlyph.length > 0
            Layout.alignment: Qt.AlignVCenter | Qt.AlignRight
            name: rowRoot.trailingGlyph.length > 0 ? rowRoot.trailingGlyph : "chevron-right"
            opticalSize: 14
            color: Theme.textTertiary
        }
    }

    // Narrow stacked layout
    ColumnLayout {
        id: stackedLayout
        visible: rowRoot.effectiveStacked
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: Theme.settingsRowPadX + rowRoot.indentX
        anchors.rightMargin: Theme.settingsRowPadX
        spacing: 8

        Column {
            Layout.fillWidth: true
            spacing: 2

            TitleLine {
                row: rowRoot
                width: parent.width
            }

            Text {
                visible: rowRoot.subtitle.length > 0
                width: parent.width
                text: rowRoot.subtitle
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }

            Text {
                visible: rowRoot.detail.length > 0
                width: parent.width
                text: rowRoot.detail
                textFormat: Text.PlainText
                color: Theme.textTertiary
                font.family: "monospace"
                font.pixelSize: Theme.fontSmall + 0.5
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideMiddle
            }

            Flow {
                visible: rowRoot.caption.length > 0 || rowRoot.captionActionLabel.length > 0
                width: parent.width
                spacing: 6
                topPadding: 2

                Text {
                    visible: rowRoot.caption.length > 0
                    width: Math.min(implicitWidth, parent.width)
                    text: rowRoot.caption
                    textFormat: Text.PlainText
                    color: rowRoot.captionDanger ? Theme.danger : Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Text {
                    visible: rowRoot.captionActionLabel.length > 0
                    text: rowRoot.captionActionLabel
                    textFormat: Text.PlainText
                    color: Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.underline: narrowCapActionMouse.containsMouse
                    font.hintingPreference: Font.PreferNoHinting

                    MouseArea {
                        id: narrowCapActionMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: rowRoot.rowEnabled
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rowRoot.captionActionClicked()
                    }
                }
            }
        }

        Item {
            id: stackedControlAnchor
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(24, rowRoot.contentImplicitHeight)
        }
    }

    // Shared control host reparented cleanly into wide or stacked slot
    Item {
        id: controlSlot
        readonly property real availableWidth: rowRoot.availableControlWidth
        parent: rowRoot.effectiveStacked ? stackedControlAnchor : wideControlAnchor
        anchors.fill: parent
        enabled: rowRoot.rowEnabled
        implicitWidth: rowRoot.contentImplicitWidth
        implicitHeight: rowRoot.contentImplicitHeight
    }

    // Title, then the NEW tag (RAV-62) and optional InfoTip (RAV-71) right after it on the same line.
    // Inline components don't see this file's ids, so the row comes in as a property.
    component TitleLine: Item {
        property string labelName: ""
        property Item row: null
        implicitHeight: titleText.implicitHeight
        height: implicitHeight

        Text {
            id: titleText
            objectName: parent.labelName
            width: Math.min(
                implicitWidth,
                Math.max(40,
                    parent.width
                        - (newTag.visible ? newTag.width + 8 : 0)
                        - (infoBtn.visible ? infoBtn.width + 6 : 0)))
            text: parent.row ? parent.row.title : ""
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightRegular
            font.hintingPreference: Font.PreferNoHinting
            wrapMode: Text.WordWrap
        }

        Rectangle {
            id: newTag
            objectName: "settingsRowNewTag"
            visible: parent.row ? parent.row.isNew : false
            x: titleText.width + 8
            y: Math.max(0, (Math.min(titleText.implicitHeight, titleText.font.pixelSize * 1.4) - height) / 2)
            width: newText.implicitWidth + 10
            height: newText.implicitHeight + 4
            radius: Theme.settingsNewTagRadius
            color: Theme.withA(Theme.workspaceAccent, 0.13)

            Text {
                id: newText
                anchors.centerIn: parent
                text: qsTr("NEW")
                color: Theme.workspaceAccent
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall - 1
                font.weight: Font.Bold
                font.letterSpacing: 0.3
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        InfoTip {
            id: infoBtn
            objectName: parent.row && parent.row.rowId.length > 0
                ? ("settingsInfoButton_" + parent.row.rowId)
                : (parent.labelName.length > 0 ? "settingsRowInfoButton" : "")
            text: parent.row ? parent.row.infoTip : ""
            accessibleName: parent.row && parent.row.title.length > 0
                ? qsTr("More information about %1").arg(parent.row.title)
                : qsTr("More information")
            enabled: parent.row ? parent.row.rowEnabled : true
            x: titleText.width + (newTag.visible ? newTag.width + 8 : 0) + 6
            y: Math.max(0, (Math.min(titleText.implicitHeight, titleText.font.pixelSize * 1.4) - height) / 2)
        }
    }
}
