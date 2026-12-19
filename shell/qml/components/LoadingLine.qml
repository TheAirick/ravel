import QtQuick
import Ravel.Shell

// 2 px loading progress line inside the bottom edge of UrlPill (§2.4 & §5.2).
// Uses pure Qt Quick animations (zero Timer-driven animation per §5.3).
Item {
    id: root

    property bool isLoading: false
    property real loadProgress: 0.0

    property real visualProgress: 0.0
    property real visualOpacity: 0.0

    implicitHeight: Theme.loadingLineH
    height: Theme.loadingLineH
    visible: visualOpacity > 0.001

    onIsLoadingChanged: {
        if (isLoading) {
            finishAnim.stop()
            simAnim.stop()
            visualOpacity = 1.0
            visualProgress = Math.max(0.08, loadProgress)
            if (loadProgress <= 0.0)
                simAnim.start()
        } else {
            simAnim.stop()
            if (visualOpacity > 0.0)
                finishAnim.start()
        }
    }

    onLoadProgressChanged: {
        if (isLoading && loadProgress > 0.0 && loadProgress < 1.0) {
            simAnim.stop()
            visualProgress = Math.max(visualProgress, loadProgress)
        }
    }

    NumberAnimation {
        id: simAnim
        target: root
        property: "visualProgress"
        to: 0.80
        duration: Motion.loadingSimulate
        easing.type: Easing.OutCubic
    }

    SequentialAnimation {
        id: finishAnim

        NumberAnimation {
            target: root
            property: "visualProgress"
            to: 1.0
            duration: Motion.loadingFinish
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }

        NumberAnimation {
            target: root
            property: "visualOpacity"
            to: 0.0
            duration: Motion.loadingFade
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }

        ScriptAction {
            script: root.visualProgress = 0.0
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: Math.round(parent.width * Math.max(0.0, Math.min(1.0, root.visualProgress)))
        radius: 1
        color: Theme.withA(Theme.workspaceAccentAnimated, 0.85)
        opacity: root.visualOpacity
    }
}
