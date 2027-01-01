#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "RavelWebViewItemInternal.h"
#include "StringUtils.h"
#include "config/ExternalProtocolHandler.h"
#include "model/TabManager.h"
#include "model/UrlDisplayParts.h"

#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/FileFilter.h>
#include <LibWebView/ExternalURLHandler.h>

#include <QFileDialog>
#include <QGuiApplication>
#include <QMimeDatabase>
#include <QMimeType>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <utility>

namespace Ravel {

// Questions a page asks: paste confirmation, select drop-downs, and choosing files.

void RavelWebViewItem::clearPageDialog()
{
    if (!m_pageDialog.isEmpty()) {
        m_pageDialog.clear();
        emit pageDialogChanged();
    }
}

void RavelWebViewItem::requestPageDialog(QString const& kind, QString const& origin, QString const& message, QString const& value)
{
    bool const show = m_pageDialogCount < 2 && isEligibleForegroundPromptSurface();
    m_pageDialog = { { "kind", kind }, { "origin", strip_url_display_controls(origin) },
        { "message", strip_url_display_controls(message.left(1024)) }, { "value", value.left(1024) } };
    if (!show)
        return answerPageDialog(false, {});
    ++m_pageDialogCount;
    emit pageDialogChanged();
}

void RavelWebViewItem::answerPageDialog(bool accept, QString const& value)
{
    if (m_pageDialog.isEmpty())
        return;
    auto const kind = m_pageDialog.value("kind").toString();
    clearPageDialog();
    if (!m_pageView)
        return;
    accept = accept && isEligibleForegroundPromptSurface();
    Optional<Utf16String> response;
    if (accept)
        response = utf16_string_from_qstring(value.left(1024));
    if (kind == "alert")
        m_pageView->alert_closed();
    else if (kind == "confirm")
        m_pageView->confirm_closed(accept);
    else if (kind == "prompt")
        m_pageView->prompt_closed(response);
    else
        m_pageView->date_picker_closed(move(response));
}

void RavelWebViewItem::cancelPageInteractions()
{
    m_middleClick.invalidate();
    m_primarySelectionGesture.invalidate();
    answerPageDialog(false, {});
    closeActiveFileDialog();
    cancelPendingPasteConfirmation(true);
    cancelPendingExternalAppPrompt(true);
    if (selectDropdownOpen())
        dismissSelectDropdown();
    if (m_htmlFullscreen)
        exitHtmlFullscreen();
    resetHiddenCursor();
    setHoveredUrl({});
}

void RavelWebViewItem::answerPasteConfirmation(bool allow)
{
    auto callback = move(m_pendingPasteConfirmationCallback);
    m_pendingPasteConfirmationCallback = nullptr;
    if (m_pasteConfirmationPending) {
        m_pasteConfirmationPending = false;
        emit pasteConfirmationChanged();
    }
    if (callback)
        callback(allow && isVisible() && !m_pipHosted && !m_crashed);
}

void RavelWebViewItem::cancelPendingPasteConfirmation(bool answerDeny)
{
    auto callback = move(m_pendingPasteConfirmationCallback);
    m_pendingPasteConfirmationCallback = nullptr;
    if (m_pasteConfirmationPending) {
        m_pasteConfirmationPending = false;
        emit pasteConfirmationChanged();
    }
    if (answerDeny && callback)
        callback(false);
}

void RavelWebViewItem::handleExternalUrlConfirmationRequest(
    URL::URL const& url,
    URL::Origin const& initiatorOrigin,
    WebView::ExternalURLHandler const& handler,
    Function<void(bool)> onComplete)
{
    QString const serializedUrl = qstring_from_ak_string(url.serialize());
    QString const scheme = ExternalProtocolHandler::extractScheme(serializedUrl);
    auto const info = ExternalProtocolHandler::handlerInfoFromEngineHandler(handler, scheme);
    handleExternalUrlConfirmationInternal(
        serializedUrl,
        qstring_from_ak_string(initiatorOrigin.serialize()),
        info.appName,
        info.handlerId,
        move(onComplete),
        &handler);
}

#ifdef RAVEL_UNIT_TESTS
void RavelWebViewItem::handleExternalUrlConfirmationRequestForTesting(
    URL::URL const& url,
    URL::Origin const& initiatorOrigin,
    WebView::ExternalURLHandler const& handler,
    Function<void(bool)> onComplete)
{
    handleExternalUrlConfirmationRequest(url, initiatorOrigin, handler, move(onComplete));
}
#endif

bool RavelWebViewItem::isEligibleForegroundPromptSurface() const
{
    if (m_agentLive || recentAutomationInput() || !RavelWebViewItemInternal::isForegroundPage(*this))
        return false;
    auto const* tabs = qobject_cast<TabManager const*>(ExternalProtocolHandler::instance()->tabManager());
    return !tabs || !tabs->isTabAgentDriven(m_tabId);
}

bool RavelWebViewItemInternal::isForegroundPage(RavelWebViewItem const& view)
{
    if (!view.isVisible() || view.crashed() || view.pipHosted())
        return false;
    // FIX-04 (L4-51): Require an attached, visible, non-minimized window that IS the actual
    // foreground focusWindow() (QWindow::isActive() is true for BOTH a main window and its
    // transient-parent Mini Ravel child). Preserves visible Split View panes in the focus window.
    auto const* win = view.window();
    if (!win || !win->isVisible() || win->visibility() == QWindow::Minimized || !win->isActive())
        return false;
    if (QGuiApplication::focusWindow() != win)
        return false;
    if (QObject const* tm = ExternalProtocolHandler::instance()->tabManager()) {
        QString const activeWs = tm->property("activeWorkspaceId").toString().trimmed();
        QString const myWs = view.workspaceId().trimmed();
        bool const isMiniRavelWindow = win->property("peekWindow").toBool()
            || win->objectName().contains(QStringLiteral("peek"), Qt::CaseInsensitive);
        if (!isMiniRavelWindow && !activeWs.isEmpty() && !myWs.isEmpty() && myWs != activeWs)
            return false;
    }
    return true;
}

void RavelWebViewItem::handleExternalUrlConfirmationInternal(
    QString const& targetUrl,
    QString const& rawOrigin,
    QString const& appName,
    QString const& handlerId,
    Function<void(bool)> onComplete,
    WebView::ExternalURLHandler const* engineHandler)
{
    // FIX-04 (L4-51): Reject background, minimized, crashed, or inactive-Space external app
    // launch requests before checking Always Allow so hidden tabs can never silently launch apps.
    if (!isEligibleForegroundPromptSurface() || !ExternalProtocolHandler::isAllowedExternalUrl(targetUrl)) {
        if (onComplete)
            onComplete(false);
        return;
    }

    QString const scheme = ExternalProtocolHandler::extractScheme(targetUrl);
    QString const originKey = ExternalProtocolHandler::normalizeOriginKey(rawOrigin);
    QString const cleanHandlerId = handlerId.trimmed();
    bool const isPrivate = isPageViewPrivate();
    QString const spaceId = m_workspaceId.trimmed();
    bool const isMailto = (scheme == QStringLiteral("mailto"));

    // FIX-04 (L4-01): mailto: MUST have a verified non-opaque origin (reject serialized "null"
    // / opaque origins instead of normalizing them to "This page").
    if (isMailto && originKey.isEmpty()) {
        if (onComplete)
            onComplete(false);
        return;
    }

    // FIX-04 (L4-01): mailto: ALWAYS requires explicit user confirmation (never auto-launched).
    if (!isMailto && !originKey.isEmpty() && !cleanHandlerId.isEmpty()
        && ExternalProtocolHandler::instance()->isAlwaysAllowed(originKey, scheme, cleanHandlerId, isPrivate, spaceId)) {
        if (onComplete)
            onComplete(true);
        return;
    }

    cancelPendingExternalAppPrompt(true);
    m_pendingExternalUrlCallback = move(onComplete);
    m_pendingExternalUrlEngineHandler = engineHandler;
    m_pendingExternalUrlTarget = targetUrl;
    m_externalAppPromptOrigin = originKey;
    m_externalAppPromptSite = ExternalProtocolHandler::displayOriginForPrompt(originKey);
    m_externalAppPromptAppName = ExternalProtocolHandler::sanitizeDisplayName(appName, scheme);
    m_externalAppPromptScheme = scheme;
    m_externalAppPromptHandlerId = cleanHandlerId;
    m_externalAppPromptSpaceId = spaceId;
    m_externalAppPromptIsPrivate = isPrivate;
    // Private Spaces fail closed when Space ID is unknown; opaque origins and mailto: cannot be remembered.
    m_externalAppPromptCanAlwaysAllow = !isMailto
        && !originKey.isEmpty()
        && !cleanHandlerId.isEmpty()
        && (!isPrivate || !spaceId.isEmpty());
    m_externalAppPromptNavGen = m_navigationGeneration;
    m_externalAppPromptPending = true;
    emit externalAppPromptChanged();
}

void RavelWebViewItem::answerExternalAppPrompt(bool allow, bool alwaysAllow)
{
    auto callback = move(m_pendingExternalUrlCallback);
    m_pendingExternalUrlCallback = nullptr;
    WebView::ExternalURLHandler const* engineHandler = std::exchange(m_pendingExternalUrlEngineHandler, nullptr);
    QString const targetUrl = std::exchange(m_pendingExternalUrlTarget, QString());
    QString const origin = std::exchange(m_externalAppPromptOrigin, QString());
    QString const scheme = std::exchange(m_externalAppPromptScheme, QString());
    QString const handlerId = std::exchange(m_externalAppPromptHandlerId, QString());
    QString const snapSpaceId = std::exchange(m_externalAppPromptSpaceId, QString());
    bool const snapPrivate = std::exchange(m_externalAppPromptIsPrivate, false);
    bool const canRemember = std::exchange(m_externalAppPromptCanAlwaysAllow, false);
    quint64 const snapNavGen = std::exchange(m_externalAppPromptNavGen, 0);
    m_externalAppPromptSite.clear();
    m_externalAppPromptAppName.clear();
    if (m_externalAppPromptPending) {
        m_externalAppPromptPending = false;
        emit externalAppPromptChanged();
    }

    // Re-validate foreground eligibility and scope before persisting or launching: reject if the
    // view became hidden/crashed, inactive, changed Space, crossed a private/normal boundary, or navigated.
    bool const scopeMatches = isEligibleForegroundPromptSurface()
        && (m_workspaceId.trimmed() == snapSpaceId)
        && (isPageViewPrivate() == snapPrivate)
        && (m_navigationGeneration == snapNavGen);
    bool const effectiveAllow = allow && scopeMatches;
    if (effectiveAllow && alwaysAllow && canRemember && !origin.isEmpty() && !scheme.isEmpty() && !handlerId.isEmpty()) {
        ExternalProtocolHandler::instance()->setAlwaysAllowed(
            origin, scheme, handlerId, snapPrivate, snapSpaceId, true);
    }
    // Single-confirmation handoff for Ladybird's Prompt path on mailto:: mark this exact
    // handler+URL as already confirmed so the synchronous handler->launch() immediately
    // following callback(true) launches once without double-prompting.
    if (effectiveAllow && scheme == QStringLiteral("mailto") && engineHandler && !targetUrl.isEmpty()) {
        ExternalProtocolHandler::grantSingleUseMailtoConfirmation(engineHandler, targetUrl);
    }
    if (callback)
        callback(effectiveAllow);
}

void RavelWebViewItem::cancelPendingExternalAppPrompt(bool answerDeny)
{
    auto callback = move(m_pendingExternalUrlCallback);
    m_pendingExternalUrlCallback = nullptr;
    m_pendingExternalUrlEngineHandler = nullptr;
    m_pendingExternalUrlTarget.clear();
    m_externalAppPromptOrigin.clear();
    m_externalAppPromptSite.clear();
    m_externalAppPromptAppName.clear();
    m_externalAppPromptScheme.clear();
    m_externalAppPromptHandlerId.clear();
    m_externalAppPromptSpaceId.clear();
    m_externalAppPromptIsPrivate = false;
    m_externalAppPromptCanAlwaysAllow = false;
    m_externalAppPromptNavGen = 0;
    if (m_externalAppPromptPending) {
        m_externalAppPromptPending = false;
        emit externalAppPromptChanged();
    }
    if (answerDeny && callback)
        callback(false);
}

void RavelWebViewItem::requestExternalAppConfirmation(
    QString const& targetUrl,
    QString const& initiatorOrigin,
    QString const& appName,
    QString const& handlerId,
    std::function<void(bool)> onComplete)
{
    if (!onComplete) {
        handleExternalUrlConfirmationInternal(targetUrl, initiatorOrigin, appName, handlerId, {});
        return;
    }
    auto holder = std::make_shared<std::function<void(bool)>>(std::move(onComplete));
    handleExternalUrlConfirmationInternal(
        targetUrl,
        initiatorOrigin,
        appName,
        handlerId,
        Function<void(bool)>([holder = std::move(holder)](bool allow) {
            if (holder && *holder)
                (*holder)(allow);
        }));
}

#ifdef RAVEL_UNIT_TESTS
void RavelWebViewItem::requestExternalAppConfirmationForTesting(
    QString const& targetUrl,
    QString const& initiatorOrigin,
    QString const& appName,
    QString const& handlerId,
    std::function<void(bool)> onComplete)
{
    requestExternalAppConfirmation(targetUrl, initiatorOrigin, appName, handlerId, std::move(onComplete));
}
#endif

void RavelWebViewItem::scheduleAdoptedExternalUrlDelivery(
    std::function<void()> deliverRequest,
    std::function<void()> denyRequest,
    QString const& expectedSpaceId,
    bool expectedPrivate,
    QPointer<RavelWebViewItem> sourceView,
    bool hadSourceView,
    quint64 expectedSourceNavGen,
    std::shared_ptr<std::atomic<quint64>> stagingGenTracker,
    quint64 expectedStagingGen)
{
    QPointer<RavelWebViewItem> safeThis(this);
    RavelPageView* const snapPagePtr = m_pageView.ptr();
    QString const snapSpaceId = m_workspaceId.trimmed();
    bool const snapPrivate = isPageViewPrivate();
    quint64 const snapNavGen = m_navigationGeneration;
    QString const cleanExpectedSpace = expectedSpaceId.trimmed();
    auto deliverHolder = std::make_shared<std::function<void()>>(std::move(deliverRequest));
    auto denyHolder = std::make_shared<std::function<void()>>(std::move(denyRequest));

    QTimer::singleShot(0, this,
        [safeThis, deliverHolder, denyHolder, cleanExpectedSpace, expectedPrivate,
            sourceView, hadSourceView, expectedSourceNavGen,
            stagingGenTracker, expectedStagingGen,
            snapPagePtr, snapSpaceId, snapPrivate, snapNavGen]() {
            auto deny = [&]() {
                if (denyHolder && *denyHolder)
                    (*denyHolder)();
            };
            if (!safeThis) {
                deny();
                return;
            }
            // Re-validate receiver Space, privacy, page pointer, navigation generation,
            // staged-document generation, and opener view/generation BEFORE any permission
            // lookup or automatic approval.
            QString const curSpaceId = safeThis->m_workspaceId.trimmed();
            bool const curPrivate = safeThis->isPageViewPrivate();
            bool const spaceMatches = (curSpaceId == snapSpaceId)
                && (cleanExpectedSpace.isEmpty() || curSpaceId == cleanExpectedSpace);
            bool const receiverMatches = (safeThis->m_pageView.ptr() == snapPagePtr)
                && !safeThis->crashed()
                && (curPrivate == snapPrivate)
                && (curPrivate == expectedPrivate)
                && (safeThis->m_navigationGeneration == snapNavGen);
            bool const stagedDocMatches = !stagingGenTracker
                || (stagingGenTracker->load() == expectedStagingGen);
            bool const openerMatches = !hadSourceView
                || (sourceView != nullptr
                    && !sourceView->crashed()
                    && sourceView->navigationGeneration() == expectedSourceNavGen
                    && (cleanExpectedSpace.isEmpty() || sourceView->workspaceId().trimmed() == cleanExpectedSpace)
                    && sourceView->isPageViewPrivate() == expectedPrivate);
            if (!spaceMatches || !receiverMatches || !stagedDocMatches || !openerMatches) {
                deny();
                return;
            }
            if (deliverHolder && *deliverHolder)
                (*deliverHolder)();
        });
}

void RavelWebViewItem::showSelectDropdown(u64 requestId, QVariantMap request)
{
    // A new request id is a new box; the same id again is the open box with options script changed.
    bool const refresh = m_selectDropdownRequestId == requestId;
    m_selectDropdownRequestId = requestId;
    m_selectDropdownIsDataList = request.value(QStringLiteral("kind")).toString() == QStringLiteral("datalist");
    request.insert(QStringLiteral("requestId"), QString::number(requestId));
    request.insert(QStringLiteral("refresh"), refresh);
    request.insert(QStringLiteral("serial"), ++m_selectDropdownSerial);
    m_selectDropdown = move(request);
    emit selectDropdownChanged();
}

void RavelWebViewItem::clearSelectDropdown()
{
    if (!m_selectDropdownRequestId.has_value() && m_selectDropdown.isEmpty())
        return;
    m_selectDropdownRequestId.reset();
    m_selectDropdown.clear();
    emit selectDropdownChanged();
}

void RavelWebViewItem::chooseSelectDropdownItem(int itemId)
{
    if (!m_selectDropdownRequestId.has_value())
        return;
    m_selectDropdownLastAnchor = QRectF(
        m_selectDropdown.value(QStringLiteral("x")).toDouble(),
        m_selectDropdown.value(QStringLiteral("y")).toDouble(),
        m_selectDropdown.value(QStringLiteral("width")).toDouble(),
        m_selectDropdown.value(QStringLiteral("height")).toDouble());
    // Only the press being delivered right now can be the one that closed the box. An <input list>
    // keeps its clicks: one in the input while its suggestions show moves the caret.
    if (itemId < 0 && !m_selectDropdownIsDataList) {
        m_selectDropdownJustDismissed = true;
        QTimer::singleShot(0, this, [this]() { m_selectDropdownJustDismissed = false; });
    }
    clearSelectDropdown();
    if (!m_pageView)
        return;
    Optional<u32> choice;
    if (itemId >= 0)
        choice = static_cast<u32>(itemId);
    m_pageView->select_dropdown_closed(choice);
}

QStringList RavelWebViewItem::buildFilePickerNameFilters(Web::HTML::FileFilter const& acceptedFileTypes)
{
    QStringList individualFilters;
    QStringList combinedGlobs;
    QMimeDatabase mimeDb;

    auto appendGlobs = [&](QStringList const& globs) {
        for (QString const& g : globs) {
            if (!g.isEmpty() && !combinedGlobs.contains(g))
                combinedGlobs.append(g);
        }
    };

    for (auto const& filter : acceptedFileTypes.filters) {
        filter.visit(
            [&](Web::HTML::FileFilter::FileType fileType) {
                switch (fileType) {
                case Web::HTML::FileFilter::FileType::Audio: {
                    QStringList const globs = {
                        QStringLiteral("*.mp3"), QStringLiteral("*.wav"), QStringLiteral("*.ogg"),
                        QStringLiteral("*.flac"), QStringLiteral("*.m4a"), QStringLiteral("*.aac"),
                        QStringLiteral("*.opus"), QStringLiteral("*.webm")
                    };
                    appendGlobs(globs);
                    individualFilters.append(QStringLiteral("Audio Files (%1)").arg(globs.join(QLatin1Char(' '))));
                    break;
                }
                case Web::HTML::FileFilter::FileType::Image: {
                    QStringList const globs = {
                        QStringLiteral("*.png"), QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"),
                        QStringLiteral("*.gif"), QStringLiteral("*.webp"), QStringLiteral("*.svg"),
                        QStringLiteral("*.bmp"), QStringLiteral("*.avif"), QStringLiteral("*.ico")
                    };
                    appendGlobs(globs);
                    individualFilters.append(QStringLiteral("Image Files (%1)").arg(globs.join(QLatin1Char(' '))));
                    break;
                }
                case Web::HTML::FileFilter::FileType::Video: {
                    QStringList const globs = {
                        QStringLiteral("*.mp4"), QStringLiteral("*.webm"), QStringLiteral("*.mkv"),
                        QStringLiteral("*.mov"), QStringLiteral("*.avi"), QStringLiteral("*.ogv"),
                        QStringLiteral("*.m4v")
                    };
                    appendGlobs(globs);
                    individualFilters.append(QStringLiteral("Video Files (%1)").arg(globs.join(QLatin1Char(' '))));
                    break;
                }
                }
            },
            [&](Web::HTML::FileFilter::MimeType const& mime) {
                QString const mimeName = qstring_from_ak_string(mime.value.to_utf8()).trimmed();
                QMimeType const mt = mimeDb.mimeTypeForName(mimeName);
                if (mt.isValid()) {
                    appendGlobs(mt.globPatterns());
                    if (!mt.filterString().isEmpty())
                        individualFilters.append(mt.filterString());
                }
            },
            [&](Web::HTML::FileFilter::Extension const& ext) {
                if (ext.value.length_in_code_units() > 17)
                    return;
                QString cleaned = qstring_from_ak_string(ext.value.to_utf8());
                if (cleaned.startsWith(QLatin1Char('.')))
                    cleaned.remove(0, 1);
                static QRegularExpression const validExtension(QStringLiteral("\\A[A-Za-z0-9_+-]{1,16}\\z"));
                if (validExtension.match(cleaned).hasMatch()) {
                    QString const glob = QStringLiteral("*.%1").arg(cleaned);
                    appendGlobs({ glob });
                    individualFilters.append(QStringLiteral("%1 Files (%2)").arg(cleaned.toUpper(), glob));
                }
            });
    }

    individualFilters.removeDuplicates();
    QStringList result;
    if (individualFilters.size() > 1 && !combinedGlobs.isEmpty())
        result.append(QStringLiteral("Supported files (%1)").arg(combinedGlobs.join(QLatin1Char(' '))));
    result.append(individualFilters);
    result.append(QStringLiteral("All files (*)"));
    result.removeDuplicates();
    return result;
}

void RavelWebViewItem::setFilePickerOverrideForTesting(QStringList const& paths)
{
    m_filePickerOverrideForTesting = paths;
}

void RavelWebViewItem::clearFilePickerOverrideForTesting()
{
    m_filePickerOverrideForTesting.reset();
}

quint64 RavelWebViewItem::armAgentFilePicker(
    QVector<ApprovedUploadFile> const& approvedFiles,
    quint64 expectedNavGen,
    QString const& expectedHost,
    int timeoutMs,
    std::function<void(ArmedFilePickerResult const&)> onConsumed,
    std::function<void(AgentFilePickerDisarmReason)> onDisarmed)
{
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Cancelled);
    quint64 const token = m_nextAgentFilePickerToken++;
    if (m_nextAgentFilePickerToken == 0)
        m_nextAgentFilePickerToken = 1;
    ArmedAgentFilePicker armed;
    armed.token = token;
    armed.files = approvedFiles;
    armed.expectedNavGen = expectedNavGen;
    armed.expectedHost = expectedHost.trimmed().toLower();
    armed.origin = normalizedOriginKey(m_url);
    armed.age.start();
    armed.onConsumed = std::move(onConsumed);
    armed.onDisarmed = std::move(onDisarmed);
    m_armedAgentFilePicker = std::move(armed);
    m_armedAgentFilePickerTimer.start(std::clamp(timeoutMs, 100, 500));
    return token;
}

void RavelWebViewItem::disarmAgentFilePicker(quint64 token, AgentFilePickerDisarmReason reason)
{
    if (!m_armedAgentFilePicker.has_value()) {
        // Invalidate delivery already queued by the engine, including on client disconnect.
        if (!token || token + 1 == m_nextAgentFilePickerToken)
            ++m_nextAgentFilePickerToken;
        return;
    }
    if (token != 0 && m_armedAgentFilePicker->token != token)
        return;
    auto onDisarmed = std::move(m_armedAgentFilePicker->onDisarmed);
    m_armedAgentFilePickerTimer.stop();
    m_armedAgentFilePicker.reset();
    if (reason != AgentFilePickerDisarmReason::Cancelled && onDisarmed)
        onDisarmed(reason);
}

void RavelWebViewItem::closeActiveFileDialog()
{
    if (!m_activeFileDialog)
        return;
    QFileDialog* dlg = m_activeFileDialog.data();
    m_activeFileDialog = nullptr;
    dlg->close();
    dlg->deleteLater();
}

} // namespace Ravel
