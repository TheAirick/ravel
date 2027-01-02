#include "RavelWebViewItem.h"

#include "ContentBlockerBridge.h"
#include "CrashDiagnostics.h"
#include "PageExtractScripts.h"
#include "RavelPageView.h"
#include "RavelWebApplication.h"
#include "RavelWebViewItemInternal.h"
#include "StringUtils.h"
#include "WaylandGpu.h"
#include "WaylandPageSurface.h"
#include "automation/NetworkRequestDecision.h"
#include "config/RavelConfig.h"
#include "engine/PrivateSessionOwner.h"
#include "credentials/CredentialMatcher.h"
#include "lifecycle/DiscardBridge.h"
#include "model/DownloadGuard.h"
#include "model/UrlDisplayParts.h"
#include "vim/VimHintController.h"

#include <AK/ByteString.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Cursor.h>
#include <LibIPC/File.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebCommon/HTML/FileFilter.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/HTML/SelectItem.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/ViewImplementation.h>

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QFileDialog>
#include <QInputMethod>
#include <QMimeDatabase>
#include <QMimeType>
#include <QPainter>
#include <QPointer>
#include <QQuickWindow>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <iostream>

namespace Ravel {

// Starting an engine page and listening to it, and handing a live page over to another view.

using namespace RavelWebViewItemInternal;

namespace RavelWebViewItemInternal {

void clearAllPageViewCallbacks(RavelPageView& view)
{
    view.discard_bridge().setOnReadyToDiscard({});
    view.on_ready_to_paint = nullptr;
    view.on_allow_network_request = nullptr;
    view.on_new_web_view = nullptr;
    view.on_activate_tab = nullptr;
    view.on_close = nullptr;
    view.on_url_change = nullptr;
    view.on_title_change = nullptr;
    view.on_load_start = nullptr;
    view.on_loading_state_change = nullptr;
    view.on_load_finish = nullptr;
    view.on_top_level_navigation_commit = nullptr;
    view.on_content_blocking_change = nullptr;
    view.on_favicon_change = nullptr;
    view.on_theme_color_change = nullptr;
    view.on_link_hover = nullptr;
    view.on_link_unhover = nullptr;
    view.on_cursor_change = nullptr;
    view.on_page_background_color_change = nullptr;
    view.on_tab_indicator_change = nullptr;
    view.on_fullscreen_window = nullptr;
    view.on_exit_fullscreen_window = nullptr;
    view.on_script_result = nullptr;
    view.on_console_message = nullptr;
    view.on_web_content_process_change_for_cross_site_navigation = nullptr;
    view.on_web_content_crashed = nullptr;
    view.on_crash_overlay_state_change = nullptr;
    view.on_find_in_page = nullptr;
    view.on_request_paste_confirmation = nullptr;
    view.on_cancel_paste_confirmation = nullptr;
    view.on_request_external_url_confirmation = nullptr;
    view.on_request_before_unload = nullptr;
    view.on_input_method_state_change = nullptr;
    view.on_request_select_dropdown = nullptr;
    view.on_update_select_dropdown = nullptr;
    view.on_close_select_dropdown = nullptr;
    view.on_withdraw_file_picker = nullptr;
    view.on_withdraw_dialog = nullptr;
    view.on_withdraw_date_picker = nullptr;
    view.on_request_alert = nullptr;
    view.on_request_confirm = nullptr;
    view.on_request_prompt = nullptr;
    view.on_request_date_picker = nullptr;
    view.on_request_passkey_choice = nullptr;
    view.on_request_file_picker = nullptr;
    view.on_finish_handling_mouse_event = nullptr;
}

} // namespace RavelWebViewItemInternal

namespace {

bool isBlankAddress(QString const& url)
{
    return url.isEmpty() || url == QStringLiteral("about:blank");
}

WebView::CanonicalTraversable* s_pendingParentTraversable = nullptr;
std::optional<bool> s_pendingParentIsPrivate;
bool s_pendingParentHadUserGesture = false;

}

namespace RavelWebViewItemInternal {

OwnPtr<RavelPageView> s_pendingAdoptedPageView;
std::optional<bool> s_pendingAdoptedIsPrivate;
std::optional<QString> s_pendingAdoptedSpaceId;
std::optional<PendingAdoptedExternalUrlRequest> s_pendingAdoptedExternalUrl;

} // namespace RavelWebViewItemInternal

namespace {

// RAV-192: what a view knows about its page beyond what the page can tell its next view.
struct PageHandover {
    QString url;
    QString title;
    bool titleIsPageAddress { false };
    QString faviconSource;
    QString faviconUrl;
    QColor themeColor;
    QColor backgroundColor;
    QColor edgeFillColor;
    bool hasPageBackgroundColor { false };
    double zoomLevel { 1.0 };
    qreal loadProgress { 0.0 };
    bool isMuted { false };
    bool isAudible { false };
    int pageDialogCount { 0 };
    bool filesSelected { false };
    bool userInteractedSinceLoadStart { false };
    bool committedDocument { false };
    int blockedResourceCount { 0 };
    int blockedSiteCount { 0 };
    bool blockedSitesCapped { false };
    Gfx::IntSize viewport;
};
std::optional<PageHandover> s_pendingHandover;
QPointer<RavelWebViewItem> s_handoverReceiver;

Function<String(RavelWebViewItem*, int, bool, Web::HTML::WebViewHints const&, WebView::CanonicalTraversable&)> s_newWebViewCallback;
// A select's option text as one line of at most kSelectRowTextLimit UTF-16 units. The answer is the
// option's id, so nothing needs the full text, and a page can't make the shell measure or draw a
// megabyte-long label. Line breaks (which datalist values keep) become spaces, so one row can't
// paint over its neighbours.
constexpr qsizetype kSelectRowTextLimit = 512;

QString select_row_text(Utf16String const& value)
{
    auto view = value.utf16_view();
    bool const cut = view.length_in_code_units() > static_cast<size_t>(kSelectRowTextLimit);
    QString text = qstring_from_utf16_view(cut ? view.substring_view(0, static_cast<size_t>(kSelectRowTextLimit - 1)) : view);
    if (cut && !text.isEmpty() && text.back().isHighSurrogate())
        text.chop(1);
    for (QChar& ch : text) {
        char16_t const c = ch.unicode();
        if (c == u'\n' || c == u'\r' || c == u'\t' || c == u'\v' || c == u'\f' || c == 0x2028 || c == 0x2029 || c == 0x85)
            ch = QLatin1Char(' ');
    }
    if (cut)
        text.append(QChar(0x2026));
    return text;
}

QVariantMap select_option_to_variant(Web::HTML::SelectItemOption const& option, bool grouped)
{
    QVariantMap row;
    row.insert(QStringLiteral("type"), QStringLiteral("option"));
    row.insert(QStringLiteral("id"), static_cast<int>(option.id));
    row.insert(QStringLiteral("label"), select_row_text(option.label));
    row.insert(QStringLiteral("value"), select_row_text(option.value));
    row.insert(QStringLiteral("selected"), option.selected);
    row.insert(QStringLiteral("disabled"), option.disabled);
    row.insert(QStringLiteral("grouped"), grouped);
    return row;
}

// The rows of a select's drop-down box for SelectPopup.qml, flat: an option group is a "group"
// heading row followed by its options (grouped: true).
struct SelectDropdownRows {
    QVariantList items;
    bool capped { false };
};

SelectDropdownRows selectDropdownItemsToVariant(Vector<Web::HTML::SelectItem> const& items)
{
    // Bound the work as we flatten. Group headings and options share the same budget.
    constexpr qsizetype maxRows = 2000;
    SelectDropdownRows result;
    auto& rows = result.items;
    for (auto const& item : items) {
        if (rows.size() == maxRows) {
            result.capped = true;
            break;
        }
        item.visit(
            [&](Web::HTML::SelectItemOption const& option) {
                rows.append(select_option_to_variant(option, false));
            },
            [&](Web::HTML::SelectItemOptionGroup const& group) {
                QVariantMap heading;
                heading.insert(QStringLiteral("type"), QStringLiteral("group"));
                heading.insert(QStringLiteral("label"), select_row_text(group.label));
                rows.append(heading);
                for (auto const& option : group.items) {
                    if (rows.size() == maxRows) {
                        result.capped = true;
                        break;
                    }
                    rows.append(select_option_to_variant(option, true));
                }
            },
            [&](Web::HTML::SelectItemSeparator const&) {
                QVariantMap separator;
                separator.insert(QStringLiteral("type"), QStringLiteral("separator"));
                rows.append(separator);
            },
            [&](Web::HTML::DataListSuggestion const& suggestion) {
                QVariantMap row;
                row.insert(QStringLiteral("type"), QStringLiteral("suggestion"));
                row.insert(QStringLiteral("id"), static_cast<int>(suggestion.id));
                row.insert(QStringLiteral("label"), select_row_text(suggestion.label));
                row.insert(QStringLiteral("value"), select_row_text(suggestion.value));
                row.insert(QStringLiteral("highlighted"), suggestion.highlighted);
                rows.append(row);
            });
    }
    return result;
}

}

void RavelWebViewItem::setPendingParentTraversable(
    WebView::CanonicalTraversable* traversable,
    std::optional<bool> parentIsPrivate,
    bool parentHadUserGesture)
{
    s_pendingParentTraversable = traversable;
    s_pendingParentIsPrivate = traversable ? parentIsPrivate : std::nullopt;
    s_pendingParentHadUserGesture = traversable && parentHadUserGesture;
}

void RavelWebViewItem::setNewWebViewCallback(Function<String(RavelWebViewItem* sourceView, int sourceTabId, bool activate, Web::HTML::WebViewHints const& hints, WebView::CanonicalTraversable&)> callback)
{
    s_newWebViewCallback = move(callback);
}

void RavelWebViewItem::setPrivateSession(bool isPrivate)
{
    if (m_privateSession == isPrivate)
        return;
    cancelPendingExternalAppPrompt(true);
    m_privateSession = isPrivate;
    if (hasActiveFocus())
        QGuiApplication::inputMethod()->update(Qt::ImHints | Qt::ImEnabled);
    emit privateSessionChanged();
    if (m_pageView)
        recreatePageView();
}

bool RavelWebViewItem::isPageViewPrivate() const
{
    if (m_pageView)
        return m_pageView->is_private() == WebView::IsPrivate::Yes;
    return m_privateSession;
}

static bool isInCurrentSession(RavelPageView const& page)
{
    return page.is_private() == WebView::IsPrivate::No || WebView::Application::private_session_if_open().ptr() == &page.session();
}

bool RavelWebViewItem::isInReplacedSession() const
{
    return m_pageView && !isInCurrentSession(*m_pageView);
}

void RavelWebViewItem::recreatePageView()
{
    if (!m_pageView)
        return;
    unloadPageView();
    if (!m_deferredLoad)
        ensurePageView();
}

QImage RavelWebViewItem::redactAgentFrames(QImage image) const
{
    if (!m_pageView || !m_pageView->has_traversable())
        return {};
    auto const origin = normalizedOriginKey(m_url);
    for (auto const& frame : m_pageView->traversable().children()) {
        auto const url = qstring_from_ak_string(frame->active_document_url().serialize());
        if (!origin.isEmpty() && normalizedOriginKey(url) == origin && frame->children().is_empty())
            continue;
        // Nested or transformed frames may not have a reliable root-relative viewport.
        // Do not release pixels if the compositor cannot identify their bounds.
        auto const& rect = frame->viewport_rect();
        if (!rect.has_value() || rect->is_empty() || !frame->children().is_empty() || !frameFitsView(image.width(), image.height())) {
            image.fill(Qt::black);
            break;
        }
        QRect const bounds(rect->x().value(), rect->y().value(), rect->width().value(), rect->height().value());
        if (!bounds.intersects(image.rect())) {
            image.fill(Qt::black);
            break;
        }
        image.setDevicePixelRatio(1);
        QPainter painter(&image);
        painter.fillRect(bounds.adjusted(-2, -2, 2, 2), Qt::black);
    }
    return image;
}

bool RavelWebViewItem::frameFitsView(int frameWidth, int frameHeight) const
{
    double const dpr = effectiveDisplayDpr();
    return std::abs(frameWidth - std::lround(width() * dpr)) <= 1
        && std::abs(frameHeight - std::lround(height() * dpr)) <= 1;
}

bool RavelWebViewItem::canHandOverPage() const
{
    return hasLivePage() && !m_beforeUnloadPending && !m_closeBeforeUnloadInFlight && !m_startupNavigationHeld
        && !m_loadHeldForLookup && !m_externalAppPromptPending;
}

bool RavelWebViewItem::handPageOver(RavelWebViewItem& from, std::function<void()> const& makeReceiver)
{
    if (!makeReceiver || !from.canHandOverPage() || s_pendingAdoptedPageView)
        return false;

    from.flushPageMetadata();
    PageHandover state;
    state.url = from.m_url;
    state.title = from.m_title;
    state.titleIsPageAddress = from.m_titleIsPageAddress;
    state.faviconSource = from.m_faviconSource;
    state.faviconUrl = from.m_faviconUrl;
    state.themeColor = from.m_themeColor;
    state.backgroundColor = from.m_backgroundColor;
    state.edgeFillColor = from.m_edgeFillColor;
    state.hasPageBackgroundColor = from.m_hasPageBackgroundColor;
    state.zoomLevel = from.m_zoomLevel;
    state.loadProgress = from.m_loadProgress;
    state.isMuted = from.m_isMuted;
    state.isAudible = from.m_isAudible;
    state.pageDialogCount = from.m_pageDialogCount;
    state.filesSelected = from.m_filesSelected;
    state.userInteractedSinceLoadStart = from.m_userInteractedSinceLoadStart;
    state.committedDocument = from.m_pageView->has_committed_document;
    state.blockedResourceCount = from.m_blockedResourceCount;
    state.blockedSiteCount = from.m_blockedSiteCount;
    state.blockedSitesCapped = from.m_blockedSitesCapped;
    auto const viewport = static_cast<WebView::ViewImplementation const&>(*from.m_pageView).viewport_size();
    state.viewport = { viewport.width().value(), viewport.height().value() };
    bool const isPrivate = from.isPageViewPrivate();

    // Answer an open list first, so the page's other selects keep working.
    if (from.selectDropdownOpen())
        from.dismissSelectDropdown();

    QPointer<RavelWebViewItem> safeFrom(&from);
    OwnPtr<RavelPageView> page;
    from.unloadPageViewInternal(&page);
    if (!page)
        return false;
    s_handoverReceiver = nullptr;
    s_pendingHandover = std::move(state);
    s_pendingAdoptedPageView = move(page);
    s_pendingAdoptedIsPrivate = isPrivate;

    makeReceiver();

    bool const taken = !s_pendingAdoptedPageView;
    if (!taken && safeFrom)
        safeFrom->ensurePageView();
    s_pendingAdoptedPageView.clear();
    s_pendingAdoptedIsPrivate.reset();
    s_pendingHandover.reset();
    QPointer<RavelWebViewItem> receiver = std::exchange(s_handoverReceiver, nullptr);
    if (!receiver || !receiver->m_pageView)
        return taken;
    if (!receiver->isVisible() && !receiver->m_pipHosted && !receiver->m_agentLive)
        receiver->m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
    if (safeFrom)
        DownloadGuard::instance()->movePage(safeFrom, receiver);
    // A page still loading reports loadFinished here once it is done.
    if (receiver && receiver->m_pageView) {
        receiver->m_pendingNavigationUnverified = !receiver->m_pageView->has_committed_document || receiver->m_pageView->is_loading();
        receiver->updateConnectionSecure();
    }
    if (receiver && receiver->m_pageView && receiver->m_pageView->has_committed_document && !receiver->m_pageView->is_loading())
        emit receiver->pageAdopted(receiver->m_url);
    return taken;
}

void RavelWebViewItem::componentComplete()
{
    QQuickItem::componentComplete();
    emit RavelWebViewRegistry::instance()->viewAdded(this);
    if (!m_deferredLoad)
        ensurePageView();
}

static QString boundedPageTitle(Utf16String const& title)
{
    // Limit work before transcoding, including on a long run of controls.
    auto const count = std::min<size_t>(512, title.length_in_code_units());
    QString result;
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        auto const c = title.code_unit_at(i);
        if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0x061c || c == 0x200e || c == 0x200f
            || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
            continue;
        result.append(QChar(c));
    }
    if (!result.isEmpty() && result.back().isHighSurrogate())
        result.chop(1);
    return result;
}

