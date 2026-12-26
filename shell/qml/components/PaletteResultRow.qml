import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Shared suggestion row used by CommandPalette (Ctrl+K / address mode) and StartPage.
Item {
    id: rowItem

    required property var modelData
    required property int index

    property bool isSelected: false
    // RAV-76 / item 7: true inside CommandPalette where one shared highlight glides under the rows.
    property bool externalHighlight: false
    property string activeScope: "all"
    property bool slotHoverEnabled: true
    property real rowFade: 1.0
    property real rowShiftY: 0.0

    signal hovered(int rowIndex)
    signal hoverMoved(int rowIndex)
    signal triggered(int rowIndex)

    readonly property string itemKind: String(modelData && modelData.kind || "tab")
    readonly property string itemTitle: String(modelData && modelData.title || "")
    readonly property string itemSubtitle: String(modelData && modelData.subtitle || "")
    readonly property string itemWorkspace: String(modelData && modelData.workspace || "")
    readonly property string itemAccent: String(modelData && modelData.workspaceAccent || "")
    readonly property string itemShortcut: String(modelData && modelData.shortcut || "")
    readonly property string itemFavicon: String(modelData && modelData.favicon || "")
    // "Go to" rows: the site it goes to, as the title names it, and its plain spelling in the subtitle.
    readonly property string itemSite: String(modelData && modelData.site || "")
    readonly property string itemPlainName: String(modelData && modelData.plainName || "")
    readonly property string itemRightHint: String(modelData && modelData.rightHint || "")
    readonly property var itemBadges: (modelData && modelData.badges) ? modelData.badges : []

    readonly property bool isTabLikeRow: itemKind === "tab" || itemKind === "mini" || itemKind === "history" || itemKind === "archive"
    readonly property bool itemIsActive: modelData && modelData.isActive !== undefined
        ? Boolean(modelData.isActive) : (itemBadges.indexOf("Active") >= 0)
    readonly property bool itemIsEssential: modelData && modelData.isEssential !== undefined
        ? Boolean(modelData.isEssential) : (itemBadges.indexOf("Essential") >= 0)
    readonly property bool itemIsPinned: modelData && modelData.isPinned !== undefined
        ? Boolean(modelData.isPinned) : (itemBadges.indexOf("Pinned") >= 0)
    readonly property bool itemIsAsleep: (itemKind === "tab" || itemKind === "mini") && (modelData && modelData.isAsleep !== undefined
        ? Boolean(modelData.isAsleep)
        : (itemBadges.indexOf("Frozen") >= 0 || itemBadges.indexOf("Unloaded") >= 0))
    readonly property bool isDimmedAsleep: itemIsAsleep && !isSelected

    readonly property string stateKind: {
        if (itemKind === "tab") {
            if (itemIsEssential)
                return "essential"
            if (itemIsPinned)
                return "pinned"
            return ""
        }
        if (itemKind === "history")
            return activeScope === "all" ? "history" : ""
        if (itemKind === "archive")
            return activeScope === "all" ? "archived" : ""
        return ""
    }

    readonly property string stateIconName: {
        if (stateKind === "pinned")
            return IconSet.pinned
        if (stateKind === "essential")
            return IconSet.essential
        if (stateKind === "history")
            return IconSet.history
        if (stateKind === "archived")
            return IconSet.archived
        return ""
    }

    readonly property string stateTooltipText: {
        if (stateKind === "pinned")
            return itemIsAsleep
                ? qsTr("Pinned \u00B7 asleep, wakes when you open it")
                : qsTr("Pinned")
        if (stateKind === "essential")
            return itemIsAsleep
                ? qsTr("Essential \u00B7 kept at the top in every Space \u00B7 asleep, wakes when you open it")
                : qsTr("Essential \u00B7 kept at the top in every Space")
        if (stateKind === "history")
            return qsTr("From your history")
        if (stateKind === "archived")
            return qsTr("Archived")
        return ""
    }

    readonly property bool hasSpaceDot: isTabLikeRow && itemWorkspace.length > 0
    readonly property string spaceTooltipText: hasSpaceDot ? qsTr("In %1").arg(itemWorkspace) : ""

    readonly property string selectedMeaningsText: {
        if (!isTabLikeRow)
            return ""
        var parts = []
        if (stateKind === "pinned")
            parts.push(qsTr("Pinned"))
        else if (stateKind === "essential")
            parts.push(qsTr("Essential"))
        else if (stateKind === "history")
            parts.push(qsTr("From your history"))
        else if (stateKind === "archived")
            parts.push(qsTr("Archived"))
        if (itemIsAsleep)
            parts.push(qsTr("Asleep"))
        if (hasSpaceDot)
            parts.push(qsTr("In %1").arg(itemWorkspace))
        return parts.join(" \u00B7 ")
    }

    readonly property string fullSubtitleText: {
        var base = itemSubtitle
        if (!isSelected || selectedMeaningsText.length === 0)
            return base
        return base.length > 0 ? (base + " \u00B7 " + selectedMeaningsText) : selectedMeaningsText
    }

    // The end of a site's name says whose site it is, so where the row is too narrow the name loses its
    // start, never its end (RAV-244).
    function keepSiteEnd(text, site, metrics, room) {
        var at = site.length > 0 ? text.indexOf(site) : -1
        if (at < 0 || room <= 0)
            return text
        var before = text.substring(0, at)
        var more = text.length > at + site.length ? "\u2026" : ""
        if (Math.ceil(metrics.advanceWidth(before + site + more)) <= room)
            return text
        return before + metrics.elidedText(site.replace(/^\u2026/, ""), Text.ElideLeft, Math.floor(room - metrics.advanceWidth(before)) - 1)
    }

    FontMetrics {
        id: titleMetrics
        font: titleText.font
    }

    FontMetrics {
        id: subtitleMetrics
        font: subBaseText.font
    }

    height: Theme.glassRowHTwoLine
    opacity: rowFade
    transform: Translate { y: rowItem.rowShiftY }
    Accessible.role: Accessible.ListItem
    Accessible.name: rowItem.itemTitle
    Accessible.description: rowItem.selectedMeaningsText.length > 0
        ? (rowItem.itemSubtitle.length > 0
            ? (rowItem.itemSubtitle + " \u00B7 " + rowItem.selectedMeaningsText)
            : rowItem.selectedMeaningsText)
        : rowItem.itemSubtitle

    Rectangle {
        anchors.fill: parent
        anchors.topMargin: 1
        anchors.bottomMargin: 1
        radius: Theme.glassRowRadiusPanel
        color: rowItem.externalHighlight
            ? "transparent"
            : (rowItem.isSelected
                ? Theme.fillStrong
                : (rowMouse.containsMouse ? Theme.fillRowHover : "transparent"))
        border.width: (!rowItem.externalHighlight && rowItem.isSelected) ? 1 : 0
        border.color: (!rowItem.externalHighlight && rowItem.isSelected) ? Theme.stroke : "transparent"

        // Placed before RowLayout so passive HoverHandlers on the icon slots receive hover cleanly
        // without blocking row clicks or hover selection.
        MouseArea {
            id: rowMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onEntered: rowItem.hovered(rowItem.index)
            onPositionChanged: rowItem.hoverMoved(rowItem.index)
            onClicked: rowItem.triggered(rowItem.index)
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            spacing: 10

            // Left icon / favicon badge
            Rectangle {
                id: favBox
                objectName: "paletteRowFavicon"
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24
                Layout.alignment: Qt.AlignVCenter
                radius: 6
                color: Theme.fillMuted
                border.width: 1
                border.color: Theme.stroke
                opacity: rowItem.isDimmedAsleep ? 0.45 : 1.0

                Image {
                    id: favImg
                    anchors.centerIn: parent
                    width: 15
                    height: 15
                    visible: rowItem.itemFavicon.length > 0 && status === Image.Ready
                    source: rowItem.itemFavicon
                    smooth: true
                    mipmap: true
                    sourceSize: Qt.size(32, 32)
                    fillMode: Image.PreserveAspectFit
                }

                Rectangle {
                    visible: !favImg.visible && rowItem.itemKind === "space"
                    anchors.centerIn: parent
                    width: 9
                    height: 9
                    radius: 4.5
                    color: rowItem.itemAccent.length > 0 ? rowItem.itemAccent : Theme.workspaceAccent
                }

                WonderIcon {
                    visible: !favImg.visible && rowItem.itemKind !== "space"
                    anchors.centerIn: parent
                    name: {
                        if (rowItem.itemKind === "action")
                            return IconSet.action
                        if (rowItem.itemKind === "archive")
                            return IconSet.archived
                        if (rowItem.itemKind === "history")
                            return IconSet.history
                        if (rowItem.itemKind === "search")
                            return IconSet.search
                        if (rowItem.itemKind === "navigate")
                            return IconSet.navigate
                        if (rowItem.itemKind === "mini")
                            return IconSet.miniRavel
                        return IconSet.webPage
                    }
                    opticalSize: 16
                    color: (rowItem.itemKind === "action" || rowItem.itemKind === "navigate")
                        ? Theme.workspaceAccent
                        : Theme.textSecondary
                }
            }

            // Center title + subtitle wrapped so long text always truncates before the icon column.
            Item {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.preferredWidth: 0
                Layout.preferredHeight: textCol.implicitHeight
                Layout.alignment: Qt.AlignVCenter

                Column {
                    id: textCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 1

                    Text {
                        id: titleText
                        objectName: "paletteRowTitle"
                        width: parent.width
                        text: rowItem.keepSiteEnd(rowItem.itemTitle, rowItem.itemSite, titleMetrics, width)
                        color: rowItem.isSelected
                            ? Theme.textActive
                            : (rowItem.isDimmedAsleep ? Theme.textSecondary : Theme.textPrimary)
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontBody
                        font.weight: rowItem.isSelected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }

                    RowLayout {
                        id: subRow
                        objectName: "paletteRowSubtitle"
                        visible: rowItem.fullSubtitleText.length > 0
                        width: parent.width
                        spacing: 0

                        Text {
                            id: subBaseText
                            objectName: "paletteRowSubtitleBase"
                            visible: rowItem.itemSubtitle.length > 0
                            text: rowItem.keepSiteEnd(rowItem.itemSubtitle, rowItem.itemPlainName, subtitleMetrics, subRow.width)
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                            Layout.fillWidth: !subMeaningText.visible
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: subMeaningText.visible
                                ? Math.max(60, subRow.width - Math.min(subMeaningText.implicitWidth, subRow.width * 0.65))
                                : subRow.width
                        }

                        Text {
                            id: subMeaningText
                            objectName: "paletteRowSubtitleMeanings"
                            visible: rowItem.isSelected && rowItem.selectedMeaningsText.length > 0
                            text: (rowItem.itemSubtitle.length > 0 ? " \u00B7 " : "") + rowItem.selectedMeaningsText
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                        }
                    }
                }
            }

            // Relative timestamp for StartPage history suggestions
            Text {
                visible: rowItem.itemRightHint.length > 0 && rowItem.itemShortcut.length === 0
                Layout.alignment: Qt.AlignVCenter
                text: rowItem.itemRightHint
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall - 1
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            // Reserved 38 px icon column for tab, history, and archive rows: state slot + Space dot slot (RAV-136).
            Row {
                id: iconColumn
                objectName: "paletteIconColumn"
                visible: rowItem.isTabLikeRow
                Layout.preferredWidth: 38
                Layout.minimumWidth: 38
                Layout.maximumWidth: 38
                Layout.preferredHeight: 16
                Layout.alignment: Qt.AlignVCenter
                spacing: 6

                Item {
                    id: stateSlot
                    objectName: "paletteStateSlot"
                    width: 16
                    height: 16

                    readonly property string tooltipText: rowItem.stateTooltipText
                    readonly property bool toolTipAlignRight: true
                    readonly property bool slotHovered: rowItem.slotHoverEnabled && stateHover.hovered && tooltipText.length > 0
                    onSlotHoveredChanged: if (slotHovered) rowItem.hoverMoved(rowItem.index)

                    Accessible.role: Accessible.Graphic
                    Accessible.name: stateSlot.tooltipText
                    Accessible.ignored: stateSlot.tooltipText.length === 0

                    HoverHandler {
                        id: stateHover
                        enabled: stateSlot.tooltipText.length > 0
                        onHoveredChanged: if (hovered) rowItem.hoverMoved(rowItem.index)
                        onPointChanged: if (hovered) rowItem.hoverMoved(rowItem.index)
                    }

                    ToolTip.visible: stateSlot.slotHovered && rowItem.visible
                    ToolTip.delay: 300
                    ToolTip.text: stateSlot.tooltipText

                    Rectangle {
                        anchors.fill: parent
                        radius: 5
                        color: stateSlot.slotHovered ? Theme.fillMuted : "transparent"
                    }

                    WonderIcon {
                        id: stateIcon
                        objectName: "paletteStateIcon"
                        anchors.centerIn: parent
                        visible: rowItem.stateIconName.length > 0
                        name: rowItem.stateIconName
                        opticalSize: 14
                        strokeWeight: 1.9
                        color: stateSlot.slotHovered
                            ? Theme.textPrimary
                            : (rowItem.isSelected ? Theme.textSecondary : Theme.textTertiary)
                    }
                }

                Item {
                    id: spaceSlot
                    objectName: "paletteSpaceSlot"
                    width: 16
                    height: 16

                    readonly property string tooltipText: rowItem.spaceTooltipText
                    readonly property bool toolTipAlignRight: true
                    readonly property bool slotHovered: rowItem.slotHoverEnabled && spaceHover.hovered && tooltipText.length > 0
                    onSlotHoveredChanged: if (slotHovered) rowItem.hoverMoved(rowItem.index)

                    Accessible.role: Accessible.Graphic
                    Accessible.name: spaceSlot.tooltipText
                    Accessible.ignored: spaceSlot.tooltipText.length === 0

                    HoverHandler {
                        id: spaceHover
                        enabled: spaceSlot.tooltipText.length > 0
                        onHoveredChanged: if (hovered) rowItem.hoverMoved(rowItem.index)
                        onPointChanged: if (hovered) rowItem.hoverMoved(rowItem.index)
                    }

                    ToolTip.visible: spaceSlot.slotHovered && rowItem.visible
                    ToolTip.delay: 300
                    ToolTip.text: spaceSlot.tooltipText

                    Rectangle {
                        anchors.fill: parent
                        radius: 5
                        color: spaceSlot.slotHovered ? Theme.fillMuted : "transparent"
                    }

                    Rectangle {
                        id: spaceDot
                        objectName: "paletteSpaceDot"
                        anchors.centerIn: parent
                        visible: rowItem.hasSpaceDot
                        width: 7
                        height: 7
                        radius: 3.5
                        antialiasing: true
                        color: rowItem.itemAccent.length > 0 ? rowItem.itemAccent : Theme.workspaceAccent
                    }
                }
            }

            // Shortcut keycap for actions
            SettingsKeyCaps {
                objectName: "paletteShortcutKeyCaps"
                visible: rowItem.itemShortcut.length > 0
                Layout.alignment: Qt.AlignVCenter
                sequence: rowItem.itemShortcut
            }
        }
    }
}
