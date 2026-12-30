import QtQuick
import Ravel.Shell

// Dark-glass Archived Tabs recovery drawer sliding up from the bottom strip over the list region (§4.4).
// Features a 28px live search input, day headers (Today / Yesterday / date), archive times,
// Enter/click restore, Delete forget, and Esc close.
Item {
    id: drawer

    property var tabManager: null
    readonly property bool privateContext: Boolean(tabManager && tabManager.privateContext)
    onPrivateContextChanged: drawer.open = false
    property Item backdropSourceItem: null
    property bool open: false
    property string searchQuery: ""
    property var displayRows: []
    property int highlightedRowIndex: -1

    readonly property alias glassBackground: archiveGlassBg
    readonly property int _shadowPad: 40
    property real _slideY: drawer.open ? 0 : drawer.height

    Behavior on _slideY {
        NumberAnimation {
            id: drawerYAnim
            duration: drawer.open ? Motion.base : Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: drawer.open ? Motion.easeOutCurve : Motion.easeInCurve
        }
    }

    signal closeRequested()
    signal tabRestored(int tabId)

    visible: open || drawerYAnim.running
    // Never clip the drawer root so the card shadow doesn't pop in/out when sliding; clip content only.
    clip: false
    z: 60

    function syncListCurrentIndex() {
        var n = displayRows ? displayRows.length : 0
        archiveListView.currentIndex = (highlightedRowIndex >= 0 && highlightedRowIndex < n) ? highlightedRowIndex : -1
    }

    onHighlightedRowIndexChanged: syncListCurrentIndex()
    onDisplayRowsChanged: syncListCurrentIndex()

    function openDrawer() {
        searchQuery = ""
        searchInput.text = ""
        refreshRows()
        if (archiveListView.highlightItem && archiveListView.highlightItem.resetGlide)
            archiveListView.highlightItem.resetGlide()
        open = true
        searchInput.forceActiveFocus()
    }

    onOpenChanged: {
        if (!open) {
            searchInput.text = ""
            searchQuery = ""
            displayRows = []
        }
    }

    function closeDrawer() {
        open = false
        closeRequested()
    }

    function refreshRows() {
        if (!tabManager) {
            displayRows = []
            highlightedRowIndex = -1
            return
        }
        var items = tabManager.archivedTabs(searchQuery)
        var flat = []
        var lastDay = ""
        var firstTabIdx = -1
        for (var i = 0; i < items.length; ++i) {
            var entry = items[i]
            var day = String(entry.dayGroup || "")
            if (day !== lastDay) {
                flat.push({ isHeader: true, label: day })
                lastDay = day
            }
            if (firstTabIdx < 0)
                firstTabIdx = flat.length
            flat.push({
                isHeader: false,
                archiveId: String(entry.archiveId),
                title: String(entry.title || qsTr("Archived Tab")),
                url: String(entry.url || ""),
                faviconSource: String(entry.faviconSource || ""),
                timeLabel: String(entry.timeLabel || "")
            })
        }
        displayRows = flat
        highlightedRowIndex = firstTabIdx
    }

    function stepHighlight(delta) {
        if (!displayRows || displayRows.length === 0)
            return
        var n = displayRows.length
        var start = highlightedRowIndex < 0 ? 0 : highlightedRowIndex
        for (var step = 1; step <= n; ++step) {
            var idx = (start + delta * step + n * 4) % n
            if (!displayRows[idx].isHeader) {
                highlightedRowIndex = idx
                archiveListView.positionViewAtIndex(idx, ListView.Contain)
                return
            }
        }
    }

    function restoreHighlighted() {
        if (!tabManager || highlightedRowIndex < 0 || highlightedRowIndex >= displayRows.length)
            return
        var row = displayRows[highlightedRowIndex]
        if (row.isHeader)
            return
        var tid = tabManager.restoreArchivedTab(row.archiveId)
        if (tid >= 0) {
            closeDrawer()
            tabRestored(tid)
        }
    }

    function forgetHighlighted() {
        if (!tabManager || highlightedRowIndex < 0 || highlightedRowIndex >= displayRows.length)
            return
        var row = displayRows[highlightedRowIndex]
        if (row.isHeader)
            return
        tabManager.forgetArchivedTab(row.archiveId)
        refreshRows()
    }

    Connections {
        target: drawer.tabManager
        function onActiveWorkspaceChanged() { drawer.open = false }
        function onPrivateSessionReset() { drawer.open = false }
        function onBrowsingDataCleared() { drawer.open = false }
        function onArchiveChanged() {
            if (drawer.open)
                drawer.refreshRows()
        }
    }

    // Clip below the bottom strip seam while giving top/left/right room for the card shadow,
    // so cardContainer stays fixed-size during slide and GPU blur textures never resize.
    Item {
        id: slideClip
        x: -drawer._shadowPad
        y: -drawer._shadowPad
        width: drawer.width + 2 * drawer._shadowPad
        height: drawer.height + drawer._shadowPad
        clip: true

        Item {
            id: cardContainer
            x: drawer._shadowPad
            y: drawer._shadowPad + drawer._slideY
            width: drawer.width
            height: drawer.height
            opacity: drawer.open ? 1.0 : 0.0

            Behavior on opacity {
                enabled: Motion.fadesAllowed
                OpacityAnimator {
                    duration: drawer.open
                        ? (Motion.reducedMotion ? Motion.fade(Motion.reducedFade) : Motion.quick)
                        : (Motion.reducedMotion ? Motion.fade(90) : Motion.fast)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: drawer.open ? Motion.easeOutCurve : Motion.easeInCurve
                }
            }

            // Frosted dark glass surface matching sidebar & popovers (§2.11 & §4.4)
            GlassBackground {
                id: archiveGlassBg
                objectName: "archiveDrawerGlassBackground"
                anchors.fill: parent
                size: "card"
                autoBackdropSource: false
                sourceItem: drawer.backdropSourceItem
                active: drawer.visible && cardContainer.opacity > 0.01 && drawer.height > 1
                shadowOpacity: Math.min(1.0, Math.max(0.0, drawer.height - drawer._slideY) / 40.0)
                sourceOffsetX: 0
                sourceOffsetY: drawer._slideY
            }

            FocusScope {
                x: 8
                y: 8
                width: Math.max(0, parent.width - 16)
                height: Math.max(0, parent.height - 16)
                focus: drawer.open

                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Escape) {
                        drawer.closeDrawer()
                        event.accepted = true
                    } else if (event.key === Qt.Key_Down) {
                        drawer.stepHighlight(1)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Up) {
                        drawer.stepHighlight(-1)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        drawer.restoreHighlighted()
                        event.accepted = true
                    } else if (event.key === Qt.Key_Delete) {
                        drawer.forgetHighlighted()
                        event.accepted = true
                    }
                }

                // Header bar: "Archived Tabs" + close "×"
                Item {
                    id: drawerHeader
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.right: parent.right
                    height: 24

                    Text {
                        anchors.left: parent.left
                        anchors.leftMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Archived Tabs")
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    Rectangle {
                        width: 20
                        height: 20
                        radius: Theme.radiusClose
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        color: closeDrawerMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

                        WonderIcon {
                            anchors.centerIn: parent
                            name: "close"
                            opticalSize: 16
                            color: closeDrawerMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                        }

                        MouseArea {
                            id: closeDrawerMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: drawer.closeDrawer()
                        }
                    }
                }

                // 28px live search pill (§4.4)
                Rectangle {
                    id: searchPill
                    anchors.top: drawerHeader.bottom
                    anchors.topMargin: 6
                    anchors.left: parent.left
                    anchors.right: parent.right
                    height: 28
                    radius: Theme.radiusRow
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: searchInput.activeFocus ? Theme.focusRing : Theme.stroke

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: 9
                        text: qsTr("Search archived tabs…")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                        visible: searchInput.text.length === 0
                    }

                    TextInput {
                        id: searchInput
                        objectName: "archiveSearchInput"
                        anchors.fill: parent
                        anchors.leftMargin: 9
                        anchors.rightMargin: 9
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.textPrimary
                        selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                        selectedTextColor: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                        clip: true

                        onTextChanged: {
                            drawer.searchQuery = text
                            drawer.refreshRows()
                        }

                        Keys.onEscapePressed: drawer.closeDrawer()
                        Keys.onPressed: function(event) {
                            if (event.key === Qt.Key_Down) {
                                drawer.stepHighlight(1)
                                event.accepted = true
                            } else if (event.key === Qt.Key_Up) {
                                drawer.stepHighlight(-1)
                                event.accepted = true
                            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                drawer.restoreHighlighted()
                                event.accepted = true
                            } else if (event.key === Qt.Key_Delete && searchInput.text.length === 0) {
                                drawer.forgetHighlighted()
                                event.accepted = true
                            }
                        }
                    }
                }

                // Empty state
                Text {
                    anchors.centerIn: archiveListView
                    visible: drawer.displayRows.length === 0
                    text: drawer.searchQuery.length > 0
                        ? qsTr("No matching archived tabs")
                        : qsTr("No archived tabs yet")
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody - 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                // Day-grouped archived rows
                ListView {
                    id: archiveListView
                    objectName: "archiveListView"
                    anchors.top: searchPill.bottom
                    anchors.topMargin: 6
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    clip: true
                    spacing: 2
                    boundsBehavior: Flickable.StopAtBounds
                    model: drawer.displayRows
                    highlightFollowsCurrentItem: false
                    onCountChanged: drawer.syncListCurrentIndex()
                    highlight: GlassHighlight {
                        objectName: "archiveDrawerHighlight"
                        size: "card"
                        highlighted: drawer.highlightedRowIndex >= 0
                            && drawer.highlightedRowIndex < drawer.displayRows.length
                            && !Boolean(drawer.displayRows[drawer.highlightedRowIndex].isHeader)
                        current: false
                    }

                    delegate: Item {
                        id: rowItem
                        required property int index
                        required property var modelData
                        readonly property bool isHeader: Boolean(modelData.isHeader)
                        readonly property bool isHighlighted: !isHeader && drawer.highlightedRowIndex === index

                        width: archiveListView.width
                        height: isHeader ? 22 : Theme.rowH

                        // Day header ("Today", "Yesterday", "Mon Dec 8")
                        Text {
                            visible: rowItem.isHeader
                            x: 6
                            anchors.verticalCenter: parent.verticalCenter
                            text: rowItem.isHeader ? String(rowItem.modelData.label) : ""
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        // Archived tab row
                        Rectangle {
                            visible: !rowItem.isHeader
                            anchors.fill: parent
                            radius: Theme.glassRowRadius
                            color: "transparent"

                            MouseArea {
                                id: archRowMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onEntered: drawer.highlightedRowIndex = rowItem.index
                                onClicked: {
                                    if (!drawer.tabManager)
                                        return
                                    var tid = drawer.tabManager.restoreArchivedTab(String(rowItem.modelData.archiveId))
                                    if (tid >= 0) {
                                        drawer.closeDrawer()
                                        drawer.tabRestored(tid)
                                    }
                                }
                            }

                            // Favicon
                            Item {
                                x: Theme.rowPadL
                                width: Theme.favicon
                                height: Theme.favicon
                                anchors.verticalCenter: parent.verticalCenter

                                Image {
                                    id: archFav
                                    anchors.fill: parent
                                    source: rowItem.isHeader ? "" : String(rowItem.modelData.faviconSource || "")
                                    asynchronous: true
                                    cache: false
                                    smooth: true
                                    sourceSize: Qt.size(32, 32)
                                    fillMode: Image.PreserveAspectFit
                                    visible: status === Image.Ready
                                }

                                Rectangle {
                                    anchors.fill: parent
                                    radius: 4
                                    color: Theme.fillMuted
                                    visible: archFav.status !== Image.Ready

                                    Text {
                                        anchors.centerIn: parent
                                        text: (!rowItem.isHeader && rowItem.modelData.title && String(rowItem.modelData.title).length > 0)
                                            ? String(rowItem.modelData.title).charAt(0).toUpperCase()
                                            : "R"
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall - 1
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                }
                            }

                            FadeText {
                                x: Theme.rowPadL + Theme.favicon + Theme.iconTextGap
                                width: Math.max(0, parent.width - x - 44)
                                height: parent.height
                                text: rowItem.isHeader ? "" : String(rowItem.modelData.title || "")
                                color: Theme.textRow
                                fontPixelSize: Theme.fontBody
                                fontWeight: Theme.fontWeightMedium
                            }

                            // Archive time label (swaps to forget "×" on hover)
                            Text {
                                visible: !archRowMouse.containsMouse && !forgetMouse.containsMouse
                                anchors.right: parent.right
                                anchors.rightMargin: 8
                                anchors.verticalCenter: parent.verticalCenter
                                text: rowItem.isHeader ? "" : String(rowItem.modelData.timeLabel || "")
                                color: Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.weight: Theme.fontWeightRegular
                                font.hintingPreference: Font.PreferNoHinting
                            }

                            Rectangle {
                                visible: archRowMouse.containsMouse || forgetMouse.containsMouse
                                width: 20
                                height: 20
                                radius: Theme.radiusClose
                                anchors.right: parent.right
                                anchors.rightMargin: 6
                                anchors.verticalCenter: parent.verticalCenter
                                color: forgetMouse.containsMouse ? Theme.inkA(0.12) : "transparent"

                                WonderIcon {
                                    anchors.centerIn: parent
                                    name: "close"
                                    opticalSize: 16
                                    color: forgetMouse.containsMouse ? Theme.danger : Theme.iconSecondary
                                }

                                MouseArea {
                                    id: forgetMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (drawer.tabManager && !rowItem.isHeader) {
                                            drawer.tabManager.forgetArchivedTab(String(rowItem.modelData.archiveId))
                                            drawer.refreshRows()
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
