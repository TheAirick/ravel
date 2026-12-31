pragma Singleton
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Ravel.Shell
import "components"

// Global frosted pill styling for Qt Quick Controls ToolTip.toolTip and explicit RavelToolTip
// instances across every Ravel window (Main, Peek, PiP, and isolated views) (RAV-40).
QtObject {
    id: style

    // Stack strictly above every in-window Popup / Overlay card (SiteControlPopover z=112,
    // TabHoverPopover z=111, PopoverCard z=100/105, AutofillPopup z=102, CommandPalette z=220,
    // the welcome z=240, ChromeHost z=20..32) and above QQuickOverlay's own default z (1000001).
    readonly property real tooltipZ: 2000000

    // Splits an explicit shortcut suffix separated by "\t" or double-space "  " so shortcut hints
    // render in an inline keycap pill without ever mis-splitting ordinary titles or sentences.
    function splitTooltipText(raw) {
        var s = raw === undefined || raw === null ? "" : String(raw)
        if (s.length === 0)
            return { label: "", shortcut: "" }

        var tabIdx = s.indexOf("\t")
        if (tabIdx > 0) {
            var tLabel = s.slice(0, tabIdx).trim()
            var tKey = s.slice(tabIdx + 1).trim()
            if (tLabel.length > 0 && tKey.length > 0 && tKey.length <= 28 && tKey.indexOf("\n") === -1)
                return { label: tLabel, shortcut: tKey }
        }

        var sepIdx = s.indexOf("  ")
        if (sepIdx > 0) {
            var label = s.slice(0, sepIdx).trim()
            var candidate = s.slice(sepIdx + 2).trim()
            if (label.length > 0 && candidate.length > 0 && candidate.length <= 28
                    && candidate.indexOf("  ") === -1 && candidate.indexOf("\n") === -1
                    && /^(?:(?:Ctrl|Alt|Shift|Meta|Super|Cmd)\+)+[^\s]+$|^(?:Esc|Tab|Enter|Return|Space|F(?:[1-9]|1[0-2]))$/i.test(candidate)) {
                return { label: label, shortcut: candidate }
            }
        }

        return { label: s, shortcut: "" }
    }

    readonly property Component backgroundComponent: Component {
        Item {
            id: bgRoot
            objectName: "ravelToolTipBackground"
            property var toolTip: null
            property QtObject controller: null
            implicitWidth: 0
            implicitHeight: 0
            enabled: false

            SoftShadow {
                objectName: "ravelToolTipShadow"
                anchors.fill: parent
                radius: Theme.tooltipRadius
                blurSigma: 7.0
                spread: 14.0
                offsetY: 3.0
                shadowColor: Qt.rgba(0, 0, 0, Theme.dark ? 0.42 : 0.18)
                active: bgRoot.toolTip !== null && bgRoot.toolTip.visible && bgRoot.toolTip.opacity > 0.01
            }

            Rectangle {
                id: surface
                objectName: "ravelToolTipSurface"
                anchors.fill: parent
                radius: Theme.tooltipRadius
                color: Theme.tooltipBg
                border.width: Theme.borderWidth
                border.color: Theme.tooltipStroke
                antialiasing: true

                Rectangle {
                    objectName: "ravelToolTipInnerRim"
                    anchors.fill: parent
                    anchors.margins: 1
                    radius: Math.max(0, Theme.tooltipRadius - 1)
                    color: "transparent"
                    border.width: 1
                    border.color: Theme.tooltipInnerRim
                    antialiasing: true
                }
            }
        }
    }

    readonly property Component contentComponent: Component {
        RowLayout {
            id: contentRow
            objectName: "ravelToolTipContent"
            property var toolTip: null
            readonly property var parsed: RavelToolTipStyle.splitTooltipText(toolTip ? toolTip.text : "")
            enabled: false
            spacing: parsed.shortcut.length > 0 ? 7 : 0

            TextMetrics {
                id: labelMetrics
                font: labelText.font
                text: labelText.text
            }

            Text {
                id: labelText
                objectName: "ravelToolTipLabel"
                text: contentRow.parsed.label
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.tooltipFontSize
                font.weight: Theme.fontWeightMedium
                font.hintingPreference: Font.PreferNoHinting
                wrapMode: Text.Wrap
                maximumLineCount: contentRow.toolTip && contentRow.toolTip.showFullText === true ? undefined : 3
                elide: Text.ElideRight
                Layout.preferredWidth: labelText.text.length > 0
                    ? Math.min(Math.ceil(Math.max(labelMetrics.width, labelMetrics.advanceWidth)) + 2, 320)
                    : 0
                Layout.maximumWidth: 320
                Layout.alignment: Qt.AlignVCenter
            }

            Rectangle {
                id: shortcutCap
                objectName: "ravelToolTipShortcut"
                visible: contentRow.parsed.shortcut.length > 0
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: shortcutText.implicitWidth + 10
                implicitHeight: Math.max(17, shortcutText.implicitHeight + 2)
                radius: 4
                color: Theme.tooltipKeyBg
                border.width: 1
                border.color: Theme.tooltipKeyStroke
                antialiasing: true

                Text {
                    id: shortcutText
                    objectName: "ravelToolTipShortcutLabel"
                    anchors.centerIn: parent
                    text: contentRow.parsed.shortcut
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: Theme.tooltipFontSize - 1
                    font.weight: Theme.fontWeightMedium
                    font.hintingPreference: Font.PreferNoHinting
                }
            }
        }
    }

    readonly property Component controllerComponent: Component {
        QtObject {
            id: ctrl
            objectName: "ravelToolTipController"
            property var toolTip: null
            property bool flipBelow: false

            property Transition enterTransition: Transition {
                NumberAnimation {
                    property: "opacity"
                    from: 0.0
                    to: 1.0
                    duration: Motion.ms(100)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeOutCurve
                }
            }

            property Transition exitTransition: Transition {
                NumberAnimation {
                    property: "opacity"
                    from: 1.0
                    to: 0.0
                    duration: Motion.ms(80)
                    easing.type: Easing.BezierSpline
                    easing.bezierCurve: Motion.easeInCurve
                }
            }

            function ensureTopStacking() {
                if (!ctrl.toolTip)
                    return
                ctrl.toolTip.popupType = Popup.Item
                if (ctrl.toolTip.z < RavelToolTipStyle.tooltipZ)
                    ctrl.toolTip.z = RavelToolTipStyle.tooltipZ
                var popupVisual = (ctrl.toolTip.background && ctrl.toolTip.background.parent)
                    ? ctrl.toolTip.background.parent
                    : ((ctrl.toolTip.contentItem && ctrl.toolTip.contentItem.parent)
                        ? ctrl.toolTip.contentItem.parent
                        : null)
                if (popupVisual && popupVisual.z < RavelToolTipStyle.tooltipZ)
                    popupVisual.z = RavelToolTipStyle.tooltipZ
            }

            function updateVerticalPlacement() {
                if (!ctrl.toolTip || !ctrl.toolTip.parent) {
                    ctrl.flipBelow = false
                    return
                }
                var scenePos = ctrl.toolTip.parent.mapToItem(null, 0, 0)
                var neededAbove = ctrl.toolTip.implicitHeight + 6 + ctrl.toolTip.margins
                ctrl.flipBelow = scenePos.y < neededAbove
            }

            Component.onDestruction: {
                if (ctrl.toolTip) {
                    ctrl.toolTip.enter = null
                    ctrl.toolTip.exit = null
                }
            }

            readonly property Binding zBinding: Binding {
                when: ctrl.toolTip !== null
                target: ctrl.toolTip
                property: "z"
                value: RavelToolTipStyle.tooltipZ
            }

            readonly property Binding enterBinding: Binding {
                when: ctrl.toolTip !== null
                target: ctrl.toolTip
                property: "enter"
                value: Motion.reducedMotion ? null : ctrl.enterTransition
            }

            readonly property Binding exitBinding: Binding {
                when: ctrl.toolTip !== null
                target: ctrl.toolTip
                property: "exit"
                value: Motion.reducedMotion ? null : ctrl.exitTransition
            }

            readonly property Binding xBinding: Binding {
                when: ctrl.toolTip !== null
                target: ctrl.toolTip
                property: "x"
                value: (ctrl.toolTip && ctrl.toolTip.parent)
                    ? (ctrl.toolTip.parent.toolTipAlignRight === true
                        ? Math.round(ctrl.toolTip.parent.width - ctrl.toolTip.implicitWidth + 6)
                        : Math.round((ctrl.toolTip.parent.width - ctrl.toolTip.implicitWidth) / 2))
                    : 0
            }

            readonly property Binding yBinding: Binding {
                when: ctrl.toolTip !== null
                target: ctrl.toolTip
                property: "y"
                value: {
                    if (!ctrl.toolTip)
                        return 0
                    if (ctrl.flipBelow && ctrl.toolTip.parent)
                        return ctrl.toolTip.parent.height + 6
                    return -ctrl.toolTip.implicitHeight - 6
                }
            }

            readonly property Connections tipConnections: Connections {
                target: ctrl.toolTip
                function onAboutToShow() {
                    ctrl.ensureTopStacking()
                    ctrl.updateVerticalPlacement()
                }
                function onOpened() {
                    ctrl.ensureTopStacking()
                }
            }
        }
    }

    function apply(tip) {
        if (!tip)
            return
        if (tip.background && tip.background.objectName === "ravelToolTipBackground") {
            tip.popupType = Popup.Item
            if (tip.z < style.tooltipZ)
                tip.z = style.tooltipZ
            return
        }

        if (!tip.objectName || tip.objectName.length === 0)
            tip.objectName = "ravelStyledToolTip"

        tip.popupType = Popup.Item
        tip.modal = false
        tip.focus = false
        tip.z = style.tooltipZ
        tip.margins = 8
        tip.leftInset = 0
        tip.rightInset = 0
        tip.topInset = 0
        tip.bottomInset = 0
        tip.leftPadding = Theme.tooltipPadX
        tip.rightPadding = Theme.tooltipPadX
        tip.topPadding = Theme.tooltipPadY
        tip.bottomPadding = Theme.tooltipPadY
        tip.closePolicy = Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent | Popup.CloseOnReleaseOutsideParent

        var oldBg = tip.background
        var oldContent = tip.contentItem
        var visualParent = (oldContent && oldContent.parent)
            ? oldContent.parent
            : ((oldBg && oldBg.parent) ? oldBg.parent : null)

        if (oldContent) {
            oldContent.visible = false
            if (oldContent.hasOwnProperty("textFormat"))
                oldContent.textFormat = Text.PlainText
            if (oldContent.hasOwnProperty("text"))
                oldContent.text = ""
        }
        if (oldBg)
            oldBg.visible = false

        var bg = backgroundComponent.createObject(visualParent, { toolTip: tip })
        if (bg)
            tip.background = bg
        var content = contentComponent.createObject(visualParent, { toolTip: tip })
        if (content)
            tip.contentItem = content
        var ctrl = controllerComponent.createObject(tip, { toolTip: tip })
        if (bg && ctrl)
            bg.controller = ctrl
    }
}
