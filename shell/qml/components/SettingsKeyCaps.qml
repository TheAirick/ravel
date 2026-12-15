import QtQuick
import Ravel.Shell

// Renders a shortcut sequence as individual key caps (e.g. "Ctrl+Alt+Left" -> [Ctrl] [Alt] [←], §2.5).
Row {
    id: capsRoot

    property string sequence: ""

    readonly property var tokens: parseTokens(sequence)

    function parseTokens(seq) {
        if (!seq || seq.length === 0)
            return []
        var parts = []
        var cur = ""
        for (var i = 0; i < seq.length; ++i) {
            var ch = seq.charAt(i)
            if (ch === "+" && cur.length > 0) {
                parts.push(formatCap(cur.trim()))
                cur = ""
            } else {
                cur += ch
            }
        }
        if (cur.trim().length > 0)
            parts.push(formatCap(cur.trim()))
        return parts
    }

    function formatCap(tok) {
        var lower = tok.toLowerCase()
        if (lower === "left")
            return "\u2190"
        if (lower === "right")
            return "\u2192"
        if (lower === "up")
            return "\u2191"
        if (lower === "down")
            return "\u2193"
        if (lower === "escape" || lower === "esc")
            return "Esc"
        if (lower === "return" || lower === "enter")
            return "\u21B5"
        if (lower === "backtab")
            return "Tab"
        return tok
    }

    spacing: 3

    Repeater {
        model: capsRoot.tokens

        delegate: Rectangle {
            id: capBadge
            objectName: "settingsKeyCapBadge"
            required property string modelData
            implicitWidth: Math.max(20, capLabel.implicitWidth + 12)
            width: implicitWidth
            height: 20
            radius: 5
            color: Theme.inkA(0.09)
            border.width: 1
            border.color: Theme.inkA(0.10)

            // 1 px bottom inner edge so caps read as keys (RAV-51 §4.3).
            Rectangle {
                objectName: "settingsKeyCapEdge"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.leftMargin: 2
                anchors.rightMargin: 2
                anchors.bottomMargin: 1
                height: 1
                color: Theme.inkA(0.06)
            }

            Text {
                id: capLabel
                objectName: "settingsKeyCapLabel"
                anchors.centerIn: parent
                text: capBadge.modelData
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }
        }
    }
}
