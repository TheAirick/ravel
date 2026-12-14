import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Purpose-drawn 10x8 micro split-view badge for narrow FolderTile split indicators (RAV-43 §3.3 & §3.9).
// Authored on a half-pixel grid at Wonder 1px stroke weight as a sibling of MicroFolderGlyph.
Item {
    id: root

    property color color: Theme.iconSecondary

    width: 10
    height: 8
    implicitWidth: 10
    implicitHeight: 8

    Behavior on color {
        enabled: Motion.scale > 0.0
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
                path: "M1.5 0.5H3.5A1 1 0 0 1 4.5 1.5V6.5A1 1 0 0 1 3.5 7.5H1.5A1 1 0 0 1 0.5 6.5V1.5A1 1 0 0 1 1.5 0.5ZM6.5 0.5H8.5A1 1 0 0 1 9.5 1.5V6.5A1 1 0 0 1 8.5 7.5H6.5A1 1 0 0 1 5.5 6.5V1.5A1 1 0 0 1 6.5 0.5Z"
            }
        }
    }
}
