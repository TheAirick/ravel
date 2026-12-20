import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Interactive dashed divider between Pinned and Today sections (§2.8 & Erik's Ardia hover bar).
// At rest: crisp 1px dashed line (or subtle "› Pinned (N)" cue when Pinned is collapsed).
// On hover: reveals "⌄ Pinned" on the left, dynamic middle dashed span, and "Tidy | Clear" on the right.
Item {
    id: dividerRow

    property bool pinnedCollapsed: false
    property int pinnedCount: 0
    property int todayCount: 0
    property bool pooled: false

    visible: !pooled
    ListView.onPooled: dividerRow.pooled = true
    ListView.onReused: dividerRow.pooled = false

    signal togglePinnedCollapsed()
    signal tidyToday()
    signal clearToday()

    readonly property bool isHovered: dividerHover.hovered
        || pinnedMouse.containsMouse
        || tidyMouse.containsMouse
        || clearMouse.containsMouse
    readonly property bool showLeftControl: isHovered || pinnedCollapsed
    readonly property bool showRightControls: isHovered

    readonly property real dashLeftX: showLeftControl
        ? Math.round(leftControl.x + leftControl.width + 7)
        : Theme.rowPadL
    readonly property real dashRightX: showRightControls
        ? Math.round(rightControls.x - 7)
        : Math.round(width - Theme.rowPadL)
    readonly property real dashWidth: Math.max(0, dashRightX - dashLeftX)

    height: Theme.dividerBlockH

    HoverHandler {
        id: dividerHover
        enabled: !dividerRow.pooled
    }

    // Left control: "⌄ Pinned" (flips to "› Pinned (N)" when collapsed)
    Item {
        id: leftControl
        objectName: "dividerPinnedToggle"
        x: Theme.rowPadL
        anchors.verticalCenter: parent.verticalCenter
        width: pinnedRowLayout.implicitWidth
        height: parent.height
        opacity: dividerRow.showLeftControl ? (dividerRow.isHovered ? 1.0 : 0.78) : 0.0
        visible: dividerRow.showLeftControl || opacity > 0.001

        Behavior on opacity {
            NumberAnimation {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Row {
            id: pinnedRowLayout
            anchors.verticalCenter: parent.verticalCenter
            spacing: 4

            Item {
                width: 9
                height: 9
                anchors.verticalCenter: parent.verticalCenter
                rotation: dividerRow.pinnedCollapsed ? 0 : 90

                Behavior on rotation {
                    RotationAnimator {
                        duration: Motion.base
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.easeInOutCurve
                    }
                }

                WonderIcon {
                    anchors.centerIn: parent
                    name: "chevron-right"
                    opticalSize: 16
                    color: pinnedMouse.containsMouse ? Theme.textPrimary : Theme.iconSecondary
                }
            }

            Text {
                objectName: "sectionDividerPinnedLabel"
                anchors.verticalCenter: parent.verticalCenter
                text: (dividerRow.pinnedCollapsed && dividerRow.pinnedCount > 0)
                    ? qsTr("Pinned (%1)").arg(dividerRow.pinnedCount)
                    : qsTr("Pinned")
                color: pinnedMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        MouseArea {
            id: pinnedMouse
            objectName: "dividerPinnedMouse"
            anchors.fill: parent
            enabled: !dividerRow.pooled && dividerRow.showLeftControl
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: dividerRow.togglePinnedCollapsed()
        }
    }

    // Middle dashed 1px line (dash 2 / gap 3, ink α0.16, dynamically spanning gap, §2.8)
    Shape {
        id: dashedLine
        x: dividerRow.dashLeftX
        width: dividerRow.dashWidth
        height: 2
        anchors.verticalCenter: parent.verticalCenter
        visible: dividerRow.dashWidth >= 10

        ShapePath {
            strokeWidth: 1
            strokeColor: Theme.inkA(0.16)
            fillColor: "transparent"
            strokeStyle: ShapePath.DashLine
            dashPattern: [2, 3]
            startX: 0
            startY: 1
            PathLine {
                x: dashedLine.width
                y: 1
            }
        }
    }

    // Right controls: "Tidy | ↓ Clear" (reveals smoothly on hover)
    Row {
        id: rightControls
        anchors.right: parent.right
        anchors.rightMargin: Theme.rowPadL
        anchors.verticalCenter: parent.verticalCenter
        spacing: 6
        opacity: dividerRow.showRightControls ? 1.0 : 0.0
        visible: dividerRow.showRightControls || opacity > 0.001

        Behavior on opacity {
            NumberAnimation {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        // Tidy button (sparkle/broom glyph + "Tidy")
        Item {
            objectName: "dividerTidyButton"
            width: tidyRow.implicitWidth
            height: dividerRow.height

            Row {
                id: tidyRow
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3

                // Monochrome 4-point sparkle / tidy glyph
                AnimatedSparkleIcon {
                    id: tidySparkleIcon
                    objectName: "dividerTidyButtonIcon"
                    anchors.verticalCenter: parent.verticalCenter
                    hovered: tidyMouse.containsMouse
                    pressed: tidyMouse.pressed
                    color: tidyMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Tidy")
                    color: tidyMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            MouseArea {
                id: tidyMouse
                anchors.fill: parent
                enabled: !dividerRow.pooled && dividerRow.showRightControls
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    tidySparkleIcon.impulse()
                    dividerRow.tidyToday()
                }
            }
        }

        // Subtle vertical separator "|"
        Rectangle {
            width: 1
            height: 10
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.inkA(0.16)
        }

        // Clear button (down-arrow glyph + "Clear")
        Item {
            objectName: "dividerClearButton"
            width: clearRow.implicitWidth
            height: dividerRow.height

            Row {
                id: clearRow
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3

                AnimatedDropArrow {
                    id: clearDropIcon
                    objectName: "dividerClearButtonIcon"
                    anchors.verticalCenter: parent.verticalCenter
                    hovered: clearMouse.containsMouse
                    pressed: clearMouse.pressed
                    color: clearMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Clear")
                    color: clearMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            MouseArea {
                id: clearMouse
                anchors.fill: parent
                enabled: !dividerRow.pooled && dividerRow.showRightControls
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: dividerRow.clearToday()
            }
        }
    }
}
