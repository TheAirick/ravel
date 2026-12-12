#pragma once

#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Span.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibGfx/Forward.h>
#include <LibGfx/LinuxDmaBufHandle.h>

#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QSize>

#include <sys/types.h>

class QImage;
class QWindow;

struct wl_buffer;
struct wl_compositor;
struct wl_shm;
struct wl_subcompositor;
struct wl_subsurface;
struct wl_surface;
struct wp_viewport;
struct wp_viewporter;
struct zwp_linux_buffer_params_v1;
struct zwp_linux_dmabuf_v1;

namespace Ravel {

// Zero-copy Wayland subsurface attached to a QQuickWindow's native wl_surface.
// Presents Ladybird Compositor dma-buf frames directly to the Wayland compositor via
// zwp_linux_dmabuf_v1 + wp_viewporter with an empty input region so Qt Quick keeps
// receiving all pointer, wheel, hover, and keyboard events.
class WaylandPageSurface final : public QObject {
public:
    AK_ALLOC_WITH_KMALLOC;

    static bool is_supported();
    static OwnPtr<WaylandPageSurface> create();
    ~WaylandPageSurface() override;

    struct Frame {
        Gfx::SharedImageBuffer const& shared_image_buffer;
        Gfx::LinuxDmaBufHandle const& dmabuf;
        // Modifier accepted by the Wayland compositor (from wayland_modifier_for_layout).
        u64 modifier { 0 };
        u64 page_id { 0 };
        i32 bitmap_id { -1 };
        // Source crop rectangle in dma-buf physical pixels.
        QRect source;
        // Logical coordinates relative to the parent QWindow's wl_surface.
        QPoint position;
        QSize destination;
        bool has_new_content { true };
    };

    enum class PresentResult {
        Presented,
        // wl_buffer creation is still in flight or the parent window has no wl_surface yet;
        // on_ready_to_present fires once ready.
        Pending,
        // The compositor cannot import or present this dma-buf.
        Failed,
    };

    PresentResult present(QWindow& parent, Frame const&);
    bool would_change_placement(Frame const&) const;
    bool needs_parent_commit() const { return m_position_needs_parent_commit || m_is_synchronized; }
    void hide();
    bool is_showing() const { return m_is_attached; }

    void forget_buffers_except(ReadonlySpan<Gfx::SharedImageBuffer const*> backing_stores);

    void set_synchronized(bool synchronized);
    bool is_synchronized() const { return m_is_synchronized; }
    u64 commit_count() const { return m_commit_count; }

    bool holds_backing_store(u64 page_id, i32 bitmap_id) const;

    // Shows a premultiplied ARGB8888 overlay image on a child wl_subsurface stacked above the
    // page subsurface at logical coordinates relative to the parent QWindow's wl_surface.
    // Takes effect atomically on the parent window's next commit. Returns false if unavailable.
    bool show_overlay(QWindow& parent, QImage const& image, QPoint position);
    bool move_overlay(QPoint position);
    void hide_overlay();
    bool is_overlay_showing() const { return m_overlay_is_attached; }
    u64 overlay_commit_count() const { return m_overlay_commit_count; }

    struct HeldBackingStore {
        u64 page_id { 0 };
        i32 bitmap_id { -1 };
        dev_t device { 0 };
        ino_t inode { 0 };
    };

    // Detaches any compositor-held wl_buffers so they stay alive until wl_buffer.release arrives,
    // invoking the returned release callback when each buffer is finally released.
    void retire_buffers(Function<Function<void()>(HeldBackingStore const&)> make_release_callback);

    Function<void(u64 page_id, i32 bitmap_id)> on_backing_store_released;
    Function<void()> on_ready_to_present;

private:
    struct Globals {
        wl_compositor* compositor { nullptr };
        wl_subcompositor* subcompositor { nullptr };
        wp_viewporter* viewporter { nullptr };
        zwp_linux_dmabuf_v1* dmabuf { nullptr };
        wl_shm* shm { nullptr };
    };

    enum class BufferState {
        Creating,
        Ready,
        Failed,
    };

    struct Buffer {
        AK_ALLOC_WITH_KMALLOC;

        WaylandPageSurface* surface { nullptr };
        Gfx::SharedImageBuffer const* shared_image_buffer { nullptr };
        dev_t device { 0 };
        ino_t inode { 0 };
        u64 page_id { 0 };
        i32 bitmap_id { -1 };
        u32 drm_format { 0 };
        u64 modifier { 0 };
        BufferState state { BufferState::Creating };
        zwp_linux_buffer_params_v1* params { nullptr };
        wl_buffer* buffer { nullptr };
        bool is_held_by_compositor { false };
        Function<void()> on_retired_buffer_released;
    };

    static Optional<Globals> const& cached_globals();
    explicit WaylandPageSurface(Globals);

    bool eventFilter(QObject*, QEvent*) override;

    Buffer* buffer_for(Frame const&);
    void destroy_buffer(Buffer&);
    void retire_buffer(size_t index);
    static bool forget_buffer_nobody_waits_for(Buffer&);
    bool ensure_subsurface(QWindow& parent);
    bool is_attached_to(wl_surface*) const;
    void destroy_subsurface();

    static void buffer_created(void*, zwp_linux_buffer_params_v1*, wl_buffer*);
    static void buffer_failed(void*, zwp_linux_buffer_params_v1*);
    static void buffer_released(void*, wl_buffer*);
    static void overlay_buffer_released(void*, wl_buffer*);

    Globals m_globals;
    wl_surface* m_surface { nullptr };
    wp_viewport* m_viewport { nullptr };
    wl_subsurface* m_subsurface { nullptr };

    QPointer<QWindow> m_parent;
    wl_surface* m_parent_surface { nullptr };
    u32 m_parent_surface_id { 0 };

    Optional<QPoint> m_position;
    bool m_position_needs_parent_commit { false };
    Buffer const* m_presented_buffer { nullptr };
    QRect m_presented_source;
    QSize m_presented_destination;
    bool m_is_synchronized { false };
    bool m_is_attached { false };
    u64 m_commit_count { 0 };

    Vector<NonnullOwnPtr<Buffer>> m_buffers;

    wl_surface* m_overlay_surface { nullptr };
    wp_viewport* m_overlay_viewport { nullptr };
    wl_subsurface* m_overlay_subsurface { nullptr };
    Optional<QPoint> m_overlay_position;
    bool m_overlay_is_attached { false };
    u64 m_overlay_commit_count { 0 };
    // Compositor-held overlay wl_buffers stay alive until wl_buffer.release destroys them.
    Vector<wl_buffer*> m_overlay_buffers;
};

}
