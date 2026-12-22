#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "StringUtils.h"
#include "config/FallbackLauncher.h"
#include "model/DownloadGuard.h"

#include <AK/ByteString.h>
#include <LibWebCommon/Clipboard/SystemClipboard.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/ViewImplementation.h>

#include <QClipboard>
#include <QGuiApplication>
#include <QJSEngine>
#include <QPointer>
#include <QTimer>

#include <algorithm>

namespace Ravel {

// The right-click menu and what it does: selection, clipboard, images, media, saving a file.

void RavelWebViewItem::emitContextMenuWithSelection(
    QVariantMap ctx,
    QString const& rawSelectedText,
    QString const& imageMimeType)
{
    // Match upstream Page context menu behavior by treating whitespace-only selections as empty.
    QString const selectedText = rawSelectedText.trimmed().isEmpty() ? QString() : rawSelectedText;
    bool const hasSelection = !selectedText.isEmpty();

    m_lastContextSelectedText = selectedText;
    m_lastContextImageMimeType = imageMimeType;

    QStringList scopes;
    if (!ctx.value(QStringLiteral("linkUrl")).toString().isEmpty())
        scopes.append(QStringLiteral("link"));
    if (!ctx.value(QStringLiteral("imageUrl")).toString().isEmpty())
        scopes.append(QStringLiteral("image"));
    bool const isVideo = ctx.value(QStringLiteral("isVideo")).toBool();
    QString const kind = ctx.value(QStringLiteral("kind")).toString();
    QString const mediaUrl = ctx.value(QStringLiteral("mediaUrl")).toString();
    if (isVideo || (kind == QStringLiteral("media") && !mediaUrl.isEmpty()))
        scopes.append(QStringLiteral("video"));
    if (hasSelection)
        scopes.append(QStringLiteral("selection"));
    scopes.append(QStringLiteral("page"));

    ctx.insert(QStringLiteral("scopes"), scopes);
    ctx.insert(QStringLiteral("hasSelection"), hasSelection);
    ctx.insert(QStringLiteral("selectedText"), selectedText);

    emit contextMenuRequested(ctx);
}

void RavelWebViewItem::handleContextMenuRequest(WebView::ContextMenuRequest const& request)
{
    quint64 const menuGen = ++m_contextMenuRequestGeneration;
    double const dpr = m_pageView ? m_pageView->device_pixel_ratio() : 1.0;
    QPointF const logical = mapDevicePointToLogicalItem(
        QPointF(static_cast<qreal>(request.widget_position.x()), static_cast<qreal>(request.widget_position.y())),
        dpr,
        width(),
        height());
    qreal const localX = logical.x();
    qreal const localY = logical.y();

    QString kind = QStringLiteral("page");
    QString linkUrl;
    QString imageUrl;
    QString mediaUrl;
    bool isVideo = false;
    bool mediaPlaying = false;
    bool mediaMuted = false;

    switch (request.kind) {
    case WebView::ContextMenuKind::Page:
        kind = QStringLiteral("page");
        break;
    case WebView::ContextMenuKind::Link:
        kind = QStringLiteral("link");
        if (request.navigation.has_value())
            linkUrl = qstring_from_ak_string(request.navigation->url.serialize());
        break;
    case WebView::ContextMenuKind::Image:
        kind = QStringLiteral("image");
        if (request.navigation.has_value())
            imageUrl = qstring_from_ak_string(request.navigation->url.serialize());
        if (request.link_navigation.has_value())
            linkUrl = qstring_from_ak_string(request.link_navigation->url.serialize());
        break;
    case WebView::ContextMenuKind::Media:
        kind = QStringLiteral("media");
        if (request.media.has_value()) {
            isVideo = request.media->is_video;
            mediaPlaying = request.media->is_playing;
            mediaMuted = request.media->is_muted;
            if (request.media->media_url.has_value())
                mediaUrl = qstring_from_ak_string(request.media->media_url->serialize());
        }
        if (request.link_navigation.has_value())
            linkUrl = qstring_from_ak_string(request.link_navigation->url.serialize());
        else if (request.navigation.has_value() && request.navigation->url.serialize() != ak_string_from_qstring(mediaUrl))
            linkUrl = qstring_from_ak_string(request.navigation->url.serialize());
        break;
    }

    if (linkUrl.isEmpty() && request.link_navigation.has_value())
        linkUrl = qstring_from_ak_string(request.link_navigation->url.serialize());

    QString const imageMimeType = request.image_mime_type.has_value()
        ? qstring_from_ak_string(*request.image_mime_type)
        : QString();

    QVariantMap ctx;
    ctx.insert(QStringLiteral("x"), localX);
    ctx.insert(QStringLiteral("y"), localY);
    ctx.insert(QStringLiteral("tabId"), m_tabId);
    ctx.insert(QStringLiteral("kind"), kind);
    ctx.insert(QStringLiteral("pageUrl"), m_url);
    ctx.insert(QStringLiteral("pageTitle"), m_title);
    ctx.insert(QStringLiteral("linkUrl"), linkUrl);
    ctx.insert(QStringLiteral("linkText"), QString());
    ctx.insert(QStringLiteral("imageUrl"), imageUrl);
    ctx.insert(QStringLiteral("imageCanBeCopied"), request.image_can_be_copied);
    ctx.insert(QStringLiteral("imageMimeType"), imageMimeType);
    ctx.insert(QStringLiteral("mediaUrl"), mediaUrl);
    ctx.insert(QStringLiteral("isVideo"), isVideo);
    ctx.insert(QStringLiteral("mediaPlaying"), mediaPlaying);
    ctx.insert(QStringLiteral("mediaMuted"), mediaMuted);
    ctx.insert(QStringLiteral("isEditable"), request.is_editable);
    ctx.insert(QStringLiteral("canGoBack"), m_canGoBack);
    ctx.insert(QStringLiteral("canGoForward"), m_canGoForward);

    if (request.selected_text.has_value()) {
        emitContextMenuWithSelection(std::move(ctx), qstring_from_ak_string(*request.selected_text), imageMimeType);
        return;
    }
    if (request.kind == WebView::ContextMenuKind::Page) {
        emitContextMenuWithSelection(std::move(ctx), QString(), imageMimeType);
        return;
    }

    // Upstream Ladybird only populates ContextMenuRequest::selected_text for Page requests;
    // fetch the active selection asynchronously for Link, Image, and Media menus.
    if (m_selectedTextOverrideForTesting.has_value()) {
        emitContextMenuWithSelection(std::move(ctx), *m_selectedTextOverrideForTesting, imageMimeType);
        return;
    }
    if (!m_pageView || !m_pageView->has_traversable() || m_crashed || m_deferredLoad) {
        emitContextMenuWithSelection(std::move(ctx), QString(), imageMimeType);
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto* timeoutTimer = new QTimer(this);
    timeoutTimer->setSingleShot(true);
    QPointer<RavelWebViewItem> self(this);
    QPointer<QTimer> safeTimer(timeoutTimer);
    quint64 const navGen = m_navigationGeneration;

    auto finish = [self, completed, safeTimer, menuGen, navGen, ctx = std::move(ctx), imageMimeType](QString const& text) mutable {
        if (*completed)
            return;
        *completed = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        if (!self
            || self->m_contextMenuRequestGeneration != menuGen
            || self->m_navigationGeneration != navGen
            || self->m_crashed
            || self->m_deferredLoad) {
            return;
        }
        self->emitContextMenuWithSelection(std::move(ctx), text, imageMimeType);
    };

    connect(timeoutTimer, &QTimer::timeout, this, [finish]() mutable {
        finish(QString());
    });
    timeoutTimer->start(150);

    auto promise = m_pageView->selected_text();
    promise->when_resolved([finish](ByteString const& text) mutable {
        finish(QString::fromUtf8(text.characters(), static_cast<qsizetype>(text.length())));
    });
    promise->when_rejected([finish](AK::Error const&) mutable {
        finish(QString());
    });
}

void RavelWebViewItem::copySelection()
{
    if (!m_lastContextSelectedText.isEmpty()) {
        if (auto* clipboard = QGuiApplication::clipboard())
            clipboard->setText(m_lastContextSelectedText, QClipboard::Clipboard);
    }
    if (!m_pageView)
        return;
    auto promise = m_pageView->selected_text();
    promise->when_resolved([](ByteString const& text) {
        if (text.is_empty())
            return;
        if (auto* clipboard = QGuiApplication::clipboard())
            clipboard->setText(QString::fromUtf8(text.characters(), static_cast<qsizetype>(text.length())), QClipboard::Clipboard);
    });
}

void RavelWebViewItem::setSelectedTextOverrideForTesting(QString const& text)
{
    m_selectedTextOverrideForTesting = text;
}

void RavelWebViewItem::clearSelectedTextOverrideForTesting()
{
    m_selectedTextOverrideForTesting.reset();
}

void RavelWebViewItem::requestSelectedText(QJSValue callback)
{
    if (!callback.isCallable())
        return;
    auto jsCb = std::make_shared<QJSValue>(std::move(callback));
    QPointer<RavelWebViewItem> self(this);
    requestSelectedText(
        [self, jsCb](QString const& text) {
            QJSValue fn = std::move(*jsCb);
            *jsCb = QJSValue();
            if (!self || !fn.isCallable())
                return;
            if (auto* engine = qjsEngine(self)) {
                QJSValue arg = engine->toScriptValue(text);
                fn.call(QJSValueList { arg });
            }
        },
        200);
}

void RavelWebViewItem::requestSelectedText(std::function<void(QString)> callback, int timeoutMs)
{
    if (!callback)
        return;
    if (m_selectedTextOverrideForTesting.has_value()) {
        callback(*m_selectedTextOverrideForTesting);
        return;
    }
    if (!m_pageView || m_crashed || m_deferredLoad || !hasLivePage()) {
        callback(QString());
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(QString)>>(std::move(callback));
    int const clampedTimeout = std::clamp(timeoutMs, 50, 1000);

    auto* timeoutTimer = new QTimer(this);
    timeoutTimer->setSingleShot(true);
    QPointer<QTimer> safeTimer(timeoutTimer);

    auto settle = [completed, cb, safeTimer](QString const& text) {
        if (*completed)
            return;
        *completed = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        auto fn = std::move(*cb);
        *cb = nullptr;
        if (fn)
            fn(text);
    };

    connect(timeoutTimer, &QTimer::timeout, this, [settle]() {
        settle(QString());
    });
    timeoutTimer->start(clampedTimeout);

    QPointer<RavelWebViewItem> self(this);
    quint64 const navGen = m_navigationGeneration;
    auto promise = m_pageView->selected_text();
    promise->when_resolved([self, navGen, settle](ByteString const& text) {
        if (!self || self->m_navigationGeneration != navGen) {
            settle(QString());
            return;
        }
        settle(QString::fromUtf8(text.characters(), static_cast<qsizetype>(text.length())));
    });
    promise->when_rejected([settle](AK::Error const&) {
        settle(QString());
    });
}

void RavelWebViewItem::cutSelection()
{
    if (!m_pageView)
        return;
    // The page runs the cut and writes the clipboard through Application::insert_clipboard_item(),
    // which RavelWebApplication sends to the Qt clipboard.
    m_pageView->cut_selection();
}

void RavelWebViewItem::pasteFromClipboard(bool plainTextOnly)
{
    if (!m_pageView)
        return;
    m_pageView->paste_from_clipboard(
        plainTextOnly
            ? Web::Clipboard::PasteMode::PlainTextOnly
            : Web::Clipboard::PasteMode::AllMimeTypes);
}

void RavelWebViewItem::selectAll()
{
    if (!m_pageView)
        return;
    m_pageView->select_all();
}

void RavelWebViewItem::copyContextMenuImage()
{
    if (!m_pageView)
        return;
    m_pageView->copy_context_menu_image();
}

bool RavelWebViewItem::downloadContextUrl(QString const& rawUrl)
{
    if (!m_pageView)
        return false;
    QString normalized;
    if (!FallbackLauncher::isLaunchableHttpUrl(rawUrl, normalized))
        return false;
    auto parsed = parse_user_url(normalized);
    if (!parsed.has_value())
        return false;
    Optional<AK::String> mime;
    if (!m_lastContextImageMimeType.isEmpty())
        mime = ak_string_from_qstring(m_lastContextImageMimeType);
    // RAV-57 M6: the user asked for this download; the multiple-downloads gate lets it through.
    DownloadGuard::ExplicitDownloadScope explicitDownload(this);
    m_pageView->download_url(*parsed, WebView::ViewImplementation::PromptForPath::No, mime);
    return true;
}

void RavelWebViewItem::toggleContextMediaPlay()
{
    if (!m_pageView)
        return;
    m_pageView->do_context_menu_media_action(WebView::ContextMenuMediaAction::TogglePlay);
}

void RavelWebViewItem::toggleContextMediaMute()
{
    if (!m_pageView)
        return;
    m_pageView->do_context_menu_media_action(WebView::ContextMenuMediaAction::ToggleMute);
}

void RavelWebViewItem::triggerContextMenuForTesting(QVariantMap const& context)
{
    ++m_contextMenuRequestGeneration;
    QVariantMap normalized = context;
    if (!normalized.contains(QStringLiteral("tabId")))
        normalized.insert(QStringLiteral("tabId"), m_tabId);
    if (!normalized.contains(QStringLiteral("pageUrl")))
        normalized.insert(QStringLiteral("pageUrl"), m_url);
    if (!normalized.contains(QStringLiteral("pageTitle")))
        normalized.insert(QStringLiteral("pageTitle"), m_title);
    if (!normalized.contains(QStringLiteral("canGoBack")))
        normalized.insert(QStringLiteral("canGoBack"), m_canGoBack);
    if (!normalized.contains(QStringLiteral("canGoForward")))
        normalized.insert(QStringLiteral("canGoForward"), m_canGoForward);
    if (!normalized.contains(QStringLiteral("scopes")))
        normalized.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("page") }));
    m_lastContextSelectedText = normalized.value(QStringLiteral("selectedText")).toString();
    m_lastContextImageMimeType = normalized.value(QStringLiteral("imageMimeType")).toString();
    emit contextMenuRequested(normalized);
}

} // namespace Ravel
