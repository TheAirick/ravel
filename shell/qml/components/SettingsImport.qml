import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// Settings -> Import from Browser (RAV-44 §4.2).
// Plain English, read-only profile discovery, zero-WebContent deferred batch import.
Column {
    id: importRoot

    property bool stacked: false
    property bool controlsEnabled: true
    property Item clampContainer: null
    property var tabManager: null

    property string selectedSourceId: ""
    property string lastSeenHtmlSourceId: ""
    property var selectedProfileByBrowser: ({})
    property string targetSpaceChoice: "new"
    property string importMode: "pinned"
    property int spaceRefreshNonce: 0

    readonly property var rawSources: BrowserImportService.sources || []
    readonly property var currentPreview: BrowserImportService.preview || ({})
    readonly property var currentResult: BrowserImportService.lastResult || ({})

    // Group discovered profiles by browserId (HTML pseudo-source gets its own group)
    readonly property var browserGroups: {
        var list = rawSources || []
        var byId = ({})
        var order = []
        for (var i = 0; i < list.length; ++i) {
            var s = list[i]
            var bid = String(s.browserId || "")
            if (bid.length === 0)
                continue
            if (!byId[bid]) {
                byId[bid] = {
                    browserId: bid,
                    browserName: String(s.browserName || bid),
                    kind: String(s.kind || "chromium"),
                    packaging: String(s.packaging || ""),
                    profiles: [],
                    defaultSourceId: ""
                }
                order.push(bid)
            }
            byId[bid].profiles.push(s)
            if (Boolean(s.isDefault) && byId[bid].defaultSourceId.length === 0)
                byId[bid].defaultSourceId = String(s.sourceId || "")
        }

        var groups = []
        for (var j = 0; j < order.length; ++j) {
            var g = byId[order[j]]
            if (g.defaultSourceId.length === 0 && g.profiles.length > 0)
                g.defaultSourceId = String(g.profiles[0].sourceId || "")
            // If all profiles share one packaging string, show it as browser subtitle
            var pkg = g.profiles.length > 0 ? String(g.profiles[0].packaging || "") : ""
            for (var k = 1; k < g.profiles.length; ++k) {
                if (String(g.profiles[k].packaging || "") !== pkg) {
                    pkg = ""
                    break
                }
            }
            g.packaging = pkg
            groups.push(g)
        }

        groups.sort(function(a, b) {
            if (a.kind === "html" && b.kind !== "html")
                return 1
            if (b.kind === "html" && a.kind !== "html")
                return -1
            return a.browserName.localeCompare(b.browserName)
        })
        return groups
    }

    function activeSourceIdForGroup(group) {
        if (!group || !group.profiles || group.profiles.length === 0)
            return ""
        var chosen = selectedProfileByBrowser[group.browserId]
        if (chosen) {
            for (var i = 0; i < group.profiles.length; ++i) {
                if (String(group.profiles[i].sourceId || "") === chosen)
                    return chosen
            }
        }
        return group.defaultSourceId
    }

    function activeProfileForGroup(group) {
        var sid = activeSourceIdForGroup(group)
        if (!group || !group.profiles)
            return null
        for (var i = 0; i < group.profiles.length; ++i) {
            if (String(group.profiles[i].sourceId || "") === sid)
                return group.profiles[i]
        }
        return group.profiles.length > 0 ? group.profiles[0] : null
    }

    readonly property var selectedGroup: {
        var groups = browserGroups || []
        for (var i = 0; i < groups.length; ++i) {
            var profs = groups[i].profiles || []
            for (var j = 0; j < profs.length; ++j) {
                if (String(profs[j].sourceId || "") === selectedSourceId)
                    return groups[i]
            }
        }
        return null
    }

    readonly property var selectedProfile: {
        var list = rawSources || []
        for (var i = 0; i < list.length; ++i) {
            if (String(list[i].sourceId || "") === selectedSourceId)
                return list[i]
        }
        return null
    }

    readonly property bool isArdiaSessionSelected: selectedProfile !== null
        && String(selectedProfile.kind || "") === "ardia-session"

    readonly property string newSpaceBrowserLabel: {
        if (!selectedGroup)
            return qsTr("Browser")
        if (selectedGroup.kind === "html")
            return qsTr("Bookmarks")
        return selectedGroup.browserName
    }

    readonly property var spaceDropdownModel: {
        var _nonce = spaceRefreshNonce
        var _cnt = tabManager ? tabManager.workspaceCount : 0
        var _actId = tabManager ? String(tabManager.activeWorkspaceId || "") : ""
        var _actName = tabManager ? String(tabManager.activeWorkspaceName || "") : ""
        var _cfg = RavelConfig.darkMode // touch reactive config

        var list = []
        list.push({
            value: "new",
            label: qsTr("New Space (%1)").arg(newSpaceBrowserLabel),
            detail: ""
        })

        var currentEligible = tabManager
            && !tabManager.isWorkspaceSandboxed(_actId)
            && !tabManager.isAutomationWorkspace(_actId)
        if (currentEligible) {
            list.push({
                value: "current",
                label: _actName.length > 0
                    ? qsTr("Current Space (%1)").arg(_actName)
                    : qsTr("Current Space"),
                detail: ""
            })
        }

        var eligible = BrowserImportService.eligibleTargetSpaces() || []
        for (var i = 0; i < eligible.length; ++i) {
            var sp = eligible[i]
            if (currentEligible && Boolean(sp.isActive))
                continue
            list.push({
                value: String(sp.id || ""),
                label: String(sp.name || sp.id || ""),
                detail: ""
            })
        }

        return list
    }

    readonly property bool previewMatchesSelection: selectedSourceId.length > 0
        && String(currentPreview.sourceId || "") === selectedSourceId
    readonly property bool previewReading: previewMatchesSelection && Boolean(currentPreview.reading)
    readonly property string previewError: previewMatchesSelection ? String(currentPreview.error || "") : ""
    readonly property int previewFolders: previewMatchesSelection ? Number(currentPreview.folders || 0) : 0
    readonly property int previewBookmarks: previewMatchesSelection ? Number(currentPreview.bookmarks || 0) : 0
    readonly property int previewPinned: previewMatchesSelection ? Number(currentPreview.pinned || 0) : 0
    readonly property int previewEssentials: previewMatchesSelection ? Number(currentPreview.essentials || 0) : 0
    readonly property int previewOpenTabs: previewMatchesSelection ? Number(currentPreview.openTabs || 0) : 0
    readonly property int previewAvailableEssentials: previewMatchesSelection ? Number(currentPreview.availableEssentials || 0) : 0
    readonly property int previewAvailableOpenTabs: previewMatchesSelection ? Number(currentPreview.availableOpenTabs || 0) : 0
    readonly property int previewDuplicates: previewMatchesSelection ? Number(currentPreview.duplicatesInTarget || 0) : 0
    readonly property int previewTotalSourceItems: previewBookmarks + previewPinned + previewEssentials + previewOpenTabs
    readonly property int previewImportableCount: Math.min(2000, Math.max(0, previewTotalSourceItems - previewDuplicates))

    readonly property bool canImport: controlsEnabled
        && selectedSourceId.length > 0
        && previewMatchesSelection
        && !previewReading
        && previewError.length === 0
        && !BrowserImportService.busy
        && previewImportableCount > 0

    function selectSource(sourceId, browserId) {
        if (!sourceId || sourceId.length === 0)
            return
        if (browserId && browserId.length > 0) {
            var mapCopy = Object.assign({}, selectedProfileByBrowser)
            mapCopy[browserId] = sourceId
            selectedProfileByBrowser = mapCopy
        }
        selectedSourceId = sourceId
        BrowserImportService.setTarget(targetSpaceChoice, importMode)
        BrowserImportService.previewSource(sourceId)
    }

    function ensureInitialSelection() {
        var groups = browserGroups || []
        if (groups.length === 0)
            return
        // If current selection still exists in rawSources, keep it
        if (selectedSourceId.length > 0) {
            for (var i = 0; i < rawSources.length; ++i) {
                if (String(rawSources[i].sourceId || "") === selectedSourceId)
                    return
            }
        }
        var firstGroup = groups[0]
        var firstSid = activeSourceIdForGroup(firstGroup)
        if (firstSid.length > 0)
            selectSource(firstSid, firstGroup.browserId)
    }

    function formatPreviewSummary(group) {
        var activeProf = activeProfileForGroup(group)
        if (activeProf && String(activeProf.disabledReason || "").length > 0)
            return String(activeProf.disabledReason)

        var sid = activeSourceIdForGroup(group)
        if (sid !== selectedSourceId || !previewMatchesSelection)
            return ""
        if (previewReading)
            return qsTr("Reading\u2026")
        if (previewError.length > 0)
            return previewError

        if (Boolean(currentPreview.isArdiaSession)) {
            var ardiaTotal = previewEssentials + previewPinned + previewOpenTabs
            if (ardiaTotal === 0) {
                if (previewAvailableEssentials > 0 || previewAvailableOpenTabs > 0)
                    return qsTr("Nothing selected")
                return qsTr("No tabs or pins yet")
            }
            var ardiaParts = []
            if (previewEssentials > 0)
                ardiaParts.push(previewEssentials === 1 ? qsTr("1 essential") : qsTr("%1 essentials").arg(previewEssentials))
            if (previewPinned > 0)
                ardiaParts.push(qsTr("%1 pinned").arg(previewPinned))
            if (previewFolders > 0)
                ardiaParts.push(previewFolders === 1 ? qsTr("1 folder") : qsTr("%1 folders").arg(previewFolders))
            if (previewOpenTabs > 0)
                ardiaParts.push(previewOpenTabs === 1 ? qsTr("1 open tab") : qsTr("%1 open tabs").arg(previewOpenTabs))
            if (previewDuplicates > 0)
                ardiaParts.push(qsTr("%1 already here").arg(previewDuplicates))
            return ardiaParts.join(" \u00B7 ")
        }

        var total = previewBookmarks + previewPinned
        if (total === 0)
            return qsTr("No bookmarks yet")

        var parts = []
        if (previewFolders > 0)
            parts.push(previewFolders === 1 ? qsTr("1 folder") : qsTr("%1 folders").arg(previewFolders))
        if (previewBookmarks > 0)
            parts.push(previewBookmarks === 1 ? qsTr("1 bookmark") : qsTr("%1 bookmarks").arg(previewBookmarks))
        if (previewPinned > 0)
            parts.push(qsTr("%1 pinned").arg(previewPinned))
        if (previewDuplicates > 0)
            parts.push(qsTr("%1 already here").arg(previewDuplicates))
        return parts.join(" \u00B7 ")
    }

    function profileDropdownModelForGroup(group) {
        if (!group || !group.profiles)
            return []
        var out = []
        for (var i = 0; i < group.profiles.length; ++i) {
            var p = group.profiles[i]
            var detailParts = []
            if (Boolean(p.isDefault))
                detailParts.push(qsTr("Default"))
            if (String(p.packaging || "").length > 0)
                detailParts.push(String(p.packaging))
            out.push({
                value: String(p.sourceId || ""),
                label: String(p.profileName || p.sourceId || ""),
                detail: detailParts.join(" \u00B7 ")
            })
        }
        return out
    }

    Component.onCompleted: {
        if (tabManager)
            BrowserImportService.bindTabManager(tabManager)
        BrowserImportService.setTarget(targetSpaceChoice, importMode)
        if (rawSources.length === 0 && !BrowserImportService.scanning)
            BrowserImportService.refreshSources()
        else
            ensureInitialSelection()
    }

    onRawSourcesChanged: {
        // Auto-select a newly picked HTML file once; never snap back on later rescans.
        var htmlSid = ""
        for (var i = 0; i < rawSources.length; ++i) {
            if (String(rawSources[i].kind || "") === "html") {
                htmlSid = String(rawSources[i].sourceId || "")
                break
            }
        }
        if (htmlSid.length > 0 && htmlSid !== lastSeenHtmlSourceId) {
            lastSeenHtmlSourceId = htmlSid
            selectedSourceId = htmlSid
            return
        }
        if (htmlSid.length === 0)
            lastSeenHtmlSourceId = ""
        ensureInitialSelection()
    }

    Connections {
        target: importRoot.tabManager
        ignoreUnknownSignals: true
        function onWorkspacesChanged() { importRoot.spaceRefreshNonce += 1 }
        function onActiveWorkspaceChanged() { importRoot.spaceRefreshNonce += 1 }
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() { importRoot.spaceRefreshNonce += 1 }
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    // ---- Section 1: Detected Browsers header + Rescan button ----
    Column {
        width: parent.width
        spacing: Theme.settingsGroupLabelGap

        RowLayout {
            width: parent.width
            spacing: 8

            Text {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
                leftPadding: 2
                text: qsTr("Detected browsers")
                color: Theme.textTertiary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: Theme.fontWeightSemiBold
                font.letterSpacing: 0.3
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideRight
                textFormat: Text.PlainText
            }

            Rectangle {
                id: rescanBtn
                objectName: "importRescanButton"
                Layout.preferredWidth: rescanRow.implicitWidth + 14
                Layout.preferredHeight: 24
                Layout.alignment: Qt.AlignVCenter
                radius: 6
                color: rescanMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted
                border.width: rescanBtn.activeFocus ? 2 : 1
                border.color: rescanBtn.activeFocus ? Theme.focusRing : Theme.stroke
                activeFocusOnTab: true
                Accessible.name: qsTr("Scan again")

                Keys.onSpacePressed: BrowserImportService.refreshSources()
                Keys.onReturnPressed: BrowserImportService.refreshSources()

                Row {
                    id: rescanRow
                    anchors.centerIn: parent
                    spacing: 5

                    WonderIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        name: "refresh"
                        opticalSize: 13
                        color: rescanMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                    }

                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: BrowserImportService.scanning ? qsTr("Scanning\u2026") : qsTr("Scan again")
                        color: rescanMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.weight: Theme.fontWeightMedium
                        font.hintingPreference: Font.PreferNoHinting
                        textFormat: Text.PlainText
                    }
                }

                ToolTip.visible: rescanMouse.containsMouse
                ToolTip.delay: 400
                ToolTip.text: qsTr("Scan again")

                MouseArea {
                    id: rescanMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: BrowserImportService.refreshSources()
                }
            }
        }

        // Detected browsers card
        Rectangle {
            id: sourcesCard
            objectName: "importCard_sources"
            width: parent.width
            implicitHeight: sourcesCol.implicitHeight
            height: implicitHeight
            radius: Theme.settingsCardRadius
            color: Theme.settingsCardFill
            border.width: 1
            border.color: Theme.settingsCardStroke

            Column {
                id: sourcesCol
                width: parent.width
                spacing: 0

                // Empty / scanning state
                Item {
                    visible: importRoot.browserGroups.length === 0
                    width: parent.width
                    implicitHeight: emptyStateText.implicitHeight + 28
                    height: implicitHeight

                    Text {
                        id: emptyStateText
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: Theme.settingsRowPadX
                        anchors.rightMargin: Theme.settingsRowPadX
                        text: BrowserImportService.scanning
                            ? qsTr("Looking for installed browsers\u2026")
                            : qsTr("No other browsers found. You can still import a bookmarks.html file exported from any browser.")
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        wrapMode: Text.WordWrap
                        textFormat: Text.PlainText
                    }
                }

                Repeater {
                    model: importRoot.browserGroups

                    delegate: Item {
                        id: browserRowItem
                        objectName: "importSource_" + modelData.browserId
                        required property var modelData
                        required property int index

                        readonly property var activeProfile: importRoot.activeProfileForGroup(modelData)
                        readonly property string activeSid: importRoot.activeSourceIdForGroup(modelData)
                        readonly property bool isDisabled: activeProfile !== null && String(activeProfile.disabledReason || "").length > 0
                        readonly property bool isSelected: importRoot.selectedSourceId === activeSid && activeSid.length > 0
                        readonly property string previewLine: importRoot.formatPreviewSummary(modelData)

                        width: sourcesCol.width
                        implicitHeight: Math.max(54, rowInnerLayout.implicitHeight + 20)
                        height: implicitHeight
                        opacity: isDisabled ? 0.55 : 1.0
                        activeFocusOnTab: !isDisabled
                        Accessible.name: String(modelData.browserName || "")

                        Keys.onSpacePressed: {
                            if (!isDisabled)
                                importRoot.selectSource(activeSid, modelData.browserId)
                        }
                        Keys.onReturnPressed: {
                            if (!isDisabled)
                                importRoot.selectSource(activeSid, modelData.browserId)
                        }

                        // Row highlight + keyboard focus ring
                        CardRowHighlight {
                            first: browserRowItem.index === 0
                            last: browserRowItem.index === importRoot.browserGroups.length - 1
                            boxRadius: sourcesCard.radius
                            color: browserRowItem.isSelected
                                ? Theme.withA(Theme.workspaceAccent, 0.08)
                                : (rowMouse.containsMouse && !browserRowItem.isDisabled ? Theme.fillHover : "transparent")
                            border.width: browserRowItem.activeFocus ? 2 : 0
                            border.color: Theme.focusRing
                        }

                        // Top divider between rows
                        Rectangle {
                            visible: browserRowItem.index > 0
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: Theme.settingsRowPadX
                            anchors.rightMargin: Theme.settingsRowPadX
                            height: 1
                            color: Theme.settingsRowDivider
                        }

                        MouseArea {
                            id: rowMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: !browserRowItem.isDisabled
                            cursorShape: Qt.PointingHandCursor
                            onClicked: importRoot.selectSource(browserRowItem.activeSid, browserRowItem.modelData.browserId)
                        }

                        GridLayout {
                            id: rowInnerLayout
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: Theme.settingsRowPadX
                            anchors.rightMargin: Theme.settingsRowPadX
                            columns: importRoot.stacked ? 1 : 2
                            columnSpacing: 12
                            rowSpacing: 8

                            // Left: monogram tile + name + subtitle/profile
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignVCenter
                                spacing: 10

                                // 28x28 neutral monogram tile (§4.3)
                                Rectangle {
                                    Layout.preferredWidth: 28
                                    Layout.preferredHeight: 28
                                    Layout.alignment: Qt.AlignVCenter
                                    radius: 8
                                    color: Theme.withA(Theme.workspaceAccent, 0.14)
                                    border.width: 1
                                    border.color: Theme.settingsCardStroke

                                    WonderIcon {
                                        visible: browserRowItem.modelData.kind === "html"
                                        anchors.centerIn: parent
                                        name: "globe"
                                        opticalSize: 15
                                        color: Theme.textPrimary
                                    }

                                    Text {
                                        visible: browserRowItem.modelData.kind !== "html"
                                        anchors.centerIn: parent
                                        text: String(browserRowItem.modelData.browserName || "?").slice(0, 1).toUpperCase()
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                        textFormat: Text.PlainText
                                    }
                                }

                                Column {
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    spacing: 1

                                    Text {
                                        width: parent.width
                                        text: String(browserRowItem.modelData.browserName || "")
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody
                                        font.weight: Theme.fontWeightMedium
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                        textFormat: Text.PlainText
                                    }

                                    Text {
                                        visible: text.length > 0
                                        width: parent.width
                                        text: {
                                            var parts = []
                                            if (browserRowItem.modelData.profiles.length === 1 && browserRowItem.activeProfile) {
                                                var pn = String(browserRowItem.activeProfile.profileName || "")
                                                if (pn.length > 0 && browserRowItem.modelData.kind !== "html")
                                                    parts.push(pn)
                                            }
                                            var pkg = String(browserRowItem.modelData.packaging || "")
                                            if (pkg.length > 0)
                                                parts.push(pkg)
                                            return parts.join(" \u00B7 ")
                                        }
                                        color: Theme.textTertiary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                        textFormat: Text.PlainText
                                    }
                                }
                            }

                            // Right: optional multi-profile dropdown + preview summary + radio indicator
                            RowLayout {
                                Layout.alignment: importRoot.stacked ? Qt.AlignLeft : (Qt.AlignRight | Qt.AlignVCenter)
                                Layout.fillWidth: importRoot.stacked
                                spacing: 10

                                SettingsDropdown {
                                    objectName: "importProfile_" + browserRowItem.modelData.browserId
                                    visible: browserRowItem.modelData.profiles.length > 1
                                    clampContainer: importRoot.clampContainer
                                    model: importRoot.profileDropdownModelForGroup(browserRowItem.modelData)
                                    currentValue: browserRowItem.activeSid
                                    onActivated: function(val) {
                                        importRoot.selectSource(String(val), browserRowItem.modelData.browserId)
                                    }
                                }

                                Text {
                                    visible: browserRowItem.previewLine.length > 0
                                    Layout.fillWidth: importRoot.stacked
                                    Layout.maximumWidth: importRoot.stacked ? 9999 : 360
                                    Layout.alignment: Qt.AlignVCenter
                                    horizontalAlignment: importRoot.stacked ? Text.AlignLeft : Text.AlignRight
                                    text: browserRowItem.previewLine
                                    color: (browserRowItem.isSelected && importRoot.previewError.length > 0) || browserRowItem.isDisabled
                                        ? Theme.danger
                                        : Theme.textSecondary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }

                                // Radio circle
                                Rectangle {
                                    Layout.preferredWidth: 16
                                    Layout.preferredHeight: 16
                                    Layout.alignment: Qt.AlignVCenter
                                    radius: 8
                                    color: "transparent"
                                    border.width: browserRowItem.isSelected ? 2 : 1.5
                                    border.color: browserRowItem.isSelected ? Theme.workspaceAccent : Theme.stroke

                                    Rectangle {
                                        visible: browserRowItem.isSelected
                                        anchors.centerIn: parent
                                        width: 8
                                        height: 8
                                        radius: 4
                                        color: Theme.workspaceAccent
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // HTML fallback link row
        RowLayout {
            width: parent.width
            spacing: 8

            Text {
                Layout.alignment: Qt.AlignVCenter
                text: qsTr("Using another browser?")
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            Rectangle {
                id: htmlBtn
                objectName: "importHtmlButton"
                Layout.preferredWidth: htmlBtnText.implicitWidth + 18
                Layout.preferredHeight: 28
                Layout.alignment: Qt.AlignVCenter
                radius: Theme.radiusButton
                color: htmlMouse.pressed
                    ? Theme.fillPressed
                    : (htmlMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                border.width: htmlBtn.activeFocus ? 2 : 1
                border.color: htmlBtn.activeFocus ? Theme.focusRing : Theme.stroke
                activeFocusOnTab: true
                Accessible.name: qsTr("Import bookmarks.html\u2026")

                Keys.onSpacePressed: BrowserImportService.chooseHtmlFile()
                Keys.onReturnPressed: BrowserImportService.chooseHtmlFile()

                Text {
                    id: htmlBtnText
                    anchors.centerIn: parent
                    text: qsTr("Import bookmarks.html\u2026")
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                    textFormat: Text.PlainText
                }

                MouseArea {
                    id: htmlMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: BrowserImportService.chooseHtmlFile()
                }
            }

            Item { Layout.fillWidth: true }
        }
    }

    // ---- Section 2: Where should they go? ----
    SettingsCard {
        groupTitle: qsTr("Where should they go?")

        SettingsRow {
            title: qsTr("Space")
            stacked: importRoot.stacked
            showDivider: false
            rowEnabled: importRoot.controlsEnabled

            SettingsDropdown {
                id: spaceDropdown
                objectName: "importControl_space"
                clampContainer: importRoot.clampContainer
                model: importRoot.spaceDropdownModel
                currentValue: importRoot.targetSpaceChoice
                onActivated: function(v) {
                    importRoot.targetSpaceChoice = String(v)
                    BrowserImportService.setTarget(importRoot.targetSpaceChoice, importRoot.importMode)
                }
            }
        }

        SettingsRow {
            visible: !importRoot.isArdiaSessionSelected
            title: qsTr("Keep them as")
            caption: qsTr("Pinned stays put. Today tidies away with auto-archive.")
            stacked: importRoot.stacked
            rowEnabled: importRoot.controlsEnabled

            SettingsSegmented {
                id: modeSegmented
                objectName: "importControl_mode"
                clampContainer: importRoot.clampContainer
                model: [
                    { value: "pinned", label: qsTr("Pinned") },
                    { value: "today",  label: qsTr("Today") }
                ]
                currentValue: importRoot.importMode
                onActivated: function(v) {
                    importRoot.importMode = String(v)
                    BrowserImportService.setTarget(importRoot.targetSpaceChoice, importRoot.importMode)
                }
            }
        }

        SettingsRow {
            objectName: "importRow_ardiaEssentials"
            visible: importRoot.isArdiaSessionSelected
            title: qsTr("Import Essentials")
            caption: qsTr("Add Ardia's top Essential tiles to Ravel's Essentials grid.")
            stacked: importRoot.stacked
            clickableRow: true
            rowEnabled: importRoot.controlsEnabled
            onRowClicked: BrowserImportService.includeEssentials = !BrowserImportService.includeEssentials

            SettingsToggle {
                id: ardiaEssentialsToggle
                objectName: "importControl_ardiaEssentials"
                currentValue: BrowserImportService.includeEssentials
                onActivated: function(v) {
                    BrowserImportService.includeEssentials = Boolean(v)
                }
            }
        }

        SettingsRow {
            objectName: "importRow_ardiaOpenTabs"
            visible: importRoot.isArdiaSessionSelected
            title: qsTr("Include open tabs")
            caption: qsTr("Bring Ardia's open or last-window tabs into Today.")
            stacked: importRoot.stacked
            clickableRow: true
            rowEnabled: importRoot.controlsEnabled
            onRowClicked: BrowserImportService.includeOpenTabs = !BrowserImportService.includeOpenTabs

            SettingsToggle {
                id: ardiaOpenTabsToggle
                objectName: "importControl_ardiaOpenTabs"
                currentValue: BrowserImportService.includeOpenTabs
                onActivated: function(v) {
                    BrowserImportService.includeOpenTabs = Boolean(v)
                }
            }
        }
    }

    // ---- Privacy note (always visible, never collapsible) ----
    RowLayout {
        id: privacyNoteRow
        objectName: "importPrivacyNote"
        width: parent.width
        spacing: 8

        WonderIcon {
            Layout.alignment: Qt.AlignTop
            Layout.topMargin: 2
            name: "shield-check"
            opticalSize: 16
            color: Theme.textSecondary
        }

        Text {
            Layout.fillWidth: true
            text: importRoot.isArdiaSessionSelected
                ? qsTr("Essentials, pinned folders, and open tabs only. Ravel never reads your passwords, cookies or history. Imported tabs stay asleep until you open them.")
                : qsTr("Bookmarks and folders only. Ravel never reads your passwords, cookies or history. Imported tabs stay asleep until you open them.")
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.hintingPreference: Font.PreferNoHinting
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
        }
    }

    // ---- Action buttons: Cancel + Import ----
    RowLayout {
        width: parent.width
        spacing: 10

        Item { Layout.fillWidth: true }

        Rectangle {
            id: cancelBtn
            objectName: "importCancelButton"
            visible: BrowserImportService.busy
            Layout.preferredWidth: cancelBtnText.implicitWidth + 24
            Layout.preferredHeight: 34
            radius: Theme.radiusButton
            color: cancelMouse.pressed
                ? Theme.fillPressed
                : (cancelMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
            border.width: cancelBtn.activeFocus ? 2 : 1
            border.color: cancelBtn.activeFocus ? Theme.focusRing : Theme.stroke
            activeFocusOnTab: visible
            Accessible.name: qsTr("Cancel")

            Keys.onSpacePressed: BrowserImportService.cancel()
            Keys.onReturnPressed: BrowserImportService.cancel()

            Text {
                id: cancelBtnText
                anchors.centerIn: parent
                text: qsTr("Cancel")
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody - 1
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            MouseArea {
                id: cancelMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: BrowserImportService.cancel()
            }
        }

        Rectangle {
            id: importBtn
            objectName: "importButton"
            enabled: importRoot.canImport
            Layout.preferredWidth: importBtnText.implicitWidth + 28
            Layout.preferredHeight: 34
            radius: Theme.radiusButton
            opacity: enabled ? 1.0 : 0.45
            color: !enabled
                ? Theme.fillMuted
                : (importBtnMouse.pressed
                    ? Theme.withA(Theme.workspaceAccent, 0.80)
                    : (importBtnMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.92) : Theme.workspaceAccent))
            border.width: importBtn.activeFocus ? 2 : 1
            border.color: importBtn.activeFocus ? Theme.focusRing : (enabled ? "transparent" : Theme.stroke)
            activeFocusOnTab: enabled
            Accessible.name: importBtnText.text

            Keys.onSpacePressed: if (importBtn.enabled) BrowserImportService.importSelected()
            Keys.onReturnPressed: if (importBtn.enabled) BrowserImportService.importSelected()

            Text {
                id: importBtnText
                anchors.centerIn: parent
                text: {
                    if (importRoot.isArdiaSessionSelected) {
                        if (importRoot.previewImportableCount === 1)
                            return qsTr("Import 1 item")
                        if (importRoot.previewImportableCount > 1)
                            return qsTr("Import %1 items").arg(importRoot.previewImportableCount)
                        return qsTr("Import items")
                    }
                    if (importRoot.previewImportableCount === 1)
                        return qsTr("Import 1 bookmark")
                    if (importRoot.previewImportableCount > 1)
                        return qsTr("Import %1 bookmarks").arg(importRoot.previewImportableCount)
                    return qsTr("Import bookmarks")
                }
                color: importBtn.enabled ? Theme.accentText : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody - 1
                font.weight: Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
                textFormat: Text.PlainText
            }

            MouseArea {
                id: importBtnMouse
                anchors.fill: parent
                enabled: importBtn.enabled
                hoverEnabled: true
                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: BrowserImportService.importSelected()
            }
        }
    }

    // ---- Result banner with Undo and optional Go to Space ----
    SettingsBanner {
        id: resultBanner
        objectName: "importResultBanner"
        readonly property string summaryText: String(importRoot.currentResult.summary || "")
        readonly property string resultNewSpaceId: String(importRoot.currentResult.newSpaceId || "")
        visible: summaryText.length > 0
        width: parent.width
        variant: {
            var v = String(importRoot.currentResult.variant || "info")
            return (v === "warning" || v === "danger") ? v : "info"
        }
        text: summaryText
        actionLabel: Boolean(importRoot.currentResult.canUndo) ? qsTr("Undo") : ""
        secondaryActionLabel: resultNewSpaceId.length > 0 ? qsTr("Go to Space") : ""
        onActionClicked: BrowserImportService.undoLastImport()
        onSecondaryActionClicked: {
            if (importRoot.tabManager && resultNewSpaceId.length > 0)
                importRoot.tabManager.switchWorkspace(resultNewSpaceId)
        }
    }
}
