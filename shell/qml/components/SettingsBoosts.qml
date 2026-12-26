import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// RAV-51 Site Boosts page (moved out of Appearance): Enable, custom scripts, and one row per site.
SettingsBoostsRows {
    id: boostsRoot

    property var pageHost: null

    property string boostCreateFeedback: ""
    property bool boostCreateFeedbackError: false

    function submitCreateBoost() {
        var res = BoostsManager.createStarterBoost(boostDomainInput.text)
        if (res && res.ok) {
            boostDomainInput.text = ""
            boostCreateFeedbackError = false
            boostCreateFeedback = res.created
                ? qsTr("Created boost for %1").arg(String(res.domain || ""))
                : qsTr("Boost for %1 already exists").arg(String(res.domain || ""))
        } else {
            boostCreateFeedbackError = true
            boostCreateFeedback = (res && res.error)
                ? String(res.error)
                : qsTr("Enter a valid website domain.")
        }
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Site Boosts group (RAV-12) ----
    SettingsCard {
        objectName: "settingsCard_boosts"
        groupTitle: qsTr("Site Boosts")

        Repeater { model: 1; delegate: boostsRoot.row_boosts_enabled }

        Repeater { model: 1; delegate: boostsRoot.row_boosts_allow_js }
    }

    // ---- Sites: one row per boosted domain ----
    SettingsCard {
        objectName: "settingsCard_boost_sites"
        groupTitle: qsTr("Sites")

        Repeater {
            id: boostDomainsRepeater
            model: boostsRoot.boostDomains

            delegate: boostsRoot.row_boost_
        }

        // Create starter boost & open boosts folder row (responsive down to 280 px)
        Item {
            id: boostsManageRow
            objectName: "settingsRow_boosts_manage"
            width: parent ? parent.width : 0
            implicitHeight: boostsManageCol.implicitHeight + 24
            height: implicitHeight

            Rectangle {
                visible: boostsRoot.boostDomains.length > 0
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                height: 1
                color: Theme.settingsRowDivider
            }

            Column {
                id: boostsManageCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                spacing: 8

                Text {
                    width: parent.width
                    text: boostsRoot.boostDomains.length > 0
                        ? qsTr("Add another site boost or edit files in %1").arg(BoostsManager.boostsDirDisplayPath)
                        : qsTr("No site boosts yet. Create one below or add files in %1").arg(BoostsManager.boostsDirDisplayPath)
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }

                Flow {
                    width: parent.width
                    spacing: 8

                    Rectangle {
                        id: boostInputBox
                        width: boostsRoot.stacked
                            ? parent.width
                            : Math.max(160, Math.min(240, parent.width - createBoostBtn.width - openBoostsBtn.width - 16))
                        height: 30
                        radius: 6
                        color: Theme.fillMuted
                        border.width: 1
                        border.color: boostDomainInput.activeFocus ? Theme.focusRing : Theme.stroke

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            visible: boostDomainInput.text.length === 0
                            text: qsTr("example.com or paste URL")
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            elide: Text.ElideRight
                        }

                        TextInput {
                            id: boostDomainInput
                            objectName: "settingsInput_boostDomain"
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.textPrimary
                            selectionColor: Theme.workspaceAccent
                            selectedTextColor: Theme.accentText
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                            clip: true
                            enabled: boostsRoot.controlsEnabled
                            onAccepted: boostsRoot.submitCreateBoost()
                        }
                    }

                    Rectangle {
                        id: createBoostBtn
                        objectName: "settingsButton_createBoost"
                        width: createBoostLabel.implicitWidth + 18
                        height: 30
                        radius: 6
                        color: createBoostMouse.pressed
                            ? Theme.fillPressed
                            : (createBoostMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: createBoostBtn.activeFocus ? Theme.focusRing : Theme.stroke
                        opacity: boostsRoot.controlsEnabled ? 1.0 : 0.45
                        activeFocusOnTab: visible && boostsRoot.controlsEnabled

                        Keys.onSpacePressed: boostsRoot.submitCreateBoost()
                        Keys.onReturnPressed: boostsRoot.submitCreateBoost()

                        Text {
                            id: createBoostLabel
                            anchors.centerIn: parent
                            text: qsTr("Create Boost")
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: createBoostMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: boostsRoot.controlsEnabled
                            cursorShape: Qt.PointingHandCursor
                            onClicked: boostsRoot.submitCreateBoost()
                        }
                    }

                    Rectangle {
                        id: openBoostsBtn
                        objectName: "settingsButton_openBoostsFolder"
                        width: openBoostsLabel.implicitWidth + 18
                        height: 30
                        radius: 6
                        color: openBoostsMouse.pressed
                            ? Theme.fillPressed
                            : (openBoostsMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: openBoostsBtn.activeFocus ? Theme.focusRing : Theme.stroke
                        activeFocusOnTab: visible

                        Keys.onSpacePressed: BoostsManager.openBoostsFolder()
                        Keys.onReturnPressed: BoostsManager.openBoostsFolder()

                        Text {
                            id: openBoostsLabel
                            anchors.centerIn: parent
                            text: qsTr("Open Boosts Folder")
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: openBoostsMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: BoostsManager.openBoostsFolder()
                        }
                    }
                }

                Text {
                    objectName: "settingsText_boostFeedback"
                    visible: boostsRoot.boostCreateFeedback.length > 0
                    width: parent.width
                    text: boostsRoot.boostCreateFeedback
                    color: boostsRoot.boostCreateFeedbackError ? Theme.danger : Theme.workspaceAccent
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                    wrapMode: Text.WordWrap
                }
            }
        }
    }

    SettingsResetFooter {
        label: qsTr("Reset Site Boosts")
        category: "boosts"
        enabledState: boostsRoot.controlsEnabled
    }
}
