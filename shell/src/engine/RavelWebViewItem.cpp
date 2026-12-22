#include "RavelWebViewItem.h"

#include "AgentSessionGate.h"
#include "ContentBlockerBridge.h"
#include "CrashDiagnostics.h"
#include "CrashLogStore.h"
#include "EmbeddedMetadata.h"
#include "FailedHostLookups.h"
#include "HoverOverlayRenderer.h"
#include "RavelPageView.h"
#include "RavelWebApplication.h"
#include "RavelWebViewItemInternal.h"
#include "RoundedWebViewNode.h"
#include "StringUtils.h"
#include "WaylandGpu.h"
#include "WaylandPageSurface.h"
#include "WheelInput.h"
#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialMatcher.h"
#include "model/DownloadGuard.h"
#include "model/UrlDisplayParts.h"
#include "model/TabManager.h"
#include "reader/ReaderExtractor.h"
#include "vim/VimHintController.h"
#include "credentials/CredentialTypes.h"
#include "lifecycle/DiscardBridge.h"

#include <AK/ByteString.h>
#include <AK/NeverDestroyed.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/ScopeGuard.h>
#include <AK/kmalloc.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Cursor.h>
#include <LibGfx/ShareableBitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibGfx/VulkanContext.h>
#include <LibGfx/VulkanImage.h>
#include <LibIPC/File.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebCommon/Clipboard/SystemClipboard.h>
#include <LibWebCommon/ContentSecurityPolicy/Directives/NavigationType.h>
#include <LibWebCommon/HTML/FileFilter.h>
#include <LibWebCommon/HTML/SelectItem.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/HTML/UserNavigationInvolvement.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/Page/ViewportIsFullscreen.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebCommon/HTML/POSTResource.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/CanonicalNavigation.h>
#include <LibWebView/CanonicalSessionHistoryEntry.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/NavigationLoader.h>
#include <LibWebView/Process.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/Settings.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentPage.h>

#include <QApplication>
#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QCursor>
#include <QFile>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QInputDevice>
#include <QInputMethodEvent>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMimeData>
#include <QMimeDatabase>
#include <QMimeType>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPointer>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSGSimpleRectNode>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QScreen>
#include <QStyleHints>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <iostream>
#include <sys/stat.h>
#include <unordered_map>
#ifdef RAVEL_SCROLL_BENCH
#include <chrono>
#include <iomanip>
#endif

