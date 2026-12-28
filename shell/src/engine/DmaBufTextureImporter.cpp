#include "DmaBufTextureImporter.h"

#include "WaylandGpu.h"

#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFunctions>
#include <QQuickWindow>
#include <QSGTexture>
#include <QtQuick/qsgtexture_platform.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string_view>

#if defined(RAVEL_HAS_EGL_DMABUF)
#    ifndef MESA_EGL_NO_X11_HEADERS
#        define MESA_EGL_NO_X11_HEADERS 1
#    endif
#    ifndef EGL_NO_X11
#        define EGL_NO_X11 1
#    endif
#    include <EGL/egl.h>
#    include <EGL/eglext.h>
#    include <libdrm/drm_fourcc.h>
#endif

namespace Ravel {

namespace {

#if !defined(RAVEL_HAS_EGL_DMABUF)
constexpr int EGL_WIDTH = 0x3057;
constexpr int EGL_HEIGHT = 0x3056;
constexpr int EGL_NONE = 0x3038;
constexpr int EGL_LINUX_DRM_FOURCC_EXT = 0x3271;
constexpr int EGL_DMA_BUF_PLANE0_FD_EXT = 0x3272;
constexpr int EGL_DMA_BUF_PLANE0_OFFSET_EXT = 0x3273;
constexpr int EGL_DMA_BUF_PLANE0_PITCH_EXT = 0x3274;
constexpr int EGL_DMA_BUF_PLANE1_FD_EXT = 0x3275;
constexpr int EGL_DMA_BUF_PLANE1_OFFSET_EXT = 0x3276;
constexpr int EGL_DMA_BUF_PLANE1_PITCH_EXT = 0x3277;
constexpr int EGL_DMA_BUF_PLANE2_FD_EXT = 0x3278;
constexpr int EGL_DMA_BUF_PLANE2_OFFSET_EXT = 0x3279;
constexpr int EGL_DMA_BUF_PLANE2_PITCH_EXT = 0x327A;
constexpr int EGL_DMA_BUF_PLANE3_FD_EXT = 0x3440;
constexpr int EGL_DMA_BUF_PLANE3_OFFSET_EXT = 0x3441;
constexpr int EGL_DMA_BUF_PLANE3_PITCH_EXT = 0x3442;
constexpr int EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT = 0x3443;
constexpr int EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT = 0x3444;
constexpr int EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT = 0x3445;
constexpr int EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT = 0x3446;
constexpr int EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT = 0x3447;
constexpr int EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT = 0x3448;
constexpr int EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT = 0x3449;
constexpr int EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT = 0x344A;
constexpr u64 DRM_FORMAT_MOD_INVALID = ((1ULL << 56) - 1ULL);
#endif

bool extension_list_contains(char const* extensions, char const* target)
{
    if (!extensions || !target || !*target)
        return false;
    std::string_view const list(extensions);
    std::string_view const needle(target);
    size_t pos = 0;
    while (pos < list.size()) {
        while (pos < list.size() && list[pos] == ' ')
            ++pos;
        size_t end = list.find(' ', pos);
        if (end == std::string_view::npos)
            end = list.size();
        if (list.substr(pos, end - pos) == needle)
            return true;
        pos = end;
    }
    return false;
}

#if defined(RAVEL_HAS_EGL_DMABUF)
using GlEglImageTargetTexture2DOesFn = void (*)(GLenum target, void* image);

struct ActiveEglProbe {
    EglDmaBufCapabilities caps;
    EGLDisplay display { EGL_NO_DISPLAY };
    void* fn_egl_create_image { nullptr };
    void* fn_egl_destroy_image { nullptr };
    void* fn_gl_egl_image_target_texture_2d { nullptr };
};

ActiveEglProbe probe_active_context()
{
    ActiveEglProbe probe;
    auto& caps = probe.caps;
    auto* gl_ctx = QOpenGLContext::currentContext();
    if (!gl_ctx) {
        caps.unavailable_reason = QStringLiteral("no current OpenGL context");
        return probe;
    }

    EGLDisplay const dpy = eglGetCurrentDisplay();
    if (dpy == EGL_NO_DISPLAY) {
        caps.unavailable_reason = QStringLiteral("no current EGL display");
        return probe;
    }
    probe.display = dpy;

    if (auto const* vendor = eglQueryString(dpy, EGL_VENDOR))
        caps.egl_vendor = QString::fromLatin1(vendor);

    if (auto* funcs = gl_ctx->functions()) {
        if (auto const* renderer = reinterpret_cast<char const*>(funcs->glGetString(GL_RENDERER)))
            caps.gl_renderer = QString::fromLatin1(renderer);
    }

    char const* egl_exts = eglQueryString(dpy, EGL_EXTENSIONS);
    caps.has_image_base = extension_list_contains(egl_exts, "EGL_KHR_image_base")
        || extension_list_contains(egl_exts, "EGL_KHR_image");
    caps.has_dmabuf_import = extension_list_contains(egl_exts, "EGL_EXT_image_dma_buf_import");
    caps.has_dmabuf_modifiers = extension_list_contains(egl_exts, "EGL_EXT_image_dma_buf_import_modifiers");
    caps.has_gl_oes_egl_image = gl_ctx->hasExtension(QByteArrayLiteral("GL_OES_EGL_image"));

    probe.fn_egl_create_image = reinterpret_cast<void*>(eglGetProcAddress("eglCreateImageKHR"));
    probe.fn_egl_destroy_image = reinterpret_cast<void*>(eglGetProcAddress("eglDestroyImageKHR"));
    probe.fn_gl_egl_image_target_texture_2d = reinterpret_cast<void*>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    if (!probe.fn_gl_egl_image_target_texture_2d)
        probe.fn_gl_egl_image_target_texture_2d = reinterpret_cast<void*>(gl_ctx->getProcAddress("glEGLImageTargetTexture2DOES"));

    if (!caps.has_image_base) {
        caps.unavailable_reason = QStringLiteral("EGL_KHR_image_base unavailable");
    } else if (!caps.has_dmabuf_import) {
        caps.unavailable_reason = QStringLiteral("EGL_EXT_image_dma_buf_import unavailable");
    } else if (!caps.has_gl_oes_egl_image) {
        caps.unavailable_reason = QStringLiteral("GL_OES_EGL_image unavailable");
    } else if (!probe.fn_egl_create_image || !probe.fn_egl_destroy_image || !probe.fn_gl_egl_image_target_texture_2d) {
        caps.unavailable_reason = QStringLiteral("required EGL/GL dma-buf entrypoints unavailable");
    } else {
        caps.available = true;
    }
    return probe;
}
#endif

}

void QtDmaBufLeaseTracker::set_pending_store(BackingStoreId store)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_pending_store = store;
}

