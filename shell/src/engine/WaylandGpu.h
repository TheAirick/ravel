#pragma once

#include <AK/ByteString.h>
#include <AK/Noncopyable.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Span.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibGfx/GpuDeviceIdentity.h>

#include <chrono>
#include <future>
#include <sys/types.h>

class QByteArray;
class QString;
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

// Starts resolving the presentation GPU without blocking the calling (GUI) thread for Vulkan.
// The compositor's DRM device is queried here; matching it to a Vulkan device happens on a worker
// thread, and is skipped when $XDG_CACHE_HOME/ravel/gpu.json was written for the same device and
// the same Vulkan drivers. Call it once the QGuiApplication exists. Later calls do nothing.
void start_presentation_gpu_probe();

// Where the presentation GPU came from: "cache", "probe", "timeout" (the probe took longer than
// 30 s, a hang guard, so the helpers pick their default GPU), or "none" (no device, or not started).
char const* presentation_gpu_source();

// Resolves the Wayland compositor's main DRM device (or LADYBIRD_RENDER_DEVICE) to a Vulkan physical
// device via VK_EXT_physical_device_drm. Returns empty gracefully off Wayland, offscreen, or without Vulkan.
// Starts the probe if needed and waits for it, at most 30 s.
Optional<PresentationGpuInfo> const& presentation_gpu_info();
Optional<Gfx::GpuDeviceIdentity> presentation_gpu_device();
Vector<u64> presentation_drm_format_modifiers();

// Pure helpers (unit-tested in ravel-presentation-tests):
// Returns the modifier to hand the Wayland compositor for a dma-buf of the given layout,
// or empty if the compositor cannot import it.
Optional<u64> wayland_modifier_for_layout(u64 modifier, ReadonlySpan<u64> importable_modifiers);

// Maps alpha-bearing 32-bit DRM formats to opaque equivalents so the Wayland compositor can
// skip blending and enable direct scan-out.
bool valid_dma_buf_plane(int width, int height, u32 format, u32 pitch, u32 offset, u64 size);
u32 opaque_drm_format(u32 drm_format);

// Pure helpers for the presentation GPU cache (unit-tested in ravel-presentation-tests).
// The fingerprint of everything that can change which Vulkan device and driver back a DRM device:
// the device's sysfs path (its PCI address) and identity, its kernel driver, the kernel release,
// the Vulkan driver environment variables, and every ICD manifest the loader would read (path,
// target, size, mtime, inode, contents) plus the driver library it names when that is an absolute
// path. Returns a hex SHA-256. The second form reads sysfs under sysfs_root (tests).
QByteArray presentation_gpu_cache_key(dev_t drm_device);
QByteArray presentation_gpu_cache_key(dev_t drm_device, QString const& sysfs_root);
// Reads a cached entry. Returns empty unless the file is a small (64 KiB) regular file holding an
// entry for exactly this key; anything else (a FIFO, a directory) is refused without blocking.
Optional<PresentationGpuInfo> read_presentation_gpu_cache(QString const& path, QByteArray const& key, dev_t drm_device);
// Writes the entry atomically, readable by the owner only.
bool write_presentation_gpu_cache(QString const& path, QByteArray const& key, PresentationGpuInfo const&);
// Waits up to `timeout` for a probe running on another thread. On timeout returns empty and sets
// timed_out; the probe is left to finish on its own.
Optional<PresentationGpuInfo> wait_for_presentation_gpu(std::future<Optional<PresentationGpuInfo>>& pending, std::chrono::milliseconds timeout, bool& timed_out);

// Returns true when RAVEL_DEBUG_GRAPHICS=1 (or non-empty/non-zero) is set.
bool debug_graphics_enabled();

}
