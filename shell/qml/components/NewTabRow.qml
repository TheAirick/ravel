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

    // RAV-53 item 2: held down with the left button (the Today menu chevron has its own button).
    readonly property bool pressVisual: newTabMouse.pressed

    height: Theme.rowH
    radius: Theme.radiusRow
    // Pressed fill shows the press in every motion mode (Reduced and Off don't scale).
    color: pressVisual ? Theme.inkA(0.08) : (rowHovered ? Theme.fillHover : "transparent")

    // Presses on a spring; the new tab still opens on the click (release), since nothing is
    // there to switch to on the press.
    PressSpring {
        id: newTabSpring
        target: newTabRow
        pressed: newTabRow.pressVisual
        pressedScale: Motion.pressScaleRow
    }

    Behavior on color {
        ColorAnimation {
            duration: newTabRow.rowHovered ? Motion.hoverIn : Motion.hoverOut
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    HoverHandler {
        id: rowHover
        enabled: !newTabRow.pooled
    }

    // Reused by SidebarList's ListView (RAV-53 step 0): come back at rest. While pooled its mouse
    // areas are off, so a press held when it left lets go instead of clicking later.
    property bool pooled: false
    visible: !pooled
    ListView.onPooled: newTabRow.pooled = true
    ListView.onReused: {
        newTabSpring.rest()
        newTabRow.pooled = false
    }

    MouseArea {
        id: newTabMouse
        // Off while the row waits in the list's pool (RAV-53 step 0): a pooled row stays in the scene
        // and must not catch presses. A press it already held keeps its grab, so the handlers ignore
        // it too: letting go after a Space switch must not click whatever tab the row showed.
        enabled: !newTabRow.pooled
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            if (newTabRow.pooled)
                return
            newTabRow.newTabRequested()
        }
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
            enabled: !newTabRow.pooled
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                if (newTabRow.pooled)
                    return
                newTabRow.todayMenuRequested(chevronBtn.x, chevronBtn.y + chevronBtn.height + 4, newTabRow)
            }
        }
    }
}
