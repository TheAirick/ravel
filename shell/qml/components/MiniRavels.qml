import QtQuick
import Ravel.Shell

// The Mini Ravel windows (RAV-305). `primary` is the one that also shows the start page, Settings and
// links clicked in Ravel. Every link from another app gets a window of its own, made here when it is
// first shown. What is open, and its order, comes from TabManager (TabManagerMiniRavelList.cpp).
//
// "The current Mini Ravel" is the one with the keyboard, or else the one that had it last.
Item {
    id: minis

    required property var tabManager
    required property var primary
    required property var mainWindow
    required property Component windowComponent
    property bool onlyMiniRavel: false

    readonly property int ownPage: 0 // TabManager::kMiniRavelOwnPage
    readonly property var rows: tabManager.miniRavels
    readonly property int count: tabManager.miniRavelCount
    property var linkWindows: ({}) // tab id -> window
    property var keptIds: [] // what Close all left open, until the list closes
    property var _lastFocused: null
    readonly property var current: _lastFocused || primary
    readonly property bool focused: _isMiniRavel(tabManager.focusWindow) && tabManager.focusWindow.visible

    signal noticeRequested(string text, bool canUndo)

    function windows(): var {
        var all = [minis.primary]
        for (var id in minis.linkWindows)
            all.push(minis.linkWindows[id])
        return all
    }

    function _isMiniRavel(window): bool {
        return window !== null && windows().indexOf(window) >= 0
    }

    // The window that shows this tab, or null while it has none (after a restart).
    function windowForTab(tabId): var {
        return tabManager.miniRavelTabId === tabId ? primary : (linkWindows[tabId] || null)
    }

    function hasOtherWindow(window): bool {
        return windows().some(function(w) { return w !== window && w.visible && !w.exiting })
    }

    function openLink(url) {
        var open = tabManager.miniRavelWithAddress(url)
        if (open >= 0) {
            show(open)
            return
        }
        var id = tabManager.openMiniRavelLink(url)
        if (id >= 0)
            showNew(id)
        else
            primary.openPeek(url, false) // not a web page
    }

    function showNew(id) {
        var note = makeRoom(id)
        show(id)
        if (note.length > 0)
            linkWindows[id].showNotice(note, false)
    }

    // Brings it to the person, with a window if it has none.
    function show(id) {
        if (id === ownPage || tabManager.miniRavelTabId === id) {
            primary.bringHere()
            return
        }
        if (!tabManager.isTabInMiniRavel(id))
            return
        var window = linkWindows[id]
        if (window) {
            window.bringHere()
            return
        }
        window = windowComponent.createObject(minis.mainWindow, { linkTabId: id, objectName: "miniRavelWindow" })
        window.standaloneMode = minis.onlyMiniRavel
        window.gone.connect(function() { minis._forget(id) })
        var next = Object.assign({}, linkWindows)
        next[id] = window
        linkWindows = next // the page moves into it here, before it opens
        tabManager.miniRavelWindowOpened(window)
        window.openLinkTab()
    }

    function _forget(id) {
        var window = linkWindows[id]
        if (!window)
            return
        var next = Object.assign({}, linkWindows)
        delete next[id]
        linkWindows = next
        if (minis._lastFocused === window)
            minis._lastFocused = null
        window.destroy()
    }

    function _row(id): var {
        return rows.find(function(row) { return row.id === id }) || null
    }

    function _idsExcept(exceptId): var {
        return rows.map(function(row) { return row.id }).filter(function(id) { return id !== exceptId })
    }

    // For the new one, or for one about to open (-1). Returns what to tell the person about the one that
    // became a tab, or "".
    function makeRoom(newId): string {
        var id = tabManager.miniRavelToMakeRoom(newId)
        var row = id >= 0 ? _row(id) : null
        if (!row || !_settle(id))
            return ""
        var title = row.title.length > 40 ? row.title.slice(0, 39) + "\u2026" : row.title
        return qsTr("%1 is the most at once, so \u201C%2\u201D is now a tab in %3").arg(tabManager.miniRavelLimit).arg(title).arg(row.spaceName)
    }

    function _settle(id): bool {
        return id === ownPage ? primary.settleOwnPage() : tabManager.settleMiniRavel(id)
    }

    function openAsTab(id) {
        var window = id === ownPage ? primary : windowForTab(id)
        if (window) {
            window.promoteToSpace("")
            return
        }
        showMainWindow()
        tabManager.openMiniRavelTabInSpace("", id)
    }

    function openAllAsTabs(exceptId, fromWindow) {
        var perSpace = {}
        var names = []
        var done = 0
        _idsExcept(exceptId).forEach(function(id) {
            var name = _row(id).spaceName
            if (!_settle(id))
                return
            done += 1
            if (!perSpace[name])
                names.push(name)
            perSpace[name] = (perSpace[name] || 0) + 1
        })
        if (done === 0)
            return
        if (!mainWindow.visible)
            showMainWindow()
        var where = names.map(function(name) { return qsTr("%1 in %2").arg(perSpace[name]).arg(name) }).join(", ")
        _tell(fromWindow, (done === 1 ? qsTr("1 page opened as a tab") : qsTr("%1 pages opened as tabs").arg(done)) + ": " + where, false)
    }

    function showMainWindow() {
        mainWindow.visible = true
        mainWindow.raise()
        mainWindow.requestActivate()
    }

    function hasUnsentText(id): bool {
        return tabManager.miniRavelHasUnsentText(id)
    }

    function closeAll(exceptId, fromWindow) {
        var ids = _idsExcept(exceptId)
        keptIds = ids.filter(hasUnsentText)
        closeThese(ids.filter(function(id) { return minis.keptIds.indexOf(id) < 0 }), fromWindow)
    }

    // Closes them without asking. What has text that was not sent is asked about, or left out, before.
    function closeThese(ids, fromWindow) {
        var text = ""
        if (ids.length === 1 && keptIds.length === 0)
            text = qsTr("Closed \u201C%1\u201D").arg(_row(ids[0]) ? _row(ids[0]).title : "")
        else if (ids.length > 0)
            text = ids.length === 1 ? qsTr("Closed 1 page.") : qsTr("Closed %1 pages.").arg(ids.length)
        if (keptIds.length > 0) {
            text += (text.length > 0 ? " " : "") + (keptIds.length === 1
                ? qsTr("1 stayed open: it has text you haven't sent")
                : qsTr("%1 stayed open: they have text you haven't sent").arg(keptIds.length))
        }
        tabManager.closeMiniRavels(ids)
        if (ids.indexOf(ownPage) >= 0)
            primary.completeDismissPeek(false)
        _tell(fromWindow, text, ids.length > 0)
    }

    function undoClose() {
        tabManager.undoCloseMiniRavels().forEach(function(id) { minis.show(id) })
    }

    // In the window the person did it in, unless that one is gone.
    function _tell(window, text, canUndo) {
        if (_isMiniRavel(window) && window.visible && !window.exiting)
            window.showNotice(text, canUndo)
        else if (mainWindow.visible)
            noticeRequested(text, canUndo)
        else if (hasOtherWindow(null))
            current.showNotice(text, canUndo)
    }

    function closeWindowsForQuit() {
        for (var id in linkWindows)
            linkWindows[id].close()
    }

    Connections {
        target: minis.tabManager
        function onFocusWindowChanged() {
            var window = minis.tabManager.focusWindow
            if (!minis._isMiniRavel(window))
                return
            minis._lastFocused = window
            if (window.miniRavelId >= 0)
                minis.tabManager.noteMiniRavelUsed(window.miniRavelId)
        }
        function onMiniRavelRaiseRequested(tabId) {
            minis.show(tabId)
        }
        function onMiniRavelNewTabOpened(tabId) {
            minis.showNew(tabId)
        }
        // The first window shows something else now.
        function onMiniRavelNeedsWindow(tabId) {
            if (minis.tabManager.isMiniRavelInSight(tabId))
                minis.show(tabId)
        }
    }

    Connections {
        target: minis.mainWindow
        function onVisibleChanged() {
            if (minis.mainWindow.visible)
                minis.windows().forEach(function(w) { w.standaloneMode = false })
        }
    }

    Connections {
        target: PaletteProvider
        function onShowMiniRavelRequested(id) { minis.show(id) }
        function onOpenMiniRavelsAsTabsRequested() { minis.openAllAsTabs(-1, minis.mainWindow) }
        function onCloseMiniRavelsRequested() { minis.closeAll(-1, minis.mainWindow) }
    }
}
