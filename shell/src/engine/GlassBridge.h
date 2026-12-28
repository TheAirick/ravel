#pragma once

#include <QObject>
#include <QRect>
#include <QString>

#include <memory>

class QQuickWindow;
class QWindow;

namespace Ravel {

// Probes Wayland compositor blur capabilities and desktop tiling/floating environment
// using standard Wayland protocols and environment conventions only (zero distro coupling).
class GlassBridge final : public QObject {
    Q_OBJECT

public:
    explicit GlassBridge(QObject* parent = nullptr);
    ~GlassBridge() override;

    // Must be called before creating the QQuickWindow so Qt requests an ARGB visual
    // when glass translucency may be used.
    static void configureAlphaBuffer(QString const& glassMode);

    static bool isWaylandPlatform();
    static bool isOffscreenPlatform();

    // Probes Wayland blur availability. Only reports true when blur is genuinely active/requested:
    // 1) ext_background_effect_manager_v1 is compiled in, bound, and advertises CAPABILITY_BLUR
    // 2) Hyprland native translucent window blur (HYPRLAND_INSTANCE_SIGNATURE)
    // Otherwise returns false so compositors without an active blur request (KWin without
    // ext_background_effect_v1, Mutter, plain Sway, offscreen) fall back cleanly to opaque alpha = 1.0.
    static bool compositorSupportsBlur();

    // Pure resolution helpers (unit-tested directly).
    static bool compositorBlurSupportedForCapabilities(
        bool waylandPlatform,
        bool offscreen,
        bool hasActiveExtBackgroundEffectBlur,
        bool hasHyprlandSignature);
    static bool resolveGlassAvailable(QString const& glassMode, bool compositorBlurSupported, bool offscreen);
    static bool isTilingDesktopForEnv(
        QString const& currentDesktop,
        QString const& sessionDesktop,
        bool hasHyprlandSignature,
        bool hasSwaySocket,
        bool hasNiriSocket);
    static bool isTilingDesktop();
    static QString resolveWindowControls(QString const& configuredMode, bool tilingDesktop);
    static void ensureNormalTiledWindow(QWindow* window);

    // Requests compositor blur behind the window minus the opaque web canvas rect
    // when ext_background_effect_manager_v1 is supported.
    void updateBlurRegion(QWindow* window, QRect const& canvasRect, bool glassEnabled);
    void clearBlurRegion();

private:
    struct WaylandBlurState;
    std::unique_ptr<WaylandBlurState> m_blurState;
};

}
