import QtQuick
import Ravel.Shell

// Grouped card container with sentence-case section label above a rounded card (§2.4).
Column {
    id: cardRoot

    property string groupTitle: ""
    default property alias contentData: cardColumn.data

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupLabelGap

    // Group label: 12/600 textTertiary at x = 14, 6 px above the card (RAV-51 §4.1).
    Text {
        objectName: "settingsCardGroupLabel"
        visible: cardRoot.groupTitle.length > 0
        width: parent.width
        leftPadding: 14
        rightPadding: 14
        text: cardRoot.groupTitle
        textFormat: Text.PlainText
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.settingsGroupLabelSize
        font.weight: Theme.fontWeightSemiBold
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
        // No clip (keeps scene-graph batching); first/last rows round their own fills (§4.1).
        clip: false

        Column {
            id: cardColumn
            width: parent.width
            spacing: 0
        }
    }
}
