#include "GlassBridge.h"

#include "WaylandGpu.h"

#include <QGuiApplication>
#include <QQuickWindow>
#include <QWindow>

#include <cstring>

#if defined(RAVEL_HAS_WAYLAND_CLIENT)
#    include <wayland-client.h>
#    if defined(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
#        pragma GCC diagnostic push
#        pragma GCC diagnostic ignored "-Wcast-qual"
#        include <ext-background-effect-v1-client-protocol.h>
#        pragma GCC diagnostic pop
#    endif
#endif

namespace Ravel {

namespace {

bool env_non_empty(char const* name)
{
    QByteArray const value = qgetenv(name);
    return !value.trimmed().isEmpty();
}

#if defined(RAVEL_HAS_WAYLAND_CLIENT) && defined(RAVEL_HAS_EXT_BACKGROUND_EFFECT)

struct BlurProbeResult {
    bool probed { false };
    bool extBackgroundEffectBlurSupported { false };
    wl_compositor* compositor { nullptr };
    ext_background_effect_manager_v1* extManager { nullptr };
};

void handle_ext_bg_capabilities(void* data, ext_background_effect_manager_v1*, uint32_t flags)
{
    auto& state = *static_cast<BlurProbeResult*>(data);
    state.extBackgroundEffectBlurSupported = (flags & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR) != 0;
}

ext_background_effect_manager_v1_listener const s_ext_bg_listener {
    .capabilities = handle_ext_bg_capabilities,
};

void handle_probe_global(void* data, wl_registry* registry, uint32_t name, char const* interface, uint32_t version)
{
    auto& state = *static_cast<BlurProbeResult*>(data);
    if (std::strcmp(interface, "wl_compositor") == 0 && !state.compositor) {
        state.compositor = static_cast<wl_compositor*>(
            wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4));
    } else if (std::strcmp(interface, "ext_background_effect_manager_v1") == 0 && !state.extManager) {
        state.extManager = static_cast<ext_background_effect_manager_v1*>(
            wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1));
        if (state.extManager)
            ext_background_effect_manager_v1_add_listener(state.extManager, &s_ext_bg_listener, &state);
    }
}

void handle_probe_global_remove(void*, wl_registry*, uint32_t)
{
}

wl_registry_listener const s_probe_registry_listener {
    .global = handle_probe_global,
    .global_remove = handle_probe_global_remove,
};

BlurProbeResult const& probe_wayland_blur_globals()
{
    static BlurProbeResult result;
    if (result.probed)
        return result;

    auto* waylandApp = wayland_application();
    wl_display* display = waylandApp ? waylandApp->display() : nullptr;
    if (!display)
        return result;

    result.probed = true;
    result.compositor = waylandApp->compositor();

    // Probe on a private event queue so Qt's own Wayland event queue is never polluted.
    wl_event_queue* queue = wl_display_create_queue(display);
    if (!queue)
        return result;

    auto* displayWrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
    if (!displayWrapper) {
        wl_event_queue_destroy(queue);
        return result;
    }
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(displayWrapper), queue);

    wl_registry* registry = wl_display_get_registry(displayWrapper);
    if (registry) {
        wl_registry_add_listener(registry, &s_probe_registry_listener, &result);
        wl_display_roundtrip_queue(display, queue);
        if (result.extManager) {
            wl_display_roundtrip_queue(display, queue);
            WaylandRegistry::move_to_qt_queue(result.extManager);
        }
        wl_registry_destroy(registry);
    }

    wl_proxy_wrapper_destroy(displayWrapper);
    wl_event_queue_destroy(queue);
    return result;
}

#endif

}

struct GlassBridge::WaylandBlurState {
    QPointer<QWindow> window;
#if defined(RAVEL_HAS_WAYLAND_CLIENT) && defined(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    wl_surface* surface { nullptr };
    ext_background_effect_surface_v1* effectSurface { nullptr };
    QRect lastWindowRect;
    QRect lastCanvasRect;
#endif
};

