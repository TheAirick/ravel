import QtQuick
import QtQuick.Shapes
import Ravel.Shell
import "../icons/wonder/WonderPaths.js" as WonderPaths

// Static, tintable MIT Wonder glyph. Geometry is authored at opticalSize; it is NEVER scaled.
Item {
    id: icon

    property string name: ""
    property int opticalSize: 20                 // 16 | 20
    property string part: ""                     // optional single part (animated composites)
    property color color: Theme.iconPrimary
    property real weightStroke: 0.35             // visual weight reinforcement & CurveRenderer inner-corner pinhole seal
    property bool animateColor: true

    readonly property var entry: WonderPaths.lookup(name, opticalSize, part)
    readonly property bool valid: entry !== null // asserted by tests; no runtime console noise
    readonly property int shapeStatus: glyphShape.status
    readonly property int rendererType: glyphShape.rendererType
    readonly property rect shapeBoundingRect: glyphShape.boundingRect

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    Behavior on color {
        enabled: icon.animateColor
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Shape {
        id: glyphShape
        anchors.fill: parent
        visible: icon.valid
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            fillRule: ShapePath.WindingFill
            fillColor: icon.color
            strokeColor: icon.color
            strokeWidth: (icon.valid && icon.entry.fillNZ !== WonderPaths.EMPTY && icon.weightStroke > 0) ? icon.weightStroke : -1
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: icon.valid ? icon.entry.fillNZ : WonderPaths.EMPTY }
        }

        ShapePath {
            fillRule: ShapePath.OddEvenFill
            fillColor: icon.color
            strokeColor: icon.color
            strokeWidth: (icon.valid && icon.entry.fillEO !== WonderPaths.EMPTY && icon.weightStroke > 0) ? icon.weightStroke : -1
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: icon.valid ? icon.entry.fillEO : WonderPaths.EMPTY }
        }

        ShapePath {
            fillColor: "transparent"
            strokeColor: icon.color
            strokeWidth: (icon.valid && icon.entry.stroke !== WonderPaths.EMPTY) ? (1 + Math.max(0, icon.weightStroke)) : -1
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: icon.valid ? icon.entry.stroke : WonderPaths.EMPTY }
        }
    }
}
