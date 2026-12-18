import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Shared calm (i) info button opening a small positioned PopoverCard explanation (§Settings, RAV-67).
Item {
    id: infoRoot

    property string infoTitle: ""
    property string infoText: ""
    property string accessibleLabel: qsTr("More information")
    property Item clampContainer: null

    readonly property alias popupOpen: infoPopup.visible
    readonly property bool hoveredOrOpen: hoverHandler.hovered || infoPopup.visible

    property bool _arrowBelow: true
    property real _arrowLocalX: 16

    implicitWidth: 18
    implicitHeight: 18
    width: 18
    height: 18
    activeFocusOnTab: visible && enabled

    Accessible.role: Accessible.Button
    Accessible.name: accessibleLabel
    Accessible.description: infoText

    function paragraphs() {
        var raw = String(infoRoot.infoText || "").trim()
        if (raw.length === 0)
            return []
        return raw.split(/\n\s*\n/)
    }

    function resolveOverlayParent() {
        var overlay = Overlay.overlay
        if (!overlay && Window.window && Window.window.contentItem)
            overlay = Window.window.contentItem
        if (!overlay) {
            var cur = infoRoot
            while (cur && cur.parent)
                cur = cur.parent
            overlay = cur
        }
        return overlay
    }

    function repositionPopup() {
        var overlay = infoPopup.parent || resolveOverlayParent()
        var refW = overlay ? overlay.width : (Window.window ? Window.window.width : 1024)
        var refH = overlay ? overlay.height : (Window.window ? Window.window.height : 768)
        var boundsMinX = 12
        var boundsMaxX = Math.max(12, refW - 12)
        var boundsMinY = 12
        var boundsMaxY = Math.max(12, refH - 12)

        if (overlay && infoRoot.clampContainer) {
            var ctl = infoRoot.clampContainer.mapToItem(overlay, 0, 0)
            boundsMinX = Math.max(12, ctl.x + 8)
            boundsMaxX = Math.min(refW - 12, ctl.x + infoRoot.clampContainer.width - 8)
            boundsMinY = Math.max(12, ctl.y + 8)
            boundsMaxY = Math.min(refH - 12, ctl.y + infoRoot.clampContainer.height - 8)
        }

        var maxAvailW = Math.max(220, boundsMaxX - boundsMinX)
        var popW = Math.min(372, maxAvailW)
        infoPopup.width = popW

        var pt = overlay ? infoRoot.mapToItem(overlay, 0, 0) : Qt.point(100, 100)
        var btnCenterX = pt.x + infoRoot.width * 0.5
        var popX = Math.round(btnCenterX - 28)
        if (popX + popW > boundsMaxX)
            popX = Math.round(boundsMaxX - popW)
        if (popX < boundsMinX)
            popX = Math.round(boundsMinX)

        var popH = infoCol.implicitHeight + 26
        var spaceAbove = pt.y - boundsMinY
        var spaceBelow = boundsMaxY - (pt.y + infoRoot.height)
        var placeAbove = (spaceAbove >= popH + 10) || (spaceAbove > spaceBelow && spaceBelow < popH + 10)

        var popY = placeAbove
            ? Math.max(boundsMinY, Math.round(pt.y - popH - 10))
            : Math.min(Math.max(boundsMinY, boundsMaxY - popH), Math.round(pt.y + infoRoot.height + 10))

        infoRoot._arrowBelow = placeAbove
        infoRoot._arrowLocalX = Math.max(14, Math.min(popW - 26, Math.round(btnCenterX - popX - 6)))
        infoPopup.x = popX
        infoPopup.y = popY
    }

    function openInfo() {
        if (String(infoRoot.infoText || "").trim().length === 0)
            return
        var overlay = resolveOverlayParent()
        if (overlay && infoPopup.parent !== overlay)
            infoPopup.parent = overlay
        repositionPopup()
        infoPopup.open()
        Qt.callLater(repositionPopup)
    }

    function closeInfo() {
        if (infoPopup.visible)
            infoPopup.close()
    }

    function toggleInfo() {
        if (infoPopup.visible)
            closeInfo()
        else
            openInfo()
    }

    HoverHandler {
        id: hoverHandler
    }

    Rectangle {
        anchors.fill: parent
        radius: 9
        color: infoRoot.hoveredOrOpen ? Theme.inkA(0.10) : "transparent"
        border.width: infoRoot.activeFocus ? 1.5 : 0
        border.color: infoRoot.activeFocus ? Theme.focusRing : "transparent"

        WonderIcon {
            anchors.centerIn: parent
            name: "info"
            opticalSize: 14
            color: infoRoot.hoveredOrOpen ? Theme.iconPrimary : Theme.iconSecondary
        }
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: infoRoot.toggleInfo()
    }

    Keys.onReturnPressed: function(event) {
        infoRoot.toggleInfo()
        event.accepted = true
    }
    Keys.onEnterPressed: function(event) {
        infoRoot.toggleInfo()
        event.accepted = true
    }
    Keys.onSpacePressed: function(event) {
        infoRoot.toggleInfo()
        event.accepted = true
    }

    Popup {
        id: infoPopup
        objectName: infoRoot.objectName.length > 0 ? (infoRoot.objectName + "_popup") : "settingsInfoPopup"
        parent: Overlay.overlay
        modal: false
        focus: true
        padding: 0
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        enter: Transition {
            NumberAnimation {
                property: "opacity"
                from: 0.0
                to: 1.0
                duration: Motion.fade(Motion.fast)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
        exit: Transition {
            NumberAnimation {
                property: "opacity"
                from: 1.0
                to: 0.0
                duration: Motion.fade(Motion.fast)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }

        background: Item {
            SoftShadow {
                anchors.fill: parent
                radius: 12
                blurSigma: 14.0
                spread: 26.0
                offsetY: 8.0
                active: infoPopup.visible
            }

            Rectangle {
                anchors.fill: parent
                radius: 12
                color: Theme.popover
                border.width: 1
                border.color: Theme.popoverStroke
            }

            Rectangle {
                width: 12
                height: 12
                x: infoRoot._arrowLocalX
                y: infoRoot._arrowBelow ? (parent.height - 6) : -6
                rotation: 45
                color: Theme.popover
                border.width: 1
                border.color: Theme.popoverStroke
                visible: parent.width > 40
            }

            // Mask inner half of rotated arrow border so card interior stays clean
            Rectangle {
                anchors.fill: parent
                anchors.margins: 1
                radius: 11
                color: Theme.popover
            }
        }

        contentItem: Item {
            implicitWidth: infoPopup.width
            implicitHeight: infoCol.implicitHeight + 26

            Column {
                id: infoCol
                x: 13
                y: 13
                width: Math.max(160, infoPopup.width - 26)
                spacing: 7

                Text {
                    visible: infoRoot.infoTitle.length > 0
                    width: parent.width
                    text: infoRoot.infoTitle
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Repeater {
                    model: infoRoot.paragraphs()
                    delegate: Text {
                        required property string modelData
                        width: infoCol.width
                        text: modelData
                        textFormat: Text.PlainText
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 0.5
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                        wrapMode: Text.WordWrap
                        lineHeight: 1.35
                    }
                }
            }
        }
    }
}
