import QtQuick
import QtQuick.Controls
import QtQuick.Shapes
import Ravel.Shell

// Single rounded capsule row showing 2–3 split-view mini-tabs side-by-side (RAV-29, RAV-32).
Item {
    id: splitRow

    property var tabManager: null
    property string rowKey: ""
    property string splitGroupId: ""
    property var splitPanes: []
    property int depth: 0
    property bool isActive: false
    property bool isPinned: false
    property bool isPeek: false
    property string groupId: ""
    property bool splitDropTargetActive: false
    property bool isBeingDragged: false
    property real dragDisplacementY: 0.0
    property bool suppressHoverHighlight: false
    property bool forceHoverForTesting: false
    // Intra-capsule horizontal drag-to-swap state (RAV-29)
    property int intraDragPaneIndex: -1
    property int intraDragTargetIndex: -1
    property real intraDragOffsetX: 0.0

    signal activatePaneRequested(int tabId)
    signal unloadPaneRequested(int tabId)
    signal closePaneRequested(int tabId)
    signal contextMenuRequested(string splitGroupId, int paneTabId, int paneIndex, real localX, real localY, Item anchorItem)
    signal dragStarted(string splitGroupId, int leadTabId, bool isPinned, string title, string faviconSource, real globalX, real globalY)
    signal dragMoved(real globalX, real globalY)
    signal dragEnded(real globalX, real globalY)
    signal hoverStateChanged(bool hovered)

    readonly property bool isSoftwareRenderer:
        GraphicsInfo.api === GraphicsInfo.Software || GraphicsInfo.api === GraphicsInfo.Unknown
    readonly property int paneCount: splitPanes ? splitPanes.length : 0
    readonly property int pillLeftInset: depth > 0 ? Math.round(14 + (depth - 1) * Theme.indentStep) : 0
    readonly property int pillRightInset: depth > 0 ? 6 : 0
    readonly property real pillX: pillLeftInset
    readonly property real pillWidth: Math.max(0, width - pillLeftInset - pillRightInset)
    readonly property bool rowHovered: forceHoverForTesting || splitRowHover.hovered

    height: isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH
    opacity: isBeingDragged ? 0.35 : 1.0

    transform: Translate {
        y: splitRow.dragDisplacementY
        Behavior on y {
            enabled: Motion.scale > 0.0
            NumberAnimation {
                duration: Motion.folderDisplacementMs
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }
    }

    onRowHoveredChanged: splitRow.hoverStateChanged(rowHovered)
    Component.onDestruction: {
        if (rowHovered)
            splitRow.hoverStateChanged(false)
    }

    HoverHandler {
        id: splitRowHover
    }

    onSplitDropTargetActiveChanged: {
        if (splitDropTargetActive && Motion.scale > 0.0)
            splitDropPopAnim.restart()
    }

    SequentialAnimation {
        id: splitDropPopAnim
        ScaleAnimator {
            target: splitRow
            from: 1.0
            to: 1.03
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.popCurve
        }
        ScaleAnimator {
            target: splitRow
            from: 1.03
            to: 1.0
            duration: Math.max(1, Math.round(Motion.quick * 0.5))
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    // Crisp 1.5px rounded outline when dragging a 3rd tab over a 2-pane SplitTabRow
    Rectangle {
        objectName: "splitRowDropOutline"
        visible: splitRow.splitDropTargetActive
        x: splitRow.pillX - 2
        y: -2
        width: splitRow.pillWidth + 4
        height: splitRow.height + 4
        radius: Theme.radiusRow + 2
        color: Theme.withA(Theme.workspaceAccent, 0.12)
        border.width: 1.5
        border.color: Theme.withA(Theme.workspaceAccent, 0.85)
    }

    // Active split row subtle ambient glow (clean Workspace-accent soft halo, zero dark bleed, RAV-32)
    Item {
        objectName: "splitRowActiveGlow"
        visible: splitRow.isActive
        x: splitRow.pillX
        y: 0
        width: splitRow.pillWidth
        height: splitRow.height
        enabled: false

        SoftShadow {
            anchors.fill: parent
            radius: Theme.radiusRow
            blurSigma: 7.0
            spread: 10.0
            offsetY: 0.0
            shadowColor: Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.20 : 0.16)
            active: splitRow.isActive && !splitRow.isSoftwareRenderer
        }
    }

    // Per-row Ardia velvety hover wake pill for split rows (50ms OutCubic in / 200ms OutCubic out, RAV-32)
    Rectangle {
        id: splitHoverWakePill
        objectName: "splitRowHoverPill"
        readonly property bool activeHover: splitRow.rowHovered
            && !splitRow.isActive
            && !splitRow.suppressHoverHighlight
            && !splitRow.splitDropTargetActive

        x: splitRow.pillX
        y: 0
        width: splitRow.pillWidth
        height: splitRow.height
        radius: Theme.radiusRow
        color: Theme.fillRowHover
        opacity: 0.0
        visible: opacity > 0.001
        enabled: false

        function syncHoverWake() {
            splitHoverWakeAnim.stop()
            var targetOpacity = activeHover ? 1.0 : 0.0
            var dur = activeHover ? Motion.hoverInMs : Motion.hoverOutMs
            if (dur <= 0 || Motion.scale === 0.0) {
                opacity = targetOpacity
                return
            }
            splitHoverWakeAnim.to = targetOpacity
            splitHoverWakeAnim.duration = dur
            splitHoverWakeAnim.restart()
        }

        Component.onCompleted: opacity = activeHover ? 1.0 : 0.0
        onActiveHoverChanged: syncHoverWake()

        NumberAnimation {
            id: splitHoverWakeAnim
            target: splitHoverWakePill
            property: "opacity"
            easing.type: Easing.OutCubic
        }
    }

    // Outer split capsule
    Rectangle {
        id: capsule
        objectName: "splitCapsule_" + splitRow.splitGroupId
        x: splitRow.pillX
        y: 0
        width: splitRow.pillWidth
        height: splitRow.height
        radius: Theme.radiusRow
        color: splitRow.isActive
            ? Theme.splitActiveCapsuleFill
            : Theme.inkA(0.06)
        border.width: 1
        border.color: splitRow.isActive
            ? Qt.tint(Theme.tabActiveBorder, Theme.withA(Theme.workspaceAccent, Theme.dark ? 0.22 : 0.18))
            : Theme.inkA(0.10)

        Row {
            id: pillsRow
            anchors.fill: parent
            anchors.margins: 3
            spacing: 3

            Repeater {
                id: paneRepeater
                model: splitRow.splitPanes

                delegate: Rectangle {
                    id: miniPill

                    required property int index
                    required property var modelData

                    readonly property int paneTabId: Number(modelData.tabId !== undefined ? modelData.tabId : -1)
                    readonly property string paneTitle: String(modelData.title || "")
                    readonly property string paneFavicon: String(modelData.faviconSource || "")
                    readonly property bool paneActive: Boolean(modelData.isActive)
                    readonly property bool paneLoading: Boolean(modelData.isLoading)
                    readonly property bool paneLoaded: modelData.isLoaded !== undefined ? Boolean(modelData.isLoaded) : true
                    readonly property string paneLifecycleState: String(modelData.lifecycleState || "awake")
                    readonly property bool paneFrozen: paneLoaded && paneLifecycleState === "frozen"
                    readonly property bool pillHovered: pillHover.hovered || closeBtnMouse.containsMouse
                    readonly property bool paneUnloadActive: paneLoaded && RavelConfig.closeButtonBehavior === "unload-then-close"
                    readonly property bool showPaneAction: pillHovered || (RavelConfig.showCloseOnActive && paneActive)

                    readonly property bool isIntraDragged: splitRow.intraDragPaneIndex === index
                    readonly property bool isIntraSwapTarget: splitRow.intraDragPaneIndex >= 0
                        && splitRow.intraDragTargetIndex === index
                        && splitRow.intraDragPaneIndex !== index

                    objectName: "splitMiniTab_" + paneTabId
                    z: isIntraDragged ? 5 : 0
                    opacity: isIntraDragged ? 0.90 : 1.0
                    width: {
                        var n = Math.max(1, splitRow.paneCount)
                        var totalGaps = Math.max(0, n - 1) * pillsRow.spacing
                        var baseW = Math.floor((pillsRow.width - totalGaps) / n)
                        if (index === n - 1)
                            return Math.max(20, pillsRow.width - totalGaps - baseW * (n - 1))
                        return Math.max(20, baseW)
                    }
                    height: pillsRow.height
                    radius: Math.max(4, Theme.radiusRow - 2)
                    color: isIntraSwapTarget
                        ? Theme.withA(Theme.workspaceAccent, 0.22)
                        : (paneActive
                            ? Theme.splitActivePaneFill
                            : (pillHovered ? Theme.inkA(0.10) : Theme.inkA(0.06)))
                    border.width: (isIntraSwapTarget || isIntraDragged) ? 1.5 : (paneActive ? 1 : 0)
                    border.color: isIntraSwapTarget
                        ? Theme.withA(Theme.workspaceAccent, 0.85)
                        : (isIntraDragged
                            ? Theme.withA(Theme.workspaceAccent, 0.70)
                            : (paneActive ? Theme.withA(Theme.workspaceAccent, 0.55) : "transparent"))

                    transform: Translate {
                        x: miniPill.isIntraDragged ? Math.round(splitRow.intraDragOffsetX * 0.35) : 0
                    }

                    Behavior on color {
                        ColorAnimation {
                            duration: miniPill.pillHovered ? Motion.hoverInMs : Motion.hoverOutMs
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }

                    HoverHandler {
                        id: pillHover
                    }

                    MouseArea {
                        id: pillMouse
                        objectName: "splitMiniTabMouse_" + miniPill.paneTabId
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
                        preventStealing: true
                        cursorShape: dragMode === "intraSwap" ? Qt.ClosedHandCursor : Qt.PointingHandCursor
                        property real pressX: 0
                        property real pressY: 0
                        property real pressCapsuleX: 0
                        property string dragMode: "none" // "none" | "intraSwap" | "external"

                        function resetIntraSwap() {
                            splitRow.intraDragPaneIndex = -1
                            splitRow.intraDragTargetIndex = -1
                            splitRow.intraDragOffsetX = 0.0
                        }

                        onPressed: function(mouse) {
                            if (mouse.button !== Qt.LeftButton)
                                return
                            pressX = mouse.x
                            pressY = mouse.y
                            pressCapsuleX = miniPill.mapToItem(capsule, mouse.x, mouse.y).x
                            dragMode = "none"
                        }

                        onPositionChanged: function(mouse) {
                            if (!(mouse.buttons & Qt.LeftButton))
                                return
                            var dx = mouse.x - pressX
                            var dy = mouse.y - pressY
                            var dist = Math.hypot(dx, dy)
                            if (dragMode === "none" && dist >= Qt.styleHints.startDragDistance) {
                                // Predominantly horizontal drag inside a multi-pane SplitTabRow swaps pane order;
                                // vertical drag out of the capsule moves/reorders the split row in the sidebar.
                                if (splitRow.paneCount >= 2 && Math.abs(dx) >= Math.abs(dy)) {
                                    dragMode = "intraSwap"
                                    splitRow.intraDragPaneIndex = miniPill.index
                                    splitRow.intraDragTargetIndex = miniPill.index
                                    splitRow.intraDragOffsetX = 0.0
                                } else {
                                    dragMode = "external"
                                    var gStart = miniPill.mapToGlobal(mouse.x, mouse.y)
                                    splitRow.dragStarted(
                                        splitRow.splitGroupId,
                                        miniPill.paneTabId,
                                        splitRow.isPinned,
                                        miniPill.paneTitle,
                                        miniPill.paneFavicon,
                                        gStart.x,
                                        gStart.y)
                                    return
                                }
                            }
                            if (dragMode === "intraSwap") {
                                var pt = miniPill.mapToItem(capsule, mouse.x, mouse.y)
                                if (pt.y < -14 || pt.y > capsule.height + 14) {
                                    // Dragged vertically out of the split capsule -> hand off to sidebar row drag!
                                    resetIntraSwap()
                                    dragMode = "external"
                                    var gHandoff = miniPill.mapToGlobal(mouse.x, mouse.y)
                                    splitRow.dragStarted(
                                        splitRow.splitGroupId,
                                        miniPill.paneTabId,
                                        splitRow.isPinned,
                                        miniPill.paneTitle,
                                        miniPill.paneFavicon,
                                        gHandoff.x,
                                        gHandoff.y)
                                    return
                                }
                                var n = Math.max(1, splitRow.paneCount)
                                var slotW = Math.max(1, pillsRow.width / n)
                                var targetIdx = Math.max(0, Math.min(n - 1, Math.floor((pt.x - 3) / slotW)))
                                splitRow.intraDragTargetIndex = targetIdx
                                splitRow.intraDragOffsetX = Math.max(-pillsRow.width, Math.min(pillsRow.width, pt.x - pressCapsuleX))
                            } else if (dragMode === "external") {
                                var gMove = miniPill.mapToGlobal(mouse.x, mouse.y)
                                splitRow.dragMoved(gMove.x, gMove.y)
                            }
                        }

                        onReleased: function(mouse) {
                            if (dragMode === "intraSwap") {
                                var fromIdx = splitRow.intraDragPaneIndex
                                var toIdx = splitRow.intraDragTargetIndex
                                dragMode = "none"
                                resetIntraSwap()
                                if (fromIdx >= 0 && toIdx >= 0 && fromIdx !== toIdx && splitRow.tabManager)
                                    splitRow.tabManager.swapSplitPanes(splitRow.splitGroupId, fromIdx, toIdx)
                                return
                            }
                            if (dragMode === "external") {
                                dragMode = "none"
                                var gEnd = miniPill.mapToGlobal(mouse.x, mouse.y)
                                splitRow.dragEnded(gEnd.x, gEnd.y)
                                return
                            }
                            if (mouse.button === Qt.MiddleButton) {
                                splitRow.closePaneRequested(miniPill.paneTabId)
                            } else if (mouse.button === Qt.RightButton) {
                                var pt = miniPill.mapToItem(splitRow, mouse.x, mouse.y)
                                splitRow.contextMenuRequested(
                                    splitRow.splitGroupId,
                                    miniPill.paneTabId,
                                    miniPill.index,
                                    pt.x,
                                    pt.y,
                                    splitRow)
                            } else if (mouse.button === Qt.LeftButton) {
                                splitRow.activatePaneRequested(miniPill.paneTabId)
                            }
                        }

                        onCanceled: {
                            if (dragMode === "intraSwap") {
                                dragMode = "none"
                                resetIntraSwap()
                            } else if (dragMode === "external") {
                                dragMode = "none"
                                splitRow.dragEnded(-1, -1)
                            }
                        }
                    }

                    // 14px favicon (Ardia split pane metric, dimmed when pane is frozen/unloaded)
                    Item {
                        id: miniFavicon
                        x: 6
                        width: 14
                        height: 14
                        anchors.verticalCenter: parent.verticalCenter
                        opacity: !miniPill.paneLoaded ? 0.55 : (miniPill.paneFrozen ? 0.78 : 1.0)

                        Image {
                            id: miniFavImg
                            anchors.fill: parent
                            source: miniPill.paneFavicon
                            asynchronous: true
                            cache: true
                            smooth: true
                            sourceSize: Qt.size(28, 28)
                            fillMode: Image.PreserveAspectFit
                            visible: status === Image.Ready
                        }

                        Rectangle {
                            anchors.fill: parent
                            radius: 3
                            color: Theme.fillMuted
                            visible: miniFavImg.status !== Image.Ready

                            Text {
                                anchors.centerIn: parent
                                text: miniPill.paneLoading
                                    ? "\u2022"
                                    : (miniPill.paneTitle.length > 0 ? miniPill.paneTitle.charAt(0).toUpperCase() : "R")
                                color: miniPill.paneLoaded ? Theme.textSecondary : Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: 9
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }

                        Rectangle {
                            visible: miniPill.paneFrozen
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

                    // FadeText title (zero ellipsis!)
                    FadeText {
                        x: 6 + 14 + 6
                        width: Math.max(0, miniPill.width - x - 5)
                        height: parent.height
                        rightInset: miniPill.showPaneAction ? 23 : 0
                        text: miniPill.paneTitle.length > 0 ? miniPill.paneTitle : qsTr("New Tab")
                        color: miniPill.paneActive
                            ? (miniPill.paneLoaded ? Theme.textActive : Theme.textSecondary)
                            : (miniPill.paneLoaded ? Theme.textRow : Theme.inkA(Theme.dark ? 0.50 : 0.48))
                        fontPixelSize: Math.max(11, Theme.fontBody - 1)
                        fontWeight: Theme.fontWeightMedium
                    }

                    // Crisp 22x22 circular hover-only unload ("–") -> close ("×") button with 13px stroked vector icon (RAV-32)
                    Rectangle {
                        id: miniCloseBtn
                        objectName: "splitMiniClose_" + miniPill.paneTabId
                        readonly property string actionKind: miniPill.paneUnloadActive ? "unload" : "close"

                        width: Math.min(Theme.closeBtnSize, Math.max(18, miniPill.height - 2))
                        height: width
                        radius: width / 2
                        anchors.right: parent.right
                        anchors.rightMargin: 2
                        anchors.verticalCenter: parent.verticalCenter
                        color: closeBtnMouse.containsMouse ? Theme.inkA(0.16) : "transparent"
                        opacity: miniPill.showPaneAction ? 1.0 : 0.0
                        visible: opacity > 0.001
                        scale: closeBtnMouse.pressed ? Motion.pressScaleIcon : 1.0

                        Behavior on opacity {
                            enabled: Motion.scale > 0.0
                            OpacityAnimator {
                                duration: miniPill.showPaneAction ? Motion.hoverInMs : Motion.hoverOutMs
                                easing.type: Easing.OutCubic
                            }
                        }

                        ToolTip.visible: closeBtnMouse.containsMouse
                        ToolTip.delay: 450
                        ToolTip.text: miniPill.paneUnloadActive ? qsTr("Unload pane") : qsTr("Close pane")

                        Shape {
                            id: splitActionGlyph
                            objectName: "splitActionGlyph"
                            readonly property string text: miniPill.paneUnloadActive ? "\u2013" : "\u00D7"
                            readonly property color strokeCol: closeBtnMouse.containsMouse ? Theme.inkA(0.95) : Theme.inkA(0.72)

                            anchors.centerIn: parent
                            width: 13
                            height: 13

                            ShapePath {
                                strokeWidth: 1.8
                                strokeColor: miniPill.paneUnloadActive ? splitActionGlyph.strokeCol : "transparent"
                                fillColor: "transparent"
                                capStyle: ShapePath.RoundCap
                                startX: 2.3; startY: 6.5
                                PathLine { x: 10.7; y: 6.5 }
                            }
                            ShapePath {
                                strokeWidth: 1.75
                                strokeColor: miniPill.paneUnloadActive ? "transparent" : splitActionGlyph.strokeCol
                                fillColor: "transparent"
                                capStyle: ShapePath.RoundCap
                                startX: 2.9; startY: 2.9
                                PathLine { x: 10.1; y: 10.1 }
                            }
                            ShapePath {
                                strokeWidth: 1.75
                                strokeColor: miniPill.paneUnloadActive ? "transparent" : splitActionGlyph.strokeCol
                                fillColor: "transparent"
                                capStyle: ShapePath.RoundCap
                                startX: 10.1; startY: 2.9
                                PathLine { x: 2.9; y: 10.1 }
                            }
                        }

                        MouseArea {
                            id: closeBtnMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: function(mouse) {
                                if (miniPill.paneUnloadActive && !(mouse.modifiers & Qt.ShiftModifier))
                                    splitRow.unloadPaneRequested(miniPill.paneTabId)
                                else
                                    splitRow.closePaneRequested(miniPill.paneTabId)
                            }
                        }
                    }
                }
            }
        }

        // Subtle split badge shown on the right when dragging a 3rd tab over a 2-pane split row
        Text {
            visible: splitRow.splitDropTargetActive
            anchors.right: parent.right
            anchors.rightMargin: 7
            anchors.verticalCenter: parent.verticalCenter
            text: "\u25EB"
            color: Theme.withA(Theme.workspaceAccent, 0.90)
            font.family: Theme.fontFamily
            font.pixelSize: 13
            font.weight: Theme.fontWeightSemiBold
            z: 10
        }
    }
}
