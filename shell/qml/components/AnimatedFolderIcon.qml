import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Tab Group folder icon with hinged lid tilt and gentle y-squash on open (RAV-34 §6.1).
Item {
    id: root

    property int opticalSize: 20
    property bool open: false
    property color color: Theme.iconPrimary
    property bool hovered: false
    property bool pressed: false

    readonly property real s: opticalSize / 16.0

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
            origin.x: 8 * root.s
            origin.y: 12 * root.s
            xScale: 1.0
            yScale: 1.0
        }

        Shape {
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer

            // Back body + tab (trimmed at both T-junctions with FlatCap so translucent ink never overlaps)
            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1.35
                capStyle: ShapePath.FlatCap
                joinStyle: ShapePath.RoundJoin

                startX: 12.5 * root.s
                startY: ((7.5 + 1.0 * root.progress) - 0.5) * root.s

                PathLine { x: 12.5 * root.s; y: 6.6 * root.s }
                PathQuad { controlX: 12.5 * root.s; controlY: 5.0 * root.s; x: 10.9 * root.s; y: 5.0 * root.s }
                PathLine { x: 8.6 * root.s; y: 5.0 * root.s }
                PathLine { x: 7.85 * root.s; y: 4.25 * root.s }
                PathQuad { controlX: 7.5 * root.s; controlY: 4.0 * root.s; x: 6.3 * root.s; y: 4.0 * root.s }
                PathLine { x: 5.1 * root.s; y: 4.0 * root.s }
                PathQuad { controlX: 3.5 * root.s; controlY: 4.0 * root.s; x: 3.5 * root.s; y: 5.6 * root.s }
                PathLine { x: 3.5 * root.s; y: 11.5 * root.s }
            }

            // Front flap (tilts open as progress 0 -> 1)
            ShapePath {
                fillColor: "transparent"
                strokeColor: root.color
                strokeWidth: 1.35
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin

                startX: (3.5 + 1.5 * root.progress) * root.s
                startY: (7.5 + 1.0 * root.progress) * root.s

                PathLine {
                    x: (12.5 + 1.25 * root.progress) * root.s
                    y: (7.5 + 1.0 * root.progress) * root.s
                }
                PathLine {
                    x: (12.5 + 0.35 * root.progress) * root.s
                    y: 10.6 * root.s
                }
                PathQuad {
                    controlX: 12.5 * root.s
                    controlY: 12.0 * root.s
                    x: 10.9 * root.s
                    y: 12.0 * root.s
                }
                PathLine {
                    x: 5.1 * root.s
                    y: 12.0 * root.s
                }
                PathQuad {
                    controlX: 3.5 * root.s
                    controlY: 12.0 * root.s
                    x: (3.5 + 0.42 * root.progress) * root.s
                    y: 10.6 * root.s
                }
                PathLine {
                    x: (3.5 + 1.5 * root.progress) * root.s
                    y: (7.5 + 1.0 * root.progress) * root.s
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