void RavelWebViewItem::queuePageTitle(Utf16String const& title, QString const& address)
{
    m_queuedTitle = boundedPageTitle(title);
    m_queuedTitleIsAddress = !address.isEmpty() && m_queuedTitle == address;
    if (!m_titleTimer.isActive())
        m_titleTimer.start();
}

void RavelWebViewItem::flushPageTitle()
{
    m_titleTimer.stop();
    m_titleIsPageAddress = m_queuedTitleIsAddress;
    if (m_title != m_queuedTitle) {
        m_title = m_queuedTitle;
        emit titleChanged();
    }
}

void RavelWebViewItem::queuePageUrl(QString const& url)
{
    // The empty page left by a refusal has no address. The tab keeps the one it
    // was opened with, for Reload and for the saved session.
    if (m_openRefused && isBlankAddress(url))
        return;
    // An origin change must revoke the old page's authority immediately.
    auto const origin = normalizedOriginKey(url);
    if (origin.isEmpty() || origin != normalizedOriginKey(m_url)) {
        flushPageMetadata();
        applyUrlChange(url);
        return;
    }
    // Invalidate outstanding requests even during a continuous history burst.
    ++m_navigationGeneration;
    m_queuedUrl = url;
    m_urlTimer.start();
}

void RavelWebViewItem::flushPageUrl()
{
    m_urlTimer.stop();
    applyUrlChange(std::exchange(m_queuedUrl, QString()));
}

void RavelWebViewItem::flushPageMetadata()
{
    if (m_urlTimer.isActive())
        flushPageUrl();
    if (m_titleTimer.isActive())
        flushPageTitle();
    if (m_faviconTimer.isActive())
        flushFavicon();
}

bool RavelWebViewItem::applyUrlChange(QString const& serialized)
{
    if (m_url == serialized)
        return false;
    QString const prevUrl = m_url;
    QString const prevOrigin = normalizedOriginKey(m_url);
    QString const nextOrigin = normalizedOriginKey(serialized);
    if (prevOrigin != nextOrigin) {
        m_consoleEntries.clear();
        m_lastConsoleOrigin = nextOrigin;
    }
    ++m_navigationGeneration;
    m_hasRecentCtrlWheel = false;
    m_url = serialized;
    clearFaviconIfCrossSite(prevUrl, serialized);
    updateConnectionSecure();
    emit urlChanged();
    return true;
}

QVariant RavelWebViewItem::inputMethodQuery(Qt::InputMethodQuery query) const
{
    if (query == Qt::ImHints && (m_privateSession || (m_pageView && m_pageView->input_method_state().is_sensitive)))
        return QVariant::fromValue(Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase);
    if (query == Qt::ImEnabled)
        return m_pageView && m_pageView->input_method_state().is_enabled;
    return QQuickItem::inputMethodQuery(query);
}

bool RavelWebViewItem::sharingDisplay() const
{
    return m_pageView && !m_crashed && m_pageView->tab_indicator_visible(WebView::TabIndicator::SharingDisplay);
}

bool RavelWebViewItem::usingCamera() const
{
    return m_pageView && !m_crashed && m_pageView->tab_indicator_visible(WebView::TabIndicator::UsingCamera);
}

bool RavelWebViewItem::usingMicrophone() const
{
    return m_pageView && !m_crashed && m_pageView->tab_indicator_visible(WebView::TabIndicator::UsingMicrophone);
}

bool RavelWebViewItem::usingLocation() const
{
    return m_pageView && !m_crashed && m_pageView->tab_indicator_visible(WebView::TabIndicator::UsingLocation);
}

void RavelWebViewItem::stopScreenSharing()
{
    if (m_pageView)
        m_pageView->stop_sharing_display();
}

