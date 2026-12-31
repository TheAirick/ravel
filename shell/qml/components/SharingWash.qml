import QtQuick
import QtQuick.Shapes
import Ravel.Shell

// The model owns the deadline. A finish, withdrawal or delegate change
// must drop the old shape immediately, including during a breath.
Loader {
    id: wash
    objectName: "sharingWash"
    required property var info
    property color tint: Theme.workspaceAccent
    enabled: false
    active: !!(info && info.working && !info.paused)
    opacity: active ? 1 : 0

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
