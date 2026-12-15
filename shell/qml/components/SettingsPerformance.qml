import QtQuick
import Ravel.Shell

// RAV-51 Performance page. Until RAV-48's sleep engine lands this holds the Memory & Power
// card that used to live on Tabs, so nothing is lost; RAV-48 step 4 replaces it with the
// stat tiles, level defaults and the tab table (docs/design/rav-51-settings.md §1.2).
Column {
    id: performanceRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var pageHost: null

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Memory & Power (RAV-7) ----
    SettingsCard {
        groupTitle: qsTr("Memory & Power")

        SettingsRow {
            objectName: "settingsRow_lifecycle_enabled"
            title: qsTr("Automatic Tab Freezing")
            subtitle: qsTr("Pause idle background tabs to save battery and memory.")
            stacked: performanceRoot.stacked
            showDivider: false
            clickableRow: true
            rowEnabled: performanceRoot.controlsEnabled
            onRowClicked: RavelConfig.setLifecycleEnabled(!RavelConfig.lifecycleEnabled)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_enabled"
                currentValue: RavelConfig.lifecycleEnabled
                onActivated: function(v) { RavelConfig.setLifecycleEnabled(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_freeze_after"
            title: qsTr("Pause Idle Tabs After")
            stacked: performanceRoot.stacked
            rowEnabled: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled

            SettingsDropdown {
                objectName: "settingsControl_lifecycle_freeze_after"
                clampContainer: performanceRoot.clampContainer
                currentValue: RavelConfig.lifecycleFreezeAfter
                model: [
                    { value: "30s", label: qsTr("30 seconds") },
                    { value: "1m", label: qsTr("1 minute") },
                    { value: "2m", label: qsTr("2 minutes") },
                    { value: "5m", label: qsTr("5 minutes") },
                    { value: "10m", label: qsTr("10 minutes") },
                    { value: "30m", label: qsTr("30 minutes") },
                    { value: "never", label: qsTr("Never") }
                ]
                onActivated: function(v) { RavelConfig.setLifecycleFreezeAfter(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_discard_after"
            title: qsTr("Unload Inactive Tabs After")
            stacked: performanceRoot.stacked
            rowEnabled: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled

            SettingsDropdown {
                objectName: "settingsControl_lifecycle_discard_after"
                clampContainer: performanceRoot.clampContainer
                currentValue: RavelConfig.lifecycleDiscardAfter
                model: [
                    { value: "5m", label: qsTr("5 minutes") },
                    { value: "15m", label: qsTr("15 minutes") },
                    { value: "30m", label: qsTr("30 minutes") },
                    { value: "1h", label: qsTr("1 hour") },
                    { value: "2h", label: qsTr("2 hours") },
                    { value: "never", label: qsTr("Never") }
                ]
                onActivated: function(v) { RavelConfig.setLifecycleDiscardAfter(String(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_psi_discard"
            title: qsTr("Free Memory Under Pressure")
            subtitle: qsTr("Automatically unload idle tabs when system memory runs low.")
            stacked: performanceRoot.stacked
            clickableRow: true
            rowEnabled: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled
            onRowClicked: RavelConfig.setLifecyclePsiDiscard(!RavelConfig.lifecyclePsiDiscard)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_psi_discard"
                currentValue: RavelConfig.lifecyclePsiDiscard
                onActivated: function(v) { RavelConfig.setLifecyclePsiDiscard(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_exempt_pinned"
            title: qsTr("Keep Pinned & Essential Tabs Awake")
            stacked: performanceRoot.stacked
            clickableRow: true
            rowEnabled: performanceRoot.controlsEnabled
            onRowClicked: RavelConfig.setLifecycleExemptPinned(!RavelConfig.lifecycleExemptPinned)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_exempt_pinned"
                currentValue: RavelConfig.lifecycleExemptPinned
                onActivated: function(v) { RavelConfig.setLifecycleExemptPinned(Boolean(v)) }
            }
        }

        SettingsRow {
            objectName: "settingsRow_lifecycle_exempt_audio"
            title: qsTr("Keep Tabs Playing Audio Awake")
            stacked: performanceRoot.stacked
            clickableRow: true
            rowEnabled: performanceRoot.controlsEnabled
            onRowClicked: RavelConfig.setLifecycleExemptAudio(!RavelConfig.lifecycleExemptAudio)

            SettingsToggle {
                objectName: "settingsControl_lifecycle_exempt_audio"
                currentValue: RavelConfig.lifecycleExemptAudio
                onActivated: function(v) { RavelConfig.setLifecycleExemptAudio(Boolean(v)) }
            }
        }

        Item {
            width: parent.width
            implicitHeight: statusCaption.implicitHeight + 18
            height: implicitHeight

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                anchors.top: parent.top
                height: 1
                color: Theme.settingsRowDivider
            }

            Text {
                id: statusCaption
                objectName: "settingsLifecycleStatusCaption"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                anchors.verticalCenter: parent.verticalCenter
                text: {
                    if (!RavelConfig.lifecycleEnabled)
                        return qsTr("Automatic tab freezing is off")
                    if (TabLifecycleManager.freezeAvailable) {
                        return qsTr("Pausing on \u00B7 %1 paused \u00B7 %2 unloaded")
                            .arg(TabLifecycleManager.frozenTabCount)
                            .arg(TabLifecycleManager.discardedTabCount)
                    }
                    return qsTr("Unloading only (pausing isn't supported here) \u00B7 %1 unloaded")
                        .arg(TabLifecycleManager.discardedTabCount)
                }
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightRegular
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
            }
        }
    }

    SettingsResetFooter {
        label: qsTr("Reset Performance")
        category: "lifecycle"
        enabledState: performanceRoot.controlsEnabled
    }
}
