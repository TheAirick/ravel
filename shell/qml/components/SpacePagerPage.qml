import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// RAV-76 / RAV-53 item 4: Lightweight read-only page view of a non-active Space during a Space
// pager transition (leaving page, intermediate page on a jump, or live neighbour during a swipe).
// In snapshotMode (pick/jump), captures once into a ShaderEffectSource { live: false } so the
// 277 ms slide costs 0 GUI-thread work per frame; released when the transition ends.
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
    property bool _capturedVisible: false

    function captureNow() {
        pageListView.forceLayout()
        if (initialContentY > 0 && pageListView.contentHeight > pageListView.height) {
            var maxY = Math.max(0, pageListView.contentHeight - pageListView.height)
            pageListView.contentY = Math.min(maxY, initialContentY)
            pageListView.forceLayout()
        }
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
        Qt.callLater(captureNow)
    }
    onWidthChanged: if (useSnapshot) Qt.callLater(captureNow)
    onHeightChanged: if (useSnapshot) Qt.callLater(captureNow)
    Component.onCompleted: captureNow()

    SidebarListModel {
        id: pageModel
        tabManager: pageRoot.tabManager
        config: RavelConfig
        workspaceId: pageRoot.workspaceId
    }

    Item {
        id: pageContent
        anchors.fill: parent

        ListView {
            id: pageListView
            anchors.fill: parent
            model: pageModel
            spacing: Theme.rowGap
            clip: true
            interactive: false
            boundsBehavior: Flickable.StopAtBounds
            cacheBuffer: 0
            currentIndex: -1
            keyNavigationEnabled: false

            delegate: Item {
                id: rowHost
                required property int index
                required property string kind
                required property int tabId
                required property string title
                required property string faviconSource
                required property int depth
                required property bool isActive
                required property bool isLoaded
                required property bool isExpanded
                required property color groupColor
                required property bool isStack
                required property int stackCount
                required property var splitPanes
                required property string viewMode
                required property int tileCount
                required property string lifecycleState

                readonly property bool isGroup: kind === "group"
                readonly property bool isDivider: kind === "divider"
                readonly property bool isNewTab: kind === "newtab"
                readonly property bool isSplit: kind === "split"
                readonly property bool isTileGrid: kind === "tileGrid"
                readonly property bool isTab: kind === "tab"
                readonly property bool rowActive: isTab && (isActive || (pageRoot.activeTabId >= 0 && tabId === pageRoot.activeTabId))
                readonly property bool rowSleeping: lifecycleState === "frozen" || lifecycleState === "discarded" || !isLoaded
                readonly property real indentPx: depth > 0 ? (depth * Theme.indentStep) : 0

                width: pageListView.width
                height: {
                    if (isDivider)
                        return Theme.dividerBlockH
                    if (isTileGrid) {
                        var cols = Math.max(2, Math.min(3, Math.floor((width - indentPx) / Math.max(1, Theme.folderTileMinW))))
                        var lines = Math.max(1, Math.ceil(Math.max(1, tileCount) / cols))
                        return lines * Theme.folderTileH + Math.max(0, lines - 1) * Theme.tileGap + 2 * Theme.folderGridPadY
                    }
                    return Theme.rowH
                }

                // Active tab pill matching ActiveRowPill.qml
                Rectangle {
                    visible: rowHost.rowActive
                    x: rowHost.indentPx
                    width: Math.max(0, parent.width - x)
                    height: parent.height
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

                // Section divider
                Rectangle {
                    visible: rowHost.isDivider
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 4
                    anchors.rightMargin: 4
                    height: 1
                    color: Theme.inkA(0.10)
                }

                // Folder header
                RowLayout {
                    visible: rowHost.isGroup
                    anchors.fill: parent
                    anchors.leftMargin: Theme.rowPadL + rowHost.indentPx
                    anchors.rightMargin: Theme.rowPadL
                    spacing: Theme.iconTextGap

                    WonderIcon {
                        name: rowHost.isExpanded ? "folder-open" : "folder"
                        opticalSize: 16
                        color: (rowHost.groupColor && rowHost.groupColor.a > 0.01) ? rowHost.groupColor : Theme.iconSecondary
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        text: rowHost.title
                        textFormat: Text.PlainText
                        color: Theme.textRow
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    WonderIcon {
                        name: "chevron-right"
                        opticalSize: 12
                        rotation: rowHost.isExpanded ? 90 : 0
                        color: Theme.iconMuted
                        Layout.alignment: Qt.AlignVCenter
                    }
                }

                // Standard tab row
                RowLayout {
                    visible: rowHost.isTab
                    anchors.fill: parent
                    anchors.leftMargin: Theme.rowPadL + rowHost.indentPx
                    anchors.rightMargin: Theme.rowPadL
                    spacing: Theme.iconTextGap

                    Item {
                        Layout.preferredWidth: Theme.favicon
                        Layout.preferredHeight: Theme.favicon
                        Layout.alignment: Qt.AlignVCenter
                        opacity: rowHost.rowSleeping ? 0.45 : 1.0

                        Image {
                            id: tabFav
                            anchors.fill: parent
                            visible: rowHost.faviconSource.length > 0 && status === Image.Ready
                            source: rowHost.faviconSource
                            smooth: true
                            mipmap: true
                        }

                        WonderIcon {
                            visible: !tabFav.visible
                            anchors.centerIn: parent
                            name: "globe"
                            opticalSize: 14
                            color: rowHost.rowActive ? Theme.iconPrimary : Theme.iconSecondary
                        }
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        text: rowHost.title.length > 0 ? rowHost.title : qsTr("New Tab")
                        textFormat: Text.PlainText
                        color: rowHost.rowActive ? Theme.textActive : (rowHost.rowSleeping ? Theme.textSecondary : Theme.textRow)
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.weight: rowHost.rowActive ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }
                }

                // Split row summary capsule
                Row {
                    visible: rowHost.isSplit
                    anchors.fill: parent
                    anchors.leftMargin: rowHost.indentPx
                    spacing: 3

                    Repeater {
                        model: rowHost.isSplit && rowHost.splitPanes ? rowHost.splitPanes : []
                        delegate: Rectangle {
                            required property var modelData
                            readonly property int paneCount: Math.max(1, rowHost.splitPanes ? rowHost.splitPanes.length : 1)
                            width: Math.max(20, Math.floor((rowHost.width - rowHost.indentPx - (paneCount - 1) * 3) / paneCount))
                            height: rowHost.height
                            radius: Theme.radiusRow
                            color: (modelData && modelData.isActive) ? Theme.splitActivePaneFill : Theme.splitActiveCapsuleFill
                            border.width: (modelData && modelData.isActive) ? 1 : 0
                            border.color: Theme.tabActiveBorder

                            Text {
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                anchors.rightMargin: 8
                                verticalAlignment: Text.AlignVCenter
                                text: modelData && modelData.title ? String(modelData.title) : ""
                                textFormat: Text.PlainText
                                color: Theme.textRow
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody - 1
                                font.hintingPreference: Font.PreferNoHinting
                                elide: Text.ElideRight
                            }
                        }
                    }
                }

                // Tile grid folder summary
                Flow {
                    visible: rowHost.isTileGrid
                    anchors.fill: parent
                    anchors.leftMargin: rowHost.indentPx
                    anchors.topMargin: Theme.folderGridPadY
                    spacing: Theme.tileGap

                    Repeater {
                        model: rowHost.isTileGrid ? Math.min(rowHost.tileCount, 9) : 0
                        delegate: Rectangle {
                            readonly property int cols: Math.max(2, Math.min(3, Math.floor((rowHost.width - rowHost.indentPx) / Math.max(1, Theme.folderTileMinW))))
                            width: Math.max(24, Math.floor((rowHost.width - rowHost.indentPx - (cols - 1) * Theme.tileGap) / cols))
                            height: Theme.folderTileH
                            radius: Theme.folderTileRadius
                            color: Theme.fillMuted
                        }
                    }
                }

                // New Tab row
                RowLayout {
                    visible: rowHost.isNewTab
                    anchors.fill: parent
                    anchors.leftMargin: Theme.rowPadL
                    anchors.rightMargin: Theme.rowPadL
                    spacing: Theme.iconTextGap

                    WonderIcon {
                        name: "plus"
                        opticalSize: 14
                        color: Theme.iconMuted
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        text: qsTr("New Tab")
                        textFormat: Text.PlainText
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }
            }
        }
    }

    ShaderEffectSource {
        id: snapshotSource
        objectName: "spacePageSnapshot_" + pageRoot.pageIndex
        anchors.fill: parent
        visible: pageRoot.useSnapshot
        sourceItem: pageRoot.useSnapshot ? pageContent : null
        live: false
        hideSource: pageRoot.useSnapshot
        smooth: false
        mipmap: false
    }
}
