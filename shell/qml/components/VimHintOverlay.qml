import QtQuick
import Ravel.Shell

// Native 120fps QML overlay rendering Vim link hint badges over the active web pane (RAV-12).
// Completely immune to page CSS/CSP and clamped within the pane viewport.
Item {
    id: hintOverlay

    property var tabManager: null

    readonly property bool isShowing: VimHintController.active
        && hintOverlay.tabManager !== null
        && VimHintController.targetTabId === hintOverlay.tabManager.activeTabId
    readonly property var hints: isShowing ? VimHintController.visibleHints : []

    visible: isShowing
    clip: true

    Repeater {
        id: hintRepeater
        model: hintOverlay.hints

        delegate: Rectangle {
            id: badge
            required property var modelData
            objectName: "vimHintBadge_" + String(modelData.label || "")

            readonly property string fullLabel: String(modelData.label || "").toUpperCase()
            readonly property int matchedLen: Math.max(0, Math.min(fullLabel.length, Number(modelData.matchedLen || 0)))
            readonly property string matchedText: fullLabel.slice(0, matchedLen)
            readonly property string remainingText: fullLabel.slice(matchedLen)

            width: Math.max(20, labelRow.implicitWidth + 10)
            height: 20
            radius: 4
            x: Math.max(4, Math.min(hintOverlay.width - width - 4, Math.round(Number(modelData.x || 0))))
            y: Math.max(4, Math.min(hintOverlay.height - height - 4, Math.round(Number(modelData.y || 0))))

            color: Theme.workspaceAccent
            border.width: 1
            border.color: Theme.darkMode ? Qt.rgba(0, 0, 0, 0.55) : Qt.rgba(0, 0, 0, 0.25)

            Row {
                id: labelRow
                anchors.centerIn: parent
                spacing: 0

                Text {
                    visible: badge.matchedText.length > 0
                    text: badge.matchedText
                    color: Theme.withA(Theme.accentText, 0.48)
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.weight: Font.Bold
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }

                Text {
                    text: badge.remainingText
                    color: Theme.accentText
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.weight: Font.Bold
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }
            }
        }
    }

    // Subtle status pill in the bottom-left corner showing mode & typed prefix.
    Rectangle {
        id: statusPill
        objectName: "vimHintStatusPill"
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.leftMargin: 12
        anchors.bottomMargin: 12
        width: statusRow.implicitWidth + 20
        height: 28
        radius: 8
        color: Qt.rgba(Theme.popover.r, Theme.popover.g, Theme.popover.b, Theme.darkMode ? 0.90 : 0.94)
        border.width: 1
        border.color: Theme.popoverStroke

        Row {
            id: statusRow
            anchors.centerIn: parent
            spacing: 8

            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: VimHintController.backgroundMode
                    ? qsTr("Open in background tab")
                    : qsTr("Follow link")
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            Rectangle {
                visible: VimHintController.typedPrefix.length > 0
                anchors.verticalCenter: parent.verticalCenter
                width: prefixText.implicitWidth + 10
                height: 18
                radius: 4
                color: Theme.workspaceAccent

                Text {
                    id: prefixText
                    anchors.centerIn: parent
                    text: VimHintController.typedPrefix.toUpperCase()
                    color: Theme.accentText
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.weight: Font.Bold
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }
            }

            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Esc to cancel")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }
        }
    }
}