GlassBridge::GlassBridge(QObject* parent)
    : QObject(parent)
    , m_blurState(new WaylandBlurState)
{
}

GlassBridge::~GlassBridge()
{
    clearBlurRegion();
    delete m_blurState;
    m_blurState = nullptr;
}

bool GlassBridge::isWaylandPlatform()
{
    return QGuiApplication::instance()
        && QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
}

bool GlassBridge::isOffscreenPlatform()
{
    return QGuiApplication::instance()
        && QGuiApplication::platformName() == QStringLiteral("offscreen");
}

void GlassBridge::configureAlphaBuffer(QString const& glassMode)
{
    if (isOffscreenPlatform())
        return;
    if (glassMode.compare(QStringLiteral("off"), Qt::CaseInsensitive) == 0)
        return;
    QQuickWindow::setDefaultAlphaBuffer(true);
}

bool GlassBridge::compositorBlurSupportedForCapabilities(
    bool waylandPlatform,
    bool offscreen,
    bool hasActiveExtBackgroundEffectBlur,
    bool hasHyprlandSignature)
{
    if (!waylandPlatform || offscreen)
        return false;
    return hasActiveExtBackgroundEffectBlur || hasHyprlandSignature;
}

bool GlassBridge::compositorSupportsBlur()
{
    bool const wayland = isWaylandPlatform();
    bool const offscreen = isOffscreenPlatform();
    if (!wayland || offscreen)
        return false;

    bool hasActiveExtBlur = false;
#if defined(RAVEL_HAS_WAYLAND_CLIENT) && defined(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    auto const& probe = probe_wayland_blur_globals();
    hasActiveExtBlur = probe.extManager != nullptr
        && probe.compositor != nullptr
        && probe.extBackgroundEffectBlurSupported;
#endif

    // Hyprland blurs translucent Wayland surfaces natively without an explicit blur request.
    bool const hasHyprland = env_non_empty("HYPRLAND_INSTANCE_SIGNATURE");
    return compositorBlurSupportedForCapabilities(wayland, offscreen, hasActiveExtBlur, hasHyprland);
}

bool GlassBridge::resolveGlassAvailable(QString const& glassMode, bool compositorBlurSupported, bool offscreen)
{
    if (offscreen)
        return false;
    QString const mode = glassMode.trimmed().toLower();
    if (mode == QStringLiteral("off"))
        return false;
    if (mode == QStringLiteral("on"))
        return true;
    return compositorBlurSupported;
}

bool GlassBridge::isTilingDesktopForEnv(
    QString const& currentDesktop,
    QString const& sessionDesktop,
    bool hasHyprlandSignature,
    bool hasSwaySocket,
    bool hasNiriSocket)
{
    if (hasHyprlandSignature || hasSwaySocket || hasNiriSocket)
        return true;

    QString const combined = (currentDesktop + QLatin1Char(':') + sessionDesktop).toLower();
    static QStringList const tilingTokens {
        QStringLiteral("hyprland"),
        QStringLiteral("sway"),
        QStringLiteral("niri"),
        QStringLiteral("river"),
        QStringLiteral("i3"),
        QStringLiteral("bspwm"),
        QStringLiteral("dwm"),
        QStringLiteral("awesome"),
        QStringLiteral("xmonad"),
        QStringLiteral("qtile"),
    };

    for (QString const& token : tilingTokens) {
        if (combined.contains(token))
            return true;
    }
    return false;
}

bool GlassBridge::isTilingDesktop()
{
    return isTilingDesktopForEnv(
        QString::fromLocal8Bit(qgetenv("XDG_CURRENT_DESKTOP")),
        QString::fromLocal8Bit(qgetenv("XDG_SESSION_DESKTOP")),
        env_non_empty("HYPRLAND_INSTANCE_SIGNATURE"),
        env_non_empty("SWAYSOCK"),
        env_non_empty("NIRI_SOCKET"));
}

