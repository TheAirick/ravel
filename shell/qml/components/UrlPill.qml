import QtQuick
import QtQuick.Controls
import Ravel.Shell

// Sidebar URL pill (§2.4, RAV-40 §2): 34 px tall, radius 10.
// At rest shows bold host + muted path with a GPU right-edge fade and quiet trailing "...".
// Hovering/clicking the trailing "..." unfolds [contextual] [Copy] [Site Controls] right-to-left
// without moving the URL text, while hovering the URL text or Reader Mode badge keeps them stationary.
Rectangle {
    id: pill

    RavelToolTipHost {}

    property var tabManager: null
    property string url: ""
    property int activeTabId: -1
    property bool isLoading: false
    property real loadProgress: 0.0
    property bool quickActionsEnabled: true
    property bool startPageActive: false
    property bool siteControlsOpen: false
    property bool forceRevealForTesting: false
    property string readerState: "off"
    property int readerMinutes: 0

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
    readonly property bool isSecure: Boolean(pill.parts.secure !== undefined ? pill.parts.secure : true)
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
            || pill.forceRevealForTesting)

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

    readonly property real leadingIconReserve: (pill.isSettingsUrl || (!pill.isSecure && pill.url.length > 0))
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
        if (!urlInput.activeFocus)
            urlInput.text = pill.editableUrl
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
            ? Theme.withA(Theme.fillMuted, 0.55)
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
            name: "settings"
            opticalSize: 16
            color: Theme.iconSecondary
        }

        WonderIcon {
            visible: !pill.isSettingsUrl && !pill.isSecure && pill.url.length > 0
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
            items.push({
                id: "toggle-fallback-domain",
                label: matched
                    ? qsTr("Stop opening %1 in Fallback").arg(host)
                    : qsTr("Always open %1 in Fallback").arg(host)
            })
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
            iconName: "book-open"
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
        Item {
            id: contextualSlot
            width: 24
            height: 24
            visible: pill.showContextualBtn

            Item {
                id: contextualInner
                width: 24
                height: 24
                x: 0
                opacity: 1.0
                scale: 1.0

                Connections {
                    target: actionsCluster
                    function onShownChanged() {
                        contextualInAnim.stop()
                        if (actionsCluster.shown) {
                            if (Motion.reducedMotion) {
                                contextualInner.opacity = 1.0
                                contextualInner.x = 0
                                contextualInner.scale = 1.0
                            } else {
                                contextualInner.opacity = 0.0
                                contextualInner.x = 4
                                contextualInner.scale = 0.92
                                contextualInAnim.restart()
                            }
                        }
                    }
                }

                SequentialAnimation {
                    id: contextualInAnim
                    PauseAnimation { duration: 2 * Motion.pillRevealStagger }
                    ParallelAnimation {
                        OpacityAnimator {
                            target: contextualInner
                            from: 0.0
                            to: 1.0
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                        XAnimator {
                            target: contextualInner
                            from: 4
                            to: 0
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                        ScaleAnimator {
                            target: contextualInner
                            from: 0.92
                            to: 1.0
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }
                }

                IconButton {
                    id: contextualBtn
                    objectName: "urlPillContextualButton"
                    anchors.fill: parent
                    implicitWidth: 24
                    implicitHeight: 24
                    buttonRadius: Theme.radiusButton
                    iconOpticalSize: 16
                    iconName: pill.showBoostContextual ? "paintbrush" : "key-round"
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
        }

        // Slot 1 (second from right, stagger index 1 = +28ms): Copy URL
        Item {
            id: copySlot
            width: 24
            height: 24
            visible: pill.showMore

            Item {
                id: copyInner
                width: 24
                height: 24
                x: 0
                opacity: 1.0
                scale: 1.0

                Connections {
                    target: actionsCluster
                    function onShownChanged() {
                        copyInAnim.stop()
                        if (actionsCluster.shown) {
                            if (Motion.reducedMotion) {
                                copyInner.opacity = 1.0
                                copyInner.x = 0
                                copyInner.scale = 1.0
                            } else {
                                copyInner.opacity = 0.0
                                copyInner.x = 4
                                copyInner.scale = 0.92
                                copyInAnim.restart()
                            }
                        }
                    }
                }

                SequentialAnimation {
                    id: copyInAnim
                    PauseAnimation { duration: Motion.pillRevealStagger }
                    ParallelAnimation {
                        OpacityAnimator {
                            target: copyInner
                            from: 0.0
                            to: 1.0
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                        XAnimator {
                            target: copyInner
                            from: 4
                            to: 0
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                        ScaleAnimator {
                            target: copyInner
                            from: 0.92
                            to: 1.0
                            duration: Motion.quick
                            easing.type: Easing.BezierSpline
                            easing.bezierCurve: Motion.emilEaseOut
                        }
                    }
                }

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
        }

        // Slot 0 (ALWAYS rightmost, stagger index 0 = 0ms): Site Controls
        Item {
            id: siteControlsSlot
            width: 24
            height: 24
            visible: pill.showSiteControlsBtn

            Item {
                id: siteControlsInner
                width: 24
                height: 24
                x: 0
                opacity: 1.0
                scale: 1.0

                Connections {
                    target: actionsCluster
                    function onShownChanged() {
                        siteControlsInAnim.stop()
                        if (actionsCluster.shown) {
                            if (Motion.reducedMotion) {
                                siteControlsInner.opacity = 1.0
                                siteControlsInner.x = 0
                                siteControlsInner.scale = 1.0
                            } else {
                                siteControlsInner.opacity = 0.0
                                siteControlsInner.x = 4
                                siteControlsInner.scale = 0.92
                                siteControlsInAnim.restart()
                            }
                        }
                    }
                }

                ParallelAnimation {
                    id: siteControlsInAnim
                    OpacityAnimator {
                        target: siteControlsInner
                        from: 0.0
                        to: 1.0
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                    XAnimator {
                        target: siteControlsInner
                        from: 4
                        to: 0
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                    ScaleAnimator {
                        target: siteControlsInner
                        from: 0.92
                        to: 1.0
                        duration: Motion.quick
                        easing.type: Easing.BezierSpline
                        easing.bezierCurve: Motion.emilEaseOut
                    }
                }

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
    }

    PopoverCard {
        id: urlContextMenu
        objectName: "urlPillContextMenu"
        onMenuItemTriggered: function(actionId) {
            if (actionId === "open-fallback") {
                FallbackLauncher.openInFallback(pill.url)
            } else if (actionId === "toggle-fallback-domain") {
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
        opacity: pill.editing ? 1.0 : 0.0
        text: pill.editableUrl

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
                selectAll()
            } else {
                text = pill.editableUrl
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
        const wasEditing = urlInput.activeFocus
        urlInput.text = pill.editableUrl
        if (wasEditing) {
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
