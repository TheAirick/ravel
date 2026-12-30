import "DisplayText.js" as DisplayText
import QtQuick
import Ravel.Shell

// The Mini Ravel windows (RAV-305). `primary` is the one that also shows the start page, Settings and
// links clicked in Ravel. Every further link, and every further tab moved out of the sidebar, gets a window
// of its own, made here. What is open, and its order, comes from TabManager (TabManagerMiniRavelList.cpp).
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

    property string roomNotice: ""
    signal noticeRequested(string text, int batch)
    signal undoEnded()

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
        var space = tabManager.defaultSharedWorkspaceId()
        if (!space)
            return
        var privatePage = false
        var open = tabManager.miniRavelWithAddress(url, space, privatePage)
        if (open >= 0) {
            show(open)
            return
        }
        var id = tabManager.openMiniRavelLink(url, space, privatePage, false)
        if (id >= 0)
            showNew(id)
        else if (id !== -2)
            primary.openPeekForSpace(url, false, space, false) // not a web page
    }

    function showNew(id) {
        if (id < 0)
            return
        show(id)
        reportRoom(linkWindows[id])
    }

    function reportRoom(window) {
        if (roomNotice && window)
            window.showNotice(roomNotice, 0)
        roomNotice = ""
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
        _makeWindow(id).openLinkTab()
    }

    // For this tab. A page that is out already moves into it here, before it opens.
    function _makeWindow(id): var {
        var window = windowComponent.createObject(minis.mainWindow, { linkTabId: id, objectName: "miniRavelWindow" })
        window.standaloneMode = minis.onlyMiniRavel
        window.gone.connect(function() { minis._forget(id) })
        var next = Object.assign({}, linkWindows)
        next[id] = window
        linkWindows = next
        tabManager.miniRavelWindowOpened(window)
        return window
    }

    // "Open in Mini Ravel" on a tab. A page that is out already stays in its window, so this tab only goes
    // into the first one while that is closed or shows the start page or Settings.
    function openTab(id) {
        if (!reservePage())
            return
        if (primary.miniRavelId < 0) {
            primary.openTab(id)
            return
        }
        if (linkWindows[id])
            linkWindows[id].finishExit() // it still eases out from the last time
        if (!_makeWindow(id).openTab(id))
            _forget(id)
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

    // Called before a page takes a slot, including moves and new-tab links.
    function reservePage(): bool {
        roomNotice = makeRoom()
        if (tabManager.miniRavelCount < tabManager.miniRavelLimit)
            return true
        _tell(current, qsTr("All 12 Mini Ravels are in use. Close one to open another."), 0)
        return false
    }

    function makeRoom(): string {
        var id = tabManager.miniRavelToMakeRoom()
        var row = id >= 0 ? tabManager.miniRavels.find(function(r) { return r.id === id }) : null
        if (!row || !_settle(id))
            return ""
        var title = row.title.length > 40 ? row.title.slice(0, 39) + "\u2026" : row.title
        return DisplayText.format(qsTr("%1 is the most at once, so \u201C%2\u201D is now a tab in %3"), tabManager.miniRavelLimit, title, row.spaceName)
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
        var where = names.map(function(name) { return DisplayText.format(qsTr("%1 in %2"), perSpace[name], name) }).join(", ")
        _tell(fromWindow, (done === 1 ? qsTr("1 page opened as a tab") : qsTr("%1 pages opened as tabs").arg(done)) + ": " + where, 0)
    }

    function showMainWindow() {
        mainWindow.visible = true
        mainWindow.raise()
        mainWindow.requestActivate()
    }

    function inUse(id): bool {
        return tabManager.miniRavelIsNeeded(id)
    }

    function closeAll(exceptId, fromWindow) {
        var ids = _idsExcept(exceptId)
        keptIds = ids.filter(inUse)
        closeThese(ids.filter(function(id) { return minis.keptIds.indexOf(id) < 0 }), fromWindow)
    }

    // Closes them without asking. A page still in use is asked about, or left out, before.
    function closeThese(ids, fromWindow) {
        var text = ""
        if (ids.length === 1 && keptIds.length === 0)
            text = DisplayText.format(qsTr("Closed \u201C%1\u201D"), _row(ids[0]) ? _row(ids[0]).title : "")
        else if (ids.length > 0)
            text = ids.length === 1 ? qsTr("Closed 1 page.") : qsTr("Closed %1 pages.").arg(ids.length)
        if (keptIds.length > 0) {
            text += (text.length > 0 ? " " : "") + (keptIds.length === 1
                ? qsTr("1 stayed open because it is in use.")
                : qsTr("%1 stayed open because they are in use.").arg(keptIds.length))
        }
        var batch = tabManager.closeMiniRavels(ids)
        if (batch)
            text += qsTr(" Undo reloads closed pages.")
        else if (ids.length > 0)
            text = qsTr("Saved tabs returned to the sidebar.")
        if (ids.indexOf(ownPage) >= 0)
            primary.completeDismissPeek(false)
        _tell(fromWindow, text, batch)
    }

    function undoClose(batch) {
        tabManager.undoCloseMiniRavels(batch).forEach(function(id) { minis.show(id) })
    }

    // In the window the person did it in, unless that one is gone.
    function _tell(window, text, batch) {
        if (_isMiniRavel(window) && window.visible && !window.exiting)
            window.showNotice(text, batch)
        else if (mainWindow.visible)
            noticeRequested(text, batch)
        else if (hasOtherWindow(null))
            windows().find(function(w) { return w.visible && !w.exiting }).showNotice(text, batch)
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
        function onMiniRavelRoomRequested() { minis.reservePage() }
        function onMiniRavelUndoEnded() { minis.undoEnded() }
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
