import QtQuick
import QtQuick.Shapes
import QtQuick.Templates as T
import Ravel.Shell

// RAV-182: the welcome. A first screen, four quick choices, and the ending that opens the browser
// (WelcomeEnding.qml). Every choice is an ordinary setting, written the moment it is made; copying
// bookmarks and connecting a launcher happen when their step is left. Loaded only while it is open.
T.Popup {
    id: welcome

    required property var tabManager
    required property var targetWindow
    property Item startPage: null            // where the icon ends up, when it is on screen

    readonly property bool coversBrowser: !ending.browserMayShow
    readonly property bool iconTravels: ending.phase === "ribbon" || ending.phase === "opening"
    readonly property bool leaving: ending.phase !== "waiting"
    readonly property alias ending: ending

    property int step: 0                     // 0: the first screen, 1 to 4: the choices
    property var seen: []
    property string busy: ""                 // what is being done right now, on the button
    property string problem: ""              // why this step can't be left yet
    property int wanted: 0

    // "Not now" goes back to these: what was set before the welcome changed anything, also when it was
    // closed halfway since.
    property var before: ({})

    parent: targetWindow.contentItem
    width: parent.width
    height: parent.height
    popupType: T.Popup.Item
    z: 240
    modal: true
    dim: false
    focus: true
    padding: 0
    margins: 0
    closePolicy: T.Popup.NoAutoClose
    visible: true

    Component.onCompleted: {
        var kept = OnboardingManager.before
        before = { look: RavelConfig.themeMode, engine: RavelConfig.searchEngine, url: RavelConfig.searchCustomUrl,
            provider: RavelConfig.paletteProvider, box: RavelConfig.paletteEnabled, ai: RavelConfig.automationRights(aiSpace) }
        if (!OnboardingManager.again && OnboardingManager.seen.length > 0) { // goes on where it was left
            var ravels = { look: "system", engine: "duckduckgo", provider: "builtin", box: true, ai: { on: false, space: true } }
            before = Object.assign({}, before, ravels, kept)
            if (RavelConfig.paletteProvider !== "builtin" && RavelConfig.paletteProvider !== OnboardingManager.connected)
                toConnect = RavelConfig.paletteProvider
        } else if (kept.ai && (ai === "look" || ai === "act")) {
            before.ai = kept.ai // an earlier second look was closed after picking this
        }
        // A second look that changes nothing leaves nothing behind.
        OnboardingManager.keepBefore(OnboardingManager.again ? {} : before)
        seen = OnboardingManager.seen
        stays = OnboardingManager.broughtFrom
        connectedHere = OnboardingManager.connected
        PaletteProvider.refreshLaunchers()
        arrive(OnboardingManager.step)
    }
    Component.onDestruction: {
        BrowserImportService.setToolbarFolder("")
        if (importBefore) { // Settings > Import may be open underneath
            BrowserImportService.setTarget(importBefore.space, importBefore.mode)
            if (importBefore.source !== "")
                BrowserImportService.previewSource(importBefore.source)
        }
    }

    // ---- going from step to step ----

    function arrive(to) {
        if (to > 4) {
            end()
            return
        }
        step = to
        if (step > 0 && seen.indexOf(step) < 0)
            seen = seen.concat([step])
        if (step > 0)
            lookForBrowsers()
        saveSoon.restart()
        stepLoader.show()
    }

    // Leaves this step for another, or for the browser (5), once what it asked for is done.
    function go(to) {
        if (busy !== "" || leaving || to === step || to < 0)
            return
        problem = ""
        wanted = to
        if (step === 1 && customPicked && RavelConfig.searchEngine !== "custom") {
            if (to === 2) {
                problem = ownAddress.length > 0 ? RavelConfig.validateSearchCustomUrl(ownAddress) : qsTr("Type an address first, or pick another search.")
                return
            }
            customPicked = false
        }
        if (step === 2 && from !== copied)
            bring()
        else if (step === 3 && (toConnect !== "" || (connectedHere !== "" && connectedHere !== RavelConfig.paletteProvider)))
            connectBox()
        else
            arrive(to)
    }
    function next() { go(step + 1) }
    function skip() {
        if (busy !== "")
            wanted = 5 // as soon as that is done
        go(5)
    }
    function notNow() {
        if (busy !== "")
            return
        if (step === 1) {
            customPicked = false
            if (RavelConfig.themeMode !== before.look)
                RavelConfig.setThemeMode(before.look)
            if (before.engine === "custom" && RavelConfig.searchCustomUrl !== before.url)
                RavelConfig.setSearchCustomUrl(before.url)
            if (RavelConfig.searchEngine !== before.engine)
                RavelConfig.setSearchEngine(before.engine)
        } else if (step === 2) {
            from = ""
        } else if (step === 3) {
            toConnect = ""
            if (RavelConfig.paletteProvider !== before.provider)
                RavelConfig.setPaletteProvider(before.provider)
            if (RavelConfig.paletteEnabled !== before.box)
                RavelConfig.setPaletteEnabled(before.box)
        } else if (step === 4) {
            putAiBack(noMoreThanShown(before.ai))
        }
        next()
    }

    function end() {
        problem = ""
        saveSoon.stop()
        // The settings first: until they are on disk, a crash needs what was there before.
        RavelConfig.flushPendingWrites()
        OnboardingManager.complete(!RavelConfig.hasUnsavedChanges())
        OnboardingManager.justFinished = Boolean(startPage && startPage.visible)
        shell.enabled = false
        shell.opacity = 0
        ending.forceActiveFocus()
        ending.begin()
    }

    function saveNow() {
        OnboardingManager.saveProgress(step, seen, brought, connectedHere)
    }
    Timer {
        id: saveSoon // after the step is on screen
        interval: 300
        onTriggered: welcome.saveNow()
    }

    // ---- 1: look and search ----

    property bool customPicked: RavelConfig.searchEngine === "custom"
    property string ownAddress: RavelConfig.searchCustomUrl
    readonly property var engines: [
        { id: "duckduckgo", name: "DuckDuckGo" }, { id: "kagi", name: "Kagi" }, { id: "google", name: "Google" },
        { id: "brave", name: "Brave" }, { id: "startpage", name: "Startpage" },
        { id: "perplexity", name: "Perplexity" }, { id: "custom", name: qsTr("Custom") }
    ]
    readonly property string engine: customPicked ? "custom" : RavelConfig.searchEngine

    function pickEngine(id) {
        problem = ""
        customPicked = id === "custom"
        if (customPicked)
            useOwnAddress(ownAddress)
        else
            RavelConfig.setSearchEngine(id)
    }
    function useOwnAddress(address) {
        ownAddress = address.trim()
        problem = ""
        if (ownAddress.length > 0 && RavelConfig.validateSearchCustomUrl(ownAddress).length === 0) {
            RavelConfig.setSearchCustomUrl(ownAddress)
            RavelConfig.setSearchEngine("custom")
        }
    }

    // ---- 2: bookmarks ----

    property var browsers: []        // { id, name, detail }: the ones with something to bring
    property var toRead: null        // not looked for yet, or the ones still to be read
    property string readingNow: ""
    property bool looking: true
    property string from: ""         // the one picked
    property string copied: ""       // the one whose bookmarks are in Ravel
    property var stays: []           // names of the ones brought before Ravel was closed halfway: they stay
    readonly property var brought: copied !== "" ? stays.concat([nameOf(copied)]) : stays
    property bool copyWhenRead: false
    property var importBefore: null  // what Settings had picked to import, and where to
    property string intoSpace: ""    // the Space they go to, when that isn't the one on screen

    function lookForBrowsers() {
        if (toRead !== null)
            return
        toRead = []
        var was = BrowserImportService.target()
        importBefore = { space: was[0], mode: was[1], source: String(BrowserImportService.preview.sourceId || "") }
        // Sandboxed Spaces and the helper's own take no bookmarks.
        var spaces = BrowserImportService.eligibleTargetSpaces()
        var here = spaces.length === 0 || spaces.some(s => s.isActive)
        intoSpace = here ? "" : spaces[0].name
        BrowserImportService.setTarget(spaces.length === 0 ? "new" : here ? "current" : spaces[0].id, "pinned")
        BrowserImportService.refreshSources()
    }
    function nameOf(id) {
        for (var i = 0; i < browsers.length; ++i)
            if (browsers[i].id === id)
                return browsers[i].name
        return ""
    }
    function count(n, one, many) { return n === 1 ? one : many.arg(Number(n).toLocaleString(Qt.locale(), "f", 0)) }
    function readNext() {
        readingNow = ""
        if (toRead.length === 0) {
            looking = false
            return
        }
        var first = toRead[0]
        toRead = toRead.slice(1)
        readingNow = first.id
        BrowserImportService.previewSource(first.id)
    }
    function hasRead(p) {
        var parts = []
        if (p.bookmarks > 0)
            parts.push(count(p.bookmarks, qsTr("1 bookmark"), qsTr("%1 bookmarks")))
        if (p.pinned + p.essentials > 0)
            parts.push(count(p.pinned + p.essentials, qsTr("1 pinned tab"), qsTr("%1 pinned tabs")))
        if (p.openTabs > 0)
            parts.push(count(p.openTabs, qsTr("1 open tab"), qsTr("%1 open tabs")))
        if (parts.length === 0) // nothing there, or not readable
            return
        var last = parts.pop()
        var detail = parts.length > 0 ? qsTr("%1 and %2").arg(parts.join(", ")).arg(last) : last
        if (p.truncated)
            detail = qsTr("%1 (Ravel brings the first 2,000)").arg(detail)
        if (stays.indexOf(sourceNames[readingNow]) < 0)
            browsers = browsers.concat([{ id: readingNow, name: sourceNames[readingNow], detail: detail }])
    }
    property var sourceNames: ({})

    function bring() {
        if (copied !== "") {
            var still = brought
            copied = ""
            if (!BrowserImportService.undoLastImport())
                stays = still
            saveNow()
        }
        if (from === "") {
            arrive(wanted)
            return
        }
        if (readingNow !== "") { // this one goes first; the other is read again afterwards
            toRead = [{ id: readingNow }].concat(toRead)
            readingNow = ""
        }
        busy = qsTr("Bringing them…")
        copyWhenRead = true
        var p = BrowserImportService.preview
        if (p.sourceId === from && !p.reading)
            copyNow(p)
        else
            BrowserImportService.previewSource(from)
    }
    function copyNow(p) {
        copyWhenRead = false
        var name = nameOf(from)
        var readable = String(p.error || "").length === 0, ok = readable
        if (readable) {
            BrowserImportService.setToolbarFolder(qsTr("From %1").arg(name))
            BrowserImportService.importSelected()
            BrowserImportService.setToolbarFolder("")
            ok = BrowserImportService.lastResult.variant !== "danger"
        }
        busy = ""
        if (ok) {
            copied = from
            saveNow()
            arrive(wanted)
        } else {
            from = ""
            problem = (readable ? qsTr("Ravel couldn't add the bookmarks from %1, so nothing was copied.")
                : qsTr("Ravel couldn't read the bookmarks from %1, so nothing was copied.")).arg(name)
        }
        if (looking)
            readNext()
    }
    Connections {
        target: BrowserImportService
        function onScanningChanged() {
            if (BrowserImportService.scanning || welcome.toRead === null)
                return
            var all = BrowserImportService.sources.filter(s => s.kind !== "html" && String(s.disabledReason || "") === "")
            var names = {}
            for (var i = 0; i < all.length; ++i) {
                var several = all.filter(s => s.browserName === all[i].browserName).length > 1
                names[all[i].sourceId] = several ? all[i].browserName + ", " + all[i].profileName : String(all[i].browserName)
            }
            welcome.sourceNames = names
            welcome.browsers = []
            welcome.toRead = all.map(s => ({ id: String(s.sourceId) }))
            welcome.readNext()
        }
        function onPreviewChanged() {
            var p = BrowserImportService.preview
            if (p.reading || !p.sourceId)
                return
            if (welcome.copyWhenRead && p.sourceId === welcome.from) {
                welcome.copyNow(p)
            } else if (p.sourceId === welcome.readingNow && !welcome.copyWhenRead) {
                welcome.hasRead(p)
                welcome.readNext()
            }
        }
    }

    // ---- 3: one shortcut ----

    property string toConnect: ""     // picked, and not told about Ravel yet
    property string connectedHere: "" // told about Ravel in this welcome
    readonly property var boxes: PaletteProvider.detectedLaunchers.map(l => ({ id: String(l.id), name: boxName(l.id) }))

    function boxName(id) { return PaletteProvider.displayNameForProvider(id).replace(/ \(.*\)$/, "") }
    // What each one does once `ravel launchers connect` has told it about Ravel.
    function boxDetail(id) {
        if (id === "runic")
            return qsTr("Already on this computer. Your usual shortcut finds Ravel's tabs too.")
        if (id === "krunner")
            return qsTr("Already on this computer. It finds Ravel's tabs too, after your next login. It needs python3-dbus.")
        if (id === "walker")
            return qsTr("Already on this computer. It gets a Ravel menu with your tabs, after your next login.")
        if (id === "vicinae")
            return qsTr("Already on this computer. Run “Reload Script Directories” in it once, then pick “Ravel Tabs”.")
        return qsTr("Already on this computer. Pick “Ravel Tabs” in it to find your tabs.")
    }
    function pickBox(id) {
        problem = ""
        RavelConfig.setPaletteProvider(id)
        RavelConfig.setPaletteEnabled(id !== "builtin")
        toConnect = id === "builtin" || id === connectedHere ? "" : id
    }
    function connectBox() {
        if (connectedHere !== "") {
            LauncherHookup.disconnectFrom(connectedHere)
            connectedHere = ""
        }
        if (toConnect === "") {
            arrive(wanted)
            return
        }
        busy = qsTr("Connecting…")
        LauncherHookup.connectTo(toConnect)
    }
    Connections {
        target: LauncherHookup
        function onConnected(launcher, ok, changed) {
            if (launcher !== welcome.toConnect || welcome.busy === "")
                return
            welcome.toConnect = ""
            welcome.busy = ""
            if (ok) {
                if (changed) {
                    welcome.connectedHere = launcher
                    welcome.saveNow()
                }
                welcome.arrive(welcome.wanted)
            } else {
                var was = welcome.before
                RavelConfig.setPaletteProvider(was.provider)
                RavelConfig.setPaletteEnabled(was.box)
                if (welcome.wanted > 4) // on the way out
                    welcome.arrive(welcome.wanted)
                else
                    welcome.problem = (was.provider === "builtin" && was.box ? qsTr("Ravel couldn't connect to %1, so its own box stays on.")
                        : qsTr("Ravel couldn't connect to %1, so everything stays as it was.")).arg(welcome.boxName(launcher))
            }
        }
    }

    // ---- 4: AI ----

    readonly property string aiSpace: "automation" // the Space the helper works in
    readonly property string ai: {
        var a = RavelConfig.automationRevision, now = aiNow()
        if (!now.on)
            return "off"
        if (!now.space || now.web !== "public")
            return "other"
        return now.trust === "read-only" ? "look" : now.trust === "full-control" ? "act" : "other"
    }
    // Only said when it is so: Settings can let a helper into other Spaces.
    readonly property bool aiKeepsToItself: {
        var a = RavelConfig.automationRevision
        return RavelConfig.automationDefaultTrust === "off"
            && RavelConfig.configuredAutomationSpaceKeys().every(id => id === aiSpace || tabManager.workspaceNameForId(id) === ""
                || RavelConfig.spaceAutomationTrust(id) === "off")
    }
    // Whose logins it uses, in the words of Settings.
    readonly property string aiLogins: {
        var a = RavelConfig.automationRevision
        if (!RavelConfig.automationSpaceEnabled)
            return ""
        if (AgentSessionStore.sharedLoginsText !== "")
            return AgentSessionStore.sharedLoginsText + " " + AgentSessionStore.switchOffText
        return AgentSessionStore.ownLoginsText(RavelConfig.spaceEffectiveLoginsMode(aiSpace), AgentSessionStore.state)
            || qsTr("Agents use your logins, only on Allowed websites.")
    }
    function aiNow() {
        return { on: RavelConfig.automationEnabled, space: RavelConfig.automationSpaceEnabled,
            trust: RavelConfig.spaceAutomationTrust(aiSpace), web: RavelConfig.spaceWebMode(aiSpace) }
    }
    // "Not now" goes back to what was there, but a helper never ends up with more than the screen shows
    // (RAV-245): what is off stays off, and "look" doesn't turn back into "act".
    function noMoreThanShown(was) {
        var now = aiNow()
        if (!was.on || !now.on)
            return Object.assign({}, was, { on: false })
        var rank = trust => ["off", "read-only", "full-control"].indexOf(trust || RavelConfig.automationDefaultTrust)
        return Object.assign({}, was, {
            space: was.space && now.space,
            trust: rank(was.trust) > rank(now.trust) ? now.trust : was.trust,
            web: was.web === "public" && now.web !== "public" ? now.web : was.web
        })
    }
    function putAiBack(to) {
        RavelConfig.setAutomationRights(aiSpace, to)
        if (to.on && to.space)
            tabManager.ensureAutomationSpace()
    }
    function pickAi(level) {
        // What was there goes to disk before anything changes, so that it can always be put back.
        OnboardingManager.keepBefore(before)
        saveNow()
        if (level === "off") { // no more rights than before, for when AI is switched on in Settings one day
            putAiBack(Object.assign({}, before.ai, { on: false }))
            return
        }
        // What it may do first, and only then the switch that lets it in.
        RavelConfig.setAutomationSpaceEnabled(true)
        RavelConfig.setSpaceAutomationTrust(aiSpace, level === "look" ? "read-only" : "full-control")
        RavelConfig.setSpaceWebMode(aiSpace, "public")
        RavelConfig.setAutomationEnabled(true)
        tabManager.ensureAutomationSpace()
    }
    readonly property string uploads: {
        var f = RavelConfig.automationUploadFolders
        return f.length === 0 ? qsTr("My helper can also click and type.")
            : f.length === 2 && f.indexOf("~/Pictures") >= 0 && f.indexOf("~/Downloads") >= 0
                ? qsTr("My helper can also click, type, and upload files from Pictures and Downloads.")
            : qsTr("My helper can also click, type, and upload files from the folders you picked in Settings.")
    }

    // ---- what the list says ----

    function answer(k) {
        if (seen.indexOf(k) < 0)
            return ""
        if (k === 1) {
            var look = RavelConfig.themeMode === "dark" ? qsTr("Dark") : RavelConfig.themeMode === "light" ? qsTr("Light") : qsTr("Same as my computer")
            var e = engines.filter(x => x.id === engine)[0]
            return qsTr("%1, %2").arg(look).arg(engine === "custom" ? qsTr("custom search") : e ? e.name : engine)
        }
        if (k === 2) {
            var all = from !== "" ? stays.concat([nameOf(from)]) : stays
            return all.length > 0 ? qsTr("From %1").arg(all.join(", ")) : qsTr("Start fresh")
        }
        if (k === 3)
            return RavelConfig.paletteProvider === "builtin" ? qsTr("Ravel's own box, %1").arg(RavelConfig.paletteShortcut) : boxName(RavelConfig.effectivePaletteProvider)
        return ai === "off" ? qsTr("Off") : ai === "look" ? qsTr("Look only") : ai === "act" ? qsTr("Look and act") : qsTr("Set in Settings")
    }

    // ---- on screen ----

    readonly property bool first: step === 0
    readonly property int guideWidth: width < 860 ? 0 : width < 1080 ? 240 : 308
    component Fades: ColorAnimation { duration: Motion.fade(200) }
    component Slides: NumberAnimation { duration: Motion.slow; easing.type: Easing.Bezier; easing.bezierCurve: [.22, .8, .3, 1, 1, 1] }
    component Words: Text {
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Theme.textPrimary
        font.family: Theme.fontFamily
        font.pixelSize: 13
        font.hintingPreference: Font.PreferNoHinting
        Behavior on color { Fades { } }
    }

    background: null
    contentItem: FocusScope {
        focus: true
        Keys.onEscapePressed: welcome.skip()
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) welcome.next() }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) welcome.next() }

        WelcomeEnding {
            id: ending
            anchors.fill: parent
            prepared: prepareSoon.done
            Keys.onPressed: event => {
                if (!event.isAutoRepeat) // the key that ended the setup may still be down
                    finish()
                event.accepted = true
            }
            findHome: () => {
                var icon = welcome.startPage && welcome.startPage.visible ? welcome.startPage.finishedIcon : null
                return icon && icon.visible ? icon.mapToItem(ending, 0, 0, icon.width, icon.height) : Qt.rect(0, 0, 0, 0)
            }
            onFinished: OnboardingManager.close()
        }
        Timer {
            id: prepareSoon // the ribbon is made once the first screen stands still
            property bool done: false
            interval: 500
            running: true
            onTriggered: done = true
        }
        MouseArea {
            anchors.fill: parent
            enabled: welcome.leaving
            hoverEnabled: enabled
            onPressed: ending.finish()
        }

        Item {
            id: shell
            anchors.fill: parent
            visible: opacity > 0
            layer.enabled: opacity < 1 // fades as one picture
            Behavior on opacity { NumberAnimation { duration: Motion.fade(220); easing.type: Easing.Bezier; easing.bezierCurve: Motion.leaveCurve } }

            Rectangle {
                anchors.fill: parent
                color: Theme.glass
                Behavior on color { Fades { } }
                Rectangle { anchors.fill: parent; color: Theme.workspaceTint }
            }
            MouseArea { // the empty parts move the window
                anchors.fill: parent
                onPressed: welcome.targetWindow.startSystemMove()
            }

            // the list where the sidebar will be
            Rectangle {
                id: guide
                x: welcome.first ? -24 : 0
                width: welcome.guideWidth
                height: parent.height
                color: Theme.inkA(.025)
                opacity: welcome.first ? 0 : 1
                visible: opacity > 0 && welcome.guideWidth > 0
                Behavior on x { Slides { } }
                Behavior on opacity { NumberAnimation { duration: Motion.fade(200) } }

                Words {
                    x: 20
                    y: 17
                    text: qsTr("Setting up Ravel")
                    font.weight: 600
                }
                Column {
                    x: 8
                    y: 51
                    width: parent.width - 16
                    spacing: 3
                    Repeater {
                        model: [qsTr("Look and search"), qsTr("Bookmarks"), qsTr("Shortcut"), qsTr("AI")]
                        T.AbstractButton {
                            id: place
                            required property int index
                            required property string modelData
                            readonly property bool here: welcome.step === index + 1
                            readonly property string said: welcome.answer(index + 1)
                            objectName: "welcomePlace" + (index + 1)
                            width: parent.width
                            height: 50
                            focusPolicy: Qt.StrongFocus
                            onClicked: welcome.go(index + 1)
                            Keys.onReturnPressed: click()
                            Keys.onEnterPressed: click()
                            HoverHandler { cursorShape: Qt.PointingHandCursor }
                            Accessible.role: Accessible.Button
                            Accessible.name: modelData
                            Accessible.description: here ? qsTr("You are here. %1").arg(said) : said
                            background: Rectangle {
                                radius: 8
                                color: place.here ? Theme.tabActiveFill : Theme.inkA(place.hovered ? .07 : 0)
                                border.width: place.here ? 1 : 0
                                border.color: Theme.tabActiveBorder
                                Behavior on color { ColorAnimation { duration: Motion.fade(120) } }
                                Rectangle {
                                    visible: place.visualFocus
                                    anchors.fill: parent
                                    radius: 8
                                    color: "transparent"
                                    border.width: 2
                                    border.color: Theme.inkA(.8)
                                }
                            }
                            contentItem: Item {
                                Column {
                                    x: 12
                                    width: parent.width - 24
                                    anchors.verticalCenter: parent.verticalCenter
                                    Words {
                                        width: parent.width
                                        text: place.modelData
                                        color: place.here ? Theme.textPrimary : Theme.textSecondary
                                        font.weight: 550
                                        lineHeight: 1.15
                                    }
                                    Words {
                                        width: parent.width
                                        visible: text.length > 0
                                        text: place.said
                                        wrapMode: Text.NoWrap
                                        elide: Text.ElideRight
                                        color: Theme.textSecondary
                                        font.pixelSize: 12
                                        lineHeight: 1.15
                                    }
                                }
                            }
                        }
                    }
                }
                WelcomeButton {
                    objectName: "welcomeGuideSkip"
                    x: 8
                    y: parent.height - height - 12
                    text: qsTr("Skip setup")
                    onClicked: welcome.skip()
                }
            }

            // the page beside it
            Rectangle {
                id: sheet
                x: (welcome.first ? 0 : welcome.guideWidth) + 6
                y: 6
                width: parent.width - x - 6
                height: parent.height - 12
                radius: Theme.canvasRadius
                color: Theme.canvasBackdrop
                border.width: 1
                border.color: Theme.canvasRim
                Behavior on x { Slides { } }
                Behavior on color { Fades { } }

                WindowControls {
                    readonly property string side: RavelConfig.effectiveWindowControls
                    visible: side !== "none"
                    x: side === "left" ? 10 : parent.width - width - 10
                    y: 10
                    targetWindow: welcome.targetWindow
                    reverseOrder: side === "left"
                }

                Item {
                    id: setup
                    readonly property bool counted: !welcome.first && welcome.guideWidth === 0
                    width: welcome.first ? Math.min(840, sheet.width - 96) : Math.min(500, sheet.width - 48)
                    height: Math.min(sheet.height - 28, welcome.first ? stepLoader.height + footer.height : counted ? 590 : 480)
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: welcome.first ? -5 : 0

                    Item {
                        id: header
                        visible: setup.counted
                        width: parent.width
                        height: visible ? 58 : 0
                        Words {
                            height: 32
                            verticalAlignment: Text.AlignVCenter
                            text: qsTr("%1 of 4").arg(welcome.step)
                            color: Theme.textSecondary
                        }
                        WelcomeButton {
                            objectName: "welcomeHeaderSkip"
                            anchors.right: parent.right
                            anchors.rightMargin: -10
                            height: 32
                            text: qsTr("Skip setup")
                            onClicked: welcome.skip()
                        }
                    }

                    Flickable {
                        id: scroller
                        objectName: "welcomeScroller"
                        // Room around it for focus rings and the tiles' rims.
                        x: -8
                        y: header.height - 8
                        width: parent.width + 16
                        height: parent.height - header.height - footer.height + 16
                        contentHeight: stepLoader.height + 16
                        clip: interactive
                        boundsBehavior: Flickable.StopAtBounds
                        interactive: contentHeight > height + 1
                        function reveal(item) { // keyboard users see where they are
                            var top = item.mapToItem(contentItem, 0, 0).y
                            contentY = Math.max(0, Math.min(contentHeight - height, Math.max(top + item.height + 12 - height, Math.min(contentY, top - 12))))
                        }
                        Connections {
                            target: welcome.targetWindow
                            function onActiveFocusItemChanged() {
                                var f = welcome.targetWindow.activeFocusItem
                                for (var i = f; i; i = i.parent) {
                                    if (i === stepLoader) {
                                        if (f !== stepLoader.item)
                                            scroller.reveal(f)
                                        return
                                    }
                                }
                            }
                        }

                        Loader {
                            id: stepLoader
                            property real rise: 0
                            x: 8
                            y: 6 + rise
                            width: setup.width
                            sourceComponent: [hello, lookStep, bookmarkStep, boxStep, aiStep][welcome.step]
                            function show() {
                                scroller.contentY = 0
                                item.forceActiveFocus(Qt.OtherFocusReason)
                                comes.restart()
                            }
                            ParallelAnimation {
                                id: comes
                                NumberAnimation { target: stepLoader; property: "opacity"; from: 0; to: 1; duration: Motion.fade(200); easing.type: Easing.Bezier; easing.bezierCurve: Motion.leaveCurve }
                                NumberAnimation { target: stepLoader; property: "rise"; from: Motion.reducedMotion ? 0 : 8; to: 0; duration: Motion.ms(280); easing.type: Easing.Bezier; easing.bezierCurve: [.22, .8, .3, 1, 1, 1] }
                            }
                        }
                    }
                    Rectangle { // how far down a small window is
                        visible: scroller.interactive
                        x: parent.width + 8
                        y: scroller.y + scroller.visibleArea.yPosition * scroller.height
                        width: 4
                        height: scroller.visibleArea.heightRatio * scroller.height
                        radius: 2
                        color: Theme.inkA(.22)
                    }

                    Item {
                        id: footer
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: welcome.first ? 76 : 50 + (trouble.visible ? trouble.height + 8 : 0)

                        Words {
                            id: trouble
                            objectName: "welcomeProblem"
                            anchors.bottom: buttons.top
                            anchors.bottomMargin: 8
                            width: parent.width
                            visible: text.length > 0
                            text: welcome.problem
                            color: Theme.danger
                            Accessible.role: Accessible.AlertMessage
                            Accessible.name: text
                        }
                        Row {
                            id: buttons
                            anchors.bottom: parent.bottom
                            anchors.left: welcome.first ? parent.left : undefined
                            anchors.right: welcome.first ? undefined : parent.right
                            spacing: welcome.first ? 8 : 6
                            WelcomeButton {
                                objectName: "welcomeNotNow"
                                visible: !welcome.first
                                enabled: welcome.busy === ""
                                text: qsTr("Not now")
                                onClicked: welcome.notNow()
                            }
                            WelcomeButton {
                                objectName: "welcomeNext"
                                primary: true
                                large: welcome.first
                                enabled: welcome.busy === ""
                                text: welcome.busy !== "" ? welcome.busy
                                    : welcome.first ? qsTr("Start")
                                    : welcome.step === 2 && welcome.from !== "" && welcome.from !== welcome.copied ? qsTr("Bring from %1").arg(welcome.nameOf(welcome.from))
                                    : welcome.step === 4 ? qsTr("Start browsing") : qsTr("Next")
                                onClicked: welcome.next()
                            }
                            WelcomeButton {
                                objectName: "welcomeFirstSkip"
                                visible: welcome.first
                                large: true
                                text: qsTr("Skip setup")
                                onClicked: welcome.skip()
                            }
                        }
                        WelcomeButton {
                            objectName: "welcomeBack"
                            visible: !welcome.first
                            enabled: welcome.busy === ""
                            anchors.bottom: parent.bottom
                            x: -12
                            text: qsTr("Back")
                            onClicked: welcome.go(welcome.step - 1)
                        }
                    }
                }
            }
        }
    }

    // ---- the steps ----

    component Step: Column {
        id: page
        property string title
        property string about
        property int titleWidth: width
        // The step itself has the focus when it comes, so that it is read out; Tab goes to its first choice.
        Keys.onTabPressed: nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason)
        Keys.onBacktabPressed: nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason)
        width: parent ? parent.width : 0
        Accessible.role: Accessible.Heading
        Accessible.name: title
        Accessible.description: about
        Words {
            width: Math.min(parent.width, page.titleWidth)
            bottomPadding: 12
            text: page.title
            font.pixelSize: 40
            font.weight: 600
            font.letterSpacing: -2.5 // the mockup's Inter has a narrower cut for large sizes; Ravel's own has not
            lineHeight: 43.2
            lineHeightMode: Text.FixedHeight
        }
        Words {
            width: Math.min(parent.width, 466)
            text: page.about
            color: Theme.textSecondary
            font.pixelSize: 16
            lineHeight: 24
            lineHeightMode: Text.FixedHeight
        }
    }
    component Label: Words {
        topPadding: 26
        bottomPadding: 10
        font.weight: 550
    }
    component Rows: Column {
        width: parent.width
        topPadding: 24
        spacing: 8
    }

    Component {
        id: hello
        Column {
            Accessible.role: Accessible.Heading
            Accessible.name: qsTr("Welcome to Ravel")
            Accessible.description: words.text
            Words {
                readonly property int size: Math.max(56, Math.min(112, Math.round(welcome.width * .082)))
                x: -.045 * size
                width: parent.width - x
                bottomPadding: 24 - .095 * size // Qt keeps more room under large letters than a web page does
                text: qsTr("Welcome to Ravel")
                font.pixelSize: size
                font.weight: 600
                font.letterSpacing: -.077 * size
                lineHeight: size
                lineHeightMode: Text.FixedHeight
            }
            Words {
                id: words
                width: Math.min(parent.width, 529)
                text: qsTr("A calm browser for Linux. Let's set up a few things first: four quick choices, and you can skip any of them.")
                color: Theme.textSecondary
                font.pixelSize: 19
                lineHeight: 28.5
                lineHeightMode: Text.FixedHeight
            }
        }
    }

    // A small Ravel window in dark, light, or half of each.
    component Mini: Rectangle {
        id: mini
        property string look
        property bool chosen: false
        property bool pointedAt: false
        readonly property bool light: look === "light"
        radius: 10
        color: light ? "#DDDCE1" : "#2B2A30"
        Rectangle {
            x: parent.width * .31
            y: 4
            width: parent.width * .69 - 4
            height: parent.height - 8
            radius: 6
            color: mini.light ? "#FFFFFF" : "#111318"
        }
        Repeater {
            model: 2
            Rectangle {
                required property int index
                x: 8
                y: 12 + 14 * index
                width: mini.width * .31 - 16
                height: 6
                radius: 2
                color: mini.light ? Qt.rgba(0, 0, 0, .18) : Qt.rgba(1, 1, 1, .22)
            }
        }
        Shape {
            anchors.fill: parent
            visible: mini.look === "system"
            preferredRendererType: Shape.CurveRenderer
            // The slanted cut runs from 62 % at the top to 38 % at the bottom.
            ShapePath {
                strokeWidth: -1
                fillColor: "#DDDCE1"
                PathSvg { path: `M${mini.width * .62} 0H${mini.width - 10}a10 10 0 0 1 10 10V${mini.height - 10}a10 10 0 0 1 -10 10H${mini.width * .38}Z` }
            }
            ShapePath {
                strokeWidth: -1
                fillColor: "#FFFFFF"
                PathSvg { path: `M${mini.width * .62 - mini.width * .96 / mini.height} 4H${mini.width - 10}a6 6 0 0 1 6 6V${mini.height - 10}a6 6 0 0 1 -6 6H${mini.width * .38 + mini.width * .96 / mini.height}Z` }
            }
        }
        Rectangle {
            anchors.fill: parent
            anchors.margins: mini.chosen ? -4 : -1
            radius: mini.chosen ? 14 : 11
            color: "transparent"
            border.width: mini.chosen ? 2 : 1
            border.color: Theme.inkA(mini.chosen ? .8 : mini.pointedAt ? .4 : .14)
        }
    }

    Component {
        id: lookStep
        Step {
            title: qsTr("Make it yours")
            about: qsTr("You can change all of this later in Settings.")
            Words {
                width: parent.width
                topPadding: 8
                visible: RavelConfig.readOnlyConfig || !RavelConfig.configEditable
                text: qsTr("Your settings file can't be changed right now, so what you pick here lasts until you close Ravel.")
                color: Theme.textSecondary
            }
            Label { text: qsTr("Look") }
            Row {
                width: parent.width
                spacing: 12
                Accessible.role: Accessible.Grouping
                Accessible.name: qsTr("Look")
                Repeater {
                    model: [{ id: "system", name: qsTr("Match my computer") }, { id: "dark", name: qsTr("Dark") }, { id: "light", name: qsTr("Light") }]
                    WelcomeOption {
                        id: tile
                        required property var modelData
                        objectName: "welcomeLook_" + modelData.id
                        width: (parent.width - 24) / 3
                        height: 118
                        topPadding: 100
                        text: modelData.name
                        chosen: RavelConfig.themeMode === modelData.id
                        ringRadius: 10
                        ringGap: 6
                        onPicked: RavelConfig.setThemeMode(modelData.id)
                        onAdvance: welcome.next()
                        background: Mini {
                            height: 92
                            look: tile.modelData.id
                            chosen: tile.chosen
                            pointedAt: tile.hovered
                        }
                        contentItem: Words {
                            text: tile.text
                            horizontalAlignment: Text.AlignHCenter
                            color: tile.chosen ? Theme.textPrimary : Theme.textSecondary
                            font.weight: 550
                        }
                    }
                }
            }
            Label { text: qsTr("Search with") }
            Flow {
                id: chips
                property bool all: welcome.engine === "perplexity" || welcome.engine === "custom"
                width: parent.width
                topPadding: 3
                spacing: 8
                Accessible.role: Accessible.Grouping
                Accessible.name: qsTr("Search with")
                Repeater {
                    id: chipList
                    model: welcome.engines
                    WelcomeOption {
                        id: chip
                        required property var modelData
                        required property int index
                        objectName: "welcomeEngine_" + modelData.id
                        visible: index < 5 || chips.all
                        height: 34
                        leftPadding: 11
                        rightPadding: 11
                        implicitWidth: contentItem.implicitWidth + 22
                        text: modelData.name
                        chosen: welcome.engine === modelData.id
                        onPicked: welcome.pickEngine(modelData.id)
                        onClicked: if (modelData.id === "custom") address.forceActiveFocus(Qt.OtherFocusReason)
                        onAdvance: welcome.next()
                        contentItem: Words {
                            text: chip.text
                            wrapMode: Text.NoWrap
                            verticalAlignment: Text.AlignVCenter
                            color: chip.chosen ? Theme.textPrimary : Theme.textSecondary
                            font.weight: 550
                        }
                    }
                }
                WelcomeButton {
                    objectName: "welcomeMoreEngines"
                    visible: !chips.all
                    height: 34
                    leftPadding: 9
                    text: qsTr("More")
                    onClicked: {
                        chips.all = true
                        chipList.itemAt(5).forceActiveFocus(Qt.TabFocusReason)
                    }
                }
            }
            Words {
                topPadding: 12
                bottomPadding: 6
                visible: welcome.customPicked
                text: qsTr("A web address with %s where your search words go.")
                color: Theme.textSecondary
            }
            Rectangle {
                width: parent.width
                height: 36
                visible: welcome.customPicked
                radius: 8
                color: Theme.inkA(.06)
                border.width: address.activeFocus ? 2 : 1
                border.color: Theme.inkA(address.activeFocus ? .8 : .22)
                TextInput {
                    id: address
                    objectName: "welcomeOwnAddress"
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    verticalAlignment: TextInput.AlignVCenter
                    activeFocusOnTab: true
                    clip: true
                    selectByMouse: true
                    inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                    color: Theme.textPrimary
                    selectionColor: Theme.inkA(.3)
                    selectedTextColor: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: 13
                    text: welcome.ownAddress
                    onTextEdited: welcome.useOwnAddress(text)
                    onAccepted: welcome.next()
                    Accessible.role: Accessible.EditableText
                    Accessible.name: qsTr("Search address")
                    Words {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: address.text.length === 0
                        text: "https://example.com/search?q=%s"
                        color: Theme.textTertiary
                    }
                }
            }
        }
    }

    Component {
        id: bookmarkStep
        Step {
            title: qsTr("Bring your bookmarks?")
            about: welcome.browsers.length > 0 ? qsTr("Ravel found these browsers on this computer. It makes a copy, so nothing changes in the old one.")
                    + (welcome.intoSpace !== "" ? " " + qsTr("The copy goes into your Space “%1”.").arg(welcome.intoSpace) : "")
                : welcome.looking ? qsTr("Looking for other browsers on this computer…")
                : welcome.stays.length > 0 ? qsTr("Ravel found no bookmarks in any other browser on this computer.")
                : qsTr("Ravel found no bookmarks from other browsers on this computer.")
            Rows {
                Accessible.role: Accessible.Grouping
                Accessible.name: qsTr("Bring bookmarks from")
                Repeater {
                    model: welcome.browsers
                    WelcomeRow {
                        required property var modelData
                        objectName: "welcomeFrom_" + modelData.name
                        iconName: "globe"
                        text: modelData.name
                        detail: modelData.detail
                        chosen: welcome.from === modelData.id
                        onPicked: {
                            welcome.problem = ""
                            welcome.from = modelData.id
                        }
                        onAdvance: welcome.next()
                    }
                }
                WelcomeRow {
                    objectName: "welcomeFrom_"
                    iconName: "plus"
                    text: welcome.stays.length > 0 ? qsTr("Nothing more") : qsTr("Start fresh")
                    detail: welcome.stays.length > 0 ? qsTr("The bookmarks from %1 are already in Ravel").arg(welcome.stays.join(", "))
                        : qsTr("You can bring them in any time from Settings")
                    chosen: welcome.from === ""
                    onPicked: {
                        welcome.problem = ""
                        welcome.from = ""
                    }
                    onAdvance: welcome.next()
                }
            }
        }
    }

    Component {
        id: boxStep
        Step {
            objectName: "welcomeBoxDisclosure"
            title: qsTr("Find anything with one shortcut")
            titleWidth: 306
            about: RavelConfig.paletteProvider === "builtin"
                ? qsTr("Open tabs, places you've been and things Ravel can do, all from one box.")
                : qsTr("Other programs running as you can see tab titles and site names and switch tabs and Spaces. Sandboxed Spaces stay hidden.")
            Rows {
                Accessible.role: Accessible.Grouping
                Accessible.name: qsTr("Which box to use")
                WelcomeRow {
                    objectName: "welcomeBox_builtin"
                    iconName: "search"
                    text: qsTr("Ravel's own box")
                    detail: qsTr("Press %1 in Ravel").arg(RavelConfig.paletteShortcut)
                    chosen: RavelConfig.effectivePaletteProvider === "builtin"
                    tabStop: chosen || !RavelConfig.paletteEnabled
                    onPicked: welcome.pickBox("builtin")
                    onAdvance: welcome.next()
                }
                Repeater {
                    model: welcome.boxes
                    WelcomeRow {
                        required property var modelData
                        objectName: "welcomeBox_" + modelData.id
                        iconName: "keyboard-shortcuts"
                        text: modelData.name
                        detail: welcome.boxDetail(modelData.id)
                        chosen: RavelConfig.paletteEnabled && RavelConfig.effectivePaletteProvider === modelData.id
                        onPicked: welcome.pickBox(modelData.id)
                        onAdvance: welcome.next()
                    }
                }
            }
        }
    }

    Component {
        id: aiStep
        Step {
            title: qsTr("Use AI with Ravel?")
            about: qsTr("Ravel has no AI built in. If you already have an AI helper on this computer, you can let it use Ravel.")
            Rows {
                Accessible.role: Accessible.Grouping
                Accessible.name: qsTr("What an AI helper may do")
                WelcomeRow {
                    objectName: "welcomeAi_off"
                    iconName: "power"
                    text: qsTr("Keep AI off")
                    detail: qsTr("Nothing outside Ravel can read your pages, click or type.")
                    chosen: welcome.ai === "off"
                    tabStop: chosen || welcome.ai === "other"
                    onPicked: welcome.pickAi("off")
                    onAdvance: welcome.next()
                }
                WelcomeRow {
                    objectName: "welcomeAi_look"
                    iconName: "eye"
                    text: qsTr("Look only")
                    detail: qsTr("My helper opens and reads pages. It can't click or type.")
                    chosen: welcome.ai === "look"
                    onPicked: welcome.pickAi("look")
                    onAdvance: welcome.next()
                }
                WelcomeRow {
                    objectName: "welcomeAi_act"
                    iconName: "keyboard-shortcuts"
                    text: qsTr("Look and act")
                    detail: welcome.uploads
                    chosen: welcome.ai === "act"
                    onPicked: welcome.pickAi("act")
                    onAdvance: welcome.next()
                }
            }
            Words {
                objectName: "welcomeAiNote"
                width: parent.width
                topPadding: 14
                visible: text !== ""
                // Said before a helper is picked, for as long as that would sign the person out (RAV-248).
                text: welcome.ai === "off" ? AgentSessionStore.aiAndSpaceOnText : [(welcome.ai === "other" ? qsTr("You set this up yourself in Settings. Picking one here changes it.")
                    : welcome.aiKeepsToItself ? qsTr("It works in a separate Space of its own and never sees your tabs.")
                    : qsTr("It works wherever you let it in Settings, and in a separate Space of its own.")),
                    welcome.aiLogins, AgentSessionStore.aiAndSpaceOnText].filter(t => t !== "").join(" ")
                color: Theme.textSecondary
                lineHeight: 1.2
            }
        }
    }
}
