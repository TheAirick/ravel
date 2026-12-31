import QtQuick
import Ravel.Shell

// Shared circular (i) explanation button for Settings rows, Site Controls, and cards.
// Shows its RavelToolTip on hover, click (pinned until dismissed), and keyboard focus
// (Tab-reachable, Enter/Space toggles, Esc closes).
Rectangle {
    id: root

    property string text: ""
    property string accessibleName: qsTr("More information")
    property int buttonSize: 20
    property int iconSize: 13
    property bool pinnedOpen: false
    property bool _focusDismissed: false
    property bool _hoverDismissed: false
    property bool _syncingPopup: false
    readonly property bool tipOpen: visible && text.length > 0
        && (pinnedOpen || (hoverArea.containsMouse && !_hoverDismissed) || (activeFocus && !_focusDismissed))

    function openPinned(): void {
        root._focusDismissed = false
        root._hoverDismissed = false
        root.pinnedOpen = true
        root.syncTooltip()
    }

    function closeTip(): void {
        root.pinnedOpen = false
        root._focusDismissed = true
        root._hoverDismissed = true
        root.syncTooltip()
    }

    function toggleTip(): void {
        if (root.tipOpen)
            root.closeTip()
        else
            root.openPinned()
    }

    function syncTooltip(): void {
        root._syncingPopup = true
        if (root.tipOpen) {
            infoTooltip.open()
        } else if (infoTooltip.visible || infoTooltip.opened) {
            infoTooltip.close()
        }
        root._syncingPopup = false
    }

    implicitWidth: buttonSize
    implicitHeight: buttonSize
    width: buttonSize
    height: buttonSize
    radius: width / 2
    visible: text.length > 0
    activeFocusOnTab: visible && enabled && text.length > 0
    color: (hoverArea.pressed || root.pinnedOpen)
        ? Theme.fillStrong
        : (hoverArea.containsMouse ? Theme.fillMuted : "transparent")
    border.width: root.activeFocus ? 1.5 : 0
    border.color: Theme.focusRing

    Accessible.role: Accessible.Button
    Accessible.name: root.accessibleName
    Accessible.description: root.text
    Accessible.pressed: root.pinnedOpen

    Behavior on color {
        enabled: !Motion.reducedMotion
        ColorAnimation {
            duration: hoverArea.containsMouse ? Motion.hoverIn : Motion.hoverOut
            easing.type: Easing.OutCubic
        }
    }

    onTipOpenChanged: root.syncTooltip()

    onActiveFocusChanged: {
        if (!activeFocus) {
            root.pinnedOpen = false
            root._focusDismissed = false
            root.syncTooltip()
        }
    }

    onVisibleChanged: {
        if (!visible) {
            root.pinnedOpen = false
            root._focusDismissed = false
            root._hoverDismissed = false
            root.syncTooltip()
        }
    }

    Component.onCompleted: Qt.callLater(root.syncTooltip)
    Component.onDestruction: infoTooltip.close()

    Keys.onReturnPressed: function(event) {
        root.toggleTip()
        event.accepted = true
    }
    Keys.onEnterPressed: function(event) {
        root.toggleTip()
        event.accepted = true
    }
    Keys.onSpacePressed: function(event) {
        root.toggleTip()
        event.accepted = true
    }
    Keys.onEscapePressed: function(event) {
        if (root.tipOpen) {
            root.closeTip()
            event.accepted = true
        } else {
            event.accepted = false
        }
    }

    WonderIcon {
        anchors.centerIn: parent
        name: "info"
        opticalSize: root.iconSize
        color: (hoverArea.containsMouse || root.activeFocus || root.pinnedOpen)
            ? Theme.textPrimary
            : Theme.textTertiary
    }

    MouseArea {
        id: hoverArea
        anchors.fill: parent
        hoverEnabled: true
        enabled: root.visible && root.enabled
        cursorShape: Qt.PointingHandCursor
        onEntered: root._hoverDismissed = false
        onExited: root._hoverDismissed = false
        onClicked: function(mouse) {
            mouse.accepted = true
            if (root.pinnedOpen) {
                root.closeTip()
            } else {
                root.openPinned()
                root.forceActiveFocus(Qt.MouseFocusReason)
            }
        }
    }

    RavelToolTip {
        id: infoTooltip
        objectName: "infoTipPopup"
        // An explanation can be the only place a permission boundary is described.
        readonly property bool showFullText: true
        text: root.text
        timeout: 0
        onAboutToHide: {
            if (root._syncingPopup || !root.tipOpen)
                return
            root.pinnedOpen = false
            if (root.activeFocus)
                root._focusDismissed = true
            if (hoverArea.containsMouse)
                root._hoverDismissed = true
        }
    }
}
