import QtQuick
import Ravel.Shell

// Sidebar URL pill (§2.4): 34 px tall, radius 10, host-only idle -> full editable URL on focus.
Rectangle {
    id: pill

    property string url: ""
    property bool isLoading: false
    property real loadProgress: 0.0
    property bool isSecure: !url.toLowerCase().startsWith("http://")

    signal navigate(string rawUrl)
    signal cancelEdit()
    signal openSettingsRequested(string section)

    readonly property bool editing: urlInput.activeFocus
    readonly property bool hovered: pillMouse.containsMouse && !editing
    readonly property bool hasOpenMenu: urlContextMenu.visible
    readonly property bool isSettingsUrl: isInternalSettingsUrl(url)
    readonly property string hostLabel: extractDisplayHost(url)

    function isInternalSettingsUrl(raw) {
        if (!raw)
            return false
        var s = raw.trim().toLowerCase()
        var hashIdx = s.indexOf("#")
        var base = (hashIdx >= 0 ? s.slice(0, hashIdx) : s).replace(/\/+$/, "")
        return base === "ravel://settings"
            || base === "about:settings"
            || base === "about:preferences"
            || base === "chrome://settings"
    }

    function extractDisplayHost(raw) {
        if (!raw)
            return ""
        var s = raw.trim()
        if (s.length === 0 || s === "about:blank")
            return ""
        if (isInternalSettingsUrl(s))
            return qsTr("Settings")
        if (s.toLowerCase().indexOf("data:") === 0)
            return "data"
        var schemeEnd = s.indexOf("://")
        var rest = schemeEnd >= 0 ? s.slice(schemeEnd + 3) : s
        var slashIdx = rest.indexOf("/")
        var hostPort = slashIdx >= 0 ? rest.slice(0, slashIdx) : rest
        var atIdx = hostPort.lastIndexOf("@")
        if (atIdx >= 0)
            hostPort = hostPort.slice(atIdx + 1)
        var colonIdx = hostPort.indexOf(":")
        var host = colonIdx >= 0 ? hostPort.slice(0, colonIdx) : hostPort
        if (host.toLowerCase().indexOf("www.") === 0 && host.length > 4)
            host = host.slice(4)
        return host.length > 0 ? host : s
    }

    function focusAndSelect() {
        urlInput.text = pill.url
        urlInput.forceActiveFocus()
        urlInput.selectAll()
    }

    implicitHeight: Theme.urlPillH
    height: Theme.urlPillH
    radius: Theme.radiusControl
    color: editing
        ? Theme.fillStrong
        : (hovered ? Theme.fillUrlHover : Theme.fillMuted)
    border.width: Theme.borderWidth
    border.color: editing
        ? Theme.withA(Theme.workspaceAccent, 0.55)
        : (hovered ? Theme.strokeHover : Theme.stroke)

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

    // Idle host-only display (cross-fades with TextInput on focus, per §2.4 & §5.2)
    Row {
        id: idleRow
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Theme.urlPadX
        anchors.rightMargin: Theme.urlPadX
        anchors.verticalCenter: parent.verticalCenter
        spacing: Theme.iconTextGap
        opacity: pill.editing ? 0.0 : 1.0
        visible: opacity > 0.001

        Behavior on opacity {
            OpacityAnimator {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        GearGlyph {
            visible: pill.isSettingsUrl
            anchors.verticalCenter: parent.verticalCenter
            size: 12
            color: Theme.iconMuted
        }

        Text {
            visible: !pill.isSettingsUrl && !pill.isSecure && pill.url.length > 0
            anchors.verticalCenter: parent.verticalCenter
            text: "\u26A0"
            color: Theme.inkA(0.55)
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(0, idleRow.width - ((pill.isSettingsUrl || (!pill.isSecure && pill.url.length > 0)) ? (12 + Theme.iconTextGap) : 0))
            text: pill.hostLabel.length > 0 ? pill.hostLabel : qsTr("Search or enter URL")
            color: pill.hostLabel.length > 0 ? Theme.textPrimary : Theme.textTertiary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontBody
            font.weight: pill.hostLabel.length > 0 ? Theme.fontWeightSemiBold : Theme.fontWeightRegular
            font.hintingPreference: Font.PreferNoHinting
            elide: Text.ElideRight
        }
    }

    function openUrlContextMenu(localX, localY) {
        var items = []
        var host = FallbackLauncher.hostForUrl(pill.url)
        if (host.length > 0) {
            items.push({ id: "open-fallback", label: qsTr("Open in Fallback Browser"), shortcut: "Ctrl+Shift+F" })
            var matched = FallbackLauncher.matchesConfiguredDomain(pill.url)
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
            else
                pill.focusAndSelect()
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
        text: pill.url

        Behavior on opacity {
            OpacityAnimator {
                duration: Motion.fast
                easing.type: Easing.BezierSpline
                easing.bezierCurve: Motion.easeOutCurve
            }
        }

        onActiveFocusChanged: {
            if (activeFocus) {
                text = pill.url
                selectAll()
            } else {
                text = pill.url
            }
        }

        onAccepted: {
            var target = text.trim()
            if (target.length > 0)
                pill.navigate(target)
            pill.cancelEdit()
        }

        Keys.onEscapePressed: {
            text = pill.url
            pill.cancelEdit()
        }
    }

    onUrlChanged: {
        if (!urlInput.activeFocus)
            urlInput.text = pill.url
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
