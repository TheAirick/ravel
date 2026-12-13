import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Dedicated bottom-of-sidebar Notification & Media Tray positioned directly above BottomStrip.
// Hosts Clear/Auto-Archive Undo banners, Tidy Undo banners, custom-chrome fallback notices,
// and serves as the vertical card stack slot for the upcoming Phase 1 Mini Media Player (RAV-5).
Item {
    id: trayRoot

    property var tabManager: null
    property var mediaController: null
    property string chromeErrorMessage: ""

    readonly property bool showArchiveBanner: tabManager !== null && tabManager.lastArchivedCount > 0
    readonly property bool showTidyBanner: tabManager !== null && tabManager.hasTidyUndo
    readonly property bool showChromeErrorBanner: chromeErrorMessage.length > 0
    readonly property bool showMiniPlayer: mediaController !== null && mediaController.visibleInTray
    readonly property bool hasAnyBanner: showArchiveBanner || showTidyBanner || showChromeErrorBanner || showMiniPlayer
    readonly property bool hasOpenOverlay: miniMediaPlayer.hasOpenOverlay

    function showChromeError(msg) {
        if (!msg || msg.length === 0)
            return
        chromeErrorMessage = msg
        chromeErrorTimer.restart()
    }

    function dismissChromeError() {
        chromeErrorTimer.stop()
        chromeErrorMessage = ""
        Chrome.clearError()
    }

    Component.onCompleted: {
        if (Chrome.lastError.length > 0)
            showChromeError(Chrome.lastError)
    }

    Connections {
        target: Chrome
        function onErrorOccurred(message) {
            trayRoot.showChromeError(message)
        }
    }

    Connections {
        target: RavelConfig
        function onConfigReloadWarning(message) {
            trayRoot.showChromeError(message)
        }
    }

    Timer {
        id: chromeErrorTimer
        interval: 6000
        repeat: false
        onTriggered: trayRoot.chromeErrorMessage = ""
    }

    visible: hasAnyBanner
    implicitHeight: hasAnyBanner ? trayColumn.implicitHeight : 0

    ColumnLayout {
        id: trayColumn
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 5

        // 1. Clear / Auto-Archive Undo Card ("N tabs cleared · Undo" / "N tabs archived · Undo")
        Rectangle {
            id: archiveBanner
            objectName: "sidebarTrayArchiveCard"
            visible: trayRoot.showArchiveBanner
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            radius: Theme.radiusControl
            color: Theme.fillMuted
            border.width: Theme.borderWidth
            border.color: Theme.stroke

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 6
                spacing: 6

                Text {
                    id: archiveBannerText
                    objectName: "sidebarTrayArchiveText"
                    Layout.fillWidth: true
                    text: {
                        if (!trayRoot.tabManager)
                            return ""
                        var n = trayRoot.tabManager.lastArchivedCount
                        var cleared = trayRoot.tabManager.lastArchiveReason === "cleared"
                        if (cleared)
                            return n === 1 ? qsTr("1 tab cleared") : qsTr("%1 tabs cleared").arg(n)
                        return n === 1 ? qsTr("1 tab archived") : qsTr("%1 tabs archived").arg(n)
                    }
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }

                Rectangle {
                    id: archiveUndoBtn
                    objectName: "archiveUndoButton"
                    Layout.preferredWidth: archiveUndoLabel.implicitWidth + 12
                    Layout.preferredHeight: 22
                    radius: Theme.radiusClose + 1
                    color: archiveUndoMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.22) : Theme.withA(Theme.workspaceAccent, 0.12)

                    Text {
                        id: archiveUndoLabel
                        anchors.centerIn: parent
                        text: qsTr("Undo")
                        color: Theme.workspaceAccent
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: archiveUndoMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (trayRoot.tabManager)
                                trayRoot.tabManager.undoLastArchive()
                        }
                    }
                }

                Rectangle {
                    objectName: "archiveDismissButton"
                    Layout.preferredWidth: 20
                    Layout.preferredHeight: 20
                    radius: Theme.radiusClose
                    color: archiveDismissMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

                    Text {
                        anchors.centerIn: parent
                        text: "\u00D7"
                        color: archiveDismissMouse.containsMouse ? Theme.textPrimary : Theme.iconMuted
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: archiveDismissMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (trayRoot.tabManager)
                                trayRoot.tabManager.dismissArchiveNotice()
                        }
                    }
                }
            }
        }

        // 2. Smart Tidy Undo Card ("Moved 2 tabs to Media · Undo" / "Tidied 4 tabs · Undo")
        Rectangle {
            id: tidyBanner
            objectName: "sidebarTrayTidyCard"
            visible: trayRoot.showTidyBanner
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            radius: Theme.radiusControl
            color: Theme.fillMuted
            border.width: Theme.borderWidth
            border.color: Theme.stroke

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 6
                spacing: 6

                Text {
                    id: tidyBannerText
                    objectName: "sidebarTrayTidyText"
                    Layout.fillWidth: true
                    text: trayRoot.tabManager ? trayRoot.tabManager.tidyNoticeText : ""
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }

                Rectangle {
                    id: tidyUndoBtn
                    objectName: "tidyUndoButton"
                    Layout.preferredWidth: tidyUndoLabel.implicitWidth + 12
                    Layout.preferredHeight: 22
                    radius: Theme.radiusClose + 1
                    color: tidyUndoMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.22) : Theme.withA(Theme.workspaceAccent, 0.12)

                    Text {
                        id: tidyUndoLabel
                        anchors.centerIn: parent
                        text: qsTr("Undo")
                        color: Theme.workspaceAccent
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: tidyUndoMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (trayRoot.tabManager)
                                trayRoot.tabManager.undoLastTidy()
                        }
                    }
                }

                Rectangle {
                    objectName: "tidyDismissButton"
                    Layout.preferredWidth: 20
                    Layout.preferredHeight: 20
                    radius: Theme.radiusClose
                    color: tidyDismissMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

                    Text {
                        anchors.centerIn: parent
                        text: "\u00D7"
                        color: tidyDismissMouse.containsMouse ? Theme.textPrimary : Theme.iconMuted
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: tidyDismissMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (trayRoot.tabManager)
                                trayRoot.tabManager.dismissTidyNotice()
                        }
                    }
                }
            }
        }

        // 3. Custom-chrome fallback error card (when Chrome.lastError fires in sidebar mode)
        Rectangle {
            id: chromeErrorBanner
            objectName: "sidebarTrayChromeErrorCard"
            visible: trayRoot.showChromeErrorBanner
            Layout.fillWidth: true
            Layout.preferredHeight: chromeErrRow.implicitHeight + 14
            radius: Theme.radiusControl
            color: Theme.fillMuted
            border.width: Theme.borderWidth
            border.color: Theme.withA(Theme.danger, 0.45)

            RowLayout {
                id: chromeErrRow
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 6
                anchors.topMargin: 7
                anchors.bottomMargin: 7
                spacing: 7

                Rectangle {
                    width: 7
                    height: 7
                    radius: 3.5
                    color: Theme.danger
                    Layout.alignment: Qt.AlignVCenter
                }

                Text {
                    Layout.fillWidth: true
                    text: trayRoot.chromeErrorMessage
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                }

                Rectangle {
                    Layout.preferredWidth: 20
                    Layout.preferredHeight: 20
                    Layout.alignment: Qt.AlignVCenter
                    radius: Theme.radiusClose
                    color: errDismissMouse.containsMouse ? Theme.inkA(0.10) : "transparent"

                    Text {
                        anchors.centerIn: parent
                        text: "\u00D7"
                        color: errDismissMouse.containsMouse ? Theme.textPrimary : Theme.iconMuted
                        font.family: Theme.fontFamily
                        font.pixelSize: 12
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    MouseArea {
                        id: errDismissMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: trayRoot.dismissChromeError()
                    }
                }
            }
        }

        // 4. Ardia-style Mini Media Player card directly above BottomStrip (RAV-30)
        MiniMediaPlayer {
            id: miniMediaPlayer
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            mediaController: trayRoot.mediaController
        }
    }
}
