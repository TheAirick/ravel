import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Non-blocking frosted-glass toast banner anchored at bottom-center (§6.2, RAV-6).
// Surfaces custom QML chrome errors, live config reload warnings, and fallback browser
// notifications with optional inline action buttons; auto-dismisses after 6 s.
Item {
    id: toastRoot

    property string message: ""
    property bool showing: false
    property bool suppressVisual: false
    property bool isInfo: false
    property string iconName: ""
    property string primaryActionLabel: ""
    property string secondaryActionLabel: ""

    signal primaryActionClicked()
    signal secondaryActionClicked()

    function showMessage(text) {
        if (!text || text.length === 0)
            return
        isInfo = false
        iconName = ""
        primaryActionLabel = ""
        secondaryActionLabel = ""
        message = text
        showing = true
        autoDismissTimer.restart()
    }

    function showToast(text, infoMode, primaryLabel, secondaryLabel, icon) {
        if (!text || text.length === 0)
            return
        isInfo = Boolean(infoMode)
        iconName = icon ? String(icon) : ""
        primaryActionLabel = primaryLabel ? String(primaryLabel) : ""
        secondaryActionLabel = secondaryLabel ? String(secondaryLabel) : ""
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

    width: Math.min(580, parent ? Math.max(260, parent.width - 32) : 580)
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
            spacing: 8

            WonderIcon {
                objectName: "toastBannerIcon"
                visible: toastRoot.iconName.length > 0
                name: toastRoot.iconName.length > 0 ? toastRoot.iconName : "check"
                opticalSize: 16
                color: toastRoot.isInfo ? Theme.workspaceAccent : Theme.danger
                Layout.alignment: Qt.AlignVCenter
            }

            Rectangle {
                visible: toastRoot.iconName.length === 0
                width: 8
                height: 8
                radius: 4
                color: toastRoot.isInfo ? Theme.workspaceAccent : Theme.danger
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
                id: primaryActionBtn
                objectName: "toastPrimaryActionButton"
                visible: toastRoot.primaryActionLabel.length > 0
                Layout.preferredWidth: primaryActionText.implicitWidth + 14
                Layout.preferredHeight: 24
                Layout.alignment: Qt.AlignVCenter
                radius: Theme.radiusClose + 1
                color: primaryActionMouse.containsMouse
                    ? Theme.withA(Theme.workspaceAccent, 0.24)
                    : Theme.withA(Theme.workspaceAccent, 0.14)

                Text {
                    id: primaryActionText
                    anchors.centerIn: parent
                    text: toastRoot.primaryActionLabel
                    color: Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: primaryActionMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        toastRoot.primaryActionClicked()
                        toastRoot.dismiss()
                    }
                }
            }

            Rectangle {
                id: secondaryActionBtn
                objectName: "toastSecondaryActionButton"
                visible: toastRoot.secondaryActionLabel.length > 0
                Layout.preferredWidth: secondaryActionText.implicitWidth + 14
                Layout.preferredHeight: 24
                Layout.alignment: Qt.AlignVCenter
                radius: Theme.radiusClose + 1
                color: secondaryActionMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted

                Text {
                    id: secondaryActionText
                    anchors.centerIn: parent
                    text: toastRoot.secondaryActionLabel
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: secondaryActionMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        toastRoot.secondaryActionClicked()
                        toastRoot.dismiss()
                    }
                }
            }

            Rectangle {
                id: closeButton
                objectName: "chromeToastCloseButton"
                Layout.preferredWidth: 22
                Layout.preferredHeight: 22
                Layout.alignment: Qt.AlignVCenter
                radius: Theme.radiusClose
                color: closeMouse.containsMouse ? Theme.fillButtonHover : "transparent"

                WonderIcon {
                    anchors.centerIn: parent
                    name: "close"
                    opticalSize: 16
                    color: closeMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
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