QString GlassBridge::resolveWindowControls(QString const& configuredMode, bool tilingDesktop)
{
    QString const mode = configuredMode.trimmed().toLower();
    if (mode == QStringLiteral("none") || mode == QStringLiteral("left") || mode == QStringLiteral("right"))
        return mode;
    return tilingDesktop ? QStringLiteral("none") : QStringLiteral("right");
}

void GlassBridge::ensureNormalTiledWindow(QWindow* window)
{
    if (!window)
        return;

    // Explicitly strip both FullScreen and Maximized states so Qt 6 Wayland reliably emits
    // xdg_toplevel::unset_fullscreen AND unset_maximized (preventing Hyprland monocle lock).
    Qt::WindowStates const currentStates = window->windowStates();
    Qt::WindowStates const normalStates = currentStates & ~(Qt::WindowFullScreen | Qt::WindowMaximized);
    if (normalStates != currentStates)
        window->setWindowStates(normalStates);

    if (window->flags().testFlag(Qt::WindowStaysOnTopHint))
        window->setFlag(Qt::WindowStaysOnTopHint, false);

    if (window->visibility() != QWindow::Hidden)
        window->showNormal();

    // Request a clean surface update/commit so tiling Wayland compositors immediately re-tile siblings.
    window->requestUpdate();
    if (auto* quickWindow = qobject_cast<QQuickWindow*>(window))
        quickWindow->update();
}

void GlassBridge::updateBlurRegion(QWindow* window, QRect const& canvasRect, bool glassEnabled)
{
    if (!m_blurState)
        return;
#if defined(RAVEL_HAS_WAYLAND_CLIENT) && defined(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    if (!glassEnabled || !window || !isWaylandPlatform()) {
        clearBlurRegion();
        return;
    }

    auto const& probe = probe_wayland_blur_globals();
    if (!probe.extManager || !probe.extBackgroundEffectBlurSupported || !probe.compositor)
        return;

    wl_surface* surface = wayland_surface_for_window(*window);
    if (!surface)
        return;

    QRect const windowRect(0, 0, window->width(), window->height());
    if (windowRect.isEmpty())
        return;

    if (m_blurState->surface != surface) {
        clearBlurRegion();
        m_blurState->surface = surface;
        m_blurState->window = window;
        m_blurState->effectSurface = ext_background_effect_manager_v1_get_background_effect(probe.extManager, surface);
    }

    if (!m_blurState->effectSurface)
        return;

    if (m_blurState->lastWindowRect == windowRect && m_blurState->lastCanvasRect == canvasRect)
        return;

    wl_region* region = wl_compositor_create_region(probe.compositor);
    if (!region)
        return;

    wl_region_add(region, windowRect.x(), windowRect.y(), windowRect.width(), windowRect.height());
    if (!canvasRect.isEmpty())
        wl_region_subtract(region, canvasRect.x(), canvasRect.y(), canvasRect.width(), canvasRect.height());

    ext_background_effect_surface_v1_set_blur_region(m_blurState->effectSurface, region);
    wl_region_destroy(region);

    m_blurState->lastWindowRect = windowRect;
    m_blurState->lastCanvasRect = canvasRect;
#else
    Q_UNUSED(window);
    Q_UNUSED(canvasRect);
    Q_UNUSED(glassEnabled);
#endif
}

void GlassBridge::clearBlurRegion()
{
    if (!m_blurState)
        return;
#if defined(RAVEL_HAS_WAYLAND_CLIENT) && defined(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    if (m_blurState->effectSurface) {
        ext_background_effect_surface_v1_destroy(m_blurState->effectSurface);
        m_blurState->effectSurface = nullptr;
    }
    m_blurState->surface = nullptr;
    m_blurState->lastWindowRect = {};
    m_blurState->lastCanvasRect = {};
#endif
    m_blurState->window = nullptr;
}

}
