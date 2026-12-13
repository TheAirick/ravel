import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Tab Group folder icon with hinged lid tilt and gentle y-squash on open (RAV-34 §6.1).
Item {
    id: root

    property int opticalSize: 16
    property bool open: false
    property color color: Theme.iconPrimary
    property bool hovered: false
    property bool pressed: false

    property real progress: open ? 1.0 : 0.0
    readonly property bool animating: progressAnim.running || squashAnim.running
    readonly property string visualState: open ? "open" : "closed"

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    function snapToRest() {
        progressAnim.complete()
        squashAnim.stop()
        lidScale.yScale = 1.0
    }

    onOpenChanged: {
        if (open && !Motion.reducedMotion)
            squashAnim.restart()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    Behavior on progress {
        enabled: !Motion.reducedMotion
        NumberAnimation {
            id: progressAnim
            duration: root.open ? Motion.folderOpen : Motion.folderClose
            easing.type: Easing.BezierSpline
            easing.bezierCurve: root.open ? Motion.popCurve : Motion.emilEaseOut
        }
    }

    Behavior on color {
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    // Exact Wonder folder-16 at closed rest for pixel-identical geometry
    WonderIcon {
        anchors.centerIn: parent
        visible: !root.animating && root.progress <= 0.001
        name: "folder"
        opticalSize: root.opticalSize
        color: root.color
        animateColor: false
    }

    // Live translucent-safe proxy during animation and open state
    Item {
        anchors.fill: parent
        visible: root.animating || root.progress > 0.001

        transform: Scale {
            id: lidScale
            origin.x: 8
            origin.y: 12
            xScale: 1.0
            yScale: 1.0
        }

        Shape {
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer

            // Back body + tab (trimmed by 0.5px at both T-junctions with FlatCap so translucent ink never overlaps)
            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1
                capStyle: ShapePath.FlatCap
                joinStyle: ShapePath.RoundJoin

                startX: 12.5
                startY: (7.5 + 1.0 * root.progress) - 0.5

                PathLine { x: 12.5; y: 6.6 }
                PathQuad { controlX: 12.5; controlY: 5.0; x: 10.9; y: 5.0 }
                PathLine { x: 8.6; y: 5.0 }
                PathLine { x: 7.85; y: 4.25 }
                PathQuad { controlX: 7.5; controlY: 4.0; x: 6.3; y: 4.0 }
                PathLine { x: 5.1; y: 4.0 }
                PathQuad { controlX: 3.5; controlY: 4.0; x: 3.5; y: 5.6 }
                PathLine { x: 3.5; y: 11.5 }
            }

            // Front flap (tilts open as progress 0 -> 1; max x = 13.75 + 0.5 = 14.25 < 16)
            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin

                startX: 3.5 + 1.5 * root.progress
                startY: 7.5 + 1.0 * root.progress

                PathLine {
                    x: 12.5 + 1.25 * root.progress
                    y: 7.5 + 1.0 * root.progress
                }
                PathLine {
                    x: 12.5 + 0.35 * root.progress
                    y: 10.6
                }
                PathQuad {
                    controlX: 12.5
                    controlY: 12.0
                    x: 10.9
                    y: 12.0
                }
                PathLine {
                    x: 5.1
                    y: 12.0
                }
                PathQuad {
                    controlX: 3.5
                    controlY: 12.0
                    x: 3.5 + 0.42 * root.progress
                    y: 10.6
                }
                PathLine {
                    x: 3.5 + 1.5 * root.progress
                    y: 7.5 + 1.0 * root.progress
                }
            }
        }
    }

    SequentialAnimation {
        id: squashAnim
        NumberAnimation {
            target: lidScale
            property: "yScale"
            from: 1.0
            to: 1.06
            duration: Motion.ms(90)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            target: lidScale
            property: "yScale"
            to: 1.0
            duration: Motion.ms(170)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.springCurve
        }
    }
}
