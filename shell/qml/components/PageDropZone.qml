import QtQuick
import Ravel.Shell
import "SplitReorder.js" as SplitReorder

// RAV-309: where a tab from the sidebar, or a page held by its handle, will land. The nearest edge of the
// page under the pointer counts within 30% of it; the middle does nothing for a tab, and trades places for a
// page of the split. Tinted glass covers exactly the place the page gets; plain glass says why it can't go there.
// Nothing is resized before the drop.
Item {
    id: zone

    property var tabManager: null
    // SplitReorder.layout() of the pages on screen, one or more.
    property var row: null
    property int gap: 0
    // The window is too small for the split as it is, so nothing can be added or moved.
    property bool squeezed: false
    property real cornerRadius: 0
    // The page's Item for a tab, which the glass blurs.
    property var bodyForTab: null

    property int tabId: -1
    property string tabTitle: ""
    property string tabFavicon: ""
    property int targetTabId: -1
    // "left", "right", "top", "bottom" or "trade"; "" where a drop does nothing.
    property string side: ""
    property string refusal: ""
    property rect place: Qt.rect(0, 0, 0, 0)
    readonly property bool lands: side.length > 0 && refusal.length === 0
    readonly property bool shown: side.length > 0
    // Letting go can unpin the tab, take it out of its folder, or both.
    readonly property string changes: lands && side !== "trade" && tabManager ? tabManager.splitChanges(targetTabId, tabId) : ""
    property string _key: ""
    property var _last: null

    // The pages changed under the tab in hand: work it out again where the pointer is.
    onRowChanged: {
        const last = zone._last
        if (!last || zone.tabId < 0)
            return
        zone._key = ""
        zone.aim(last.x, last.y, zone.tabId, zone.tabTitle, zone.tabFavicon,
            Boolean(zone.tabManager && zone.tabManager.isTabInActiveSplit(zone.tabId)), last.cannot)
    }

    function refusalText(reason: string): string {
        switch (reason) {
        case "full": return qsTr("Four pages is the most")
        case "small": return qsTr("The pages would be too small")
        case "essential": return qsTr("Can't split with an Essential tab")
        case "stack": return qsTr("Can't split with a tab stack")
        default: return qsTr("There is no room here")
        }
    }

    Connections {
        target: zone.tabManager
        function onPrivateSessionReset() { zone.clear() }
        function onActiveWorkspaceChanged() { zone.clear() }
        function onBrowsingDataCleared() { zone.clear() }
    }

    function clear(): void {
        zone.tabTitle = ""
        zone.tabFavicon = ""
        zone._key = ""
        zone._last = null
        zone.side = ""
        zone.refusal = ""
        zone.targetTabId = -1
        zone.tabId = -1
    }

    function _show(target: int, side: string, refusal: string, at: var): void {
        zone.targetTabId = target
        zone.refusal = refusal
        zone.place = Qt.rect(at.x, at.y, at.width, at.height)
        zone.side = side
    }

    // The pointer is at px, py of this item with `tab` in hand; `moves` for a page of this split held by its
    // handle, `cannot` for something that never goes on a page. Worked out from the pages as they stand.
    function aim(px: real, py: real, tab: int, title: string, favicon: string, moves: bool, cannot: string): void {
        const now = zone.row
        const hit = now && zone.tabManager ? SplitReorder.sideAt(now, px, py) : null
        if (!hit || hit.tabId === tab) {
            zone.clear()
            return
        }
        zone._last = { x: px, y: py, cannot: cannot }
        const key = [tab, hit.tabId, hit.side, cannot, zone.width, zone.height].join(" ")
        zone.tabId = tab
        zone.tabTitle = title
        zone.tabFavicon = favicon
        if (key === zone._key)
            return
        zone._key = key

        const target = SplitReorder.rectOf(now, hit.tabId)
        if (hit.side !== "middle") {
            const next = cannot.length > 0 ? { reason: cannot } : zone.tabManager.dropPreview(hit.tabId, tab, hit.side)
            let reason = String(next.reason)
            if (reason.length === 0 && (zone.squeezed || !SplitReorder.roomFor(next.panes, zone.width, zone.height, zone.gap)))
                reason = "small"
            if (reason.length === 0) {
                const made = SplitReorder.layout(next.panes, zone.width, zone.height, zone.gap)
                zone._show(hit.tabId, hit.side, "", SplitReorder.rectOf(made, tab))
                return
            }
            if (reason === "no") {
                zone.side = ""
                return
            }
            if (!moves) {
                zone._show(hit.tabId, hit.side, reason, SplitReorder.halfOf(target, hit.side))
                return
            }
        }
        // A page has its place in the split already: anywhere else on another page trades with it.
        const traded = moves ? zone.tabManager.tradePreview(tab, hit.tabId) : []
        if (traded.length < 2) {
            zone.side = ""
            return
        }
        zone._show(hit.tabId, "trade", "", SplitReorder.rectOf(SplitReorder.layout(traded, zone.width, zone.height, zone.gap), tab))
    }

    // Does what the glass showed. False where a drop does nothing.
    function drop(): bool {
        const tab = zone.tabId
        const target = zone.targetTabId
        const side = zone.lands ? zone.side : ""
        zone.clear()
        if (side.length === 0 || !zone.tabManager)
            return false
        if (side === "trade")
            return zone.tabManager.tradeSplitPanes(tab, target)
        return String(zone.tabManager.placeBesidePage(target, tab, side)).length > 0
    }

    Item {
        id: glass
        objectName: "pageDropGlass"
        x: zone.place.x
        y: zone.place.y
        width: zone.place.width
        height: zone.place.height
        opacity: zone.shown ? 1.0 : 0.0
        visible: opacity > 0.001

        Behavior on opacity {
            NumberAnimation {
                duration: Motion.fade(Motion.quick)
                easing.type: Easing.OutCubic
            }
        }

        FrostedBackdrop {
            anchors.fill: parent
            active: glass.visible
            readonly property Item page: zone.targetTabId >= 0 && zone.bodyForTab ? zone.bodyForTab(zone.targetTabId) : null
            sourceItem: page
            sourceOffsetX: page && zone.row ? glass.x - zone.row.x[zone.targetTabId] : 0
            sourceOffsetY: page && zone.row ? glass.y - zone.row.y[zone.targetTabId] : 0
            radius: zone.cornerRadius
        }

        Rectangle {
            objectName: "pageDropTint"
            anchors.fill: parent
            radius: zone.cornerRadius
            color: zone.refusal.length > 0 ? "transparent" : Theme.withA(Theme.workspaceAccent, 0.26)
            border.width: zone.refusal.length > 0 ? Theme.borderWidth : 2
            border.color: zone.refusal.length > 0 ? Theme.popoverStroke : Theme.withA(Theme.workspaceAccent, 0.85)
        }

        Row {
            anchors.centerIn: parent
            spacing: Theme.iconTextGap

            Image {
                cache: false
                anchors.verticalCenter: parent.verticalCenter
                visible: zone.refusal.length === 0 && status === Image.Ready
                width: Theme.favicon
                height: Theme.favicon
                source: zone.tabFavicon
                asynchronous: true
                sourceSize: Qt.size(36, 36)
                fillMode: Image.PreserveAspectFit
            }

            Text {
                objectName: "pageDropText"
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, Math.max(0, glass.width - 64))
                text: zone.refusal.length > 0 ? zone.refusalText(zone.refusal) : (zone.tabTitle.length > 0 ? zone.tabTitle : qsTr("Tab"))
                textFormat: Text.PlainText
                elide: zone.refusal.length > 0 ? Text.ElideNone : Text.ElideRight
                wrapMode: zone.refusal.length > 0 ? Text.WordWrap : Text.NoWrap
                horizontalAlignment: Text.AlignHCenter
                color: zone.refusal.length > 0 ? Theme.textSecondary : Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }
        }
    }
}
