import QtQuick
import Ravel.Shell

// Native SettingsPage placeholder (populated with full responsive UI & controls in P3).
Rectangle {
    id: settingsPage

    property var tabManager: null
    property int tabId: -1
    property string section: "appearance"
    property string hostMode: "tab"
    property bool paneActive: true
    property real cornerRadius: Theme.canvasRadius

    readonly property string layoutMode: width >= 820 ? "wide" : (width >= 600 ? "medium" : "narrow")

    signal moveToPeekRequested(int tabId)
    signal sectionChangedByUser(string nextSection)

    radius: cornerRadius
    color: Theme.canvasBackdrop
    clip: true
    focus: true

    Text {
        anchors.centerIn: parent
        text: qsTr("Settings")
        color: Theme.textPrimary
        font.family: Theme.fontFamily
        font.pixelSize: 22
        font.weight: Theme.fontWeightSemiBold
    }
}
