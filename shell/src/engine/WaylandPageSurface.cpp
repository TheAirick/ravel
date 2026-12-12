#include "WaylandPageSurface.h"

#include "WaylandGpu.h"

#include <LibGfx/SharedImageBuffer.h>

#include <QGuiApplication>
#include <QImage>
#include <QPlatformSurfaceEvent>
#include <QTimer>
#include <QWindow>

#include <climits>
#include <cmath>
#include <cstring>
#include <iostream>

#if defined(RAVEL_HAS_WAYLAND_DMABUF) && QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#    include <libdrm/drm_fourcc.h>
#    include <sys/mman.h>
#    include <sys/stat.h>
#    include <unistd.h>
#    include <wayland-client.h>

// Generated wayland-scanner protocol headers cast away const on listener structs.
#    pragma GCC diagnostic push
#    pragma GCC diagnostic ignored "-Wcast-qual"
#    include <linux-dmabuf-v1-client-protocol.h>
#    include <viewporter-client-protocol.h>
#    pragma GCC diagnostic pop
#endif

namespace Ravel {

#if defined(RAVEL_HAS_WAYLAND_DMABUF) && QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)

Optional<WaylandPageSurface::Globals> const& WaylandPageSurface::cached_globals()
{
    static Optional<Globals> const globals = []() -> Optional<Globals> {
        auto* application = wayland_application();
        auto* compositor = application ? application->compositor() : nullptr;
        if (!compositor)
            return {};

        auto registry = WaylandRegistry::create();
        if (!registry)
            return {};

        Globals g {
            .compositor = compositor,
            .subcompositor = registry->bind<wl_subcompositor>(wl_subcompositor_interface, 1),
            .viewporter = registry->bind<wp_viewporter>(wp_viewporter_interface, 1),
            .dmabuf = registry->bind<zwp_linux_dmabuf_v1>(zwp_linux_dmabuf_v1_interface, 3),
            .shm = registry->bind<wl_shm>(wl_shm_interface, 1),
        };
        for (void* proxy : { static_cast<void*>(g.subcompositor), static_cast<void*>(g.viewporter), static_cast<void*>(g.dmabuf), static_cast<void*>(g.shm) }) {
            if (proxy)
                WaylandRegistry::move_to_qt_queue(proxy);
        }
        if (!g.subcompositor || !g.viewporter || !g.dmabuf || !g.shm) {
            if (g.subcompositor)
                wl_subcompositor_destroy(g.subcompositor);
            if (g.viewporter)
                wp_viewporter_destroy(g.viewporter);
            if (g.dmabuf)
                zwp_linux_dmabuf_v1_destroy(g.dmabuf);
            if (g.shm)
                wl_shm_destroy(g.shm);
            return {};
        }
        return g;
    }();
    return globals;
}

bool WaylandPageSurface::is_supported()
{
    return cached_globals().has_value();
}

OwnPtr<WaylandPageSurface> WaylandPageSurface::create()
{
    auto const& globals = cached_globals();
    if (!globals.has_value())
        return nullptr;
    return adopt_own(*new WaylandPageSurface(*globals));
}

WaylandPageSurface::WaylandPageSurface(Globals globals)
    : m_globals(globals)
{
    m_surface = wl_compositor_create_surface(m_globals.compositor);
    m_viewport = wp_viewporter_get_viewport(m_globals.viewporter, m_surface);
    m_overlay_surface = wl_compositor_create_surface(m_globals.compositor);
    m_overlay_viewport = wp_viewporter_get_viewport(m_globals.viewporter, m_overlay_surface);

    // Keep an empty input region on both the page and overlay subsurfaces so Qt Quick /
    // RavelWebViewItem underneath continues receiving 100% of mouse, wheel, hover, and keyboard events.
    auto* empty_region = wl_compositor_create_region(m_globals.compositor);
    wl_surface_set_input_region(m_surface, empty_region);
    wl_surface_set_input_region(m_overlay_surface, empty_region);
    wl_region_destroy(empty_region);
}

WaylandPageSurface::~WaylandPageSurface()
{
    on_backing_store_released = nullptr;
    on_ready_to_present = nullptr;

    if (m_parent) {
        m_parent->removeEventFilter(this);
        m_parent = nullptr;
    }
    destroy_subsurface();

    for (auto& buffer : m_buffers) {
        if (buffer->state != BufferState::Creating && !buffer->is_held_by_compositor) {
            destroy_buffer(*buffer);
            continue;
        }
        // Pending params or compositor-held buffers transfer ownership to their Wayland listener,
        // which destroys the record once the server's reply or wl_buffer.release arrives.
        buffer->surface = nullptr;
        buffer->shared_image_buffer = nullptr;
        (void)buffer.leak_ptr();
    }

    for (auto* buffer : m_overlay_buffers)
        wl_buffer_destroy(buffer);
    m_overlay_buffers.clear();

    wp_viewport_destroy(m_overlay_viewport);
    wl_surface_destroy(m_overlay_surface);
    wp_viewport_destroy(m_viewport);
    wl_surface_destroy(m_surface);
}

bool WaylandPageSurface::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != m_parent)
        return false;

    if (event->type() == QEvent::PlatformSurface) {
        if (static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
            destroy_subsurface();
            return false;
        }
    } else if (event->type() != QEvent::Show && event->type() != QEvent::Expose) {
        return false;
    }

    // Qt can replace the underlying wl_surface without recreating the QWindow.
    // Re-check on the next event-loop turn so we re-attach the last frame cleanly.
    QTimer::singleShot(0, this, [this] {
        if (!m_parent || !m_parent->isVisible())
            return;

        auto* parent_surface = wayland_surface_for_window(*m_parent);
        if (is_attached_to(parent_surface))
            return;

        destroy_subsurface();

        if (parent_surface && on_ready_to_present)
            on_ready_to_present();
    });

    return false;
}

