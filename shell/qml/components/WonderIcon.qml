import QtQuick
import QtQuick.Shapes
import Ravel.Shell
import "../icons/wonder/WonderPaths.js" as WonderPaths

// Static, tintable single-centerline stroked Lucide glyph (24x24 viewBox, ISC/MIT).
// Keeps the WonderIcon component name & API so all call sites and animated composites stay seamless.
Item {
    id: icon

    property string name: ""
    property int opticalSize: 18
    property string part: ""                     // optional single part (animated composites)
    property color color: Theme.iconPrimary
    property real strokeWeight: 1.9              // Lucide 24x24 stroke width (~1.43-1.58px visual at 18-20px)
    property bool animateColor: true

    readonly property string resolvedName: IconSet.resolve(name)
    readonly property var entry: WonderPaths.lookup(resolvedName, opticalSize, part)
    readonly property bool valid: entry !== null // asserted by tests; no runtime console noise
    readonly property int shapeStatus: glyphShape.status
    readonly property int rendererType: glyphShape.rendererType
    readonly property rect shapeBoundingRect: glyphShape.boundingRect

    width: opticalSize
    height: opticalSize
    implicitWidth: opticalSize
    implicitHeight: opticalSize

    Behavior on color {
        enabled: icon.animateColor && icon.visible
        ColorAnimation {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    Shape {
        id: glyphShape
        x: 0
        y: 0
        width: 24
        height: 24
        visible: icon.valid
        preferredRendererType: Shape.CurveRenderer
        transform: Scale {
            xScale: icon.width / 24.0
            yScale: icon.height / 24.0
        }

        ShapePath {
            fillRule: ShapePath.WindingFill
            fillColor: (icon.valid && icon.entry.fillNZ !== WonderPaths.EMPTY) ? icon.color : "transparent"
            strokeColor: "transparent"
            strokeWidth: -1
            PathSvg { path: icon.valid ? icon.entry.fillNZ : WonderPaths.EMPTY }
        }

        ShapePath {
            fillRule: ShapePath.OddEvenFill
            fillColor: (icon.valid && icon.entry.fillEO !== WonderPaths.EMPTY) ? icon.color : "transparent"
            strokeColor: "transparent"
            strokeWidth: -1
            PathSvg { path: icon.valid ? icon.entry.fillEO : WonderPaths.EMPTY }
        }

        ShapePath {
            fillColor: "transparent"
            strokeColor: icon.color
            strokeWidth: (icon.valid && icon.entry.stroke !== WonderPaths.EMPTY) ? icon.strokeWeight : -1
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: icon.valid ? icon.entry.stroke : WonderPaths.EMPTY }
        }
    }
}
