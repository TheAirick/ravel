import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell
import "SettingsIndex.js" as SettingsIndex

// Native in-tab & Mini Ravel Settings page (RAV-33 §2, redesigned in RAV-51).
// Routes: ravel://settings[/<page>[/<sub-page>]][#<setting>] (SettingsRoutes.h / SettingsIndex.js).
// Adapts to its own width: wide (>= 820), medium (600-819, icon rail), narrow (< 600, down to 280).
Rectangle {
    id: settingsPage

    property var tabManager: null
    property int tabId: -1
    // Route from the host: "<page>[/<sub>][#<anchor>]" (legacy section names are accepted).
    property string section: "general"
    property string hostMode: "tab" // "tab" | "peek"
    property bool paneActive: true
    property real cornerRadius: Theme.canvasRadius

    signal moveToPeekRequested(int tabId)
    signal sectionChangedByUser(string nextSection)

    readonly property string layoutMode: width >= 820 ? "wide" : (width >= 600 ? "medium" : "narrow")
    readonly property bool isNarrow: layoutMode === "narrow"
    readonly property real pagePadX: isNarrow ? 16 : Theme.settingsPagePadX
    readonly property bool controlsEditable: RavelConfig.configEditable
    readonly property bool usesTabHistory: hostMode === "tab" && tabManager !== null && tabId >= 0

    // Current route.
    property string currentPath: "general"     // "general" | "general/import" | ...
    property string currentAnchor: ""
    readonly property var currentSplit: SettingsIndex.splitRoute(currentPath)
    readonly property string activePage: currentSplit.page
    readonly property string activeSub: currentSplit.sub
    // Pre-RAV-51 name kept for hosts and tests: the selected rail page.
    readonly property string activeCategory: activePage
    readonly property var activePageMeta: SettingsIndex.pageBySlug(activePage)
    readonly property string pageTitle: SettingsIndex.titleForRoute(currentPath)
    readonly property string parentTitle: activeSub.length > 0 && activePageMeta ? activePageMeta.title : ""
    readonly property string pageIntro: (activeSub.length === 0 && activePageMeta && activePageMeta.intro) ? activePageMeta.intro : ""

    // History state mirrored for the header (tab host: TabManager; Mini Ravel host: local stack).
    property bool historyCanGoBack: false
    property bool historyCanGoForward: false
    property string historyBackTitle: ""
    property string historyForwardTitle: ""
    property int _lastHistoryIndex: -1
    property var _localHistory: []          // peek host: [{ route, scrollY, query }]
    property int _localIndex: -1

    property bool copiedTomlFeedback: false
    property real pageTransitionX: 0
    property real pageTransitionY: 0
    property real pageTransitionOpacity: 1.0
    property bool _initialized: false

    // ---- Navigation API ----

    // Pick a page / sub-page / setting. Pushes one history entry unless it is the current route.
    function navigateTo(route) {
        var target = SettingsIndex.normalizeRoute(route)
        var hash = target.indexOf("#")
        var targetPath = hash >= 0 ? target.slice(0, hash) : target
        var targetAnchor = hash >= 0 ? target.slice(hash + 1) : ""
        if (targetPath === settingsPage.currentPath && targetAnchor.length === 0)
            return false
        if (settingsPage.usesTabHistory) {
            var moved = settingsPage.tabManager.settingsNavigate(settingsPage.tabId, target, true)
            if (!moved && targetAnchor.length > 0)
                settingsPage.jumpToAnchor(targetAnchor)
            return moved
        }
        // Mini Ravel / hostless: local stack with the same behaviour.
        settingsPage.saveLocalViewState()
        var hist = settingsPage._localHistory.slice(0, settingsPage._localIndex + 1)
        hist.push({ route: target, scrollY: 0, query: "" })
        while (hist.length > 50)
            hist.shift()
        settingsPage._localHistory = hist
        settingsPage._localIndex = hist.length - 1
        settingsPage.applyRoute(target, "push")
        settingsPage.sectionChangedByUser(target)
        return true
    }

    // Pre-RAV-51 entry point (rail ids, harness): same as navigateTo.
    function selectCategory(nextId) {
        return settingsPage.navigateTo(nextId)
    }

    function goBack() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsBack(settingsPage.tabId)
        if (settingsPage._localIndex <= 0)
            return false
        settingsPage.saveLocalViewState()
        settingsPage._localIndex -= 1
        var entry = settingsPage._localHistory[settingsPage._localIndex]
        settingsPage.applyRoute(entry.route, "back")
        settingsPage.sectionChangedByUser(entry.route)
        return true
    }

    function goForward() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsForward(settingsPage.tabId)
        if (settingsPage._localIndex >= settingsPage._localHistory.length - 1)
            return false
        settingsPage.saveLocalViewState()
        settingsPage._localIndex += 1
        var entry = settingsPage._localHistory[settingsPage._localIndex]
        settingsPage.applyRoute(entry.route, "forward")
        settingsPage.sectionChangedByUser(entry.route)
        return true
    }

    function historyLength() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsHistoryLength(settingsPage.tabId)
        return settingsPage._localHistory.length
    }

    function saveLocalViewState() {
        if (settingsPage._localIndex < 0 || settingsPage._localIndex >= settingsPage._localHistory.length)
            return
        var hist = settingsPage._localHistory.slice()
        var e = hist[settingsPage._localIndex]
        hist[settingsPage._localIndex] = { route: e.route, scrollY: contentFlick.contentY, query: settingsPage.currentQuery() }
        settingsPage._localHistory = hist
    }

    function currentViewState() {
        if (settingsPage.usesTabHistory)
            return settingsPage.tabManager.settingsViewState(settingsPage.tabId)
        if (settingsPage._localIndex >= 0 && settingsPage._localIndex < settingsPage._localHistory.length)
            return settingsPage._localHistory[settingsPage._localIndex]
        return { scrollY: 0, query: "" }
    }

    // Search query to remember on the history entry being left (step 2 fills this in).
    function currentQuery() {
        return ""
    }

    function refreshHistoryState() {
        var entries = []
        var idx = -1
        if (settingsPage.usesTabHistory) {
            entries = settingsPage.tabManager.settingsHistoryEntries(settingsPage.tabId)
            idx = settingsPage.tabManager.settingsHistoryIndex(settingsPage.tabId)
        } else {
            entries = settingsPage._localHistory
            idx = settingsPage._localIndex
        }
        settingsPage.historyCanGoBack = idx > 0
        settingsPage.historyCanGoForward = idx >= 0 && idx < entries.length - 1
        settingsPage.historyBackTitle = idx > 0 ? SettingsIndex.titleForRoute(entryRoute(entries[idx - 1])) : ""
        settingsPage.historyForwardTitle = (idx >= 0 && idx < entries.length - 1) ? SettingsIndex.titleForRoute(entryRoute(entries[idx + 1])) : ""
    }

    function entryRoute(entry) {
        if (!entry)
            return "general"
        var r = entry.route !== undefined ? String(entry.route) : SettingsIndex.normalizeRoute(entry.url)
        var hash = r.indexOf("#")
        return hash >= 0 ? r.slice(0, hash) : r
    }

    // Host-driven route change (URL changed, back/forward, deep link, session restore).
    function applyRoute(route, direction) {
        var target = SettingsIndex.normalizeRoute(route)
        var hash = target.indexOf("#")
        var nextPath = hash >= 0 ? target.slice(0, hash) : target
        var nextAnchor = hash >= 0 ? target.slice(hash + 1) : ""

        var dir = direction || ""
        if (settingsPage.usesTabHistory) {
            var idx = settingsPage.tabManager.settingsHistoryIndex(settingsPage.tabId)
            if (dir.length === 0 && settingsPage._lastHistoryIndex >= 0)
                dir = idx < settingsPage._lastHistoryIndex ? "back" : "forward"
            settingsPage._lastHistoryIndex = idx
        }

        var pathChanged = nextPath !== settingsPage.currentPath
        var wasSub = settingsPage.activeSub.length > 0
        settingsPage.currentPath = nextPath
        settingsPage.currentAnchor = nextAnchor
        settingsPage.refreshHistoryState()

        if (pathChanged && settingsPage._initialized) {
            var isSub = SettingsIndex.splitRoute(nextPath).sub.length > 0
            var shift = (isSub || wasSub) ? Motion.settingsSubpageShift : Motion.settingsHistoryShift
            if (dir === "back")
                settingsPage.startPageTransition(-shift, 0, Motion.settingsHistorySlide)
            else if (dir === "forward" || (dir === "push" && isSub))
                settingsPage.startPageTransition(shift, 0, Motion.settingsHistorySlide)
            else
                settingsPage.startPageTransition(0, 6, Motion.settingsPageIn)
        }

        var state = settingsPage.currentViewState()
        var restoreY = (state && state.scrollY !== undefined) ? Number(state.scrollY) : 0
        contentFlick.contentY = 0
        settingsPage.scheduleSettle(nextAnchor, restoreY)
    }

    // Positioners lay the newly shown page out at polish time, so scroll restores and anchor
    // jumps wait until the content height has stopped changing (a few 16 ms ticks at most).
    property string _settleAnchor: ""
    property real _settleRestoreY: -1
    property var _settleAction: null
    property int _settleTicks: 0
    property real _settleLastH: -1

    function scheduleSettle(anchor, restoreY, action) {
        settingsPage._settleAnchor = anchor || ""
        settingsPage._settleRestoreY = restoreY > 0 ? restoreY : -1
        settingsPage._settleAction = action || null
        settingsPage._settleTicks = 0
        settingsPage._settleLastH = -1
        if (settingsPage._settleAnchor.length === 0 && settingsPage._settleRestoreY < 0 && !settingsPage._settleAction)
            settleTimer.stop()
        else
            settleTimer.restart()
    }

    function settleTick() {
        centerColumn.forceLayout()
        settingsPage._settleTicks += 1
        var h = contentFlick.contentHeight
        var stable = Math.abs(h - settingsPage._settleLastH) < 0.5
        settingsPage._settleLastH = h
        if (!stable && settingsPage._settleTicks < 12)
            return
        settleTimer.stop()
        var anchor = settingsPage._settleAnchor
        var restoreY = settingsPage._settleRestoreY
        var action = settingsPage._settleAction
        settingsPage._settleAnchor = ""
        settingsPage._settleRestoreY = -1
        settingsPage._settleAction = null
        if (action) {
            action()
        } else if (anchor.length > 0 && settingsPage.currentAnchor === anchor) {
            settingsPage.jumpToAnchor(anchor)
        } else if (restoreY > 0) {
            contentFlick.contentY = Math.max(0, Math.min(restoreY, contentFlick.contentHeight - contentFlick.height))
        }
    }

    Timer {
        id: settleTimer
        interval: 16
        repeat: true
        onTriggered: settingsPage.settleTick()
    }

    function startPageTransition(fromX, fromY, duration) {
        if (Motion.scale <= 0 || duration <= 0) {
            settingsPage.pageTransitionX = 0
            settingsPage.pageTransitionY = 0
            settingsPage.pageTransitionOpacity = 1.0
            return
        }
        pageTransitionAnim.stop()
        transitionX.from = fromX
        transitionX.duration = duration
        transitionY.from = fromY
        transitionY.duration = duration
        transitionOpacity.duration = duration
        settingsPage.pageTransitionX = fromX
        settingsPage.pageTransitionY = fromY
        settingsPage.pageTransitionOpacity = 0.0
        pageTransitionAnim.start()
    }

    // ---- Rows & anchors ----

    function findRows(item, out) {
        if (!item)
            return
        var name = item.objectName ? String(item.objectName) : ""
        if (name.indexOf("settingsRow_") === 0 || name.indexOf("settingsControl_") === 0 || name.indexOf("settingsCard_") === 0)
            out.push(item)
        var kids = item.children
        for (var i = 0; i < kids.length; ++i)
            settingsPage.findRows(kids[i], out)
    }

    function activePageItem() {
        for (var i = 0; i < pageRepeater.count; ++i) {
            var loader = pageRepeater.itemAt(i)
            if (loader && loader.routePath === settingsPage.currentPath)
                return loader.item
        }
        return null
    }

    // Row for a search-index id ("theme_glass_opacity") on the active page, or null.
    function rowForId(rowId) {
        var root = settingsPage.activePageItem()
        var rows = []
        settingsPage.findRows(root, rows)
        var names = ["settingsRow_" + rowId, "settingsControl_" + rowId, "settingsCard_" + rowId]
        for (var n = 0; n < names.length; ++n) {
            for (var i = 0; i < rows.length; ++i) {
                if (rows[i].objectName === names[n] && rows[i].visible)
                    return rows[i]
            }
        }
        return null
    }

    function rowForAnchor(anchor) {
        var root = settingsPage.activePageItem()
        var rows = []
        settingsPage.findRows(root, rows)
        var prefixes = ["settingsRow_", "settingsControl_", "settingsCard_"]
        for (var p = 0; p < prefixes.length; ++p) {
            for (var i = 0; i < rows.length; ++i) {
                var name = String(rows[i].objectName)
                if (name.indexOf(prefixes[p]) === 0 && rows[i].visible
                        && SettingsIndex.anchorForId(name.slice(prefixes[p].length)) === anchor)
                    return rows[i]
            }
        }
        return null
    }

    // Scroll so `row` sits just under the header; returns the target contentY.
    function scrollToRow(row, animate) {
        if (!row)
            return -1
        var p = row.mapToItem(centerColumn, 0, 0)
        var target = centerWrapper.y + p.y - Theme.settingsHeaderH - 16
        target = Math.max(0, Math.min(target, contentFlick.contentHeight - contentFlick.height))
        jumpAnim.stop()
        if (animate && Motion.scale > 0 && Math.abs(target - contentFlick.contentY) > 1) {
            jumpAnim.from = contentFlick.contentY
            jumpAnim.to = target
            jumpAnim.start()
        } else {
            contentFlick.contentY = target
        }
        return target
    }

    // Deep-link / search jump. Unknown anchors silently leave the page at the top.
    function jumpToAnchor(anchor) {
        var row = settingsPage.rowForAnchor(String(anchor || ""))
        if (!row)
            return false
        settingsPage.scrollToRow(row, true)
        if (row.flashHighlight !== undefined)
            row.flashHighlight()
        return true
    }

    onSectionChanged: {
        if (!settingsPage._initialized)
            return
        var target = SettingsIndex.normalizeRoute(settingsPage.section)
        var current = settingsPage.currentPath + (settingsPage.currentAnchor.length > 0 ? "#" + settingsPage.currentAnchor : "")
        // The Mini Ravel host echoes our own navigation back through `section`.
        if (!settingsPage.usesTabHistory && target === current)
            return
        settingsPage.applyRoute(target, "")
    }

    Component.onCompleted: {
        var initial = SettingsIndex.normalizeRoute(settingsPage.section)
        if (!settingsPage.usesTabHistory) {
            settingsPage._localHistory = [{ route: initial, scrollY: 0, query: "" }]
            settingsPage._localIndex = 0
        }
        settingsPage.applyRoute(initial, "")
        settingsPage._initialized = true
    }

    Connections {
        target: settingsPage.tabManager
        enabled: settingsPage.usesTabHistory
        ignoreUnknownSignals: true
        function onSettingsHistoryAboutToMove(movingTabId) {
            if (movingTabId === settingsPage.tabId)
                settingsPage.tabManager.settingsSaveViewState(settingsPage.tabId, contentFlick.contentY, settingsPage.currentQuery())
        }
    }

    radius: cornerRadius
    color: Theme.settingsPageBg
    clip: true
    focus: true

    // Mouse back/forward buttons (only while the Settings page is under the pointer).
    TapHandler {
        acceptedButtons: Qt.BackButton | Qt.ForwardButton
        onTapped: function(eventPoint, button) {
            if (button === Qt.BackButton)
                settingsPage.goBack()
            else if (button === Qt.ForwardButton)
                settingsPage.goForward()
        }
    }

    // Mini Ravel has no TabManager tab, so Alt+Left/Right is handled here.
    Keys.onPressed: function(event) {
        if (settingsPage.usesTabHistory)
            return
        if ((event.modifiers & Qt.AltModifier) && event.key === Qt.Key_Left) {
            settingsPage.goBack()
            event.accepted = true
        } else if ((event.modifiers & Qt.AltModifier) && event.key === Qt.Key_Right) {
            settingsPage.goForward()
            event.accepted = true
        }
    }

    Timer {
        id: copiedTomlTimer
        interval: 1500
        repeat: false
        onTriggered: settingsPage.copiedTomlFeedback = false
    }

    ParallelAnimation {
        id: pageTransitionAnim
        NumberAnimation {
            id: transitionX
            target: settingsPage
            property: "pageTransitionX"
            to: 0
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            id: transitionY
            target: settingsPage
            property: "pageTransitionY"
            to: 0
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            id: transitionOpacity
            target: settingsPage
            property: "pageTransitionOpacity"
            from: 0.0
            to: 1.0
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    NumberAnimation {
        id: jumpAnim
        target: contentFlick
        property: "contentY"
        duration: Motion.settingsJumpScroll
        easing.type: Easing.InOutCubic
    }

    // ---- Page components (route table, §9 step 1) ----
    // To add a page: one entry in SettingsIndex.js `pages`, one slug in SettingsRoutes.h and one
    // Component here. Pages load on first visit and stay loaded.
    readonly property var pageComponents: ({
        "general": generalPage,
        "general/import": importPage,
        "appearance": appearancePage,
        "tabs": tabsPage,
        "performance": performancePage,
        "passwords": passwordsPage,
        "boosts": boostsPage,
        "media": mediaPage,
        "fallback": fallbackPage,
        "shortcuts": shortcutsPage,
        "automation": automationPage,
        "about": aboutPage,
        "about/licenses": licensesPage
    })
    readonly property var routePaths: Object.keys(pageComponents)

    Component {
        id: generalPage
        SettingsGeneral {
            objectName: "settingsCategory_general"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
            pageHost: settingsPage
        }
    }
    Component {
        id: importPage
        SettingsImport {
            objectName: "settingsCategory_import"
            stacked: settingsPage.isNarrow
            controlsEnabled: true
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: appearancePage
        SettingsAppearance {
            objectName: "settingsCategory_appearance"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: tabsPage
        SettingsTabs {
            objectName: "settingsCategory_tabs"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            pageHost: settingsPage
        }
    }
    Component {
        id: performancePage
        SettingsPerformance {
            objectName: "settingsCategory_performance"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            pageHost: settingsPage
        }
    }
    Component {
        id: passwordsPage
        SettingsPasswords {
            objectName: "settingsCategory_passwords"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: boostsPage
        SettingsBoosts {
            objectName: "settingsCategory_boosts"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            pageHost: settingsPage
        }
    }
    Component {
        id: mediaPage
        SettingsMedia {
            objectName: "settingsCategory_media"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: fallbackPage
        SettingsFallback {
            objectName: "settingsCategory_fallback"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
        }
    }
    Component {
        id: shortcutsPage
        SettingsShortcuts {
            objectName: "settingsCategory_shortcuts"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: automationPage
        SettingsAutomation {
            objectName: "settingsCategory_automation"
            stacked: settingsPage.isNarrow
            controlsEnabled: settingsPage.controlsEditable
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
        }
    }
    Component {
        id: aboutPage
        SettingsAbout {
            objectName: "settingsCategory_about"
            stacked: settingsPage.isNarrow
            controlsEnabled: true
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
            pageHost: settingsPage
            sourceTabId: settingsPage.tabId
        }
    }
    Component {
        id: licensesPage
        SettingsLicenses {
            objectName: "settingsCategory_licenses"
            stacked: settingsPage.isNarrow
            controlsEnabled: true
            clampContainer: settingsPage
            tabManager: settingsPage.tabManager
            pageHost: settingsPage
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        SettingsRail {
            id: sideRail
            objectName: "settingsRail"
            visible: !settingsPage.isNarrow
            Layout.preferredWidth: visible ? implicitWidth : 0
            Layout.fillHeight: true
            layoutMode: settingsPage.layoutMode === "medium" ? "medium" : "wide"
            currentPage: settingsPage.activePage
            onPageSelected: function(slug) { settingsPage.navigateTo(slug) }
        }

        Item {
            id: contentPane
            objectName: "settingsContentPane"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            readonly property real columnWidth: Math.min(Theme.settingsContentMaxW, Math.max(0, width - 2 * settingsPage.pagePadX))
            readonly property real columnX: Math.round((width - columnWidth) * 0.5)

            Flickable {
                id: contentFlick
                objectName: "settingsContentFlickable"
                anchors.fill: parent
                contentWidth: width
                contentHeight: centerWrapper.y + centerColumn.implicitHeight + 40
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                HoverHandler {
                    id: flickHover
                }

                ScrollBar.vertical: ScrollBar {
                    id: vScroll
                    objectName: "settingsVerticalScrollBar"
                    readonly property bool needsScroll: contentFlick.contentHeight > contentFlick.height + 1
                    anchors.right: parent.right
                    anchors.rightMargin: 3
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    topPadding: Theme.settingsHeaderH + 4
                    bottomPadding: Math.max(6, settingsPage.cornerRadius)
                    width: 6
                    policy: ScrollBar.AsNeeded
                    visible: needsScroll
                    opacity: (needsScroll && (flickHover.hovered || active)) ? 0.85 : 0.0
                    Behavior on opacity {
                        OpacityAnimator { duration: Motion.fast }
                    }
                    contentItem: Rectangle {
                        implicitWidth: 6
                        radius: 3
                        color: Theme.inkA(0.28)
                    }
                    background: Item {}
                }

                Item {
                    id: centerWrapper
                    width: contentPane.columnWidth
                    x: contentPane.columnX
                    y: Theme.settingsHeaderH + 8
                    height: centerColumn.implicitHeight

                    Column {
                        id: centerColumn
                        width: parent.width
                        spacing: 16

                        // Narrow (< 600 px) wrapping page bar (replaced by the two-level list in step 3).
                        Flow {
                            id: pillFlow
                            objectName: "settingsNarrowPillBar"
                            visible: settingsPage.isNarrow
                            width: parent.width
                            spacing: 6

                            Repeater {
                                model: settingsPage.isNarrow ? SettingsIndex.pages : []

                                delegate: Rectangle {
                                    id: pillBtn
                                    required property var modelData
                                    readonly property bool selected: settingsPage.activePage === modelData.slug
                                    objectName: "settingsPillItem_" + modelData.slug
                                    implicitWidth: pillLabel.implicitWidth + 22
                                    width: Math.min(implicitWidth, Math.max(24, pillFlow.width))
                                    height: 28
                                    radius: 14
                                    color: selected ? Theme.settingsRailSelFill : (pillMouse.containsMouse ? Theme.fillHover : Theme.fillMuted)
                                    activeFocusOnTab: true
                                    border.width: activeFocus ? 2 : 0
                                    border.color: Theme.focusRing

                                    Keys.onSpacePressed: settingsPage.navigateTo(pillBtn.modelData.slug)
                                    Keys.onReturnPressed: settingsPage.navigateTo(pillBtn.modelData.slug)

                                    Text {
                                        id: pillLabel
                                        anchors.centerIn: parent
                                        width: Math.min(implicitWidth, pillBtn.width - 16)
                                        text: pillBtn.modelData.title
                                        color: pillBtn.selected ? Theme.textActive : Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.weight: Theme.fontWeightMedium
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                    }

                                    MouseArea {
                                        id: pillMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: settingsPage.navigateTo(pillBtn.modelData.slug)
                                    }
                                }
                            }
                        }

                        // ---- Global state banners (§1.3: on every page) ----
                        SettingsBanner {
                            id: invalidConfigBanner
                            objectName: "settingsInvalidConfigBanner"
                            visible: !RavelConfig.configEditable
                            width: parent.width
                            variant: "danger"
                            text: qsTr("config.toml has a problem: %1. Fix it to save changes here.")
                                .arg(RavelConfig.lastConfigError)
                            actionLabel: qsTr("Open config.toml")
                            onActionClicked: RavelConfig.openConfigFile()
                        }

                        SettingsBanner {
                            id: unknownConfigBanner
                            objectName: "settingsUnknownConfigBanner"
                            visible: RavelConfig.configEditable && RavelConfig.configWarnings.length > 0
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Ignoring settings this version of Ravel doesn't know: %1. They may come from a newer Ravel; everything else still works.")
                                .arg(RavelConfig.configWarnings.join(", "))
                        }

                        SettingsBanner {
                            id: readOnlyBanner
                            objectName: "settingsReadOnlyBanner"
                            visible: RavelConfig.configEditable
                                && RavelConfig.saveState === "session-only"
                                && RavelConfig.readOnlyConfig
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Your config.toml is read-only (managed by another tool). Changes last until you quit.")
                            actionLabel: settingsPage.copiedTomlFeedback ? qsTr("Copied ✓") : qsTr("Copy as TOML")
                            onActionClicked: {
                                var snippet = RavelConfig.pendingTomlSnippet()
                                if (settingsPage.tabManager && settingsPage.tabManager.copyTextToClipboard(snippet)) {
                                    settingsPage.copiedTomlFeedback = true
                                    copiedTomlTimer.restart()
                                }
                            }
                        }

                        SettingsBanner {
                            id: persistenceOffBanner
                            objectName: "settingsPersistenceOffBanner"
                            visible: RavelConfig.configEditable
                                && RavelConfig.saveState === "session-only"
                                && !RavelConfig.readOnlyConfig
                            width: parent.width
                            variant: "warning"
                            text: qsTr("Saving is off for this session.")
                        }

                        SettingsBanner {
                            id: invalidThemeBanner
                            objectName: "settingsInvalidThemeBanner"
                            visible: RavelConfig.lastThemeError.length > 0
                            width: parent.width
                            variant: "danger"
                            text: qsTr("theme.toml has a problem: %1. Using your last good theme.")
                                .arg(RavelConfig.lastThemeError)
                            actionLabel: RavelConfig.themeFilePath.length > 0 ? qsTr("Open theme file") : ""
                            onActionClicked: RavelConfig.openThemeFile()
                        }

                        // ---- Page content (with its intro line, Q3) ----
                        Column {
                            id: pageColumn
                            width: parent.width
                            spacing: 14
                            opacity: settingsPage.pageTransitionOpacity
                            transform: Translate {
                                x: settingsPage.pageTransitionX
                                y: settingsPage.pageTransitionY
                            }

                            Text {
                                objectName: "settingsPageIntro"
                                visible: settingsPage.pageIntro.length > 0
                                x: 14
                                width: parent.width - 28
                                text: settingsPage.pageIntro
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: 12
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.WordWrap
                                maximumLineCount: 2
                                elide: Text.ElideRight
                            }

                            Item {
                                id: pageHostItem
                                objectName: "settingsPageHost"
                                width: parent.width
                                implicitHeight: {
                                    for (var i = 0; i < pageRepeater.count; ++i) {
                                        var loader = pageRepeater.itemAt(i)
                                        if (loader && loader.routePath === settingsPage.currentPath && loader.item)
                                            return loader.item.implicitHeight
                                    }
                                    return 0
                                }
                                height: implicitHeight

                                Repeater {
                                    id: pageRepeater
                                    model: settingsPage.routePaths

                                    delegate: Loader {
                                        id: pageLoader
                                        required property string modelData
                                        readonly property string routePath: modelData
                                        readonly property bool current: settingsPage.currentPath === routePath
                                        property bool visited: false
                                        objectName: "settingsPageLoader_" + routePath.replace("/", "_")
                                        width: pageHostItem.width
                                        active: visited || current
                                        visible: current
                                        sourceComponent: settingsPage.pageComponents[routePath]
                                        onCurrentChanged: if (current) visited = true
                                        Component.onCompleted: if (current) visited = true
                                    }
                                }
                            }
                        }
                    }
                }
            }

            SettingsHeader {
                id: header
                objectName: "settingsHeader"
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                z: 2
                tabManager: settingsPage.tabManager
                hostMode: settingsPage.hostMode
                contentX: contentPane.columnX
                contentWidth: contentPane.columnWidth
                title: settingsPage.pageTitle
                parentTitle: settingsPage.parentTitle
                canGoBack: settingsPage.historyCanGoBack
                canGoForward: settingsPage.historyCanGoForward
                backTitle: settingsPage.historyBackTitle
                forwardTitle: settingsPage.historyForwardTitle
                scrolled: contentFlick.contentY > 0.5
                onBackClicked: settingsPage.goBack()
                onForwardClicked: settingsPage.goForward()
                onParentClicked: settingsPage.navigateTo(settingsPage.activePage)
                onMoveToPeekRequested: settingsPage.moveToPeekRequested(settingsPage.tabId)
            }
        }
    }
}
