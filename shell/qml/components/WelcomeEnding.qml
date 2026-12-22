import QtQuick
import Ravel.Shell

// RAV-182: from the welcome to the browser. The ribbon sweeps in, folds into the R, the real icon takes
// its place, and the browser opens out of it. With reduced motion, without a graphics card, or on a
// computer that can't keep up, the icon simply fades in and the browser follows.
// Lies over the browser and hides it. finish() may be called at any moment.
Item {
    id: root

    property var findHome: () => Qt.rect(0, 0, 0, 0) // where the icon's small copy rests in the browser; empty: nowhere
    property rect home
    property bool prepared: false   // make the ribbon now, so that it is there when it is needed
    property string phase: "waiting" // "ribbon", "opening", "still", "done"
    property bool browserMayShow: false // from when the cover is whole, the browser is drawn again, unseen
    readonly property alias ribbon: ribbonLoader.item

    signal finished()

    readonly property bool narrow: width < 1080
    readonly property real markSize: narrow ? width * .5 : height * .52
    readonly property rect mark: Qt.rect((narrow ? width / 2 : 314 + (width - 320) / 2) - markSize / 2, height * .47 - markSize / 2, markSize, markSize)
    readonly property rect plate: Qt.rect(mark.x + markSize / 32, mark.y + markSize / 32, markSize * 15 / 16, markSize * 15 / 16)
    readonly property color canvas: Theme.dark ? Theme.canvasBackdrop : Theme.withA(Theme.glass, 1)

    property real iconIn: 0         // the real icon, 0..1
    property real open: 0           // the browser, 0..1
    function between(a: real, b: real, t: real): real { return a + (b - a) * t }

    function begin() {
        if (phase !== "waiting")
            return
        if (!Motion.fadesAllowed) {
            finish()
            return
        }
        prepared = true
        limit.start()
        cover.opacity = 1
        if (Motion.reducedMotion || !ribbon || ribbon.graphics === RibbonItem.None) {
            standStill()
            return
        }
        phase = "ribbon"
        if (ribbon.ready)
            ribbon.run()
        else
            patience.start()
    }
    function standStill() {
        if (phase !== "waiting" && phase !== "ribbon")
            return
        phase = "still"
        patience.stop()
        still.start()
    }
    function finish() {
        if (phase === "done")
            return
        phase = "done"
        browserMayShow = true
        opening.stop()
        still.stop()
        limit.stop()
        patience.stop()
        if (ribbon)
            ribbon.stop()
        finished()
    }

    onWidthChanged: if (phase !== "waiting") finish()
    onHeightChanged: if (phase !== "waiting") finish()
    visible: phase !== "done"

    Timer { id: patience; interval: 300; onTriggered: root.standStill() }
    Timer { id: limit; interval: 7000; onTriggered: root.finish() } // whatever goes wrong, the browser comes

    // The cover: plain canvas, and later the same with a rounded hole, made from one rectangle's border.
    Rectangle {
        id: cover
        anchors.fill: parent
        visible: root.open <= 0
        color: root.canvas
        opacity: 0
        onOpacityChanged: if (opacity >= 1) root.browserMayShow = true
        Behavior on opacity {
            enabled: root.phase === "waiting" || root.phase === "ribbon"
            NumberAnimation { duration: 120 }
        }
    }
    Item {
        anchors.fill: parent
        clip: true
        visible: root.open > 0
        Rectangle {
            readonly property real edge: Math.max(root.width, root.height)
            x: root.between(root.plate.x, 0, root.open) - edge
            y: root.between(root.plate.y, 0, root.open) - edge
            width: root.between(root.plate.width, root.width, root.open) + 2 * edge
            height: root.between(root.plate.height, root.height, root.open) + 2 * edge
            radius: edge + root.between(root.markSize * .235, 12, root.open)
            border.width: edge
            border.color: root.canvas
            color: "transparent"
            antialiasing: true
        }
    }

    Loader {
        id: ribbonLoader
        anchors.fill: parent
        active: root.prepared && !Motion.reducedMotion && root.phase !== "done"
        visible: root.open <= 0 && opacity > 0
        opacity: root.phase === "still" ? 0 : 1
        Behavior on opacity { NumberAnimation { duration: 150 } }
        sourceComponent: Ribbon {
            mark: root.mark
            onReadyChanged: {
                if (ready && root.phase === "ribbon") {
                    patience.stop()
                    run()
                }
            }
            onGraphicsChanged: if (graphics === RibbonItem.None && root.phase === "ribbon") root.standStill()
            onLanded: {
                root.home = root.findHome()
                root.phase = "opening"
                opening.start()
            }
            onTooSlow: root.standStill()
            onOutOfSight: root.finish()
        }
    }

    Image {
        readonly property bool leaves: root.home.width <= 0
        readonly property real shown: root.between(root.markSize, leaves ? 64 : root.home.width, root.open)
        x: root.between(root.mark.x, leaves ? root.mark.x + (root.markSize - 64) / 2 : root.home.x, root.open)
        y: root.between(root.mark.y, leaves ? root.mark.y + (root.markSize - 64) / 2 : root.home.y, root.open)
        width: root.markSize
        height: width
        scale: shown / Math.max(1, width)
        transformOrigin: Item.TopLeft
        opacity: root.iconIn * (leaves ? 1 - root.open : 1)
        visible: opacity > 0
        source: root.prepared ? "qrc:/qt/qml/Ravel/Shell/icons/ravel.svg" : ""
        asynchronous: true
        sourceSize: Qt.size(Math.ceil(width * Screen.devicePixelRatio), Math.ceil(width * Screen.devicePixelRatio))
        mipmap: true
    }

    // Waiting is done with a NumberAnimation of nothing: Qt measures a PauseAnimation with another clock,
    // which the picture tests can't step.
    property real nothing: 0

    ParallelAnimation {
        id: opening
        NumberAnimation { target: root; property: "iconIn"; from: 0; to: 1; duration: 170; easing.type: Easing.Bezier; easing.bezierCurve: Motion.leaveCurve }
        SequentialAnimation {
            NumberAnimation { target: root; property: "nothing"; from: 0; to: 1; duration: 320 }
            NumberAnimation { target: root; property: "open"; from: 0; to: 1; duration: 580; easing.type: Easing.Bezier; easing.bezierCurve: Motion.drawerCurve }
        }
        onFinished: root.finish()
    }
    SequentialAnimation {
        id: still
        NumberAnimation { target: root; property: "nothing"; from: 0; to: 1; duration: 150 }
        NumberAnimation { target: root; property: "iconIn"; from: 0; to: 1; duration: 150; easing.type: Easing.Bezier; easing.bezierCurve: Motion.leaveCurve }
        NumberAnimation { target: root; property: "nothing"; from: 0; to: 1; duration: 800 }
        ParallelAnimation {
            NumberAnimation { target: root; property: "iconIn"; to: 0; duration: 150; easing.type: Easing.Bezier; easing.bezierCurve: Motion.leaveCurve }
            NumberAnimation { target: cover; property: "opacity"; to: 0; duration: 150; easing.type: Easing.Bezier; easing.bezierCurve: Motion.leaveCurve }
        }
        onFinished: root.finish()
    }
}
