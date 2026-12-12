import QtQuick
import Ravel.Shell

// Visual floating proxy following the pointer during sidebar drag-and-drop (§3.6).
// Renders at α0.92, scale 1.02, with silky analytic Gaussian drop shadow (zero FBO).
Item {
    id: ghost

    property bool active: false
    property string title: ""
    property string faviconSource: ""
    property bool tileMode: false
    property real pointerX: 0
    property real pointerY: 0

    visible: active
    width: tileMode ? 94 : 210
    height: tileMode ? Theme.tileH : Theme.rowH
    x: Math.round(pointerX - width * 0.5)
    y: Math.round(pointerY - height * 0.5)
    z: 200
    opacity: 0.92
    scale: 1.02
    enabled: false

    SoftShadow {
        objectName: "dragGhostSoftShadow"
        anchors.fill: parent
        radius: ghost.tileMode ? Theme.radiusControl : Theme.radiusRow
        blurSigma: 10.0
        spread: 24.0
        offsetY: 6.0
        active: ghost.active
    }

    Rectangle {
        anchors.fill: parent
        radius: ghost.tileMode ? Theme.radiusControl : Theme.radiusRow
        color: Theme.popover
        border.width: Theme.borderWidth
        border.color: Theme.strokeStrong

        Item {
            anchors.centerIn: ghost.tileMode ? parent : undefined
            x: ghost.tileMode ? Math.round((parent.width - width) * 0.5) : Theme.rowPadL
            anchors.verticalCenter: parent.verticalCenter
            width: Theme.favicon
            height: Theme.favicon

            Image {
                id: ghostImg
                anchors.fill: parent
                source: ghost.faviconSource
                asynchronous: true
                cache: true
                smooth: true
                sourceSize: Qt.size(32, 32)
                fillMode: Image.PreserveAspectFit
                visible: status === Image.Ready
            }

            Rectangle {
                anchors.fill: parent
                radius: 4
                color: Theme.fillMuted
                visible: ghostImg.status !== Image.Ready

                Text {
                    anchors.centerIn: parent
                    text: ghost.title.length > 0 ? ghost.title.charAt(0).toUpperCase() : "R"
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall - 1
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }
            }
        }

        FadeText {
            visible: !ghost.tileMode
            x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
            width: Math.max(0, parent.width - x - Theme.rowPadL)
            height: parent.height
            text: ghost.title.length > 0 ? ghost.title : qsTr("Tab")
            color: Theme.textPrimary
            fontPixelSize: Theme.fontBody
            fontWeight: Theme.fontWeightMedium
        }
    }
}
