import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "SettingsIndex.js" as SettingsIndex

SettingsRows {
    id: performanceRoot

    // ---- Sleep-level dropdown values ("doze", "unload:30m", ...) ----
    readonly property var unloadChoices: [
        { value: "15m", label: qsTr("15 minutes") },
        { value: "30m", label: qsTr("30 minutes") },
        { value: "1h", label: qsTr("1 hour") },
        { value: "2h", label: qsTr("2 hours") },
        { value: "4h", label: qsTr("4 hours") }
    ]
    function levelModel(current: string): var {
        var m = [
            { value: "always-awake", label: qsTr("Always awake") },
            { value: "doze", label: qsTr("Doze") },
            { value: "freeze", label: qsTr("Freeze") }
        ]
        var known = false
        for (var i = 0; i < performanceRoot.unloadChoices.length; ++i) {
            var c = performanceRoot.unloadChoices[i]
            m.push({ value: "unload:" + c.value, label: qsTr("Unload after %1").arg(c.label) })
            if (current === "unload:" + c.value)
                known = true
        }
        if (current.indexOf("unload:") === 0 && !known)
            m.push({ value: current, label: qsTr("Unload after %1").arg(SettingsIndex.durationLabel(current.slice(7))) })
        m.push({ value: "custom", label: qsTr("Custom…") })
        return m
    }
    function kindValue(kind: string, revision: int): string {
        var info = TabLifecycleManager.kindSleepInfo(kind)
        var level = String(info.level || "")
        if (level === "unload")
            return "unload:" + String(info.unloadAfter || "15m")
        return level
    }
    function memoryBudgetModel(current: string): var {
        var choices = [
            { value: "auto", label: qsTr("Automatic (%1)").arg(RavelConfig.lifecycleAutoMemoryBudgetLabel) },
            { value: "2gb", label: qsTr("2 GB") },
            { value: "3gb", label: qsTr("3 GB") },
            { value: "4gb", label: qsTr("4 GB") },
            { value: "6gb", label: qsTr("6 GB") },
            { value: "8gb", label: qsTr("8 GB") },
            { value: "12gb", label: qsTr("12 GB") },
            { value: "16gb", label: qsTr("16 GB") },
            { value: "off", label: qsTr("No limit") }
        ]
        var known = false
        for (var i = 0; i < choices.length; ++i) {
            if (choices[i].value === current) {
                known = true
                break
            }
        }
        if (current.length > 0 && !known) {
            var pretty = current.replace(/gb$/i, " GB").replace(/mb$/i, " MB")
            choices.splice(choices.length - 1, 0, { value: current, label: pretty })
        }
        return choices
    }
    function applyKind(kind: string, value: string): bool {
        if (value.indexOf("unload:") === 0)
            return TabLifecycleManager.setKindSleepLevel(kind, "unload", value.slice(7))
        return TabLifecycleManager.setKindSleepLevel(kind, value, "")
    }

    component KindLevelRow: SettingsRow {
        id: kindRow
        property string tabKind: ""
        required property var page
        readonly property string currentLevelValue: kindRow.page.kindValue(kindRow.tabKind, kindRow.page.rev)
        property bool editingCustom: false
        stacked: kindRow.page.stacked
        rowEnabled: kindRow.page.controlsEnabled && RavelConfig.lifecycleEnabled

        Item {
            implicitWidth: kindRow.editingCustom ? customField.implicitWidth : kindDropdown.implicitWidth
            implicitHeight: Theme.settingsDropdownH
            width: implicitWidth
            height: implicitHeight

            SettingsDropdown {
                id: kindDropdown
                objectName: "settingsControl_lifecycle_" + kindRow.tabKind
                visible: !kindRow.editingCustom
                clampContainer: kindRow.page.clampContainer
                minButtonWidth: 120
                currentValue: kindRow.currentLevelValue
                model: kindRow.page.levelModel(kindRow.currentLevelValue)
                onActivated: function(v) {
                    var value = String(v)
                    if (value === "custom") {
                        kindRow.editingCustom = true
                        customInput.text = ""
                        customInput.forceActiveFocus()
                        return
                    }
                    kindRow.page.applyKind(kindRow.tabKind, value)
                }
            }

            // "Custom…": an inline duration field, like the menus' "…" chip (§2.1).
            Rectangle {
                id: customField
                objectName: "settingsCustomDuration_" + kindRow.tabKind
                visible: kindRow.editingCustom
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                implicitWidth: 180
                width: implicitWidth
                height: Theme.menuChipH + 6
                radius: Theme.menuChipRadius
                color: Theme.fillMuted
                border.width: 1
                border.color: customInput.invalid ? Theme.danger : Theme.menuChipSelStroke

                TextInput {
                    id: customInput
                    property bool invalid: false
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    verticalAlignment: TextInput.AlignVCenter
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    selectByMouse: true
                    clip: true
                    onTextChanged: invalid = false
                    onAccepted: {
                        var v = text.trim().toLowerCase().replace(/\s+/g, "")
                        if (!/^\d+(m|h|d)$/.test(v) || !kindRow.page.applyKind(kindRow.tabKind, "unload:" + v)) {
                            invalid = true
                            return
                        }
                        kindRow.editingCustom = false
                    }
                    Keys.onEscapePressed: kindRow.editingCustom = false
                    onActiveFocusChanged: if (!activeFocus) kindRow.editingCustom = false

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: customInput.text.length === 0
                        text: customInput.invalid ? qsTr("1 min – 7 days") : qsTr("e.g. 45m, 3h, 1d")
                        color: customInput.invalid ? Theme.danger : Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                    }
                }
            }
        }
    }

    property int rev: 0
    Connections {
        target: performanceRoot.inSearch ? RavelConfig : null
        function onConfigChanged() { performanceRoot.rev++ }
    }
    Connections {
        target: performanceRoot.inSearch ? performanceRoot.tabManager : null
        function onSleepLevelsChanged() { performanceRoot.rev++ }
    }

    readonly property Component row_lifecycle_essentials: KindLevelRow {
        objectName: "settingsRow_lifecycle_essentials"
        tabKind: "essentials"
        page: performanceRoot
        title: qsTr("Essentials")
        subtitle: qsTr("Your always-there sites.")
        showDivider: false
    }

    readonly property Component row_lifecycle_pinned: KindLevelRow {
        objectName: "settingsRow_lifecycle_pinned"
        tabKind: "pinned"
        page: performanceRoot
        title: qsTr("Pinned tabs & folders")
        subtitle: qsTr("Folders can override this from their menu.")
    }

    readonly property Component row_lifecycle_today: KindLevelRow {
        objectName: "settingsRow_lifecycle_today"
        tabKind: "today"
        page: performanceRoot
        title: qsTr("Today tabs")
        subtitle: qsTr("Everything else.")
    }

    readonly property Component row_lifecycle_notifications_doze: SettingsRow {
        objectName: "settingsRow_lifecycle_notifications_doze"
        title: qsTr("Doze sites that send notifications")
        subtitle: qsTr("Gmail, Discord and other sites you allowed to notify you keep running.")
        stacked: performanceRoot.stacked
        clickableRow: true
        rowEnabled: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled
        onRowClicked: RavelConfig.setLifecycleNotificationsDoze(!RavelConfig.lifecycleNotificationsDoze)

        SettingsToggle {
            objectName: "settingsControl_lifecycle_notifications_doze"
            currentValue: RavelConfig.lifecycleNotificationsDoze
            onActivated: function(v) { RavelConfig.setLifecycleNotificationsDoze(Boolean(v)) }
        }
    }

    readonly property Component row_lifecycle_freeze_after: SettingsRow {
        objectName: "settingsRow_lifecycle_freeze_after"
        title: qsTr("Start sleeping after")
        subtitle: qsTr("How long a tab must be hidden before it dozes or freezes.")
        stacked: performanceRoot.stacked
        rowEnabled: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled

        SettingsDropdown {
            objectName: "settingsControl_lifecycle_freeze_after"
            clampContainer: performanceRoot.clampContainer
            minButtonWidth: 120
            currentValue: RavelConfig.lifecycleFreezeAfter
            model: [
                { value: "30s", label: qsTr("30 seconds") },
                { value: "1m", label: qsTr("1 minute") },
                { value: "2m", label: qsTr("2 minutes") },
                { value: "5m", label: qsTr("5 minutes") },
                { value: "10m", label: qsTr("10 minutes") },
                { value: "30m", label: qsTr("30 minutes") }
            ]
            onActivated: function(v) { RavelConfig.setLifecycleFreezeAfter(String(v)) }
        }
    }

    readonly property Component row_lifecycle_memory_budget: SettingsRow {
        objectName: "settingsRow_lifecycle_memory_budget"
        title: qsTr("Memory limit")
        subtitle: qsTr("Unloads sleeping tabs early when Ravel uses more than this.")
        infoTip: qsTr("Default is 15% of your RAM (2–4 GB). Unloads the largest sleeping tabs first; never touches active, Split View, sound-protected, Doze, or Essentials tabs.")
        stacked: performanceRoot.stacked
        rowEnabled: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled

        SettingsDropdown {
            objectName: "settingsControl_lifecycle_memory_budget"
            clampContainer: performanceRoot.clampContainer
            minButtonWidth: 140
            currentValue: RavelConfig.lifecycleMemoryBudget
            model: performanceRoot.memoryBudgetModel(RavelConfig.lifecycleMemoryBudget)
            onActivated: function(v) { RavelConfig.setLifecycleMemoryBudget(String(v)) }
        }
    }

    readonly property Component row_lifecycle_psi_discard: SettingsRow {
        objectName: "settingsRow_lifecycle_psi_discard"
        title: qsTr("Free memory when the system runs low")
        subtitle: qsTr("Also unloads older sleeping tabs early when your computer runs short of memory.")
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

    readonly property Component row_lifecycle_exempt_audio: SettingsRow {
        objectName: "settingsRow_lifecycle_exempt_audio"
        title: qsTr("Keep tabs playing sound awake")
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

    readonly property Component row_lifecycle_enabled: SettingsRow {
        objectName: "settingsRow_lifecycle_enabled"
        title: qsTr("Let hidden tabs sleep")
        subtitle: RavelConfig.lifecycleEnabled
            ? qsTr("Turn off to keep every tab awake.")
            : qsTr("Sleeping is off. Every tab stays awake.")
        stacked: performanceRoot.stacked
        clickableRow: true
        rowEnabled: performanceRoot.controlsEnabled
        onRowClicked: RavelConfig.setLifecycleEnabled(!RavelConfig.lifecycleEnabled)

        SettingsToggle {
            objectName: "settingsControl_lifecycle_enabled"
            currentValue: RavelConfig.lifecycleEnabled
            onActivated: function(v) { RavelConfig.setLifecycleEnabled(Boolean(v)) }
        }
    }
}
