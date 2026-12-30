import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Sleek frosted Browsing History popover/drawer triggered by Ctrl+H or the ··· App Menu (RAV-35).
GlassPopup {
    id: historyPopup

    property var tabManager: null
    readonly property bool privateContext: Boolean(tabManager && tabManager.privateContext)
    onPrivateContextChanged: historyPopup.forgetSearch()
    property string query: ""
    property var entries: []
    property int selectedIndex: 0
    property bool confirmClearArmed: false

    signal entryOpened(string url)

    function refreshEntries() {
        var list = tabManager && tabManager.privateContext ? [] : HistoryStore.search(historyPopup.query, 80)
        historyPopup.entries = list || []
        if (historyPopup.entries.length === 0) {
            historyPopup.selectedIndex = -1
        } else if (historyPopup.selectedIndex < 0 || historyPopup.selectedIndex >= historyPopup.entries.length) {
            historyPopup.selectedIndex = 0
        }
    }

    function syncListCurrentIndex() {
        var n = historyPopup.entries ? historyPopup.entries.length : 0
        historyList.currentIndex = (historyPopup.selectedIndex >= 0 && historyPopup.selectedIndex < n)
            ? historyPopup.selectedIndex
            : -1
    }

    onSelectedIndexChanged: syncListCurrentIndex()
    onEntriesChanged: syncListCurrentIndex()

    function openHistory() {
        historyPopup.query = ""
        searchInput.text = ""
        historyPopup.confirmClearArmed = false
        clearConfirmResetTimer.stop()
        historyPopup.selectedIndex = 0
        refreshEntries()
        historyList.positionViewAtBeginning()
        if (historyList.highlightItem && historyList.highlightItem.resetGlide)
            historyList.highlightItem.resetGlide()
        historyPopup.open()
        Qt.callLater(function() {
            if (historyPopup.isOpen) {
                searchInput.forceActiveFocus()
                searchInput.selectAll()
            }
        })
    }

    function closeHistory() {
        historyPopup._openIntent = false
        historyPopup.confirmClearArmed = false
        clearConfirmResetTimer.stop()
        if (historyPopup.visible)
            historyPopup.close()
    }

    function toggleHistory() {
        if (historyPopup.isOpen)
            closeHistory()
        else
            openHistory()
    }

    function setQueryText(text) {
        var next = String(text || "")
        if (searchInput.text !== next)
            searchInput.text = next
        if (historyPopup.query !== next) {
            historyPopup.query = next
            historyPopup.selectedIndex = 0
            refreshEntries()
        }
    }

    function moveSelection(delta) {
        var count = historyPopup.entries ? historyPopup.entries.length : 0
        if (count <= 0)
            return
        var next = historyPopup.selectedIndex + delta
        if (next < 0)
            next = count - 1
        else if (next >= count)
            next = 0
        historyPopup.selectedIndex = next
        historyList.positionViewAtIndex(next, ListView.Contain)
    }

    function openEntryAt(idx) {
        var list = historyPopup.entries || []
        if (idx < 0 || idx >= list.length)
            return false
        var item = list[idx]
        var url = item && item.url ? String(item.url) : ""
        if (url.length === 0)
            return false
        if (historyPopup.tabManager)
            historyPopup.tabManager.createTab(url, true, -1, false, true)
        historyPopup.closeHistory()
        historyPopup.entryOpened(url)
        return true
    }

    function handleClearClicked() {
        if (!historyPopup.entries || historyPopup.entries.length === 0)
            return
        if (!historyPopup.confirmClearArmed) {
            historyPopup.confirmClearArmed = true
            clearConfirmResetTimer.restart()
            return
        }
        clearConfirmResetTimer.stop()
        historyPopup.confirmClearArmed = false
        if (historyPopup.tabManager)
            historyPopup.tabManager.clearBrowsingHistory()
        else
            HistoryStore.clearHistory()
        historyPopup.forgetSearch()
    }

    Timer {
        id: clearConfirmResetTimer
        interval: 4000
        repeat: false
        onTriggered: historyPopup.confirmClearArmed = false
    }

    Connections {
        target: HistoryStore
        function onHistoryChanged() {
            if (historyPopup.isOpen)
                historyPopup.refreshEntries()
        }
    }

    glassSize: "panel"
    wantsFocus: true
    padding: 0
    margins: 0
    z: zPanel - 2
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    width: Math.min(520, Math.max(280, (parent ? parent.width : 600) - 32))
    x: Math.round(((parent ? parent.width : width) - width) / 2)
    y: Math.max(28, Math.round(((parent ? parent.height : 520) - height) * 0.20))
    implicitHeight: contentCol.implicitHeight

    function forgetSearch() {
        query = ""
        searchInput.text = ""
        entries = []
        closeHistory()
    }

    Connections {
        target: historyPopup.tabManager
        function onActiveWorkspaceChanged() { historyPopup.forgetSearch() }
        function onPrivateSessionReset() { historyPopup.forgetSearch() }
        function onBrowsingDataCleared() { historyPopup.forgetSearch() }
    }

    onClosed: {
        query = ""
        searchInput.text = ""
        entries = []
        historyPopup.confirmClearArmed = false
        clearConfirmResetTimer.stop()
    }

    contentItem: Column {
        id: contentCol
        width: historyPopup.width
        spacing: 0

        // Qt's QQuickOverlay shortcut matcher blocks window-level shortcuts outside an open Popup,
        // so mirror Ctrl+H inside HistoryPopover while it is open.
        Shortcut {
            sequence: "Ctrl+H"
            enabled: historyPopup.isOpen
            onActivated: historyPopup.closeHistory()
        }

        // Header bar: title + two-click Clear History + Close button
        Item {
            width: parent.width
            height: 40

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 10
                spacing: 8

                Text {
                    text: qsTr("History")
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                    Layout.fillWidth: true
                }

                Rectangle {
                    id: clearHistoryBtn
                    objectName: "historyClearButton"
                    visible: historyPopup.entries.length > 0
                    Layout.preferredWidth: clearHistText.implicitWidth + 16
                    Layout.preferredHeight: 24
                    radius: Theme.radiusClose + 1
                    color: historyPopup.confirmClearArmed
                        ? Theme.withA(Theme.danger, clearHistMouse.containsMouse ? 0.28 : 0.20)
                        : (clearHistMouse.containsMouse ? Theme.fillButtonHover : Theme.fillMuted)
                    border.width: historyPopup.confirmClearArmed ? 1 : 0
                    border.color: Theme.withA(Theme.danger, 0.55)

                    Text {
                        id: clearHistText
                        anchors.centerIn: parent
                        text: historyPopup.confirmClearArmed ? qsTr("Confirm Clear") : qsTr("Clear History")
                        color: historyPopup.confirmClearArmed ? Theme.danger : Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: historyPopup.confirmClearArmed ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: clearHistMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: historyPopup.handleClearClicked()
                    }
                }

                Rectangle {
                    objectName: "historyCloseButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24
                    radius: Theme.radiusClose + 1
                    color: closeHistMouse.containsMouse ? Theme.fillButtonHover : "transparent"

                    WonderIcon {
                        anchors.centerIn: parent
                        name: "close"
                        opticalSize: 16
                        color: closeHistMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
                    }

                    MouseArea {
                        id: closeHistMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: historyPopup.closeHistory()
                    }
                }
            }
        }

        // Instant Search bar
        Item {
            width: parent.width
            height: 40

            Rectangle {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                anchors.topMargin: 2
                anchors.bottomMargin: 6
                radius: Theme.radiusRow
                color: Theme.fillMuted
                border.width: 1
                border.color: searchInput.activeFocus ? Theme.focusRing : Theme.stroke

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 8

                    WonderIcon {
                        name: IconSet.search
                        opticalSize: 16
                        color: Theme.iconSecondary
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
                            text: qsTr("Search browsing history\u2026")
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

                        TextInput {
                            id: searchInput
                            objectName: "historySearchInput"
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            color: Theme.textPrimary
                            selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                            selectedTextColor: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting
                            clip: true
                            focus: true

                            onTextChanged: {
                                if (historyPopup.query !== text) {
                                    historyPopup.query = text
                                    historyPopup.selectedIndex = 0
                                    historyPopup.refreshEntries()
                                }
                            }

                            Keys.onDownPressed: function(event) {
                                historyPopup.moveSelection(1)
                                event.accepted = true
                            }
                            Keys.onUpPressed: function(event) {
                                historyPopup.moveSelection(-1)
                                event.accepted = true
                            }
                            Keys.onReturnPressed: function(event) {
                                historyPopup.openEntryAt(historyPopup.selectedIndex)
                                event.accepted = true
                            }
                            Keys.onEnterPressed: function(event) {
                                historyPopup.openEntryAt(historyPopup.selectedIndex)
                                event.accepted = true
                            }
                            Keys.onEscapePressed: function(event) {
                                historyPopup.closeHistory()
                                event.accepted = true
                            }
                        }
                    }
                }
            }
        }

        // Hairline divider
        Rectangle {
            width: parent.width
            height: 1
            color: Theme.stroke
        }

        // Results list
        Item {
            width: parent.width
            height: historyPopup.entries.length > 0
                ? (Math.min(historyPopup.entries.length, 8) * Theme.glassRowHTwoLine + 2 * Theme.glassPadPanel)
                : 72

            Text {
                objectName: "historyEmptyText"
                visible: historyPopup.entries.length === 0
                anchors.centerIn: parent
                text: historyPopup.query.length > 0
                    ? qsTr("No matching history entries.")
                    : qsTr("No browsing history yet.")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody - 1
                font.hintingPreference: Font.PreferNoHinting
            }

            ListView {
                id: historyList
                objectName: "historyListView"
                visible: historyPopup.entries.length > 0
                anchors.fill: parent
                anchors.margins: Theme.glassPadPanel
                clip: true
                spacing: 0
                boundsBehavior: Flickable.StopAtBounds
                model: historyPopup.entries
                highlightFollowsCurrentItem: false
                onCountChanged: historyPopup.syncListCurrentIndex()
                highlight: GlassHighlight {
                    objectName: "historyPopoverHighlight"
                    size: "panel"
                    highlighted: historyPopup.selectedIndex >= 0 && historyPopup.selectedIndex < historyPopup.entries.length
                    current: false
                }

                delegate: Item {
                    id: rowItem
                    required property int index
                    required property var modelData
                    objectName: "historyRow_" + index

                    readonly property bool isSelected: index === historyPopup.selectedIndex
                    readonly property string entryUrl: String(modelData.url || "")
                    readonly property string entryTitle: String(modelData.title || entryUrl)
                    readonly property string entryHost: String(modelData.host || "")
                    readonly property string entryTime: String(modelData.relativeTime || "")
                    readonly property string entryFavicon: String(modelData.faviconSource || "")

                    width: historyList.width
                    height: Theme.glassRowHTwoLine

                    Rectangle {
                        anchors.fill: parent
                        anchors.topMargin: 1
                        anchors.bottomMargin: 1
                        radius: Theme.glassRowRadiusPanel
                        color: "transparent"

                        MouseArea {
                            id: rowMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onEntered: historyPopup.selectedIndex = rowItem.index
                            onClicked: historyPopup.openEntryAt(rowItem.index)
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 8
                            spacing: 10

                            // Favicon / fallback icon
                            Rectangle {
                                Layout.preferredWidth: 24
                                Layout.preferredHeight: 24
                                Layout.alignment: Qt.AlignVCenter
                                radius: 6
                                color: Theme.fillMuted
                                border.width: 1
                                border.color: Theme.stroke

                                Image {
                                    cache: false
                                    id: histFav
                                    anchors.centerIn: parent
                                    width: 15
                                    height: 15
                                    visible: rowItem.entryFavicon.length > 0 && status === Image.Ready
                                    source: rowItem.entryFavicon
                                    smooth: true
                                    mipmap: true
                                    sourceSize: Qt.size(32, 32)
                                    fillMode: Image.PreserveAspectFit
                                }

                                WonderIcon {
                                    visible: !histFav.visible
                                    anchors.centerIn: parent
                                    name: IconSet.webPage
                                    opticalSize: 16
                                    color: Theme.textSecondary
                                }
                            }

                            Column {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignVCenter
                                spacing: 1

                                Text {
                                    width: parent.width
                                    text: rowItem.entryTitle
                                    color: rowItem.isSelected ? Theme.textActive : Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody - 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }

                                Text {
                                    width: parent.width
                                    text: rowItem.entryHost.length > 0
                                        ? (rowItem.entryHost + (rowItem.entryTime.length > 0 ? (" \u00B7 " + rowItem.entryTime) : ""))
                                        : rowItem.entryTime
                                    color: Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }
                            }

                            // Per-row delete button
                            Rectangle {
                                objectName: "historyRowDelete_" + rowItem.index
                                Layout.preferredWidth: 22
                                Layout.preferredHeight: 22
                                Layout.alignment: Qt.AlignVCenter
                                radius: Theme.radiusClose
                                opacity: (rowMouse.containsMouse || delMouse.containsMouse || rowItem.isSelected) ? 1.0 : 0.0
                                color: delMouse.containsMouse ? Theme.fillButtonHover : "transparent"

                                WonderIcon {
                                    anchors.centerIn: parent
                                    name: "close"
                                    opticalSize: 16
                                    color: delMouse.containsMouse ? Theme.danger : Theme.iconSecondary
                                }

                                MouseArea {
                                    id: delMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        HistoryStore.removeEntry(rowItem.entryUrl)
                                        historyPopup.refreshEntries()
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
