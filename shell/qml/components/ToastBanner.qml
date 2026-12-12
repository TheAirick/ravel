import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Non-blocking dark-glass fallback toast banner anchored at bottom-center (§6.2).
// Surfaces custom QML chrome compilation errors without blocking browsing; auto-dismisses after 6 s.
Item {
    id: toastRoot

    property string message: ""
    property bool showing: false
    property bool suppressVisual: false

    function showMessage(text) {
        if (!text || text.length === 0)
            return
        message = text
        showing = true
        autoDismissTimer.restart()
    }

    function dismiss() {
        autoDismissTimer.stop()
        showing = false
    }

    anchors.horizontalCenter: parent ? parent.horizontalCenter : undefined
    anchors.bottom: parent ? parent.bottom : undefined
    anchors.bottomMargin: 16
    z: 200

    width: Math.min(540, parent ? Math.max(240, parent.width - 32) : 540)
    height: cardRow.implicitHeight + 18
    visible: !suppressVisual && (showing || toastOpacityAnim.running)
    opacity: showing ? 1.0 : 0.0

    Behavior on opacity {
        OpacityAnimator {
            id: toastOpacityAnim
            duration: toastRoot.showing ? Motion.quick : Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: toastRoot.showing ? Motion.easeOutCurve : Motion.easeInCurve
        }
    }

    Timer {
        id: autoDismissTimer
        interval: 6000
        repeat: false
        onTriggered: toastRoot.showing = false
    }

    SoftShadow {
        objectName: "toastBannerSoftShadow"
        anchors.fill: parent
        radius: Theme.radiusControl
        blurSigma: 12.0
        spread: 28.0
        offsetY: 6.0
        active: toastRoot.visible && toastRoot.opacity > 0.01
    }

    FrostedBackdrop {
        anchors.fill: parent
        sourceItem: Window.window ? Window.window.popoverBackdropSource : null
        active: toastRoot.visible && toastRoot.opacity > 0.01
        sourceOffsetX: toastRoot.x
        sourceOffsetY: toastRoot.y
        radius: Theme.radiusControl
        borderWidth: Theme.borderWidth
    }

    Item {
        anchors.fill: parent

        RowLayout {
            id: cardRow
            anchors.fill: parent
            anchors.leftMargin: 12
            anchors.rightMargin: 8
            anchors.topMargin: 9
            anchors.bottomMargin: 9
            spacing: 10

            Rectangle {
                width: 8
                height: 8
                radius: 4
                color: Theme.danger
                Layout.alignment: Qt.AlignVCenter
            }

            Text {
                id: toastText
                objectName: "chromeToastText"
                Layout.fillWidth: true
                text: toastRoot.message
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody - 1
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
            }

            Rectangle {
                id: closeButton
                objectName: "chromeToastCloseButton"
                Layout.preferredWidth: 22
                Layout.preferredHeight: 22
                Layout.alignment: Qt.AlignVCenter
                radius: Theme.radiusClose
                color: closeMouse.containsMouse ? Theme.fillButtonHover : "transparent"

                Text {
                    anchors.centerIn: parent
                    text: "\u00D7"
                    color: closeMouse.containsMouse ? Theme.textPrimary : Theme.iconMuted
                    font.family: Theme.fontFamily
                    font.pixelSize: 13
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: closeMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: toastRoot.dismiss()
                }
            }
        }
    }
}