namespace Ravel {

namespace {

QString encode_favicon_data_url(Gfx::Bitmap const& bitmap)
{
    if (bitmap.width() <= 0 || bitmap.height() <= 0)
        return {};

    QImage::Format format = QImage::Format_Invalid;
    switch (bitmap.format()) {
    case Gfx::BitmapFormat::BGRA8888:
        format = QImage::Format_ARGB32;
        break;
    case Gfx::BitmapFormat::BGRx8888:
        format = QImage::Format_RGB32;
        break;
    case Gfx::BitmapFormat::RGBA8888:
        format = QImage::Format_RGBA8888;
        break;
    case Gfx::BitmapFormat::RGBx8888:
        format = QImage::Format_RGBX8888;
        break;
    default:
        return {};
    }

    QImage view(
        bitmap.scanline_u8(0),
        bitmap.width(),
        bitmap.height(),
        static_cast<qsizetype>(bitmap.pitch()),
        format);
    QImage image = view.copy();
    if (image.width() > 64 || image.height() > 64)
        image = image.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    QByteArray pngBytes;
    QBuffer buffer(&pngBytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
        return {};

    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngBytes.toBase64());
}

}

WebView::ViewImplementation const* RavelWebViewItem::pageViewPtr() const
{
    return m_pageView.ptr();
}

qlonglong RavelWebViewItem::engineViewId() const
{
    return m_pageView ? static_cast<qlonglong>(m_pageView->view_id()) : -1;
}

String RavelWebViewItem::pageViewHandle() const
{
    if (!m_pageView)
        return {};
    return m_pageView->handle();
}

void RavelWebViewItem::setTabId(int tabId)
{
    if (m_tabId == tabId)
        return;
    m_tabId = tabId;
    emit tabIdChanged();
}

void RavelWebViewItem::setWorkspaceProfileKey(QString const& key)
{
    QString const normalized = key.trimmed().isEmpty() ? QStringLiteral("space-default") : key.trimmed();
    if (m_workspaceProfileKey == normalized)
        return;
    m_workspaceProfileKey = normalized;
    emit workspaceProfileKeyChanged();
}

void RavelWebViewItem::setSkipInitialStartPage(bool skip)
{
    if (m_skipInitialStartPage == skip)
        return;
    m_skipInitialStartPage = skip;
    emit skipInitialStartPageChanged();
}

void RavelWebViewItem::setDeferredLoad(bool deferred)
{
    if (m_deferredLoad == deferred)
        return;
    m_deferredLoad = deferred;
    emit deferredLoadChanged();
    if (m_deferredLoad) {
        unloadPageView();
    } else if (isComponentComplete() && !m_pageView) {
        ensurePageView();
    }
    syncHangProbeTimer();
}

void RavelWebViewItem::setPipHosted(bool hosted)
{
    if (m_pipHosted == hosted)
        return;
    m_pipHosted = hosted;
    emit pipHostedChanged();
    syncHangProbeTimer();
    if (m_pageView) {
        if (m_pipHosted || isVisible()) {
            m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
            syncScreenConnections(window() ? window()->screen() : nullptr);
            syncDisplayMetadata();
            flushDirtyScreenRects();
            syncViewportGeometry();
            presentCurrentFrame(false);
        } else {
            m_pageView->set_system_visibility_state(
                m_agentLive ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
        }
    }
    update();
}

void RavelWebViewItem::setAgentLive(bool live)
{
    if (m_agentLive == live)
        return;
    m_agentLive = live;
    emit agentLiveChanged();
    if (m_pageView && !isVisible() && !m_pipHosted) {
        // RAV-42 §1.3: Keep hidden agent views in Visible visibility state so layout/rendering
        // proceeds offscreen. NEVER call set_active_view or forceActiveFocus here!
        m_pageView->set_system_visibility_state(
            m_agentLive ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
        if (m_agentLive) {
            syncDisplayMetadata();
            flushDirtyScreenRects();
        }
    }
}

void RavelWebViewItem::setEssentialTab(bool essential)
{
    if (m_essentialTab == essential)
        return;
    m_essentialTab = essential;
    emit essentialTabChanged();
}

void RavelWebViewItem::setWorkspaceId(QString const& workspaceId)
{
    QString const clean = workspaceId.trimmed();
    if (m_workspaceId == clean)
        return;
    m_workspaceId = clean;
    emit workspaceIdChanged();
}

void RavelWebViewItem::setEdgeFillColor(QColor const& color)
{
    if (!color.isValid())
        return;
    QColor const opaque(color.red(), color.green(), color.blue(), 255);
    if (m_edgeFillColor == opaque)
        return;
    m_edgeFillColor = opaque;
    emit edgeFillColorChanged();
    if (!m_hasPageBackgroundColor)
        update();
}

QColor RavelWebViewItem::effectiveBackgroundColor() const
{
    return m_hasPageBackgroundColor ? m_backgroundColor : m_edgeFillColor;
}

void RavelWebViewItem::setCornerRadius(qreal radius)
{
    qreal const clamped = std::max<qreal>(0.0, radius);
    if (std::abs(m_cornerRadius - clamped) < 0.001)
        return;
    m_cornerRadius = clamped;
    emit cornerRadiusChanged();
    update();
}

void RavelWebViewItem::updateFaviconFromBitmap(Optional<Gfx::Bitmap const&> bitmap)
{
    QString nextSource;
    if (bitmap.has_value())
        nextSource = encode_favicon_data_url(*bitmap);
    m_faviconUrl = nextSource.isEmpty() ? QString() : m_url;
    if (m_faviconSource == nextSource)
        return;
    m_faviconSource = nextSource;
    emit faviconSourceChanged();
}

void RavelWebViewItem::setFaviconSourceForTesting(QString const& faviconSource, QString const& forUrl)
{
    m_faviconUrl = faviconSource.isEmpty() ? QString() : (forUrl.isEmpty() ? m_url : forUrl);
    if (m_faviconSource == faviconSource)
        return;
    m_faviconSource = faviconSource;
    emit faviconSourceChanged();
}

void RavelWebViewItem::clearFaviconIfCrossSite(QString const& prevUrl, QString const& nextUrl)
{
    if (m_faviconSource.isEmpty())
        return;
    QString const sourceUrl = !m_faviconUrl.isEmpty() ? m_faviconUrl : prevUrl;
    if (sourceUrl.isEmpty() || isSameSiteForFavicon(sourceUrl, nextUrl))
        return;
    m_faviconSource.clear();
    m_faviconUrl.clear();
    emit faviconSourceChanged();
}

RavelWebViewRegistry* RavelWebViewRegistry::instance()
{
    static RavelWebViewRegistry* s_instance = new RavelWebViewRegistry;
    return s_instance;
}

RavelWebViewItem::RavelWebViewItem(QQuickItem* parent)
    : QQuickItem(parent)
    , m_qtDmaBufLeaseTracker(std::make_shared<QtDmaBufLeaseTracker>())
    , m_renderState(std::make_shared<RenderSideState>())
{
    RavelWebViewRegistry::instance()->m_views.append(this);
    DownloadGuard::instance()->registerView(this);
    m_renderState->owner = this;
    setFlag(QQuickItem::ItemHasContents, true);
    setFlag(QQuickItem::ItemAcceptsInputMethod, true);
    setAcceptedMouseButtons(Qt::AllButtons);
    setAcceptHoverEvents(true);
    setActiveFocusOnTab(true);
    setCursor(Qt::ArrowCursor);

    m_resizeWatchdogTimer.setSingleShot(true);
    m_resizeWatchdogTimer.setInterval(150);
    QObject::connect(&m_resizeWatchdogTimer, &QTimer::timeout, this, [this]() {
        if (auto req = m_resizeCoalescer.onWatchdogTimeout())
            dispatchViewportResize(*req);
    });

    m_dragResizeThrottleTimer.setSingleShot(true);
    m_dragResizeThrottleTimer.setInterval(50);
    QObject::connect(&m_dragResizeThrottleTimer, &QTimer::timeout, this, [this]() {
        syncViewportGeometry();
    });

    m_autofillFocusProbeTimer.setSingleShot(true);
    m_autofillFocusProbeTimer.setInterval(65);
    QObject::connect(&m_autofillFocusProbeTimer, &QTimer::timeout, this, [this]() {
        if (!m_pageView || !isVisible()) {
            clearPendingLateAutofillProbe();
            return;
        }
        auto* cfg = RavelConfig::instance();
        if (!cfg || !cfg->credentialsEnabled() || !cfg->credentialsInlinePopup()) {
            clearPendingLateAutofillProbe();
            return;
        }
        if (m_privateSession || !CredentialMatcher::isOriginEligible(m_url)) {
            clearPendingLateAutofillProbe();
            return;
        }
        // RAV-160: skip JS IPC + DOM scan when no editable element is focused (e.g. clicking links,
        // buttons, or posts on X). If the page is still busy running a slow mousedown/Tab handler
        // and focuses an input shortly afterwards, arm a short late-probe window so
        // on_input_method_state_change still triggers the inline popup with zero cost on non-input clicks.
        if (!m_editableFieldFocused) {
            m_pendingLateAutofillProbe = true;
            m_pendingLateAutofillProbeGen = m_inlineAutofillGeneration;
            m_pendingLateAutofillProbeNavGen = m_navigationGeneration;
            m_pendingLateAutofillProbeTimer.restart();
            emit inlineAutofillDismissRequested();
            return;
        }
        clearPendingLateAutofillProbe();
        probeAutofillField(false);
    });

    m_jsEvalTimeoutTimer.setSingleShot(true);
    m_jsEvalTimeoutTimer.setInterval(1500);
    QObject::connect(&m_jsEvalTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (!m_jsEvalInFlight || m_jsEvalQueue.empty())
            return;
        auto timedOut = std::move(m_jsEvalQueue.front());
        m_jsEvalQueue.pop_front();
        m_jsEvalInFlight = false;
        m_jsEvalInFlightId = 0;
        if (timedOut.callback)
            timedOut.callback(QString());
        dispatchNextJsEvaluation();
    });

    m_hangClock.start();
    m_hangProbeTimer.setSingleShot(true);
    QObject::connect(&m_hangProbeTimer, &QTimer::timeout, this, &RavelWebViewItem::hangProbeTick);
    // Runs only while the view is visible in an exposed, non-minimised window.
    syncHangProbeTimer();

    m_vimProbeTimeoutTimer.setSingleShot(true);
    m_vimProbeTimeoutTimer.setInterval(200);
    QObject::connect(&m_vimProbeTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (m_vimProbeInFlight)
            cancelPendingVimProbe(/*replayKeys=*/true);
    });

    m_agentNavBeforeUnloadTimer.setSingleShot(true);
    m_agentNavBeforeUnloadTimer.setInterval(5000);
    QObject::connect(&m_agentNavBeforeUnloadTimer, &QTimer::timeout, this, [this]() {
        m_autoAcceptAgentNavigationBeforeUnload = false;
    });

    m_armedAgentFilePickerTimer.setSingleShot(true);
    QObject::connect(&m_armedAgentFilePickerTimer, &QTimer::timeout, this, [this]() {
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Expired);
    });

