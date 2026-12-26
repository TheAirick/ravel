import QtQuick
import QtQuick.Controls
import QtQml.Models
import Ravel.Shell
import "ReaderPalette.js" as ReaderPalette

// Native Qt Quick Reader Mode surface (RAV-45 §6.3).
// Renders strictly sanitized structured blocks via virtualized ListView + DelegateChooser.
// Zero HTML/JS engine, zero QML Image elements, zero remote fetches from Qt.
FocusScope {
    id: overlay
    objectName: "readerOverlay_" + tabId
    anchors.fill: parent
    focus: true

    property var tabManager: null
    property int tabId: -1
    property bool isActivePane: false
    property bool agentBlocked: false
    property real cornerRadius: Theme.canvasRadius
    property var articleModel: null

    signal exitFinished()

    readonly property var meta: articleModel ? (articleModel.meta || ({})) : ({})
    readonly property var readerPalette: {
        var base = ReaderPalette.resolve(RavelConfig.readerTheme, Theme.dark)
        return {
            key: base.key,
            bg: base.bg,
            ink: base.ink,
            muted: base.muted,
            quote: base.quote,
            rule: base.rule,
            codeBg: base.codeBg,
            codeInk: base.codeInk,
            link: ReaderText.readableInk(Theme.workspaceAccent, base.bg),
            toolbarBg: Theme.withA(base.bg, 0.94)
        }
    }
    readonly property string bodyFamily: ReaderText.resolveFamily(RavelConfig.readerFont, Theme.fontFamily)
    readonly property string monoFamily: ReaderText.resolveFamily("mono", Theme.fontFamily)
    readonly property int fs: RavelConfig.readerFontSize
    readonly property real gutter: width < 560 ? 20 : 40
    readonly property real colW: Math.max(160, Math.min(RavelConfig.readerMaxWidth, width - 2 * gutter))
    readonly property real contentY: articleList.contentY
    readonly property Item listViewItem: articleList
    readonly property color surfaceBgColor: bgRect.color
    readonly property bool settledOpaque: !overlay._exiting && overlay.opacity >= 0.999

    property string hoveredLinkUrl: ""
    property bool _toolbarVisible: true
    property real _lastContentY: 0
    property real _scrollAccum: 0
    property bool _exiting: false
    property bool _modCtrlOrShift: false
    property bool _pointerNearTop: false

    function activatePaneIfNeeded(): void {
        if (!overlay.isActivePane && !overlay.agentBlocked && overlay.tabManager)
            overlay.tabManager.activateTab(overlay.tabId)
    }

    function exitReader(): void {
        if (overlay.tabManager)
            overlay.tabManager.exitReaderMode(overlay.tabId)
    }

    function startExitAnimation(): void {
        if (overlay._exiting)
            return
        enterAnim.stop()
        overlay._exiting = true
        if (Motion.reducedMotion || Motion.scale <= 0) {
            overlay.exitFinished()
            return
        }
        exitAnim.start()
    }

    function cancelExitAndShow(freshModel): void {
        overlay._exiting = false
        exitAnim.stop()
        enterAnim.stop()
        scrollAnim.stop()
        overlay.hoveredLinkUrl = ""
        overlay._modCtrlOrShift = false
        overlay._toolbarVisible = true
        overlay._lastContentY = 0
        overlay._scrollAccum = 0
        if (freshModel !== undefined)
            overlay.articleModel = freshModel
        if (articleList)
            articleList.contentY = articleList.originY
        contentWrap.y = 0
        overlay.opacity = 1.0
    }

    function resolveLinkAt(linksList, rawIndexStr): string {
        if (!linksList || !rawIndexStr)
            return ""
        var idx = parseInt(String(rawIndexStr), 10)
        if (isNaN(idx) || idx < 0 || idx >= linksList.length)
            return ""
        return ReaderText.safeLink(String(linksList[idx]))
    }

    function setHoveredBlockLink(linksList, rawIndexStr): void {
        if (!rawIndexStr || String(rawIndexStr).length === 0) {
            overlay.hoveredLinkUrl = ""
            return
        }
        overlay.hoveredLinkUrl = overlay.resolveLinkAt(linksList, rawIndexStr)
    }

    function activateBlockLink(linksList, rawIndexStr, openInBackground): void {
        var safe = overlay.resolveLinkAt(linksList, rawIndexStr)
        if (safe.length === 0 || !overlay.tabManager)
            return
        if (openInBackground || overlay._modCtrlOrShift) {
            overlay.tabManager.openUrlFromSource(safe, false, overlay.tabId, false)
            return
        }
        overlay.activatePaneIfNeeded()
        overlay.tabManager.navigateActive(safe)
    }

    function openFigureImage(rawSrc): void {
        var safe = ReaderText.safeLink(String(rawSrc || ""))
        if (safe.length === 0 || !overlay.tabManager)
            return
        overlay.tabManager.exitReaderMode(overlay.tabId)
        overlay.tabManager.openUrlFromSource(safe, false, overlay.tabId, false)
    }

    function scrollBy(delta): void {
        var minY = articleList.originY
        var maxY = Math.max(minY, articleList.originY + articleList.contentHeight - articleList.height)
        var target = Math.max(minY, Math.min(maxY, articleList.contentY + delta))
        if (Motion.reducedMotion || Motion.scale <= 0) {
            scrollAnim.stop()
            articleList.contentY = target
        } else {
            scrollAnim.stop()
            scrollAnim.to = target
            scrollAnim.start()
        }
    }

    function anchorPositionAcrossRelayout(): void {
        if (!articleList || articleList.count <= 0)
            return
        var probeY = articleList.contentY + 8
        var idx = articleList.indexAt(articleList.width * 0.5, probeY)
        if (idx < 0)
            return
        var item = articleList.itemAtIndex(idx)
        var offsetInItem = item ? (probeY - item.y) : 0
        Qt.callLater(function() {
            if (!articleList || idx >= articleList.count)
                return
            articleList.positionViewAtIndex(idx, ListView.Beginning)
            if (offsetInItem > 0) {
                var maxY = Math.max(articleList.originY, articleList.originY + articleList.contentHeight - articleList.height)
                articleList.contentY = Math.max(articleList.originY, Math.min(maxY, articleList.contentY + offsetInItem - 8))
            }
        })
    }

    Component.onCompleted: {
        if (!Motion.reducedMotion && Motion.scale > 0) {
            overlay.opacity = 0.0
            contentWrap.y = 8
            enterAnim.start()
        }
    }

    onActiveFocusChanged: {
        if (!activeFocus)
            overlay._modCtrlOrShift = false
    }

    Connections {
        target: overlay.Window ? overlay.Window.window : null
        ignoreUnknownSignals: true
        function onActiveChanged() {
            if (!target || !target.active)
                overlay._modCtrlOrShift = false
        }
    }

    Connections {
        target: RavelConfig
        function onConfigChanged() {
            overlay.anchorPositionAcrossRelayout()
        }
    }

    ParallelAnimation {
        id: enterAnim
        NumberAnimation {
            target: overlay
            property: "opacity"
            from: 0.0
            to: 1.0
            duration: Motion.base
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
        NumberAnimation {
            target: contentWrap
            property: "y"
            from: 8
            to: 0
            duration: Motion.base
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.emilEaseOut
        }
    }

    NumberAnimation {
        id: exitAnim
        target: overlay
        property: "opacity"
        to: 0.0
        duration: Motion.quick
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.easeInCurve
        onStopped: {
            if (overlay._exiting)
                overlay.exitFinished()
        }
    }

    NumberAnimation {
        id: scrollAnim
        target: articleList
        property: "contentY"
        duration: Motion.quick
        easing.type: Easing.BezierSpline
        easing.bezierCurve: Motion.emilEaseOut
    }

    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Control || event.key === Qt.Key_Shift)
            overlay._modCtrlOrShift = true

        var noMods = (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) === 0
        var shiftOnly = (event.modifiers === Qt.ShiftModifier)

        if (event.key === Qt.Key_Escape && noMods) {
            overlay.exitReader()
            event.accepted = true
            return
        }
        if (event.key === Qt.Key_Space && (noMods || shiftOnly)) {
            var pageDelta = Math.max(120, Math.round(articleList.height * 0.9))
            overlay.scrollBy(shiftOnly ? -pageDelta : pageDelta)
            event.accepted = true
            return
        }
        if (event.key === Qt.Key_PageDown && noMods) {
            overlay.scrollBy(Math.max(120, Math.round(articleList.height * 0.9)))
            event.accepted = true
            return
        }
        if (event.key === Qt.Key_PageUp && noMods) {
            overlay.scrollBy(-Math.max(120, Math.round(articleList.height * 0.9)))
            event.accepted = true
            return
        }
        if ((event.key === Qt.Key_Down || event.key === Qt.Key_J) && noMods) {
            overlay.scrollBy(Math.round(overlay.fs * RavelConfig.readerLineHeight * 3))
            event.accepted = true
            return
        }
        if ((event.key === Qt.Key_Up || event.key === Qt.Key_K) && noMods) {
            overlay.scrollBy(-Math.round(overlay.fs * RavelConfig.readerLineHeight * 3))
            event.accepted = true
            return
        }
        if ((event.key === Qt.Key_Home || (event.key === Qt.Key_G && noMods && !shiftOnly)) && noMods) {
            scrollAnim.stop()
            articleList.contentY = articleList.originY
            event.accepted = true
            return
        }
        if ((event.key === Qt.Key_End && noMods) || (event.key === Qt.Key_G && shiftOnly)) {
            scrollAnim.stop()
            articleList.contentY = Math.max(articleList.originY, articleList.originY + articleList.contentHeight - articleList.height)
            event.accepted = true
            return
        }
    }

    Keys.onReleased: function(event) {
        if (event.key === Qt.Key_Control || event.key === Qt.Key_Shift)
            overlay._modCtrlOrShift = (event.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) !== 0
    }

    // Opaque surface covering the untouched live web view below
    Rectangle {
        id: bgRect
        objectName: "readerBg_" + overlay.tabId
        anchors.fill: parent
        color: overlay.readerPalette.bg
        radius: overlay.cornerRadius
        clip: true

        // Swallow every pointer/hover/wheel/context-menu event so nothing leaks to RavelWebViewItem below
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.AllButtons
            onWheel: function(wheel) {
                wheel.accepted = true
            }
            onPressed: function(mouse) {
                overlay.activatePaneIfNeeded()
                overlay.forceActiveFocus()
                if (mouse.button === Qt.MiddleButton && overlay.hoveredLinkUrl.length > 0 && overlay.tabManager) {
                    var safe = ReaderText.safeLink(overlay.hoveredLinkUrl)
                    if (safe.length > 0)
                        overlay.tabManager.openUrlFromSource(safe, overlay.tabManager.switchOnMiddleClick(overlay.tabId), overlay.tabId, false)
                }
            }
        }

        HoverHandler {
            id: topZoneHover
            onPointChanged: {
                overlay._pointerNearTop = hovered && point.position.y <= 72
            }
            onHoveredChanged: {
                if (!hovered)
                    overlay._pointerNearTop = false
            }
        }

        Item {
            id: contentWrap
            width: parent.width
            height: parent.height

            ListView {
                id: articleList
                objectName: "readerListView_" + overlay.tabId
                anchors.fill: parent
                clip: true
                model: overlay.articleModel
                reuseItems: true
                cacheBuffer: Math.max(800, height * 2)
                boundsBehavior: Flickable.StopAtBounds
                flickDeceleration: 2400
                maximumFlickVelocity: 4000
                LayoutMirroring.enabled: Boolean(overlay.meta.rtl)
                LayoutMirroring.childrenInherit: true

                onContentYChanged: {
                    var cur = contentY - originY
                    var dy = cur - overlay._lastContentY
                    overlay._lastContentY = cur
                    if (cur < 48) {
                        overlay._toolbarVisible = true
                        overlay._scrollAccum = 0
                    } else if (dy > 0) {
                        overlay._scrollAccum = Math.max(0, overlay._scrollAccum) + dy
                        if (overlay._scrollAccum > 48)
                            overlay._toolbarVisible = false
                    } else if (dy < 0) {
                        overlay._scrollAccum = Math.min(0, overlay._scrollAccum) + dy
                        if (overlay._scrollAccum < -24)
                            overlay._toolbarVisible = true
                    }
                }

                ScrollBar.vertical: ScrollBar {
                    id: readerScrollBar
                    policy: ScrollBar.AsNeeded
                    width: 8
                    contentItem: Rectangle {
                        implicitWidth: 4
                        radius: 2
                        color: Theme.withA(overlay.readerPalette.muted, readerScrollBar.active ? 0.55 : 0.25)
                    }
                    background: Item {}
                }

                header: Item {
                    width: articleList.width
                    height: headerCol.implicitHeight + 92

                    Column {
                        id: headerCol
                        width: overlay.colW
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 72
                        spacing: 10

                        Text {
                            visible: text.length > 0
                            width: parent.width
                            text: {
                                var parts = []
                                var site = String(overlay.meta.siteName || "").trim()
                                if (site.length > 0)
                                    parts.push(site.toUpperCase())
                                var mins = Number(overlay.meta.minutes || 0)
                                if (mins > 0)
                                    parts.push(qsTr("%1 min read").arg(mins))
                                return parts.join("  \u00B7  ")
                            }
                            textFormat: Text.PlainText
                            color: overlay.readerPalette.muted
                            font.family: Theme.fontFamily
                            font.pixelSize: Theme.fontSmall + 1
                            font.letterSpacing: 0.6
                            font.weight: Font.Medium
                            font.hintingPreference: Font.PreferNoHinting
                            wrapMode: Text.Wrap
                        }

                        Text {
                            objectName: "readerArticleTitle_" + overlay.tabId
                            width: parent.width
                            text: String(overlay.meta.title || qsTr("Untitled"))
                            textFormat: Text.PlainText
                            color: overlay.readerPalette.ink
                            font.family: overlay.bodyFamily
                            font.pixelSize: Math.round(overlay.fs * 1.75)
                            font.weight: Font.DemiBold
                            lineHeightMode: Text.ProportionalHeight
                            lineHeight: 1.22
                            font.hintingPreference: Font.PreferNoHinting
                            wrapMode: Text.Wrap
                            Accessible.role: Accessible.Heading
                        }

                        Text {
                            visible: text.length > 0
                            width: parent.width
                            text: {
                                var parts = []
                                var by = String(overlay.meta.byline || "").trim()
                                var pub = String(overlay.meta.published || "").trim()
                                if (by.length > 0)
                                    parts.push(by)
                                if (pub.length > 0)
                                    parts.push(pub)
                                return parts.join("  \u00B7  ")
                            }
                            textFormat: Text.PlainText
                            color: overlay.readerPalette.muted
                            font.family: overlay.bodyFamily
                            font.pixelSize: Math.round(overlay.fs * 0.85)
                            font.hintingPreference: Font.PreferNoHinting
                            wrapMode: Text.Wrap
                        }

                        Item {
                            width: parent.width
                            height: 10
                            Rectangle {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                height: 1
                                color: overlay.readerPalette.rule
                            }
                        }
                    }
                }

                delegate: DelegateChooser {
                    role: "kind"

                    // Heading (h2..h4)
                    DelegateChoice {
                        roleValue: "h"
                        Item {
                            required property int level
                            required property var runs
                            required property var links
                            width: articleList.width
                            height: headingText.implicitHeight + Math.round(overlay.fs * 1.4) + Math.round(overlay.fs * 0.5)

                            Text {
                                id: headingText
                                width: overlay.colW
                                anchors.horizontalCenter: parent.horizontalCenter
                                y: Math.round(overlay.fs * 1.4)
                                textFormat: Text.StyledText
                                text: ReaderText.markup(parent.runs, overlay.readerPalette.codeInk)
                                color: overlay.readerPalette.ink
                                linkColor: overlay.readerPalette.link
                                font.family: overlay.bodyFamily
                                font.pixelSize: {
                                    var mults = [1.45, 1.25, 1.1]
                                    var idx = Math.max(0, Math.min(2, parent.level - 2))
                                    return Math.round(overlay.fs * mults[idx])
                                }
                                font.weight: Font.DemiBold
                                lineHeightMode: Text.ProportionalHeight
                                lineHeight: 1.3
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.Wrap
                                Accessible.role: Accessible.Heading
                                onLinkHovered: function(link) { overlay.setHoveredBlockLink(parent.links, link) }
                                onLinkActivated: function(link) { overlay.activateBlockLink(parent.links, link, false) }
                            }
                        }
                    }

                    // Paragraph
                    DelegateChoice {
                        roleValue: "p"
                        Item {
                            required property var runs
                            required property var links
                            width: articleList.width
                            height: paraText.implicitHeight + Math.round(overlay.fs * 0.9)

                            Text {
                                id: paraText
                                width: overlay.colW
                                anchors.horizontalCenter: parent.horizontalCenter
                                textFormat: Text.StyledText
                                text: ReaderText.markup(parent.runs, overlay.readerPalette.codeInk)
                                color: overlay.readerPalette.ink
                                linkColor: overlay.readerPalette.link
                                font.family: overlay.bodyFamily
                                font.pixelSize: overlay.fs
                                lineHeightMode: Text.ProportionalHeight
                                lineHeight: RavelConfig.readerLineHeight
                                font.hintingPreference: Font.PreferNoHinting
                                wrapMode: Text.Wrap
                                onLinkHovered: function(link) { overlay.setHoveredBlockLink(parent.links, link) }
                                onLinkActivated: function(link) { overlay.activateBlockLink(parent.links, link, false) }
                            }
                        }
                    }

                    // Blockquote
                    DelegateChoice {
                        roleValue: "q"
                        Item {
                            required property var runs
                            required property var links
                            width: articleList.width
                            height: quoteText.implicitHeight + Math.round(overlay.fs * 0.95)

                            Item {
                                width: overlay.colW
                                height: quoteText.implicitHeight
                                anchors.horizontalCenter: parent.horizontalCenter

                                Rectangle {
                                    width: 3
                                    height: parent.height
                                    radius: 1.5
                                    color: overlay.readerPalette.rule
                                }

                                Text {
                                    id: quoteText
                                    x: 18
                                    width: Math.max(80, parent.width - 18)
                                    textFormat: Text.StyledText
                                    text: ReaderText.markup(parent.parent.runs, overlay.readerPalette.codeInk)
                                    color: overlay.readerPalette.quote
                                    linkColor: overlay.readerPalette.link
                                    font.family: overlay.bodyFamily
                                    font.pixelSize: overlay.fs
                                    font.italic: true
                                    lineHeightMode: Text.ProportionalHeight
                                    lineHeight: RavelConfig.readerLineHeight
                                    font.hintingPreference: Font.PreferNoHinting
                                    wrapMode: Text.Wrap
                                    onLinkHovered: function(link) { overlay.setHoveredBlockLink(parent.parent.links, link) }
                                    onLinkActivated: function(link) { overlay.activateBlockLink(parent.parent.links, link, false) }
                                }
                            }
                        }
                    }

                    // List item
                    DelegateChoice {
                        roleValue: "li"
                        Item {
                            id: liRoot
                            required property bool ordered
                            required property int depth
                            required property int number
                            required property var runs
                            required property var links
                            readonly property real indentPx: 22 + Math.min(3, Math.max(0, depth)) * 22
                            width: articleList.width
                            height: liText.implicitHeight + Math.round(overlay.fs * 0.55)

                            Item {
                                width: overlay.colW
                                height: liText.implicitHeight
                                anchors.horizontalCenter: parent.horizontalCenter

                                Text {
                                    x: Math.max(0, liRoot.indentPx - 20)
                                    width: 18
                                    horizontalAlignment: Text.AlignRight
                                    text: {
                                        if (liRoot.ordered)
                                            return liRoot.number + "."
                                        var bullets = ["\u2022", "\u25E6", "\u25AA", "\u25AA"]
                                        return bullets[Math.min(3, Math.max(0, liRoot.depth))]
                                    }
                                    textFormat: Text.PlainText
                                    color: overlay.readerPalette.muted
                                    font.family: overlay.bodyFamily
                                    font.pixelSize: overlay.fs
                                    font.features: ({ "tnum": 1 })
                                    font.hintingPreference: Font.PreferNoHinting
                                }

                                Text {
                                    id: liText
                                    x: liRoot.indentPx
                                    width: Math.max(80, parent.width - liRoot.indentPx)
                                    textFormat: Text.StyledText
                                    text: ReaderText.markup(liRoot.runs, overlay.readerPalette.codeInk)
                                    color: overlay.readerPalette.ink
                                    linkColor: overlay.readerPalette.link
                                    font.family: overlay.bodyFamily
                                    font.pixelSize: overlay.fs
                                    lineHeightMode: Text.ProportionalHeight
                                    lineHeight: RavelConfig.readerLineHeight
                                    font.hintingPreference: Font.PreferNoHinting
                                    wrapMode: Text.Wrap
                                    onLinkHovered: function(link) { overlay.setHoveredBlockLink(liRoot.links, link) }
                                    onLinkActivated: function(link) { overlay.activateBlockLink(liRoot.links, link, false) }
                                }
                            }
                        }
                    }

                    // Code block (pre)
                    DelegateChoice {
                        roleValue: "pre"
                        Item {
                            id: preRoot
                            required property string plain
                            required property string codeLang
                            width: articleList.width
                            height: codeBox.height + Math.round(overlay.fs * 1.0)

                            Rectangle {
                                id: codeBox
                                width: overlay.colW
                                height: codeFlick.height + (langChip.visible ? langChip.height + 8 : 0) + 28
                                anchors.horizontalCenter: parent.horizontalCenter
                                radius: 8
                                color: overlay.readerPalette.codeBg
                                border.width: 1
                                border.color: overlay.readerPalette.rule

                                Text {
                                    id: langChip
                                    visible: preRoot.codeLang.length > 0
                                    x: 14
                                    y: 10
                                    text: preRoot.codeLang
                                    textFormat: Text.PlainText
                                    color: overlay.readerPalette.muted
                                    font.family: overlay.monoFamily
                                    font.pixelSize: Math.max(10, Math.round(overlay.fs * 0.65))
                                    font.hintingPreference: Font.PreferNoHinting
                                }

                                Flickable {
                                    id: codeFlick
                                    x: 14
                                    y: langChip.visible ? (langChip.y + langChip.height + 6) : 14
                                    width: Math.max(40, parent.width - 28)
                                    height: codeText.implicitHeight
                                    contentWidth: codeText.implicitWidth
                                    contentHeight: codeText.implicitHeight
                                    flickableDirection: Flickable.HorizontalFlick
                                    boundsBehavior: Flickable.StopAtBounds
                                    clip: true

                                    Text {
                                        id: codeText
                                        text: preRoot.plain
                                        textFormat: Text.PlainText
                                        color: overlay.readerPalette.ink
                                        font.family: overlay.monoFamily
                                        font.pixelSize: Math.max(12, Math.round(overlay.fs * 0.85))
                                        font.hintingPreference: Font.PreferNoHinting
                                        wrapMode: Text.NoWrap
                                    }
                                }
                            }
                        }
                    }

                    // Horizontal rule
                    DelegateChoice {
                        roleValue: "hr"
                        Item {
                            width: articleList.width
                            height: Math.round(overlay.fs * 3.0) + 1

                            Rectangle {
                                anchors.centerIn: parent
                                width: Math.round(overlay.colW * 0.4)
                                height: 1
                                color: overlay.readerPalette.rule
                            }
                        }
                    }

                    // Figure card (v1: zero remote image fetch; alt + caption + Open image link)
                    DelegateChoice {
                        roleValue: "fig"
                        Item {
                            id: figRoot
                            required property string src
                            required property string alt
                            required property string caption
                            width: articleList.width
                            height: figCard.height + Math.round(overlay.fs * 1.0)

                            Rectangle {
                                id: figCard
                                width: overlay.colW
                                height: figCol.implicitHeight + 24
                                anchors.horizontalCenter: parent.horizontalCenter
                                radius: 8
                                color: overlay.readerPalette.codeBg
                                border.width: 1
                                border.color: overlay.readerPalette.rule

                                Column {
                                    id: figCol
                                    x: 14
                                    y: 12
                                    width: Math.max(80, parent.width - 28)
                                    spacing: 6

                                    Row {
                                        spacing: 8
                                        width: parent.width

                                        WonderIcon {
                                            anchors.verticalCenter: parent.verticalCenter
                                            name: "globe"
                                            opticalSize: 16
                                            color: overlay.readerPalette.muted
                                        }

                                        Text {
                                            width: Math.max(60, parent.width - 24)
                                            text: figRoot.alt.length > 0 ? figRoot.alt : qsTr("Image")
                                            textFormat: Text.PlainText
                                            color: overlay.readerPalette.muted
                                            font.family: overlay.bodyFamily
                                            font.pixelSize: Math.round(overlay.fs * 0.88)
                                            font.italic: true
                                            font.hintingPreference: Font.PreferNoHinting
                                            wrapMode: Text.Wrap
                                        }
                                    }

                                    Text {
                                        visible: figRoot.caption.length > 0
                                        width: parent.width
                                        text: figRoot.caption
                                        textFormat: Text.PlainText
                                        color: overlay.readerPalette.ink
                                        font.family: overlay.bodyFamily
                                        font.pixelSize: Math.round(overlay.fs * 0.85)
                                        font.hintingPreference: Font.PreferNoHinting
                                        wrapMode: Text.Wrap
                                    }

                                    Text {
                                        visible: figRoot.src.length > 0
                                        text: qsTr("Open image")
                                        textFormat: Text.PlainText
                                        color: overlay.readerPalette.link
                                        font.family: Theme.fontFamily
                                        font.pixelSize: Theme.fontSmall + 1
                                        font.weight: Font.Medium
                                        font.underline: openImgMouse.containsMouse
                                        font.hintingPreference: Font.PreferNoHinting

                                        MouseArea {
                                            id: openImgMouse
                                            anchors.fill: parent
                                            anchors.margins: -4
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: overlay.openFigureImage(figRoot.src)
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // Table row
                    DelegateChoice {
                        roleValue: "tr"
                        Item {
                            id: trRoot
                            required property bool header
                            required property var cells
                            required property var links
                            width: articleList.width
                            height: trRow.implicitHeight + 17

                            Flickable {
                                width: overlay.colW
                                height: trRow.implicitHeight + 16
                                anchors.horizontalCenter: parent.horizontalCenter
                                contentWidth: trRow.implicitWidth
                                contentHeight: trRow.implicitHeight
                                flickableDirection: Flickable.HorizontalFlick
                                boundsBehavior: Flickable.StopAtBounds
                                clip: true

                                Row {
                                    id: trRow
                                    y: 8
                                    spacing: 14

                                    Repeater {
                                        model: trRoot.cells

                                        delegate: Text {
                                            required property var modelData
                                            width: {
                                                var n = Math.max(1, trRoot.cells ? trRoot.cells.length : 1)
                                                return Math.max(110, Math.floor((overlay.colW - (n - 1) * 14) / n))
                                            }
                                            textFormat: Text.StyledText
                                            text: ReaderText.markup(modelData, overlay.readerPalette.codeInk)
                                            color: overlay.readerPalette.ink
                                            linkColor: overlay.readerPalette.link
                                            font.family: overlay.bodyFamily
                                            font.pixelSize: Math.round(overlay.fs * 0.9)
                                            font.weight: trRoot.header ? Font.DemiBold : Font.Normal
                                            font.hintingPreference: Font.PreferNoHinting
                                            wrapMode: Text.Wrap
                                            onLinkHovered: function(link) { overlay.setHoveredBlockLink(trRoot.links, link) }
                                            onLinkActivated: function(link) { overlay.activateBlockLink(trRoot.links, link, false) }
                                        }
                                    }
                                }
                            }

                            Rectangle {
                                width: overlay.colW
                                height: 1
                                anchors.horizontalCenter: parent.horizontalCenter
                                anchors.bottom: parent.bottom
                                color: overlay.readerPalette.rule
                            }
                        }
                    }
                }

                footer: Item {
                    width: articleList.width
                    height: footerCol.implicitHeight + 80

                    Column {
                        id: footerCol
                        width: overlay.colW
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 28
                        spacing: 12

                        Rectangle {
                            width: parent.width
                            height: 1
                            color: overlay.readerPalette.rule
                        }

                        Text {
                            visible: Boolean(overlay.meta.truncated)
                            width: parent.width
                            text: qsTr("Long article: showing the first part. Exit to see the rest.")
                            textFormat: Text.PlainText
                            color: overlay.readerPalette.muted
                            font.family: overlay.bodyFamily
                            font.pixelSize: Math.round(overlay.fs * 0.85)
                            font.hintingPreference: Font.PreferNoHinting
                            wrapMode: Text.Wrap
                        }

                        Row {
                            spacing: 18

                            Text {
                                visible: String(overlay.meta.host || "").length > 0
                                text: qsTr("From %1").arg(String(overlay.meta.host || ""))
                                textFormat: Text.PlainText
                                color: overlay.readerPalette.muted
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody
                                font.underline: fromMouse.containsMouse
                                font.hintingPreference: Font.PreferNoHinting

                                MouseArea {
                                    id: fromMouse
                                    anchors.fill: parent
                                    anchors.margins: -4
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: overlay.exitReader()
                                }
                            }

                            Text {
                                text: qsTr("Exit Reader Mode")
                                textFormat: Text.PlainText
                                color: overlay.readerPalette.link
                                font.family: Theme.fontFamily
                                font.pixelSize: Theme.fontBody
                                font.weight: Font.Medium
                                font.underline: footerExitMouse.containsMouse
                                font.hintingPreference: Font.PreferNoHinting

                                MouseArea {
                                    id: footerExitMouse
                                    anchors.fill: parent
                                    anchors.margins: -4
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: overlay.exitReader()
                                }
                            }
                        }
                    }
                }
            }
        }

        // Floating appearance toolbar (top-center)
        ReaderToolbar {
            id: readerToolbar
            objectName: "readerToolbar_" + overlay.tabId
            anchors.horizontalCenter: parent.horizontalCenter
            z: 10
            paneWidth: overlay.width
            readerPalette: overlay.readerPalette
            shown: overlay._toolbarVisible
                || overlay._pointerNearTop
                || readerToolbar.hasFocusOrHover
                || readerToolbar.anyTooltipOpen
            onExitRequested: overlay.exitReader()
        }

        // Bottom-left link destination preview pill (PlainText, real sanitized destination)
        Rectangle {
            id: readerLinkHoverPill
            objectName: "readerLinkHoverPill"
            anchors.left: parent.left
            anchors.leftMargin: Theme.spaceSm
            anchors.bottom: parent.bottom
            anchors.bottomMargin: Theme.spaceSm
            z: 15
            height: Theme.rowHeight - Theme.spaceXs
            width: Math.min(readerHoverText.implicitWidth + Theme.spaceMd, Math.max(48, parent.width - Theme.spaceMd * 2))
            radius: Theme.radiusSm
            color: overlay.readerPalette.toolbarBg
            border.width: 1
            border.color: overlay.readerPalette.rule
            visible: overlay.hoveredLinkUrl.length > 0

            Text {
                id: readerHoverText
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: Theme.spaceSm
                anchors.rightMargin: Theme.spaceSm
                text: ReaderText.linkPreviewText(overlay.hoveredLinkUrl)
                textFormat: Text.PlainText
                color: overlay.readerPalette.muted
                font.family: Theme.fontFamily
                font.pixelSize: Theme.fontSmall
                font.hintingPreference: Font.PreferNoHinting
                elide: Text.ElideMiddle
            }
        }
    }
}