void QtDmaBufLeaseTracker::clear_pending_store()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_pending_store = {};
}

bool QtDmaBufLeaseTracker::has_pending_store() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pending_store.bitmap_id >= 0;
}

void QtDmaBufLeaseTracker::mark_bound_store(BackingStoreId store, void const* owner)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    // A departing window may still bind an older store.
    if (m_pending_store == store)
        m_pending_store = {};
    for (auto& entry : m_bound_stores) {
        if (entry.owner == owner) {
            entry.store = store;
            return;
        }
    }
    if (store.bitmap_id >= 0)
        m_bound_stores.append({ owner, store });
}

void QtDmaBufLeaseTracker::add_in_flight_store(BackingStoreId store, void const* owner)
{
    if (store.bitmap_id < 0)
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    bool const exists = m_in_flight_stores.contains([&](OwnedStore const& entry) {
        return entry.owner == owner && entry.store == store;
    });
    if (!exists)
        m_in_flight_stores.append({ owner, store });
}

void QtDmaBufLeaseTracker::remove_in_flight_stores(ReadonlySpan<BackingStoreId> completed, void const* owner)
{
    if (completed.is_empty())
        return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto const& done : completed) {
        m_in_flight_stores.remove_all_matching([&](OwnedStore const& entry) {
            return (owner == nullptr || entry.owner == owner) && entry.store == done;
        });
    }
}

void QtDmaBufLeaseTracker::clear_all_render_thread_stores(void const* owner)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (owner == nullptr) {
        m_bound_stores.clear();
        m_in_flight_stores.clear();
        return;
    }
    m_bound_stores.remove_all_matching([&](OwnedStore const& entry) {
        return entry.owner == owner;
    });
    m_in_flight_stores.remove_all_matching([&](OwnedStore const& entry) {
        return entry.owner == owner;
    });
}