void RavelWebViewItem::ensurePageView()
{
    if (m_pageView || !WebView::Application::is_initialized())
        return;

    auto const owner = m_privateSession ? PrivateSessionOwner::claim(m_workspaceId) : nullptr;
    if (m_privateSession && !owner)
        return;
    bool const darkMode = RavelConfig::instance()->darkMode();
    QColor const accentColor = RavelConfig::instance()->accent();
    auto const scheme = darkMode
        ? Web::CSS::PreferredColorScheme::Dark
        : Web::CSS::PreferredColorScheme::Light;
    RavelWebApplication::the().set_preferred_color_scheme(scheme);
    if (auto* cfg = RavelConfig::instance())
        RavelWebApplication::the().sync_preferred_motion(cfg->reducesMotion());

    auto theme_or_error = RavelWebApplication::load_system_theme(darkMode, accentColor);
    if (theme_or_error.is_error()) {
        std::cerr << "ravel-shell: failed to load default Ladybird system theme: "
                  << theme_or_error.error().string_literal().characters_without_null_termination() << '\n';
        return;
    }

    m_qtDmaBufEnabled = is_qt_dmabuf_enabled_for_platform() && !m_qtDmaBufFailed;
    if (!m_qtDmaBufEnabled)
        initWaylandPageSurface();
    updateUsesWaylandSubsurface();
    bool const canUseGpuDmaBuf = m_qtDmaBufEnabled || (m_pageSurface && !m_waylandSurfaceFailed && !m_overlayCovered);
    bool const preferCpuMemory = !canUseGpuDmaBuf;

    double const dpr = effectiveDisplayDpr();
    // A handed-over page keeps its size until this view has one, so it isn't laid out twice.
    bool const handedOver = s_pendingAdoptedPageView && s_pendingHandover.has_value();
    int const default_w = handedOver ? s_pendingHandover->viewport.width() : 1280;
    int const default_h = handedOver ? s_pendingHandover->viewport.height() : 720;
    int const init_w = width() >= 2.0 ? static_cast<int>(std::lround(width() * dpr)) : default_w;
    int const init_h = height() >= 2.0 ? static_cast<int>(std::lround(height() * dpr)) : default_h;

    Optional<WebView::CanonicalTraversable&> parentTraversable;
    bool adopted = false;
    if (s_pendingAdoptedPageView) {
        bool const adoptedMatchesPrivacy = (!s_pendingAdoptedIsPrivate.has_value()
                                               || *s_pendingAdoptedIsPrivate == m_privateSession)
            && ((s_pendingAdoptedPageView->is_private() == WebView::IsPrivate::Yes) == m_privateSession)
            && isInCurrentSession(*s_pendingAdoptedPageView);
        QString const expectedSpace = s_pendingAdoptedSpaceId.has_value() ? s_pendingAdoptedSpaceId->trimmed() : QString();
        bool const adoptedMatchesSpace = expectedSpace.isEmpty() || m_workspaceId.trimmed() == expectedSpace;
        if (!adoptedMatchesPrivacy || !adoptedMatchesSpace) {
            // Never show a page in the other session or Space. A handed-over one stays pending:
            // handPageOver gives it back to the view it came from.
            if (!handedOver) {
                s_pendingAdoptedPageView.clear();
                s_pendingAdoptedIsPrivate.reset();
                s_pendingAdoptedSpaceId.reset();
                if (s_pendingAdoptedExternalUrl.has_value()) {
                    auto pendingExt = std::exchange(s_pendingAdoptedExternalUrl, std::nullopt);
                    if (pendingExt->onComplete)
                        pendingExt->onComplete(false);
                }
            }
            QPointer<RavelWebViewItem> safeThis(this);
            QTimer::singleShot(0, this, [safeThis]() {
                if (safeThis)
                    emit safeThis->closeRequested();
            });
            return;
        }
        m_pageView = s_pendingAdoptedPageView.release_nonnull();
        s_pendingAdoptedIsPrivate.reset();
        s_pendingAdoptedSpaceId.reset();
        m_pageView->attach_owner(*this);
        if (handedOver) {
            s_handoverReceiver = this;
            m_isMuted = s_pendingHandover->isMuted;
            m_zoomLevel = s_pendingHandover->zoomLevel;
            m_zoomCameWithPage = true;
            m_filesSelected = s_pendingHandover->filesSelected;
            m_userInteractedSinceLoadStart = s_pendingHandover->userInteractedSinceLoadStart;
            m_backgroundColor = s_pendingHandover->backgroundColor;
            m_edgeFillColor = s_pendingHandover->edgeFillColor;
            m_hasPageBackgroundColor = s_pendingHandover->hasPageBackgroundColor;
        }
        m_pageView->set_presents_from_cpu_memory(preferCpuMemory);
        m_pageView->update_viewport(Gfx::IntSize(init_w, init_h), dpr);
        m_pageView->set_system_theme(theme_or_error.release_value());
        // A handed-over page stays visible until handPageOver() knows whether its new pane shows it.
        m_pageView->set_system_visibility_state(
            (isVisible() || m_pipHosted || m_agentLive || handedOver)
                ? Web::HTML::VisibilityState::Visible
                : Web::HTML::VisibilityState::Hidden);
        adopted = true;
    } else {
        bool parentHadUserGesture = false;
        if (s_pendingParentTraversable) {
            if (s_pendingParentIsPrivate.has_value() && *s_pendingParentIsPrivate != m_privateSession) {
                // RAV-42 §2.1 rule 3: fail closed if popup opener privacy disagrees with target Space.
                s_pendingParentTraversable = nullptr;
                s_pendingParentIsPrivate.reset();
                s_pendingParentHadUserGesture = false;
                QPointer<RavelWebViewItem> safeThis(this);
                QTimer::singleShot(0, this, [safeThis]() {
                    if (safeThis)
                        emit safeThis->closeRequested();
                });
                return;
            }
            parentTraversable = *s_pendingParentTraversable;
            parentHadUserGesture = s_pendingParentHadUserGesture;
            s_pendingParentTraversable = nullptr;
            s_pendingParentIsPrivate.reset();
            s_pendingParentHadUserGesture = false;
        }

        auto page_view_or_error = RavelPageView::try_create(
            this,
            theme_or_error.release_value(),
            Gfx::IntSize(init_w, init_h),
            dpr,
            m_privateSession ? WebView::IsPrivate::Yes : WebView::IsPrivate::No,
            preferCpuMemory,
            (isVisible() || m_pipHosted || m_agentLive)
                ? Web::HTML::VisibilityState::Visible
                : Web::HTML::VisibilityState::Hidden,
            parentTraversable);
        if (page_view_or_error.is_error()) {
            std::cerr << "ravel-shell: failed to initialize Ladybird page view: "
                      << page_view_or_error.error().string_literal().characters_without_null_termination() << '\n';
            return;
        }
        m_pageView = page_view_or_error.release_value();
        if (parentTraversable.has_value() && parentHadUserGesture)
            m_pageView->allow_next_external_url_from_user_gesture();
    }
    m_pageView->has_committed_document = handedOver
        ? s_pendingHandover->committedDocument
        : (adopted || parentTraversable.has_value());
    m_hasAppliedDisplayMetadata = false;
    m_appliedDisplayId = {};
    m_appliedRefreshRate = DisplayMetadataRegistry::kDefaultRefreshRate;
    m_appliedHdrHeadroom = {};
    m_screenRectsDirty = false;
    m_pageView->set_preferred_color_scheme(scheme);
    m_pageView->update_interface_color_scheme();
    m_lastAppliedDarkMode = darkMode;
    m_lastAppliedAccent = accentColor;
    m_hasAppliedColorScheme = true;
    m_resizeCoalescer.setInitialViewport({ init_w, init_h }, dpr);
    m_resizeCoalescer.setLocked(m_viewportLocked);
    syncDisplayMetadata(/*force=*/true);
    if (isVisible())
        RavelWebApplication::the().set_active_view(m_pageView.ptr());
    syncSystemFocus();

    m_pageView->on_ready_to_paint = [this]() {
        handleFrameReady();
    };

    // Clearing or replacing the page callbacks invalidates pending decisions,
    // including during a close or a handover to a different item.
    m_pageView->on_allow_network_request = [this, binding = std::make_shared<QObject>()](URL::URL const& url, ByteString const& type, Function<void(bool)> decide) {
        if (type == "main_frame"sv) {
            // A refused page leaves an empty one behind. Say so instead of showing nothing.
            decide = [self = QPointer(this), asked = qstring_from_ak_string(url.serialize()), decide = move(decide)](bool allowed) {
                if (self && self->m_pageView && !allowed && isBlankAddress(self->committedUrl())) {
                    self->setOpenRefused(true);
                    if (isBlankAddress(self->m_url))
                        self->applyUrlChange(asked);
                }
                decide(allowed);
                // Later, because whoever listens may change the tab while the engine is still in this call.
                if (self)
                    QMetaObject::invokeMethod(self, [self, asked] { emit self->mainFrameDecided(asked); }, Qt::QueuedConnection);
            };
        }
        if (m_interactiveAgentPage && (type == "image"sv || type == "font"sv || type == "media"sv)) {
            // Every page asks for a site icon. Leaving that out leaves nothing out of the page,
            // so it is no reason to load the page again when a person looks at it.
            if (type != "image"sv || url.serialize_path() != "/favicon.ico"sv)
                m_lacksPageAssets = true;
            return decide(false);
        }
        if (!m_agentNetworkPolicy)
            return decide(!m_interactiveAgentPage);
        // Ladybird supplies the webRequest resource type, without the method or
        // credentials mode. Never infer an asset from timing or a URL suffix.
        bool const asset = type == "stylesheet"sv || type == "script"sv || type == "image"sv || type == "font"sv
            || type == "sub_frame"sv || type == "xmlhttprequest"sv;
        auto const target = qstring_from_ak_string(url.serialize());
        auto policy = m_agentNetworkPolicy;
        bool const committed = m_pageView && m_pageView->has_committed_document && !m_pendingNavigationUnverified && !m_hasTlsOrLoadError;
        QString unused;
        if (asset && !committed && policy(target, AgentRequest::AwaitCommit, unused)) {
            // The parser can request a stylesheet before the UI receives the
            // commit. Hold only those requests, never a navigation. Abandoning
            // the view, a different navigation or a timeout cancels the reply.
            auto* deadline = new QTimer(binding.get());
            deadline->setSingleShot(true);
            auto pending = std::make_shared<Function<void(bool)>>(std::move(decide));
            connect(deadline, &QObject::destroyed, [pending] {
                if (*pending)
                    (*pending)(false);
            });
            connect(deadline, &QTimer::timeout, deadline, &QObject::deleteLater);
            connect(this, &RavelWebViewItem::navigationStarted, deadline, [deadline] {
                deadline->stop();
                deadline->deleteLater();
            });
            connect(this, &RavelWebViewItem::navigationCommitted, deadline, [this, deadline, pending, policy, target] {
                if (!deadline->isActive())
                    return;
                deadline->stop();
                deadline->deleteLater();
                if (m_pendingNavigationUnverified || m_hasTlsOrLoadError)
                    return;
                decideNetworkRequest(deadline->parent(), [policy, target](QString& pendingHost, bool) {
                    return policy(target, AgentRequest::SubresourceRetry, pendingHost);
                }, std::move(*pending));
            });
            deadline->start(15000);
            return;
        }
        auto const kind = type == "main_frame"sv ? AgentRequest::MainFrame
            : asset && committed ? AgentRequest::Subresource : AgentRequest::Network;
        decideNetworkRequest(binding.get(), [policy, target, kind](QString& pendingHost, bool retry) {
            auto const retryKind = kind == AgentRequest::Subresource ? AgentRequest::SubresourceRetry : AgentRequest::NetworkRetry;
            return policy(target, retry ? retryKind : kind, pendingHost);
        }, std::move(decide));
    };
    m_pageView->on_new_web_view = [this](Web::HTML::ActivateTab activate_tab, Web::HTML::WebViewHints hints, WebView::CanonicalTraversable& traversable) -> String {
        if (s_newWebViewCallback)
            return s_newWebViewCallback(this, m_tabId, activate_tab == Web::HTML::ActivateTab::Yes, hints, traversable);
        return {};
    };

    // Only a press delivered to the item may activate a pane. Ignore window.focus().
    m_pageView->on_activate_tab = [] { };

    m_pageView->on_close = [this]() {
        m_closeBeforeUnloadInFlight = false;
        emit closeRequested();
    };

    QPointer<RavelWebViewItem> safeNavThis(this);
    m_navigationListenerId = m_pageView->add_navigation_listener({
        .on_load_start = [safeNavThis](URL::URL const& starting_url) {
            if (!safeNavThis || safeNavThis->m_interceptingNavigationForPeek)
                return;
            if (safeNavThis->m_swallowListenerLoadStartAfterPeekIntercept) {
                safeNavThis->m_swallowListenerLoadStartAfterPeekIntercept = false;
                return;
            }
            if (safeNavThis->maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource::ListenerLoadStart))
                return;
            safeNavThis->blockIfDisallowedAboutWebUi(qstring_from_ak_string(starting_url.serialize()));
        },
        .on_load_finish = [safeNavThis](URL::URL const& finished_url) {
            if (!safeNavThis || safeNavThis->m_interceptingNavigationForPeek)
                return;
            safeNavThis->blockIfDisallowedAboutWebUi(qstring_from_ak_string(finished_url.serialize()));
        },
    });

    m_pageView->on_url_change = [this](URL::URL const& new_url) {
        auto const serialized = qstring_from_ak_string(new_url.serialize());
        if (blockIfDisallowedAboutWebUi(serialized))
            return;
        queuePageUrl(serialized);
    };

    m_pageView->on_title_change = [this](Utf16String const& new_title) {
        noteHangRendererMessage();
        if (m_blockingAboutWebUi || m_openRefused)
            return;
        QString address;
        if (m_pageView && m_pageView->has_traversable()) {
            address = qstring_from_ak_string(m_pageView->url().serialize());
            if (is_blocked_about_webui_url(address, m_pageView->certificate_warning().has_value()))
                return;
        }
        queuePageTitle(new_title, address);
    };

    m_pageView->on_load_start = [this]() {
        releaseSettledLinkNavigationsSoon();
        m_loadStartFollowsPersonInput = recentUserGestureForLinkRouting();
        if (m_interceptingNavigationForPeek)
            return;
        if (m_swallowViewLoadStartAfterPeekIntercept) {
            m_swallowViewLoadStartAfterPeekIntercept = false;
            return;
        }
        if (maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource::ViewLoadStart))
            return;
        flushPageMetadata();
        cancelPageInteractions();
        m_pageDialogCount = 0;
        if (m_crashed || m_unresponsive)
            clearCrashAndHangState();
        // A new document: files chosen on the previous one are gone (or were just submitted).
        m_filesSelected = false;
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
        m_selectDropdownJustDismissed = false;
        m_autofillFocusProbeTimer.stop();
        clearPendingLateAutofillProbe();
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        cancelPendingBeforeUnload(false);
        if (m_editableFieldFocused) {
            m_editableFieldFocused = false;
            emit editableFieldFocusedChanged();
        }
        cancelPendingVimProbe(/*replayKeys=*/false);
        if (VimHintController::instance()->isActiveForView(this))
            VimHintController::instance()->dismiss();
        ++m_navigationGeneration;
        m_lacksPageAssets = false;
        setOpenRefused(false);
        m_agentOnlyEdits = false;
        m_userInteractedSinceLoadStart = false;
        m_lastLinkGestureTimer.invalidate();
        clearPopupGestures();
        m_consoleEntries.clear();
        cancelPendingJsEvaluations();
        if (m_blockedResourceCount != 0 || m_blockedSiteCount != 0 || m_blockedSitesCapped) {
            m_blockedResourceCount = 0;
            m_blockedSiteCount = 0;
            m_blockedSitesCapped = false;
            emit contentBlockingChanged();
        }
        resetHiddenCursor();
        resetFindState();
        setLoadProgress(0.0);
        invalidateConnectionSecure();
        emit navigationStarted();
    };

    m_pageView->on_loading_state_change = [this](bool loading) {
        releaseSettledLinkNavigationsSoon();
        if (m_interceptingNavigationForPeek)
            return;
        if (loading && maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource::LoadingState))
            return;
        bool const wasLoading = isLoading();
        m_isLoading = loading;
        m_startupNavigationHeld = false;
        if (isLoading() != wasLoading)
            emit isLoadingChanged();
        // New cross-site iframe processes appear while a page loads.
        refreshHostingPids();
        setLoadProgress(loading ? 0.0 : 1.0);
        syncHangProbeTimer();
    };

    m_pageView->on_load_finish = [this](URL::URL const& loaded_url) {
        releaseSettledLinkNavigationsSoon();
        if (m_interceptingNavigationForPeek)
            return;
        setStartupNavigationHeld(false);
        if (!m_hangHeardSinceRendererStart && m_hangPingsOutstanding >= 4) {
            // A slow first load finally committed a document: probe it once now.
            m_hangPingsOutstanding = 0;
            m_hangUnansweredSinceMs = -1;
            m_hangLastPingSentMs = -1;
        }
        noteHangRendererMessage();
        auto const serialized = qstring_from_ak_string(loaded_url.serialize());
        if (blockIfDisallowedAboutWebUi(serialized))
            return;
        flushPageMetadata();
        if (m_pageView)
            m_pageView->has_committed_document = true;
        m_pendingNavigationUnverified = false;
        if ((m_openRefused && isBlankAddress(serialized)) || !applyUrlChange(serialized)) {
            clearFaviconIfCrossSite(m_url, serialized);
            updateConnectionSecure();
        }
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        updateWebContentPid();
        setLoadProgress(1.0);
        resetHiddenCursor();
        if (isVisible() || m_pipHosted) {
            if (m_pageView) {
                if (WebView::Application::is_initialized())
                    RavelWebApplication::the().set_active_view(m_pageView.ptr());
                if (!m_hasFrame) {
                    m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
                    presentCurrentFrame(false);
                    update();
                }
            }
            if (auto* win = window(); win && win->isActive()) {
                auto* focused = win->activeFocusItem();
                if (!focused || !focused->isVisible() || !focused->isEnabled())
                    forceActiveFocus(Qt::OtherFocusReason);
            }
            syncSystemFocus();
        }
        emit loadFinished(serialized);
        if (m_pageView && m_pageView->crash_overlay_active())
            scheduleCrashRecoveryRepresent();
        syncHangProbeTimer();
    };

    QPointer<RavelWebViewItem> safeCommitThis(this);
    m_pageView->on_top_level_navigation_commit = [safeCommitThis]() {
        if (!safeCommitThis || !safeCommitThis->m_pageView)
            return;
        safeCommitThis->releaseSettledLinkNavigationsSoon();
        safeCommitThis->dropAnsweredPageClicks();
        QString committed;
        if (safeCommitThis->m_pageView->has_traversable()) {
            committed = qstring_from_ak_string(safeCommitThis->m_pageView->url().serialize());
            if (safeCommitThis->blockIfDisallowedAboutWebUi(committed))
                return;
        }
        safeCommitThis->m_hasRecentCtrlWheel = false;
        safeCommitThis->m_pageView->has_committed_document = true;
        safeCommitThis->m_pendingNavigationUnverified = false;
        // Remember password inputs before a reveal button changes their
        // type to text. The isolated observer never reads their values.
        if (!safeCommitThis->m_privateSession)
            safeCommitThis->evaluateJavaScriptIsolated(QStringLiteral("(() => {" RAVEL_SAFE_DOM_JS
                "__S.state.observe(document); return ''; })()"));
        safeCommitThis->m_zoomCameWithPage = false;
        safeCommitThis->updateConnectionSecure();
        if (!isBlankAddress(committed))
            safeCommitThis->setOpenRefused(false);
        if (!committed.isEmpty())
            emit safeCommitThis->navigationCommitted(committed);
    };

    m_pageView->on_content_blocking_change = [this](WebView::ContentBlockingSnapshot const& snapshot) {
        auto const summary = ContentBlockerBridge::summarizeBlockedSnapshot(snapshot);
        if (m_blockedResourceCount != summary.pairCount
            || m_blockedSiteCount != summary.distinctSiteCount
            || m_blockedSitesCapped != summary.capped) {
            m_blockedResourceCount = summary.pairCount;
            m_blockedSiteCount = summary.distinctSiteCount;
            m_blockedSitesCapped = summary.capped;
            emit contentBlockingChanged();
        }
    };

    m_pageView->on_favicon_change = [this](Optional<Gfx::Bitmap const&> bitmap, Optional<URL::URL const&>) {
        if (bitmap.has_value() && !RavelWebViewItemInternal::isBoundedRawFavicon(*bitmap))
            return;
        queueFavicon(bitmap);
    };

    m_pageView->on_theme_color_change = [this](Gfx::Color color) {
        QColor const next(color.red(), color.green(), color.blue(), color.alpha());
        if (m_themeColor != next) {
            m_themeColor = next;
            emit themeColorChanged();
        }
    };

    m_pageView->on_finish_handling_mouse_event = [this](Web::MouseEvent const& event, Web::EventResult) {
        if (event.type == Web::MouseEvent::Type::MouseDown || event.type == Web::MouseEvent::Type::MouseUp)
            notePageAnswered(event.button, event.type == Web::MouseEvent::Type::MouseUp);
    };

    m_pageView->on_link_hover = [this](URL::URL const& hovered) {
        auto const text = hovered.serialize();
        setHoveredUrl(text.bytes_as_string_view().length() <= 8192
                ? clean_hover_url(qstring_from_ak_string(text)) : QString());
    };

    m_pageView->on_link_unhover = [this]() {
        setHoveredUrl({});
    };

    m_pageView->on_cursor_change = [this](Gfx::Cursor const& cursor) {
        cursor.visit(
            [this](Gfx::StandardCursor standard_cursor) {
                updateCursorFromLadybird(static_cast<int>(standard_cursor));
            },
            [this](Gfx::ImageCursor const&) {
                applyWebCursor(Qt::ArrowCursor);
            });
    };

    m_pageView->on_page_background_color_change = [this](Gfx::Color color) {
        if (color.alpha() > 0) {
            m_backgroundColor = QColor(color.red(), color.green(), color.blue(), 255);
            m_hasPageBackgroundColor = true;
        } else {
            m_hasPageBackgroundColor = false;
        }
        update();
    };

    m_pageView->on_tab_indicator_change = [this](WebView::TabIndicator indicator, bool visible) {
        if (indicator != WebView::TabIndicator::PlayingAudio) {
            emit captureChanged();
            return;
        }
        if (m_isAudible == visible)
            return;
        m_isAudible = visible;
        emit isAudibleChanged();
    };

    QPointer<RavelWebViewItem> safeThis(this);
    m_pageView->on_fullscreen_window = [safeThis]() {
        if (!safeThis || !safeThis->m_pageView)
            return;
        if (!safeThis->isVisible() || safeThis->m_pipHosted) {
            if (safeThis->m_pageView->has_traversable())
                safeThis->m_pageView->deny_fullscreen_window();
            return;
        }
        safeThis->handleEnterHtmlFullscreen();
    };

    m_pageView->on_exit_fullscreen_window = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->handleExitHtmlFullscreenFromWeb();
    };

    m_pageView->on_script_result = [safeThis](WebView::DebuggerValue value) {
        if (!safeThis)
            return;
        struct HangSyncGuard {
            QPointer<RavelWebViewItem> view;
            ~HangSyncGuard()
            {
                if (view)
                    view->syncHangProbeTimer();
            }
        } hangSyncGuard { safeThis };
        // RAV-56 hang probe: any console answer means the page's event loop is running. A
        // document with scripting off (CSP `sandbox`) answers every probe with `undefined`, so
        // this must come before the string check.
        safeThis->m_hangPingsOutstanding = 0;
        safeThis->m_hangUnansweredSinceMs = -1;
        safeThis->m_hangLastPingSentMs = -1;
        safeThis->m_hangLastReplyMs = safeThis->m_hangClock.elapsed();
        safeThis->m_hangWaitUntilMs = -1;
        safeThis->m_hangHeardSinceRendererStart = true;
        safeThis->setUnresponsive(false);
        if (value.type != WebView::DebuggerValueType::String)
            return;
        QString const rawText = qstring_from_ak_string(value.text.to_utf8());
        static QString const kPingPrefix = QStringLiteral("\x1eRAVEL_PING:");
        if (rawText.startsWith(kPingPrefix))
            return;
        if (!safeThis->m_jsEvalInFlight || safeThis->m_jsEvalQueue.empty())
            return;
        static QString const kPrefix = QStringLiteral("\x1eRAVEL_EVAL:");
        if (!rawText.startsWith(kPrefix))
            return;
        qsizetype const sep = rawText.indexOf(QLatin1Char(':'), kPrefix.size());
        if (sep <= kPrefix.size())
            return;
        bool okId = false;
        quint64 const replyId = rawText.mid(kPrefix.size(), sep - kPrefix.size()).toULongLong(&okId);
        // S4: Strictly match replyId against the active in-flight eval; late results from
        // timed-out or cancelled evals are discarded and NEVER misattributed to the next callback!
        if (!okId || replyId == 0 || replyId != safeThis->m_jsEvalInFlightId)
            return;
        QString const payload = rawText.mid(sep + 1);
        safeThis->m_jsEvalTimeoutTimer.stop();
        auto current = std::move(safeThis->m_jsEvalQueue.front());
        safeThis->m_jsEvalQueue.pop_front();
        safeThis->m_jsEvalInFlight = false;
        safeThis->m_jsEvalInFlightId = 0;
        if (current.generation == safeThis->m_jsEvalGeneration && current.callback)
            current.callback(payload);
        if (safeThis)
            safeThis->dispatchNextJsEvaluation();
    };

    m_pageView->on_console_message = [safeThis](WebView::ConsoleOutput output) {
        if (!safeThis)
            return;
        if (!safeThis->m_consoleCaptureAllowed)
            return;
        // Token bucket with a burst of 100 messages. Each millisecond replenishes
        // one credit and each accepted message costs ten.
        constexpr int capacity = 1000;
        constexpr int cost = 10;
        if (!safeThis->m_consoleWindow.isValid()) {
            safeThis->m_consoleWindow.start();
            safeThis->m_consoleCount = capacity;
        }
        auto const elapsed = safeThis->m_consoleWindow.elapsed();
        if (elapsed > 0) {
            safeThis->m_consoleWindow.restart();
            safeThis->m_consoleCount = static_cast<int>(std::min<qint64>(capacity, safeThis->m_consoleCount + elapsed));
        }
        if (safeThis->m_consoleCount < cost)
            return;
        safeThis->m_consoleCount -= cost;
        auto* cfg = RavelConfig::instance();
        if (!cfg || !cfg->automationEnabled()) {
            safeThis->m_consoleEntries.clear();
            return;
        }
        if (safeThis->m_url.isEmpty())
            return;
        if (safeThis->m_consoleOriginValidator && !safeThis->m_consoleOriginValidator(safeThis->m_url))
            return;
        QString const curOrigin = normalizedOriginKey(safeThis->m_url);
        if (curOrigin.isEmpty())
            return;
        if (safeThis->m_lastConsoleOrigin != curOrigin) {
            safeThis->m_consoleEntries.clear();
            safeThis->m_lastConsoleOrigin = curOrigin;
        }
        ConsoleEntry entry;
        entry.origin = curOrigin;
        entry.timestampMs = static_cast<qint64>(output.timestamp.milliseconds_since_epoch());
        output.output.visit(
            [&entry](WebView::ConsoleLog const& log) {
                switch (log.level) {
                case WebView::ConsoleLogLevel::Error:
                case WebView::ConsoleLogLevel::Assert:
                    entry.level = QStringLiteral("error");
                    break;
                case WebView::ConsoleLogLevel::Warn:
                    entry.level = QStringLiteral("warn");
                    break;
                case WebView::ConsoleLogLevel::Info:
                    entry.level = QStringLiteral("info");
                    break;
                case WebView::ConsoleLogLevel::Debug:
                    entry.level = QStringLiteral("debug");
                    break;
                default:
                    entry.level = QStringLiteral("log");
                    break;
                }
                for (auto const& arg : log.arguments) {
                    if (entry.text.size() >= 4096)
                        break;
                    if (!entry.text.isEmpty())
                        entry.text += QLatin1Char(' ');
                    if (arg.is_string()) {
                        AK::StringView bytes = arg.as_string();
                        entry.text += qstring_from_ak_string(bytes.substring_view(0, std::min<size_t>(bytes.length(), 4096)));
                    } else if (!arg.is_array() && !arg.is_object()) {
                        entry.text += qstring_from_ak_string(arg.serialized());
                    } else {
                        entry.text += QStringLiteral("[object]");
                    }
                }
            },
            [&entry](WebView::ConsoleError const& err) {
                entry.level = QStringLiteral("error");
                QString const name = qstring_from_ak_string(err.name);
                QString const msg = qstring_from_ak_string(err.message);
                entry.text = name.isEmpty() ? msg : (name + QStringLiteral(": ") + msg);
            },
            [&entry](WebView::ConsoleTrace const& trace) {
                entry.level = QStringLiteral("trace");
                entry.text = qstring_from_ak_string(trace.label);
            },
            [](WebView::ConsoleGroupEnd const&) {});
        if (entry.level.isEmpty())
            return;
        if (entry.text.size() > 2048)
            entry.text = entry.text.left(2048);
        if (safeThis->m_consoleEntries.size() >= kMaxConsoleEntries)
            safeThis->m_consoleEntries.pop_front();
        safeThis->m_consoleEntries.push_back(std::move(entry));
    };
    if (m_consoleCaptureAllowed)
        enableConsoleCapture();

    m_pageView->on_web_content_process_change_for_cross_site_navigation = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->resetHangProbe();
        safeThis->m_consoleEntries.clear();
        safeThis->m_lastConsoleOrigin.clear();
        ++safeThis->m_navigationGeneration;
        safeThis->updateWebContentPid();
        safeThis->syncHangProbeTimer();
        if (safeThis->m_pageView) {
            bool const visibleNow = safeThis->isVisible() || safeThis->m_pipHosted;
            bool const engineVisible = visibleNow || safeThis->m_agentLive;
            safeThis->m_pageView->set_system_visibility_state(
                engineVisible ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
            if (visibleNow && WebView::Application::is_initialized())
                RavelWebApplication::the().set_active_view(safeThis->m_pageView.ptr());
            safeThis->syncSystemFocus();
            if (visibleNow) {
                safeThis->syncViewportGeometry();
                safeThis->presentCurrentFrame(false);
                safeThis->update();
            }
        }
    };

    m_pageView->on_web_content_crashed = [safeThis](WebView::ViewImplementation::WebContentCrashReason reason) {
        if (!safeThis)
            return;
        QString reasonName;
        switch (reason) {
        case WebView::ViewImplementation::WebContentCrashReason::ProcessCrash:
            reasonName = QStringLiteral("ProcessCrash");
            break;
        case WebView::ViewImplementation::WebContentCrashReason::RejectedIPC:
            reasonName = QStringLiteral("RejectedIPC");
            break;
        case WebView::ViewImplementation::WebContentCrashReason::ExceededMemoryLimit:
            reasonName = QStringLiteral("ExceededMemoryLimit");
            break;
        }
        safeThis->handleWebContentCrashed(reasonName);
    };

    // RAV-56: upstream replaced the crashed renderer and keeps a crash state until the page is
    // reloaded and presents a frame again; QML shows the crash card from it.
    m_pageView->on_crash_overlay_state_change = [safeThis](bool active) {
        if (!safeThis)
            return;
        safeThis->syncCrashStateFromPageView(active);
    };

    m_pageView->on_find_in_page = [safeThis](size_t current_match_index, Optional<size_t> const& total_match_count) {
        if (!safeThis)
            return;
        int nextCount = safeThis->m_findMatchCount;
        if (total_match_count.has_value())
            nextCount = static_cast<int>(std::min<size_t>(*total_match_count, 1'000'000));
        int const nextIndex = nextCount > 0 ? static_cast<int>(std::min<size_t>(current_match_index, 1'000'000)) : -1;
        if (safeThis->m_findMatchCount != nextCount || safeThis->m_findMatchIndex != nextIndex) {
            safeThis->m_findMatchCount = nextCount;
            safeThis->m_findMatchIndex = nextIndex;
            emit safeThis->findInPageChanged();
        }
    };

    m_pageView->on_request_paste_confirmation = [safeThis](Function<void(bool)> on_answer) {
        if (!safeThis || !safeThis->m_pageView || !safeThis->isVisible() || safeThis->m_pipHosted) {
            if (on_answer)
                on_answer(false);
            return;
        }
        safeThis->cancelPendingPasteConfirmation(true);
        safeThis->m_pendingPasteConfirmationCallback = move(on_answer);
        if (!safeThis->m_pasteConfirmationPending) {
            safeThis->m_pasteConfirmationPending = true;
            emit safeThis->pasteConfirmationChanged();
        }
    };

    m_pageView->on_cancel_paste_confirmation = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->cancelPendingPasteConfirmation(false);
    };

    m_pageView->on_request_external_url_confirmation = [safeThis](
                                                           URL::URL const& url,
                                                           URL::Origin const& initiator_origin,
                                                           WebView::ExternalURLHandler const& handler,
                                                           Function<void(bool)> on_complete) {
        if (!safeThis || !safeThis->m_pageView || safeThis->m_pipHosted) {
            if (on_complete)
                on_complete(false);
            return;
        }
        safeThis->handleExternalUrlConfirmationRequest(url, initiator_origin, handler, move(on_complete));
    };

    m_pageView->on_request_before_unload = [safeThis](String const&, Function<void(bool)> on_complete) {
        if (!safeThis || !safeThis->m_pageView) {
            if (on_complete)
                on_complete(true);
            return;
        }
        if (safeThis->m_pipHosted) {
            if (on_complete)
                on_complete(false);
            return;
        }
        if (!safeThis->m_closeBeforeUnloadInFlight) {
            if (safeThis->m_autoAcceptAgentNavigationBeforeUnload) {
                safeThis->m_autoAcceptAgentNavigationBeforeUnload = false;
                safeThis->m_agentNavBeforeUnloadTimer.stop();
                if (on_complete)
                    on_complete(true);
                return;
            }
            if (!safeThis->isVisible()) {
                if (on_complete)
                    on_complete(false);
                return;
            }
        }
        if (safeThis->m_beforeUnloadPending || safeThis->m_pendingBeforeUnloadCallback)
            safeThis->cancelPendingBeforeUnload(true, false, /*notifyDismissed=*/false);
        safeThis->m_pendingBeforeUnloadCallback = move(on_complete);
        safeThis->m_beforeUnloadPending = true;
        emit safeThis->beforeUnloadChanged();
        emit safeThis->beforeUnloadRequested();
    };

    m_pageView->on_input_method_state_change = [safeThis]() {
        if (!safeThis || !safeThis->m_pageView)
            return;
        QGuiApplication::inputMethod()->update(Qt::ImHints | Qt::ImEnabled);
        bool const editableNow = safeThis->m_pageView->input_method_state().is_enabled;
        bool const becameEditable = !safeThis->m_editableFieldFocused && editableNow;
        if (safeThis->m_editableFieldFocused != editableNow) {
            safeThis->m_editableFieldFocused = editableNow;
            emit safeThis->editableFieldFocusedChanged();
        }
        if (becameEditable && safeThis->m_pendingLateAutofillProbe) {
            constexpr qint64 kLateAutofillProbeWindowMs = 250;
            bool const withinWindow = safeThis->m_pendingLateAutofillProbeTimer.isValid()
                && safeThis->m_pendingLateAutofillProbeTimer.elapsed() <= kLateAutofillProbeWindowMs;
            bool const sameGeneration = safeThis->m_pendingLateAutofillProbeGen == safeThis->m_inlineAutofillGeneration
                && safeThis->m_pendingLateAutofillProbeNavGen == safeThis->m_navigationGeneration;
            safeThis->clearPendingLateAutofillProbe();
            auto* cfg = RavelConfig::instance();
            if (withinWindow
                && sameGeneration
                && safeThis->isVisible() && !safeThis->m_pipHosted
                && safeThis->hasActiveFocus()
                && cfg
                && cfg->credentialsEnabled()
                && cfg->credentialsInlinePopup()
                && !safeThis->m_privateSession
                && CredentialMatcher::isOriginEligible(safeThis->m_url)) {
                safeThis->probeAutofillField(false);
            }
        }
    };

    // A <select> drawn as a drop-down box (and an <input list>'s suggestions) asks the browser to
    // show its options. The page keeps that select open, and refuses every other select of the tab,
    // until select_dropdown_closed() answers, so a request must always get an answer.
    auto selectDropdownRequest = [safeThis](WebView::ViewImplementation const& view, Gfx::IntRect select_rect, float item_font_size, Vector<Web::HTML::SelectItem> const& items) {
        // The rect is in the page's device pixels, relative to this item (iframe and scroll offsets
        // already applied by the engine); QML wants item coordinates.
        double const dpr = view.device_pixel_ratio() > 0.0 ? view.device_pixel_ratio() : 1.0;
        QVariantMap request;
        if (!safeThis->isVisible() || safeThis->m_pipHosted || !std::isfinite(item_font_size))
            return request;
        QRectF const field(select_rect.x() / dpr, select_rect.y() / dpr,
            select_rect.width() / dpr, select_rect.height() / dpr);
        auto const bounds = safeThis->boundingRect();
        auto const anchor = field.intersected(bounds);
        if (field.isEmpty() || anchor.isEmpty())
            return request;
        // Preserve the anchor even in a narrow pane. Bound its offscreen
        // extent by SelectPopup's maximum card width. The popup itself is
        // independently clamped to the visible view, including its margins.
        constexpr qreal maximumCardWidth = 480;
        auto const width = std::min(field.width(), std::max(anchor.width(), maximumCardWidth));
        request.insert(QStringLiteral("x"), std::max(field.x(), anchor.right() - width));
        request.insert(QStringLiteral("y"), anchor.y());
        request.insert(QStringLiteral("width"), width);
        request.insert(QStringLiteral("height"), anchor.height());
        request.insert(QStringLiteral("fontSize"), std::clamp(item_font_size, 8.f, 48.f));
        auto rows = selectDropdownItemsToVariant(items);
        request.insert(QStringLiteral("items"), std::move(rows.items));
        request.insert(QStringLiteral("capped"), rows.capped);
        bool const isDataList = !items.is_empty() && items.first().has<Web::HTML::DataListSuggestion>();
        request.insert(QStringLiteral("kind"), isDataList ? QStringLiteral("datalist") : QStringLiteral("select"));
        return request;
    };
    m_pageView->on_request_select_dropdown = [safeThis, selectDropdownRequest](Gfx::IntRect select_rect, float item_font_size, Vector<Web::HTML::SelectItem> items) {
        if (!safeThis || !safeThis->m_pageView)
            return;
        auto request = selectDropdownRequest(*safeThis->m_pageView, select_rect, item_font_size, items);
        if (request.isEmpty()) {
            safeThis->clearSelectDropdown();
            safeThis->m_pageView->select_dropdown_closed({});
            return;
        }
        safeThis->showSelectDropdown(++safeThis->m_lastSelectDropdownRequestId, std::move(request));
    };

    // Script changed the options while the box is open. A box that was already answered stays closed.
    m_pageView->on_update_select_dropdown = [safeThis, selectDropdownRequest](Gfx::IntRect select_rect, float item_font_size, Vector<Web::HTML::SelectItem> items) {
        if (!safeThis || !safeThis->m_pageView || !safeThis->m_selectDropdownRequestId.has_value())
            return;
        auto request = selectDropdownRequest(*safeThis->m_pageView, select_rect, item_font_size, items);
        if (request.isEmpty()) {
            safeThis->clearSelectDropdown();
            safeThis->m_pageView->select_dropdown_closed({});
            return;
        }
        safeThis->showSelectDropdown(*safeThis->m_selectDropdownRequestId, std::move(request));
    };

    // The page closed the box itself (the select went away, the page navigated, script blurred it).
    m_pageView->on_close_select_dropdown = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->clearSelectDropdown();
    };

    auto dialogText = [](Utf16String const& value) {
        return qstring_from_utf16_view(value.utf16_view().substring_view(0, std::min<size_t>(1024, value.length_in_code_units())));
    };
    m_pageView->on_request_alert = [this, dialogText](auto const& origin, auto const& message) {
        requestPageDialog("alert", qstring_from_ak_string(origin.serialize()), dialogText(message));
    };
    m_pageView->on_request_confirm = [this, dialogText](auto const& origin, auto const& message) {
        requestPageDialog("confirm", qstring_from_ak_string(origin.serialize()), dialogText(message));
    };
    m_pageView->on_request_prompt = [this, dialogText](auto const& origin, auto const& message, auto const& initial) {
        requestPageDialog("prompt", qstring_from_ak_string(origin.serialize()), dialogText(message), dialogText(initial));
    };
    m_pageView->on_request_date_picker = [this, dialogText](auto const& type, auto const& value, auto const&, auto const&) {
        requestPageDialog("date", canonical_origin_key(m_url), tr("Enter a %1").arg(dialogText(type)), dialogText(value));
    };
    m_pageView->on_withdraw_dialog = [this] { clearPageDialog(); };
    m_pageView->on_withdraw_date_picker = [this] { clearPageDialog(); };
    m_pageView->on_request_passkey_choice = [](auto, auto const&, auto const&, auto onChoice) { onChoice({}); };
    m_pageView->on_withdraw_file_picker = [this] { closeActiveFileDialog(); };
    m_pageView->on_request_file_picker = [safeThis](Web::HTML::FileFilter const& accepted_file_types, Web::HTML::AllowMultipleFiles allow_multiple) {
        if (!safeThis || !safeThis->m_pageView)
            return;

        if (safeThis->m_pipHosted) {
            safeThis->m_pageView->file_picker_closed({});
            return;
        }
        auto deliverPaths = [safeThis, allow_multiple](QStringList const& rawPaths) {
            if (!safeThis || !safeThis->m_pageView)
                return;
            Vector<Web::HTML::SelectedFile> selected;
            qsizetype const limit = (allow_multiple == Web::HTML::AllowMultipleFiles::Yes)
                ? rawPaths.size()
                : std::min<qsizetype>(rawPaths.size(), 1);
            for (qsizetype i = 0; i < limit; ++i) {
                QByteArray const encoded = QFile::encodeName(rawPaths.at(i));
                if (encoded.isEmpty())
                    continue;
                auto created = WebView::create_selected_file(ByteString(encoded.constData(), static_cast<size_t>(encoded.size())));
                if (!created.is_error())
                    selected.append(created.release_value());
            }
            // RAV-48: an automatic unload can't restore chosen files, so it waits until the page
            // is left (DiscardBlocker::FileSelected).
            if (!selected.is_empty())
                safeThis->m_filesSelected = true;
            safeThis->m_pageView->file_picker_closed(move(selected));
        };

        if (safeThis->m_armedAgentFilePicker.has_value()) {
            ArmedAgentFilePicker armed = std::move(*safeThis->m_armedAgentFilePicker);
            safeThis->m_armedAgentFilePicker.reset();
            safeThis->m_armedAgentFilePickerTimer.stop();

            // Must-fix 1: Bind consumption strictly to the armed navigation generation and host.
            QUrl const curParsedUrl(safeThis->m_url, QUrl::TolerantMode);
            QString const curHost = curParsedUrl.host().trimmed().toLower();
            if (safeThis->m_navigationGeneration != armed.expectedNavGen
                || armed.age.elapsed() > 500 || armed.origin.isEmpty()
                || armed.origin != normalizedOriginKey(safeThis->m_url)
                || !safeThis->m_agentNetworkPolicy
                || armed.expectedHost.isEmpty()
                || curHost != armed.expectedHost) {
                QTimer::singleShot(0, safeThis, [safeThis, onDisarmed = std::move(armed.onDisarmed)]() {
                    if (safeThis && safeThis->m_pageView)
                        safeThis->m_pageView->file_picker_closed({});
                    if (onDisarmed)
                        onDisarmed(AgentFilePickerDisarmReason::Navigated);
                });
                return;
            }

            bool const multipleAllowed = (allow_multiple == Web::HTML::AllowMultipleFiles::Yes);
            if (!multipleAllowed && armed.files.size() > 1) {
                ArmedFilePickerResult res;
                res.accepted = false;
                res.allowMultiple = false;
                res.rejectedTooMany = true;
                QTimer::singleShot(0, safeThis, [safeThis, onConsumed = std::move(armed.onConsumed), res]() {
                    if (safeThis && safeThis->m_pageView)
                        safeThis->m_pageView->file_picker_closed({});
                    if (onConsumed)
                        onConsumed(res);
                });
                return;
            }

            // Cheap non-blocking check against the page's accepted file types.
            QStringList warnings;
            QStringList deliveredPaths;
            deliveredPaths.reserve(armed.files.size());
            if (!accepted_file_types.filters.is_empty()) {
                QMimeDatabase mimeDb;
                for (ApprovedUploadFile const& file : armed.files) {
                    deliveredPaths.append(file.resolvedPath);
                    QFileInfo const fi(file.resolvedPath);
                    QString const extLower = fi.suffix().toLower();
                    QMimeType const detectedMime = mimeDb.mimeTypeForFile(file.resolvedPath, QMimeDatabase::MatchExtension);
                    QString const mimeLower = detectedMime.isValid() ? detectedMime.name().toLower() : QString();
                    bool matched = false;
                    for (auto const& filter : accepted_file_types.filters) {
                        filter.visit(
                            [&](Web::HTML::FileFilter::FileType fileType) {
                                switch (fileType) {
                                case Web::HTML::FileFilter::FileType::Audio:
                                    if (mimeLower.startsWith(QStringLiteral("audio/")))
                                        matched = true;
                                    break;
                                case Web::HTML::FileFilter::FileType::Image:
                                    if (mimeLower.startsWith(QStringLiteral("image/")))
                                        matched = true;
                                    break;
                                case Web::HTML::FileFilter::FileType::Video:
                                    if (mimeLower.startsWith(QStringLiteral("video/")))
                                        matched = true;
                                    break;
                                }
                            },
                            [&](Web::HTML::FileFilter::MimeType const& mime) {
                                QString const filterMime = qstring_from_ak_string(mime.value.to_utf8()).trimmed().toLower();
                                if (filterMime.isEmpty() || filterMime == QStringLiteral("*/*")) {
                                    matched = true;
                                } else if (filterMime.endsWith(QStringLiteral("/*"))) {
                                    QString const prefix = filterMime.left(filterMime.size() - 1);
                                    if (mimeLower.startsWith(prefix))
                                        matched = true;
                                } else if (mimeLower == filterMime || (detectedMime.isValid() && detectedMime.inherits(filterMime))) {
                                    matched = true;
                                }
                            },
                            [&](Web::HTML::FileFilter::Extension const& ext) {
                                QString cleaned = qstring_from_ak_string(ext.value.to_utf8()).trimmed().toLower();
                                while (cleaned.startsWith(QLatin1Char('.')))
                                    cleaned.remove(0, 1);
                                if (!cleaned.isEmpty() && extLower == cleaned)
                                    matched = true;
                            });
                        if (matched)
                            break;
                    }
                    if (!matched) {
                        warnings.append(QStringLiteral("'%1' may not match the file types this page accepts.").arg(file.fileName));
                    }
                }
            } else {
                for (ApprovedUploadFile const& file : armed.files)
                    deliveredPaths.append(file.resolvedPath);
            }

            // Must-fix 3 (TOCTOU): open each file via O_NOFOLLOW, verify identical (dev, ino, size)
            // and size <= 100 MiB, and hand the verified fd directly to Web::HTML::SelectedFile.
            // Click handlers can replace or hide a field or change the form destination.
            // Check the node saved by the isolated preflight before opening any file.
            auto const check = QStringLiteral(R"JS((() => {
                const state = globalThis[Symbol.for('ravel-agent-internal')];
                if (!state || !state.uploadDelivery) return '';
                const verify = state.uploadDelivery;
                delete state.uploadDelivery;
                return verify() ? 'verified' : '';
            })())JS");
            auto permission = [safeThis, token = armed.token, origin = armed.origin, generation = armed.expectedNavGen, age = armed.age](QString& pendingHost, bool) {
                return safeThis && safeThis->m_pageView && token + 1 == safeThis->m_nextAgentFilePickerToken
                    && !safeThis->m_pipHosted && generation == safeThis->m_navigationGeneration && age.elapsed() <= 500
                    && origin == normalizedOriginKey(safeThis->m_url) && safeThis->m_agentNetworkPolicy
                    && safeThis->m_agentNetworkPolicy(safeThis->m_url, AgentRequest::Upload, pendingHost);
            };
            auto deliver = [safeThis, files = std::move(armed.files), multipleAllowed, deliveredPaths = std::move(deliveredPaths), warnings = std::move(warnings), onConsumed = std::move(armed.onConsumed)](bool allowed) mutable {
                if (!safeThis || !safeThis->m_pageView)
                    return;
                if (!allowed || !warnings.isEmpty()) {
                    safeThis->m_pageView->file_picker_closed({});
                    ArmedFilePickerResult denied;
                    denied.accepted = false;
                    denied.rejectedChanged = true;
                    denied.changeError = QStringLiteral("The page or its accepted file types did not match the upload.");
                    if (onConsumed)
                        onConsumed(denied);
                    return;
                }
                Vector<Web::HTML::SelectedFile> selected;
                QString changeErr;
                for (ApprovedUploadFile const& file : files) {
                    int const fd = UploadPolicy::openVerifiedFileForDelivery(file, &changeErr);
                    if (fd < 0) {
                        selected.clear();
                        safeThis->m_pageView->file_picker_closed({});
                        ArmedFilePickerResult failRes;
                        failRes.accepted = false;
                        failRes.allowMultiple = multipleAllowed;
                        failRes.rejectedChanged = true;
                        failRes.changeError = changeErr.isEmpty()
                            ? QStringLiteral("Upload cancelled because the file changed after it was checked.")
                            : changeErr;
                        if (onConsumed)
                            onConsumed(failRes);
                        return;
                    }
                    auto const nameUtf8 = ak_byte_string_from_qstring(file.fileName);
                    selected.append(Web::HTML::SelectedFile(
                        Utf16String::from_utf8(nameUtf8.view()),
                        IPC::File::adopt_fd(fd),
                        Optional<i64>(file.lastModifiedMs)));
                }
                if (!selected.is_empty())
                    safeThis->m_filesSelected = true;
                safeThis->m_pageView->file_picker_closed(move(selected));

                ArmedFilePickerResult okRes;
                okRes.accepted = true;
                okRes.allowMultiple = multipleAllowed;
                okRes.deliveredPaths = std::move(deliveredPaths);
                okRes.acceptedTypeWarnings = std::move(warnings);
                if (onConsumed)
                    onConsumed(okRes);
            };
            // A DNS verdict can expire before or during the isolated field
            // check. Refresh it without extending the original picker grant.
            auto remaining = [age = armed.age] { return std::max(1, 500 - static_cast<int>(age.elapsed())); };
            auto verifyField = [safeThis, permission, remaining, deliver = std::move(deliver)](QString const& result) mutable {
                if (!safeThis || !safeThis->m_pageView || result != QStringLiteral("verified"))
                    return deliver(false);
                decideNetworkRequest(safeThis, permission, std::move(deliver), remaining());
            };
            decideNetworkRequest(safeThis, permission, [safeThis, check, verifyField = std::move(verifyField)](bool allowed) mutable {
                if (!allowed || !safeThis || !safeThis->m_pageView)
                    return verifyField({});
                safeThis->evaluateJavaScriptIsolated(check, std::move(verifyField), 450);
            }, remaining());
            return;
        }

        if (safeThis->m_filePickerOverrideForTesting.has_value()) {
            QStringList const overridePaths = *safeThis->m_filePickerOverrideForTesting;
            QTimer::singleShot(0, safeThis, [deliverPaths, overridePaths]() {
                deliverPaths(overridePaths);
            });
            return;
        }

        // A person interrupting an upload disarms it before the page answers.
        // The tab can still carry its assistant marker. Only a fresh local
        // press in the foreground may open the person's own picker then.
        bool const personPicking = safeThis->recentUserGestureForLinkRouting()
            && safeThis->m_lastLinkGestureTimer.elapsed() <= 250 && isForegroundPage(*safeThis);
        if (personPicking)
            safeThis->consumeRecentUserGestureForLinkRouting();
        if ((!personPicking && !safeThis->isEligibleForegroundPromptSurface()) || !qobject_cast<QApplication*>(QCoreApplication::instance())) {
            safeThis->m_pageView->file_picker_closed({});
            return;
        }

        safeThis->closeActiveFileDialog();

        QStringList const filters = buildFilePickerNameFilters(accepted_file_types);

        auto* dialog = new QFileDialog();
        ++safeThis->m_fileDialogOpenedCountForTesting;
        dialog->setAttribute(Qt::WA_DeleteOnClose, true);
        dialog->setAcceptMode(QFileDialog::AcceptOpen);
        dialog->setFileMode(allow_multiple == Web::HTML::AllowMultipleFiles::Yes
                ? QFileDialog::ExistingFiles
                : QFileDialog::ExistingFile);
        dialog->setNameFilters(filters);
        // This SDK supplies no frame origin for file pickers. Attribute the containing page.
        QString const origin = canonical_origin_key(safeThis->m_url);
        dialog->setWindowTitle((allow_multiple == Web::HTML::AllowMultipleFiles::Yes
                ? tr("Select files for %1") : tr("Select a file for %1"))
                .arg(origin.isEmpty() ? tr("this page") : origin));

        // Attach to the host QQuickWindow so Wayland/Hyprland portals parent the dialog to Ravel.
        if (QQuickWindow* hostWin = safeThis->window()) {
            dialog->setAttribute(Qt::WA_NativeWindow, true);
            dialog->winId();
            if (QWindow* dlgWin = dialog->windowHandle())
                dlgWin->setTransientParent(hostWin);
        }

        safeThis->m_activeFileDialog = dialog;
        auto completed = std::make_shared<bool>(false);

        QObject::connect(dialog, &QFileDialog::filesSelected, dialog, [safeThis, deliverPaths, completed](QStringList const& selectedPaths) {
            if (*completed)
                return;
            *completed = true;
            if (!safeThis)
                return;
            safeThis->m_activeFileDialog = nullptr;
            deliverPaths(safeThis->isVisible() && !safeThis->m_pipHosted ? selectedPaths : QStringList {});
        });

        QObject::connect(dialog, &QDialog::rejected, dialog, [safeThis, completed]() {
            if (*completed)
                return;
            *completed = true;
            if (safeThis) {
                safeThis->m_activeFileDialog = nullptr;
                if (safeThis->m_pageView)
                    safeThis->m_pageView->file_picker_closed({});
            }
        });

        QObject::connect(dialog, &QObject::destroyed, dialog, [safeThis, completed]() {
            if (*completed)
                return;
            *completed = true;
            if (safeThis) {
                safeThis->m_activeFileDialog = nullptr;
                if (safeThis->m_pageView)
                    safeThis->m_pageView->file_picker_closed({});
            }
        });

        dialog->open();
    };

    updateWebContentPid();

    if (m_isMuted)
        m_pageView->set_page_mute_state(Web::HTML::MuteState::Muted);
    if (std::abs(m_zoomLevel - kDefaultZoomLevel) >= 0.005) {
        m_syncingEngineZoom = true;
        m_pageView->set_zoom(m_zoomLevel);
        m_syncingEngineZoom = false;
        double const synced = std::round(std::clamp(m_pageView->zoom_level(), kMinZoomLevel, kMaxZoomLevel) * 100.0) / 100.0;
        if (std::abs(m_zoomLevel - synced) >= 0.001) {
            m_zoomLevel = synced;
            emit zoomLevelChanged();
        }
    }

    setCanGoBack(m_pageView->can_navigate_back());
    setCanGoForward(m_pageView->can_navigate_forward());

    if (handedOver) {
        PageHandover const state = *std::exchange(s_pendingHandover, std::nullopt);
        m_url = state.url;
        m_title = state.title;
        m_titleIsPageAddress = state.titleIsPageAddress;
        m_faviconSource = state.faviconSource;
        m_faviconUrl = state.faviconUrl;
        m_themeColor = state.themeColor;
        m_isAudible = state.isAudible;
        m_pageDialogCount = state.pageDialogCount;
        m_blockedResourceCount = state.blockedResourceCount;
        m_blockedSiteCount = state.blockedSiteCount;
        m_blockedSitesCapped = state.blockedSitesCapped;
        emit urlChanged();
        emit titleChanged();
        emit faviconSourceChanged();
        emit themeColorChanged();
        emit isAudibleChanged();
        emit captureChanged();
        emit isMutedChanged();
        emit zoomLevelChanged();
        emit contentBlockingChanged();
        setLoadProgress(state.loadProgress);
    }

    if (adopted) {
        auto adoptedExternalUrl = std::exchange(s_pendingAdoptedExternalUrl, std::nullopt);
        QString const adoptedUrl = qstring_from_ak_string(m_pageView->url().serialize());
        if (!adoptedUrl.isEmpty() && adoptedUrl != QStringLiteral("about:blank") && m_url != adoptedUrl) {
            QString const prevUrl = m_url;
            m_url = adoptedUrl;
            clearFaviconIfCrossSite(prevUrl, adoptedUrl);
            emit urlChanged();
        }
        QString const adoptedTitle = boundedPageTitle(m_pageView->title());
        if (!adoptedTitle.isEmpty() && m_title != adoptedTitle) {
            m_title = adoptedTitle;
            m_titleIsPageAddress = adoptedTitle == adoptedUrl;
            emit titleChanged();
        }
        bool const wasLoading = isLoading();
        m_isLoading = m_pageView->is_loading();
        m_startupNavigationHeld = false;
        if (isLoading() != wasLoading)
            emit isLoadingChanged();
        refreshHostingPids();
        presentCurrentFrame(false);
        update();
        syncHangProbeTimer();
        m_hasDispatchedInitialNavigation = true;
        if (adoptedExternalUrl.has_value()) {
            auto pending = std::make_shared<PendingAdoptedExternalUrlRequest>(std::move(*adoptedExternalUrl));
            QPointer<RavelWebViewItem> safeAdopted(this);
            scheduleAdoptedExternalUrlDelivery(
                [safeAdopted, pending]() {
                    if (!safeAdopted || !safeAdopted->m_pageView) {
                        if (pending->onComplete)
                            pending->onComplete(false);
                        return;
                    }
                    safeAdopted->handleExternalUrlConfirmationRequest(
                        pending->url,
                        pending->initiatorOrigin,
                        *pending->handler,
                        move(pending->onComplete));
                },
                [pending]() {
                    if (pending->onComplete)
                        pending->onComplete(false);
                },
                pending->sourceSpaceId,
                pending->isPrivate,
                pending->sourceView,
                pending->hadSourceView,
                pending->sourceNavigationGeneration,
                pending->stagingGenTracker,
                pending->expectedStagingGen);
        }
        return;
    }

    if (isNavigationOnHold()) {
        // RAV-103: hold the first navigation until the deferred startup content-blocker policy
        // has been installed after the first window frame, while keeping the address bar URL
        // populated and reporting isLoading=true so callers wait for the actual page load.
        QString const previewUrl = !m_pendingUrl.isEmpty() ? m_pendingUrl : m_initialUrl.trimmed();
        if (!previewUrl.isEmpty() && m_url.isEmpty()) {
            m_url = previewUrl;
            emit urlChanged();
        }
        if (!m_pendingHtml.isEmpty() || !m_pendingUrl.isEmpty() || m_pendingRestore
            || !m_initialUrl.isEmpty() || !m_url.isEmpty()) {
            setStartupNavigationHeld(true);
        }
        return;
    }

    dispatchInitialOrPendingNavigation();
}

} // namespace Ravel
