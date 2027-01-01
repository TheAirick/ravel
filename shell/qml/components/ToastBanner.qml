import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Non-blocking frosted-glass toast banner anchored at bottom-center (§6.2, RAV-6).
// Surfaces custom QML chrome errors, live config reload warnings, and fallback browser
// notifications with optional inline action buttons; auto-dismisses after 6 s unless told otherwise.
Item {
    id: toastRoot
    readonly property color actionAccent: visible ? Theme.workspaceAccent : Theme.accent

    property string message: ""
    property bool showing: false
    property bool suppressVisual: false
    property bool isInfo: false
    property string iconName: ""
    property string primaryActionLabel: ""
    property string secondaryActionLabel: ""
    property bool clickableBody: false
    readonly property alias glassBackground: toastGlassBg

    Accessible.role: Accessible.AlertMessage
    Accessible.name: toastRoot.message

    signal primaryActionClicked()
    signal secondaryActionClicked()
    signal bodyClicked()

    function showMessage(text) {
        showToast(text, false, "", "", "", 6000)
    }

    function showToast(text, infoMode, primaryLabel, secondaryLabel, icon, forMs) {
        if (!text || text.length === 0)
            return
        var repeat = showing && message === String(text)
        isInfo = Boolean(infoMode)
        iconName = icon ? String(icon) : ""
        primaryActionLabel = primaryLabel ? String(primaryLabel) : ""
        secondaryActionLabel = secondaryLabel ? String(secondaryLabel) : ""
        clickableBody = false
        message = text
        showing = true
        autoDismissTimer.interval = forMs || 6000
        autoDismissTimer.restart()
        // RAV-53 item 13: the same message shown again while it is up gives a little jump.
        if (repeat)
            toastSpring.jump()
    }

    function dismiss() {
        autoDismissTimer.stop()
        if (primaryActionBtn.activeFocus)
            primaryActionBtn.focus = false
        if (secondaryActionBtn.activeFocus)
            secondaryActionBtn.focus = false
        if (closeButton.activeFocus)
            closeButton.focus = false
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

    // RAV-53 item 13: opacity 100 ms emil in, 120 ms leaveCurve out; under Reduced only this fade
    // runs (capped at 150 ms), under Off nothing does.
    Behavior on opacity {
        OpacityAnimator {
            id: toastOpacityAnim
            duration: toastRoot.showing ? Motion.toastFadeIn : Motion.toastLeave
            easing.type: Easing.BezierSpline
            easing.bezierCurve: toastRoot.showing ? Motion.emilEaseOut : Motion.leaveCurve
        }
    }

    ToastSpring {
        id: toastSpring
        objectName: "toastSpring"
        target: toastCard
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
        interval: 6000
        repeat: false
        onTriggered: toastRoot.showing = false
    }

    // The card ToastSpring moves (y and scale); the root keeps its anchors and does the fade.
    // The glass and shadow follow `visible`, not `opacity`: an OpacityAnimator only writes
    // opacity back when it finishes, so gating on it would hide them for the whole fade-in.
    Item {
        id: toastCard
        objectName: "toastCard"
        width: toastRoot.width
        height: toastRoot.height

        GlassBackground {
            id: toastGlassBg
            objectName: "toastBannerGlassBackground"
            anchors.fill: parent
            size: "card"
            active: toastRoot.visible
            sourceOffsetX: toastRoot.x + toastCard.x
            sourceOffsetY: toastRoot.y + toastCard.y
        }

        Item {
            anchors.fill: parent

            MouseArea {
                id: toastBodyMouse
                objectName: "toastBodyClickArea"
                anchors.fill: parent
                enabled: toastRoot.clickableBody && toastRoot.showing
                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: {
                    toastRoot.bodyClicked()
                    toastRoot.dismiss()
                }
            }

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
                    name: toastRoot.iconName.length > 0 ? toastRoot.iconName : IconSet.check
                    opticalSize: 16
                    color: toastRoot.isInfo ? toastRoot.actionAccent : Theme.danger
                    Layout.alignment: Qt.AlignVCenter
                }

                Rectangle {
                    visible: toastRoot.iconName.length === 0
                    width: 8
                    height: 8
                    radius: 4
                    color: toastRoot.isInfo ? toastRoot.actionAccent : Theme.danger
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
                    activeFocusOnTab: visible && toastRoot.showing
                    Accessible.role: Accessible.Button
                    Accessible.name: toastRoot.primaryActionLabel
                    Accessible.onPressAction: primaryActionBtn.trigger()
                    Layout.preferredWidth: primaryActionText.implicitWidth + 14
                    Layout.preferredHeight: 24
                    Layout.alignment: Qt.AlignVCenter
                    radius: Theme.radiusClose + 1
                    color: primaryActionMouse.containsMouse
                        ? Theme.withA(toastRoot.actionAccent, 0.24)
                        : Theme.withA(toastRoot.actionAccent, 0.14)
                    border.width: primaryActionBtn.activeFocus ? 2 : 0
                    border.color: Theme.focusRing

                    function trigger() {
                        toastRoot.primaryActionClicked()
                        toastRoot.dismiss()
                    }

                    Keys.onReturnPressed: function(event) { if (!event.isAutoRepeat) { trigger(); event.accepted = true } }
                    Keys.onEnterPressed: function(event) { if (!event.isAutoRepeat) { trigger(); event.accepted = true } }
                    Keys.onSpacePressed: function(event) { if (!event.isAutoRepeat) { trigger(); event.accepted = true } }
                    Keys.onEscapePressed: function(event) { toastRoot.dismiss(); event.accepted = true }

                    Text {
                        id: primaryActionText
                        anchors.centerIn: parent
                        textFormat: Text.PlainText
                        text: toastRoot.primaryActionLabel
                        color: toastRoot.actionAccent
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
                        onClicked: primaryActionBtn.trigger()
                    }
                }

                Rectangle {
                    id: secondaryActionBtn
                    objectName: "toastSecondaryActionButton"
                    visible: toastRoot.secondaryActionLabel.length > 0
                    activeFocusOnTab: visible && toastRoot.showing
                    Accessible.role: Accessible.Button
                    Accessible.name: toastRoot.secondaryActionLabel
                    Accessible.onPressAction: secondaryActionBtn.trigger()
                    Layout.preferredWidth: secondaryActionText.implicitWidth + 14
                    Layout.preferredHeight: 24
                    Layout.alignment: Qt.AlignVCenter
                    radius: Theme.radiusClose + 1
                    color: secondaryActionMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted
                    border.width: secondaryActionBtn.activeFocus ? 2 : 0
                    border.color: Theme.focusRing

                    function trigger() {
                        toastRoot.secondaryActionClicked()
                        toastRoot.dismiss()
                    }

                    Keys.onReturnPressed: function(event) { if (!event.isAutoRepeat) { trigger(); event.accepted = true } }
                    Keys.onEnterPressed: function(event) { if (!event.isAutoRepeat) { trigger(); event.accepted = true } }
                    Keys.onSpacePressed: function(event) { if (!event.isAutoRepeat) { trigger(); event.accepted = true } }
                    Keys.onEscapePressed: function(event) { toastRoot.dismiss(); event.accepted = true }

                    Text {
                        id: secondaryActionText
                        anchors.centerIn: parent
                        textFormat: Text.PlainText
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
                        onClicked: secondaryActionBtn.trigger()
                    }
                }

                Rectangle {
                    id: closeButton
                    objectName: "chromeToastCloseButton"
                    activeFocusOnTab: visible && toastRoot.showing
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Dismiss notification")
                    Accessible.onPressAction: toastRoot.dismiss()
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22
                    Layout.alignment: Qt.AlignVCenter
                    radius: Theme.radiusClose
                    color: closeMouse.containsMouse ? Theme.fillButtonHover : "transparent"
                    border.width: closeButton.activeFocus ? 2 : 0
                    border.color: Theme.focusRing

                    Keys.onReturnPressed: function(event) { if (!event.isAutoRepeat) { toastRoot.dismiss(); event.accepted = true } }
                    Keys.onEnterPressed: function(event) { if (!event.isAutoRepeat) { toastRoot.dismiss(); event.accepted = true } }
                    Keys.onSpacePressed: function(event) { if (!event.isAutoRepeat) { toastRoot.dismiss(); event.accepted = true } }
                    Keys.onEscapePressed: function(event) { toastRoot.dismiss(); event.accepted = true }

                    WonderIcon {
                        anchors.centerIn: parent
                        name: IconSet.close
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
}
