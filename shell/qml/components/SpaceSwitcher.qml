import QtQuick
import Ravel.Shell

// Centered Workspace / Space switcher strip (§4.3).
// Renders icon Spaces (14px glyph in 24x24 button) and dot Spaces (6px dot morphing to 16x6 active pill
// in workspaceAccent over Motion.quick), with horizontal overflow scrolling.
Item {
    id: switcher

    property var tabManager: null

    readonly property int count: workspacesModel.count

    signal editWorkspaceRequested(string workspaceId, string name, string icon, color accent, Item anchorItem)

    implicitHeight: 24

    WorkspacesModel {
        id: workspacesModel
        objectName: "workspacesModel"
        tabManager: switcher.tabManager
    }

    Flickable {
        id: scrollHost
        anchors.fill: parent
        contentWidth: Math.max(width, rowLayout.implicitWidth)
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Row {
            id: rowLayout
            height: parent.height
            x: Math.max(0, Math.round((scrollHost.width - implicitWidth) * 0.5))
            spacing: 4

            Repeater {
                model: workspacesModel

                delegate: Item {
                    id: spaceBtn
                    objectName: "spaceItem_" + index

                    required property int index
                    required property string workspaceId
                    required property string name
                    required property string icon
                    required property color accent
                    required property bool isActive
                    required property int tabCount

                    readonly property bool hasIcon: icon.length > 0

                    width: hasIcon ? 24 : (isActive ? 22 : 14)
                    height: 24
                    anchors.verticalCenter: parent.verticalCenter

                    Behavior on width {
                        NumberAnimation {
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
                        }
                    }

                    // Icon-space pill background (§4.3)
                    Rectangle {
                        visible: spaceBtn.hasIcon
                        anchors.fill: parent
                        radius: 6
                        color: spaceBtn.isActive
                            ? Theme.inkA(0.10)
                            : (spaceMouse.containsMouse ? Theme.inkA(0.06) : "transparent")
                    }

                    Text {
                        visible: spaceBtn.hasIcon
                        anchors.centerIn: parent
                        text: spaceBtn.icon
                        color: Theme.textPrimary
                        opacity: spaceBtn.isActive ? 1.0 : (spaceMouse.containsMouse ? 0.75 : 0.45)
                        font.family: Theme.fontFamily
                        font.pixelSize: 14
                        font.hintingPreference: Font.PreferNoHinting

                        Behavior on opacity {
                            OpacityAnimator {
                                duration: Motion.fast
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }
                    }

                    // Dot-space indicator: 6px dot -> 16x6 pill in workspaceAccent (§4.3)
                    Rectangle {
                        visible: !spaceBtn.hasIcon
                        anchors.centerIn: parent
                        width: spaceBtn.isActive ? 16 : 6
                        height: 6
                        radius: 3
                        color: spaceBtn.isActive
                            ? spaceBtn.accent
                            : (spaceMouse.containsMouse ? Theme.inkA(0.60) : Theme.inkA(0.35))

                        Behavior on width {
                            NumberAnimation {
                                duration: Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Behavior on color {
                            ColorAnimation {
                                duration: Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }
                    }

                    MouseArea {
                        id: spaceMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        cursorShape: Qt.PointingHandCursor
                        onClicked: function(mouse) {
                            if (mouse.button === Qt.RightButton) {
                                switcher.editWorkspaceRequested(
                                    spaceBtn.workspaceId,
                                    spaceBtn.name,
                                    spaceBtn.icon,
                                    spaceBtn.accent,
                                    spaceBtn)
                            } else if (switcher.tabManager) {
                                switcher.tabManager.switchWorkspace(spaceBtn.workspaceId)
                            }
                        }
                    }
                }
            }
        }
    }
}
