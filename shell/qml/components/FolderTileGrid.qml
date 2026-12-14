import QtQuick
import Ravel.Shell

// RAV-43 placeholder tileGrid delegate for Commit 2 (replaced with full tile grid UI in Commit 3).
Item {
    id: grid

    property string rowKey: ""
    property string groupId: ""
    property int depth: 1
    property bool isPinned: false
    property bool isPeek: false
    property color groupColor: "transparent"
    property string viewMode: "grid"
    property int tileCount: 0

    readonly property int tileH: isPeek ? 32 : 36
    readonly property int lines: tileCount > 0 ? Math.ceil(tileCount / 3) : 0

    height: lines > 0 ? (4 + lines * tileH + Math.max(0, lines - 1) * Theme.tileGap) : 0
}
