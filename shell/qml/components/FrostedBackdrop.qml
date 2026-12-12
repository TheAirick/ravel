import QtQuick
import Ravel.Shell

// GPU frosted-glass backdrop blur surface for the floating hover-peek sidebar card.
// Captures ONLY the 2x-downsampled strip of `sourceItem` directly underneath this card
// while `active` is true (zero FBO cost when docked!), applies a 25-tap circular blur +
// rounded-rect SDF + frosted dark-glass tint, and falls back cleanly to an opaque surface
// when glass is off or under GraphicsInfo.Software (offscreen smoke/render tests).
Item {
    id: frostedRoot

    property Item sourceItem: null
    property bool active: false
    property real sourceOffsetX: 0
    property real sourceOffsetY: 0
    property real radius: Theme.radiusControl
    property color tintColor: Theme.withA(RavelConfig.popoverColor, 0.84)
    property color opaqueFallbackColor: Theme.withA(RavelConfig.popoverColor, 1.0)
    property color workspaceTint: Theme.workspaceTint
    property color borderColor: Theme.popoverStroke
    property real borderWidth: Theme.borderWidth
    property real blurRadius: 15.0

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool gpuBlurEnabled:
        active && Theme.glassOn && !isSoftwareRenderer && sourceItem !== null && width > 1 && height > 1
    readonly property bool backdropLive: backdropSource.live

    visible: active

    // Narrow 2x-downsampled capture of the live web canvas strip underneath this card.
    // `live` and `sourceItem` are strictly gated on `gpuBlurEnabled` -> zero FBO cost when docked!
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
            Math.max(1, Math.round(frostedRoot.width / 2)),
            Math.max(1, Math.round(frostedRoot.height / 2))
        )
    }

    // Hardware-accelerated frosted-glass blur + SDF rounded corners + hairline rim
    Loader {
        id: blurShaderLoader
        objectName: "frostedBlurShaderLoader"
        anchors.fill: parent
        active: frostedRoot.gpuBlurEnabled
        sourceComponent: ShaderEffect {
            readonly property var source: backdropSource
            readonly property size itemSize: Qt.size(Math.max(1, width), Math.max(1, height))
            readonly property size texelSize: Qt.size(
                1.0 / Math.max(1, backdropSource.textureSize.width),
                1.0 / Math.max(1, backdropSource.textureSize.height)
            )
            readonly property real radius: frostedRoot.radius
            readonly property real blurRadius: frostedRoot.blurRadius
            readonly property real borderWidth: frostedRoot.borderWidth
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
