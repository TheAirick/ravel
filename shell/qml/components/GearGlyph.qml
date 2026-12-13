import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Gear glyph (Spec §2.1): 16x16 coordinate space, stroke 1.5, RoundCap.
// Ring r=4.6 at (8,8), 8 radial teeth from r=5.4 to r=7.2 every 45 deg, hub r=1.6.
Item {
    id: root

    property color color: Theme.iconMuted
    property real size: 16

    implicitWidth: size
    implicitHeight: size
    width: size
    height: size

    Shape {
        anchors.centerIn: parent
        width: 16
        height: 16
        scale: root.width / 16.0
        transformOrigin: Item.Center

        // Outer ring r=4.6 at (8,8)
        ShapePath {
            strokeWidth: 1.5
            strokeColor: root.color
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            PathAngleArc {
                centerX: 8.0
                centerY: 8.0
                radiusX: 4.6
                radiusY: 4.6
                startAngle: 0
                sweepAngle: 360
            }
        }

        // Hub r=1.6 at (8,8)
        ShapePath {
            strokeWidth: 1.5
            strokeColor: root.color
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            PathAngleArc {
                centerX: 8.0
                centerY: 8.0
                radiusX: 1.6
                radiusY: 1.6
                startAngle: 0
                sweepAngle: 360
            }
        }

        // 8 radial teeth from r=5.4 to r=7.2 every 45 deg
        // 0 deg (right)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 13.4; startY: 8.0
            PathLine { x: 15.2; y: 8.0 }
        }
        // 45 deg (bottom-right)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 11.818; startY: 11.818
            PathLine { x: 13.091; y: 13.091 }
        }
        // 90 deg (bottom)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 8.0; startY: 13.4
            PathLine { x: 8.0; y: 15.2 }
        }
        // 135 deg (bottom-left)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 4.182; startY: 11.818
            PathLine { x: 2.909; y: 13.091 }
        }
        // 180 deg (left)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 2.6; startY: 8.0
            PathLine { x: 0.8; y: 8.0 }
        }
        // 225 deg (top-left)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 4.182; startY: 4.182
            PathLine { x: 2.909; y: 2.909 }
        }
        // 270 deg (top)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 8.0; startY: 2.6
            PathLine { x: 8.0; y: 0.8 }
        }
        // 315 deg (top-right)
        ShapePath {
            strokeWidth: 1.5; strokeColor: root.color; fillColor: "transparent"; capStyle: ShapePath.RoundCap
            startX: 11.818; startY: 4.182
            PathLine { x: 13.091; y: 2.909 }
        }
    }
}