bool WaylandPageSurface::ensure_subsurface(QWindow& parent)
{
    auto* parent_surface = wayland_surface_for_window(parent);
    if (m_parent == &parent && is_attached_to(parent_surface))
        return true;

    destroy_subsurface();

    if (m_parent != &parent) {
        if (m_parent)
            m_parent->removeEventFilter(this);

        m_parent = &parent;
        parent.installEventFilter(this);
    }

    if (!parent_surface)
        return false;

    m_subsurface = wl_subcompositor_get_subsurface(m_globals.subcompositor, m_surface, parent_surface);
    if (!m_subsurface)
        return false;

    if (m_is_synchronized)
        wl_subsurface_set_sync(m_subsurface);
    else
        wl_subsurface_set_desync(m_subsurface);

    m_overlay_subsurface = wl_subcompositor_get_subsurface(m_globals.subcompositor, m_overlay_surface, parent_surface);
    if (!m_overlay_subsurface) {
        wl_subsurface_destroy(m_subsurface);
        m_subsurface = nullptr;
        return false;
    }
    // Stack the overlay subsurface strictly above the page subsurface and keep it synchronized
    // so position and buffer updates apply atomically on the parent window's next commit.
    wl_subsurface_place_above(m_overlay_subsurface, m_surface);
    wl_subsurface_set_sync(m_overlay_subsurface);

    m_parent_surface = parent_surface;
    m_parent_surface_id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(parent_surface));
    return true;
}

bool WaylandPageSurface::is_attached_to(wl_surface* parent_surface) const
{
    return parent_surface && parent_surface == m_parent_surface
        && wl_proxy_get_id(reinterpret_cast<wl_proxy*>(parent_surface)) == m_parent_surface_id;
}

void WaylandPageSurface::destroy_subsurface()
{
    if (m_subsurface) {
        wl_subsurface_destroy(m_subsurface);
        m_subsurface = nullptr;
    }
    if (m_overlay_subsurface) {
        wl_subsurface_destroy(m_overlay_subsurface);
        m_overlay_subsurface = nullptr;
    }
    m_parent_surface = nullptr;
    m_parent_surface_id = 0;
    m_position.clear();
    m_overlay_position.clear();
    m_position_needs_parent_commit = false;
    m_presented_buffer = nullptr;
    m_presented_source = {};
    m_presented_destination = {};
    hide();
    hide_overlay();
}

