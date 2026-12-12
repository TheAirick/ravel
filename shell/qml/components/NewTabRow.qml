import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// "+ New Tab" row with right-hand Today Menu chevron (§2.9).
// Works identically in top position (below SectionDivider), inline bottom footer, and sticky footer.
Rectangle {
    id: newTabRow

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

    // 12px "+" glyph centered on the favicon column (§2.9)
    Text {
        x: Theme.rowPadL
        width: Theme.favicon
        anchors.verticalCenter: parent.verticalCenter
        horizontalAlignment: Text.AlignHCenter
        text: "+"
        color: newTabRow.rowHovered ? Theme.inkA(0.80) : Theme.inkA(0.55)
        font.family: Theme.fontFamily
        font.pixelSize: Theme.newTabGlyphSize + 2
        font.weight: Theme.fontWeightMedium
        font.hintingPreference: Font.PreferNoHinting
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

        Shape {
            anchors.centerIn: parent
            width: 10
            height: 10

            ShapePath {
                strokeWidth: 1.4
                strokeColor: chevronMouse.containsMouse ? Theme.inkA(0.80) : Theme.inkA(0.35)
                fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin
                capStyle: ShapePath.RoundCap
                startX: 1.8; startY: 3.4
                PathLine { x: 5.0; y: 6.8 }
                PathLine { x: 8.2; y: 3.4 }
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
