import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "ReaderPalette.js" as ReaderPalette

// Minimal floating appearance capsule for Native Reader Mode (RAV-45 §6.4).
// Switches Theme, Font, Size, and Width immediately via RavelConfig; collapses
// into a compact [Aa][x] pill when paneWidth < 560 px (e.g. 3-way Split View).
Item {
    id: toolbar

    property real paneWidth: 800
    property var readerPalette: ({
        bg: "#FFFFFF",
        ink: "#1F2328",
        muted: "#5B636E",
        rule: "#E3E6EA",
        codeBg: "#F3F4F6",
        link: "#1D4ED8",
        toolbarBg: "#F0FFFFFF"
    })
    property bool shown: true

    signal exitRequested()

    readonly property bool compactMode: paneWidth < 560
    readonly property bool hasFocusOrHover: toolbarHover.hovered
        || toolbar.activeFocus
        || compactPopup.visible
        || _anyChildFocused
    readonly property bool anyTooltipOpen: _openTooltipCount > 0
    property int _openTooltipCount: 0
    property bool _anyChildFocused: false

    readonly property int selectedWidthPreset: {
        var w = RavelConfig.readerMaxWidth
        var dNarrow = Math.abs(w - 600)
        var dMed = Math.abs(w - 680)
        var dWide = Math.abs(w - 800)
        if (dNarrow <= dMed && dNarrow <= dWide)
            return 600
        if (dWide < dMed)
            return 800
        return 680
    }

    readonly property var themeModel: [
        { key: "match", label: qsTr("Match Ravel"), fill: ReaderPalette.PALETTES.light.bg, split: true },
        { key: "light", label: qsTr("Light"), fill: ReaderPalette.PALETTES.light.bg, split: false },
        { key: "dark", label: qsTr("Dark"), fill: ReaderPalette.PALETTES.dark.bg, split: false },
        { key: "sepia", label: qsTr("Sepia"), fill: ReaderPalette.PALETTES.sepia.bg, split: false }
    ]
    readonly property var fontModel: [
        { key: "sans", label: qsTr("Sans") },
        { key: "serif", label: qsTr("Serif") },
        { key: "mono", label: qsTr("Mono") }
    ]
    readonly property var widthModel: [
        { widthVal: 600, gap: 6, label: qsTr("Narrow") },
        { widthVal: 680, gap: 10, label: qsTr("Medium") },
        { widthVal: 800, gap: 14, label: qsTr("Wide") }
    ]

    component ThemeSwatchRow: Row {
        id: themeRow
        required property Item host
        property bool compact: false
        property bool tabFocusEnabled: true
        spacing: compact ? 10 : 6

        Repeater {
            model: themeRow.host.themeModel

            delegate: Item {
                id: swatchBtn
                required property var modelData
                objectName: themeRow.compact ? "" : ("readerThemeSwatch_" + modelData.key)
                width: themeRow.compact ? 24 : 22
                height: themeRow.compact ? 24 : 22
                activeFocusOnTab: themeRow.tabFocusEnabled
                Accessible.role: Accessible.Button
                Accessible.name: modelData.label
                readonly property bool selected: RavelConfig.readerTheme === modelData.key

                onActiveFocusChanged: themeRow.host._anyChildFocused = activeFocus

                ToolTip.visible: !themeRow.compact && swatchMouse.containsMouse
                ToolTip.delay: 420
                ToolTip.text: modelData.label
                ToolTip.onVisibleChanged: if (!themeRow.compact) themeRow.host._openTooltipCount += (ToolTip.visible ? 1 : -1)

                Keys.onReturnPressed: RavelConfig.setReaderTheme(modelData.key)
                Keys.onSpacePressed: RavelConfig.setReaderTheme(modelData.key)

                Rectangle {
                    anchors.centerIn: parent
                    width: swatchBtn.width
                    height: swatchBtn.height
                    radius: width * 0.5
                    color: "transparent"
                    border.width: swatchBtn.activeFocus ? 2 : (swatchBtn.selected ? 2 : 0)
                    border.color: swatchBtn.activeFocus ? Theme.focusRing : themeRow.host.readerPalette.link
                }

                Rectangle {
                    anchors.centerIn: parent
                    width: swatchBtn.width - 6
                    height: swatchBtn.height - 6
                    radius: width * 0.5
                    color: swatchBtn.modelData.fill
                    border.width: 1
                    border.color: themeRow.host.readerPalette.rule
                    clip: true

                    Rectangle {
                        visible: Boolean(swatchBtn.modelData.split)
                        x: parent.width * 0.5
                        y: 0
                        width: parent.width * 0.5
                        height: parent.height
                        color: ReaderPalette.PALETTES.dark.bg
                    }
                }

                MouseArea {
                    id: swatchMouse
                    anchors.fill: parent
                    hoverEnabled: !themeRow.compact
                    cursorShape: Qt.PointingHandCursor
                    onClicked: RavelConfig.setReaderTheme(swatchBtn.modelData.key)
                }
            }
        }
    }

    component FontSegmentRow: Row {
        id: fontRow
        required property Item host
        property bool compact: false
        property bool tabFocusEnabled: true
        spacing: fontRow.compact ? 4 : 2

        Repeater {
            model: fontRow.host.fontModel

            delegate: Rectangle {
                id: fontSeg
                required property var modelData
                objectName: fontRow.compact ? "" : ("readerFontSeg_" + modelData.key)
                width: fontRow.compact ? 56 : 32
                height: 26
                radius: 6
                readonly property bool selected: RavelConfig.readerFont === modelData.key
                color: selected
                    ? Theme.withA(fontRow.host.readerPalette.link, 0.16)
                    : (fontRow.compact
                        ? Theme.withA(fontRow.host.readerPalette.ink, 0.05)
                        : (fontSegMouse.containsMouse ? Theme.withA(fontRow.host.readerPalette.ink, 0.08) : "transparent"))
                border.width: activeFocus ? 2 : 0
                border.color: Theme.focusRing
                activeFocusOnTab: fontRow.tabFocusEnabled
                Accessible.role: Accessible.Button
                Accessible.name: modelData.label

                onActiveFocusChanged: fontRow.host._anyChildFocused = activeFocus

                ToolTip.visible: !fontRow.compact && fontSegMouse.containsMouse
                ToolTip.delay: 420
                ToolTip.text: modelData.label
                ToolTip.onVisibleChanged: if (!fontRow.compact) fontRow.host._openTooltipCount += (ToolTip.visible ? 1 : -1)

                Keys.onReturnPressed: RavelConfig.setReaderFont(modelData.key)
                Keys.onSpacePressed: RavelConfig.setReaderFont(modelData.key)

                Text {
                    anchors.centerIn: parent
                    text: fontRow.compact ? fontSeg.modelData.label : "Aa"
                    textFormat: Text.PlainText
                    color: fontSeg.selected ? fontRow.host.readerPalette.link : fontRow.host.readerPalette.ink
                    font.family: ReaderText.resolveFamily(fontSeg.modelData.key, Theme.fontFamily)
                    font.pixelSize: fontRow.compact ? 12 : 13
                    font.weight: (!fontRow.compact && fontSeg.selected) ? Font.DemiBold : Font.Normal
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: fontSegMouse
                    anchors.fill: parent
                    hoverEnabled: !fontRow.compact
                    cursorShape: Qt.PointingHandCursor
                    onClicked: RavelConfig.setReaderFont(fontSeg.modelData.key)
                }
            }
        }
    }

    component SizeStepButton: Rectangle {
        id: stepBtn
        required property Item host
        required property int delta
        required property bool compact
        required property bool tabFocusEnabled
        required property string labelText
        required property string accessibleLabel
        required property string tipText

        width: compact ? 44 : 28
        height: 26
        radius: 6
        enabled: delta < 0 ? (RavelConfig.readerFontSize > 14) : (RavelConfig.readerFontSize < 26)
        opacity: enabled ? 1.0 : 0.4
        color: compact
            ? Theme.withA(stepBtn.host.readerPalette.ink, 0.06)
            : (stepMouse.containsMouse ? Theme.withA(stepBtn.host.readerPalette.ink, 0.08) : "transparent")
        border.width: activeFocus ? 2 : 0
        border.color: Theme.focusRing
        activeFocusOnTab: tabFocusEnabled && enabled
        Accessible.role: Accessible.Button
        Accessible.name: accessibleLabel

        onActiveFocusChanged: stepBtn.host._anyChildFocused = activeFocus
        Keys.onReturnPressed: RavelConfig.stepReaderFontSize(stepBtn.delta)
        Keys.onSpacePressed: RavelConfig.stepReaderFontSize(stepBtn.delta)

        ToolTip.visible: !compact && stepMouse.containsMouse
        ToolTip.delay: 420
        ToolTip.text: tipText
        ToolTip.onVisibleChanged: if (!compact) stepBtn.host._openTooltipCount += (ToolTip.visible ? 1 : -1)

        Text {
            anchors.centerIn: parent
            text: stepBtn.labelText
            textFormat: Text.PlainText
            color: stepBtn.host.readerPalette.ink
            font.family: Theme.fontFamily
            font.pixelSize: 12
            font.weight: stepBtn.compact ? Font.Normal : Font.Medium
            font.hintingPreference: Font.PreferNoHinting
        }

        MouseArea {
            id: stepMouse
            anchors.fill: parent
            hoverEnabled: !stepBtn.compact
            cursorShape: stepBtn.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: RavelConfig.stepReaderFontSize(stepBtn.delta)
        }
    }

    component SizeStepperRow: Row {
        id: sizeRow
        required property Item host
        property bool compact: false
        property bool tabFocusEnabled: true
        spacing: compact ? 12 : 4

        SizeStepButton {
            objectName: sizeRow.compact ? "" : "readerSizeDec"
            host: sizeRow.host
            delta: -1
            compact: sizeRow.compact
            tabFocusEnabled: sizeRow.tabFocusEnabled
            labelText: "A\u2212"
            accessibleLabel: qsTr("Decrease text size")
            tipText: qsTr("Smaller text  Ctrl+-")
        }

        Text {
            objectName: sizeRow.compact ? "" : "readerSizeValue"
            anchors.verticalCenter: parent.verticalCenter
            width: sizeRow.compact ? implicitWidth : 22
            horizontalAlignment: Text.AlignHCenter
            text: sizeRow.compact ? (RavelConfig.readerFontSize + " px") : String(RavelConfig.readerFontSize)
            textFormat: Text.PlainText
            color: sizeRow.host.readerPalette.muted
            font.family: Theme.fontFamily
            font.pixelSize: 12
            font.weight: sizeRow.compact ? Font.Normal : Font.Medium
            font.features: ({ "tnum": 1 })
            font.hintingPreference: Font.PreferNoHinting
        }

        SizeStepButton {
            objectName: sizeRow.compact ? "" : "readerSizeInc"
            host: sizeRow.host
            delta: 1
            compact: sizeRow.compact
            tabFocusEnabled: sizeRow.tabFocusEnabled
            labelText: "A+"
            accessibleLabel: qsTr("Increase text size")
            tipText: qsTr("Larger text  Ctrl++")
        }
    }

    component WidthSegmentRow: Row {
        id: widthRow
        required property Item host
        property bool compact: false
        property bool tabFocusEnabled: true
        spacing: compact ? 4 : 2

        Repeater {
            model: widthRow.host.widthModel

            delegate: Rectangle {
                id: widthSeg
                required property var modelData
                objectName: widthRow.compact ? "" : ("readerWidthSeg_" + modelData.widthVal)
                width: widthRow.compact ? 60 : 28
                height: 26
                radius: 6
                readonly property bool selected: widthRow.host.selectedWidthPreset === modelData.widthVal
                color: selected
                    ? Theme.withA(widthRow.host.readerPalette.link, 0.16)
                    : (widthRow.compact
                        ? Theme.withA(widthRow.host.readerPalette.ink, 0.05)
                        : (widthSegMouse.containsMouse ? Theme.withA(widthRow.host.readerPalette.ink, 0.08) : "transparent"))
                border.width: activeFocus ? 2 : 0
                border.color: Theme.focusRing
                activeFocusOnTab: widthRow.tabFocusEnabled
                Accessible.role: Accessible.Button
                Accessible.name: modelData.label

                onActiveFocusChanged: widthRow.host._anyChildFocused = activeFocus

                ToolTip.visible: !widthRow.compact && widthSegMouse.containsMouse
                ToolTip.delay: 420
                ToolTip.text: modelData.label
                ToolTip.onVisibleChanged: if (!widthRow.compact) widthRow.host._openTooltipCount += (ToolTip.visible ? 1 : -1)

                Keys.onReturnPressed: RavelConfig.setReaderMaxWidth(modelData.widthVal)
                Keys.onSpacePressed: RavelConfig.setReaderMaxWidth(modelData.widthVal)

                Row {
                    visible: !widthRow.compact
                    anchors.centerIn: parent
                    spacing: widthSeg.modelData.gap

                    Rectangle {
                        width: 1.5
                        height: 12
                        radius: 1
                        color: widthSeg.selected ? widthRow.host.readerPalette.link : widthRow.host.readerPalette.ink
                    }
                    Rectangle {
                        width: 1.5
                        height: 12
                        radius: 1
                        color: widthSeg.selected ? widthRow.host.readerPalette.link : widthRow.host.readerPalette.ink
                    }
                }

                Text {
                    visible: widthRow.compact
                    anchors.centerIn: parent
                    text: widthSeg.modelData.label
                    textFormat: Text.PlainText
                    color: widthSeg.selected ? widthRow.host.readerPalette.link : widthRow.host.readerPalette.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: widthSegMouse
                    anchors.fill: parent
                    hoverEnabled: !widthRow.compact
                    cursorShape: Qt.PointingHandCursor
                    onClicked: RavelConfig.setReaderMaxWidth(widthSeg.modelData.widthVal)
                }
            }
        }
    }

    implicitWidth: capsule.width
    implicitHeight: 36
    width: capsule.width
    height: 36

    y: (shown || Motion.reducedMotion) ? 14 : 8
    opacity: shown ? 1.0 : 0.0
    visible: opacity > 0.001

    Behavior on opacity {
        enabled: !Motion.reducedMotion
        OpacityAnimator {
            duration: Motion.base
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Behavior on y {
        enabled: !Motion.reducedMotion
        NumberAnimation {
            duration: Motion.base
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    onCompactModeChanged: {
        if (!compactMode && compactPopup.visible)
            compactPopup.close()
    }

    HoverHandler {
        id: toolbarHover
    }

    SoftShadow {
        anchors.fill: capsule
        radius: 18
        blurSigma: 10
        spread: 20
        offsetY: 4
        active: toolbar.opacity > 0.05
    }

    Rectangle {
        id: capsule
        objectName: "readerToolbarCapsule"
        height: 36
        width: (toolbar.compactMode ? compactRow.implicitWidth : fullRow.implicitWidth) + 16
        radius: 18
        color: toolbar.readerPalette.toolbarBg
        border.width: 1
        border.color: toolbar.readerPalette.rule

        // Full layout (paneWidth >= 560)
        Row {
            id: fullRow
            objectName: "readerToolbarFullRow"
            visible: !toolbar.compactMode
            anchors.centerIn: parent
            spacing: 8

            // 1. Theme swatches
            ThemeSwatchRow {
                anchors.verticalCenter: parent.verticalCenter
                host: toolbar
                compact: false
                tabFocusEnabled: !toolbar.compactMode
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: toolbar.readerPalette.rule
            }

            // 2. Font family segments
            FontSegmentRow {
                anchors.verticalCenter: parent.verticalCenter
                host: toolbar
                compact: false
                tabFocusEnabled: !toolbar.compactMode
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: toolbar.readerPalette.rule
            }

            // 3. Size stepper
            SizeStepperRow {
                anchors.verticalCenter: parent.verticalCenter
                host: toolbar
                compact: false
                tabFocusEnabled: !toolbar.compactMode
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: toolbar.readerPalette.rule
            }

            // 4. Column width presets (600 / 680 / 800)
            WidthSegmentRow {
                anchors.verticalCenter: parent.verticalCenter
                host: toolbar
                compact: false
                tabFocusEnabled: !toolbar.compactMode
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: toolbar.readerPalette.rule
            }

            // 5. Exit button
            Rectangle {
                id: exitBtn
                objectName: "readerExitBtn"
                width: 26
                height: 26
                radius: 13
                color: exitMouse.containsMouse ? Theme.withA(toolbar.readerPalette.ink, 0.1) : "transparent"
                border.width: activeFocus ? 2 : 0
                border.color: Theme.focusRing
                activeFocusOnTab: !toolbar.compactMode
                Accessible.role: Accessible.Button
                Accessible.name: qsTr("Exit Reader Mode")

                onActiveFocusChanged: toolbar._anyChildFocused = activeFocus

                ToolTip.visible: exitMouse.containsMouse
                ToolTip.delay: 420
                ToolTip.text: qsTr("Exit Reader Mode  Esc")
                ToolTip.onVisibleChanged: toolbar._openTooltipCount += (ToolTip.visible ? 1 : -1)

                Keys.onReturnPressed: toolbar.exitRequested()
                Keys.onSpacePressed: toolbar.exitRequested()

                WonderIcon {
                    anchors.centerIn: parent
                    name: "close"
                    opticalSize: 15
                    color: toolbar.readerPalette.ink
                }

                MouseArea {
                    id: exitMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: toolbar.exitRequested()
                }
            }
        }

        // Compact layout (paneWidth < 560): [Aa] + [x]
        Row {
            id: compactRow
            objectName: "readerToolbarCompactRow"
            visible: toolbar.compactMode
            anchors.centerIn: parent
            spacing: 6

            Rectangle {
                id: compactAaBtn
                objectName: "readerCompactAaBtn"
                width: 34
                height: 26
                radius: 13
                color: (compactPopup.visible || compactAaMouse.containsMouse)
                    ? Theme.withA(toolbar.readerPalette.ink, 0.1)
                    : "transparent"
                border.width: activeFocus ? 2 : 0
                border.color: Theme.focusRing
                activeFocusOnTab: toolbar.compactMode
                Accessible.role: Accessible.Button
                Accessible.name: qsTr("Reader Appearance")

                onActiveFocusChanged: toolbar._anyChildFocused = activeFocus
                Keys.onReturnPressed: compactPopup.visible ? compactPopup.close() : compactPopup.open()
                Keys.onSpacePressed: compactPopup.visible ? compactPopup.close() : compactPopup.open()

                Text {
                    anchors.centerIn: parent
                    text: "Aa"
                    textFormat: Text.PlainText
                    color: toolbar.readerPalette.ink
                    font.family: Theme.fontFamily
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: compactAaMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: compactPopup.visible ? compactPopup.close() : compactPopup.open()
                }
            }

            Rectangle {
                id: compactExitBtn
                objectName: "readerCompactExitBtn"
                width: 26
                height: 26
                radius: 13
                color: compactExitMouse.containsMouse ? Theme.withA(toolbar.readerPalette.ink, 0.1) : "transparent"
                border.width: activeFocus ? 2 : 0
                border.color: Theme.focusRing
                activeFocusOnTab: toolbar.compactMode
                Accessible.role: Accessible.Button
                Accessible.name: qsTr("Exit Reader Mode")

                onActiveFocusChanged: toolbar._anyChildFocused = activeFocus
                Keys.onReturnPressed: toolbar.exitRequested()
                Keys.onSpacePressed: toolbar.exitRequested()

                WonderIcon {
                    anchors.centerIn: parent
                    name: "close"
                    opticalSize: 15
                    color: toolbar.readerPalette.ink
                }

                MouseArea {
                    id: compactExitMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: toolbar.exitRequested()
                }
            }
        }
    }

    // Compact appearance popover holding the 4 groups stacked
    Popup {
        id: compactPopup
        objectName: "readerCompactPopover"
        parent: capsule
        x: Math.round((capsule.width - width) * 0.5)
        y: capsule.height + 8
        width: 224
        padding: 12
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Rectangle {
            radius: Theme.radiusControl
            color: toolbar.readerPalette.bg
            border.width: 1
            border.color: toolbar.readerPalette.rule
        }

        contentItem: Column {
            spacing: 10

            ThemeSwatchRow {
                anchors.horizontalCenter: parent.horizontalCenter
                host: toolbar
                compact: true
                tabFocusEnabled: compactPopup.visible
            }

            FontSegmentRow {
                anchors.horizontalCenter: parent.horizontalCenter
                host: toolbar
                compact: true
                tabFocusEnabled: compactPopup.visible
            }

            SizeStepperRow {
                anchors.horizontalCenter: parent.horizontalCenter
                host: toolbar
                compact: true
                tabFocusEnabled: compactPopup.visible
            }

            WidthSegmentRow {
                anchors.horizontalCenter: parent.horizontalCenter
                host: toolbar
                compact: true
                tabFocusEnabled: compactPopup.visible
            }
        }
    }
}
