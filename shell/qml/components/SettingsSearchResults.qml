import QtQuick
import Ravel.Shell
import "SettingsIndex.js" as SettingsIndex

// RAV-51 §5.3: Settings search results, grouped by page in rail order. Read-only on purpose:
// a result jumps to its row, where the setting is changed in context.
Column {
    id: resultsRoot

    property var result: ({ total: 0, groups: [], counts: {}, flat: [] })
    property string query: ""
    property int highlightIndex: 0
    property var tabManager: null
    property int sourceTabId: -1
    property real _lastSceneHoverX: -1
    property real _lastSceneHoverY: -1

    signal activated(int flatIndex)
    signal hovered(int flatIndex)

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
                            readonly property var detail: SettingsIndex.detailFor(modelData, resultsRoot.query, RavelConfig)
                            readonly property string detailTail: detail.quote.length > 0 ? detail.quote : String(detail.hint || "")
                            readonly property string swatchColor: modelData.kind === "shortcut" ? "" : SettingsIndex.colorSwatch(modelData, RavelConfig)
                            readonly property string value: {
                                if (modelData.kind === "shortcut")
                                    return ""
                                var _fbDep = modelData.id === "fallback_browser" ? FallbackLauncher.availableBrowsers : null
                                return SettingsIndex.valueText(modelData, RavelConfig, FallbackLauncher)
                            }
                            objectName: "settingsSearchResult_" + modelData.id
                            width: itemColumn.width
                            height: Math.max(Theme.settingsRowMinHSub, textCol.implicitHeight + 2 * Theme.settingsRowPadY)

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
                                anchors.left: parent.left
                                anchors.leftMargin: Theme.settingsRowPadX
                                anchors.right: trailing.left
                                anchors.rightMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 2

                                // Title with every matched word part marked.
                                Row {
                                    width: parent.width
                                    height: 18
                                    clip: true

                                    Repeater {
                                        model: SettingsIndex.highlightRuns(resultRow.modelData.title, resultsRoot.query)

                                        delegate: Item {
                                            required property var modelData
                                            width: runText.implicitWidth
                                            height: 18

                                            Rectangle {
                                                visible: parent.modelData.hit
                                                anchors.fill: runText
                                                anchors.topMargin: 1
                                                anchors.bottomMargin: 1
                                                radius: 3
                                                color: Theme.settingsMatchFill
                                            }

                                            Text {
                                                id: runText
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: parent.modelData.text
                                                textFormat: Text.PlainText
                                                color: parent.modelData.hit ? Theme.textActive : Theme.textPrimary
                                                font.family: Theme.fontFamily
                                                font.pixelSize: 13
                                                font.hintingPreference: Font.PreferNoHinting
                                            }
                                        }
                                    }
                                }

                                Row {
                                    id: detailRow
                                    visible: resultRow.detail.card.length > 0 || resultRow.detailTail.length > 0
                                    width: parent.width
                                    spacing: 0
                                    clip: true

                                    Text {
                                        id: cardText
                                        text: resultRow.detail.card + (resultRow.detail.card.length > 0 && resultRow.detailTail.length > 0 ? " · " : "")
                                        textFormat: Text.PlainText
                                        color: Theme.textTertiary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 11
                                        font.hintingPreference: Font.PreferNoHinting
                                    }

                                    Text {
                                        visible: resultRow.detailTail.length > 0
                                        width: Math.max(0, detailRow.width - cardText.implicitWidth)
                                        text: resultRow.detailTail
                                        textFormat: Text.PlainText
                                        color: Theme.textTertiary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 11
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                    }
                                }
                            }

                            Row {
                                id: trailing
                                anchors.right: parent.right
                                anchors.rightMargin: Theme.settingsRowPadX
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 8

                                Rectangle {
                                    objectName: "settingsSearchResultSwatch"
                                    visible: resultRow.swatchColor.length > 0
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 10
                                    height: 10
                                    radius: 5
                                    color: visible ? resultRow.swatchColor : "transparent"
                                    border.width: 1
                                    border.color: Theme.inkA(0.20)
                                }

                                Text {
                                    objectName: "settingsSearchResultValue"
                                    visible: resultRow.value.length > 0
                                    width: Math.min(implicitWidth, Math.max(Theme.settingsSearchValueMinW, Math.round(resultRow.width * Theme.settingsSearchValueMaxRatio)))
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: resultRow.value
                                    textFormat: Text.PlainText
                                    color: Theme.textSecondary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 13
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                }

                                SettingsKeyCaps {
                                    visible: resultRow.modelData.kind === "shortcut"
                                        && (resultRow.modelData.sequences || []).length > 0
                                    anchors.verticalCenter: parent.verticalCenter
                                    sequence: visible ? String(resultRow.modelData.sequences[0]) : ""
                                }

                                WonderIcon {
                                    visible: resultRow.actionable
                                    anchors.verticalCenter: parent.verticalCenter
                                    name: "chevron-right"
                                    opticalSize: 14
                                    color: Theme.textTertiary
                                }
                            }

                            MouseArea {
                                id: resultMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: resultRow.actionable ? Qt.PointingHandCursor : Qt.ArrowCursor
                                onEntered: resultsRoot.handleRowPointer(resultRow, mouseX, mouseY, resultRow.flatIndex)
                                onPositionChanged: function(mouse) {
                                    resultsRoot.handleRowPointer(resultRow, mouse.x, mouse.y, resultRow.flatIndex)
                                }
                                onClicked: {
                                    if (resultRow.actionable && resultRow.flatIndex >= 0)
                                        resultsRoot.activated(resultRow.flatIndex)
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- Keyboard hint ----
    Row {
        objectName: "settingsSearchHint"
        visible: !resultsRoot.empty
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: 6

        component HintText: Text {
            anchors.verticalCenter: parent ? parent.verticalCenter : undefined
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: 11
            font.hintingPreference: Font.PreferNoHinting
        }

        SettingsKeyCaps { anchors.verticalCenter: parent.verticalCenter; sequence: "Up" }
        SettingsKeyCaps { anchors.verticalCenter: parent.verticalCenter; sequence: "Down" }
        HintText { text: qsTr("move ·") }
        SettingsKeyCaps { anchors.verticalCenter: parent.verticalCenter; sequence: "Return" }
        HintText { text: qsTr("open setting ·") }
        SettingsKeyCaps { anchors.verticalCenter: parent.verticalCenter; sequence: "Esc" }
        HintText { text: qsTr("clear search") }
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
