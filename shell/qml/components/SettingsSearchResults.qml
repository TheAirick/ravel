import QtQuick
import Ravel.Shell
import "SettingsIndex.js" as SettingsIndex

// Each group owns its section's row definitions. Only matches instantiate controls.
Column {
    id: resultsRoot

    required property Item pageHost
    readonly property var definitions: ({
        general: generalRows,
        appearance: appearanceRows,
        tabs: tabsRows,
        performance: performanceRows,
        passwords: passwordsRows,
        privacy: privacyRows,
        boosts: boostsRows,
        media: mediaRows,
        fallback: fallbackRows,
        shortcuts: shortcutsRows,
        automation: automationRows
    })
    Component { id: generalRows; SettingsGeneralRows { inSearch: true } }
    Component { id: appearanceRows; SettingsAppearanceRows { inSearch: true } }
    Component { id: tabsRows; SettingsTabsRows { inSearch: true } }
    Component { id: performanceRows; SettingsPerformanceRows { inSearch: true } }
    Component { id: passwordsRows; SettingsPasswordsRows { inSearch: true } }
    Component { id: privacyRows; SettingsPrivacyRows { inSearch: true } }
    Component { id: boostsRows; SettingsBoostsRows { inSearch: true } }
    Component { id: mediaRows; SettingsMediaRows { inSearch: true } }
    Component { id: fallbackRows; SettingsFallbackRows { inSearch: true } }
    Component { id: shortcutsRows; SettingsShortcutsRows { inSearch: true } }
    Component { id: automationRows; SettingsAutomationRows { inSearch: true } }

    property var result: ({ total: 0, groups: [], counts: {}, flat: [] })
    property string query: ""
    property int highlightIndex: 0
    property var tabManager: null
    property int sourceTabId: -1
    property real _lastSceneHoverX: -1
    property real _lastSceneHoverY: -1

    signal hovered(int flatIndex)
    signal focused(int flatIndex)
    signal activated(int flatIndex)
    // A result got taller or shorter; the ones below it have not moved yet.
    signal rowHeightChanged()

    Connections {
        target: resultsRoot.Window.window
        enabled: resultsRoot.visible
        function onActiveFocusItemChanged() {
            var row = resultsRoot.focusedRow()
            if (row && !resultsRoot._restoringFocus)
                resultsRoot.focused(row.flatIndex)
            // A setting can disable another one that has the keyboard.
            if (!row && resultsRoot._lastFocus && !resultsRoot._lastFocus.enabled)
                Qt.callLater(resultsRoot.focusPage)
            resultsRoot._lastFocus = row ? resultsRoot.Window.window.activeFocusItem : null
        }
    }

    // ---- Rows stay while the same search is showing ----
    // A setting can add or remove results, such as the ones for each Space. Rows are kept by id,
    // so the control in use, its keyboard focus and any open menu stay. A new search starts over.
    ListModel { id: groupModel }
    onResultChanged: resultsRoot.syncRows(groupModel, (result.groups || []).map(function(group) {
        return {
            key: group.page,
            title: group.title,
            glyph: group.glyph,
            items: JSON.stringify(group.items.map(function(entry) {
                return {
                    key: entry.id,
                    flatIndex: entry.flatIndex,
                    entry: JSON.stringify(Object.assign({}, entry, { flatIndex: undefined }))
                }
            }))
        }
    }))

    function syncRows(model, rows) {
        var keys = rows.map(function(row) { return row.key })
        for (var i = model.count - 1; i >= 0; --i) {
            if (keys.indexOf(model.get(i).key) < 0)
                model.remove(i)
        }
        for (var at = 0; at < rows.length; ++at) {
            var from = at
            while (from < model.count && model.get(from).key !== rows[at].key)
                ++from
            if (from === model.count) {
                model.insert(at, rows[at])
            } else {
                if (from !== at)
                    model.move(from, at, 1)
                model.set(at, rows[at])
            }
        }
    }

    function clearRows() {
        groupModel.clear()
    }

    // The row under a mouse press, and for a moment after it, while the change it made comes in.
    property Item pressedRow: null
    Timer {
        id: pressedTimer
        interval: 500
        onTriggered: resultsRoot.pressedRow = null
    }

    function focusedRow() {
        var item = resultsRoot.Window.window ? resultsRoot.Window.window.activeFocusItem : null
        while (item && !item.objectName.startsWith("settingsSearchResult_"))
            item = item.parent
        return item && resultsRoot.itemForIndex(item.flatIndex) === item ? item : null
    }

    property Item _lastFocus: null

    // Qt gives the focus of a disabled control to the scope around the page, where the page gets no keys.
    function focusPage() {
        var active = resultsRoot.visible ? resultsRoot.Window.window.activeFocusItem : null
        for (var item = active ? resultsRoot.pageHost.parent : null; item; item = item.parent) {
            if (item === active)
                resultsRoot.pageHost.forceActiveFocus()
        }
    }

    // Adding a Space makes the controls of every Space again. If the focused one was replaced,
    // focus its replacement; if it is gone, stay on the page.
    property Item _focusItem: null
    property string _focusName: ""
    property string _focusKey: ""
    property bool _restoringFocus: false

    function keepFocus() {
        var row = resultsRoot.focusedRow()
        if (!row)
            return
        resultsRoot._focusItem = resultsRoot.Window.window.activeFocusItem
        // Some controls keep the focus in a part without a name.
        var named = resultsRoot._focusItem
        while (named !== row && named.objectName.length === 0)
            named = named.parent
        resultsRoot._focusName = named === row ? "" : named.objectName
        resultsRoot._focusKey = row.key
        Qt.callLater(resultsRoot.restoreFocus)
    }

    function restoreFocus() {
        var item = resultsRoot._focusItem
        var key = resultsRoot._focusKey
        resultsRoot._focusItem = null
        resultsRoot._focusKey = ""
        while (item && item !== resultsRoot)
            item = item.parent
        if (item || key.length === 0 || !resultsRoot.visible)
            return
        var row = null
        for (var i = 0; i < resultsRoot.result.total && !row; ++i) {
            if (resultsRoot.result.flat[i].id === key)
                row = resultsRoot.itemForIndex(i)
        }
        var target = row && resultsRoot._focusName.length > 0 ? resultsRoot.findNamed(row, resultsRoot._focusName) : null
        if (target && !target.activeFocusOnTab)
            target = SettingsIndex.firstFocusable(target)
        resultsRoot._restoringFocus = true
        if (target && target.enabled && target.visible)
            target.forceActiveFocus()
        else
            resultsRoot.pageHost.forceActiveFocus()
        resultsRoot._restoringFocus = false
    }

    function findNamed(item, name) {
        if (item.objectName === name)
            return item
        for (var i = 0; i < item.children.length; ++i) {
            var found = resultsRoot.findNamed(item.children[i], name)
            if (found)
                return found
        }
        return null
    }

    function handleRowPointer(rowItem, localX, localY, flatIdx) {
        if (flatIdx < 0 || !rowItem)
            return
        var pt = rowItem.mapToItem(null, localX, localY)
        if (resultsRoot._lastSceneHoverX >= 0
                && Math.abs(pt.x - resultsRoot._lastSceneHoverX) < 1
                && Math.abs(pt.y - resultsRoot._lastSceneHoverY) < 1)
            return
        resultsRoot._lastSceneHoverX = pt.x
        resultsRoot._lastSceneHoverY = pt.y
        resultsRoot.hovered(flatIdx)
    }

    readonly property bool empty: (result.total || 0) === 0
    readonly property string configReferenceUrl: "https://github.com/TheAirick/ravel#configuration--opt-in-cli"

    width: parent ? parent.width : 0
    spacing: 18

    function itemForIndex(index) {
        for (var g = 0; g < groupRepeater.count; ++g) {
            var groupItem = groupRepeater.itemAt(g)
            var found = groupItem ? groupItem.itemForIndex(index) : null
            if (found)
                return found
        }
        return null
    }

    // ---- Groups ----
    Repeater {
        id: groupRepeater
        model: groupModel

        delegate: Column {
            id: groupCol
            required property string key
            required property string title
            required property string glyph
            required property string items
            readonly property var rowsData: JSON.parse(items)
            objectName: "settingsSearchGroup_" + key
            width: resultsRoot.width
            spacing: 6

            function itemForIndex(index) {
                for (var i = 0; i < itemRepeater.count; ++i) {
                    var it = itemRepeater.itemAt(i)
                    if (it && it.flatIndex === index)
                        return it
                }
                return null
            }

            ListModel { id: rowModel }
            onRowsDataChanged: resultsRoot.syncRows(rowModel, rowsData)

            Loader {
                id: rows
                visible: false
                sourceComponent: resultsRoot.definitions[groupCol.key] || null
                onLoaded: {
                    item.tabManager = Qt.binding(() => resultsRoot.tabManager)
                    item.controlsEnabled = Qt.binding(() => resultsRoot.pageHost.controlsEditable)
                    item.clampContainer = resultsRoot.pageHost
                    item.stacked = Qt.binding(() => groupCol.width < 480)
                }
            }

            // Group label: 16 px tile, page name, count.
            Item {
                width: parent.width
                height: 18

                Rectangle {
                    id: groupTile
                    x: 2
                    anchors.verticalCenter: parent.verticalCenter
                    width: 16
                    height: 16
                    radius: 4.5
                    color: Theme.settingsTileFill
                    border.width: 1
                    border.color: Theme.settingsTileRim

                    WonderIcon {
                        anchors.centerIn: parent
                        name: groupCol.glyph
                        opticalSize: 11
                        strokeWeight: 2.0
                        color: Theme.settingsTileGlyph
                    }
                }

                Text {
                    anchors.left: groupTile.right
                    anchors.leftMargin: 7
                    anchors.verticalCenter: parent.verticalCenter
                    text: groupCol.title
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }

                Text {
                    anchors.right: parent.right
                    anchors.rightMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    text: String(groupCol.rowsData.length)
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.features: { "tnum": 1 }
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            Rectangle {
                width: parent.width
                height: itemColumn.implicitHeight
                radius: Theme.settingsCardRadius
                color: Theme.settingsCardFill
                border.width: 1
                border.color: Theme.settingsCardStroke

                Column {
                    id: itemColumn
                    width: parent.width

                    Repeater {
                        id: itemRepeater
                        model: rowModel

                        delegate: Item {
                            id: resultRow
                            required property int index
                            required property string key
                            required property int flatIndex
                            required property string entry
                            readonly property var modelData: JSON.parse(entry)
                            readonly property bool keyboardHighlighted: flatIndex >= 0 && flatIndex === resultsRoot.highlightIndex
                            readonly property bool actionable: Boolean(modelData && modelData.kind !== "where" && String(modelData.page || "").length > 0)
                            readonly property string query: resultsRoot.query
                            readonly property Component editor: rows.item ? rows.item.componentFor(modelData) : null
                            readonly property bool hasEditor: !!editor && editorHost.implicitHeight > 0
                            readonly property bool picker: modelData.id === "appearance_app_icon"

                            function focusEditor() {
                                var row = editors.itemAt(0)
                                if (row && row.visible && row.rowEnabled !== false && row.focusControl)
                                    row.focusControl()
                                else {
                                    var target = SettingsIndex.firstFocusable(editorHost) || jump
                                    if (target.visible)
                                        target.forceActiveFocus(Qt.TabFocusReason)
                                }
                            }

                            readonly property var detail: {
                                // Per-Space policy is exposed through invokables.
                                if (modelData.page === "automation")
                                    void RavelConfig.automationRevision
                                return SettingsIndex.detailFor(modelData, resultsRoot.query, RavelConfig)
                            }
                            readonly property string detailTail: modelData.id === "fallback_custom_command" && rows.item?.customCommandOpen
                                ? detail.quote : detail.hint || detail.quote
                            readonly property string breadcrumb: [detail.card, detailTail].filter(Boolean).join(" · ")
                            objectName: "settingsSearchResult_" + modelData.id
                            width: itemColumn.width
                            height: hasEditor ? editorHost.implicitHeight + (picker ? textCol.implicitHeight + Theme.settingsRowPadY : 0)
                                : Math.max(Theme.settingsRowMinHSub, textCol.implicitHeight + 2 * Theme.settingsRowPadY + trailing.extraHeight)

                            onHeightChanged: resultsRoot.rowHeightChanged()

                            Rectangle {
                                visible: resultRow.index > 0 && !resultRow.keyboardHighlighted
                                anchors.top: parent.top
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.leftMargin: Theme.settingsRowPadX
                                height: 1
                                color: Theme.settingsRowDivider
                            }

                            Rectangle {
                                objectName: "settingsSearchResultBg"
                                anchors.fill: parent
                                anchors.margins: 1
                                radius: Math.max(0, Theme.settingsCardRadius - 1)
                                color: resultRow.keyboardHighlighted ? Theme.withA(Theme.workspaceAccent, 0.10) : "transparent"
                                border.width: resultRow.keyboardHighlighted ? 1 : 0
                                border.color: Theme.withA(Theme.workspaceAccent, 0.38)
                            }

                            Column {
                                id: textCol
                                visible: !resultRow.hasEditor || resultRow.picker
                                anchors.left: parent.left
                                anchors.leftMargin: Theme.settingsRowPadX
                                anchors.right: trailing.visible && !trailing.below ? trailing.left : jump.left
                                anchors.rightMargin: 12
                                y: resultRow.picker ? Theme.settingsRowPadY : (parent.height - height - trailing.extraHeight) / 2
                                spacing: 2

                                Text {
                                    width: parent.width
                                    text: visible ? SettingsIndex.markedTitle(resultRow.modelData.title, resultsRoot.query, Theme.settingsMatchFill) : ""
                                    textFormat: Text.RichText
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody
                                    font.hintingPreference: Font.PreferNoHinting
                                    wrapMode: Text.Wrap
                                }

                                Text {
                                    width: parent.width
                                    text: resultRow.breadcrumb
                                    visible: text.length > 0
                                    textFormat: Text.PlainText
                                    color: Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall
                                    font.hintingPreference: Font.PreferNoHinting
                                    wrapMode: Text.Wrap
                                }
                            }

                            SettingsKeyCaps {
                                id: trailing
                                readonly property bool below: width + 180 > jump.x
                                readonly property real extraHeight: visible && below ? height + 5 : 0
                                visible: resultRow.modelData.kind === "shortcut"
                                    && (resultRow.modelData.sequences || []).length > 0
                                x: below ? textCol.x : jump.x - width - 6
                                y: below ? textCol.y + textCol.height + 5 : (parent.height - height) / 2
                                sequence: visible ? String(resultRow.modelData.sequences[0]) : ""
                            }

                            Column {
                                id: editorHost
                                width: jump.x
                                y: resultRow.picker ? textCol.implicitHeight + Theme.settingsRowPadY : 0

                                Repeater {
                                    id: editors
                                    model: resultRow.editor ? [resultRow.modelData] : []
                                    delegate: resultRow.editor
                                    onItemAdded: function(index, item) {
                                        if (item.searchResultRow !== undefined)
                                            item.searchResultRow = resultRow
                                    }
                                }

                                // A query can match the selector without its conditional field.
                                // Keep the field available when choosing Custom in that case.
                                Repeater {
                                    readonly property string childId: resultRow.modelData.id === "fallback_browser"
                                        ? "fallback_custom_command" : resultRow.modelData.id === "search_engine" ? "search_custom_url" : ""
                                    model: childId && !groupCol.rowsData.some(row => row.key === childId) ? 1 : 0
                                    delegate: childId && rows.item ? rows.item["row_" + childId] : null
                                }
                            }

                            HoverHandler {
                                onPointChanged: if (hovered)
                                    resultsRoot.handleRowPointer(resultRow, point.position.x, point.position.y, resultRow.flatIndex)
                                onHoveredChanged: if (hovered)
                                    resultsRoot.handleRowPointer(resultRow, point.position.x, point.position.y, resultRow.flatIndex)
                            }

                            // On top: a switch takes the press, so a handler on the row itself never sees it.
                            Item {
                                anchors.fill: parent
                                z: 1

                                PointHandler {
                                    onActiveChanged: {
                                        pressedTimer.running = !active
                                        if (active)
                                            resultsRoot.pressedRow = resultRow
                                    }
                                }
                            }

                            // Non-settings retain label navigation. An editor owns its entire
                            // area, including when temporarily hidden by a parent preference.
                            MouseArea {
                                width: jump.x
                                height: parent.height
                                enabled: !resultRow.editor && resultRow.actionable
                                cursorShape: Qt.PointingHandCursor
                                onClicked: jump.openSection()
                            }

                            Rectangle {
                                id: jump
                                objectName: "settingsShowInSection"
                                visible: resultRow.actionable
                                width: visible ? 30 : 0
                                height: 30
                                anchors.right: parent.right
                                anchors.rightMargin: 5
                                anchors.verticalCenter: parent.verticalCenter
                                radius: Theme.settingsControlRadius
                                color: jumpMouse.containsMouse ? Theme.settingsRowHover : "transparent"
                                border.width: activeFocus ? 2 : 0
                                border.color: Theme.focusRing
                                activeFocusOnTab: true
                                Accessible.role: Accessible.Button
                                Accessible.name: qsTr("Show in section")
                                Accessible.description: resultRow.modelData.title
                                Accessible.onPressAction: openSection()
                                Keys.onSpacePressed: openSection()
                                Keys.onReturnPressed: openSection()
                                Keys.onEnterPressed: openSection()

                                function openSection() {
                                    if (resultRow.actionable)
                                        resultsRoot.activated(resultRow.flatIndex)
                                }

                                WonderIcon {
                                    anchors.centerIn: parent
                                    name: "chevron-right"
                                    opticalSize: 14
                                    color: Theme.textSecondary
                                }

                                MouseArea {
                                    id: jumpMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: jump.openSection()
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Keep each hint with its keys when the column wraps in Split View.
    Flow {
        objectName: "settingsSearchHint"
        visible: !resultsRoot.empty
        width: Math.min(resultsRoot.width, moveHint.width + editHint.width + openHint.width + clearHint.width + 3 * spacing)
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: 10

        component Hint: Row {
            property string key
            property string label
            spacing: 6
            SettingsKeyCaps { visible: parent.key === "Down"; sequence: "Up" }
            SettingsKeyCaps { sequence: parent.key }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: parent.label
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: 11
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        Hint { id: moveHint; key: "Down"; label: qsTr("move") }
        Hint { id: editHint; key: "Tab"; label: qsTr("edit") }
        Hint { id: openHint; key: "Return"; label: qsTr("open setting") }
        Hint { id: clearHint; key: "Esc"; label: qsTr("clear search") }
    }

    // ---- No results ----
    SettingsCard {
        objectName: "settingsSearchEmpty"
        visible: resultsRoot.empty

        SettingsRow {
            title: qsTr("No settings match “%1”.").arg(resultsRoot.query.trim())
            subtitle: qsTr("Options without a switch here live in config.toml.")
            showDivider: false
        }

        SettingsRow {
            objectName: "settingsRow_search_config_reference"
            title: qsTr("Search the config reference")
            kind: "link"
            clickableRow: true
            onRowClicked: {
                if (resultsRoot.tabManager)
                    resultsRoot.tabManager.openUrlFromSource(resultsRoot.configReferenceUrl, true, resultsRoot.sourceTabId, false)
            }
        }
    }
}
