import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Tier-3 Zero-Chrome transient command bar (§6.3).
// Opens on Ctrl+L / Alt+D when `chrome = "none"` and `[zero_chrome] command_bar = true`:
// 560 px wide dark-glass PopoverCard centered 12 px from the top edge containing a
// subtle active-tab indicator and a focused UrlPill. Enter navigates and dismisses;
// Esc or clicking outside dismisses immediately and returns focus to the web view.
Item {
    id: cmdRoot

    property var tabManager: null
    property Item backdropSourceItem: null
    property bool open: false

    signal dismissed()

    function openBar() {
        if (RavelConfig.chromeMode !== "none" || !RavelConfig.zeroChromeCommandBar)
            return
        cmdRoot.open = true
        commandUrlPill.focusAndSelect()
    }

    function closeBar() {
        if (!cmdRoot.open)
            return
        cmdRoot.open = false
        cmdRoot.dismissed()
    }

    anchors.fill: parent
    z: 140
    visible: open || cardOpacityAnim.running

    // Click outside the floating card to dismiss immediately and return focus to web view
    MouseArea {
        id: backdropMouse
        objectName: "zeroChromeBackdrop"
        anchors.fill: parent
        visible: cmdRoot.open
        acceptedButtons: Qt.AllButtons
        onPressed: cmdRoot.closeBar()
    }

    Item {
        id: cardContainer
        objectName: "zeroChromeCommandCard"
        width: Math.min(560, Math.max(240, cmdRoot.width - 24))
        height: cardColumn.implicitHeight + 16
        x: Math.round((cmdRoot.width - width) / 2)
        y: cmdRoot.open ? 12 : (Motion.reducedMotion ? 12 : 8)
        scale: cmdRoot.open ? 1.0 : (Motion.reducedMotion ? 1.0 : 0.98)
        transformOrigin: Item.Top
        opacity: cmdRoot.open ? 1.0 : 0.0

        Behavior on y {
            enabled: !Motion.reducedMotion
            NumberAnimation {
                duration: cmdRoot.open ? Motion.quick : Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: cmdRoot.open ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        Behavior on scale {
            enabled: !Motion.reducedMotion
            NumberAnimation {
                duration: cmdRoot.open ? Motion.quick : Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: cmdRoot.open ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        Behavior on opacity {
            enabled: Motion.fadesAllowed
            OpacityAnimator {
                id: cardOpacityAnim
                duration: cmdRoot.open
                    ? (Motion.reducedMotion ? Motion.fade(Motion.reducedFade) : Motion.fade(140))
                    : Motion.fade(90)
                easing.type: Easing.BezierSpline
                easing.bezierCurve: cmdRoot.open ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        SoftShadow {
            objectName: "zeroChromeSoftShadow"
            anchors.fill: parent
            radius: Theme.radiusControl
            blurSigma: 14.0
            spread: 32.0
            offsetY: 8.0
            active: cmdRoot.visible && cardContainer.opacity > 0.01
        }

        FrostedBackdrop {
            id: cmdFrostedBackdrop
            objectName: "zeroChromeFrostedBackdrop"
            anchors.fill: parent
            sourceItem: cmdRoot.backdropSourceItem
                ? cmdRoot.backdropSourceItem
                : (Window.window && Window.window.canvasBackdropSource ? Window.window.canvasBackdropSource : null)
            active: cmdRoot.visible && cardContainer.opacity > 0.01
            sourceOffsetX: cardContainer.x
            sourceOffsetY: cardContainer.y
            radius: Theme.radiusControl
            borderWidth: Theme.borderWidth
        }

        Item {
            anchors.fill: parent

            // Prevent clicks inside card padding from falling through to backdropMouse
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.AllButtons
                onPressed: function(mouse) { mouse.accepted = true }
            }

            ColumnLayout {
                id: cardColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 8
                spacing: 6

                // Subtle active-tab indicator header
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    Rectangle {
                        width: 7
                        height: 7
                        radius: 3.5
                        color: Theme.workspaceAccent
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Text {
                        Layout.fillWidth: true
                        text: {
                            if (!cmdRoot.tabManager)
                                return qsTr("New Tab")
                            var t = cmdRoot.tabManager.activeTitle
                            return (t && t.length > 0) ? t : qsTr("New Tab")
                        }
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }

                    Text {
                        visible: cmdRoot.tabManager !== null && cmdRoot.tabManager.workspaceCount > 1
                        text: cmdRoot.tabManager ? cmdRoot.tabManager.activeWorkspaceName : ""
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightSemiBold
                        font.hintingPreference: Font.PreferNoHinting
                        textFormat: Text.PlainText
                    }
                }

                UrlPill {
                    id: commandUrlPill
                    objectName: "zeroChromeUrlPill"
                    Layout.fillWidth: true
                    quickActionsEnabled: false
                    url: cmdRoot.tabManager ? cmdRoot.tabManager.activeUrl : ""
                    isLoading: cmdRoot.tabManager ? cmdRoot.tabManager.activeIsLoading : false
                    loadProgress: cmdRoot.tabManager ? cmdRoot.tabManager.activeLoadProgress : 0.0
                    readerState: cmdRoot.tabManager ? cmdRoot.tabManager.activeReaderState : "off"
                    readerMinutes: cmdRoot.tabManager ? cmdRoot.tabManager.activeReaderMinutes : 0
                    onReaderToggleRequested: {
                        if (cmdRoot.tabManager)
                            cmdRoot.tabManager.toggleReaderModeActive()
                    }
                    onNavigate: function(rawUrl) {
                        if (cmdRoot.tabManager)
                            cmdRoot.tabManager.navigateActive(rawUrl)
                        cmdRoot.closeBar()
                    }
                    onCancelEdit: cmdRoot.closeBar()
                }
            }
        }
    }
}
