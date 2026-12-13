import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import Ravel.Shell

// Sidebar bottom strip (§2.10 & §4.3):
// [⤓ Downloads 28x28] · centered SpaceSwitcher · [+ New Workspace 28x28]
// Hosts upward-opening in-window Downloads popover and Workspace Create/Edit popover.
Item {
    id: bottomStrip

    property var tabManager: null
    property Item backdropSourceItem: null

    signal settingsRequested(string section)

    readonly property Item effectiveBackdropSource: backdropSourceItem
        ? backdropSourceItem
        : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null)
    readonly property bool hasOpenOverlay: downloadsPopup.visible || workspaceEditorPopup.visible || settingsCategoryMenu.visible
    readonly property bool settingsActive: tabManager !== null && tabManager.activeInternalPage === "settings"

    implicitHeight: Theme.bottomStripH

    readonly property var accentSwatches: [
        "#7AA2F7",
        "#9ECE6A",
        "#E0AF68",
        "#F7768E",
        "#BB9AF7",
        "#7DCFFF"
    ]

    function openUpwardPopup(popupObj, anchorItem, desiredW, desiredH) {
        if (!anchorItem)
            return
        var targetParent = Overlay.overlay
        if (!targetParent) {
            var cur = anchorItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        if (targetParent)
            popupObj.parent = targetParent
        else
            targetParent = popupObj.parent
        if (!targetParent)
            return

        var mapped = anchorItem.mapToItem(targetParent, 0, 0)
        var margin = 6
        var px = mapped.x
        var py = mapped.y - desiredH - 6
        var maxX = Math.max(margin, targetParent.width - desiredW - margin)
        var maxY = Math.max(margin, targetParent.height - desiredH - margin)

        popupObj.width = desiredW
        popupObj.height = desiredH
        popupObj.x = Math.round(Math.max(margin, Math.min(px, maxX)))
        popupObj.y = Math.round(Math.max(margin, Math.min(py, maxY)))
        popupObj.open()
    }

    function openCreateWorkspacePopover() {
        workspaceEditorPopup.editingWorkspaceId = ""
        wsNameInput.text = ""
        wsIconInput.text = ""
        workspaceEditorPopup.selectedAccent = bottomStrip.accentSwatches[0]
        openUpwardPopup(workspaceEditorPopup, newWorkspaceBtn, 236, 178)
        wsNameInput.forceActiveFocus()
    }

    function openEditWorkspacePopover(wsId, wsName, wsIcon, wsAccent, anchorItem) {
        workspaceEditorPopup.editingWorkspaceId = wsId
        wsNameInput.text = wsName
        wsIconInput.text = wsIcon
        workspaceEditorPopup.selectedAccent = wsAccent ? String(wsAccent) : bottomStrip.accentSwatches[0]
        openUpwardPopup(workspaceEditorPopup, anchorItem || newWorkspaceBtn, 236, 212)
        wsNameInput.forceActiveFocus()
        wsNameInput.selectAll()
    }

    RowLayout {
        anchors.fill: parent
        spacing: 4

        // [⤓ Downloads 28x28] (§2.10)
        Rectangle {
            id: downloadsBtn
            objectName: "downloadsButton"
            Layout.preferredWidth: Theme.utilityBtn
            Layout.preferredHeight: Theme.utilityBtn
            radius: Theme.radiusButton
            color: dlMouse.pressed
                ? Theme.fillPressed
                : ((dlMouse.containsMouse || downloadsPopup.visible) ? Theme.fillButtonHover : "transparent")

            AnimatedDownloadIcon {
                id: downloadsBtnIcon
                objectName: "downloadsButtonIcon"
                anchors.centerIn: parent
                hovered: dlMouse.containsMouse
                pressed: dlMouse.pressed
                open: downloadsPopup.visible
                color: (dlMouse.containsMouse || downloadsPopup.visible) ? Theme.iconPrimary : Theme.iconSecondary
            }

            MouseArea {
                id: dlMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (downloadsPopup.visible)
                        downloadsPopup.close()
                    else
                        bottomStrip.openUpwardPopup(downloadsPopup, downloadsBtn, 236, 92)
                }
            }
        }

        // 1-click Light / Dark / System theme toggle (RAV-6)
        Rectangle {
            id: themeToggleBtn
            objectName: "themeModeToggleButton"
            Layout.preferredWidth: Theme.utilityBtn
            Layout.preferredHeight: Theme.utilityBtn
            radius: Theme.radiusButton
            color: themeMouse.pressed
                ? Theme.fillPressed
                : (themeMouse.containsMouse ? Theme.fillButtonHover : "transparent")

            readonly property string modeLabel: RavelConfig.themeMode === "dark"
                ? qsTr("Dark")
                : (RavelConfig.themeMode === "light" ? qsTr("Light") : qsTr("System"))

            AnimatedThemeIcon {
                id: themeToggleIcon
                objectName: "themeModeToggleButtonIcon"
                anchors.centerIn: parent
                mode: RavelConfig.themeMode
                hovered: themeMouse.containsMouse
                pressed: themeMouse.pressed
                color: themeMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
            }

            MouseArea {
                id: themeMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: RavelConfig.cycleThemeMode()
            }
        }

        // Centered SpaceSwitcher (§4.3)
        SpaceSwitcher {
            id: spaceSwitcher
            objectName: "spaceSwitcher"
            Layout.fillWidth: true
            Layout.preferredHeight: 24
            tabManager: bottomStrip.tabManager
            onEditWorkspaceRequested: function(wsId, wsName, wsIcon, wsAccent, anchor) {
                bottomStrip.openEditWorkspacePopover(wsId, wsName, wsIcon, wsAccent, anchor)
            }
        }

        // [⚙ Settings 28x28] (RAV-33 — balances [⤓][◐] on the left so SpaceSwitcher stays truly centered)
        Rectangle {
            id: settingsBtn
            objectName: "settingsButton"
            Layout.preferredWidth: Theme.utilityBtn
            Layout.preferredHeight: Theme.utilityBtn
            radius: Theme.radiusButton
            color: settingsMouse.pressed
                ? Theme.fillPressed
                : (bottomStrip.settingsActive
                    ? Theme.withA(Theme.workspaceAccent, 0.14)
                    : ((settingsMouse.containsMouse || settingsCategoryMenu.visible) ? Theme.fillButtonHover : "transparent"))

            Rectangle {
                anchors.fill: parent
                radius: Theme.radiusButton
                color: "transparent"
                border.width: 1
                border.color: Theme.withA(Theme.workspaceAccent, 0.28)
                opacity: bottomStrip.settingsActive ? 1.0 : 0.0

                Behavior on opacity {
                    OpacityAnimator {
                        duration: Motion.base
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
            }

            AnimatedGearIcon {
                id: settingsBtnIcon
                objectName: "settingsButtonIcon"
                anchors.centerIn: parent
                hovered: settingsMouse.containsMouse
                pressed: settingsMouse.pressed
                active: bottomStrip.settingsActive
                color: bottomStrip.settingsActive
                    ? Theme.workspaceAccent
                    : (settingsMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary)
            }

            ToolTip.visible: settingsMouse.containsMouse && !settingsCategoryMenu.visible
            ToolTip.delay: 450
            ToolTip.text: qsTr("Settings  (Ctrl+,)")

            MouseArea {
                id: settingsMouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.PointingHandCursor
                onClicked: function(mouse) {
                    if (mouse.button === Qt.RightButton) {
                        settingsCategoryMenu.menuItems = [
                            { id: "appearance", label: qsTr("Appearance & Glass") },
                            { id: "tabs", label: qsTr("Tabs & Folders") },
                            { id: "media", label: qsTr("Media & Mini Ravel") },
                            { id: "fallback", label: qsTr("Fallback Browser") },
                            { id: "shortcuts", label: qsTr("Shortcuts") }
                        ]
                        settingsCategoryMenu.openAt(settingsBtn, mouse.x, mouse.y)
                    } else {
                        settingsBtnIcon.impulse()
                        bottomStrip.settingsRequested("")
                    }
                }
            }
        }

        // [+ New Workspace 28x28] (§2.10)
        Rectangle {
            id: newWorkspaceBtn
            objectName: "newWorkspaceButton"
            Layout.preferredWidth: Theme.utilityBtn
            Layout.preferredHeight: Theme.utilityBtn
            radius: Theme.radiusButton
            color: addWsMouse.pressed
                ? Theme.fillPressed
                : ((addWsMouse.containsMouse || workspaceEditorPopup.visible) ? Theme.fillButtonHover : "transparent")

            AnimatedPlusIcon {
                id: newWorkspaceBtnIcon
                objectName: "newWorkspaceButtonIcon"
                anchors.centerIn: parent
                hovered: addWsMouse.containsMouse
                pressed: addWsMouse.pressed
                color: (addWsMouse.containsMouse || workspaceEditorPopup.visible) ? Theme.iconPrimary : Theme.iconSecondary
            }

            MouseArea {
                id: addWsMouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.PointingHandCursor
                onClicked: function(mouse) {
                    if (mouse.button === Qt.RightButton && bottomStrip.tabManager) {
                        bottomStrip.openEditWorkspacePopover(
                            bottomStrip.tabManager.activeWorkspaceId,
                            bottomStrip.tabManager.activeWorkspaceName,
                            "",
                            bottomStrip.tabManager.activeWorkspaceAccent,
                            newWorkspaceBtn)
                    } else {
                        newWorkspaceBtnIcon.impulse()
                        bottomStrip.openCreateWorkspacePopover()
                    }
                }
            }
        }
    }

    // Right-click category deep-link menu on Settings button (RAV-33 §2.1)
    PopoverCard {
        id: settingsCategoryMenu
        objectName: "settingsCategoryMenu"
        onMenuItemTriggered: function(actionId) {
            if (actionId && actionId.length > 0)
                bottomStrip.settingsRequested(actionId)
        }
    }

    // Upward-opening Downloads PopoverCard (clean empty state ready for Phase 2 download manager, §2.10)
    Popup {
        id: downloadsPopup
        objectName: "downloadsPopover"
        popupType: Popup.Item
        modal: false
        focus: true
        padding: 12
        margins: 6
        clip: false
        z: 110
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Item {
            SoftShadow {
                objectName: "downloadsSoftShadow"
                anchors.fill: parent
                radius: Theme.radiusControl
                blurSigma: 12.0
                spread: 28.0
                offsetY: 6.0
                active: downloadsPopup.visible && downloadsPopup.opacity > 0.01
            }
            FrostedBackdrop {
                id: downloadsFrostedBackdrop
                objectName: "downloadsFrostedBackdrop"
                anchors.fill: parent
                sourceItem: bottomStrip.effectiveBackdropSource
                active: downloadsPopup.visible && downloadsPopup.opacity > 0.01
                sourceOffsetX: downloadsPopup.x
                sourceOffsetY: downloadsPopup.y
                radius: Theme.radiusControl
                borderWidth: Theme.borderWidth
            }
        }

        contentItem: Column {
            spacing: 6

            Text {
                text: qsTr("Downloads")
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            Text {
                width: parent.width
                text: qsTr("No recent downloads.")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.WordWrap
            }
        }
    }

    // Upward-opening Create / Edit Workspace PopoverCard (§2.10 & §4.3)
    Popup {
        id: workspaceEditorPopup
        objectName: "workspaceEditorPopover"
        property string editingWorkspaceId: ""
        property color selectedAccent: "#7AA2F7"

        readonly property bool isEditing: editingWorkspaceId.length > 0

        popupType: Popup.Item
        modal: false
        focus: true
        padding: 10
        margins: 6
        clip: false
        z: 110
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        function saveWorkspace() {
            if (!bottomStrip.tabManager)
                return
            var name = wsNameInput.text.trim()
            var icon = wsIconInput.text.trim()
            if (isEditing) {
                bottomStrip.tabManager.updateWorkspace(editingWorkspaceId, name, icon, selectedAccent)
            } else {
                var newId = bottomStrip.tabManager.createWorkspace(name, icon, selectedAccent)
                if (newId.length > 0)
                    bottomStrip.tabManager.switchWorkspace(newId)
            }
            workspaceEditorPopup.close()
        }

        background: Item {
            SoftShadow {
                objectName: "workspaceEditorSoftShadow"
                anchors.fill: parent
                radius: Theme.radiusControl
                blurSigma: 12.0
                spread: 28.0
                offsetY: 6.0
                active: workspaceEditorPopup.visible && workspaceEditorPopup.opacity > 0.01
            }
            FrostedBackdrop {
                id: workspaceEditorFrostedBackdrop
                objectName: "workspaceEditorFrostedBackdrop"
                anchors.fill: parent
                sourceItem: bottomStrip.effectiveBackdropSource
                active: workspaceEditorPopup.visible && workspaceEditorPopup.opacity > 0.01
                sourceOffsetX: workspaceEditorPopup.x
                sourceOffsetY: workspaceEditorPopup.y
                radius: Theme.radiusControl
                borderWidth: Theme.borderWidth
            }
        }

        contentItem: ColumnLayout {
            spacing: 8

            Text {
                text: workspaceEditorPopup.isEditing ? qsTr("Edit Workspace") : qsTr("New Workspace")
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            // Name & optional icon inputs
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    Layout.preferredWidth: 36
                    Layout.preferredHeight: 28
                    radius: Theme.radiusRow - 1
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: wsIconInput.activeFocus ? Theme.focusRing : Theme.stroke

                    Text {
                        anchors.centerIn: parent
                        text: "\u25CF"
                        color: Theme.textTertiary
                        font.pixelSize: 10
                        visible: wsIconInput.text.length === 0
                    }

                    TextInput {
                        id: wsIconInput
                        objectName: "workspaceIconInput"
                        anchors.fill: parent
                        horizontalAlignment: TextInput.AlignHCenter
                        verticalAlignment: TextInput.AlignVCenter
                        maximumLength: 2
                        color: Theme.textPrimary
                        selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                        font.family: Theme.fontFamily
                        font.pixelSize: 13
                        font.hintingPreference: Font.PreferNoHinting
                        onAccepted: workspaceEditorPopup.saveWorkspace()
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: Theme.radiusRow - 1
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: wsNameInput.activeFocus ? Theme.focusRing : Theme.stroke

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: 8
                        text: qsTr("Workspace name")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        visible: wsNameInput.text.length === 0
                    }

                    TextInput {
                        id: wsNameInput
                        objectName: "workspaceNameInput"
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.textPrimary
                        selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        clip: true
                        onAccepted: workspaceEditorPopup.saveWorkspace()
                    }
                }
            }

            // Accent color swatches
            Row {
                spacing: 8
                Repeater {
                    model: bottomStrip.accentSwatches
                    delegate: Rectangle {
                        required property string modelData
                        readonly property bool chosen: Qt.colorEqual(workspaceEditorPopup.selectedAccent, modelData)
                        width: 20
                        height: 20
                        radius: 10
                        color: modelData
                        border.width: chosen ? 2 : 1
                        border.color: chosen ? Theme.inkA(0.92) : Theme.inkA(0.22)

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: workspaceEditorPopup.selectedAccent = Qt.color(modelData)
                        }
                    }
                }
            }

            // Save / Cancel buttons
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Item { Layout.fillWidth: true }

                Rectangle {
                    Layout.preferredWidth: 64
                    Layout.preferredHeight: 26
                    radius: Theme.radiusClose + 1
                    color: cancelWsMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted

                    Text {
                        anchors.centerIn: parent
                        text: qsTr("Cancel")
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: cancelWsMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: workspaceEditorPopup.close()
                    }
                }

                Rectangle {
                    objectName: "workspaceSaveButton"
                    Layout.preferredWidth: 64
                    Layout.preferredHeight: 26
                    radius: Theme.radiusClose + 1
                    color: workspaceEditorPopup.selectedAccent

                    Text {
                        anchors.centerIn: parent
                        text: workspaceEditorPopup.isEditing ? qsTr("Save") : qsTr("Create")
                        color: Theme.accentText
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: workspaceEditorPopup.saveWorkspace()
                    }
                }
            }

            // Delete Workspace row (editing only, disabled when only 1 workspace remains)
            Rectangle {
                visible: workspaceEditorPopup.isEditing
                Layout.fillWidth: true
                Layout.preferredHeight: 26
                radius: Theme.radiusClose + 1
                color: (delWsMouse.containsMouse && canDelete) ? Theme.withA(Theme.danger, 0.16) : "transparent"
                readonly property bool canDelete: bottomStrip.tabManager !== null && bottomStrip.tabManager.workspaceCount > 1

                Text {
                    anchors.centerIn: parent
                    text: qsTr("Delete Workspace")
                    color: parent.canDelete ? Theme.danger : Theme.textDisabled
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: delWsMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: parent.canDelete
                    cursorShape: parent.canDelete ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: {
                        if (bottomStrip.tabManager)
                            bottomStrip.tabManager.deleteWorkspace(workspaceEditorPopup.editingWorkspaceId)
                        workspaceEditorPopup.close()
                    }
                }
            }
        }
    }
}
