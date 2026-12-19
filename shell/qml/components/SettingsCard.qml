import QtQuick
import Ravel.Shell

// Grouped card container with sentence-case section label above a rounded card (§2.4).
Column {
    id: cardRoot

    property string groupTitle: ""
    default property alias contentData: cardColumn.data

    // RAV-51 / RAV-84: "you landed here" highlight when a search jump targets a card or block inside it.
    property real hitOpacity: 0.0
    readonly property bool highlighted: hitOpacity > 0.01
    property bool _hitHolding: false

    function flashHighlight() {
        hitInAnim.stop()
        hitOutAnim.stop()
        hitHoldTimer.stop()
        if (Motion.scale <= 0) {
            cardRoot.hitOpacity = 1.0
            cardRoot._hitHolding = true
            hitHoldTimer.interval = 1500
            hitHoldTimer.start()
            return
        }
        hitHoldTimer.interval = Motion.settingsHitHold
        hitInAnim.start()
    }

    function fadeHighlight() {
        cardRoot._hitHolding = false
        if (Motion.scale <= 0)
            cardRoot.hitOpacity = 0.0
        else
            hitOutAnim.start()
    }

    function isFocusableControl(k) {
        return Boolean(k && k.visible && k.enabled
            && (k.activeFocusOnTab || (k.cursorVisible !== undefined && k.readOnly === false)))
    }

    function firstFocusable(item) {
        if (!item)
            return null
        var kids = item.children
        for (var i = 0; i < kids.length; ++i) {
            var k = kids[i]
            if (!k || !k.visible)
                continue
            if (cardRoot.isFocusableControl(k))
                return k
            var deeper = cardRoot.firstFocusable(k)
            if (deeper)
                return deeper
        }
        return null
    }

    function focusControl() {
        var target = cardRoot.firstFocusable(cardColumn)
        if (target) {
            target.forceActiveFocus()
            return true
        }
        cardRoot.forceActiveFocus()
        return true
    }

    NumberAnimation {
        id: hitInAnim
        target: cardRoot
        property: "hitOpacity"
        to: 1.0
        duration: Motion.settingsHitIn
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
        onFinished: {
            cardRoot._hitHolding = true
            hitHoldTimer.start()
        }
    }

    Timer {
        id: hitHoldTimer
        repeat: false
        onTriggered: {
            if (!hitHover.hovered)
                cardRoot.fadeHighlight()
        }
    }

    NumberAnimation {
        id: hitOutAnim
        target: cardRoot
        property: "hitOpacity"
        to: 0.0
        duration: Motion.settingsHitOut
        easing.type: Easing.OutCubic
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

        HoverHandler {
            id: hitHover
            onHoveredChanged: {
                if (!hovered && cardRoot._hitHolding && !hitHoldTimer.running)
                    cardRoot.fadeHighlight()
                else if (hovered && hitOutAnim.running) {
                    hitOutAnim.stop()
                    cardRoot.hitOpacity = 1.0
                    cardRoot._hitHolding = true
                }
            }
        }

        Rectangle {
            objectName: "settingsCardHitHighlight"
            anchors.fill: parent
            z: 1
            radius: cardSurface.radius
            visible: cardRoot.hitOpacity > 0.001
            opacity: cardRoot.hitOpacity
            color: Theme.settingsHitFill
            border.width: 1
            border.color: Theme.settingsHitRim
        }

        Column {
            id: cardColumn
            width: parent.width
            spacing: 0
        }
    }
}