    QObject::connect(this, &QQuickItem::activeFocusChanged, this, [this](bool focused) {
        if (!focused) {
            clearPendingLateAutofillProbe();
            cancelPendingVimProbe(/*replayKeys=*/false);
            if (VimHintController::instance()->isActiveForView(this))
                VimHintController::instance()->dismiss();
        }
        syncSystemFocus();
    });

    QObject::connect(this, &QQuickItem::visibleChanged, this, [this]() {
        bool const nowVisible = isVisible();
        if (!nowVisible) {
            clearPendingLateAutofillProbe();
            cancelPendingVimProbe(/*replayKeys=*/false);
            if (VimHintController::instance()->isActiveForView(this))
                VimHintController::instance()->dismiss();
            m_pointerHovered = false;
            m_hasLastHoverPosition = false;
            resetHiddenCursor();
            if (m_htmlFullscreen) {
                QPointer<RavelWebViewItem> safeSelf(this);
                QTimer::singleShot(0, this, [safeSelf]() {
                    if (safeSelf && !safeSelf->isVisible() && safeSelf->m_htmlFullscreen)
                        safeSelf->exitHtmlFullscreen();
                });
            }
            // Immediately unmap both page and hover-overlay Wayland subsurfaces so inactive
            // background tabs never paint over the active tab.
            hideWaylandPageSurface();
            m_visibilityBoostedForCloseCheck = false;
            if (m_pageView) {
                m_pageView->set_system_visibility_state(
                    (m_pipHosted || m_agentLive)
                        ? Web::HTML::VisibilityState::Visible
                        : Web::HTML::VisibilityState::Hidden);
                if (WebView::Application::is_initialized())
                    RavelWebApplication::the().clear_active_view(m_pageView.ptr());
            }
            return;
        }

        resetHiddenCursor();
        m_visibilityBoostedForCloseCheck = false;
        if (m_pageView) {
            if (WebView::Application::is_initialized())
                RavelWebApplication::the().set_active_view(m_pageView.ptr());
            m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
            syncSystemFocus();
            syncScreenConnections(window() ? window()->screen() : nullptr);
            syncDisplayMetadata();
            flushDirtyScreenRects();
            syncViewportGeometry();
            presentCurrentFrame(false);
            update();
        }
    });

