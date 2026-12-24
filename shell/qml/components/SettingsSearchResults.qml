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

    Connections {
        target: resultsRoot.Window.window
        enabled: resultsRoot.visible
        function onActiveFocusItemChanged() {
            for (var item = resultsRoot.Window.window.activeFocusItem; item; item = item.parent) {
                if (item.objectName.startsWith("settingsSearchResult_")) {
                    if (resultsRoot.itemForIndex(item.flatIndex) === item)
                        resultsRoot.focused(item.flatIndex)
                    break
                }
            }
        }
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

    function flatIndexOf(entry) {
        var flat = resultsRoot.result.flat || []
        for (var i = 0; i < flat.length; ++i) {
            if (flat[i] === entry || (entry && entry.id && flat[i] && flat[i].id === entry.id))
                return i
        }
        return -1
    }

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
        model: resultsRoot.empty ? [] : resultsRoot.result.groups

        delegate: Column {
            id: groupCol
            required property var modelData
            objectName: "settingsSearchGroup_" + modelData.page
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

            Loader {
                id: rows
                visible: false
                sourceComponent: resultsRoot.definitions[groupCol.modelData.page] || null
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
                        name: groupCol.modelData.glyph
                        opticalSize: 11
                        strokeWeight: 2.0
                        color: Theme.settingsTileGlyph
                    }
                }

                Text {
                    anchors.left: groupTile.right
                    anchors.leftMargin: 7
                    anchors.verticalCenter: parent.verticalCenter
                    text: groupCol.modelData.title
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.weight: Theme.fontWeightSemiBold
                    font.hintingPreference: Font.PreferNoHinting
                }

                Text {
                    anchors.right: parent.right
                    anchors.rightMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    text: String(groupCol.modelData.items.length)
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: 11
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
                        model: groupCol.modelData.items

                        delegate: Item {
                            id: resultRow
                            required property var modelData
                            required property int index
                            readonly property int flatIndex: (modelData && modelData.flatIndex !== undefined)
                                ? Number(modelData.flatIndex)
                                : ((groupCol.modelData && groupCol.modelData.startIndex !== undefined)
                                    ? Number(groupCol.modelData.startIndex) + index
                                    : resultsRoot.flatIndexOf(modelData))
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
                                    font.pixelSize: 13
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
                                    font.pixelSize: 11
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
                                    model: childId && !groupCol.modelData.items.some(e => e.id === childId) ? 1 : 0
                                    delegate: childId && rows.item ? rows.item["row_" + childId] : null
                                }
                            }

                            HoverHandler {
                                onPointChanged: if (hovered)
                                    resultsRoot.handleRowPointer(resultRow, point.position.x, point.position.y, resultRow.flatIndex)
                                onHoveredChanged: if (hovered)
                                    resultsRoot.handleRowPointer(resultRow, point.position.x, point.position.y, resultRow.flatIndex)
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
