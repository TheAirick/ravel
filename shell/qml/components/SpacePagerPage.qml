import QtQuick
import Qt.labs.qmlmodels
import Ravel.Shell

// RAV-76 / RAV-53 item 4: Pixel-faithful read-only page view of a non-active Space during a Space
// pager transition (leaving page, intermediate page on a jump, or live neighbour during a swipe).
// Uses the exact same row components as SidebarList (TabRow, SplitTabRow, TabGroupSection,
// FolderTileGrid, SectionDivider, NewTabRow, DraftTabRow + ActiveRowPill appearance) so the
// leaving page never visibly pops or flickers on the first moving frame.
// In snapshotMode (pick/jump) on GPU, captures once into a ShaderEffectSource { live: false }
// so the 277 ms slide costs 0 GUI-thread work per frame; released when the transition ends.
Item {
    id: pageRoot

    property var tabManager: null
    property string workspaceId: ""
    property int pageIndex: -1
    property int activeTabId: -1
    property color spaceAccent: Theme.workspaceAccent
    property real initialContentY: 0
    property bool snapshotMode: true

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool useSnapshot: snapshotMode && !isSoftwareRenderer && width > 1 && height > 1
    readonly property string newTabPosition: RavelConfig.newTabPosition
    readonly property int estimatedContentHeight: pageModel.count * (Theme.rowH + Theme.rowGap)
        + pageModel.tileLineCount * (Theme.folderTileH + Theme.tileGap)
        + pageModel.tileGridCount * (2 * Theme.folderGridPadY - Theme.rowH)
    readonly property bool listOverflows: height > 0
        && (estimatedContentHeight + Theme.rowH + Theme.rowGap) > height

    property bool _capturedVisible: false
    property bool _completed: false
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
            if (ch && ch._pagerIsActiveRow === true) {
                found = ch
                break
            }
        }
        pageRoot._activeRowItem = found
    }

    function _scheduleCapture() {
        Qt.callLater(function() {
            if (pageRoot && !pageRoot._destroyed)
                pageRoot.captureNow()
        })
    }

    function captureNow() {
        if (_destroyed)
            return
        pageListView.forceLayout()
        if (initialContentY > 0 && pageListView.contentHeight > pageListView.height) {
            var maxY = Math.max(0, pageListView.contentHeight - pageListView.height)
            pageListView.contentY = Math.min(maxY, initialContentY)
            pageListView.forceLayout()
        }
        _syncActiveRow()
        if (useSnapshot)
            snapshotSource.scheduleUpdate()
    }

    onOpacityChanged: {
        if (opacity > 0.001 && useSnapshot && !_capturedVisible) {
            _capturedVisible = true
            captureNow()
        }
    }
    onWorkspaceIdChanged: {
        _capturedVisible = false
        _activeRowItem = null
        if (_completed)
            _scheduleCapture()
    }
    onWidthChanged: if (useSnapshot) _scheduleCapture()
    onHeightChanged: if (useSnapshot) _scheduleCapture()
    Component.onCompleted: {
        _completed = true
        captureNow()
    }

    SidebarListModel {
        id: pageModel
        tabManager: pageRoot.tabManager
        config: RavelConfig
        workspaceId: pageRoot.workspaceId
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
                currentIndex: -1
                keyNavigationEnabled: false

                // Pixel-identical active pill matching ActiveRowPill.qml underneath the active row.
                Item {
                    id: pagerActivePill
                    parent: pageListView.contentItem
                    z: -4
                    enabled: false
                    readonly property Item targetRow: pageRoot._activeRowItem
                    visible: targetRow !== null && targetRow.visible
                    x: targetRow ? targetRow.pillX : 0
                    y: targetRow ? targetRow.y : 0
                    width: targetRow ? targetRow.pillWidth : 0
                    height: targetRow ? targetRow.height : Theme.rowH

                    SoftShadow {
                        anchors.fill: parent
                        radius: Theme.radiusRow
                        spread: Math.min(10.0, Theme.sidebarPadX)
                        blurSigma: 0.7 * spread
                        offsetY: 0.0
                        shadowColor: Theme.withA(pageRoot.spaceAccent, Theme.dark ? 0.20 : 0.16)
                        active: pagerActivePill.visible && !pageRoot.isSoftwareRenderer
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
                        Item {
                            id: tabWrap
                            required property int index
                            required property string rowKey
                            required property int tabId
                            required property string title
                            required property string url
                            required property string faviconSource
                            required property int depth
                            required property bool isActive
                            required property bool isLoaded
                            required property bool canUnload
                            required property bool isLoading
                            required property string lifecycleState
                            required property bool agentActive
                            required property bool agentPaused
                            required property bool isAudible
                            required property bool isMuted
                            required property bool isPinned
                            required property bool isPeek
                            required property bool isDraft
                            required property bool recentlySpawned
                            required property string groupId
                            required property bool isStack
                            required property string stackId
                            required property string stackName
                            required property int stackCount
                            required property var stackFavicons
                            required property real archiveSoonFraction
                            required property int archiveMinutesRemaining

                            readonly property bool _pagerIsActiveRow:
                                isActive || (pageRoot.activeTabId >= 0 && tabId === pageRoot.activeTabId)
                            readonly property real pillX: innerTab.pillX
                            readonly property real pillWidth: innerTab.pillWidth

                            width: pageListView.width
                            height: innerTab.height

                            on_PagerIsActiveRowChanged: {
                                if (_pagerIsActiveRow)
                                    pageRoot._activeRowItem = tabWrap
                                else if (pageRoot._activeRowItem === tabWrap)
                                    pageRoot._activeRowItem = null
                            }
                            Component.onCompleted: {
                                if (_pagerIsActiveRow)
                                    pageRoot._activeRowItem = tabWrap
                            }
                            Component.onDestruction: {
                                if (pageRoot._activeRowItem === tabWrap)
                                    pageRoot._activeRowItem = null
                            }

                            TabRow {
                                id: innerTab
                                objectName: ""
                                width: parent.width
                                enabled: false
                                tabManager: pageRoot.tabManager
                                rowKey: tabWrap.rowKey
                                tabId: tabWrap.tabId
                                title: tabWrap.title
                                url: tabWrap.url
                                faviconSource: tabWrap.faviconSource
                                depth: tabWrap.depth
                                isActive: tabWrap._pagerIsActiveRow
                                isLoaded: tabWrap.isLoaded
                                canUnload: tabWrap.canUnload
                                isLoading: tabWrap.isLoading
                                lifecycleState: tabWrap.lifecycleState
                                agentActive: tabWrap.agentActive
                                agentPaused: tabWrap.agentPaused
                                isAudible: tabWrap.isAudible
                                isMuted: tabWrap.isMuted
                                isPinned: tabWrap.isPinned
                                isPeek: tabWrap.isPeek
                                isDraft: tabWrap.isDraft
                                recentlySpawned: false
                                groupId: tabWrap.groupId
                                isStack: tabWrap.isStack
                                stackId: tabWrap.stackId
                                stackName: tabWrap.stackName
                                stackCount: tabWrap.stackCount
                                stackFavicons: tabWrap.stackFavicons
                                archiveSoonFraction: tabWrap.archiveSoonFraction
                                archiveMinutesRemaining: tabWrap.archiveMinutesRemaining
                                openOnPress: false
                                suppressHoverHighlight: true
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
                            openOnPress: false
                            suppressHoverHighlight: true
                        }
                    }

                    DelegateChoice {
                        roleValue: "divider"
                        SectionDivider {
                            objectName: ""
                            required property int index
                            width: pageListView.width
                            enabled: false
                            pinnedCollapsed: pageRoot.tabManager ? pageRoot.tabManager.pinnedCollapsed : false
                            pinnedCount: pageRoot.tabManager ? pageRoot.tabManager.workspacePinnedCount(pageRoot.workspaceId) : 0
                            todayCount: pageRoot.tabManager ? pageRoot.tabManager.workspaceTodayCount(pageRoot.workspaceId) : 0
                        }
                    }

                    DelegateChoice {
                        roleValue: "newTab"
                        NewTabRow {
                            objectName: ""
                            required property int index
                            width: pageListView.width
                            enabled: false
                            todayMenuOpen: false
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

                            readonly property bool _pagerIsActiveRow: isActive
                            readonly property real pillX: innerDraft.pillX
                            readonly property real pillWidth: innerDraft.pillWidth

                            width: pageListView.width
                            height: innerDraft.height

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

                    NewTabRow {
                        objectName: ""
                        y: Theme.rowGap
                        width: parent.width
                        enabled: false
                        todayMenuOpen: false
                    }
                }
            }
        }

        // Sticky footer "+ New Tab" row when list overflows (matches SidebarList.qml)
        NewTabRow {
            id: stickyBottomNewTabRow
            objectName: ""
            visible: pageRoot.newTabPosition === "bottom" && pageRoot.listOverflows
            enabled: false
            todayMenuOpen: false
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
        }
    }

    // One-shot GPU snapshot of the page when snapshotMode is active (0 GUI cost during slide).
    ShaderEffectSource {
        id: snapshotSource
        anchors.fill: parent
        sourceItem: pageRoot.useSnapshot ? pageContent : null
        live: false
        hideSource: pageRoot.useSnapshot
        smooth: true
        visible: pageRoot.useSnapshot
    }
}
