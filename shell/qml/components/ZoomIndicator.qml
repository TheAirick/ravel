import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "PopoutGeometry.js" as PopoutGeometry

// RAV-116: Focus-less glass zoom indicator pill shown when zooming by any route other than
// the Site Controls panel itself. Tucked inside the content area's top edge beside the sidebar
// (top-left of content area when the sidebar is hidden or in Zero-Chrome mode).
GlassPopup {
    id: zoomIndicator
    objectName: "zoomIndicator"

    property var tabManager: null
    property Item canvasItem: null
    property Item sidebarItem: null
    property bool sidebarVisible: true
    property string side: RavelConfig.sidebarSide
    property int targetTabId: -1
    property string _openWorkspaceId: ""
    property real zoomLevel: 1.0
    property int autoHideDelayMs: Motion.zoomIndicatorHold
    readonly property int zoomPercent: Math.round(zoomIndicator.zoomLevel * 100)
    readonly property bool hovered: indicatorHover.hovered
    readonly property int radius: Theme.glassRadius

    glassSize: "card"
    useGlassTransitions: true
    wantsFocus: false
    modal: false
    closePolicy: Popup.NoAutoClose
    padding: 0
    margins: 0
    z: 113

    width: Math.round(pillRow.implicitWidth + 2 * Theme.zoomIndicatorPadX)
    height: Theme.zoomIndicatorH

    function resolveOverlayParent(): Item {
        let targetParent = Overlay.overlay
        if (!targetParent) {
            let cur = zoomIndicator.canvasItem || zoomIndicator.sidebarItem
            while (cur && cur.parent)
                cur = cur.parent
            targetParent = cur
        }
        return targetParent
    }

    function updatePlacement(): void {
        const targetParent = zoomIndicator.parent
        if (!targetParent)
            return
        let canvasRect = { x: 0, y: 0, width: targetParent.width, height: targetParent.height }
        if (zoomIndicator.canvasItem) {
            const cTopLeft = zoomIndicator.canvasItem.mapToItem(targetParent, 0, 0)
            canvasRect = {
                x: cTopLeft.x,
                y: cTopLeft.y,
                width: zoomIndicator.canvasItem.width,
                height: zoomIndicator.canvasItem.height
            }
        }
        let sidebarEdgeX = (zoomIndicator.sidebarVisible && zoomIndicator.side === "right")
            ? (canvasRect.x + canvasRect.width)
            : canvasRect.x
        if (zoomIndicator.sidebarVisible && zoomIndicator.sidebarItem) {
            const mappedEdge = zoomIndicator.side === "right"
                ? zoomIndicator.sidebarItem.mapToItem(targetParent, 0, 0).x
                : zoomIndicator.sidebarItem.mapToItem(targetParent, zoomIndicator.sidebarItem.width, 0).x
            if (zoomIndicator.side === "right")
                sidebarEdgeX = mappedEdge >= (canvasRect.x + canvasRect.width * 0.5) ? mappedEdge : (canvasRect.x + canvasRect.width)
            else
                sidebarEdgeX = mappedEdge <= (canvasRect.x + canvasRect.width * 0.5) ? mappedEdge : canvasRect.x
        }
        const rect = PopoutGeometry.zoomIndicatorRect(
            canvasRect,
            sidebarEdgeX,
            zoomIndicator.side,
            zoomIndicator.sidebarVisible,
            zoomIndicator.width,
            zoomIndicator.height,
            Theme.popoutGap)
        zoomIndicator.x = rect.x
        zoomIndicator.y = rect.y
        zoomIndicator.transformOrigin = rect.origin === "topRight" ? Item.TopRight : Item.TopLeft
        zoomIndicator.syncBackdropOffset()
    }

    function showForTab(tabId: int, level: real): void {
        const targetParent = zoomIndicator.resolveOverlayParent()
        if (!targetParent)
            return
        zoomIndicator.parent = targetParent
        zoomIndicator.resolveBackdropFrom(zoomIndicator.canvasItem || zoomIndicator.sidebarItem)
        zoomIndicator.targetTabId = tabId
        zoomIndicator._openWorkspaceId = (zoomIndicator.tabManager && zoomIndicator.tabManager.activeWorkspaceId !== undefined)
            ? String(zoomIndicator.tabManager.activeWorkspaceId || "")
            : ""
        zoomIndicator.zoomLevel = Number(level)
        zoomIndicator.updatePlacement()
        if (!zoomIndicator.visible || zoomIndicator._cancellingExit || !zoomIndicator._openIntent)
            zoomIndicator.open()
        if (!zoomIndicator.hovered)
            autoHideTimer.restart()
    }

    function dismissNow(): void {
        autoHideTimer.stop()
        zoomIndicator.closeImmediately()
    }

    function triggerReset(): void {
        if (!zoomIndicator.tabManager || zoomIndicator.targetTabId < 0 || zoomIndicator.zoomPercent === 100)
            return
        if (typeof zoomIndicator.tabManager.resetZoomForTab === "function")
            zoomIndicator.tabManager.resetZoomForTab(zoomIndicator.targetTabId, "indicator")
        else if (zoomIndicator.tabManager.resetZoomActive)
            zoomIndicator.tabManager.resetZoomActive("indicator")
    }

    onWidthChanged: if (zoomIndicator.visible) zoomIndicator.updatePlacement()
    onSideChanged: if (zoomIndicator.visible) { zoomIndicator.updatePlacement(); Qt.callLater(zoomIndicator.updatePlacement) }
    onSidebarVisibleChanged: if (zoomIndicator.visible) { zoomIndicator.updatePlacement(); Qt.callLater(zoomIndicator.updatePlacement) }
    onClosed: autoHideTimer.stop()

    Timer {
        id: autoHideTimer
        interval: zoomIndicator.autoHideDelayMs
        repeat: false
        onTriggered: {
            if (!zoomIndicator.hovered)
                zoomIndicator.close()
        }
    }

    Connections {
        target: zoomIndicator.visible ? zoomIndicator.tabManager : null
        ignoreUnknownSignals: true
        function onTabZoomChanged(tid, lvl) {
            if (Number(tid) === zoomIndicator.targetTabId)
                zoomIndicator.zoomLevel = Number(lvl)
        }
        function onActiveTabChanged() {
            if (!zoomIndicator.tabManager) {
                zoomIndicator.close()
                return
            }
            const activeId = Number(zoomIndicator.tabManager.activeTabId)
            const inSplit = (typeof zoomIndicator.tabManager.isTabInActiveSplit === "function")
                ? Boolean(zoomIndicator.tabManager.isTabInActiveSplit(zoomIndicator.targetTabId))
                : false
            if (zoomIndicator.targetTabId !== activeId && !inSplit)
                zoomIndicator.close()
        }
        function onActiveWorkspaceChanged() {
            const nextWs = (zoomIndicator.tabManager && zoomIndicator.tabManager.activeWorkspaceId !== undefined)
                ? String(zoomIndicator.tabManager.activeWorkspaceId || "")
                : ""
            if (nextWs !== zoomIndicator._openWorkspaceId)
                zoomIndicator.close()
        }
    }

    Connections {
        target: zoomIndicator.visible ? zoomIndicator.canvasItem : null
        function onXChanged() { zoomIndicator.updatePlacement(); Qt.callLater(zoomIndicator.updatePlacement) }
        function onYChanged() { zoomIndicator.updatePlacement() }
        function onWidthChanged() { zoomIndicator.updatePlacement(); Qt.callLater(zoomIndicator.updatePlacement) }
        function onHeightChanged() { zoomIndicator.updatePlacement() }
    }

    Connections {
        target: zoomIndicator.visible ? zoomIndicator.sidebarItem : null
        function onXChanged() { zoomIndicator.updatePlacement() }
        function onWidthChanged() { zoomIndicator.updatePlacement() }
    }

    Connections {
        target: (zoomIndicator.visible && zoomIndicator.canvasItem && zoomIndicator.canvasItem.Window)
            ? zoomIndicator.canvasItem.Window.window
            : null
        function onWidthChanged() { zoomIndicator.updatePlacement() }
        function onHeightChanged() { zoomIndicator.updatePlacement() }
    }

    contentItem: Item {
        id: indicatorBody
        objectName: "zoomIndicatorBody"
        implicitWidth: pillRow.implicitWidth + 2 * Theme.zoomIndicatorPadX
        implicitHeight: Theme.zoomIndicatorH

        HoverHandler {
            id: indicatorHover
            onHoveredChanged: {
                if (hovered)
                    autoHideTimer.stop()
                else if (zoomIndicator.visible && zoomIndicator._openIntent)
                    autoHideTimer.restart()
            }
        }

        Row {
            id: pillRow
            anchors.centerIn: parent
            spacing: Theme.zoomIndicatorGap

            IconButton {
                id: zoomOutBtn
                objectName: "zoomIndicatorOut"
                anchors.verticalCenter: parent.verticalCenter
                implicitWidth: Theme.zoomIndicatorBtnSize
                implicitHeight: Theme.zoomIndicatorBtnSize
                iconOpticalSize: 14
                iconName: "minus"
                enabled: zoomIndicator.zoomPercent > 50
                activeFocusOnTab: false
                tooltipText: qsTr("Zoom out")
                onClicked: {
                    if (!zoomIndicator.tabManager || zoomIndicator.targetTabId < 0)
                        return
                    if (typeof zoomIndicator.tabManager.zoomOutTab === "function")
                        zoomIndicator.tabManager.zoomOutTab(zoomIndicator.targetTabId, "indicator")
                    else if (zoomIndicator.tabManager.zoomOutActive)
                        zoomIndicator.tabManager.zoomOutActive("indicator")
                }
            }

            Text {
                id: zoomLevelText
                objectName: "zoomIndicatorLevel"
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(Theme.zoomIndicatorLevelMinW, implicitWidth)
                horizontalAlignment: Text.AlignHCenter
                text: zoomIndicator.zoomPercent + "%"
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightSemiBold
                font.features: ({ "tnum": 1 })
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            IconButton {
                id: zoomInBtn
                objectName: "zoomIndicatorIn"
                anchors.verticalCenter: parent.verticalCenter
                implicitWidth: Theme.zoomIndicatorBtnSize
                implicitHeight: Theme.zoomIndicatorBtnSize
                iconOpticalSize: 14
                iconName: "plus"
                enabled: zoomIndicator.zoomPercent < 300
                activeFocusOnTab: false
                tooltipText: qsTr("Zoom in")
                onClicked: {
                    if (!zoomIndicator.tabManager || zoomIndicator.targetTabId < 0)
                        return
                    if (typeof zoomIndicator.tabManager.zoomInTab === "function")
                        zoomIndicator.tabManager.zoomInTab(zoomIndicator.targetTabId, "indicator")
                    else if (zoomIndicator.tabManager.zoomInActive)
                        zoomIndicator.tabManager.zoomInActive("indicator")
                }
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: Theme.borderWidth
                height: Math.max(12, Theme.zoomIndicatorBtnSize - 8)
                color: Theme.popoutDivider
            }

            Item {
                id: resetBtn
                objectName: "zoomIndicatorReset"
                anchors.verticalCenter: parent.verticalCenter
                height: Theme.zoomIndicatorBtnSize
                width: resetLabel.implicitWidth + 2 * Theme.zoomIndicatorResetPadX
                enabled: zoomIndicator.zoomPercent !== 100
                activeFocusOnTab: false

                function triggerReset(): void {
                    zoomIndicator.triggerReset()
                }

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.radiusButton
                    color: (resetBtn.enabled && resetMouse.containsMouse) ? Theme.fillButtonHover : "transparent"
                }

                Text {
                    id: resetLabel
                    anchors.centerIn: parent
                    text: qsTr("Reset")
                    color: resetBtn.enabled ? Theme.textPrimary : Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }

                MouseArea {
                    id: resetMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: resetBtn.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: resetBtn.triggerReset()
                }
            }
        }
    }
}
