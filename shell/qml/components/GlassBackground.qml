import QtQuick
import Ravel.Shell

// The single shared material for every floating surface in Ravel (RAV-86).
// Draws SoftShadow + FrostedBackdrop (with the off-by-default contrast guard in batch 1) +
// solid path + 1 px hairline rim. All tiers (including "tip" tooltips, Erik Dec 18) use live
// blur unless `solid: true` is passed or the automatic fallbacks apply (glass off, software
// renderer, or no backdrop source in the window).
Item {
    id: glassRoot

    // "card" (menus/dropdowns/pop-outs, 12/28/6), "panel" (palette/history/onboarding, 18/40/12),
    // or "tip" (tooltips/pills/chips, 7/14/3).
    property string size: "card"
    // Optional shadow tier override (empty follows `size`).
    property string shadowTier: ""
    // Live blur by default for every tier, including "tip". Pass true for pills, chips, and ghosts.
    property bool solid: false
    // "default" follows sidebar glass colour (or explicit theme.toml popover); "media" is always dark.
    property string variant: "default"
    property bool active: visible && opacity > 0.01
    property bool showShadow: true
    property real shadowOpacity: 1.0
    property real radius: _tierRadius
    property real borderWidth: Theme.borderWidth
    property color rimColor: isMedia ? Theme.glassMediaRim : Theme.glassRim
    // Explicit backdrop source; when null and autoBackdropSource is true, automatically uses the nearest window's popoverBackdropSource.
    property bool autoBackdropSource: true
    property Item sourceItem: null
    property real sourceOffsetX: 0
    property real sourceOffsetY: 0
    // Contrast guard uniforms (off in batch 1 while Theme.glassGuardEnabled is false).
    property real guardAlpha: (Theme.glassGuardEnabled && !isMedia) ? Theme.glassGuardAlpha : tintColor.a
    property real guardLo: Theme.glassGuardLo
    property real guardHi: Theme.glassGuardHi

    // Introspection helpers (used by --verify-glass).
    readonly property bool isGlassBackground: true
    readonly property bool isMedia: variant === "media"
    readonly property string effectiveShadowTier: shadowTier.length > 0 ? shadowTier : size
    readonly property real _tierRadius: size === "panel"
        ? Theme.glassRadiusPanel
        : (size === "tip" ? Theme.glassRadiusTip : Theme.glassRadius)
    readonly property var shadowSpec: effectiveShadowTier === "panel"
        ? Theme.glassShadowPanel
        : (effectiveShadowTier === "tip" ? Theme.glassShadowTip : Theme.glassShadowCard)
    readonly property real shadowSigma: Number(shadowSpec.sigma)
    readonly property real shadowSpread: Number(shadowSpec.spread)
    readonly property real shadowOffsetY: Number(shadowSpec.offsetY)
    readonly property color shadowColor: isMedia ? Theme.glassMediaShadowColor : Theme.glassShadowColor
    readonly property color tintColor: isMedia ? Theme.glassMediaTint : Theme.glassTintColor
    readonly property color _effectiveOpaqueColor: isMedia ? Theme.glassMediaSolid : Theme.withA(Theme.glassTint, 1.0)
    // Avoid subscribing to animated Space tint tokens while inactive (RAV-112).
    readonly property color spaceTint: (active && !isMedia) ? Theme.glassSpaceTint : "transparent"
    readonly property color effectiveSolidColor: isMedia
        ? Theme.glassMediaSolid
        : (active ? Theme.glassSolid : Theme.glassTint)
    readonly property Item resolvedSourceItem: sourceItem
        ? sourceItem
        : ((autoBackdropSource && Window.window && Window.window.popoverBackdropSource)
            ? Window.window.popoverBackdropSource
            : null)
    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool usesLiveBlur:
        !solid && frostedLoader.item !== null && Boolean(frostedLoader.item.gpuBlurEnabled)

    enabled: false

    SoftShadow {
        id: shadowLayer
        objectName: "glassBackgroundShadow"
        anchors.fill: parent
        radius: glassRoot.radius
        blurSigma: glassRoot.shadowSigma
        spread: glassRoot.shadowSpread
        offsetY: glassRoot.shadowOffsetY
        shadowColor: glassRoot.shadowColor
        opacity: glassRoot.shadowOpacity
        active: glassRoot.active && glassRoot.showShadow
    }

    Loader {
        id: frostedLoader
        objectName: "glassBackgroundFrostedLoader"
        anchors.fill: parent
        active: !glassRoot.solid
        sourceComponent: FrostedBackdrop {
            objectName: "glassBackgroundFrosted"
            anchors.fill: parent
            sourceItem: glassRoot.resolvedSourceItem
            active: glassRoot.active
            sourceOffsetX: glassRoot.sourceOffsetX
            sourceOffsetY: glassRoot.sourceOffsetY
            radius: glassRoot.radius
            tintColor: glassRoot.tintColor
            opaqueFallbackColor: glassRoot._effectiveOpaqueColor
            workspaceTint: glassRoot.spaceTint
            borderColor: glassRoot.rimColor
            borderWidth: glassRoot.borderWidth
            blurScale: Theme.glassBlurScale
            guardAlpha: glassRoot.guardAlpha
            guardLo: glassRoot.guardLo
            guardHi: glassRoot.guardHi
        }
    }

    Rectangle {
        id: solidSurface
        objectName: "glassBackgroundSolid"
        anchors.fill: parent
        visible: glassRoot.solid && glassRoot.active
        radius: glassRoot.radius
        color: glassRoot.effectiveSolidColor
        border.width: glassRoot.borderWidth
        border.color: glassRoot.rimColor
        antialiasing: true
    }
}