bool QtDmaBufLeaseTracker::holds(u64 page_id, i32 bitmap_id) const
{
    if (bitmap_id < 0)
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    BackingStoreId const target { page_id, bitmap_id };
    if (m_pending_store == target)
        return true;
    for (auto const& entry : m_bound_stores) {
        if (entry.store == target)
            return true;
    }
    for (auto const& entry : m_in_flight_stores) {
        if (entry.store == target)
            return true;
    }
    return false;
}

Vector<BackingStoreId> QtDmaBufLeaseTracker::all_held_stores() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    Vector<BackingStoreId> result;
    auto append_unique = [&](BackingStoreId const& id) {
        if (id.bitmap_id >= 0 && !result.contains_slow(id))
            result.append(id);
    };
    append_unique(m_pending_store);
    for (auto const& entry : m_bound_stores)
        append_unique(entry.store);
    for (auto const& entry : m_in_flight_stores)
        append_unique(entry.store);
    return result;
}

bool is_wayland_subsurface_forced()
{
    auto const* env = std::getenv("RAVEL_FORCE_WAYLAND_SUBSURFACE");
    return env && *env && std::strcmp(env, "0") != 0;
}

bool is_software_scene_graph_requested()
{
    // QQuickWindow::graphicsApi() only reports the RHI backend (OpenGL even after
    // setGraphicsApi(Software)), so read the requested adaptation the way Qt Quick does.
    QString backend = QQuickWindow::sceneGraphBackend();
    if (backend.isEmpty())
        backend = qEnvironmentVariable("QMLSCENE_DEVICE");
    if (backend.isEmpty())
        backend = qEnvironmentVariable("QT_QUICK_BACKEND");
    return backend == QStringLiteral("software");
}

bool is_qt_dmabuf_enabled_for_platform()
{
#if defined(RAVEL_HAS_EGL_DMABUF)
    if (is_wayland_subsurface_forced())
        return false;
    if (!qGuiApp)
        return false;
    // RAV-58: with Qt Quick's software renderer (no OpenGL driver) there is no EGL to import into.
    if (is_software_scene_graph_requested())
        return false;
    QString const platform = QGuiApplication::platformName();
    return platform.startsWith(QStringLiteral("wayland"));
#else
    return false;
#endif
}

Vector<int> build_egl_dmabuf_attributes(
    int width,
    int height,
    u32 drm_format,
    u64 modifier,
    bool include_modifiers,
    ReadonlySpan<DmaBufPlaneSpec> planes)
{
    static constexpr int plane_fd_keys[4] = {
        EGL_DMA_BUF_PLANE0_FD_EXT,
        EGL_DMA_BUF_PLANE1_FD_EXT,
        EGL_DMA_BUF_PLANE2_FD_EXT,
        EGL_DMA_BUF_PLANE3_FD_EXT,
    };
    static constexpr int plane_offset_keys[4] = {
        EGL_DMA_BUF_PLANE0_OFFSET_EXT,
        EGL_DMA_BUF_PLANE1_OFFSET_EXT,
        EGL_DMA_BUF_PLANE2_OFFSET_EXT,
        EGL_DMA_BUF_PLANE3_OFFSET_EXT,
    };
    static constexpr int plane_pitch_keys[4] = {
        EGL_DMA_BUF_PLANE0_PITCH_EXT,
        EGL_DMA_BUF_PLANE1_PITCH_EXT,
        EGL_DMA_BUF_PLANE2_PITCH_EXT,
        EGL_DMA_BUF_PLANE3_PITCH_EXT,
    };
    static constexpr int plane_mod_lo_keys[4] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT,
    };
    static constexpr int plane_mod_hi_keys[4] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT,
    };

    Vector<int> attrs;
    attrs.append(EGL_WIDTH);
    attrs.append(width);
    attrs.append(EGL_HEIGHT);
    attrs.append(height);
    attrs.append(EGL_LINUX_DRM_FOURCC_EXT);
    attrs.append(static_cast<int>(drm_format));

    bool const emit_modifiers = include_modifiers && modifier != DRM_FORMAT_MOD_INVALID;
    int const mod_lo = static_cast<int>(static_cast<u32>(modifier & 0xffffffffULL));
    int const mod_hi = static_cast<int>(static_cast<u32>(modifier >> 32));

    size_t const plane_count = std::min<size_t>(planes.size(), 4);
    for (size_t i = 0; i < plane_count; ++i) {
        auto const& plane = planes[i];
        attrs.append(plane_fd_keys[i]);
        attrs.append(plane.fd);
        attrs.append(plane_offset_keys[i]);
        attrs.append(static_cast<int>(plane.offset));
        attrs.append(plane_pitch_keys[i]);
        attrs.append(static_cast<int>(plane.pitch));
        if (emit_modifiers) {
            attrs.append(plane_mod_lo_keys[i]);
            attrs.append(mod_lo);
            attrs.append(plane_mod_hi_keys[i]);
            attrs.append(mod_hi);
        }
    }

    attrs.append(EGL_NONE);
    return attrs;
}

