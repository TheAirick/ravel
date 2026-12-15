import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell

// 30-second skippable 5-step First-Run Onboarding Wizard (RAV-12).
// Frosted centered card, non-destructive host detection, read-only config.toml friendly.
Popup {
    id: wizardPopup

    property Item backdropSourceItem: null
    property var tabManager: null
    property int currentStep: 0
    property string selectedDmenuSnippet: ""

    signal openSettingsRequested(string section)

    readonly property int stepCount: 5
    readonly property bool isOpen: OnboardingManager.open
    readonly property string chromeStyleChoice: RavelConfig.chromeMode === "none"
        ? "none"
        : (RavelConfig.density === "compact" ? "compact" : "standard")
    readonly property var detectedLaunchers: OnboardingManager.detectedLaunchers || []
    readonly property var detectedCredentialProviders: CredentialManager.availableProviders || []
    readonly property var detectedFallbackBrowsers: FallbackLauncher.availableBrowsers || []
    readonly property var detectedImportSources: BrowserImportService.sources || []
    readonly property var detectedImportBrowserNames: {
        var list = detectedImportSources || []
        var names = []
        var seen = ({})
        for (var i = 0; i < list.length; ++i) {
            var nm = String(list[i].browserName || "")
            if (nm.length > 0 && !seen[nm]) {
                seen[nm] = true
                names.push(nm)
            }
        }
        return names
    }

    onCurrentStepChanged: {
        if (currentStep === 4 && detectedImportSources.length === 0 && !BrowserImportService.scanning)
            BrowserImportService.refreshSources()
    }

    readonly property var stepMeta: [
        {
            icon: "sparkle",
            title: qsTr("Look & Search"),
            subtitle: qsTr("Pick how Ravel looks and your default search engine. Everything stays editable in Settings.")
        },
        {
            icon: "search",
            title: qsTr("Command Palette"),
            subtitle: qsTr("Use Ravel's built-in Ctrl+K palette or connect an installed Linux launcher.")
        },
        {
            icon: "settings",
            title: qsTr("Passwords & Autofill"),
            subtitle: qsTr("Fill logins and one-time codes directly from your Linux password manager.")
        },
        {
            icon: "lightning-bolt",
            title: qsTr("Local Automation"),
            subtitle: qsTr("Off by default. Local scripts and assistants cannot see your tabs unless you opt in.")
        },
        {
            icon: "external-link",
            title: qsTr("Fallback Browser"),
            subtitle: qsTr("Choose a backup browser for sites that need DRM or a quick escape hatch (Ctrl+Shift+F).")
        }
    ]

    readonly property var currentMeta: stepMeta[currentStep] || stepMeta[0]

    function goToStep(stepIdx) {
        var clamped = Math.max(0, Math.min(stepCount - 1, Number(stepIdx)))
        currentStep = clamped
        stepFlick.contentY = 0
    }

    function nextStep() {
        if (currentStep + 1 < stepCount)
            goToStep(currentStep + 1)
        else
            finishWizard()
    }

    function prevStep() {
        if (currentStep > 0)
            goToStep(currentStep - 1)
    }

    function skipWizard() {
        OnboardingManager.skipWizard()
    }

    function finishWizard() {
        OnboardingManager.completeWizard()
    }

    function applyChromeStyle(styleId) {
        if (styleId === "none") {
            RavelConfig.setChromeMode("none")
        } else if (styleId === "compact") {
            RavelConfig.setChromeMode("sidebar")
            RavelConfig.setDensity("compact")
        } else {
            RavelConfig.setChromeMode("sidebar")
            RavelConfig.setDensity("default")
        }
    }

    function selectLauncher(launcherObj) {
        if (!launcherObj) {
            wizardPopup.selectedDmenuSnippet = ""
            RavelConfig.setPaletteProvider("builtin")
            return
        }
        RavelConfig.setPaletteEnabled(true)
        if (Boolean(launcherObj.directProvider)) {
            wizardPopup.selectedDmenuSnippet = ""
            RavelConfig.setPaletteProvider(String(launcherObj.id || "auto"))
        } else {
            wizardPopup.selectedDmenuSnippet = String(launcherObj.commandSnippet || "")
            RavelConfig.setPaletteProvider("auto")
        }
    }

    function enableAutomationWithSpace() {
        RavelConfig.setAutomationEnabled(true)
        RavelConfig.setAutomationSpaceEnabled(true)
        if (wizardPopup.tabManager && wizardPopup.tabManager.ensureAutomationSpace) {
            var spaceId = String(wizardPopup.tabManager.ensureAutomationSpace() || "")
            if (spaceId.length > 0)
                RavelConfig.setSpaceAutomationTrust(spaceId, "read-only")
        }
    }

    Connections {
        target: OnboardingManager
        function onOpenChanged() {
            if (OnboardingManager.open) {
                wizardPopup.currentStep = 0
                wizardPopup.selectedDmenuSnippet = ""
                CredentialManager.refreshProviders()
                FallbackLauncher.ensureDiscovered()
                if (!wizardPopup.visible)
                    wizardPopup.open()
            } else {
                if (wizardPopup.visible)
                    wizardPopup.close()
            }
        }
    }

    Component.onCompleted: {
        if (OnboardingManager.open) {
            CredentialManager.refreshProviders()
            FallbackLauncher.ensureDiscovered()
            wizardPopup.open()
        }
    }

    popupType: Popup.Item
    modal: true
    focus: true
    padding: 0
    margins: 0
    z: 240
    closePolicy: Popup.NoAutoClose

    width: Math.min(540, Math.max(280, (parent ? parent.width : 640) - 32))
    height: Math.min(520, Math.max(320, (parent ? parent.height : 560) - 48))
    x: Math.round(((parent ? parent.width : width) - width) / 2)
    y: Math.round(((parent ? parent.height : height) - height) / 2)

    Overlay.modal: Rectangle {
        color: Theme.darkMode ? Qt.rgba(0, 0, 0, 0.48) : Qt.rgba(0, 0, 0, 0.28)
    }

    enter: Transition {
        NumberAnimation {
            property: "opacity"
            from: 0.0
            to: 1.0
            duration: Motion.quick
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    exit: Transition {
        NumberAnimation {
            property: "opacity"
            from: 1.0
            to: 0.0
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeInCurve
        }
    }

    background: Item {
        SoftShadow {
            anchors.fill: parent
            radius: Theme.radiusControl + 6
            blurSigma: 20.0
            spread: 44.0
            offsetY: 14.0
            active: wizardPopup.visible && wizardPopup.opacity > 0.01
        }

        FrostedBackdrop {
            anchors.fill: parent
            sourceItem: wizardPopup.backdropSourceItem
                ? wizardPopup.backdropSourceItem
                : (Window.window && Window.window.popoverBackdropSource ? Window.window.popoverBackdropSource : null)
            active: wizardPopup.visible && wizardPopup.opacity > 0.01
            sourceOffsetX: wizardPopup.x
            sourceOffsetY: wizardPopup.y
            radius: Theme.radiusControl + 6
            borderWidth: Theme.borderWidth
        }

        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusControl + 6
            color: Qt.rgba(Theme.popover.r, Theme.popover.g, Theme.popover.b, Theme.darkMode ? 0.90 : 0.95)
            border.width: Theme.borderWidth
            border.color: Theme.popoverStroke
        }
    }

    contentItem: Item {
        id: wizardBody
        focus: true

        Keys.onEscapePressed: function(event) {
            wizardPopup.skipWizard()
            event.accepted = true
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // ---- Header: Icon, Step Title, Step Dots, and Skip ----
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: headerCol.implicitHeight + 28

                Column {
                    id: headerCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 22
                    anchors.rightMargin: 22
                    spacing: 8

                    RowLayout {
                        width: parent.width
                        spacing: 10

                        Image {
                            objectName: "onboardingAppIcon"
                            visible: wizardPopup.currentStep === 0
                            Layout.preferredWidth: 30
                            Layout.preferredHeight: 30
                            source: AppIconManager.iconSource
                            sourceSize: Qt.size(64, 64)
                            fillMode: Image.PreserveAspectFit
                            smooth: true
                            mipmap: true
                        }

                        Rectangle {
                            visible: wizardPopup.currentStep > 0
                            Layout.preferredWidth: 30
                            Layout.preferredHeight: 30
                            radius: 8
                            color: Theme.withA(Theme.workspaceAccent, 0.16)
                            border.width: 1
                            border.color: Theme.withA(Theme.workspaceAccent, 0.42)

                            WonderIcon {
                                anchors.centerIn: parent
                                name: String(wizardPopup.currentMeta.icon || "sparkle")
                                opticalSize: 16
                                color: Theme.workspaceAccent
                            }
                        }

                        Column {
                            Layout.fillWidth: true
                            spacing: 1

                            Text {
                                objectName: "onboardingStepTitle"
                                width: parent.width
                                text: String(wizardPopup.currentMeta.title || "")
                                color: Theme.textPrimary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody + 3
                                font.weight: Theme.fontWeightSemiBold
                                font.hintingPreference: Font.PreferNoHinting
                                elide: Text.ElideRight
                            }

                            Text {
                                width: parent.width
                                text: qsTr("Welcome to Ravel \u00B7 Step %1 of %2")
                                    .arg(wizardPopup.currentStep + 1)
                                    .arg(wizardPopup.stepCount)
                                color: Theme.textTertiary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.hintingPreference: Font.PreferNoHinting
                                elide: Text.ElideRight
                            }
                        }

                        // Step dots (1-5)
                        Row {
                            Layout.alignment: Qt.AlignVCenter
                            spacing: 5
                            visible: wizardPopup.width >= 380

                            Repeater {
                                model: wizardPopup.stepCount
                                delegate: Rectangle {
                                    required property int index
                                    width: index === wizardPopup.currentStep ? 16 : 6
                                    height: 6
                                    radius: 3
                                    color: index === wizardPopup.currentStep
                                        ? Theme.workspaceAccent
                                        : (index < wizardPopup.currentStep ? Theme.withA(Theme.workspaceAccent, 0.45) : Theme.stroke)
                                    Behavior on width {
                                        enabled: Motion.scale > 0
                                        NumberAnimation { duration: Motion.fast }
                                    }
                                }
                            }
                        }

                        // Skip button (always visible on every step)
                        Rectangle {
                            id: skipBtn
                            objectName: "onboardingSkipButton"
                            Layout.preferredWidth: skipLabel.implicitWidth + 16
                            Layout.preferredHeight: 28
                            radius: 6
                            color: skipMouse.pressed
                                ? Theme.fillPressed
                                : (skipMouse.containsMouse ? Theme.fillStrong : "transparent")
                            border.width: 1
                            border.color: skipBtn.activeFocus ? Theme.focusRing : "transparent"
                            activeFocusOnTab: true

                            Keys.onReturnPressed: wizardPopup.skipWizard()
                            Keys.onSpacePressed: wizardPopup.skipWizard()

                            Text {
                                id: skipLabel
                                anchors.centerIn: parent
                                text: qsTr("Skip")
                                color: skipMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall + 1
                                font.weight: Theme.fontWeightMedium
                                font.hintingPreference: Font.PreferNoHinting
                            }

                            MouseArea {
                                id: skipMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: wizardPopup.skipWizard()
                            }
                        }
                    }

                    Text {
                        width: parent.width
                        text: String(wizardPopup.currentMeta.subtitle || "")
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall + 1
                        font.hintingPreference: Font.PreferNoHinting
                        wrapMode: Text.WordWrap
                    }

                    Text {
                        objectName: "onboardingReadOnlyNote"
                        visible: RavelConfig.readOnlyConfig
                        width: parent.width
                        text: qsTr("Your config file is read-only. Choices apply for this session, and setup completion is saved separately.")
                        color: Theme.textTertiary
                        font.family: Theme.fontFamily
                        font.pixelSize: Theme.fontSmall
                        font.hintingPreference: Font.PreferNoHinting
                        wrapMode: Text.WordWrap
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: Theme.stroke
            }

            // ---- Step Body ----
            Flickable {
                id: stepFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: stepContentContainer.implicitHeight + 32
                boundsBehavior: Flickable.StopAtBounds
                clip: true

                Item {
                    id: stepContentContainer
                    x: 22
                    y: 16
                    width: Math.max(0, stepFlick.width - 44)
                    implicitHeight: stepStack.implicitHeight
                    height: implicitHeight

                    Column {
                        id: stepStack
                        width: parent.width
                        spacing: 14

                        // ===== STEP 1: Look & Search =====
                        Column {
                            objectName: "onboardingStep_0"
                            visible: wizardPopup.currentStep === 0
                            width: parent.width
                            spacing: 14

                            Column {
                                width: parent.width
                                spacing: 6

                                Text {
                                    text: qsTr("Theme")
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody - 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                }

                                Flow {
                                    width: parent.width
                                    spacing: 8

                                    Repeater {
                                        model: [
                                            { value: "system", label: RavelConfig.darkMode ? qsTr("Auto (Dark)") : qsTr("Auto (Light)") },
                                            { value: "dark", label: qsTr("Dark") },
                                            { value: "light", label: qsTr("Light") }
                                        ]
                                        delegate: Rectangle {
                                            required property var modelData
                                            readonly property bool selected: RavelConfig.themeMode === String(modelData.value)
                                            width: themeOptText.implicitWidth + 24
                                            height: 32
                                            radius: 7
                                            color: selected ? Theme.withA(Theme.workspaceAccent, 0.20) : (themeOptMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                            border.width: 1
                                            border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                            Text {
                                                id: themeOptText
                                                anchors.centerIn: parent
                                                text: String(modelData.label)
                                                color: selected ? Theme.textPrimary : Theme.textSecondary
                                                font.family: Theme.fontFamily
                                                font.pixelSize: Theme.fontSmall + 1
                                                font.weight: selected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                                                font.hintingPreference: Font.PreferNoHinting
                                            }

                                            MouseArea {
                                                id: themeOptMouse
                                                anchors.fill: parent
                                                hoverEnabled: true
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: RavelConfig.setThemeMode(String(modelData.value))
                                            }
                                        }
                                    }
                                }
                            }

                            Column {
                                width: parent.width
                                spacing: 6

                                Text {
                                    text: qsTr("Browser Layout")
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody - 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                }

                                Flow {
                                    width: parent.width
                                    spacing: 8

                                    Repeater {
                                        model: [
                                            { value: "standard", label: qsTr("Standard") },
                                            { value: "compact", label: qsTr("Compact") },
                                            { value: "none", label: qsTr("Zero-Chrome") }
                                        ]
                                        delegate: Rectangle {
                                            required property var modelData
                                            readonly property bool selected: wizardPopup.chromeStyleChoice === String(modelData.value)
                                            width: layoutOptText.implicitWidth + 24
                                            height: 32
                                            radius: 7
                                            color: selected ? Theme.withA(Theme.workspaceAccent, 0.20) : (layoutOptMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                            border.width: 1
                                            border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                            Text {
                                                id: layoutOptText
                                                anchors.centerIn: parent
                                                text: String(modelData.label)
                                                color: selected ? Theme.textPrimary : Theme.textSecondary
                                                font.family: Theme.fontFamily
                                                font.pixelSize: Theme.fontSmall + 1
                                                font.weight: selected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                                                font.hintingPreference: Font.PreferNoHinting
                                            }

                                            MouseArea {
                                                id: layoutOptMouse
                                                anchors.fill: parent
                                                hoverEnabled: true
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: wizardPopup.applyChromeStyle(String(modelData.value))
                                            }
                                        }
                                    }
                                }
                            }

                            Column {
                                width: parent.width
                                spacing: 6

                                Text {
                                    text: qsTr("Default Search Engine")
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontBody - 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                }

                                Flow {
                                    width: parent.width
                                    spacing: 8

                                    Repeater {
                                        model: [
                                            { value: "kagi", label: qsTr("Kagi") },
                                            { value: "duckduckgo", label: qsTr("DuckDuckGo") },
                                            { value: "google", label: qsTr("Google") },
                                            { value: "brave", label: qsTr("Brave") },
                                            { value: "startpage", label: qsTr("Startpage") }
                                        ]
                                        delegate: Rectangle {
                                            required property var modelData
                                            readonly property bool selected: RavelConfig.searchEngine === String(modelData.value)
                                            width: searchOptText.implicitWidth + 22
                                            height: 32
                                            radius: 7
                                            color: selected ? Theme.withA(Theme.workspaceAccent, 0.20) : (searchOptMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                            border.width: 1
                                            border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                            Text {
                                                id: searchOptText
                                                anchors.centerIn: parent
                                                text: String(modelData.label)
                                                color: selected ? Theme.textPrimary : Theme.textSecondary
                                                font.family: Theme.fontFamily
                                                font.pixelSize: Theme.fontSmall + 1
                                                font.weight: selected ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                                                font.hintingPreference: Font.PreferNoHinting
                                            }

                                            MouseArea {
                                                id: searchOptMouse
                                                anchors.fill: parent
                                                hoverEnabled: true
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: RavelConfig.setSearchEngine(String(modelData.value))
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // ===== STEP 2: Command Palette =====
                        Column {
                            objectName: "onboardingStep_1"
                            visible: wizardPopup.currentStep === 1
                            width: parent.width
                            spacing: 10

                            Rectangle {
                                width: parent.width
                                height: builtinCol.implicitHeight + 20
                                radius: 9
                                readonly property bool selected: RavelConfig.paletteProvider === "builtin"
                                color: selected ? Theme.withA(Theme.workspaceAccent, 0.16) : (builtinMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                border.width: 1
                                border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                Column {
                                    id: builtinCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    spacing: 2

                                    Text {
                                        width: parent.width
                                        text: qsTr("Built-in Command Palette (%1)").arg(RavelConfig.paletteShortcut)
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody - 1
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                    }

                                    Text {
                                        width: parent.width
                                        text: qsTr("Search open tabs, Spaces, and actions right inside Ravel.")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.hintingPreference: Font.PreferNoHinting
                                        wrapMode: Text.WordWrap
                                    }
                                }

                                MouseArea {
                                    id: builtinMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: wizardPopup.selectLauncher(null)
                                }
                            }

                            Text {
                                width: parent.width
                                text: wizardPopup.detectedLaunchers.length > 0
                                    ? qsTr("Detected launchers on this system:")
                                    : qsTr("No external Linux launchers detected on PATH. Built-in Ctrl+K is ready to use.")
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.WordWrap
                            }

                            Repeater {
                                model: wizardPopup.detectedLaunchers
                                delegate: Rectangle {
                                    id: launcherCard
                                    required property var modelData
                                    readonly property bool selected: Boolean(modelData.directProvider)
                                        ? (RavelConfig.paletteProvider === String(modelData.id))
                                        : (wizardPopup.selectedDmenuSnippet.length > 0)
                                    width: parent.width
                                    height: launcherCardCol.implicitHeight + 18
                                    radius: 8
                                    color: selected ? Theme.withA(Theme.workspaceAccent, 0.16) : (launcherCardMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                    border.width: 1
                                    border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                    Column {
                                        id: launcherCardCol
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        anchors.leftMargin: 12
                                        anchors.rightMargin: 12
                                        spacing: 2

                                        Text {
                                            width: parent.width
                                            text: String(launcherCard.modelData.name || launcherCard.modelData.id || "")
                                            color: Theme.textPrimary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontBody - 1
                                            font.weight: Theme.fontWeightMedium
                                            font.hintingPreference: Font.PreferNoHinting
                                            elide: Text.ElideRight
                                        }

                                        Text {
                                            width: parent.width
                                            text: String(launcherCard.modelData.program || "")
                                            color: Theme.textTertiary
                                            font.family: "monospace"
                                            font.pixelSize: Theme.fontSmall - 1
                                            font.hintingPreference: Font.PreferNoHinting
                                            elide: Text.ElideMiddle
                                        }
                                    }

                                    MouseArea {
                                        id: launcherCardMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: wizardPopup.selectLauncher(launcherCard.modelData)
                                    }
                                }
                            }

                            Rectangle {
                                visible: wizardPopup.selectedDmenuSnippet.length > 0
                                width: parent.width
                                height: dmenuSnippetText.implicitHeight + 16
                                radius: 7
                                color: Theme.fillMuted
                                border.width: 1
                                border.color: Theme.stroke

                                Text {
                                    id: dmenuSnippetText
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.margins: 8
                                    text: wizardPopup.selectedDmenuSnippet
                                    color: Theme.textSecondary
                                    font.family: "monospace"
                                    font.pixelSize: Theme.fontSmall - 1
                                    font.hintingPreference: Font.PreferNoHinting
                                    wrapMode: Text.WrapAnywhere
                                }
                            }
                        }

                        // ===== STEP 3: Passwords & Autofill =====
                        Column {
                            objectName: "onboardingStep_2"
                            visible: wizardPopup.currentStep === 2
                            width: parent.width
                            spacing: 10

                            Text {
                                width: parent.width
                                text: String(CredentialManager.providerStatusText || qsTr("Checking installed password managers..."))
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall + 1
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.WordWrap
                            }

                            Repeater {
                                model: wizardPopup.detectedCredentialProviders
                                delegate: Rectangle {
                                    id: credCard
                                    required property var modelData
                                    readonly property bool isAvail: Boolean(modelData.available)
                                    readonly property bool selected: RavelConfig.credentialsEnabled
                                        && (RavelConfig.credentialsProvider === String(modelData.id)
                                            || (RavelConfig.credentialsProvider === "auto"
                                                && CredentialManager.activeProviderId === String(modelData.id)))
                                    width: parent.width
                                    height: credCol.implicitHeight + 18
                                    radius: 8
                                    opacity: isAvail ? 1.0 : 0.55
                                    color: selected ? Theme.withA(Theme.workspaceAccent, 0.16) : (credMouse.containsMouse && isAvail ? Theme.fillStrong : Theme.fillMuted)
                                    border.width: 1
                                    border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                    Column {
                                        id: credCol
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        anchors.leftMargin: 12
                                        anchors.rightMargin: 12
                                        spacing: 2

                                        Text {
                                            width: parent.width
                                            text: String(credCard.modelData.name || credCard.modelData.id || "")
                                            color: Theme.textPrimary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontBody - 1
                                            font.weight: Theme.fontWeightMedium
                                            font.hintingPreference: Font.PreferNoHinting
                                            elide: Text.ElideRight
                                        }

                                        Text {
                                            width: parent.width
                                            text: credCard.isAvail
                                                ? qsTr("Detected and ready for 1-click autofill")
                                                : qsTr("Not detected on this machine")
                                            color: credCard.isAvail ? Theme.workspaceAccent : Theme.textTertiary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontSmall
                                            font.hintingPreference: Font.PreferNoHinting
                                            elide: Text.ElideRight
                                        }
                                    }

                                    MouseArea {
                                        id: credMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        enabled: credCard.isAvail
                                        cursorShape: credCard.isAvail ? Qt.PointingHandCursor : Qt.ArrowCursor
                                        onClicked: {
                                            RavelConfig.setCredentialsEnabled(true)
                                            RavelConfig.setCredentialsProvider(String(credCard.modelData.id || "auto"))
                                        }
                                    }
                                }
                            }

                            Rectangle {
                                width: parent.width
                                height: 34
                                radius: 7
                                readonly property bool offSelected: !RavelConfig.credentialsEnabled
                                color: offSelected ? Theme.withA(Theme.workspaceAccent, 0.16) : (credOffMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                border.width: 1
                                border.color: offSelected ? Theme.workspaceAccent : Theme.stroke

                                Text {
                                    anchors.centerIn: parent
                                    text: qsTr("Leave Password Autofill Off for Now")
                                    color: Theme.textPrimary
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall + 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                }

                                MouseArea {
                                    id: credOffMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: RavelConfig.setCredentialsEnabled(false)
                                }
                            }
                        }

                        // ===== STEP 4: Local Automation (Optional) =====
                        Column {
                            objectName: "onboardingStep_3"
                            visible: wizardPopup.currentStep === 3
                            width: parent.width
                            spacing: 10

                            Rectangle {
                                objectName: "onboardingAutoOffCard"
                                width: parent.width
                                height: autoOffCol.implicitHeight + 22
                                radius: 9
                                readonly property bool selected: !RavelConfig.automationEnabled
                                color: selected ? Theme.withA(Theme.workspaceAccent, 0.16) : (autoOffMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                border.width: 1
                                border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                Column {
                                    id: autoOffCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    spacing: 3

                                    Text {
                                        width: parent.width
                                        text: qsTr("Keep Off (Recommended)")
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody - 1
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                    }

                                    Text {
                                        width: parent.width
                                        text: qsTr("Pure browser mode. No local automation socket runs, and nothing external can read or control your tabs.")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.hintingPreference: Font.PreferNoHinting
                                        wrapMode: Text.WordWrap
                                    }
                                }

                                MouseArea {
                                    id: autoOffMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: RavelConfig.setAutomationEnabled(false)
                                }
                            }

                            Rectangle {
                                objectName: "onboardingAutoOnCard"
                                width: parent.width
                                height: autoOnCol.implicitHeight + 22
                                radius: 9
                                readonly property bool selected: RavelConfig.automationEnabled
                                color: selected ? Theme.withA(Theme.workspaceAccent, 0.16) : (autoOnMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                border.width: 1
                                border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                Column {
                                    id: autoOnCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    spacing: 3

                                    Text {
                                        width: parent.width
                                        text: qsTr("Turn On + Create Read-Only Automation Space")
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody - 1
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                        wrapMode: Text.WordWrap
                                    }

                                    Text {
                                        width: parent.width
                                        text: qsTr("Enables local opt-in control and adds a dedicated Read-Only Space while keeping your personal Spaces private.")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.hintingPreference: Font.PreferNoHinting
                                        wrapMode: Text.WordWrap
                                    }
                                }

                                MouseArea {
                                    id: autoOnMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: wizardPopup.enableAutomationWithSpace()
                                }
                            }
                        }

                        // ===== STEP 5: Fallback Browser =====
                        Column {
                            objectName: "onboardingStep_4"
                            visible: wizardPopup.currentStep === 4
                            width: parent.width
                            spacing: 10

                            Rectangle {
                                width: parent.width
                                height: autoBrowserCol.implicitHeight + 18
                                radius: 8
                                readonly property bool selected: RavelConfig.fallbackBrowser === "auto"
                                color: selected ? Theme.withA(Theme.workspaceAccent, 0.16) : (autoBrowserMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                border.width: 1
                                border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                Column {
                                    id: autoBrowserCol
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.leftMargin: 12
                                    anchors.rightMargin: 12
                                    spacing: 2

                                    Text {
                                        width: parent.width
                                        text: FallbackLauncher.autoBrowserName.length > 0
                                            ? qsTr("Auto (%1)").arg(FallbackLauncher.autoBrowserName)
                                            : qsTr("Auto")
                                        color: Theme.textPrimary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontBody - 1
                                        font.weight: Theme.fontWeightSemiBold
                                        font.hintingPreference: Font.PreferNoHinting
                                        elide: Text.ElideRight
                                    }

                                    Text {
                                        width: parent.width
                                        text: qsTr("Automatically use your system's best installed backup browser.")
                                        color: Theme.textSecondary
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall
                                        font.hintingPreference: Font.PreferNoHinting
                                        wrapMode: Text.WordWrap
                                    }
                                }

                                MouseArea {
                                    id: autoBrowserMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: RavelConfig.setFallbackBrowser("auto")
                                }
                            }

                            Text {
                                visible: wizardPopup.detectedFallbackBrowsers.length === 0
                                width: parent.width
                                text: FallbackLauncher.discovering
                                    ? qsTr("Scanning installed browsers...")
                                    : qsTr("No other browsers detected yet. You can set one anytime in Settings.")
                                color: Theme.textSecondary
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontSmall
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.WordWrap
                            }

                            Repeater {
                                model: wizardPopup.detectedFallbackBrowsers
                                delegate: Rectangle {
                                    id: fbCard
                                    required property var modelData
                                    readonly property string cfgVal: String(modelData.configValue || "")
                                    readonly property bool selected: RavelConfig.fallbackBrowser === cfgVal && cfgVal.length > 0
                                    width: parent.width
                                    height: fbCol.implicitHeight + 16
                                    radius: 8
                                    color: selected ? Theme.withA(Theme.workspaceAccent, 0.16) : (fbMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                                    border.width: 1
                                    border.color: selected ? Theme.workspaceAccent : Theme.stroke

                                    Column {
                                        id: fbCol
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        anchors.leftMargin: 12
                                        anchors.rightMargin: 12
                                        spacing: 2

                                        Text {
                                            width: parent.width
                                            text: String(fbCard.modelData.name || fbCard.cfgVal)
                                            color: Theme.textPrimary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontBody - 1
                                            font.weight: Theme.fontWeightMedium
                                            font.hintingPreference: Font.PreferNoHinting
                                            elide: Text.ElideRight
                                        }

                                        Text {
                                            visible: String(fbCard.modelData.detail || "").length > 0
                                            width: parent.width
                                            text: String(fbCard.modelData.detail || "")
                                            color: Theme.textTertiary
                                            font.family: Theme.fontFamily
                                            font.pixelSize: Theme.fontSmall
                                            font.hintingPreference: Font.PreferNoHinting
                                            elide: Text.ElideRight
                                        }
                                    }

                                    MouseArea {
                                        id: fbMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: RavelConfig.setFallbackBrowser(fbCard.cfgVal)
                                    }
                                }
                            }

                            // Subtle link to Settings -> Import from Browser (RAV-44 §4.5)
                            Rectangle {
                                id: importLinkRow
                                objectName: "onboardingImportLink"
                                visible: wizardPopup.detectedImportBrowserNames.length > 0
                                width: parent.width
                                height: importLinkText.implicitHeight + 14
                                radius: 7
                                color: importLinkMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.12) : "transparent"
                                border.width: importLinkRow.activeFocus ? 2 : 0
                                border.color: Theme.focusRing
                                activeFocusOnTab: visible

                                function triggerImportLink() {
                                    OnboardingManager.completeWizard()
                                    wizardPopup.openSettingsRequested("import")
                                }

                                Keys.onReturnPressed: triggerImportLink()
                                Keys.onSpacePressed: triggerImportLink()

                                Text {
                                    id: importLinkText
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.leftMargin: 6
                                    anchors.rightMargin: 6
                                    text: {
                                        var names = wizardPopup.detectedImportBrowserNames
                                        if (names.length === 0)
                                            return ""
                                        if (names.length === 1)
                                            return qsTr("Bring your bookmarks from %1 \u2192").arg(names[0])
                                        return qsTr("Bring your bookmarks from %1 and %2 more \u2192").arg(names[0]).arg(names.length - 1)
                                    }
                                    color: Theme.workspaceAccent
                                    font.family: Theme.fontFamily
                                    font.pixelSize: Theme.fontSmall + 1
                                    font.weight: Theme.fontWeightMedium
                                    font.hintingPreference: Font.PreferNoHinting
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }

                                MouseArea {
                                    id: importLinkMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: importLinkRow.triggerImportLink()
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: Theme.stroke
            }

            // ---- Footer: Back / Next / Start Browsing ----
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: 54

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 22
                    anchors.rightMargin: 22
                    spacing: 10

                    Rectangle {
                        id: backBtn
                        objectName: "onboardingBackButton"
                        visible: wizardPopup.currentStep > 0
                        Layout.preferredWidth: backLabel.implicitWidth + 24
                        Layout.preferredHeight: 32
                        radius: 7
                        color: backMouse.pressed
                            ? Theme.fillPressed
                            : (backMouse.containsMouse ? Theme.fillStrong : Theme.fillMuted)
                        border.width: 1
                        border.color: backBtn.activeFocus ? Theme.focusRing : Theme.stroke
                        activeFocusOnTab: visible

                        Keys.onReturnPressed: wizardPopup.prevStep()
                        Keys.onSpacePressed: wizardPopup.prevStep()

                        Text {
                            id: backLabel
                            anchors.centerIn: parent
                            text: qsTr("Back")
                            color: Theme.textPrimary
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: Theme.fontWeightMedium
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: backMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: wizardPopup.prevStep()
                        }
                    }

                    Item {
                        Layout.fillWidth: true
                    }

                    Rectangle {
                        id: primaryBtn
                        objectName: wizardPopup.currentStep + 1 < wizardPopup.stepCount
                            ? "onboardingNextButton"
                            : "onboardingFinishButton"
                        Layout.preferredWidth: primaryLabel.implicitWidth + 28
                        Layout.preferredHeight: 34
                        radius: 7
                        color: primaryMouse.pressed
                            ? Theme.withA(Theme.workspaceAccent, 0.80)
                            : (primaryMouse.containsMouse ? Theme.withA(Theme.workspaceAccent, 0.92) : Theme.workspaceAccent)
                        border.width: 1
                        border.color: primaryBtn.activeFocus ? Theme.focusRing : "transparent"
                        activeFocusOnTab: true

                        Keys.onReturnPressed: wizardPopup.nextStep()
                        Keys.onSpacePressed: wizardPopup.nextStep()

                        Text {
                            id: primaryLabel
                            anchors.centerIn: parent
                            text: wizardPopup.currentStep + 1 < wizardPopup.stepCount
                                ? qsTr("Next")
                                : qsTr("Start Browsing")
                            color: Theme.accentText
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.weight: Theme.fontWeightSemiBold
                            font.hintingPreference: Font.PreferNoHinting
                        }

                        MouseArea {
                            id: primaryMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: wizardPopup.nextStep()
                        }
                    }
                }
            }
        }
    }
}
