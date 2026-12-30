import QtQuick
import Ravel.Shell
import "SplitReorder.js" as SplitReorder

// RAV-309: a folder tile's small map of a split with a page above another: the favicons stand the way the
// pages do. (Pages in a row use TileStackFavicons.)
Item {
    id: map

    // SidebarListModel's panes: { tabId, faviconSource, isActive, line, columns }.
    property var panes: []
    readonly property int icon: 12
    readonly property var cells: SplitReorder.layout(SplitReorder.evenPanes(panes), area.width, area.height, 4)

    Item {
        id: area
        anchors.centerIn: parent
        width: Math.min(44, map.width - 8)
        height: 2 * map.icon + 4

        Repeater {
            model: map.panes ? map.panes.length : 0

            delegate: Item {
                id: cell
                required property int index
                readonly property var pane: map.panes[index] || ({})
                readonly property var place: map.cells.x[Number(pane.tabId)] !== undefined
                    ? SplitReorder.rectOf(map.cells, Number(pane.tabId)) : ({ x: 0, y: 0, width: 0, height: 0 })

                objectName: "splitTileMapCell_" + Number(pane.tabId)
                x: Math.round(place.x + (place.width - width) * 0.5)
                y: Math.round(place.y + (place.height - height) * 0.5)
                width: map.icon
                height: map.icon
                opacity: Boolean(pane.isActive) ? 1.0 : 0.72

                Image {
                    cache: false
                    id: picture
                    anchors.fill: parent
                    visible: status === Image.Ready
                    source: String(cell.pane.faviconSource || "")
                    asynchronous: true
                    sourceSize: Qt.size(24, 24)
                    fillMode: Image.PreserveAspectFit
                }
                Rectangle {
                    anchors.fill: parent
                    visible: picture.status !== Image.Ready
                    radius: 3
                    color: Theme.inkA(0.14)
                }
            }
        }

        Repeater {
            model: map.cells.gaps.length

            delegate: Rectangle {
                required property int index
                readonly property var gap: map.cells.gaps[index]
                x: Math.round(gap.vertical ? gap.x + gap.width * 0.5 : gap.x + 2)
                y: Math.round(gap.vertical ? gap.y + 1 : gap.y + gap.height * 0.5)
                width: gap.vertical ? 1 : gap.width - 4
                height: gap.vertical ? gap.height - 2 : 1
                color: Theme.inkA(0.18)
            }
        }
    }
}