EglDmaBufCapabilities probe_egl_dmabuf_capabilities()
{
#if defined(RAVEL_HAS_EGL_DMABUF)
    if (QOpenGLContext::currentContext())
        return probe_active_context().caps;

    EglDmaBufCapabilities caps;
    if (!qGuiApp || QGuiApplication::platformName() == QStringLiteral("offscreen")) {
        caps.unavailable_reason = QStringLiteral("offscreen or headless Qt platform");
        return caps;
    }

    QOffscreenSurface surface;
    surface.create();
    if (!surface.isValid()) {
        caps.unavailable_reason = QStringLiteral("failed to create offscreen EGL probe surface");
        return caps;
    }

    QOpenGLContext ctx;
    if (!ctx.create() || !ctx.makeCurrent(&surface)) {
        caps.unavailable_reason = QStringLiteral("failed to create temporary OpenGL/EGL probe context");
        return caps;
    }

    caps = probe_active_context().caps;
    ctx.doneCurrent();
    return caps;
#else
    EglDmaBufCapabilities caps;
    caps.unavailable_reason = QStringLiteral("built without EGL dma-buf support");
    return caps;
#endif
}

DmaBufTextureImporter::DmaBufTextureImporter(std::shared_ptr<QtDmaBufLeaseTracker> lease_tracker)
    : m_lease_tracker(std::move(lease_tracker))
{
}

DmaBufTextureImporter::~DmaBufTextureImporter()
{
    destroy_all_resources();
}

bool DmaBufTextureImporter::ensure_egl_functions_resolved(QString& error_out)
{
    if (m_egl_probed) {
        if (!m_egl_supported)
            error_out = m_egl_unavailable_reason;
        return m_egl_supported;
    }
    m_egl_probed = true;

#if defined(RAVEL_HAS_EGL_DMABUF)
    auto const probe = probe_active_context();
    if (!probe.caps.available) {
        m_egl_supported = false;
        m_egl_unavailable_reason = probe.caps.unavailable_reason;
        error_out = m_egl_unavailable_reason;
        return false;
    }

    m_egl_display = probe.display;
    m_supports_modifiers = probe.caps.has_dmabuf_modifiers;
    m_fn_egl_create_image = probe.fn_egl_create_image;
    m_fn_egl_destroy_image = probe.fn_egl_destroy_image;
    m_fn_gl_egl_image_target_texture_2d = probe.fn_gl_egl_image_target_texture_2d;

    m_egl_supported = true;
    return true;
#else
    m_egl_supported = false;
    m_egl_unavailable_reason = QStringLiteral("built without EGL dma-buf support");
    error_out = m_egl_unavailable_reason;
    return false;
#endif
}

