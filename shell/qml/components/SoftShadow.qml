import QtQuick
import Ravel.Shell

// Zero-FBO, 1-draw-call analytic Gaussian SDF drop shadow for floating cards, popovers,
// menus, command bars, and drag ghosts. Knocks out the card interior so translucent frosted
// glass never darkens unevenly, feathers smoothly to 0.0 well before the quad edge, and
// falls back cleanly to a subtle single Rectangle under GraphicsInfo.Software (0 warnings).
Item {
    id: shadowRoot

    property real radius: Theme.radiusControl
    property real blurSigma: 12.0
    property real spread: 28.0
    property real offsetX: 0.0
    property real offsetY: 6.0
    property color shadowColor: Qt.rgba(0, 0, 0, Theme.dark ? 0.44 : 0.24)
    property bool active: true

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool gpuShadowEnabled:
        active && !isSoftwareRenderer && width > 1 && height > 1
    readonly property real padX: Math.ceil(Math.max(spread, 1.0) + Math.abs(offsetX))
    readonly property real padY: Math.ceil(Math.max(spread, 1.0) + Math.abs(offsetY))

    visible: active
    enabled: false

    Loader {
        id: shaderLoader
        objectName: "softShadowShaderLoader"
        x: -shadowRoot.padX
        y: -shadowRoot.padY
        width: shadowRoot.width + 2 * shadowRoot.padX
        height: shadowRoot.height + 2 * shadowRoot.padY
        active: shadowRoot.gpuShadowEnabled
        sourceComponent: ShaderEffect {
            readonly property size itemSize: Qt.size(Math.max(1, width), Math.max(1, height))
            readonly property size cardSize: Qt.size(Math.max(1, shadowRoot.width), Math.max(1, shadowRoot.height))
            readonly property point shadowOffset: Qt.point(shadowRoot.offsetX, shadowRoot.offsetY)
            readonly property real radius: shadowRoot.radius
            readonly property real blurSigma: shadowRoot.blurSigma
            readonly property real spread: shadowRoot.spread
            readonly property color shadowColor: shadowRoot.shadowColor
            fragmentShader: "qrc:/ravel/shaders/soft_shadow.frag.qsb"
        }
    }

    // Subtle software-renderer fallback (offscreen tests / GraphicsInfo.Software, 0 QML warnings)
    Rectangle {
        id: softwareFallback
        objectName: "softShadowFallback"
        visible: shadowRoot.active && !shadowRoot.gpuShadowEnabled
        x: shadowRoot.offsetX - 4
        y: shadowRoot.offsetY - 2
        width: shadowRoot.width + 8
        height: shadowRoot.height + 6
        radius: shadowRoot.radius + 3
        color: Qt.rgba(
            shadowRoot.shadowColor.r,
            shadowRoot.shadowColor.g,
            shadowRoot.shadowColor.b,
            Math.min(0.18, shadowRoot.shadowColor.a * 0.4))
    }
}
