import QtQuick
import QtQuick.Shapes
import Qt.labs.qmlmodels
import Ravel.Shell

// RAV-76 / RAV-53 item 4 / RAV-108: Pixel-faithful read-only page view of a non-active Space during
// a Space pager transition (leaving page, intermediate page on a jump, or live neighbour during a
// swipe). Kept in SpaceStrip's bounded LRU cache (max 4 pages), paused when idle (active: false on
// SidebarListModel, snapshotSource released), and built from lightweight read-only PagerTabRow
// delegates with ListView reuseItems: true so switching Spaces stays well under the 8 ms budget.
Item {
    id: pageRoot

    property var tabManager: null
    property string workspaceId: ""
    property int pageIndex: -1
    property int activeTabId: -1
    property color spaceAccent: Theme.workspaceAccent
    property real initialContentY: 0
    property bool snapshotMode: true
    // True while participating in an active transition (visible on screen) or being warmed.
    property bool cacheActive: false
    property bool _warming: false
    property bool _needsLayout: true
    // Notifying snapshot of workspacePinnedCount so cached pages never freeze stale "Pinned (N)"
    // labels across reuse when tabs are pinned/unpinned (RAV-108 R1).
    property int pinnedCountSnapshot: 0

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool useSnapshot: cacheActive && snapshotMode && !isSoftwareRenderer && width > 1 && height > 1
    readonly property string newTabPosition: RavelConfig.newTabPosition
    readonly property int estimatedContentHeight: pageModel.count * (Theme.rowH + Theme.rowGap)
        + pageModel.tileLineCount * (Theme.folderTileH + Theme.tileGap)
        + pageModel.tileGridCount * (2 * Theme.folderGridPadY - Theme.rowH)
        + pageModel.stackedSplitCount * (Theme.splitRowH(Theme.rowH, true) - Theme.rowH)
    readonly property bool listOverflows: height > 0
        && (estimatedContentHeight + Theme.rowH + Theme.rowGap) > height

    property bool _capturedVisible: false
    property bool _pendingSync: false
    property bool _destroyed: false
    property Item _activeRowItem: null

    Component.onDestruction: _destroyed = true

    function _syncActiveRow() {
        if (_destroyed)
            return
        var found = null
        var children = pageListView.contentItem ? pageListView.contentItem.children : []
        for (var i = 0; i < children.length; ++i) {
            var ch = children[i]
            if (ch && !ch.pooled && ch._pagerIsActiveRow === true) {
                found = ch
                break
            }
        }
        pageRoot._activeRowItem = found
    }

    function _applyScrollAndLayout(forceScrollCheck) {
        if (_destroyed)
            return
        if (_needsLayout) {
            pageListView.forceLayout()
            _needsLayout = false
        }
        if (forceScrollCheck) {
            var maxY = Math.max(0, pageListView.contentHeight - pageListView.height)
            var wantY = (initialContentY > 0 && pageListView.contentHeight > pageListView.height)
                ? Math.min(maxY, initialContentY)
                : 0
            if (Math.abs(pageListView.contentY - wantY) > 0.5) {
                pageListView.contentY = wantY
                pageListView.forceLayout()
            }
        }
        _syncActiveRow()
    }

    function _refreshPinnedCount() {
        if (_destroyed)
            return
        pinnedCountSnapshot = (tabManager && workspaceId.length > 0)
            ? tabManager.workspacePinnedCount(workspaceId)
            : 0
    }

    function prepareForDisplay(pIndex, actTabId, contentY, snapMode, wsAccent, deferSync) {
        if (_destroyed)
            return
        _warming = false
        pageIndex = pIndex
        activeTabId = actTabId
        initialContentY = contentY
        snapshotMode = snapMode
        spaceAccent = wsAccent
        _capturedVisible = false
        cacheActive = true
        if (deferSync && opacity <= 0.001) {
            _pendingSync = true
            return
        }
        _pendingSync = false
        pageModel.syncIfDirty()
        _refreshPinnedCount()
        _applyScrollAndLayout(true)
        if (useSnapshot && opacity > 0.001) {
            _capturedVisible = true
            if (snapshotSourceLoader.item)
                snapshotSourceLoader.item.scheduleUpdate()
        }
    }

    function warmIdle(actTabId, wsAccent) {
        if (_destroyed || cacheActive || workspaceId.length === 0)
            return
        activeTabId = actTabId
        spaceAccent = wsAccent
        initialContentY = 0
        _warming = true
        pageModel.syncIfDirty()
        _refreshPinnedCount()
        _applyScrollAndLayout(false)
        _warming = false
    }

    function parkIdle() {
        if (_destroyed)
            return
        _warming = false
        _pendingSync = false
        cacheActive = false
        _capturedVisible = false
        pageIndex = -1
        objectName = ""
    }

    function _scheduleCapture() {
        Qt.callLater(function() {
            if (pageRoot && !pageRoot._destroyed && pageRoot.cacheActive) {
                pageRoot._applyScrollAndLayout(true)
                if (pageRoot.useSnapshot && snapshotSourceLoader.item)
                    snapshotSourceLoader.item.scheduleUpdate()
            }
        })
    }

    onOpacityChanged: {
        if (cacheActive && opacity > 0.001) {
            if (_pendingSync) {
                _pendingSync = false
                pageModel.syncIfDirty()
                _refreshPinnedCount()
                _applyScrollAndLayout(true)
            }
            if (useSnapshot && !_capturedVisible) {
                _capturedVisible = true
                _applyScrollAndLayout(false)
                if (snapshotSourceLoader.item)
                    snapshotSourceLoader.item.scheduleUpdate()
            }
        }
    }
    onWorkspaceIdChanged: {
        _capturedVisible = false
        _activeRowItem = null
        _needsLayout = true
        _refreshPinnedCount()
    }
    onTabManagerChanged: _refreshPinnedCount()
    onActiveTabIdChanged: {
        if (cacheActive)
            _syncActiveRow()
    }
    onWidthChanged: if (useSnapshot) _scheduleCapture()
    onHeightChanged: if (useSnapshot) _scheduleCapture()

    SidebarListModel {
        id: pageModel
        // Declared first so idle cached pages do zero work while other Spaces mutate.
        // In snapshotMode (pick/jump slides), prepareForDisplay() syncs once and keeps the model
        // paused during the slide so switchWorkspace's subsequent workspacesChanged/structureChanged
        // signals never trigger redundant 200-tab rebuilds on the switch frame (RAV-108).
        active: (pageRoot.cacheActive && !pageRoot.snapshotMode) || pageRoot._warming
        tabManager: pageRoot.tabManager
        config: RavelConfig
        workspaceId: pageRoot.workspaceId
    }

    Connections {
        target: pageModel
        function onRowsInserted() { pageRoot._needsLayout = true; pageRoot._refreshPinnedCount() }
        function onRowsRemoved() { pageRoot._needsLayout = true; pageRoot._refreshPinnedCount() }
        function onRowsMoved() { pageRoot._needsLayout = true }
        function onModelReset() { pageRoot._needsLayout = true; pageRoot._refreshPinnedCount() }
        function onDataChanged() { pageRoot._refreshPinnedCount() }
        function onWorkspaceIdChanged() { pageRoot._needsLayout = true; pageRoot._refreshPinnedCount() }
    }

    // Lightweight read-only "+ New Tab" row matching resting NewTabRow.qml pixel-for-pixel
    // without PressSpring, HoverHandler, MouseAreas, or Color/Rotation animations.
    component PagerNewTabRow: Item {
        height: Theme.rowH

        WonderIcon {
            x: Theme.rowPadL - 1
            anchors.verticalCenter: parent.verticalCenter
            name: "plus"
            opticalSize: 18
            animateColor: false
            color: Theme.iconSecondary
        }

        Text {
            x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("New Tab")
            color: Theme.inkA(0.50)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }

        WonderIcon {
            anchors.right: parent.right
            anchors.rightMargin: Theme.closeBtnInset + Math.round((Theme.closeBtnSize - 16) * 0.5)
            anchors.verticalCenter: parent.verticalCenter
            name: "chevron-down"
            opticalSize: 16
            animateColor: false
            color: Theme.iconSecondary
        }
    }

    Item {
        id: pageContent
        anchors.fill: parent
        enabled: false

        Item {
            id: pageListClip
            readonly property int sideRoom: Theme.sidebarPadX
            anchors.fill: parent
            anchors.leftMargin: -sideRoom
            anchors.rightMargin: -sideRoom
            anchors.bottomMargin: stickyBottomNewTabRow.visible ? (Theme.rowH + Theme.rowGap) : 0
            clip: true

            ListView {
                id: pageListView
                anchors.fill: parent
                anchors.leftMargin: pageListClip.sideRoom
                anchors.rightMargin: pageListClip.sideRoom
                model: pageModel
                spacing: Theme.rowGap
                clip: false
                interactive: false
                boundsBehavior: Flickable.StopAtBounds
                cacheBuffer: 0
                reuseItems: true
                currentIndex: -1
                keyNavigationEnabled: false

                // Pixel-identical active pill matching ActiveRowPill.qml underneath the active row.
                Item {
                    id: pagerActivePill
                    parent: pageListView.contentItem
                    z: -4
                    enabled: false
                    readonly property Item targetRow: pageRoot._activeRowItem
                    visible: targetRow !== null && targetRow.visible && !targetRow.pooled
                    x: targetRow ? targetRow.pillX : 0
                    y: targetRow ? targetRow.y : 0
                    width: targetRow ? targetRow.pillWidth : 0
                    height: targetRow ? targetRow.height : Theme.rowH

                    Loader {
                        anchors.fill: parent
                        active: pagerActivePill.visible && !pageRoot.isSoftwareRenderer
                        sourceComponent: SoftShadow {
                            radius: Theme.radiusRow
                            spread: Math.min(10.0, Theme.sidebarPadX)
                            blurSigma: 0.7 * spread
                            offsetY: 0.0
                            shadowColor: Theme.withA(pageRoot.spaceAccent, Theme.dark ? 0.20 : 0.16)
                            active: true
                        }
                    }

                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.radiusRow
                        color: Theme.tabActiveFill
                        border.width: Theme.borderWidth
                        border.color: Qt.tint(Theme.tabActiveBorder, Theme.withA(pageRoot.spaceAccent, Theme.dark ? 0.22 : 0.18))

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

                delegate: DelegateChooser {
                    role: "kind"

                    DelegateChoice {
                        roleValue: "tab"
                        PagerTabRow {
                            id: pagerTab
                            required property int index
                            required tabId
                            required title
                            required faviconSource
                            required depth
                            required isActive
                            required isLoaded
                            required canUnload
                            required isLoading
                            required agentActive
                            required agentPaused
                            required leftForUser
                            required leftByAgent
                            required isAudible
                            required isMuted
                            required isPinned
                            required isPeek
                            required isDraft
                            required isStack
                            required stackCount
                            required stackFavicons
                            required archiveSoonFraction

                            readonly property bool _pagerIsActiveRow: effectiveActive

                            width: pageListView.width
                            useForcedActive: pageRoot.activeTabId >= 0
                            forceActive: pageRoot.activeTabId >= 0 && tabId === pageRoot.activeTabId

                            on_PagerIsActiveRowChanged: {
                                if (!pooled && _pagerIsActiveRow)
                                    pageRoot._activeRowItem = pagerTab
                                else if (pageRoot._activeRowItem === pagerTab)
                                    pageRoot._activeRowItem = null
                            }
                            ListView.onPooled: {
                                if (pageRoot._activeRowItem === pagerTab)
                                    pageRoot._activeRowItem = null
                            }
                            ListView.onReused: {
                                if (_pagerIsActiveRow)
                                    pageRoot._activeRowItem = pagerTab
                            }
                            Component.onCompleted: {
                                if (_pagerIsActiveRow)
                                    pageRoot._activeRowItem = pagerTab
                            }
                            Component.onDestruction: {
                                if (pageRoot._activeRowItem === pagerTab)
                                    pageRoot._activeRowItem = null
                            }
                        }
                    }

                    DelegateChoice {
                        roleValue: "split"
                        SplitTabRow {
                            objectName: ""
                            required property int index
                            required rowKey
                            required splitGroupId
                            required splitPanes
                            required depth
                            required isActive
                            required isPinned
                            required isPeek
                            required groupId
                            width: pageListView.width
                            enabled: false
                            tabManager: pageRoot.tabManager
                            suppressHoverHighlight: true
                        }
                    }

                    DelegateChoice {
                        roleValue: "group"
                        TabGroupSection {
                            objectName: ""
                            required property int index
                            required rowKey
                            required groupId
                            required title
                            required depth
                            required isPinned
                            required isExpanded
                            required viewMode
                            required groupColor
                            required childCount
                            required activeInGroup
                            width: pageListView.width
                            enabled: false
                            suppressHoverHighlight: true
                            accentOverride: pageRoot.spaceAccent
                        }
                    }

                    DelegateChoice {
                        roleValue: "tileGrid"
                        FolderTileGrid {
                            objectName: ""
                            required property int index
                            required rowKey
                            required groupId
                            required property string title
                            required depth
                            required isPinned
                            required isPeek
                            required groupColor
                            required viewMode
                            required tileCount
                            width: pageListView.width
                            enabled: false
                            tabManager: pageRoot.tabManager
                            workspaceId: pageRoot.workspaceId
                            gridRowIndex: index
                            folderName: title
                            suppressHoverHighlight: true
                        }
                    }

                    DelegateChoice {
                        roleValue: "divider"
                        Item {
                            id: pagerDivider
                            required property int index
                            property bool pooled: false
                            readonly property bool pinnedCollapsed: pageRoot.tabManager ? pageRoot.tabManager.pinnedCollapsed : false
                            readonly property int pinnedCount: pageRoot.pinnedCountSnapshot
                            readonly property real dashLeftX: pinnedCollapsed && collapsedPinnedLoader.item
                                ? Math.round(Theme.rowPadL + collapsedPinnedLoader.item.width + 7)
                                : Theme.rowPadL
                            readonly property real dashWidth: Math.max(0, Math.round(width - Theme.rowPadL) - dashLeftX)

                            width: pageListView.width
                            height: Theme.dividerBlockH
                            visible: !pooled
                            ListView.onPooled: pagerDivider.pooled = true
                            ListView.onReused: pagerDivider.pooled = false

                            Loader {
                                id: collapsedPinnedLoader
                                active: pagerDivider.pinnedCollapsed
                                x: Theme.rowPadL
                                anchors.verticalCenter: parent.verticalCenter
                                sourceComponent: Row {
                                    spacing: 4
                                    opacity: 0.78

                                    Item {
                                        width: 9
                                        height: 9
                                        anchors.verticalCenter: parent.verticalCenter
                                        WonderIcon {
                                            anchors.centerIn: parent
                                            name: "chevron-right"
                                            opticalSize: 16
                                            animateColor: false
                                            color: Theme.iconSecondary
                                        }
                                    }

                                    Text {
                                        objectName: "pagerCollapsedPinnedLabel"
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: pagerDivider.pinnedCount > 0
                                            ? qsTr("Pinned (%1)").arg(pagerDivider.pinnedCount)
                                            : qsTr("Pinned")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.weight: Theme.fontWeightMedium
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                }
                            }

                            Shape {
                                id: pagerDashedLine
                                x: pagerDivider.dashLeftX
                                width: pagerDivider.dashWidth
                                height: 2
                                anchors.verticalCenter: parent.verticalCenter
                                visible: pagerDivider.dashWidth >= 10

                                ShapePath {
                                    strokeWidth: 1
                                    strokeColor: Theme.inkA(0.16)
                                    fillColor: "transparent"
                                    strokeStyle: ShapePath.DashLine
                                    dashPattern: [2, 3]
                                    startX: 0
                                    startY: 1
                                    PathLine {
                                        x: pagerDashedLine.width
                                        y: 1
                                    }
                                }
                            }
                        }
                    }

                    DelegateChoice {
                        roleValue: "newTab"
                        PagerNewTabRow {
                            id: pagerNewTabDelegate
                            required property int index
                            property bool pooled: false
                            width: pageListView.width
                            visible: !pooled
                            ListView.onPooled: pagerNewTabDelegate.pooled = true
                            ListView.onReused: pagerNewTabDelegate.pooled = false
                        }
                    }

                    DelegateChoice {
                        roleValue: "draft"
                        Item {
                            id: draftWrap
                            required property int index
                            required property string title
                            required property string rowKey
                            required property bool isActive
                            property bool pooled: false

                            readonly property bool _pagerIsActiveRow: isActive
                            readonly property real pillX: innerDraft.pillX
                            readonly property real pillWidth: innerDraft.pillWidth

                            width: pageListView.width
                            height: innerDraft.height
                            visible: !pooled

                            ListView.onPooled: {
                                draftWrap.pooled = true
                                if (pageRoot._activeRowItem === draftWrap)
                                    pageRoot._activeRowItem = null
                            }
                            ListView.onReused: {
                                draftWrap.pooled = false
                                if (_pagerIsActiveRow)
                                    pageRoot._activeRowItem = draftWrap
                            }
                            Component.onCompleted: {
                                if (_pagerIsActiveRow)
                                    pageRoot._activeRowItem = draftWrap
                            }
                            Component.onDestruction: {
                                if (pageRoot._activeRowItem === draftWrap)
                                    pageRoot._activeRowItem = null
                            }

                            DraftTabRow {
                                id: innerDraft
                                objectName: ""
                                width: parent.width
                                enabled: false
                                tabManager: pageRoot.tabManager
                                title: draftWrap.title
                                rowKey: draftWrap.rowKey
                                isActive: draftWrap.isActive
                            }
                        }
                    }
                }

                // Inline bottom "+ New Tab" row when list does not overflow (matches SidebarList.qml)
                footer: Item {
                    width: pageListView.width
                    height: (pageRoot.newTabPosition === "bottom" && !pageRoot.listOverflows)
                        ? (Theme.rowH + Theme.rowGap)
                        : 0
                    visible: height > 0

                    Loader {
                        active: parent.visible
                        y: Theme.rowGap
                        width: parent.width
                        height: Theme.rowH
                        sourceComponent: PagerNewTabRow {}
                    }
                }
            }
        }

        // Sticky footer "+ New Tab" row when list overflows (matches SidebarList.qml)
        Loader {
            id: stickyBottomNewTabRow
            readonly property bool shown: pageRoot.newTabPosition === "bottom" && pageRoot.listOverflows
            active: shown
            visible: shown
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: Theme.rowH
            sourceComponent: PagerNewTabRow {}
        }
    }

    // One-shot GPU snapshot of the page while participating in a slide (0 GUI cost per frame;
    // lazy-loaded so software renderer and idle cached pages allocate zero ShaderEffectSource).
    Loader {
        id: snapshotSourceLoader
        anchors.fill: parent
        active: pageRoot.useSnapshot
        sourceComponent: ShaderEffectSource {
            sourceItem: pageContent
            live: false
            hideSource: true
            smooth: true
        }
    }
}
