import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Domain chip list + add input with inline validation (§2.5 & §2.6 D).
Column {
    id: chipsRoot

    property var domains: []
    property string errorMessage: ""
    property bool strictAutomationMode: false
    property bool privacySiteMode: false
    property bool uploadFolderMode: false
    property string placeholderText: qsTr("netflix.com or *.spotify.com")
    property string emptyText: qsTr("No sites yet. Add one here, or right-click the address bar on any site.")
    property string invalidErrorText: qsTr("Use a domain like netflix.com or *.spotify.com")

    signal domainAdded(string normalizedDomain)
    signal domainRemoved(string exactPattern)

    function tryAddDomain() {
        var raw = domainInput.text.trim()
        if (raw.length === 0) {
            errorMessage = ""
            return
        }
        var normalized = uploadFolderMode
            ? RavelConfig.normalizeAutomationUploadFolder(raw)
            : (privacySiteMode
                ? RavelConfig.normalizePrivacySite(raw)
                : (strictAutomationMode
                    ? RavelConfig.normalizeAutomationDomain(raw)
                    : RavelConfig.normalizeFallbackDomain(raw)))
        if (normalized.length === 0) {
            errorMessage = invalidErrorText
            return
        }
        if (domains && domains.indexOf(normalized) >= 0) {
            errorMessage = qsTr("Already in the list")
            return
        }
        errorMessage = ""
        domainInput.text = ""
        domainAdded(normalized)
    }

    width: parent ? parent.width : 0
    spacing: 10

    // Empty state
    Text {
        visible: !chipsRoot.domains || chipsRoot.domains.length === 0
        width: parent.width
        textFormat: Text.PlainText
        text: chipsRoot.emptyText
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall + 1
        font.hintingPreference: Font.PreferNoHinting
        wrapMode: Text.WordWrap
    }

    // Domain chips Flow
    Flow {
        visible: chipsRoot.domains && chipsRoot.domains.length > 0
        width: parent.width
        spacing: 6

        Repeater {
            model: chipsRoot.domains

            delegate: Rectangle {
                id: chip
                required property string modelData

                implicitWidth: Math.min(chipsRoot.width, chipRow.implicitWidth + 16)
                width: implicitWidth
                height: 24
                radius: 12
                color: Theme.inkA(0.07)
                border.width: 1
                border.color: Theme.settingsControlRim

                Row {
                    id: chipRow
                    anchors.centerIn: parent
                    spacing: 6

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, Math.max(40, chipsRoot.width - 42))
                        textFormat: Text.PlainText
                        text: chip.modelData
                        color: Theme.textPrimary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.weight: Theme.fontWeightRegular
                        font.hintingPreference: Font.PreferNoHinting
                        elide: Text.ElideRight
                    }

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 16
                        height: 16
                        radius: 8
                        color: removeMouse.containsMouse ? Theme.withA(Theme.danger, 0.18) : "transparent"

                        WonderIcon {
                            anchors.centerIn: parent
                            name: "close"
                            opticalSize: 16
                            color: removeMouse.containsMouse ? Theme.danger : Theme.textSecondary
                        }

                        MouseArea {
                            id: removeMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: chipsRoot.enabled
                            cursorShape: Qt.PointingHandCursor
                            onClicked: chipsRoot.domainRemoved(chip.modelData)
                        }
                    }
                }
            }
        }
    }

    // Input + Add button row
    RowLayout {
        width: parent.width
        spacing: 8

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 30
            radius: Theme.radiusControl
            color: Theme.fillMuted
            border.width: domainInput.activeFocus || chipsRoot.errorMessage.length > 0 ? 1.5 : 1
            border.color: chipsRoot.errorMessage.length > 0
                ? Theme.danger
                : (domainInput.activeFocus ? Theme.focusRing : Theme.stroke)

            Text {
                visible: domainInput.text.length === 0
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                textFormat: Text.PlainText
                text: chipsRoot.placeholderText
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
            }

            TextInput {
                id: domainInput
                objectName: "fallbackDomainInput"
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                verticalAlignment: TextInput.AlignVCenter
                color: Theme.textPrimary
                selectionColor: Theme.workspaceAccent
                selectedTextColor: Theme.accentText
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.hintingPreference: Font.PreferNoHinting
                selectByMouse: true
                clip: true
                enabled: chipsRoot.enabled
                onTextEdited: chipsRoot.errorMessage = ""
                onAccepted: chipsRoot.tryAddDomain()
            }
        }

        Rectangle {
            objectName: "fallbackDomainAddButton"
            Layout.preferredWidth: addBtnLabel.implicitWidth + 20
            Layout.preferredHeight: 30
            radius: Theme.radiusControl
            color: addMouse.pressed
                ? Theme.withA(Theme.workspaceAccent, 0.85)
                : Theme.workspaceAccent
            opacity: chipsRoot.enabled ? 1.0 : 0.5

            Text {
                id: addBtnLabel
                anchors.centerIn: parent
                text: qsTr("Add")
                color: Theme.accentText
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: addMouse
                anchors.fill: parent
                enabled: chipsRoot.enabled
                cursorShape: Qt.PointingHandCursor
                onClicked: chipsRoot.tryAddDomain()
            }
        }
    }

    // Inline error
    Text {
        visible: chipsRoot.errorMessage.length > 0
        width: parent.width
        textFormat: Text.PlainText
        text: chipsRoot.errorMessage
        color: Theme.danger
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.hintingPreference: Font.PreferNoHinting
        wrapMode: Text.WordWrap
    }
}
