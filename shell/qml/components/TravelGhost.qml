import QtQuick
import Ravel.Shell

// RAV-53 item 8: a tab travels to its new home. Pin, unpin, add to or take out of Essentials, move
// into a folder, or drop after a drag, and a light stand-in (favicon + title, no FBO) flies from
// where the tab was drawn to where it is drawn now; the destination stays hidden until it lands.
//
// The lists report what leaves and arrives while the model changes (one synchronous burst):
//   noteDeparture(tabId, rect, info[, options])  where it was drawn (in this item's parent)
//   noteArrival(tabId, kind)                       it has a new row or tile
// A departure and an arrival of the same tab make a pair: the destination hides at once
// (hiddenTabId / revealOpacity, which rows, tiles and the active pill multiply into their opacity),
// and the flight starts once the views have laid out. Anything unpaired at the end of the burst is
// dropped, except a drop's departure ({ flyHome: true }), which lands on the tab's current place
// (a drop that changed nothing, or a cancelled drag).
//
// Spec (docs/design/rav-53-motion-audit.md item 8): Motion.travel 220 ms on snappyCurve. Mid-flight
// lift: scale +1.5 % and a soft shadow, peaking halfway. Row -> tile: x, y, width, height and radius
// morph together; the title fades out in the first 80 ms; the favicon moves to the tile's centre.
// Tile -> row is the reverse. The destination is found again on every frame (§5.1 rule 1), so a
// list that moves meanwhile moves the landing spot too.
// Reduced: no flight; the destination fades in over 120 ms. Off: nothing (it's simply there).
Item {
    id: travel
    objectName: "travelGhost"

    // function(tabId) -> the Item that draws the tab now (row or tile), or null. Set by Sidebar.
    property var locate: null

    property int hiddenTabId: -1
    property real revealOpacity: 1.0
    readonly property bool flying: flightAnim.running
    readonly property bool revealing: revealAnim.running
    // The flight in progress (for the motion harness and the clips).
    property int flightTabId: -1
    property string flightFromKind: ""
    property string flightToKind: ""

    signal paired(int tabId)
    signal landed(int tabId)

    property var _departures: ({})
    property var _arrivals: ({})
    property bool _burstOpen: false
    property int _pairedTabId: -1

    // ---- what the lists call ----

    // Where an item draws the tab, in this item's parent. Rows draw their highlight over
    // pillX..pillX + pillWidth (the active pill's span), tiles over their whole box.
    function rectOf(item) {
        var px = item.pillX !== undefined ? Number(item.pillX) : 0
        var pw = item.pillWidth !== undefined ? Number(item.pillWidth) : item.width
        var p = item.mapToItem(travel.parent, px, 0)
        return { x: p.x, y: p.y, width: pw, height: item.height }
    }

    function claims(tabId) {
        return tabId >= 0 && tabId === travel.hiddenTabId
    }

    function noteDeparture(tabId, rect, info, options) {
        if (tabId < 0 || !rect || !Motion.fadesAllowed)
            return
        var opts = options || ({})
        var prev = travel._departures[tabId]
        // A drop's own departure (from where the pointer let go) wins over the list's.
        if (prev && prev.override && !opts.override)
            return
        // A drop hides the row at once: whether the model moves it or not, it lands from the drop.
        if (opts.flyHome) {
            if (travel.hiddenTabId >= 0 && travel.hiddenTabId !== tabId)
                travel.finish()
            travel.hiddenTabId = tabId
            travel.revealOpacity = 0.0
        }
        travel._departures[tabId] = {
            rect: rect,
            title: info && info.title ? String(info.title) : "",
            faviconSource: info && info.faviconSource ? String(info.faviconSource) : "",
            isActive: Boolean(info && info.isActive),
            kind: (info && info.kind) ? String(info.kind) : "row",
            fill: (info && info.fill !== undefined) ? info.fill : undefined,
            override: Boolean(opts.override),
            flyHome: Boolean(opts.flyHome)
        }
        travel._openBurst()
        if (travel._arrivals[tabId])
            travel._pair(tabId)
    }

    function noteArrival(tabId, kind) {
        if (tabId < 0 || !Motion.fadesAllowed)
            return
        travel._arrivals[tabId] = String(kind || "row")
        travel._openBurst()
        if (travel._departures[tabId])
            travel._pair(tabId)
    }

    // Ends whatever is in flight at once (the destination shows).
    function finish() {
        flightAnim.stop()
        revealAnim.stop()
        travel._land()
    }

    // ---- pairing ----

    function _openBurst() {
        if (travel._burstOpen)
            return
        travel._burstOpen = true
        Qt.callLater(travel._closeBurst)
    }

    function _closeBurst() {
        travel._burstOpen = false
        for (var key in travel._departures) {
            var d = travel._departures[key]
            if (d && d.flyHome && Number(key) !== travel._pairedTabId && !d.paired)
                travel._pair(Number(key))
        }
        travel._departures = ({})
        travel._arrivals = ({})
        if (travel._pairedTabId >= 0)
            travel._start()
    }

    function _pair(tabId) {
        var d = travel._departures[tabId]
        if (!d || d.paired)
            return
        // One flight at a time: a new pair lands the old one at once.
        if (travel.hiddenTabId >= 0 && travel.hiddenTabId !== tabId)
            travel.finish()
        d.paired = true
        travel._pending = d
        travel._pendingTabId = tabId
        travel._pairedTabId = tabId
        travel.hiddenTabId = tabId
        travel.revealOpacity = 0.0
        travel.paired(tabId)
    }

    property var _pending: null
    property int _pendingTabId: -1

    // ---- flight ----

    property var _from: null
    property Item _dest: null
    property string _destKind: "row"
    property var _lastDest: null

    function _destIsTile(item) {
        return item && (item.tileLineKey !== undefined || String(item.objectName).indexOf("essentialTile_") === 0
            || String(item.objectName).indexOf("folderTile_") === 0)
    }

    function _start() {
        var tabId = travel._pendingTabId
        var from = travel._pending
        travel._pairedTabId = -1
        travel._pending = null
        travel._pendingTabId = -1
        if (tabId < 0 || !from)
            return
        var dest = travel.locate ? travel.locate(tabId) : null
        if (!dest || !dest.visible || dest.width <= 0) {
            travel._land()
            return
        }
        travel.flightTabId = tabId
        travel._from = from
        travel._dest = dest
        travel._destKind = travel._destIsTile(dest) ? "tile" : "row"
        travel.flightFromKind = from.kind
        travel.flightToKind = travel._destKind
        travel._lastDest = travel.rectOf(dest)
        if (Motion.reducedMotion) {
            // No flight: the destination fades in.
            travel.revealOpacity = 0.0
            revealAnim.restart()
            return
        }
        travel.progress = 0.0
        travel.timeK = 0.0
        flightAnim.restart()
    }

    function _land() {
        var tid = travel.hiddenTabId
        travel.hiddenTabId = -1
        travel.revealOpacity = 1.0
        travel.flightTabId = -1
        travel._dest = null
        travel._from = null
        if (tid >= 0)
            travel.landed(tid)
    }

    // Eased (snappy) and linear progress of the flight, animated together.
    property real progress: 0.0
    property real timeK: 0.0

    ParallelAnimation {
        id: flightAnim
        NumberAnimation {
            target: travel
            property: "progress"
            from: 0.0
            to: 1.0
            duration: Motion.travel
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.snappyCurve
        }
        NumberAnimation {
            target: travel
            property: "timeK"
            from: 0.0
            to: 1.0
            duration: Motion.travel
        }
        onFinished: travel._land()
    }

    NumberAnimation {
        id: revealAnim
        target: travel
        property: "revealOpacity"
        from: 0.0
        to: 1.0
        duration: Motion.fade(Motion.reducedFade)
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
        onFinished: travel._land()
    }

    // ---- the stand-in ----

    // Where it lands, found again every frame while it flies.
    readonly property var destRect: travel._lastDest
    onProgressChanged: {
        if (travel._dest && flightAnim.running)
            travel._lastDest = travel.rectOf(travel._dest)
    }
    readonly property var fromRect: travel._from ? travel._from.rect : null
    readonly property real lift: Math.sin(Math.PI * Math.max(0, Math.min(1, travel.timeK)))

    function _lerp(a, b, u) { return a + (b - a) * u }
    function _mixColor(a, b, u) {
        var ca = Qt.color(a)
        var cb = Qt.color(b)
        // From or to nothing: keep the other's hue, so the fill only changes its alpha.
        var ar = ca.a < 0.001 ? cb.r : ca.r, ag = ca.a < 0.001 ? cb.g : ca.g, ab = ca.a < 0.001 ? cb.b : ca.b
        var br = cb.a < 0.001 ? ar : cb.r, bg = cb.a < 0.001 ? ag : cb.g, bb = cb.a < 0.001 ? ab : cb.b
        return Qt.rgba(_lerp(ar, br, u), _lerp(ag, bg, u), _lerp(ab, bb, u), _lerp(ca.a, cb.a, u))
    }
    function _fillFor(kind, active, item) {
        if (kind === "tile") {
            if (item && item.fillA !== undefined)
                return item.fillA
            return Theme.withA(Theme.ink, 0.06)
        }
        return active ? Theme.tabActiveFill : Qt.rgba(0, 0, 0, 0)
    }

    readonly property real _u: travel.progress
    readonly property bool _show: flightAnim.running && travel.fromRect !== null && travel.destRect !== null

    Item {
        id: body
        objectName: "travelGhostBody"
        visible: travel._show
        enabled: false
        x: travel._show ? travel._lerp(travel.fromRect.x, travel.destRect.x, travel._u) : 0
        y: travel._show ? travel._lerp(travel.fromRect.y, travel.destRect.y, travel._u) : 0
        width: travel._show ? travel._lerp(travel.fromRect.width, travel.destRect.width, travel._u) : 0
        height: travel._show ? travel._lerp(travel.fromRect.height, travel.destRect.height, travel._u) : 0
        scale: 1.0 + Motion.travelLift * travel.lift
        transformOrigin: Item.Center

        readonly property string fromKind: travel._from ? travel._from.kind : "row"
        readonly property string toKind: travel._destKind
        readonly property real radiusNow: travel._lerp(fromKind === "tile" ? Theme.radiusControl : Theme.radiusRow,
            toKind === "tile" ? Theme.radiusControl : Theme.radiusRow, travel._u)

        SoftShadow {
            objectName: "travelGhostShadow"
            anchors.fill: parent
            radius: body.radiusNow
            blurSigma: 10.0
            spread: 24.0
            offsetY: 6.0
            opacity: travel.lift
            active: travel._show && travel.lift > 0.01
        }

        Rectangle {
            id: surface
            objectName: "travelGhostSurface"
            anchors.fill: parent
            radius: body.radiusNow
            readonly property color fromFill: (travel._from && travel._from.fill !== undefined)
                ? travel._from.fill
                : travel._fillFor(body.fromKind, travel._from ? travel._from.isActive : false, null)
            readonly property color toFill: travel._fillFor(body.toKind, travel._dest ? Boolean(travel._dest.isActive) : false, travel._dest)
            // The lift shows as a card under the tab mid-flight (Theme.popover), peaking halfway.
            readonly property color baseFill: travel._mixColor(fromFill, toFill, travel._u)
            color: travel._mixColor(baseFill, Theme.popover, 0.85 * travel.lift)
            border.width: Theme.borderWidth
            border.color: Theme.withA(Theme.strokeStrong, (travel._from && travel._from.override)
                ? Math.max(1.0 - travel._u, travel.lift) * Theme.strokeStrong.a
                : travel.lift * Theme.strokeStrong.a)

            // Favicon: at the row's left padding, or the tile's centre; it moves between them.
            Item {
                id: fav
                objectName: "travelGhostFavicon"
                width: Theme.favicon
                height: Theme.favicon
                readonly property real fromCx: body.fromKind === "tile" ? surface.width / 2 : Theme.rowPadL + Theme.favicon / 2
                readonly property real toCx: body.toKind === "tile" ? surface.width / 2 : Theme.rowPadL + Theme.favicon / 2
                x: Math.round(travel._lerp(fromCx, toCx, travel._u) - width / 2)
                anchors.verticalCenter: parent.verticalCenter

                Image {
                    id: favImg
                    anchors.fill: parent
                    source: travel._from ? travel._from.faviconSource : ""
                    asynchronous: false
                    cache: true
                    smooth: true
                    sourceSize: Qt.size(36, 36)
                    fillMode: Image.PreserveAspectFit
                    visible: status === Image.Ready
                }
                Rectangle {
                    anchors.fill: parent
                    radius: 4
                    color: Theme.fillMuted
                    visible: favImg.status !== Image.Ready
                    Text {
                        anchors.centerIn: parent
                        text: (travel._from && travel._from.title.length > 0) ? travel._from.title.charAt(0).toUpperCase() : "R"
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall - 1
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }
            }

            // Title: shown on rows; row -> tile fades it out over the first 80 ms, tile -> row
            // fades it in over the last 80 ms.
            FadeText {
                objectName: "travelGhostTitle"
                x: fav.x + fav.width + Theme.iconTextGap
                width: Math.max(0, parent.width - x - Theme.rowPadL)
                height: parent.height
                readonly property real fadeK: Motion.travel > 0 ? Motion.travelTitleFade / Motion.travel : 1.0
                opacity: {
                    var t = travel.timeK
                    if (body.fromKind === "row" && body.toKind === "row")
                        return 1.0
                    if (body.fromKind === "row")
                        return Math.max(0, 1.0 - t / fadeK)
                    if (body.toKind === "row")
                        return Math.max(0, Math.min(1, (t - (1.0 - fadeK)) / fadeK))
                    return 0.0
                }
                visible: opacity > 0.001
                text: travel._from ? travel._from.title : ""
                color: (travel._from && travel._from.isActive) ? Theme.textPrimary : Theme.textRow
                fontPixelSize: Theme.fontBody
                fontWeight: Theme.fontWeightMedium
            }
        }
    }
}
