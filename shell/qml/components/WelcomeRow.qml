import QtQuick
import Ravel.Shell

// RAV-182: a choice with an icon, a name and what it means.
WelcomeOption {
    id: row

    property string iconName: ""
    property string detail: ""

    width: parent ? parent.width : 0
    implicitHeight: Math.max(58, words.implicitHeight + 18)
    Accessible.description: detail

    contentItem: Item {
        WonderIcon {
            id: glyph
            x: 14
            anchors.verticalCenter: parent.verticalCenter
            name: row.iconName
            opticalSize: 18
            color: Theme.textSecondary
        }
        Column {
            id: words
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: glyph.right
            anchors.right: tick.left
            anchors.margins: 13
            Text {
                width: parent.width
                text: row.text
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: 13
                font.weight: 550
                font.hintingPreference: Font.PreferNoHinting
                lineHeight: 1.2
            }
            Text {
                width: parent.width
                text: row.detail
                visible: text.length > 0
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: 12
                font.hintingPreference: Font.PreferNoHinting
                lineHeight: 1.15
            }
        }
        WonderIcon {
            id: tick
            anchors.right: parent.right
            anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            name: "check"
            opticalSize: 16
            color: Theme.textPrimary
            opacity: row.chosen ? 1 : 0
        }
    }
}
