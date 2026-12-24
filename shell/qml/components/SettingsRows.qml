import QtQuick
import Ravel.Shell

// A section inherits its row definitions. Search creates just the definitions for
// each matching group and instantiates only the matching delegates, by index id.
Column {
    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var tabManager: null
    property bool inSearch: false

    function componentFor(entry) {
        return this["row_" + entry.id] || null
    }
}
