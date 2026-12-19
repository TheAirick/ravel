import QtQuick
import Ravel.Shell

// Creamy 2-pass separable Gaussian GPU frosted-glass backdrop surface for floating peek,
// PopoverCard menus, StackPopover, BottomStrip popups, ArchiveDrawer, and ZeroChromeCommandBar.
// Captures ONLY the 2x-downsampled region of `sourceItem` directly underneath this card
// while `active` is true (zero FBO cost when hidden/docked!), runs a 13-tap horizontal +
// 13-tap vertical bilinear Gaussian (effective 25x25 = 625-tap silky blur), composites the
// sidebar-matched glass tint + Space accent tint + rounded-rect SDF + 1 px hairline rim,
// and falls back cleanly to an opaque surface under glass=off or GraphicsInfo.Software.
Item {
    id: frostedRoot

    property Item sourceItem: null
    property bool active: false
    property real sourceOffsetX: 0
    property real sourceOffsetY: 0
    property real radius: Theme.radiusControl
    property color tintColor: Theme.withA(RavelConfig.glassColor, Math.min(0.86, Math.max(0.76, RavelConfig.glassOpacity + 0.02)))
    property color opaqueFallbackColor: Theme.withA(RavelConfig.glassColor, 1.0)
    property color workspaceTint: active ? Theme.workspaceTint : "transparent"
    property color borderColor: Theme.popoverStroke
    property real borderWidth: Theme.borderWidth
    property real blurScale: 1.25
    // RAV-86 contrast guard uniform (off by default in batch 1 via Theme.glassGuardEnabled = false)
    property real guardAlpha: Theme.glassGuardEnabled ? Theme.glassGuardAlpha : tintColor.a
    property real guardLo: Theme.glassGuardLo
    property real guardHi: Theme.glassGuardHi

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool gpuBlurEnabled:
        active && Theme.glassOn && !isSoftwareRenderer && sourceItem !== null && width > 1 && height > 1
    readonly property bool backdropLive: backdropSource.live || blurHSource.live

    visible: active

    // Stage 0: 2x-downsampled capture of the exact region underneath this card.
    // `live` and `sourceItem` are strictly gated on `gpuBlurEnabled` -> zero idle FBO cost!
    ShaderEffectSource {
        id: backdropSource
        objectName: "frostedBackdropSource"
        visible: false
        sourceItem: frostedRoot.gpuBlurEnabled ? frostedRoot.sourceItem : null
        sourceRect: Qt.rect(
            frostedRoot.sourceOffsetX,
            frostedRoot.sourceOffsetY,
            Math.max(1, frostedRoot.width),
            Math.max(1, frostedRoot.height)
        )
        live: frostedRoot.gpuBlurEnabled
        hideSource: false
        smooth: true
        mipmap: false
        textureSize: Qt.size(
            Math.max(1, Math.round(frostedRoot.width * 0.5)),
            Math.max(1, Math.round(frostedRoot.height * 0.5))
        )
    }

    // Stage 1: 13-tap bilinear horizontal Gaussian pass rendered offscreen via blurHSource.
    Loader {
        id: blurHLoader
        objectName: "frostedBlurHLoader"
        x: 0
        y: 0
        z: -10
        width: backdropSource.textureSize.width
        height: backdropSource.textureSize.height
        visible: true
        active: frostedRoot.gpuBlurEnabled
        sourceComponent: ShaderEffect {
            width: backdropSource.textureSize.width
            height: backdropSource.textureSize.height
            readonly property var source: backdropSource
            readonly property size texelSize: Qt.size(
                1.0 / Math.max(1, backdropSource.textureSize.width),
                1.0 / Math.max(1, backdropSource.textureSize.height)
            )
            readonly property point direction: Qt.point(1.0, 0.0)
            readonly property real blurScale: frostedRoot.blurScale
            fragmentShader: "qrc:/ravel/shaders/frosted_blur_pass.frag.qsb"
        }
    }

    ShaderEffectSource {
        id: blurHSource
        objectName: "frostedBlurHSource"
        visible: false
        sourceItem: frostedRoot.gpuBlurEnabled ? blurHLoader.item : null
        live: frostedRoot.gpuBlurEnabled
        hideSource: true
        smooth: true
        mipmap: false
        textureSize: backdropSource.textureSize
    }

    // Stage 2: 13-tap bilinear vertical Gaussian + premultiplied tint + Space tint + SDF + hairline rim
    Loader {
        id: blurShaderLoader
        objectName: "frostedBlurShaderLoader"
        anchors.fill: parent
        active: frostedRoot.gpuBlurEnabled
        sourceComponent: ShaderEffect {
            readonly property var source: blurHSource
            readonly property size itemSize: Qt.size(Math.max(1, width), Math.max(1, height))
            readonly property size texelSize: Qt.size(
                1.0 / Math.max(1, blurHSource.textureSize.width),
                1.0 / Math.max(1, blurHSource.textureSize.height)
            )
            readonly property real radius: frostedRoot.radius
            readonly property real blurScale: frostedRoot.blurScale
            readonly property real borderWidth: frostedRoot.borderWidth
            readonly property real guardAlpha: frostedRoot.guardAlpha
            readonly property real guardLo: frostedRoot.guardLo
            readonly property real guardHi: frostedRoot.guardHi
            readonly property color tintColor: frostedRoot.tintColor
            readonly property color workspaceTint: frostedRoot.workspaceTint
            readonly property color borderColor: frostedRoot.borderColor
            fragmentShader: "qrc:/ravel/shaders/frosted_backdrop.frag.qsb"
        }
    }

    // Clean opaque fallback for glass=off or GraphicsInfo.Software (offscreen tests, 0 QML warnings)
    Rectangle {
        id: opaqueFallback
        objectName: "frostedFallbackSurface"
        anchors.fill: parent
        visible: frostedRoot.active && !frostedRoot.gpuBlurEnabled
        radius: frostedRoot.radius
        color: frostedRoot.opaqueFallbackColor
        border.width: frostedRoot.borderWidth
        border.color: frostedRoot.borderColor

        Rectangle {
            anchors.fill: parent
            anchors.margins: frostedRoot.borderWidth
            radius: Math.max(0, frostedRoot.radius - frostedRoot.borderWidth)
            color: frostedRoot.workspaceTint
        }
    }
}
