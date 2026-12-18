#pragma once

#include <AK/Span.h>
#include <AK/Types.h>
#include <AK/Vector.h>

#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

class QQuickWindow;
class QSGTexture;

namespace Ravel {

// Pure plane descriptor for EGL_LINUX_DMA_BUF_EXT import.
struct DmaBufPlaneSpec {
    int fd { -1 };
    u32 offset { 0 };
    u32 pitch { 0 };
};

// Identity key for caching zero-copy imported EGLImage + GLuint + QSGTexture objects.
struct DmaBufCacheKey {
    void const* shared_image_buffer { nullptr };
    u64 device { 0 };
    u64 inode { 0 };
    int width { 0 };
    int height { 0 };
    u32 drm_format { 0 };
    u64 modifier { 0 };

    bool operator==(DmaBufCacheKey const&) const = default;
};

struct BackingStoreId {
    u64 page_id { 0 };
    i32 bitmap_id { -1 };

    bool operator==(BackingStoreId const&) const = default;
};

struct EglDmaBufCapabilities {
    bool available { false };
    bool has_image_base { false };
    bool has_dmabuf_import { false };
    bool has_dmabuf_modifiers { false };
    bool has_gl_oes_egl_image { false };
    QString egl_vendor;
    QString gl_renderer;
    QString unavailable_reason;
};

// Shared thread-safe lease state between GUI thread (RavelWebViewItem) and render thread
// (DmaBufTextureImporter inside the QSGNode). Prevents ladybird-gpu from overwriting a dma-buf
// while Qt Quick's GPU pipeline is still sampling it.
class QtDmaBufLeaseTracker {
public:
    void set_pending_store(BackingStoreId store);
    void clear_pending_store();

    void mark_bound_store(BackingStoreId store, void const* owner = nullptr);
    void add_in_flight_store(BackingStoreId store, void const* owner = nullptr);
    void remove_in_flight_stores(ReadonlySpan<BackingStoreId> completed, void const* owner = nullptr);
    void clear_all_render_thread_stores(void const* owner = nullptr);

    bool holds(u64 page_id, i32 bitmap_id) const;
    Vector<BackingStoreId> all_held_stores() const;

    std::atomic<u64> import_count { 0 };
    std::atomic<u64> cache_hit_count { 0 };

private:
    struct OwnedStore {
        void const* owner { nullptr };
        BackingStoreId store;
    };

    mutable std::mutex m_mutex;
    BackingStoreId m_pending_store;
    Vector<OwnedStore> m_bound_stores;
    Vector<OwnedStore> m_in_flight_stores;
};

// Pure helpers (unit-tested in ravel-presentation-tests without requiring a live GPU).
bool is_wayland_subsurface_forced();
// True when Qt Quick draws with its software renderer (RAV-58: no OpenGL driver, or QT_QUICK_BACKEND).
bool is_software_scene_graph_requested();
bool is_qt_dmabuf_enabled_for_platform();
Vector<int> build_egl_dmabuf_attributes(
    int width,
    int height,
    u32 drm_format,
    u64 modifier,
    bool include_modifiers,
    ReadonlySpan<DmaBufPlaneSpec> planes);

// Probes EGL_EXT_image_dma_buf_import + GL_OES_EGL_image availability on the current
// OpenGL/EGL context (or via a temporary QOffscreenSurface on GUI thread for diagnostics).
EglDmaBufCapabilities probe_egl_dmabuf_capabilities();

// Render-thread zero-copy EGL dma-buf texture importer & cache.
// MUST be used and destroyed strictly on the Qt Quick render thread with the OpenGL/EGL
// context current (e.g. owned by RavelWebViewItem's root QSGNode).
class DmaBufTextureImporter {
public:
    explicit DmaBufTextureImporter(std::shared_ptr<QtDmaBufLeaseTracker> lease_tracker);
    ~DmaBufTextureImporter();

    DmaBufTextureImporter(DmaBufTextureImporter const&) = delete;
    DmaBufTextureImporter& operator=(DmaBufTextureImporter const&) = delete;

    struct ImportResult {
        QSGTexture* texture { nullptr };
        bool cache_hit { false };
        QString error;
    };

    // Imports (or retrieves from cache) a dma-buf as a zero-copy QSGTexture on the render thread.
    ImportResult import_or_get(
        QQuickWindow& window,
        DmaBufCacheKey const& key,
        ReadonlySpan<DmaBufPlaneSpec> planes);

    // Records which backing store is now bound to the active scene graph node.
    // If switching away from a previous backing store:
    // - When a draw fence recorded on frameSwapped (after Qt RHI submitted that frame's GL
    //   draws) is already signaled, returns that store immediately so the GUI thread can
    //   release it before the new frame renders.
    // - Otherwise destroys any unsignaled draw fence, inserts a fresh GPU fence at sync
    //   time, and tracks the previous store in flight (same fallback when fences are unavailable).
    Vector<BackingStoreId> set_active_binding(QSGTexture* texture, BackingStoreId store);

    // Records a GPU completion fence after Qt Quick's RHI backend has submitted and swapped
    // the frame that sampled the currently bound backing store (called from QQuickWindow::frameSwapped).
    void record_active_draw_fence();

    struct FenceHooksForTesting {
        std::function<void*()> create_fence;
        std::function<void(void*)> destroy_fence;
        std::function<bool(void*, u64)> is_signaled;
    };
    void set_fence_hooks_for_testing(FenceHooksForTesting hooks);

    // Retires any cached textures whose backing SharedImageBuffer is no longer alive.
    void prune_except(ReadonlySpan<void const*> live_shared_image_buffers);

    // Polls GPU fences non-blockingly (0 ns timeout) on the render thread, destroys any
    // completed retired textures, and returns backing store IDs whose GPU reads have finished.
    Vector<BackingStoreId> poll_completed_releases(bool flush_commands = false);

    bool has_in_flight_releases() const;
    size_t cached_entry_count() const { return m_cache.size(); }

    // Destroys all cached EGLImages, GL textures, QSGTextures, and fences on the render thread.
    Vector<BackingStoreId> destroy_all_resources();

private:
    struct CachedTexture {
        DmaBufCacheKey key;
        void* egl_display { nullptr };
        void* egl_image { nullptr };
        unsigned int gl_texture { 0 };
        QSGTexture* qsg_texture { nullptr };
    };

    struct RetiredTexture {
        CachedTexture resource;
        void* gl_sync { nullptr };
    };

    struct InFlightStore {
        BackingStoreId store;
        void* gl_sync { nullptr };
    };

    bool ensure_egl_functions_resolved(QString& error_out);
    void* create_gpu_fence() const;
    void destroy_gpu_fence(void* sync) const;
    bool is_gpu_fence_signaled(void* sync, u64 timeout_ns) const;
    void destroy_cached_texture(CachedTexture& resource);

    std::shared_ptr<QtDmaBufLeaseTracker> m_lease_tracker;
    bool m_egl_probed { false };
    bool m_egl_supported { false };
    bool m_supports_modifiers { false };
    QString m_egl_unavailable_reason;

    void* m_egl_display { nullptr };
    void* m_fn_egl_create_image { nullptr };
    void* m_fn_egl_destroy_image { nullptr };
    void* m_fn_gl_egl_image_target_texture_2d { nullptr };

    QSGTexture* m_active_texture { nullptr };
    BackingStoreId m_active_store;
    void* m_active_draw_fence { nullptr };
    FenceHooksForTesting m_fence_hooks;
    std::vector<CachedTexture> m_cache;
    std::vector<RetiredTexture> m_retired_textures;
    std::vector<InFlightStore> m_in_flight_stores;
};

}
