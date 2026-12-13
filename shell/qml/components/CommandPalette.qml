import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Built-in Arc-style frosted Command Palette (Ctrl+K, RAV-8).
// Backed by PaletteProvider's live sub-ms fuzzy search across tabs, Spaces,
// archived tabs, and core browser actions. Automatically disables itself when
// an external OS launcher is active and `palette.disable_builtin_when_external = true`.
Popup {
    id: palettePopup

    property Item backdropSourceItem: null
    property var provider: PaletteProvider
    property string query: ""
    property int selectedIndex: 0
    property var results: []
    property bool activeOpen: false

    readonly property bool isOpen: activeOpen

    signal executed(string itemId, var result)

    function refreshResults() {
        var p = palettePopup.provider
        var list = (p && p.search) ? p.search(palettePopup.query, "all", 40) : []
        palettePopup.results = list || []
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
        palettePopup.activeOpen = false
        if (palettePopup.visible)
            palettePopup.close()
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

    function executeIndex(idx) {
        var list = palettePopup.results || []
        if (idx < 0 || idx >= list.length)
            return false
        var item = list[idx]
        if (!item || !item.id)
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
        palettePopup.activeOpen = false
    }

    Connections {
        target: palettePopup.provider
        function onStateChanged() {
            if (palettePopup.activeOpen && palettePopup.provider && palettePopup.provider.builtinPaletteActive === false)
                palettePopup.closePalette()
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
            color: Qt.rgba(Theme.popover.r, Theme.popover.g, Theme.popover.b, Theme.darkMode ? 0.84 : 0.90)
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

                Text {
                    text: "\u2315"
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: 16
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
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
                        text: qsTr("Search tabs, Spaces, or actions\u2026")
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
                text: qsTr("No matching tabs, Spaces, or actions.")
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

                delegate: Item {
                    id: rowItem
                    required property var modelData
                    required property int index

                    readonly property bool isSelected: index === palettePopup.selectedIndex
                    readonly property string itemKind: String(modelData.kind || "tab")
                    readonly property string itemTitle: String(modelData.title || "")
                    readonly property string itemSubtitle: String(modelData.subtitle || "")
                    readonly property string itemWorkspace: String(modelData.workspace || "")
                    readonly property string itemAccent: String(modelData.workspaceAccent || "")
                    readonly property string itemShortcut: String(modelData.shortcut || "")
                    readonly property string itemFavicon: String(modelData.favicon || "")
                    readonly property var itemBadges: modelData.badges || []

                    width: resultsList.width
                    height: 44

                    Rectangle {
                        anchors.fill: parent
                        anchors.topMargin: 1
                        anchors.bottomMargin: 1
                        radius: 7
                        color: rowItem.isSelected
                            ? Theme.fillStrong
                            : (rowMouse.containsMouse ? Theme.fillRowHover : "transparent")
                        border.width: rowItem.isSelected ? 1 : 0
                        border.color: rowItem.isSelected ? Theme.stroke : "transparent"

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 10

                            // Left icon / favicon badge
                            Rectangle {
                                Layout.preferredWidth: 24
                                Layout.preferredHeight: 24
                                Layout.alignment: Qt.AlignVCenter
                                radius: 6
                                color: Theme.fillMuted
                                border.width: 1
                                border.color: Theme.stroke

                                Image {
                                    id: favImg
                                    anchors.centerIn: parent
                                    width: 15
                                    height: 15
                                    visible: rowItem.itemFavicon.length > 0 && status === Image.Ready
                                    source: rowItem.itemFavicon
                                    smooth: true
                                    mipmap: true
                                }

                                Rectangle {
                                    visible: !favImg.visible && rowItem.itemKind === "space"
                                    anchors.centerIn: parent
                                    width: 9
                                    height: 9
                                    radius: 4.5
                                    color: rowItem.itemAccent.length > 0 ? rowItem.itemAccent : Theme.workspaceAccent
                                }

                                Text {
                                    visible: !favImg.visible && rowItem.itemKind !== "space"
                                    anchors.centerIn: parent
                                    text: rowItem.itemKind === "action"
                                        ? "\u26A1"
                                        : (rowItem.itemKind === "archive" ? "\u21BA" : "\u25CB")
                                    color: rowItem.itemKind === "action" ? Theme.workspaceAccent : Theme.textSecondary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 12
                                    font.hintingPreference: Font.PreferNoHinting
                                }
                            }

                            // Center title + subtitle
                            Column {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignVCenter
                                spacing: 1

                                Text {
                                    width: parent.width
                                    text: rowItem.itemTitle
                                    color: rowItem.isSelected ? Theme.textActive : Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody
                                    font.weight: rowItem.isSelected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }

                                Text {
                                    visible: rowItem.itemSubtitle.length > 0
                                    width: parent.width
                                    text: rowItem.itemSubtitle
                                    color: Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }
                            }

                            // Optional first status badge (e.g. Paused / Archived / Pinned)
                            Rectangle {
                                visible: rowItem.itemBadges.length > 0 && String(rowItem.itemBadges[0]) !== "Active"
                                Layout.alignment: Qt.AlignVCenter
                                implicitWidth: badgeLabel.implicitWidth + 10
                                width: implicitWidth
                                height: 18
                                radius: 9
                                color: Theme.fillMuted
                                border.width: 1
                                border.color: Theme.stroke

                                Text {
                                    id: badgeLabel
                                    anchors.centerIn: parent
                                    text: rowItem.itemBadges.length > 0 ? String(rowItem.itemBadges[0]) : ""
                                    color: Theme.textSecondary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall - 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                    textFormat: Text.PlainText
                                }
                            }

                            // Space pill for tabs
                            Rectangle {
                                visible: rowItem.itemKind === "tab" && rowItem.itemWorkspace.length > 0
                                Layout.alignment: Qt.AlignVCenter
                                implicitWidth: Math.min(110, spacePillRow.implicitWidth + 12)
                                width: implicitWidth
                                height: 20
                                radius: 10
                                color: Theme.fillMuted
                                border.width: 1
                                border.color: Theme.stroke

                                Row {
                                    id: spacePillRow
                                    anchors.centerIn: parent
                                    spacing: 5

                                    Rectangle {
                                        width: 6
                                        height: 6
                                        radius: 3
                                        anchors.verticalCenter: parent.verticalCenter
                                        color: rowItem.itemAccent.length > 0 ? rowItem.itemAccent : Theme.workspaceAccent
                                    }

                                    Text {
                                        width: Math.min(implicitWidth, 86)
                                        text: rowItem.itemWorkspace
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall - 1
                                        font.weight: Theme.fontWeightMedium
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                        textFormat: Text.PlainText
                                    }
                                }
                            }

                            // Shortcut keycap for actions
                            SettingsKeyCaps {
                                visible: rowItem.itemShortcut.length > 0
                                Layout.alignment: Qt.AlignVCenter
                                sequence: rowItem.itemShortcut
                            }
                        }

                        MouseArea {
                            id: rowMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onEntered: palettePopup.selectedIndex = rowItem.index
                            onClicked: palettePopup.executeIndex(rowItem.index)
                        }
                    }
                }
            }
        }
    }
}
