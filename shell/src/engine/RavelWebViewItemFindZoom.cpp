#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "StringUtils.h"

#include <AK/ScopeGuard.h>
#include <LibWebView/Application.h>
#include <LibWebView/Settings.h>

#include <algorithm>
#include <cmath>

namespace Ravel {

// Find in page, zoom, and turning page positions into view positions.

void RavelWebViewItem::resetFindState()
{
    if (m_findMatchIndex == -1 && m_findMatchCount == 0 && m_findQuery.isEmpty())
        return;
    m_findMatchIndex = -1;
    m_findMatchCount = 0;
    m_findQuery.clear();
    emit findInPageChanged();
}

void RavelWebViewItem::findInPage(QString const& query, bool caseSensitive)
{
    if (query.isEmpty()) {
        endFindInPage();
        return;
    }
    m_findQuery = query.left(512);
    if (m_findQuery.back().isHighSurrogate())
        m_findQuery.chop(1);
    m_findMatchIndex = -1;
    m_findMatchCount = 0;
    emit findInPageChanged();
    if (!m_pageView)
        return;
    auto const sensitivity = caseSensitive
        ? CaseSensitivity::CaseSensitive
        : CaseSensitivity::CaseInsensitive;
    m_pageView->find_in_page(utf16_string_from_qstring(m_findQuery), sensitivity);
}

void RavelWebViewItem::findNext()
{
    if (m_findQuery.isEmpty() || !m_pageView)
        return;
    m_pageView->find_in_page_next_match();
}

void RavelWebViewItem::findPrevious()
{
    if (m_findQuery.isEmpty() || !m_pageView)
        return;
    m_pageView->find_in_page_previous_match();
}

void RavelWebViewItem::endFindInPage()
{
    if (m_pageView)
        m_pageView->find_in_page_end();
    resetFindState();
}

namespace {

double normalize_zoom_level(double zoom)
{
    if (!std::isfinite(zoom))
        return RavelWebViewItem::kDefaultZoomLevel;
    double const clamped = std::clamp(zoom, RavelWebViewItem::kMinZoomLevel, RavelWebViewItem::kMaxZoomLevel);
    return std::round(clamped * 100.0) / 100.0;
}

QString normalize_host_for_compare(QString host)
{
    host = host.trimmed().toLower();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() > 2)
        host = host.mid(1, host.size() - 2);
    return host;
}

}

double RavelWebViewItem::zoomLevel() const
{
    if (m_pageView)
        return normalize_zoom_level(m_pageView->zoom_level());
    return m_zoomLevel;
}

QString RavelWebViewItem::committedUrl() const
{
    if (m_pageView && m_pageView->has_traversable()) {
        QString const live = qstring_from_ak_string(m_pageView->url().serialize());
        if (!live.isEmpty())
            return live;
    }
    return m_url;
}

bool RavelWebViewItem::isCommittedHostMatching(QString const& targetUrl) const
{
    if (!m_pageView)
        return true;
    QString const committedHost = normalize_host_for_compare(
        qstring_from_ak_string(m_pageView->current_host_for_settings()));
    QString const targetHost = normalize_host_for_compare(
        QUrl(targetUrl.trimmed()).host());
    return committedHost == targetHost;
}

void RavelWebViewItem::syncEngineHostZoomSetting(double zoom)
{
    if (!m_pageView || !WebView::Application::is_initialized())
        return;
    auto const host = m_pageView->current_host_for_settings();
    if (host.is_empty())
        return;
    auto const isPriv = m_pageView->is_private();
    auto& settings = WebView::Application::the().settings();
    if (std::abs(settings.zoom_for_host(host, isPriv) - zoom) < 0.005)
        return;
    bool const prevSync = m_syncingEngineZoom;
    m_syncingEngineZoom = true;
    ScopeGuard restoreSync = [this, prevSync] { m_syncingEngineZoom = prevSync; };
    settings.set_zoom_for_host(host, zoom, isPriv);
}

void RavelWebViewItem::handleEngineZoomChanged()
{
    if (!m_pageView || m_syncingEngineZoom)
        return;
    double const raw = m_pageView->zoom_level();
    double const clamped = normalize_zoom_level(raw);
    if (std::abs(raw - clamped) >= 0.005) {
        m_syncingEngineZoom = true;
        m_pageView->set_zoom(clamped);
        m_syncingEngineZoom = false;
    }
    double const actual = normalize_zoom_level(m_pageView->zoom_level());
    bool const changed = std::abs(m_zoomLevel - actual) >= 0.001;
    if (changed) {
        m_zoomLevel = actual;
        emit zoomLevelChanged();
    }
    if (!m_inShellZoomCall && !m_applyingSavedZoom && changed) {
        // In Ladybird's zoom_in()/zoom_out(), update_zoom() runs before set_zoom_for_host(),
        // so this view's own Ctrl+wheel step sees the old value in WebView::Settings.
        // Engine broadcasts (content_settings_changed -> apply_zoom_for_current_host) already
        // wrote the new value into WebView::Settings before calling update_zoom().
        bool matchesEngineHostSetting = false;
        if (WebView::Application::is_initialized()) {
            auto const host = m_pageView->current_host_for_settings();
            if (!host.is_empty()) {
                auto const isPriv = m_pageView->is_private();
                double const stored = normalize_zoom_level(
                    WebView::Application::the().settings().zoom_for_host(host, isPriv));
                matchesEngineHostSetting = std::abs(stored - actual) < 0.005;
            }
        }
        bool const fromWheel = m_hasRecentCtrlWheel
            && m_lastCtrlWheelTimer.elapsed() < 1500
            && !matchesEngineHostSetting;
        if (fromWheel) {
            emit zoomChangedByUser(m_zoomLevel);
            emit zoomActionCompleted(m_zoomLevel, QStringLiteral("wheel"));
        }
    }
}

