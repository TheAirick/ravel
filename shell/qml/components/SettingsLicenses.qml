import QtQuick
import Ravel.Shell

// RAV-51 §7 About › Open-source licenses. One expandable row per component Ravel ships; the
// license text is bundled in the binary (qrc:/qt/qml/Ravel/Shell/licenses/<key>.txt).
Column {
    id: licensesRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var tabManager: null
    property var pageHost: null
    property string expandedKey: ""

    readonly property var components: [
        { key: "ladybird", name: "Ladybird", license: "BSD 2-Clause", what: qsTr("Web engine") },
        { key: "qt", name: "Qt", license: "LGPL-3.0", what: qsTr("Interface toolkit") },
        { key: "inter", name: "Inter", license: "SIL OFL 1.1", what: qsTr("Interface typeface") },
        { key: "lucide", name: "Lucide", license: "ISC", what: qsTr("Icons") },
        { key: "tomlplusplus", name: "toml++", license: "MIT", what: qsTr("Settings file reader") },
        { key: "easylist", name: "EasyList", license: "GPL-3.0 / CC BY-SA 3.0", what: qsTr("Ad, tracker, and cookie-notice block lists (the EasyList authors)") }
    ]

    width: parent ? parent.width : 0
    spacing: 18

    Text {
        width: parent.width
        wrapMode: Text.WordWrap
        text: qsTr("Ravel is built on these open-source projects. Select one to read its license.")
        color: Theme.textSecondary
        font.family: Theme.fontFamily
        font.pixelSize: 13
        font.hintingPreference: Font.PreferNoHinting
    }

    SettingsCard {
        objectName: "settingsCard_about_licenses_list"

        Repeater {
            model: licensesRoot.components

            Column {
                id: licenseEntry
                required property var modelData
                required property int index
                readonly property bool expanded: licensesRoot.expandedKey === modelData.key
                width: parent ? parent.width : 0

                SettingsRow {
                    objectName: "settingsRow_license_" + licenseEntry.modelData.key
                    width: parent.width
                    title: licenseEntry.modelData.name
                    subtitle: licenseEntry.modelData.what + " · " + licenseEntry.modelData.license
                    clickableRow: true
                    showDivider: licenseEntry.index > 0
                    onRowClicked: licensesRoot.expandedKey = licenseEntry.expanded ? "" : licenseEntry.modelData.key

                    WonderIcon {
                        name: "chevron-down"
                        opticalSize: 14
                        color: Theme.textTertiary
                        rotation: licenseEntry.expanded ? 180 : 0
                        Behavior on rotation { NumberAnimation { duration: Motion.fast } }
                    }
                }

                Rectangle {
                    visible: licenseEntry.expanded
                    width: parent.width - 28
                    x: 14
                    height: visible ? Math.min(licenseText.implicitHeight + 20, 320) : 0
                    radius: 8
                    color: Theme.inkA(0.04)
                    border.width: 1
                    border.color: Theme.inkA(0.06)
                    clip: true

                    Flickable {
                        anchors.fill: parent
                        anchors.margins: 10
                        contentHeight: licenseText.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        clip: true

                        TextEdit {
                            id: licenseText
                            objectName: "settingsLicenseText_" + licenseEntry.modelData.key
                            width: parent.width
                            readOnly: true
                            selectByMouse: true
                            wrapMode: TextEdit.WordWrap
                            textFormat: TextEdit.PlainText
                            text: licenseEntry.expanded ? BuildInfo.licenseText(licenseEntry.modelData.key) : ""
                            color: Theme.textSecondary
                            font.family: "monospace"
                            font.pixelSize: 11
                        }
                    }
                }

                Item { width: 1; height: licenseEntry.expanded ? 12 : 0 }
            }
        }
    }
}
