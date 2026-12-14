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
                    required property bool agentBusy
                    required property bool needsAttention

                    readonly property bool hasIcon: icon.length > 0
                    readonly property bool showAgentIndicator: RavelConfig.automationEnabled && !isActive && (agentBusy || needsAttention)
                    readonly property bool showAttention: RavelConfig.automationEnabled && !isActive && needsAttention
                    readonly property bool showBusyOnly: RavelConfig.automationEnabled && !isActive && agentBusy && !needsAttention
                    readonly property color agentColor: showAttention ? Theme.agentAttention : Theme.agentTint(accent)

                    Accessible.role: Accessible.Button
                    Accessible.name: spaceBtn.name
                        + (spaceBtn.agentBusy ? qsTr(", assistant working") : "")
                        + (spaceBtn.needsAttention ? qsTr(", needs you") : "")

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

                    // Icon-space background assistant badge (5x5 at top-right of 24x24 pill; RAV-42 §5.1)
                    Item {
                        anchors.fill: parent
                        opacity: spaceBtn.showAgentIndicator ? 1.0 : 0.0
                        Behavior on opacity {
                            OpacityAnimator { duration: Motion.quick }
                        }

                        Rectangle {
                            id: spaceAgentBadge
                            objectName: "spaceAgentBadge_" + spaceBtn.index
                            visible: spaceBtn.hasIcon && spaceBtn.showAgentIndicator
                            x: 17
                            y: 3
                            width: 5
                            height: 5
                            radius: 2.5
                            color: spaceBtn.agentColor
                            opacity: spaceBtn.showAttention ? 1.0 : (Motion.reducedMotion ? 0.35 : 0.55)

                            SequentialAnimation on opacity {
                                loops: Animation.Infinite
                                running: spaceBtn.hasIcon && spaceBtn.showBusyOnly && !Motion.reducedMotion
                                NumberAnimation { from: 0.15; to: 0.55; duration: 900; easing.type: Easing.InOutSine }
                                NumberAnimation { from: 0.55; to: 0.15; duration: 900; easing.type: Easing.InOutSine }
                            }
                        }
                    }

                    // Dot-space background assistant halo (12x12 ring centered on 6px dot; RAV-42 §5.1)
                    Item {
                        anchors.fill: parent
                        opacity: spaceBtn.showAgentIndicator ? 1.0 : 0.0
                        Behavior on opacity {
                            OpacityAnimator { duration: Motion.quick }
                        }

                        Rectangle {
                            id: spaceAgentHalo
                            objectName: "spaceAgentHalo_" + spaceBtn.index
                            visible: !spaceBtn.hasIcon && spaceBtn.showAgentIndicator
                            anchors.centerIn: parent
                            width: 12
                            height: 12
                            radius: 6
                            color: "transparent"
                            border.width: 1.5
                            border.color: spaceBtn.agentColor
                            opacity: spaceBtn.showAttention ? 0.90 : (Motion.reducedMotion ? 0.35 : 0.55)

                            SequentialAnimation on opacity {
                                loops: Animation.Infinite
                                running: !spaceBtn.hasIcon && spaceBtn.showBusyOnly && !Motion.reducedMotion
                                NumberAnimation { from: 0.15; to: 0.55; duration: 900; easing.type: Easing.InOutSine }
                                NumberAnimation { from: 0.55; to: 0.15; duration: 900; easing.type: Easing.InOutSine }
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
                            : (spaceBtn.showAgentIndicator
                                ? spaceBtn.agentColor
                                : (spaceMouse.containsMouse ? Theme.inkA(0.60) : Theme.inkA(0.35)))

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
