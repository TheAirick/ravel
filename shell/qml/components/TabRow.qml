import QtQuick
import QtQuick.Controls
import QtQuick.Shapes
import Ravel.Shell

// Shared tab row for Today, Pinned, Stacked Pinned (§3.5), and collapsed-group Peek children (§2.6, §2.7, §4.4, RAV-32).
Item {
    id: tabRow

    property var tabManager: null
    property int tabId: -1
    property string rowKey: ""
    property string title: ""
    property string url: ""
    property string faviconSource: ""
    property int depth: 0
    property bool isActive: false
    property bool isLoaded: true
    property bool isLoading: false
    property string lifecycleState: "awake"
    property bool isAudible: false
    property bool isMuted: false
    property bool isPinned: false
    property bool isPeek: false
    property bool recentlySpawned: false
    property string groupId: ""
    // Stacked Pinned Tab roles (§3.5)
    property bool isStack: false
    property string stackId: ""
    property string stackName: "Stack"
    property int stackCount: 0
    property var stackFavicons: []
    // Auto-archive final-hour warning roles (§4.4)
    property real archiveSoonFraction: 0.0
    property int archiveMinutesRemaining: -1
    // Drag-and-drop & live folder displacement states (§3.6, RAV-29, RAV-32)
    property bool dropTargetActive: false
    property bool splitDropTargetActive: false
    property bool splitDropInsertLeft: false
    property bool isBeingDragged: false
    property real dragDisplacementY: 0.0
    property bool suppressHoverHighlight: false
    property bool forceHoverForTesting: false

    signal activateRequested(int tabId)
    signal unloadRequested(int tabId)
    signal closeRequested(int tabId)
    signal closeStackRequested(string stackId)
    signal openStackRequested(string stackId, string stackName, Item anchorItem)
    signal toggleMuteRequested(int tabId)
    signal contextMenuRequested(int tabId, bool isStack, string stackId, real localX, real localY, Item anchorItem)
    signal dragStarted(int tabId, bool isPinned, bool isStack, string stackId, string title, string faviconSource, real globalX, real globalY)
    signal dragMoved(real globalX, real globalY)
    signal dragEnded(real globalX, real globalY)
    signal hoverStateChanged(bool hovered)

    // Indented child pill geometry inside expanded folders (RAV-32, Ardia parity)
    readonly property int pillLeftInset: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property int pillRightInset: depth > 0 ? 6 : 0
    readonly property real pillX: pillLeftInset
    readonly property real pillWidth: Math.max(0, width - pillLeftInset - pillRightInset)

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property bool rowHovered: forceHoverForTesting || rowHover.hovered || closeMouse.containsMouse || audioMouse.containsMouse
    readonly property bool showClose: tabRow.rowHovered || (RavelConfig.showCloseOnActive && tabRow.isActive)
    readonly property bool unloadActionActive: !tabRow.isStack && tabRow.isLoaded
        && RavelConfig.closeButtonBehavior === "unload-then-close"
    readonly property bool showStackChip: tabRow.isStack && tabRow.stackCount > 1 && !tabRow.rowHovered
    readonly property bool showAudio: !tabRow.isStack && (tabRow.isAudible || tabRow.isMuted)
    readonly property bool isFrozen: !tabRow.isStack && tabRow.isLoaded && tabRow.lifecycleState === "frozen"
    readonly property bool archiveSoon: !tabRow.isPinned && !tabRow.isActive && tabRow.archiveSoonFraction > 0.0
    readonly property int faviconX: depth > 0
        ? Math.round(pillLeftInset + Theme.rowPadL)
        : Math.round(Theme.rowPadL)
    readonly property int stackClusterWidth: {
        if (!isStack)
            return Theme.favicon
        var count = Math.min(3, Math.max(2, stackFavicons ? stackFavicons.length : 2))
        return Theme.favicon + (count - 1) * 10
    }
    readonly property real trailingInset: {
        var reserve = 0
        if (showClose || showStackChip)
            reserve += Theme.closeBtnSize + 4
        if (showAudio)
            reserve += Theme.closeBtnSize + 4
        return reserve
    }

    height: isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH
    opacity: isBeingDragged ? 0.35 : 1.0

    transform: Translate {
        y: tabRow.dragDisplacementY
        Behavior on y {
            enabled: Motion.scale > 0.0
            NumberAnimation {
                duration: Motion.folderDisplacementMs
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
    }

    onRowHoveredChanged: tabRow.hoverStateChanged(rowHovered)
    Component.onDestruction: {
        if (rowHovered)
            tabRow.hoverStateChanged(false)
    }

    ToolTip.visible: rowHovered && !closeMouse.containsMouse && archiveMinutesRemaining > 0 && !isPinned && !isActive
    ToolTip.delay: 600
    ToolTip.text: qsTr("Archives in %1 min \u00B7 Pin to keep").arg(archiveMinutesRemaining)

    function triggerLandingGlow() {
        if (Motion.scale > 0.0)
            landingGlowAnim.restart()
    }

    Component.onCompleted: {
        if (tabRow.recentlySpawned)
            triggerLandingGlow()
    }

    onRecentlySpawnedChanged: {
        if (recentlySpawned)
            triggerLandingGlow()
    }

    onDropTargetActiveChanged: {
        if (dropTargetActive && Motion.scale > 0.0)
            rowDropPopAnim.restart()
    }

    onSplitDropTargetActiveChanged: {
        if (splitDropTargetActive && Motion.scale > 0.0)
            rowDropPopAnim.restart()
    }

    SequentialAnimation {
        id: rowDropPopAnim
        ScaleAnimator {
            target: tabRow
            from: 1.0
            to: 1.03
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }
        ScaleAnimator {
            target: tabRow
            from: 1.03
            to: 1.0
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    Connections {
        target: tabRow.tabManager
        function onTabSpawnedInBackground(spawnedId) {
            if (spawnedId === tabRow.tabId)
                tabRow.triggerLandingGlow()
        }
    }

    // Outer 2px accent drop ring during 220ms stack dwell (§3.6)
    Rectangle {
        visible: tabRow.dropTargetActive && !tabRow.splitDropTargetActive
        x: tabRow.pillX - 2
        y: -2
        width: tabRow.pillWidth + 4
        height: parent.height + 4
        radius: Theme.radiusRow + 2
        color: Theme.withA(Theme.workspaceAccent, 0.14)
        border.width: 2
        border.color: Theme.workspaceAccent
    }

    // Crisp 1.5px rounded outline + sliding left/right split drop slot preview during drag-to-split dwell (RAV-29)
    Item {
        objectName: "tabRowSplitDropOutline"
        visible: tabRow.splitDropTargetActive
        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        z: 8

        Rectangle {
            x: -1
            y: -1
            width: parent.width + 2
            height: parent.height + 2
            radius: Theme.radiusRow + 1
            color: Theme.withA(Theme.workspaceAccent, 0.10)
            border.width: 1.5
            border.color: Theme.withA(Theme.workspaceAccent, 0.85)
        }

        // Smoothly sliding incoming pane slot (left half vs right half, Ardia split_preview feel)
        Rectangle {
            readonly property real slotW: Math.max(20, (parent.width - 9) * 0.5)
            x: tabRow.splitDropInsertLeft ? 3 : (3 + slotW + 3)
            y: 3
            width: slotW
            height: Math.max(12, parent.height - 6)
            radius: Math.max(4, Theme.radiusRow - 2)
            color: Theme.withA(Theme.workspaceAccent, 0.22)
            border.width: 1
            border.color: Theme.withA(Theme.workspaceAccent, 0.55)

            Behavior on x {
                enabled: tabRow.splitDropTargetActive && Motion.scale > 0.0
                NumberAnimation {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        Text {
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            text: "\u25EB"
            color: Theme.withA(Theme.workspaceAccent, 0.92)
            font.family: Theme.fontFamily
            font.pixelSize: 13
            font.weight: Theme.fontWeightSemiBold
        }
    }

    // Active tab subtle ambient glow (clean Workspace-accent soft halo, zero dark shadow bleed, RAV-32)
    Item {
        id: activeAmbientGlow
        objectName: "tabRowActiveGlow"
        visible: tabRow.isActive
        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        enabled: false

        SoftShadow {
            objectName: "tabRowActiveAccentHalo"
            anchors.fill: parent
            radius: Theme.radiusRow
            blurSigma: 7.0
            spread: 10.0
            offsetY: 0.0
            shadowColor: Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.20 : 0.16)
            active: tabRow.isActive && !tabRow.isSoftwareRenderer
        }
    }

    // Per-row Ardia velvety hover wake pill (50ms OutCubic in / 200ms OutCubic out, RAV-32).
    // Each row owns its own trailing pill so sweeping the cursor down the sidebar leaves a soft
    // 4-6 row fading wake (100% -> 70% -> 40% -> 15% -> 0%), cleanly indented inside folders.
    Rectangle {
        id: hoverWakePill
        objectName: "tabRowHoverPill"
        readonly property bool activeHover: tabRow.rowHovered
            && !tabRow.isActive
            && !tabRow.suppressHoverHighlight
            && !tabRow.splitDropTargetActive
            && !tabRow.dropTargetActive
        readonly property int fadeInDuration: Motion.hoverInMs
        readonly property int fadeOutDuration: Motion.hoverOutMs

        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        radius: Theme.radiusRow
        color: Theme.fillRowHover
        opacity: 0.0
        visible: opacity > 0.001
        enabled: false

        function syncHoverWake() {
            hoverWakeOpacityAnim.stop()
            var targetOpacity = activeHover ? 1.0 : 0.0
            var dur = activeHover ? Motion.hoverInMs : Motion.hoverOutMs
            if (dur <= 0 || Motion.scale === 0.0) {
                opacity = targetOpacity
                return
            }
            hoverWakeOpacityAnim.to = targetOpacity
            hoverWakeOpacityAnim.duration = dur
            hoverWakeOpacityAnim.restart()
        }

        Component.onCompleted: opacity = activeHover ? 1.0 : 0.0
        onActiveHoverChanged: syncHoverWake()

        NumberAnimation {
            id: hoverWakeOpacityAnim
            target: hoverWakePill
            property: "opacity"
            easing.type: Easing.OutCubic
        }
    }

    // Main row pill: luminous frosted glass when active with crisp rim (RAV-32).
    Rectangle {
        id: pillSurface
        objectName: "tabRowPillSurface"
        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        radius: Theme.radiusRow
        color: tabRow.isActive ? Theme.tabActiveFill : "transparent"
        border.width: tabRow.isActive ? Theme.borderWidth : 0
        border.color: tabRow.isActive
            ? Qt.tint(Theme.tabActiveBorder, Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.22 : 0.18))
            : "transparent"

        // Restrained top-edge glass highlight inside active pill
        Rectangle {
            visible: tabRow.isActive
            x: 1
            y: 1
            width: Math.max(0, parent.width - 2)
            height: 1
            radius: 1
            color: Theme.withA(Theme.ink, Theme.dark ? 0.12 : 0.35)
            enabled: false
        }
    }

    // 600 ms landing glow on background smart middle-click spawn (§4.2 & §5.2)
    Rectangle {
        id: landingGlow
        x: tabRow.pillX
        y: 0
        width: tabRow.pillWidth
        height: parent.height
        radius: Theme.radiusRow
        color: Theme.withA(Theme.workspaceAccent, 0.12)
        opacity: 0.0
        visible: opacity > 0.001

        SequentialAnimation {
            id: landingGlowAnim
            PropertyAction { target: landingGlow; property: "opacity"; value: 1.0 }
            NumberAnimation {
                target: landingGlow
                property: "opacity"
                from: 1.0
                to: 0.0
                duration: Motion.ms(600)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }
    }

    HoverHandler {
        id: rowHover
    }

    MouseArea {
        id: rowMouse
        objectName: "tabRowMouse_" + tabRow.tabId
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
        preventStealing: true
        cursorShape: Qt.PointingHandCursor
        property real pressX: 0
        property real pressY: 0
        property bool dragging: false

        onPressed: function(mouse) {
            if (mouse.button !== Qt.LeftButton)
                return
            pressX = mouse.x
            pressY = mouse.y
            dragging = false
        }

        onPositionChanged: function(mouse) {
            if (!(mouse.buttons & Qt.LeftButton))
                return
            var dist = Math.hypot(mouse.x - pressX, mouse.y - pressY)
            if (!dragging && dist >= Qt.styleHints.startDragDistance) {
                dragging = true
                var gStart = tabRow.mapToGlobal(mouse.x, mouse.y)
                tabRow.dragStarted(
                    tabRow.tabId,
                    tabRow.isPinned,
                    tabRow.isStack,
                    tabRow.stackId,
                    tabRow.isStack ? tabRow.stackName : tabRow.title,
                    tabRow.faviconSource,
                    gStart.x,
                    gStart.y)
            } else if (dragging) {
                var gMove = tabRow.mapToGlobal(mouse.x, mouse.y)
                tabRow.dragMoved(gMove.x, gMove.y)
            }
        }

        onReleased: function(mouse) {
            if (dragging) {
                dragging = false
                var gEnd = tabRow.mapToGlobal(mouse.x, mouse.y)
                tabRow.dragEnded(gEnd.x, gEnd.y)
                return
            }
            if (mouse.button === Qt.MiddleButton) {
                if (tabRow.isStack)
                    tabRow.closeStackRequested(tabRow.stackId)
                else
                    tabRow.closeRequested(tabRow.tabId)
            } else if (mouse.button === Qt.RightButton) {
                tabRow.contextMenuRequested(tabRow.tabId, tabRow.isStack, tabRow.stackId, mouse.x, mouse.y, tabRow)
            } else if (mouse.button === Qt.LeftButton) {
                // §3.5: Stacked Pinned row clicks follow §3.1 (inactive -> activate MRU; active -> open StackPopover)
                if (tabRow.isStack) {
                    if (tabRow.isActive)
                        tabRow.openStackRequested(tabRow.stackId, tabRow.stackName, tabRow)
                    else if (tabRow.tabManager)
                        tabRow.tabManager.activateStack(tabRow.stackId)
                } else {
                    tabRow.activateRequested(tabRow.tabId)
                }
            }
        }

        onCanceled: {
            if (dragging) {
                dragging = false
                tabRow.dragEnded(-1, -1)
            }
        }
    }

    // Standard single favicon (16x16 logical, 32x32 HiDPI sourceSize, dimmed when frozen/unloaded)
    Item {
        id: faviconSlot
        visible: !tabRow.isStack
        x: tabRow.faviconX
        width: Theme.favicon
        height: Theme.favicon
        anchors.verticalCenter: parent.verticalCenter
        opacity: !tabRow.isLoaded ? 0.55 : (tabRow.isFrozen ? 0.78 : (tabRow.archiveSoon ? 0.60 : 1.0))

        Behavior on opacity {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        Image {
            id: faviconImage
            anchors.fill: parent
            source: tabRow.faviconSource
            asynchronous: true
            cache: true
            smooth: true
            sourceSize: Qt.size(32, 32)
            fillMode: Image.PreserveAspectFit
            visible: status === Image.Ready
        }

        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusClose - 1
            color: Theme.fillMuted
            visible: faviconImage.status !== Image.Ready

            Text {
                anchors.centerIn: parent
                text: tabRow.isLoading
                    ? "\u2022"
                    : (tabRow.title.length > 0 ? tabRow.title.charAt(0).toUpperCase() : "R")
                color: tabRow.isLoaded ? Theme.textSecondary : Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall - 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        // Quiet frost indicator when tab WebContent is kernel-frozen (RAV-7)
        Rectangle {
            id: frozenDot
            objectName: "tabFrozenDot"
            visible: tabRow.isFrozen
            width: 5
            height: 5
            radius: 2.5
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: -1
            anchors.bottomMargin: -1
            color: Theme.tabFrozenDot
            opacity: 0.65
        }
    }

    // Stacked Pinned overlapping favicon cluster (up to 3 favicons overlapping by 6px with 1.5px glass border, §3.5)
    Item {
        id: stackFaviconCluster
        objectName: "stackedPinnedFavicons"
        visible: tabRow.isStack
        x: tabRow.faviconX
        width: tabRow.stackClusterWidth
        height: Theme.favicon + 3
        anchors.verticalCenter: parent.verticalCenter

        Repeater {
            model: tabRow.isStack ? Math.min(3, Math.max(2, tabRow.stackFavicons ? tabRow.stackFavicons.length : 2)) : 0

            delegate: Rectangle {
                id: clusterChip
                required property int index
                readonly property string src: (tabRow.stackFavicons && index < tabRow.stackFavicons.length)
                    ? String(tabRow.stackFavicons[index] || "")
                    : ""

                x: index * 10
                anchors.verticalCenter: parent.verticalCenter
                width: Theme.favicon + 2
                height: Theme.favicon + 2
                radius: 5
                color: tabRow.isActive ? Theme.tabActiveFill : Theme.glass
                border.width: 1.5
                border.color: tabRow.isActive ? Theme.tabActiveBorder : Theme.glass
                z: index

                Image {
                    id: cImg
                    anchors.fill: parent
                    anchors.margins: 1
                    source: clusterChip.src
                    asynchronous: true
                    cache: true
                    smooth: true
                    sourceSize: Qt.size(32, 32)
                    fillMode: Image.PreserveAspectFit
                    visible: status === Image.Ready
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 1
                    radius: 3
                    color: Theme.fillMuted
                    visible: cImg.status !== Image.Ready

                    Text {
                        anchors.centerIn: parent
                        text: String(clusterChip.index + 1)
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }
            }
        }
    }

    // Peek-child "/" prefix (13px / 400 in textTertiary, 8px after favicon, §2.6)
    Text {
        id: peekSlash
        visible: tabRow.isPeek
        x: tabRow.faviconX + tabRow.stackClusterWidth + 8
        anchors.verticalCenter: parent.verticalCenter
        text: "/"
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody
        font.weight: Theme.fontWeightRegular
        font.hintingPreference: Font.PreferNoHinting
    }

    // Single-line title with 24px right-edge alpha fade and zero ellipsis (§2.7)
    FadeText {
        id: titleFade
        x: tabRow.isPeek
            ? Math.round(peekSlash.x + peekSlash.implicitWidth + 5)
            : Math.round(tabRow.faviconX + tabRow.stackClusterWidth + Theme.iconTextGap)
        width: Math.max(0, tabRow.width - x - Theme.rowPadL - tabRow.pillRightInset)
        height: parent.height
        rightInset: tabRow.trailingInset
        text: tabRow.title.length > 0 ? tabRow.title : qsTr("New Tab")
        color: tabRow.isActive
            ? (tabRow.isLoaded ? Theme.textActive : Theme.textSecondary)
            : (!tabRow.isLoaded
                ? Theme.inkA(Theme.dark ? 0.50 : 0.48)
                : (tabRow.archiveSoon
                    ? Theme.inkA(0.55)
                    : (tabRow.isPinned ? Theme.textPrimary : Theme.textRow)))
        fontPixelSize: Theme.fontBody
        fontWeight: Theme.fontWeightMedium
    }

    // Stacked Pinned count chip ("N", 11px / 600, ink α0.45, inset 8 from right, swaps to close on hover, §3.5)
    Text {
        id: stackCountChip
        objectName: "stackedPinnedCountChip"
        visible: tabRow.showStackChip
        anchors.right: parent.right
        anchors.rightMargin: tabRow.pillRightInset + 8
        anchors.verticalCenter: parent.verticalCenter
        text: String(tabRow.stackCount)
        color: Theme.inkA(0.45)
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.weight: Theme.fontWeightSemiBold
        font.hintingPreference: Font.PreferNoHinting
    }

    // Audio / mute indicator button (12px speaker glyph, §2.7)
    Rectangle {
        id: audioBtn
        objectName: "tabAudioButton"
        visible: tabRow.showAudio
        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        radius: Theme.radiusClose
        anchors.right: parent.right
        anchors.rightMargin: tabRow.pillRightInset + (tabRow.showClose ? (Theme.closeBtnInset + Theme.closeBtnSize + 2) : Theme.closeBtnInset)
        anchors.verticalCenter: parent.verticalCenter
        color: audioMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

        Behavior on anchors.rightMargin {
            NumberAnimation {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        Shape {
            anchors.centerIn: parent
            width: 12
            height: 12

            ShapePath {
                strokeWidth: 1.3
                strokeColor: audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.55)
                fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin
                capStyle: ShapePath.RoundCap
                startX: 1.5; startY: 4.5
                PathLine { x: 3.8; y: 4.5 }
                PathLine { x: 6.5; y: 2.2 }
                PathLine { x: 6.5; y: 9.8 }
                PathLine { x: 3.8; y: 7.5 }
                PathLine { x: 1.5; y: 7.5 }
                PathLine { x: 1.5; y: 4.5 }
            }

            ShapePath {
                strokeWidth: 1.3
                strokeColor: tabRow.isMuted
                    ? "transparent"
                    : (audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.55))
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 8.8; startY: 3.8
                PathQuad { x: 8.8; y: 8.2; controlX: 10.6; controlY: 6.0 }
            }

            ShapePath {
                strokeWidth: 1.4
                strokeColor: tabRow.isMuted
                    ? (audioMouse.containsMouse ? Theme.inkA(0.90) : Theme.inkA(0.65))
                    : "transparent"
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 1.5; startY: 1.5
                PathLine { x: 10.5; y: 10.5 }
            }
        }

        MouseArea {
            id: audioMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: tabRow.toggleMuteRequested(tabRow.tabId)
        }
    }

    // Hover-only trailing action button: crisp 22x22 circular target with 14px stroked vector "–" (Unload) -> "×" (Close) (RAV-32)
    Rectangle {
        id: closeBtn
        objectName: "tabCloseButton"
        readonly property string actionKind: tabRow.unloadActionActive ? "unload" : "close"

        width: Theme.closeBtnSize
        height: Theme.closeBtnSize
        radius: width / 2
        anchors.right: parent.right
        anchors.rightMargin: tabRow.pillRightInset + Theme.closeBtnInset
        anchors.verticalCenter: parent.verticalCenter
        color: closeMouse.containsMouse ? Theme.inkA(0.14) : "transparent"
        opacity: (tabRow.showClose && !tabRow.showStackChip) ? 1.0 : 0.0
        visible: opacity > 0.001
        scale: closeMouse.pressed ? Motion.pressScaleIcon : 1.0

        Behavior on opacity {
            enabled: Motion.scale > 0.0
            OpacityAnimator {
                duration: tabRow.showClose ? Motion.hoverInMs : Motion.hoverOutMs
                easing.type: Easing.OutCubic
            }
        }

        Behavior on scale {
            enabled: Motion.scale > 0.0
            ScaleAnimator {
                duration: closeMouse.pressed ? Motion.pressDown : Motion.pressUp
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        ToolTip.visible: closeMouse.containsMouse
        ToolTip.delay: 450
        ToolTip.text: tabRow.unloadActionActive
            ? qsTr("Unload tab")
            : (tabRow.isStack ? qsTr("Close stack") : qsTr("Close tab"))

        Shape {
            id: actionGlyph
            objectName: "tabActionGlyph"
            readonly property string text: tabRow.unloadActionActive ? "\u2013" : "\u00D7"
            readonly property color strokeCol: closeMouse.containsMouse ? Theme.inkA(0.95) : Theme.inkA(0.72)

            anchors.centerIn: parent
            width: 14
            height: 14

            // Unload ("–") clean rounded horizontal stroke
            ShapePath {
                strokeWidth: 1.9
                strokeColor: tabRow.unloadActionActive ? actionGlyph.strokeCol : "transparent"
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 2.5; startY: 7.0
                PathLine { x: 11.5; y: 7.0 }
            }

            // Close ("×") crisp diagonal strokes
            ShapePath {
                strokeWidth: 1.85
                strokeColor: tabRow.unloadActionActive ? "transparent" : actionGlyph.strokeCol
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 3.1; startY: 3.1
                PathLine { x: 10.9; y: 10.9 }
            }
            ShapePath {
                strokeWidth: 1.85
                strokeColor: tabRow.unloadActionActive ? "transparent" : actionGlyph.strokeCol
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                startX: 10.9; startY: 3.1
                PathLine { x: 3.1; y: 10.9 }
            }
        }

        MouseArea {
            id: closeMouse
            objectName: "tabCloseMouse_" + tabRow.tabId
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: function(mouse) {
                if (tabRow.isStack) {
                    tabRow.closeStackRequested(tabRow.stackId)
                } else if (tabRow.unloadActionActive && !(mouse.modifiers & Qt.ShiftModifier)) {
                    tabRow.unloadRequested(tabRow.tabId)
                } else {
                    tabRow.closeRequested(tabRow.tabId)
                }
            }
        }
    }
}
