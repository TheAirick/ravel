import QtQuick
import Ravel.Shell

// The highlight of a full-width row in a rounded box (RAV-314). QML's clip cuts to a square, not to the
// box's radius, so the highlight has the corners itself: the first row the top two, the last row the
// bottom two, a single row all four. It stays inside the box's 1 px border.
Rectangle {
    property bool first: false
    property bool last: false
    property real boxRadius: Theme.settingsCardRadius
    readonly property real innerRadius: Math.max(0, boxRadius - 1)

    anchors.fill: parent
    anchors.leftMargin: 1
    anchors.rightMargin: 1
    anchors.topMargin: first ? 1 : 0
    anchors.bottomMargin: last ? 1 : 0
    topLeftRadius: first ? innerRadius : 0
    topRightRadius: first ? innerRadius : 0
    bottomLeftRadius: last ? innerRadius : 0
    bottomRightRadius: last ? innerRadius : 0
    color: "transparent"
}