DmaBufTextureImporter::ImportResult DmaBufTextureImporter::import_or_get(
    QQuickWindow& window,
    DmaBufCacheKey const& key,
    ReadonlySpan<DmaBufPlaneSpec> planes)
{
#if defined(RAVEL_HAS_EGL_DMABUF)
    ImportResult result;
    if (key.width <= 0 || key.height <= 0 || planes.is_empty() || planes.size() > 4) {
        result.error = QStringLiteral("invalid dma-buf dimensions or plane count");
        return result;
    }

    for (auto const& entry : m_cache) {
        if (entry.key == key) {
            if (m_lease_tracker)
                m_lease_tracker->cache_hit_count.fetch_add(1, std::memory_order_relaxed);
            result.texture = entry.qsg_texture;
            result.cache_hit = true;
            return result;
        }
    }

    if (!ensure_egl_functions_resolved(result.error))
        return result;

    auto* gl_ctx = QOpenGLContext::currentContext();
    auto* gl_funcs = gl_ctx ? gl_ctx->functions() : nullptr;
    if (!gl_ctx || !gl_funcs) {
        result.error = QStringLiteral("no current OpenGL context during updatePaintNode");
        return result;
    }

    auto* create_image = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(m_fn_egl_create_image);
    auto* destroy_image = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(m_fn_egl_destroy_image);
    auto* target_tex_2d = reinterpret_cast<GlEglImageTargetTexture2DOesFn>(m_fn_gl_egl_image_target_texture_2d);
    auto* dpy = static_cast<EGLDisplay>(m_egl_display);

    u32 const opaque_fmt = opaque_drm_format(key.drm_format);
    auto try_create_egl_image = [&](u32 drm_fmt, bool with_modifiers) -> EGLImageKHR {
        auto attrs = build_egl_dmabuf_attributes(
            key.width,
            key.height,
            drm_fmt,
            key.modifier,
            with_modifiers,
            planes);
        return create_image(
            dpy,
            EGL_NO_CONTEXT,
            EGL_LINUX_DMA_BUF_EXT,
            static_cast<EGLClientBuffer>(nullptr),
            attrs.data());
    };

    EGLImageKHR egl_image = try_create_egl_image(opaque_fmt, m_supports_modifiers);
    if (egl_image == EGL_NO_IMAGE_KHR && opaque_fmt != key.drm_format)
        egl_image = try_create_egl_image(key.drm_format, m_supports_modifiers);
    if (egl_image == EGL_NO_IMAGE_KHR && m_supports_modifiers && key.modifier == DRM_FORMAT_MOD_LINEAR)
        egl_image = try_create_egl_image(opaque_fmt, false);

    if (egl_image == EGL_NO_IMAGE_KHR) {
        EGLint const egl_err = eglGetError();
        result.error = QStringLiteral("eglCreateImageKHR failed (eglError=0x%1, format=0x%2, modifier=0x%3)")
                           .arg(egl_err, 0, 16)
                           .arg(key.drm_format, 0, 16)
                           .arg(static_cast<qulonglong>(key.modifier), 0, 16);
        return result;
    }

    // Drain any pre-existing GL error so we attribute errors cleanly to this import.
    while (gl_funcs->glGetError() != GL_NO_ERROR) {
    }

    GLint prev_binding = 0;
    gl_funcs->glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_binding);

    GLuint gl_tex = 0;
    gl_funcs->glGenTextures(1, &gl_tex);
    gl_funcs->glBindTexture(GL_TEXTURE_2D, gl_tex);
    gl_funcs->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl_funcs->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl_funcs->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_funcs->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    target_tex_2d(GL_TEXTURE_2D, egl_image);
    GLenum const gl_err = gl_funcs->glGetError();
    gl_funcs->glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_binding));

    if (gl_err != GL_NO_ERROR || gl_tex == 0) {
        if (gl_tex != 0)
            gl_funcs->glDeleteTextures(1, &gl_tex);
        destroy_image(dpy, egl_image);
        result.error = QStringLiteral("glEGLImageTargetTexture2DOES failed (glError=0x%1)").arg(gl_err, 0, 16);
        return result;
    }

    QSGTexture* qsg_tex = QNativeInterface::QSGOpenGLTexture::fromNative(
        gl_tex,
        &window,
        QSize(key.width, key.height),
        QQuickWindow::TextureIsOpaque);
    if (!qsg_tex) {
        gl_funcs->glDeleteTextures(1, &gl_tex);
        destroy_image(dpy, egl_image);
        result.error = QStringLiteral("QSGOpenGLTexture::fromNative returned null");
        return result;
    }
    qsg_tex->setFiltering(QSGTexture::Linear);
    qsg_tex->setHorizontalWrapMode(QSGTexture::ClampToEdge);
    qsg_tex->setVerticalWrapMode(QSGTexture::ClampToEdge);

    // Replace any stale cache entry sharing the same SharedImageBuffer pointer with different
    // inode/size/format/modifier by retiring it behind a GPU fence.
    for (size_t i = m_cache.size(); i-- > 0;) {
        if (m_cache[i].key.shared_image_buffer == key.shared_image_buffer) {
            CachedTexture stale = m_cache[i];
            m_cache.erase(m_cache.begin() + static_cast<ptrdiff_t>(i));
            m_retired_textures.push_back({ stale, create_gpu_fence() });
        }
    }

    CachedTexture entry {
        .key = key,
        .egl_display = dpy,
        .egl_image = egl_image,
        .gl_texture = gl_tex,
        .qsg_texture = qsg_tex,
    };
    m_cache.push_back(entry);

    if (m_lease_tracker)
        m_lease_tracker->import_count.fetch_add(1, std::memory_order_relaxed);

    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: qt-dmabuf imported " << key.width << "x" << key.height
                  << " format=0x" << std::hex << key.drm_format
                  << " modifier=0x" << key.modifier << std::dec
                  << " cacheSize=" << m_cache.size() << '\n';
    }

    result.texture = qsg_tex;
    result.cache_hit = false;
    return result;