WaylandPageSurface::Buffer* WaylandPageSurface::buffer_for(Frame const& frame)
{
    if (frame.dmabuf.objects.is_empty() || frame.dmabuf.planes.is_empty())
        return nullptr;
    for (auto const& plane : frame.dmabuf.planes) {
        if (plane.object_index >= frame.dmabuf.objects.size())
            return nullptr;
    }

    struct stat object_stat {};
    if (fstat(frame.dmabuf.objects[0].fd(), &object_stat) < 0)
        return nullptr;

    for (size_t i = 0; i < m_buffers.size(); ++i) {
        auto& buffer = *m_buffers[i];
        if (buffer.shared_image_buffer != &frame.shared_image_buffer)
            continue;
        if (buffer.device == object_stat.st_dev && buffer.inode == object_stat.st_ino) {
            if (frame.bitmap_id >= 0 || !buffer.is_held_by_compositor) {
                buffer.page_id = frame.page_id;
                buffer.bitmap_id = frame.bitmap_id;
            }
            return &buffer;
        }
        retire_buffer(i);
        break;
    }

    auto buffer = make<Buffer>();
    buffer->surface = this;
    buffer->shared_image_buffer = &frame.shared_image_buffer;
    buffer->device = object_stat.st_dev;
    buffer->inode = object_stat.st_ino;
    buffer->page_id = frame.page_id;
    buffer->bitmap_id = frame.bitmap_id;
    buffer->drm_format = opaque_drm_format(frame.dmabuf.drm_format);
    buffer->modifier = frame.modifier;

    buffer->params = zwp_linux_dmabuf_v1_create_params(m_globals.dmabuf);
    for (size_t plane_index = 0; plane_index < frame.dmabuf.planes.size(); ++plane_index) {
        auto const& plane = frame.dmabuf.planes[plane_index];
        zwp_linux_buffer_params_v1_add(
            buffer->params,
            frame.dmabuf.objects[plane.object_index].fd(),
            static_cast<u32>(plane_index),
            plane.offset,
            plane.pitch,
            static_cast<u32>(frame.modifier >> 32),
            static_cast<u32>(frame.modifier & 0xffffffffU));
    }

    static zwp_linux_buffer_params_v1_listener const params_listener {
        .created = buffer_created,
        .failed = buffer_failed,
    };
    zwp_linux_buffer_params_v1_add_listener(buffer->params, &params_listener, buffer.ptr());
    zwp_linux_buffer_params_v1_create(
        buffer->params,
        frame.dmabuf.size.width(),
        frame.dmabuf.size.height(),
        buffer->drm_format,
        0);

    m_buffers.append(move(buffer));
    return m_buffers.last().ptr();
}

void WaylandPageSurface::retire_buffer(size_t index)
{
    auto& buffer = *m_buffers[index];
    if (buffer.is_held_by_compositor || buffer.state == BufferState::Creating) {
        buffer.shared_image_buffer = nullptr;
        return;
    }
    destroy_buffer(buffer);
    m_buffers.remove(index);
}

void WaylandPageSurface::forget_buffers_except(ReadonlySpan<Gfx::SharedImageBuffer const*> backing_stores)
{
    for (size_t i = m_buffers.size(); i-- > 0;) {
        auto const* backing_store = m_buffers[i]->shared_image_buffer;
        if (!backing_store || !backing_stores.contains_slow(backing_store))
            retire_buffer(i);
    }
}

void WaylandPageSurface::destroy_buffer(Buffer& buffer)
{
    VERIFY(!buffer.is_held_by_compositor);
    VERIFY(buffer.state != BufferState::Creating);
    if (buffer.buffer) {
        wl_buffer_destroy(buffer.buffer);
        buffer.buffer = nullptr;
    }
}

