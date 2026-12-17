import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// RAV-62 §4.1: the media card's glass as one shape, a rounded rectangle with a funnel in its bottom
// edge. Two concave fillets of the card's own corner radius turn the edge straight down into a 4 px
// stem, and two cubic curves narrow it to a round 2.5 px tip that stops over the Space's dot.
//
// `mouth` (0..1) turns the fillets from 0° to 90°; `neck` (0..1) moves the tip from the fillets' ends
// to (tipX, tipY) while it narrows and the Space colour comes in. With both at 0 it is the plain
// rounded rectangle, so it replaces the card's Rectangle outright. The item is the card's size; the
// neck draws below it (nothing clips it).
Item {
    id: funnel
    objectName: "mediaFunnelShape"

    property real radius: Theme.radiusMediaCard
    property real mouth: 0.0
    property real neck: 0.0
    property real reach: 0.0            // 0 at rest, 1 while the card is hovered (tint and rim go up)
    property real tipX: width / 2       // where the tip's lowest point lands, in this item's coordinates
    property real tipY: height + 24
    property real mouthX: tipX          // follows tipX (the player lets it trail by a stagger)
    property color accent: Theme.workspaceAccent
    property color fillColor: Theme.mediaCardFill
    property color strokeColor: Theme.stroke
    property real strokeWidth: Theme.borderWidth

    readonly property real stem: Theme.mediaFunnelStem
    readonly property real tipWidthFinal: Theme.mediaFunnelNeck
    readonly property real filletRadius: radius
    // The mouth stays clear of the card's rounded corners (radius + 2 + 12 + 2 from each side, §4.1).
    readonly property real mouthMin: radius + 2 + stem / 2 + filletRadius
    readonly property real mouthMax: width - mouthMin
    readonly property real mouthCenter: mouthMax >= mouthMin
        ? Math.max(mouthMin, Math.min(mouthMax, mouthX))
        : width / 2
    readonly property bool leaning: Math.abs(mouthCenter - tipX) > 0.5

    // Geometry (all in this item's coordinates).
    readonly property real _m: Math.max(0.0005, Math.min(1, mouth))
    readonly property real _n: Math.max(0, Math.min(1, neck))
    readonly property real _theta: _m * Math.PI / 2
    readonly property real _sin: Math.sin(_theta)
    readonly property real _cos: Math.cos(_theta)
    readonly property real _h: height
    readonly property real _r: filletRadius
    readonly property real aRx: mouthCenter + stem / 2 + _r       // right fillet starts on the bottom edge
    readonly property real aLx: mouthCenter - stem / 2 - _r
    readonly property real r0x: aRx - _r * _sin                   // right fillet's end
    readonly property real r0y: _h + _r - _r * _cos
    readonly property real l0x: aLx + _r * _sin
    readonly property real l0y: r0y
    readonly property real _baseW: r0x - l0x
    readonly property real tipW: _baseW + (tipWidthFinal - _baseW) * _n
    readonly property real _tcx: (r0x + l0x) / 2 + (tipX - (r0x + l0x) / 2) * _n
    readonly property real _tcy: r0y + (tipY - tipWidthFinal / 2 - r0y) * _n
    readonly property real _neckLen: Math.max(0, _tcy - r0y)
    readonly property real _half: _neckLen / 2
    // The lowest point the shape reaches (the tip's bottom); tests compare it with the dot.
    readonly property real tipBottomX: _tcx
    readonly property real tipBottomY: _tcy + (tipW / 2) * _n
    readonly property real tint: (Theme.mediaFunnelTintRest + (Theme.mediaFunnelTint - Theme.mediaFunnelTintRest) * reach) * _n
    readonly property real rim: (Theme.mediaFunnelRimRest + (Theme.mediaFunnelRim - Theme.mediaFunnelRimRest) * reach) * _n

    // Reduced motion: the funnel appears and disappears at full length with a fade. This fades only
    // what lies below the card's bottom edge; the card itself stays as it is.
    property real extensionOpacity: 1.0
    readonly property real _ext: Math.max(0, Math.min(1, extensionOpacity))
    readonly property real _gradEnd: Math.max(_h + 1, tipBottomY)
    readonly property real _cardStop: Math.min(0.998, _h / _gradEnd)

    Shape {
        id: shape
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer

        // The glass: card plus funnel, filled from the card's glass to the Space colour at the tip.
        ShapePath {
            id: glassPath
            strokeWidth: -1
            strokeColor: "transparent"
            fillGradient: LinearGradient {
                x1: 0; y1: 0
                x2: 0; y2: funnel._gradEnd
                GradientStop { position: 0.0; color: funnel.fillColor }
                GradientStop { position: funnel._cardStop; color: funnel.fillColor }
                GradientStop {
                    position: funnel._cardStop + 0.001
                    color: Theme.withA(funnel.fillColor, funnel.fillColor.a * funnel._ext)
                }
                GradientStop {
                    position: 1.0
                    color: Theme.withA(funnel.accent, Math.max(funnel.fillColor.a, funnel.tint) * funnel._ext)
                }
            }

            startX: funnel._r; startY: 0
            PathLine { x: funnel.width - funnel._r; y: 0 }
            PathArc { x: funnel.width; y: funnel._r; radiusX: funnel._r; radiusY: funnel._r }
            PathLine { x: funnel.width; y: funnel._h - funnel._r }
            PathArc { x: funnel.width - funnel._r; y: funnel._h; radiusX: funnel._r; radiusY: funnel._r }
            PathLine { x: funnel.aRx; y: funnel._h }
            PathArc {
                x: funnel.r0x; y: funnel.r0y
                radiusX: funnel._r; radiusY: funnel._r
                direction: PathArc.Counterclockwise
            }
            PathCubic {
                x: funnel._tcx + funnel.tipW / 2; y: funnel._tcy
                control1X: funnel.r0x - funnel._cos * funnel._half; control1Y: funnel.r0y + funnel._sin * funnel._half
                control2X: funnel._tcx + funnel.tipW / 2; control2Y: funnel._tcy - funnel._half
            }
            PathArc {
                x: funnel._tcx - funnel.tipW / 2; y: funnel._tcy
                radiusX: Math.max(0.01, funnel.tipW / 2); radiusY: Math.max(0.01, funnel.tipW / 2 * funnel._n)
            }
            PathCubic {
                x: funnel.l0x; y: funnel.l0y
                control1X: funnel._tcx - funnel.tipW / 2; control1Y: funnel._tcy - funnel._half
                control2X: funnel.l0x + funnel._cos * funnel._half; control2Y: funnel.l0y + funnel._sin * funnel._half
            }
            PathArc {
                x: funnel.aLx; y: funnel._h
                radiusX: funnel._r; radiusY: funnel._r
                direction: PathArc.Counterclockwise
            }
            PathLine { x: funnel._r; y: funnel._h }
            PathArc { x: 0; y: funnel._h - funnel._r; radiusX: funnel._r; radiusY: funnel._r }
            PathLine { x: 0; y: funnel._r }
            PathArc { x: funnel._r; y: 0; radiusX: funnel._r; radiusY: funnel._r }
        }

        // The card's own outline, from one fillet round to the other.
        ShapePath {
            id: cardStrokePath
            fillColor: "transparent"
            strokeColor: funnel.strokeColor
            strokeWidth: funnel.strokeWidth
            joinStyle: ShapePath.RoundJoin
            capStyle: ShapePath.FlatCap

            startX: funnel.aLx; startY: funnel._h
            PathLine { x: funnel._r; y: funnel._h }
            PathArc { x: 0; y: funnel._h - funnel._r; radiusX: funnel._r; radiusY: funnel._r }
            PathLine { x: 0; y: funnel._r }
            PathArc { x: funnel._r; y: 0; radiusX: funnel._r; radiusY: funnel._r }
            PathLine { x: funnel.width - funnel._r; y: 0 }
            PathArc { x: funnel.width; y: funnel._r; radiusX: funnel._r; radiusY: funnel._r }
            PathLine { x: funnel.width; y: funnel._h - funnel._r }
            PathArc { x: funnel.width - funnel._r; y: funnel._h; radiusX: funnel._r; radiusY: funnel._r }
            PathLine { x: funnel.aRx; y: funnel._h }
        }

        // Across the mouth while the funnel is faded out (reduced motion), so the card's edge is whole.
        ShapePath {
            id: mouthLinePath
            fillColor: "transparent"
            strokeColor: Theme.withA(funnel.strokeColor, funnel.strokeColor.a * (1 - funnel._ext))
            strokeWidth: funnel.strokeWidth
            capStyle: ShapePath.FlatCap
            startX: funnel.aRx; startY: funnel._h
            PathLine { x: funnel.aLx; y: funnel._h }
        }

        // The funnel's outline: the card's stroke, with the Space colour (α0.30 at rest, α0.40 on
        // hover) over the neck.
        ShapePath {
            id: funnelStrokePath
            fillColor: "transparent"
            strokeColor: Theme.withA(funnel.strokeColor, funnel.strokeColor.a * funnel._ext)
            strokeWidth: funnel.strokeWidth
            capStyle: ShapePath.FlatCap
            joinStyle: ShapePath.RoundJoin

            startX: funnel.aRx; startY: funnel._h
            PathArc {
                x: funnel.r0x; y: funnel.r0y
                radiusX: funnel._r; radiusY: funnel._r
                direction: PathArc.Counterclockwise
            }
            PathCubic {
                x: funnel._tcx + funnel.tipW / 2; y: funnel._tcy
                control1X: funnel.r0x - funnel._cos * funnel._half; control1Y: funnel.r0y + funnel._sin * funnel._half
                control2X: funnel._tcx + funnel.tipW / 2; control2Y: funnel._tcy - funnel._half
            }
            PathArc {
                x: funnel._tcx - funnel.tipW / 2; y: funnel._tcy
                radiusX: Math.max(0.01, funnel.tipW / 2); radiusY: Math.max(0.01, funnel.tipW / 2 * funnel._n)
            }
            PathCubic {
                x: funnel.l0x; y: funnel.l0y
                control1X: funnel._tcx - funnel.tipW / 2; control1Y: funnel._tcy - funnel._half
                control2X: funnel.l0x + funnel._cos * funnel._half; control2Y: funnel.l0y + funnel._sin * funnel._half
            }
            PathArc {
                x: funnel.aLx; y: funnel._h
                radiusX: funnel._r; radiusY: funnel._r
                direction: PathArc.Counterclockwise
            }
        }

        ShapePath {
            id: rimPath
            strokeColor: Theme.withA(funnel.accent, funnel.rim * funnel._ext)
            strokeWidth: funnel.strokeWidth
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin

            startX: funnel.r0x; startY: funnel.r0y
            PathCubic {
                x: funnel._tcx + funnel.tipW / 2; y: funnel._tcy
                control1X: funnel.r0x - funnel._cos * funnel._half; control1Y: funnel.r0y + funnel._sin * funnel._half
                control2X: funnel._tcx + funnel.tipW / 2; control2Y: funnel._tcy - funnel._half
            }
            PathArc {
                x: funnel._tcx - funnel.tipW / 2; y: funnel._tcy
                radiusX: Math.max(0.01, funnel.tipW / 2); radiusY: Math.max(0.01, funnel.tipW / 2 * funnel._n)
            }
            PathCubic {
                x: funnel.l0x; y: funnel.l0y
                control1X: funnel._tcx - funnel.tipW / 2; control1Y: funnel._tcy - funnel._half
                control2X: funnel.l0x + funnel._cos * funnel._half; control2Y: funnel.l0y + funnel._sin * funnel._half
            }
        }
    }
}
