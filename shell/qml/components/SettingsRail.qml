import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "SettingsIndex.js" as SettingsIndex

// RAV-51 §2: grouped Settings rail.
// - "wide"   (>= 820): settingsRailW labelled rail with search field, group headers and footer.
// - "medium" (600-819): 52 px icon rail (tiles only, tooltips, round search + config buttons).
// - "narrow" (< 600): not shown; SettingsPage shows its own page list instead.
// Tiles are neutral monochrome everywhere (Q1, option A). Only the selected page's glyph takes
// that page's hue (Q1, option B colours) - no tinted fill and no tinted rim.
Item {
    id: railRoot

    property string layoutMode: "wide" // "wide" | "medium"
    property string currentPage: "general"
    // Search (§5.3): wired by SettingsPage.
    property bool searchEnabled: false
    property string searchText: ""
    property bool searching: false
    property var searchCounts: ({})
    property bool searchHasNoResults: false

    signal pageSelected(string slug)
    signal searchTextEdited(string text)
    signal searchKeyPressed(var event)
    signal searchButtonClicked()

    readonly property bool isMedium: layoutMode === "medium"
    readonly property real itemH: Theme.settingsRailItemH
    readonly property alias searchField: searchInput

    implicitWidth: isMedium ? Theme.settingsRailIconW : Theme.settingsRailW

    function focusSearch() {
        if (railRoot.isMedium || !railRoot.searchEnabled)
            return false
        searchInput.forceActiveFocus()
        searchInput.selectAll()
        return true
    }

    function focusSelectedItem() {
        var item = itemForSlug(railRoot.currentPage)
        if (item)
            item.forceActiveFocus()
    }

    function itemForSlug(slug) {
        for (var g = 0; g < groupRepeater.count; ++g) {
            var groupItem = groupRepeater.itemAt(g)
            if (!groupItem)
                continue
            var found = groupItem.itemForSlug(slug)
            if (found)
                return found
        }
        return null
    }

    function selectRelative(delta) {
        var idx = SettingsIndex.pageIndex(railRoot.currentPage)
        var next = Math.max(0, Math.min(SettingsIndex.pages.length - 1, (idx < 0 ? 0 : idx) + delta))
        railRoot.selectAt(next)
    }

    function selectAt(index) {
        var page = SettingsIndex.pages[index]
        if (!page)
            return
        railRoot.pageSelected(page.slug)
        Qt.callLater(function() {
            var item = railRoot.itemForSlug(page.slug)
            if (item) {
                item.forceActiveFocus()
                listFlick.ensureVisible(item)
            }
        })
    }

    // Layout math for the gliding selection pill (§2 "Selection pill"); mirrors the Column below.
    function pillYFor(slug) {
        var y = 0
        for (var g = 0; g < SettingsIndex.groups.length; ++g) {
            var group = SettingsIndex.groups[g]
            var members = SettingsIndex.pagesInGroup(group.id)
            if (members.length === 0)
                continue
            if (y > 0)
                y += railRoot.isMedium ? 12 : Theme.settingsRailGroupGap
            if (!railRoot.isMedium && group.title.length > 0)
                y += Theme.settingsRailHeadH
            for (var i = 0; i < members.length; ++i) {
                if (members[i].slug === slug)
                    return y
                y += railRoot.itemH + Theme.settingsRailItemGap
            }
            y -= Theme.settingsRailItemGap
        }
        return -1
    }

    // ---- Search field (wide) / search button (medium) ----
    Item {
        id: searchSlot
        objectName: "settingsRailSearch"
        anchors.top: parent.top
        anchors.topMargin: Math.round((Theme.settingsHeaderH - Theme.settingsSearchH) / 2)
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: railRoot.isMedium ? 11 : Theme.settingsRailPad
        anchors.rightMargin: railRoot.isMedium ? 11 : Theme.settingsRailPad
        height: Theme.settingsSearchH

        Rectangle {
            id: searchBox
            visible: !railRoot.isMedium
            anchors.fill: parent
            radius: height / 2
            opacity: railRoot.searchEnabled ? 1.0 : 0.55
            color: searchInput.activeFocus ? Theme.inkA(0.09) : Theme.settingsSearchFill
            border.width: 1
            border.color: searchInput.activeFocus ? Theme.withA(Theme.workspaceAccent, 0.55) : Theme.settingsEdge
            Behavior on border.color { ColorAnimation { duration: Motion.fast } }

            Rectangle {
                anchors.fill: parent
                anchors.margins: -3
                radius: height / 2
                color: "transparent"
                border.width: 3
                border.color: Theme.withA(Theme.workspaceAccent, 0.14)
                opacity: searchInput.activeFocus ? 1.0 : 0.0
                Behavior on opacity { NumberAnimation { duration: Motion.fast } }
            }

            WonderIcon {
                id: searchGlyph
                x: 10
                anchors.verticalCenter: parent.verticalCenter
                name: "search"
                opticalSize: 14
                color: Theme.textTertiary
            }

            TextInput {
                id: searchInput
                objectName: "settingsSearchField"
                anchors.left: searchGlyph.right
                anchors.leftMargin: 6
                anchors.right: clearBtn.visible ? clearBtn.left : parent.right
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                enabled: railRoot.searchEnabled
                text: railRoot.searchText
                clip: true
                color: Theme.textPrimary
                selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                selectedTextColor: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: 13
                font.hintingPreference: Font.PreferNoHinting
                selectByMouse: true
                activeFocusOnTab: railRoot.searchEnabled

                onTextEdited: railRoot.searchTextEdited(text)
                Keys.onPressed: function(event) { railRoot.searchKeyPressed(event) }

                Text {
                    anchors.fill: parent
                    verticalAlignment: Text.AlignVCenter
                    visible: searchInput.text.length === 0
                    text: qsTr("Search Settings…")
                    color: Theme.textTertiary
                    font: searchInput.font
                    elide: Text.ElideRight
                }
            }

            Item {
                id: clearBtn
                objectName: "settingsSearchClear"
                visible: searchInput.text.length > 0
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                width: 16
                height: 16

                WonderIcon {
                    anchors.centerIn: parent
                    name: "circle-x"
                    opticalSize: 14
                    color: clearMouse.containsMouse ? Theme.inkA(0.6) : Theme.inkA(0.38)
                }

                MouseArea {
                    id: clearMouse
                    anchors.fill: parent
                    anchors.margins: -4
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        railRoot.searchTextEdited("")
                        searchInput.forceActiveFocus()
                    }
                }
            }
        }

        // Medium: 30 x 30 round search button.
        Rectangle {
            id: searchButton
            objectName: "settingsRailSearchButton"
            visible: railRoot.isMedium
            anchors.horizontalCenter: parent.horizontalCenter
            width: Theme.settingsSearchH
            height: Theme.settingsSearchH
            radius: width / 2
            opacity: railRoot.searchEnabled ? 1.0 : 0.55
            color: searchBtnMouse.containsMouse ? Theme.inkA(0.09) : Theme.settingsSearchFill
            border.width: 1
            border.color: Theme.settingsEdge

            WonderIcon {
                anchors.centerIn: parent
                name: "search"
                opticalSize: 14
                color: Theme.textSecondary
            }

            ToolTip.visible: searchBtnMouse.containsMouse
            ToolTip.delay: 600
            ToolTip.text: qsTr("Search Settings")

            MouseArea {
                id: searchBtnMouse
                anchors.fill: parent
                enabled: railRoot.searchEnabled
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: railRoot.searchButtonClicked()
            }
        }
    }

    // ---- Page list ----
    Flickable {
        id: listFlick
        objectName: "settingsRailList"
        anchors.top: searchSlot.bottom
        anchors.topMargin: 10
        anchors.bottom: footer.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: railRoot.isMedium ? 8 : Theme.settingsRailPad
        anchors.rightMargin: railRoot.isMedium ? 8 : Theme.settingsRailPad
        contentWidth: width
        contentHeight: listColumn.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        interactive: contentHeight > height

        function ensureVisible(item) {
            if (!item)
                return
            var p = item.mapToItem(listColumn, 0, 0)
            if (p.y < contentY)
                contentY = Math.max(0, p.y - 6)
            else if (p.y + item.height > contentY + height)
                contentY = Math.min(contentHeight - height, p.y + item.height - height + 6)
        }

        // Gliding selection pill behind the list (like the sidebar's active tab pill).
        Rectangle {
            id: selectionPill
            objectName: "settingsRailSelectionPill"
            readonly property real targetY: railRoot.pillYFor(railRoot.currentPage)
            visible: targetY >= 0 && !railRoot.searching
            width: listColumn.width
            height: railRoot.itemH
            y: Math.max(0, targetY)
            radius: Theme.radiusRow
            color: Theme.settingsRailSelFill
            Behavior on y {
                NumberAnimation {
                    duration: Motion.base
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }
        }

        Column {
            id: listColumn
            width: listFlick.width
            spacing: railRoot.isMedium ? 12 : Theme.settingsRailGroupGap

            Repeater {
                id: groupRepeater
                model: SettingsIndex.groups

                delegate: Column {
                    id: groupCol
                    required property var modelData
                    readonly property var members: SettingsIndex.pagesInGroup(modelData.id)
                    objectName: "settingsRailGroup_" + modelData.id
                    visible: members.length > 0
                    width: listColumn.width
                    spacing: Theme.settingsRailItemGap

                    function itemForSlug(slug) {
                        for (var i = 0; i < itemRepeater.count; ++i) {
                            var it = itemRepeater.itemAt(i)
                            if (it && it.slug === slug)
                                return it
                        }
                        return null
                    }

                    // Group header (wide) or hairline gap (medium). The 2 px column spacing is
                    // taken back so the header is exactly settingsRailHeadH tall.
                    Item {
                        objectName: "settingsRailGroupHeader_" + groupCol.modelData.id
                        visible: groupCol.modelData.title.length > 0 && !railRoot.isMedium
                        width: parent.width
                        height: Theme.settingsRailHeadH - Theme.settingsRailItemGap

                        Text {
                            objectName: "settingsRailGroupTitle_" + groupCol.modelData.id
                            x: 8
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 4 - Theme.settingsRailItemGap
                            text: groupCol.modelData.title
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            font.weight: Theme.fontWeightSemiBold
                            font.letterSpacing: 0.2
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    Repeater {
                        id: itemRepeater
                        model: groupCol.members

                        delegate: Item {
                            id: railItem
                            required property var modelData
                            readonly property string slug: modelData.slug
                            readonly property bool selected: railRoot.currentPage === slug && !railRoot.searching
                            readonly property int matchCount: railRoot.searching ? (railRoot.searchCounts[slug] || 0) : 0
                            readonly property bool dimmed: railRoot.searching && matchCount === 0
                            readonly property alias tileRect: tile
                            readonly property alias glyphItem: glyph
                            objectName: "settingsRailItem_" + slug
                            width: groupCol.width
                            height: railRoot.itemH
                            activeFocusOnTab: selected
                            opacity: dimmed ? 0.38 : 1.0
                            Behavior on opacity { NumberAnimation { duration: Motion.quick } }

                            Keys.onUpPressed: railRoot.selectRelative(-1)
                            Keys.onDownPressed: railRoot.selectRelative(1)
                            Keys.onPressed: function(event) {
                                if (event.key === Qt.Key_Home) {
                                    railRoot.selectAt(0)
                                    event.accepted = true
                                } else if (event.key === Qt.Key_End) {
                                    railRoot.selectAt(SettingsIndex.pages.length - 1)
                                    event.accepted = true
                                } else if (event.key === Qt.Key_Space) {
                                    railRoot.pageSelected(railItem.slug)
                                    event.accepted = true
                                }
                            }

                            // Hover fill (selection is the gliding pill behind the list).
                            Rectangle {
                                anchors.fill: parent
                                radius: Theme.radiusRow
                                color: itemMouse.pressed ? Theme.inkA(0.10)
                                    : (itemMouse.containsMouse && !railItem.selected ? Theme.settingsRailHover : "transparent")
                                Behavior on color {
                                    ColorAnimation { duration: itemMouse.containsMouse ? Motion.hoverInMs : Motion.hoverOutMs }
                                }
                            }

                            // Keyboard focus ring: 2 px inset 1.
                            Rectangle {
                                anchors.fill: parent
                                anchors.margins: 1
                                radius: Theme.radiusRow - 1
                                color: "transparent"
                                border.width: 2
                                border.color: Theme.focusRing
                                visible: railItem.activeFocus
                            }

                            Rectangle {
                                id: tile
                                objectName: "settingsRailTile_" + railItem.slug
                                x: railRoot.isMedium ? Math.round((parent.width - width) / 2) : 8
                                anchors.verticalCenter: parent.verticalCenter
                                width: Theme.settingsTile
                                height: Theme.settingsTile
                                radius: Theme.settingsTileRadius
                                // Neutral on every page, selected or not (Q1).
                                color: Theme.settingsTileFill
                                border.width: 1
                                border.color: Theme.settingsTileRim
                                scale: itemMouse.pressed ? 0.98 : 1.0
                                Behavior on scale { NumberAnimation { duration: Motion.pressDown } }

                                WonderIcon {
                                    id: glyph
                                    objectName: "settingsRailGlyph_" + railItem.slug
                                    anchors.centerIn: parent
                                    name: railItem.modelData.glyph
                                    opticalSize: Theme.settingsTileGlyphSize
                                    strokeWeight: 2.0
                                    // Selected page: glyph-only pop of that page's colour (~140 ms
                                    // cross-fade via WonderIcon's Motion.quick colour Behavior;
                                    // instant under reduced motion).
                                    color: railItem.selected ? Theme.settingsTileSelGlyph(railItem.slug) : Theme.settingsTileGlyph
                                }

                                // Medium rail: NEW becomes a 6 px accent dot.
                                Rectangle {
                                    visible: railRoot.isMedium && railItem.modelData.isNew === true
                                    width: 6
                                    height: 6
                                    radius: 3
                                    x: parent.width - 4
                                    y: -2
                                    color: Theme.workspaceAccent
                                }
                            }

                            Text {
                                id: label
                                objectName: "settingsRailLabel_" + railItem.slug
                                visible: !railRoot.isMedium
                                anchors.left: tile.right
                                anchors.leftMargin: 9
                                anchors.right: trailing.left
                                anchors.rightMargin: trailing.width > 0 ? 6 : 0
                                anchors.verticalCenter: parent.verticalCenter
                                text: railItem.modelData.title
                                color: railItem.selected ? Theme.textActive : Theme.textRow
                                font.family: Theme.fontFamily
                                font.pixelSize: 13
                                font.weight: Theme.fontWeightMedium
                                font.hintingPreference: Font.PreferNoHinting
                                elide: Text.ElideRight
                            }

                            Item {
                                id: trailing
                                visible: !railRoot.isMedium
                                anchors.right: parent.right
                                anchors.rightMargin: 8
                                anchors.verticalCenter: parent.verticalCenter
                                width: countText.visible ? countText.implicitWidth : (newTag.visible ? newTag.width : 0)
                                height: parent.height

                                Text {
                                    id: countText
                                    objectName: "settingsRailCount_" + railItem.slug
                                    visible: railRoot.searching && railItem.matchCount > 0
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: String(railItem.matchCount)
                                    color: Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 11
                                    font.weight: Theme.fontWeightMedium
                                    font.features: { "tnum": 1 }
                                    font.hintingPreference: Font.PreferNoHinting
                                }

                                Rectangle {
                                    id: newTag
                                    visible: !railRoot.searching && railItem.modelData.isNew === true
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: newText.implicitWidth + 10
                                    height: newText.implicitHeight + 4
                                    radius: 4
                                    color: Theme.withA(Theme.workspaceAccent, 0.13)

                                    Text {
                                        id: newText
                                        anchors.centerIn: parent
                                        text: qsTr("NEW")
                                        color: Theme.workspaceAccent
                                        font.family: Theme.fontFamily
                                        font.pixelSize: 10
                                        font.weight: Font.Bold
                                        font.letterSpacing: 0.3
                                    }
                                }
                            }

                            ToolTip.visible: railRoot.isMedium && itemMouse.containsMouse
                            ToolTip.delay: 350
                            ToolTip.text: railItem.modelData.title

                            MouseArea {
                                id: itemMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: railRoot.pageSelected(railItem.slug)
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- Footer: Open config.toml ----
    Item {
        id: footer
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 8 + Theme.settingsSearchH + 12

        Rectangle {
            id: footerButton
            objectName: "settingsRailFooter"
            readonly property bool accentLook: railRoot.searching && railRoot.searchHasNoResults
            y: 8
            anchors.horizontalCenter: parent.horizontalCenter
            width: railRoot.isMedium ? Theme.settingsSearchH : parent.width - 2 * Theme.settingsRailPad
            height: Theme.settingsSearchH
            radius: height / 2
            color: accentLook ? Theme.withA(Theme.workspaceAccent, 0.12)
                : (footerMouse.containsMouse ? Theme.inkA(0.08) : Theme.inkA(0.05))
            border.width: 1
            border.color: accentLook ? Theme.withA(Theme.workspaceAccent, 0.35) : Theme.settingsEdge
            activeFocusOnTab: true

            Keys.onReturnPressed: RavelConfig.openConfigFile()
            Keys.onSpacePressed: RavelConfig.openConfigFile()

            Rectangle {
                anchors.fill: parent
                anchors.margins: 1
                radius: height / 2
                color: "transparent"
                border.width: 2
                border.color: Theme.focusRing
                visible: footerButton.activeFocus
            }

            Row {
                visible: !railRoot.isMedium
                anchors.centerIn: parent
                spacing: 5

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Open config.toml")
                    color: footerButton.accentLook ? Theme.textPrimary : Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                WonderIcon {
                    anchors.verticalCenter: parent.verticalCenter
                    name: "arrow-up-right"
                    opticalSize: 12
                    color: Theme.textTertiary
                }
            }

            WonderIcon {
                visible: railRoot.isMedium
                anchors.centerIn: parent
                name: "file-code"
                opticalSize: 14
                color: Theme.textSecondary
            }

            ToolTip.visible: railRoot.isMedium && footerMouse.containsMouse
            ToolTip.delay: 600
            ToolTip.text: qsTr("Open config.toml")

            MouseArea {
                id: footerMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: RavelConfig.openConfigFile()
            }
        }
    }

    // 1 px right hairline
    Rectangle {
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: 1
        color: Theme.inkA(0.06)
    }
}
