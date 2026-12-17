import QtQuick
import Ravel.Shell

// RAV-62 §4.2: the Space chip on a media card. "● Test": 18 px pill, ink α0.07 fill, the Space's
// 6 px dot and its name (elided at Theme.mediaChipMaxW). Compact: the dot alone in an 18 px circle.
Rectangle {
    id: chip
    objectName: "mediaSpaceChip"

    property string spaceName: ""
    property color accent: Theme.workspaceAccent
    property bool compact: false

    readonly property real fullWidth: Math.min(Theme.mediaChipMaxW,
        6 + Theme.mediaChipDot + 4 + Math.ceil(nameText.implicitWidth) + 7)

    implicitWidth: compact ? Theme.mediaChipH : fullWidth
    implicitHeight: Theme.mediaChipH
    width: implicitWidth
    height: implicitHeight
    radius: height / 2
    color: Theme.inkA(Theme.mediaChipFill)

    Accessible.role: Accessible.StaticText
    Accessible.name: spaceName

    Rectangle {
        id: dot
        objectName: "mediaSpaceChipDot"
        width: Theme.mediaChipDot
        height: Theme.mediaChipDot
        radius: width / 2
        x: chip.compact ? (chip.width - width) / 2 : 6
        anchors.verticalCenter: parent.verticalCenter
        color: chip.accent
    }

    Text {
        id: nameText
        objectName: "mediaSpaceChipName"
        visible: !chip.compact
        x: dot.x + dot.width + 4
        width: Math.max(0, chip.width - x - 7)
        anchors.verticalCenter: parent.verticalCenter
        text: chip.spaceName
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: Theme.textSecondary
        font.family: Theme.fontFamily
        font.pixelSize: 10
        font.weight: Theme.fontWeightSemiBold
        font.hintingPreference: Font.PreferNoHinting
    }
}
