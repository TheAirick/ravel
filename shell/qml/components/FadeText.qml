pragma ComponentBehavior: Bound
import QtQuick
import Ravel.Shell

// Single-line text with a smooth right-edge alpha fade and zero ellipsis (§2.7 & §5.3).
// Supports an optional two-tone secondary text run (RAV-40 §2.3) and left-elision anti-spoof
// mode while remaining 100% backward compatible with existing single-text call sites.
// Enables a GPU shader layer ONLY while overflowing on a hardware-accelerated backend,
// and gracefully falls back to clean clipping under GraphicsInfo.Software (offscreen).
Item {
    id: fadeRoot

    property string text: ""
    property color color: Theme.textRow
    property int fontPixelSize: Theme.fontBody
    property int fontWeight: Theme.fontWeightMedium
    property string secondaryText: ""
    property color secondaryColor: Theme.textTertiary
    property int secondaryWeight: Theme.fontWeightRegular
    property string primaryObjectName: ""
    property string secondaryObjectName: ""
    property bool elideLeftPrimary: false
    // Single-line headers with adjacent controls need an overflow cue without the fade shader.
    property bool elideRightOnSoftware: false
    property real fadeWidth: Theme.fadeW
    property real rightInset: 0

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property real availableWidth: Math.max(0, width - animatedRightInset)
    readonly property bool hasSecondary: secondaryText.length > 0 && !elideLeftPrimary
    readonly property real contentImplicitWidth: label.implicitWidth
        + (hasSecondary && secondaryLoader.item ? secondaryLoader.item.implicitWidth : 0)
    readonly property bool overflowing: width > 1 && contentImplicitWidth > availableWidth + 0.5
    readonly property bool useShaderFade: overflowing && !isSoftwareRenderer && !elideLeftPrimary

    property real animatedRightInset: rightInset
    Behavior on animatedRightInset {
        enabled: !Motion.reducedMotion
        NumberAnimation {
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    implicitWidth: contentImplicitWidth
    implicitHeight: Math.max(label.implicitHeight,
        (hasSecondary && secondaryLoader.item) ? secondaryLoader.item.implicitHeight : 0)

    Item {
        id: textLayerHost
        x: 0
        y: 0
        // Keep the GPU layer size constant so animating rightInset never reallocates the FBO (§5.3).
        // Under software fallback, clip cleanly to availableWidth.
        width: fadeRoot.isSoftwareRenderer ? fadeRoot.availableWidth : fadeRoot.width
        height: fadeRoot.height
        clip: (fadeRoot.isSoftwareRenderer && fadeRoot.overflowing) || fadeRoot.elideLeftPrimary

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
            objectName: fadeRoot.primaryObjectName
            x: 0
            anchors.verticalCenter: parent.verticalCenter
            width: elide !== Text.ElideNone ? fadeRoot.availableWidth : implicitWidth
            text: fadeRoot.text
            color: fadeRoot.color
            font.family: Theme.fontFamily
            font.pixelSize: fadeRoot.fontPixelSize
            font.weight: fadeRoot.fontWeight
            font.hintingPreference: Font.PreferNoHinting
            elide: fadeRoot.elideLeftPrimary ? Text.ElideLeft
                : (fadeRoot.elideRightOnSoftware && fadeRoot.isSoftwareRenderer ? Text.ElideRight : Text.ElideNone)
            wrapMode: Text.NoWrap
            textFormat: Text.PlainText
        }

        Loader {
            id: secondaryLoader
            active: fadeRoot.secondaryText.length > 0 || fadeRoot.secondaryObjectName.length > 0
            anchors.left: label.right
            anchors.top: label.top
            sourceComponent: Text {
                objectName: fadeRoot.secondaryObjectName
                visible: fadeRoot.hasSecondary
                text: fadeRoot.secondaryText
                color: fadeRoot.secondaryColor
                font.family: Theme.fontFamily
                font.pixelSize: fadeRoot.fontPixelSize
                font.weight: fadeRoot.secondaryWeight
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideNone
                wrapMode: Text.NoWrap
                textFormat: Text.PlainText
            }
        }
    }
}
