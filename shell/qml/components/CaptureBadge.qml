import QtQuick
import QtQuick.Controls
import Ravel.Shell

Loader {
    id: badge
    property int tabId: -1
    property var view: Window.window && Window.window.captureViews
        ? Window.window.captureViews[tabId] : null
    active: Boolean(view && (view.sharingDisplay || view.usingCamera || view.usingMicrophone || view.usingLocation))
    visible: active
    z: 10
    sourceComponent: Rectangle {
        readonly property string description: {
            const page = badge.view
            if (!page)
                return ""
            const labels = []
            if (page.sharingDisplay) labels.push(qsTr("Sharing screen"))
            if (page.usingCamera) labels.push(qsTr("Camera in use"))
            if (page.usingMicrophone) labels.push(qsTr("Microphone in use"))
            if (page.usingLocation) labels.push(qsTr("Location in use"))
            return labels.join(" · ")
        }
        Accessible.name: description
        ToolTip.visible: visible && hover.hovered
        ToolTip.text: description
        HoverHandler { id: hover }
        implicitWidth: Theme.spaceSm
        implicitHeight: implicitWidth
        radius: width / 2
        color: Theme.danger
        border.color: Theme.canvasBackdrop
        border.width: Theme.borderWidth
    }
}