void WaylandPageSurface::retire_buffers(Function<Function<void()>(HeldBackingStore const&)> make_release_callback)
{
    on_ready_to_present = nullptr;
    hide();
    hide_overlay();
    for (size_t i = m_buffers.size(); i-- > 0;) {
        if (!m_buffers[i]->is_held_by_compositor)
            continue;
        auto buffer = m_buffers.take(i);
        VERIFY(buffer->buffer && !buffer->params);
        if (make_release_callback) {
            buffer->on_retired_buffer_released = make_release_callback({
                .page_id = buffer->page_id,
                .bitmap_id = buffer->bitmap_id,
                .device = buffer->device,
                .inode = buffer->inode,
            });
        }
        buffer->surface = nullptr;
        buffer->shared_image_buffer = nullptr;
        // Ownership transfers to wl_buffer.release so the backing store is never reused early.
        (void)buffer.leak_ptr();
    }
}

bool WaylandPageSurface::forget_buffer_nobody_waits_for(Buffer& buffer)
{
    if (!buffer.surface) {
        auto abandoned_buffer = adopt_own(buffer);
        if (abandoned_buffer->buffer)
            wl_buffer_destroy(abandoned_buffer->buffer);
        return true;
    }
    if (buffer.shared_image_buffer)
        return false;
    auto& surface = *buffer.surface;
    if (auto index = surface.m_buffers.find_first_index_if([&](auto const& candidate) { return candidate.ptr() == &buffer; }); index.has_value())
        surface.retire_buffer(*index);
    return true;
}

void WaylandPageSurface::buffer_created(void* data, zwp_linux_buffer_params_v1*, wl_buffer* wayland_buffer)
{
    auto& buffer = *static_cast<Buffer*>(data);
    zwp_linux_buffer_params_v1_destroy(buffer.params);
    buffer.params = nullptr;
    buffer.buffer = wayland_buffer;
    buffer.state = BufferState::Ready;
    if (forget_buffer_nobody_waits_for(buffer))
        return;

    static wl_buffer_listener const buffer_listener {
        .release = buffer_released,
    };
    wl_buffer_add_listener(wayland_buffer, &buffer_listener, &buffer);

    if (auto& callback = buffer.surface->on_ready_to_present)
        callback();
}

void WaylandPageSurface::buffer_failed(void* data, zwp_linux_buffer_params_v1*)
{
    auto& buffer = *static_cast<Buffer*>(data);
    zwp_linux_buffer_params_v1_destroy(buffer.params);
    buffer.params = nullptr;
    buffer.state = BufferState::Failed;
    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: Wayland compositor rejected dma-buf format=0x"
                  << std::hex << buffer.drm_format << " modifier=0x" << buffer.modifier << std::dec << '\n';
    }
    if (forget_buffer_nobody_waits_for(buffer))
        return;

    if (auto& callback = buffer.surface->on_ready_to_present)
        callback();
}

void WaylandPageSurface::buffer_released(void* data, wl_buffer*)
{
    auto& buffer = *static_cast<Buffer*>(data);
    if (!buffer.surface) {
        auto retired_buffer = adopt_own(buffer);
        retired_buffer->is_held_by_compositor = false;
        if (retired_buffer->buffer) {
            wl_buffer_destroy(retired_buffer->buffer);
            retired_buffer->buffer = nullptr;
        }
        if (retired_buffer->on_retired_buffer_released)
            retired_buffer->on_retired_buffer_released();
        return;
    }

    auto& surface = *buffer.surface;
    buffer.is_held_by_compositor = false;
    auto const page_id = buffer.page_id;
    auto const bitmap_id = buffer.bitmap_id;

    if (!buffer.shared_image_buffer) {
        if (auto index = surface.m_buffers.find_first_index_if([&](auto const& candidate) { return candidate.ptr() == &buffer; }); index.has_value())
            surface.retire_buffer(*index);
    }

    if (surface.holds_backing_store(page_id, bitmap_id))
        return;

    if (auto& callback = surface.on_backing_store_released)
        callback(page_id, bitmap_id);
}

bool WaylandPageSurface::would_change_placement(Frame const& frame) const
{
    return m_position != frame.position || m_presented_source != frame.source || m_presented_destination != frame.destination;
}

