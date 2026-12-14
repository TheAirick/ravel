import QtQuick
import Ravel.Shell

// "+ New Tab" row with right-hand Today Menu chevron (§2.9).
// Works identically in top position (below SectionDivider), inline bottom footer, and sticky footer.
Rectangle {
    id: newTabRow

    property bool todayMenuOpen: false

    signal newTabRequested()
    signal todayMenuRequested(real localX, real localY, Item anchorItem)

    readonly property bool rowHovered: rowHover.hovered || chevronMouse.containsMouse

    height: Theme.rowH
    radius: Theme.radiusRow
    color: rowHovered ? Theme.fillHover : "transparent"

    Behavior on color {
        ColorAnimation {
            duration: newTabRow.rowHovered ? Motion.hoverIn : Motion.hoverOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    HoverHandler {
        id: rowHover
    }

    MouseArea {
        id: newTabMouse
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: newTabRow.newTabRequested()
    }

    // 18px Lucide "+" glyph centered on the 16px favicon column (§2.9, RAV-34 §4.1)
    WonderIcon {
        x: Theme.rowPadL - 1
        anchors.verticalCenter: parent.verticalCenter
        name: "plus"
        opticalSize: 18
        color: newTabRow.rowHovered ? Theme.iconPrimary : Theme.iconSecondary
    }

    // "New Tab" label (13px / 500, §2.9)
    Text {
        x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
        anchors.verticalCenter: parent.verticalCenter
        text: qsTr("New Tab")
        color: newTabRow.rowHovered ? Theme.inkA(0.80) : Theme.inkA(0.50)
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody
        font.weight: Theme.fontWeightMedium
        font.hintingPreference: Font.PreferNoHinting
    }

    // Right-hand "⌄" button opening the Today Menu PopoverCard (§2.9)
    Rectangle {
        id: chevronBtn
        objectName: "todayMenuButton"
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        radius: Theme.radiusClose
        anchors.right: parent.right
        anchors.rightMargin: Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        color: chevronMouse.containsMouse ? Theme.inkA(0.08) : "transparent"

        WonderIcon {
            anchors.centerIn: parent
            name: "chevron-down"
            opticalSize: 16
            color: (chevronMouse.containsMouse || newTabRow.todayMenuOpen) ? Theme.iconPrimary : Theme.iconSecondary
            rotation: newTabRow.todayMenuOpen ? 180 : 0

            Behavior on rotation {
                RotationAnimator {
                    duration: Motion.base
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeInOutCurve
                }
            }
        }

        MouseArea {
            id: chevronMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: newTabRow.todayMenuRequested(chevronBtn.x, chevronBtn.y + chevronBtn.height + 4, newTabRow)
        }
    }
}
