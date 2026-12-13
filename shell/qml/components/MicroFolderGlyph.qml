import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Purpose-drawn 12x10 micro folder badge for EssentialTile stack indicator (RAV-34 §4.2).
// Authored on a half-pixel grid at Wonder 1px stroke weight.
Item {
    id: root

    property color color: Theme.iconSecondary

    width: 12
    height: 10
    implicitWidth: 12
    implicitHeight: 10

    Behavior on color {
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            fillColor: "transparent"
            strokeColor: root.color
            strokeWidth: 1
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            PathSvg {
                path: "M2.5 1.5H4.8L5.8 2.5H9.5A1 1 0 0 1 10.5 3.5V7.5A1 1 0 0 1 9.5 8.5H2.5A1 1 0 0 1 1.5 7.5V2.5A1 1 0 0 1 2.5 1.5Z"
            }
        }
    }
}
