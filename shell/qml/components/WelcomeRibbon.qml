import QtQuick
import Ravel.Shell

// RAV-201: the ribbon with its ending. Lies over the browser and hides it. At the end the ribbon lands
// on the icon, the real icon takes its place, and the browser opens out of it. Everything on the way
// follows from two numbers, so resizing in the middle of it is fine.
Item {
    id: root

    required property rect words
    required property rect home              // where the icon's small copy rests in the browser
    property color canvas: dark ? "#111318" : "#F3F2F5"
    property real windowRadius: 12
    property alias dark: ribbon.dark
    property alias reducedMotion: ribbon.reducedMotion
    readonly property alias ribbon: ribbon
    readonly property bool ending: phase !== "steps"
    property string phase: "steps"           // "steps", "landing", "opening", "done"

    signal finished()

    function enter() { reset(); ribbon.enter(); }
    function showAt(step: int) { reset(); ribbon.showAt(step); }
    function goTo(step: int) { if (phase === "steps") ribbon.goTo(step, false); }
    // The ending. Quick: after "Skip setup". Any key or click may call finish() at once.
    function end(quick: bool) {
        if (phase !== "steps")
            return;
        if (ribbon.stillsOnly) {
            finish();
            return;
        }
        phase = "landing";
        opening.pace = quick ? .7 : 1;
        ribbon.goTo(5, quick);
    }
    function finish() {
        if (phase === "done")
            return;
        phase = "done";
        opening.stop();
        ribbon.settle();
        finished();
    }
    function reset() {
        opening.stop();
        iconIn = 0;
        open = 0;
        phase = "steps";
    }

    property real iconIn: 0  // the real icon, 0..1
    property real open: 0    // the browser, 0..1
    readonly property rect plate: Qt.rect(ribbon.mark.x + ribbon.mark.width / 32, ribbon.mark.y + ribbon.mark.width / 32, ribbon.mark.width * 15 / 16, ribbon.mark.width * 15 / 16)
    function between(a: real, b: real, t: real): real { return a + (b - a) * t; }

    visible: phase !== "done"

    // The cover: plain canvas with a rounded hole, made from one rectangle's border.
    Rectangle {
        anchors.fill: parent
        visible: root.open <= 0
        color: root.canvas
    }
    Item {
        anchors.fill: parent
        clip: true
        visible: root.open > 0
        Rectangle {
            id: hole
            readonly property real edge: Math.max(root.width, root.height)
            readonly property real holeWidth: root.between(root.plate.width, root.width, root.open)
            readonly property real holeHeight: root.between(root.plate.height, root.height, root.open)
            x: root.between(root.plate.x, 0, root.open) - edge
            y: root.between(root.plate.y, 0, root.open) - edge
            width: holeWidth + 2 * edge
            height: holeHeight + 2 * edge
            radius: edge + root.between(root.ribbon.mark.width * .235, root.windowRadius, root.open)
            border.width: edge
            border.color: root.canvas
            color: "transparent"
            antialiasing: true
        }
    }

    Ribbon {
        id: ribbon
        anchors.fill: parent
        words: root.words
        visible: root.open <= 0
        onLanded: {
            if (root.phase === "landing") {
                root.phase = "opening";
                opening.restart();
            }
        }
    }

    Image {
        readonly property real shown: root.between(root.ribbon.mark.width, root.home.width, root.open)
        x: root.between(root.ribbon.mark.x, root.home.x, root.open)
        y: root.between(root.ribbon.mark.y, root.home.y, root.open)
        width: root.ribbon.mark.width
        height: width
        scale: shown / Math.max(1, width)
        transformOrigin: Item.TopLeft
        opacity: root.iconIn
        visible: opacity > 0
        source: root.phase === "steps" ? "" : root.ribbon.icon // not loaded before it is needed
        asynchronous: true
        sourceSize: Qt.size(Math.ceil(width * Screen.devicePixelRatio), Math.ceil(width * Screen.devicePixelRatio))
        mipmap: true
    }

    SequentialAnimation {
        id: opening
        property real pace: 1
        property real waited: 0
        ParallelAnimation {
            NumberAnimation { target: root; property: "iconIn"; from: 0; to: 1; duration: 170 * opening.pace; easing.type: Easing.Bezier; easing.bezierCurve: [0, 0, .58, 1, 1, 1] }
            SequentialAnimation {
                // Not a PauseAnimation: Qt measures those with another clock, which the picture tests can't step.
                NumberAnimation { target: opening; property: "waited"; from: 0; to: 1; duration: 320 * opening.pace }
                NumberAnimation { target: root; property: "open"; from: 0; to: 1; duration: 580 * opening.pace; easing.type: Easing.Bezier; easing.bezierCurve: [.32, .72, 0, 1, 1, 1] }
            }
        }
        ScriptAction { script: root.finish() }
    }
}
