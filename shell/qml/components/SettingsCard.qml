import QtQuick
import Ravel.Shell

// Grouped card container with sentence-case section label above a rounded card (§2.4).
Column {
    id: cardRoot

    property string groupTitle: ""
    default property alias contentData: cardColumn.data

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupLabelGap

    Text {
        visible: cardRoot.groupTitle.length > 0
        width: parent.width
        leftPadding: 2
        text: cardRoot.groupTitle
        textFormat: Text.PlainText
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: Theme.fontWeightSemiBold
        font.letterSpacing: 0.3
        font.hintingPreference: Font.PreferNoHinting
        elide: Text.ElideRight
    }

    Rectangle {
        id: cardSurface
        objectName: "settingsCardSurface"
        width: parent.width
        implicitHeight: cardColumn.implicitHeight
        height: implicitHeight
        radius: Theme.settingsCardRadius
        color: Theme.settingsCardFill
        border.width: 1
        border.color: Theme.settingsCardStroke
        clip: true

        Column {
            id: cardColumn
            width: parent.width
            spacing: 0
        }
    }
}