#else
    (void)window;
    (void)key;
    (void)planes;
    return { nullptr, false, QStringLiteral("built without EGL dma-buf support") };
#endif
}

Vector<BackingStoreId> DmaBufTextureImporter::set_active_binding(QSGTexture* texture, BackingStoreId store)
{
    Vector<BackingStoreId> completed;

    if (m_active_store.bitmap_id >= 0 && m_active_store != store) {
        void* prev_fence = m_active_draw_fence;
        m_active_draw_fence = nullptr;

        if (prev_fence && is_gpu_fence_signaled(prev_fence, 0ULL)) {
            destroy_gpu_fence(prev_fence);
            completed.append(m_active_store);
        } else {
            // The draw fence already covers the last read. Don't wait for unrelated later work.
            void* fence = prev_fence ? prev_fence : create_gpu_fence();
            m_in_flight_stores.push_back({ m_active_store, fence });
            if (m_lease_tracker)
                m_lease_tracker->add_in_flight_store(m_active_store, this);
        }
    }

    m_active_texture = texture;
    m_active_store = store;
    if (m_lease_tracker)
        m_lease_tracker->mark_bound_store(store, this);

    return completed;
}

void DmaBufTextureImporter::record_active_draw_fence()
{
    if (m_active_store.bitmap_id < 0)
        return;
    if (m_active_draw_fence) {
        destroy_gpu_fence(m_active_draw_fence);
        m_active_draw_fence = nullptr;
    }
    m_active_draw_fence = create_gpu_fence();
}

void DmaBufTextureImporter::set_fence_hooks_for_testing(FenceHooksForTesting hooks)
{
    m_fence_hooks = std::move(hooks);
}

void DmaBufTextureImporter::prune_except(ReadonlySpan<void const*> live_shared_image_buffers)
{
    for (size_t i = m_cache.size(); i-- > 0;) {
        auto const& entry = m_cache[i];
        if (entry.qsg_texture == m_active_texture)
            continue;
        bool const still_live = live_shared_image_buffers.contains_slow(entry.key.shared_image_buffer);
        if (!still_live) {
            CachedTexture retired = entry;
            m_cache.erase(m_cache.begin() + static_cast<ptrdiff_t>(i));
            m_retired_textures.push_back({ retired, create_gpu_fence() });
        }
    }
}

Vector<BackingStoreId> DmaBufTextureImporter::poll_completed_releases(bool flush_commands)
{
    Vector<BackingStoreId> completed;

    for (size_t i = m_in_flight_stores.size(); i-- > 0;) {
        auto& item = m_in_flight_stores[i];
        if (is_gpu_fence_signaled(item.gl_sync, flush_commands ? 1ULL : 0ULL)) {
            destroy_gpu_fence(item.gl_sync);
            item.gl_sync = nullptr;
            completed.append(item.store);
            m_in_flight_stores.erase(m_in_flight_stores.begin() + static_cast<ptrdiff_t>(i));
        }
    }

    if (!completed.is_empty() && m_lease_tracker)
        m_lease_tracker->remove_in_flight_stores(completed.span(), this);

    for (size_t i = m_retired_textures.size(); i-- > 0;) {
        auto& item = m_retired_textures[i];
        if (is_gpu_fence_signaled(item.gl_sync, 0ULL)) {
            destroy_gpu_fence(item.gl_sync);
            item.gl_sync = nullptr;
            destroy_cached_texture(item.resource);
            m_retired_textures.erase(m_retired_textures.begin() + static_cast<ptrdiff_t>(i));
        }
    }

    return completed;
}

bool DmaBufTextureImporter::has_in_flight_releases() const
{
    return !m_in_flight_stores.empty() || !m_retired_textures.empty();
}