    auto repositionSubsurface = [this]() {
        if (isVisible() && m_pageSurface && m_pageSurface->is_showing())
            presentCurrentFrame(false);
    };
    QObject::connect(this, &QQuickItem::xChanged, this, repositionSubsurface);
    QObject::connect(this, &QQuickItem::yChanged, this, repositionSubsurface);

    m_darkModeConnection = QObject::connect(
        RavelConfig::instance(),
        &RavelConfig::darkModeChanged,
        this,
        [this]() {
            applyColorScheme(RavelConfig::instance()->darkMode());
        });
    m_configAccentConnection = QObject::connect(
        RavelConfig::instance(),
        &RavelConfig::configChanged,
        this,
        [this]() {
            if (auto* cfg = RavelConfig::instance()) {
                if (cfg->accent() != m_lastAppliedAccent || cfg->darkMode() != m_lastAppliedDarkMode)
                    applyColorScheme(cfg->darkMode());
                if (WebView::Application::is_initialized())
                    RavelWebApplication::the().sync_preferred_motion(cfg->reducesMotion());
            }
        });
}

RavelWebViewItem::~RavelWebViewItem()
{
    RavelWebViewRegistry::instance()->m_views.removeAll(this);
    shutdown();
}

void RavelWebViewItem::applyColorScheme(bool dark)
{
    auto const scheme = dark
        ? Web::CSS::PreferredColorScheme::Dark
        : Web::CSS::PreferredColorScheme::Light;
    QColor const accentColor = RavelConfig::instance() ? RavelConfig::instance()->accent() : QColor();

    if (WebView::Application::is_initialized()) {
        RavelWebApplication::the().set_preferred_color_scheme(scheme);
        if (auto* cfg = RavelConfig::instance())
            RavelWebApplication::the().sync_preferred_motion(cfg->reducesMotion());
    }

    if (m_hasAppliedColorScheme && m_lastAppliedDarkMode == dark && m_lastAppliedAccent == accentColor)
        return;
    m_lastAppliedDarkMode = dark;
    m_lastAppliedAccent = accentColor;
    m_hasAppliedColorScheme = true;

    if (!m_pageView)
        return;

    if (auto theme_or_error = RavelWebApplication::load_system_theme(dark, accentColor); !theme_or_error.is_error())
        m_pageView->set_system_theme(theme_or_error.release_value());
    m_pageView->set_preferred_color_scheme(scheme);
    m_pageView->update_interface_color_scheme();
}

