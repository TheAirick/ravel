import QtQuick
import Ravel.Shell

// RAV-53 item 1: the active tab pill, one per SidebarList, under the rows in the ListView's
// contentItem. It replaces the fill each TabRow used to draw for itself, so switching tabs glides
// the highlight to the new row (Motion.pillGlide, 165 ms emilEaseOut) instead of blinking.
//
// Relative glide (§5.1 rule 1): the pill sits at `target.y + glideK * glideDY` (likewise height,
// x and width), and only glideK animates, 1 -> 0. The offsets are measured once, when the glide
// starts, so a list that moves during the glide (rows displaced, a folder opening, a tab closing)
// moves the pill's destination with it and never fights the glide.
//
// Rows report themselves with rowActive()/rowInactive(). Both changes of one switch (old row off,
// new row on) arrive in the same turn, in either order. A row that becomes active takes the pill at
// once (so the glide starts on the frame of the switch); a row that stops being active only freezes
// the pill where it is, and the "did anything take over?" decision waits for Qt.callLater. A row
// whose delegate was just created is also settled on Qt.callLater, after the ListView has placed it.
// - a row in this list took over: glide from where the pill is;
// - nothing took over (the active item is now an Essential, a folder tile, a split row, or in
//   another list): fade out where it is (Motion.pillFade, 120 ms), and later fade in at the next
//   row that becomes active. Split rows keep their own active capsule (design item 1);
// - the same row came back (its delegate was destroyed and recreated by scrolling): snap;
// - first row after start-up, a Space switch or a model reset: snap.
// Reduced and Off: jumps and appears at once (item 1: "jumps; no fade").
//
// The pill presses with its row (item 2) on its own PressSpring, about the row's centre: the pill
// is as wide as the list, like the row, and draws its body at the row's pill inset.
Item {
    id: pill
    objectName: "sidebarActivePill"

    property Item target: null
    property string targetKey: ""
    // Where the pill rests while it has no row: it froze there when its row went.
    property real restY: 0
    property real restH: Theme.rowH
    property real restBodyX: 0
    property real restBodyW: 0
    property real restDim: 1.0
    // Relative glide state.
    property real glideK: 0.0
    property real glideDY: 0.0
    property real glideDH: 0.0
    property real glideDX: 0.0
    property real glideDW: 0.0

    property Item _pending: null
    property string _pendingKey: ""
    property bool _snapNext: true
    // False once the list is torn down: a settle queued with Qt.callLater may still run then.
    property bool _alive: true
    Component.onDestruction: pill._alive = false

    readonly property real targetBaseY: target ? target.y + target.shiftY : restY
    readonly property real offsetY: glideK * glideDY
    readonly property bool glideRunning: glideAnim.running
    readonly property bool fadeRunning: fadeAnim.running
    readonly property bool rowPressed: target ? target.pressVisual : false

    y: targetBaseY + offsetY
    height: (target ? target.height : restH) + glideK * glideDH
    opacity: 0.0
    visible: opacity > 0.001
    enabled: false

    property bool frozen: false
    property color accentOverride: "transparent"
    readonly property color effectiveAccent: (pill.frozen && pill.accentOverride.a > 0)
        ? pill.accentOverride
        : Theme.workspaceAccentAnimated

    function rowActive(item, key, fresh) {
        if (pill.frozen)
            return
        pill._pending = item
        pill._pendingKey = key
        if (fresh)
            Qt.callLater(pill._settle)
        else
            pill._settle()
    }

    function rowInactive(item) {
        if (pill.frozen)
            return
        if (pill._pending === item)
            pill._pending = null
        if (pill.target === item) {
            pill._detach()
            Qt.callLater(pill._settle)
        }
    }

    // Returns the list's active TabRow, or null (set by SidebarList).
    property var activeRowFinder: null

    // Space switch or model reset: the next active row is a fresh start, not a move. The active
    // row may already have reported itself (the model reset can come before the Space change), so
    // look it up again once things settle rather than wait for a report that won't come.
    function reset() {
        glideAnim.stop()
        fadeAnim.stop()
        if (pill.target)
            pill._detach()
        pill.targetKey = ""
        pill.opacity = 0.0
        pill._snapNext = true
        Qt.callLater(pill._rescan)
    }

    function _rescan() {
        if (pill._alive !== true || pill.frozen || pill.target || !pill.activeRowFinder)
            return
        var row = pill.activeRowFinder()
        if (row && row.isActive === true && row.activeRowChanged !== undefined)
            pill.rowActive(row, row.rowKey, false)
    }

    // Freezes the pill where it is on screen and lets go of its row.
    function _detach() {
        pill.restY = pill.y
        pill.restH = pill.height
        pill.restBodyX = body.x
        pill.restBodyW = body.width
        pill.restDim = body.opacity
        glideAnim.stop()
        pill.glideK = 0.0
        pill.target = null
    }

    function _fadeTo(value) {
        fadeAnim.stop()
        if (Motion.pillFade <= 0) {
            pill.opacity = value
            return
        }
        if (Math.abs(pill.opacity - value) < 0.001)
            return
        fadeAnim.to = value
        fadeAnim.duration = Motion.pillFade
        fadeAnim.start()
    }

    function _settle() {
        if (pill._alive !== true || pill.frozen)
            return
        var item = pill._pending
        var key = pill._pendingKey
        pill._pending = null
        if (item && item.isActive !== true)
            item = null
        if (!item) {
            // Nothing in this list took over: fade out where the pill is.
            if (!pill.target)
                pill._fadeTo(0.0)
            return
        }
        if (item === pill.target)
            return

        var sameRow = key === pill.targetKey
        var shown = pill.opacity > 0.01 && !(fadeAnim.running && fadeAnim.to < 0.5)
        if (pill.target)
            pill._detach()
        var fromY = pill.y
        var fromH = pill.height
        var fromX = body.x
        var fromW = body.width

        pill.target = item
        pill.targetKey = key
        if (!pill._snapNext && !sameRow && shown && Motion.pillGlide > 0) {
            pill.glideDY = fromY - pill.targetBaseY
            pill.glideDH = fromH - item.height
            pill.glideDX = fromX - item.pillX
            pill.glideDW = fromW - item.pillWidth
            pill.glideK = 1.0
            glideAnim.restart()
            pill._fadeTo(1.0)
        } else if (pill._snapNext || sameRow) {
            fadeAnim.stop()
            pill.glideK = 0.0
            pill.opacity = 1.0
        } else {
            // From outside this list (or Reduced/Off): no flight. Fade in at the row.
            pill.glideK = 0.0
            pill._fadeTo(1.0)
        }
        pill._snapNext = false
    }

    NumberAnimation {
        id: glideAnim
        target: pill
        property: "glideK"
        from: 1.0
        to: 0.0
        duration: Motion.pillGlide
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
    }

    NumberAnimation {
        id: fadeAnim
        target: pill
        property: "opacity"
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
    }

    PressSpring {
        id: pressSpring
        target: pill
        pressed: pill.rowPressed
        pressedScale: Motion.pressScaleRow
        targetShifts: true // in step with its row
    }

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown

    Item {
        id: body
        objectName: "sidebarActivePillBody"
        x: (pill.target ? pill.target.pillX : pill.restBodyX) + pill.glideK * pill.glideDX
        width: Math.max(0, (pill.target ? pill.target.pillWidth : pill.restBodyW) + pill.glideK * pill.glideDW)
        height: pill.height
        // The dragged row is drawn at 35 %; its highlight goes with it. A row the TravelGhost is
        // carrying (RAV-53 item 8) is hidden until the ghost lands, highlight and all.
        opacity: (pill.target
            ? (pill.target.isBeingDragged ? 0.35 : 1.0)
                * (pill.target.travelOpacity !== undefined ? pill.target.travelOpacity : 1.0)
                * (pill.target.pillOpacity !== undefined ? pill.target.pillOpacity : 1.0)
            : pill.restDim)

        // Subtle ambient glow (clean Workspace-accent soft halo, zero dark shadow bleed, RAV-32).
        // An existing analytic SDF shader item, no layer: moving it only moves its node.
        Item {
            objectName: "tabRowActiveGlow"
            anchors.fill: parent

            SoftShadow {
                objectName: "tabRowActiveAccentHalo"
                anchors.fill: parent
                radius: Theme.radiusRow
                // RAV-53 (Erik): the halo stays inside the sidebar's side padding, where the list's
                // clip ends, so it is never cut flat at a side (6 / 8 / 10 px by density).
                spread: Math.min(10.0, Theme.sidebarPadX)
                blurSigma: 0.7 * spread
                offsetY: 0.0
                shadowColor: Theme.withA(pill.effectiveAccent, Theme.dark ? 0.20 : 0.16)
                active: !pill.isSoftwareRenderer
            }
        }

        // Luminous frosted glass with a crisp rim (RAV-32).
        Rectangle {
            id: fill
            objectName: "sidebarActivePillFill"
            anchors.fill: parent
            radius: Theme.radiusRow
            color: Theme.tabActiveFill
            border.width: Theme.borderWidth
            border.color: Qt.tint(Theme.tabActiveBorder, Theme.withA(pill.effectiveAccent, Theme.dark ? 0.22 : 0.18))

            // Restrained top-edge glass highlight.
            Rectangle {
                x: 1
                y: 1
                width: Math.max(0, parent.width - 2)
                height: 1
                radius: 1
                color: Theme.withA(Theme.ink, Theme.dark ? 0.12 : 0.35)
            }
        }
    }
}
