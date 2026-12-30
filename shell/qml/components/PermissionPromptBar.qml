import QtQuick
import Ravel.Shell

// A page asks for something only the user can grant (reading the clipboard, saving several
// files at once, opening an external desktop app, or leaving with unsaved changes): a frosted
// glass bar at the top centre of the page with one accent button that grants and one muted
// button that refuses. Shared across main tabs, Split View, and Mini Ravel (compact). An
// optional subject (the site asking) is shown in bold before the message and shortened from
// the left, so the end of a long host name, the part that says whose it is, always shows.
// With no deny text the bar has one button (a notice the user acknowledges). When rememberText
// is non-empty, a clean checkbox row lets the user opt into remembering their choice.
Item {
    id: promptBar
    readonly property color buttonAccent: visible ? Theme.workspaceAccent : Theme.accent

    property Item backdropSource: null
    property string iconName: ""
    property string subject: ""
    property string message: ""
    property string allowText: qsTr("Allow")
    property string denyText: qsTr("Deny")
    property string rememberText: ""
    property bool rememberChecked: false
    property bool compact: false
    property bool emphasizeDeny: false
    property bool autoFocusOnOpen: false
    property int activationDwellMs: 500
    readonly property bool ready: visible && (activationDwellMs === 0 || !activationDelay.running)
    property int requestRevision: 0
    property bool takesInput: false
    property alias response: responseInput.text
    readonly property real inputSpace: takesInput ? Theme.settingsControlH + Theme.spaceSm : 0

    Timer {
        id: activationDelay
        interval: promptBar.activationDwellMs
    }

    function restartDwell() {
        ++requestRevision
        rememberChecked = false
        if (visible)
            activationDelay.restart()
    }

    Component.onCompleted: restartDwell()
    onSubjectChanged: restartDwell()
    onMessageChanged: restartDwell()
    onBackdropSourceChanged: restartDwell()
    property Item _previousFocusItem: null
    property string subjectObjectName: ""
    property string messageObjectName: ""
    property string allowObjectName: ""
    property string denyObjectName: ""
    property string rememberObjectName: ""
    // Where the message doesn't fit in one line, show all of it on more lines with the buttons below.
    property bool wraps: false
    // The widest the bar may get (the message is shortened in the middle past that).
    property real maxWidth: parent ? parent.width - (promptBar.compact ? Theme.spaceMd + Theme.spaceXs : Theme.spaceMd + Theme.spaceSm) : 480

    signal allowClicked()
    signal denyClicked()

    readonly property bool hasSubject: promptBar.subject.length > 0
    readonly property bool hasDeny: promptBar.denyText.length > 0
    readonly property bool hasRemember: promptBar.rememberText.length > 0
    readonly property int buttonHeight: promptBar.compact ? Theme.windowControlSize : Theme.settingsControlH
    readonly property int sidePadding: promptBar.compact ? Theme.popoutPad : Theme.urlPadX
    readonly property int spacing: promptBar.compact ? Theme.spaceSm : Theme.popoutPad
    readonly property int topPadding: Theme.popoutPad
    readonly property int singleRowHeight: promptBar.compact ? Theme.folderTileH : (Theme.folderTileH + Theme.borderWidth * 2)
    readonly property real fixedWidth: promptIcon.width + buttons.width + 2 * promptBar.spacing + 2 * promptBar.sidePadding
    readonly property real textRoom: Math.max(80, promptBar.maxWidth - promptBar.fixedWidth
        - (promptBar.hasSubject ? textBlock.columnSpacing : 0))
    // Measure the single line independently of the wrapped, line-limited text.
    TextMetrics { id: subjectMetrics; font: promptSubject.font; text: promptBar.subject }
    TextMetrics { id: messageMetrics; font: promptMessage.font; text: promptBar.message }
    readonly property bool wrapped: takesInput || (promptBar.wraps && promptBar.textRoom
        < messageMetrics.advanceWidth + (promptBar.hasSubject ? subjectMetrics.advanceWidth : 0))
    readonly property real wrappedRoom: Math.max(80, promptBar.maxWidth - promptIcon.width - promptBar.spacing - 2 * promptBar.sidePadding)
    readonly property real textWidth: promptBar.wrapped
        ? Math.max(promptBar.hasSubject ? promptSubject.width : 0, promptMessage.width)
        : ((promptBar.hasSubject ? (promptSubject.width + textBlock.columnSpacing) : 0) + promptMessage.width)
    readonly property real textHeight: promptBar.wrapped
        ? ((promptBar.hasSubject ? promptSubject.height : 0) + promptMessage.height)
        : Math.max(promptBar.hasSubject ? promptSubject.height : 0, promptMessage.height)
    readonly property real rememberMaxWidth: Math.max(80, promptBar.maxWidth - textBlock.x - promptBar.sidePadding)
    // Bound the primary action label width so long external app names never push buttons out of narrow panes or Mini Ravel.
    readonly property real maxAllowTextWidth: Math.max(64, Math.min(220, promptBar.maxWidth * 0.42))
    readonly property real mainWidth: promptBar.wrapped
        ? Math.max(buttons.width, textBlock.x - promptBar.sidePadding + promptBar.textWidth) + 2 * promptBar.sidePadding
        : promptBar.fixedWidth + promptBar.textWidth
    readonly property real rememberTotalWidth: promptBar.hasRemember
        ? (textBlock.x + rememberToggle.width + promptBar.sidePadding)
        : 0

    z: 25
    height: promptBar.wrapped
        ? (promptBar.textHeight + inputSpace + buttons.height + (promptBar.hasRemember ? rememberToggle.height + Theme.spaceSm : 0) + 2 * promptBar.topPadding + Theme.spaceSm)
        : (promptBar.singleRowHeight + (promptBar.hasRemember ? rememberToggle.height + Theme.spaceSm : 0))
    width: takesInput ? maxWidth : Math.min(promptBar.maxWidth, Math.max(promptBar.mainWidth, promptBar.rememberTotalWidth))

    onVisibleChanged: {
        restartDwell()
        if (visible && !promptBar.autoFocusOnOpen)
            return
        if (visible) {
            var cur = promptBar.Window.window ? promptBar.Window.window.activeFocusItem : null
            if (cur && cur !== rememberToggle && cur !== allowBtn && cur !== denyBtn)
                promptBar._previousFocusItem = cur
            if (promptBar.hasDeny)
                denyBtn.forceActiveFocus()
            else
                allowBtn.forceActiveFocus()
        } else {
            var prev = promptBar._previousFocusItem
            promptBar._previousFocusItem = null
            if (prev && prev.visible && (!promptBar.Window.window || !promptBar.Window.window.activeFocusItem
                    || [allowBtn, denyBtn, rememberToggle, promptBar.Window.window.contentItem].includes(promptBar.Window.window.activeFocusItem)))
                prev.forceActiveFocus()
        }
    }

    // Frost the page under the bar (never the window's popoverBackdropSource, which contains this bar).
    // Keep showShadow off so no child extends past the bar's own bounds over adjacent split panes.
    GlassBackground {
        id: promptGlassBg
        objectName: "permissionPromptGlassBackground"
        anchors.fill: parent
        size: "card"
        radius: Theme.radiusControl
        showShadow: false
        autoBackdropSource: false
        sourceItem: (promptBar.backdropSource && promptBar.backdropSource.visible) ? promptBar.backdropSource : null
        active: promptBar.visible
        sourceOffsetX: (promptBar.backdropSource && promptBar.parent)
            ? promptBar.parent.mapToItem(promptBar.backdropSource, promptBar.x, promptBar.y).x : 0
        sourceOffsetY: (promptBar.backdropSource && promptBar.parent)
            ? promptBar.parent.mapToItem(promptBar.backdropSource, promptBar.x, promptBar.y).y : 0
    }

    WonderIcon {
        id: promptIcon
        x: promptBar.sidePadding
        y: promptBar.wrapped ? textBlock.y : Math.round((promptBar.singleRowHeight - height) / 2)
        name: promptBar.iconName
        opticalSize: Theme.favicon
        color: Theme.iconSecondary
    }

    Grid {
        id: textBlock
        x: promptIcon.x + promptIcon.width + promptBar.spacing
        y: promptBar.wrapped ? promptBar.topPadding : Math.round((promptBar.singleRowHeight - height) / 2)
        columns: promptBar.wrapped ? 1 : 2
        columnSpacing: Theme.spaceXs
        verticalItemAlignment: Grid.AlignVCenter

        Text {
            id: promptSubject
            objectName: promptBar.subjectObjectName
            visible: promptBar.hasSubject
            width: Math.min(implicitWidth, promptBar.wrapped ? promptBar.wrappedRoom
                : Math.max(60, promptBar.textRoom - promptMessage.implicitWidth))
            text: promptBar.subject
            wrapMode: promptBar.wrapped ? Text.WrapAnywhere : Text.NoWrap
            maximumLineCount: promptBar.wrapped ? 2 : 1
            elide: Text.ElideLeft
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightSemiBold
            font.hintingPreference: Font.PreferNoHinting
        }

        Text {
            id: promptMessage
            objectName: promptBar.messageObjectName
            width: Math.min(implicitWidth, promptBar.wrapped ? promptBar.wrappedRoom
                : Math.max(80, promptBar.textRoom - (promptBar.hasSubject ? promptSubject.width : 0)))
            text: promptBar.message
            wrapMode: promptBar.wrapped ? Text.Wrap : Text.NoWrap
            maximumLineCount: promptBar.wrapped ? 3 : 1
            elide: Text.ElideRight
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall + 1
            font.weight: Theme.fontWeightMedium
            font.hintingPreference: Font.PreferNoHinting
        }
    }

    Item {
        id: rememberToggle
        objectName: promptBar.rememberObjectName
        visible: promptBar.hasRemember
        activeFocusOnTab: promptBar.hasRemember && promptBar.visible
        x: textBlock.x
        y: promptBar.wrapped
            ? (textBlock.y + promptBar.textHeight + Theme.spaceXs + Theme.borderWidth * 2)
            : (promptBar.singleRowHeight - Theme.borderWidth * 2)
        width: rememberBox.width + Theme.iconTextGap + rememberLabel.width
        height: Math.max(rememberBox.height, rememberLabel.implicitHeight)
        Keys.onSpacePressed: function(event) {
            if (!event.isAutoRepeat && promptBar.ready)
                promptBar.rememberChecked = !promptBar.rememberChecked
            event.accepted = true
        }
        Keys.onReturnPressed: function(event) {
            if (!event.isAutoRepeat && promptBar.ready)
                promptBar.rememberChecked = !promptBar.rememberChecked
            event.accepted = true
        }
        Keys.onEnterPressed: function(event) {
            if (!event.isAutoRepeat && promptBar.ready)
                promptBar.rememberChecked = !promptBar.rememberChecked
            event.accepted = true
        }
        Keys.onEscapePressed: function(event) {
            if (!event.isAutoRepeat && promptBar.hasDeny)
                promptBar.denyClicked()
            event.accepted = true
        }
        KeyNavigation.tab: allowBtn
        KeyNavigation.backtab: promptBar.hasDeny ? denyBtn : allowBtn

        Rectangle {
            id: rememberBox
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: Theme.favicon - Theme.borderWidth * 2
            height: Theme.favicon - Theme.borderWidth * 2
            radius: Theme.radiusClose
            color: promptBar.rememberChecked
                ? Theme.withA(promptBar.buttonAccent, 0.24)
                : (rememberMouse.containsMouse ? Theme.fillHover : Theme.fillMuted)
            border.width: Theme.borderWidth
            border.color: rememberToggle.activeFocus
                ? Theme.focusRing
                : (promptBar.rememberChecked ? Theme.withA(promptBar.buttonAccent, 0.70) : Theme.stroke)

            WonderIcon {
                anchors.centerIn: parent
                visible: promptBar.rememberChecked
                name: "check"
                opticalSize: Theme.fontSmall
                color: Theme.textPrimary
            }
        }

        Text {
            id: rememberLabel
            anchors.left: rememberBox.right
            anchors.leftMargin: Theme.iconTextGap
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, Math.max(40, promptBar.rememberMaxWidth - rememberBox.width - Theme.iconTextGap))
            text: promptBar.rememberText
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 2
            elide: Text.ElideRight
            textFormat: Text.PlainText
            color: Theme.textSecondary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            font.weight: Theme.fontWeightRegular
            font.hintingPreference: Font.PreferNoHinting
        }

        MouseArea {
            id: rememberMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            property int pressedRequest: -1
            onPressed: pressedRequest = promptBar.ready ? promptBar.requestRevision : -1
            onClicked: {
                if (promptBar.ready && pressedRequest === promptBar.requestRevision)
                    promptBar.rememberChecked = !promptBar.rememberChecked
            }
        }
    }

    Rectangle {
        visible: promptBar.takesInput
        x: textBlock.x
        y: textBlock.y + promptBar.textHeight + Theme.spaceXs
        width: promptBar.wrappedRoom
        height: Theme.settingsControlH
        color: Theme.fillMuted
        radius: Theme.radiusControl
        TextInput {
            id: responseInput
            anchors.fill: parent
            anchors.margins: Theme.spaceXs
            clip: true
            maximumLength: 1024
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: Theme.fontSmall
            verticalAlignment: TextInput.AlignVCenter
            inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
            Keys.onReturnPressed: function(event) {
                if (!event.isAutoRepeat && promptBar.ready)
                    promptBar.allowClicked()
                event.accepted = true
            }
        }
    }

    Item {
        id: buttons
        readonly property real spacing: promptBar.spacing
        width: allowBtn.width + (promptBar.hasDeny ? buttons.spacing + denyBtn.width : 0)
        height: promptBar.buttonHeight
        x: promptBar.wrapped
            ? (promptBar.width - width - promptBar.sidePadding)
            : Math.max(textBlock.x + promptBar.textWidth + promptBar.spacing, promptBar.width - width - promptBar.sidePadding)
        y: promptBar.wrapped
            ? ((promptBar.hasRemember ? (rememberToggle.y + rememberToggle.height) : (textBlock.y + promptBar.textHeight)) + promptBar.inputSpace + Theme.spaceSm)
            : Math.round((promptBar.singleRowHeight - height) / 2)

        Rectangle {
            id: allowBtn
            opacity: promptBar.ready ? 1 : 0.6
            objectName: promptBar.allowObjectName
            activeFocusOnTab: promptBar.visible
            x: 0
            y: 0
            height: promptBar.buttonHeight
            width: allowLabel.width + (promptBar.emphasizeDeny ? (promptBar.compact ? Theme.spaceMd - 2 : Theme.spaceMd) : (promptBar.compact ? Theme.spaceMd : Theme.spaceMd + 2))
            radius: Theme.radiusButton
            color: promptBar.emphasizeDeny
                ? (allowMouse.containsMouse ? Theme.fillHover : Theme.fillMuted)
                : (allowMouse.containsMouse
                    ? Theme.withA(promptBar.buttonAccent, 0.28)
                    : Theme.withA(promptBar.buttonAccent, 0.18))
            border.width: Theme.borderWidth
            border.color: allowBtn.activeFocus
                ? Theme.focusRing
                : (promptBar.emphasizeDeny ? Theme.stroke : Theme.withA(promptBar.buttonAccent, 0.55))
            Keys.onReturnPressed: function(event) {
                if (!event.isAutoRepeat && promptBar.ready)
                    promptBar.allowClicked()
                event.accepted = true
            }
            Keys.onEnterPressed: function(event) {
                if (!event.isAutoRepeat && promptBar.ready)
                    promptBar.allowClicked()
                event.accepted = true
            }
            Keys.onSpacePressed: function(event) {
                if (!event.isAutoRepeat && promptBar.ready)
                    promptBar.allowClicked()
                event.accepted = true
            }
            Keys.onEscapePressed: function(event) {
                if (!event.isAutoRepeat && promptBar.hasDeny)
                    promptBar.denyClicked()
                event.accepted = true
            }
            KeyNavigation.tab: promptBar.hasDeny ? denyBtn : (promptBar.hasRemember ? rememberToggle : allowBtn)
            KeyNavigation.backtab: promptBar.hasRemember ? rememberToggle : (promptBar.hasDeny ? denyBtn : allowBtn)

            Text {
                id: allowLabel
                anchors.centerIn: parent
                width: Math.min(implicitWidth, promptBar.maxAllowTextWidth)
                text: promptBar.allowText
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignHCenter
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: promptBar.emphasizeDeny ? Theme.fontWeightMedium : Theme.fontWeightSemiBold
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: allowMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                property int pressedRequest: -1
                onPressed: pressedRequest = promptBar.ready ? promptBar.requestRevision : -1
                onClicked: {
                    if (promptBar.ready && pressedRequest === promptBar.requestRevision)
                        promptBar.allowClicked()
                }
            }
        }

        Rectangle {
            id: denyBtn
            objectName: promptBar.denyObjectName
            visible: promptBar.hasDeny
            activeFocusOnTab: promptBar.hasDeny && promptBar.visible
            x: allowBtn.width + buttons.spacing
            y: 0
            height: promptBar.buttonHeight
            width: denyLabel.implicitWidth + (promptBar.emphasizeDeny ? (promptBar.compact ? Theme.spaceMd : Theme.spaceMd + 2) : (promptBar.compact ? Theme.spaceMd - 2 : Theme.spaceMd))
            radius: Theme.radiusButton
            color: promptBar.emphasizeDeny
                ? (denyMouse.containsMouse
                    ? Theme.withA(promptBar.buttonAccent, 0.28)
                    : Theme.withA(promptBar.buttonAccent, 0.18))
                : (denyMouse.containsMouse ? Theme.fillHover : Theme.fillMuted)
            border.width: Theme.borderWidth
            border.color: denyBtn.activeFocus
                ? Theme.focusRing
                : (promptBar.emphasizeDeny ? Theme.withA(promptBar.buttonAccent, 0.55) : Theme.stroke)
            Keys.onReturnPressed: function(event) {
                if (!event.isAutoRepeat)
                    promptBar.denyClicked()
                event.accepted = true
            }
            Keys.onEnterPressed: function(event) {
                if (!event.isAutoRepeat)
                    promptBar.denyClicked()
                event.accepted = true
            }
            Keys.onSpacePressed: function(event) {
                if (!event.isAutoRepeat)
                    promptBar.denyClicked()
                event.accepted = true
            }
            Keys.onEscapePressed: function(event) {
                if (!event.isAutoRepeat)
                    promptBar.denyClicked()
                event.accepted = true
            }
            KeyNavigation.tab: promptBar.hasRemember ? rememberToggle : allowBtn
            KeyNavigation.backtab: allowBtn

            Text {
                id: denyLabel
                anchors.centerIn: parent
                text: promptBar.denyText
                textFormat: Text.PlainText
                color: promptBar.emphasizeDeny ? Theme.textPrimary : Theme.textSecondary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.weight: promptBar.emphasizeDeny ? Theme.fontWeightSemiBold : Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
            }

            MouseArea {
                id: denyMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: promptBar.denyClicked()
            }
        }
    }
}
