import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Lightweight invisible QQuickItem that applies Ravel's frosted pill styling to Qt Quick
// Controls' shared ToolTip.toolTip instance for the active QQmlEngine (idempotent, O(1)).
Item {
    id: host
    objectName: "ravelToolTipHost"
    width: 0
    height: 0
    visible: false
    enabled: false

    readonly property var sharedToolTip: ToolTip.toolTip

    Component.onCompleted: {
        RavelToolTipStyle.apply(ToolTip.toolTip)
    }
}
