import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Brief top-center frosted dark-glass pill shown when entering HTML5 fullscreen (RAV-24).
// `enabled: false` ensures it never intercepts pointer or scroll input over fullscreen video.
Item {
    id: toastRoot

    property bool showing: false
    readonly property string message: qsTr("Press Esc to exit full screen")
    readonly property int autoDismissMs: 2500

    function showToast() {
        showing = true
        autoDismissTimer.restart()
    }

    function dismiss() {
        autoDismissTimer.stop()
        showing = false
    }

    enabled: false
    anchors.horizontalCenter: parent ? parent.horizontalCenter : undefined
    anchors.top: parent ? parent.top : undefined
    anchors.topMargin: 20
    z: 210

    width: contentRow.implicitWidth + 28
    height: 36
    visible: showing || toastOpacityAnim.running
    opacity: showing ? 1.0 : 0.0

    // RAV-53 item 13: fade 100 ms emil in, 120 ms leaveCurve out (Reduced: fade only, Off: instant);
    // the pill drops in from above on Motion.springPop.
    Behavior on opacity {
        enabled: Motion.fadesAllowed
        OpacityAnimator {
            id: toastOpacityAnim
            duration: toastRoot.showing ? Motion.toastFadeIn : Motion.toastLeave
            easing.type: Easing.BezierSpline
            easing.bezierCurve: toastRoot.showing ? Motion.emilEaseOut : Motion.leaveCurve
        }
    }

    ToastSpring {
        id: toastSpring
        objectName: "fullscreenToastSpring"
        target: toastCard
        // Anchored at the top, so it arrives from above.
        riseY: -Motion.toastRiseY
    }

    Connections {
        target: toastRoot
        function onShowingChanged() {
            if (toastRoot.showing)
                toastSpring.arrive()
            else
                toastSpring.depart()
        }
    }

    Timer {
        id: autoDismissTimer
        objectName: "fullscreenExitToastTimer"
        interval: toastRoot.autoDismissMs
        repeat: false
        onTriggered: toastRoot.showing = false
    }

    Item {
        id: toastCard
        objectName: "fullscreenToastCard"
        width: toastRoot.width
        height: toastRoot.height

        SoftShadow {
            objectName: "fullscreenToastSoftShadow"
            anchors.fill: parent
            radius: toastRoot.height / 2
            blurSigma: 10.0
            spread: 22.0
            offsetY: 6.0
            shadowColor: Qt.rgba(0, 0, 0, 0.45)
            active: toastRoot.visible
        }

        FrostedBackdrop {
            objectName: "fullscreenToastBackdrop"
            anchors.fill: parent
            sourceItem: Window.window ? Window.window.popoverBackdropSource : null
            active: toastRoot.visible
            sourceOffsetX: toastRoot.x + toastCard.x
            sourceOffsetY: toastRoot.y + toastCard.y
            radius: toastRoot.height / 2
            tintColor: Qt.rgba(0.08, 0.09, 0.12, 0.78)
            opaqueFallbackColor: Qt.rgba(0.08, 0.09, 0.12, 0.92)
            // Keep contrast guard off on the always-dark media pill over fullscreen video (§3.7).
            guardAlpha: tintColor.a
            workspaceTint: "transparent"
            borderColor: Qt.rgba(1.0, 1.0, 1.0, 0.16)
            borderWidth: Theme.borderWidth
        }

        RowLayout {
            id: contentRow
            anchors.centerIn: parent
            spacing: 6

            Text {
                text: qsTr("Press")
                color: Qt.rgba(0.94, 0.96, 0.99, 0.92)
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            Rectangle {
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: keyLabel.implicitWidth + 10
                implicitHeight: 20
                radius: 5
                color: Qt.rgba(1.0, 1.0, 1.0, 0.14)
                border.width: 1
                border.color: Qt.rgba(1.0, 1.0, 1.0, 0.24)

                Text {
                    id: keyLabel
                    anchors.centerIn: parent
                    text: qsTr("Esc")
                    color: Qt.rgba(1.0, 1.0, 1.0, 0.98)
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall - 1
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }
            }

            Text {
                text: qsTr("to exit full screen")
                color: Qt.rgba(0.94, 0.96, 0.99, 0.92)
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }
        }
    }
}
