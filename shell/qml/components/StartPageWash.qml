import QtQuick
import Ravel.Shell

// Smooth, dithered radial Space glow for StartPage (RAV-83).
// Draws once via start_page_wash.frag.qsb on GPU, or caches a matching physical-pixel
// QImage under GraphicsInfo.Software so neither path shows 8-bit banding.
Item {
    id: washRoot

    property color backdropColor: Theme.canvasBackdrop
    property color accentColor: Theme.workspaceAccent
    property real topAlpha: Theme.dark ? 0.22 : 0.12
    property real bottomAlpha: Theme.dark ? 0.13 : 0.07
    property real cornerRadius: 0
    property bool active: true

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool gpuWashEnabled:
        active && !isSoftwareRenderer && width > 1 && height > 1

    Loader {
        id: washShaderLoader
        objectName: "startPageWashShaderLoader"
        anchors.fill: parent
        active: washRoot.gpuWashEnabled
        sourceComponent: ShaderEffect {
            readonly property size itemSize: Qt.size(Math.max(1, width), Math.max(1, height))
            readonly property real cornerRadius: washRoot.cornerRadius
            readonly property real topAlpha: washRoot.topAlpha
            readonly property real bottomAlpha: washRoot.bottomAlpha
            readonly property color backdropColor: washRoot.backdropColor
            readonly property color accentColor: washRoot.accentColor
            fragmentShader: "qrc:/ravel/shaders/start_page_wash.frag.qsb"
        }
    }

    Loader {
        id: washSoftwareLoader
        objectName: "startPageWashSoftwareLoader"
        anchors.fill: parent
        active: washRoot.active && !washRoot.gpuWashEnabled && width > 1 && height > 1
        sourceComponent: StartPageWashItem {
            backdropColor: washRoot.backdropColor
            accentColor: washRoot.accentColor
            topAlpha: washRoot.topAlpha
            bottomAlpha: washRoot.bottomAlpha
            cornerRadius: washRoot.cornerRadius
        }
    }
}
