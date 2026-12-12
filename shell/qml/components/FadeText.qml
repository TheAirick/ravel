import QtQuick
import Ravel.Shell

// Single-line text with a smooth right-edge alpha fade and zero ellipsis (§2.7 & §5.3).
// Enables a GPU shader layer ONLY while overflowing on a hardware-accelerated backend,
// and gracefully falls back to clean clipping under GraphicsInfo.Software (offscreen).
Item {
    id: fadeRoot

    property string text: ""
    property color color: Theme.textRow
    property int fontPixelSize: Theme.fontBody
    property int fontWeight: Theme.fontWeightMedium
    property real fadeWidth: Theme.fadeW
    property real rightInset: 0

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property real availableWidth: Math.max(0, width - animatedRightInset)
    readonly property real contentImplicitWidth: label.implicitWidth
    readonly property bool overflowing: width > 1 && label.implicitWidth > availableWidth + 0.5
    readonly property bool useShaderFade: overflowing && !isSoftwareRenderer

    property real animatedRightInset: rightInset
    Behavior on animatedRightInset {
        NumberAnimation {
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    implicitWidth: label.implicitWidth
    implicitHeight: label.implicitHeight

    Item {
        id: textLayerHost
        x: 0
        y: 0
        // Keep the GPU layer size constant so animating rightInset never reallocates the FBO (§5.3).
        // Under software fallback, clip cleanly to availableWidth.
        width: fadeRoot.isSoftwareRenderer ? fadeRoot.availableWidth : fadeRoot.width
        height: fadeRoot.height
        clip: fadeRoot.isSoftwareRenderer && fadeRoot.overflowing

        layer.enabled: fadeRoot.useShaderFade
        layer.smooth: true
        layer.effect: Component {
            ShaderEffect {
                property real fadeEnd: fadeRoot.width > 0.5
                    ? Math.max(0.0, Math.min(1.0, (fadeRoot.width - fadeRoot.animatedRightInset) / fadeRoot.width))
                    : 1.0
                property real fadeStart: fadeRoot.width > 0.5
                    ? Math.max(0.0, Math.min(fadeEnd, (fadeRoot.width - fadeRoot.animatedRightInset - fadeRoot.fadeWidth) / fadeRoot.width))
                    : 1.0
                fragmentShader: "qrc:/ravel/shaders/fade_right.frag.qsb"
            }
        }

        Text {
            id: label
            x: 0
            anchors.verticalCenter: parent.verticalCenter
            text: fadeRoot.text
            color: fadeRoot.color
            font.family: Theme.fontFamily
            font.pixelSize: fadeRoot.fontPixelSize
            font.weight: fadeRoot.fontWeight
            font.hintingPreference: Font.PreferNoHinting
            elide: Text.ElideNone
            wrapMode: Text.NoWrap
            textFormat: Text.PlainText
        }
    }
}
