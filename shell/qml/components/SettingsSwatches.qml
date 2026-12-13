import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Wrapping swatch picker with optional System (half-filled) or Clear (diagonal slash)
// plus preset colors and inline + Custom HexColorField (§2.5).
Column {
    id: swatchesRoot

    property var swatches: []
    property string currentValue: ""
    property bool showSystemSwatch: false
    property bool showClearSwatch: false
    property color systemPreviewColor: RavelConfig.osAccent
    property bool customEditorOpen: false

    signal activated(string value)

    function activate(val) {
        activated(String(val))
    }

    readonly property bool isSystemSelected: showSystemSwatch && currentValue.toLowerCase() === "system"
    readonly property bool isClearSelected: showClearSwatch && currentValue === ""
    readonly property bool isCustomHexSelected: {
        if (!/^#[0-9A-Fa-f]{6}$/.test(currentValue))
            return false
        var upper = currentValue.toUpperCase()
        for (var i = 0; i < swatches.length; ++i) {
            if (String(swatches[i]).toUpperCase() === upper)
                return false
        }
        return true
    }

    property real availableWidth: (parent && parent.availableWidth !== undefined)
        ? parent.availableWidth
        : (parent ? parent.width : 320)
    readonly property int swatchCount: (showSystemSwatch ? 1 : 0) + (showClearSwatch ? 1 : 0) + (swatches ? swatches.length : 0)
    readonly property real naturalWidth: (swatchCount + 1) * (Theme.settingsSwatchSize + 4) + swatchCount * 8
    readonly property real targetWidth: availableWidth > 0 ? Math.min(availableWidth, naturalWidth) : naturalWidth

    width: targetWidth
    spacing: 8

    Flow {
        id: swatchFlow
        width: swatchesRoot.targetWidth
        spacing: 8

        // System swatch (half-filled circle showing RavelConfig.osAccent)
        Item {
            visible: swatchesRoot.showSystemSwatch
            width: Theme.settingsSwatchSize + 4
            height: Theme.settingsSwatchSize + 4
            activeFocusOnTab: visible && swatchesRoot.enabled

            Keys.onSpacePressed: swatchesRoot.activated("system")
            Keys.onReturnPressed: swatchesRoot.activated("system")

            Rectangle {
                visible: swatchesRoot.isSystemSelected || parent.activeFocus
                anchors.fill: parent
                radius: width / 2
                color: "transparent"
                border.width: 2
                border.color: parent.activeFocus ? Theme.focusRing : Theme.textPrimary
            }

            Canvas {
                id: systemSwatchCanvas
                anchors.centerIn: parent
                width: Theme.settingsSwatchSize
                height: Theme.settingsSwatchSize
                antialiasing: true
                readonly property color leftColor: swatchesRoot.systemPreviewColor
                readonly property color rightColor: Theme.fillStrong
                readonly property color strokeColor: Theme.inkA(0.22)
                onLeftColorChanged: requestPaint()
                onRightColorChanged: requestPaint()
                onStrokeColorChanged: requestPaint()
                onWidthChanged: requestPaint()
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    var cx = width / 2
                    var cy = height / 2
                    var r = Math.max(1, Math.min(width, height) / 2 - 0.75)

                    // Right half
                    ctx.beginPath()
                    ctx.arc(cx, cy, r, -Math.PI / 2, Math.PI / 2, false)
                    ctx.closePath()
                    ctx.fillStyle = rightColor.toString()
                    ctx.fill()

                    // Left half
                    ctx.beginPath()
                    ctx.arc(cx, cy, r, Math.PI / 2, 3 * Math.PI / 2, false)
                    ctx.closePath()
                    ctx.fillStyle = leftColor.toString()
                    ctx.fill()

                    // Outer crisp hairline
                    ctx.beginPath()
                    ctx.arc(cx, cy, r, 0, 2 * Math.PI, false)
                    ctx.strokeStyle = strokeColor.toString()
                    ctx.lineWidth = 1
                    ctx.stroke()
                }
            }

            ToolTip.visible: sysMouse.containsMouse
            ToolTip.delay: 400
            ToolTip.text: qsTr("Desktop accent")

            MouseArea {
                id: sysMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: swatchesRoot.enabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    swatchesRoot.customEditorOpen = false
                    swatchesRoot.activated("system")
                }
            }
        }

        // Clear swatch (outline circle with diagonal slash)
        Item {
            visible: swatchesRoot.showClearSwatch
            width: Theme.settingsSwatchSize + 4
            height: Theme.settingsSwatchSize + 4
            activeFocusOnTab: visible && swatchesRoot.enabled

            Keys.onSpacePressed: swatchesRoot.activated("")
            Keys.onReturnPressed: swatchesRoot.activated("")

            Rectangle {
                visible: swatchesRoot.isClearSelected || parent.activeFocus
                anchors.fill: parent
                radius: width / 2
                color: "transparent"
                border.width: 2
                border.color: parent.activeFocus ? Theme.focusRing : Theme.textPrimary
            }

            Rectangle {
                anchors.centerIn: parent
                width: Theme.settingsSwatchSize
                height: Theme.settingsSwatchSize
                radius: width / 2
                color: "transparent"
                border.width: 1.5
                border.color: Theme.inkA(0.32)
                clip: true

                Rectangle {
                    anchors.centerIn: parent
                    width: parent.width * 1.2
                    height: 1.5
                    rotation: -45
                    color: Theme.inkA(0.42)
                }
            }

            ToolTip.visible: clearMouse.containsMouse
            ToolTip.delay: 400
            ToolTip.text: qsTr("Clear")

            MouseArea {
                id: clearMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: swatchesRoot.enabled
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    swatchesRoot.customEditorOpen = false
                    swatchesRoot.activated("")
                }
            }
        }

        // Preset color swatches
        Repeater {
            model: swatchesRoot.swatches

            delegate: Item {
                id: swatchItem
                required property string modelData
                readonly property bool selected: swatchesRoot.currentValue.toUpperCase() === modelData.toUpperCase()

                width: Theme.settingsSwatchSize + 4
                height: Theme.settingsSwatchSize + 4
                activeFocusOnTab: swatchesRoot.enabled

                Keys.onSpacePressed: swatchesRoot.activated(swatchItem.modelData)
                Keys.onReturnPressed: swatchesRoot.activated(swatchItem.modelData)

                Rectangle {
                    visible: swatchItem.selected || swatchItem.activeFocus
                    anchors.fill: parent
                    radius: width / 2
                    antialiasing: true
                    color: "transparent"
                    border.width: 2
                    border.color: swatchItem.activeFocus ? Theme.focusRing : Theme.textPrimary
                }

                Rectangle {
                    anchors.centerIn: parent
                    width: Theme.settingsSwatchSize
                    height: Theme.settingsSwatchSize
                    radius: width / 2
                    antialiasing: true
                    color: swatchItem.modelData
                    border.width: 1
                    border.color: (Theme.dark && swatchesRoot.showClearSwatch)
                        ? Qt.rgba(1, 1, 1, 0.26)
                        : Theme.inkA(0.20)
                }

                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: swatchesRoot.enabled
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        swatchesRoot.customEditorOpen = false
                        swatchesRoot.activated(swatchItem.modelData)
                    }
                }
            }
        }

        // + Custom button
        Item {
            id: customBtn
            width: Theme.settingsSwatchSize + 4
            height: Theme.settingsSwatchSize + 4
            activeFocusOnTab: swatchesRoot.enabled

            Keys.onSpacePressed: toggleCustom()
            Keys.onReturnPressed: toggleCustom()

            function toggleCustom() {
                swatchesRoot.customEditorOpen = !swatchesRoot.customEditorOpen
                if (swatchesRoot.customEditorOpen)
                    hexField.focusAndEdit(swatchesRoot.currentValue)
            }

            Rectangle {
                visible: swatchesRoot.isCustomHexSelected || swatchesRoot.customEditorOpen || customBtn.activeFocus
                anchors.fill: parent
                radius: width / 2
                color: "transparent"
                border.width: 2
                border.color: customBtn.activeFocus ? Theme.focusRing : Theme.textPrimary
            }

            Rectangle {
                anchors.centerIn: parent
                width: Theme.settingsSwatchSize
                height: Theme.settingsSwatchSize
                radius: width / 2
                color: swatchesRoot.isCustomHexSelected
                    ? swatchesRoot.currentValue
                    : (customMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                border.width: 1
                border.color: Theme.inkA(0.24)

                Text {
                    anchors.centerIn: parent
                    text: "+"
                    color: swatchesRoot.isCustomHexSelected ? Theme.accentText : Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            ToolTip.visible: customMouse.containsMouse
            ToolTip.delay: 400
            ToolTip.text: qsTr("Custom color")

            MouseArea {
                id: customMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: swatchesRoot.enabled
                cursorShape: Qt.PointingHandCursor
                onClicked: customBtn.toggleCustom()
            }
        }
    }

    HexColorField {
        id: hexField
        visible: swatchesRoot.customEditorOpen
        currentHex: /^#[0-9A-Fa-f]{6}$/.test(swatchesRoot.currentValue) ? swatchesRoot.currentValue.toUpperCase() : ""
        onHexCommitted: function(hex) {
            swatchesRoot.activated(hex)
            swatchesRoot.customEditorOpen = false
        }
        onCancelled: swatchesRoot.customEditorOpen = false
    }
}
