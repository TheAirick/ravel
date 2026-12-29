import QtQuick
import Ravel.Shell

// RAV-51 §7 About page. No network calls: the update row uses the same local signal as the
// sidebar's "Update ready — Restart" pill (UpdateWatcher, which watches the installed binary).
Column {
    id: aboutRoot

    property bool stacked: false
    property var tabManager: null
    property var pageHost: null
    property int sourceTabId: -1
    property string copiedRowId: ""
    property bool copiedCrashLog: false
    property bool confirmClearCrashLog: false
    property string expandedCrashId: ""

    readonly property bool updateReady: UpdateWatcher.updateAvailable
    readonly property string engineText: BuildInfo.engineRev.length > 0
        ? ("Ladybird " + BuildInfo.engineRev + (BuildInfo.engineDate.length > 0 ? (" · " + BuildInfo.engineDate) : ""))
        : qsTr("Ladybird")

    function openLink(url) {
        if (aboutRoot.tabManager)
            aboutRoot.tabManager.openUrlFromSource(url, true, aboutRoot.sourceTabId, false)
    }

    function copyValue(rowId, text) {
        if (aboutRoot.tabManager && aboutRoot.tabManager.copyTextToClipboard(text)) {
            aboutRoot.copiedRowId = rowId
            copiedTimer.restart()
        }
    }

    Timer {
        id: copiedTimer
        interval: 1200
        repeat: false
        onTriggered: aboutRoot.copiedRowId = ""
    }

    Timer {
        id: crashCopiedTimer
        interval: 1400
        repeat: false
        onTriggered: aboutRoot.copiedCrashLog = false
    }

    width: parent ? parent.width : 0
    spacing: 18

    // Value row with hover-to-copy (§4.3 "Value").
    component ValueRow: SettingsRow {
        id: valueRow
        property string value: ""
        stacked: false
        rowEnabled: true

        HoverHandler { id: valueHover }

        Row {
            spacing: 6

            Text {
                id: valueText
                objectName: "settingsValue_" + valueRow.rowId
                anchors.verticalCenter: parent.verticalCenter
                text: valueRow.value
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.hintingPreference: Font.PreferNoHinting
            }

            Rectangle {
                id: copyBtn
                anchors.verticalCenter: parent.verticalCenter
                width: 24
                height: 24
                radius: 6
                opacity: (valueHover.hovered || aboutRoot.copiedRowId === valueRow.rowId) ? 1.0 : 0.0
                color: copyMouse.containsMouse ? Theme.inkA(0.08) : "transparent"
                Behavior on opacity { NumberAnimation { duration: Motion.fast } }

                WonderIcon {
                    anchors.centerIn: parent
                    name: aboutRoot.copiedRowId === valueRow.rowId ? "check" : "copy"
                    opticalSize: 14
                    color: aboutRoot.copiedRowId === valueRow.rowId ? Theme.workspaceAccent : Theme.textTertiary
                }

                MouseArea {
                    id: copyMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: aboutRoot.copyValue(valueRow.rowId, valueRow.value)
                }
            }
        }
    }

    // ---- 1. Hero ----
    Column {
        objectName: "settingsAboutHero"
        width: parent.width
        spacing: 0
        topPadding: 6

        Item {
            width: parent.width
            height: 76

            SoftShadow {
                anchors.centerIn: appIcon
                width: appIcon.width
                height: appIcon.height
                radius: 18
                offsetY: 10
                blurSigma: 11
                spread: 22
                shadowColor: Qt.rgba(0, 0, 0, Theme.dark ? 0.55 : 0.22)
            }

            Image {
                id: appIcon
                objectName: "settingsAboutIcon"
                anchors.horizontalCenter: parent.horizontalCenter
                width: 76
                height: 76
                // Always the C5 Carbon brand icon here, whatever app icon the user picked.
                source: "qrc:/qt/qml/Ravel/Shell/icons/ravel-256.png"
                sourceSize: Qt.size(152, 152)
                smooth: true
                mipmap: true
            }
        }

        Item { width: 1; height: 8 }

        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            text: "Ravel"
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: 22
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("Composed for Linux")
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: 13
            font.hintingPreference: Font.PreferNoHinting
        }

        Item { width: 1; height: 4 }

        Text {
            objectName: "settingsAboutVersion"
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            // RAV-72 / RAV-82: "Version 0.1.0-nightly.N · built Dec 18, 2026"
            // (shows "(test build)" instead of "+dev" on dev/uncut builds; omits date if unknown; no hash).
            text: BuildInfo.versionLine
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: 12
            font.hintingPreference: Font.PreferNoHinting
        }
    }

    // ---- 2. Update state (Q6, Bird's answer) ----
    SettingsCard {
        objectName: "settingsCard_about_update"

        SettingsRow {
            objectName: "settingsRow_about_update"
            property string updateState: aboutRoot.updateReady ? "ready" : "current"
            title: aboutRoot.updateReady ? UpdateWatcher.updateSummary : qsTr("You’re up to date")
            subtitle: aboutRoot.updateReady
                ? qsTr("A newer Ravel is installed. Restart to start using it.")
                : qsTr("%1 channel · Updates come from your package manager.").arg(BuildInfo.channel)
            showDivider: false
            stacked: aboutRoot.stacked

            Rectangle {
                id: restartBtn
                objectName: "settingsAboutRestartButton"
                visible: aboutRoot.updateReady
                implicitWidth: restartLabel.implicitWidth + 22
                implicitHeight: 26
                radius: 7
                color: restartMouse.pressed
                    ? Theme.withA(Theme.workspaceAccent, 0.24)
                    : (restartMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.20) : Theme.withA(Theme.workspaceAccent, 0.14))
                border.width: 1
                border.color: restartBtn.activeFocus ? Theme.focusRing : Theme.withA(Theme.workspaceAccent, 0.38)
                activeFocusOnTab: visible

                Keys.onReturnPressed: UpdateWatcher.restartToUpdate()
                Keys.onSpacePressed: UpdateWatcher.restartToUpdate()

                Text {
                    id: restartLabel
                    anchors.centerIn: parent
                    text: qsTr("Restart Ravel")
                    color: Theme.dark ? Qt.lighter(Theme.workspaceAccent, 1.25) : Qt.darker(Theme.workspaceAccent, 1.3)
                    font.family: Theme.fontFamily
                    font.pixelSize: 12
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }

                MouseArea {
                    id: restartMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: UpdateWatcher.restartToUpdate()
                }
            }

            WonderIcon {
                objectName: "settingsAboutUpToDateIcon"
                visible: !aboutRoot.updateReady
                name: "check"
                opticalSize: 16
                color: Theme.textTertiary
            }
        }
    }

    // ---- 3. Build facts ----
    SettingsCard {
        objectName: "settingsCard_about_build"

        ValueRow {
            objectName: "settingsRow_about_channel"
            title: qsTr("Release channel")
            value: BuildInfo.channel
            showDivider: false
        }

        ValueRow {
            objectName: "settingsRow_about_engine"
            title: qsTr("Web engine")
            value: aboutRoot.engineText
        }

        ValueRow {
            objectName: "settingsRow_about_qt"
            title: qsTr("Qt")
            value: BuildInfo.qtVersion
        }

        ValueRow {
            objectName: "settingsRow_about_built_with"
            title: qsTr("Built with")
            value: BuildInfo.builtWith
        }
    }

    // ---- 4. Links ----
    SettingsCard {
        objectName: "settingsCard_about_links"

        SettingsRow {
            objectName: "settingsRow_about_release_notes"
            title: qsTr("Release notes")
            kind: "link"
            clickableRow: true
            showDivider: false
            onRowClicked: aboutRoot.openLink(BuildInfo.releaseNotesUrl)
        }

        SettingsRow {
            objectName: "settingsRow_about_report_problem"
            title: qsTr("Report a problem")
            subtitle: qsTr("Review your version and system details on GitHub before posting.")
            kind: "link"
            clickableRow: true
            onRowClicked: if (aboutRoot.tabManager) aboutRoot.tabManager.openProblemReport(BuildInfo.reportProblemUrl())
        }

        SettingsRow {
            objectName: "settingsRow_about_star"
            title: qsTr("Star Ravel on GitHub")
            kind: "link"
            clickableRow: true
            onRowClicked: aboutRoot.openLink(BuildInfo.repositoryUrl)
        }

        SettingsRow {
            objectName: "settingsRow_about_website"
            title: "ravelbrowser.com"
            kind: "link"
            clickableRow: true
            onRowClicked: aboutRoot.openLink(BuildInfo.websiteUrl)
        }
    }

    // ---- 5. Extras ----
    SettingsCard {
        objectName: "settingsCard_about_more"

        SettingsRow {
            objectName: "settingsRow_about_copy_version"
            title: aboutRoot.copiedRowId === "about_copy_version" ? qsTr("Copied") : qsTr("Copy version info")
            subtitle: qsTr("Version, build, channel, engine, Qt and desktop. No paths or names.")
            clickableRow: true
            showDivider: false
            onRowClicked: aboutRoot.copyValue("about_copy_version", BuildInfo.versionInfoText())

            WonderIcon {
                name: aboutRoot.copiedRowId === "about_copy_version" ? "check" : "copy"
                opticalSize: 14
                color: aboutRoot.copiedRowId === "about_copy_version" ? Theme.workspaceAccent : Theme.textTertiary
            }
        }

        SettingsRow {
            objectName: "settingsRow_about_licenses"
            title: qsTr("Open-source licenses")
            kind: "page"
            clickableRow: true
            onRowClicked: if (aboutRoot.pageHost) aboutRoot.pageHost.navigateTo("about/licenses")
        }
    }

    // ---- 6. Crash log ----
    SettingsCard {
        objectName: "settingsCard_about_crash_log"
        groupTitle: qsTr("Crash log")

        SettingsRow {
            objectName: "settingsRow_about_crash_log"
            title: qsTr("Crash log")
            subtitle: qsTr("Kept on this computer only. Never sent anywhere.")
            infoTip: qsTr("Saves the time, site name, crash reason, and engine error lines for up to 50 recent crashes. Sites from Essentials and Sandboxed Spaces are never saved.")
            showDivider: false
            stacked: aboutRoot.stacked

            Row {
                spacing: 6

                Rectangle {
                    id: copyCrashBtn
                    objectName: "settingsCrashLogCopyButton"
                    readonly property bool hasCrashes: CrashLogStore.count > 0
                    enabled: hasCrashes
                    opacity: hasCrashes ? 1.0 : 0.45
                    implicitWidth: copyCrashRow.implicitWidth + 16
                    implicitHeight: 26
                    radius: Theme.radiusButton
                    color: copyCrashMouse.pressed
                        ? Theme.fillPressed
                        : (copyCrashMouse.containsMouse ? Theme.fillButtonHover : Theme.fillHover)
                    border.width: activeFocus ? 1.5 : 1
                    border.color: activeFocus ? Theme.focusRing : Theme.stroke
                    activeFocusOnTab: hasCrashes

                    Keys.onReturnPressed: if (hasCrashes) copyCrashBtn.triggerCopy()
                    Keys.onSpacePressed: if (hasCrashes) copyCrashBtn.triggerCopy()

                    function triggerCopy() {
                        if (CrashLogStore.copyAllToClipboard()) {
                            aboutRoot.copiedCrashLog = true
                            crashCopiedTimer.restart()
                        }
                    }

                    Row {
                        id: copyCrashRow
                        anchors.centerIn: parent
                        spacing: 5

                        AnimatedCopyIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            copied: aboutRoot.copiedCrashLog
                            opticalSize: 13
                            color: Theme.textSecondary
                            copiedColor: Theme.workspaceAccent
                            hovered: copyCrashMouse.containsMouse
                            pressed: copyCrashMouse.pressed
                        }

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: aboutRoot.copiedCrashLog ? qsTr("Copied") : qsTr("Copy")
                            textFormat: Text.PlainText
                            color: aboutRoot.copiedCrashLog ? Theme.workspaceAccent : Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    MouseArea {
                        id: copyCrashMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: copyCrashBtn.hasCrashes
                        cursorShape: copyCrashBtn.hasCrashes ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: copyCrashBtn.triggerCopy()
                    }
                }

                Rectangle {
                    id: clearCrashBtn
                    objectName: "settingsCrashLogClearButton"
                    readonly property bool hasCrashes: CrashLogStore.count > 0
                    enabled: hasCrashes
                    opacity: hasCrashes ? 1.0 : 0.45
                    implicitWidth: clearCrashRow.implicitWidth + 16
                    implicitHeight: 26
                    radius: Theme.radiusButton
                    color: clearCrashMouse.pressed
                        ? Theme.withA(Theme.danger, 0.24)
                        : (clearCrashMouse.containsMouse ? Theme.withA(Theme.danger, 0.16) : Theme.fillHover)
                    border.width: activeFocus ? 1.5 : 1
                    border.color: activeFocus ? Theme.focusRing : Theme.stroke
                    activeFocusOnTab: hasCrashes

                    Keys.onReturnPressed: if (hasCrashes) aboutRoot.confirmClearCrashLog = true
                    Keys.onSpacePressed: if (hasCrashes) aboutRoot.confirmClearCrashLog = true

                    Row {
                        id: clearCrashRow
                        anchors.centerIn: parent
                        spacing: 5

                        WonderIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            name: IconSet.clear
                            opticalSize: 13
                            color: clearCrashMouse.containsMouse ? Theme.danger : Theme.textSecondary
                        }

                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Clear")
                            textFormat: Text.PlainText
                            color: clearCrashMouse.containsMouse ? Theme.danger : Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    MouseArea {
                        id: clearCrashMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: clearCrashBtn.hasCrashes
                        cursorShape: clearCrashBtn.hasCrashes ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: aboutRoot.confirmClearCrashLog = true
                    }
                }
            }
        }

        Item {
            visible: aboutRoot.confirmClearCrashLog && CrashLogStore.count > 0
            width: parent ? parent.width : 0
            implicitHeight: visible ? clearCrashBanner.implicitHeight + 12 : 0
            height: implicitHeight

            SettingsBanner {
                id: clearCrashBanner
                objectName: "settingsCrashLogClearConfirm"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                anchors.verticalCenter: parent.verticalCenter
                variant: "danger"
                text: qsTr("Clear all saved crashes from this computer? This can\u2019t be undone.")
                actionLabel: qsTr("Clear log")
                secondaryActionLabel: qsTr("Cancel")
                onActionClicked: {
                    aboutRoot.confirmClearCrashLog = false
                    aboutRoot.expandedCrashId = ""
                    aboutRoot.copiedCrashLog = false
                    CrashLogStore.clear()
                }
                onSecondaryActionClicked: {
                    aboutRoot.confirmClearCrashLog = false
                }
            }
        }

        Item {
            visible: CrashLogStore.count === 0
            width: parent ? parent.width : 0
            implicitHeight: visible ? (emptyCrashText.implicitHeight + 24) : 0
            height: implicitHeight

            Rectangle {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 1
                anchors.rightMargin: 1
                height: 1
                color: Theme.settingsRowDivider
            }

            Text {
                id: emptyCrashText
                objectName: "settingsCrashLogEmpty"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                text: qsTr("No crashes so far.")
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontBody
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        Repeater {
            model: CrashLogStore.count > 0 ? CrashLogStore.entries : []

            Column {
                id: crashEntry
                required property var modelData
                required property int index
                readonly property bool expanded: aboutRoot.expandedCrashId === modelData.id
                width: parent ? parent.width : 0

                SettingsRow {
                    objectName: "crashLogEntry_" + crashEntry.index
                    width: parent.width
                    title: crashEntry.modelData.siteLabel
                    subtitle: crashEntry.modelData.reasonSummary
                    clickableRow: true
                    showDivider: true
                    onRowClicked: aboutRoot.expandedCrashId = crashEntry.expanded ? "" : crashEntry.modelData.id

                    Row {
                        spacing: 8

                        Text {
                            objectName: "crashLogEntryWhen_" + crashEntry.index
                            anchors.verticalCenter: parent.verticalCenter
                            text: crashEntry.modelData.whenText
                            textFormat: Text.PlainText
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        WonderIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            name: IconSet.expand
                            opticalSize: 14
                            color: Theme.textTertiary
                            rotation: crashEntry.expanded ? 180 : 0
                            Behavior on rotation { NumberAnimation { duration: Motion.fast } }
                        }
                    }
                }

                Rectangle {
                    visible: crashEntry.expanded
                    width: parent.width - 28
                    x: 14
                    height: visible ? Math.min(crashDetailsText.implicitHeight + 20, 260) : 0
                    radius: 8
                    color: Theme.inkA(0.04)
                    border.width: 1
                    border.color: Theme.inkA(0.06)
                    clip: true

                    Flickable {
                        anchors.fill: parent
                        anchors.margins: 10
                        contentHeight: crashDetailsText.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        clip: true

                        TextEdit {
                            id: crashDetailsText
                            objectName: "crashLogEntryDetails_" + crashEntry.index
                            width: parent.width
                            readOnly: true
                            selectByMouse: true
                            wrapMode: TextEdit.WordWrap
                            textFormat: TextEdit.PlainText
                            text: crashEntry.expanded ? crashEntry.modelData.detailsText : ""
                            color: Theme.textSecondary
                            font.family: Theme.fontMono
                            font.pixelSize: 11
                        }
                    }
                }

                SettingsRow {
                    objectName: "crashLogEntryReport_" + crashEntry.index
                    width: parent.width
                    rowExpanded: crashEntry.expanded
                    title: qsTr("Report a problem")
                    subtitle: qsTr("Review a short summary on GitHub. Site names and log text stay here.")
                    kind: "link"
                    clickableRow: true
                    onRowClicked: if (aboutRoot.tabManager)
                        aboutRoot.tabManager.openProblemReport(BuildInfo.reportProblemUrl(crashEntry.modelData.id, true))
                }
            }
        }
    }

    // ---- 7. Footer ----
    Column {
        width: parent.width
        spacing: 2

        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: qsTr("Ravel is free software under the BSD 2-Clause License.")
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: 12
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: qsTr("The web engine is Ladybird, by the Ladybird Browser Initiative.")
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: 12
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            objectName: "settingsAboutEasyListCredit"
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: qsTr("Built-in ad, tracker, and cookie lists by the EasyList authors (GPL-3.0 / CC BY-SA 3.0).")
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: 12
            font.hintingPreference: Font.PreferNoHinting
        }
    }
}