QString RavelWebViewItem::faviconSiteKey(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl const u(trimmed, QUrl::TolerantMode);
    if (!u.isValid() || u.scheme().isEmpty())
        return {};
    QString const scheme = u.scheme().toLower();
    if (scheme == QStringLiteral("http") || scheme == QStringLiteral("https")) {
        QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
        while (host.endsWith(QLatin1Char('.')))
            host.chop(1);
        if (host.startsWith(QStringLiteral("www.")) && host.indexOf(QLatin1Char('.'), 4) >= 0)
            host = host.mid(4);
        if (host.isEmpty())
            return {};
        if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            host = QLatin1Char('[') + host + QLatin1Char(']');
        int const explicitPort = u.port(-1);
        int const defaultPort = (scheme == QStringLiteral("https")) ? 443 : 80;
        if (explicitPort < 0 || explicitPort == defaultPort)
            return QStringLiteral("web://") + host;
        return QStringLiteral("web://%1:%2").arg(host).arg(explicitPort);
    }
    if (scheme == QStringLiteral("file"))
        return QStringLiteral("file://") + u.path();
    if (scheme == QStringLiteral("ravel"))
        return QStringLiteral("ravel://") + u.host().toLower();
    return {};
}

bool RavelWebViewItem::isSameSiteForFavicon(QString const& urlA, QString const& urlB)
{
    QString const a = urlA.trimmed();
    QString const b = urlB.trimmed();
    if (a.isEmpty() || b.isEmpty())
        return false;
    QString const keyA = faviconSiteKey(a);
    QString const keyB = faviconSiteKey(b);
    if (!keyA.isEmpty() || !keyB.isEmpty())
        return !keyA.isEmpty() && keyA == keyB;
    auto stripFrag = [](QString const& s) -> QString {
        qsizetype const hash = s.indexOf(QLatin1Char('#'));
        return hash >= 0 ? s.left(hash) : s;
    };
    return stripFrag(a) == stripFrag(b);
}

void RavelWebViewItem::setMuted(bool muted)
{
    if (m_isMuted == muted)
        return;
    m_isMuted = muted;
    if (m_pageView)
        m_pageView->set_page_mute_state(muted ? Web::HTML::MuteState::Muted : Web::HTML::MuteState::Unmuted);
    emit isMutedChanged();
}

void RavelWebViewItem::handleEnterHtmlFullscreen()
{
    if (m_pageView && m_pageView->has_traversable())
        m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::Yes);
    if (m_htmlFullscreen)
        return;
    m_htmlFullscreen = true;
    emit htmlFullscreenChanged();
}

void RavelWebViewItem::handleExitHtmlFullscreenFromWeb()
{
    if (m_pageView && m_pageView->has_traversable())
        m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::No);
    if (!m_htmlFullscreen)
        return;
    m_htmlFullscreen = false;
    emit htmlFullscreenChanged();
}

void RavelWebViewItem::exitHtmlFullscreen()
{
    bool const wasFullscreen = m_htmlFullscreen;
    m_htmlFullscreen = false;
    if (m_pageView && m_pageView->has_traversable()) {
        if (wasFullscreen || m_pageView->is_fullscreen() == Web::ViewportIsFullscreen::Yes) {
            m_pageView->exit_fullscreen();
            m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::No);
        }
    }
    if (wasFullscreen)
        emit htmlFullscreenChanged();
}

void RavelWebViewItem::setHtmlFullscreenForTesting(bool fullscreen)
{
    if (fullscreen)
        handleEnterHtmlFullscreen();
    else
        handleExitHtmlFullscreenFromWeb();
}

bool RavelWebViewItem::isViewportFullscreenForTesting() const
{
    return m_pageView && m_pageView->is_fullscreen() == Web::ViewportIsFullscreen::Yes;
}

}
