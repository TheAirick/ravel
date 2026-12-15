import QtQuick
import Ravel.Shell

// 4-tile App Icon picker for Settings -> Appearance (RAV-13).
Item {
    id: pickerRoot

    property string currentValue: "carbon"

    signal activated(string value)

    function activate(val) {
        activated(String(val))
    }

    readonly property var variants: [
        { value: "carbon", label: qsTr("Carbon"), note: qsTr("Default") },
        { value: "vapor", label: qsTr("Vapor"), note: qsTr("Cut-out") },
        { value: "slate", label: qsTr("Slate"), note: qsTr("Aero") },
        { value: "indigo", label: qsTr("Indigo"), note: qsTr("Platinum") }
    ]

    readonly property int selectedIndex: {
        for (var i = 0; i < variants.length; ++i) {
            if (variants[i].value === currentValue)
                return i
        }
        return 0
    }

    readonly property real innerWidth: Math.max(0, width - Theme.settingsRowPadX * 2)
    readonly property int columns: innerWidth >= (4 * 76 + 3 * 12) ? 4 : 2
    readonly property real tileWidth: Math.max(76, Math.min(112, Math.floor((innerWidth - (columns - 1) * 12) / columns)))

    function moveSelection(nextIndex) {
        if (!enabled || variants.length === 0)
            return
        var clamped = Math.max(0, Math.min(variants.length - 1, nextIndex))
        activated(variants[clamped].value)
    }

    implicitHeight: tileFlow.implicitHeight + Theme.settingsRowPadY * 2
    height: implicitHeight
    activeFocusOnTab: enabled && visible
    opacity: enabled ? 1.0 : 0.45

    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("App Icon")

    Keys.onLeftPressed: function(event) {
        moveSelection(selectedIndex - 1)
        event.accepted = true
    }
    Keys.onRightPressed: function(event) {
        moveSelection(selectedIndex + 1)
        event.accepted = true
    }
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Home) {
            moveSelection(0)
            event.accepted = true
        } else if (event.key === Qt.Key_End) {
            moveSelection(variants.length - 1)
            event.accepted = true
        }
    }
    Keys.onSpacePressed: function(event) {
        moveSelection(selectedIndex)
        event.accepted = true
    }
    Keys.onReturnPressed: function(event) {
        moveSelection(selectedIndex)
        event.accepted = true
    }

    Flow {
        id: tileFlow
        x: Theme.settingsRowPadX
        y: Theme.settingsRowPadY
        width: pickerRoot.innerWidth
        spacing: 12

        Repeater {
            model: pickerRoot.variants

            delegate: Rectangle {
                id: iconTile
                required property var modelData
                required property int index

                readonly property bool isSelected: pickerRoot.currentValue === String(modelData.value)
                readonly property bool showFocusRing: pickerRoot.activeFocus && isSelected

                objectName: "appIconTile_" + String(modelData.value)
                width: pickerRoot.tileWidth
                implicitHeight: tileCol.implicitHeight + 20
                height: implicitHeight
                radius: Theme.radiusControl
                color: (tileMouse.containsMouse && pickerRoot.enabled) ? Theme.fillHover : Theme.fillMuted
                border.width: (isSelected || showFocusRing) ? 2 : 1
                border.color: showFocusRing
                    ? Theme.focusRing
                    : (isSelected ? Theme.accent : Theme.stroke)

                Behavior on border.color {
                    ColorAnimation {
                        duration: Motion.fast
                    }
                }

                Accessible.role: Accessible.RadioButton
                Accessible.name: String(modelData.label) + ", " + String(modelData.note)
                Accessible.checked: isSelected

                // Selected check badge
                Rectangle {
                    visible: iconTile.isSelected
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.topMargin: 6
                    anchors.rightMargin: 6
                    width: 18
                    height: 18
                    radius: 9
                    color: Theme.accent

                    WonderIcon {
                        anchors.centerIn: parent
                        name: "check"
                        opticalSize: 12
                        color: Theme.accentText
                    }
                }

                Column {
                    id: tileCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    spacing: 4

                    Image {
                        objectName: "appIconTileImage_" + String(iconTile.modelData.value)
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 56
                        height: 56
                        source: AppIconManager.previewSource(String(iconTile.modelData.value))
                        sourceSize: Qt.size(112, 112)
                        fillMode: Image.PreserveAspectFit
                        mipmap: true
                        smooth: true
                    }

                    Text {
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        text: String(iconTile.modelData.label)
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: iconTile.isSelected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    Text {
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        text: String(iconTile.modelData.note)
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }
                }

                MouseArea {
                    id: tileMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: pickerRoot.enabled
                    cursorShape: Qt.PointingHandCursor
                    onClicked: pickerRoot.activated(String(iconTile.modelData.value))
                }
            }
        }
    }
}
