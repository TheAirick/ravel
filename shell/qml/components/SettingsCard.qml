import QtQuick
import Ravel.Shell
import "SettingsIndex.js" as SettingsIndex

// Grouped card container with sentence-case section label above a rounded card (§2.4).
Column {
    id: cardRoot

    property string groupTitle: ""
    default property alias contentData: cardColumn.data

    // RAV-51 / RAV-84: "you landed here" highlight when a search jump targets a card or block inside it.
    readonly property alias hitOpacity: hitOverlay.hitOpacity
    readonly property bool highlighted: hitOverlay.highlighted

    function flashHighlight() {
        hitOverlay.flash()
    }

    function fadeHighlight() {
        hitOverlay.fade()
    }

    function focusControl() {
        var target = SettingsIndex.firstFocusable(cardColumn)
        if (target) {
            target.forceActiveFocus()
            return true
        }
        cardRoot.forceActiveFocus()
        return true
    }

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

        SettingsHitHighlight {
            id: hitOverlay
            objectName: "settingsCardHitHighlight"
            anchors.fill: parent
            z: 1
            cornerRadius: cardSurface.radius
        }

        Column {
            id: cardColumn
            width: parent.width
            spacing: 0
        }
    }
}
