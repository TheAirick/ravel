import QtQuick
import QtQuick.Layouts
import Ravel.Shell

// Settings → Rules (RAV-48 step 5, design §2.7 / mockup 6). Read-only on purpose: rules live in
// one file the user edits. This page shows the files, their problems, every rule (first match
// wins, top to bottom) and a "Test a link" box. Clicking a rule or a problem opens the editor at
// that line ([rules] editor, else the desktop's default app).
Column {
    id: rulesRoot

    property bool stacked: false
    property var tabManager: null
    property string copiedPath: ""
    property string testText: ""
    property var testRows: []
    readonly property int maxProblemRows: 50
    readonly property color warningTone: Theme.settingsWarningTone
    readonly property color goodTone: Theme.success
    readonly property bool hasFiles: RulesManager.files.length > 0

    function copyPath(path) {
        if (rulesRoot.tabManager && rulesRoot.tabManager.copyTextToClipboard(path)) {
            rulesRoot.copiedPath = path
            copiedTimer.restart()
        }
    }

    function runTest() {
        rulesRoot.testRows = rulesRoot.testText.trim().length > 0 ? RulesManager.testUrl(rulesRoot.testText) : []
    }

    function statusTone(status) {
        if (status === "unreadable")
            return Theme.danger
        if (status === "problems")
            return rulesRoot.warningTone
        return rulesRoot.goodTone
    }

    width: parent ? parent.width : 0
    spacing: Theme.settingsGroupGap

    Timer {
        id: copiedTimer
        interval: 1200
        repeat: false
        onTriggered: rulesRoot.copiedPath = ""
    }

    // Tab counts change as tabs open and move; refresh them while the page is on screen.
    Timer {
        interval: 2000
        repeat: true
        running: rulesRoot.visible && RulesManager.ruleCount > 0
        onTriggered: RulesManager.refreshTabCounts()
    }

    Component.onCompleted: { RulesManager.refreshTabCounts(); refreshReviews() }

    Connections {
        target: RulesManager
        function onViewChanged() {
            if (rulesRoot.testText.trim().length > 0)
                rulesRoot.runTest()
        }
    }

    // ---- Notices: rules are off, or this window reads no user files ----
    SettingsBanner {
        objectName: "settingsRulesOffBanner"
        width: parent.width
        visible: !RulesManager.enabled
        variant: "info"
        text: qsTr("Rules are off ([rules] enabled = false in config.toml). Ravel ignores every rules file until you turn them back on.")
    }

    SettingsBanner {
        objectName: "settingsRulesNoProfileBanner"
        width: parent.width
        visible: RulesManager.enabled && !RulesManager.readsUserFiles
        variant: "info"
        text: qsTr("This window has no profile (a temporary or test session), so it doesn't read your rules file.")
    }

    property var localChanges: []
    function refreshReviews() {
        localChanges = RavelConfig.localReviews()
    }
    onVisibleChanged: if (visible) refreshReviews()
    Connections {
        target: RavelConfig
        function onConfigChanged() { rulesRoot.refreshReviews() }
    }

    SettingsCard {
        visible: rulesRoot.localChanges.length > 0
        groupTitle: qsTr("Review local changes")
        Repeater {
            model: rulesRoot.localChanges
            RowLayout {
                required property var modelData
                width: parent.width
                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: modelData.text
                    wrapMode: Text.WrapAnywhere
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    color: Theme.textPrimary
                }
                RulesButton {
                    label: modelData.notice ? qsTr("Dismiss") : qsTr("Approve")
                    onClicked: {
                        if (RavelConfig.approveLocalChange(modelData.token)) {
                            ContextActionsManager.reload()
                            BoostsManager.reload()
                            Chrome.reload()
                            RulesManager.reloadNow()
                        }
                        rulesRoot.refreshReviews()
                    }
                }
            }
        }
    }

    SettingsCard {
        groupTitle: qsTr("Approved commands")
        visible: RulesManager.approvals.length > 0
        Repeater {
            model: RulesManager.approvals
            RowLayout {
                required property var modelData
                width: parent.width
                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: [modelData.program, modelData.event, modelData.file].join(" · ")
                    wrapMode: Text.WrapAnywhere
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontBody
                    color: Theme.textPrimary
                }
                RulesButton {
                    label: qsTr("Revoke")
                    onClicked: RulesManager.revokeApproval(modelData.id)
                }
            }
        }
    }

    // ---- Files ----
    SettingsCard {
        objectName: "settingsCard_rules_files"
        groupTitle: qsTr("Files")

        // Empty state: no rules.toml yet.
        Item {
            objectName: "settingsRulesEmpty"
            visible: !rulesRoot.hasFiles
            width: parent.width
            implicitHeight: emptyCol.implicitHeight + 2 * Theme.settingsRowPadY + 8
            height: visible ? implicitHeight : 0

            ColumnLayout {
                id: emptyCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                spacing: 4

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 3

                        Text {
                            Layout.fillWidth: true
                            text: qsTr("No rules yet.")
                            textFormat: Text.PlainText
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }
                        Text {
                            Layout.fillWidth: true
                            text: qsTr("Rules decide how each site sleeps. Create %1 to start from commented examples.").arg(RulesManager.mainFileDisplay)
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            color: Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }

                    RulesButton {
                        objectName: "settingsRulesCreateButton"
                        visible: RulesManager.readsUserFiles && RulesManager.enabled
                        primary: true
                        glyph: "file-code"
                        label: qsTr("Create rules.toml")
                        onClicked: RulesManager.createStarterFile()
                    }
                }
            }
        }

        Repeater {
            model: RulesManager.files

            Item {
                id: fileRow
                required property var modelData
                required property int index
                objectName: "settingsRulesFile_" + index
                width: parent ? parent.width : 0
                implicitHeight: Math.max(Theme.settingsRowMinH + 10, fileCol.implicitHeight + 2 * Theme.settingsRowPadY)
                height: implicitHeight

                Rectangle {
                    visible: fileRow.index > 0
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: Theme.settingsRowPadX
                    height: 1
                    color: Theme.settingsRowDivider
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: Theme.settingsRowPadX
                    anchors.rightMargin: Theme.settingsRowPadX
                    spacing: 10

                    ColumnLayout {
                        id: fileCol
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 3

                        Text {
                            objectName: "settingsRulesFilePath_" + fileRow.index
                            Layout.fillWidth: true
                            text: String(fileRow.modelData.display)
                            textFormat: Text.PlainText
                            elide: Text.ElideMiddle
                            color: Theme.textPrimary
                            font.family: "monospace"
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Rectangle {
                                width: 6
                                height: 6
                                radius: 3
                                color: rulesRoot.statusTone(fileRow.modelData.status)
                            }
                            Text {
                                objectName: "settingsRulesFileDetail_" + fileRow.index
                                Layout.fillWidth: true
                                text: String(fileRow.modelData.detail)
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                color: Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.hintingPreference: Font.PreferNoHinting
                            }
                        }
                    }

                    RulesButton {
                        glyph: rulesRoot.copiedPath === fileRow.modelData.path ? "check" : "copy"
                        label: ""
                        tooltip: qsTr("Copy path")
                        onClicked: rulesRoot.copyPath(String(fileRow.modelData.path))
                    }

                    RulesButton {
                        objectName: "settingsRulesOpen_" + fileRow.index
                        primary: fileRow.index === 0
                        glyph: "external-link"
                        label: fileRow.index === 0 && !rulesRoot.stacked ? qsTr("Open in editor") : qsTr("Open")
                        onClicked: RulesManager.openInEditor(String(fileRow.modelData.path), 1)
                    }
                }
            }
        }
    }

    // ---- Syntax errors (danger) and problems (warning) ----
    Repeater {
        model: RulesManager.syntaxErrors

        SettingsBanner {
            required property var modelData
            objectName: "settingsRulesSyntaxError"
            width: rulesRoot.width
            variant: "danger"
            text: String(modelData.text)
            actionLabel: qsTr("Open at line %1").arg(modelData.line > 0 ? modelData.line : 1)
            onActionClicked: RulesManager.openInEditor(String(modelData.path), Number(modelData.line))
        }
    }

    Rectangle {
        id: problemsBox
        objectName: "settingsRulesProblems"
        visible: RulesManager.problems.length > 0
        width: parent.width
        implicitHeight: problemsCol.implicitHeight + 20
        height: visible ? implicitHeight : 0
        radius: 10
        color: Theme.settingsWarningFill
        border.width: 1
        border.color: Theme.settingsWarningStroke

        Column {
            id: problemsCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.topMargin: 10
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            spacing: 4

            RowLayout {
                width: parent.width
                spacing: 8
                Rectangle {
                    width: 7
                    height: 7
                    radius: 3.5
                    color: rulesRoot.warningTone
                    Layout.alignment: Qt.AlignVCenter
                }
                Text {
                    objectName: "settingsRulesProblemsTitle"
                    Layout.fillWidth: true
                    text: RulesManager.problems.length === 1
                        ? qsTr("1 problem. Ravel skipped that part; everything else works.")
                        : qsTr("%1 problems. Ravel skipped those parts; everything else works.").arg(RulesManager.problems.length)
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: Theme.textPrimary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }
            }

            // A runaway file can have hundreds of problems; the page shows the first ones.
            Repeater {
                model: RulesManager.problems.slice(0, rulesRoot.maxProblemRows)

                Text {
                    id: problemLine
                    required property var modelData
                    required property int index
                    objectName: "settingsRulesProblem_" + index
                    width: problemsCol.width
                    leftPadding: 15
                    text: (modelData.line > 0
                            ? qsTr("line %1").arg(modelData.line)
                            : qsTr("whole file"))
                        + (RulesManager.files.length > 1 ? " (" + modelData.file + ")" : "")
                        + " · " + modelData.message
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: problemMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall + 1
                    font.hintingPreference: Font.PreferNoHinting

                    MouseArea {
                        id: problemMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: RulesManager.openInEditor(String(problemLine.modelData.path), Math.max(1, Number(problemLine.modelData.line)))
                    }
                }
            }

            Text {
                objectName: "settingsRulesProblemsMore"
                visible: RulesManager.problems.length > rulesRoot.maxProblemRows
                width: problemsCol.width
                leftPadding: 15
                text: qsTr("...and %1 more. Run ravel rules check to see them all.").arg(RulesManager.problems.length - rulesRoot.maxProblemRows)
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.hintingPreference: Font.PreferNoHinting
            }
        }
    }

    // ---- Rules, first match wins ----
    SettingsCard {
        objectName: "settingsCard_rules_list"
        visible: RulesManager.ruleCount > 0
        groupTitle: rulesRoot.stacked
            ? qsTr("Rules · first match wins")
            : qsTr("Rules · first match wins, top to bottom. Read-only: edit the file to change them.")

        Repeater {
            model: RulesManager.rules

            Item {
                id: ruleRow
                required property var modelData
                required property int index
                objectName: "settingsRulesRule_" + index
                readonly property bool dim: Boolean(modelData.onlyLater)
                readonly property bool never: String(modelData.neverApplies).length > 0
                width: parent ? parent.width : 0
                implicitHeight: Math.max(Theme.settingsRowMinH + 12, ruleLayout.implicitHeight + 2 * Theme.settingsRowPadY)
                height: implicitHeight

                Rectangle {
                    anchors.fill: parent
                    radius: Theme.settingsCardRadius
                    color: ruleMouse.containsMouse ? Theme.settingsRowHover : "transparent"
                }

                Rectangle {
                    visible: ruleRow.index > 0
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: Theme.settingsRowPadX
                    height: 1
                    color: Theme.settingsRowDivider
                }

                MouseArea {
                    id: ruleMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: RulesManager.openInEditor(String(ruleRow.modelData.path), Number(ruleRow.modelData.line))
                }

                GridLayout {
                    id: ruleLayout
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: Theme.settingsRowPadX
                    anchors.rightMargin: Theme.settingsRowPadX
                    columns: rulesRoot.stacked ? 2 : 3
                    columnSpacing: 12
                    rowSpacing: 4
                    opacity: ruleRow.dim ? 0.6 : 1.0

                    Text {
                        objectName: "settingsRulesRuleLine_" + ruleRow.index
                        Layout.preferredWidth: 34
                        Layout.alignment: Qt.AlignTop
                        Layout.topMargin: 2
                        text: "L" + ruleRow.modelData.line
                        textFormat: Text.PlainText
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.hintingPreference: Font.PreferNoHinting
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Text {
                            objectName: "settingsRulesRuleLabel_" + ruleRow.index
                            Layout.fillWidth: true
                            text: String(ruleRow.modelData.label)
                                + (RulesManager.files.length > 1 && ruleRow.modelData.file !== "rules.toml" ? "  ·  " + ruleRow.modelData.file : "")
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontBody
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 5
                            Repeater {
                                model: ruleRow.modelData.chips
                                Rectangle {
                                    required property var modelData
                                    width: chipText.implicitWidth + 12
                                    height: chipText.implicitHeight + 6
                                    radius: 5
                                    color: Theme.fillMuted
                                    Text {
                                        id: chipText
                                        anchors.centerIn: parent
                                        text: String(parent.modelData)
                                        textFormat: Text.PlainText
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.hintingPreference: Font.PreferNoHinting
                                    }
                                }
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.columnSpan: rulesRoot.stacked ? 2 : 1
                        Layout.alignment: rulesRoot.stacked ? Qt.AlignLeft : (Qt.AlignRight | Qt.AlignTop)
                        Layout.leftMargin: rulesRoot.stacked ? 46 : 0
                        Layout.maximumWidth: rulesRoot.stacked ? -1 : Math.max(160, ruleRow.width * 0.45)
                        spacing: 3

                        RowLayout {
                            Layout.alignment: rulesRoot.stacked ? Qt.AlignLeft : Qt.AlignRight
                            spacing: 6
                            Text {
                                objectName: "settingsRulesRuleAction_" + ruleRow.index
                                Layout.maximumWidth: rulesRoot.stacked ? ruleRow.width - 120 : Math.max(120, ruleRow.width * 0.38)
                                text: String(ruleRow.modelData.action)
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                horizontalAlignment: rulesRoot.stacked ? Text.AlignLeft : Text.AlignRight
                                color: Theme.textPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall + 1
                                font.hintingPreference: Font.PreferNoHinting
                            }
                            RulesLaterTag {
                                objectName: "settingsRulesRuleLater_" + ruleRow.index
                                visible: Boolean(ruleRow.modelData.later)
                            }
                        }
                        Text {
                            objectName: "settingsRulesRuleDetail_" + ruleRow.index
                            Layout.alignment: rulesRoot.stacked ? Qt.AlignLeft : Qt.AlignRight
                            Layout.maximumWidth: rulesRoot.stacked ? ruleRow.width - 60 : Math.max(160, ruleRow.width * 0.45)
                            text: String(ruleRow.modelData.detail)
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            horizontalAlignment: rulesRoot.stacked ? Text.AlignLeft : Text.AlignRight
                            color: ruleRow.never ? rulesRoot.warningTone : Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }
                }
            }
        }
    }

    // ---- Test a link ----
    SettingsCard {
        objectName: "settingsCard_rules_test"
        groupTitle: qsTr("Test a link")

        Item {
            width: parent ? parent.width : 0
            implicitHeight: testCol.implicitHeight + 2 * Theme.settingsRowPadY + 4
            height: implicitHeight

            Column {
                id: testCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.topMargin: Theme.settingsRowPadY + 2
                anchors.leftMargin: Theme.settingsRowPadX
                anchors.rightMargin: Theme.settingsRowPadX
                spacing: 8

                Rectangle {
                    width: parent.width
                    height: 32
                    radius: 7
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: testInput.activeFocus ? Theme.focusRing : Theme.stroke

                    WonderIcon {
                        id: testGlyph
                        anchors.left: parent.left
                        anchors.leftMargin: 9
                        anchors.verticalCenter: parent.verticalCenter
                        name: "search"
                        opticalSize: 14
                        color: Theme.textTertiary
                    }

                    TextInput {
                        id: testInput
                        objectName: "settingsRulesTestInput"
                        anchors.left: testGlyph.right
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        anchors.leftMargin: 8
                        anchors.rightMargin: 9
                        verticalAlignment: TextInput.AlignVCenter
                        text: rulesRoot.testText
                        color: Theme.textPrimary
                        selectionColor: Theme.workspaceAccent
                        selectedTextColor: Theme.accentText
                        font.family: "monospace"
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        clip: true
                        onTextEdited: {
                            rulesRoot.testText = text
                            rulesRoot.runTest()
                        }

                        Text {
                            anchors.fill: parent
                            verticalAlignment: Text.AlignVCenter
                            visible: testInput.text.length === 0
                            text: qsTr("Paste a link, like https://app.slack.com/client")
                            textFormat: Text.PlainText
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting
                        }
                    }
                }

                Repeater {
                    model: rulesRoot.testRows

                    RowLayout {
                        id: testRow
                        required property var modelData
                        required property int index
                        objectName: "settingsRulesTestRow_" + modelData.key
                        width: testCol.width
                        spacing: 12

                        Text {
                            Layout.preferredWidth: rulesRoot.stacked ? 92 : 140
                            text: String(testRow.modelData.key)
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            color: Theme.textTertiary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting
                        }
                        Text {
                            visible: Boolean(testRow.modelData.matched)
                            Layout.maximumWidth: testCol.width * 0.3
                            text: String(testRow.modelData.value)
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 2
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }
                        Text {
                            objectName: "settingsRulesTestDetail_" + testRow.modelData.key
                            Layout.fillWidth: !Boolean(testRow.modelData.later)
                            text: String(testRow.modelData.detail)
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            color: testDetailMouse.containsMouse && testRow.modelData.matched ? Theme.textPrimary : Theme.textSecondary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.hintingPreference: Font.PreferNoHinting

                            MouseArea {
                                id: testDetailMouse
                                anchors.fill: parent
                                enabled: Boolean(testRow.modelData.matched)
                                hoverEnabled: true
                                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                                onClicked: {
                                    var rows = RulesManager.rules
                                    for (var i = 0; i < rows.length; ++i) {
                                        if (rows[i].file === testRow.modelData.file && rows[i].line === testRow.modelData.line) {
                                            RulesManager.openInEditor(String(rows[i].path), Number(rows[i].line))
                                            return
                                        }
                                    }
                                }
                            }
                        }
                        RulesLaterTag {
                            visible: Boolean(testRow.modelData.later)
                        }
                        Item {
                            visible: Boolean(testRow.modelData.later)
                            Layout.fillWidth: true
                        }
                    }
                }

                Text {
                    width: parent.width
                    text: qsTr("Same answer as `ravel rules test <link>`. Add the Space, folder or kind of tab with the options in the CLI.")
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: Theme.textTertiary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.fontSmall
                    font.hintingPreference: Font.PreferNoHinting
                }
            }
        }
    }

    // ---- Small local pieces ----
    component RulesLaterTag: Rectangle {
        width: laterText.implicitWidth + 10
        height: laterText.implicitHeight + 4
        radius: 4
        color: Theme.fillMuted
        Text {
            id: laterText
            anchors.centerIn: parent
            text: qsTr("LATER")
            textFormat: Text.PlainText
            color: Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall - 1
            font.weight: Theme.fontWeightSemiBold
            font.letterSpacing: 0.4
            font.hintingPreference: Font.PreferNoHinting
        }
    }

    component RulesButton: Rectangle {
        id: btn
        property string glyph: ""
        property string label: ""
        property string tooltip: ""
        property bool primary: false
        signal clicked()
        implicitWidth: btnRow.implicitWidth + (label.length > 0 ? 20 : 14)
        implicitHeight: 28
        width: implicitWidth
        height: implicitHeight
        radius: 7
        color: primary
            ? (btnMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.26) : Theme.withA(Theme.workspaceAccent, 0.16))
            : (btnMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
        border.width: 1
        border.color: primary ? Theme.withA(Theme.workspaceAccent, 0.4) : Theme.settingsCardStroke
        Layout.alignment: Qt.AlignVCenter

        RowLayout {
            id: btnRow
            anchors.centerIn: parent
            spacing: 6
            WonderIcon {
                visible: btn.glyph.length > 0
                name: btn.glyph
                opticalSize: 14
                color: btn.primary ? Theme.workspaceAccent : Theme.textSecondary
            }
            Text {
                visible: btn.label.length > 0
                text: btn.label
                textFormat: Text.PlainText
                color: btn.primary ? Theme.workspaceAccent : Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall + 1
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }
        }

        MouseArea {
            id: btnMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: btn.clicked()
        }
    }
}
