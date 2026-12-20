// RAV-139: composes the README images from ravel-shell --readme-shots raw grabs.
// Run by scripts/readme-shots.sh as:
//   qml compose.qml -- <raw dir with manifest.json> <out dir> <repo dir>
// Each window grab keeps its alpha, so the glass sidebar shows a blurred, generated wallpaper
// through it, the way a compositor would; the window gets rounded corners and a soft shadow.
// The wallpaper is drawn here from the brand palette (no stock or copyrighted images).
import QtQuick
import QtQuick.Window
import QtQuick.Effects

Window {
    id: win
    width: 640
    height: 400
    visible: true
    color: "#060709"

    readonly property var args: {
        var a = Qt.application.arguments
        var i = a.indexOf("--")
        return i >= 0 ? a.slice(i + 1) : a.slice(a.length - 3)
    }
    readonly property string rawDir: args[0]
    readonly property string outDir: args[1]
    readonly property string repoDir: args[2]
    property var manifest: ({})
    property var queue: []
    property var done: []
    property var job: null
    property bool sheetDone: false
    readonly property bool gpu: GraphicsInfo.api !== GraphicsInfo.Software

    // Brand palette (RAV-4 / packaging icons).
    readonly property color carbonVoid: "#060709"
    readonly property color coldGraphite: "#171A21"
    readonly property color aeroSlate: "#858A92"
    readonly property color vaporWhite: "#E6E7E9"
    readonly property color indigo: "#6E6CF0"

    function rawUrl(file) { return "file://" + rawDir + "/" + file }
    function log(msg) { console.log("compose: " + msg) }

    function shot(name) { return manifest.shots ? manifest.shots[name] : undefined }

    // A job: { out, w, h, theme, main, peek, kind, crop }
    function buildQueue() {
        var q = []
        var W = 2400, H = 1500
        var names = ["hero-dark", "hero-alt-dark", "palette-dark", "start-dark", "split-dark",
                     "settings-dark", "reader-dark", "organizer-dark", "player-dark", "hero-light", "hero-alt-light", "palette-light", "settings-light"]
        for (var i = 0; i < names.length; ++i) {
            var s = shot(names[i])
            if (!s)
                continue
            q.push({ out: names[i] + ".png", w: W, h: H, theme: s.theme, main: s.file, kind: "window" })
        }
        if (shot("mini-main-dark") && shot("mini-peek-dark"))
            q.push({ out: "mini-dark.png", w: W, h: H, theme: "dark", main: shot("mini-main-dark").file,
                     peek: shot("mini-peek-dark").file, kind: "window" })
        var p = shot("player-dark")
        if (p && p.player && p.player.w > 0)
            q.push({ out: "player-detail-dark.png", w: 1600, h: 800, theme: "dark", main: p.file, kind: "detail",
                     focus: p.player, sidebar: p.sidebar })
        var hero = shot("hero-dark")
        if (hero) {
            q.push({ out: "banner.png", w: 2560, h: 1280, theme: "dark", main: hero.file, kind: "banner" })
            q.push({ out: "banner-flat.png", w: 2560, h: 1280, theme: "dark", main: hero.file, kind: "banner-flat" })
        }
        return q
    }

    Component.onCompleted: {
        var xhr = new XMLHttpRequest()
        xhr.open("GET", rawUrl("manifest.json"), false)
        xhr.send()
        manifest = JSON.parse(xhr.responseText)
        queue = buildQueue()
        if (!gpu)
            log("warning: Qt Quick is drawing in software; shadows and glass blur will be missing")
        log(queue.length + " images to compose from " + rawDir)
        next()
    }

    function next() {
        if (queue.length === 0 && !sheetDone && done.length > 0) {
            sheetDone = true
            sheet.files = done.slice()
            job = { out: "contact-sheet.png", w: sheet.width, h: sheet.height, kind: "sheet", theme: "dark" }
            sheetTimer.start()
            return
        }
        if (queue.length === 0) {
            log("done: " + done.join(" "))
            Qt.exit(0)
            return
        }
        job = queue.shift()
        stage.width = job.w
        stage.height = job.h
        settleTimer.tries = 0
        settleTimer.start()
    }

    Timer {
        id: settleTimer
        property int tries: 0
        interval: 120
        repeat: true
        onTriggered: {
            tries++
            if (!stage.ready() && tries < 100)
                return
            stop()
            if (!stage.ready())
                log("warning: " + job.out + " images not ready")
            stage.grabToImage(function(result) {
                var path = outDir + "/" + job.out
                if (!result.saveToFile(path))
                    log("FAILED to save " + path)
                done.push(job.out)
                Qt.callLater(win.next)
            }, Qt.size(job.w, job.h))
        }
    }

    Item {
        id: stage
        width: 2400
        height: 1500
        // Off the visible area: it is only ever grabbed.
        x: win.width
        readonly property var j: win.job || ({ kind: "none", theme: "dark" })
        readonly property bool dark: j.theme !== "light"
        readonly property bool isBanner: j.kind === "banner" || j.kind === "banner-flat"

        function ready() {
            return wallpaper.painted && mainImg.status === Image.Ready
                && (!j.peek || peekImg.status === Image.Ready)
                && (!isBanner || iconImg.status === Image.Ready)
        }

        // ---------- Wallpaper: a soft mesh of the brand palette, with fine grain against banding ----------
        Canvas {
            id: wallpaper
            anchors.fill: parent
            property bool painted: false
            property string key: stage.width + "x" + stage.height + (stage.dark ? "d" : "l")
            onKeyChanged: { painted = false; requestPaint() }
            renderTarget: Canvas.Image
            onPaint: {
                var ctx = getContext("2d")
                var w = width, h = height
                function glow(cx, cy, r, color, alpha) {
                    var g = ctx.createRadialGradient(cx, cy, 0, cx, cy, r)
                    g.addColorStop(0, Qt.rgba(color.r, color.g, color.b, alpha))
                    g.addColorStop(0.55, Qt.rgba(color.r, color.g, color.b, alpha * 0.35))
                    g.addColorStop(1, Qt.rgba(color.r, color.g, color.b, 0))
                    ctx.fillStyle = g
                    ctx.fillRect(0, 0, w, h)
                }
                var base = ctx.createLinearGradient(0, 0, w, h)
                if (stage.dark) {
                    base.addColorStop(0, "#0B0C12")
                    base.addColorStop(0.5, win.carbonVoid)
                    base.addColorStop(1, "#0D0F14")
                } else {
                    base.addColorStop(0, "#F1F1F4")
                    base.addColorStop(1, "#D9DBE1")
                }
                ctx.fillStyle = base
                ctx.fillRect(0, 0, w, h)
                if (stage.dark) {
                    // Colour sits on the left, where the glass sidebar is, so it shows through it
                    // the way a wallpaper does on the desktop.
                    glow(w * 0.12, h * 0.05, w * 0.62, win.indigo, 0.70)
                    glow(w * 0.10, h * 0.52, w * 0.34, Qt.color("#9A6CF5"), 0.85)
                    glow(w * 0.16, h * 1.00, w * 0.40, Qt.color("#2FA7A0"), 0.65)
                    glow(w * 0.92, h * 0.95, w * 0.55, Qt.color("#3B4A7A"), 0.55)
                    glow(w * 0.80, h * 0.10, w * 0.40, win.aeroSlate, 0.20)
                } else {
                    glow(w * 0.10, h * 0.05, w * 0.60, Qt.color("#A9A8FF"), 0.55)
                    glow(w * 0.10, h * 0.55, w * 0.34, Qt.color("#C7A8FF"), 0.75)
                    glow(w * 0.16, h * 1.00, w * 0.40, Qt.color("#8FD8D0"), 0.65)
                    glow(w * 0.95, h * 0.95, w * 0.55, Qt.color("#9FB7E8"), 0.50)
                    glow(w * 0.75, h * 0.0, w * 0.40, Qt.color("#FFFFFF"), 0.60)
                }
                // A faint folded-ribbon light streak, echoing the icon's "R".
                ctx.save()
                ctx.globalAlpha = stage.dark ? 0.04 : 0.22
                ctx.strokeStyle = stage.dark ? win.vaporWhite : "#FFFFFF"
                ctx.lineWidth = h * 0.10
                ctx.lineCap = "round"
                ctx.beginPath()
                ctx.moveTo(-w * 0.05, h * 0.78)
                ctx.bezierCurveTo(w * 0.30, h * 0.40, w * 0.62, h * 1.05, w * 1.05, h * 0.30)
                ctx.stroke()
                ctx.restore()
                // Grain: one or two levels of noise keep the gradients free of bands after compression.
                var img = ctx.getImageData(0, 0, w, h)
                var d = img.data
                for (var i = 0; i < d.length; i += 4) {
                    var n = (Math.random() - 0.5) * 5
                    d[i] += n; d[i + 1] += n; d[i + 2] += n
                }
                ctx.drawImage(img, 0, 0)
                painted = true
            }
        }

        // ---------- Window placement ----------
        // A window grab is 2x of 1440x900; it is shown at 88% of the stage width.
        readonly property real winScale: j.kind === "window" ? (width * 0.86) / Math.max(1, mainImg.sourceSize.width) : 1
        readonly property rect mainRect: {
            if (j.kind === "window") {
                var w = mainImg.sourceSize.width * winScale
                var h = mainImg.sourceSize.height * winScale
                var dx = j.peek ? -width * 0.04 : 0
                return Qt.rect((width - w) / 2 + dx, (height - h) / 2 - (j.peek ? height * 0.03 : 0), w, h)
            }
            if (j.kind === "detail") {
                // Zoomed crop around the player card and the Space dots below it.
                return Qt.rect(0, 0, width, height)
            }
            if (j.kind === "banner") {
                var bw = width * 0.62
                return Qt.rect(width * 0.50, height * 0.20, bw, bw * 900 / 1440)
            }
            if (j.kind === "banner-flat") {
                var fw = width * 0.56
                return Qt.rect(width * 0.47, height * 0.16, fw, fw * 900 / 1440)
            }
            return Qt.rect(0, 0, 0, 0)
        }
        readonly property real radius: j.kind === "detail" ? 0 : 12 * (mainRect.width / 1440)

        Item {
            id: windowGroup
            x: stage.mainRect.x
            y: stage.mainRect.y
            width: stage.mainRect.width
            height: stage.mainRect.height
            visible: stage.j.kind === "window" || stage.isBanner
            transform: Rotation {
                origin.x: 0
                origin.y: windowGroup.height / 2
                axis { x: 0.15; y: 1; z: 0 }
                angle: stage.j.kind === "banner" ? -16 : 0
                distanceToPlane: windowGroup.width * 1.6
            }
            WindowFrame {
                anchors.fill: parent
                source: stage.j.main ? win.rawUrl(stage.j.main) : ""
                imageItem: mainImg
                radius: stage.radius
                backdrop: wallpaper
                dark: stage.dark
            }
        }

        // Mini Ravel floats over the main window, lower right.
        Item {
            id: peekGroup
            visible: !!stage.j.peek
            readonly property real s: stage.winScale * 0.98
            width: peekImg.sourceSize.width * s
            height: peekImg.sourceSize.height * s
            x: stage.mainRect.x + stage.mainRect.width - width * 0.80
            y: stage.mainRect.y + stage.mainRect.height - height * 0.86
            WindowFrame {
                anchors.fill: parent
                source: stage.j.peek ? win.rawUrl(stage.j.peek) : ""
                imageItem: peekImg
                radius: 12 * peekGroup.s / 2
                backdrop: wallpaper
                dark: stage.dark
                shadowStrength: 1.25
            }
        }
        Image { id: mainImg; visible: false; source: stage.j.main ? win.rawUrl(stage.j.main) : ""; cache: false }
        Image { id: peekImg; visible: false; source: stage.j.peek ? win.rawUrl(stage.j.peek) : ""; cache: false }

        // ---------- Player detail: the sidebar's lower part, enlarged on the wallpaper ----------
        Item {
            id: detail
            visible: stage.j.kind === "detail"
            anchors.fill: parent
            readonly property var f: stage.j.focus || ({ x: 0, y: 0, w: 1, h: 1 })
            readonly property real dpr: mainImg.sourceSize.width / 1440
            // The sidebar only, from just above the card down to the window bottom: card, funnel, Space dots.
            readonly property real cropW: (stage.j.sidebar || 308)
            readonly property real cropX: 0
            readonly property real cropY: Math.max(0, f.y - 24)
            readonly property real cropH: 900 - cropY
            // At most 1.5x the grab's own pixels, so the text stays sharp.
            readonly property real scale: Math.min(width * 0.84 / cropW, height * 0.84 / cropH, dpr * 1.5)
            WindowFrame {
                id: detailFrame
                width: detail.cropW * detail.scale
                height: detail.cropH * detail.scale
                anchors.centerIn: parent
                source: stage.j.kind === "detail" ? win.rawUrl(stage.j.main) : ""
                imageItem: mainImg
                sourceClip: Qt.rect(detail.cropX * detail.dpr, detail.cropY * detail.dpr, detail.cropW * detail.dpr, detail.cropH * detail.dpr)
                radius: 12 * detail.scale
                backdrop: wallpaper
                dark: stage.dark
            }
        }

        // ---------- Banner: icon, name and tagline ----------
        Image {
            id: iconImg
            visible: stage.isBanner
            source: stage.isBanner ? "file://" + win.repoDir + "/packaging/icons/hicolor/512x512/apps/ravel.png" : ""
            width: stage.height * 0.20
            height: width
            x: stage.width * 0.075
            y: stage.height * 0.27
            smooth: true
            mipmap: true
        }
        Text {
            id: nameText
            visible: stage.isBanner
            text: "Ravel"
            color: win.vaporWhite
            font.family: "Inter"
            font.weight: Font.Bold
            font.pixelSize: stage.height * 0.17
            font.letterSpacing: -stage.height * 0.17 * 0.035
            x: stage.width * 0.072
            y: iconImg.y + iconImg.height + stage.height * 0.03
        }
        Text {
            visible: stage.isBanner
            text: "Composed for Linux"
            color: Qt.rgba(0.902, 0.906, 0.914, 0.66)
            font.family: "Inter"
            font.weight: Font.Medium
            font.pixelSize: stage.height * 0.058
            font.letterSpacing: -stage.height * 0.058 * 0.01
            x: nameText.x + stage.height * 0.008
            y: nameText.y + nameText.height + stage.height * 0.005
        }
    }

    // Contact sheet: every composed image in a grid with its name.
    Timer {
        id: sheetTimer
        interval: 150
        repeat: true
        property int tries: 0
        onTriggered: {
            tries++
            if (!sheet.ready() && tries < 100)
                return
            stop()
            sheet.grabToImage(function(result) {
                result.saveToFile(outDir + "/contact-sheet.png")
                done.push("contact-sheet.png")
                Qt.callLater(win.next)
            })
        }
    }
    Rectangle {
        id: sheet
        property var files: []
        readonly property int cols: 3
        readonly property int cellW: 760
        readonly property int cellH: cellW * 1500 / 2400 + 44
        x: win.width
        width: cols * cellW + (cols + 1) * 32
        height: 120 + Math.ceil(files.length / cols) * (cellH + 32) + 32
        color: win.carbonVoid
        function ready() {
            for (var i = 0; i < sheetRepeater.count; ++i) {
                var it = sheetRepeater.itemAt(i)
                if (!it || it.status !== Image.Ready)
                    return false
            }
            return sheetRepeater.count === files.length
        }
        Text {
            x: 32; y: 36
            text: "Ravel README shots \u00b7 " + sheet.files.length + " images"
            color: win.vaporWhite
            font.family: "Inter"; font.pixelSize: 34; font.weight: Font.DemiBold
        }
        Repeater {
            id: sheetRepeater
            model: sheet.files
            delegate: Image {
                required property string modelData
                required property int index
                x: 32 + (index % sheet.cols) * (sheet.cellW + 32)
                y: 120 + Math.floor(index / sheet.cols) * (sheet.cellH + 32)
                width: sheet.cellW
                height: sheet.cellH - 44
                source: "file://" + win.outDir + "/" + modelData
                sourceSize.width: sheet.cellW * 2
                fillMode: Image.PreserveAspectFit
                smooth: true
                mipmap: true
                cache: false
                Text {
                    y: parent.height + 10
                    text: parent.modelData.replace(".png", "")
                    color: "#B9BCC2"
                    font.family: "Inter"; font.pixelSize: 22
                }
            }
        }
    }

    // A window on the desktop: shadow, the wallpaper blurred behind its glass, then the grab itself,
    // all clipped to rounded corners with a hairline edge.
    component WindowFrame: Item {
        id: frame
        property url source
        property Image imageItem
        property rect sourceClip: Qt.rect(0, 0, 0, 0)
        property real radius: 24
        property Item backdrop
        property bool dark: true
        property real shadowStrength: 1.0

        // Shadow
        Rectangle {
            id: shadowShape
            anchors.fill: parent
            radius: frame.radius
            color: "black"
            visible: false
            layer.enabled: true
        }
        MultiEffect {
            source: shadowShape
            anchors.fill: parent
            shadowEnabled: true
            shadowColor: frame.dark ? "#000000" : "#2A2F45"
            shadowOpacity: (frame.dark ? 0.75 : 0.35) * Math.min(1, frame.shadowStrength)
            shadowBlur: 1.0
            blurMax: 64
            shadowVerticalOffset: frame.height * 0.035 * frame.shadowStrength
            shadowScale: 1.02
            paddingRect: Qt.rect(frame.width * 0.1, frame.height * 0.1, frame.width * 0.2, frame.height * 0.2)
            autoPaddingEnabled: false
        }

        // Rounded mask
        Rectangle {
            id: mask
            anchors.fill: parent
            radius: frame.radius
            visible: false
            layer.enabled: true
            layer.smooth: true
        }

        // The wallpaper behind the window, blurred like a compositor's glass. Captured with a margin
        // as wide as the blur, so the blur never samples empty space and darkens the frame's edges.
        readonly property real blurPad: 72
        ShaderEffectSource {
            id: behind
            x: -frame.blurPad
            y: -frame.blurPad
            width: frame.width + 2 * frame.blurPad
            height: frame.height + 2 * frame.blurPad
            sourceItem: frame.backdrop
            sourceRect: {
                var p = frame.mapToItem(frame.backdrop, 0, 0)
                return Qt.rect(p.x - frame.blurPad, p.y - frame.blurPad,
                               frame.width + 2 * frame.blurPad, frame.height + 2 * frame.blurPad)
            }
            visible: false
            // Live, so it picks up the wallpaper once the Canvas has painted (a one-shot capture
            // taken at creation is empty and turns the glass black).
            live: true
        }
        Item {
            id: paddedMask
            x: behind.x
            y: behind.y
            width: behind.width
            height: behind.height
            visible: false
            layer.enabled: true
            layer.smooth: true
            Rectangle {
                x: frame.blurPad
                y: frame.blurPad
                width: frame.width
                height: frame.height
                radius: frame.radius
            }
        }
        MultiEffect {
            x: behind.x
            y: behind.y
            width: behind.width
            height: behind.height
            source: behind
            blurEnabled: true
            blur: 1.0
            blurMax: 64
            saturation: 0.35
            autoPaddingEnabled: false
            maskEnabled: true
            maskSource: paddedMask
        }

        // The window grab.
        Item {
            id: content
            anchors.fill: parent
            visible: false
            layer.enabled: true
            layer.smooth: true
            Image {
                anchors.fill: parent
                source: frame.source
                sourceClipRect: frame.sourceClip
                smooth: true
                mipmap: true
                cache: false
            }
        }
        MultiEffect {
            anchors.fill: parent
            source: content
            autoPaddingEnabled: false
            maskEnabled: true
            maskSource: mask
        }

        // Hairline edge.
        Rectangle {
            anchors.fill: parent
            radius: frame.radius
            color: "transparent"
            border.width: Math.max(1, frame.width / 1440)
            border.color: frame.dark ? Qt.rgba(1, 1, 1, 0.10) : Qt.rgba(0, 0, 0, 0.12)
        }
    }
}