void RavelWebViewItem::setZoomLevelInternal(double zoom, bool notifyUser, QString const& source, QString const& targetUrl)
{
    bool const prevShell = m_inShellZoomCall;
    bool const prevSaved = m_applyingSavedZoom;
    if (notifyUser)
        m_inShellZoomCall = true;
    else
        m_applyingSavedZoom = true;
    ScopeGuard restoreFlags = [this, prevShell, prevSaved] {
        m_inShellZoomCall = prevShell;
        m_applyingSavedZoom = prevSaved;
    };

    double const rounded = normalize_zoom_level(zoom);
    if (m_pageView) {
        if (notifyUser && std::abs(rounded - kDefaultZoomLevel) < 0.005) {
            m_pageView->reset_zoom();
        } else {
            m_pageView->set_zoom(rounded);
            QString const effectiveUrl = !targetUrl.isEmpty() ? targetUrl : m_url;
            if (notifyUser || isCommittedHostMatching(effectiveUrl))
                syncEngineHostZoomSetting(rounded);
        }
    }
    double const applied = m_pageView
        ? normalize_zoom_level(m_pageView->zoom_level())
        : rounded;
    if (std::abs(m_zoomLevel - applied) >= 0.001) {
        m_zoomLevel = applied;
        emit zoomLevelChanged();
    }
    if (notifyUser) {
        emit zoomChangedByUser(m_zoomLevel);
        emit zoomActionCompleted(m_zoomLevel, source);
    }
}

double RavelWebViewItem::zoomIn(QString const& source)
{
    setZoomLevelInternal(zoomLevel() + 0.10, /*notifyUser=*/true, source);
    return zoomLevel();
}

double RavelWebViewItem::zoomOut(QString const& source)
{
    setZoomLevelInternal(zoomLevel() - 0.10, /*notifyUser=*/true, source);
    return zoomLevel();
}

double RavelWebViewItem::resetZoom(QString const& source)
{
    setZoomLevelInternal(kDefaultZoomLevel, /*notifyUser=*/true, source);
    return zoomLevel();
}

double RavelWebViewItem::setZoomLevel(double zoom, QString const& source)
{
    setZoomLevelInternal(zoom, /*notifyUser=*/true, source);
    return zoomLevel();
}

void RavelWebViewItem::applySavedZoomLevel(double zoom, QString const& targetUrl)
{
    setZoomLevelInternal(zoom, /*notifyUser=*/false, QStringLiteral("saved"), targetUrl);
}

QPointF RavelWebViewItem::mapDevicePointToLogicalItem(
    QPointF devicePoint,
    double devicePixelRatio,
    qreal itemWidth,
    qreal itemHeight)
{
    double const dpr = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    qreal const maxW = std::max<qreal>(1.0, itemWidth);
    qreal const maxH = std::max<qreal>(1.0, itemHeight);
    return QPointF(
        std::clamp<qreal>(devicePoint.x() / dpr, 0.0, maxW),
        std::clamp<qreal>(devicePoint.y() / dpr, 0.0, maxH));
}

QPoint RavelWebViewItem::mapLogicalItemPointToCss(qreal logicalX, qreal logicalY, double zoomLevel)
{
    if (logicalX < 0.0 || logicalY < 0.0)
        return QPoint(-1, -1);
    double const zoom = zoomLevel > 0.0 ? zoomLevel : 1.0;
    return QPoint(
        static_cast<int>(std::lround(logicalX / zoom)),
        static_cast<int>(std::lround(logicalY / zoom)));
}

QRectF RavelWebViewItem::mapCssRectToLogicalItem(
    QRectF cssRect,
    double zoomLevel,
    qreal itemWidth,
    qreal itemHeight)
{
    double const zoom = zoomLevel > 0.0 ? zoomLevel : 1.0;
    qreal const maxW = std::max<qreal>(1.0, itemWidth);
    qreal const maxH = std::max<qreal>(1.0, itemHeight);
    qreal const lx = std::clamp<qreal>(cssRect.x() * zoom, 0.0, maxW);
    qreal const ly = std::clamp<qreal>(cssRect.y() * zoom, 0.0, maxH);
    qreal const lw = std::clamp<qreal>(cssRect.width() * zoom, 0.0, maxW - lx);
    qreal const lh = std::clamp<qreal>(cssRect.height() * zoom, 0.0, maxH - ly);
    return QRectF(lx, ly, lw, lh);
}

} // namespace Ravel
