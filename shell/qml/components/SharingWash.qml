import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// Only the paint lingers. A pooled row or a withdrawn member drops the
// shape immediately, even if it was partway through fading out.
Loader {
    id: wash
    objectName: "sharingWash"
    required property var info
    property color tint: Theme.workspaceAccent
    property double lastGeneration: 0
    enabled: false
    opacity: 0
    active: opacity > 0

    onInfoChanged: {
        const generation = info && info.shared && !info.paused ? info.generation : 0
        if (generation && info.working) {
            fade.stop()
            opacity = 1
        } else if (!generation || generation !== lastGeneration || !Motion.fadesAllowed) {
            fade.stop()
            opacity = 0
        } else if (opacity > 0 && !fade.running) {
            fade.start()
        }
        lastGeneration = generation
    }

    NumberAnimation {
        id: fade
        target: wash
        property: "opacity"
        to: 0
        duration: Motion.sharingFade
        easing.type: Easing.InOutSine
    }

    sourceComponent: Shape {
        id: pill
        property real breath: 0.95
        opacity: Motion.reducedMotion ? 0.7 : breath
        SequentialAnimation on breath {
            running: pill.visible && !Motion.reducedMotion
            loops: Animation.Infinite
            NumberAnimation { from: 0.95; to: 0.35; duration: Motion.sharingBreath; easing.type: Easing.InOutSine }
            NumberAnimation { from: 0.35; to: 0.95; duration: Motion.sharingBreath; easing.type: Easing.InOutSine }
        }

        // Project the pill onto a 125-degree gradient axis.
        readonly property real span: width * 0.819 + height * 0.574
        ShapePath {
            strokeWidth: Theme.borderWidth
            strokeColor: Theme.withA(wash.tint, 0.22)
            fillGradient: LinearGradient {
                x1: 0
                y1: 0
                x2: pill.span * 0.819
                y2: pill.span * 0.574
                GradientStop { position: 0; color: Theme.withA(wash.tint, 0.24) }
                GradientStop { position: 0.52; color: Theme.withA(wash.tint, 0.14) }
                GradientStop { position: 1; color: Theme.withA(wash.tint, 0.055) }
            }
            PathRectangle {
                x: Theme.borderWidth / 2
                y: Theme.borderWidth / 2
                width: Math.max(0, pill.width - Theme.borderWidth)
                height: Math.max(0, pill.height - Theme.borderWidth)
                radius: Theme.radiusRow - Theme.borderWidth / 2
            }
        }
    }
}
