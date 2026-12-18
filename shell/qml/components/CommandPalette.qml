import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell
import "StartSuggestions.js" as StartSuggestions

// Built-in Arc-style frosted Command Palette (Ctrl+K, RAV-8) and Address search box (RAV-67).
// Backed by PaletteProvider's live sub-ms fuzzy search (and HistoryStore in address mode).
// Automatically disables itself in command mode when an external OS launcher is active
// and `palette.disable_builtin_when_external = true`.
Popup {
    id: palettePopup

    property Item backdropSourceItem: null
    property var provider: PaletteProvider
    property var tabManager: null
    property var historyStore: HistoryStore
    property var config: RavelConfig
    property string mode: "command" // "command" | "address"
    property bool cancelDraftOnClose: false
    property string query: ""
    property int selectedIndex: 0
    property var results: []
    property bool activeOpen: false

    readonly property bool isOpen: activeOpen

    signal executed(string itemId, var result)
    signal addressCommitted(string rawUrl)

    function refreshResults() {
        if (palettePopup.mode === "address") {
            palettePopup.results = StartSuggestions.buildSuggestions(
                palettePopup.query,
                palettePopup.tabManager,
                palettePopup.provider,
                palettePopup.historyStore,
                palettePopup.config,
                { includeDirect: true, includeActions: false, maxItems: 7 }
            )
        } else {
            var p = palettePopup.provider
            var list = (p && p.search) ? p.search(palettePopup.query, "all", 40) : []
            palettePopup.results = list || []
        }
        if (palettePopup.results.length === 0) {
            palettePopup.selectedIndex = -1
        } else if (palettePopup.selectedIndex < 0 || palettePopup.selectedIndex >= palettePopup.results.length) {
            palettePopup.selectedIndex = 0
        }
    }

    function openPalette() {
        var p = palettePopup.provider
        if (p && p.builtinPaletteActive === false)
            return
        palettePopup.mode = "command"
        palettePopup.cancelDraftOnClose = false
        palettePopup.query = ""
        searchInput.text = ""
        palettePopup.selectedIndex = 0
        refreshResults()
        palettePopup.activeOpen = true
        palettePopup.open()
        Qt.callLater(function() {
            if (palettePopup.activeOpen) {
                searchInput.forceActiveFocus()
                searchInput.selectAll()
            }
        })
    }

    function openForAddress(tabMgr) {
        if (tabMgr !== undefined)
            palettePopup.tabManager = tabMgr
        palettePopup.mode = "address"
        palettePopup.cancelDraftOnClose = true
        palettePopup.query = ""
        searchInput.text = ""
        palettePopup.selectedIndex = 0
        refreshResults()
        palettePopup.activeOpen = true
        palettePopup.open()
        Qt.callLater(function() {
            if (palettePopup.activeOpen) {
                searchInput.forceActiveFocus()
                searchInput.selectAll()
            }
        })
    }

    function closePalette() {
        var shouldCancelDraft = palettePopup.cancelDraftOnClose
        palettePopup.cancelDraftOnClose = false
        palettePopup.activeOpen = false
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
        if (searchInput.text !== next)
            searchInput.text = next
        if (palettePopup.query !== next) {
            palettePopup.query = next
            palettePopup.selectedIndex = 0
            refreshResults()
        }
    }

    function moveSelection(delta) {
        var count = palettePopup.results ? palettePopup.results.length : 0
        if (count <= 0)
            return
        var next = palettePopup.selectedIndex + delta
        if (next < 0)
            next = count - 1
        else if (next >= count)
            next = 0
        palettePopup.selectedIndex = next
        resultsList.positionViewAtIndex(next, ListView.Contain)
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

    function executeIndex(idx) {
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
            if ((kind === "tab" || kind === "space") && palettePopup.provider && palettePopup.provider.execute) {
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

    function executeSelected() {
        return executeIndex(palettePopup.selectedIndex)
    }

    popupType: Popup.Item
    modal: false
    focus: true
    padding: 0
    margins: 0
    z: 220
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    width: Math.min(580, Math.max(280, (parent ? parent.width : 640) - 32))
    x: Math.round(((parent ? parent.width : width) - width) / 2)
    y: Math.max(28, Math.round(((parent ? parent.height : 480) - height) * 0.22))
    implicitHeight: contentCol.implicitHeight

    onClosed: {
        var shouldCancel = palettePopup.cancelDraftOnClose
        palettePopup.cancelDraftOnClose = false
        palettePopup.activeOpen = false
        if (shouldCancel && palettePopup.tabManager && palettePopup.tabManager.startPageState === "draft")
            palettePopup.tabManager.cancelDraft()
    }

    Connections {
        target: palettePopup.provider
        function onStateChanged() {
            if (palettePopup.mode === "command"
                && palettePopup.activeOpen
                && palettePopup.provider
                && palettePopup.provider.builtinPaletteActive === false) {
                palettePopup.closePalette()
            }
        }
    }

    enter: Transition {
        NumberAnimation {
            property: "opacity"
            from: 0.0
            to: 1.0
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    exit: Transition {
        NumberAnimation {
            property: "opacity"
            from: 1.0
            to: 0.0
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
    }

    background: Item {
        id: bgRoot

        SoftShadow {
            objectName: "commandPaletteSoftShadow"
            anchors.fill: parent
            radius: Theme.radiusControl + 2
            blurSigma: 18.0
            spread: 40.0
            offsetY: 12.0
            active: palettePopup.visible && palettePopup.opacity > 0.01
        }

        FrostedBackdrop {
            objectName: "commandPaletteFrostedBackdrop"
            anchors.fill: parent
            sourceItem: palettePopup.backdropSourceItem
                ? palettePopup.backdropSourceItem
                : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null)
            active: palettePopup.visible && palettePopup.opacity > 0.01
            sourceOffsetX: palettePopup.x
            sourceOffsetY: palettePopup.y
            radius: Theme.radiusControl + 2
            borderWidth: Theme.borderWidth
        }

        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusControl + 2
            color: Qt.rgba(Theme.popover.r, Theme.popover.g, Theme.popover.b, Theme.dark ? 0.84 : 0.90)
            border.width: Theme.borderWidth
            border.color: Theme.popoverStroke
        }
    }

    contentItem: Column {
        id: contentCol
        width: palettePopup.width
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
                    name: "search"
                    opticalSize: 20
                    color: Theme.textSecondary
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
                        text: palettePopup.mode === "address"
                            ? qsTr("Type a URL or search\u2026")
                            : qsTr("Search tabs, Spaces, or actions\u2026")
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

                        onTextChanged: {
                            if (palettePopup.query !== text) {
                                palettePopup.query = text
                                palettePopup.selectedIndex = 0
                                palettePopup.refreshResults()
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
                            palettePopup.executeSelected()
                            event.accepted = true
                        }
                        Keys.onEnterPressed: function(event) {
                            palettePopup.executeSelected()
                            event.accepted = true
                        }
                        Keys.onEscapePressed: function(event) {
                            palettePopup.closePalette()
                            event.accepted = true
                        }
                        Keys.onPressed: function(event) {
                            if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_N) {
                                palettePopup.moveSelection(1)
                                event.accepted = true
                            } else if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_P) {
                                palettePopup.moveSelection(-1)
                                event.accepted = true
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
            color: Theme.stroke
        }

        // ---- Results List (max 8 visible rows) ----
        Item {
            width: parent.width
            height: palettePopup.results.length > 0
                ? (Math.min(palettePopup.results.length, 8) * 44 + 12)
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
                anchors.margins: 6
                clip: true
                spacing: 0
                boundsBehavior: Flickable.StopAtBounds
                model: palettePopup.results

                delegate: PaletteResultRow {
                    width: resultsList.width
                    isSelected: index === palettePopup.selectedIndex
                    onHovered: function(rowIdx) { palettePopup.selectedIndex = rowIdx }
                    onTriggered: function(rowIdx) { palettePopup.executeIndex(rowIdx) }
                }
            }
        }
    }
}
