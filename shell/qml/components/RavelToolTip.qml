import QtQuick
import QtQuick.Controls
import QtQuick.Templates as T
import Ravel.Shell

// Reusable frosted pill tooltip for explicit ToolTip declarations (RAV-40).
// Shares the exact background, PlainText content, shortcut badge, smart placement,
// and reduced-motion transitions as Ravel's globally styled attached ToolTip.toolTip.
T.ToolTip {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)

    Component.onCompleted: {
        RavelToolTipStyle.apply(control)
    }

    Component.onDestruction: {
        control.enter = null
        control.exit = null
        if (control.visible)
            control.close()
    }
}
