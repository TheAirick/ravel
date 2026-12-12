import QtQuick
import Ravel.Shell

// Linux-native monochrome window controls (no macOS traffic lights, per spec §1.3).
Row {
    id: controls

    property var targetWindow: null
    property bool reverseOrder: false

    spacing: Theme.windowControlGap
    height: Theme.windowControlSize

    IconButton {
        visible: !controls.reverseOrder
        width: Theme.windowControlSize
        height: Theme.windowControlSize
        buttonRadius: Theme.windowControlSize / 2
        glyph: "\u2013"
        glyphSize: Theme.windowControlGlyphSize
        activeGlyphColor: Theme.iconMuted
        hoverGlyphColor: Theme.iconPrimary
        hoverFillColor: Theme.fillButtonHover
        tooltipText: qsTr("Minimize")
        onClicked: {
            if (controls.targetWindow)
                controls.targetWindow.showMinimized()
        }
    }

    IconButton {
        visible: controls.reverseOrder
        width: Theme.windowControlSize
        height: Theme.windowControlSize
        buttonRadius: Theme.windowControlSize / 2
        glyph: "\u00D7"
        glyphSize: Theme.windowControlGlyphSize
        activeGlyphColor: Theme.iconMuted
        hoverGlyphColor: "#FFFFFF"
        hoverFillColor: Theme.dangerHover
        tooltipText: qsTr("Close")
        onClicked: {
            if (controls.targetWindow)
                controls.targetWindow.close()
        }
    }

    IconButton {
        width: Theme.windowControlSize
        height: Theme.windowControlSize
        buttonRadius: Theme.windowControlSize / 2
        glyph: "\u25A1"
        glyphSize: Theme.windowControlGlyphSize
        activeGlyphColor: Theme.iconMuted
        hoverGlyphColor: Theme.iconPrimary
        hoverFillColor: Theme.fillButtonHover
        tooltipText: qsTr("Maximize")
        onClicked: {
            if (!controls.targetWindow)
                return
            if (controls.targetWindow.visibility === Window.Maximized)
                controls.targetWindow.showNormal()
            else
                controls.targetWindow.showMaximized()
        }
    }

    IconButton {
        visible: controls.reverseOrder
        width: Theme.windowControlSize
        height: Theme.windowControlSize
        buttonRadius: Theme.windowControlSize / 2
        glyph: "\u2013"
        glyphSize: Theme.windowControlGlyphSize
        activeGlyphColor: Theme.iconMuted
        hoverGlyphColor: Theme.iconPrimary
        hoverFillColor: Theme.fillButtonHover
        tooltipText: qsTr("Minimize")
        onClicked: {
            if (controls.targetWindow)
                controls.targetWindow.showMinimized()
        }
    }

    IconButton {
        visible: !controls.reverseOrder
        width: Theme.windowControlSize
        height: Theme.windowControlSize
        buttonRadius: Theme.windowControlSize / 2
        glyph: "\u00D7"
        glyphSize: Theme.windowControlGlyphSize
        activeGlyphColor: Theme.iconMuted
        hoverGlyphColor: "#FFFFFF"
        hoverFillColor: Theme.dangerHover
        tooltipText: qsTr("Close")
        onClicked: {
            if (controls.targetWindow)
                controls.targetWindow.close()
        }
    }
}
