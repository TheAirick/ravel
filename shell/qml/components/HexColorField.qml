import QtQuick
import Ravel.Shell

// Inline hex RGB color input (#RRGGBB) used by SettingsSwatches (+ Custom, §2.5).
Rectangle {
    id: fieldRoot

    property string currentHex: ""
    property bool invalidState: false

    signal hexCommitted(string hex)
    signal cancelled()

    function focusAndEdit(initial) {
        invalidState = false
        hexInput.text = (initial && /^#[0-9A-Fa-f]{6}$/.test(initial)) ? initial.toUpperCase() : "#"
        hexInput.forceActiveFocus()
        hexInput.selectAll()
    }

    function commitValue() {
        var v = hexInput.text.trim().toUpperCase()
        if (/^#[0-9A-Fa-f]{6}$/.test(v)) {
            invalidState = false
            hexCommitted(v)
        } else {
            invalidState = true
        }
    }

    implicitWidth: 96
    implicitHeight: 26
    width: 96
    height: 26
    radius: 6
    color: Theme.fillMuted
    border.width: (hexInput.activeFocus || invalidState) ? 1.5 : 1
    border.color: invalidState
        ? Theme.danger
        : (hexInput.activeFocus ? Theme.focusRing : Theme.stroke)

    Text {
        visible: hexInput.text.length === 0
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 8
        text: "#7AA2F7"
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall + 1
        font.hintingPreference: Font.PreferNoHinting
    }

    TextInput {
        id: hexInput
        anchors.fill: parent
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        verticalAlignment: TextInput.AlignVCenter
        color: Theme.textPrimary
        selectionColor: Theme.workspaceAccent
        selectedTextColor: Theme.accentText
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall + 1
        font.hintingPreference: Font.PreferNoHinting
        maximumLength: 7
        selectByMouse: true
        clip: true
        text: fieldRoot.currentHex

        onTextEdited: fieldRoot.invalidState = false
        onAccepted: fieldRoot.commitValue()
        onEditingFinished: {
            if (!activeFocus && text.trim().length > 0 && text.trim() !== "#")
                fieldRoot.commitValue()
        }
        Keys.onEscapePressed: {
            fieldRoot.invalidState = false
            text = fieldRoot.currentHex
            fieldRoot.cancelled()
        }
    }
}
