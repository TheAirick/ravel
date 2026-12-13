import QtQuick
import Ravel.Shell

// Header save-status pill (§2.5): dot + config.toml status + click menu.
Item {
    id: statusRoot

    property var tabManager: null
    property bool copiedPathFeedback: false

    readonly property string stateKey: RavelConfig.saveState
    readonly property string pillLabel: {
        if (copiedPathFeedback)
            return qsTr("Path copied")
        if (stateKey === "saved")
            return qsTr("Saved \u2713")
        if (stateKey === "session-only")
            return qsTr("Not saved")
        if (stateKey === "blocked" || stateKey === "error")
            return qsTr("Can't save")
        return qsTr("config.toml")
    }
    readonly property color dotColor: {
        if (stateKey === "session-only")
            return "#E0AF68"
        if (stateKey === "blocked" || stateKey === "error")
            return Theme.danger
        return Theme.workspaceAccent
    }

    implicitWidth: pillRect.implicitWidth
    implicitHeight: 24
    width: implicitWidth
    height: 24

    Timer {
        id: copyFeedbackTimer
        interval: 1400
        repeat: false
        onTriggered: statusRoot.copiedPathFeedback = false
    }

    Rectangle {
        id: pillRect
        anchors.fill: parent
        implicitWidth: pillRow.implicitWidth + 16
        height: 24
        radius: 12
        color: pillMouse.containsMouse || statusMenu.visible ? Theme.fillStrong : Theme.fillMuted
        border.width: 1
        border.color: pillRect.activeFocus ? Theme.focusRing : Theme.stroke
        activeFocusOnTab: true

        Keys.onSpacePressed: statusRoot.openMenu()
        Keys.onReturnPressed: statusRoot.openMenu()

        Row {
            id: pillRow
            anchors.centerIn: parent
            spacing: 6

            Rectangle {
                id: statusDot
                width: 6
                height: 6
                radius: 3
                anchors.verticalCenter: parent.verticalCenter
                color: statusRoot.dotColor

                SequentialAnimation on opacity {
                    running: statusRoot.stateKey === "pending" && Motion.scale > 0
                    loops: Animation.Infinite
                    NumberAnimation { to: 0.35; duration: 450; easing.type: Easing.InOutSine }
                    NumberAnimation { to: 1.0; duration: 450; easing.type: Easing.InOutSine }
                    onRunningChanged: {
                        if (!running)
                            statusDot.opacity = 1.0
                    }
                }
            }

            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: statusRoot.pillLabel
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }

            WonderIcon {
                anchors.verticalCenter: parent.verticalCenter
                name: "chevron-down"
                opticalSize: 16
                color: Theme.textSecondary
                rotation: statusMenu.visible ? 180 : 0

                Behavior on rotation {
                    RotationAnimator {
                        duration: Motion.base
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeInOutCurve
                    }
                }
            }
        }

        MouseArea {
            id: pillMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: statusRoot.openMenu()
        }
    }

    function openMenu() {
        var items = [
            { id: "open-config", label: qsTr("Open config.toml") },
            { id: "copy-path", label: qsTr("Copy path") }
        ]
        if (RavelConfig.themeFilePath.length > 0)
            items.push({ id: "open-theme", label: qsTr("Open theme file") })
        statusMenu.menuItems = items
        statusMenu.openAt(pillRect, 0, pillRect.height + 4)
    }

    PopoverCard {
        id: statusMenu
        objectName: "settingsSaveStatusMenu"
        onMenuItemTriggered: function(actionId) {
            if (actionId === "open-config") {
                RavelConfig.openConfigFile()
            } else if (actionId === "copy-path") {
                var p = RavelConfig.configFilePath.length > 0
                    ? RavelConfig.configFilePath
                    : RavelConfig.configFileDisplayPath
                if (statusRoot.tabManager && statusRoot.tabManager.copyTextToClipboard(p)) {
                    statusRoot.copiedPathFeedback = true
                    copyFeedbackTimer.restart()
                }
            } else if (actionId === "open-theme") {
                RavelConfig.openThemeFile()
            }
        }
    }
}
