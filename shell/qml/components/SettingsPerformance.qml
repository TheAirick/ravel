import QtQuick
import QtQuick.Controls
import Ravel.Shell
import "SleepMenu.js" as SleepMenu

// Settings → Performance (RAV-48 step 4, docs/design/rav-48-sleep-levels.md §2.6; layout from
// RAV-51's grouped cards). Overview tiles, the sleep Defaults, and a table of every tab with the
// memory it really uses (private memory, shared processes split fairly; never RSS).
//
// Memory is sampled only while this page is on screen (a TabMemorySampler viewer of its own).
Column {
    id: performanceRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var pageHost: null
    property var tabManager: null

    // Bumped whenever config, levels or tab states change, so the invokable-backed bindings refresh.
    property int rev: 0
    property string tabFilter: "all" // "all" | "awake" | "sleeping"
    property var totals: TabMemorySampler.totals
    property var summary: ({ total: 0, sleeping: 0 })
    readonly property bool sampling: performanceRoot.visible
    // Each page has its own viewer name: a Settings tab per window and Peek can show this page at
    // once, and hiding one must not stop the other's samples.
    readonly property string viewerKey: TabMemorySampler.newViewerKey("performance")

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    function refresh(): void {
        performanceRoot.rev += 1
        performanceRoot.summary = TabLifecycleManager.sleepingSummary()
        tabsTable.rebuild()
    }

    onSamplingChanged: {
        if (performanceRoot.sampling) {
            TabMemorySampler.addViewer(performanceRoot.viewerKey)
            performanceRoot.refresh()
        } else {
            TabMemorySampler.removeViewer(performanceRoot.viewerKey)
        }
    }
    Component.onCompleted: {
        if (performanceRoot.sampling) {
            TabMemorySampler.addViewer(performanceRoot.viewerKey)
            performanceRoot.refresh()
        }
    }
    Component.onDestruction: TabMemorySampler.removeViewer(performanceRoot.viewerKey)

    Connections {
        target: RavelConfig
        function onConfigChanged() { performanceRoot.refresh() }
    }
    Connections {
        target: performanceRoot.sampling ? TabMemorySampler : null
        function onSampled() { performanceRoot.refresh() }
    }
    Connections {
        target: performanceRoot.sampling ? RulesManager : null
        function onRulesChanged() { performanceRoot.refresh() }
    }
    Connections {
        target: performanceRoot.sampling ? performanceRoot.tabManager : null
        ignoreUnknownSignals: true
        function onSleepLevelsChanged() { performanceRoot.refresh() }
        function onTabLifecycleStateChanged(tabId, state) { performanceRoot.refresh() }
        function onStructureChanged() { performanceRoot.refresh() }
    }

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
            m.push({ value: current, label: qsTr("Unload after %1").arg(current.slice(7)) })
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
        property string kind: ""
        required property var page
        readonly property string currentLevelValue: kindRow.page.kindValue(kindRow.kind, kindRow.page.rev)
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
                objectName: "settingsControl_lifecycle_" + kindRow.kind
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
                    kindRow.page.applyKind(kindRow.kind, value)
                }
            }

            // "Custom…": an inline duration field, like the menus' "…" chip (§2.1).
            Rectangle {
                id: customField
                objectName: "settingsCustomDuration_" + kindRow.kind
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
                        if (!/^\d+(m|h|d)$/.test(v) || !kindRow.page.applyKind(kindRow.kind, "unload:" + v)) {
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

    // ---- Legacy keys notice (exempt_pinned / discard_after from before sleep levels) ----
    SettingsBanner {
        objectName: "settingsLifecycleLegacyBanner"
        width: parent.width
        visible: RavelConfig.lifecycleHasLegacyKeys
        variant: "info"
        text: qsTr("Your old “Keep pinned tabs awake” and “Unload after” settings now show up as the Defaults below. Ravel rewrites them in the new format the next time you change a default.")
        actionLabel: qsTr("Update now")
        onActionClicked: RavelConfig.migrateLegacyLifecycleKeys()
    }

    // ---- Card 1: Overview ----
    Column {
        width: parent.width
        spacing: Theme.settingsGroupLabelGap

        Item {
            width: parent.width
            height: Math.max(overviewLabel.implicitHeight, 24)

            Text {
                id: overviewLabel
                objectName: "settingsCardGroupLabel"
                anchors.left: parent.left
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Overview")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.settingsGroupLabelSize
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            Rectangle {
                id: sleepAllButton
                objectName: "settingsPerformanceSleepHidden"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                height: 24
                width: sleepAllRow.implicitWidth + 20
                radius: 6
                color: sleepAllMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted
                opacity: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled ? 1.0 : 0.5

                Row {
                    id: sleepAllRow
                    anchors.centerIn: parent
                    spacing: 6
                    WonderIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        name: IconSet.asleep
                        opticalSize: 12
                        color: Theme.textSecondary
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Sleep hidden tabs now")
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                    }
                }
                MouseArea {
                    id: sleepAllMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: performanceRoot.controlsEnabled && RavelConfig.lifecycleEnabled
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        TabLifecycleManager.sleepHiddenTabsNow()
                        performanceRoot.refresh()
                    }
                }
            }
        }

        Rectangle {
            id: statsCard
            objectName: "settingsPerformanceStats"
            width: parent.width
            height: Theme.perfStatH
            radius: Theme.settingsCardRadius
            color: Theme.settingsCardFill
            border.width: 1
            border.color: Theme.settingsCardStroke

            readonly property bool known: Boolean(performanceRoot.totals.known)
            readonly property var tiles: [
                {
                    id: "tabs",
                    value: statsCard.known ? TabMemorySampler.formatBytes(Number(performanceRoot.totals.tabsBytes)) : "–",
                    label: qsTr("Tabs in memory")
                },
                {
                    id: "compressed",
                    value: statsCard.known ? TabMemorySampler.formatBytes(Number(performanceRoot.totals.compressedBytes)) : "–",
                    label: Boolean(performanceRoot.totals.swapOnDisk)
                        ? qsTr("Swapped to disk")
                        : (Number(performanceRoot.totals.compressedBytes || 0) > 0
                            ? qsTr("Compressed (≈ %1 RAM)").arg(TabMemorySampler.formatBytes(Number(performanceRoot.totals.compressedRamBytes || 0)))
                            : qsTr("Compressed"))
                },
                {
                    id: "helpers",
                    value: statsCard.known ? TabMemorySampler.formatBytes(Number(performanceRoot.totals.nonTabBytes)) : "–",
                    label: qsTr("Ravel & shared helpers")
                },
                {
                    id: "sleeping",
                    value: String(performanceRoot.summary.sleeping || 0),
                    suffix: qsTr(" of %1").arg(Number(performanceRoot.summary.total || 0)),
                    label: qsTr("Tabs sleeping")
                }
            ]

            Row {
                anchors.fill: parent
                Repeater {
                    model: statsCard.tiles
                    delegate: Item {
                        id: statTile
                        required property var modelData
                        required property int index
                        objectName: "settingsPerformanceStat_" + modelData.id
                        property string valueText: String(modelData.value) + String(modelData.suffix || "")
                        width: statsCard.width / 4
                        height: statsCard.height

                        Rectangle {
                            visible: statTile.index > 0
                            x: 0
                            y: 12
                            width: 1
                            height: parent.height - 24
                            color: Theme.settingsRowDivider
                        }
                        Column {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: Theme.settingsRowPadX
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2
                            Row {
                                spacing: 0
                                Text {
                                    id: statValue
                                    text: String(statTile.modelData.value)
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 18
                                    font.weight: Theme.fontWeightSemiBold
                                    font.features: ({ "tnum": 1 })
                                    font.hintingPreference: Font.PreferNoHinting
                                }
                                Text {
                                    visible: String(statTile.modelData.suffix || "").length > 0
                                    anchors.baseline: statValue.baseline
                                    text: String(statTile.modelData.suffix || "")
                                    color: Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: 18
                                    font.weight: Theme.fontWeightSemiBold
                                    font.features: ({ "tnum": 1 })
                                    font.hintingPreference: Font.PreferNoHinting
                                }
                            }
                            Text {
                                width: parent.width
                                text: String(statTile.modelData.label)
                                color: Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.hintingPreference: Font.PreferNoHinting
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }
        }
    }

    // RAV-75: never silently. Shown only while hidden tabs can't doze or freeze.
    SettingsBanner {
        objectName: "settingsFreezeNote"
        width: parent.width
        visible: RavelConfig.lifecycleEnabled && text.length > 0
        variant: "info"
        text: TabLifecycleManager.freezeNote
    }

    // ---- Card 2: Defaults ----
    SettingsCard {
        groupTitle: qsTr("Defaults")

        KindLevelRow {
            objectName: "settingsRow_lifecycle_essentials"
            kind: "essentials"
            page: performanceRoot
            title: qsTr("Essentials")
            subtitle: qsTr("Your always-there sites.")
            showDivider: false
        }

        KindLevelRow {
            objectName: "settingsRow_lifecycle_pinned"
            kind: "pinned"
            page: performanceRoot
            title: qsTr("Pinned tabs & folders")
            subtitle: qsTr("Folders can override this from their menu.")
        }

        KindLevelRow {
            objectName: "settingsRow_lifecycle_today"
            kind: "today"
            page: performanceRoot
            title: qsTr("Today tabs")
            subtitle: qsTr("Everything else.")
        }

        SettingsRow {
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

        SettingsRow {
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

        SettingsRow {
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

        SettingsRow {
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

        SettingsRow {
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

        // The kill switch stays reachable (not in the mockup; see the design doc's deviations).
        SettingsRow {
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

    // ---- Card 3: Tabs ----
    Column {
        width: parent.width
        spacing: Theme.settingsGroupLabelGap

        Item {
            width: parent.width
            height: Math.max(28, tabsFilter.height)

            Text {
                anchors.left: parent.left
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Tabs")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.settingsGroupLabelSize
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            SettingsSegmented {
                id: tabsFilter
                objectName: "settingsPerformanceFilter"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                availableWidth: 260
                clampContainer: performanceRoot.clampContainer
                currentValue: performanceRoot.tabFilter
                model: [
                    { value: "all", label: qsTr("All") },
                    { value: "awake", label: qsTr("Awake") },
                    { value: "sleeping", label: qsTr("Sleeping") }
                ]
                onActivated: function(v) {
                    performanceRoot.tabFilter = String(v)
                    tabsTable.rebuild()
                }
            }
        }

        Rectangle {
            id: tableCard
            width: parent.width
            height: tabsTable.implicitHeight
            radius: Theme.settingsCardRadius
            color: Theme.settingsCardFill
            border.width: 1
            border.color: Theme.settingsCardStroke

            HoverHandler {
                id: tableHover
                onHoveredChanged: if (!hovered && tabsTable.pendingResort) tabsTable.rebuild()
            }

            Column {
                id: tabsTable
                objectName: "settingsPerformanceTable"
                width: parent.width

                // Column widths at the 680 px content width (§2.6); the title takes what is left.
                readonly property real padX: Theme.settingsRowPadX
                readonly property real actionW: performanceRoot.stacked ? 0 : 64
                readonly property real memoryW: 72
                readonly property real stateW: performanceRoot.stacked ? 0 : 92
                readonly property real levelW: performanceRoot.stacked ? 120 : 168
                readonly property real titleW: Math.max(80, width - padX * 2 - actionW - memoryW - stateW - levelW)
                property bool pendingResort: false
                // Visible-row bookkeeping for the verify mode: Σ rows (bytes) and the Total.
                property real rowsBytes: 0
                property real totalBytes: 0
                property int tabRowCount: 0

                move: Transition {
                    enabled: !Motion.reducedMotion
                    NumberAnimation { properties: "y"; duration: Motion.base; easing.type: Easing.OutCubic }
                }

                function memoryOf(tabId: int): var {
                    return TabMemorySampler.tabMemory(tabId)
                }

                // Builds the row list: Space header → tab rows (largest memory first) → non-tab rows → Total.
                function rebuild(): void {
                    if (tableHover.hovered && tableModel.count > 0) {
                        // Never re-sort under the pointer; refresh values in place and re-sort on leave.
                        tabsTable.pendingResort = true
                        tabsTable.refreshValues()
                        return
                    }
                    tabsTable.pendingResort = false
                    var rows = TabLifecycleManager.performanceRows()
                    var groups = []
                    var byWs = {}
                    for (var i = 0; i < rows.length; ++i) {
                        var r = rows[i]
                        var st = String(r.state || "awake")
                        if (performanceRoot.tabFilter === "awake" && st !== "awake")
                            continue
                        if (performanceRoot.tabFilter === "sleeping" && st === "awake")
                            continue
                        var key = String(r.workspaceId)
                        if (!byWs[key]) {
                            byWs[key] = { id: key, name: String(r.workspaceName || ""), color: r.workspaceColor, rows: [] }
                            groups.push(byWs[key])
                        }
                        var mem = tabsTable.memoryOf(Number(r.tabId))
                        r.bytes = st === "unloaded" ? 0 : Number(mem.privateBytes || 0)
                        byWs[key].rows.push(r)
                    }
                    var spaces = 0
                    var hasEssentials = false
                    for (var g = 0; g < groups.length; ++g) {
                        if (groups[g].id !== "__essentials__")
                            ++spaces
                        else
                            hasEssentials = true
                    }
                    var out = []
                    var rowsBytes = 0
                    var tabCount = 0
                    for (g = 0; g < groups.length; ++g) {
                        var grp = groups[g]
                        grp.rows.sort(function(a, b) { return b.bytes - a.bytes })
                        // Headers only when there is more than one group, so tabs below the
                        // Essentials never look like Essentials.
                        if (spaces > 1 || hasEssentials) {
                            var isEss = grp.id === "__essentials__"
                            out.push({ key: "ws:" + grp.id, kind: "space", title: grp.name,
                                       color: (!isEss && grp.color) ? String(grp.color) : "", essentials: isEss })
                        }
                        var unloadedShown = 0
                        var unloadedHidden = 0
                        for (var k = 0; k < grp.rows.length; ++k) {
                            var row = grp.rows[k]
                            if (String(row.state) === "unloaded") {
                                if (unloadedShown >= 3) {
                                    ++unloadedHidden
                                    ++tabCount
                                    continue
                                }
                                ++unloadedShown
                            }
                            out.push({ key: "tab:" + row.tabId, kind: "tab", tabId: Number(row.tabId), title: String(row.title || ""),
                                       favicon: String(row.favicon || ""), short: String(row.short || ""), sourceLabel: String(row.sourceLabel || ""),
                                       state: String(row.state || "awake"), stateWord: String(row.stateWord || ""), glyph: String(row.glyph || IconSet.awake),
                                       canSleepNow: Boolean(row.canSleepNow), canWake: Boolean(row.canWake),
                                       sleepNowHint: String(row.sleepNowHint || ""), visibleTab: Boolean(row.visible),
                                       keptAwake: String(row.keptAwake || ""), bytes: row.bytes })
                            rowsBytes += row.bytes
                            ++tabCount
                        }
                        if (unloadedHidden > 0)
                            out.push({ key: "more:" + grp.id, kind: "more", title: unloadedHidden === 1 ? qsTr("+ 1 more unloaded tab") : qsTr("+ %1 more unloaded tabs").arg(unloadedHidden), bytes: 0 })
                    }
                    var t = performanceRoot.totals
                    if (performanceRoot.tabFilter === "all") {
                        out.push({ key: "nottabs", kind: "space", title: qsTr("Not tabs"), color: "", essentials: false })
                        out.push({ key: "helpers", kind: "nontab", title: qsTr("Shared helpers (GPU, network, media, images)"), glyph: "grid", bytes: Number(t.helpersBytes || 0) })
                        out.push({ key: "spare", kind: "nontab", title: qsTr("Spare page process"), glyph: "grid", bytes: Number(t.spareBytes || 0) })
                        out.push({ key: "shell", kind: "nontab", title: qsTr("Ravel itself"), glyph: "ravel", bytes: Number(t.shellBytes || 0) })
                        rowsBytes += Number(t.helpersBytes || 0) + Number(t.spareBytes || 0) + Number(t.shellBytes || 0)
                    }
                    var totalBytes = performanceRoot.tabFilter === "all" ? Number(t.totalBytes || 0) : rowsBytes
                    out.push({ key: "total", kind: "total", title: qsTr("Total"), bytes: totalBytes,
                               compressed: Number(t.compressedBytes || 0), compressedRam: Number(t.compressedRamBytes || 0),
                               swapOnDisk: Boolean(t.swapOnDisk) })
                    tabsTable.rowsBytes = rowsBytes
                    tabsTable.totalBytes = totalBytes
                    tabsTable.tabRowCount = tabCount
                    tabsTable.sync(out)
                }

                // Keeps delegates (and their positions) when rows only move, so the Column can glide them.
                function sync(out: var): void {
                    for (var i = 0; i < out.length; ++i) {
                        var found = -1
                        for (var j = i; j < tableModel.count; ++j) {
                            if (tableModel.get(j).key === out[i].key) {
                                found = j
                                break
                            }
                        }
                        var entry = { key: out[i].key, row: out[i] }
                        if (found < 0) {
                            tableModel.insert(i, entry)
                        } else {
                            if (found !== i)
                                tableModel.move(found, i, 1)
                            tableModel.set(i, entry)
                        }
                    }
                    while (tableModel.count > out.length)
                        tableModel.remove(tableModel.count - 1)
                }

                function refreshValues(): void {
                    var t = performanceRoot.totals
                    for (var i = 0; i < tableModel.count; ++i) {
                        var e = tableModel.get(i)
                        var d = e.row
                        if (d.kind === "tab")
                            d.bytes = d.state === "unloaded" ? 0 : Number(tabsTable.memoryOf(d.tabId).privateBytes || 0)
                        else if (d.key === "helpers")
                            d.bytes = Number(t.helpersBytes || 0)
                        else if (d.key === "spare")
                            d.bytes = Number(t.spareBytes || 0)
                        else if (d.key === "shell")
                            d.bytes = Number(t.shellBytes || 0)
                        else if (d.kind === "total" && performanceRoot.tabFilter === "all")
                            d.bytes = Number(t.totalBytes || 0)
                        tableModel.setProperty(i, "row", d)
                    }
                }

                ListModel { id: tableModel; dynamicRoles: true }

                // Header
                Item {
                    width: parent.width
                    height: 34
                    Row {
                        x: tabsTable.padX
                        anchors.verticalCenter: parent.verticalCenter
                        Repeater {
                            model: [
                                { t: qsTr("Tab"), w: tabsTable.titleW, right: false },
                                { t: qsTr("Level"), w: tabsTable.levelW, right: false },
                                { t: qsTr("State"), w: tabsTable.stateW, right: false },
                                { t: qsTr("Memory"), w: tabsTable.memoryW, right: true }
                            ]
                            delegate: Text {
                                required property var modelData
                                width: modelData.w
                                visible: modelData.w > 0
                                horizontalAlignment: modelData.right ? Text.AlignRight : Text.AlignLeft
                                text: modelData.t
                                color: Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.weight: Theme.fontWeightMedium
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }
                    }
                    Rectangle {
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        height: 1
                        color: Theme.settingsRowDivider
                    }
                }

                Repeater {
                    model: tableModel
                    delegate: Item {
                        id: tableRow
                        required property var row
                        required property string key
                        required property int index
                        readonly property var d: tableRow.row
                        readonly property string kind: String(d.kind || "")
                        objectName: kind === "tab" ? "settingsPerformanceRow_" + d.tabId : "settingsPerformanceRow_" + key
                        property string memoryText: kind === "space" ? "" : TabMemorySampler.formatBytes(Number(d.bytes || 0))
                        property real bytes: Number(d.bytes || 0)
                        width: tabsTable.width
                        height: kind === "space" ? 30 : (kind === "total" ? Theme.perfRowH + 2 : Theme.perfRowH)

                        Rectangle {
                            anchors.fill: parent
                            anchors.leftMargin: 1
                            anchors.rightMargin: 1
                            visible: rowHover.hovered && tableRow.kind === "tab"
                            color: Theme.settingsRowHover
                        }
                        HoverHandler { id: rowHover }

                        Rectangle {
                            visible: tableRow.kind !== "space" && tableRow.index > 0
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: tableRow.kind === "total" ? 0 : tabsTable.padX
                            anchors.rightMargin: tableRow.kind === "total" ? 0 : tabsTable.padX
                            height: 1
                            color: tableRow.kind === "total" ? Theme.stroke : Theme.settingsRowDivider
                        }

                        // Space header: dot in its accent + name
                        Row {
                            visible: tableRow.kind === "space"
                            x: tabsTable.padX
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 6
                            spacing: 6
                            Rectangle {
                                visible: !tableRow.d.essentials && String(tableRow.d.color || "").length > 0
                                    && String(tableRow.d.color) !== "#00000000" && String(tableRow.d.color) !== "#000000"
                                anchors.verticalCenter: parent.verticalCenter
                                width: 8
                                height: 8
                                radius: 4
                                color: visible ? String(tableRow.d.color) : "transparent"
                            }
                            Text {
                                text: String(tableRow.d.title || "")
                                color: Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }

                        Row {
                            visible: tableRow.kind !== "space"
                            x: tabsTable.padX
                            height: parent.height

                            // Title cell
                            Item {
                                width: tabsTable.titleW
                                height: parent.height
                                Item {
                                    id: favCell
                                    width: Theme.favicon
                                    height: Theme.favicon
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: tableRow.kind === "tab" || tableRow.kind === "nontab"
                                    Image {
                                        id: rowFav
                                        anchors.fill: parent
                                        source: tableRow.kind === "tab" ? String(tableRow.d.favicon || "") : ""
                                        asynchronous: true
                                        sourceSize: Qt.size(32, 32)
                                        fillMode: Image.PreserveAspectFit
                                        visible: status === Image.Ready
                                    }
                                    WonderIcon {
                                        anchors.centerIn: parent
                                        visible: rowFav.status !== Image.Ready
                                        name: tableRow.kind === "nontab" ? "gauge" : "globe"
                                        opticalSize: 14
                                        color: Theme.iconMuted
                                    }
                                }
                                FadeText {
                                    x: favCell.visible ? favCell.width + 10 : (tableRow.kind === "more" ? Theme.favicon + 10 : 0)
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: Math.max(0, parent.width - x - 12)
                                    height: 18
                                    text: String(tableRow.d.title || "")
                                    color: tableRow.kind === "tab" || tableRow.kind === "total" ? Theme.textPrimary : Theme.textSecondary
                                    fontPixelSize: tableRow.kind === "total" ? Theme.fontSmall + 1 : Theme.fontBody
                                    fontWeight: tableRow.kind === "total" ? Theme.fontWeightSemiBold
                                        : (tableRow.kind === "tab" ? Theme.fontWeightMedium : Theme.fontWeightRegular)
                                }
                            }

                            // Level cell: opens the tab's Sleep submenu
                            Item {
                                id: levelCell
                                width: tabsTable.levelW
                                height: parent.height
                                Row {
                                    visible: tableRow.kind === "tab"
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: parent.width - 8
                                    clip: true
                                    Text {
                                        text: String(tableRow.d.short || "")
                                        color: levelMouse.containsMouse ? Theme.workspaceAccent : Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                    Text {
                                        text: " · " + String(tableRow.d.sourceLabel || "")
                                        color: Theme.textTertiary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                }
                                Text {
                                    visible: tableRow.kind === "total" && Number(tableRow.d.compressed || 0) > 0
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: tabsTable.levelW + tabsTable.stateW
                                    elide: Text.ElideRight
                                    text: Boolean(tableRow.d.swapOnDisk)
                                        ? qsTr("+ %1 swapped to disk").arg(TabMemorySampler.formatBytes(Number(tableRow.d.compressed || 0)))
                                        : qsTr("+ %1 compressed (≈ %2 RAM)")
                                            .arg(TabMemorySampler.formatBytes(Number(tableRow.d.compressed || 0)))
                                            .arg(TabMemorySampler.formatBytes(Number(tableRow.d.compressedRam || 0)))
                                    color: Theme.textTertiary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall
                                    font.hintingPreference: Font.PreferNoHinting
                                }
                                MouseArea {
                                    id: levelMouse
                                    anchors.fill: parent
                                    enabled: tableRow.kind === "tab" && performanceRoot.controlsEnabled
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: function(mouse) {
                                        levelMenu.targetTabId = tableRow.d.tabId
                                        levelMenu.menuItems = SleepMenu.buildItems("tab", tableRow.d.tabId,
                                                                                   TabLifecycleManager.tabSleepInfo(tableRow.d.tabId))
                                        levelMenu.openBelow(levelCell, -6)
                                    }
                                }
                            }

                            // State cell
                            Item {
                                width: tabsTable.stateW
                                height: parent.height
                                visible: width > 0
                                Row {
                                    visible: tableRow.kind === "tab"
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 6
                                    WonderIcon {
                                        anchors.verticalCenter: parent.verticalCenter
                                        name: String(tableRow.d.glyph || IconSet.awake)
                                        opticalSize: 12
                                        animateColor: false
                                        color: String(tableRow.d.state) === "frozen" ? Theme.sleepFrozenTone : Theme.textTertiary
                                    }
                                    Text {
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: String(tableRow.d.stateWord || "")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                }
                            }

                            // Memory cell (compressed part on hover)
                            Item {
                                width: tabsTable.memoryW
                                height: parent.height
                                Text {
                                    id: memText
                                    objectName: "settingsPerformanceMemory"
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: tableRow.memoryText
                                    color: tableRow.kind === "tab" || tableRow.kind === "total" ? Theme.textPrimary : Theme.textSecondary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall + 1
                                    font.weight: tableRow.kind === "total" ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                                    font.features: ({ "tnum": 1 })
                                    font.hintingPreference: Font.PreferNoHinting
                                    Behavior on text {
                                        enabled: !Motion.reducedMotion
                                        SequentialAnimation {
                                            NumberAnimation { target: memText; property: "opacity"; to: 0.0; duration: Math.round(Motion.meterSwap / 2) }
                                            PropertyAction {}
                                            NumberAnimation { target: memText; property: "opacity"; to: 1.0; duration: Math.round(Motion.meterSwap / 2) }
                                        }
                                    }
                                }
                                HoverHandler { id: memHover }
                                ToolTip.visible: memHover.hovered && tableRow.kind === "tab" && memTip.length > 0
                                ToolTip.delay: 400
                                ToolTip.text: memTip
                                readonly property string memTip: tableRow.kind === "tab"
                                    ? String(TabMemorySampler.revision >= 0 ? TabMemorySampler.tabMemory(tableRow.d.tabId).swapText || "" : "")
                                    : ""
                            }

                            // Action cell: Sleep / Wake
                            Item {
                                width: tabsTable.actionW
                                height: parent.height
                                visible: width > 0
                                Rectangle {
                                    id: actionButton
                                    objectName: "settingsPerformanceAction_" + tableRow.d.tabId
                                    readonly property bool isWake: Boolean(tableRow.d.canWake)
                                    readonly property bool isVisibleTab: Boolean(tableRow.d.visibleTab)
                                    readonly property bool canAct: isWake || Boolean(tableRow.d.canSleepNow)
                                    visible: tableRow.kind === "tab" && String(tableRow.d.state) !== "unloaded"
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 52
                                    height: 24
                                    radius: 6
                                    color: actionMouse.containsMouse && canAct ? Theme.fillButtonHover : "transparent"
                                    border.width: 1
                                    border.color: Theme.settingsRowDivider
                                    opacity: canAct && performanceRoot.controlsEnabled ? 1.0 : 0.5
                                    Text {
                                        anchors.centerIn: parent
                                        text: actionButton.isWake ? qsTr("Wake")
                                            : (actionButton.isVisibleTab ? qsTr("Visible") : qsTr("Sleep"))
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.weight: Theme.fontWeightMedium
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                    MouseArea {
                                        id: actionMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: actionButton.canAct ? Qt.PointingHandCursor : Qt.ArrowCursor
                                        onClicked: {
                                            if (!actionButton.canAct || !performanceRoot.controlsEnabled)
                                                return
                                            if (actionButton.isWake)
                                                TabLifecycleManager.wakeTabNow(tableRow.d.tabId)
                                            else
                                                TabLifecycleManager.sleepTabNow(tableRow.d.tabId)
                                            performanceRoot.refresh()
                                        }
                                    }
                                    ToolTip.visible: actionMouse.containsMouse && !actionButton.canAct
                                        && String(tableRow.d.sleepNowHint || "").length > 0
                                    ToolTip.delay: 300
                                    ToolTip.text: String(tableRow.d.sleepNowHint || "")
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    PopoverCard {
        id: levelMenu
        objectName: "performanceLevelMenu"
        property int targetTabId: -1
        onMenuItemTriggered: function(actionId) {
            if (SleepMenu.handle(actionId, performanceRoot.tabManager, TabLifecycleManager))
                performanceRoot.refresh()
        }
    }

    Text {
        objectName: "settingsPerformanceFooter"
        width: parent.width
        leftPadding: 14
        rightPadding: 14
        wrapMode: Text.WordWrap
        textFormat: Text.StyledText
        text: qsTr("Memory is private memory, counted once. Shared libraries and pages shared by several tabs are split between them. <tt>ravel status</tt> shows the same numbers.")
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontSmall
        font.hintingPreference: Font.PreferNoHinting
    }

    SettingsResetFooter {
        label: qsTr("Reset Performance")
        category: "lifecycle"
        enabledState: performanceRoot.controlsEnabled
    }
}
