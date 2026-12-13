import QtQuick
import Ravel.Shell

// Visual floating proxy following the pointer during sidebar drag-and-drop (§3.6, RAV-29).
// Renders at α0.92, scale 1.02, with silky analytic Gaussian drop shadow (zero FBO).
// Smoothly morphs into a compact 32x32 favicon chip when hovering a drag-to-split target (Image #7).
Item {
    id: ghost

    property bool active: false
    property string title: ""
    property string faviconSource: ""
    property bool tileMode: false
    property bool chipMode: false
    property real pointerX: 0
    property real pointerY: 0

    readonly property int targetWidth: chipMode ? 32 : (tileMode ? 94 : 210)
    readonly property int targetHeight: chipMode ? 32 : (tileMode ? Theme.tileH : Theme.rowH)
    readonly property int targetRadius: chipMode ? 8 : (tileMode ? Theme.radiusControl : Theme.radiusRow)

    visible: active
    width: targetWidth
    height: targetHeight
    x: Math.round(pointerX - width * 0.5)
    y: Math.round(pointerY - height * 0.5)
    z: 200
    opacity: 0.92
    scale: 1.02
    enabled: false

    Behavior on width {
        enabled: ghost.active && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    Behavior on height {
        enabled: ghost.active && Motion.scale > 0.0
        NumberAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    SoftShadow {
        objectName: "dragGhostSoftShadow"
        anchors.fill: parent
        radius: ghost.targetRadius
        blurSigma: ghost.chipMode ? 8.0 : 10.0
        spread: ghost.chipMode ? 18.0 : 24.0
        offsetY: ghost.chipMode ? 4.0 : 6.0
        active: ghost.active
    }

    Rectangle {
        id: ghostPill
        objectName: "dragGhostPill"
        anchors.fill: parent
        radius: ghost.targetRadius
        color: Theme.popover
        border.width: Theme.borderWidth
        border.color: ghost.chipMode ? Theme.inkA(0.22) : Theme.strokeStrong

        Behavior on radius {
            enabled: ghost.active && Motion.scale > 0.0
            NumberAnimation {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Behavior on border.color {
            enabled: ghost.active && Motion.scale > 0.0
            ColorAnimation {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Item {
            id: ghostFaviconBox
            objectName: "dragGhostFavicon"
            x: (ghost.chipMode || ghost.tileMode)
                ? Math.round((parent.width - width) * 0.5)
                : Theme.rowPadL
            anchors.verticalCenter: parent.verticalCenter
            width: ghost.chipMode ? 18 : Theme.favicon
            height: ghost.chipMode ? 18 : Theme.favicon

            Behavior on width {
                enabled: ghost.active && Motion.scale > 0.0
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            Behavior on height {
                enabled: ghost.active && Motion.scale > 0.0
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            Image {
                id: ghostImg
                anchors.fill: parent
                source: ghost.faviconSource
                asynchronous: true
                cache: true
                smooth: true
                sourceSize: Qt.size(36, 36)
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
            id: ghostTitle
            objectName: "dragGhostTitle"
            visible: !ghost.tileMode && !ghost.chipMode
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
