import QtQuick
import Ravel.Shell

// Single rounded capsule row showing 2–3 split-view mini-tabs side-by-side (RAV-29, Image #8).
Item {
    id: splitRow

    property var tabManager: null
    property string splitGroupId: ""
    property var splitPanes: []
    property int depth: 0
    property bool isActive: false
    property bool isPinned: false
    property bool isPeek: false
    property string groupId: ""
    property bool splitDropTargetActive: false
    property bool isBeingDragged: false

    signal activatePaneRequested(int tabId)
    signal closePaneRequested(int tabId)
    signal contextMenuRequested(string splitGroupId, int paneTabId, int paneIndex, real localX, real localY, Item anchorItem)
    signal dragStarted(string splitGroupId, int leadTabId, bool isPinned, string title, string faviconSource, real globalX, real globalY)
    signal dragMoved(real globalX, real globalY)
    signal dragEnded(real globalX, real globalY)

    readonly property int paneCount: splitPanes ? splitPanes.length : 0
    readonly property int indentX: Math.round(depth * Theme.indentStep)

    height: isPeek ? Math.max(24, Theme.rowH - 3) : Theme.rowH
    opacity: isBeingDragged ? 0.35 : 1.0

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
        x: splitRow.indentX - 2
        y: -2
        width: Math.max(0, splitRow.width - splitRow.indentX) + 4
        height: splitRow.height + 4
        radius: Theme.radiusRow + 2
        color: Theme.withA(Theme.workspaceAccent, 0.12)
        border.width: 1.5
        border.color: Theme.withA(Theme.workspaceAccent, 0.85)
    }

    // Subtle bottom shadow when any pane in this split group is active
    Rectangle {
        visible: splitRow.isActive
        x: splitRow.indentX + 1
        y: 2
        width: Math.max(0, splitRow.width - splitRow.indentX - 2)
        height: splitRow.height
        radius: Theme.radiusRow
        color: Qt.rgba(0, 0, 0, 0.24)
    }

    // Outer split capsule
    Rectangle {
        id: capsule
        objectName: "splitCapsule_" + splitRow.splitGroupId
        x: splitRow.indentX
        y: 0
        width: Math.max(0, splitRow.width - splitRow.indentX)
        height: splitRow.height
        radius: Theme.radiusRow
        color: splitRow.isActive
            ? Theme.withA(Theme.elevated, 0.72)
            : Theme.inkA(0.06)
        border.width: 1
        border.color: splitRow.isActive
            ? Theme.elevatedStroke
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
                    readonly property bool pillHovered: pillHover.hovered || closeBtnMouse.containsMouse

                    objectName: "splitMiniTab_" + paneTabId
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
                    color: paneActive
                        ? Theme.elevated
                        : (pillHovered ? Theme.inkA(0.10) : Theme.inkA(0.06))
                    border.width: paneActive ? 1 : 0
                    border.color: paneActive ? Theme.withA(Theme.workspaceAccent, 0.55) : "transparent"

                    Behavior on color {
                        ColorAnimation {
                            duration: miniPill.pillHovered ? Motion.hoverIn : Motion.hoverOut
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.easeOutCurve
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
                                var gStart = miniPill.mapToGlobal(mouse.x, mouse.y)
                                splitRow.dragStarted(
                                    splitRow.splitGroupId,
                                    miniPill.paneTabId,
                                    splitRow.isPinned,
                                    miniPill.paneTitle,
                                    miniPill.paneFavicon,
                                    gStart.x,
                                    gStart.y)
                            } else if (dragging) {
                                var gMove = miniPill.mapToGlobal(mouse.x, mouse.y)
                                splitRow.dragMoved(gMove.x, gMove.y)
                            }
                        }

                        onReleased: function(mouse) {
                            if (dragging) {
                                dragging = false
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
                            if (dragging) {
                                dragging = false
                                splitRow.dragEnded(-1, -1)
                            }
                        }
                    }

                    // 14px favicon (Ardia split pane metric)
                    Item {
                        id: miniFavicon
                        x: 6
                        width: 14
                        height: 14
                        anchors.verticalCenter: parent.verticalCenter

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
                    }

                    // FadeText title (zero ellipsis!)
                    FadeText {
                        x: 6 + 14 + 6
                        width: Math.max(0, miniPill.width - x - 5)
                        height: parent.height
                        rightInset: miniPill.pillHovered ? 18 : 0
                        text: miniPill.paneTitle.length > 0 ? miniPill.paneTitle : qsTr("New Tab")
                        color: miniPill.paneActive
                            ? Theme.textActive
                            : (miniPill.paneLoaded ? Theme.textRow : Theme.textSecondary)
                        fontPixelSize: Math.max(11, Theme.fontBody - 1)
                        fontWeight: Theme.fontWeightMedium
                    }

                    // Compact 16x16 hover close button on each mini-tab pill
                    Rectangle {
                        id: miniCloseBtn
                        objectName: "splitMiniClose_" + miniPill.paneTabId
                        width: 16
                        height: 16
                        radius: 4
                        anchors.right: parent.right
                        anchors.rightMargin: 3
                        anchors.verticalCenter: parent.verticalCenter
                        color: closeBtnMouse.containsMouse ? Theme.inkA(0.14) : "transparent"
                        opacity: miniPill.pillHovered ? 1.0 : 0.0
                        visible: opacity > 0.001

                        Behavior on opacity {
                            OpacityAnimator {
                                duration: miniPill.pillHovered ? Motion.hoverIn : Motion.hoverOut
                                easing.type: Easing.BezierSpline
                                easing.bezierCurve: Motion.easeOutCurve
                            }
                        }

                        Text {
                            anchors.centerIn: parent
                            text: "\u00D7"
                            color: closeBtnMouse.containsMouse ? Theme.inkA(0.92) : Theme.inkA(0.60)
                            font.family: Theme.fontFamily
                            font.pixelSize: 11
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: closeBtnMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: splitRow.closePaneRequested(miniPill.paneTabId)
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
