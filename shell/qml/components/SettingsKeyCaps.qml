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
            implicitWidth: Math.max(22, capLabel.implicitWidth + 10)
            width: implicitWidth
            height: 20
            radius: 5
            color: Theme.fillMuted
            border.width: 1
            border.color: Theme.inkA(0.10)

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
