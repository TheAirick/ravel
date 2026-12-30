import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell
import "StartSuggestions.js" as StartSuggestions

// Built-in Arc-style frosted Command Palette (Ctrl+K, RAV-8), Address search box (RAV-67),
// and RAV-76 / RAV-53 item 7 motion: 140 ms ease-in card (opacity + scale 0.98->1 from Top +
// y -4->0), 6-row open cascade (12 ms apart), RAV-51 typing search diff (kept rows still, new
// rows fade 90 ms, displaced 140 ms), single gliding selection highlight (120 ms snappyCurve),
// and Tab-to-scope card dip (0.97 and back over 120 ms) with sliding scope chip (6 px, 140 ms).
Popup {
    id: palettePopup

    property Item backdropSourceItem: null
    property var provider: PaletteProvider
    property var tabManager: null
    readonly property bool privateContext: Boolean(tabManager && tabManager.privateContext)
    onPrivateContextChanged: { palettePopup.closePalette(); palettePopup.forgetSearch() }
    property var historyStore: HistoryStore
    property var config: RavelConfig
    property string mode: "command" // "command" | "address"
    property bool cancelDraftOnClose: false
    property string query: ""
    property string activeScope: "all" // "all" | "tab" | "space" | "action" | "history" | "archive"
    property int selectedIndex: 0
    property var results: []
    property bool activeOpen: false

    // Internal motion & diff state
    property bool _openingCascade: false
    property int _openEpoch: 0
    readonly property int openEpoch: _openEpoch
    property bool _highlightGlideArmed: false
    // Ignore synthetic hover events when the palette opens, animates, or scrolls under a still
    // pointer; hover only takes over selection after real window pointer motion (>= 2 px).
    property bool _hoverArmed: false
    property bool _hasHoverOrigin: false
    property real _hoverOriginX: -1
    property real _hoverOriginY: -1
    property bool _syncingModel: false
    property bool _userEditedSinceOpen: false
    property bool _applyingPrefill: false
    property bool openedPeekThisRun: false
    property var _resultMap: ({})

    readonly property bool isOpen: activeOpen
    readonly property alias glassBackground: paletteGlassBg
    readonly property var _scopeOrder: ["all", "tab", "space", "action", "history", "archive"]
    readonly property var _scopeLabels: ({
        all: "",
        tab: qsTr("Tabs"),
        space: qsTr("Spaces"),
        action: qsTr("Actions"),
        history: qsTr("History"),
        archive: qsTr("Archive")
    })
    readonly property string activeScopeLabel: _scopeLabels[activeScope] || ""

    signal executed(string itemId, var result)
    signal addressCommitted(string rawUrl)

    function _keyForItem(item, fallbackIdx) {
        if (!item)
            return "empty:" + fallbackIdx
        if (item.id && String(item.id).length > 0)
            return String(item.id)
        return String(item.kind || "item") + ":" + String(item.title || "") + ":" + String(item.subtitle || "")
    }

    function _disarmHover() {
        palettePopup._hoverArmed = false
        if (pointerTracker.hovered && pointerTracker.pointerX >= 0 && pointerTracker.pointerY >= 0) {
            palettePopup._hoverOriginX = pointerTracker.pointerX
            palettePopup._hoverOriginY = pointerTracker.pointerY
            palettePopup._hasHoverOrigin = true
        } else {
            palettePopup._hasHoverOrigin = false
        }
    }

    function _handleRowHover(rowIdx) {
        if (!palettePopup.activeOpen || !palettePopup._hoverArmed)
            return
        if (rowIdx < 0 || rowIdx >= palettePopup.results.length)
            return
        if (palettePopup.selectedIndex === rowIdx)
            return
        palettePopup._highlightGlideArmed = true
        palettePopup.selectedIndex = rowIdx
    }

    function _syncListCurrentIndex() {
        var n = resultsModel.count
        var want = (palettePopup.selectedIndex >= 0 && palettePopup.selectedIndex < n)
            ? palettePopup.selectedIndex
            : -1
        if (resultsList.currentIndex !== want)
            resultsList.currentIndex = want
    }

    onSelectedIndexChanged: _syncListCurrentIndex()

    function _syncResultsModel(list, resetAll) {
        var nextMap = {}
        var nextKeys = []
        var seen = {}
        for (var i = 0; i < list.length; ++i) {
            var baseKey = _keyForItem(list[i], i)
            var key = baseKey
            if (seen[key] !== undefined) {
                seen[key] += 1
                key = baseKey + "#" + seen[key]
            } else {
                seen[key] = 0
            }
            nextKeys.push(resetAll ? { itemKey: key } : key)
            nextMap[key] = list[i]
        }
        palettePopup._syncingModel = true
        try {
            // Remove outgoing rows before publishing the replacement map. Its
            // property change already updates every delegate that survives.
            if (resetAll)
                resultsModel.clear()
            palettePopup._resultMap = nextMap
            if (resetAll) {
                // One model notification on open. A close still clears every key
                // and result synchronously, including on private session reset.
                if (nextKeys.length)
                    resultsModel.append(nextKeys)
                return
            }

            // Minimal diff (RAV-51 search rules): remove gone rows, move/insert to match nextKeys.
            var keepSet = {}
            for (var k = 0; k < nextKeys.length; ++k)
                keepSet[nextKeys[k]] = true

            for (var rm = resultsModel.count - 1; rm >= 0; --rm) {
                if (!keepSet[resultsModel.get(rm).itemKey])
                    resultsModel.remove(rm, 1)
            }

            for (var target = 0; target < nextKeys.length; ++target) {
                var wantKey = nextKeys[target]
                if (target < resultsModel.count && resultsModel.get(target).itemKey === wantKey)
                    continue
                var foundAt = -1
                for (var scan = target + 1; scan < resultsModel.count; ++scan) {
                    if (resultsModel.get(scan).itemKey === wantKey) {
                        foundAt = scan
                        break
                    }
                }
                if (foundAt >= 0)
                    resultsModel.move(foundAt, target, 1)
                else
                    resultsModel.insert(target, { itemKey: wantKey })
            }
        } finally {
            palettePopup._syncingModel = false
        }
    }

    function refreshResults(resetAll) {
        // Typing starts again at row 0. When rows change by themselves, the highlight stays on the
        // row it was moved to, so Enter opens that one (RAV-223).
        var chosen = !resetAll && palettePopup.selectedIndex > 0 ? palettePopup.results[palettePopup.selectedIndex] : null
        var chosenKey = chosen ? _keyForItem(chosen, palettePopup.selectedIndex) : ""
        var list
        if (palettePopup.mode === "address") {
            list = StartSuggestions.buildSuggestions(
                palettePopup.query,
                palettePopup.tabManager,
                palettePopup.provider,
                palettePopup.historyStore,
                palettePopup.config,
                { includeDirect: true, includeActions: false, maxItems: 7 }
            ) || []
        } else {
            var p = palettePopup.provider
            list = ((p && p.searchCommandPalette)
                ? p.searchCommandPalette(palettePopup.query, palettePopup.activeScope, 40)
                : ((p && p.search) ? p.search(palettePopup.query, palettePopup.activeScope, 40) : [])) || []
        }
        if (palettePopup.tabManager)
            list = list.filter(item => palettePopup.tabManager.suggestionAllowed(String(item.id || "")))
        palettePopup.results = list
        _syncResultsModel(list, Boolean(resetAll))
        if (palettePopup.results.length === 0) {
            palettePopup.selectedIndex = -1
            if (resultsList.highlightItem && resultsList.highlightItem.resetGlide)
                resultsList.highlightItem.resetGlide()
            _syncListCurrentIndex()
        } else {
            var keep = 0
            for (var c = 0; chosenKey.length > 0 && c < list.length; ++c) {
                if (_keyForItem(list[c], c) === chosenKey) {
                    keep = c
                    break
                }
            }
            palettePopup.selectedIndex = keep
            // Both open paths call _syncOpenListLayout after attaching the popup.
            if (resetAll)
                return
            _syncListCurrentIndex()
            if (palettePopup.selectedIndex === 0)
                resultsList.positionViewAtBeginning()
            else
                resultsList.positionViewAtIndex(palettePopup.selectedIndex, ListView.Contain)
            if (resultsList.visible && resultsList.width > 0 && resultsModel.count > 0)
                resultsList.forceLayout()
            _syncListCurrentIndex()
        }
    }

    function _scopeFromKeyword(raw) {
        var s = String(raw || "").trim().toLowerCase()
        if (s === "tab" || s === "tabs")
            return "tab"
        if (s === "space" || s === "spaces")
            return "space"
        if (s === "action" || s === "actions")
            return "action"
        if (s === "history")
            return "history"
        if (s === "archive" || s === "archived")
            return "archive"
        return ""
    }

    function enterScope(scopeKey) {
        if (palettePopup.mode !== "command")
            return
        var next = _scopeLabels[scopeKey] !== undefined ? scopeKey : "all"
        if (next === palettePopup.activeScope)
            return
        palettePopup._openingCascade = false
        palettePopup._userEditedSinceOpen = true
        palettePopup.activeScope = next
        palettePopup.selectedIndex = 0
        _disarmHover()
        refreshResults(false)
        resultsList.positionViewAtBeginning()
        if (next !== "all") {
            paletteCard.triggerScopeDip()
            scopeChip.playEnter()
        }
    }

    function cycleScope(backwards) {
        if (palettePopup.mode !== "command")
            return
        // If the user typed a scope keyword (e.g. "tabs") and hit Tab, jump straight into it.
        if (!backwards) {
            var kw = _scopeFromKeyword(palettePopup.query)
            if (kw.length > 0 && kw !== palettePopup.activeScope) {
                palettePopup._openingCascade = false
                palettePopup.query = ""
                if (searchInput.text !== "")
                    searchInput.text = ""
                enterScope(kw)
                return
            }
        }
        var idx = _scopeOrder.indexOf(palettePopup.activeScope)
        if (idx < 0)
            idx = 0
        var nextIdx = backwards
            ? ((idx - 1 + _scopeOrder.length) % _scopeOrder.length)
            : ((idx + 1) % _scopeOrder.length)
        enterScope(_scopeOrder[nextIdx])
    }

    function clearScope() {
        enterScope("all")
    }

    function _prepareOpenVisualState() {
        palettePopup._highlightGlideArmed = false
        palettePopup._openingCascade = true
        _disarmHover()
        if (resultsList.highlightItem && resultsList.highlightItem.resetGlide)
            resultsList.highlightItem.resetGlide()
        paletteCard.scopeDipScaleVal = 1.0
        paletteCard.openOpacity = Motion.fadesAllowed ? 0.0 : 1.0
        paletteCard.openScale = Motion.reducedMotion ? 1.0 : 0.98
        paletteCard.openY = Motion.reducedMotion ? 0.0 : -4.0
    }

    function _syncOpenListLayout() {
        _syncListCurrentIndex()
        if (resultsModel.count > 0) {
            if (palettePopup.selectedIndex === 0)
                resultsList.positionViewAtBeginning()
            else if (palettePopup.selectedIndex > 0)
                resultsList.positionViewAtIndex(palettePopup.selectedIndex, ListView.Contain)
            if (resultsList.visible && resultsList.width > 0 && resultsModel.count > 0)
                resultsList.forceLayout()
            _syncListCurrentIndex()
            if (resultsList.highlightItem && resultsList.highlightItem._syncTarget)
                resultsList.highlightItem._syncTarget()
        }
    }

    function openPalette() {
        var p = palettePopup.provider
        if (p && p.builtinPaletteActive === false)
            return
        palettePopup.mode = "command"
        palettePopup.cancelDraftOnClose = false
        palettePopup.activeScope = "all"
        palettePopup._userEditedSinceOpen = false
        palettePopup.openedPeekThisRun = false
        palettePopup._applyingPrefill = true
        palettePopup.query = ""
        searchInput.text = ""
        palettePopup._applyingPrefill = false
        palettePopup.selectedIndex = 0
        _prepareOpenVisualState()
        refreshResults(true)
        palettePopup._openEpoch += 1
        var thisEpoch = palettePopup._openEpoch
        palettePopup.activeOpen = true
        palettePopup.open()
        _syncOpenListLayout()
        Qt.callLater(function() {
            if (palettePopup.activeOpen && palettePopup._openEpoch === thisEpoch) {
                _syncOpenListLayout()
                palettePopup._highlightGlideArmed = true
                searchInput.forceActiveFocus()
                if (!palettePopup._userEditedSinceOpen)
                    searchInput.selectAll()
            }
        })
    }

    function prefillSelectionQuery(rawText, expectedEpoch) {
        if (!palettePopup.activeOpen || palettePopup.mode !== "command")
            return false
        if (expectedEpoch !== undefined && Number(expectedEpoch) !== palettePopup._openEpoch)
            return false
        if (palettePopup._userEditedSinceOpen || palettePopup.query.length > 0)
            return false
        var clean = RavelConfig.normalizeSearchQuery(String(rawText || ""), 500)
        if (clean.length === 0)
            return false
        var thisEpoch = palettePopup._openEpoch
        palettePopup._applyingPrefill = true
        palettePopup._openingCascade = false
        searchInput.text = clean
        palettePopup.query = clean
        palettePopup.selectedIndex = 0
        _disarmHover()
        palettePopup.refreshResults(false)
        palettePopup._applyingPrefill = false
        searchInput.forceActiveFocus()
        searchInput.selectAll()
        Qt.callLater(function() {
            if (palettePopup.activeOpen
                && palettePopup._openEpoch === thisEpoch
                && !palettePopup._userEditedSinceOpen
                && palettePopup.query === clean) {
                searchInput.forceActiveFocus()
                searchInput.selectAll()
            }
        })
        return true
    }

    function openForAddress(tabMgr) {
        if (tabMgr !== undefined)
            palettePopup.tabManager = tabMgr
        palettePopup.mode = "address"
        palettePopup.cancelDraftOnClose = true
        palettePopup.activeScope = "all"
        palettePopup.openedPeekThisRun = false
        palettePopup.query = ""
        searchInput.text = ""
        palettePopup.selectedIndex = 0
        _prepareOpenVisualState()
        refreshResults(true)
        palettePopup._openEpoch += 1
        palettePopup.activeOpen = true
        palettePopup.open()
        _syncOpenListLayout()
        Qt.callLater(function() {
            if (palettePopup.activeOpen) {
                _syncOpenListLayout()
                palettePopup._highlightGlideArmed = true
                searchInput.forceActiveFocus()
                searchInput.selectAll()
            }
        })
    }

    function closePalette() {
        var shouldCancelDraft = palettePopup.cancelDraftOnClose
        palettePopup.cancelDraftOnClose = false
        palettePopup.activeOpen = false
        palettePopup._openingCascade = false
        palettePopup._hoverArmed = false
        palettePopup._hasHoverOrigin = false
        if (palettePopup.visible)
            palettePopup.close()
        if (shouldCancelDraft && palettePopup.tabManager && palettePopup.tabManager.startPageState === "draft")
            palettePopup.tabManager.cancelDraft()
    }

    function togglePalette() {
        if (palettePopup.activeOpen)
            closePalette()
        else
            openPalette()
    }

    function setQueryText(text) {
        var next = String(text || "")
        palettePopup._userEditedSinceOpen = true
        if (searchInput.text !== next)
            searchInput.text = next
    }

    function moveSelection(delta) {
        var count = palettePopup.results ? palettePopup.results.length : 0
        if (count <= 0)
            return
        _disarmHover()
        palettePopup._highlightGlideArmed = true
        var next = palettePopup.selectedIndex + delta
        if (next < 0)
            next = count - 1
        else if (next >= count)
            next = 0
        resultsList.positionViewAtIndex(next, ListView.Contain)
        palettePopup.selectedIndex = next
        _syncListCurrentIndex()
    }

    function commitAddressTarget(rawTarget) {
        var target = String(rawTarget || "").trim()
        if (target.length === 0)
            return false
        palettePopup.cancelDraftOnClose = false
        palettePopup.activeOpen = false
        if (palettePopup.visible)
            palettePopup.close()
        if (palettePopup.tabManager && palettePopup.tabManager.commitDraft) {
            palettePopup.tabManager.commitDraft(target)
        }
        palettePopup.addressCommitted(target)
        return true
    }

    function executeIndexWithOptions(idx, openInNewTab) {
        var list = palettePopup.results || []
        if (idx < 0 || idx >= list.length) {
            if (palettePopup.mode === "address")
                return commitAddressTarget(palettePopup.query)
            return false
        }
        var item = list[idx]
        if (!item)
            return false
        if (palettePopup.mode === "address") {
            var kind = String(item.kind || "")
            if ((kind === "tab" || kind === "space" || kind === "mini") && palettePopup.provider && palettePopup.provider.execute) {
                palettePopup.cancelDraftOnClose = false
                if (palettePopup.tabManager && palettePopup.tabManager.startPageState === "draft")
                    palettePopup.tabManager.cancelDraft()
                var navRes = palettePopup.provider.execute(String(item.id || ""))
                palettePopup.closePalette()
                palettePopup.executed(String(item.id || ""), navRes)
                return Boolean(navRes && navRes.ok)
            }
            return commitAddressTarget(item.commitTarget || item.subtitle || item.title)
        }
        if (String(item.kind || "") === "search" || String(item.id || "") === "search:web") {
            var q = RavelConfig.normalizeSearchQuery(String(item.searchQuery || palettePopup.query || ""))
            var searchUrl = RavelConfig.searchUrlForQuery(q)
            var tm = palettePopup.tabManager
            if (!tm || searchUrl.length === 0)
                return false
            var wsId = String(tm.activeWorkspaceId || "")
            var activeTabId = Number(tm.activeTabId)
            var isPrivate = Boolean(tm.isActiveContextSandboxed
                ? tm.isActiveContextSandboxed()
                : (wsId.length > 0 && tm.isWorkspaceSandboxed(wsId)))
            var wantNewTab = Boolean(openInNewTab)
            if (wantNewTab) {
                palettePopup.closePalette()
                if (activeTabId >= 0)
                    tm.openUrlFromSource(searchUrl, true, activeTabId, true, true)
                else
                    tm.createTab(searchUrl, true, -1, true, true)
            } else {
                tm.requestOpenInPeekForSpace(searchUrl, false, wsId, isPrivate, false, true)
                palettePopup.closePalette()
            }
            var searchRes = {
                ok: true,
                itemId: String(item.id || "search:web"),
                action: wantNewTab ? "search_new_tab" : "search_peek",
                url: searchUrl,
                query: q,
                workspaceId: wsId,
                privateSession: isPrivate
            }
            palettePopup.executed(searchRes.itemId, searchRes)
            return true
        }
        if (String(item.kind || "") === "navigate") {
            var address = String(item.url || "")
            if (address.length === 0 || !palettePopup.tabManager)
                return false
            palettePopup.closePalette()
            var goTabId = palettePopup.tabManager.openTypedAddress(address)
            palettePopup.executed(String(item.id), { ok: true, itemId: String(item.id), action: "go_to_address", url: address, tabId: goTabId })
            return true
        }
        if (!item.id)
            return false
        var p = palettePopup.provider
        if (!p || !p.execute)
            return false
        var res = p.execute(String(item.id))
        palettePopup.closePalette()
        palettePopup.executed(String(item.id), res)
        return Boolean(res && res.ok)
    }

    function executeIndex(idx) {
        return executeIndexWithOptions(idx, false)
    }

    function executeSelected() {
        return executeIndexWithOptions(palettePopup.selectedIndex, false)
    }

    function executeSelectedInNewTab() {
        return executeIndexWithOptions(palettePopup.selectedIndex, true)
    }

    popupType: Popup.Item
    modal: false
    focus: true
    padding: 0
    margins: 0
    z: 220
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    property rect addressAnchorRect: Qt.rect(0, 0, 0, 0)
    readonly property bool _useAddressAnchor: palettePopup.mode === "address" && palettePopup.addressAnchorRect.width > 0
    readonly property int _maxCardHeight: 48 + 1 + 8 * Theme.glassRowHTwoLine + 2 * Theme.glassPadPanel

    width: _useAddressAnchor
        ? Math.round(palettePopup.addressAnchorRect.width)
        : Math.min(580, Math.max(280, (parent ? parent.width : 640) - 32))
    x: _useAddressAnchor
        ? Math.round(palettePopup.addressAnchorRect.x)
        : Math.round(((parent ? parent.width : width) - width) / 2)
    y: _useAddressAnchor
        ? Math.max(28, Math.min(Math.round(palettePopup.addressAnchorRect.y), Math.max(28, (parent ? parent.height : 480) - 64)))
        : Math.max(28, Math.round(((parent ? parent.height : 480) - palettePopup._maxCardHeight) * 0.22))
    implicitHeight: contentCol.implicitHeight

    function forgetSearch() {
        query = ""
        searchInput.text = ""
        searchInput._lastSafeText = ""
        if (results.length || resultsModel.count) {
            _syncResultsModel([], true)
            results = []
        }
    }

    Connections {
        target: palettePopup.tabManager
        function onActiveWorkspaceChanged() { palettePopup.closePalette() }
        function onPrivateSessionReset() { palettePopup.closePalette(); palettePopup.forgetSearch() }
        function onBrowsingDataCleared() { palettePopup.closePalette(); palettePopup.forgetSearch() }
    }

    onClosed: {
        forgetSearch()
        var shouldCancel = palettePopup.cancelDraftOnClose
        palettePopup.cancelDraftOnClose = false
        palettePopup.activeOpen = false
        palettePopup._openingCascade = false
        palettePopup._hoverArmed = false
        palettePopup._hasHoverOrigin = false
        palettePopup.activeScope = "all"
        if (resultsList.highlightItem && resultsList.highlightItem.resetGlide)
            resultsList.highlightItem.resetGlide()
        if (shouldCancel && palettePopup.tabManager && palettePopup.tabManager.startPageState === "draft")
            palettePopup.tabManager.cancelDraft()
    }

    Connections {
        target: palettePopup.provider
        function onStateChanged() {
            if (palettePopup.mode === "command" && palettePopup.activeOpen) {
                if (palettePopup.provider && palettePopup.provider.builtinPaletteActive === false)
                    palettePopup.closePalette()
                else
                    palettePopup.refreshResults(false)
            }
        }
    }

    // RAV-76 / item 7 transitions:
    //  Full:    open 140 ms emil (opacity 0->1, scale 0.98->1 from Top, y -4->0); close 90 ms easeIn (opacity 1->0, scale 1->0.98)
    //  Reduced: fade only (120 ms in, 90 ms out); no scale, no y shift
    //  Off:     instant (null transitions)
    property Transition _fullEnterTransition: Transition {
        ParallelAnimation {
            NumberAnimation {
                target: paletteCard
                property: "openOpacity"
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                target: paletteCard
                property: "openScale"
                from: 0.98
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                target: paletteCard
                property: "openY"
                from: -4.0
                to: 0.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
    }

    property Transition _reducedEnterTransition: Transition {
        NumberAnimation {
            target: paletteCard
            property: "openOpacity"
            from: 0.0
            to: 1.0
            duration: Motion.fade(Motion.reducedFade)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    property Transition _fullExitTransition: Transition {
        ParallelAnimation {
            NumberAnimation {
                target: paletteCard
                property: "openOpacity"
                from: 1.0
                to: 0.0
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
            NumberAnimation {
                target: paletteCard
                property: "openScale"
                from: 1.0
                to: 0.98
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInCurve
            }
        }
    }

    property Transition _reducedExitTransition: Transition {
        NumberAnimation {
            target: paletteCard
            property: "openOpacity"
            from: 1.0
            to: 0.0
            duration: Motion.fade(90)
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
    }

    enter: !Motion.fadesAllowed ? null : (Motion.reducedMotion ? _reducedEnterTransition : _fullEnterTransition)
    exit: !Motion.fadesAllowed ? null : (Motion.reducedMotion ? _reducedExitTransition : _fullExitTransition)

    // Transparent Popup background: paletteCard owns the shadow, backdrop and chrome so the entire
    // card scales, rises and dips as one rigid unit from transformOrigin: Item.Top.
    background: Item {}

    ListModel {
        id: resultsModel
    }

    contentItem: Item {
        id: paletteCard
        objectName: "commandPaletteCard"
        width: palettePopup.width
        implicitHeight: contentCol.implicitHeight
        height: contentCol.implicitHeight

        property real openOpacity: 1.0
        property real openScale: 1.0
        property real openY: 0.0
        property real scopeDipScaleVal: 1.0

        // Qt's QQuickOverlay shortcut matcher blocks window-level shortcuts outside an open Popup,
        // so mirror the palette toggle shortcut inside the Popup while it is open.
        Shortcut {
            sequence: palettePopup.config ? palettePopup.config.paletteShortcut : RavelConfig.paletteShortcut
            enabled: palettePopup.activeOpen
                && palettePopup.mode === "command"
                && (!palettePopup.provider || palettePopup.provider.builtinPaletteActive !== false)
            onActivated: palettePopup.closePalette()
        }

        WindowPointerTracker {
            id: pointerTracker
            targetWindow: (palettePopup.parent && palettePopup.parent.Window && palettePopup.parent.Window.window)
                ? palettePopup.parent.Window.window
                : ((paletteCard.Window && paletteCard.Window.window) ? paletteCard.Window.window : null)
            enabled: targetWindow !== null
            onPointerMoved: function(px, py) {
                if (!palettePopup.activeOpen)
                    return
                if (!palettePopup._hasHoverOrigin) {
                    palettePopup._hoverOriginX = px
                    palettePopup._hoverOriginY = py
                    palettePopup._hasHoverOrigin = true
                    return
                }
                var dx = px - palettePopup._hoverOriginX
                var dy = py - palettePopup._hoverOriginY
                if (dx * dx + dy * dy >= 4.0)
                    palettePopup._hoverArmed = true
            }
        }

        transformOrigin: Item.Top
        opacity: openOpacity
        scale: openScale * scopeDipScaleVal
        y: openY

        function triggerScopeDip() {
            scopeDipAnim.stop()
            if (Motion.reducedMotion || Motion.scopeDip <= 0) {
                scopeDipScaleVal = 1.0
                return
            }
            scopeDipAnim.restart()
        }

        // RAV-76 / item 7: Tab into a scope dips the card to 0.97 and back over 120 ms
        // (40 % down = 48 ms, 60 % up = 72 ms, emilEaseOut).
        SequentialAnimation {
            id: scopeDipAnim
            objectName: "commandPaletteScopeDipAnim"
            NumberAnimation {
                target: paletteCard
                property: "scopeDipScaleVal"
                from: 1.0
                to: Motion.scopeDipScale
                duration: Math.max(1, Math.round(Motion.scopeDip * 0.4))
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            NumberAnimation {
                target: paletteCard
                property: "scopeDipScaleVal"
                from: Motion.scopeDipScale
                to: 1.0
                duration: Math.max(1, Motion.scopeDip - Math.round(Motion.scopeDip * 0.4))
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        GlassBackground {
            id: paletteGlassBg
            objectName: "commandPaletteGlassBackground"
            anchors.fill: parent
            size: "panel"
            sourceItem: palettePopup.backdropSourceItem
            active: palettePopup.visible && paletteCard.opacity > 0.01
            sourceOffsetX: palettePopup.x
            sourceOffsetY: palettePopup.y + paletteCard.y
        }

        RavelToolTipHost {}

        Column {
            id: contentCol
            width: paletteCard.width
            spacing: 0

            // ---- Top Search Bar ----
            Item {
                width: parent.width
                height: 48

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 12
                    spacing: 10

                    WonderIcon {
                        name: IconSet.search
                        opticalSize: 20
                        color: Theme.textSecondary
                        Layout.alignment: Qt.AlignVCenter
                    }

                    // Active scope chip (Tab cycles scopes in command mode; RAV-76 / item 7).
                    Rectangle {
                        id: scopeChip
                        objectName: "commandPaletteScopeChip"
                        visible: palettePopup.mode === "command" && palettePopup.activeScope !== "all"
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: scopeChipLabel.implicitWidth + 16
                        width: implicitWidth
                        height: 24
                        radius: 6
                        color: Theme.withA(Theme.workspaceAccent, 0.18)
                        border.width: 1
                        border.color: Theme.withA(Theme.workspaceAccent, 0.45)

                        property real chipShiftX: 0.0
                        property real chipOpacity: 1.0
                        opacity: chipOpacity
                        transform: Translate { x: scopeChip.chipShiftX }

                        function playEnter() {
                            scopeChipEnterAnim.stop()
                            if (!Motion.fadesAllowed) {
                                chipOpacity = 1.0
                                chipShiftX = 0.0
                                return
                            }
                            if (Motion.reducedMotion) {
                                chipShiftX = 0.0
                                chipOpacity = 0.0
                                scopeChipReducedFadeAnim.duration = Motion.fade(Motion.reducedFade)
                                scopeChipReducedFadeAnim.restart()
                                return
                            }
                            chipOpacity = 0.0
                            chipShiftX = -6.0
                            scopeChipEnterAnim.restart()
                        }

                        ParallelAnimation {
                            id: scopeChipEnterAnim
                            NumberAnimation {
                                target: scopeChip
                                property: "chipOpacity"
                                from: 0.0
                                to: 1.0
                                duration: Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                            NumberAnimation {
                                target: scopeChip
                                property: "chipShiftX"
                                from: -6.0
                                to: 0.0
                                duration: Motion.quick
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.emilEaseOut
                            }
                        }

                        NumberAnimation {
                            id: scopeChipReducedFadeAnim
                            target: scopeChip
                            property: "chipOpacity"
                            from: 0.0
                            to: 1.0
                            duration: Motion.fade(Motion.reducedFade)
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }

                        Text {
                            id: scopeChipLabel
                            anchors.centerIn: parent
                            text: palettePopup.activeScopeLabel
                            textFormat: Text.PlainText
                            color: Theme.workspaceAccent
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: palettePopup.clearScope()
                        }
                    }

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            visible: searchInput.text.length === 0
                            text: palettePopup.mode === "address"
                                ? qsTr("Type a URL or search\u2026")
                                : (palettePopup.activeScope !== "all"
                                    ? qsTr("Search %1\u2026").arg(palettePopup.activeScopeLabel.toLowerCase())
                                    : qsTr("Search tabs, Spaces, actions\u2026 (Tab to switch)"))
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody + 1
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

                        TextInput {
                            id: searchInput
                            objectName: "commandPaletteInput"
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            color: Theme.textPrimary
                            selectionColor: Theme.workspaceAccent
                            selectedTextColor: Theme.accentText
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody + 1
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            clip: true
                            focus: true
                            maximumLength: 4096
                            property string _lastSafeText: ""
                            property bool _pendingKeyInput: false

                            function pasteSanitized(useSelection) {
                                if (!palettePopup.tabManager || !palettePopup.tabManager.prepareClipboardPaste)
                                    return false
                                var res = palettePopup.tabManager.prepareClipboardPaste(Boolean(useSelection))
                                if (res.blocked)
                                    return true
                                var clean = String(res.clean || "")
                                if (clean.length === 0)
                                    return true
                                if (selectionStart !== selectionEnd)
                                    remove(selectionStart, selectionEnd)
                                insert(cursorPosition, clean)
                                _lastSafeText = text
                                return true
                            }

                            function paste() {
                                pasteSanitized(false)
                            }

                            MouseArea {
                                anchors.fill: parent
                                acceptedButtons: Qt.MiddleButton
                                cursorShape: Qt.IBeamCursor
                                onPressed: function(mouse) {
                                    searchInput.forceActiveFocus()
                                    if (searchInput.pasteSanitized(true))
                                        mouse.accepted = true
                                }
                            }

                            onTextEdited: {
                                var wasKey = _pendingKeyInput
                                _pendingKeyInput = false
                                var noCtrl = RavelConfig.stripAddressControlChars(text)
                                if (noCtrl !== text) {
                                    if (noCtrl.length === 0 && _lastSafeText.length > 0) {
                                        text = _lastSafeText
                                        cursorPosition = text.length
                                        return
                                    }
                                    var cpos = Math.min(cursorPosition, noCtrl.length)
                                    text = noCtrl
                                    cursorPosition = cpos
                                }
                                if (!wasKey) {
                                    var clean = RavelConfig.sanitizePastedAddress(text)
                                    if (clean.length === 0 && text.trim().length > 0) {
                                        text = _lastSafeText
                                        cursorPosition = text.length
                                        return
                                    }
                                    if (clean !== text) {
                                        var pos = Math.min(cursorPosition, clean.length)
                                        text = clean
                                        cursorPosition = pos
                                    }
                                }
                                _lastSafeText = text
                            }

                            onTextChanged: {
                                if (palettePopup._applyingPrefill || !activeFocus)
                                    _lastSafeText = text
                                if (!palettePopup._applyingPrefill)
                                    palettePopup._userEditedSinceOpen = true
                                if (palettePopup.query !== text) {
                                    palettePopup._openingCascade = false
                                    palettePopup.query = text
                                    palettePopup.selectedIndex = 0
                                    palettePopup._disarmHover()
                                    palettePopup.refreshResults(false)
                                }
                            }

                            Keys.onTabPressed: function(event) {
                                if (palettePopup.mode === "command") {
                                    palettePopup.cycleScope(false)
                                    event.accepted = true
                                }
                            }
                            Keys.onBacktabPressed: function(event) {
                                if (palettePopup.mode === "command") {
                                    palettePopup.cycleScope(true)
                                    event.accepted = true
                                }
                            }
                            Keys.onDownPressed: function(event) {
                                palettePopup.moveSelection(1)
                                event.accepted = true
                            }
                            Keys.onUpPressed: function(event) {
                                palettePopup.moveSelection(-1)
                                event.accepted = true
                            }
                            Keys.onReturnPressed: function(event) {
                                if (event.modifiers & Qt.ControlModifier)
                                    palettePopup.executeSelectedInNewTab()
                                else
                                    palettePopup.executeSelected()
                                event.accepted = true
                            }
                            Keys.onEnterPressed: function(event) {
                                if (event.modifiers & Qt.ControlModifier)
                                    palettePopup.executeSelectedInNewTab()
                                else
                                    palettePopup.executeSelected()
                                event.accepted = true
                            }
                            Keys.onEscapePressed: function(event) {
                                palettePopup.closePalette()
                                event.accepted = true
                            }
                            Keys.onPressed: function(event) {
                                if (event.matches(StandardKey.Paste)) {
                                    _pendingKeyInput = false
                                    if (pasteSanitized(false))
                                        event.accepted = true
                                } else if (event.key === Qt.Key_Backspace && searchInput.text.length === 0 && palettePopup.activeScope !== "all") {
                                    _pendingKeyInput = false
                                    palettePopup.clearScope()
                                    event.accepted = true
                                } else if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_N) {
                                    _pendingKeyInput = false
                                    palettePopup.moveSelection(1)
                                    event.accepted = true
                                } else if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_P) {
                                    _pendingKeyInput = false
                                    palettePopup.moveSelection(-1)
                                    event.accepted = true
                                } else if (event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete
                                           || event.matches(StandardKey.Cut)
                                           || (event.text.length > 0 && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)))) {
                                    _pendingKeyInput = true
                                } else {
                                    _pendingKeyInput = false
                                }
                            }
                        }
                    }

                    // Esc keycap hint
                    Rectangle {
                        implicitWidth: escText.implicitWidth + 12
                        width: implicitWidth
                        height: 22
                        radius: 5
                        color: Theme.fillMuted
                        border.width: 1
                        border.color: Theme.stroke
                        Layout.alignment: Qt.AlignVCenter

                        Text {
                            id: escText
                            anchors.centerIn: parent
                            text: qsTr("Esc")
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall - 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }
                }
            }

            // Hairline divider
            Rectangle {
                width: parent.width
                height: 1
                color: Theme.glassDivider
            }

            // ---- Results List (max 8 visible rows) ----
            Item {
                width: parent.width
                height: palettePopup.results.length > 0
                    ? (Math.min(palettePopup.results.length, 8) * Theme.glassRowHTwoLine + 2 * Theme.glassPadPanel)
                    : 56

                Text {
                    visible: palettePopup.results.length === 0
                    anchors.centerIn: parent
                    text: palettePopup.mode === "address"
                        ? qsTr("Type an address or search term.")
                        : qsTr("No matching tabs, Spaces, or actions.")
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.hintingPreference: Font.PreferNoHinting
                }

                ListView {
                    id: resultsList
                    objectName: "commandPaletteList"
                    visible: palettePopup.results.length > 0
                    anchors.fill: parent
                    anchors.margins: Theme.glassPadPanel
                    clip: true
                    spacing: 0
                    cacheBuffer: 0
                    boundsBehavior: Flickable.StopAtBounds
                    highlightFollowsCurrentItem: false
                    currentIndex: -1
                    model: resultsModel
                    onCountChanged: if (!palettePopup._syncingModel) palettePopup._syncListCurrentIndex()
                    onCurrentIndexChanged: if (!palettePopup._syncingModel) palettePopup._syncListCurrentIndex()

                    // Shared critically-damped GlassHighlight pill (RAV-86 §3.4 & RAV-76),
                    // attached as ListView.highlight so it always tracks currentItem.y including originY.
                    highlight: GlassHighlight {
                        objectName: "commandPaletteHighlight"
                        size: "panel"
                        targetWidth: resultsList.width
                        highlighted: palettePopup.activeOpen
                            && palettePopup.selectedIndex >= 0
                            && palettePopup.results.length > 0
                        current: false
                        glideEnabled: palettePopup.activeOpen && palettePopup._highlightGlideArmed
                    }

                    // RAV-51 search rules while typing: newly added rows fade 90 ms; kept rows stay
                    // still; displaced rows glide 140 ms.
                    add: Transition {
                        enabled: !palettePopup._openingCascade && Motion.fadesAllowed
                        NumberAnimation {
                            property: "rowFade"
                            from: 0.0
                            to: 1.0
                            duration: Motion.fade(90)
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    displaced: Transition {
                        enabled: !palettePopup._openingCascade && !Motion.reducedMotion
                        NumberAnimation {
                            properties: "y"
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    move: Transition {
                        enabled: !palettePopup._openingCascade && !Motion.reducedMotion
                        NumberAnimation {
                            properties: "y"
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    delegate: PaletteResultRow {
                        id: palRow
                        required property string itemKey
                        objectName: "commandPaletteRow_" + index
                        width: resultsList.width
                        modelData: palettePopup._resultMap[itemKey] || ({})
                        isSelected: index === palettePopup.selectedIndex
                        externalHighlight: true
                        activeScope: palettePopup.activeScope
                        slotHoverEnabled: palettePopup.activeOpen && palettePopup._hoverArmed
                        onHovered: function(rowIdx) { palettePopup._handleRowHover(rowIdx) }
                        onHoverMoved: function(rowIdx) { palettePopup._handleRowHover(rowIdx) }
                        onTriggered: function(rowIdx) { palettePopup.executeIndex(rowIdx) }

                        // RAV-76 / item 7: On open only, first 6 rows fade in and rise 4 px, 12 ms apart.
                        function triggerOpenCascade() {
                            openCascadeAnim.stop()
                            if (palettePopup._openingCascade && index < 6 && Motion.fadesAllowed) {
                                palRow.rowFade = 0.0
                                palRow.rowShiftY = Motion.reducedMotion ? 0.0 : 4.0
                                openCascadeAnim.start()
                            } else {
                                palRow.rowFade = 1.0
                                palRow.rowShiftY = 0.0
                            }
                        }

                        Component.onCompleted: triggerOpenCascade()

                        Connections {
                            target: palettePopup
                            function on_OpenEpochChanged() {
                                palRow.triggerOpenCascade()
                            }
                        }

                        SequentialAnimation {
                            id: openCascadeAnim
                            PauseAnimation {
                                duration: Motion.reducedMotion ? 0 : (Math.max(0, Math.min(palRow.index, 5)) * 12)
                            }
                            ParallelAnimation {
                                NumberAnimation {
                                    target: palRow
                                    property: "rowFade"
                                    from: 0.0
                                    to: 1.0
                                    duration: Motion.reducedMotion ? Motion.fade(Motion.reducedFade) : Motion.quick
                                    easing.type: Easing.BezierSpline
                                    easing.bezierCurve: Motion.emilEaseOut
                                }
                                NumberAnimation {
                                    target: palRow
                                    property: "rowShiftY"
                                    from: Motion.reducedMotion ? 0.0 : 4.0
                                    to: 0.0
                                    duration: Motion.reducedMotion ? 0 : Motion.quick
                                    easing.type: Easing.BezierSpline
                                    easing.bezierCurve: Motion.emilEaseOut
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
