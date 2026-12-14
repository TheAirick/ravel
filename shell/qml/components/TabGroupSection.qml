import QtQuick
import QtQuick.Controls
import QtQuick.Shapes
import Ravel.Shell

// Zen / Mac-Ardia Tab Group folder row (34px tall, §2.6, RAV-32).
Item {
    id: groupRow

    property string rowKey: ""
    property string groupId: ""
    property string title: ""
    property int depth: 0
    property bool isPinned: false
    property bool isExpanded: true
    property string viewMode: "list"
    property color groupColor: "transparent"
    property int childCount: 0
    property bool activeInGroup: false
    property bool renaming: false
    property bool dropTargetActive: false
    property real dragDisplacementY: 0.0
    property bool suppressHoverHighlight: false
    property bool forceHoverForTesting: false

    signal toggleRequested(string groupId)
    signal viewModeToggleRequested(string groupId)
    signal renameCommitted(string groupId, string newName)
    signal renameCancelled(string groupId)
    signal contextMenuRequested(string groupId, real localX, real localY, Item anchorItem)
    signal focusedGroupChanged(string groupId)
    signal hoverStateChanged(bool hovered)

    readonly property bool hasGroupColor: groupColor !== undefined
        && groupColor.a > 0.01
        && !Qt.colorEqual(groupColor, "#000000")
    readonly property color iconColor: hasGroupColor ? groupColor : Theme.iconPrimary
    readonly property int iconX: Math.round(Theme.rowPadL + depth * Theme.indentStep)
    readonly property int nameX: iconX + Theme.favicon + Theme.iconTextGap
    readonly property real pillX: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property real pillWidth: Math.max(0, width - pillX - (depth > 0 ? 6 : 0))
    readonly property bool rowHovered: forceHoverForTesting || groupHover.hovered || viewToggle.hovered

    height: Theme.rowH
    activeFocusOnTab: true
    scale: (dropTargetActive && !isExpanded) ? 1.015 : 1.0

    Behavior on scale {
        enabled: Motion.scale > 0.0
        ScaleAnimator {
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    transform: Translate {
        y: groupRow.dragDisplacementY
        Behavior on y {
            enabled: Motion.scale > 0.0
            NumberAnimation {
                duration: Motion.folderDisplacementMs
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
    }

    onRowHoveredChanged: groupRow.hoverStateChanged(rowHovered)
    Component.onDestruction: {
        if (rowHovered)
            groupRow.hoverStateChanged(false)
    }

    function startRename() {
        renameInput.text = groupRow.title
        groupRow.renaming = true
        renameInput.forceActiveFocus()
        renameInput.selectAll()
    }

    function commitRename() {
        if (!groupRow.renaming)
            return
        var next = renameInput.text.trim()
        groupRow.renaming = false
        if (next.length > 0 && next !== groupRow.title)
            groupRow.renameCommitted(groupRow.groupId, next)
        else
            groupRow.renameCancelled(groupRow.groupId)
    }

    function cancelRename() {
        if (!groupRow.renaming)
            return
        groupRow.renaming = false
        groupRow.renameCancelled(groupRow.groupId)
    }

    onActiveFocusChanged: {
        if (activeFocus)
            groupRow.focusedGroupChanged(groupRow.groupId)
    }

    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_F2 && !groupRow.renaming) {
            startRename()
            event.accepted = true
        }
    }

    // Per-row Ardia velvety hover wake pill for folder headers (50ms OutCubic in / 200ms OutCubic out, RAV-32)
    Rectangle {
        id: groupHoverWakePill
        objectName: "groupRowHoverPill"
        readonly property bool activeHover: groupRow.rowHovered
            && !groupRow.suppressHoverHighlight
            && !groupRow.dropTargetActive

        x: groupRow.pillX
        y: 0
        width: groupRow.pillWidth
        height: parent.height
        radius: Theme.radiusRow
        color: Theme.fillRowHover
        opacity: 0.0
        visible: opacity > 0.001
        enabled: false

        function syncHoverWake() {
            groupHoverWakeAnim.stop()
            var targetOpacity = activeHover ? 1.0 : 0.0
            var dur = activeHover ? Motion.hoverInMs : Motion.hoverOutMs
            if (dur <= 0 || Motion.scale === 0.0) {
                opacity = targetOpacity
                return
            }
            groupHoverWakeAnim.to = targetOpacity
            groupHoverWakeAnim.duration = dur
            groupHoverWakeAnim.restart()
        }

        Component.onCompleted: opacity = activeHover ? 1.0 : 0.0
        onActiveHoverChanged: syncHoverWake()

        NumberAnimation {
            id: groupHoverWakeAnim
            target: groupHoverWakePill
            property: "opacity"
            easing.type: Easing.OutCubic
        }
    }

    // Collapsed folder drop highlight (expanded folders use SidebarList's unified whole-folder drop halo, RAV-32)
    Rectangle {
        objectName: "collapsedFolderDropRing"
        visible: groupRow.dropTargetActive && !groupRow.isExpanded
        x: groupRow.pillX - 1
        y: -1
        width: groupRow.pillWidth + 2
        height: parent.height + 2
        radius: Theme.radiusRow + 1
        color: Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.14 : 0.11)
        border.width: 1.5
        border.color: Theme.withA(Theme.workspaceAccent, 0.85)
    }

    HoverHandler {
        id: groupHover
    }

    MouseArea {
        anchors.fill: parent
        enabled: !groupRow.renaming
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.PointingHandCursor
        onClicked: function(mouse) {
            groupRow.forceActiveFocus()
            groupRow.focusedGroupChanged(groupRow.groupId)
            if (mouse.button === Qt.RightButton)
                groupRow.contextMenuRequested(groupRow.groupId, mouse.x, mouse.y, groupRow)
            else
                groupRow.toggleRequested(groupRow.groupId)
        }
    }

    // 18x18 monochrome Lucide folder with hinged lid animation, centered on the 16px favicon column (RAV-34 §6.1)
    AnimatedFolderIcon {
        id: folderIcon
        objectName: "groupFolderIcon_" + groupRow.groupId
        x: groupRow.iconX - 1
        anchors.verticalCenter: parent.verticalCenter
        opticalSize: 18
        open: groupRow.isExpanded
        color: groupRow.iconColor
    }

    // Group title (13px / 600, FadeText, §2.6; reserves fixed 27px right lane for view toggle, RAV-43 §3.4)
    FadeText {
        id: nameLabel
        visible: !groupRow.renaming
        x: groupRow.nameX
        width: Math.max(0, groupRow.width - x - 26 - 27)
        height: parent.height
        text: groupRow.title
        color: Theme.textPrimary
        fontPixelSize: Theme.fontBody
        fontWeight: Theme.fontWeightSemiBold
    }

    // Rotating chevron (› -> ⌄, 0° -> 90° over Motion.base, 8px after name, §2.6)
    Item {
        id: chevronBox
        visible: !groupRow.renaming
        x: Math.round(Math.min(nameLabel.x + nameLabel.contentImplicitWidth + 8, groupRow.width - 18 - 27))
        width: 10
        height: 10
        anchors.verticalCenter: parent.verticalCenter
        rotation: groupRow.isExpanded ? 90 : 0

        Behavior on rotation {
            enabled: Motion.scale > 0.0
            RotationAnimator {
                duration: Motion.base
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeInOutCurve
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "chevron-right"
            opticalSize: 16
            color: Theme.iconSecondary
        }
    }

    // Hover-revealed List <-> Tile Grid layout toggle button (RAV-43 §4.1)
    IconButton {
        id: viewToggle
        objectName: "groupViewToggle_" + groupRow.groupId
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        anchors.right: parent.right
        anchors.rightMargin: (groupRow.depth > 0 ? 6 : 0) + Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        z: 2
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: tooltipText
        iconName: groupRow.viewMode === "grid" ? "list" : "layout-grid"
        iconOpticalSize: 16
        tooltipText: groupRow.viewMode === "grid" ? qsTr("Switch to List View") : qsTr("Switch to Tile Grid")
        ToolTip.visible: hovered && tooltipText.length > 0
        ToolTip.delay: 450
        ToolTip.text: tooltipText
        visible: opacity > 0.001
        opacity: (groupRow.rowHovered || activeFocus) && !groupRow.renaming && !groupRow.suppressHoverHighlight ? 1.0 : 0.0

        Behavior on opacity {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                duration: viewToggle.opacity < 0.5 ? Motion.hoverInMs : Motion.hoverOutMs
                easing.type: Easing.OutCubic
            }
        }

        ScaleAnimator {
            id: viewTogglePopAnim
            target: viewToggle
            from: 0.85
            to: 1.0
            duration: Motion.iconPop
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }

        Connections {
            target: groupRow
            function onViewModeChanged() {
                if (Motion.scale > 0.0 && viewToggle.visible)
                    viewTogglePopAnim.restart()
            }
        }

        onClicked: groupRow.viewModeToggleRequested(groupRow.groupId)
    }

    // Inline group rename editor (F2 or context menu "Rename")
    Rectangle {
        visible: groupRow.renaming
        x: groupRow.nameX - 4
        width: Math.max(40, groupRow.width - x - Theme.rowPadL)
        height: 24
        anchors.verticalCenter: parent.verticalCenter
        radius: Theme.radiusClose
        color: Theme.fillStrong
        border.width: Theme.borderWidth
        border.color: Theme.focusRing

        TextInput {
            id: renameInput
            objectName: "groupRenameInput"
            anchors.fill: parent
            anchors.leftMargin: 5
            anchors.rightMargin: 5
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.textPrimary
            selectionColor: Theme.withA(Theme.workspaceAccent, 0.35)
            selectedTextColor: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
            clip: true

            onAccepted: groupRow.commitRename()
            Keys.onEscapePressed: groupRow.cancelRename()
            onActiveFocusChanged: {
                if (!activeFocus && groupRow.renaming)
                    groupRow.commitRename()
            }
        }
    }
}
