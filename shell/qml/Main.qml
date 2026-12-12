import QtQuick
import QtQuick.Layouts

Window {
    id: root

    width: Theme.windowDefaultWidth
    height: Theme.windowDefaultHeight
    minimumWidth: Theme.windowMinWidth
    minimumHeight: Theme.windowMinHeight
    visible: true
    color: Theme.background
    title: qsTr("Ravel — Composed for Linux")

    RowLayout {
        anchors.fill: parent
        anchors.margins: Theme.spaceSm
        spacing: Theme.spaceSm

        // Collapsible sidebar placeholder (Workspaces / Essentials / Pinned Tabs)
        Rectangle {
            id: sidebarRail

            Layout.preferredWidth: Theme.sidebarWidth
            Layout.fillHeight: true
            radius: Theme.radiusMd
            color: Theme.surface
            border.width: Theme.borderWidth
            border.color: Theme.border

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: Theme.spaceMd
                spacing: Theme.spaceMd

                Text {
                    text: qsTr("Ravel")
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fontSizeLg
                    font.weight: Font.DemiBold
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: Theme.borderWidth
                    color: Theme.border
                }

                Text {
                    text: qsTr("Workspaces")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSizeSm
                    font.weight: Font.Medium
                }

                Rectangle {
                    Layout.fillWidth: true
                    height: Theme.spaceXl
                    radius: Theme.radiusSm
                    color: Theme.surfaceElevated
                    border.width: Theme.borderWidth
                    border.color: Theme.accent

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: Theme.spaceSm
                        text: qsTr("Default")
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fontSizeMd
                    }
                }

                Item {
                    Layout.fillHeight: true
                }

                Text {
                    text: qsTr("Automation: Off")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSizeSm
                }
            }
        }

        // Web viewport host placeholder (LibWebView surface embeds here in RAV-2)
        Rectangle {
            id: viewportHost

            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: Theme.radiusMd
            color: Theme.surfaceElevated
            border.width: Theme.borderWidth
            border.color: Theme.border

            ColumnLayout {
                anchors.centerIn: parent
                spacing: Theme.spaceSm

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Ravel — Composed for Linux")
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fontSizeTitle
                    font.weight: Font.DemiBold
                }

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Qt Quick Wayland shell ready for pinned Ladybird LibWebView embedding (RAV-2)")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSizeMd
                }
            }
        }
    }
}
