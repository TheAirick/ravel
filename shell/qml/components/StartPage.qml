import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell
import "StartSuggestions.js" as StartSuggestions

// Calm Ravel-drawn Start Page overlay (RAV-67).
// Zero WebContent process, zero sidebar row unless in Draft, matches active Space colour.
Item {
    id: startPage
    objectName: "startPageRoot"

    component SpaceIdentityRow: Row {
        id: identityRow
        property bool isPrivate: false
        property color accentColor: Theme.workspaceAccent
        property string workspaceName: ""
        spacing: 7

        Rectangle {
            visible: !identityRow.isPrivate
            width: 8
            height: 8
            radius: 4
            anchors.verticalCenter: parent.verticalCenter
            color: identityRow.accentColor
        }

        WonderIcon {
            visible: identityRow.isPrivate
            name: "shield-check"
            opticalSize: 15
            color: Theme.textSecondary
            anchors.verticalCenter: parent.verticalCenter
        }

        Text {
            text: identityRow.isPrivate ? qsTr("Private") : identityRow.workspaceName
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
            textFormat: Text.PlainText
            anchors.verticalCenter: parent.verticalCenter
        }
    }

    property var tabManager: null
    property var startPageController: null
    property var config: RavelConfig
    property var paletteProvider: PaletteProvider
    property var historyStore: HistoryStore
    property bool compact: false
    property bool searchBoxOnlyMode: false
    property bool searchBoxPopupOpen: false
    property bool afterSetup: false          // RAV-182: the welcome has just ended here
    property bool iconTravels: false         // ... and is still bringing the icon
    readonly property bool showsSetupDone: afterSetup && !compact && !searchBoxHintOnly
    readonly property alias finishedIcon: setupIcon
    property real cornerRadius: 0
    property bool isPrivate: Boolean(tabManager && tabManager.privateContext)
    property color backdropColor: Theme.canvasBackdrop
    property color accentColor: visible ? Theme.workspaceAccent : Theme.accent
    property string workspaceName: visible && tabManager && tabManager.activeWorkspaceName.length > 0
        ? tabManager.activeWorkspaceName
        : qsTr("Personal")

    property string searchQuery: ""
    property int selectedSuggestion: 0
    property var suggestions: []
    // As in the command palette: rows that appear under a resting pointer don't take the selection
    // from the first one; the pointer has to move (RAV-223).
    property bool _hoverArmed: false
    property var _hoverOrigin: null
    property var shortcutTiles: []
    property var recentClosed: []
    property string contextMenuShortcutUrl: ""
    property string addShortcutError: ""
    property bool _shortcutsDirty: true
    property bool _recentDirty: true

    readonly property string effectiveStartPageState: startPage.startPageController
        ? String(startPage.startPageController.startPageState || "none")
        : (startPage.tabManager ? String(startPage.tabManager.startPageState || "none") : "none")
    readonly property bool searchBoxHintOnly: !startPage.compact && startPage.searchBoxOnlyMode
    readonly property string layoutMode: config ? config.startPageLayout : "full"
    readonly property string shortcutsMode: config ? config.startPageShortcuts : "essentials"
    readonly property bool showShortcutLabels: Boolean(config && config.startPageShortcutLabels)
    readonly property bool showsShortcutsSection: !compact && !searchBoxHintOnly && layoutMode !== "search-only"
        && (shortcutTiles.length > 0 || showsCustomShortcuts)
    readonly property bool showsCustomShortcuts: !isPrivate && (shortcutsMode === "custom" || shortcutsMode === "both")
    readonly property bool showsRecentlyClosed: !compact && !searchBoxHintOnly && !isPrivate && layoutMode === "full" && recentClosed.length > 0
    readonly property bool hasOpenOverlay: addShortcutPopup.visible || shortcutContextMenu.visible
    readonly property real _searchColWidth: Math.min(startPage.compact ? 440 : 560, Math.max(260, startPage.width - 48))
    readonly property real _searchColX: Math.round((startPage.width - _searchColWidth) * 0.5)
    readonly property real _centerFrameY: showsSetupDone
        ? Math.max(24, Math.round((startPage.height - 212) / 2))
        : Math.max(startPage.compact ? 24 : 48, Math.round(startPage.height * 0.23))
    readonly property real searchSlotOffsetY: (startPage.compact ? 4 : (spaceLabelRow.implicitHeight > 0 ? spaceLabelRow.implicitHeight + 14 : 30))
        + (showsSetupDone ? setupIcon.height + 24 : 0)
    readonly property rect searchFieldRect: Qt.rect(_searchColX, _centerFrameY + searchSlotOffsetY, _searchColWidth, startPage.compact ? 44 : 48)

    signal urlSubmitted(string rawUrl)
    signal escapePressed()
    signal searchBoxRequested()

    function focusSearch(selectText) {
        if (searchBoxHintOnly) {
            searchBoxRequested()
            return
        }
        searchInput.forceActiveFocus()
        if (selectText)
            searchInput.selectAll()
    }

    function clearSearch() {
        searchQuery = ""
        if (searchInput.text !== "")
            searchInput.text = ""
        suggestions = []
        selectedSuggestion = 0
    }

    function _hoverSuggestion(rowIdx) {
        if (_hoverArmed && rowIdx >= 0 && rowIdx < suggestions.length)
            selectedSuggestion = rowIdx
    }

    function refreshSuggestions() {
        _hoverArmed = false
        _hoverOrigin = suggestionPointer.hovered ? Qt.point(suggestionPointer.pointerX, suggestionPointer.pointerY) : null
        var q = searchQuery.trim()
        if (q.length === 0) {
            suggestions = []
            selectedSuggestion = 0
            return
        }
        suggestions = StartSuggestions.buildSuggestions(
            q,
            tabManager,
            paletteProvider,
            historyStore,
            config,
            { includeDirect: true, includeActions: false, maxItems: 6 }
        )
        selectedSuggestion = suggestions.length > 0 ? 0 : -1
    }

    function rebuildShortcuts() {
        if (!startPage.visible) {
            startPage._shortcutsDirty = true
            return
        }
        startPage._shortcutsDirty = false
        var list = []
        if (compact || layoutMode === "search-only") {
            shortcutTiles = list
            return
        }
        if ((shortcutsMode === "essentials" || shortcutsMode === "both") && !isPrivate) {
            var count = essentialsModel.rowCount()
            for (var i = 0; i < count; ++i) {
                var mi = essentialsModel.index(i, 0)
                var url = String(essentialsModel.data(mi, EssentialsModel.UrlRole) || "")
                var title = String(essentialsModel.data(mi, EssentialsModel.TitleRole) || "")
                var fav = String(essentialsModel.data(mi, EssentialsModel.ActiveFaviconRole) || "")
                if (fav.length === 0) {
                    var favs = essentialsModel.data(mi, EssentialsModel.FaviconsRole) || []
                    if (favs.length > 0)
                        fav = String(favs[0] || "")
                }
                var tid = Number(essentialsModel.data(mi, EssentialsModel.TabIdRole))
                var isSt = Boolean(essentialsModel.data(mi, EssentialsModel.IsStackRole))
                var stId = String(essentialsModel.data(mi, EssentialsModel.StackIdRole) || "")
                var host = tabManager ? tabManager.displayHostForUrl(url) : url
                list.push({
                    key: "ess-" + i,
                    tabId: isNaN(tid) ? -1 : tid,
                    isStack: isSt,
                    stackId: stId,
                    url: url,
                    title: title.length > 0 ? title : host,
                    host: host,
                    favicon: fav,
                    isCustom: false
                })
            }
        }
        if (showsCustomShortcuts && tabManager) {
            var custom = tabManager.startPageShortcutsForWorkspace(tabManager.activeWorkspaceId) || []
            for (var j = 0; j < custom.length; ++j) {
                var c = custom[j]
                if (!c)
                    continue
                list.push({
                    key: "custom-" + j,
                    tabId: -1,
                    isStack: false,
                    stackId: "",
                    url: String(c.url || ""),
                    title: String(c.title || c.host || ""),
                    host: String(c.host || ""),
                    favicon: String(c.faviconSource || ""),
                    isCustom: true
                })
            }
        }
        shortcutTiles = list
    }

    function rebuildRecentClosed() {
        if (!startPage.visible) {
            startPage._recentDirty = true
            return
        }
        startPage._recentDirty = false
        if (compact || isPrivate || layoutMode !== "full" || !tabManager) {
            recentClosed = []
            return
        }
        recentClosed = tabManager.closedTabsForWorkspace(tabManager.activeWorkspaceId, 4) || []
    }

    function submitQuery(raw) {
        var trimmed = String(raw || "").trim()
        if (trimmed.length === 0)
            return false
        if (!compact) {
            searchInput.focus = false
            clearSearch()
            if (startPageController)
                startPageController.commitDraft(trimmed)
            else if (tabManager)
                tabManager.commitDraft(trimmed)
        }
        urlSubmitted(trimmed)
        return true
    }

    function triggerSuggestionAt(idx) {
        if (idx < 0 || idx >= suggestions.length)
            return submitQuery(searchQuery)
        var item = suggestions[idx]
        if (!item)
            return false
        var kind = String(item.kind || "")
        if ((kind === "tab" || kind === "space") && paletteProvider && paletteProvider.execute) {
            clearSearch()
            paletteProvider.execute(String(item.id || ""))
            return true
        }
        return submitQuery(item.commitTarget || item.subtitle || item.title)
    }

    function openAddShortcutDialog() {
        addShortcutError = ""
        addUrlInput.text = ""
        addNameInput.text = ""
        addShortcutPopup.open()
        Qt.callLater(function() {
            addUrlInput.forceActiveFocus()
        })
    }

    function submitNewShortcut() {
        if (!tabManager)
            return
        var u = addUrlInput.text.trim()
        var n = addNameInput.text.trim()
        if (tabManager.addStartPageShortcut(u, n)) {
            addShortcutError = ""
            addShortcutPopup.close()
        } else {
            addShortcutError = qsTr("Enter a valid website address (for example, kagi.com).")
        }
    }

    Component.onCompleted: {
        if (startPage.visible) {
            rebuildShortcuts()
            rebuildRecentClosed()
        }
    }

    onVisibleChanged: {
        if (startPage.visible) {
            if (startPage._shortcutsDirty)
                rebuildShortcuts()
            if (startPage._recentDirty)
                rebuildRecentClosed()
        } else {
            startPage.clearSearch()
            startPage.shortcutTiles = []
            startPage.recentClosed = []
            startPage._shortcutsDirty = true
            startPage._recentDirty = true
        }
    }

    onTabManagerChanged: {
        rebuildShortcuts()
        rebuildRecentClosed()
    }
    onCompactChanged: {
        rebuildShortcuts()
        rebuildRecentClosed()
    }
    onSearchBoxOnlyModeChanged: {
        rebuildShortcuts()
        rebuildRecentClosed()
    }
    onIsPrivateChanged: {
        clearSearch()
        rebuildShortcuts()
        rebuildRecentClosed()
    }
    onLayoutModeChanged: {
        rebuildShortcuts()
        rebuildRecentClosed()
    }
    onShortcutsModeChanged: rebuildShortcuts()

    WindowPointerTracker {
        id: suggestionPointer
        targetWindow: startPage.Window.window
        enabled: startPage.visible
        onPointerMoved: function(px, py) {
            if (!startPage._hoverOrigin) {
                startPage._hoverOrigin = Qt.point(px, py)
                return
            }
            var dx = px - startPage._hoverOrigin.x
            var dy = py - startPage._hoverOrigin.y
            if (dx * dx + dy * dy >= 4.0)
                startPage._hoverArmed = true
        }
    }

    EssentialsModel {
        id: essentialsModel
        tabManager: startPage.visible ? startPage.tabManager : null
        onModelReset: startPage.rebuildShortcuts()
        onRowsInserted: startPage.rebuildShortcuts()
        onRowsRemoved: startPage.rebuildShortcuts()
        onDataChanged: startPage.rebuildShortcuts()
    }

    Connections {
        target: startPage.visible ? startPage.tabManager : null
        function onPrivateSessionReset() { startPage.clearSearch() }
        function onBrowsingDataCleared() { startPage.clearSearch() }
        function onActiveWorkspaceChanged() {
            startPage.clearSearch()
            startPage.rebuildShortcuts()
            startPage.rebuildRecentClosed()
        }
        function onStartPageShortcutsChanged() {
            startPage.rebuildShortcuts()
        }
        function onClosedTabsChanged() {
            startPage.rebuildRecentClosed()
        }
    }

    // ---- Background + non-overlay content (sampled by FrostedBackdrop with zero recursion) ----
    Item {
        id: startPageSceneLayer
        objectName: "startPageSceneLayer"
        anchors.fill: parent
        z: 0

        // ---- Background wash (smooth dithered SpaceWash, RAV-83) ----
        StartPageWash {
            id: startPageWash
            objectName: "startPageWash"
            anchors.fill: parent
            active: startPage.visible && width > 0 && height > 0
            backdropColor: startPage.backdropColor
            accentColor: startPage.accentColor
            topAlpha: Theme.dark ? 0.22 : 0.12
            bottomAlpha: Theme.dark ? 0.13 : 0.07
            cornerRadius: startPage.cornerRadius
        }

        MouseArea {
            anchors.fill: parent
            z: 0
            onClicked: {
                if (addShortcutPopup.visible)
                    addShortcutPopup.close()
                else
                    startPage.focusSearch(false)
            }
        }

        // Calm hint when Search Box mode's pop-up was dismissed with Esc
        Item {
            objectName: "startPageSearchBoxHint"
            visible: startPage.searchBoxHintOnly
            anchors.fill: parent
            z: 3

            SpaceIdentityRow {
                anchors.horizontalCenter: parent.horizontalCenter
                y: startPage._centerFrameY
                isPrivate: startPage.isPrivate
                accentColor: startPage.accentColor
                workspaceName: startPage.workspaceName
            }

            Text {
                visible: !startPage.searchBoxPopupOpen
                anchors.horizontalCenter: parent.horizontalCenter
                y: startPage._centerFrameY + startPage.searchSlotOffsetY + 14
                text: qsTr("Type to search, or press Ctrl+T")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            Keys.onPressed: function(event) {
                if (event.text && event.text.trim().length > 0 && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))) {
                    startPage.searchBoxRequested()
                    event.accepted = true
                }
            }
        }

        // ---- Centered content stack ----
        Item {
            id: centerFrame
            visible: !startPage.searchBoxHintOnly
            x: startPage._searchColX
            width: startPage._searchColWidth
            height: mainCol.implicitHeight
            y: startPage._centerFrameY
            z: 2

            Column {
                id: mainCol
                width: parent.width
                spacing: 0

                // 0. Right after the welcome: the icon it ended in
                Image {
                    id: setupIcon
                    objectName: "startPageSetupIcon"
                    visible: startPage.showsSetupDone
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 64
                    height: 64
                    opacity: startPage.iconTravels ? 0 : 1
                    source: visible ? "qrc:/qt/qml/Ravel/Shell/icons/ravel.svg" : ""
                    sourceSize: Qt.size(64 * Screen.devicePixelRatio, 64 * Screen.devicePixelRatio)
                }
                Item { width: 1; height: 24; visible: startPage.showsSetupDone }

                // 1. Calm Space identity
                SpaceIdentityRow {
                    id: spaceLabelRow
                    objectName: "startPageSpaceLabel"
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: !startPage.compact
                    isPrivate: startPage.isPrivate
                    accentColor: startPage.accentColor
                    workspaceName: startPage.workspaceName
                }

                Item { width: 1; height: startPage.compact ? 4 : 14 }

                // 2. Placeholder slot for the frosted search field (drawn in sibling startPageOverlayLayer)
                Item {
                    id: searchSlot
                    width: parent.width
                    height: startPage.compact ? 44 : 48
                }

            Row {
                id: setupLine
                objectName: "startPageSetupLine"
                readonly property bool ownBox: RavelConfig.effectivePaletteProvider === "builtin"
                visible: startPage.showsSetupDone && RavelConfig.paletteEnabled
                anchors.horizontalCenter: parent.horizontalCenter
                topPadding: 18
                spacing: 5
                Repeater {
                    model: setupLine.ownBox
                        ? [qsTr("You're all set. Press"), RavelConfig.paletteShortcut, qsTr("to find anything.")]
                        : [qsTr("You're all set. Open %1 to find anything.").arg(
                            startPage.paletteProvider.displayNameForProvider(RavelConfig.effectivePaletteProvider).replace(/ \(.*\)$/, ""))]
                    Text {
                        required property string modelData
                        required property int index
                        readonly property bool key: index === 1
                        text: modelData
                        color: key ? Theme.textPrimary : Theme.textSecondary
                        leftPadding: key ? 6 : 0
                        rightPadding: leftPadding
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.hintingPreference: Font.PreferNoHinting
                        textFormat: Text.PlainText
                        Rectangle {
                            visible: parent.key
                            anchors.fill: parent
                            anchors.topMargin: -1
                            anchors.bottomMargin: -1
                            radius: 5
                            color: "transparent"
                            border.width: 1
                            border.color: Theme.inkA(.22)
                        }
                    }
                }
            }

            // 3. Shortcuts row / grid (Essentials, Custom, or Both)
            Item {
                width: 1
                height: startPage.showsShortcutsSection ? 22 : 0
                visible: startPage.showsShortcutsSection
            }

            Flow {
                id: shortcutsFlow
                objectName: "startPageShortcutsRow"
                visible: startPage.showsShortcutsSection
                anchors.horizontalCenter: parent.horizontalCenter
                readonly property int tileSlotCount: startPage.shortcutTiles.length + (startPage.showsCustomShortcuts ? 1 : 0)
                readonly property int cellWidth: startPage.showShortcutLabels ? 72 : 48
                readonly property int idealWidth: tileSlotCount > 0
                    ? (tileSlotCount * cellWidth + (tileSlotCount - 1) * spacing)
                    : 0
                width: Math.min(parent.width, idealWidth)
                spacing: 12

                Repeater {
                    model: startPage.shortcutTiles

                    delegate: Item {
                        id: shortcutTile
                        required property var modelData
                        readonly property bool hovered: tileMouse.containsMouse

                        width: startPage.showShortcutLabels ? 72 : 48
                        height: startPage.showShortcutLabels ? 74 : 48

                        Rectangle {
                            id: tileCard
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 48
                            height: 48
                            radius: 13
                            color: shortcutTile.hovered ? Theme.fillStrong : Theme.inkA(0.055)
                            border.width: 1
                            border.color: shortcutTile.hovered ? Theme.strokeHover : Theme.inkA(0.10)

                            Image {
                                cache: false
                                id: tileFav
                                anchors.centerIn: parent
                                width: 20
                                height: 20
                                visible: String(shortcutTile.modelData.favicon || "").length > 0 && status === Image.Ready
                                source: String(shortcutTile.modelData.favicon || "")
                                fillMode: Image.PreserveAspectFit
                                horizontalAlignment: Image.AlignHCenter
                                verticalAlignment: Image.AlignVCenter
                                smooth: true
                                mipmap: true
                            }

                            WonderIcon {
                                visible: !tileFav.visible
                                anchors.centerIn: parent
                                name: "globe"
                                opticalSize: 18
                                color: Theme.textSecondary
                            }
                        }

                        Text {
                            visible: startPage.showShortcutLabels
                            anchors.top: tileCard.bottom
                            anchors.topMargin: 6
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: parent.width
                            horizontalAlignment: Text.AlignHCenter
                            text: String(shortcutTile.modelData.title || shortcutTile.modelData.host || "")
                            color: shortcutTile.hovered ? Theme.textPrimary : Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            elide: (!shortcutTile.modelData.title && shortcutTile.modelData.host) ? Text.ElideLeft : Text.ElideRight
                            textFormat: Text.PlainText
                        }

                        MouseArea {
                            id: tileMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            cursorShape: Qt.PointingHandCursor
                            onClicked: function(mouse) {
                                if (mouse.button === Qt.RightButton) {
                                    if (shortcutTile.modelData.isCustom) {
                                        startPage.contextMenuShortcutUrl = String(shortcutTile.modelData.url || "")
                                        shortcutContextMenu.menuItems = [{
                                            id: "remove",
                                            label: qsTr("Remove"),
                                            icon: "close",
                                            destructive: true
                                        }]
                                        shortcutContextMenu.openAt(shortcutTile, mouse.x, mouse.y)
                                    }
                                    return
                                }
                                var tid = Number(shortcutTile.modelData.tabId)
                                if (!isNaN(tid) && tid >= 0 && startPage.tabManager) {
                                    if (startPage.startPageController && !startPage.startPageController.isPrimaryWindow)
                                        startPage.startPageController.windowActiveTabId = tid
                                    else
                                        startPage.tabManager.activateTab(tid)
                                } else {
                                    startPage.submitQuery(String(shortcutTile.modelData.url || ""))
                                }
                            }
                        }
                    }
                }

                // "+" add custom shortcut tile
                Item {
                    id: addShortcutTile
                    objectName: "startPageAddShortcutBtn"
                    visible: startPage.showsCustomShortcuts
                    width: startPage.showShortcutLabels ? 72 : 48
                    height: startPage.showShortcutLabels ? 74 : 48

                    Rectangle {
                        id: addCard
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 48
                        height: 48
                        radius: 13
                        color: addTileMouse.containsMouse ? Theme.fillStrong : "transparent"
                        border.width: 1
                        border.color: addTileMouse.containsMouse ? Theme.strokeHover : Theme.stroke

                        WonderIcon {
                            anchors.centerIn: parent
                            name: "plus"
                            opticalSize: 18
                            color: addTileMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                        }
                    }

                    Text {
                        visible: startPage.showShortcutLabels
                        anchors.top: addCard.bottom
                        anchors.topMargin: 6
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Add")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }

                    MouseArea {
                        id: addTileMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: startPage.openAddShortcutDialog()
                    }
                }
            }

            // 4. Recently closed list (up to 4 rows)
            Item {
                width: 1
                height: startPage.showsRecentlyClosed ? 26 : 0
                visible: startPage.showsRecentlyClosed
            }

            Column {
                id: recentClosedCol
                objectName: "startPageRecentClosed"
                visible: startPage.showsRecentlyClosed
                width: parent.width
                spacing: 6

                Text {
                    text: qsTr("Recently closed")
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                    leftPadding: 4
                }

                Rectangle {
                    id: recentBox
                    width: parent.width
                    height: recentClosedListCol.implicitHeight
                    radius: 12
                    color: Theme.settingsCardFill
                    border.width: 1
                    border.color: Theme.settingsRowDivider

                    Column {
                        id: recentClosedListCol
                        width: parent.width
                        spacing: 0

                        Repeater {
                            model: startPage.recentClosed

                            delegate: Item {
                                id: recentRow
                                objectName: "recentClosedRow_" + index
                                required property var modelData
                                required property int index
                                readonly property bool hovered: recentHover.hovered
                                readonly property string kind: String(modelData.kind || "page")
                                readonly property bool isPage: kind === "page"
                                // The site, or "Split of 3 tabs": an icon shows that one, with the words as its tooltip.
                                readonly property string words: String(modelData.detail || modelData.host || "")
                                readonly property string line: recentTitle.text + (words.length > 0 ? ", " + words : "")

                                function reopen() {
                                    searchInput.focus = false
                                    if (startPage.tabManager)
                                        startPage.tabManager.reopenClosedTabAt(Number(modelData.index))
                                }

                                width: recentClosedListCol.width
                                height: 36
                                Accessible.role: Accessible.Button
                                Accessible.name: line
                                Accessible.description: recTimeText.text
                                Accessible.onPressAction: reopen()

                                // Not the MouseArea's own hover: the icons' tooltips would take it, and the row would go dark.
                                HoverHandler { id: recentHover }

                                CardRowHighlight {
                                    first: recentRow.index === 0
                                    last: recentRow.index === startPage.recentClosed.length - 1
                                    boxRadius: recentBox.radius
                                    color: recentRow.hovered ? Theme.fillRowHover : "transparent"
                                }

                                Rectangle {
                                    objectName: "recentClosedDivider"
                                    visible: recentRow.index > 0
                                    anchors.top: parent.top
                                    anchors.left: recentContent.left
                                    anchors.right: recentContent.right
                                    height: 1
                                    // Scale after layout so each line covers a whole number of physical pixels. It is the
                                    // window's ratio, because on Wayland the screen says 2 for every scale between 1 and 2.
                                    transform: Scale {
                                        readonly property var win: recentRow.Window.window
                                        readonly property real dpr: (win && win.devicePixelRatio > 0) ? win.devicePixelRatio : 1.0
                                        yScale: Math.max(1, Math.round(dpr)) / dpr
                                    }
                                    color: Theme.settingsRowDivider
                                }

                                RowLayout {
                                    id: recentContent
                                    anchors.fill: parent
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    spacing: 10

                                    Item {
                                        Layout.preferredWidth: 16
                                        Layout.preferredHeight: 16
                                        Layout.alignment: Qt.AlignVCenter

                                        Image {
                                            cache: false
                                            id: recFav
                                            anchors.fill: parent
                                            visible: String(recentRow.modelData.faviconSource || "").length > 0 && status === Image.Ready
                                            source: String(recentRow.modelData.faviconSource || "")
                                            fillMode: Image.PreserveAspectFit
                                            horizontalAlignment: Image.AlignHCenter
                                            verticalAlignment: Image.AlignVCenter
                                            smooth: true
                                            mipmap: true
                                        }

                                        WonderIcon {
                                            objectName: "recentClosedIcon"
                                            visible: !recFav.visible
                                            anchors.centerIn: parent
                                            name: String(recentRow.modelData.icon || "globe")
                                            opticalSize: 15
                                            color: Theme.textTertiary

                                            ToolTip.visible: folderHover.hovered
                                            ToolTip.delay: 300
                                            ToolTip.text: recentRow.words

                                            HoverHandler {
                                                id: folderHover
                                                enabled: recentRow.kind === "folder"
                                            }
                                        }
                                    }

                                    Text {
                                        id: recentTitle
                                        Layout.fillWidth: true
                                        Layout.alignment: Qt.AlignVCenter
                                        text: String(recentRow.modelData.title || recentRow.modelData.host || recentRow.modelData.url || "")
                                        color: recentRow.hovered ? Theme.textActive : Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody
                                        font.weight: Theme.fontWeightRegular
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: (!recentRow.modelData.title && recentRow.modelData.host) ? Text.ElideLeft : Text.ElideRight
                                        textFormat: Text.PlainText
                                    }

                                    Text {
                                        visible: recentRow.isPage && text.length > 0
                                        Layout.maximumWidth: 160
                                        Layout.alignment: Qt.AlignVCenter
                                        text: recentRow.words
                                        color: Theme.textTertiary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideLeft
                                        textFormat: Text.PlainText
                                    }

                                    // A split or a stack: its icon, ending where the site names end.
                                    WonderIcon {
                                        objectName: "recentClosedKindIcon"
                                        visible: recentRow.kind === "split" || recentRow.kind === "stack"
                                        Layout.alignment: Qt.AlignVCenter
                                        name: recentRow.kind === "stack" ? IconSet.stack : IconSet.split
                                        opticalSize: 16
                                        color: Theme.textSecondary

                                        ToolTip.visible: kindHover.hovered
                                        ToolTip.delay: 300
                                        ToolTip.text: recentRow.words

                                        HoverHandler { id: kindHover }
                                    }

                                    Item {
                                        objectName: "recentClosedTime"
                                        visible: startPage.width >= 560
                                        Layout.preferredWidth: Math.max(48, recTimeText.implicitWidth)
                                        Layout.preferredHeight: 18
                                        Layout.alignment: Qt.AlignVCenter

                                        Text {
                                            id: recTimeText
                                            anchors.right: parent.right
                                            anchors.verticalCenter: parent.verticalCenter
                                            opacity: recentRow.hovered ? 0.0 : 1.0
                                            text: String(recentRow.modelData.relativeTime || "")
                                            color: Theme.textTertiary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontSmall
                                            font.hintingPreference: Font.PreferNoHinting
                                            textFormat: Text.PlainText
                                        }

                                        WonderIcon {
                                            anchors.right: parent.right
                                            anchors.verticalCenter: parent.verticalCenter
                                            opacity: recentRow.hovered ? 1.0 : 0.0
                                            name: "rotate-ccw"
                                            opticalSize: 15
                                            color: Theme.textSecondary
                                        }
                                    }
                                }

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: recentRow.reopen()
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    }

    // ---- Shared frosted-glass search field and suggestions (sibling of startPageSceneLayer) ----
    Item {
        id: startPageOverlayLayer
        objectName: "startPageOverlayLayer"
        anchors.fill: parent
        z: 20

        Item {
            id: searchAnchor
            visible: !startPage.searchBoxHintOnly
            x: centerFrame.x
            y: centerFrame.y + startPage.searchSlotOffsetY
            width: centerFrame.width
            height: searchSlot.height
            z: 20

            Item {
                id: searchField
                objectName: "startPageSearchField"
                readonly property int cardRadius: Theme.popoutRadius
                readonly property int radius: cardRadius
                width: parent.width
                height: parent.height

                SoftShadow {
                    objectName: "startPageSearchSoftShadow"
                    anchors.fill: parent
                    radius: searchField.cardRadius
                    blurSigma: 12.0
                    spread: 28.0
                    offsetY: 6.0
                    active: startPage.visible && !startPage.searchBoxHintOnly && startPage.opacity > 0.01
                }

                FrostedBackdrop {
                    id: searchFrostedBackdrop
                    objectName: "startPageSearchFrostedBackdrop"
                    anchors.fill: parent
                    sourceItem: startPageSceneLayer
                    active: startPage.visible && !startPage.searchBoxHintOnly && startPage.opacity > 0.01
                    sourceOffsetX: searchAnchor.x
                    sourceOffsetY: searchAnchor.y
                    radius: searchField.cardRadius
                    borderWidth: Theme.borderWidth
                    borderColor: searchInput.activeFocus ? Theme.focusRing : Theme.popoverStroke

                    Behavior on borderColor {
                        enabled: Motion.fadesAllowed
                        ColorAnimation { duration: Motion.fast }
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.IBeamCursor
                    onClicked: startPage.focusSearch(false)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 15
                    anchors.rightMargin: 12
                    spacing: 10

                    WonderIcon {
                        name: "search"
                        opticalSize: 18
                        color: searchInput.activeFocus ? Theme.textPrimary : Theme.textSecondary
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            visible: searchInput.text.length === 0
                            text: qsTr("Search the web or enter an address\u2026")
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody + 1
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                        }

                        TextInput {
                            id: searchInput
                            objectName: "startPageSearchInput"
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            color: Theme.textActive
                            selectionColor: startPage.accentColor
                            selectedTextColor: Theme.accentText
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody + 1
                            font.weight: Theme.fontWeightRegular
                            font.hintingPreference: Font.PreferNoHinting
                            clip: true
                            maximumLength: 4096
                            property string _lastSafeText: ""
                            property bool _pendingKeyInput: false

                            function pasteSanitized(useSelection) {
                                if (!startPage.tabManager || !startPage.tabManager.prepareClipboardPaste)
                                    return false
                                var res = startPage.tabManager.prepareClipboardPaste(Boolean(useSelection))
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

                            Keys.onPressed: function(event) {
                                if (event.matches(StandardKey.Paste)) {
                                    _pendingKeyInput = false
                                    if (pasteSanitized(false))
                                        event.accepted = true
                                } else if (event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete
                                           || event.matches(StandardKey.Cut)
                                           || (event.text.length > 0 && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)))) {
                                    _pendingKeyInput = true
                                } else {
                                    _pendingKeyInput = false
                                }
                            }

                            onTextChanged: {
                                if (!activeFocus)
                                    _lastSafeText = text
                                startPage.searchQuery = text
                                if (text.length > 0 && !startPage.compact
                                    && startPage.effectiveStartPageState === "resting") {
                                    if (startPage.startPageController)
                                        startPage.startPageController.promoteRestingToDraft()
                                    else if (startPage.tabManager)
                                        startPage.tabManager.promoteRestingToDraft()
                                }
                                startPage.refreshSuggestions()
                            }

                            Keys.onDownPressed: function(event) {
                                if (startPage.suggestions.length > 0) {
                                    startPage.selectedSuggestion = (startPage.selectedSuggestion + 1) % startPage.suggestions.length
                                    suggestionList.positionViewAtIndex(startPage.selectedSuggestion, ListView.Contain)
                                    event.accepted = true
                                }
                            }

                            Keys.onUpPressed: function(event) {
                                if (startPage.suggestions.length > 0) {
                                    var n = startPage.suggestions.length
                                    startPage.selectedSuggestion = (startPage.selectedSuggestion - 1 + n) % n
                                    suggestionList.positionViewAtIndex(startPage.selectedSuggestion, ListView.Contain)
                                    event.accepted = true
                                }
                            }

                            Keys.onReturnPressed: function(event) {
                                if (startPage.suggestions.length > 0 && startPage.selectedSuggestion >= 0)
                                    startPage.triggerSuggestionAt(startPage.selectedSuggestion)
                                else
                                    startPage.submitQuery(text)
                                event.accepted = true
                            }

                            Keys.onEnterPressed: function(event) {
                                if (startPage.suggestions.length > 0 && startPage.selectedSuggestion >= 0)
                                    startPage.triggerSuggestionAt(startPage.selectedSuggestion)
                                else
                                    startPage.submitQuery(text)
                                event.accepted = true
                            }

                            Keys.onEscapePressed: function(event) {
                                if (text.length > 0) {
                                    startPage.clearSearch()
                                } else {
                                    if (!startPage.compact) {
                                        if (startPage.startPageController)
                                            startPage.startPageController.cancelDraft()
                                        else if (startPage.tabManager)
                                            startPage.tabManager.cancelDraft()
                                    }
                                    startPage.escapePressed()
                                }
                                event.accepted = true
                            }
                        }
                    }

                    // Subtle Enter affordance button when text is typed
                    Rectangle {
                        visible: searchInput.text.trim().length > 0
                        Layout.preferredWidth: 28
                        Layout.preferredHeight: 28
                        Layout.alignment: Qt.AlignVCenter
                        radius: 8
                        color: enterBtnMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted

                        WonderIcon {
                            anchors.centerIn: parent
                            name: "corner-down-left"
                            opticalSize: 15
                            color: Theme.textSecondary
                        }

                        MouseArea {
                            id: enterBtnMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: startPage.submitQuery(searchInput.text)
                        }
                    }
                }
            }

            // Hanging suggestions panel (shared FrostedBackdrop, does not shift shortcuts/recent list below)
            Item {
                id: suggestionsBox
                objectName: "startPageSuggestions"
                readonly property int cardRadius: Theme.popoutRadius
                readonly property int radius: cardRadius
                visible: startPage.searchQuery.trim().length > 0 && startPage.suggestions.length > 0
                anchors.top: searchField.bottom
                anchors.topMargin: 6
                width: parent.width
                height: Math.min(startPage.suggestions.length, 6) * 44 + 12
                z: 40

                SoftShadow {
                    objectName: "startPageSuggestionsSoftShadow"
                    anchors.fill: parent
                    radius: suggestionsBox.cardRadius
                    blurSigma: 12.0
                    spread: 28.0
                    offsetY: 6.0
                    active: startPage.visible && suggestionsBox.visible && startPage.opacity > 0.01
                }

                FrostedBackdrop {
                    id: suggestionsFrostedBackdrop
                    objectName: "startPageSuggestionsFrostedBackdrop"
                    anchors.fill: parent
                    sourceItem: startPageSceneLayer
                    active: startPage.visible && suggestionsBox.visible && startPage.opacity > 0.01
                    sourceOffsetX: searchAnchor.x
                    sourceOffsetY: searchAnchor.y + suggestionsBox.y
                    radius: suggestionsBox.cardRadius
                    borderWidth: Theme.borderWidth
                }

                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                }

                ListView {
                    id: suggestionList
                    anchors.fill: parent
                    anchors.margins: 6
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    model: startPage.suggestions

                    delegate: PaletteResultRow {
                        width: suggestionList.width
                        isSelected: index === startPage.selectedSuggestion
                        onHovered: function(rowIdx) { startPage._hoverSuggestion(rowIdx) }
                        onHoverMoved: function(rowIdx) { startPage._hoverSuggestion(rowIdx) }
                        onTriggered: function(rowIdx) { startPage.triggerSuggestionAt(rowIdx) }
                    }
                }
            }
        }
    }

    // Context menu for removing a custom start page shortcut
    PopoverCard {
        id: shortcutContextMenu
        objectName: "startPageShortcutContextMenu"
        onMenuItemTriggered: function(actionId) {
            if (actionId === "remove" && startPage.tabManager && startPage.contextMenuShortcutUrl.length > 0) {
                startPage.tabManager.removeStartPageShortcut(startPage.contextMenuShortcutUrl)
            }
            startPage.contextMenuShortcutUrl = ""
        }
    }

    // Inline modal card for adding a custom Start Page shortcut via "+" tile
    Popup {
        id: addShortcutPopup
        objectName: "startPageAddShortcutPopup"
        popupType: Popup.Item
        modal: false
        focus: true
        padding: 14
        width: Math.min(340, startPage.width - 32)
        x: Math.round((startPage.width - width) / 2)
        y: Math.max(24, centerFrame.y + 40)
        z: 120
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Item {
            SoftShadow {
                objectName: "startPageAddShortcutSoftShadow"
                anchors.fill: parent
                radius: Theme.popoutRadius
                blurSigma: 12.0
                spread: 28.0
                offsetY: 6.0
                active: startPage.visible && addShortcutPopup.visible && addShortcutPopup.opacity > 0.01
            }

            FrostedBackdrop {
                objectName: "startPageAddShortcutFrostedBackdrop"
                anchors.fill: parent
                sourceItem: startPageSceneLayer
                active: startPage.visible && addShortcutPopup.visible && addShortcutPopup.opacity > 0.01
                sourceOffsetX: addShortcutPopup.x
                sourceOffsetY: addShortcutPopup.y
                radius: Theme.popoutRadius
                borderWidth: Theme.borderWidth
            }
        }

        contentItem: ColumnLayout {
            spacing: 10

            Text {
                text: qsTr("Add start page shortcut")
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            Rectangle {
                Layout.fillWidth: true
                height: 32
                radius: 8
                color: Theme.fillMuted
                border.width: 1
                border.color: addUrlInput.activeFocus ? Theme.focusRing : Theme.stroke

                TextInput {
                    id: addUrlInput
                    objectName: "startPageAddUrlInput"
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    verticalAlignment: Text.AlignVCenter
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    clip: true
                    Keys.onReturnPressed: startPage.submitNewShortcut()
                    Keys.onEnterPressed: startPage.submitNewShortcut()

                    Text {
                        anchors.fill: parent
                        verticalAlignment: Text.AlignVCenter
                        visible: addUrlInput.text.length === 0
                        text: qsTr("Website address (for example, kagi.com)")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                height: 32
                radius: 8
                color: Theme.fillMuted
                border.width: 1
                border.color: addNameInput.activeFocus ? Theme.focusRing : Theme.stroke

                TextInput {
                    id: addNameInput
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    verticalAlignment: Text.AlignVCenter
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    clip: true
                    Keys.onReturnPressed: startPage.submitNewShortcut()
                    Keys.onEnterPressed: startPage.submitNewShortcut()

                    Text {
                        anchors.fill: parent
                        verticalAlignment: Text.AlignVCenter
                        visible: addNameInput.text.length === 0
                        text: qsTr("Name (optional)")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                }
            }

            Text {
                visible: startPage.addShortcutError.length > 0
                Layout.fillWidth: true
                text: startPage.addShortcutError
                color: Theme.danger
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Item { Layout.fillWidth: true }

                Rectangle {
                    implicitWidth: cancelAddLabel.implicitWidth + 18
                    implicitHeight: 28
                    radius: 7
                    color: cancelAddMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted

                    Text {
                        id: cancelAddLabel
                        anchors.centerIn: parent
                        text: qsTr("Cancel")
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        textFormat: Text.PlainText
                    }

                    MouseArea {
                        id: cancelAddMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: addShortcutPopup.close()
                    }
                }

                Rectangle {
                    implicitWidth: saveAddLabel.implicitWidth + 20
                    implicitHeight: 28
                    radius: 7
                    color: saveAddMouse.containsMouse ? Qt.darker(startPage.accentColor, 1.08) : startPage.accentColor

                    Text {
                        id: saveAddLabel
                        anchors.centerIn: parent
                        text: qsTr("Add")
                        color: Theme.accentText
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightSemiBold
                        textFormat: Text.PlainText
                    }

                    MouseArea {
                        id: saveAddMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: startPage.submitNewShortcut()
                    }
                }
            }
        }
    }
}
