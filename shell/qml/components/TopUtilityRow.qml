import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Top utility row inside the sidebar (§2.3):
// [window controls if left] [▤ toggle] · drag spacer · [‹ Back] [› Forward] [↻ Reload/Stop] [window controls if right]
Item {
    id: utilityRow

    property bool canGoBack: false
    property bool canGoForward: false
    property bool isLoading: false
    property bool sidebarCollapsed: false
    property string windowControlsSide: RavelConfig.effectiveWindowControls
    property var targetWindow: null

    signal toggleSidebar()
    signal back()
    signal forward()
    signal reload()
    signal stop()

    implicitHeight: Theme.utilityRowH
    height: Theme.utilityRowH

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.utilityRowInsetX
        anchors.rightMargin: Theme.utilityRowInsetX
        spacing: 0

        WindowControls {
            visible: utilityRow.windowControlsSide === "left"
            targetWindow: utilityRow.targetWindow
            reverseOrder: true
            Layout.alignment: Qt.AlignVCenter
            Layout.rightMargin: Theme.windowControlGroupGap
        }

        IconButton {
            id: sidebarToggleBtn
            objectName: "sidebarToggleButton"
            Layout.alignment: Qt.AlignVCenter
            tooltipText: utilityRow.sidebarCollapsed ? qsTr("Pin Sidebar") : qsTr("Hide Sidebar")
            onClicked: utilityRow.toggleSidebar()

            AnimatedSidebarIcon {
                id: sidebarToggleIcon
                objectName: "sidebarToggleButtonIcon"
                side: RavelConfig.sidebarSide
                collapsed: utilityRow.sidebarCollapsed
                hovered: sidebarToggleBtn.hovered
                pressed: sidebarToggleBtn.pressed
                color: sidebarToggleBtn.resolvedIconColor
            }
        }

        // Window drag + double-click maximize spacer (§1.3)
        Item {
            id: dragSpacer
            Layout.fillWidth: true
            Layout.fillHeight: true

            DragHandler {
                target: null
                onActiveChanged: {
                    if (active && utilityRow.targetWindow)
                        utilityRow.targetWindow.startSystemMove()
                }
            }

            TapHandler {
                onDoubleTapped: {
                    if (!utilityRow.targetWindow)
                        return
                    if (utilityRow.targetWindow.visibility === Window.Maximized)
                        utilityRow.targetWindow.showNormal()
                    else
                        utilityRow.targetWindow.showMaximized()
                }
            }
        }

        Row {
            Layout.alignment: Qt.AlignVCenter
            spacing: Theme.utilityBtnGap

            IconButton {
                id: backBtn
                objectName: "backButton"
                enabled: utilityRow.canGoBack
                tooltipText: qsTr("Back")
                onClicked: {
                    backBtnIcon.impulse()
                    utilityRow.back()
                }

                AnimatedNavArrow {
                    id: backBtnIcon
                    objectName: "backButtonIcon"
                    direction: "back"
                    enabled: backBtn.enabled
                    hovered: backBtn.hovered
                    pressed: backBtn.pressed
                    color: backBtn.resolvedIconColor
                }
            }

            IconButton {
                id: forwardBtn
                objectName: "forwardButton"
                enabled: utilityRow.canGoForward
                tooltipText: qsTr("Forward")
                onClicked: {
                    forwardBtnIcon.impulse()
                    utilityRow.forward()
                }

                AnimatedNavArrow {
                    id: forwardBtnIcon
                    objectName: "forwardButtonIcon"
                    direction: "forward"
                    enabled: forwardBtn.enabled
                    hovered: forwardBtn.hovered
                    pressed: forwardBtn.pressed
                    color: forwardBtn.resolvedIconColor
                }
            }

            IconButton {
                id: reloadBtn
                objectName: "reloadButton"
                tooltipText: utilityRow.isLoading ? qsTr("Stop") : qsTr("Reload")
                onClicked: {
                    if (utilityRow.isLoading) {
                        utilityRow.stop()
                    } else {
                        reloadBtnIcon.impulse()
                        utilityRow.reload()
                    }
                }

                AnimatedReloadIcon {
                    id: reloadBtnIcon
                    objectName: "reloadButtonIcon"
                    loading: utilityRow.isLoading
                    hovered: reloadBtn.hovered
                    pressed: reloadBtn.pressed
                    color: reloadBtn.resolvedIconColor
                }
            }
        }

        WindowControls {
            visible: utilityRow.windowControlsSide === "right"
            targetWindow: utilityRow.targetWindow
            reverseOrder: false
            Layout.alignment: Qt.AlignVCenter
            Layout.leftMargin: Theme.windowControlGroupGap
        }
    }
}