Vector<BackingStoreId> DmaBufTextureImporter::destroy_all_resources()
{
    Vector<BackingStoreId> released;

    auto* gl_ctx = QOpenGLContext::currentContext();
    if (gl_ctx && (m_active_draw_fence || !m_in_flight_stores.empty() || !m_retired_textures.empty() || !m_cache.empty())) {
        if (auto* funcs = gl_ctx->functions())
            funcs->glFinish();
    }

    if (m_active_draw_fence) {
        destroy_gpu_fence(m_active_draw_fence);
        m_active_draw_fence = nullptr;
    }
    if (m_active_store.bitmap_id >= 0) {
        released.append(m_active_store);
        m_active_store = {};
    }
    m_active_texture = nullptr;

    for (auto& item : m_in_flight_stores) {
        destroy_gpu_fence(item.gl_sync);
        if (item.store.bitmap_id >= 0 && !released.contains_slow(item.store))
            released.append(item.store);
    }
    m_in_flight_stores.clear();

    for (auto& item : m_retired_textures) {
        destroy_gpu_fence(item.gl_sync);
        destroy_cached_texture(item.resource);
    }
    m_retired_textures.clear();

    for (auto& entry : m_cache)
        destroy_cached_texture(entry);
    m_cache.clear();

    if (m_lease_tracker)
        m_lease_tracker->clear_all_render_thread_stores(this);

    return released;
}

void* DmaBufTextureImporter::create_gpu_fence() const
{
    if (m_fence_hooks.create_fence)
        return m_fence_hooks.create_fence();
#if defined(RAVEL_HAS_EGL_DMABUF)
    auto* gl_ctx = QOpenGLContext::currentContext();
    if (!gl_ctx)
        return nullptr;
    auto* extra = gl_ctx->extraFunctions();
    if (!extra)
        return nullptr;
    GLsync const sync = extra->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (sync)
        extra->glFlush();
    return static_cast<void*>(sync);
#else
    return nullptr;
#endif
}

void DmaBufTextureImporter::destroy_gpu_fence(void* sync) const
{
    if (m_fence_hooks.destroy_fence) {
        if (sync)
            m_fence_hooks.destroy_fence(sync);
        return;
    }
#if defined(RAVEL_HAS_EGL_DMABUF)
    if (!sync)
        return;
    if (auto* gl_ctx = QOpenGLContext::currentContext()) {
        if (auto* extra = gl_ctx->extraFunctions())
            extra->glDeleteSync(static_cast<GLsync>(sync));
    }
#else
    (void)sync;
#endif
}

bool DmaBufTextureImporter::is_gpu_fence_signaled(void* sync, u64 flush_flag) const
{
    if (m_fence_hooks.is_signaled)
        return !sync || m_fence_hooks.is_signaled(sync, flush_flag);
#if defined(RAVEL_HAS_EGL_DMABUF)
    if (!sync)
        return true;
    auto* gl_ctx = QOpenGLContext::currentContext();
    auto* extra = gl_ctx ? gl_ctx->extraFunctions() : nullptr;
    if (!extra)
        return true;
    // Always poll with 0 ns timeout to preserve 120 Hz render-thread frame pacing;
    // unsignaled fences are retried on the next frame via window->update().
    GLenum const status = extra->glClientWaitSync(
        static_cast<GLsync>(sync),
        flush_flag != 0 ? GL_SYNC_FLUSH_COMMANDS_BIT : 0,
        0ULL);
    if (status == GL_WAIT_FAILED && debug_graphics_enabled())
        std::cerr << "ravel-shell: qt-dmabuf glClientWaitSync returned GL_WAIT_FAILED\n";
    return status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED || status == GL_WAIT_FAILED;
#else
    (void)sync;
    (void)flush_flag;
    return true;
#endif
}

void DmaBufTextureImporter::destroy_cached_texture(CachedTexture& resource)
{
    if (resource.qsg_texture) {
        delete resource.qsg_texture;
        resource.qsg_texture = nullptr;
    }
#if defined(RAVEL_HAS_EGL_DMABUF)
    if (resource.gl_texture != 0) {
        if (auto* gl_ctx = QOpenGLContext::currentContext()) {
            if (auto* funcs = gl_ctx->functions()) {
                GLuint tex = resource.gl_texture;
                funcs->glDeleteTextures(1, &tex);
            }
        }
        resource.gl_texture = 0;
    }
    if (resource.egl_image && resource.egl_display && m_fn_egl_destroy_image) {
        auto* destroy_image = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(m_fn_egl_destroy_image);
        destroy_image(static_cast<EGLDisplay>(resource.egl_display), static_cast<EGLImageKHR>(resource.egl_image));
        resource.egl_image = nullptr;
    }
#endif
}

}
