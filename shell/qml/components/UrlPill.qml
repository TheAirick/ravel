import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Sidebar URL pill (§2.4, RAV-40 §2): 34 px tall, radius 10.
// At rest shows bold host + muted path with a GPU right-edge fade and quiet trailing "...".
// Hovering/clicking the trailing "..." unfolds [contextual] [Copy] [Site Controls] right-to-left
// without moving the URL text, while hovering the URL text or Reader Mode badge keeps them stationary.
Rectangle {
    id: pill

    component StaggerSlot: Item {
        id: slotRoot
        property int staggerIndex: 0
        property bool shown: false
        default property alias content: slotInner.data
        width: 24
        height: 24

        onShownChanged: {
            slotInAnim.stop()
            if (shown) {
                if (Motion.reducedMotion) {
                    slotInner.opacity = 1.0
                    slotInner.x = 0
                    slotInner.scale = 1.0
                } else {
                    slotInner.opacity = 0.0
                    slotInner.x = 4
                    slotInner.scale = 0.92
                    slotInAnim.restart()
                }
            }
        }

        Item {
            id: slotInner
            width: 24
            height: 24
            x: 0
            opacity: 1.0
            scale: 1.0

            SequentialAnimation {
                id: slotInAnim
                PauseAnimation { duration: slotRoot.staggerIndex * Motion.pillRevealStagger }
                ParallelAnimation {
                    OpacityAnimator {
                        target: slotInner
                        from: 0.0
                        to: 1.0
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                    XAnimator {
                        target: slotInner
                        from: 4
                        to: 0
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                    ScaleAnimator {
                        target: slotInner
                        from: 0.92
                        to: 1.0
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }
            }
        }
    }

    RavelToolTipHost {}

    property var tabManager: null
    property var activeWebView: tabManager ? tabManager.activeWebView : null
    property string url: ""
    property int activeTabId: -1
    property bool isLoading: false
    property real loadProgress: 0.0
    property bool quickActionsEnabled: true
    property bool startPageActive: false
    property bool siteControlsOpen: false
    // #if RAVEL_BUILD_TESTS
    property bool forceRevealForTesting: false
    // #endif
    property string readerState: "off"

    // AOT-safe cached state refreshed via Connections + refreshParts().
    property var parts: ({ host: "", path: "", kind: "blank", secure: true, showMore: false })
    property var boostState: ({ eligible: false, host: "", exists: false, domain: "", hasCss: false, hasJs: false, enabled: false, fileLabel: "" })
    property bool autofillEligible: false
    property bool _copied: false
    property bool _clickRevealed: false
    property bool revealed: false

    signal navigate(string rawUrl)
    signal cancelEdit()
    signal startPageFocusRequested()
    signal openSettingsRequested(string section)
    signal siteControlsToggleRequested(Item anchor)
    signal siteControlsFocusThisSiteRequested(Item anchor)
    signal autofillRequested()
    signal copyUrlRequested()
    signal readerToggleRequested()

    readonly property bool readerOn: readerState === "on" || readerState === "loading"

    readonly property bool editing: urlInput.activeFocus
    readonly property bool hovered: (pillHover.hovered || pillMouse.containsMouse) && !editing
    readonly property bool hasOpenMenu: urlContextMenu.visible
    readonly property string urlKind: String(pill.parts.kind || "blank")
    readonly property bool isSettingsUrl: pill.urlKind === "internal" && pill.hostLabel === "Settings"
    readonly property bool isUnknownSchemeUrl: pill.urlKind === "unknown"
    readonly property bool isSecure: pill.urlKind === "web"
        && Boolean(pill.parts.secure)
        && Boolean(pill.activeWebView && pill.activeWebView.connectionSecure)
    readonly property bool showWarningIcon: !pill.isSettingsUrl
        && pill.urlKind !== "file"
        && pill.urlKind !== "blank"
        && !pill.isSecure
        && pill.url.length > 0
    readonly property string hostLabel: String(pill.parts.host || "")
    readonly property string pathLabel: String(pill.parts.path || "")
    readonly property bool showMore: Boolean(pill.parts.showMore)
    readonly property string editableUrl: {
        if (!pill.url)
            return ""
        const s = pill.url.trim()
        if (s.length === 0 || s.toLowerCase() === "about:blank")
            return ""
        return s
    }
    readonly property string searchPlaceholder: pill.startPageActive
        ? qsTr("Search or enter address")
        : qsTr("Search with %1 or enter URL").arg(RavelConfig.searchEngineDisplayName)

    readonly property bool showSiteControlsBtn: pill.showMore
        && (pill.urlKind === "web" || pill.urlKind === "insecure" || pill.urlKind === "file" || pill.urlKind === "internal")
    readonly property bool showBoostContextual: pill.showMore
        && RavelConfig.boostsEnabled
        && Boolean(pill.boostState.exists)
        && Boolean(pill.boostState.enabled)
    readonly property bool showAutofillContextual: pill.showMore
        && !pill.showBoostContextual
        && RavelConfig.credentialsEnabled
        && pill.autofillEligible
    readonly property bool showContextualBtn: pill.showBoostContextual || pill.showAutofillContextual
    readonly property int visibleActionCount: (pill.showContextualBtn ? 1 : 0)
        + (pill.showMore ? 1 : 0)
        + (pill.showSiteControlsBtn ? 1 : 0)
    readonly property int actionClusterWidth: pill.visibleActionCount > 0
        ? (pill.visibleActionCount * 24 + (pill.visibleActionCount - 1) * 2)
        : 0

    readonly property bool copyFeedbackActive: pill._copied
    readonly property bool actionsHaveFocus: contextualBtn.activeFocus || copyBtn.activeFocus || siteControlsBtn.activeFocus
    readonly property bool actionTrayHovered: moreTriggerHover.hovered || (pill.revealed && actionsTrayHover.hovered)
    readonly property bool revealWanted: pill.quickActionsEnabled
        && !pill.editing
        && pill.showMore
        && (pill.actionTrayHovered
            || pill.actionsHaveFocus
            || pill._clickRevealed
            || pill.siteControlsOpen
            || pill.copyFeedbackActive
    // #if RAVEL_BUILD_TESTS
            || pill.forceRevealForTesting
    // #endif
            )

    readonly property real _readerBadgeReserve: (pill.readerOn && pill.showMore) ? 26 : 0
    readonly property real restRightInset: ((!pill.quickActionsEnabled || !pill.showMore)
        ? Theme.urlPadX
        : (24 + 5 + 4)) + pill._readerBadgeReserve
    readonly property real textRightInset: {
        if (!pill.showMore)
            return Theme.urlPadX
        if (!pill.quickActionsEnabled)
            return Theme.urlPadX + pill._readerBadgeReserve
        if (pill.revealed)
            return pill.actionClusterWidth + 5 + 4 + pill._readerBadgeReserve
        return pill.restRightInset
    }

    readonly property real leadingIconReserve: (pill.isSettingsUrl || pill.showWarningIcon)
        ? (16 + Theme.iconTextGap)
        : 0
    // Account for the 24px right-edge fade zone and keep the overflow decision bound to restRightInset
    // (never revealed textRightInset) so hovering never flips elide mode or shifts text horizontally.
    readonly property real hostSafeWidth: Math.max(0, idleFade.width - pill.restRightInset - Theme.fadeW)
    readonly property bool hostOverflows: pill.hostLabel.length > 0
        && pill.hostSafeWidth > 1
        && hostMetrics.advanceWidth > pill.hostSafeWidth

    function refreshParts(): void {
        if (pill.startPageActive) {
            pill.parts = ({ host: "", path: "", kind: "blank", secure: true, showMore: false })
            pill.boostState = ({ eligible: false, host: "", exists: false, domain: "", hasCss: false, hasJs: false, enabled: false, fileLabel: "" })
            pill.autofillEligible = false
            return
        }
        pill.parts = RavelConfig.urlDisplayParts(pill.url)
        pill.boostState = BoostsManager.boostStateForUrl(pill.url)
        pill.autofillEligible = RavelConfig.credentialsEnabled
            && pill.url.length > 0
            && CredentialManager.isOriginEligible(pill.url)
    }

    onStartPageActiveChanged: pill.refreshParts()

    function syncRevealState(): void {
        if (!pill.quickActionsEnabled || pill.editing || !pill.showMore) {
            collapseDelayTimer.stop()
            pill.revealed = false
            return
        }
        if (pill.revealWanted) {
            collapseDelayTimer.stop()
            pill.revealed = true
        } else if (pill.revealed) {
            collapseDelayTimer.restart()
        }
    }

    function focusAndSelect(): void {
        urlInput.text = pill.editableUrl
        urlInput.forceActiveFocus(Qt.ShortcutFocusReason)
        urlInput.selectAll()
    }

    function triggerCopyAction(): void {
        pill._clickRevealed = false
        if (pill.tabManager && pill.tabManager.copyActiveUrl)
            pill.tabManager.copyActiveUrl()
        pill.copyUrlRequested()
        pill._copied = true
        copyFeedbackTimer.restart()
    }

    Component.onCompleted: {
        pill.refreshParts()
        pill.syncRevealState()
    }

    onUrlChanged: {
        pill._clickRevealed = false
        pill.refreshParts()
        // The idle label owns display. Keep the transparent editor empty
        // until focus so background URL changes don't shape the full address.
        if (!urlInput.activeFocus)
            urlInput.text = ""
        pill.syncRevealState()
    }
    onRevealWantedChanged: pill.syncRevealState()
    onEditingChanged: {
        if (pill.editing)
            pill._clickRevealed = false
        pill.syncRevealState()
    }
    onSiteControlsOpenChanged: {
        if (!pill.siteControlsOpen)
            pill._clickRevealed = false
    }
    onQuickActionsEnabledChanged: pill.syncRevealState()
    onShowMoreChanged: pill.syncRevealState()

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            pill.refreshParts()
        }
    }

    Connections {
        target: BoostsManager
        function onBoostsChanged() {
            pill.refreshParts()
        }
    }

    Timer {
        id: collapseDelayTimer
        interval: Motion.pillRevealCollapseDelay
        repeat: false
        onTriggered: {
            if (!pill.revealWanted)
                pill.revealed = false
        }
    }

    Timer {
        id: copyFeedbackTimer
        interval: 1200
        repeat: false
        onTriggered: pill._copied = false
    }

    TextMetrics {
        id: hostMetrics
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody
        font.weight: Theme.fontWeightSemiBold
        text: pill.hostLabel
    }

    // Passive hover tracker: never stolen by child MouseAreas on the revealed action buttons (§2.4).
    HoverHandler {
        id: pillHover
        enabled: pill.quickActionsEnabled && !pill.editing
    }

    implicitHeight: Theme.urlPillH
    height: Theme.urlPillH
    radius: Theme.radiusControl
    color: pill.editing
        ? Theme.fillStrong
        : (pill.startPageActive
            ? Theme.inkA(0.045)
            : (pill.hovered ? Theme.fillUrlHover : Theme.fillMuted))
    border.width: Theme.borderWidth
    border.color: pill.editing
        ? Theme.withA(Theme.workspaceAccent, 0.55)
        : (pill.hovered ? Theme.strokeHover : Theme.stroke)

    Behavior on color {
        ColorAnimation {
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    Behavior on border.color {
        ColorAnimation {
            duration: Motion.fast
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.easeOutCurve
        }
    }

    // Idle two-tone host + path display with right-edge alpha fade (§2.1–§2.3).
    // Right edge extends to pill right; FadeText.rightInset smoothly moves the fade boundary
    // without ever shifting the host text's x position.
    Row {
        id: idleRow
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.urlPadX
        anchors.rightMargin: 0
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.iconTextGap
        opacity: pill.editing ? 0.0 : 1.0
        visible: opacity > 0.001

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        WonderIcon {
            visible: pill.isSettingsUrl
            anchors.verticalCenter: parent.verticalCenter
            name: IconSet.settings
            opticalSize: 16
            color: Theme.iconSecondary
        }

        WonderIcon {
            visible: pill.showWarningIcon
            anchors.verticalCenter: parent.verticalCenter
            name: "warning"
            opticalSize: 16
            color: Theme.inkA(0.55)
        }

        FadeText {
            id: idleFade
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(0, idleRow.width - pill.leadingIconReserve)
            height: pill.height
            primaryObjectName: "urlPillIdleText"
            secondaryObjectName: "urlPillPathText"
            text: pill.hostLabel.length > 0 ? pill.hostLabel : pill.searchPlaceholder
            color: (pill.hostLabel.length > 0 && !pill.isUnknownSchemeUrl) ? Theme.textPrimary : Theme.textTertiary
            fontPixelSize: Theme.fontBody
            fontWeight: (pill.hostLabel.length > 0 && !pill.isUnknownSchemeUrl) ? Theme.fontWeightSemiBold : Theme.fontWeightRegular
            secondaryText: (pill.hostLabel.length > 0 && !pill.isUnknownSchemeUrl) ? pill.pathLabel : ""
            secondaryColor: Theme.textTertiary
            secondaryWeight: Theme.fontWeightRegular
            elideLeftPrimary: pill.hostOverflows
            rightInset: pill.textRightInset
        }
    }

    function openUrlContextMenu(localX, localY) {
        var items = []
        var host = FallbackLauncher.hostForUrl(pill.url)
        if (host.length > 0) {
            items.push({ id: "open-fallback", label: qsTr("Open in Fallback Browser"), shortcut: "Ctrl+Shift+F" })
            const matched = FallbackLauncher.matchesConfiguredDomain(pill.url)
            if (pill.tabManager && !pill.tabManager.privateContext) {
                items.push({
                    id: "toggle-fallback-domain",
                    label: matched
                        ? qsTr("Stop opening %1 in Fallback").arg(host)
                        : qsTr("Always open %1 in Fallback").arg(host)
                })
            }
            items.push({ separator: true })
        }
        items.push({ header: qsTr("Appearance") })
        items.push({ id: "theme-system", label: qsTr("Theme: Follow System"), checked: RavelConfig.themeMode === "system" })
        items.push({ id: "theme-dark", label: qsTr("Theme: Dark"), checked: RavelConfig.themeMode === "dark" })
        items.push({ id: "theme-light", label: qsTr("Theme: Light"), checked: RavelConfig.themeMode === "light" })
        items.push({ separator: true })
        items.push({ id: "all-settings", label: qsTr("All Settings\u2026"), shortcut: "Ctrl+," })
        urlContextMenu.menuItems = items
        urlContextMenu.openAt(pill, localX, localY)
    }

    MouseArea {
        id: pillMouse
        anchors.fill: parent
        hoverEnabled: true
        enabled: !pill.editing
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: Qt.IBeamCursor
        onClicked: function(mouse) {
            if (mouse.button === Qt.RightButton)
                pill.openUrlContextMenu(mouse.x, mouse.y)
            else if (pill.startPageActive)
                pill.startPageFocusRequested()
            else
                pill.focusAndSelect()
        }
    }

    // Persistent Reader Mode badge left of the trailing slot (RAV-45 §6.2).
    // Visible at rest (including Zero-Chrome) and glides smoothly as the hover cluster reveals.
    Item {
        id: readerBadge
        objectName: "urlPillReaderBadge"
        width: 24
        height: 24
        z: 3
        anchors.verticalCenter: parent.verticalCenter
        anchors.right: parent.right
        anchors.rightMargin: 5 + (pill.quickActionsEnabled ? ((pill.revealed ? pill.actionClusterWidth : 24) + 2) : 0)

        Behavior on anchors.rightMargin {
            enabled: !Motion.reducedMotion
            NumberAnimation {
                duration: Motion.quick
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.emilEaseOut
            }
        }

        readonly property bool shown: pill.readerOn && !pill.editing && pill.showMore
        opacity: shown ? 1.0 : 0.0
        scale: shown ? 1.0 : 0.8
        visible: opacity > 0.001

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                duration: readerBadge.shown ? Motion.quick : Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: readerBadge.shown ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        Behavior on scale {
            enabled: !Motion.reducedMotion
            ScaleAnimator {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: readerBadge.shown ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        IconButton {
            id: readerBadgeButton
            objectName: "urlPillReaderBadgeButton"
            anchors.fill: parent
            buttonRadius: Theme.radiusButton
            iconOpticalSize: 16
            iconName: IconSet.reader
            active: true
            activeGlyphColor: Theme.workspaceAccent
            hoverGlyphColor: Theme.workspaceAccent
            activeFocusOnTab: false
            tooltipText: pill.readerState === "loading"
                ? qsTr("Preparing Reader Mode\u2026")
                : qsTr("Exit Reader Mode  Ctrl+Alt+R")
            ToolTip.visible: hovered && tooltipText.length > 0
            ToolTip.delay: 450
            ToolTip.text: tooltipText
            onClicked: {
                pill._clickRevealed = false
                pill.readerToggleRequested()
            }

            SequentialAnimation on opacity {
                running: pill.readerState === "loading" && !Motion.reducedMotion
                loops: Animation.Infinite
                onStopped: readerBadgeButton.opacity = 1.0
                NumberAnimation { to: 0.45; duration: 420 }
                NumberAnimation { to: 1.0; duration: 420 }
            }
        }
    }

    // Quiet trailing "..." affordance centered in the rightmost 24x24 slot (§2.1 & §2.7).
    Item {
        id: moreAffordance
        objectName: "urlPillMore"
        anchors.right: parent.right
        anchors.rightMargin: 5
        anchors.verticalCenter: parent.verticalCenter
        width: 24
        height: 24
        z: 1
        enabled: false
        readonly property bool shown: pill.quickActionsEnabled && !pill.editing && pill.showMore && !pill.revealed
        opacity: shown ? 1.0 : 0.0
        scale: shown ? 1.0 : 0.8
        visible: pill.quickActionsEnabled && !pill.editing && pill.showMore && opacity > 0.001

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                duration: moreAffordance.shown ? Motion.quick : Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: moreAffordance.shown ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        Behavior on scale {
            enabled: !Motion.reducedMotion
            ScaleAnimator {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: moreAffordance.shown ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        WonderIcon {
            anchors.centerIn: parent
            name: "more"
            opticalSize: 14
            color: Theme.iconMuted
        }
    }

    // Trailing "..." hover & click trigger zone: strictly scoped to the rightmost "..." slot
    // so hovering the URL text or Reader Mode badge never expands the tray or shifts the badge.
    Item {
        id: moreTriggerZone
        objectName: "urlPillMoreTriggerZone"
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 29
        z: 1
        visible: pill.quickActionsEnabled && !pill.editing && pill.showMore

        HoverHandler {
            id: moreTriggerHover
            enabled: pill.quickActionsEnabled && !pill.editing && pill.showMore
        }

        MouseArea {
            id: moreTriggerMouse
            objectName: "urlPillMoreTrigger"
            anchors.fill: parent
            enabled: pill.quickActionsEnabled && !pill.editing && pill.showMore && !pill.revealed
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: Qt.PointingHandCursor
            onClicked: function(mouse) {
                if (mouse.button === Qt.RightButton) {
                    const pt = moreTriggerMouse.mapToItem(pill, mouse.x, mouse.y)
                    pill.openUrlContextMenu(pt.x, pt.y)
                } else {
                    pill._clickRevealed = true
                }
            }
        }
    }

    // Expanded action tray container: wraps actionsCluster so its passive HoverHandler is an
    // ancestor of every action IconButton MouseArea (never stolen when gliding across buttons).
    Item {
        id: actionsTrayZone
        objectName: "urlPillActionsTrayZone"
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: pill.actionClusterWidth + 5
        z: 2
        visible: pill.quickActionsEnabled && !pill.editing && pill.showMore && (actionsCluster.shown || actionsCluster.opacity > 0.001)

        HoverHandler {
            id: actionsTrayHover
            enabled: pill.quickActionsEnabled && !pill.editing && pill.showMore && pill.revealed
            onHoveredChanged: {
                if (!hovered && !moreTriggerHover.hovered)
                    pill._clickRevealed = false
            }
        }

        // Hover-revealed action cluster: L->R [contextual?] [Copy] [Site Controls] (§2.1, §2.5, §2.7).
        // Stagger runs right-to-left from the "..." slot: Site Controls (0ms), Copy (+28ms), Contextual (+56ms).
        Row {
            id: actionsCluster
            objectName: "urlPillActions"
            anchors.right: parent.right
            anchors.rightMargin: 5
            anchors.verticalCenter: parent.verticalCenter
            spacing: 2
            readonly property bool shown: pill.quickActionsEnabled && !pill.editing && pill.showMore && pill.revealed
            opacity: shown ? 1.0 : 0.0
            visible: pill.quickActionsEnabled && !pill.editing && pill.showMore && (shown || opacity > 0.001)
            enabled: shown

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                duration: actionsCluster.shown ? Motion.quick : Motion.pillRevealOut
                easing.type: Easing.BezierSpline
                easing.bezierCurve: actionsCluster.shown ? Motion.emilEaseOut : Motion.easeInCurve
            }
        }

        // Slot 2 (leftmost, stagger index 2 = +56ms): Contextual (Boost active > Autofill eligible)
        StaggerSlot {
            id: contextualSlot
            visible: pill.showContextualBtn
            staggerIndex: 2
            shown: actionsCluster.shown

            IconButton {
                id: contextualBtn
                objectName: "urlPillContextualButton"
                anchors.fill: parent
                implicitWidth: 24
                implicitHeight: 24
                buttonRadius: Theme.radiusButton
                iconOpticalSize: 16
                iconName: pill.showBoostContextual ? IconSet.boost : IconSet.passwords
                activeGlyphColor: pill.showBoostContextual ? Theme.workspaceAccent : Theme.iconSecondary
                hoverGlyphColor: pill.showBoostContextual ? Theme.workspaceAccent : Theme.iconPrimary
                activeFocusOnTab: false
                tooltipText: pill.showBoostContextual
                    ? qsTr("Boost on for %1").arg(String(pill.boostState.domain || pill.hostLabel))
                    : qsTr("Fill Password  Ctrl+Shift+\\")
                ToolTip.visible: hovered && tooltipText.length > 0
                ToolTip.delay: 450
                ToolTip.text: tooltipText
                onClicked: {
                    pill._clickRevealed = false
                    if (pill.showBoostContextual)
                        pill.siteControlsFocusThisSiteRequested(siteControlsBtn)
                    else
                        pill.autofillRequested()
                }
            }

            // 5 px accent indicator dot when a site Boost is active (§2.5)
            Rectangle {
                visible: pill.showBoostContextual
                width: 5
                height: 5
                radius: 2.5
                color: Theme.workspaceAccent
                anchors.top: parent.top
                anchors.right: parent.right
                anchors.topMargin: -1
                anchors.rightMargin: -1
                enabled: false
            }
        }

        // Slot 1 (second from right, stagger index 1 = +28ms): Copy URL
        StaggerSlot {
            id: copySlot
            visible: pill.showMore
            staggerIndex: 1
            shown: actionsCluster.shown

            IconButton {
                id: copyBtn
                objectName: "urlPillCopyButton"
                anchors.fill: parent
                implicitWidth: 24
                implicitHeight: 24
                buttonRadius: Theme.radiusButton
                iconOpticalSize: 16
                activeGlyphColor: Theme.iconSecondary
                hoverGlyphColor: Theme.iconPrimary
                activeFocusOnTab: false
                tooltipText: qsTr("Copy URL  Ctrl+Shift+C")
                ToolTip.visible: hovered && tooltipText.length > 0
                ToolTip.delay: 450
                ToolTip.text: tooltipText
                onClicked: pill.triggerCopyAction()

                AnimatedCopyIcon {
                    id: copyIcon
                    objectName: "urlPillCopyIcon"
                    anchors.centerIn: parent
                    opticalSize: 16
                    copied: pill._copied
                    hovered: copyBtn.hovered
                    color: copyBtn.resolvedIconColor
                }
            }
        }

        // Slot 0 (ALWAYS rightmost, stagger index 0 = 0ms): Site Controls
        StaggerSlot {
            id: siteControlsSlot
            visible: pill.showSiteControlsBtn
            staggerIndex: 0
            shown: actionsCluster.shown

            IconButton {
                id: siteControlsBtn
                objectName: "urlPillSiteControlsButton"
                anchors.fill: parent
                implicitWidth: 24
                implicitHeight: 24
                buttonRadius: Theme.radiusButton
                iconOpticalSize: 16
                iconName: "sliders-horizontal"
                activeGlyphColor: Theme.iconSecondary
                hoverGlyphColor: Theme.iconPrimary
                active: pill.siteControlsOpen
                activeFocusOnTab: false
                tooltipText: qsTr("Site Controls")
                ToolTip.visible: hovered && tooltipText.length > 0
                ToolTip.delay: 450
                ToolTip.text: tooltipText
                onClicked: {
                    pill._clickRevealed = false
                    pill.siteControlsToggleRequested(siteControlsBtn)
                }
            }
        }
        }
    }

    PopoverCard {
        id: urlContextMenu
        sidebarMenu: true
        objectName: "urlPillContextMenu"
        onMenuItemTriggered: function(actionId) {
            if (actionId === "open-fallback") {
                FallbackLauncher.openInFallback(pill.url, pill.tabManager.isActiveContextSandboxed())
            } else if (actionId === "toggle-fallback-domain" && pill.tabManager && !pill.tabManager.privateContext) {
                FallbackLauncher.toggleDomainFallback(pill.url)
            } else if (actionId === "theme-system") {
                RavelConfig.setThemeMode("system")
            } else if (actionId === "theme-dark") {
                RavelConfig.setThemeMode("dark")
            } else if (actionId === "theme-light") {
                RavelConfig.setThemeMode("light")
            } else if (actionId === "all-settings") {
                pill.openSettingsRequested("")
            }
        }
    }

    // Focused placeholder when editing an empty/new tab URL
    Text {
        id: focusedPlaceholderText
        objectName: "urlPillFocusedPlaceholder"
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.urlPadX
        anchors.rightMargin: Theme.urlPadX
        visible: pill.editing && urlInput.text.length === 0
        text: pill.searchPlaceholder
        color: Theme.textTertiary
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody
        font.weight: Theme.fontWeightRegular
        font.hintingPreference: Font.PreferNoHinting
        elide: Text.ElideRight
    }

    // Focused full-URL editor
    TextInput {
        id: urlInput
        objectName: "urlInput"
        anchors.fill: parent
        anchors.leftMargin: Theme.urlPadX
        anchors.rightMargin: Theme.urlPadX
        verticalAlignment: TextInput.AlignVCenter
        color: Theme.textPrimary
        selectionColor: Theme.workspaceAccent
        selectedTextColor: Theme.accentText
        font.family: Theme.fontFamily
        font.pixelSize: Theme.fontBody
        font.weight: Theme.fontWeightRegular
        font.hintingPreference: Font.PreferNoHinting
        clip: true
        selectByMouse: true
        maximumLength: 4096
        opacity: pill.editing ? 1.0 : 0.0
        text: ""
        property string _lastSafeText: ""
        property bool _pendingKeyInput: false

        function pasteSanitized(useSelection) {
            if (!pill.tabManager || !pill.tabManager.prepareClipboardPaste)
                return false
            var res = pill.tabManager.prepareClipboardPaste(Boolean(useSelection))
            if (res.blocked)
                return true
            var clean = String(res.clean || "")
            if (clean.length === 0)
                return true
            if (selectionStart !== selectionEnd)
                remove(selectionStart, selectionEnd)
            insert(cursorPosition, clean)
            _lastSafeText = text
            return true
        }

        function paste() {
            pasteSanitized(false)
        }

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.MiddleButton
            cursorShape: Qt.IBeamCursor
            onPressed: function(mouse) {
                urlInput.forceActiveFocus()
                if (urlInput.pasteSanitized(true))
                    mouse.accepted = true
            }
        }

        Behavior on opacity {
            enabled: !Motion.reducedMotion
            OpacityAnimator {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        onActiveFocusChanged: {
            if (activeFocus) {
                text = pill.editableUrl
                _lastSafeText = text
                _pendingKeyInput = false
                selectAll()
            } else {
                text = pill.editableUrl
                _lastSafeText = text
                _pendingKeyInput = false
            }
        }

        onTextEdited: {
            var wasKey = _pendingKeyInput
            _pendingKeyInput = false
            var noCtrl = RavelConfig.stripAddressControlChars(text)
            if (noCtrl !== text) {
                if (noCtrl.length === 0 && _lastSafeText.length > 0) {
                    text = _lastSafeText
                    cursorPosition = text.length
                    return
                }
                var cpos = Math.min(cursorPosition, noCtrl.length)
                text = noCtrl
                cursorPosition = cpos
            }
            if (!wasKey) {
                var clean = RavelConfig.sanitizePastedAddress(text)
                if (clean.length === 0 && text.trim().length > 0) {
                    text = _lastSafeText
                    cursorPosition = text.length
                    return
                }
                if (clean !== text) {
                    var pos = Math.min(cursorPosition, clean.length)
                    text = clean
                    cursorPosition = pos
                }
            }
            _lastSafeText = text
        }

        Keys.onPressed: function(event) {
            if (event.matches(StandardKey.Paste)) {
                _pendingKeyInput = false
                if (pasteSanitized(false))
                    event.accepted = true
            } else if (event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete
                       || event.matches(StandardKey.Cut)
                       || (event.text.length > 0 && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)))) {
                _pendingKeyInput = true
            } else {
                _pendingKeyInput = false
            }
        }

        onAccepted: {
            const target = text.trim()
            if (target.length > 0)
                pill.navigate(target)
            urlInput.focus = false
            pill.cancelEdit()
            Qt.callLater(function() {
                if (!pill || !urlInput)
                    return
                if (!urlInput.activeFocus) {
                    const win = pill.Window ? pill.Window.window : null
                    const focused = win ? win.activeFocusItem : null
                    if (!focused || !focused.visible || !focused.enabled)
                        pill.cancelEdit()
                }
            })
        }

        Keys.onEscapePressed: {
            text = pill.editableUrl
            urlInput.focus = false
            pill.cancelEdit()
        }
    }

    onActiveTabIdChanged: {
        pill._clickRevealed = false
        if (urlInput.activeFocus) {
            urlInput.focus = false
            pill.cancelEdit()
        }
    }

    LoadingLine {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.loadingLineInset
        anchors.rightMargin: Theme.loadingLineInset
        anchors.bottom: parent.bottom
        isLoading: pill.isLoading
        loadProgress: pill.loadProgress
    }
}
