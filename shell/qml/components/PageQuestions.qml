import "DisplayText.js" as DisplayText
import QtQuick
import Ravel.Shell

// RAV-309 / RAV-471: what one page asks the person, over that page and nothing else, whichever page is
// in front: reading the clipboard, saving several files, opening an external desktop app, and leaving
// with changes. Fills its page. A question the page has no height left for waits until the one above it
// is answered.
Item {
    id: questions

    property Item view: null
    // The top right corner that the find bar covers.
    property real cornerWidth: 0
    property real cornerHeight: 0
    property string namePrefix: ""
    property bool compact: false
    property bool wraps: !compact

    readonly property string pageHost: view && view.url ? String(RavelConfig.urlDisplayParts(view.url).host || "") : ""
    readonly property bool sharing: Boolean(view && view.sharingDisplay)
    readonly property bool asksDialog: Boolean(view && view.pageDialog && view.pageDialog.kind)
    readonly property bool asksPaste: Boolean(view && view.pasteConfirmationPending)
    readonly property bool asksLeave: Boolean(view && view.beforeUnloadPending)
    readonly property bool asksExternalApp: Boolean(view && view.externalAppPromptPending)
    readonly property var downloads: questions.downloadsOf(questions.view, DownloadGuard.revision)
    readonly property bool asksDownload: Number(downloads.count) > 0
    // Files the person allowed that couldn't be fetched again (blob: or data: addresses, or a request that
    // failed); the page has to start them again.
    readonly property bool tellsDownload: !asksDownload && Number(downloads.notice) > 0
    readonly property bool beforeUnloadVisible: beforeUnloadBar.visible
    readonly property bool externalAppVisible: externalAppPromptBar.visible

    readonly property real widest: Math.max(
        asksPaste ? pasteConfirmBar.width : 0,
        asksDownload ? downloadPromptBar.width : 0,
        tellsDownload ? downloadNoticeBar.width : 0,
        asksExternalApp ? externalAppPromptBar.width : 0,
        asksLeave ? beforeUnloadBar.width : 0)
    readonly property real first: Theme.spaceSm
        + (cornerWidth > 0 && (width + widest) / 2 + Theme.spaceSm > width - cornerWidth ? cornerHeight : 0)
    readonly property real second: first + (asksPaste ? pasteConfirmBar.height + Theme.spaceSm : 0)
    readonly property real third: second + (asksDownload ? downloadPromptBar.height + Theme.spaceSm
        : tellsDownload ? downloadNoticeBar.height + Theme.spaceSm : 0)
    readonly property real fourth: third + (asksExternalApp ? externalAppPromptBar.height + Theme.spaceSm : 0)

    clip: true

    function _named(base: string): string {
        return namePrefix.length > 0 ? (namePrefix + base.charAt(0).toUpperCase() + base.slice(1)) : base
    }

    function downloadsOf(view: var, revision: int): var {
        if (!view || revision < 0)
            return { count: 0, site: "", more: false, notice: 0, noticeFiles: [] }
        return {
            count: DownloadGuard.promptCount(view),
            site: DownloadGuard.promptSite(view),
            more: DownloadGuard.promptMore(view),
            notice: DownloadGuard.noticeCount(view),
            noticeFiles: DownloadGuard.noticeFiles(view)
        }
    }

    function fits(at: real, size: real): bool {
        return at <= questions.first || at + size <= questions.height
    }

    // "<site>" in bold, then "wants to download multiple files · 12 files".
    function downloadPromptMessage(count: int, more: bool): string {
        const files = more ? qsTr("%1+ files").arg(count) : (count === 1 ? qsTr("1 file") : qsTr("%1 files").arg(count))
        return qsTr("wants to download multiple files") + " \u00B7 " + files
    }

    // "2 files from this page couldn't be saved (a.zip, b.zip). Start them again from the page."
    // The names are left out when they don't fit.
    function downloadNoticeMessage(count: int, files: var): string {
        const names = (files || []).join(", ")
        const list = names.length > 0 && names.length <= 60 ? " (" + names + ")" : ""
        return count === 1
            ? qsTr("1 file from this page couldn't be saved%1. Start it again from the page.").arg(list)
            : DisplayText.format(qsTr("%1 files from this page couldn't be saved%2. Start them again from the page."), count, list)
    }

    PermissionPromptBar {
        id: shareBar
        objectName: questions._named("screenSharingBar")
        visible: questions.sharing
        backdropSource: questions.view
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spaceSm
        anchors.horizontalCenter: parent.horizontalCenter
        iconName: "warning"
        message: qsTr("Sharing screen")
        allowText: qsTr("Stop")
        denyText: ""
        activationDwellMs: 0
        onAllowClicked: if (questions.view) questions.view.stopScreenSharing()
    }

    PermissionPromptBar {
        id: pageDialog
        readonly property var request: questions.asksDialog ? questions.view.pageDialog : ({})
        visible: questions.asksDialog && !questions.asksPaste && !questions.asksDownload
            && !questions.tellsDownload && !questions.asksExternalApp && !questions.asksLeave
        backdropSource: questions.view
        anchors.horizontalCenter: parent.horizontalCenter
        y: questions.first
        wraps: true
        iconName: "warning"
        subject: String(request.origin || qsTr("This page"))
        message: String(request.message || "")
        takesInput: request.kind === "prompt" || request.kind === "date"
        onRequestChanged: response = String(request.value || "")
        allowText: qsTr("OK")
        denyText: request.kind === "alert" ? "" : qsTr("Cancel")
        onAllowClicked: if (questions.view) questions.view.answerPageDialog(true, response)
        onDenyClicked: if (questions.view) questions.view.answerPageDialog(false, "")
    }

    // Only for a page's own script that reads the clipboard (navigator.clipboard.read*()).
    PermissionPromptBar {
        id: pasteConfirmBar
        objectName: questions._named("pasteConfirmBar")
        backdropSource: questions.view
        visible: questions.asksPaste
        compact: questions.compact
        wraps: questions.wraps
        y: questions.first
        anchors.horizontalCenter: parent.horizontalCenter
        iconName: "copy"
        subject: questions.pageHost
        message: qsTr("Allow this page to read your clipboard?")
        allowText: qsTr("Allow Paste")
        denyText: qsTr("Deny")
        allowObjectName: questions._named("pasteConfirmAllowButton")
        denyObjectName: questions._named("pasteConfirmDenyButton")
        onAllowClicked: {
            if (questions.view)
                questions.view.answerPasteConfirmation(true)
        }
        onDenyClicked: {
            if (questions.view)
                questions.view.answerPasteConfirmation(false)
        }
    }

    // RAV-57 M6: a page started more downloads without a fresh click; they wait here.
    PermissionPromptBar {
        id: downloadPromptBar
        objectName: questions._named("downloadPromptBar")
        backdropSource: questions.view
        visible: questions.asksDownload && questions.fits(y, height)
        compact: questions.compact
        wraps: questions.wraps
        y: questions.second
        anchors.horizontalCenter: parent.horizontalCenter
        iconName: "download"
        subject: String(questions.downloads.site || "").length > 0 ? String(questions.downloads.site) : qsTr("This page")
        message: questions.downloadPromptMessage(questions.downloads.count, questions.downloads.more)
        allowText: qsTr("Allow")
        denyText: qsTr("Block")
        subjectObjectName: questions._named("downloadPromptSite")
        messageObjectName: questions._named("downloadPromptMessage")
        allowObjectName: questions._named("downloadPromptAllowButton")
        denyObjectName: questions._named("downloadPromptBlockButton")
        onAllowClicked: {
            if (questions.view)
                DownloadGuard.answerPrompt(questions.view, true)
        }
        onDenyClicked: {
            if (questions.view)
                DownloadGuard.answerPrompt(questions.view, false)
        }
    }

    PermissionPromptBar {
        id: downloadNoticeBar
        objectName: questions._named("downloadNoticeBar")
        backdropSource: questions.view
        visible: questions.tellsDownload && questions.fits(y, height)
        compact: questions.compact
        wraps: questions.wraps
        y: questions.second
        anchors.horizontalCenter: parent.horizontalCenter
        iconName: "download"
        message: questions.downloadNoticeMessage(questions.downloads.notice, questions.downloads.noticeFiles)
        allowText: qsTr("OK")
        denyText: ""
        messageObjectName: questions._named("downloadNoticeMessage")
        allowObjectName: questions._named("downloadNoticeOkButton")
        onAllowClicked: {
            if (questions.view)
                DownloadGuard.dismissNotice(questions.view)
        }
    }

    // RAV-471: a page wants to open a registered external Linux desktop app (e.g. Unity Hub, VS Code).
    PermissionPromptBar {
        id: externalAppPromptBar
        objectName: questions._named("externalAppPromptBar")
        backdropSource: questions.view
        visible: questions.asksExternalApp && questions.fits(y, height)
        compact: questions.compact
        wraps: true
        autoFocusOnOpen: Boolean(questions.view && questions.view.activeFocus)
        y: questions.third
        anchors.horizontalCenter: parent.horizontalCenter
        iconName: "external-link"
        readonly property string promptSite: questions.view ? String(questions.view.externalAppPromptSite || "") : ""
        readonly property string promptApp: questions.view ? String(questions.view.externalAppPromptAppName || "") : ""
        readonly property string promptScheme: questions.view ? String(questions.view.externalAppPromptScheme || "") : ""
        readonly property bool canRemember: Boolean(questions.view && questions.view.externalAppPromptCanAlwaysAllow && promptSite.length > 0)
        subject: promptSite.length > 0 ? promptSite : qsTr("This page")
        message: promptApp.length > 0
            ? (promptScheme.length > 0
                ? DisplayText.format(qsTr("wants to open %1 (%2://)"), promptApp, promptScheme)
                : qsTr("wants to open %1").arg(promptApp))
            : (promptScheme.length > 0
                ? qsTr("wants to open %1://").arg(promptScheme)
                : qsTr("wants to open an external app"))
        allowText: promptApp.length > 0 ? qsTr("Open %1").arg(promptApp) : qsTr("Open")
        denyText: qsTr("Cancel")
        rememberText: canRemember && promptApp.length > 0
            ? (promptScheme.length > 0
                ? DisplayText.format(qsTr("Always allow %1 to open %2 (%3://)"), promptSite, promptApp, promptScheme)
                : DisplayText.format(qsTr("Always allow %1 to open %2"), promptSite, promptApp))
            : ""
        subjectObjectName: questions._named("externalAppPromptSite")
        messageObjectName: questions._named("externalAppPromptMessage")
        allowObjectName: questions._named("externalAppPromptAllowButton")
        denyObjectName: questions._named("externalAppPromptCancelButton")
        rememberObjectName: questions._named("externalAppPromptAlwaysAllowCheck")
        onVisibleChanged: {
            if (!visible)
                rememberChecked = false
        }
        onPromptSiteChanged: rememberChecked = false
        onPromptSchemeChanged: rememberChecked = false
        onAllowClicked: {
            if (questions.view)
                questions.view.answerExternalAppPrompt(true, externalAppPromptBar.rememberChecked)
        }
        onDenyClicked: {
            if (questions.view)
                questions.view.answerExternalAppPrompt(false, false)
        }
    }

    // RAV-73: Leave or Stay when a page asks before it closes.
    PermissionPromptBar {
        id: beforeUnloadBar
        objectName: questions._named("beforeUnloadBar")
        backdropSource: questions.view
        visible: questions.asksLeave && questions.fits(y, height)
        compact: questions.compact
        wraps: questions.wraps
        y: questions.fourth
        anchors.horizontalCenter: parent.horizontalCenter
        iconName: "warning"
        emphasizeDeny: true
        subject: questions.pageHost
        message: qsTr("This page has changes that may not be saved.")
        allowText: qsTr("Leave")
        denyText: qsTr("Stay")
        messageObjectName: questions._named("beforeUnloadMessage")
        allowObjectName: questions._named("beforeUnloadLeaveButton")
        denyObjectName: questions._named("beforeUnloadStayButton")
        onAllowClicked: {
            if (questions.view)
                questions.view.answerBeforeUnload(true)
        }
        onDenyClicked: {
            if (questions.view)
                questions.view.answerBeforeUnload(false)
        }
    }
}
