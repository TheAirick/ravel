import QtQuick
import Ravel.Shell

// Two-click "Reset <page>" link under a Settings page (RAV-33 §2.6, shared by RAV-51 pages).
Item {
    id: footer

    property string label: ""
    property string category: ""
    property bool enabledState: true
    property bool confirmReset: false

    Timer { id: resetDelay; interval: 500 }
    onVisibleChanged: confirmReset = false
    onCategoryChanged: confirmReset = false

    signal resetTriggered()

    width: parent ? parent.width : 0
    height: 28

    Timer {
        id: confirmTimer
        interval: 3000
        repeat: false
        onTriggered: footer.confirmReset = false
    }

    Text {
        objectName: "settingsResetFooter_" + footer.category
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        text: footer.confirmReset ? qsTr("Click again to reset") : footer.label
        color: footer.confirmReset
            ? Theme.danger
            : (resetMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary)
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall + 1
        font.weight: Theme.fontWeightMedium
        font.hintingPreference: Font.PreferNoHinting
        opacity: footer.enabledState ? 1.0 : 0.45

        MouseArea {
            id: resetMouse
            anchors.fill: parent
            hoverEnabled: true
            enabled: footer.enabledState
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                if (resetDelay.running)
                    return
                if (footer.confirmReset) {
                    confirmTimer.stop()
                    footer.confirmReset = false
                    footer.resetTriggered()
                    RavelConfig.resetCategory(footer.category)
                } else {
                    footer.confirmReset = true
                    resetDelay.restart()
                    confirmTimer.restart()
                }
            }
        }
    }
}
