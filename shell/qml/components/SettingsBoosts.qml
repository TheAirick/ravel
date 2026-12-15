import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// RAV-51 Site Boosts page (moved out of Appearance): Enable, custom scripts, and one row per site.
Column {
    id: boostsRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var pageHost: null

    readonly property var boostDomains: BoostsManager.discoveredDomains || []
    property string boostCreateFeedback: ""
    property bool boostCreateFeedbackError: false

    function formatBoostKinds(entry) {
        if (!entry)
            return ""
        var hasCss = Boolean(entry.hasCss)
        var hasJs = Boolean(entry.hasJs)
        if (hasCss && hasJs)
            return qsTr("Style \u00B7 Script")
        if (hasCss)
            return qsTr("Style")
        if (hasJs)
            return qsTr("Script")
        return ""
    }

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

        SettingsRow {
            objectName: "settingsRow_boosts_enabled"
            title: qsTr("Enable Site Boosts")
            subtitle: qsTr("Apply your custom per-site styles automatically with live reload.")
            stacked: boostsRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: boostsRoot.controlsEnabled
            onRowClicked: RavelConfig.setBoostsEnabled(!RavelConfig.boostsEnabled)

            SettingsToggle {
                objectName: "settingsControl_boosts_enabled"
                enabled: boostsRoot.controlsEnabled
                currentValue: RavelConfig.boostsEnabled
                onActivated: function(val) {
                    RavelConfig.setBoostsEnabled(Boolean(val))
                }
            }
        }

        SettingsRow {
            objectName: "settingsRow_boosts_allow_js"
            title: qsTr("Allow Custom Scripts")
            subtitle: qsTr("Off by default for safety. Lets matching script files run when a page finishes loading.")
            stacked: boostsRoot.stacked
            showDivider: true
            clickableRow: true
            rowEnabled: boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
            onRowClicked: RavelConfig.setBoostsAllowJs(!RavelConfig.boostsAllowJs)

            SettingsToggle {
                objectName: "settingsControl_boosts_allow_js"
                enabled: boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
                currentValue: RavelConfig.boostsAllowJs
                onActivated: function(val) {
                    RavelConfig.setBoostsAllowJs(Boolean(val))
                }
            }
        }
    }

    // ---- Sites: one row per boosted domain ----
    SettingsCard {
        objectName: "settingsCard_boost_sites"
        groupTitle: qsTr("Sites")

        Repeater {
            id: boostDomainsRepeater
            model: boostsRoot.boostDomains

            delegate: SettingsRow {
                id: boostDomainRow
                required property var modelData
                objectName: "settingsRow_boost_" + String(modelData.domain || "")
                title: String(modelData.domain || "")
                subtitle: boostsRoot.formatBoostKinds(modelData)
                required property int index
                stacked: boostsRoot.stacked
                showDivider: index > 0
                clickableRow: true
                rowEnabled: boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
                onRowClicked: BoostsManager.setDomainEnabled(String(modelData.domain || ""), !Boolean(modelData.enabled))

                SettingsToggle {
                    objectName: "settingsControl_boost_" + String(boostDomainRow.modelData.domain || "")
                    enabled: boostsRoot.controlsEnabled && RavelConfig.boostsEnabled
                    currentValue: Boolean(boostDomainRow.modelData.enabled)
                    onActivated: function(val) {
                        BoostsManager.setDomainEnabled(String(boostDomainRow.modelData.domain || ""), Boolean(val))
                    }
                }
            }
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
