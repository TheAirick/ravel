import QtQuick
import QtQuick.Layouts
import Ravel.Shell

Window {
    id: root

    property string initialUrl: ""

    width: Theme.windowDefaultWidth
    height: Theme.windowDefaultHeight
    minimumWidth: Theme.windowMinWidth
    minimumHeight: Theme.windowMinHeight
    visible: true
    color: Theme.background
    title: webView.title.length > 0 ? (webView.title + " — Ravel") : qsTr("Ravel")

    Shortcut {
        sequences: ["Ctrl+L", "Alt+D"]
        onActivated: {
            urlInput.forceActiveFocus()
            urlInput.selectAll()
        }
    }

    Shortcut {
        sequence: "Alt+Left"
        onActivated: webView.goBack()
    }

    Shortcut {
        sequence: "Alt+Right"
        onActivated: webView.goForward()
    }

    Shortcut {
        sequences: [StandardKey.Refresh, "F5"]
        onActivated: webView.reload()
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Slim top navigation strip
        Rectangle {
            id: topBar

            Layout.fillWidth: true
            Layout.preferredHeight: Theme.topBarHeight
            color: Theme.surface

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.spaceSm
                anchors.rightMargin: Theme.spaceSm
                spacing: Theme.spaceXs

                // Back button
                Rectangle {
                    Layout.preferredWidth: Theme.navButtonSize
                    Layout.preferredHeight: Theme.navButtonSize
                    radius: Theme.radiusSm
                    color: backMouse.containsMouse && webView.canGoBack ? Theme.surfaceHover : "transparent"

                    Text {
                        anchors.centerIn: parent
                        text: "\u2190"
                        color: webView.canGoBack ? Theme.textPrimary : Theme.textDisabled
                        font.pixelSize: Theme.fontSizeLg
                    }

                    MouseArea {
                        id: backMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: webView.canGoBack
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: webView.goBack()
                    }
                }

                // Forward button
                Rectangle {
                    Layout.preferredWidth: Theme.navButtonSize
                    Layout.preferredHeight: Theme.navButtonSize
                    radius: Theme.radiusSm
                    color: forwardMouse.containsMouse && webView.canGoForward ? Theme.surfaceHover : "transparent"

                    Text {
                        anchors.centerIn: parent
                        text: "\u2192"
                        color: webView.canGoForward ? Theme.textPrimary : Theme.textDisabled
                        font.pixelSize: Theme.fontSizeLg
                    }

                    MouseArea {
                        id: forwardMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: webView.canGoForward
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: webView.goForward()
                    }
                }

                // Reload / Stop button
                Rectangle {
                    Layout.preferredWidth: Theme.navButtonSize
                    Layout.preferredHeight: Theme.navButtonSize
                    radius: Theme.radiusSm
                    color: reloadMouse.containsMouse ? Theme.surfaceHover : "transparent"

                    Text {
                        anchors.centerIn: parent
                        text: webView.isLoading ? "\u2715" : "\u21BB"
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fontSizeMd
                    }

                    MouseArea {
                        id: reloadMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (webView.isLoading)
                                webView.stopLoading()
                            else
                                webView.reload()
                        }
                    }
                }

                // Editable URL bar
                Rectangle {
                    id: urlBar

                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.urlBarHeight
                    Layout.leftMargin: Theme.spaceXs
                    Layout.rightMargin: Theme.spaceXs
                    radius: Theme.radiusSm
                    color: Theme.surfaceElevated
                    border.width: Theme.borderWidth
                    border.color: urlInput.activeFocus ? Theme.accent : Theme.border

                    TextInput {
                        id: urlInput

                        anchors.fill: parent
                        anchors.leftMargin: Theme.spaceSm
                        anchors.rightMargin: Theme.spaceSm
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.textPrimary
                        selectionColor: Theme.accent
                        selectedTextColor: Theme.background
                        font.pixelSize: Theme.fontSizeMd
                        clip: true
                        selectByMouse: true
                        text: webView.url

                        onAccepted: {
                            var target = text.trim()
                            if (target.length > 0) {
                                webView.loadUrl(target)
                                webView.forceActiveFocus()
                            }
                        }

                        Keys.onEscapePressed: {
                            text = webView.url
                            webView.forceActiveFocus()
                        }

                        Connections {
                            target: webView
                            function onUrlChanged() {
                                if (!urlInput.activeFocus)
                                    urlInput.text = webView.url
                            }
                        }
                    }

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: Theme.spaceSm
                        text: qsTr("Enter URL or address...")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fontSizeMd
                        visible: urlInput.text.length === 0 && !urlInput.activeFocus
                    }
                }

                // Subtle loading badge / Home trigger
                Rectangle {
                    Layout.preferredHeight: Theme.navButtonSize
                    Layout.preferredWidth: brandLabel.implicitWidth + Theme.spaceMd
                    radius: Theme.radiusSm
                    color: homeMouse.containsMouse ? Theme.surfaceHover : "transparent"

                    Text {
                        id: brandLabel
                        anchors.centerIn: parent
                        text: qsTr("Ravel")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fontSizeSm
                        font.weight: Font.Medium
                    }

                    MouseArea {
                        id: homeMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: webView.loadStartPage()
                    }
                }
            }

            // Bottom hairline divider + loading indicator
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: Theme.borderWidth
                color: Theme.border
            }

            Rectangle {
                id: loadingIndicator
                anchors.bottom: parent.bottom
                height: Theme.loadingBarHeight
                width: topBar.width * 0.28
                color: Theme.accent
                visible: webView.isLoading

                NumberAnimation on x {
                    from: -loadingIndicator.width
                    to: topBar.width
                    duration: 1100
                    loops: Animation.Infinite
                    running: webView.isLoading
                }
            }
        }

        // Full-bleed live Ladybird web view
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            RavelWebViewItem {
                id: webView
                objectName: "webView"
                anchors.fill: parent
                initialUrl: root.initialUrl
            }

            // Link hover preview pill (fallback for qsg-texture / offscreen / non-Wayland;
            // in wayland-dmabuf mode RavelWebViewItem draws the pill on a Wayland overlay
            // subsurface above the page so hovering links never triggers a GPU<->CPU switch)
            Rectangle {
                id: hoverPreviewPill
                objectName: "hoverPreviewPill"
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.margins: Theme.spaceSm
                height: Theme.rowHeight - Theme.spaceXs
                width: Math.min(hoverText.implicitWidth + Theme.spaceMd, parent.width - Theme.spaceMd)
                radius: Theme.radiusSm
                color: Theme.surface
                border.width: Theme.borderWidth
                border.color: Theme.border
                visible: webView.hoveredUrl.length > 0 && webView.presentationMode !== "wayland-dmabuf"

                Text {
                    id: hoverText
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: Theme.spaceSm
                    anchors.rightMargin: Theme.spaceSm
                    text: webView.hoveredUrl
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSizeSm
                    elide: Text.ElideMiddle
                }
            }
        }
    }
}
