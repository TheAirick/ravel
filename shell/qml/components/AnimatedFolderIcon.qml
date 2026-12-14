import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Tab Group folder icon with hinged lid tilt and gentle y-squash on open (RAV-34 §6.1).
// Authored on the 24x24 Lucide single-centerline stroke grid so rest and animated states match seamlessly.
Item {
    id: root

    property int opticalSize: 18
    property bool open: false
    property color color: Theme.iconPrimary
    property bool hovered: false
    property bool pressed: false

    property bool _ready: false
    property real progress: 0.0
    readonly property bool animating: progressAnim.running || squashAnim.running
    readonly property string visualState: open ? "open" : "closed"

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    Component.onCompleted: {
        progress = open ? 1.0 : 0.0
        _ready = true
    }

    function snapToRest() {
        progressAnim.stop()
        squashAnim.stop()
        progress = open ? 1.0 : 0.0
        lidScale.yScale = 1.0
    }

    onOpenChanged: {
        var dest = open ? 1.0 : 0.0
        if (!_ready || Motion.reducedMotion) {
            progressAnim.stop()
            squashAnim.stop()
            progress = dest
            lidScale.yScale = 1.0
            return
        }
        progressAnim.stop()
        progressAnim.from = progress
        progressAnim.to = dest
        progressAnim.duration = open ? Motion.folderOpen : Motion.folderClose
        progressAnim.easing.bezierCurve = open ? Motion.popCurve : Motion.emilEaseOut
        progressAnim.restart()
        if (open)
            squashAnim.restart()
    }

    Connections {
        target: Motion
        function onReducedMotionChanged() {
            if (Motion.reducedMotion)
                root.snapToRest()
        }
    }

    NumberAnimation {
        id: progressAnim
        target: root
        property: "progress"
        duration: Motion.folderOpen
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.popCurve
    }

    Behavior on color {
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    // Exact Lucide folder glyph at closed rest
    WonderIcon {
        anchors.centerIn: parent
        visible: !root.animating && root.progress <= 0.001
        name: "folder"
        opticalSize: root.opticalSize
        color: root.color
        animateColor: false
    }

    // Live single-centerline Lucide proxy during animation and open state (24x24 viewBox)
    Item {
        anchors.fill: parent
        visible: root.animating || root.progress > 0.001

        transform: Scale {
            id: lidScale
            origin.x: root.width * 0.5
            origin.y: root.height * (20.0 / 24.0)
            xScale: 1.0
            yScale: 1.0
        }

        Shape {
            x: 0
            y: 0
            width: 24
            height: 24
            preferredRendererType: Shape.CurveRenderer
            transform: Scale {
                xScale: root.width / 24.0
                yScale: root.height / 24.0
            }

            // Back body + tab (trimmed at right junction with FlatCap so translucent ink never overlaps)
            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1.9
                capStyle: ShapePath.FlatCap
                joinStyle: ShapePath.RoundJoin

                startX: 22.0 - 2.0 * root.progress
                startY: 9.2

                PathLine { x: 22.0 - 2.0 * root.progress; y: 8.0 }
                PathQuad {
                    controlX: 22.0 - 2.0 * root.progress
                    controlY: 6.0
                    x: 20.0 - 2.0 * root.progress
                    y: 6.0
                }
                PathLine { x: 12.1; y: 6.0 }
                PathQuad { controlX: 10.9; controlY: 6.0; x: 10.1; y: 4.8 }
                PathLine { x: 9.6; y: 4.0 }
                PathQuad { controlX: 9.0; controlY: 3.0; x: 7.93; y: 3.0 }
                PathLine { x: 4.0; y: 3.0 }
                PathQuad { controlX: 2.0; controlY: 3.0; x: 2.0; y: 5.0 }
                PathLine { x: 2.0; y: 18.0 }
                PathQuad { controlX: 2.0; controlY: 20.0; x: 4.0; y: 20.0 }
            }

            // Hinged front flap (tilts open as progress 0 -> 1 to match Lucide folder-open)
            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1.9
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin

                startX: 4.0
                startY: 20.0

                PathLine {
                    x: 2.0 + 4.4 * root.progress
                    y: 10.0 + 1.5 * root.progress
                }
                PathQuad {
                    controlX: 2.0 + 4.9 * root.progress
                    controlY: 10.0
                    x: 4.0 + 4.32 * root.progress
                    y: 10.0
                }
                PathLine { x: 20.0; y: 10.0 }
                PathQuad {
                    controlX: 22.0
                    controlY: 10.0
                    x: 22.0 - 0.08 * root.progress
                    y: 12.0 + 0.54 * root.progress
                }
                PathLine {
                    x: 22.0 - 1.68 * root.progress
                    y: 18.0 + 0.54 * root.progress
                }
                PathQuad {
                    controlX: 21.8 - 1.8 * root.progress
                    controlY: 20.0
                    x: 20.0 - 1.61 * root.progress
                    y: 20.0
                }
                PathLine { x: 4.0; y: 20.0 }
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
