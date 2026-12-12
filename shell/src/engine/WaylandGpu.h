#pragma once

#include <AK/ByteString.h>
#include <AK/Noncopyable.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Span.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibGfx/GpuDeviceIdentity.h>

#include <sys/types.h>

class QWindow;

struct wl_display;
struct wl_event_queue;
struct wl_interface;
struct wl_registry;
struct wl_surface;

namespace QNativeInterface {
struct QWaylandApplication;
}

namespace Ravel {

struct WaylandCompositorDevice {
    dev_t device { 0 };
    // The DRM format modifiers of opaque 32-bit RGB dma-bufs importable on this device.
    Vector<u64> xrgb8888_modifiers;
};

struct PresentationGpuInfo {
    dev_t drm_device { 0 };
    Gfx::GpuDeviceIdentity identity;
    Vector<u64> drm_format_modifiers;
    ByteString device_name;
    u32 vendor_id { 0 };
    u32 device_id { 0 };
};

// Returns Qt's native Wayland application interface, or nullptr off Wayland / headless.
QNativeInterface::QWaylandApplication* wayland_application();

// Returns the wl_surface* of an existing native Wayland QWindow (does not force-create one).
wl_surface* wayland_surface_for_window(QWindow const&);

// Binds Wayland globals on a private event queue so Qt's own Wayland queue is never polluted.
class WaylandRegistry {
    AK_MAKE_NONCOPYABLE(WaylandRegistry);
    AK_MAKE_NONMOVABLE(WaylandRegistry);

public:
    AK_ALLOC_WITH_KMALLOC;

    static OwnPtr<WaylandRegistry> create();
    ~WaylandRegistry();

    template<typename T>
    T* bind(wl_interface const& interface, u32 version)
    {
        return static_cast<T*>(bind_proxy(interface, version));
    }

    void roundtrip();

    // Moves a bound proxy onto Qt's default Wayland queue so Qt dispatches its events on the UI thread.
    static void move_to_qt_queue(void* proxy);

private:
    explicit WaylandRegistry(wl_display*);

    void* bind_proxy(wl_interface const&, u32 version);

    struct Global {
        u32 name { 0 };
        ByteString interface;
        u32 version { 0 };
    };

    wl_display* m_display { nullptr };
    wl_event_queue* m_queue { nullptr };
    wl_display* m_display_on_queue { nullptr };
    wl_registry* m_registry { nullptr };
    Vector<Global> m_globals;
};

// Queries zwp_linux_dmabuf_v1 v4 default feedback for the Wayland compositor's main DRM device
// and importable DRM_FORMAT_XRGB8888 modifiers. Returns empty off Wayland or without v4 feedback.
Optional<WaylandCompositorDevice> wayland_compositor_main_device();

// Resolves the Wayland compositor's main DRM device (or LADYBIRD_RENDER_DEVICE) to a Vulkan physical
// device via VK_EXT_physical_device_drm. Returns empty gracefully off Wayland, offscreen, or without Vulkan.
Optional<PresentationGpuInfo> const& presentation_gpu_info();
Optional<Gfx::GpuDeviceIdentity> presentation_gpu_device();
Vector<u64> presentation_drm_format_modifiers();

// Pure helpers (unit-tested in ravel-presentation-tests):
// Returns the modifier to hand the Wayland compositor for a dma-buf of the given layout,
// or empty if the compositor cannot import it.
Optional<u64> wayland_modifier_for_layout(u64 modifier, ReadonlySpan<u64> importable_modifiers);

// Maps alpha-bearing 32-bit DRM formats to opaque equivalents so the Wayland compositor can
// skip blending and enable direct scan-out.
u32 opaque_drm_format(u32 drm_format);

// Returns true when RAVEL_DEBUG_GRAPHICS=1 (or non-empty/non-zero) is set.
bool debug_graphics_enabled();

}
