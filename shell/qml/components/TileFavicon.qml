import QtQuick
import Ravel.Shell

// Shared 16x16 tile favicon with neutral monogram fallback (extracted from EssentialTile, RAV-43 §3.9).
Item {
    id: root

    property string faviconSource: ""
    property string title: ""
    property string url: ""
    property bool isActive: false
    property bool isLoading: false
    property bool monogramFromHost: false

    readonly property bool imageReady: favImg.status === Image.Ready
    readonly property string monogramText: {
        if (root.monogramFromHost && root.isLoading)
            return "\u2022"
        if (root.monogramFromHost) {
            var host = RavelConfig.displayHostForUrl(root.url)
            if (host && host.length > 0) {
                for (var i = 0; i < host.length; ++i) {
                    var ch = host.charAt(i)
                    if ((ch >= "a" && ch <= "z") || (ch >= "A" && ch <= "Z") || (ch >= "0" && ch <= "9"))
                        return ch.toUpperCase()
                }
            }
            var trimmedTitle = root.title ? root.title.trim() : ""
            if (trimmedTitle.length > 0)
                return trimmedTitle.charAt(0).toUpperCase()
            return "R"
        }
        return root.title.length > 0 ? root.title.charAt(0).toUpperCase() : "R"
    }

    width: Theme.favicon
    height: Theme.favicon
    implicitWidth: Theme.favicon
    implicitHeight: Theme.favicon

    Image {
        id: favImg
        anchors.fill: parent
        source: root.faviconSource
        asynchronous: true
        cache: false
        smooth: true
        sourceSize: Qt.size(32, 32)
        fillMode: Image.PreserveAspectFit
        visible: status === Image.Ready
    }

    // Clean neutral initial letter badge only when the tab has no favicon image yet
    Rectangle {
        anchors.fill: parent
        radius: 4
        color: root.isActive ? Theme.inkA(0.14) : Theme.inkA(0.10)
        visible: favImg.status !== Image.Ready

        Text {
            objectName: "tileMonogramText"
            anchors.centerIn: parent
            text: root.monogramText
            textFormat: Text.PlainText
            color: root.isActive ? Theme.textActive : Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
        }
    }
}