WaylandPageSurface::PresentResult WaylandPageSurface::present(QWindow& parent, Frame const& frame)
{
    // Source rectangle must stay within the dma-buf dimensions to avoid Wayland protocol errors.
    auto const source = frame.source.intersected(QRect { 0, 0, frame.dmabuf.size.width(), frame.dmabuf.size.height() });
    if (source.isEmpty() || frame.destination.isEmpty()) {
        hide();
        return PresentResult::Presented;
    }

    auto* buffer = buffer_for(frame);
    if (!buffer)
        return PresentResult::Failed;
    if (buffer->state == BufferState::Creating)
        return PresentResult::Pending;
    if (buffer->state == BufferState::Failed)
        return PresentResult::Failed;

    if (!ensure_subsurface(parent))
        return PresentResult::Pending;

    if (!frame.has_new_content && m_is_attached && m_presented_buffer == buffer && !would_change_placement(frame)) {
        m_position_needs_parent_commit = false;
        return PresentResult::Presented;
    }

    m_position_needs_parent_commit = m_position != frame.position;
    if (m_position_needs_parent_commit) {
        wl_subsurface_set_position(m_subsurface, frame.position.x(), frame.position.y());
        m_position = frame.position;
    }

    wp_viewport_set_source(
        m_viewport,
        wl_fixed_from_int(source.x()),
        wl_fixed_from_int(source.y()),
        wl_fixed_from_int(source.width()),
        wl_fixed_from_int(source.height()));
    wp_viewport_set_destination(m_viewport, frame.destination.width(), frame.destination.height());

    auto* opaque_region = wl_compositor_create_region(m_globals.compositor);
    wl_region_add(opaque_region, 0, 0, frame.destination.width(), frame.destination.height());
    wl_surface_set_opaque_region(m_surface, opaque_region);
    wl_region_destroy(opaque_region);

    wl_surface_attach(m_surface, buffer->buffer, 0, 0);
    wl_surface_damage_buffer(m_surface, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(m_surface);
    ++m_commit_count;

    buffer->is_held_by_compositor = true;
    m_is_attached = true;
    m_presented_buffer = buffer;
    m_presented_source = frame.source;
    m_presented_destination = frame.destination;
    return PresentResult::Presented;
}

void WaylandPageSurface::hide()
{
    if (!m_is_attached)
        return;
    wl_surface_attach(m_surface, nullptr, 0, 0);
    wl_surface_commit(m_surface);
    ++m_commit_count;
    m_is_attached = false;
}

void WaylandPageSurface::set_synchronized(bool synchronized)
{
    if (m_is_synchronized == synchronized)
        return;
    m_is_synchronized = synchronized;
    if (!m_subsurface)
        return;
    if (synchronized)
        wl_subsurface_set_sync(m_subsurface);
    else
        wl_subsurface_set_desync(m_subsurface);
}

bool WaylandPageSurface::holds_backing_store(u64 page_id, i32 bitmap_id) const
{
    for (auto const& buffer : m_buffers) {
        if (buffer->page_id == page_id && buffer->bitmap_id == bitmap_id && buffer->is_held_by_compositor)
            return true;
    }
    return false;
}

bool WaylandPageSurface::show_overlay(QWindow& parent, QImage const& image, QPoint position)
{
    if (image.isNull() || !ensure_subsurface(parent))
        return false;

    QSize const logical_size(
        static_cast<int>(std::lround(image.deviceIndependentSize().width())),
        static_cast<int>(std::lround(image.deviceIndependentSize().height())));
    if (logical_size.width() <= 0 || logical_size.height() <= 0)
        return false;

    // Wayland WL_SHM_FORMAT_ARGB8888 matches Qt's QImage::Format_ARGB32_Premultiplied on little-endian Linux.
    QImage const pixels = image.format() == QImage::Format_ARGB32_Premultiplied
        ? image
        : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    auto const byte_count = pixels.sizeInBytes();
    if (pixels.width() <= 0 || pixels.height() <= 0 || byte_count <= 0 || byte_count > INT32_MAX)
        return false;

    auto const size = static_cast<size_t>(byte_count);
    int const fd = memfd_create("ravel-overlay", MFD_CLOEXEC);
    if (fd < 0)
        return false;

    void* memory = ftruncate(fd, static_cast<off_t>(size)) == 0
        ? mmap(nullptr, size, PROT_WRITE, MAP_SHARED, fd, 0)
        : MAP_FAILED;
    if (memory == MAP_FAILED) {
        ::close(fd);
        return false;
    }
    std::memcpy(memory, pixels.constBits(), size);
    munmap(memory, size);

    auto* pool = wl_shm_create_pool(m_globals.shm, fd, static_cast<i32>(size));
    ::close(fd);
    if (!pool)
        return false;

    auto* buffer = wl_shm_pool_create_buffer(
        pool,
        0,
        pixels.width(),
        pixels.height(),
        static_cast<i32>(pixels.bytesPerLine()),
        WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!buffer)
        return false;

    static wl_buffer_listener const buffer_listener {
        .release = overlay_buffer_released,
    };
    wl_buffer_add_listener(buffer, &buffer_listener, this);
    m_overlay_buffers.append(buffer);

    if (m_overlay_position != position) {
        wl_subsurface_set_position(m_overlay_subsurface, position.x(), position.y());
        m_overlay_position = position;
    }
    wp_viewport_set_source(
        m_overlay_viewport,
        wl_fixed_from_int(0),
        wl_fixed_from_int(0),
        wl_fixed_from_int(pixels.width()),
        wl_fixed_from_int(pixels.height()));
    wp_viewport_set_destination(m_overlay_viewport, logical_size.width(), logical_size.height());

    wl_surface_attach(m_overlay_surface, buffer, 0, 0);
    wl_surface_damage_buffer(m_overlay_surface, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(m_overlay_surface);
    ++m_overlay_commit_count;
    m_overlay_is_attached = true;
    return true;
}

bool WaylandPageSurface::move_overlay(QPoint position)
{
    if (!m_overlay_is_attached || !m_overlay_subsurface)
        return false;
    if (m_overlay_position == position)
        return true;
    wl_subsurface_set_position(m_overlay_subsurface, position.x(), position.y());
    m_overlay_position = position;
    return true;
}

void WaylandPageSurface::hide_overlay()
{
    if (!m_overlay_is_attached)
        return;
    wl_surface_attach(m_overlay_surface, nullptr, 0, 0);
    wl_surface_commit(m_overlay_surface);
    ++m_overlay_commit_count;
    m_overlay_is_attached = false;
}

void WaylandPageSurface::overlay_buffer_released(void* data, wl_buffer* buffer)
{
    auto& surface = *static_cast<WaylandPageSurface*>(data);
    surface.m_overlay_buffers.remove_first_matching([&](auto* candidate) { return candidate == buffer; });
    wl_buffer_destroy(buffer);
}

#else

Optional<WaylandPageSurface::Globals> const& WaylandPageSurface::cached_globals()
{
    static Optional<Globals> const empty;
    return empty;
}

bool WaylandPageSurface::is_supported()
{
    return false;
}

OwnPtr<WaylandPageSurface> WaylandPageSurface::create()
{
    return nullptr;
}

WaylandPageSurface::WaylandPageSurface(Globals globals)
    : m_globals(globals)
{
}

WaylandPageSurface::~WaylandPageSurface() = default;

bool WaylandPageSurface::eventFilter(QObject*, QEvent*)
{
    return false;
}

WaylandPageSurface::PresentResult WaylandPageSurface::present(QWindow&, Frame const&)
{
    return PresentResult::Failed;
}

bool WaylandPageSurface::would_change_placement(Frame const&) const
{
    return false;
}

void WaylandPageSurface::hide()
{
}

void WaylandPageSurface::forget_buffers_except(ReadonlySpan<Gfx::SharedImageBuffer const*>)
{
}

void WaylandPageSurface::set_synchronized(bool)
{
}

bool WaylandPageSurface::holds_backing_store(u64, i32) const
{
    return false;
}

bool WaylandPageSurface::show_overlay(QWindow&, QImage const&, QPoint)
{
    return false;
}

bool WaylandPageSurface::move_overlay(QPoint)
{
    return false;
}

void WaylandPageSurface::hide_overlay()
{
}

void WaylandPageSurface::retire_buffers(Function<Function<void()>(HeldBackingStore const&)>)
{
}

#endif

}
