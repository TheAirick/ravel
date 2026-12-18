import QtQuick
import QtQuick.Controls
import QtQuick.Shapes
import Ravel.Shell

// Faint sidebar draft row shown when New Tab / Ctrl+T enters Draft state (RAV-67).
// Purely visual placeholder in SidebarListModel (no TabEntry); folds away on Esc or navigation.
Item {
    id: draftRow
    objectName: "draftTabRow"

    property var tabManager: null
    property string rowKey: "draft"
    property int tabId: -1
    property string title: qsTr("New Tab")
    property bool isActive: true
    property real dragDisplacementY: 0.0
    property bool dragDisplacementSnap: false

    // Compatibility surface with SidebarList transitions and ActiveRowPill.
    property real listFade: 1.0
    property real listShiftX: 0.0
    property real listShiftY: 0.0
    property bool pooled: false

    readonly property int pillLeftInset: 0
    readonly property int pillRightInset: 0
    readonly property real pillX: 0
    readonly property real pillWidth: Math.max(0, width)
    readonly property real shiftY: rowShift.y
    readonly property bool isBeingDragged: false
    readonly property real travelOpacity: 1.0
    readonly property real pillOpacity: 0.50
    readonly property bool pressVisual: rowMouse.pressed && (rowMouse.pressedButtons & Qt.LeftButton)
    readonly property bool rowHovered: rowHover.hovered || closeMouse.containsMouse

    signal activeRowChanged(bool active, bool fresh)
    signal focusDraftRequested()
    signal cancelRequested()

    height: Theme.rowH
    visible: !pooled
    opacity: pooled ? 0.0 : listFade

    transform: [
        Translate {
            id: rowShift
            y: draftRow.dragDisplacementY
            Behavior on y {
                enabled: Motion.scale > 0.0 && !draftRow.pooled && !draftRow.dragDisplacementSnap
                NumberAnimation {
                    duration: Motion.gapSlide
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.outCubicCurve
                }
            }
        },
        Translate {
            x: draftRow.listShiftX
            y: draftRow.listShiftY
        }
    ]

    function resetTransientState() {
        listFade = 1.0
        listShiftX = 0.0
        listShiftY = 0.0
    }

    Component.onCompleted: {
        activeRowChanged(true, true)
    }

    Component.onDestruction: {
        if (!draftRow.pooled)
            activeRowChanged(false, false)
    }

    ListView.onPooled: {
        if (draftRow.pooled)
            return
        activeRowChanged(false, false)
        draftRow.pooled = true
        draftRow.resetTransientState()
    }

    ListView.onReused: {
        draftRow.resetTransientState()
        draftRow.pooled = false
        activeRowChanged(true, true)
    }

    HoverHandler {
        id: rowHover
        enabled: !draftRow.pooled
    }

    Item {
        anchors.fill: parent
        opacity: 0.55

        // Subtle dashed outline indicating a temporary draft row
        Shape {
            id: dashedRim
            anchors.fill: parent
            visible: width > 2 && height > 2

            ShapePath {
                fillColor: "transparent"
                strokeColor: Theme.inkA(Theme.dark ? 0.22 : 0.18)
                strokeWidth: 1
                strokeStyle: ShapePath.DashLine
                dashPattern: [4, 3]
                startX: Theme.radiusRow
                startY: 0.5
                PathLine { x: Math.max(Theme.radiusRow, dashedRim.width - Theme.radiusRow); y: 0.5 }
                PathArc { x: Math.max(1, dashedRim.width - 0.5); y: Theme.radiusRow; radiusX: Theme.radiusRow; radiusY: Theme.radiusRow }
                PathLine { x: Math.max(1, dashedRim.width - 0.5); y: Math.max(Theme.radiusRow, dashedRim.height - Theme.radiusRow) }
                PathArc { x: Math.max(Theme.radiusRow, dashedRim.width - Theme.radiusRow); y: Math.max(1, dashedRim.height - 0.5); radiusX: Theme.radiusRow; radiusY: Theme.radiusRow }
                PathLine { x: Theme.radiusRow; y: Math.max(1, dashedRim.height - 0.5) }
                PathArc { x: 0.5; y: Math.max(Theme.radiusRow, dashedRim.height - Theme.radiusRow); radiusX: Theme.radiusRow; radiusY: Theme.radiusRow }
                PathLine { x: 0.5; y: Theme.radiusRow }
                PathArc { x: Theme.radiusRow; y: 0.5; radiusX: Theme.radiusRow; radiusY: Theme.radiusRow }
            }
        }

        WonderIcon {
            x: Theme.rowPadL
            anchors.verticalCenter: parent.verticalCenter
            name: "plus"
            opticalSize: 16
            color: Theme.textSecondary
        }

        Text {
            x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
            width: Math.max(0, parent.width - x - (draftRow.rowHovered ? (Theme.closeBtnSize + 10) : Theme.rowPadL))
            anchors.verticalCenter: parent.verticalCenter
            text: draftRow.title.length > 0 ? draftRow.title : qsTr("New Tab")
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            elide: Text.ElideRight
        }
    }

    MouseArea {
        id: rowMouse
        anchors.fill: parent
        enabled: !draftRow.pooled
        cursorShape: Qt.PointingHandCursor
        onClicked: draftRow.focusDraftRequested()
    }

    // Cancel draft button on hover
    Rectangle {
        visible: draftRow.rowHovered
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        radius: Theme.radiusClose
        anchors.right: parent.right
        anchors.rightMargin: Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        color: closeMouse.containsMouse ? Theme.inkA(0.14) : "transparent"

        AnimatedCloseIcon {
            anchors.centerIn: parent
            mode: "close"
            opticalSize: 15
            color: closeMouse.containsMouse ? Theme.inkA(0.95) : Theme.inkA(0.72)
            hovered: closeMouse.containsMouse
            pressed: closeMouse.pressed
        }

        MouseArea {
            id: closeMouse
            objectName: "draftTabCloseMouse"
            anchors.fill: parent
            enabled: !draftRow.pooled
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: draftRow.cancelRequested()
        }
    }
}
