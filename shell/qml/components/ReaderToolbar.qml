import QtQuick
import QtQuick.Controls
import Ravel.Shell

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
    readonly property bool compactMenuOpen: compactPopup.visible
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
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 6

                Repeater {
                    model: [
                        { key: "match", label: qsTr("Match Ravel"), fill: "#FFFFFF", split: true },
                        { key: "light", label: qsTr("Light"), fill: "#FFFFFF", split: false },
                        { key: "dark", label: qsTr("Dark"), fill: "#111318", split: false },
                        { key: "sepia", label: qsTr("Sepia"), fill: "#F4ECD8", split: false }
                    ]

                    delegate: Item {
                        id: swatchBtn
                        required property var modelData
                        objectName: "readerThemeSwatch_" + modelData.key
                        width: 22
                        height: 22
                        activeFocusOnTab: !toolbar.compactMode
                        Accessible.role: Accessible.Button
                        Accessible.name: modelData.label
                        readonly property bool selected: RavelConfig.readerTheme === modelData.key

                        onActiveFocusChanged: toolbar._anyChildFocused = activeFocus

                        ToolTip.visible: swatchMouse.containsMouse
                        ToolTip.delay: 420
                        ToolTip.text: modelData.label
                        ToolTip.onVisibleChanged: toolbar._openTooltipCount += (ToolTip.visible ? 1 : -1)

                        Keys.onReturnPressed: RavelConfig.setReaderTheme(modelData.key)
                        Keys.onSpacePressed: RavelConfig.setReaderTheme(modelData.key)

                        Rectangle {
                            anchors.centerIn: parent
                            width: 22
                            height: 22
                            radius: 11
                            color: "transparent"
                            border.width: swatchBtn.activeFocus ? 2 : (swatchBtn.selected ? 2 : 0)
                            border.color: swatchBtn.activeFocus ? Theme.focusRing : toolbar.readerPalette.link
                        }

                        Rectangle {
                            anchors.centerIn: parent
                            width: 16
                            height: 16
                            radius: 8
                            color: swatchBtn.modelData.fill
                            border.width: 1
                            border.color: toolbar.readerPalette.rule
                            clip: true

                            Rectangle {
                                visible: Boolean(swatchBtn.modelData.split)
                                x: parent.width * 0.5
                                y: 0
                                width: parent.width * 0.5
                                height: parent.height
                                color: "#111318"
                            }
                        }

                        MouseArea {
                            id: swatchMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: RavelConfig.setReaderTheme(swatchBtn.modelData.key)
                        }
                    }
                }
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: toolbar.readerPalette.rule
            }

            // 2. Font family segments
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2

                Repeater {
                    model: [
                        { key: "sans", label: qsTr("Sans") },
                        { key: "serif", label: qsTr("Serif") },
                        { key: "mono", label: qsTr("Mono") }
                    ]

                    delegate: Rectangle {
                        id: fontSeg
                        required property var modelData
                        objectName: "readerFontSeg_" + modelData.key
                        width: 32
                        height: 26
                        radius: 6
                        readonly property bool selected: RavelConfig.readerFont === modelData.key
                        color: selected
                            ? Theme.withA(toolbar.readerPalette.link, 0.16)
                            : (fontSegMouse.containsMouse ? Theme.withA(toolbar.readerPalette.ink, 0.08) : "transparent")
                        border.width: activeFocus ? 2 : 0
                        border.color: Theme.focusRing
                        activeFocusOnTab: !toolbar.compactMode
                        Accessible.role: Accessible.Button
                        Accessible.name: modelData.label

                        onActiveFocusChanged: toolbar._anyChildFocused = activeFocus

                        ToolTip.visible: fontSegMouse.containsMouse
                        ToolTip.delay: 420
                        ToolTip.text: modelData.label
                        ToolTip.onVisibleChanged: toolbar._openTooltipCount += (ToolTip.visible ? 1 : -1)

                        Keys.onReturnPressed: RavelConfig.setReaderFont(modelData.key)
                        Keys.onSpacePressed: RavelConfig.setReaderFont(modelData.key)

                        Text {
                            anchors.centerIn: parent
                            text: "Aa"
                            textFormat: Text.PlainText
                            color: fontSeg.selected ? toolbar.readerPalette.link : toolbar.readerPalette.ink
                            font.family: ReaderText.resolveFamily(fontSeg.modelData.key, Theme.fontFamily)
                            font.pixelSize: 13
                            font.weight: fontSeg.selected ? Font.DemiBold : Font.Normal
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: fontSegMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: RavelConfig.setReaderFont(fontSeg.modelData.key)
                        }
                    }
                }
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: toolbar.readerPalette.rule
            }

            // 3. Size stepper
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 4

                Rectangle {
                    id: sizeDecBtn
                    objectName: "readerSizeDec"
                    width: 28
                    height: 26
                    radius: 6
                    enabled: RavelConfig.readerFontSize > 14
                    opacity: enabled ? 1.0 : 0.4
                    color: sizeDecMouse.containsMouse ? Theme.withA(toolbar.readerPalette.ink, 0.08) : "transparent"
                    border.width: activeFocus ? 2 : 0
                    border.color: Theme.focusRing
                    activeFocusOnTab: !toolbar.compactMode && enabled
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Decrease text size")

                    onActiveFocusChanged: toolbar._anyChildFocused = activeFocus
                    Keys.onReturnPressed: RavelConfig.stepReaderFontSize(-1)
                    Keys.onSpacePressed: RavelConfig.stepReaderFontSize(-1)

                    ToolTip.visible: sizeDecMouse.containsMouse
                    ToolTip.delay: 420
                    ToolTip.text: qsTr("Smaller text  Ctrl+-")
                    ToolTip.onVisibleChanged: toolbar._openTooltipCount += (ToolTip.visible ? 1 : -1)

                    Text {
                        anchors.centerIn: parent
                        text: "A\u2212"
                        textFormat: Text.PlainText
                        color: toolbar.readerPalette.ink
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.weight: Font.Medium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: sizeDecMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: sizeDecBtn.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: RavelConfig.stepReaderFontSize(-1)
                    }
                }

                Text {
                    id: sizeValueText
                    objectName: "readerSizeValue"
                    anchors.verticalCenter: parent.verticalCenter
                    width: 22
                    horizontalAlignment: Text.AlignHCenter
                    text: String(RavelConfig.readerFontSize)
                    textFormat: Text.PlainText
                    color: toolbar.readerPalette.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.weight: Font.Medium
                    font.features: ({ "tnum": 1 })
                    font.hintingPreference: Font.PreferNoHinting
                }

                Rectangle {
                    id: sizeIncBtn
                    objectName: "readerSizeInc"
                    width: 28
                    height: 26
                    radius: 6
                    enabled: RavelConfig.readerFontSize < 26
                    opacity: enabled ? 1.0 : 0.4
                    color: sizeIncMouse.containsMouse ? Theme.withA(toolbar.readerPalette.ink, 0.08) : "transparent"
                    border.width: activeFocus ? 2 : 0
                    border.color: Theme.focusRing
                    activeFocusOnTab: !toolbar.compactMode && enabled
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Increase text size")

                    onActiveFocusChanged: toolbar._anyChildFocused = activeFocus
                    Keys.onReturnPressed: RavelConfig.stepReaderFontSize(1)
                    Keys.onSpacePressed: RavelConfig.stepReaderFontSize(1)

                    ToolTip.visible: sizeIncMouse.containsMouse
                    ToolTip.delay: 420
                    ToolTip.text: qsTr("Larger text  Ctrl++")
                    ToolTip.onVisibleChanged: toolbar._openTooltipCount += (ToolTip.visible ? 1 : -1)

                    Text {
                        anchors.centerIn: parent
                        text: "A+"
                        textFormat: Text.PlainText
                        color: toolbar.readerPalette.ink
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.weight: Font.Medium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: sizeIncMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: sizeIncBtn.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: RavelConfig.stepReaderFontSize(1)
                    }
                }
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: toolbar.readerPalette.rule
            }

            // 4. Column width presets (600 / 680 / 800)
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2

                Repeater {
                    model: [
                        { widthVal: 600, gap: 6, label: qsTr("Narrow") },
                        { widthVal: 680, gap: 10, label: qsTr("Medium") },
                        { widthVal: 800, gap: 14, label: qsTr("Wide") }
                    ]

                    delegate: Rectangle {
                        id: widthSeg
                        required property var modelData
                        objectName: "readerWidthSeg_" + modelData.widthVal
                        width: 28
                        height: 26
                        radius: 6
                        readonly property bool selected: toolbar.selectedWidthPreset === modelData.widthVal
                        color: selected
                            ? Theme.withA(toolbar.readerPalette.link, 0.16)
                            : (widthSegMouse.containsMouse ? Theme.withA(toolbar.readerPalette.ink, 0.08) : "transparent")
                        border.width: activeFocus ? 2 : 0
                        border.color: Theme.focusRing
                        activeFocusOnTab: !toolbar.compactMode
                        Accessible.role: Accessible.Button
                        Accessible.name: modelData.label

                        onActiveFocusChanged: toolbar._anyChildFocused = activeFocus

                        ToolTip.visible: widthSegMouse.containsMouse
                        ToolTip.delay: 420
                        ToolTip.text: modelData.label
                        ToolTip.onVisibleChanged: toolbar._openTooltipCount += (ToolTip.visible ? 1 : -1)

                        Keys.onReturnPressed: RavelConfig.setReaderMaxWidth(modelData.widthVal)
                        Keys.onSpacePressed: RavelConfig.setReaderMaxWidth(modelData.widthVal)

                        Row {
                            anchors.centerIn: parent
                            spacing: widthSeg.modelData.gap

                            Rectangle {
                                width: 1.5
                                height: 12
                                radius: 1
                                color: widthSeg.selected ? toolbar.readerPalette.link : toolbar.readerPalette.ink
                            }
                            Rectangle {
                                width: 1.5
                                height: 12
                                radius: 1
                                color: widthSeg.selected ? toolbar.readerPalette.link : toolbar.readerPalette.ink
                            }
                        }

                        MouseArea {
                            id: widthSegMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: RavelConfig.setReaderMaxWidth(widthSeg.modelData.widthVal)
                        }
                    }
                }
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

            // Compact Theme row
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 10

                Repeater {
                    model: [
                        { key: "match", label: qsTr("Match Ravel"), fill: "#FFFFFF", split: true },
                        { key: "light", label: qsTr("Light"), fill: "#FFFFFF", split: false },
                        { key: "dark", label: qsTr("Dark"), fill: "#111318", split: false },
                        { key: "sepia", label: qsTr("Sepia"), fill: "#F4ECD8", split: false }
                    ]

                    delegate: Item {
                        required property var modelData
                        width: 24
                        height: 24
                        readonly property bool selected: RavelConfig.readerTheme === modelData.key
                        Rectangle {
                            anchors.centerIn: parent
                            width: 24
                            height: 24
                            radius: 12
                            color: "transparent"
                            border.width: parent.selected ? 2 : 0
                            border.color: toolbar.readerPalette.link
                        }
                        Rectangle {
                            anchors.centerIn: parent
                            width: 18
                            height: 18
                            radius: 9
                            color: parent.modelData.fill
                            border.width: 1
                            border.color: toolbar.readerPalette.rule
                            clip: true
                            Rectangle {
                                visible: Boolean(parent.parent.modelData.split)
                                x: parent.width * 0.5
                                y: 0
                                width: parent.width * 0.5
                                height: parent.height
                                color: "#111318"
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: RavelConfig.setReaderTheme(parent.modelData.key)
                        }
                    }
                }
            }

            // Compact Font row
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 4

                Repeater {
                    model: [
                        { key: "sans", label: qsTr("Sans") },
                        { key: "serif", label: qsTr("Serif") },
                        { key: "mono", label: qsTr("Mono") }
                    ]

                    delegate: Rectangle {
                        required property var modelData
                        width: 56
                        height: 26
                        radius: 6
                        readonly property bool selected: RavelConfig.readerFont === modelData.key
                        color: selected ? Theme.withA(toolbar.readerPalette.link, 0.16) : Theme.withA(toolbar.readerPalette.ink, 0.05)
                        Text {
                            anchors.centerIn: parent
                            text: parent.modelData.label
                            textFormat: Text.PlainText
                            color: parent.selected ? toolbar.readerPalette.link : toolbar.readerPalette.ink
                            font.family: ReaderText.resolveFamily(parent.modelData.key, Theme.fontFamily)
                            font.pixelSize: 12
                            font.hintingPreference: Font.PreferNoHinting
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: RavelConfig.setReaderFont(parent.modelData.key)
                        }
                    }
                }
            }

            // Compact Size row
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 12

                Rectangle {
                    width: 44
                    height: 26
                    radius: 6
                    enabled: RavelConfig.readerFontSize > 14
                    opacity: enabled ? 1.0 : 0.4
                    color: Theme.withA(toolbar.readerPalette.ink, 0.06)
                    Text {
                        anchors.centerIn: parent
                        text: "A\u2212"
                        textFormat: Text.PlainText
                        color: toolbar.readerPalette.ink
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.hintingPreference: Font.PreferNoHinting
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: RavelConfig.stepReaderFontSize(-1)
                    }
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: RavelConfig.readerFontSize + " px"
                    textFormat: Text.PlainText
                    color: toolbar.readerPalette.muted
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.features: ({ "tnum": 1 })
                    font.hintingPreference: Font.PreferNoHinting
                }

                Rectangle {
                    width: 44
                    height: 26
                    radius: 6
                    enabled: RavelConfig.readerFontSize < 26
                    opacity: enabled ? 1.0 : 0.4
                    color: Theme.withA(toolbar.readerPalette.ink, 0.06)
                    Text {
                        anchors.centerIn: parent
                        text: "A+"
                        textFormat: Text.PlainText
                        color: toolbar.readerPalette.ink
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.hintingPreference: Font.PreferNoHinting
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: RavelConfig.stepReaderFontSize(1)
                    }
                }
            }

            // Compact Width row
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 4

                Repeater {
                    model: [
                        { widthVal: 600, label: qsTr("Narrow") },
                        { widthVal: 680, label: qsTr("Medium") },
                        { widthVal: 800, label: qsTr("Wide") }
                    ]

                    delegate: Rectangle {
                        required property var modelData
                        width: 60
                        height: 26
                        radius: 6
                        readonly property bool selected: toolbar.selectedWidthPreset === modelData.widthVal
                        color: selected ? Theme.withA(toolbar.readerPalette.link, 0.16) : Theme.withA(toolbar.readerPalette.ink, 0.05)
                        Text {
                            anchors.centerIn: parent
                            text: parent.modelData.label
                            textFormat: Text.PlainText
                            color: parent.selected ? toolbar.readerPalette.link : toolbar.readerPalette.ink
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            font.hintingPreference: Font.PreferNoHinting
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: RavelConfig.setReaderMaxWidth(parent.modelData.widthVal)
                        }
                    }
                }
            }
        }
    }
}
