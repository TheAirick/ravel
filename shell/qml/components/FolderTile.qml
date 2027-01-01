import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "SplitReorder.js" as SplitReorder

// Folder Tile Grid cell: Essentials-style tile inside a sidebar folder (RAV-43 §3.3, §4.2–§4.4, §5).
Item {
    id: tile

    property int slotIndex: 0
    // The folder's row is in SidebarList's pool (RAV-53 step 0): mouse areas off, a held press lets go.
    property bool pooled: false
    property string kind: "tab" // "tab" | "split"
    property string rowKey: ""
    property int tabId: -1
    property string groupId: ""
    property string folderName: ""
    property string title: ""
    property string url: ""
    property string faviconSource: ""
    property bool isActive: false
    property bool isLoaded: true
    // RAV-56: SidebarListModel's canUnload; false for a tab that can never be unloaded (Settings).
    property bool canUnload: true
    property bool isLoading: false
    property string lifecycleState: "awake"
    property bool agentActive: false
    property var sharing: null
    readonly property var shareInfo: sharing && !pooled && !isStack ? sharing.tab(tabId) : null
    readonly property bool shareAlert: !!(shareInfo && !shareInfo.folderCollapsed && sharing && sharing.attention(shareInfo))
    property bool agentPaused: false
    property bool agentTakenOver: false
    property bool isAudible: false
    property bool isMuted: false
    property bool isPinned: false
    property bool isPeek: false
    property bool recentlySpawned: false
    property bool isStack: false
    property string stackId: ""
    property string stackName: ""
    property int stackCount: 0
    property var stackFavicons: []
    property string splitGroupId: ""
    property var splitPanes: []
    property real archiveSoonFraction: 0.0
    property int archiveMinutesRemaining: -1
    property color groupColor: "transparent"

    // Hover card & grid coordination properties (RAV-40 duck type + RAV-43)
    property string tileLineKey: ""
    property bool stackOpen: false
    property bool dropTargetActive: false
    property bool splitDropTargetActive: false
    property bool splitDropInsertLeft: false
    property bool isBeingDragged: false
    // RAV-53: dragged over its grid, the tile's place is the grid's ghost slot, so it isn't drawn.
    property bool liftedOut: false
    property bool suppressHoverHighlight: false
    // #if RAVEL_BUILD_TESTS
    property bool forceHoverForTesting: false
    // #endif
    property bool animateEntrance: false
    property int entranceDelayMs: 0
    // The list's record of what is held down (RAV-263).
    property HeldClick heldClick: null

    // RAV-263: sent when the button is let go, never on the press: a press may become a drag, and a
    // dragged tab must not open.
    signal activateRequested(int tabId)
    signal activateStackRequested(string stackId)
    signal openStackRequested(string stackId, string stackName, Item anchorTile)
    signal closeStackRequested()
    signal closeTabRequested(int tabId)
    signal unloadTabRequested(int tabId)
    signal closeAllStackRequested(string stackId)
    signal toggleMuteRequested(int tabId)
    signal contextMenuRequested(real localX, real localY, Item anchorTile)
    signal splitContextMenuRequested(string splitGroupId, int paneTabId, int paneIndex, real localX, real localY, Item anchorTile)
    signal dragStarted(int tabId, bool isPinned, bool isStack, string stackId, string title, string faviconSource, real globalX, real globalY)
    signal splitDragStarted(string splitGroupId, int leadTabId, bool isPinned, string title, string faviconSource, real globalX, real globalY)
    signal dragMoved(real globalX, real globalY)
    signal dragEnded(real globalX, real globalY)
    signal hoverStateChanged(bool hovered)
    signal pressedForHoverCard()

    readonly property bool isHovered:
    // #if RAVEL_BUILD_TESTS
        forceHoverForTesting ||
    // #endif
        tileHover.hovered
        || closeMouse.containsMouse
        || audioMouse.containsMouse
        || badgeMouse.containsMouse
    // Alias for TabHoverPopover's cardHover.onHoveredChanged check (RAV-40 parity)
    readonly property bool rowHovered: isHovered
    readonly property bool archiveSoon: archiveSoonFraction > 0.01 && !isPinned && !isActive
    readonly property bool isSplit: kind === "split" && splitPanes && splitPanes.length >= 2
    readonly property bool showStackSideBySide: isStack && !isLoaded
    readonly property bool showStackBadge: isStack && isLoaded
    readonly property bool showSplitSideBySide: isSplit && width >= 52
    readonly property bool showSplitMicroBadge: isSplit && width < 52 && !SplitReorder.isStacked(splitPanes)
    readonly property bool hasGroupColor: groupColor !== undefined
        && groupColor.a > 0.01
        && !Qt.colorEqual(groupColor, "#000000")
    readonly property color tileBaseColor: hasGroupColor ? groupColor : Theme.workspaceAccent
    readonly property color surfaceFill: Theme.withA(tileBaseColor, Theme.dark ? 0.22 : 0.16)
    readonly property color surfaceRing: Theme.withA(tileBaseColor, 0.92)
    readonly property bool unloadActionActive: !isStack && !isSplit && isLoaded && canUnload
        && RavelConfig.closeButtonBehavior === "unload-then-close"
    readonly property bool showCloseButton: isHovered
        && !isPeek
        && !isSplit
        && !suppressHoverHighlight
        && !isBeingDragged
        && width >= Theme.folderTileMinW
    readonly property bool showAudioAny: isAudible || isMuted
    readonly property bool showAudioButton: showAudioAny
        && isHovered
        && !isPeek
        && !suppressHoverHighlight
        && !isBeingDragged
    readonly property bool showAudioDot: showAudioAny && !showAudioButton

    readonly property var splitFaviconList: {
        if (!isSplit)
            return []
        var list = []
        for (var i = 0; i < splitPanes.length; ++i)
            list.push(String(splitPanes[i].faviconSource || ""))
        return list
    }
    readonly property var splitActiveList: {
        if (!isSplit)
            return []
        var list = []
        for (var i = 0; i < splitPanes.length; ++i)
            list.push(Boolean(splitPanes[i].isActive))
        return list
    }

    // The page of a split tile under a point, on the tile's map of the split.
    function paneIndexAt(mx, my) {
        if (!isSplit)
            return 0
        var cells = SplitReorder.layout(SplitReorder.evenPanes(splitPanes), width, height, 0)
        return Math.max(0, cells.ids.indexOf(SplitReorder.pageAt(cells, mx, my)))
    }

    function triggerLandingGlow() {
        if (Motion.scale <= 0.0)
            return
        landingGlowAnim.restart()
        landingPopAnim.restart()
    }

    activeFocusOnTab: !pooled
    Accessible.role: Accessible.Button
    Accessible.name: title.length > 0 ? title : RavelConfig.displayHostForUrl(url)
    Accessible.description: [folderName.length > 0 ? qsTr("In folder %1").arg(folderName) : "",
        sharing && shareInfo ? sharing.description(shareInfo) : ""].filter(Boolean).join(" · ")
    Keys.onRightPressed: if (sharing && shareInfo && (shareInfo.shared || shareAlert || shareInfo.working
        || (shareInfo.agentMode && shareInfo.agentMode.agentManaged))) sharing.show(tile, true)

    // RAV-53 item 8: hidden while a TravelGhost flies to this tile (fades in under Reduced).
    property int travelHiddenTabId: -1
    property real travelReveal: 1.0
    readonly property real travelOpacity: (travelHiddenTabId >= 0 && travelHiddenTabId === tabId) ? travelReveal : 1.0
    opacity: liftedOut ? 0.0 : (isBeingDragged ? 0.35 : 1.0) * travelOpacity

    // RAV-53 item 2: held down with the left button, not dragging.
    readonly property bool pressVisual: tileMouse.pressed && (tileMouse.pressedButtons & Qt.LeftButton) && !tileMouse.dragging
    readonly property bool holdingDrag: tileMouse.dragging

    onPooledChanged: {
        if (pooled && pressVisual && tile.heldClick)
            tile.heldClick.rowGone()
    }
    PressSpring {
        id: tilePressSpring
        target: tile
        pressed: tile.pressVisual
        pressedScale: Motion.pressScaleControl
    }
    // RAV-53: dropped into its grid's slot, the tile lets go from the drag's lift on the release spring.
    function landFromDrag() {
        tilePressSpring.land(Motion.dragLiftScale)
    }

    onIsHoveredChanged: tile.hoverStateChanged(isHovered)
    onRecentlySpawnedChanged: {
        if (recentlySpawned)
            triggerLandingGlow()
    }

    Component.onCompleted: {
        if (animateEntrance && Motion.scale > 0.0) {
            entranceHost.opacity = 0.0
            entranceHost.scale = 0.92
            entranceAnim.restart()
        }
        if (recentlySpawned)
            triggerLandingGlow()
    }

    Component.onDestruction: {
        if (tileMouse.dragging) {
            tileMouse.dragging = false
            tile.dragEnded(-1, -1)
        }
        if (pressVisual && tile.heldClick)
            tile.heldClick.rowGone()
        if (isHovered)
            tile.hoverStateChanged(false)
    }

    // The left click's action, for what was pressed (HeldClick.take).
    function click(pressed) {
        if (pressed.stackId.length === 0)
            tile.activateRequested(pressed.tabId)
        else if (tile.stackId === pressed.stackId && tile.stackOpen)
            tile.closeStackRequested()
        else if (tile.stackId === pressed.stackId && tile.isActive)
            tile.openStackRequested(tile.stackId, tile.stackName, tile)
        else
            tile.activateStackRequested(pressed.stackId)
    }

    Keys.onPressed: function(event) {
        if (tile.isStack && (event.key === Qt.Key_Space || event.key === Qt.Key_Down)) {
            tile.openStackRequested(tile.stackId, tile.stackName, tile)
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            tile.click({ tabId: tile.tabId, stackId: tile.isStack ? tile.stackId : "" })
            event.accepted = true
        }
    }

    // Staggered entrance animation (render-thread animators on entranceHost, §5.1 & §5.3)
    SequentialAnimation {
        id: entranceAnim
        PauseAnimation { duration: tile.entranceDelayMs }
        ParallelAnimation {
            OpacityAnimator {
                target: entranceHost
                from: 0.0
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
            ScaleAnimator {
                target: entranceHost
                from: 0.92
                to: 1.0
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
    }

    // Smart middle-click spawn landing pop (§3.3)
    SequentialAnimation {
        id: landingPopAnim
        ScaleAnimator {
            target: entranceHost
            from: 1.0
            to: 1.03
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }
        ScaleAnimator {
            target: entranceHost
            from: 1.03
            to: 1.0
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    Item {
        id: entranceHost
        anchors.fill: parent

        // Outer 2px accent drop ring sitting in the gap (pinned-stack dwell, §3.3)
        Rectangle {
            id: dropRing
            objectName: "folderTileDropRing"
            x: -2
            y: -2
            width: parent.width + 4
            height: parent.height + 4
            radius: Theme.folderTileRadius + 2
            color: Theme.withA(Theme.workspaceAccent, 0.14)
            border.width: 2
            border.color: Theme.workspaceAccent
            opacity: tile.dropTargetActive ? 1.0 : 0.0
            visible: opacity > 0.001

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        // Split-drop left/right half highlight (§3.3 & §4.5)
        Item {
            id: splitDropHalf
            objectName: "folderTileSplitDropHalf"
            visible: tile.splitDropTargetActive
            x: tile.splitDropInsertLeft ? 0 : Math.floor(parent.width * 0.5)
            y: 0
            width: Math.ceil(parent.width * 0.5)
            height: parent.height
            z: 2

            Rectangle {
                anchors.fill: parent
                radius: Theme.folderTileRadius
                color: Theme.withA(Theme.workspaceAccent, 0.16)
            }

            Rectangle {
                width: 1.5
                height: Math.max(8, parent.height - 4)
                y: 2
                x: tile.splitDropInsertLeft ? 0 : (parent.width - width)
                radius: 1
                color: Theme.workspaceAccent
            }
        }

        // Translucent frosted jewel-ring SDF surface (folder colour uniform glow palette, §3.3)
        TileSurface {
            id: tileSurface
            objectName: "tileSurface"
            anchors.fill: parent
            radius: Theme.folderTileRadius
            ringWidth: 2.0
            active: tile.isActive
            glowEnabled: RavelConfig.essentialGlow !== "none"
            hovered: tile.isHovered && !tile.suppressHoverHighlight
            pressed: tile.pressVisual
            stackOpen: tile.stackOpen
            opacity: tile.isPeek ? 0.92 : 1.0
            fillA: tile.surfaceFill
            ringA: tile.surfaceRing
            ringB: tile.surfaceRing
            ringTL: tile.surfaceRing
            ringTR: tile.surfaceRing
            ringBR: tile.surfaceRing
            ringBL: tile.surfaceRing
        }

        SharingWash {
            anchors.fill: parent
            info: tile.shareInfo && !tile.shareInfo.folderCollapsed ? tile.shareInfo : null
            tint: tile.tileBaseColor
        }

        // Smart-spawn landing accent fade (§3.3)
        Rectangle {
            id: landingGlow
            anchors.fill: parent
            radius: Theme.folderTileRadius
            color: Theme.withA(Theme.workspaceAccent, 0.22)
            opacity: 0.0
            visible: opacity > 0.001

            SequentialAnimation {
                id: landingGlowAnim
                PropertyAction { target: landingGlow; property: "opacity"; value: 1.0 }
                OpacityAnimator {
                    target: landingGlow
                    from: 1.0
                    to: 0.0
                    duration: Motion.ms(600)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        // Keyboard-only focus ring (§3.3)
        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: Theme.folderTileRadius - 1
            color: "transparent"
            border.width: 2
            border.color: Theme.focusRing
            visible: tile.activeFocus
                && (tile.focusReason === Qt.TabFocusReason || tile.focusReason === Qt.BacktabFocusReason)
        }

        HoverHandler {
            id: tileHover
            enabled: !tile.pooled
        }

        MouseArea {
            id: tileMouse
            // Off while the row waits in the list's pool (RAV-53 step 0): a pooled row stays in the scene
            // and must not catch presses. A press it already held keeps its grab, so the handlers ignore
            // it too: letting go after a Space switch must not click whatever tab the row showed.
            enabled: !tile.pooled || dragging
            objectName: "folderTileMouse_" + tile.tabId
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
            preventStealing: true
            cursorShape: Qt.PointingHandCursor
            property bool dragging: false

            onPressed: function(mouse) {
                if (tile.pooled && !dragging)
                    return
                tile.pressedForHoverCard()
                if (mouse.button !== Qt.LeftButton)
                    return
                dragging = false
                // A split tile opens the pane that was pressed.
                if (tile.heldClick)
                    tile.heldClick.begin(tile, mouse.x, mouse.y,
                        tile.isSplit ? Number(tile.splitPanes[tile.paneIndexAt(mouse.x, mouse.y)].tabId) : tile.tabId,
                        tile.isStack && !tile.isSplit ? tile.stackId : "")
            }

            onPositionChanged: function(mouse) {
                if (tile.pooled && !dragging)
                    return
                if (!(mouse.buttons & Qt.LeftButton))
                    return
                var at = tile.mapToGlobal(mouse.x, mouse.y)
                if (!dragging && tile.heldClick && tile.heldClick.isDrag(at)) {
                    dragging = true
                    tile.heldClick.dragging = true
                    if (tile.isSplit) {
                        // Over the pages it is the pressed page that is dragged (RAV-309).
                        var held = tile.splitPanes.find(function(pane) { return Number(pane.tabId) === tile.heldClick.pressedTabId })
                            || tile.splitPanes[0]
                        tile.splitDragStarted(
                            tile.splitGroupId,
                            Number(held.tabId),
                            tile.isPinned,
                            String(held.title || tile.title),
                            String(held.faviconSource || ""),
                            at.x,
                            at.y)
                    } else {
                        tile.dragStarted(
                            tile.tabId,
                            tile.isPinned,
                            tile.isStack,
                            tile.stackId,
                            tile.isStack ? tile.stackName : tile.title,
                            tile.faviconSource,
                            at.x,
                            at.y)
                    }
                } else if (dragging) {
                    tile.dragMoved(at.x, at.y)
                }
            }

            onReleased: function(mouse) {
                if (tile.pooled && !dragging)
                    return
                var at = tile.mapToGlobal(mouse.x, mouse.y)
                if (dragging) {
                    dragging = false
                    var slipped = tile.heldClick ? tile.heldClick.take(at) : null
                    // isBeingDragged is false once Escape ended the drag: then nothing happens here.
                    if (!tile.pooled && tile.isBeingDragged && slipped) {
                        tile.dragEnded(-1, -1)
                        tile.click(slipped)
                        return
                    }
                    tile.dragEnded(at.x, at.y)
                    return
                }
                if (mouse.button === Qt.MiddleButton) {
                    if (tile.isStack) {
                        tile.closeAllStackRequested(tile.stackId)
                    } else if (tile.isSplit) {
                        var mIdx = tile.paneIndexAt(mouse.x, mouse.y)
                        tile.closeTabRequested(Number(tile.splitPanes[mIdx].tabId))
                    } else {
                        tile.closeTabRequested(tile.tabId)
                    }
                    return
                }
                if (mouse.button === Qt.RightButton) {
                    if (tile.isSplit) {
                        var rIdx = tile.paneIndexAt(mouse.x, mouse.y)
                        tile.splitContextMenuRequested(
                            tile.splitGroupId,
                            Number(tile.splitPanes[rIdx].tabId),
                            rIdx,
                            mouse.x,
                            mouse.y,
                            tile)
                    } else {
                        tile.contextMenuRequested(mouse.x, mouse.y, tile)
                    }
                    return
                }
                if (mouse.button !== Qt.LeftButton)
                    return
                // Letting go somewhere else cancels the click (the visual press springs back).
                var target = tile.heldClick ? tile.heldClick.take(at) : null
                if (target)
                    tile.click(target)
            }

            onCanceled: {
                if (dragging) {
                    dragging = false
                    tile.dragEnded(-1, -1)
                } else if (tile.heldClick) {
                    tile.heldClick.rowGone()
                }
            }
        }

        // Centered single 16x16 favicon block (plain tab, loaded stack, or narrow split, §3.3)
        Item {
            id: faviconBlock
            CaptureBadge {
                tabId: tile.tabId
                anchors.bottom: parent.bottom
                anchors.right: parent.right
            }
            objectName: "folderTileFaviconBlock"
            visible: !tile.showStackSideBySide && !tile.showSplitSideBySide && !splitMap.visible
            width: Theme.favicon
            height: Theme.favicon
            anchors.centerIn: parent
            opacity: !tile.isLoaded ? 0.55 : (tile.archiveSoon ? 0.60 : 1.0)

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: Motion.quick
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.emilEaseOut
                }
            }

            TileFavicon {
                id: tileFavicon
                anchors.fill: parent
                faviconSource: tile.faviconSource
                title: tile.title
                url: tile.url
                isActive: tile.isActive
                isLoading: tile.isLoading
                monogramFromHost: true
            }


            // Assistant dot (6px top-right, only when automationEnabled && agentActive, §3.3)
            Rectangle {
                id: agentDot
                objectName: "folderTileAgentDot_" + tile.tabId
                visible: !!(tile.shareInfo && !tile.shareInfo.folderCollapsed && (tile.shareAlert || tile.shareInfo.shared
                    || ((tile.agentActive || tile.shareInfo.working) && !tile.shareInfo.excluded && !tile.shareInfo.paused)))
                width: Theme.sharingDot
                height: width
                radius: width / 2
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.rightMargin: -Theme.glassPad / 2
                anchors.topMargin: -Theme.glassPad / 2
                color: tile.shareAlert ? Theme.agentAttention : Theme.sharingViolet
                opacity: (!tile.shareAlert && (tile.shareInfo ? Boolean(tile.shareInfo.paused) : tile.agentPaused)) ? 0.50 : 0.95
                Rectangle {
                    visible: parent.visible && !!(tile.shareAlert || tile.shareInfo && tile.shareInfo.working)
                    anchors.fill: parent
                    anchors.margins: -Theme.glassPad / 2
                    radius: width / 2
                    color: Theme.withA(parent.color, 0.18)
                }
            }
        }

        // Unloaded Stack side-by-side favicons (§3.3)
        TileStackFavicons {
            id: unloadedStackRow
            visible: tile.showStackSideBySide
            anchors.fill: parent
            favicons: tile.stackFavicons
            memberCount: Math.max(2, tile.stackCount)
            divider: false
            pitchMin2: 22
            pitchMax2: 30
            pitchMin3: 18
            pitchMax3: 24
            opacity: 0.55
        }

        // Split tile side-by-side pane favicons with 1x12 hairline divider (§3.3)
        TileStackFavicons {
            id: splitFaviconRow
            visible: tile.showSplitSideBySide && !splitMap.visible
            anchors.fill: parent
            favicons: tile.splitFaviconList
            activeStates: tile.splitActiveList
            memberCount: Math.max(2, tile.splitPanes ? tile.splitPanes.length : 2)
            divider: true
            pitchMin2: 22
            pitchMax2: 30
            pitchMin3: 18
            pitchMax3: 24
            opacity: !tile.isLoaded ? 0.55 : 1.0
        }

        SplitTileMap {
            id: splitMap
            objectName: "folderTileSplitMap"
            visible: tile.isSplit && SplitReorder.isStacked(tile.splitPanes)
            anchors.fill: parent
            panes: visible ? tile.splitPanes : []
            opacity: !tile.isLoaded ? 0.55 : 1.0
        }

        Row {
            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            visible: tile.isSplit
            Repeater {
                model: tile.isSplit ? tile.splitPanes : []
                CaptureBadge { tabId: Number(modelData.tabId) }
            }
        }

        // Loaded Stack corner badge (20x20 hit zone, MicroFolderGlyph anchored right 6 / bottom 5, §3.3)
        Item {
            id: stackBadgeZone
            objectName: "folderTileStackBadge"
            visible: tile.showStackBadge
            width: 20
            height: 20
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            z: 5

            MicroFolderGlyph {
                anchors.right: parent.right
                anchors.rightMargin: 6
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 5
                color: badgeMouse.containsMouse ? Theme.iconPrimary : Theme.iconSecondary
            }

            MouseArea {
                id: badgeMouse
                enabled: !tile.pooled
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (tile.pooled)
                        return
                    tile.openStackRequested(tile.stackId, tile.stackName, tile)
                }
            }
        }

        // Narrow Split tile micro badge (10x8 MicroSplitGlyph bottom-right, §3.3)
        MicroSplitGlyph {
            id: splitMicroBadge
            objectName: "folderTileSplitBadge"
            visible: tile.showSplitMicroBadge
            anchors.right: parent.right
            anchors.rightMargin: 5
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 4
            color: Theme.iconSecondary
            z: 5
        }

        // Audio indicator at rest: 6px filled accent dot (playing) or hollow 1.25px muted ring (muted) (§3.3)
        Rectangle {
            id: audioDot
            objectName: "folderTileAudioDot"
            x: Theme.folderTileCornerInset + 2
            y: Theme.folderTileCornerInset + 2
            width: 6
            height: 6
            radius: 3
            color: tile.isMuted ? "transparent" : Theme.withA(Theme.workspaceAccent, 0.95)
            border.width: tile.isMuted ? 1.25 : 0
            border.color: tile.isMuted ? Theme.iconMuted : "transparent"
            opacity: tile.showAudioDot ? 1.0 : 0.0
            visible: opacity > 0.001
            z: 6

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: tile.showAudioDot ? Motion.iconFadeIn : Motion.iconFadeOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }
        }

        // Audio indicator on hover: 16x16 mute toggle button with 12px sound / sound-muted icon (§3.3)
        Rectangle {
            id: audioBtn
            objectName: "folderTileAudioButton"
            x: Theme.folderTileCornerInset
            y: Theme.folderTileCornerInset
            width: 16
            height: 16
            radius: 8
            color: audioMouse.containsMouse
                ? Theme.inkA(0.14)
                : Theme.inkA(Theme.dark ? 0.10 : 0.08)
            opacity: tile.showAudioButton ? 1.0 : 0.0
            visible: opacity > 0.001
            z: 6

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: tile.showAudioButton ? Motion.iconFadeIn : Motion.iconFadeOut
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            WonderIcon {
                anchors.centerIn: parent
                name: tile.isMuted ? "sound-muted" : "sound"
                opticalSize: 12
                color: audioMouse.containsMouse ? Theme.inkA(0.95) : Theme.inkA(0.76)
            }

            MouseArea {
                id: audioMouse
                enabled: !tile.pooled
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (tile.pooled)
                        return
                    tile.toggleMuteRequested(tile.tabId)
                }
            }
        }

        // Hover close/unload micro button (18x18 circle at top-right, §3.3)
        Rectangle {
            id: closeBtn
            objectName: "folderTileCloseButton"
            x: tile.width - Theme.folderTileCloseSize - Theme.folderTileCornerInset
            y: Theme.folderTileCornerInset
            width: Theme.folderTileCloseSize
            height: Theme.folderTileCloseSize
            radius: width / 2
            color: closeMouse.containsMouse
                ? Theme.inkA(0.14)
                : Theme.inkA(Theme.dark ? 0.10 : 0.08)
            opacity: tile.showCloseButton ? 1.0 : 0.0
            visible: opacity > 0.001
            scale: closeMouse.pressed ? Motion.pressScaleIcon : 1.0
            z: 6

            Behavior on opacity {
                enabled: Motion.scale > 0.0
                OpacityAnimator {
                    duration: tile.showCloseButton ? Motion.hoverInMs : Motion.hoverOutMs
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
            ToolTip.text: tile.unloadActionActive
                ? qsTr("Unload tab")
                : (tile.isStack ? qsTr("Close stack") : qsTr("Close tab"))

            AnimatedCloseIcon {
                anchors.centerIn: parent
                opticalSize: 12
                mode: tile.unloadActionActive ? "minus" : "close"
                color: closeMouse.containsMouse ? Theme.inkA(0.95) : Theme.inkA(0.72)
                hovered: closeMouse.containsMouse
                pressed: closeMouse.pressed
            }

            MouseArea {
                id: closeMouse
                enabled: !tile.pooled
                objectName: "folderTileCloseMouse_" + tile.tabId
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: function(mouse) {
                    if (tile.pooled)
                        return
                    if (tile.isStack) {
                        tile.closeAllStackRequested(tile.stackId)
                    } else if (tile.unloadActionActive && !(mouse.modifiers & Qt.ShiftModifier)) {
                        tile.unloadTabRequested(tile.tabId)
                    } else {
                        tile.closeTabRequested(tile.tabId)
                    }
                }
            }
        }

        // Loading hairline (12x2 rounded bar centered at y = tileH - 4, §3.3 & §5.4)
        Rectangle {
            id: loadingHairline
            objectName: "folderTileLoadingHairline"
            visible: tile.isLoading
            width: 12
            height: 2
            radius: 1
            anchors.horizontalCenter: parent.horizontalCenter
            y: tile.height - 4
            color: Theme.withA(Theme.workspaceAccent, 0.7)
            opacity: 0.7

            SequentialAnimation {
                id: loadingPulse
                loops: Animation.Infinite
                running: tile.isLoading && !Motion.reducedMotion
                onStopped: loadingHairline.opacity = 0.7
                OpacityAnimator {
                    target: loadingHairline
                    from: 0.35
                    to: 0.90
                    duration: Math.round(Motion.iconLoopPeriod * 0.5)
                    easing.type: Easing.InOutSine
                }
                OpacityAnimator {
                    target: loadingHairline
                    from: 0.90
                    to: 0.35
                    duration: Math.round(Motion.iconLoopPeriod * 0.5)
                    easing.type: Easing.InOutSine
                }
            }
        }
    }
}
