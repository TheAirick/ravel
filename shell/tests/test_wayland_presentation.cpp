#include "actions/ContextActionsManager.h"
#include "boosts/BoostsManager.h"
#include "credentials/CredentialManager.h"
#include "config/AppIconManager.h"
#include "config/ChromeResolver.h"
#include "config/FallbackLauncher.h"
#include "config/OnboardingManager.h"
#include "importer/BrowserImportService.h"
#include "config/RavelConfig.h"
#include "config/BuildInfo.h"
#include "config/UpdateWatcher.h"
#include "vim/VimHintController.h"
#include "engine/BackingStoreRelease.h"
#include "engine/DmaBufTextureImporter.h"
#include "engine/HoverOverlayRenderer.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/RoundedWebViewNode.h"
#include "engine/ViewportResizeCoalescer.h"
#include "engine/WaylandGpu.h"
#include "engine/WindowPointerTracker.h"
#include "ipc/ShellHandoff.h"
#include "lifecycle/TabLifecycleManager.h"
#include "lifecycle/TabMemorySampler.h"
#include "rules/RulesManager.h"
#include "palette/PaletteProvider.h"
#include "media/HyprlandPipPlacement.h"
#include "media/MediaController.h"
#include "media/MprisService.h"
#include "media/PipGeometryStore.h"
#include "model/DownloadGuard.h"
#include "model/DownloadsManager.h"
#include "model/EssentialsModel.h"
#include "model/HistoryStore.h"
#include "model/PeekGeometryStore.h"
#include "model/SidebarListModel.h"
#include "model/SitePrefsStore.h"
#include "model/StartPageController.h"
#include "model/TabManager.h"
#include "model/WorkspacesModel.h"
#include "reader/ReaderText.h"

#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickItemGrabResult>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <AK/Array.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Vector.h>
#include <LibGfx/Cursor.h>
#include <LibMain/Main.h>

#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QThread>
#include <QUrl>
#include <QtQml>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(RAVEL_HAS_WAYLAND_DMABUF)
#    include <libdrm/drm_fourcc.h>
#else
#    ifndef DRM_FORMAT_MOD_LINEAR
#        define DRM_FORMAT_MOD_LINEAR 0ULL
#    endif
#    ifndef DRM_FORMAT_MOD_INVALID
#        define DRM_FORMAT_MOD_INVALID ((1ULL << 56) - 1ULL)
#    endif
#    ifndef DRM_FORMAT_ARGB8888
#        define DRM_FORMAT_ARGB8888 0x34325241U
#    endif
#    ifndef DRM_FORMAT_XRGB8888
#        define DRM_FORMAT_XRGB8888 0x34325258U
#    endif
#    ifndef DRM_FORMAT_ABGR8888
#        define DRM_FORMAT_ABGR8888 0x34324241U
#    endif
#    ifndef DRM_FORMAT_XBGR8888
#        define DRM_FORMAT_XBGR8888 0x34324258U
#    endif
#    ifndef DRM_FORMAT_NV12
#        define DRM_FORMAT_NV12 0x3231564EU
#    endif
#endif

namespace {

int failures = 0;

void check(bool condition, char const* name)
{
    if (!condition) {
        std::cerr << "FAIL: " << name << '\n';
        ++failures;
        return;
    }
    std::cout << "PASS: " << name << '\n';
}

template <typename Predicate>
bool wait_until(Predicate&& predicate, int timeoutMs = 1000)
{
    QElapsedTimer timer;
    timer.start();
    while (true) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (predicate())
            return true;
        if (timer.elapsed() >= timeoutMs)
            return false;
        QThread::msleep(5);
    }
}

void test_modifier_selection()
{
    constexpr u64 tiled_modifier = 0x0300000000606010ULL;
    constexpr u64 other_modifier = 0x0300000000606014ULL;

    // 1. Empty importable modifier list accepts any modifier as-is.
    {
        auto result = Ravel::wayland_modifier_for_layout(tiled_modifier, {});
        check(result.has_value() && *result == tiled_modifier,
            "wayland_modifier_for_layout accepts any modifier when compositor advertises none");
    }

    // 2. Exact match in advertised modifier list is returned verbatim.
    {
        Array<u64, 2> const advertised { DRM_FORMAT_MOD_LINEAR, tiled_modifier };
        auto result = Ravel::wayland_modifier_for_layout(tiled_modifier, advertised.span());
        check(result.has_value() && *result == tiled_modifier,
            "wayland_modifier_for_layout returns exact match from advertised modifiers");
    }

    // 3. Linear dma-buf falls back to DRM_FORMAT_MOD_INVALID when compositor only accepts implicit modifiers.
    {
        Array<u64, 1> const implicit_only { DRM_FORMAT_MOD_INVALID };
        auto result = Ravel::wayland_modifier_for_layout(DRM_FORMAT_MOD_LINEAR, implicit_only.span());
        check(result.has_value() && *result == DRM_FORMAT_MOD_INVALID,
            "wayland_modifier_for_layout maps LINEAR -> INVALID when compositor only supports implicit modifier");
    }

    // 4. Non-linear tiled dma-buf is rejected when compositor only supports implicit modifier.
    {
        Array<u64, 1> const implicit_only { DRM_FORMAT_MOD_INVALID };
        auto result = Ravel::wayland_modifier_for_layout(tiled_modifier, implicit_only.span());
        check(!result.has_value(),
            "wayland_modifier_for_layout rejects tiled modifier when compositor only supports implicit modifier");
    }

    // 5. Incompatible tiled modifier is rejected so Ravel falls back cleanly to qsg-texture.
    {
        Array<u64, 2> const advertised { DRM_FORMAT_MOD_LINEAR, other_modifier };
        auto result = Ravel::wayland_modifier_for_layout(tiled_modifier, advertised.span());
        check(!result.has_value(),
            "wayland_modifier_for_layout rejects unadvertised tiled modifier");
    }
}

void test_opaque_drm_formats()
{
    check(Ravel::opaque_drm_format(DRM_FORMAT_ARGB8888) == DRM_FORMAT_XRGB8888,
        "opaque_drm_format maps ARGB8888 -> XRGB8888");
    check(Ravel::opaque_drm_format(DRM_FORMAT_ABGR8888) == DRM_FORMAT_XBGR8888,
        "opaque_drm_format maps ABGR8888 -> XBGR8888");
    check(Ravel::opaque_drm_format(DRM_FORMAT_XRGB8888) == DRM_FORMAT_XRGB8888,
        "opaque_drm_format preserves XRGB8888");
    check(Ravel::opaque_drm_format(DRM_FORMAT_NV12) == DRM_FORMAT_NV12,
        "opaque_drm_format preserves NV12");
}

void test_off_wayland_and_zero_telemetry()
{
    // Without QGuiApplication, Wayland discovery degrades gracefully to empty without crashing.
    check(Ravel::wayland_application() == nullptr,
        "wayland_application returns nullptr without QGuiApplication");
    check(!Ravel::wayland_compositor_main_device().has_value(),
        "wayland_compositor_main_device returns empty off Wayland");

    auto libexec_or_error = Ravel::RavelWebApplication::resolve_ladybird_libexec_dir();
    check(!libexec_or_error.is_error(),
        "RavelWebApplication::resolve_ladybird_libexec_dir succeeds");
    if (libexec_or_error.is_error())
        return;

    char arg0[] = "ravel-presentation-tests";
    char temp_profile[] = "--temporary-profile";
    char headless_flag[] = "--headless";
    char* argv[3] = { arg0, temp_profile, headless_flag };
    Vector<AK::StringView> views;
    for (auto* arg : argv)
        views.append(AK::StringView(arg, std::strlen(arg)));

    Main::Arguments args {
        .argc = 3,
        .argv = argv,
        .strings = views.span(),
    };

    auto app_or_error = Ravel::RavelWebApplication::create(
        args,
        libexec_or_error.release_value(),
        Ravel::RavelWebApplication::EventLoopMode::NativeHeadless,
        Ravel::RavelWebApplication::ProcessCoordination::Isolated);
    check(!app_or_error.is_error(), "RavelWebApplication initializes cleanly in NativeHeadless mode");
    if (app_or_error.is_error())
        return;

    auto web_app = app_or_error.release_value();

#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    check(!WebView::Application::settings().update_checks_enabled(),
        "zero-telemetry: upstream UpdateChecker update_checks_enabled is disabled");
    check(!WebView::Application::settings().automatic_update_checks_allowed(),
        "zero-telemetry: automatic update checks are disallowed");
#endif
    check(WebView::Application::settings().crash_report_sending() == WebView::CrashReportSending::NeverSend,
        "zero-telemetry: crash report sending is set to NeverSend");

    // NativeHeadless mode never advertises a Wayland presentation GPU or modifiers.
    WebView::Application const& base_app = *web_app;
    check(!base_app.platform_presentation_gpu_device().has_value(),
        "NativeHeadless mode advertises no presentation GPU device");
    check(base_app.platform_presentation_drm_format_modifiers().is_empty(),
        "NativeHeadless mode advertises no DRM format modifiers");
}

void test_backing_store_release_lease()
{
    // 1. View finishes first, then Wayland compositor finishes -> released exactly once.
    {
        int release_count = 0;
        auto lease = make_ref_counted<Ravel::BackingStoreRelease>([&]() { ++release_count; });

        check(!lease->is_released(), "lease starts unreleased");
        check(lease->view_finished_reading(), "first view_finished_reading claims view half");
        check(!lease->is_released() && release_count == 0,
            "lease stays unreleased until compositor finishes");
        check(!lease->view_finished_reading(), "duplicate view_finished_reading returns false");
        check(release_count == 0, "duplicate view_finished_reading does not fire callback");

        lease->compositor_finished_reading();
        check(lease->is_released() && release_count == 1,
            "view-then-compositor fires release callback exactly once");

        lease->compositor_finished_reading();
        check(release_count == 1, "duplicate compositor_finished_reading never double-releases");
    }

    // 2. Wayland compositor finishes first, then view finishes -> released exactly once.
    {
        int release_count = 0;
        auto lease = make_ref_counted<Ravel::BackingStoreRelease>([&]() { ++release_count; });

        lease->compositor_finished_reading();
        check(!lease->is_released() && release_count == 0,
            "compositor-first does not prematurely release before view finishes");

        check(lease->view_finished_reading(), "view_finished_reading completes compositor-first lease");
        check(lease->is_released() && release_count == 1,
            "compositor-then-view fires release callback exactly once");

        check(!lease->view_finished_reading() && release_count == 1,
            "second view_finished_reading after completion returns false without double-release");
    }

    // 3. Runtime fallback retirement simulation: retired store held by compositor,
    //    intercepted once on view release, removed on completion so reused bitmap IDs are not intercepted.
    {
        struct RetiredEntry {
            u64 page_id;
            i32 bitmap_id;
            NonnullRefPtr<Ravel::BackingStoreRelease> release;
        };
        Vector<RetiredEntry> retired;
        int compositor_notify_count = 0;

        auto lease = make_ref_counted<Ravel::BackingStoreRelease>([&]() { ++compositor_notify_count; });
        retired.append({ 7, 42, lease });

        auto intercept_view_release = [&](u64 page_id, i32 bitmap_id) -> bool {
            if (auto index = retired.find_first_index_if([&](auto const& store) {
                    return store.page_id == page_id && store.bitmap_id == bitmap_id;
                });
                index.has_value()) {
                auto& entry_release = *retired[*index].release;
                bool const handled = entry_release.view_finished_reading();
                if (entry_release.is_released())
                    retired.remove(*index);
                if (handled)
                    return true;
            }
            return false;
        };

        // Compositor releases wl_buffer before view calls release_backing_store(42).
        lease->compositor_finished_reading();
        check(compositor_notify_count == 0 && retired.size() == 1,
            "fallback retirement: wl_buffer.release waits for view before notifying compositor");

        // View releases bitmap 42 -> lease handles it, notifies compositor once, removes itself.
        check(intercept_view_release(7, 42),
            "fallback retirement: view release is intercepted by retired lease");
        check(compositor_notify_count == 1 && retired.is_empty(),
            "fallback retirement: lease fires exactly once and removes itself");

        // A later presentation reusing bitmap ID 42 must not be intercepted by the completed lease.
        check(!intercept_view_release(7, 42) && compositor_notify_count == 1,
            "fallback retirement: reused bitmap ID passes through normally with zero double-release");
    }
}

void test_rounded_rect_sdf_and_dmabuf_importer_helpers()
{
    // 1. Corner radius clamping
    check(Ravel::clamp_corner_radius(-5.0f, 100.0f, 100.0f) == 0.0f,
        "clamp_corner_radius clamps negative radius to 0");
    check(std::abs(Ravel::clamp_corner_radius(10.0f, 1200.0f, 800.0f) - 10.0f) < 0.001f,
        "clamp_corner_radius preserves valid 10px radius");
    check(std::abs(Ravel::clamp_corner_radius(100.0f, 40.0f, 80.0f) - 20.0f) < 0.001f,
        "clamp_corner_radius clamps excessive radius to half min dimension");

    // 2. Signed distance field geometry
    float const centerDist = Ravel::rounded_rect_sdf(500.0f, 400.0f, 1000.0f, 800.0f, 10.0f);
    check(centerDist < -300.0f, "rounded_rect_sdf is deeply negative at interior center");
    float const topEdgeMid = Ravel::rounded_rect_sdf(500.0f, 0.0f, 1000.0f, 800.0f, 10.0f);
    check(std::abs(topEdgeMid) < 0.001f, "rounded_rect_sdf is 0 at top edge midpoint");
    float const outerCorner = Ravel::rounded_rect_sdf(0.0f, 0.0f, 1000.0f, 800.0f, 10.0f);
    float const expectedOuterCorner = (std::sqrt(2.0f) - 1.0f) * 10.0f;
    check(std::abs(outerCorner - expectedOuterCorner) < 0.01f,
        "rounded_rect_sdf at outer corner (0,0) equals (sqrt(2)-1)*r");

    // 3. Anti-aliased coverage across 1x, 1.5x, and 2x DPR
    for (float dpr : { 1.0f, 1.5f, 2.0f }) {
        float const covCenter = Ravel::rounded_rect_coverage(500.0f, 400.0f, 1000.0f, 800.0f, 10.0f, dpr);
        float const covCorner = Ravel::rounded_rect_coverage(0.0f, 0.0f, 1000.0f, 800.0f, 10.0f, dpr);
        float const arcCoord = 10.0f - 10.0f / std::sqrt(2.0f);
        float const covArc = Ravel::rounded_rect_coverage(arcCoord, arcCoord, 1000.0f, 800.0f, 10.0f, dpr);
        check(covCenter > 0.999f && covCorner < 0.001f && std::abs(covArc - 0.5f) < 0.02f,
            "rounded_rect_coverage produces opaque interior, clipped corner, and 0.5 boundary");
    }
    check(Ravel::rounded_rect_coverage(0.0f, 0.0f, 1000.0f, 800.0f, 0.0f, 1.0f) == 1.0f,
        "rounded_rect_coverage leaves sharp corner opaque when radius == 0");

    // 4. EGL dma-buf attribute list builder (1-plane with modifier, implicit modifier, and 2-plane)
    {
        constexpr u64 nvModifier = 0x0300000000606014ULL;
        Array<Ravel::DmaBufPlaneSpec, 1> const singlePlane { Ravel::DmaBufPlaneSpec { 17, 0, 5120 } };
        auto attrs = Ravel::build_egl_dmabuf_attributes(1280, 720, DRM_FORMAT_XRGB8888, nvModifier, true, singlePlane.span());
        check(attrs.size() == 17 && attrs.last() == 0x3038 /* EGL_NONE */,
            "build_egl_dmabuf_attributes emits 1-plane attributes with 64-bit modifier and EGL_NONE");
        check(attrs[1] == 1280 && attrs[3] == 720 && attrs[5] == static_cast<int>(DRM_FORMAT_XRGB8888)
                && attrs[7] == 17 && attrs[9] == 0 && attrs[11] == 5120
                && attrs[13] == static_cast<int>(nvModifier & 0xffffffffULL)
                && attrs[15] == static_cast<int>(nvModifier >> 32),
            "build_egl_dmabuf_attributes encodes width, height, fourcc, fd, offset, pitch, and hi/lo modifier");

        auto implicitAttrs = Ravel::build_egl_dmabuf_attributes(1280, 720, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_INVALID, true, singlePlane.span());
        check(implicitAttrs.size() == 13 && implicitAttrs.last() == 0x3038 /* EGL_NONE */,
            "build_egl_dmabuf_attributes omits modifier attributes for DRM_FORMAT_MOD_INVALID");

        Array<Ravel::DmaBufPlaneSpec, 2> const twoPlanes {
            Ravel::DmaBufPlaneSpec { 17, 0, 1280 },
            Ravel::DmaBufPlaneSpec { 18, 921600, 1280 },
        };
        auto multiAttrs = Ravel::build_egl_dmabuf_attributes(1280, 720, DRM_FORMAT_NV12, DRM_FORMAT_MOD_LINEAR, true, twoPlanes.span());
        check(multiAttrs.size() == 27 && multiAttrs.last() == 0x3038 /* EGL_NONE */,
            "build_egl_dmabuf_attributes emits all plane attributes for multi-plane dma-bufs");
    }

    // 5. QtDmaBufLeaseTracker thread-safe lease discipline
    {
        Ravel::QtDmaBufLeaseTracker tracker;
        check(!tracker.holds(1, 0), "QtDmaBufLeaseTracker starts with no held stores");

        tracker.set_pending_store({ 1, 10 });
        check(tracker.holds(1, 10), "QtDmaBufLeaseTracker holds pending backing store");

        tracker.mark_bound_store({ 1, 10 });
        tracker.set_pending_store({ 1, 11 });
        check(tracker.holds(1, 10) && tracker.holds(1, 11),
            "QtDmaBufLeaseTracker holds both currently bound and next pending store");

        // Switch bound to 11, move 10 to in-flight until GPU fence signals.
        tracker.add_in_flight_store({ 1, 10 });
        tracker.mark_bound_store({ 1, 11 });
        check(tracker.holds(1, 10) && tracker.holds(1, 11),
            "QtDmaBufLeaseTracker keeps retired store held while GPU fence is in-flight");

        Array<Ravel::BackingStoreId, 1> const done { Ravel::BackingStoreId { 1, 10 } };
        tracker.remove_in_flight_stores(done.span());
        check(!tracker.holds(1, 10) && tracker.holds(1, 11),
            "QtDmaBufLeaseTracker releases store once GPU fence completes");

        tracker.clear_pending_store();
        tracker.clear_all_render_thread_stores();
        check(!tracker.holds(1, 11) && tracker.all_held_stores().is_empty(),
            "QtDmaBufLeaseTracker clears all leases cleanly on teardown");
    }

    // 6. DmaBufCacheKey identity comparisons
    {
        int dummyA = 0;
        int dummyB = 0;
        Ravel::DmaBufCacheKey a { &dummyA, 10, 200, 1280, 720, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR };
        Ravel::DmaBufCacheKey aSame = a;
        Ravel::DmaBufCacheKey diffInode = a;
        diffInode.inode = 201;
        Ravel::DmaBufCacheKey diffPtr = a;
        diffPtr.shared_image_buffer = &dummyB;
        check(a == aSame && !(a == diffInode) && !(a == diffPtr),
            "DmaBufCacheKey differentiates pointer, device, inode, size, format, and modifier");
    }

    // 7. Mid-stream qt-dmabuf fallback and teardown release every bound & in-flight backing store.
    {
        auto tracker = std::make_shared<Ravel::QtDmaBufLeaseTracker>();
        Ravel::DmaBufTextureImporter importer(tracker);

        Ravel::BackingStoreId const storeA { 7, 101 };
        Ravel::BackingStoreId const storeB { 7, 102 };

        tracker->set_pending_store(storeA);
        importer.set_active_binding(nullptr, storeA);
        check(tracker->holds(storeA.page_id, storeA.bitmap_id),
            "mid-stream fallback: bound store A is held by tracker");

        // Switch from A -> B so A enters in-flight fence list while B becomes bound.
        tracker->set_pending_store(storeB);
        importer.set_active_binding(nullptr, storeB);
        check(tracker->holds(storeA.page_id, storeA.bitmap_id) && tracker->holds(storeB.page_id, storeB.bitmap_id),
            "mid-stream fallback: switching A -> B holds both in-flight A and bound B");

        // Non-blocking poll releases A once fence is complete (null fence without GL context).
        auto completed = importer.poll_completed_releases(false);
        check(completed.contains_slow(storeA) && !tracker->holds(storeA.page_id, storeA.bitmap_id)
                && tracker->holds(storeB.page_id, storeB.bitmap_id),
            "mid-stream fallback: poll_completed_releases returns A and keeps B held");

        // Simulate fallbackFromQtDmaBuf clearing pending store, then updatePaintNode / ~RavelWebViewRootNode
        // calling destroy_all_resources() to release B back to the GUI thread.
        tracker->clear_pending_store();
        check(tracker->holds(storeB.page_id, storeB.bitmap_id),
            "mid-stream fallback: clearing pending store alone leaves bound B held until render-thread teardown");

        auto releasedOnFallback = importer.destroy_all_resources();
        check(releasedOnFallback.contains_slow(storeB)
                && !tracker->holds(storeB.page_id, storeB.bitmap_id)
                && tracker->all_held_stores().is_empty(),
            "mid-stream fallback: destroy_all_resources releases B and clears all tracker leases");
    }

    // 7b. RAV-69: qt-dmabuf draw-fence ordering and safe fallback.
    // A store is returned immediately on switch ONLY when a draw fence was recorded after the
    // frame that last bound it (frameSwapped) AND that fence has already signaled. Otherwise any
    // unsignaled draw fence is destroyed and a fresh in-flight fence is inserted at sync time.
    {
        struct FakeFence {
            int id { 0 };
            bool signaled { false };
            bool destroyed { false };
        };

        auto tracker = std::make_shared<Ravel::QtDmaBufLeaseTracker>();
        Ravel::DmaBufTextureImporter importer(tracker);

        std::vector<std::unique_ptr<FakeFence>> fences;
        bool fencesSupported = true;
        int nextId = 1;
        importer.set_fence_hooks_for_testing({
            .create_fence = [&]() -> void* {
                if (!fencesSupported)
                    return nullptr;
                auto f = std::make_unique<FakeFence>();
                f->id = nextId++;
                void* ptr = f.get();
                fences.push_back(std::move(f));
                return ptr;
            },
            .destroy_fence = [](void* raw) {
                if (raw)
                    static_cast<FakeFence*>(raw)->destroyed = true;
            },
            .is_signaled = [](void* raw, u64) -> bool {
                return !raw || static_cast<FakeFence*>(raw)->signaled;
            },
        });

        Ravel::BackingStoreId const storeA { 9, 1 };
        Ravel::BackingStoreId const storeB { 9, 2 };
        Ravel::BackingStoreId const storeC { 9, 3 };
        Ravel::BackingStoreId const storeD { 9, 4 };

        // Case 1: Switching A -> B BEFORE frameSwapped records a draw fence must NOT release A immediately.
        tracker->set_pending_store(storeA);
        auto imm0 = importer.set_active_binding(nullptr, storeA);
        check(imm0.is_empty(), "qt-dmabuf fence ordering: initial bind returns no immediate releases");
        tracker->set_pending_store(storeB);
        auto immNoDrawFence = importer.set_active_binding(nullptr, storeB);
        check(immNoDrawFence.is_empty()
                && tracker->holds(storeA.page_id, storeA.bitmap_id)
                && importer.has_in_flight_releases()
                && fences.size() == 1,
            "qt-dmabuf fence ordering: switch without draw fence keeps A in flight behind a fresh sync fence");
        check(importer.poll_completed_releases(false).is_empty(),
            "qt-dmabuf fence ordering: unsignaled sync fence keeps A held");
        fences[0]->signaled = true;
        auto polledA = importer.poll_completed_releases(true);
        check(polledA.contains_slow(storeA) && fences[0]->destroyed && !tracker->holds(storeA.page_id, storeA.bitmap_id),
            "qt-dmabuf fence ordering: signaled sync fence releases A and destroys fence");

        // Case 2: frameSwapped records draw fence for B; once signaled, switching B -> C releases B immediately.
        importer.record_active_draw_fence();
        check(fences.size() == 2, "qt-dmabuf fence ordering: record_active_draw_fence creates draw fence");
        fences[1]->signaled = true;
        tracker->set_pending_store(storeC);
        auto immSignaled = importer.set_active_binding(nullptr, storeC);
        check(immSignaled.contains_slow(storeB)
                && fences[1]->destroyed
                && !importer.has_in_flight_releases()
                && !tracker->holds(storeB.page_id, storeB.bitmap_id)
                && tracker->holds(storeC.page_id, storeC.bitmap_id),
            "qt-dmabuf fence ordering: signaled post-swap draw fence releases B immediately on B -> C");

        // Case 3: frameSwapped records draw fence for C that is NOT yet signaled; switching C -> D must
        // destroy the old unsignaled draw fence and create a FRESH in-flight fence at sync time.
        importer.record_active_draw_fence();
        check(fences.size() == 3 && !fences[2]->signaled,
            "qt-dmabuf fence ordering: draw fence for C starts unsignaled");
        tracker->set_pending_store(storeD);
        auto immUnsignaled = importer.set_active_binding(nullptr, storeD);
        check(immUnsignaled.is_empty()
                && fences[2]->destroyed
                && fences.size() == 4
                && !fences[3]->destroyed
                && tracker->holds(storeC.page_id, storeC.bitmap_id)
                && importer.has_in_flight_releases(),
            "qt-dmabuf fence ordering: unsignaled draw fence is destroyed and replaced with fresh in-flight fence");
        fences[3]->signaled = true;
        auto polledC = importer.poll_completed_releases(true);
        check(polledC.contains_slow(storeC) && fences[3]->destroyed && !tracker->holds(storeC.page_id, storeC.bitmap_id),
            "qt-dmabuf fence ordering: fresh in-flight fence releases C once signaled");

        // Case 4: When fences are unsupported (create_fence returns nullptr), fall back to old in-flight path.
        fencesSupported = false;
        importer.record_active_draw_fence();
        tracker->set_pending_store(storeA);
        auto immUnsupported = importer.set_active_binding(nullptr, storeA);
        check(immUnsupported.is_empty()
                && tracker->holds(storeD.page_id, storeD.bitmap_id)
                && importer.has_in_flight_releases(),
            "qt-dmabuf fence ordering: unsupported fences fall back to delayed in-flight release path");
        auto polledD = importer.poll_completed_releases(true);
        check(polledD.contains_slow(storeD) && !tracker->holds(storeD.page_id, storeD.bitmap_id),
            "qt-dmabuf fence ordering: fallback poll releases D");

        (void)importer.destroy_all_resources();
    }

    // 8. RoundedWebViewMaterial requires full matrix so Split View items at x > 0 keep local UVs/corners.
    {
        Ravel::RoundedWebViewMaterial material;
        check(material.flags().testFlag(QSGMaterial::RequiresFullMatrix),
            "RoundedWebViewMaterial enables QSGMaterial::RequiresFullMatrix");
    }
}

void test_shell_handoff_and_peek_geometry_store();

void test_hover_overlay_and_qml_policy()
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    int argc = 1;
    char arg0[] = "ravel-presentation-tests";
    char* argv[1] = { arg0 };
    QGuiApplication app(argc, argv);

    // 1. Blank / whitespace URLs and impossibly narrow widths return a null image (hidden).
    {
        check(Ravel::render_hover_preview_pill(QString(), 600, 1.0).isNull(),
            "hover pill renderer returns null for empty URL");
        check(Ravel::render_hover_preview_pill(QStringLiteral("   \t\n "), 600, 2.0).isNull(),
            "hover pill renderer returns null for whitespace-only URL");
        check(Ravel::render_hover_preview_pill(QStringLiteral("https://example.com"), 0, 1.0).isNull(),
            "hover pill renderer returns null for zero max width");
        check(Ravel::render_hover_preview_pill(QStringLiteral("https://example.com"), 12, 1.0).isNull(),
            "hover pill renderer returns null when max width is below minimum pill width");
    }

    // 2. Normal URL renders a crisp premultiplied ARGB32 pill with rounded corners and text pixels at 1x, 1.5x, and 2x DPR.
    {
        auto const img1x = Ravel::render_hover_preview_pill(QStringLiteral("https://example.com/watch?v=test"), 640, 1.0);
        check(!img1x.isNull(), "hover pill renderer produces non-null image at 1x DPR");
        check(img1x.format() == QImage::Format_ARGB32_Premultiplied,
            "hover pill uses QImage::Format_ARGB32_Premultiplied for WL_SHM_FORMAT_ARGB8888");
        check(img1x.height() == Ravel::HoverOverlayMetrics::height && img1x.width() >= Ravel::HoverOverlayMetrics::min_logical_width && img1x.width() <= 640,
            "hover pill 1x dimensions are within expected bounds");
        check(std::abs(img1x.devicePixelRatio() - 1.0) < 0.001, "hover pill preserves 1x devicePixelRatio");
        check(qAlpha(img1x.pixel(0, 0)) == 0, "hover pill outer corner pixel is transparent (rounded rect)");

        QRgb const centerBg = img1x.pixel(img1x.width() / 2, img1x.height() / 2);
        check(qAlpha(centerBg) > 200, "hover pill interior has opaque dark-glass background");

        bool hasTextContrast = false;
        for (int y = 4; y < img1x.height() - 4 && !hasTextContrast; ++y) {
            for (int x = 8; x < img1x.width() - 8; ++x) {
                QRgb const px = img1x.pixel(x, y);
                if (qRed(px) > 100 && qGreen(px) > 100 && qBlue(px) > 100) {
                    hasTextContrast = true;
                    break;
                }
            }
        }
        check(hasTextContrast, "hover pill renders visible URL text pixels");

        auto const img2x = Ravel::render_hover_preview_pill(QStringLiteral("https://example.com/watch?v=test"), 640, 2.0);
        check(!img2x.isNull()
                && img2x.format() == QImage::Format_ARGB32_Premultiplied
                && img2x.height() == Ravel::HoverOverlayMetrics::height * 2
                && img2x.width() == img1x.width() * 2
                && std::abs(img2x.devicePixelRatio() - 2.0) < 0.001,
            "hover pill 2x HiDPI image scales physical pixels cleanly with DPR=2.0");

        auto const img15x = Ravel::render_hover_preview_pill(QStringLiteral("https://example.com/watch?v=test"), 640, 1.5);
        check(!img15x.isNull()
                && img15x.height() == static_cast<int>(std::lround(Ravel::HoverOverlayMetrics::height * 1.5))
                && std::abs(img15x.devicePixelRatio() - 1.5) < 0.001,
            "hover pill fractional 1.5x HiDPI image scales cleanly");
    }

    // 3. Long URL is middle-elided cleanly and clamped to maxLogicalWidth.
    {
        QString const longUrl = QStringLiteral("https://www.youtube.com/watch?v=") + QString(400, QLatin1Char('a'));
        constexpr int maxLogicalWidth = 260;
        auto const imgLong = Ravel::render_hover_preview_pill(longUrl, maxLogicalWidth, 2.0);
        check(!imgLong.isNull(), "hover pill renderer handles very long URL");
        check(imgLong.deviceIndependentSize().width() <= static_cast<qreal>(maxLogicalWidth) + 0.5,
            "hover pill clamps very long URL logical width to maxLogicalWidth");
        check(imgLong.width() <= maxLogicalWidth * 2,
            "hover pill clamps very long URL physical width at 2x DPR");
    }

    // 4. Bottom-left overlay positioning relative to view surface origin.
    {
        QPoint const pos = Ravel::hover_preview_pill_position(QPoint(10, 46), QSize(1280, 754), QSize(220, 28));
        check(pos == QPoint(18, 764),
            "hover_preview_pill_position places pill at bottom-left with Theme.spaceSm margin");

        QPoint const clampedPos = Ravel::hover_preview_pill_position(QPoint(0, 46), QSize(300, 16), QSize(100, 28));
        check(clampedPos == QPoint(8, 46),
            "hover_preview_pill_position clamps y to view top when view is shorter than pill");
    }

    // 4b. RAV-30: HyprlandPipPlacement JSON parsing, monitor-bound clamping, atomic batch generation,
    //     PipGeometryStore hyprland-global v2 round-trip + legacy v1 fallback, and YUV overscan crop tests
    {
        // Capability resolution truth table
        check(Ravel::HyprlandPipPlacement::resolveHyprlandIpcEnabled(true, false, true, false),
            "RAV-30 HyprlandIPC: enables optional Hyprland IPC on Wayland when socket is valid and not disabled");
        check(!Ravel::HyprlandPipPlacement::resolveHyprlandIpcEnabled(false, false, true, false),
            "RAV-30 HyprlandIPC: disables Hyprland IPC off Wayland");
        check(!Ravel::HyprlandPipPlacement::resolveHyprlandIpcEnabled(true, true, true, false),
            "RAV-30 HyprlandIPC: disables Hyprland IPC under offscreen");
        check(!Ravel::HyprlandPipPlacement::resolveHyprlandIpcEnabled(true, false, false, false),
            "RAV-30 HyprlandIPC: disables Hyprland IPC when .socket.sock is unavailable (GNOME/KDE/Sway)");
        check(!Ravel::HyprlandPipPlacement::resolveHyprlandIpcEnabled(true, false, true, true),
            "RAV-30 HyprlandIPC: disables Hyprland IPC when RAVEL_DISABLE_HYPRLAND_PIP_IPC=1");

        // Environment override toggle
        QByteArray const prevDisable = qgetenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC");
        qunsetenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC");
        check(!Ravel::HyprlandPipPlacement::isDisabledByEnvironment(),
            "RAV-30 HyprlandIPC: unset RAVEL_DISABLE_HYPRLAND_PIP_IPC does not disable Hyprland IPC");
        qputenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC", "0");
        check(!Ravel::HyprlandPipPlacement::isDisabledByEnvironment(),
            "RAV-30 HyprlandIPC: RAVEL_DISABLE_HYPRLAND_PIP_IPC=0 does not disable Hyprland IPC");
        qputenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC", "1");
        check(Ravel::HyprlandPipPlacement::isDisabledByEnvironment()
                && !Ravel::HyprlandPipPlacement::isHyprlandAvailable(),
            "RAV-30 HyprlandIPC: RAVEL_DISABLE_HYPRLAND_PIP_IPC=1 cleanly disables Hyprland IPC");
        if (prevDisable.isNull())
            qunsetenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC");
        else
            qputenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC", prevDisable);

        // Max size & size clamping (min 280x158, max 75% screen capped at 1600x900)
        check(Ravel::HyprlandPipPlacement::maxSizeForScreen(QSize(1920, 1080)) == QSize(1440, 810)
                && Ravel::HyprlandPipPlacement::maxSizeForScreen(QSize(3440, 1440)) == QSize(1600, 900)
                && Ravel::HyprlandPipPlacement::maxSizeForScreen(QSize(1280, 720)) == QSize(960, 540)
                && Ravel::HyprlandPipPlacement::maxSizeForScreen(QSize(300, 180)) == QSize(280, 158),
            "RAV-30 HyprlandIPC: maxSizeForScreen clamps to 75% screen capped at 1600x900 with 280x158 floor");
        check(Ravel::HyprlandPipPlacement::clampSizeForScreen(QSize(100, 50), QSize(1920, 1080)) == QSize(280, 158)
                && Ravel::HyprlandPipPlacement::clampSizeForScreen(QSize(2000, 1200), QSize(1920, 1080)) == QSize(1440, 810)
                && Ravel::HyprlandPipPlacement::clampSizeForScreen(QSize(2000, 1200), QSize(3840, 2160)) == QSize(1600, 900),
            "RAV-30 HyprlandIPC: clampSizeForScreen enforces min 280x158 and screen-clamped max");

        // Address validation (strict hex guard against IPC injection)
        check(Ravel::HyprlandPipPlacement::isValidHyprlandAddress(QStringLiteral("0x634a2ce32210"))
                && !Ravel::HyprlandPipPlacement::isValidHyprlandAddress(QStringLiteral("634a2ce32210"))
                && !Ravel::HyprlandPipPlacement::isValidHyprlandAddress(QStringLiteral("0x123;dispatch exec evil"))
                && !Ravel::HyprlandPipPlacement::isValidHyprlandAddress(QStringLiteral("0x")),
            "RAV-30 HyprlandIPC: isValidHyprlandAddress accepts valid 0x hex addresses and rejects malformed/injected strings");

        // j/monitors JSON parsing (multi-monitor offsets, HiDPI scale, rotated transform, reserved bars, disabled skipped)
        QByteArray const monitorsSample = R"JSON([
            {"name":"DP-1","x":0,"y":1080,"width":3440,"height":1440,"scale":1.0,"transform":0,"reserved":[0,32,0,0],"focused":true,"disabled":false},
            {"name":"DP-2","x":760,"y":0,"width":3840,"height":2160,"scale":2.0,"transform":0,"reserved":[0,0,0,0],"focused":false,"disabled":false},
            {"name":"DP-3","x":3440,"y":1080,"width":1920,"height":1080,"scale":1.0,"transform":1,"reserved":[0,0,0,0],"focused":false,"disabled":false},
            {"name":"HDMI-1","x":5000,"y":0,"width":1920,"height":1080,"scale":1.0,"transform":0,"reserved":[0,0,0,0],"focused":false,"disabled":true}
        ])JSON";
        auto const parsedMonitors = Ravel::HyprlandPipPlacement::parseMonitorsJson(monitorsSample);
        check(parsedMonitors.size() == 3
                && parsedMonitors[0].name == QStringLiteral("DP-1")
                && parsedMonitors[0].fullRect() == QRect(0, 1080, 3440, 1440)
                && parsedMonitors[0].workAreaRect() == QRect(0, 1112, 3440, 1408)
                && parsedMonitors[0].focused
                && parsedMonitors[1].fullRect() == QRect(760, 0, 1920, 1080)
                && parsedMonitors[2].fullRect() == QRect(3440, 1080, 1080, 1920),
            "RAV-30 HyprlandIPC: parseMonitorsJson handles multi-monitor offsets, HiDPI scale, rotation transform, reserved bars, and disabled outputs");

        // Monitor-bound target resolution:
        // (1) First-time default -> bottom-right of focused monitor workArea (24px inset)
        // (2) Saved hyprland-global on secondary monitor -> exact restore on DP-2
        // (3) Saved hyprland-global on unplugged monitor -> safely clamped inside focused monitor workArea
        {
            QSize const pipSz(420, 236);
            QPoint const defPos = Ravel::HyprlandPipPlacement::resolveTargetPosition(parsedMonitors, pipSz, false, QPoint());
            QPoint const dp2Restored = Ravel::HyprlandPipPlacement::resolveTargetPosition(parsedMonitors, pipSz, true, QPoint(900, 120));
            QPoint const unpluggedClamped = Ravel::HyprlandPipPlacement::resolveTargetPosition(parsedMonitors, pipSz, true, QPoint(9999, -500));
            check(defPos == QPoint(3440 - 420 - 24, 1080 + 1440 - 236 - 24)
                    && dp2Restored == QPoint(900, 120)
                    && parsedMonitors[0].workAreaRect().contains(QRect(unpluggedClamped, pipSz)),
                "RAV-30 HyprlandIPC: resolveTargetPosition places first-time bottom-right, restores across monitors, and clamps unplugged monitor coords safely");
        }

        // j/clients JSON parsing: strict pid + title + mapped && !hidden match
        {
            QByteArray const clientsSample = R"JSON([
                {"address":"0xaaa1","mapped":true,"hidden":false,"at":[10,20],"size":[800,600],"floating":false,"pinned":false,"pid":9999,"title":"Picture-in-Picture \u2014 Ravel"},
                {"address":"0xbbb2","mapped":true,"hidden":false,"at":[0,1080],"size":[1600,900],"floating":false,"pinned":false,"pid":4242,"title":"YouTube \u2014 Ravel"},
                {"address":"0xccc3","mapped":false,"hidden":false,"at":[0,0],"size":[420,236],"floating":true,"pinned":false,"pid":4242,"title":"Picture-in-Picture \u2014 Ravel"},
                {"address":"0xddd4","mapped":true,"hidden":false,"at":[300,1200],"size":[500,282],"floating":false,"pinned":false,"pid":4242,"title":"Picture-in-Picture \u2014 Ravel"}
            ])JSON";
            auto const found = Ravel::HyprlandPipPlacement::findPipClientInJson(
                clientsSample,
                4242,
                QString::fromUtf8(Ravel::HyprlandPipPlacement::kDefaultPipTitle));
            auto const wrongPid = Ravel::HyprlandPipPlacement::findPipClientInJson(
                clientsSample,
                1111,
                QString::fromUtf8(Ravel::HyprlandPipPlacement::kDefaultPipTitle));
            check(found.has_value()
                    && found->address == QStringLiteral("0xddd4")
                    && found->x == 300 && found->y == 1200
                    && found->width == 500 && found->height == 282
                    && !found->floating && !found->pinned
                    && !wrongPid.has_value(),
                "RAV-30 HyprlandIPC: findPipClientInJson strictly matches pid + exact PiP title + mapped && !hidden");

            // Batch command generation:
            // (a) When !floating && !pinned: includes setfloating + pin + resizewindowpixel + movewindowpixel
            QByteArray const fullBatch = Ravel::HyprlandPipPlacement::buildPlacementBatchCommand(
                *found, QPoint(184, 1192), QSize(600, 338));
            QByteArray const expectedFull = QByteArrayLiteral(
                "[[BATCH]]dispatch setfloating address:0xddd4;dispatch pin address:0xddd4;"
                "dispatch resizewindowpixel exact 600 338,address:0xddd4;"
                "dispatch movewindowpixel exact 184 1192,address:0xddd4");
            // (b) When already floating && pinned: omits setfloating & pin so pin NEVER toggles off!
            Ravel::HyprlandPipPlacement::HyprClient alreadyPinned = *found;
            alreadyPinned.floating = true;
            alreadyPinned.pinned = true;
            QByteArray const pinnedBatch = Ravel::HyprlandPipPlacement::buildPlacementBatchCommand(
                alreadyPinned, QPoint(184, 1192), QSize(600, 338));
            QByteArray const expectedPinned = QByteArrayLiteral(
                "[[BATCH]]dispatch resizewindowpixel exact 600 338,address:0xddd4;"
                "dispatch movewindowpixel exact 184 1192,address:0xddd4");
            check(fullBatch == expectedFull && pinnedBatch == expectedPinned,
                "RAV-30 HyprlandIPC: buildPlacementBatchCommand emits atomic [[BATCH]] and never double-toggles pin");

            // Hyprland 0.56+ Lua eval batch generation & automatic fallback detection
            QByteArray const fullLua = Ravel::HyprlandPipPlacement::buildPlacementLuaEvalCommand(
                *found, QPoint(184, 1192), QSize(600, 338));
            QByteArray const expectedFullLua = QByteArrayLiteral(
                "eval hl.dispatch(hl.dsp.window.float({action=\"set\",window=\"address:0xddd4\"}));"
                "hl.dispatch(hl.dsp.window.pin({window=\"address:0xddd4\"}));"
                "hl.dispatch(hl.dsp.window.resize({x=600,y=338,relative=false,window=\"address:0xddd4\"}));"
                "hl.dispatch(hl.dsp.window.move({x=184,y=1192,relative=false,window=\"address:0xddd4\"}))");
            QByteArray const pinnedLua = Ravel::HyprlandPipPlacement::buildPlacementLuaEvalCommand(
                alreadyPinned, QPoint(184, 1192), QSize(600, 338));
            QByteArray const expectedPinnedLua = QByteArrayLiteral(
                "eval hl.dispatch(hl.dsp.window.resize({x=600,y=338,relative=false,window=\"address:0xddd4\"}));"
                "hl.dispatch(hl.dsp.window.move({x=184,y=1192,relative=false,window=\"address:0xddd4\"}))");
            check(fullLua == expectedFullLua
                    && pinnedLua == expectedPinnedLua
                    && Ravel::HyprlandPipPlacement::responseRequiresLuaDispatch(QByteArrayLiteral("error: [string \"return hl.dispatch(...)\"]"))
                    && !Ravel::HyprlandPipPlacement::responseRequiresLuaDispatch(QByteArrayLiteral("okokok")),
                "RAV-30 HyprlandIPC: buildPlacementLuaEvalCommand emits atomic Hyprland 0.56+ Lua eval and detects Lua fallback cleanly");
        }

        // RAV-30 Green-edge UV overscan crop helper insets right/bottom by ~2 device px cleanly
        {
            QRectF const pipUv = Ravel::compute_pip_overscan_uv_rect(420, 236, 420, 236);
            QRectF const pipUvPadded = Ravel::compute_pip_overscan_uv_rect(420, 236, 512, 256);
            QRectF const pipUvTiny = Ravel::compute_pip_overscan_uv_rect(4, 4, 4, 4);
            check(std::abs(pipUv.x()) < 1e-6 && std::abs(pipUv.y()) < 1e-6
                    && std::abs(pipUv.width() - (418.0 / 420.0)) < 1e-6
                    && std::abs(pipUv.height() - (234.0 / 236.0)) < 1e-6
                    && std::abs(pipUvPadded.width() - (418.0 / 512.0)) < 1e-6
                    && std::abs(pipUvPadded.height() - (234.0 / 256.0)) < 1e-6
                    && std::abs(pipUvTiny.width() - 1.0) < 1e-6,
                "RAV-30: compute_pip_overscan_uv_rect crops 2px right/bottom YUV macroblock edge cleanly");
        }

        // PipGeometryStore hyprland-global v2 round-trip (0700/0600 perms) + legacy v1 & layer-margins fallback
        {
            QTemporaryDir tempDir;
            QString const geomPath = tempDir.filePath(QStringLiteral("ravel/pip-geometry.json"));
            Ravel::PipGeometryStore disabledStore;
            disabledStore.setPersistenceEnabled(false);
            disabledStore.recordGeometry(184, 112, 600, 338, true, QString::fromLatin1(Ravel::PipGeometryStore::kPositionSpaceHyprlandGlobal));
            check(!disabledStore.saveNow() && !QFile::exists(geomPath),
                "RAV-30 HyprlandIPC: PipGeometryStore suppresses disk writes when persistenceEnabled is false");

            Ravel::PipGeometryStore writer;
            writer.setGeometryPathForTesting(geomPath);
            writer.setPersistenceEnabled(true);
            // Plain xdg_toplevel (0, 0) without hyprland-global never sets userPositioned
            writer.recordGeometry(0, 0, 500, 282, true);
            bool const ignoredZeroCoords = !writer.userPositioned() && writer.width() == 500 && writer.height() == 282;
            // hyprland-global accepts real compositor global coordinates (including (0, 0)!)
            writer.recordGeometry(0, 0, 500, 282, true, QString::fromLatin1(Ravel::PipGeometryStore::kPositionSpaceHyprlandGlobal));
            bool const acceptedZeroGlobal = writer.userPositioned() && writer.hasHyprlandGlobalPosition()
                && writer.x() == 0 && writer.y() == 0;
            // Save exact multi-monitor global coordinates (184, 1192, 600x338) tagged "hyprland-global"
            writer.recordGeometry(184, 1192, 600, 338, true, QString::fromLatin1(Ravel::PipGeometryStore::kPositionSpaceHyprlandGlobal));
            bool const saved = writer.saveNow();
            QFileInfo const fi(geomPath);
            QFile::Permissions const fp = fi.permissions();
            QFile::Permissions const dp = QFileInfo(fi.absolutePath()).permissions();
            bool const permsStrict = (fp & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                && (dp & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                               | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0;
            Ravel::PipGeometryStore reader;
            reader.setGeometryPathForTesting(geomPath);
            reader.setPersistenceEnabled(true);
            bool const loaded = reader.load()
                && reader.x() == 184 && reader.y() == 1192
                && reader.width() == 600 && reader.height() == 338
                && reader.userPositioned()
                && reader.hasHyprlandGlobalPosition()
                && reader.positionSpace() == QStringLiteral("hyprland-global");
            check(ignoredZeroCoords && acceptedZeroGlobal && saved && permsStrict && loaded,
                "RAV-30 HyprlandIPC: PipGeometryStore round-trips hyprland-global v2 (x,y,w,h) with 0700/0600 perms and rejects untagged (0,0)");

            // Legacy v1 file AND legacy layer-margins v2 file: preserve saved size while rejecting untagged/non-global x/y
            QString const legacyPath = tempDir.filePath(QStringLiteral("ravel/pip-legacy-v1.json"));
            QFile legacyFile(legacyPath);
            bool const wroteLegacy = legacyFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
                && legacyFile.write("{\"version\":1,\"x\":0,\"y\":1080,\"userPositioned\":true,\"width\":960,\"height\":540}") > 0;
            legacyFile.close();
            Ravel::PipGeometryStore legacyReader;
            legacyReader.setGeometryPathForTesting(legacyPath);
            legacyReader.setPersistenceEnabled(true);
            bool const legacyLoaded = wroteLegacy
                && legacyReader.load()
                && legacyReader.width() == 960
                && legacyReader.height() == 540
                && !legacyReader.hasHyprlandGlobalPosition()
                && legacyReader.positionSpace().isEmpty();

            QString const oldLayerPath = tempDir.filePath(QStringLiteral("ravel/pip-old-layer.json"));
            QFile oldLayerFile(oldLayerPath);
            bool const wroteOldLayer = oldLayerFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
                && oldLayerFile.write("{\"version\":2,\"positionSpace\":\"layer-margins\",\"x\":100,\"y\":80,\"userPositioned\":true,\"width\":720,\"height\":405}") > 0;
            oldLayerFile.close();
            Ravel::PipGeometryStore oldLayerReader;
            oldLayerReader.setGeometryPathForTesting(oldLayerPath);
            oldLayerReader.setPersistenceEnabled(true);
            bool const oldLayerLoaded = wroteOldLayer
                && oldLayerReader.load()
                && oldLayerReader.width() == 720
                && oldLayerReader.height() == 405
                && !oldLayerReader.hasHyprlandGlobalPosition()
                && oldLayerReader.positionSpace().isEmpty();

            check(legacyLoaded && oldLayerLoaded,
                "RAV-30 HyprlandIPC: legacy v1 and old layer-margins files preserve saved size while clearing non-global positionSpace");
        }
    }

    // 5. Real Main.qml + RavelWebViewItem: hovering links in wayland-dmabuf mode never flips
    //    overlayCovered to true and keeps the QML fallback pill hidden.
    {
        qmlRegisterType<Ravel::RavelWebViewItem>("Ravel.Shell", 1, 0, "RavelWebViewItem");
        qmlRegisterType<Ravel::WindowPointerTracker>("Ravel.Shell", 1, 0, "WindowPointerTracker");
        qmlRegisterType<Ravel::TabManager>("Ravel.Shell", 1, 0, "TabManager");
        qmlRegisterType<Ravel::MediaController>("Ravel.Shell", 1, 0, "MediaController");
        qmlRegisterType<Ravel::MprisService>("Ravel.Shell", 1, 0, "MprisService");
        qmlRegisterType<Ravel::PipGeometryStore>("Ravel.Shell", 1, 0, "PipGeometryStore");
        qmlRegisterType<Ravel::HyprlandPipPlacement>("Ravel.Shell", 1, 0, "HyprlandPipPlacement");
        qmlRegisterType<Ravel::PeekGeometryStore>("Ravel.Shell", 1, 0, "PeekGeometryStore");
        qmlRegisterType<Ravel::SitePrefsStore>("Ravel.Shell", 1, 0, "SitePrefsStore");
        qmlRegisterType<Ravel::SidebarListModel>("Ravel.Shell", 1, 0, "SidebarListModel");
        qmlRegisterType<Ravel::StartPageController>("Ravel.Shell", 1, 0, "StartPageController");
        qmlRegisterType<Ravel::EssentialsModel>("Ravel.Shell", 1, 0, "EssentialsModel");
        qmlRegisterType<Ravel::WorkspacesModel>("Ravel.Shell", 1, 0, "WorkspacesModel");
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "RavelConfig", Ravel::RavelConfig::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "AppIconManager", Ravel::AppIconManager::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "Chrome", Ravel::ChromeResolver::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "FallbackLauncher", Ravel::FallbackLauncher::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "TabLifecycleManager", Ravel::TabLifecycleManager::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "TabMemorySampler", Ravel::TabMemorySampler::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "PaletteProvider", Ravel::PaletteProvider::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "DownloadsManager", Ravel::DownloadsManager::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "DownloadGuard", Ravel::DownloadGuard::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "HistoryStore", Ravel::HistoryStore::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "ContextActionsManager", Ravel::ContextActionsManager::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "UpdateWatcher", Ravel::UpdateWatcher::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "BuildInfo", Ravel::BuildInfo::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "CredentialManager", Ravel::CredentialManager::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "BoostsManager", Ravel::BoostsManager::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "OnboardingManager", Ravel::OnboardingManager::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "VimHintController", Ravel::VimHintController::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "BrowserImportService", Ravel::BrowserImportService::instance());
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "ReaderText", Ravel::ReaderText::instance());
        // RAV-48 step 5: no rules files are read in this test (no profile).
        Ravel::RulesManager::instance()->configure({ false, QString(), QString() });
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "RulesManager", Ravel::RulesManager::instance());
        QTemporaryDir cleanImportSandbox;
        Ravel::ImportEnv cleanImportEnv;
        cleanImportEnv.home = cleanImportSandbox.filePath(QStringLiteral("home"));
        cleanImportEnv.configHome = cleanImportSandbox.filePath(QStringLiteral("config"));
        cleanImportEnv.cacheHome = cleanImportSandbox.filePath(QStringLiteral("cache"));
        cleanImportEnv.root = cleanImportSandbox.path();
        Ravel::BrowserImportService::instance()->setImportEnvForTesting(cleanImportEnv);
        QTemporaryDir cleanActionsDir;
        QTemporaryDir cleanBoostsDir;
        Ravel::BoostsManager::instance()->setBoostsDirForTesting(cleanBoostsDir.path(), false);
        Ravel::ContextActionsManager::instance()->setActionsDirForTesting(cleanActionsDir.path(), false);
        Ravel::ContextActionsManager::instance()->setSearchPathsForTesting({});
        Ravel::CredentialManager::instance()->setSearchPathsForTesting({});
        Ravel::CredentialManager::instance()->setSecretServiceAvailableForTesting(false);
        QTemporaryDir cleanChromeDir;
        Ravel::ChromeResolver::instance()->setBuiltinBaseUrlForTesting(
            QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/")));
        Ravel::ChromeResolver::instance()->setOverrideDirForTesting(cleanChromeDir.path(), false);
        qmlRegisterSingletonType(
            QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/Theme.qml")),
            "Ravel.Shell",
            1,
            0,
            "Theme");
        qmlRegisterSingletonType(
            QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/Motion.qml")),
            "Ravel.Shell",
            1,
            0,
            "Motion");
        qmlRegisterSingletonType(
            QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/RavelToolTipStyle.qml")),
            "Ravel.Shell",
            1,
            0,
            "RavelToolTipStyle");
        qmlRegisterType(
            QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/CoreShortcuts.qml")),
            "Ravel.Shell",
            1,
            0,
            "CoreShortcuts");
        for (char const* comp : {
                 "ActiveRowPill",
                 "AnimatedCloseIcon",
                 "AnimatedCopyIcon",
                 "AnimatedDownloadIcon",
                 "AnimatedDropArrow",
                 "AnimatedFolderIcon",
                 "AnimatedGearIcon",
                 "AnimatedMediaPlayIcon",
                 "AnimatedNavArrow",
                 "AnimatedPlusIcon",
                 "AnimatedReloadIcon",
                 "AnimatedSidebarIcon",
                 "AnimatedSoundIcon",
                 "AnimatedSparkleIcon",
                 "AnimatedThemeIcon",
                 "AppIconPicker",
                 "ArchiveDrawer",
                 "ArchiveNoticeRow",
                 "AutofillPopup",
                 "BottomStrip",
                 "ChromeHost",
                 "CommandPalette",
                 "DraftTabRow",
                 "DragGhost",
                 "DropSlot",
                 "EssentialTile",
                 "EssentialsGrid",
                 "FadeText",
                 "FindBar",
                 "FolderTile",
                 "FolderTileGrid",
                 "FrostedBackdrop",
                 "FullscreenToast",
                 "HexColorField",
                 "HistoryPopover",
                 "IconButton",
                 "InfoTip",
                 "LoadingLine",
                 "MediaFunnelShape",
                 "MediaSpaceChip",
                 "MediaStackCard",
                 "MicroFolderGlyph",
                 "MicroSplitGlyph",
                 "MiniMediaPlayer",
                 "NewTabRow",
                 "OnboardingWizard",
                 "PageProblemCard",
                 "PaletteResultRow",
                 "PeekWindow",
                 "PermissionPromptBar",
                 "PipWindow",
                 "PopoverCard",
                 "PopoverMenuRow",
                 "PopoutTile",
                 "PressSpring",
                 "RavelToolTip",
                 "RavelToolTipHost",
                 "ReaderOverlay",
                 "ReaderToolbar",
                 "SectionDivider",
                 "SelectPopup",
                 "SettingsAbout",
                 "SettingsAppearance",
                 "SettingsAutomation",
                 "SettingsBanner",
                 "SettingsBoosts",
                 "SettingsCard",
                 "SettingsDomainChips",
                 "SettingsDropdown",
                 "SettingsFallback",
                 "SettingsGeneral",
                 "SettingsHeader",
                 "SettingsImport",
                 "SettingsKeyCaps",
                 "SettingsLicenses",
                 "SettingsMedia",
                 "SettingsPage",
                 "SettingsPasswords",
                 "SettingsPerformance",
                 "SettingsPrivacy",
                 "SettingsRail",
                 "SettingsResetFooter",
                 "SettingsSearchResults",
                 "SettingsRow",
                 "SettingsRules",
                 "SettingsSaveStatus",
                 "SettingsSegmented",
                 "SettingsShortcuts",
                 "SettingsSlider",
                 "SettingsSwatches",
                 "SettingsTabs",
                 "SettingsToggle",
                 "Sidebar",
                 "SidebarList",
                 "SidebarTray",
                 "SiteControlPopover",
                 "SiteControlRow",
                 "SoftShadow",
                 "SpaceMoveConfirmCard",
                 "SpaceOrganizerColumn",
                 "SpaceSwitcher",
                 "SplitTabRow",
                 "StackPopover",
                 "StartPage",
                 "TabGroupSection",
                 "TabHoverPopover",
                 "TabRow",
                 "TileFavicon",
                 "TileStackFavicons",
                 "TileSurface",
                 "ToastBanner",
                 "ToastSpring",
                 "TopUtilityRow",
                 "TravelGhost",
                 "UrlPill",
                 "VimHintOverlay",
                 "WebCanvasFrame",
                 "WindowControls",
                 "WonderIcon",
                 "ZeroChromeCommandBar",
             }) {
            qmlRegisterType(
                QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/") + QString::fromLatin1(comp) + QStringLiteral(".qml")),
                "Ravel.Shell",
                1,
                0,
                comp);
        }

        QQmlApplicationEngine engine;
        Ravel::ChromeResolver::instance()->setQmlEngine(&engine);
        QList<QQmlError> warnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app, [&](QList<QQmlError> const& list) {
            for (auto const& w : list)
                std::cerr << "QML warning in presentation test: " << w.toString().toStdString() << '\n';
            warnings.append(list);
        });

        engine.setInitialProperties({ { QStringLiteral("initialUrl"), QStringLiteral("https://example.com") } });
        engine.load(QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/Main.qml")));
        check(!engine.rootObjects().isEmpty() && warnings.isEmpty(),
            "Main.qml loads cleanly without warnings in presentation test");

        if (!engine.rootObjects().isEmpty()) {
            auto* root = engine.rootObjects().first();
            auto* tabMgr = root->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
            auto* webView = tabMgr ? tabMgr->activeWebView() : root->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("webView"));
            auto* hoverPill = root->findChild<QQuickItem*>(QStringLiteral("hoverPreviewPill"));
            check(webView != nullptr && hoverPill != nullptr,
                "Main.qml exposes webView and hoverPreviewPill items");

            if (webView && hoverPill) {
                int overlayCoveredTransitions = 0;
                QObject::connect(webView, &Ravel::RavelWebViewItem::overlayCoveredChanged, &app, [&]() {
                    ++overlayCoveredTransitions;
                });

                webView->setPresentationModeForTesting(QStringLiteral("wayland-dmabuf"));
                webView->setHoveredUrl(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
                check(!webView->overlayCovered() && overlayCoveredTransitions == 0,
                    "wayland-dmabuf link hover keeps overlayCovered == false (zero GPU<->CPU thrash)");
                check(!hoverPill->isVisible(),
                    "wayland-dmabuf link hover hides QML fallback hoverPreviewPill");

                webView->setHoveredUrl(QStringLiteral("https://www.youtube.com/watch?v=another-link"));
                webView->setHoveredUrl(QString());
                check(!webView->overlayCovered() && overlayCoveredTransitions == 0,
                    "wayland-dmabuf rapid link hover/unhover never toggles overlayCovered");

                // In qt-dmabuf primary mode, the QML hoverPreviewPill displays natively while overlayCovered stays false.
                webView->setPresentationModeForTesting(QStringLiteral("qt-dmabuf"));
                webView->setHoveredUrl(QStringLiteral("https://www.youtube.com/watch?v=qt-dmabuf-test"));
                check(hoverPill->isVisible() && !webView->overlayCovered() && overlayCoveredTransitions == 0,
                    "qt-dmabuf shows native QML hoverPreviewPill with overlayCovered == false");
                webView->setHoveredUrl(QString());
                check(!hoverPill->isVisible(),
                    "qt-dmabuf hides QML hoverPreviewPill on unhover");

                // In qsg-texture fallback mode, the QML hoverPreviewPill displays normally while overlayCovered remains false.
                webView->setPresentationModeForTesting(QStringLiteral("qsg-texture"));
                webView->setHoveredUrl(QStringLiteral("https://example.com"));
                check(hoverPill->isVisible() && !webView->overlayCovered(),
                    "qsg-texture fallback shows QML hoverPreviewPill without toggling overlayCovered");
                webView->setHoveredUrl(QString());
                check(!hoverPill->isVisible(),
                    "qsg-texture fallback hides QML hoverPreviewPill on unhover");

                // Verify RavelWebViewItem inherits 10px cornerRadius from WebCanvasFrame.
                check(std::abs(webView->cornerRadius() - 10.0) < 0.01,
                    "WebCanvasFrame binds cornerRadius == 10 to RavelWebViewItem");

                // Old broken floating collapsedExpandButton must be removed in favor of hover-peek.
                check(root->findChild<QQuickItem*>(QStringLiteral("collapsedExpandButton")) == nullptr,
                    "legacy collapsedExpandButton is removed from Main.qml");

                // ---- Collapsed Sidebar Hover-Peek & Mouse Restore (§1.5) ----
                // Disable motion so collapse/peek geometry settles deterministically without sleeping.
                Ravel::RavelConfig::instance()->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                auto* rootWindow = qobject_cast<QQuickWindow*>(root);
                auto* webCanvas = root->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* hotZone = root->findChild<QQuickItem*>(QStringLiteral("sidebarPeekHotZone"));
                auto* hotZoneMouse = root->findChild<QQuickItem*>(QStringLiteral("sidebarPeekHotZoneMouse"));
                auto* edgePill = root->findChild<QQuickItem*>(QStringLiteral("collapsedEdgePill"));
                auto* peekOpenTimer = root->findChild<QObject*>(QStringLiteral("sidebarPeekOpenTimer"));
                auto* sidebarClipHost = root->findChild<QQuickItem*>(QStringLiteral("sidebarClipHost"));
                auto* sidebarContainer = root->findChild<QQuickItem*>(QStringLiteral("sidebarContainer"));
                auto* peekCard = root->findChild<QQuickItem*>(QStringLiteral("sidebarPeekCard"));
                auto* sidebarItem = root->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                auto* urlInput = root->findChild<QQuickItem*>(QStringLiteral("urlInput"));

                check(rootWindow && webCanvas && hotZone && hotZoneMouse && edgePill && peekOpenTimer
                        && sidebarClipHost && sidebarContainer && peekCard && sidebarItem && urlInput,
                    "Main.qml exposes webCanvasFrame, sidebarPeekHotZone, collapsedEdgePill, sidebarClipHost, sidebarContainer, sidebarPeekCard, sidebar, and urlInput");

                if (rootWindow && webCanvas && hotZone && hotZoneMouse && edgePill && peekOpenTimer
                    && sidebarClipHost && sidebarContainer && peekCard && sidebarItem && urlInput) {
                    webView->setPresentationModeForTesting(QStringLiteral("qt-dmabuf"));

                    // Edge pill is hidden while docked; dwell timer is 55 ms.
                    check(!edgePill->isVisible() && peekOpenTimer->property("interval").toInt() == 55,
                        "Fix 4: collapsedEdgePill is hidden while docked and hover-peek dwell is 55 ms");

                    // 1. Collapse sidebar -> docked sidebar hides without flashing peek card, 18px edge hot-zone + subtle gutter pill activate, canvas expands.
                    // Place pointer away from the left edge first so we verify exact unhovered rest dimensions (3x44 at x=1.5).
                    {
                        QPointF const centerPt(rootWindow->width() * 0.5, rootWindow->height() * 0.5);
                        QMouseEvent parkEv(QEvent::MouseMove, centerPt, rootWindow->mapToGlobal(centerPt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(rootWindow, &parkEv);
                        QCoreApplication::processEvents();
                    }
                    QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                    QCoreApplication::processEvents();
                    int const expectedCollapsedWidth = rootWindow->width() - 2 * Ravel::RavelConfig::instance()->windowInset();
                    check(root->property("sidebarCollapsed").toBool()
                            && !root->property("sidebarPeeking").toBool()
                            && !sidebarContainer->property("isFloatingPeek").toBool()
                            && !peekCard->isVisible()
                            && hotZone->isVisible()
                            && edgePill->isVisible()
                            && std::abs(hotZone->width() - 18.0) < 0.5
                            && std::abs(hotZone->x() - 0.0) < 0.5
                            && std::abs(edgePill->width() - 3.0) < 0.5
                            && std::abs(edgePill->height() - 44.0) < 0.5
                            && std::abs(edgePill->x() - 1.5) < 0.5,
                        "Fix 4: collapsing sidebar activates 18px edge hot-zone and 3x44px gutter pill at x=1.5 without flashing peek card");
                    check(std::abs(webCanvas->x() - 6.0) < 0.5
                            && std::abs(webCanvas->width() - static_cast<qreal>(expectedCollapsedWidth)) < 0.5,
                        "collapsing sidebar expands webCanvas to full collapsed width");

                    // 1b. Clicking inside the 18px hot-zone opens peek immediately (0 ms) and hides the gutter pill.
                    {
                        QPointF const hotPt = hotZoneMouse->mapToScene(QPointF(12.0, hotZoneMouse->height() * 0.5));
                        QPointF const hotGlobal = rootWindow->mapToGlobal(hotPt);
                        QMouseEvent hPress(QEvent::MouseButtonPress, hotPt, hotGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent hRel(QEvent::MouseButtonRelease, hotPt, hotGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(rootWindow, &hPress);
                        QCoreApplication::sendEvent(rootWindow, &hRel);
                        QCoreApplication::processEvents();
                        check(root->property("sidebarPeeking").toBool() && !edgePill->isVisible(),
                            "Fix 4: clicking inside 18px hot-zone opens floating peek immediately and hides collapsedEdgePill");
                        QMetaObject::invokeMethod(root, "dismissSidebarPeek");
                        QCoreApplication::processEvents();
                        check(!root->property("sidebarPeeking").toBool() && edgePill->isVisible(),
                            "Fix 4: dismissing floating peek restores collapsedEdgePill visibility");
                    }

                    // 2. Trigger peek -> floating card shows ABOVE webCanvas with ZERO canvas reflow and overlayCovered == false in qt-dmabuf.
                    qreal const canvasXBeforePeek = webCanvas->x();
                    qreal const canvasWidthBeforePeek = webCanvas->width();
                    QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                    QCoreApplication::processEvents();
                    check(root->property("sidebarPeeking").toBool()
                            && sidebarContainer->property("isFloatingPeek").toBool()
                            && sidebarContainer->isVisible()
                            && peekCard->isVisible()
                            && std::abs(sidebarContainer->x() - 6.0) < 0.5
                            && std::abs(sidebarContainer->y() - 6.0) < 0.5
                            && sidebarContainer->z() > webCanvas->z(),
                        "triggering peek shows floating glass card above webCanvas at (6, 6)");
                    check(std::abs(webCanvas->x() - canvasXBeforePeek) < 0.5
                            && std::abs(webCanvas->width() - canvasWidthBeforePeek) < 0.5,
                        "triggering peek causes zero webCanvas reflow (width and x unchanged)");
                    check(!webView->overlayCovered(),
                        "triggering peek keeps overlayCovered == false in qt-dmabuf mode");

                    // Verify wayland-dmabuf fallback binds overlayCovered to usesWaylandSubsurface (never presentationMode),
                    // so switching to qsg-texture during peek never triggers a QML binding loop.
                    webView->setUsesWaylandSubsurfaceForTesting(true);
                    webView->setPresentationModeForTesting(QStringLiteral("wayland-dmabuf"));
                    QCoreApplication::processEvents();
                    check(webView->overlayCovered(),
                        "wayland-dmabuf fallback sets overlayCovered == true while sidebar peek card is open");
                    webView->setPresentationModeForTesting(QStringLiteral("qsg-texture"));
                    QCoreApplication::processEvents();
                    check(webView->overlayCovered() && warnings.isEmpty(),
                        "switching presentationMode to qsg-texture during peek keeps overlayCovered == true with zero QML binding loop warnings");
                    webView->setUsesWaylandSubsurfaceForTesting(false);
                    webView->setPresentationModeForTesting(QStringLiteral("qt-dmabuf"));
                    QCoreApplication::processEvents();
                    check(!webView->overlayCovered(),
                        "disabling usesWaylandSubsurface (qt-dmabuf) restores overlayCovered == false during peek");

                    // 3. Clicking sidebar toggle inside peek pins/uncollapses sidebar back to docked mode.
                    QMetaObject::invokeMethod(sidebarItem, "toggleCollapsed");
                    QCoreApplication::processEvents();
                    check(!root->property("sidebarCollapsed").toBool()
                            && !root->property("sidebarPeeking").toBool()
                            && !hotZone->isVisible()
                            && !peekCard->isVisible(),
                        "clicking sidebar toggle inside peek pins sidebar back to docked mode");

                    // 4. Ctrl+L while collapsed peeks with URL bar focused; Esc dismisses peek cleanly.
                    QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                    QCoreApplication::processEvents();
                    QMetaObject::invokeMethod(root, "focusUrlBarAndReveal");
                    QCoreApplication::processEvents();
                    check(root->property("sidebarCollapsed").toBool()
                            && root->property("sidebarPeeking").toBool()
                            && sidebarItem->property("urlBarFocused").toBool()
                            && urlInput->hasActiveFocus(),
                        "Ctrl+L while collapsed opens peek card with URL bar focused without uncollapsing");

                    // Esc / focusWebViewRequested dismisses peek immediately.
                    QMetaObject::invokeMethod(sidebarItem, "focusWebViewRequested");
                    QCoreApplication::processEvents();
                    check(root->property("sidebarCollapsed").toBool()
                            && !root->property("sidebarPeeking").toBool(),
                        "Esc / focusWebViewRequested dismisses peek card immediately");

                    // 5. RAV-26: Exercise SidebarList with Pinned & Today groups, collapsed peek children,
                    //    long overflowing FadeText (software-renderer fallback), SectionDivider, and PopoverCard
                    //    keeping hover-peek open — asserting 0 QML warnings throughout!
                    QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                    QCoreApplication::processEvents();
                    auto* sidebarList = root->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                    auto* listModel = root->findChild<Ravel::SidebarListModel*>(QStringLiteral("sidebarListModel"));
                    check(sidebarList != nullptr && listModel != nullptr && tabMgr != nullptr,
                        "Main.qml instantiates sidebarList and sidebarListModel cleanly");

                    if (sidebarList && listModel && tabMgr) {
                        QString const gPinned = tabMgr->createGroup(QStringLiteral("AI"), true, QColor(QStringLiteral("#7AA2F7")));
                        int const tPeek = tabMgr->createTabInGroup(
                            gPinned,
                            QStringLiteral("https://very-long-overflowing-subdomain-for-fadetext-software-fallback-check.example.com/a/very/long/path"),
                            false);
                        int const tAsleep = tabMgr->createTabInGroup(gPinned, QStringLiteral("https://asleep.example.com"), false);
                        tabMgr->setTabLoaded(tAsleep, false);
                        tabMgr->setGroupExpanded(gPinned, false);

                        QString const gToday = tabMgr->createGroup(QStringLiteral("Research"), false);
                        int const tResearch = tabMgr->createTabInGroup(gToday, QStringLiteral("https://nixos.org"), true);
                        tabMgr->setTabAudibleForTesting(tResearch, true);
                        QCoreApplication::processEvents();

                        // Default collapsed_group_shows = "active" (Bug #6 fix): collapsing hides inactive loaded & asleep children!
                        check(listModel->rowIndexForTab(tPeek) == -1 && listModel->rowIndexForTab(tAsleep) == -1,
                            "Bug #6: default collapsed_group_shows=active hides inactive loaded and asleep child tabs when folder is collapsed");
                        // Activating tPeek inside the collapsed folder peeks ONLY tPeek while keeping tAsleep hidden!
                        tabMgr->activateTab(tPeek);
                        QCoreApplication::processEvents();
                        check(listModel->rowIndexForTab(tPeek) >= 0 && listModel->rowIndexForTab(tAsleep) == -1,
                            "QML SidebarListModel displays active collapsed peek child and hides inactive children");
                        tabMgr->activateTab(tResearch);
                        QCoreApplication::processEvents();
                        check(listModel->rowIndexForGroup(gPinned) >= 0 && listModel->rowIndexForGroup(gToday) >= 0,
                            "QML SidebarListModel renders both Pinned and Today Tab Groups");

                        // Open a Today PopoverCard while peeking and confirm hasOpenOverlay prevents peek dismiss.
                        QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                        QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                        QCoreApplication::processEvents();
                        QMetaObject::invokeMethod(
                            sidebarList,
                            "openTodayMenu",
                            Q_ARG(QVariant, 20.0),
                            Q_ARG(QVariant, 20.0),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                        QCoreApplication::processEvents();
                        check(sidebarItem->property("hasOpenOverlay").toBool(),
                            "opening Today PopoverCard sets sidebar.hasOpenOverlay == true (keeps hover-peek open)");

                        auto* todayMenu = root->findChild<QObject*>(QStringLiteral("todayMenu"));
                        if (todayMenu)
                            QMetaObject::invokeMethod(todayMenu, "close");
                        check(wait_until([&]() { return !sidebarItem->property("hasOpenOverlay").toBool(); }),
                            "closing Today PopoverCard clears sidebar.hasOpenOverlay");

                        // M1: Opening Today PopoverCard near the bottom of a short 400px window clamps cleanly inside [6, 394].
                        QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                        int const origMinHeight = rootWindow->minimumHeight();
                        int const origHeight = rootWindow->height();
                        rootWindow->setMinimumHeight(300);
                        rootWindow->resize(rootWindow->width(), 400);
                        QCoreApplication::processEvents();
                        QMetaObject::invokeMethod(
                            sidebarList,
                            "openTodayMenu",
                            Q_ARG(QVariant, 20.0),
                            Q_ARG(QVariant, sidebarList->height() - 4.0),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                        QCoreApplication::processEvents();
                        qreal const menuY = todayMenu ? todayMenu->property("y").toReal() : -1.0;
                        qreal const menuH = todayMenu ? todayMenu->property("height").toReal() : 0.0;
                        check(todayMenu && todayMenu->property("visible").toBool()
                                && menuH > 40.0
                                && menuY >= 6.0 - 0.5
                                && (menuY + menuH) <= (400.0 - 6.0 + 0.5),
                            "PopoverCard opened near bottom of 400px window clamps strictly inside [6, windowHeight - 6]");

                        // Polish 4: PopoverCard sets overlayCovered == true in wayland-dmabuf fallback and false in qt-dmabuf.
                        auto* activeView = tabMgr->activeWebView();
                        check(activeView != nullptr, "activeWebView is available for overlayCovered popover check");
                        if (activeView) {
                            activeView->setUsesWaylandSubsurfaceForTesting(true);
                            QCoreApplication::processEvents();
                            check(activeView->overlayCovered(),
                                "wayland-dmabuf fallback sets overlayCovered == true while PopoverCard is open");
                            activeView->setUsesWaylandSubsurfaceForTesting(false);
                            QCoreApplication::processEvents();
                            check(!activeView->overlayCovered(),
                                "qt-dmabuf keeps overlayCovered == false while PopoverCard is open");
                        }
                        if (todayMenu) {
                            QMetaObject::invokeMethod(todayMenu, "close");
                            wait_until([&]() { return !todayMenu->property("visible").toBool(); });
                        }
                        rootWindow->resize(rootWindow->width(), origHeight);
                        rootWindow->setMinimumHeight(origMinHeight);
                        QCoreApplication::processEvents();

                        // Polish 5: Inline group rename keeps hasOpenOverlay == true and defensively clears if group is closed.
                        sidebarList->setProperty("renamingGroupId", gToday);
                        QCoreApplication::processEvents();
                        check(sidebarItem->property("hasOpenOverlay").toBool(),
                            "inline group rename sets sidebar.hasOpenOverlay == true (keeps hover-peek open)");
                        tabMgr->closeGroup(gToday);
                        check(wait_until([&]() {
                                  return sidebarList->property("renamingGroupId").toString().isEmpty()
                                      && !sidebarItem->property("hasOpenOverlay").toBool();
                              }),
                            "removing a group being renamed clears renamingGroupId and hasOpenOverlay defensively");

                        // Verify 0 QML warnings after full RAV-26 sidebar exercise (including FadeText software fallback).
                        check(warnings.isEmpty(),
                            "RAV-26 SidebarList + TabGroups + Divider + Peek + FadeText + PopoverCard emit 0 QML warnings");

                        // 6. RAV-27: Exercise EssentialsGrid, TileSurface (Software fallback), 3-state Stacked Essentials
                        //    (S1/S2/S3), StackPopover (open/keyboard/clamp/dissolve), BottomStrip, SpaceSwitcher,
                        //    ArchiveDrawer, and TabGroupSection click -> F2 rename with 0 QML warnings!
                        auto* essentialsGrid = root->findChild<QQuickItem*>(QStringLiteral("essentialsGrid"));
                        auto* stackPopover = root->findChild<QObject*>(QStringLiteral("stackPopover"));
                        auto* bottomStrip = root->findChild<QQuickItem*>(QStringLiteral("bottomStrip"));
                        auto* spaceSwitcher = root->findChild<QQuickItem*>(QStringLiteral("spaceSwitcher"));
                        auto* archiveDrawer = root->findChild<QQuickItem*>(QStringLiteral("archiveDrawer"));
                        check(essentialsGrid && stackPopover && bottomStrip && spaceSwitcher && archiveDrawer,
                            "Main.qml instantiates EssentialsGrid, StackPopover, BottomStrip, SpaceSwitcher, and ArchiveDrawer");

                        if (essentialsGrid && stackPopover && bottomStrip && spaceSwitcher && archiveDrawer) {
                            // Essentials start hidden (zero height) when empty.
                            check(!essentialsGrid->isVisible() && essentialsGrid->height() < 1.0,
                                "EssentialsGrid collapses cleanly to 0 height when empty");

                            int const e1 = tabMgr->createTab(QStringLiteral("https://mail.google.com"), false);
                            int const e2 = tabMgr->createTab(QStringLiteral("https://nullbee.com"), false);
                            int const e3 = tabMgr->createTab(QStringLiteral("https://github.com"), false);
                            QString const e1Fav = QStringLiteral("data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16' fill='%23ff5555'/></svg>");
                            QString const e2Fav = QStringLiteral("data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16' fill='%2350fa7b'/></svg>");
                            QString const e3Fav = QStringLiteral("data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'><rect width='16' height='16' fill='%238be9fd'/></svg>");
                            tabMgr->setTabFaviconForTesting(e1, e1Fav);
                            tabMgr->setTabFaviconForTesting(e2, e2Fav);
                            tabMgr->setTabFaviconForTesting(e3, e3Fav);
                            tabMgr->setTabEssential(e1, true);
                            tabMgr->setTabEssential(e2, true);
                            tabMgr->setTabEssential(e3, true);
                            QCoreApplication::processEvents();
                            check(essentialsGrid->isVisible() && essentialsGrid->property("count").toInt() == 3,
                                "EssentialsGrid becomes visible with 3 Essential tiles");

                            QString const essStackId = tabMgr->stackTabs(e1, e2);
                            tabMgr->stackTabs(e1, e3);
                            // Activate e2 as front tab, then switch back to Today so stack is inactive (S2) with loaded members
                            int const todayAnchor = tabMgr->createTab(QStringLiteral("https://example.com/today-anchor"), true);
                            tabMgr->activateTab(e2);
                            tabMgr->activateTab(todayAnchor);
                            QCoreApplication::processEvents();
                            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                            QVariant tileVar;
                            QMetaObject::invokeMethod(essentialsGrid, "tileAt", Q_RETURN_ARG(QVariant, tileVar), Q_ARG(QVariant, 0));
                            auto* tile0 = qobject_cast<QQuickItem*>(tileVar.value<QObject*>());
                            check(tile0 != nullptr && tile0->property("isStack").toBool()
                                    && tile0->property("stackVisualState").toString() == QStringLiteral("S2")
                                    && tile0->property("hasLoadedMember").toBool()
                                    && !tile0->property("showSideBySideFavicons").toBool()
                                    && tile0->property("showStackBadge").toBool()
                                    && tile0->property("activeFavicon").toString() == e2Fav,
                                "RAV-33 Fix 4: inactive stacked Essential tile with loaded member keeps front activeFavicon + stack badge (not cluster)");

                            // Unload ALL members in the stack -> flips to multi-icon cluster (showSideBySideFavicons=true, showStackBadge=false)
                            tabMgr->unloadTab(e1);
                            tabMgr->unloadTab(e2);
                            tabMgr->unloadTab(e3);
                            QCoreApplication::processEvents();
                            check(tile0 != nullptr
                                    && !tile0->property("hasLoadedMember").toBool()
                                    && tile0->property("showSideBySideFavicons").toBool()
                                    && !tile0->property("showStackBadge").toBool(),
                                "RAV-33 Fix 4: inactive stacked Essential tile with ALL members unloaded shows multi-icon cluster");

                            // S2 -> S1 on stack activation (wakes MRU e2 -> single front icon + stack badge + active glow)
                            tabMgr->activateStack(essStackId);
                            QCoreApplication::processEvents();
                            check(tile0 != nullptr && tile0->property("stackVisualState").toString() == QStringLiteral("S1")
                                    && tile0->property("hasLoadedMember").toBool()
                                    && tile0->property("showStackBadge").toBool()
                                    && !tile0->property("showSideBySideFavicons").toBool()
                                    && tile0->property("activeFavicon").toString() == e2Fav,
                                "Activating Stacked Essential transitions S2 -> S1 and reveals stack badge with MRU favicon");

                            // Switch back to Today tab -> e2 remains loaded so tile keeps e2's favicon + stack badge!
                            tabMgr->activateTab(todayAnchor);
                            QCoreApplication::processEvents();
                            check(tile0 != nullptr && !tile0->property("isActive").toBool()
                                    && tile0->property("hasLoadedMember").toBool()
                                    && !tile0->property("showSideBySideFavicons").toBool()
                                    && tile0->property("showStackBadge").toBool()
                                    && tile0->property("activeFavicon").toString() == e2Fav,
                                "RAV-33 Fix 4: clicking away from loaded stack keeps front tab icon + corner badge");

                            // Finding 2: if MRU (e2) is unloaded while another member (e3) is loaded, tile shows e3 AND clicking tile activates e3!
                            tabMgr->activateTab(e3);
                            tabMgr->activateTab(e2);
                            tabMgr->activateTab(todayAnchor);
                            tabMgr->unloadTab(e2);
                            QCoreApplication::processEvents();
                            check(tile0 != nullptr
                                    && tile0->property("hasLoadedMember").toBool()
                                    && tile0->property("tabId").toInt() == e3
                                    && tile0->property("activeFavicon").toString() == e3Fav,
                                "RAV-33 Finding 2: unloading MRU while e3 is loaded displays e3 on inactive Essential tile");
                            {
                                QPointF const tileCenter = tile0->mapToScene(QPointF(tile0->width() * 0.5, tile0->height() * 0.5));
                                QPointF const tileGlobal = rootWindow->mapToGlobal(tileCenter);
                                QMouseEvent tPress(QEvent::MouseButtonPress, tileCenter, tileGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QMouseEvent tRel(QEvent::MouseButtonRelease, tileCenter, tileGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &tPress);
                                QCoreApplication::sendEvent(rootWindow, &tRel);
                                QCoreApplication::processEvents();
                                check(tabMgr->activeTabId() == e3 && tile0->property("isActive").toBool(),
                                    "RAV-33 Finding 2: clicking inactive Essential tile activates the displayed loaded member (e3)");
                            }
                            tabMgr->activateTab(e2);
                            tabMgr->closeTab(todayAnchor);
                            QCoreApplication::processEvents();

                            // S1 -> S3 on opening StackPopover; verify hasOpenOverlay == true and clamping
                            QMetaObject::invokeMethod(
                                stackPopover,
                                "openForStack",
                                Q_ARG(QVariant, essStackId),
                                Q_ARG(QVariant, QStringLiteral("Mail")),
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                Q_ARG(QVariant, false));
                            QCoreApplication::processEvents();
                            check(stackPopover->property("visible").toBool()
                                    && tile0->property("stackVisualState").toString() == QStringLiteral("S3")
                                    && sidebarItem->property("hasOpenOverlay").toBool(),
                                "Opening StackPopover transitions tile to S3 and keeps sidebar.hasOpenOverlay == true");

                            // RAV-33 Fix 3: StackPopover headerMenu & rowContextMenu stay ABOVE stackPopover (z > stackPopover.z),
                            // Rename works without prematurely dismissing stackPopover, Esc/outside-click behave cleanly,
                            // and closing stackPopover immediately closes both submenus!
                            {
                                auto* headerMenu = root->findChild<QObject*>(QStringLiteral("stackHeaderMenu"));
                                auto* rowContextMenu = root->findChild<QObject*>(QStringLiteral("stackRowContextMenu"));
                                auto* headerMenuBtn = root->findChild<QQuickItem*>(QStringLiteral("stackHeaderMenuButton"));
                                check(headerMenu != nullptr && rowContextMenu != nullptr && headerMenuBtn != nullptr,
                                    "RAV-33 Fix 3: StackPopover exposes stackHeaderMenu, stackRowContextMenu, and stackHeaderMenuButton");
                                if (headerMenu && rowContextMenu && headerMenuBtn) {
                                    qreal const popZ = stackPopover->property("z").toReal();
                                    check(headerMenu->property("z").toReal() > popZ
                                            && rowContextMenu->property("z").toReal() > popZ,
                                        "RAV-33 Fix 3: headerMenu.z and rowContextMenu.z are strictly above stackPopover.z");

                                    // Click "..." button to open headerMenu
                                    QPointF const btnScene = headerMenuBtn->mapToScene(
                                        QPointF(headerMenuBtn->width() * 0.5, headerMenuBtn->height() * 0.5));
                                    QPointF const btnGlobal = rootWindow->mapToGlobal(btnScene);
                                    QMouseEvent btnPress(QEvent::MouseButtonPress, btnScene, btnGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                    QMouseEvent btnRel(QEvent::MouseButtonRelease, btnScene, btnGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &btnPress);
                                    QCoreApplication::sendEvent(rootWindow, &btnRel);
                                    QCoreApplication::processEvents();
                                    check(headerMenu->property("visible").toBool()
                                            && headerMenu->property("z").toReal() > stackPopover->property("z").toReal(),
                                        "RAV-33 Fix 3: clicking overflow opens headerMenu above stackPopover");

                                    // Clicking "Rename" inside headerMenu must NOT close stackPopover before startRename() runs!
                                    QVariant renameRowVar;
                                    QMetaObject::invokeMethod(
                                        headerMenu,
                                        "findRowById",
                                        Q_RETURN_ARG(QVariant, renameRowVar),
                                        Q_ARG(QVariant, QStringLiteral("rename")));
                                    auto* renameRow = qobject_cast<QQuickItem*>(renameRowVar.value<QObject*>());
                                    check(renameRow != nullptr, "RAV-33 Fix 3: headerMenu exposes Rename row");
                                    if (renameRow) {
                                        QPointF const rScene = renameRow->mapToScene(
                                            QPointF(renameRow->width() * 0.5, renameRow->height() * 0.5));
                                        QPointF const rGlobal = rootWindow->mapToGlobal(rScene);
                                        QMouseEvent rPress(QEvent::MouseButtonPress, rScene, rGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                        QMouseEvent rRel(QEvent::MouseButtonRelease, rScene, rGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                        QCoreApplication::sendEvent(rootWindow, &rPress);
                                        QCoreApplication::sendEvent(rootWindow, &rRel);
                                        QCoreApplication::processEvents();
                                        check(wait_until([&]() {
                                                  return !headerMenu->property("visible").toBool()
                                                      && stackPopover->property("visible").toBool()
                                                      && stackPopover->property("renaming").toBool();
                                              }),
                                            "RAV-33 Fix 3: clicking Rename in headerMenu closes menu and starts rename without dismissing stackPopover");
                                        QMetaObject::invokeMethod(stackPopover, "cancelRename");
                                        QCoreApplication::processEvents();
                                    }

                                    // Re-open headerMenu and verify Esc closes headerMenu while keeping stackPopover open
                                    QCoreApplication::sendEvent(rootWindow, &btnPress);
                                    QCoreApplication::sendEvent(rootWindow, &btnRel);
                                    QCoreApplication::processEvents();
                                    check(headerMenu->property("visible").toBool(),
                                        "RAV-33 Fix 3: headerMenu reopens for Escape check");
                                    QKeyEvent escPress(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                                    QKeyEvent escRel(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &escPress);
                                    QCoreApplication::sendEvent(rootWindow, &escRel);
                                    check(wait_until([&]() {
                                              return !headerMenu->property("visible").toBool()
                                                  && stackPopover->property("visible").toBool();
                                          }),
                                        "RAV-33 Fix 3: Escape closes headerMenu cleanly while keeping stackPopover open");

                                    // Finding 1 regression: with full motion enabled (90ms PopoverCard exit transition),
                                    // toggling "..." off and pressing a member row while headerMenu is open MUST keep
                                    // stackPopover open even after the asynchronous exit transition completes!
                                    Ravel::RavelConfig::instance()->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
                                    QCoreApplication::processEvents();
                                    // Re-open stackPopover under full motion (configChanged emits activeWorkspaceChanged which closes popups)
                                    QMetaObject::invokeMethod(
                                        stackPopover,
                                        "openForStack",
                                        Q_ARG(QVariant, essStackId),
                                        Q_ARG(QVariant, QStringLiteral("Mail")),
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                        Q_ARG(QVariant, false));
                                    check(wait_until([&]() { return stackPopover->property("opened").toBool(); }, 1000),
                                        "RAV-33 Finding 1: stackPopover opens cleanly in full-motion mode");

                                    auto clickItem = [&](QQuickItem* item) {
                                        QPointF const sc = item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
                                        QPointF const gl = rootWindow->mapToGlobal(sc);
                                        QMouseEvent pr(QEvent::MouseButtonPress, sc, gl, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                        QMouseEvent rl(QEvent::MouseButtonRelease, sc, gl, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                        QCoreApplication::sendEvent(rootWindow, &pr);
                                        QCoreApplication::sendEvent(rootWindow, &rl);
                                    };

                                    // (1a) Click "..." to open headerMenu, then click "..." again to toggle it off
                                    clickItem(headerMenuBtn);
                                    check(wait_until([&]() { return headerMenu->property("opened").toBool(); }, 1000),
                                        "RAV-33 Finding 1: headerMenu opens in full-motion mode");
                                    clickItem(headerMenuBtn);
                                    check(wait_until([&]() { return !headerMenu->property("visible").toBool(); }, 1000)
                                            && stackPopover->property("visible").toBool(),
                                        "RAV-33 Finding 1: toggling overflow off with 90ms exit transition keeps stackPopover open");

                                    // (1b) Re-open headerMenu, then press a member row inside stackPopover -> headerMenu closes
                                    // after 90ms exit transition while stackPopover stays open!
                                    clickItem(headerMenuBtn);
                                    check(wait_until([&]() { return headerMenu->property("opened").toBool(); }, 1000),
                                        "RAV-33 Finding 1: headerMenu reopens in full-motion mode");
                                    {
                                        QVariant row0Var;
                                        QMetaObject::invokeMethod(stackPopover, "memberRowAt", Q_RETURN_ARG(QVariant, row0Var), Q_ARG(QVariant, 0));
                                        auto* row0Item = qobject_cast<QQuickItem*>(row0Var.value<QObject*>());
                                        auto* row0Mouse = row0Item
                                            ? row0Item->findChild<QQuickItem*>(QStringLiteral("stackMemberMouse_0"))
                                            : nullptr;
                                        check(row0Mouse != nullptr, "RAV-33 Finding 1: located stackMemberMouse_0 for row-press check");
                                        if (row0Mouse) {
                                            QPointF const rowScene = row0Mouse->mapToScene(
                                                QPointF(row0Mouse->width() * 0.5, row0Mouse->height() * 0.5));
                                            QPointF const rowGlobal = rootWindow->mapToGlobal(rowScene);
                                            QMouseEvent rowPress(QEvent::MouseButtonPress, rowScene, rowGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                            QCoreApplication::sendEvent(rootWindow, &rowPress);
                                            check(wait_until([&]() { return !headerMenu->property("visible").toBool(); }, 1000)
                                                    && stackPopover->property("visible").toBool(),
                                                "RAV-33 Finding 1: pressing member row while headerMenu is open closes headerMenu after 90ms exit without closing stackPopover");
                                            QEvent cancelEv(QEvent::UngrabMouse);
                                            QCoreApplication::sendEvent(row0Mouse, &cancelEv);
                                        }
                                    }
                                    Ravel::RavelConfig::instance()->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                                    QCoreApplication::processEvents();
                                    QMetaObject::invokeMethod(
                                        stackPopover,
                                        "openForStack",
                                        Q_ARG(QVariant, essStackId),
                                        Q_ARG(QVariant, QStringLiteral("Mail")),
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                        Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();

                                    // Re-open headerMenu and verify clicking outside BOTH closes BOTH!
                                    clickItem(headerMenuBtn);
                                    QCoreApplication::processEvents();
                                    check(headerMenu->property("visible").toBool(),
                                        "RAV-33 Fix 3: headerMenu reopens for outside-click check");
                                    QPointF const farScene(rootWindow->width() - 24.0, rootWindow->height() - 24.0);
                                    QPointF const farGlobal = rootWindow->mapToGlobal(farScene);
                                    QMouseEvent outPress(QEvent::MouseButtonPress, farScene, farGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                    QMouseEvent outRel(QEvent::MouseButtonRelease, farScene, farGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &outPress);
                                    QCoreApplication::sendEvent(rootWindow, &outRel);
                                    check(wait_until([&]() {
                                              return !headerMenu->property("visible").toBool()
                                                  && !stackPopover->property("visible").toBool();
                                          }),
                                        "RAV-33 Fix 3: clicking outside both headerMenu and stackPopover closes both cleanly");

                                    // Re-open stackPopover + headerMenu, then close stackPopover -> headerMenu must close immediately!
                                    QMetaObject::invokeMethod(
                                        stackPopover,
                                        "openForStack",
                                        Q_ARG(QVariant, essStackId),
                                        Q_ARG(QVariant, QStringLiteral("Mail")),
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                        Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();
                                    QMetaObject::invokeMethod(
                                        headerMenu,
                                        "openAt",
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(headerMenuBtn))),
                                        Q_ARG(QVariant, 0.0),
                                        Q_ARG(QVariant, 24.0));
                                    QCoreApplication::processEvents();
                                    check(headerMenu->property("visible").toBool(),
                                        "RAV-33 Fix 3: headerMenu opened programmatically for cascade-close check");
                                    QMetaObject::invokeMethod(stackPopover, "close");
                                    check(wait_until([&]() {
                                              return !stackPopover->property("visible").toBool()
                                                  && !headerMenu->property("visible").toBool();
                                          }),
                                        "RAV-33 Fix 3: closing stackPopover immediately closes headerMenu");

                                    // Re-open stackPopover + rowContextMenu, then close stackPopover -> rowContextMenu must close immediately!
                                    QMetaObject::invokeMethod(
                                        stackPopover,
                                        "openForStack",
                                        Q_ARG(QVariant, essStackId),
                                        Q_ARG(QVariant, QStringLiteral("Mail")),
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                        Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();
                                    QVariantList rowItems;
                                    rowItems.append(QVariantMap { { QStringLiteral("id"), QStringLiteral("open") }, { QStringLiteral("label"), QStringLiteral("Open") } });
                                    rowContextMenu->setProperty("menuItems", rowItems);
                                    QMetaObject::invokeMethod(
                                        rowContextMenu,
                                        "openAt",
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(headerMenuBtn))),
                                        Q_ARG(QVariant, 0.0),
                                        Q_ARG(QVariant, 24.0));
                                    QCoreApplication::processEvents();
                                    check(rowContextMenu->property("visible").toBool()
                                            && rowContextMenu->property("z").toReal() > stackPopover->property("z").toReal(),
                                        "RAV-33 Fix 3: rowContextMenu opens above stackPopover");
                                    QMetaObject::invokeMethod(stackPopover, "close");
                                    check(wait_until([&]() {
                                              return !stackPopover->property("visible").toBool()
                                                  && !rowContextMenu->property("visible").toBool();
                                          }),
                                        "RAV-33 Fix 3: closing stackPopover immediately closes rowContextMenu");

                                    // Re-open stackPopover so the subsequent M1 drag-out test starts from open S3 state
                                    QMetaObject::invokeMethod(
                                        stackPopover,
                                        "openForStack",
                                        Q_ARG(QVariant, essStackId),
                                        Q_ARG(QVariant, QStringLiteral("Mail")),
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                        Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();
                                }
                            }

                            // Verify StackPopover rename + Polish 2 S3 click-to-close guard + M1 drag-out regression
                            tabMgr->renameStack(essStackId, QStringLiteral("Work Mail"));
                            QCoreApplication::processEvents();

                            // M1 regression: drag a row > 12px outside StackPopover card using offscreen QMouseEvents
                            // sent directly to rootWindow (zero global desktop input) and verify drag does NOT cancel!
                            {
                                QVariant rowVar;
                                QMetaObject::invokeMethod(stackPopover, "memberRowAt", Q_RETURN_ARG(QVariant, rowVar), Q_ARG(QVariant, 0));
                                auto* memberRowObj = qobject_cast<QQuickItem*>(rowVar.value<QObject*>());
                                auto* memberMouse = memberRowObj
                                    ? memberRowObj->findChild<QQuickItem*>(QStringLiteral("stackMemberMouse_0"))
                                    : nullptr;
                                check(memberMouse != nullptr, "M1: StackPopover exposes stackMemberMouse_0 for drag-out");
                                if (memberMouse) {
                                    QPointF const pressScene = memberMouse->mapToScene(QPointF(memberMouse->width() * 0.5, memberMouse->height() * 0.5));
                                    QPointF const outsideScene(
                                        pressScene.x(),
                                        stackPopover->property("y").toReal() + stackPopover->property("height").toReal() + 36.0);
                                    QPointF const pressGlobal = rootWindow->mapToGlobal(pressScene);
                                    QPointF const outsideGlobal = rootWindow->mapToGlobal(outsideScene);

                                    QMouseEvent pressEv(QEvent::MouseButtonPress, pressScene, pressGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &pressEv);
                                    QCoreApplication::processEvents();

                                    QMouseEvent moveEv(QEvent::MouseMove, outsideScene, outsideGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &moveEv);
                                    QCoreApplication::processEvents();

                                    check(stackPopover->property("dragOutActive").toBool()
                                            && stackPopover->property("visible").toBool()
                                            && sidebarItem->property("dragActive").toBool(),
                                        "M1: dragging row outside StackPopover fades card without closing/canceling grab");

                                    QMouseEvent releaseEv(QEvent::MouseButtonRelease, outsideScene, outsideGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &releaseEv);

                                    check(wait_until([&]() {
                                              return !stackPopover->property("visible").toBool()
                                                  && !stackPopover->property("dragOutActive").toBool()
                                                  && !sidebarItem->property("dragActive").toBool()
                                                  && tabMgr->stackMembers(essStackId).size() == 2;
                                          }),
                                        "M1: releasing StackPopover drag-out unstacks member cleanly and closes popover");
                                }
                            }

                            // Re-fetch live tile0 after M1 unstack rebuilt EssentialsModel slots.
                            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                            QVariant tileVarAfter;
                            QMetaObject::invokeMethod(essentialsGrid, "tileAt", Q_RETURN_ARG(QVariant, tileVarAfter), Q_ARG(QVariant, 0));
                            tile0 = qobject_cast<QQuickItem*>(tileVarAfter.value<QObject*>());

                            // Polish 2: immediately calling toggleOrOpenForStack on the just-closed stack suppresses reopen.
                            QMetaObject::invokeMethod(
                                stackPopover,
                                "toggleOrOpenForStack",
                                Q_ARG(QVariant, essStackId),
                                Q_ARG(QVariant, QStringLiteral("Work Mail")),
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                Q_ARG(QVariant, false));
                            check(wait_until([&]() { return !stackPopover->property("visible").toBool(); }),
                                "Polish 2: toggleOrOpenForStack suppresses immediate reopen right after CloseOnPressOutside");

                            // Reopen programmatically and confirm dissolving stack auto-closes StackPopover
                            QMetaObject::invokeMethod(
                                stackPopover,
                                "openForStack",
                                Q_ARG(QVariant, essStackId),
                                Q_ARG(QVariant, QStringLiteral("Work Mail")),
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                Q_ARG(QVariant, false));
                            QCoreApplication::processEvents();
                            tabMgr->unstackAll(essStackId);
                            check(wait_until([&]() {
                                      return !stackPopover->property("visible").toBool()
                                          && !sidebarItem->property("hasOpenOverlay").toBool();
                                  }),
                                "Dissolving stack auto-closes StackPopover and clears hasOpenOverlay");

                            // M2 regression: dragging a TabRow vertically inside a scrollable ListView is NOT stolen!
                            {
                                QVector<int> scrollTabs;
                                for (int s = 0; s < 22; ++s) {
                                    scrollTabs.append(tabMgr->createTab(
                                        QStringLiteral("https://scroll-%1.example.com").arg(s), false));
                                }
                                QCoreApplication::processEvents();
                                auto* tabListView = root->findChild<QQuickItem*>(QStringLiteral("tabList"));
                                if (tabListView)
                                    QMetaObject::invokeMethod(tabListView, "forceLayout");
                                QCoreApplication::processEvents();
                                check(tabListView != nullptr
                                        && tabListView->property("contentHeight").toReal() > tabListView->height(),
                                    "M2: SidebarList ListView is scrollable (contentHeight > height)");

                                int const dragRowId = scrollTabs.first();
                                QVariant rowItemVar;
                                QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rowItemVar), Q_ARG(QVariant, dragRowId));
                                auto* rowDelegate = qobject_cast<QQuickItem*>(rowItemVar.value<QObject*>());
                                auto* rowMouse = rowDelegate
                                    ? rowDelegate->findChild<QQuickItem*>(QStringLiteral("tabRowMouse_%1").arg(dragRowId))
                                    : nullptr;
                                check(rowMouse != nullptr && rowMouse->property("preventStealing").toBool(),
                                    "M2: TabRow MouseArea has preventStealing enabled");
                                if (rowMouse) {
                                    QPointF const p0 = rowMouse->mapToScene(QPointF(rowMouse->width() * 0.5, rowMouse->height() * 0.5));
                                    QPointF const p1(p0.x(), p0.y() + 42.0);
                                    QMouseEvent evPress(QEvent::MouseButtonPress, p0, rootWindow->mapToGlobal(p0), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &evPress);
                                    QCoreApplication::processEvents();
                                    QMouseEvent evMove(QEvent::MouseMove, p1, rootWindow->mapToGlobal(p1), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &evMove);
                                    QCoreApplication::processEvents();
                                    check(sidebarItem->property("dragActive").toBool(),
                                        "M2: vertical drag inside scrollable ListView stays active without Flickable stealing grab");
                                    QMouseEvent evRel(QEvent::MouseButtonRelease, p1, rootWindow->mapToGlobal(p1), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &evRel);
                                    QCoreApplication::processEvents();
                                    check(!sidebarItem->property("dragActive").toBool(),
                                        "M2: vertical drag inside scrollable ListView finishes cleanly on release");
                                }
                                for (int sid : scrollTabs)
                                    tabMgr->closeTab(sid);
                                QCoreApplication::processEvents();
                            }

                            // M3 regression: dragging a Stacked Pinned row onto Today does NOT split the stack!
                            {
                                int const ps1 = tabMgr->createTab(QStringLiteral("https://ps1.example.com"), false);
                                int const ps2 = tabMgr->createTab(QStringLiteral("https://ps2.example.com"), false);
                                int const todayDrop = tabMgr->createTab(QStringLiteral("https://today-drop.example.com"), false);
                                tabMgr->setTabPinned(ps1, true);
                                tabMgr->setTabPinned(ps2, true);
                                QString const pStack = tabMgr->stackTabs(ps1, ps2);
                                QCoreApplication::processEvents();

                                QPointF const dropGlobal = sidebarList->mapToGlobal(QPointF(40.0, sidebarList->height() - 24.0));
                                QMetaObject::invokeMethod(
                                    sidebarItem,
                                    "beginDrag",
                                    Q_ARG(QVariant, QStringLiteral("row")),
                                    Q_ARG(QVariant, -1),
                                    Q_ARG(QVariant, ps1),
                                    Q_ARG(QVariant, true),
                                    Q_ARG(QVariant, true),
                                    Q_ARG(QVariant, pStack),
                                    Q_ARG(QVariant, QStringLiteral("Stack")),
                                    Q_ARG(QVariant, QString()),
                                    Q_ARG(QVariant, dropGlobal.x()),
                                    Q_ARG(QVariant, dropGlobal.y()));
                                QMetaObject::invokeMethod(
                                    sidebarItem,
                                    "finishDrag",
                                    Q_ARG(QVariant, dropGlobal.x()),
                                    Q_ARG(QVariant, dropGlobal.y()));
                                QCoreApplication::processEvents();
                                check(tabMgr->stackMembers(pStack).size() == 2
                                        && tabMgr->tabById(ps1)->stackId == pStack
                                        && tabMgr->tabById(ps2)->stackId == pStack,
                                    "M3: dropping a whole Pinned stack onto Today never splits out MRU member");
                                tabMgr->closeStack(pStack);
                                tabMgr->closeTab(todayDrop);
                                QCoreApplication::processEvents();
                            }

                            // BottomStrip: create Workspace & verify SpaceSwitcher + workspaceProfileKey wiring
                            QString const ws2 = tabMgr->createWorkspace(QStringLiteral("Research"), QStringLiteral("R"), QColor(QStringLiteral("#9ECE6A")));
                            tabMgr->switchWorkspace(ws2);
                            tabMgr->createTabInWorkspace(ws2, QStringLiteral("about:blank"), true);
                            QCoreApplication::processEvents();
                            check(spaceSwitcher->property("count").toInt() == 2
                                    && tabMgr->activeWorkspaceId() == ws2
                                    && tabMgr->activeWebView() != nullptr
                                    && tabMgr->activeWebView()->workspaceProfileKey() == tabMgr->profileKeyForWorkspace(ws2),
                                "SpaceSwitcher reflects new Space and RavelWebViewItem receives workspaceProfileKey");

                            // BottomStrip workspace editor popover keeps hasOpenOverlay == true
                            QMetaObject::invokeMethod(bottomStrip, "openCreateWorkspacePopover");
                            QCoreApplication::processEvents();
                            check(sidebarItem->property("hasOpenOverlay").toBool(),
                                "Opening Workspace editor popover sets sidebar.hasOpenOverlay == true");
                            auto* wsEditor = root->findChild<QObject*>(QStringLiteral("workspaceEditorPopover"));
                            if (wsEditor)
                                QMetaObject::invokeMethod(wsEditor, "close");
                            check(wait_until([&]() { return !sidebarItem->property("hasOpenOverlay").toBool(); }),
                                "Closing Workspace editor popover clears sidebar.hasOpenOverlay");

                            // Auto-Archive & ArchiveDrawer behavioral test
                            int const expTab = tabMgr->createTab(QStringLiteral("https://expired-qml.example.com"), false);
                            qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
                            tabMgr->setTabLastActiveMsForTesting(expTab, nowMs - 14LL * 3600LL * 1000LL);
                            int const archivedNow = tabMgr->runAutoArchivePass(nowMs);
                            QCoreApplication::processEvents();
                            check(archivedNow == 1 && tabMgr->lastArchivedCount() == 1,
                                "Auto-archive archives expired Today tab inside live QML session");

                            QMetaObject::invokeMethod(sidebarItem, "openArchiveDrawer");
                            QCoreApplication::processEvents();
                            check(archiveDrawer->property("open").toBool()
                                    && sidebarItem->property("hasOpenOverlay").toBool(),
                                "Opening ArchiveDrawer sets open == true and sidebar.hasOpenOverlay == true");

                            // Polish 5a: collapsing sidebar closes ArchiveDrawer cleanly
                            QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                            QCoreApplication::processEvents();
                            check(!archiveDrawer->property("open").toBool(),
                                "Polish 5: collapsing sidebar closes ArchiveDrawer");
                            QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                            QCoreApplication::processEvents();

                            // Polish 5b: Delete forgets highlighted item when search input is empty, Esc closes drawer
                            QMetaObject::invokeMethod(sidebarItem, "openArchiveDrawer");
                            QCoreApplication::processEvents();
                            if (auto* searchInput = root->findChild<QQuickItem*>(QStringLiteral("archiveSearchInput"))) {
                                searchInput->forceActiveFocus();
                                QCoreApplication::processEvents();
                                QKeyEvent delEv(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
                                QCoreApplication::sendEvent(searchInput, &delEv);
                                QCoreApplication::processEvents();
                                check(tabMgr->archivedCount() == 0,
                                    "Polish 5: Delete in empty ArchiveDrawer search input forgets highlighted archived tab");
                                QKeyEvent escEv(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                                QCoreApplication::sendEvent(searchInput, &escEv);
                                QCoreApplication::processEvents();
                            }
                            check(!archiveDrawer->property("open").toBool()
                                    && !sidebarItem->property("hasOpenOverlay").toBool(),
                                "Polish 5: Esc in ArchiveDrawer search input closes drawer and clears hasOpenOverlay");

                            // Folded RAV-26 nit check: TabGroupSection rename trigger sets renamingGroupId cleanly
                            QString const gFocus = tabMgr->createGroup(QStringLiteral("FocusGroup"), false);
                            tabMgr->createTabInGroup(gFocus, QStringLiteral("https://focus.example.com"), false);
                            QCoreApplication::processEvents();
                            sidebarList->setProperty("lastFocusedGroupId", gFocus);
                            QMetaObject::invokeMethod(sidebarItem, "renameFocusedGroup");
                            QCoreApplication::processEvents();
                            check(sidebarList->property("renamingGroupId").toString() == gFocus,
                                "TabGroupSection renameFocusedGroup activates inline rename cleanly");
                            sidebarList->setProperty("renamingGroupId", QString());
                            QCoreApplication::processEvents();

                            // Switch back to default space and verify ZERO QML warnings across full RAV-27 exercise!
                            tabMgr->switchWorkspace(QStringLiteral("default"));
                            QCoreApplication::processEvents();
                            check(warnings.isEmpty(),
                                "RAV-27 EssentialsGrid + TileSurface + StackPopover + BottomStrip + SpaceSwitcher + ArchiveDrawer emit 0 QML warnings");

                            // RAV-39: New-tab URL focus retention + dynamic Search placeholder + live Settings Search dropdown
                            {
                                auto* cfg = Ravel::RavelConfig::instance();
                                cfg->setSearchEngine(QStringLiteral("duckduckgo"));
                                cfg->setSearchCustomUrl(QString());
                                QCoreApplication::processEvents();

                                QMetaObject::invokeMethod(root, "openNewTabAndFocusUrl");
                                QCoreApplication::processEvents();
                                auto* urlInput = sidebarItem->findChild<QQuickItem*>(QStringLiteral("urlInput"));
                                auto* focusedPh = sidebarItem->findChild<QQuickItem*>(QStringLiteral("urlPillFocusedPlaceholder"));
                                auto* startSearch = root->findChild<QQuickItem*>(QStringLiteral("startPageSearchInput"));
                                check(tabMgr->startPageState() == QStringLiteral("draft")
                                        && startSearch != nullptr
                                        && startSearch->hasActiveFocus()
                                        && startSearch->property("text").toString().isEmpty(),
                                    "RAV-67: openNewTabAndFocusUrl enters draft StartPage with empty focused search input");

                                // Pump events to confirm start-page draft never steals focus
                                {
                                    QElapsedTimer focusTick;
                                    focusTick.start();
                                    while (focusTick.elapsed() < 80) {
                                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                        QThread::msleep(5);
                                    }
                                }
                                QCoreApplication::processEvents();
                                check(startSearch != nullptr && startSearch->hasActiveFocus(),
                                    "RAV-67: draft StartPage search input retains activeFocus after render ticks");
                                tabMgr->cancelDraft();
                                QCoreApplication::processEvents();

                                // New Tab in Group also focuses UrlPill cleanly
                                QString const searchGrp = tabMgr->createGroup(QStringLiteral("SearchFocusGroup"), false);
                                int const grpSeed = tabMgr->createTabInGroup(searchGrp, QStringLiteral("https://seed.example.com"), true);
                                QCoreApplication::processEvents();
                                if (auto* grpMenu = sidebarList->findChild<QObject*>(QStringLiteral("groupContextMenu"))) {
                                    grpMenu->setProperty("targetGroupId", searchGrp);
                                    QMetaObject::invokeMethod(grpMenu, "menuItemTriggered", Q_ARG(QString, QStringLiteral("new-tab-in-group")));
                                    QCoreApplication::processEvents();
                                    QCoreApplication::processEvents();
                                    check(urlInput != nullptr && urlInput->hasActiveFocus()
                                            && urlInput->property("text").toString().isEmpty(),
                                        "RAV-39: New Tab in Group focuses UrlPill with empty text");
                                }
                                tabMgr->closeGroup(searchGrp);
                                (void)grpSeed;
                                QCoreApplication::processEvents();

                                // Live RavelConfig searchEngine change updates UrlPill placeholder instantaneously
                                cfg->setSearchEngine(QStringLiteral("kagi"));
                                QCoreApplication::processEvents();
                                check(focusedPh != nullptr
                                        && focusedPh->property("text").toString() == QStringLiteral("Search with Kagi or enter URL"),
                                    "RAV-39: live RavelConfig.setSearchEngine updates UrlPill placeholder to Kagi");

                                cfg->setSearchEngine(QStringLiteral("duckduckgo"));
                                cfg->setSearchCustomUrl(QString());
                                tabMgr->focusActiveWebView();
                                QCoreApplication::processEvents();
                                check(warnings.isEmpty(),
                                    "RAV-39: UrlPill new-tab focus + dynamic search placeholder emit 0 QML warnings");
                            }
                        }

                        // Clean up back to docked state.
                        QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                        QCoreApplication::processEvents();

                        // 7. RAV-28: Frosted peek backdrop gating, smooth motion completion,
                        //    sidebar drag-resize (< 180px collapse snap & double-click reset),
                        //    Tier 2 broken-override error toast, and Tier 3 Zero-Chrome + Command Bar!
                        {
                            // 7a. Frosted peek backdrop `live` gating
                            auto* frostedBackdrop = root->findChild<QQuickItem*>(QStringLiteral("frostedBackdrop"));
                            check(frostedBackdrop != nullptr
                                    && !frostedBackdrop->property("backdropLive").toBool()
                                    && !frostedBackdrop->isVisible(),
                                "RAV-28: FrostedBackdrop is inactive with live == false while docked");

                            QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                            QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                            QCoreApplication::processEvents();
                            check(frostedBackdrop != nullptr
                                    && frostedBackdrop->isVisible()
                                    && frostedBackdrop->property("isSoftwareRenderer").toBool()
                                    && !frostedBackdrop->property("backdropLive").toBool(),
                                "RAV-28: FrostedBackdrop activates opaque software fallback cleanly with 0 warnings in offscreen peek mode");

                            QMetaObject::invokeMethod(root, "dismissSidebarPeek");
                            QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                            QCoreApplication::processEvents();
                            check(frostedBackdrop != nullptr && !frostedBackdrop->isVisible()
                                    && !frostedBackdrop->property("backdropLive").toBool(),
                                "RAV-28: FrostedBackdrop deactivates cleanly on return to docked mode");

                            // 7b. Smooth sidebar collapse/expand (Fix 1 zero-overlap lockstep), peek slide-in/slide-out, and pin-from-peek completion with motion enabled
                            Ravel::RavelConfig::instance()->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
                            QCoreApplication::processEvents();

                            // Fix 1 regression: during docked collapse AND docked expand (left & right sides),
                            // sidebarContainer stays strictly locked to webCanvas and clipped so ZERO chrome
                            // ever overlaps the page mid-animation!
                            {
                                int collapseMidSamples = 0;
                                bool collapseOverlapDetected = false;
                                bool collapseUnclippedDetected = false;
                                auto leftCollapseConn = QObject::connect(webCanvas, &QQuickItem::xChanged, &app, [&]() {
                                    qreal const cx = webCanvas->x();
                                    if (cx > 10.0 && cx < 300.0) {
                                        ++collapseMidSamples;
                                        qreal const sidebarRight = sidebarContainer->mapToItem(
                                            rootWindow->contentItem(), QPointF(sidebarContainer->width(), 0.0)).x();
                                        if (sidebarRight > cx + 0.5)
                                            collapseOverlapDetected = true;
                                        if (!sidebarClipHost->clip()
                                            || (sidebarClipHost->x() + sidebarClipHost->width()) > cx + 0.5)
                                            collapseUnclippedDetected = true;
                                    }
                                });

                                QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                                check(wait_until([&]() {
                                          return root->property("sidebarCollapsed").toBool()
                                              && !root->property("canvasAnimating").toBool()
                                              && !sidebarContainer->isVisible();
                                      },
                                          1500),
                                    "RAV-28: animated docked sidebar collapse settles cleanly to hidden");
                                QObject::disconnect(leftCollapseConn);
                                check(collapseMidSamples > 0 && !collapseOverlapDetected && !collapseUnclippedDetected,
                                    "Fix 1: left docked collapse keeps sidebar right edge locked <= webCanvas.x with active clipping on every mid-animation frame");

                                int expandMidSamples = 0;
                                bool expandOverlapDetected = false;
                                bool expandUnclippedDetected = false;
                                auto leftExpandConn = QObject::connect(webCanvas, &QQuickItem::xChanged, &app, [&]() {
                                    qreal const cx = webCanvas->x();
                                    if (cx > 10.0 && cx < 300.0) {
                                        ++expandMidSamples;
                                        qreal const sidebarRight = sidebarContainer->mapToItem(
                                            rootWindow->contentItem(), QPointF(sidebarContainer->width(), 0.0)).x();
                                        if (sidebarRight > cx + 0.5)
                                            expandOverlapDetected = true;
                                        if (!sidebarClipHost->clip()
                                            || (sidebarClipHost->x() + sidebarClipHost->width()) > cx + 0.5)
                                            expandUnclippedDetected = true;
                                    }
                                });

                                QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                                check(wait_until([&]() {
                                          return !root->property("sidebarCollapsed").toBool()
                                              && !root->property("canvasAnimating").toBool()
                                              && sidebarContainer->isVisible()
                                              && std::abs(webCanvas->x() - 308.0) < 1.0;
                                      },
                                          1500),
                                    "Fix 1: animated docked sidebar expand settles cleanly at x = 0 / webCanvas.x = 308");
                                QObject::disconnect(leftExpandConn);
                                check(expandMidSamples > 0 && !expandOverlapDetected && !expandUnclippedDetected,
                                    "Fix 1: left docked expand keeps sidebar right edge locked <= webCanvas.x with active clipping on every mid-animation frame");

                                // Mirror check on right-side docked sidebar!
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[motion]\nmode = \"full\"\n[sidebar]\nside = \"right\"\n"));
                                QCoreApplication::processEvents();
                                int rightMidSamples = 0;
                                bool rightOverlapDetected = false;
                                auto rightCollapseConn = QObject::connect(webCanvas, &QQuickItem::widthChanged, &app, [&]() {
                                    qreal const canvasRight = webCanvas->x() + webCanvas->width();
                                    qreal const dockedRight = rootWindow->width() - 308.0;
                                    qreal const collapsedRight = rootWindow->width() - 6.0;
                                    if (canvasRight > dockedRight + 4.0 && canvasRight < collapsedRight - 4.0) {
                                        ++rightMidSamples;
                                        qreal const sidebarLeft = sidebarContainer->mapToItem(
                                            rootWindow->contentItem(), QPointF(0.0, 0.0)).x();
                                        if (sidebarLeft < canvasRight - 0.5 || !sidebarClipHost->clip())
                                            rightOverlapDetected = true;
                                    }
                                });
                                QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                                check(wait_until([&]() {
                                          return root->property("sidebarCollapsed").toBool()
                                              && !root->property("canvasAnimating").toBool()
                                              && !sidebarContainer->isVisible();
                                      },
                                          1500),
                                    "Fix 1: right-side animated docked collapse settles cleanly");
                                QObject::disconnect(rightCollapseConn);
                                check(rightMidSamples > 0 && !rightOverlapDetected,
                                    "Fix 1: right docked collapse keeps sidebar left edge locked >= webCanvas right edge with active clipping");

                                // Right-side peek-dismiss + right-side pin-from-peek settle ordering regression (Must-Fix 1):
                                // Clearing animation flags BEFORE peekSurfaceVisible = false ensures Behavior on x is
                                // disabled when isFloatingPeek flips, preventing a ~2x scene-X jump on right-side pin-from-peek
                                // and preventing a lingering sidebarXAnim / 6px sliver on peek-dismiss!
                                {
                                    auto* sidebarXAnim = root->findChild<QObject*>(QStringLiteral("sidebarXAnim"));
                                    check(sidebarXAnim != nullptr, "Must-Fix 1: ChromeHost exposes sidebarXAnim");
                                    qreal const expectedDockedRightSceneX = rootWindow->width() - root->property("sidebarWidth").toReal();

                                    // 1. Right-side peek-in then peek-dismiss must settle with sidebarXAnim.running == false and hidden container.
                                    QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                                    check(wait_until([&]() {
                                              return root->property("sidebarPeeking").toBool()
                                                  && root->property("peekSurfaceVisible").toBool()
                                                  && std::abs(sidebarContainer->mapToItem(rootWindow->contentItem(), QPointF(0.0, 0.0)).x()
                                                      - (expectedDockedRightSceneX - 6.0))
                                                      < 1.0;
                                          },
                                              1500),
                                        "Must-Fix 1: right-side floating peek settles cleanly at width - sidebarWidth - 6");

                                    QMetaObject::invokeMethod(root, "dismissSidebarPeek");
                                    check(wait_until([&]() {
                                              return !root->property("sidebarPeeking").toBool()
                                                  && !root->property("peekSurfaceVisible").toBool()
                                                  && !sidebarContainer->isVisible();
                                          },
                                              1500),
                                        "Must-Fix 1: right-side peek-dismiss settles cleanly to hidden");
                                    QCoreApplication::processEvents();
                                    check(sidebarXAnim != nullptr && !sidebarXAnim->property("running").toBool()
                                            && !sidebarContainer->isVisible(),
                                        "Must-Fix 1: right-side peek-dismiss leaves zero lingering sidebarXAnim.running or 6px gutter sliver");

                                    // 2. Right-side pin-from-peek must land cleanly at expectedDockedRightSceneX with ZERO 2x jump!
                                    QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                                    wait_until([&]() {
                                        return root->property("sidebarPeeking").toBool()
                                            && std::abs(sidebarContainer->mapToItem(rootWindow->contentItem(), QPointF(0.0, 0.0)).x()
                                                - (expectedDockedRightSceneX - 6.0))
                                                < 1.0;
                                    },
                                        1500);

                                    bool rightPinOvershotSceneX = false;
                                    auto trackRightSceneX = [&]() {
                                        qreal const sx = sidebarContainer->mapToItem(rootWindow->contentItem(), QPointF(0.0, 0.0)).x();
                                        if (sx > expectedDockedRightSceneX + 0.5)
                                            rightPinOvershotSceneX = true;
                                    };
                                    // Use QueuedConnection so we observe post-binding-pass frame coordinates
                                    // (avoiding the synchronous mid-binding instant between sidebarClipHost.x and sidebarContainer.x).
                                    auto pinXConn1 = QObject::connect(sidebarContainer, &QQuickItem::xChanged, &app, trackRightSceneX, Qt::QueuedConnection);
                                    auto pinXConn2 = QObject::connect(sidebarClipHost, &QQuickItem::xChanged, &app, trackRightSceneX, Qt::QueuedConnection);

                                    QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                                    check(wait_until([&]() {
                                              return !root->property("sidebarCollapsed").toBool()
                                                  && !root->property("sidebarPeeking").toBool()
                                                  && !root->property("peekSurfaceVisible").toBool()
                                                  && !root->property("canvasAnimating").toBool();
                                          },
                                              1500),
                                        "Must-Fix 1: right-side pin-from-peek settles cleanly to docked");
                                    // Pump a few event-loop ticks after landing to catch any post-landing re-triggered x animation.
                                    QElapsedTimer postLandTimer;
                                    postLandTimer.start();
                                    while (postLandTimer.elapsed() < 60) {
                                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                        trackRightSceneX();
                                        QThread::msleep(5);
                                    }
                                    QObject::disconnect(pinXConn1);
                                    QObject::disconnect(pinXConn2);

                                    qreal const finalRightSceneX = sidebarContainer->mapToItem(rootWindow->contentItem(), QPointF(0.0, 0.0)).x();
                                    check(!rightPinOvershotSceneX
                                            && std::abs(finalRightSceneX - expectedDockedRightSceneX) < 0.5
                                            && sidebarXAnim != nullptr && !sidebarXAnim->property("running").toBool(),
                                        "Must-Fix 1: right-side pin-from-peek never exceeds rootWindow.width - sidebarWidth + 0.5 and leaves no lingering sidebarXAnim");
                                }

                                // Restore left sidebar side while collapsed for subsequent peek tests.
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[motion]\nmode = \"full\"\n[sidebar]\nside = \"left\"\ncollapsed = true\n"));
                                QCoreApplication::processEvents();
                            }

                            QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                            check(wait_until([&]() {
                                      return root->property("sidebarPeeking").toBool()
                                          && root->property("peekSurfaceVisible").toBool()
                                          && sidebarContainer->isVisible()
                                          && std::abs(sidebarContainer->x() - 6.0) < 1.0;
                                  },
                                      1500),
                                "RAV-28: animated floating peek slide-in settles smoothly at x = 6");

                            QMetaObject::invokeMethod(root, "dismissSidebarPeek");
                            check(wait_until([&]() {
                                      return !root->property("sidebarPeeking").toBool()
                                          && !root->property("peekSurfaceVisible").toBool()
                                          && !sidebarContainer->isVisible();
                                  },
                                      1500),
                                "RAV-28: animated floating peek slide-out settles and clears peekSurfaceVisible");
                            {
                                auto* sidebarXAnim = root->findChild<QObject*>(QStringLiteral("sidebarXAnim"));
                                QCoreApplication::processEvents();
                                check(sidebarXAnim != nullptr && !sidebarXAnim->property("running").toBool()
                                        && !sidebarContainer->isVisible(),
                                    "Must-Fix 1: left-side peek-dismiss leaves zero lingering sidebarXAnim.running or gutter sliver");
                            }

                            // Pin from peek -> docked smoothly without landing flicker (Bug #2 + in-place pin-from-peek regression)
                            QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                            // RAV-53: the hover sidebar springs out and swings a few px past 6 before it
                            // settles, so pin from the settled card (the [0, 6] check is about the pin).
                            wait_until([&]() {
                                auto* ch = root->property("chromeHost").value<QObject*>();
                                return std::abs(sidebarContainer->x() - 6.0) < 0.5
                                    && !(ch && ch->property("peekAnimating").toBool());
                            },
                                1500);
                            bool peekOpacityRebounded = false;
                            qreal minPeekOpacitySeen = 1.0;
                            bool peekHiddenWhileOpaque = false;
                            bool sidebarXOutOfRange = false;
                            bool sidebarOpacityDipped = false;
                            bool sidebarClippedDuringPin = false;
                            bool dockedAnimSetDuringPin = false;
                            auto* chromeHostItem = qobject_cast<QQuickItem*>(root->property("chromeHost").value<QObject*>());
                            auto samplePinInPlace = [&]() {
                                qreal const sx = sidebarContainer->x();
                                if (sx < -0.5 || sx > 6.5)
                                    sidebarXOutOfRange = true;
                                if (sidebarContainer->opacity() < 0.99)
                                    sidebarOpacityDipped = true;
                                if (sidebarClipHost->clip())
                                    sidebarClippedDuringPin = true;
                                if (chromeHostItem && chromeHostItem->property("dockedAnimating").toBool())
                                    dockedAnimSetDuringPin = true;
                            };
                            auto peekOpConn = QObject::connect(peekCard, &QQuickItem::opacityChanged, &app, [&]() {
                                samplePinInPlace();
                                qreal const op = peekCard->opacity();
                                if (op < minPeekOpacitySeen)
                                    minPeekOpacitySeen = op;
                                else if (minPeekOpacitySeen < 0.9 && op > minPeekOpacitySeen + 0.05)
                                    peekOpacityRebounded = true;
                            });
                            auto peekVisConn = QObject::connect(peekCard, &QQuickItem::visibleChanged, &app, [&]() {
                                if (!peekCard->isVisible() && peekCard->opacity() > 0.05)
                                    peekHiddenWhileOpaque = true;
                            });
                            auto pinSideXConn = QObject::connect(sidebarContainer, &QQuickItem::xChanged, &app, samplePinInPlace);
                            auto pinSideOpConn = QObject::connect(sidebarContainer, &QQuickItem::opacityChanged, &app, samplePinInPlace);
                            auto pinClipConn = QObject::connect(sidebarClipHost, &QQuickItem::clipChanged, &app, samplePinInPlace);

                            // Trigger pin-from-peek via the actual sidebar toggle button (▤) inside the floating peek card!
                            auto* sidebarToggleBtn = root->findChild<QQuickItem*>(QStringLiteral("sidebarToggleButton"));
                            if (sidebarToggleBtn) {
                                QPointF const btnScene = sidebarToggleBtn->mapToScene(
                                    QPointF(sidebarToggleBtn->width() * 0.5, sidebarToggleBtn->height() * 0.5));
                                QPointF const btnGlobal = rootWindow->mapToGlobal(btnScene);
                                QMouseEvent bPress(QEvent::MouseButtonPress, btnScene, btnGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QMouseEvent bRel(QEvent::MouseButtonRelease, btnScene, btnGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &bPress);
                                QCoreApplication::sendEvent(rootWindow, &bRel);
                            } else {
                                QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                            }
                            samplePinInPlace();
                            check(wait_until([&]() {
                                      samplePinInPlace();
                                      return !root->property("sidebarCollapsed").toBool()
                                          && !root->property("sidebarPeeking").toBool()
                                          && !root->property("peekSurfaceVisible").toBool()
                                          && !root->property("canvasAnimating").toBool()
                                          && std::abs(sidebarContainer->x() - 0.0) < 1.0;
                                  },
                                      1500),
                                "RAV-28: pinning from peek -> docked glides seamlessly to x = 0 and clears peekSurfaceVisible");
                            QObject::disconnect(peekOpConn);
                            QObject::disconnect(peekVisConn);
                            QObject::disconnect(pinSideXConn);
                            QObject::disconnect(pinSideOpConn);
                            QObject::disconnect(pinClipConn);
                            check(!peekOpacityRebounded && !peekHiddenWhileOpaque && peekCard->opacity() <= 0.01,
                                "Bug #2: pin-from-peek fades FrostedBackdrop smoothly to 0.0 before hiding with zero opacity rebound flicker");
                            check(!sidebarXOutOfRange && !sidebarOpacityDipped && !sidebarClippedDuringPin && !dockedAnimSetDuringPin,
                                "RAV-4 pin-from-peek: sidebarContainer stays within [0, 6] with opacity 1.0, unclipped, and dockedAnimating=false throughout transition");

                            // Return to motion=off for deterministic drag-resize, live-test polish regressions & zero-chrome assertions
                            Ravel::RavelConfig::instance()->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                            QCoreApplication::processEvents();

                            // ---- RAV-4 Outer-Edge Tiling WM Gap Hover-Peek Regressions (Behaviors A & B) ----
                            {
                                auto* peekCloseTimer = root->findChild<QObject*>(QStringLiteral("sidebarPeekCloseTimer"));
                                auto* peekOpenTimer = root->findChild<QObject*>(QStringLiteral("sidebarPeekOpenTimer"));
                                check(chromeHostItem != nullptr && peekCloseTimer != nullptr && peekOpenTimer != nullptr,
                                    "RAV-4 outer-edge peek: ChromeHost, open timer, and close timer located");
                                if (chromeHostItem && peekCloseTimer && peekOpenTimer) {
                                    QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                                    chromeHostItem->setProperty("windowActiveOverride", true);
                                    QCoreApplication::processEvents();

                                    // Negative check: hovering hotZone then moving INWARD onto webCanvas cancels dwell and does NOT open peek
                                    QPointF const inHotZone(10.0, 240.0);
                                    QPointF const onCanvas(80.0, 240.0);
                                    QMouseEvent hzEnter(QEvent::MouseMove, inHotZone, rootWindow->mapToGlobal(inHotZone), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &hzEnter);
                                    QCoreApplication::processEvents();
                                    QMouseEvent hzInward(QEvent::MouseMove, onCanvas, rootWindow->mapToGlobal(onCanvas), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &hzInward);
                                    QCoreApplication::processEvents();
                                    check(!peekOpenTimer->property("running").toBool() && !root->property("sidebarPeeking").toBool(),
                                        "RAV-4 outer-edge peek: moving inward from peekHotZone onto canvas cancels open dwell without false-trigger");

                                    // Behavior A: brushing peekHotZone and exiting out left outer edge (x = 0) while active opens peek immediately!
                                    QPointF const outerEdge(0.0, 240.0);
                                    QMouseEvent slam1(QEvent::MouseMove, inHotZone, rootWindow->mapToGlobal(inHotZone), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &slam1);
                                    QCoreApplication::processEvents();
                                    QMouseEvent slam2(QEvent::MouseMove, outerEdge, rootWindow->mapToGlobal(outerEdge), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &slam2);
                                    QCoreApplication::processEvents();
                                    QEvent leaveWindow(QEvent::Leave);
                                    QCoreApplication::sendEvent(rootWindow, &leaveWindow);
                                    QCoreApplication::processEvents();
                                    check(root->property("sidebarPeeking").toBool(),
                                        "RAV-4 outer-edge peek (Behavior A): slamming across peekHotZone out left outer edge opens peek immediately while active");

                                    // Behavior B: while peeking, exiting out left outer edge into tiling WM gap keeps peek stably open!
                                    QPointF const insidePeekLeft(10.0, 240.0);
                                    QPointF const leftGutter(2.0, 240.0);
                                    QMouseEvent pIn1(QEvent::MouseMove, insidePeekLeft, rootWindow->mapToGlobal(insidePeekLeft), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &pIn1);
                                    QCoreApplication::processEvents();
                                    QMouseEvent pIn2(QEvent::MouseMove, leftGutter, rootWindow->mapToGlobal(leftGutter), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &pIn2);
                                    QCoreApplication::processEvents();
                                    QEvent leaveIntoGap(QEvent::Leave);
                                    QCoreApplication::sendEvent(rootWindow, &leaveIntoGap);
                                    QCoreApplication::processEvents();
                                    check(chromeHostItem->property("exitedSidebarOuterEdge").toBool()
                                            && !peekCloseTimer->property("running").toBool()
                                            && root->property("sidebarPeeking").toBool(),
                                        "RAV-4 outer-edge peek (Behavior B): exiting peek card out left outer edge into WM gap does NOT start dismiss timer");

                                    // Wait > 300ms (past 250ms dismiss delay) to confirm peek stays stably open in outer gap!
                                    QElapsedTimer holdTimer;
                                    holdTimer.start();
                                    while (holdTimer.elapsed() < 310) {
                                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                        QThread::msleep(10);
                                    }
                                    check(root->property("sidebarPeeking").toBool(),
                                        "RAV-4 outer-edge peek (Behavior B): floating peek stays open >300ms while cursor rests in outer WM gap");

                                    // Losing window active focus (e.g., moving to another tiled window/monitor) dismisses peek cleanly!
                                    chromeHostItem->setProperty("windowActiveOverride", false);
                                    QCoreApplication::processEvents();
                                    check(!root->property("sidebarPeeking").toBool(),
                                        "RAV-4 outer-edge peek (Behavior B): losing window focus dismisses floating peek cleanly");

                                    // Hovering inward onto webCanvas dismisses an open peek normally even while moving continuously!
                                    chromeHostItem->setProperty("windowActiveOverride", true);
                                    QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();
                                    QPointF const farCanvas(500.0, 240.0);
                                    QMouseEvent canvasMove(QEvent::MouseMove, farCanvas, rootWindow->mapToGlobal(farCanvas), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &canvasMove);
                                    QCoreApplication::processEvents();
                                    check(peekCloseTimer->property("running").toBool(),
                                        "RAV-4 outer-edge peek (Behavior B): hovering inward onto web canvas starts normal 250ms dismiss timer");

                                    // Must-Fix 2 regression: moving cursor over webCanvas every 100ms for 600ms MUST NOT
                                    // restart sidebarPeekCloseTimer and MUST dismiss peek!
                                    for (int moveStep = 1; moveStep <= 6; ++moveStep) {
                                        QElapsedTimer stepWait;
                                        stepWait.start();
                                        while (stepWait.elapsed() < 100) {
                                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                            QThread::msleep(10);
                                        }
                                        QPointF const movingCanvas(500.0 + moveStep * 20.0, 240.0 + moveStep * 4.0);
                                        QMouseEvent contMove(QEvent::MouseMove, movingCanvas, rootWindow->mapToGlobal(movingCanvas), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                        QCoreApplication::sendEvent(rootWindow, &contMove);
                                        QCoreApplication::processEvents();
                                    }
                                    check(!root->property("sidebarPeeking").toBool(),
                                        "RAV-4 Must-Fix 2: continuous mouse movement over web canvas every 100ms dismisses floating peek cleanly without resetting dismiss timer");

                                    // Polish nit: fast 125Hz leftward flick exiting from x = 36 (bypassing 18px hotZone) opens peek,
                                    // and exiting out top-left window border (y = 2) does NOT hold peek open!
                                    QPointF const fastFlickStart(36.0, 240.0);
                                    QMouseEvent flickMove(QEvent::MouseMove, fastFlickStart, rootWindow->mapToGlobal(fastFlickStart), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &flickMove);
                                    QCoreApplication::processEvents();
                                    QEvent flickLeave(QEvent::Leave);
                                    QCoreApplication::sendEvent(rootWindow, &flickLeave);
                                    QCoreApplication::processEvents();
                                    check(root->property("sidebarPeeking").toBool(),
                                        "RAV-4 outer-edge peek: fast 125Hz leftward flick exiting from x=36 opens floating peek immediately");

                                    QPointF const topCorner(10.0, 2.0);
                                    QMouseEvent cornerMove(QEvent::MouseMove, topCorner, rootWindow->mapToGlobal(topCorner), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &cornerMove);
                                    QCoreApplication::processEvents();
                                    QEvent cornerLeave(QEvent::Leave);
                                    QCoreApplication::sendEvent(rootWindow, &cornerLeave);
                                    QCoreApplication::processEvents();
                                    check(!chromeHostItem->property("exitedSidebarOuterEdge").toBool()
                                            && peekCloseTimer->property("running").toBool(),
                                        "RAV-4 outer-edge peek: exiting out top-left window border (y=2) does not hold peek open");
                                    QMetaObject::invokeMethod(root, "dismissSidebarPeek");
                                    QCoreApplication::processEvents();

                                    chromeHostItem->setProperty("windowActiveOverride", QVariant());
                                    QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();
                                }
                            }

                            // ---- RAV-4 Live-Test Polish Regressions (Bugs #1, #3, #4, #5, #6 + SidebarTray) ----
                            {
                                // Bug #3: Hovering directly over dividerPinnedToggle stays stably hovered (no flicker) and clicks collapse/expand Pinned!
                                auto* tabListView = root->findChild<QQuickItem*>(QStringLiteral("tabList"));
                                if (tabListView)
                                    QMetaObject::invokeMethod(tabListView, "forceLayout");
                                QCoreApplication::processEvents();
                                QVariant divVar;
                                QMetaObject::invokeMethod(sidebarList, "dividerRowItem", Q_RETURN_ARG(QVariant, divVar));
                                auto* dividerItem = qobject_cast<QQuickItem*>(divVar.value<QObject*>());
                                auto* pinnedToggle = dividerItem
                                    ? dividerItem->findChild<QQuickItem*>(QStringLiteral("dividerPinnedToggle"))
                                    : nullptr;
                                check(dividerItem != nullptr && pinnedToggle != nullptr,
                                    "Bug #3: SectionDivider exposes dividerPinnedToggle");
                                if (dividerItem && pinnedToggle) {
                                    QPointF const ptScene = pinnedToggle->mapToScene(QPointF(16.0, dividerItem->height() * 0.5));
                                    QPointF const ptGlobal = rootWindow->mapToGlobal(ptScene);
                                    bool stayedHovered = true;
                                    for (int step = 0; step < 3; ++step) {
                                        QPointF const movePt(ptScene.x() + step * 1.0, ptScene.y());
                                        QMouseEvent hoverEv(QEvent::MouseMove, movePt, rootWindow->mapToGlobal(movePt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                        QCoreApplication::sendEvent(rootWindow, &hoverEv);
                                        QCoreApplication::processEvents();
                                        if (!dividerItem->property("isHovered").toBool())
                                            stayedHovered = false;
                                    }
                                    check(stayedHovered && dividerItem->property("isHovered").toBool(),
                                        "Bug #3: hovering directly over dividerPinnedToggle keeps isHovered stably true with zero flicker");

                                    int const pinnedCountBefore = tabMgr->pinnedCount();
                                    QMouseEvent clickPress(QEvent::MouseButtonPress, ptScene, ptGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                    QMouseEvent clickRel(QEvent::MouseButtonRelease, ptScene, ptGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &clickPress);
                                    QCoreApplication::sendEvent(rootWindow, &clickRel);
                                    QCoreApplication::processEvents();
                                    check(tabMgr->pinnedCollapsed() && pinnedCountBefore > 0
                                            && listModel->rowAt(0) != nullptr
                                            && listModel->rowAt(0)->kind == QStringLiteral("divider"),
                                        "Bug #3: clicking dividerPinnedToggle collapses Pinned section and hides all Pinned rows in SidebarListModel");

                                    // Click again to restore Pinned section cleanly. The divider moved up when
                                    // the Pinned rows went away: click its toggle where it is drawn now.
                                    if (tabListView)
                                        QMetaObject::invokeMethod(tabListView, "forceLayout");
                                    QCoreApplication::processEvents();
                                    QPointF ptScene2 = ptScene;
                                    {
                                        QVariant divVar2;
                                        QMetaObject::invokeMethod(sidebarList, "dividerRowItem", Q_RETURN_ARG(QVariant, divVar2));
                                        auto* divider2 = qobject_cast<QQuickItem*>(divVar2.value<QObject*>());
                                        auto* toggle2 = divider2 ? divider2->findChild<QQuickItem*>(QStringLiteral("dividerPinnedToggle")) : nullptr;
                                        if (divider2 && toggle2)
                                            ptScene2 = toggle2->mapToScene(QPointF(16.0, divider2->height() * 0.5));
                                        std::cerr << "  divider toggle: y " << ptScene.y() << " -> " << ptScene2.y()
                                                  << (divider2 == dividerItem ? " (same row item)" : " (new row item)") << "\n";
                                    }
                                    QPointF const ptGlobal2 = rootWindow->mapToGlobal(ptScene2);
                                    QMouseEvent clickPress2(QEvent::MouseButtonPress, ptScene2, ptGlobal2, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                    QMouseEvent clickRel2(QEvent::MouseButtonRelease, ptScene2, ptGlobal2, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                    QCoreApplication::sendEvent(rootWindow, &clickPress2);
                                    QCoreApplication::sendEvent(rootWindow, &clickRel2);
                                    QCoreApplication::processEvents();
                                    check(!tabMgr->pinnedCollapsed(),
                                        "Bug #3: clicking dividerPinnedToggle again expands Pinned section");
                                }

                                // Bug #4: Dragging regular Today tab AND Pinned tab onto center of Essential tile auto-promotes + stacks!
                                {
                                    int const essBase = tabMgr->createTab(QStringLiteral("https://ess-target.example.com"), false);
                                    int const todayDrag = tabMgr->createTab(QStringLiteral("https://today-to-ess.example.com"), false);
                                    int const pinnedDrag = tabMgr->createTab(QStringLiteral("https://pinned-to-ess.example.com"), false);
                                    tabMgr->setTabEssential(essBase, true);
                                    tabMgr->setTabPinned(pinnedDrag, true);
                                    QCoreApplication::processEvents();
                                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

                                    int const essCountBefore = essentialsGrid->property("count").toInt();
                                    int const targetSlotIdx = essCountBefore - 1;
                                    QVariant targetTileVar;
                                    QMetaObject::invokeMethod(essentialsGrid, "tileAt", Q_RETURN_ARG(QVariant, targetTileVar), Q_ARG(QVariant, targetSlotIdx));
                                    auto* targetTile = qobject_cast<QQuickItem*>(targetTileVar.value<QObject*>());
                                    check(targetTile != nullptr, "Bug #4: target Essential tile located for drag-to-stack test");
                                    if (targetTile) {
                                        QPointF const tileCenterGlobal = targetTile->mapToGlobal(QPointF(targetTile->width() * 0.5, targetTile->height() * 0.5));
                                        // 4a. Drag Today tab onto Essential tile center + 220ms dwell -> promotes & stacks!
                                        QMetaObject::invokeMethod(
                                            sidebarItem,
                                            "beginDrag",
                                            Q_ARG(QVariant, QStringLiteral("row")),
                                            Q_ARG(QVariant, -1),
                                            Q_ARG(QVariant, todayDrag),
                                            Q_ARG(QVariant, false),
                                            Q_ARG(QVariant, false),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, QStringLiteral("TodayTab")),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, tileCenterGlobal.x()),
                                            Q_ARG(QVariant, tileCenterGlobal.y()));
                                        check(wait_until([&]() {
                                                  return essentialsGrid->property("dropTargetSlotIndex").toInt() == targetSlotIdx;
                                              },
                                                  800),
                                            "Bug #4: dragging Today tab over Essential tile center arms drop ring after 220ms dwell");
                                        QMetaObject::invokeMethod(
                                            sidebarItem,
                                            "finishDrag",
                                            Q_ARG(QVariant, tileCenterGlobal.x()),
                                            Q_ARG(QVariant, tileCenterGlobal.y()));
                                        QCoreApplication::processEvents();
                                        check(tabMgr->tabById(todayDrag) != nullptr
                                                && tabMgr->tabById(todayDrag)->isEssential
                                                && !tabMgr->tabById(todayDrag)->stackId.isEmpty()
                                                && tabMgr->tabById(todayDrag)->stackId == tabMgr->tabById(essBase)->stackId,
                                            "Bug #4: dropping Today tab onto Essential tile center auto-promotes and stacks it");

                                        // 4b. Drag Pinned tab onto that same Essential tile center -> auto-promotes & joins stack!
                                        QMetaObject::invokeMethod(
                                            sidebarItem,
                                            "beginDrag",
                                            Q_ARG(QVariant, QStringLiteral("row")),
                                            Q_ARG(QVariant, -1),
                                            Q_ARG(QVariant, pinnedDrag),
                                            Q_ARG(QVariant, true),
                                            Q_ARG(QVariant, false),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, QStringLiteral("PinnedTab")),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, tileCenterGlobal.x()),
                                            Q_ARG(QVariant, tileCenterGlobal.y()));
                                        check(wait_until([&]() {
                                                  return essentialsGrid->property("dropTargetSlotIndex").toInt() == targetSlotIdx;
                                              },
                                                  800),
                                            "Bug #4: dragging Pinned tab over Essential tile center arms drop ring after 220ms dwell");
                                        QMetaObject::invokeMethod(
                                            sidebarItem,
                                            "finishDrag",
                                            Q_ARG(QVariant, tileCenterGlobal.x()),
                                            Q_ARG(QVariant, tileCenterGlobal.y()));
                                        QCoreApplication::processEvents();
                                        QString const mergedStackId = tabMgr->tabById(essBase)->stackId;
                                        check(tabMgr->tabById(pinnedDrag) != nullptr
                                                && tabMgr->tabById(pinnedDrag)->isEssential
                                                && tabMgr->tabById(pinnedDrag)->stackId == mergedStackId
                                                && tabMgr->stackMembers(mergedStackId).size() == 3,
                                            "Bug #4: dropping Pinned tab onto Essential tile center auto-promotes and stacks it");

                                        tabMgr->closeStack(mergedStackId);
                                        QCoreApplication::processEvents();
                                    }
                                }

                                // Fix 3 (Bug #5): Archive after ▸ flyout & Sort by keep menu open, move checkmark, and update parent label live!
                                {
                                    Ravel::RavelConfig::instance()->setArchiveAfter(QStringLiteral("7d"));
                                    tabMgr->sortTodayTabs(QStringLiteral("manual"));
                                    QMetaObject::invokeMethod(
                                        sidebarList,
                                        "openTodayMenu",
                                        Q_ARG(QVariant, 20.0),
                                        Q_ARG(QVariant, 40.0),
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                                    QCoreApplication::processEvents();
                                    QVariant archiveRowVar;
                                    if (todayMenu) {
                                        QMetaObject::invokeMethod(
                                            todayMenu,
                                            "findRowById",
                                            Q_RETURN_ARG(QVariant, archiveRowVar),
                                            Q_ARG(QVariant, QStringLiteral("archive-after")));
                                    }
                                    auto* archiveRow = qobject_cast<QQuickItem*>(archiveRowVar.value<QObject*>());
                                    check(todayMenu && todayMenu->property("visible").toBool() && archiveRow != nullptr
                                            && archiveRow->property("labelText").toString() == QStringLiteral("Archive after: 7d"),
                                        "Bug #5: Today menu exposes Archive after: 7d submenu trigger row");
                                    if (todayMenu && archiveRow) {
                                        QPointF const rowScene = archiveRow->mapToScene(QPointF(archiveRow->width() * 0.5, archiveRow->height() * 0.5));
                                        QMouseEvent rPress(QEvent::MouseButtonPress, rowScene, rootWindow->mapToGlobal(rowScene), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                        QMouseEvent rRel(QEvent::MouseButtonRelease, rowScene, rootWindow->mapToGlobal(rowScene), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                        QCoreApplication::sendEvent(rootWindow, &rPress);
                                        QCoreApplication::sendEvent(rootWindow, &rRel);
                                        QCoreApplication::processEvents();

                                        QVariant opt30dVar;
                                        QMetaObject::invokeMethod(
                                            todayMenu,
                                            "findSubmenuRowById",
                                            Q_RETURN_ARG(QVariant, opt30dVar),
                                            Q_ARG(QVariant, QStringLiteral("archive-after:30d")));
                                        auto* opt30d = qobject_cast<QQuickItem*>(opt30dVar.value<QObject*>());
                                        auto* submenuObj = todayMenu->property("submenuPopupItem").value<QObject*>();
                                        check(todayMenu->property("visible").toBool()
                                                && todayMenu->property("hasOpenSubmenu").toBool()
                                                && sidebarItem->property("hasOpenOverlay").toBool()
                                                && submenuObj != nullptr && submenuObj->property("visible").toBool()
                                                && opt30d != nullptr,
                                            "Bug #5: clicking Archive after opens flyout submenu without closing parent menu and keeps hasOpenOverlay true");

                                        if (opt30d) {
                                            QPointF const optScene = opt30d->mapToScene(QPointF(opt30d->width() * 0.5, opt30d->height() * 0.5));
                                            QMouseEvent oPress(QEvent::MouseButtonPress, optScene, rootWindow->mapToGlobal(optScene), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                            QMouseEvent oRel(QEvent::MouseButtonRelease, optScene, rootWindow->mapToGlobal(optScene), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                            QCoreApplication::sendEvent(rootWindow, &oPress);
                                            QCoreApplication::sendEvent(rootWindow, &oRel);
                                            QCoreApplication::processEvents();

                                            QVariant updatedArchiveRowVar;
                                            QMetaObject::invokeMethod(
                                                todayMenu,
                                                "findRowById",
                                                Q_RETURN_ARG(QVariant, updatedArchiveRowVar),
                                                Q_ARG(QVariant, QStringLiteral("archive-after")));
                                            auto* updatedArchiveRow = qobject_cast<QQuickItem*>(updatedArchiveRowVar.value<QObject*>());

                                            QVariant updated30dVar;
                                            QMetaObject::invokeMethod(
                                                todayMenu,
                                                "findSubmenuRowById",
                                                Q_RETURN_ARG(QVariant, updated30dVar),
                                                Q_ARG(QVariant, QStringLiteral("archive-after:30d")));
                                            auto* updated30d = qobject_cast<QQuickItem*>(updated30dVar.value<QObject*>());

                                            QVariant updated7dVar;
                                            QMetaObject::invokeMethod(
                                                todayMenu,
                                                "findSubmenuRowById",
                                                Q_RETURN_ARG(QVariant, updated7dVar),
                                                Q_ARG(QVariant, QStringLiteral("archive-after:7d")));
                                            auto* updated7d = qobject_cast<QQuickItem*>(updated7dVar.value<QObject*>());

                                            check(Ravel::RavelConfig::instance()->archiveAfter() == QStringLiteral("30d")
                                                    && todayMenu->property("visible").toBool()
                                                    && todayMenu->property("hasOpenSubmenu").toBool()
                                                    && updatedArchiveRow != nullptr
                                                    && updatedArchiveRow->property("labelText").toString() == QStringLiteral("Archive after: 30d")
                                                    && updated30d != nullptr && updated30d->property("isChecked").toBool()
                                                    && updated7d != nullptr && !updated7d->property("isChecked").toBool(),
                                                "Fix 3: selecting '30 days' in Archive after flyout keeps menus open, moves checkmark to 30d, and updates parent label to 'Archive after: 30d'");
                                        }

                                        // Also verify clicking 'Domain' in Sort by directly (even while Archive after flyout is open!)
                                        // closes the flyout cleanly, keeps Today menu open, and moves checkmark to Domain!
                                        QVariant sortDomainVar;
                                        QMetaObject::invokeMethod(
                                            todayMenu,
                                            "findRowById",
                                            Q_RETURN_ARG(QVariant, sortDomainVar),
                                            Q_ARG(QVariant, QStringLiteral("sort:domain")));
                                        auto* sortDomainRow = qobject_cast<QQuickItem*>(sortDomainVar.value<QObject*>());
                                        if (sortDomainRow) {
                                            QPointF const sortScene = sortDomainRow->mapToScene(QPointF(sortDomainRow->width() * 0.5, sortDomainRow->height() * 0.5));
                                            QMouseEvent sPress(QEvent::MouseButtonPress, sortScene, rootWindow->mapToGlobal(sortScene), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                            QMouseEvent sRel(QEvent::MouseButtonRelease, sortScene, rootWindow->mapToGlobal(sortScene), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                            QCoreApplication::sendEvent(rootWindow, &sPress);
                                            QCoreApplication::sendEvent(rootWindow, &sRel);
                                            QCoreApplication::processEvents();

                                            QVariant updatedDomainVar;
                                            QMetaObject::invokeMethod(
                                                todayMenu,
                                                "findRowById",
                                                Q_RETURN_ARG(QVariant, updatedDomainVar),
                                                Q_ARG(QVariant, QStringLiteral("sort:domain")));
                                            auto* updatedDomainRow = qobject_cast<QQuickItem*>(updatedDomainVar.value<QObject*>());
                                            check(tabMgr->todaySortMode() == QStringLiteral("domain")
                                                    && todayMenu->property("visible").toBool()
                                                    && !todayMenu->property("hasOpenSubmenu").toBool()
                                                    && updatedDomainRow != nullptr
                                                    && updatedDomainRow->property("isChecked").toBool(),
                                                "Fix 3: selecting 'Domain' in Sort by keeps Today menu open, closes flyout, and moves checkmark to Domain");
                                        }
                                    }
                                    if (todayMenu && todayMenu->property("visible").toBool())
                                        QMetaObject::invokeMethod(todayMenu, "close");
                                    QCoreApplication::processEvents();

                                    // RAV-4 Active Workspace Accent Everywhere: purple (#BB9AF7) Workspace tints menu & submenu checkmarks!
                                    {
                                        QString const prevWsId = tabMgr->activeWorkspaceId();
                                        QColor const purpleAccent(QStringLiteral("#BB9AF7"));
                                        QColor const defaultBlue(QStringLiteral("#7AA2F7"));
                                        QString const purpleWs = tabMgr->createWorkspace(QStringLiteral("Purple"), QStringLiteral("P"), purpleAccent);
                                        tabMgr->switchWorkspace(purpleWs);
                                        tabMgr->sortTodayTabs(QStringLiteral("manual"));
                                        Ravel::RavelConfig::instance()->setArchiveAfter(QStringLiteral("12h"));
                                        QCoreApplication::processEvents();

                                        QMetaObject::invokeMethod(
                                            sidebarList,
                                            "openTodayMenu",
                                            Q_ARG(QVariant, 20.0),
                                            Q_ARG(QVariant, 40.0),
                                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                                        QCoreApplication::processEvents();

                                        QVariant sortManualVar;
                                        QVariant archiveTriggerVar;
                                        if (todayMenu) {
                                            QMetaObject::invokeMethod(todayMenu, "findRowById", Q_RETURN_ARG(QVariant, sortManualVar), Q_ARG(QVariant, QStringLiteral("sort:manual")));
                                            QMetaObject::invokeMethod(todayMenu, "findRowById", Q_RETURN_ARG(QVariant, archiveTriggerVar), Q_ARG(QVariant, QStringLiteral("archive-after")));
                                        }
                                        auto* sortManualRow = qobject_cast<QQuickItem*>(sortManualVar.value<QObject*>());
                                        auto* archiveTriggerRow = qobject_cast<QQuickItem*>(archiveTriggerVar.value<QObject*>());
                                        QColor const sortCheckColor = sortManualRow ? sortManualRow->property("checkColor").value<QColor>() : QColor();
                                        check(sortManualRow != nullptr
                                                && sortManualRow->property("isChecked").toBool()
                                                && sortCheckColor == purpleAccent
                                                && sortCheckColor != defaultBlue,
                                            "RAV-4 workspaceAccent: checked Sort by checkmark follows active purple (#BB9AF7) Workspace accent");

                                        if (todayMenu && archiveTriggerRow) {
                                            QPointF const trigScene = archiveTriggerRow->mapToScene(
                                                QPointF(archiveTriggerRow->width() * 0.5, archiveTriggerRow->height() * 0.5));
                                            QMouseEvent tPress(QEvent::MouseButtonPress, trigScene, rootWindow->mapToGlobal(trigScene), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                            QMouseEvent tRel(QEvent::MouseButtonRelease, trigScene, rootWindow->mapToGlobal(trigScene), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                            QCoreApplication::sendEvent(rootWindow, &tPress);
                                            QCoreApplication::sendEvent(rootWindow, &tRel);
                                            QCoreApplication::processEvents();

                                            QVariant opt12hVar;
                                            QMetaObject::invokeMethod(todayMenu, "findSubmenuRowById", Q_RETURN_ARG(QVariant, opt12hVar), Q_ARG(QVariant, QStringLiteral("archive-after:12h")));
                                            auto* opt12hRow = qobject_cast<QQuickItem*>(opt12hVar.value<QObject*>());
                                            QColor const subCheckColor = opt12hRow ? opt12hRow->property("checkColor").value<QColor>() : QColor();
                                            check(opt12hRow != nullptr
                                                    && opt12hRow->property("isChecked").toBool()
                                                    && subCheckColor == purpleAccent
                                                    && subCheckColor != defaultBlue,
                                                "RAV-4 workspaceAccent: checked Archive after submenu checkmark follows active purple (#BB9AF7) Workspace accent");
                                        }

                                        if (todayMenu && todayMenu->property("visible").toBool())
                                            QMetaObject::invokeMethod(todayMenu, "close");
                                        tabMgr->switchWorkspace(prevWsId);
                                        tabMgr->deleteWorkspace(purpleWs);
                                        QCoreApplication::processEvents();
                                    }

                                    // Fix 2: Verify analytic SoftShadow components instantiate cleanly under software fallback with 0 warnings.
                                    auto* peekSoftShadow = root->findChild<QQuickItem*>(QStringLiteral("sidebarPeekSoftShadow"));
                                    auto* zeroChromeSoftShadow = root->findChild<QQuickItem*>(QStringLiteral("zeroChromeSoftShadow"));
                                    auto* dragGhostSoftShadow = root->findChild<QQuickItem*>(QStringLiteral("dragGhostSoftShadow"));
                                    auto* toastSoftShadow = root->findChild<QQuickItem*>(QStringLiteral("toastBannerSoftShadow"));
                                    check(peekSoftShadow != nullptr && zeroChromeSoftShadow != nullptr
                                            && dragGhostSoftShadow != nullptr && toastSoftShadow != nullptr
                                            && peekSoftShadow->property("isSoftwareRenderer").toBool()
                                            && !peekSoftShadow->property("gpuShadowEnabled").toBool()
                                            && warnings.isEmpty(),
                                        "Fix 2: SoftShadow instantiates across peek/popovers/command bar/drag ghost/toast with clean Software fallback and 0 warnings");
                                }

                                // Bug #6 (folder icon legibility) + Bottom SidebarTray (Clear + Smart Tidy Undo banners)
                                {
                                    QString const prevWs = tabMgr->activeWorkspaceId();
                                    QString const trayWs = tabMgr->createWorkspace(QStringLiteral("TrayTest"), QStringLiteral("T"));
                                    tabMgr->switchWorkspace(trayWs);
                                    QCoreApplication::processEvents();

                                    QString const mediaGrp = tabMgr->createGroup(QStringLiteral("Media"), /*isPinned=*/true);
                                    int const mediaYt = tabMgr->createTabInGroup(mediaGrp, QStringLiteral("https://www.youtube.com/watch?v=base"), false);
                                    QCoreApplication::processEvents();
                                    if (tabListView)
                                        QMetaObject::invokeMethod(tabListView, "forceLayout");
                                    QCoreApplication::processEvents();

                                    QVariant mediaRowVar;
                                    QMetaObject::invokeMethod(sidebarList, "rowItemForGroup", Q_RETURN_ARG(QVariant, mediaRowVar), Q_ARG(QVariant, mediaGrp));
                                    auto* mediaRowItem = qobject_cast<QQuickItem*>(mediaRowVar.value<QObject*>());
                                    QColor const folderIconColor = mediaRowItem
                                        ? mediaRowItem->property("iconColor").value<QColor>()
                                        : QColor();
                                    check(mediaRowItem != nullptr
                                            && !mediaRowItem->property("hasGroupColor").toBool()
                                            && folderIconColor.isValid()
                                            && folderIconColor.red() > 120
                                            && folderIconColor.alpha() > 100,
                                        "Bug #6: default unset Tab Group folder icon renders crisp Theme.iconPrimary (never black #000000)");

                                    // Smart domain-affinity Tidy into existing Media folder + SidebarTray Undo
                                    int const strayYt1 = tabMgr->createTab(QStringLiteral("https://youtube.com/watch?v=stray1"), false);
                                    int const strayYt2 = tabMgr->createTab(QStringLiteral("https://youtube.com/watch?v=stray2"), false);
                                    auto* tray = root->findChild<QQuickItem*>(QStringLiteral("sidebarTray"));
                                    auto* tidyText = root->findChild<QQuickItem*>(QStringLiteral("sidebarTrayTidyText"));
                                    tabMgr->tidyTodayTabs();
                                    QCoreApplication::processEvents();
                                    check(tray != nullptr && tray->isVisible()
                                            && tidyText != nullptr
                                            && tidyText->property("text").toString() == QStringLiteral("Moved 2 tabs to Media")
                                            && tabMgr->tabById(strayYt1)->groupId == mediaGrp
                                            && tabMgr->tabById(strayYt2)->groupId == mediaGrp,
                                        "SidebarTray displays smart Tidy domain-affinity Undo card after moving stray YouTube tabs to Media");
                                    tabMgr->undoLastTidy();
                                    QCoreApplication::processEvents();

                                    // Safe Archive-Backed Clear + SidebarTray Undo
                                    tabMgr->activateTab(strayYt1);
                                    tabMgr->clearTodayTabs();
                                    QCoreApplication::processEvents();
                                    auto* archiveText = root->findChild<QQuickItem*>(QStringLiteral("sidebarTrayArchiveText"));
                                    check(tray != nullptr && tray->isVisible()
                                            && archiveText != nullptr
                                            && archiveText->property("text").toString().contains(QStringLiteral("cleared"))
                                            && tabMgr->tabById(strayYt1) != nullptr
                                            && tabMgr->tabById(strayYt2) == nullptr,
                                        "SidebarTray displays Clear Undo card while keeping active Today tab safe");
                                    tabMgr->undoLastArchive();
                                    QCoreApplication::processEvents();
                                    check(tabMgr->lastArchivedCount() == 0 && !tray->isVisible(),
                                        "Undoing Clear restores cleared tabs and hides SidebarTray cleanly");

                                    tabMgr->switchWorkspace(prevWs);
                                    tabMgr->deleteWorkspace(trayWs);
                                    QCoreApplication::processEvents();
                                    (void)mediaYt;
                                }
                            }

                            // 7c. Sidebar drag-resize, double-click reset, and < 180px collapse snap preserving width (§1.4)
                            auto* resizeMouse = root->findChild<QQuickItem*>(QStringLiteral("sidebarResizeMouse"));
                            check(resizeMouse != nullptr, "RAV-28: Sidebar exposes sidebarResizeMouse handle");
                            if (resizeMouse) {
                                // Ensure any prior workspace/tray/animation state has fully settled before sampling handle geometry.
                                wait_until([&]() {
                                    return !root->property("canvasAnimating").toBool()
                                        && !root->property("sidebarCollapsed").toBool()
                                        && resizeMouse->width() > 0.0
                                        && resizeMouse->height() > 0.0;
                                },
                                    500);
                                QCoreApplication::processEvents();
                                int const initialW = root->property("sidebarWidth").toInt();
                                // Sample strictly inside the sidebar half of the 8px grip (x=25%) so hit-testing never lands on the exact clip-edge boundary.
                                QPointF const handleCenter = resizeMouse->mapToScene(QPointF(resizeMouse->width() * 0.25, resizeMouse->height() * 0.5));
                                QPointF const midScene(handleCenter.x() + 20.0, handleCenter.y());
                                QPointF const widerScene(handleCenter.x() + 42.0, handleCenter.y());

                                QMouseEvent pDrag(QEvent::MouseButtonPress, handleCenter, rootWindow->mapToGlobal(handleCenter), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &pDrag);
                                QCoreApplication::processEvents();
                                QMouseEvent mMid(QEvent::MouseMove, midScene, rootWindow->mapToGlobal(midScene), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &mMid);
                                QCoreApplication::processEvents();
                                QMouseEvent mDrag(QEvent::MouseMove, widerScene, rootWindow->mapToGlobal(widerScene), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &mDrag);
                                QCoreApplication::processEvents();
                                QMouseEvent rDrag(QEvent::MouseButtonRelease, widerScene, rootWindow->mapToGlobal(widerScene), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &rDrag);
                                QCoreApplication::processEvents();
                                check(root->property("sidebarWidth").toInt() == initialW + 42,
                                    "RAV-28: dragging sidebar resize handle updates sidebarWidth smoothly");

                                // Double-click resets to density default (308)
                                QPointF const newCenter = resizeMouse->mapToScene(QPointF(resizeMouse->width() * 0.5, resizeMouse->height() * 0.5));
                                QPointF const newGlobal = rootWindow->mapToGlobal(newCenter);
                                QMouseEvent c1Press(QEvent::MouseButtonPress, newCenter, newGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &c1Press);
                                QMouseEvent c1Rel(QEvent::MouseButtonRelease, newCenter, newGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &c1Rel);
                                QMouseEvent c2Press(QEvent::MouseButtonPress, newCenter, newGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &c2Press);
                                QMouseEvent dblEv(QEvent::MouseButtonDblClick, newCenter, newGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &dblEv);
                                QMouseEvent c2Rel(QEvent::MouseButtonRelease, newCenter, newGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &c2Rel);
                                QCoreApplication::processEvents();
                                check(root->property("sidebarWidth").toInt() == 308,
                                    "RAV-28: double-clicking resize handle resets sidebarWidth to density default (308)");

                                // Drag narrower than 180px triggers collapse snap cue and collapses on release while preserving 308px width!
                                // M3 regression: sidebar.resizing MUST already be false when toggleCollapsed fires so ChromeHost's x Behavior animates!
                                bool toggleFiredOnSnap = false;
                                bool resizingAtSnapToggle = true;
                                auto snapConn = QObject::connect(
                                    Ravel::RavelConfig::instance(),
                                    &Ravel::RavelConfig::sidebarCollapsedChanged,
                                    &app,
                                    [&]() {
                                        if (Ravel::RavelConfig::instance()->sidebarCollapsed()) {
                                            toggleFiredOnSnap = true;
                                            resizingAtSnapToggle = sidebarItem->property("resizing").toBool();
                                        }
                                    });

                                QPointF const resetCenter = resizeMouse->mapToScene(QPointF(resizeMouse->width() * 0.5, resizeMouse->height() * 0.5));
                                QPointF const snapScene(resetCenter.x() - 160.0, resetCenter.y());
                                QMouseEvent pSnap(QEvent::MouseButtonPress, resetCenter, rootWindow->mapToGlobal(resetCenter), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &pSnap);
                                QCoreApplication::processEvents();
                                QMouseEvent mSnap(QEvent::MouseMove, snapScene, rootWindow->mapToGlobal(snapScene), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &mSnap);
                                QCoreApplication::processEvents();
                                check(sidebarItem->property("collapseSnapPending").toBool(),
                                    "RAV-28: dragging sidebar narrower than 180px activates collapse snap cue");
                                QMouseEvent rSnap(QEvent::MouseButtonRelease, snapScene, rootWindow->mapToGlobal(snapScene), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &rSnap);
                                QCoreApplication::processEvents();
                                QObject::disconnect(snapConn);
                                check(toggleFiredOnSnap && !resizingAtSnapToggle,
                                    "M3: sidebar.resizing is already false when toggleCollapsed fires during <180px snap-collapse");
                                check(root->property("sidebarCollapsed").toBool()
                                        && root->property("sidebarWidth").toInt() == 308,
                                    "RAV-28: releasing below 180px collapses sidebar while preserving pre-drag width (308)");

                                // Re-expand back to docked and verify animated snap-collapse plays smoothly with motion=full
                                QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                                QCoreApplication::processEvents();
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
                                QCoreApplication::processEvents();
                                QPointF const animCenter = resizeMouse->mapToScene(QPointF(resizeMouse->width() * 0.5, resizeMouse->height() * 0.5));
                                QPointF const animSnap(animCenter.x() - 160.0, animCenter.y());
                                QMouseEvent pAnimSnap(QEvent::MouseButtonPress, animCenter, rootWindow->mapToGlobal(animCenter), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &pAnimSnap);
                                QCoreApplication::processEvents();
                                QMouseEvent mAnimSnap(QEvent::MouseMove, animSnap, rootWindow->mapToGlobal(animSnap), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &mAnimSnap);
                                QCoreApplication::processEvents();
                                QMouseEvent rAnimSnap(QEvent::MouseButtonRelease, animSnap, rootWindow->mapToGlobal(animSnap), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(rootWindow, &rAnimSnap);
                                QCoreApplication::processEvents();
                                check(root->property("sidebarCollapsed").toBool() && root->property("canvasAnimating").toBool(),
                                    "M3: animated <180px snap-collapse starts collapse slide animation smoothly");
                                check(wait_until([&]() {
                                          return !root->property("canvasAnimating").toBool()
                                              && !sidebarContainer->isVisible();
                                      },
                                          1500),
                                    "M3: animated <180px snap-collapse settles cleanly to hidden");

                                Ravel::RavelConfig::instance()->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                                QMetaObject::invokeMethod(root, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                                QCoreApplication::processEvents();
                            }

                            // 7d. Tier 2 broken custom QML override shows fallback toast banner and keeps browser alive
                            {
                                QString const brokenSidebar = cleanChromeDir.filePath(QStringLiteral("Sidebar.qml"));
                                {
                                    QFile f(brokenSidebar);
                                    if (f.open(QIODevice::WriteOnly | QIODevice::Text))
                                        f.write("import QtQuick\nItem {\n    broken syntax here !!!\n}\n");
                                }
                                Ravel::ChromeResolver::instance()->reload();
                                QCoreApplication::processEvents();
                                auto* toast = root->findChild<QQuickItem*>(QStringLiteral("chromeToastBanner"));
                                auto* toastText = root->findChild<QQuickItem*>(QStringLiteral("chromeToastText"));
                                auto* restoredSidebar = root->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                                check(toast != nullptr && toast->property("showing").toBool()
                                        && toastText != nullptr
                                        && toastText->property("text").toString().contains(QStringLiteral("Custom chrome: Sidebar.qml:"))
                                        && restoredSidebar != nullptr,
                                    "RAV-28: broken custom Sidebar.qml shows dark-glass error toast and falls back to built-in Sidebar");
                                if (toast)
                                    QMetaObject::invokeMethod(toast, "dismiss");
                                QFile::remove(brokenSidebar);
                                Ravel::ChromeResolver::instance()->reload();
                                QCoreApplication::processEvents();
                            }

                            // 7d-M1: Hot-reloading ChromeHost.qml MUST preserve persistent WebCanvasFrame & live RavelWebViewItem pointers!
                            {
                                int const tab2Id = tabMgr->createTab(QStringLiteral("https://keep-alive.example.com"), false);
                                QCoreApplication::processEvents();
                                Ravel::RavelWebViewItem* const activeViewBefore = tabMgr->activeWebView();
                                Ravel::RavelWebViewItem* const tab2ViewBefore = tabMgr->tabById(tab2Id) ? tabMgr->tabById(tab2Id)->webView : nullptr;
                                QQuickItem* const canvasBefore = root->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                                check(activeViewBefore != nullptr && tab2ViewBefore != nullptr && canvasBefore != nullptr,
                                    "M1: live active and background RavelWebViewItem pointers exist before ChromeHost hot-reload");

                                QString const customHostPath = cleanChromeDir.filePath(QStringLiteral("ChromeHost.qml"));
                                {
                                    QFile f(customHostPath);
                                    if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
                                        f.write(
                                            "import QtQuick\n"
                                            "Item {\n"
                                            "    property var tabManager: null\n"
                                            "    property var targetWindow: null\n"
                                            "    property Item webCanvas: null\n"
                                            "    property bool externalCanvasAnimating: false\n"
                                            "    readonly property bool isCustomHostMarker: true\n"
                                            "    readonly property real canvasTargetX: 0\n"
                                            "    readonly property real canvasTargetY: 0\n"
                                            "    readonly property real canvasTargetWidth: width\n"
                                            "    readonly property real canvasTargetHeight: height\n"
                                            "    readonly property int effectiveInset: 0\n"
                                            "    readonly property int effectiveRadius: 0\n"
                                            "    readonly property bool canvasRimVisible: false\n"
                                            "}\n");
                                    }
                                }
                                Ravel::ChromeResolver::instance()->reload();
                                QCoreApplication::processEvents();
                                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

                                auto* reloadedHost = qobject_cast<QQuickItem*>(root->property("chromeHost").value<QObject*>());
                                check(reloadedHost != nullptr && reloadedHost->property("isCustomHostMarker").toBool(),
                                    "M1: ChromeHost hot-reload successfully loaded custom ChromeHost.qml override");
                                check(tabMgr->activeWebView() == activeViewBefore
                                        && tabMgr->tabById(tab2Id) != nullptr
                                        && tabMgr->tabById(tab2Id)->webView == tab2ViewBefore
                                        && root->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame")) == canvasBefore,
                                    "M1: hot-reloading ChromeHost.qml preserves exact WebCanvasFrame and live RavelWebViewItem pointers");

                                // Reload back to built-in ChromeHost.qml and verify pointers stay identical
                                QFile::remove(customHostPath);
                                Ravel::ChromeResolver::instance()->reload();
                                QCoreApplication::processEvents();
                                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                                check(tabMgr->activeWebView() == activeViewBefore
                                        && tabMgr->tabById(tab2Id) != nullptr
                                        && tabMgr->tabById(tab2Id)->webView == tab2ViewBefore
                                        && root->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame")) == canvasBefore,
                                    "M1: reloading back to built-in ChromeHost.qml preserves exact live RavelWebViewItem pointers");

                                tabMgr->closeTab(tab2Id);
                                QCoreApplication::processEvents();
                                // Refresh local pointers after built-in ChromeHost reload for subsequent Zero-Chrome assertions
                                hotZone = root->findChild<QQuickItem*>(QStringLiteral("sidebarPeekHotZone"));
                            }

                            // 7e. Tier 3 Zero-Chrome (`[chrome] mode = "none"`) + Transient Command Bar (§6.3)
                            {
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[chrome]\nmode = \"none\"\n[zero_chrome]\ncommand_bar = true\n[motion]\nmode = \"off\"\n"));
                                QCoreApplication::processEvents();

                                auto* sidebarLoader = root->findChild<QQuickItem*>(QStringLiteral("sidebarLoader"));
                                auto* cmdBar = root->findChild<QQuickItem*>(QStringLiteral("zeroChromeCommandBar"));
                                auto* cmdCard = root->findChild<QQuickItem*>(QStringLiteral("zeroChromeCommandCard"));
                                check(root->property("isZeroChrome").toBool()
                                        && webCanvas->property("inset").toInt() == 0
                                        && webCanvas->property("cornerRadius").toInt() == 0
                                        && !webCanvas->property("rimVisible").toBool()
                                        && std::abs(webCanvas->x()) < 0.5
                                        && std::abs(webCanvas->y()) < 0.5
                                        && std::abs(webCanvas->width() - static_cast<qreal>(rootWindow->width())) < 0.5
                                        && std::abs(webCanvas->height() - static_cast<qreal>(rootWindow->height())) < 0.5
                                        && sidebarLoader != nullptr && !sidebarLoader->property("active").toBool()
                                        && !hotZone->isVisible(),
                                    "RAV-28: Zero-Chrome renders full-bleed WebCanvasFrame (inset=0, radius=0, no rim) with Sidebar unloaded");

                                // Ctrl+L opens 560px transient command bar centered 12px from top
                                QMetaObject::invokeMethod(root, "focusUrlBarAndReveal");
                                QCoreApplication::processEvents();
                                check(cmdBar != nullptr && cmdBar->property("open").toBool()
                                        && cmdCard != nullptr
                                        && std::abs(cmdCard->width() - 560.0) < 0.5
                                        && std::abs(cmdCard->y() - 12.0) < 0.5,
                                    "RAV-28: Ctrl+L in Zero-Chrome opens 560px command bar 12px from top");

                                // Esc dismisses command bar cleanly
                                QMetaObject::invokeMethod(root, "handleEscapeAction");
                                QCoreApplication::processEvents();
                                check(cmdBar != nullptr && !cmdBar->property("open").toBool(),
                                    "RAV-28: Esc dismisses Zero-Chrome command bar immediately");

                                // command_bar = false suppresses Ctrl+L command bar
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[chrome]\nmode = \"none\"\n[zero_chrome]\ncommand_bar = false\n[motion]\nmode = \"off\"\n"));
                                QCoreApplication::processEvents();
                                QMetaObject::invokeMethod(root, "focusUrlBarAndReveal");
                                QCoreApplication::processEvents();
                                check(cmdBar != nullptr && !cmdBar->property("open").toBool(),
                                    "RAV-28: [zero_chrome] command_bar = false suppresses Ctrl+L command bar");

                                // Restore sidebar mode cleanly and confirm 0 QML warnings across entire RAV-28 suite!
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n"));
                                QCoreApplication::processEvents();
                                check(warnings.isEmpty(),
                                    "RAV-28: FrostedBackdrop, animations, drag-resize, ChromeResolver fallback, and Zero-Chrome emit 0 QML warnings");
                            }

                            // 7f. RAV-24: HTML5 Video Fullscreen & Browser F11 Fullscreen Choreography
                            {
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n[sidebar]\ncollapsed = false\n"));
                                rootWindow->showNormal();
                                QCoreApplication::processEvents();

                                auto* fsToast = root->findChild<QQuickItem*>(QStringLiteral("fullscreenExitToast"));
                                auto* fsSidebarContainer = root->findChild<QQuickItem*>(QStringLiteral("sidebarContainer"));
                                auto* fsHotZone = root->findChild<QQuickItem*>(QStringLiteral("sidebarPeekHotZone"));
                                auto* fsEdgePill = root->findChild<QQuickItem*>(QStringLiteral("collapsedEdgePill"));
                                auto* activeView = tabMgr->activeWebView();
                                check(fsToast != nullptr && fsSidebarContainer != nullptr && fsHotZone != nullptr
                                        && fsEdgePill != nullptr && activeView != nullptr,
                                    "RAV-24: fullscreenExitToast, sidebarContainer, hotZone, edgePill, and activeWebView exist");

                                if (fsToast && fsSidebarContainer && fsHotZone && fsEdgePill && activeView) {
                                    // 1. HTML5 fullscreen enter from Windowed + docked sidebar
                                    activeView->setHtmlFullscreenForTesting(true);
                                    QCoreApplication::processEvents();

                                    QVariant hasEscVar;
                                    QMetaObject::invokeMethod(root, "hasEscapeAction", Q_RETURN_ARG(QVariant, hasEscVar));
                                    check(rootWindow->visibility() == QWindow::FullScreen
                                            && tabMgr->activeHtmlFullscreen()
                                            && webCanvas->property("inset").toInt() == 0
                                            && webCanvas->property("cornerRadius").toInt() == 0
                                            && std::abs(activeView->cornerRadius()) < 0.01
                                            && !webCanvas->property("rimVisible").toBool()
                                            && std::abs(webCanvas->x()) < 0.5
                                            && std::abs(webCanvas->y()) < 0.5
                                            && std::abs(webCanvas->width() - static_cast<qreal>(rootWindow->width())) < 0.5
                                            && std::abs(webCanvas->height() - static_cast<qreal>(rootWindow->height())) < 0.5
                                            && !fsSidebarContainer->isVisible()
                                            && !fsHotZone->isVisible()
                                            && !fsEdgePill->isVisible()
                                            && fsToast->property("showing").toBool()
                                            && fsToast->isVisible()
                                            && !fsToast->isEnabled()
                                            && fsToast->property("message").toString() == QStringLiteral("Press Esc to exit full screen")
                                            && hasEscVar.toBool(),
                                        "RAV-24: HTML5 fullscreen enter fullscreens window, zeroes inset/radius/rim, hides sidebar & edge pill, and shows non-interactive Esc toast");

                                    // Hover-peek is suppressed during HTML5 fullscreen
                                    QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();
                                    check(!root->property("sidebarPeeking").toBool() && !fsSidebarContainer->isVisible(),
                                        "RAV-24: hover-peek is strictly suppressed during HTML5 fullscreen");

                                    // 2. Esc exits HTML5 fullscreen and restores Windowed + docked sidebar cleanly
                                    QMetaObject::invokeMethod(root, "handleEscapeAction");
                                    QCoreApplication::processEvents();
                                    check(!tabMgr->activeHtmlFullscreen()
                                            && !activeView->htmlFullscreen()
                                            && rootWindow->visibility() == QWindow::Windowed
                                            && !root->property("sidebarCollapsed").toBool()
                                            && !Ravel::RavelConfig::instance()->sidebarCollapsed()
                                            && fsSidebarContainer->isVisible()
                                            && webCanvas->property("inset").toInt() > 0
                                            && webCanvas->property("cornerRadius").toInt() > 0
                                            && webCanvas->property("rimVisible").toBool()
                                            && !fsToast->property("showing").toBool(),
                                        "RAV-24: Esc exits HTML5 fullscreen, restores Windowed visibility, docked sidebar, rounded corners, and dismisses toast");

                                    // 3. On a floating desktop, enter HTML5 fullscreen from Maximized -> web-initiated exit restores Maximized
                                    Ravel::RavelConfig::instance()->setPlatformCapabilitiesForTesting(
                                        /*compositorBlurSupported=*/false, /*offscreen=*/true, /*tilingDesktop=*/false);
                                    rootWindow->showMaximized();
                                    QCoreApplication::processEvents();
                                    check(rootWindow->visibility() == QWindow::Maximized,
                                        "RAV-24: window enters Maximized state cleanly before HTML5 fullscreen");
                                    activeView->setHtmlFullscreenForTesting(true);
                                    QCoreApplication::processEvents();
                                    check(rootWindow->visibility() == QWindow::FullScreen && tabMgr->activeHtmlFullscreen(),
                                        "RAV-24: HTML5 fullscreen from Maximized promotes window to FullScreen");
                                    activeView->setHtmlFullscreenForTesting(false);
                                    QCoreApplication::processEvents();
                                    check(!tabMgr->activeHtmlFullscreen()
                                            && rootWindow->visibility() == QWindow::Maximized
                                            && !root->property("sidebarCollapsed").toBool(),
                                        "RAV-24: web-initiated HTML5 fullscreen exit restores prior Maximized window and sidebar state");

                                    // Back to Windowed and default platform capabilities for tab switch / close / F11 / external exit checks
                                    Ravel::RavelConfig::instance()->refreshPlatformCapabilities();
                                    rootWindow->showNormal();
                                    QCoreApplication::processEvents();

                                    // 4. Switching active tab exits HTML5 fullscreen and restores window cleanly
                                    int const fsTab2 = tabMgr->createTab(QStringLiteral("https://other.example.com"), false);
                                    QCoreApplication::processEvents();
                                    activeView = tabMgr->activeWebView();
                                    activeView->setHtmlFullscreenForTesting(true);
                                    QCoreApplication::processEvents();
                                    check(rootWindow->visibility() == QWindow::FullScreen && tabMgr->activeHtmlFullscreen(),
                                        "RAV-24: tab1 enters HTML5 fullscreen before tab switch");
                                    tabMgr->activateTab(fsTab2);
                                    QCoreApplication::processEvents();
                                    check(tabMgr->activeTabId() == fsTab2
                                            && !tabMgr->activeHtmlFullscreen()
                                            && rootWindow->visibility() == QWindow::Windowed
                                            && !root->property("sidebarCollapsed").toBool(),
                                        "RAV-24: switching active tab exits HTML5 fullscreen and restores window + sidebar");

                                    // 5. Closing a fullscreen tab exits HTML5 fullscreen and restores window cleanly
                                    auto* tab2View = tabMgr->activeWebView();
                                    check(tab2View != nullptr, "RAV-24: tab2 WebView is attached");
                                    if (tab2View) {
                                        tab2View->setHtmlFullscreenForTesting(true);
                                        QCoreApplication::processEvents();
                                        check(rootWindow->visibility() == QWindow::FullScreen && tabMgr->activeHtmlFullscreen(),
                                            "RAV-24: tab2 enters HTML5 fullscreen before close");
                                        tabMgr->closeTab(fsTab2);
                                        QCoreApplication::processEvents();
                                        check(tabMgr->activeTabId() != fsTab2
                                                && tabMgr->tabById(fsTab2) == nullptr
                                                && !tabMgr->activeHtmlFullscreen()
                                                && rootWindow->visibility() == QWindow::Windowed
                                                && !root->property("sidebarCollapsed").toBool(),
                                            "RAV-24: closing a fullscreen tab exits HTML5 fullscreen and restores window cleanly");
                                    }

                                    // 5b. Switching Workspaces while in HTML5 fullscreen exits HTML5 fullscreen and restores window
                                    QString const origSpace = tabMgr->activeWorkspaceId();
                                    QString const fsSpace = tabMgr->createWorkspace(QStringLiteral("Cinema"));
                                    QCoreApplication::processEvents();
                                    activeView = tabMgr->activeWebView();
                                    if (activeView) {
                                        activeView->setHtmlFullscreenForTesting(true);
                                        QCoreApplication::processEvents();
                                        check(rootWindow->visibility() == QWindow::FullScreen && tabMgr->activeHtmlFullscreen(),
                                            "RAV-24: active tab enters HTML5 fullscreen before workspace switch");
                                        tabMgr->switchWorkspace(fsSpace);
                                        QCoreApplication::processEvents();
                                        check(tabMgr->activeWorkspaceId() == fsSpace
                                                && !tabMgr->activeHtmlFullscreen()
                                                && rootWindow->visibility() == QWindow::Windowed
                                                && !root->property("sidebarCollapsed").toBool(),
                                            "RAV-24: switching workspaces exits HTML5 fullscreen and restores window + sidebar");
                                        tabMgr->switchWorkspace(origSpace);
                                        tabMgr->deleteWorkspace(fsSpace);
                                        QCoreApplication::processEvents();
                                    }

                                    // 6. Browser F11 fullscreen toggles cleanly, enables hover-peek, and nests HTML5 fullscreen!
                                    QMetaObject::invokeMethod(root, "toggleBrowserFullscreen");
                                    QCoreApplication::processEvents();
                                    check(rootWindow->visibility() == QWindow::FullScreen
                                            && root->property("browserFullscreen").toBool()
                                            && !tabMgr->activeHtmlFullscreen()
                                            && webCanvas->property("inset").toInt() == 0
                                            && webCanvas->property("cornerRadius").toInt() == 0
                                            && !webCanvas->property("rimVisible").toBool()
                                            && root->property("sidebarCollapsed").toBool()
                                            && !Ravel::RavelConfig::instance()->sidebarCollapsed()
                                            && fsHotZone->isVisible(),
                                        "RAV-24: F11 enters browser fullscreen (inset=0, radius=0, no rim, sidebar auto-hidden into hover-peek without mutating config)");

                                    QMetaObject::invokeMethod(root, "openSidebarPeek", Q_ARG(QVariant, false));
                                    QCoreApplication::processEvents();
                                    check(root->property("sidebarPeeking").toBool(),
                                        "RAV-24: hover-peek works normally inside browser F11 fullscreen");

                                    // Enter HTML5 fullscreen WHILE in F11 -> peek dismissed & suppressed
                                    activeView = tabMgr->activeWebView();
                                    activeView->setHtmlFullscreenForTesting(true);
                                    QCoreApplication::processEvents();
                                    check(rootWindow->visibility() == QWindow::FullScreen
                                            && tabMgr->activeHtmlFullscreen()
                                            && !root->property("sidebarPeeking").toBool()
                                            && !fsHotZone->isVisible(),
                                        "RAV-24: entering HTML5 fullscreen from F11 dismisses & suppresses hover-peek");

                                    // Exiting HTML5 fullscreen via Esc returns to F11 (NOT Windowed!)
                                    QMetaObject::invokeMethod(root, "handleEscapeAction");
                                    QCoreApplication::processEvents();
                                    check(!tabMgr->activeHtmlFullscreen()
                                            && rootWindow->visibility() == QWindow::FullScreen
                                            && root->property("browserFullscreen").toBool()
                                            && root->property("sidebarCollapsed").toBool()
                                            && fsHotZone->isVisible(),
                                        "RAV-24: exiting HTML5 fullscreen entered from F11 stays in F11 with hover-peek re-enabled");

                                    // Pressing F11 again exits browser fullscreen and restores Windowed + docked sidebar
                                    QMetaObject::invokeMethod(root, "toggleBrowserFullscreen");
                                    QCoreApplication::processEvents();
                                    check(!root->property("browserFullscreen").toBool()
                                            && rootWindow->visibility() == QWindow::Windowed
                                            && !root->property("sidebarCollapsed").toBool()
                                            && fsSidebarContainer->isVisible(),
                                        "RAV-24: second F11 exits browser fullscreen and restores Windowed visibility + docked sidebar");

                                    // Regression (RAV-24): on tiling desktops (Hyprland), exiting F11 fullscreen guards
                                    // against an async fullscreen=2 -> fullscreen=1 (Maximized) bounce and strips it back to Windowed!
                                    Ravel::RavelConfig::instance()->setPlatformCapabilitiesForTesting(
                                        /*compositorBlurSupported=*/false, /*offscreen=*/true, /*tilingDesktop=*/true);
                                    QMetaObject::invokeMethod(root, "toggleBrowserFullscreen");
                                    QCoreApplication::processEvents();
                                    check(rootWindow->visibility() == QWindow::FullScreen && root->property("browserFullscreen").toBool(),
                                        "RAV-24: tiling F11 enter promotes window to FullScreen");
                                    QMetaObject::invokeMethod(root, "toggleBrowserFullscreen");
                                    QCoreApplication::processEvents();
                                    // Simulate Hyprland asynchronously sending xdg_toplevel::configure(maximized) after unset_fullscreen
                                    rootWindow->showMaximized();
                                    QCoreApplication::processEvents();
                                    QCoreApplication::processEvents();
                                    check(!root->property("browserFullscreen").toBool()
                                            && rootWindow->visibility() == QWindow::Windowed
                                            && !rootWindow->windowStates().testFlag(Qt::WindowMaximized)
                                            && !rootWindow->windowStates().testFlag(Qt::WindowFullScreen),
                                        "RAV-24: tiling F11 exit strips async Maximized bounce back to normal tiled Windowed state");
                                    Ravel::RavelConfig::instance()->setPlatformCapabilitiesForTesting(
                                        /*compositorBlurSupported=*/false, /*offscreen=*/true, /*tilingDesktop=*/false);

                                    // Pressing F11 while in HTML5 fullscreen exits HTML5 fullscreen cleanly (never stuck!)
                                    activeView->setHtmlFullscreenForTesting(true);
                                    QCoreApplication::processEvents();
                                    QMetaObject::invokeMethod(root, "toggleBrowserFullscreen");
                                    QCoreApplication::processEvents();
                                    check(!tabMgr->activeHtmlFullscreen()
                                            && !root->property("browserFullscreen").toBool()
                                            && rootWindow->visibility() == QWindow::Windowed
                                            && !root->property("sidebarCollapsed").toBool(),
                                        "RAV-24: F11 pressed during HTML5 fullscreen cleanly exits HTML5 fullscreen without getting stuck");

                                    // 7. External compositor exit (Hyprland Super+F -> Windowed) syncs back to exitActiveHtmlFullscreen()
                                    activeView->setHtmlFullscreenForTesting(true);
                                    QCoreApplication::processEvents();
                                    check(rootWindow->visibility() == QWindow::FullScreen && tabMgr->activeHtmlFullscreen(),
                                        "RAV-24: HTML5 fullscreen active before simulated external compositor exit");
                                    rootWindow->setVisibility(QWindow::Windowed);
                                    QCoreApplication::processEvents();
                                    check(!tabMgr->activeHtmlFullscreen()
                                            && !activeView->htmlFullscreen()
                                            && rootWindow->visibility() == QWindow::Windowed
                                            && !root->property("sidebarCollapsed").toBool()
                                            && !fsToast->property("showing").toBool(),
                                        "RAV-24: external compositor un-fullscreen syncs back to exitActiveHtmlFullscreen() and restores chrome");

                                    check(warnings.isEmpty(),
                                        "RAV-24: HTML5 fullscreen and F11 choreography emit 0 QML warnings");
                                }
                            }

                            // 7g. RAV-24 YouTube Cursor & Hover Delivery Regression (NullBee #bug-01a26c89)
                            {
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n[sidebar]\ncollapsed = false\n"));
                                rootWindow->showNormal();
                                QCoreApplication::processEvents();

                                auto* activeView = tabMgr->activeWebView();
                                auto* chromeWindowHover = root->findChild<QObject*>(QStringLiteral("chromeWindowHover"));
                                check(activeView != nullptr && chromeWindowHover != nullptr
                                        && chromeWindowHover->property("enabled").toBool(),
                                    "RAV-24 cursor: activeWebView exists and ChromeHost windowHover is enabled above webCanvas");

                                if (activeView && chromeWindowHover) {
                                    auto sendWindowMove = [&](QPointF const& scenePt) {
                                        QMouseEvent moveEv(
                                            QEvent::MouseMove,
                                            scenePt,
                                            rootWindow->mapToGlobal(scenePt),
                                            Qt::NoButton,
                                            Qt::NoButton,
                                            Qt::NoModifier);
                                        QCoreApplication::sendEvent(rootWindow, &moveEv);
                                        QCoreApplication::processEvents();
                                    };

                                    QPointF const sidebarPt(40.0, rootWindow->height() * 0.5);
                                    QPointF const webPtA(
                                        webCanvas->x() + webCanvas->width() * 0.4,
                                        webCanvas->y() + webCanvas->height() * 0.4);
                                    QPointF const webPtB(
                                        webCanvas->x() + webCanvas->width() * 0.6,
                                        webCanvas->y() + webCanvas->height() * 0.6);

                                    // Park pointer on sidebar first so webView starts unhovered
                                    sendWindowMove(sidebarPt);
                                    check(!activeView->pointerHoveredForTesting()
                                            && activeView->cursor().shape() == Qt::ArrowCursor,
                                        "RAV-24 cursor: webView starts unhovered with ArrowCursor while pointer is on sidebar");

                                    // 1. Background YouTube autohide (StandardCursor::Hidden) while pointer is on sidebar must NOT arm BlankCursor!
                                    activeView->simulatePointerIdleForTesting();
                                    activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Hidden));
                                    check(activeView->cursor().shape() == Qt::ArrowCursor,
                                        "RAV-24 cursor: StandardCursor::Hidden while unhovered does not arm stale BlankCursor");

                                    // 2. Moving pointer from sidebar onto webCanvas WITHOUT clicking MUST reach RavelWebViewItem
                                    //    even with ChromeHost windowHover active at z:20!
                                    int const enterBefore = activeView->hoverEnterCountForTesting();
                                    int const moveBefore = activeView->hoverMoveCountForTesting();
                                    sendWindowMove(webPtA);
                                    sendWindowMove(webPtB);
                                    check(activeView->hoverEnterCountForTesting() > enterBefore
                                            && activeView->hoverMoveCountForTesting() > moveBefore
                                            && activeView->pointerHoveredForTesting()
                                            && activeView->cursor().shape() == Qt::ArrowCursor
                                            && rootWindow->cursor().shape() == Qt::ArrowCursor,
                                        "RAV-24 cursor: hover events reach RavelWebViewItem without clicking while ChromeHost windowHover is active");

                                    // 3. Direct QHoverEvent delivery also reaches RavelWebViewItem cleanly
                                    {
                                        int const movesBeforeHoverEv = activeView->hoverMoveCountForTesting();
                                        QPointF const localPtA = activeView->mapFromScene(webPtA);
                                        QPointF const localPtB = activeView->mapFromScene(webPtB);
                                        QHoverEvent hoverEv(QEvent::HoverMove, localPtA, rootWindow->mapToGlobal(webPtA), localPtB);
                                        QCoreApplication::sendEvent(activeView, &hoverEv);
                                        QCoreApplication::processEvents();
                                        check(activeView->hoverMoveCountForTesting() > movesBeforeHoverEv,
                                            "RAV-24 cursor: direct QHoverEvent::HoverMove is accepted by RavelWebViewItem");
                                    }

                                    // 4. Hidden cursor right after active pointer movement is suppressed (prevents stale pre-JS YouTube flicker/stick)
                                    activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Hidden));
                                    check(activeView->cursor().shape() == Qt::ArrowCursor
                                            && rootWindow->cursor().shape() == Qt::ArrowCursor,
                                        "RAV-24 cursor: StandardCursor::Hidden immediately after pointer movement keeps cursor visible");

                                    // 5. Once pointer is idle over the video, StandardCursor::Hidden hides the cursor cleanly
                                    activeView->simulatePointerIdleForTesting();
                                    activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Hidden));
                                    check(activeView->cursor().shape() == Qt::BlankCursor
                                            && rootWindow->cursor().shape() == Qt::BlankCursor,
                                        "RAV-24 cursor: idle hovered video hides cursor with Qt::BlankCursor");

                                    // 6. Moving the pointer on webCanvas WITHOUT clicking immediately restores ArrowCursor!
                                    sendWindowMove(webPtB);
                                    check(activeView->cursor().shape() == Qt::ArrowCursor
                                            && rootWindow->cursor().shape() == Qt::ArrowCursor,
                                        "RAV-24 cursor: moving pointer on YouTube page without clicking immediately restores Qt::ArrowCursor");

                                    // 7. Leaving webCanvas to sidebar while BlankCursor is active resets webView cursor and never hides on re-entry!
                                    activeView->simulatePointerIdleForTesting();
                                    activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Hidden));
                                    check(activeView->cursor().shape() == Qt::BlankCursor,
                                        "RAV-24 cursor: BlankCursor re-armed when idle before leaving to sidebar");
                                    sendWindowMove(sidebarPt);
                                    check(!activeView->pointerHoveredForTesting()
                                            && activeView->cursor().shape() == Qt::ArrowCursor
                                            && rootWindow->cursor().shape() != Qt::BlankCursor,
                                        "RAV-24 cursor: leaving webCanvas to sidebar resets BlankCursor to ArrowCursor");
                                    sendWindowMove(webPtB);
                                    check(activeView->pointerHoveredForTesting()
                                            && activeView->cursor().shape() == Qt::ArrowCursor
                                            && rootWindow->cursor().shape() == Qt::ArrowCursor,
                                        "RAV-24 cursor: re-entering webCanvas from sidebar without clicking stays visible (ArrowCursor)");

                                    // 8. Switching away from a tab while BlankCursor is active resets cursor cleanly
                                    activeView->simulatePointerIdleForTesting();
                                    activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Hidden));
                                    check(activeView->cursor().shape() == Qt::BlankCursor,
                                        "RAV-24 cursor: BlankCursor active before tab switch");
                                    int const tmpTab = tabMgr->createTab(QStringLiteral("https://blank-reset.example.com"), true);
                                    QCoreApplication::processEvents();
                                    check(activeView->cursor().shape() == Qt::ArrowCursor
                                            && rootWindow->cursor().shape() != Qt::BlankCursor,
                                        "RAV-24 cursor: switching tabs clears BlankCursor on outgoing webView and window");
                                    tabMgr->closeTab(tmpTab);
                                    QCoreApplication::processEvents();

                                    // 9. Extended Ladybird Gfx::StandardCursor mappings work accurately
                                    activeView = tabMgr->activeWebView();
                                    if (activeView) {
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Hand));
                                        bool okMap = (activeView->cursor().shape() == Qt::PointingHandCursor);
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::IBeam));
                                        okMap = okMap && (activeView->cursor().shape() == Qt::IBeamCursor);
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::OpenHand));
                                        okMap = okMap && (activeView->cursor().shape() == Qt::OpenHandCursor);
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::ResizeColumn));
                                        okMap = okMap && (activeView->cursor().shape() == Qt::SplitHCursor);
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::ResizeRow));
                                        okMap = okMap && (activeView->cursor().shape() == Qt::SplitVCursor);
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Progress));
                                        okMap = okMap && (activeView->cursor().shape() == Qt::BusyCursor);
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Help));
                                        okMap = okMap && (activeView->cursor().shape() == Qt::WhatsThisCursor);
                                        activeView->updateCursorFromLadybirdForTesting(static_cast<int>(Gfx::StandardCursor::Arrow));
                                        okMap = okMap && (activeView->cursor().shape() == Qt::ArrowCursor);
                                        check(okMap,
                                            "RAV-24 cursor: all standard Ladybird cursor shapes map to matching Qt cursor shapes");
                                    }
                                    check(warnings.isEmpty(),
                                        "RAV-24 cursor: hover delivery and cursor restoration tests emit 0 QML warnings");
                                }

                                // ---- RAV-29: Multi-Pane Split View (2-3 panes), SplitTabRow & DragGhost Chip Morph ----
                                {
                                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                                    QCoreApplication::processEvents();
                                    auto* curChromeHost = qobject_cast<QQuickItem*>(root->property("chromeHost").value<QObject*>());
                                    auto* curSidebar = curChromeHost
                                        ? qobject_cast<QQuickItem*>(curChromeHost->property("sidebarItem").value<QObject*>())
                                        : nullptr;
                                    auto* curSidebarList = curSidebar
                                        ? curSidebar->findChild<QQuickItem*>(QStringLiteral("sidebarList"))
                                        : nullptr;
                                    auto* curDragGhost = curSidebar
                                        ? curSidebar->findChild<QQuickItem*>(QStringLiteral("dragGhost"))
                                        : nullptr;
                                    auto* curTabList = curSidebarList
                                        ? curSidebarList->findChild<QQuickItem*>(QStringLiteral("tabList"))
                                        : nullptr;

                                    check(curSidebar && curSidebarList && curDragGhost && curTabList,
                                        "RAV-29: Main.qml exposes live sidebar, sidebarList, dragGhost, and tabList");

                                    if (curSidebar && curSidebarList && curDragGhost && curTabList) {
                                        int const spA = tabMgr->createTab(QStringLiteral("https://split-a.example.com"), true);
                                        int const spB = tabMgr->createTab(QStringLiteral("https://split-b.example.com"), false);
                                        int const spC = tabMgr->createTab(QStringLiteral("https://split-c.example.com"), false);
                                        QCoreApplication::processEvents();
                                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                                        QMetaObject::invokeMethod(curTabList, "positionViewAtEnd");
                                        QCoreApplication::processEvents();
                                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                                        QCoreApplication::processEvents();

                                        // 1. Ardia Drag-to-Split dwell morph (DragGhost.chipMode + target outline + drop to split)
                                        QVariant rowAVar;
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                            Q_RETURN_ARG(QVariant, rowAVar), Q_ARG(QVariant, spA));
                                        auto* rowAItem = qobject_cast<QQuickItem*>(rowAVar.value<QObject*>());
                                        check(rowAItem != nullptr, "RAV-29: target Today TabRow exists before drag-to-split");

                                        if (rowAItem) {
                                            // Target center 40% band, right half (relX = 0.70 -> spB joins on right of spA)
                                            QPointF const centerGlobal = rowAItem->mapToGlobal(
                                                QPointF(rowAItem->width() * 0.70, rowAItem->height() * 0.50));
                                            QPointF const topBandGlobal = rowAItem->mapToGlobal(
                                                QPointF(rowAItem->width() * 0.70, rowAItem->height() * 0.12));

                                            QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                                Q_ARG(QVariant, QStringLiteral("row")),
                                                Q_ARG(QVariant, -1),
                                                Q_ARG(QVariant, spB),
                                                Q_ARG(QVariant, false),
                                                Q_ARG(QVariant, false),
                                                Q_ARG(QVariant, QString()),
                                                Q_ARG(QVariant, QStringLiteral("split-b.example.com")),
                                                Q_ARG(QVariant, QString()),
                                                Q_ARG(QVariant, centerGlobal.x()),
                                                Q_ARG(QVariant, centerGlobal.y()));

                                            QElapsedTimer dwellClock;
                                            dwellClock.start();
                                            while (dwellClock.elapsed() < 280) {
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                                QThread::msleep(10);
                                            }

                                            check(curDragGhost->property("chipMode").toBool()
                                                    && std::abs(curDragGhost->width() - 32.0) < 0.5
                                                    && std::abs(curDragGhost->height() - 32.0) < 0.5
                                                    && rowAItem->property("splitDropTargetActive").toBool(),
                                                "RAV-29: 220ms dwell over center 40% of TabRow morphs DragGhost into 32x32 chipMode and outlines target row");

                                            // Leaving center band to top 30% reorder band clears chipMode immediately
                                            QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                Q_ARG(QVariant, topBandGlobal.x()),
                                                Q_ARG(QVariant, topBandGlobal.y()));
                                            QCoreApplication::processEvents();
                                            check(!curDragGhost->property("chipMode").toBool()
                                                    && !rowAItem->property("splitDropTargetActive").toBool(),
                                                "RAV-29: moving into outer 30% reorder band morphs DragGhost back out of chipMode");

                                            // Return to center 40% band, dwell 220ms, and release to merge into 2-pane Split View!
                                            // RAV-53: the top band opened a slot above the row and pushed the row one row
                                            // down, so its center is where the row is drawn now (the slot stays, dimmed).
                                            QPointF const centerNowGlobal = rowAItem->mapToGlobal(
                                                QPointF(rowAItem->width() * 0.70, rowAItem->height() * 0.50));
                                            QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                Q_ARG(QVariant, centerNowGlobal.x()),
                                                Q_ARG(QVariant, centerNowGlobal.y()));
                                            QCoreApplication::processEvents();
                                            QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                Q_ARG(QVariant, centerNowGlobal.x() + 1.0),
                                                Q_ARG(QVariant, centerNowGlobal.y() + 1.0));
                                            dwellClock.restart();
                                            while (dwellClock.elapsed() < 280) {
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                                QThread::msleep(10);
                                            }
                                            check(curDragGhost->property("chipMode").toBool(),
                                                "RAV-29: re-entering center 40% band re-arms DragGhost chipMode");
                                            {
                                                auto* slotItem = curSidebarList->findChild<QQuickItem*>(QStringLiteral("folderDropGapIndicator"));
                                                check(slotItem && slotItem->property("shown").toBool() && slotItem->property("dimmed").toBool()
                                                        && rowAItem->property("splitDropTargetActive").toBool(),
                                                    "RAV-53: over the pushed-down row's middle the slot stays where it is, dimmed, and the row is the split target");
                                            }

                                            QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                                Q_ARG(QVariant, centerNowGlobal.x() + 1.0),
                                                Q_ARG(QVariant, centerNowGlobal.y() + 1.0));
                                            QCoreApplication::processEvents();
                                            QMetaObject::invokeMethod(curTabList, "forceLayout");
                                            QCoreApplication::processEvents();

                                            check(tabMgr->activeTabIsSplit()
                                                    && !curDragGhost->property("chipMode").toBool()
                                                    && tabMgr->activeSplitPanes().size() == 2,
                                                "RAV-29: releasing drag-to-split merges tabs into 2-pane Split View and resets DragGhost");
                                        }

                                        // Helper to search Qt Quick visual tree (QQuickItem::childItems), since Repeater/ListView
                                        // delegates are attached via parentItem() rather than QObject::parent().
                                        std::function<QQuickItem*(QQuickItem*, QString const&)> findVisualItem;
                                        findVisualItem = [&](QQuickItem* node, QString const& objName) -> QQuickItem* {
                                            if (!node)
                                                return nullptr;
                                            if (node->objectName() == objName)
                                                return node;
                                            for (QQuickItem* child : node->childItems()) {
                                                if (auto* hit = findVisualItem(child, objName))
                                                    return hit;
                                            }
                                            return nullptr;
                                        };

                                        // 2. Verify 2-pane WebCanvasFrame geometry: paneX, paneW, exact 6px gutter, cornerRadius=10, zero overlap!
                                        auto* paneA = findVisualItem(webCanvas, QStringLiteral("webCanvasPane_%1").arg(spA));
                                        auto* paneB = findVisualItem(webCanvas, QStringLiteral("webCanvasPane_%1").arg(spB));
                                        auto* div0 = findVisualItem(webCanvas, QStringLiteral("splitDivider_0"));
                                        auto const* tabAEntry = tabMgr->tabById(spA);
                                        auto const* tabBEntry = tabMgr->tabById(spB);
                                        auto* viewA = tabAEntry ? tabAEntry->webView.data() : nullptr;
                                        auto* viewB = tabBEntry ? tabBEntry->webView.data() : nullptr;

                                        check(paneA && paneB && div0 && viewA && viewB,
                                            "RAV-29: 2-pane Split View exposes both webCanvasPanes, live RavelWebViewItems, and splitDivider_0");

                                        if (paneA && paneB && div0 && viewA && viewB) {
                                            qreal const canvasW = webCanvas->width();
                                            qreal const gapAB = paneB->x() - (paneA->x() + paneA->width());
                                            qreal const rightEdgeB = paneB->x() + paneB->width();
                                            check(paneA->isVisible() && paneB->isVisible()
                                                    && std::abs(paneA->x()) < 0.5
                                                    && std::abs(gapAB - 6.0) < 0.5
                                                    && std::abs(rightEdgeB - canvasW) < 0.5
                                                    && paneA->width() > 100.0 && paneB->width() > 100.0
                                                    && std::abs(viewA->cornerRadius() - 10.0) < 0.01
                                                    && std::abs(viewB->cornerRadius() - 10.0) < 0.01,
                                                "RAV-29: 2-pane WebCanvasFrame lays out side-by-side with exact 6px gutter, zero overlap, and 10px cornerRadius on both panes");

                                            // 3. Clicking inactive pane activates it immediately!
                                            check(tabMgr->activeTabId() == spB,
                                                "RAV-29: pane B is active initially after drag-to-split");
                                            QPointF const clickPaneAScene = viewA->mapToScene(QPointF(viewA->width() * 0.5, viewA->height() * 0.5));
                                            QMouseEvent clickA(
                                                QEvent::MouseButtonPress,
                                                QPointF(viewA->width() * 0.5, viewA->height() * 0.5),
                                                rootWindow->mapToGlobal(clickPaneAScene),
                                                Qt::LeftButton,
                                                Qt::LeftButton,
                                                Qt::NoModifier);
                                            QCoreApplication::sendEvent(viewA, &clickA);
                                            QCoreApplication::processEvents();
                                            check(tabMgr->activeTabId() == spA,
                                                "RAV-29: clicking inactive split pane immediately activates that pane");

                                            // 3b. Polish 5: hovering a link in an INACTIVE visible split pane shows hoverPreviewPill inside that pane!
                                            viewB->setPresentationModeForTesting(QStringLiteral("qt-dmabuf"));
                                            viewA->setPresentationModeForTesting(QStringLiteral("qt-dmabuf"));
                                            viewB->setHoveredUrl(QStringLiteral("https://inactive-pane.example.com/docs"));
                                            QCoreApplication::processEvents();
                                            auto* curHoverPill = webCanvas->findChild<QQuickItem*>(QStringLiteral("hoverPreviewPill"));
                                            check(curHoverPill != nullptr
                                                    && curHoverPill->isVisible()
                                                    && tabMgr->activeHoveredUrl() == QStringLiteral("https://inactive-pane.example.com/docs")
                                                    && tabMgr->activeHoveredTabId() == spB
                                                    && curHoverPill->x() >= paneB->x(),
                                                "RAV-29 Polish 5: hovering a link in an inactive visible split pane displays hoverPreviewPill inside that pane");
                                            viewB->setHoveredUrl(QString());
                                            QCoreApplication::processEvents();
                                            check(curHoverPill != nullptr && !curHoverPill->isVisible(),
                                                "RAV-29 Polish 5: clearing inactive split pane hover hides hoverPreviewPill cleanly");

                                            // 4. Verify SplitTabRow rendered in SidebarList with 2 mini-tab pills!
                                            QString const sgId = tabMgr->activeSplitGroupId();
                                            auto* splitRowItem = findVisualItem(curSidebarList, QStringLiteral("splitTabRow_%1").arg(sgId));
                                            auto* miniPillA = splitRowItem
                                                ? findVisualItem(splitRowItem, QStringLiteral("splitMiniTab_%1").arg(spA))
                                                : nullptr;
                                            auto* miniPillB = splitRowItem
                                                ? findVisualItem(splitRowItem, QStringLiteral("splitMiniTab_%1").arg(spB))
                                                : nullptr;
                                            check(splitRowItem != nullptr && miniPillA != nullptr && miniPillB != nullptr,
                                                "RAV-29: SidebarList renders single SplitTabRow with side-by-side mini-tab pills for both panes");

                                            // 5. Extend to 3-pane Split View and verify 3-pane geometry + 2 dividers!
                                            tabMgr->splitTabs(spA, spC);
                                            QCoreApplication::processEvents();
                                            QMetaObject::invokeMethod(curTabList, "forceLayout");
                                            QCoreApplication::processEvents();

                                            auto* paneC = findVisualItem(webCanvas, QStringLiteral("webCanvasPane_%1").arg(spC));
                                            auto* div1 = findVisualItem(webCanvas, QStringLiteral("splitDivider_1"));
                                            auto const* tabCEntry = tabMgr->tabById(spC);
                                            auto* viewC = tabCEntry ? tabCEntry->webView.data() : nullptr;

                                            check(paneC && div1 && viewC,
                                                "RAV-29: 3-pane Split View exposes 3rd pane, live RavelWebViewItem, and splitDivider_1");
                                            if (paneC && div1 && viewC) {
                                                qreal const gap1 = paneB->x() - (paneA->x() + paneA->width());
                                                qreal const gap2 = paneC->x() - (paneB->x() + paneB->width());
                                                qreal const rightEdgeC = paneC->x() + paneC->width();
                                                check(paneA->isVisible() && paneB->isVisible() && paneC->isVisible()
                                                        && std::abs(paneA->x()) < 0.5
                                                        && std::abs(gap1 - 6.0) < 0.5
                                                        && std::abs(gap2 - 6.0) < 0.5
                                                        && std::abs(rightEdgeC - canvasW) < 0.5
                                                        && std::abs(viewC->cornerRadius() - 10.0) < 0.01,
                                                    "RAV-29: 3-pane WebCanvasFrame lays out 3 panes with exact 6px gutters, zero overlap, and 10px rounded corners");

                                                // Custom non-equal ratios preserve exact 6px gutters!
                                                tabMgr->setSplitPaneRatios(sgId, { 0.25, 0.50, 0.25 });
                                                QCoreApplication::processEvents();
                                                qreal const customGap1 = paneB->x() - (paneA->x() + paneA->width());
                                                qreal const customGap2 = paneC->x() - (paneB->x() + paneB->width());
                                                check(paneB->width() > paneA->width() * 1.6
                                                        && std::abs(customGap1 - 6.0) < 0.5
                                                        && std::abs(customGap2 - 6.0) < 0.5,
                                                    "RAV-29: custom split ratios resize panes proportionally while preserving exact 6px gutters");

                                                // 6. HTML5 video fullscreen inside a split pane hides sibling panes & dividers cleanly, then restores Split View on exit!
                                                tabMgr->activateTab(spB);
                                                QCoreApplication::processEvents();
                                                viewB->setHtmlFullscreenForTesting(true);
                                                QCoreApplication::processEvents();
                                                check(tabMgr->activeHtmlFullscreen()
                                                        && paneB->isVisible()
                                                        && !paneA->isVisible()
                                                        && !paneC->isVisible()
                                                        && std::abs(paneB->x()) < 0.5
                                                        && std::abs(paneB->width() - webCanvas->width()) < 0.5
                                                        && std::abs(paneB->height() - webCanvas->height()) < 0.5,
                                                    "RAV-29: HTML5 fullscreen inside a split pane fills full canvas and hides sibling panes cleanly");

                                                tabMgr->exitActiveHtmlFullscreen();
                                                QCoreApplication::processEvents();
                                                check(!tabMgr->activeHtmlFullscreen()
                                                        && paneA->isVisible() && paneB->isVisible() && paneC->isVisible()
                                                        && std::abs(paneB->x() - (paneA->x() + paneA->width()) - 6.0) < 0.5,
                                                    "RAV-29: exiting HTML5 fullscreen restores all 3 split panes and dividers cleanly");
                                            }
                                        }

                                        // Polish 4: stacked row context menu omits no-op "Split View with new tab"
                                        {
                                            int const stPin1 = tabMgr->createTab(QStringLiteral("https://stpin1.example.com"), false);
                                            int const stPin2 = tabMgr->createTab(QStringLiteral("https://stpin2.example.com"), false);
                                            tabMgr->setTabPinned(stPin1, true);
                                            tabMgr->setTabPinned(stPin2, true);
                                            QString const stId = tabMgr->stackTabs(stPin1, stPin2);
                                            QCoreApplication::processEvents();
                                            auto* tabMenu = curSidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu"));
                                            if (!stId.isEmpty() && tabMenu) {
                                                QMetaObject::invokeMethod(curSidebarList, "openTabContextMenu",
                                                    Q_ARG(QVariant, stPin1),
                                                    Q_ARG(QVariant, false),
                                                    Q_ARG(QVariant, QString()),
                                                    Q_ARG(QVariant, 10.0),
                                                    Q_ARG(QVariant, 10.0),
                                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(curSidebarList))));
                                                QCoreApplication::processEvents();
                                                QVariantList const menuItems = tabMenu->property("menuItems").toList();
                                                bool hasSplitNew = false;
                                                for (QVariant const& item : menuItems) {
                                                    if (item.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("split-new"))
                                                        hasSplitNew = true;
                                                }
                                                QMetaObject::invokeMethod(tabMenu, "close");
                                                QCoreApplication::processEvents();
                                                check(!hasSplitNew,
                                                    "RAV-29 Polish 4: stacked tab row context menu omits no-op split-new action");
                                            }
                                            if (!stId.isEmpty())
                                                tabMgr->closeStack(stId);
                                            QCoreApplication::processEvents();
                                        }

                                        // 7. RAV-29 Live-Test Polish: Split View sleeping pane lets awake pane fill 100%,
                                        //    waking sleeping pane re-splits, AND horizontal drag-to-swap inside SplitTabRow!
                                        {
                                            // Drop down to 2-pane split [spA, spB] for clean 100% collapse + swap test
                                            tabMgr->unsplitTab(spC);
                                            tabMgr->activateTab(spA);
                                            QCoreApplication::processEvents();
                                            QString const sg2Id = tabMgr->activeSplitGroupId();
                                            auto* spRow2 = findVisualItem(curSidebarList, QStringLiteral("splitTabRow_%1").arg(sg2Id));
                                            auto* spCapsule = spRow2 ? findVisualItem(spRow2, QStringLiteral("splitCapsule_%1").arg(sg2Id)) : nullptr;
                                            auto* spMiniA = spRow2 ? findVisualItem(spRow2, QStringLiteral("splitMiniTab_%1").arg(spA)) : nullptr;
                                            auto* spMiniB = spRow2 ? findVisualItem(spRow2, QStringLiteral("splitMiniTab_%1").arg(spB)) : nullptr;
                                            check(spRow2 != nullptr && spCapsule != nullptr && spMiniA != nullptr && spMiniB != nullptr,
                                                "RAV-29 Polish: 2-pane SplitTabRow capsule and both mini-tabs exist");

                                            // Verify active SplitTabRow uses lighter translucent frosted fill (zero dark slab, zero dark shadow bleed)
                                            if (spCapsule && spMiniA) {
                                                QColor const capCol = spCapsule->property("color").value<QColor>();
                                                QColor const activeChipCol = spMiniA->property("color").value<QColor>();
                                                auto* splitGlow = findVisualItem(spRow2, QStringLiteral("splitRowActiveGlow"));
                                                bool hasDarkShadowSlab = false;
                                                if (splitGlow) {
                                                    for (auto* ch : splitGlow->childItems()) {
                                                        if (ch->metaObject()->className() == QByteArray("QQuickRectangle"))
                                                            hasDarkShadowSlab = true;
                                                    }
                                                }
                                                check(capCol.red() > 200 && capCol.alphaF() < 0.30
                                                        && activeChipCol.red() > 200 && activeChipCol.alphaF() < 0.30
                                                        && !hasDarkShadowSlab,
                                                    "RAV-32 Polish: active SplitTabRow uses translucent frosted fill with zero dark shadow bleed");
                                            }

                                            // Unloading spB collapses canvas to spA at 100% width while keeping spB paired in SplitTabRow!
                                            tabMgr->unloadTab(spB);
                                            QCoreApplication::processEvents();
                                            auto* paneACollapsed = findVisualItem(webCanvas, QStringLiteral("webCanvasPane_%1").arg(spA));
                                            auto* paneBCollapsed = findVisualItem(webCanvas, QStringLiteral("webCanvasPane_%1").arg(spB));
                                            auto* divCollapsed = findVisualItem(webCanvas, QStringLiteral("splitDivider_0"));
                                            check(paneACollapsed != nullptr && paneACollapsed->isVisible()
                                                    && std::abs(paneACollapsed->width() - webCanvas->width()) < 1.5
                                                    && (!paneBCollapsed || !paneBCollapsed->isVisible())
                                                    && divCollapsed == nullptr
                                                    && !webCanvas->property("isSplitView").toBool()
                                                    && findVisualItem(curSidebarList, QStringLiteral("splitMiniTab_%1").arg(spB)) != nullptr,
                                                "RAV-29 Polish: unloading a split sibling lets awake pane fill 100% width while keeping sleeping pane in SplitTabRow");

                                            // Waking sleeping spB immediately re-splits the canvas!
                                            tabMgr->activateTab(spB);
                                            QCoreApplication::processEvents();
                                            auto* paneARewoken = findVisualItem(webCanvas, QStringLiteral("webCanvasPane_%1").arg(spA));
                                            auto* paneBRewoken = findVisualItem(webCanvas, QStringLiteral("webCanvasPane_%1").arg(spB));
                                            auto* divRewoken = findVisualItem(webCanvas, QStringLiteral("splitDivider_0"));
                                            check(webCanvas->property("isSplitView").toBool()
                                                    && paneARewoken != nullptr && paneARewoken->isVisible()
                                                    && paneBRewoken != nullptr && paneBRewoken->isVisible()
                                                    && divRewoken != nullptr,
                                                "RAV-29 Polish: activating sleeping split pane wakes it and smoothly re-splits the canvas");

                                            // Horizontal drag-to-swap inside SplitTabRow swaps spA and spB order!
                                            auto const* sgBeforeSwap = tabMgr->splitGroupById(sg2Id);
                                            QVector<int> const orderBefore = sgBeforeSwap ? sgBeforeSwap->paneTabIds : QVector<int>();
                                            // Flush Qt Quick Row layout polish synchronously so splitMiniTab positions reflect 2-pane widths
                                            (void)rootWindow->grabWindow();
                                            QCoreApplication::processEvents();
                                            spRow2 = findVisualItem(curSidebarList, QStringLiteral("splitTabRow_%1").arg(sg2Id));
                                            spMiniA = spRow2 ? findVisualItem(spRow2, QStringLiteral("splitMiniTab_%1").arg(orderBefore.value(0, -1))) : nullptr;
                                            spMiniB = spRow2 ? findVisualItem(spRow2, QStringLiteral("splitMiniTab_%1").arg(orderBefore.value(1, -1))) : nullptr;
                                            if (spMiniA && spMiniB && orderBefore.size() == 2) {
                                                QPointF const startPt = spMiniA->mapToScene(QPointF(spMiniA->width() * 0.4, spMiniA->height() * 0.5));
                                                QPointF const endPt = spMiniB->mapToScene(QPointF(spMiniB->width() * 0.6, spMiniB->height() * 0.5));
                                                QMouseEvent pEv(QEvent::MouseButtonPress, startPt, rootWindow->mapToGlobal(startPt), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent mEv1(QEvent::MouseMove, (startPt + endPt) * 0.5, rootWindow->mapToGlobal((startPt + endPt) * 0.5), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent mEv2(QEvent::MouseMove, endPt, rootWindow->mapToGlobal(endPt), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent rEv(QEvent::MouseButtonRelease, endPt, rootWindow->mapToGlobal(endPt), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &pEv);
                                                QCoreApplication::sendEvent(rootWindow, &mEv1);
                                                QCoreApplication::sendEvent(rootWindow, &mEv2);
                                                QCoreApplication::processEvents();
                                                bool const intraDragActive = spRow2->property("intraDragPaneIndex").toInt() == 0
                                                    && spRow2->property("intraDragTargetIndex").toInt() == 1;
                                                QCoreApplication::sendEvent(rootWindow, &rEv);
                                                QCoreApplication::processEvents();
                                                auto const* sgAfterSwap = tabMgr->splitGroupById(sg2Id);
                                                check(intraDragActive
                                                        && sgAfterSwap != nullptr
                                                        && sgAfterSwap->paneTabIds.size() == 2
                                                        && sgAfterSwap->paneTabIds.at(0) == orderBefore.at(1)
                                                        && sgAfterSwap->paneTabIds.at(1) == orderBefore.at(0),
                                                    "RAV-29 Polish: horizontal drag inside SplitTabRow cleanly swaps pane order");
                                                // Park cursor back on canvas so subsequent sidebar hover tests start cleanly unhovered
                                                QPointF const parkAfterSwap(rootWindow->width() * 0.75, rootWindow->height() * 0.5);
                                                QMouseEvent parkEv(QEvent::MouseMove, parkAfterSwap, rootWindow->mapToGlobal(parkAfterSwap), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &parkEv);
                                                QCoreApplication::processEvents();
                                            }
                                            tabMgr->closeTab(spC);
                                            QCoreApplication::processEvents();
                                        }

                                        // Clean up test split group
                                        if (tabMgr->activeTabIsSplit())
                                            tabMgr->closeSplitGroup(tabMgr->activeSplitGroupId());
                                        QCoreApplication::processEvents();
                                        check(warnings.isEmpty(),
                                            "RAV-29: Multi-Pane Split View, SplitTabRow, and DragGhost chipMode emit 0 QML warnings");
                                    }
                                }
                            }

                            // 7i. RAV-32: Ardia Folder Halo, Indented Child Pill, Drag Displacement, Gliding Hover,
                            //     Hover-Only Unload-then-Close (– -> ×), and Fluid Fullscreen Enter/Exit Animation
                            {
                                Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                    QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n[sidebar]\ncollapsed = false\n[tabs]\nclose_button_behavior = \"unload-then-close\"\nshow_close_on_active = false\n"));
                                rootWindow->showNormal();
                                QCoreApplication::processEvents();

                                auto* curSidebar = root->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                                auto* curSidebarList = root->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                                auto* folderHalo = curSidebarList
                                    ? curSidebarList->findChild<QQuickItem*>(QStringLiteral("folderHoverHalo"))
                                    : nullptr;
                                auto* dropGap = curSidebarList
                                    ? curSidebarList->findChild<QQuickItem*>(QStringLiteral("folderDropGapIndicator"))
                                    : nullptr;
                                auto* folderLeaveTimer = curSidebarList
                                    ? curSidebarList->findChild<QObject*>(QStringLiteral("folderHaloLeaveTimer"))
                                    : nullptr;
                                check(curSidebar != nullptr && curSidebarList != nullptr
                                        && folderHalo != nullptr && dropGap != nullptr && folderLeaveTimer != nullptr,
                                    "RAV-32: folderHoverHalo, folderDropGapIndicator, and sticky folderHaloLeaveTimer exist in SidebarList");

                                if (curSidebar && curSidebarList && folderHalo && dropGap && folderLeaveTimer) {
                                    // Switch to a clean workspace so all test rows sit at the top of ListView with zero scroll offset.
                                    QString const prevWsId = tabMgr->activeWorkspaceId();
                                    QString const craftWsId = tabMgr->createWorkspace(QStringLiteral("Craft"));
                                    tabMgr->switchWorkspace(craftWsId);
                                    QCoreApplication::processEvents();

                                    // 1. Folder hover halo & indented child pill geometry
                                    QString const aiGrpId = tabMgr->createGroup(QStringLiteral("AI"), false);
                                    int const childA = tabMgr->createTabInGroup(aiGrpId, QStringLiteral("https://claude.example.com"), false);
                                    int const childB = tabMgr->createTabInGroup(aiGrpId, QStringLiteral("https://chatgpt.example.com"), false);
                                    int const outsideTab = tabMgr->createTab(QStringLiteral("https://namecheap.example.com"), true);
                                    QCoreApplication::processEvents();
                                    auto* curTabList = curSidebarList->findChild<QQuickItem*>(QStringLiteral("tabList"));
                                    if (curTabList)
                                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                                    QCoreApplication::processEvents();

                                    QVariant grpItemVar, childAItemVar, childBItemVar, outsideItemVar;
                                    QMetaObject::invokeMethod(curSidebarList, "rowItemForGroup",
                                        Q_RETURN_ARG(QVariant, grpItemVar), Q_ARG(QVariant, aiGrpId));
                                    QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                        Q_RETURN_ARG(QVariant, childAItemVar), Q_ARG(QVariant, childA));
                                    QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                        Q_RETURN_ARG(QVariant, childBItemVar), Q_ARG(QVariant, childB));
                                    QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                        Q_RETURN_ARG(QVariant, outsideItemVar), Q_ARG(QVariant, outsideTab));
                                    auto* grpRow = qobject_cast<QQuickItem*>(grpItemVar.value<QObject*>());
                                    auto* childARow = qobject_cast<QQuickItem*>(childAItemVar.value<QObject*>());
                                    auto* childBRow = qobject_cast<QQuickItem*>(childBItemVar.value<QObject*>());
                                    auto* outsideRow = qobject_cast<QQuickItem*>(outsideItemVar.value<QObject*>());
                                    check(grpRow && childARow && childBRow && outsideRow,
                                        "RAV-32: folder header, child rows, and outside row delegates are materialized");

                                    if (grpRow && childARow && childBRow && outsideRow) {
                                        // Indented child pill stays inset inside folder halo; top-level pill stays full width
                                        qreal const childPillX = childARow->property("pillX").toReal();
                                        qreal const childPillW = childARow->property("pillWidth").toReal();
                                        qreal const topPillX = outsideRow->property("pillX").toReal();
                                        qreal const topPillW = outsideRow->property("pillWidth").toReal();
                                        check(childPillX >= 14.0 && childPillW <= childARow->width() - 19.0
                                                && std::abs(topPillX) < 0.5 && std::abs(topPillW - outsideRow->width()) < 0.5,
                                            "RAV-32: folder child pill is indented (left >= 14px, right inset) while top-level row stays full width");

                                        // Hovering childA activates whole-folder halo spanning header..childB and indents per-row hover wake pill
                                        int const childAIdx = curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel"))
                                            ? static_cast<Ravel::SidebarListModel*>(curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")))->rowIndexForTab(childA)
                                            : -1;
                                        int const childBIdx = curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel"))
                                            ? static_cast<Ravel::SidebarListModel*>(curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")))->rowIndexForTab(childB)
                                            : -1;
                                        int const outsideIdx = curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel"))
                                            ? static_cast<Ravel::SidebarListModel*>(curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")))->rowIndexForTab(outsideTab)
                                            : -1;
                                        auto* childAHoverPill = childARow->findChild<QQuickItem*>(QStringLiteral("tabRowHoverPill"));
                                        auto* childBHoverPill = childBRow->findChild<QQuickItem*>(QStringLiteral("tabRowHoverPill"));
                                        auto* outsideHoverPill = outsideRow->findChild<QQuickItem*>(QStringLiteral("tabRowHoverPill"));
                                        childARow->setProperty("forceHoverForTesting", true);
                                        QMetaObject::invokeMethod(curSidebarList, "setRowHovered",
                                            Q_ARG(QVariant, childARow->property("rowKey")),
                                            Q_ARG(QVariant, childAIdx),
                                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(childARow))),
                                            Q_ARG(QVariant, true));
                                        QCoreApplication::processEvents();
                                        check(curSidebarList->property("hoveredGroupId").toString() == aiGrpId
                                                && folderHalo->opacity() > 0.9
                                                && folderHalo->y() <= grpRow->y()
                                                && (folderHalo->y() + folderHalo->height()) >= (childBRow->y() + childBRow->height())
                                                && childAHoverPill != nullptr && childBHoverPill != nullptr && outsideHoverPill != nullptr
                                                && childAHoverPill->opacity() > 0.9
                                                && std::abs(childAHoverPill->x() - childPillX) < 0.5
                                                && std::abs(childAHoverPill->width() - childPillW) < 0.5,
                                            "RAV-32: hovering folder child lights unified folderHoverHalo and indented per-row hoverWakePill");
                                        childARow->setProperty("forceHoverForTesting", false);

                                        // Moving hover out to top-level outsideTab clears folder halo cleanly
                                        QMetaObject::invokeMethod(curSidebarList, "setRowHovered",
                                            Q_ARG(QVariant, outsideRow->property("rowKey")),
                                            Q_ARG(QVariant, outsideIdx),
                                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(outsideRow))),
                                            Q_ARG(QVariant, true));
                                        QCoreApplication::processEvents();
                                        check(curSidebarList->property("hoveredGroupId").toString().isEmpty()
                                                && folderHalo->opacity() < 0.05
                                                && std::abs(outsideHoverPill->x()) < 0.5
                                                && std::abs(outsideHoverPill->width() - outsideRow->width()) < 0.5,
                                            "RAV-32: moving hover to top-level tab clears folder halo and keeps top-level hoverWakePill full width");

                                        QMetaObject::invokeMethod(curSidebarList, "clearRowHover");
                                        QCoreApplication::processEvents();
                                        check(curSidebarList->property("hoveredRowKey").toString().isEmpty()
                                                && curSidebarList->property("hoveredGroupId").toString().isEmpty(),
                                            "RAV-32: leaving SidebarList cleanly resets hoveredRowKey and hoveredGroupId");

                                        // 1b. Ardia 50ms-in / 200ms-out multi-row hover wake trail + zero folder-halo flash across row gaps!
                                        {
                                            Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                                QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"full\"\n[sidebar]\ncollapsed = false\n[tabs]\nclose_button_behavior = \"unload-then-close\"\nshow_close_on_active = false\n"));
                                            QCoreApplication::processEvents();

                                            check(childAHoverPill->property("fadeInDuration").toInt() == 50
                                                    && childAHoverPill->property("fadeOutDuration").toInt() == 200,
                                                "RAV-32: per-row hoverWakePill uses Ardia 50ms-in / 200ms-out timings in full motion mode");

                                            // Sweep childA -> leave childA -> enter childB:
                                            // 1) childA enters (fades in to ~1.0 over 50ms)
                                            childARow->setProperty("forceHoverForTesting", true);
                                            QMetaObject::invokeMethod(curSidebarList, "setRowHovered",
                                                Q_ARG(QVariant, childARow->property("rowKey")),
                                                Q_ARG(QVariant, childAIdx),
                                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(childARow))),
                                                Q_ARG(QVariant, true));
                                            QElapsedTimer wakeTimer;
                                            wakeTimer.start();
                                            while (wakeTimer.elapsed() < 75) {
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                QThread::msleep(10);
                                            }
                                            qreal const childAPeakOpacity = childAHoverPill->opacity();

                                            // 2) Leave childA into the 3px inter-row gap -> folderHalo stays sticky (zero flash!)
                                            childARow->setProperty("forceHoverForTesting", false);
                                            QMetaObject::invokeMethod(curSidebarList, "setRowHovered",
                                                Q_ARG(QVariant, childARow->property("rowKey")),
                                                Q_ARG(QVariant, childAIdx),
                                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(childARow))),
                                                Q_ARG(QVariant, false));
                                            QThread::msleep(20);
                                            QCoreApplication::processEvents();
                                            bool const stickyAcrossGap = folderLeaveTimer->property("running").toBool()
                                                && curSidebarList->property("hoveredGroupId").toString() == aiGrpId
                                                && folderHalo->opacity() > 0.9;

                                            // Verify continuous folder bounding span hit-test bridges the gap between childA and childB
                                            QVariant gapHitVar;
                                            qreal const interRowGapY = childARow->y() + childARow->height() + 1.5;
                                            QMetaObject::invokeMethod(curSidebarList, "expandedGroupIdAtContentY",
                                                Q_RETURN_ARG(QVariant, gapHitVar), Q_ARG(QVariant, interRowGapY));
                                            check(stickyAcrossGap && gapHitVar.toString() == aiGrpId,
                                                "RAV-32: expanded folder hover halo stays sticky across inter-row gaps with zero flash");

                                            // 3) Enter childB right after leaving childA -> cancels leave timer AND both rows glow simultaneously (Ardia wake trail!)
                                            childBRow->setProperty("forceHoverForTesting", true);
                                            QMetaObject::invokeMethod(curSidebarList, "setRowHovered",
                                                Q_ARG(QVariant, childBRow->property("rowKey")),
                                                Q_ARG(QVariant, childBIdx),
                                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(childBRow))),
                                                Q_ARG(QVariant, true));
                                            wakeTimer.restart();
                                            while (wakeTimer.elapsed() < 60) {
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                QThread::msleep(10);
                                            }
                                            qreal const childATrailingOpacity = childAHoverPill->opacity();
                                            qreal const childBEnteredOpacity = childBHoverPill->opacity();
                                            check(!folderLeaveTimer->property("running").toBool()
                                                    && curSidebarList->property("hoveredGroupId").toString() == aiGrpId
                                                    && childAPeakOpacity > 0.9
                                                    && childBEnteredOpacity > 0.7
                                                    && childATrailingOpacity > 0.05 && childATrailingOpacity < 0.99,
                                                "RAV-32: Ardia hover wake trail keeps previous row fading out (200ms) while next row fades in (50ms) and cancels folder leave timer");

                                            childBRow->setProperty("forceHoverForTesting", false);
                                            QMetaObject::invokeMethod(curSidebarList, "clearRowHover");
                                            QCoreApplication::processEvents();
                                            check(curSidebarList->property("hoveredRowKey").toString().isEmpty()
                                                    && curSidebarList->property("hoveredGroupId").toString().isEmpty(),
                                                "RAV-32: leaving SidebarList clears hoveredRowKey and hoveredGroupId immediately");

                                            // Polish 2: motion.mode = "reduced" collapses durations to 0ms (reducedMotion == true)
                                            Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                                QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"reduced\"\n[sidebar]\ncollapsed = false\n[tabs]\nclose_button_behavior = \"unload-then-close\"\nshow_close_on_active = false\n"));
                                            QCoreApplication::processEvents();
                                            check(childAHoverPill->property("fadeInDuration").toInt() == 0
                                                    && childAHoverPill->property("fadeOutDuration").toInt() == 0,
                                                "RAV-32 Polish 2: motion.mode='reduced' collapses Motion.scale to 0 (0ms durations)");
                                            QMetaObject::invokeMethod(curSidebarList, "clearRowHover");

                                            // Restore motion=off for synchronous drag/click checks below
                                            Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                                QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n[sidebar]\ncollapsed = false\n[tabs]\nclose_button_behavior = \"unload-then-close\"\nshow_close_on_active = false\n"));
                                            QCoreApplication::processEvents();
                                        }

                                        // 2a. Polish 1: Folder header top-edge reorder zone (~top 24%) does NOT trigger folder-drop highlight
                                        // and drops outsideTab cleanly ABOVE the folder (still ungrouped)!
                                        QPointF const grpTopEdgeGlobal = grpRow->mapToGlobal(QPointF(grpRow->width() * 0.5, 2.0));
                                        QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                            Q_ARG(QVariant, QStringLiteral("row")),
                                            Q_ARG(QVariant, -1),
                                            Q_ARG(QVariant, outsideTab),
                                            Q_ARG(QVariant, false),
                                            Q_ARG(QVariant, false),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, QStringLiteral("Namecheap")),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, grpTopEdgeGlobal.x()),
                                            Q_ARG(QVariant, grpTopEdgeGlobal.y()));
                                        QCoreApplication::processEvents();
                                        check(curSidebarList->property("dragTargetFolderId").toString().isEmpty()
                                                && !folderHalo->property("isDragTarget").toBool(),
                                            "RAV-32 Polish 1: top-edge (~24%) of folder header stays a reorder zone without triggering folder drop halo");
                                        QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                            Q_ARG(QVariant, grpTopEdgeGlobal.x()),
                                            Q_ARG(QVariant, grpTopEdgeGlobal.y()));
                                        QCoreApplication::processEvents();
                                        check(tabMgr->tabById(outsideTab) != nullptr
                                                && tabMgr->tabById(outsideTab)->groupId.isEmpty(),
                                            "RAV-32 Polish 1: releasing on folder header top edge reorders above folder instead of trapping tab inside");

                                        // Re-fetch grpRow / child rows after top-edge reorder above folder
                                        if (curTabList)
                                            QMetaObject::invokeMethod(curTabList, "forceLayout");
                                        QCoreApplication::processEvents();
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForGroup",
                                            Q_RETURN_ARG(QVariant, grpItemVar), Q_ARG(QVariant, aiGrpId));
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                            Q_RETURN_ARG(QVariant, childAItemVar), Q_ARG(QVariant, childA));
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                            Q_RETURN_ARG(QVariant, childBItemVar), Q_ARG(QVariant, childB));
                                        grpRow = qobject_cast<QQuickItem*>(grpItemVar.value<QObject*>());
                                        childARow = qobject_cast<QQuickItem*>(childAItemVar.value<QObject*>());
                                        childBRow = qobject_cast<QQuickItem*>(childBItemVar.value<QObject*>());

                                        // 2b. Drag-into-folder container highlight, live child displacement, AND full Y-sweep
                                        //     stability check across header, children, inter-row gaps, and bottom drop slot (zero dead zone / zero flicker!)
                                        QPointF const grpGlobal = grpRow->mapToGlobal(QPointF(grpRow->width() * 0.5, grpRow->height() * 0.5));
                                        QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                            Q_ARG(QVariant, QStringLiteral("row")),
                                            Q_ARG(QVariant, -1),
                                            Q_ARG(QVariant, outsideTab),
                                            Q_ARG(QVariant, false),
                                            Q_ARG(QVariant, false),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, QStringLiteral("Namecheap")),
                                            Q_ARG(QVariant, QString()),
                                            Q_ARG(QVariant, grpGlobal.x()),
                                            Q_ARG(QVariant, grpGlobal.y()));
                                        QCoreApplication::processEvents();
                                        check(curSidebarList->property("dragTargetFolderId").toString() == aiGrpId
                                                && folderHalo->property("isDragTarget").toBool()
                                                && dropGap->property("activeGap").toBool()
                                                && childARow->property("dragDisplacementY").toReal() >= 30.0
                                                && childBRow->property("dragDisplacementY").toReal() >= 30.0,
                                            "RAV-32: dragging tab over expanded folder highlights container halo, opens indented drop gap, and displaces children down");

                                        // Sweep smoothly in 2px steps from header body (30% down) all the way through
                                        // childA, inter-row gaps, childB, and the opened bottom drop slot!
                                        {
                                            qreal const sweepStartY = grpRow->y() + grpRow->height() * 0.30;
                                            qreal const sweepEndY = childBRow->y() + childBRow->height() + 34.0;
                                            int sweepSteps = 0;
                                            int droppedSteps = 0;
                                            for (qreal sy = sweepStartY; sy <= sweepEndY; sy += 2.0) {
                                                QPointF const ptGlobal = curSidebarList->mapToGlobal(QPointF(curSidebarList->width() * 0.5, sy));
                                                QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                    Q_ARG(QVariant, ptGlobal.x()),
                                                    Q_ARG(QVariant, ptGlobal.y()));
                                                QCoreApplication::processEvents();
                                                ++sweepSteps;
                                                if (curSidebarList->property("dragTargetFolderId").toString() != aiGrpId)
                                                    ++droppedSteps;
                                            }
                                            check(sweepSteps >= 40 && droppedSteps == 0,
                                                "RAV-32 Polish: sweeping dragged tab across full expanded folder span + gaps + bottom slot has ZERO dead-zone drops or flicker");
                                        }

                                        // Verify active TabRow pill uses lighter frosted glass fill with ZERO dark grounding shadow bleed.
                                        // RAV-53 item 1: the active fill is SidebarList's shared pill, drawn under the active row.
                                        {
                                            auto* sharedPill = curSidebarList->findChild<QQuickItem*>(QStringLiteral("sidebarActivePill"));
                                            auto* activePillSurface = sharedPill ? sharedPill->findChild<QQuickItem*>(QStringLiteral("sidebarActivePillFill")) : nullptr;
                                            auto* activeGlow = sharedPill ? sharedPill->findChild<QQuickItem*>(QStringLiteral("tabRowActiveGlow")) : nullptr;
                                            bool hasDarkShadowRect = false;
                                            if (activeGlow) {
                                                for (auto* ch : activeGlow->childItems()) {
                                                    if (ch->metaObject()->className() == QByteArray("QQuickRectangle"))
                                                        hasDarkShadowRect = true;
                                                }
                                            }
                                            QColor const pillCol = activePillSurface ? activePillSurface->property("color").value<QColor>() : QColor();
                                            check(activePillSurface != nullptr
                                                    && pillCol.red() > 220 && pillCol.green() > 220 && pillCol.blue() > 220
                                                    && pillCol.alphaF() >= 0.08 && pillCol.alphaF() <= 0.25
                                                    && !hasDarkShadowRect,
                                                "RAV-32 Polish: active TabRow uses lighter translucent frosted fill with zero dark shadow bleed");
                                            // ...and the shared pill sits under the active row, fully shown, once any
                                            // glide or fade has finished.
                                            if (sharedPill) {
                                                QElapsedTimer settle;
                                                settle.start();
                                                while (settle.elapsed() < 800
                                                    && (sharedPill->property("glideRunning").toBool() || sharedPill->property("fadeRunning").toBool()))
                                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                            }
                                            // Matched by tab id: the ListView may have rebuilt the delegate since
                                            // outsideRow was fetched.
                                            auto* pillRow = sharedPill ? qobject_cast<QQuickItem*>(sharedPill->property("target").value<QObject*>()) : nullptr;
                                            int const pillTab = pillRow ? pillRow->property("tabId").toInt() : -1;
                                            qreal const rowY = pillRow ? pillRow->y() + pillRow->property("shiftY").toReal() : -1.0;
                                            bool const pillOk = pillRow && pillTab == tabMgr->activeTabId()
                                                && sharedPill->opacity() > 0.99 && std::abs(sharedPill->y() - rowY) < 0.5;
                                            if (!pillOk)
                                                std::cerr << "  shared pill: target tab " << pillTab << ", active tab " << tabMgr->activeTabId()
                                                          << ", opacity " << (sharedPill ? sharedPill->opacity() : -1.0)
                                                          << ", y " << (sharedPill ? sharedPill->y() : -1.0) << ", row y " << rowY << "\n";
                                            check(pillOk, "RAV-53 item 1: the shared active pill sits under the active row (target, y, fully shown)");
                                        }

                                        QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                            Q_ARG(QVariant, grpGlobal.x()),
                                            Q_ARG(QVariant, grpGlobal.y()));
                                        QCoreApplication::processEvents();
                                        if (curTabList)
                                            QMetaObject::invokeMethod(curTabList, "forceLayout");
                                        QCoreApplication::processEvents();

                                        // Re-fetch delegates after model reorder inside ListView
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                            Q_RETURN_ARG(QVariant, childAItemVar), Q_ARG(QVariant, childA));
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                            Q_RETURN_ARG(QVariant, outsideItemVar), Q_ARG(QVariant, outsideTab));
                                        childARow = qobject_cast<QQuickItem*>(childAItemVar.value<QObject*>());
                                        outsideRow = qobject_cast<QQuickItem*>(outsideItemVar.value<QObject*>());

                                        check(tabMgr->tabById(outsideTab) != nullptr
                                                && tabMgr->tabById(outsideTab)->groupId == aiGrpId
                                                && curSidebarList->property("dragTargetFolderId").toString().isEmpty()
                                                && childARow != nullptr && outsideRow != nullptr
                                                && std::abs(childARow->property("dragDisplacementY").toReal()) < 0.5,
                                            "RAV-32: dropping on expanded folder moves tab into folder and resets child displacement cleanly");

                                        // RAV-53 (Erik): an open folder's header shows no hover fill; a closed
                                        // one keeps it. Motion is off here, so the fill's fade is instant.
                                        {
                                            auto groupRowItem = [&]() -> QQuickItem* {
                                                if (curTabList)
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                QCoreApplication::processEvents();
                                                QVariant v;
                                                QMetaObject::invokeMethod(curSidebarList, "rowItemForGroup",
                                                    Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, aiGrpId));
                                                return qobject_cast<QQuickItem*>(v.value<QObject*>());
                                            };
                                            auto headerFill = [&](bool expanded) -> qreal {
                                                tabMgr->setGroupExpanded(aiGrpId, expanded);
                                                QCoreApplication::processEvents();
                                                QQuickItem* hdr = groupRowItem();
                                                QQuickItem* fill = hdr ? hdr->findChild<QQuickItem*>(QStringLiteral("groupRowHoverPill")) : nullptr;
                                                if (!hdr || !fill || hdr->property("isExpanded").toBool() != expanded)
                                                    return -1.0;
                                                hdr->setProperty("forceHoverForTesting", true);
                                                QCoreApplication::processEvents();
                                                qreal const o = fill->isVisible() ? fill->opacity() : 0.0;
                                                hdr->setProperty("forceHoverForTesting", false);
                                                QCoreApplication::processEvents();
                                                return o;
                                            };
                                            qreal const openFill = headerFill(true);
                                            qreal const closedFill = headerFill(false);
                                            tabMgr->setGroupExpanded(aiGrpId, true);
                                            QCoreApplication::processEvents();
                                            if (openFill < 0.0 || openFill > 0.05 || closedFill < 0.9)
                                                std::cerr << "  folder header fill: open " << openFill << ", closed " << closedFill << "\n";
                                            check(openFill >= 0.0 && openFill < 0.05,
                                                "RAV-53: hovering an open folder's header shows no hover fill");
                                            check(closedFill > 0.9,
                                                "RAV-53: hovering a closed folder's header shows its hover fill");
                                        }

                                        // RAV-53 (Erik): a loose tab drags like a folder tab. Over the lower half
                                        // of the first loose tab, a slot opens below it and the rows under the
                                        // slot slide one row down; the rows above stay put. The drop lands in
                                        // the slot and every row's offset goes back to 0.
                                        {
                                            auto* listModel = static_cast<Ravel::SidebarListModel*>(
                                                curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                                            int const l1 = tabMgr->createTab(QStringLiteral("https://loose-one.example.com"), false);
                                            int const l2 = tabMgr->createTab(QStringLiteral("https://loose-two.example.com"), false);
                                            int const l3 = tabMgr->createTab(QStringLiteral("https://loose-three.example.com"), false);
                                            QCoreApplication::processEvents();
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                            QCoreApplication::processEvents();
                                            auto rowFor = [&](int tid) -> QQuickItem* {
                                                QVariant v;
                                                QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                                    Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                                                return qobject_cast<QQuickItem*>(v.value<QObject*>());
                                            };
                                            QQuickItem* r1 = rowFor(l1);
                                            QQuickItem* r2 = rowFor(l2);
                                            QQuickItem* r3 = rowFor(l3);
                                            int const i1 = listModel ? listModel->rowIndexForTab(l1) : -1;
                                            int const i2 = listModel ? listModel->rowIndexForTab(l2) : -1;
                                            int const i3 = listModel ? listModel->rowIndexForTab(l3) : -1;
                                            // Sorted by place in the list: the slot opens below the topmost one,
                                            // and the bottom one is dragged into it.
                                            struct LooseRow { int idx; int tid; QQuickItem* row; };
                                            std::vector<LooseRow> rows { { i1, l1, r1 }, { i2, l2, r2 }, { i3, l3, r3 } };
                                            std::sort(rows.begin(), rows.end(), [](LooseRow const& a, LooseRow const& b) { return a.idx < b.idx; });
                                            bool const ready = listModel && r1 && r2 && r3 && rows[0].idx >= 0
                                                && rows[1].idx == rows[0].idx + 1 && rows[2].idx == rows[1].idx + 1;
                                            check(ready, "RAV-53: three loose tabs sit next to each other in the list");
                                            if (ready) {
                                                LooseRow const top = rows[0], mid = rows[1], bottom = rows[2];
                                                QPointF const from = bottom.row->mapToGlobal(QPointF(bottom.row->width() * 0.5, bottom.row->height() * 0.5));
                                                QPointF const over = top.row->mapToGlobal(QPointF(top.row->width() * 0.5, top.row->height() * 0.82));
                                                QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                                    Q_ARG(QVariant, QStringLiteral("row")),
                                                    Q_ARG(QVariant, -1),
                                                    Q_ARG(QVariant, bottom.tid),
                                                    Q_ARG(QVariant, false),
                                                    Q_ARG(QVariant, false),
                                                    Q_ARG(QVariant, QString()),
                                                    Q_ARG(QVariant, QStringLiteral("Loose three")),
                                                    Q_ARG(QVariant, QString()),
                                                    Q_ARG(QVariant, from.x()),
                                                    Q_ARG(QVariant, from.y()));
                                                QCoreApplication::processEvents();
                                                QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                    Q_ARG(QVariant, over.x()), Q_ARG(QVariant, over.y()));
                                                QCoreApplication::processEvents();
                                                qreal const rowStep = mid.row->y() - top.row->y();
                                                qreal const topShift = top.row->property("dragDisplacementY").toReal();
                                                qreal const midShift = mid.row->property("dragDisplacementY").toReal();
                                                int const slot = curSidebarList->property("dragFolderInsertIndex").toInt();
                                                bool const slotOpen = curSidebarList->property("looseDropSlot").toBool()
                                                    && dropGap->property("activeGap").toBool() && dropGap->property("loose").toBool()
                                                    && slot == mid.idx;
                                                if (!slotOpen || midShift < rowStep - 3.0 || std::abs(topShift) > 3.0)
                                                    std::cerr << "  loose slot: index " << slot << " (want " << mid.idx << "), loose "
                                                              << curSidebarList->property("looseDropSlot").toBool() << ", gap "
                                                              << dropGap->property("activeGap").toBool() << ", shift above " << topShift
                                                              << ", below " << midShift << " (row step " << rowStep << ")\n";
                                                check(slotOpen, "RAV-53: dragging a loose tab over the lower half of another opens a slot below it, no insertion line");
                                                check(midShift >= rowStep - 3.0 && std::abs(topShift) <= 3.0,
                                                    "RAV-53: the loose rows below the slot slide down one row; the row above it stays put");
                                                QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                                    Q_ARG(QVariant, over.x()), Q_ARG(QVariant, over.y()));
                                                QCoreApplication::processEvents();
                                                if (curTabList)
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                QCoreApplication::processEvents();
                                                QQuickItem* midAfter = rowFor(mid.tid);
                                                bool const landed = listModel->rowIndexForTab(bottom.tid) == listModel->rowIndexForTab(top.tid) + 1
                                                    && listModel->rowIndexForTab(mid.tid) == listModel->rowIndexForTab(bottom.tid) + 1
                                                    && !curSidebarList->property("looseDropSlot").toBool()
                                                    && midAfter && std::abs(midAfter->property("dragDisplacementY").toReal()) < 0.5;
                                                check(landed, "RAV-53: the dropped loose tab lands in the slot and the rows' offsets go back to 0");
                                            }
                                            tabMgr->closeTab(l1);
                                            tabMgr->closeTab(l2);
                                            tabMgr->closeTab(l3);
                                            QCoreApplication::processEvents();
                                        }
                                        // RAV-53 review: inside a folder, letting go on a row's middle before
                                        // the split arms lands in the dimmed slot the folder shows, as in the
                                        // loose list. Come up from below: the top of the third child opens the
                                        // slot between the second and the third; the second's middle starts a
                                        // split dwell and the slot stays.
                                        {
                                            auto* listModel = static_cast<Ravel::SidebarListModel*>(
                                                curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                                            QObject* dragModel = curSidebar->property("dragModel").value<QObject*>();
                                            tabMgr->setGroupExpanded(aiGrpId, true);
                                            int const looseTab = tabMgr->createTab(QStringLiteral("https://slot-in-folder.example.com"), false);
                                            QCoreApplication::processEvents();
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                            QCoreApplication::processEvents();
                                            auto rowFor = [&](int tid) -> QQuickItem* {
                                                QVariant v;
                                                QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                                    Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                                                return qobject_cast<QQuickItem*>(v.value<QObject*>());
                                            };
                                            std::vector<std::pair<int, int>> kids;
                                            for (int t : { childA, childB, outsideTab })
                                                kids.emplace_back(listModel ? listModel->rowIndexForTab(t) : -1, t);
                                            std::sort(kids.begin(), kids.end());
                                            QQuickItem* yRow = rowFor(kids[1].second);
                                            QQuickItem* zRow = rowFor(kids[2].second);
                                            QQuickItem* fromRow = rowFor(looseTab);
                                            bool const ready = listModel && dragModel && yRow && zRow && fromRow && kids[0].first >= 0
                                                && kids[1].first == kids[0].first + 1 && kids[2].first == kids[1].first + 1;
                                            check(ready, "RAV-53: the open folder holds three tabs next to each other, and a loose tab to drag");
                                            if (ready) {
                                                int const yTab = kids[1].second;
                                                int const zTab = kids[2].second;
                                                QPointF const from = fromRow->mapToGlobal(QPointF(fromRow->width() * 0.5, fromRow->height() * 0.5));
                                                QPointF const overZTop = zRow->mapToGlobal(QPointF(zRow->width() * 0.5, zRow->height() * 0.2));
                                                QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, looseTab),
                                                    Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                                                    Q_ARG(QVariant, QStringLiteral("Slot in folder")), Q_ARG(QVariant, QString()),
                                                    Q_ARG(QVariant, from.x()), Q_ARG(QVariant, from.y()));
                                                QCoreApplication::processEvents();
                                                QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                    Q_ARG(QVariant, overZTop.x()), Q_ARG(QVariant, overZTop.y()));
                                                QCoreApplication::processEvents();
                                                int const slot = curSidebarList->property("dragFolderInsertIndex").toInt();
                                                bool const slotInFolder = curSidebarList->property("dragTargetFolderId").toString() == aiGrpId
                                                    && slot == listModel->rowIndexForTab(zTab);
                                                // The second child isn't pushed (the slot is below it): its middle is where it rests.
                                                QPointF const overYMiddle = yRow->mapToGlobal(QPointF(yRow->width() * 0.6, yRow->height() * 0.5));
                                                QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                    Q_ARG(QVariant, overYMiddle.x()), Q_ARG(QVariant, overYMiddle.y()));
                                                // No event loop here: the split's dwell timer must not arm before the release.
                                                bool const waiting = dragModel->property("dwellKind").toString() == QStringLiteral("splitTab")
                                                    && !dragModel->property("dwellReady").toBool()
                                                    && dragModel->property("dragFolderInsertIndex").toInt() == slot;
                                                if (!slotInFolder || !waiting)
                                                    std::cerr << "  folder slot: index " << slot << " (want " << listModel->rowIndexForTab(zTab)
                                                              << "), folder " << curSidebarList->property("dragTargetFolderId").toString().toStdString()
                                                              << ", dwell " << dragModel->property("dwellKind").toString().toStdString()
                                                              << " ready " << dragModel->property("dwellReady").toBool()
                                                              << ", kept slot " << dragModel->property("dragFolderInsertIndex").toInt() << "\n";
                                                check(slotInFolder && waiting,
                                                    "RAV-53: in a folder, a split dwell on the row above the slot keeps the slot open");
                                                QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                                    Q_ARG(QVariant, overYMiddle.x()), Q_ARG(QVariant, overYMiddle.y()));
                                                QCoreApplication::processEvents();
                                                if (curTabList)
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                QCoreApplication::processEvents();
                                                auto const* landed = tabMgr->tabById(looseTab);
                                                int const li = listModel->rowIndexForTab(looseTab);
                                                bool const inSlot = landed && landed->groupId == aiGrpId && !tabMgr->activeTabIsSplit()
                                                    && li == listModel->rowIndexForTab(yTab) + 1 && listModel->rowIndexForTab(zTab) == li + 1;
                                                if (!inSlot)
                                                    std::cerr << "  folder slot drop: tab at " << li << ", above it " << listModel->rowIndexForTab(yTab)
                                                              << ", below it " << listModel->rowIndexForTab(zTab) << ", folder "
                                                              << (landed ? landed->groupId.toStdString() : std::string("?")) << "\n";
                                                check(inSlot, "RAV-53: letting go there before the split arms lands the tab in the folder's slot, not before the hovered row");
                                            }
                                            tabMgr->closeTab(looseTab);
                                            QCoreApplication::processEvents();
                                        }

                                        // RAV-53 re-check: the same early release in a tile-grid folder. The
                                        // right quarter of the second tile opens the ghost slot after it; its
                                        // middle starts a split dwell and the dimmed ghost stays. Letting go
                                        // before the split arms lands the tab in the ghost slot, not before the
                                        // hovered tile.
                                        {
                                            QObject* dragModel = curSidebar->property("dragModel").value<QObject*>();
                                            qreal const gridPrevContentY = curTabList ? curTabList->property("contentY").toReal() : 0.0;
                                            QString const gridGid = tabMgr->createGroup(QStringLiteral("Grid slot"));
                                            std::vector<int> gridTabs;
                                            for (int i = 0; i < 3; ++i)
                                                gridTabs.push_back(tabMgr->createTabInGroup(gridGid, QStringLiteral("https://grid-slot-%1.example.com").arg(i), false));
                                            int const looseGridTab = tabMgr->createTab(QStringLiteral("https://slot-in-grid.example.com"), false);
                                            tabMgr->setGroupViewMode(gridGid, QStringLiteral("grid"));
                                            tabMgr->setGroupExpanded(gridGid, true);
                                            auto gridFor = [&]() -> QQuickItem* {
                                                QVariant v;
                                                QMetaObject::invokeMethod(curSidebarList, "rowItemForTileGrid",
                                                    Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, gridGid));
                                                return qobject_cast<QQuickItem*>(v.value<QObject*>());
                                            };
                                            QQuickItem* gridItem = nullptr;
                                            QElapsedTimer gridWait;
                                            gridWait.start();
                                            while (gridWait.elapsed() < 1500) {
                                                if (curTabList) {
                                                    QMetaObject::invokeMethod(curTabList, "positionViewAtEnd");
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                }
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                gridItem = gridFor();
                                                if (gridItem && !gridItem->property("_morphing").toBool() && gridItem->property("count").toInt() == 3
                                                    && std::abs(gridItem->height() - gridItem->property("targetHeight").toReal()) < 0.5)
                                                    break;
                                                QThread::msleep(10);
                                            }
                                            auto tileTab = [&](QQuickItem* g, int i) -> int {
                                                QVariant v;
                                                if (!g || !QMetaObject::invokeMethod(g, "tileInfoAt", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, i)))
                                                    return -1;
                                                QVariantMap const m = v.toMap();
                                                return m.isEmpty() ? -1 : m.value(QStringLiteral("tabId")).toInt();
                                            };
                                            auto cellPoint = [&](int cell, qreal fx, qreal fy) -> QPointF {
                                                QVariant cx, cy;
                                                QMetaObject::invokeMethod(gridItem, "cellX", Q_RETURN_ARG(QVariant, cx), Q_ARG(QVariant, cell));
                                                QMetaObject::invokeMethod(gridItem, "cellY", Q_RETURN_ARG(QVariant, cy), Q_ARG(QVariant, cell));
                                                return gridItem->mapToGlobal(QPointF(
                                                    cx.toReal() + gridItem->property("tileW").toReal() * fx,
                                                    cy.toReal() + gridItem->property("tileH").toReal() * fy));
                                            };
                                            QQuickItem* looseRow = nullptr;
                                            {
                                                QVariant v;
                                                QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                                    Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, looseGridTab));
                                                looseRow = qobject_cast<QQuickItem*>(v.value<QObject*>());
                                            }
                                            bool const gridReady = gridItem && dragModel && looseRow && looseGridTab >= 0
                                                && tileTab(gridItem, 0) >= 0 && tileTab(gridItem, 1) >= 0 && tileTab(gridItem, 2) >= 0
                                                && gridItem->property("cols").toInt() >= 2;
                                            check(gridReady, "RAV-53: an open tile-grid folder holds three tiles, and a loose tab to drag");
                                            if (gridReady) {
                                                int const t1 = tileTab(gridItem, 1);
                                                int const t2 = tileTab(gridItem, 2);
                                                // The drag starts on the loose tab's own row, as a real one does.
                                                QPointF const from = looseRow->mapToGlobal(QPointF(looseRow->width() * 0.5, looseRow->height() * 0.5));
                                                QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, looseGridTab),
                                                    Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                                                    Q_ARG(QVariant, QStringLiteral("Slot in grid")), Q_ARG(QVariant, QString()),
                                                    Q_ARG(QVariant, from.x()), Q_ARG(QVariant, from.y()));
                                                // The dragged row folds away when the drag starts and the rows below it
                                                // move up: wait until the grid stands still before aiming at its tiles.
                                                {
                                                    QElapsedTimer still;
                                                    still.start();
                                                    QPointF last = gridItem->mapToGlobal(QPointF(0, 0));
                                                    int stillFor = 0;
                                                    while (still.elapsed() < 1500 && stillFor < 12) {
                                                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                        QThread::msleep(10);
                                                        QPointF const now = gridItem->mapToGlobal(QPointF(0, 0));
                                                        stillFor = (now == last) ? stillFor + 1 : 0;
                                                        last = now;
                                                    }
                                                }
                                                // The ghost slot opens after the second tile, so that tile keeps its cell.
                                                QPointF const overT1Right = cellPoint(1, 0.88, 0.5);
                                                QPointF const overT1Middle = cellPoint(1, 0.5, 0.5);
                                                QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                    Q_ARG(QVariant, overT1Right.x()), Q_ARG(QVariant, overT1Right.y()));
                                                QCoreApplication::processEvents();
                                                QString const owner = QStringLiteral("folder:") + gridGid;
                                                bool const ghostOpen = dragModel->property("gridSlotOwner").toString() == owner
                                                    && dragModel->property("gridSlotIndex").toInt() == 2;
                                                QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                                    Q_ARG(QVariant, overT1Middle.x()), Q_ARG(QVariant, overT1Middle.y()));
                                                // No event loop here: the split's dwell timer must not arm before the release.
                                                bool const gridWaiting = dragModel->property("dwellKind").toString() == QStringLiteral("splitTab")
                                                    && !dragModel->property("dwellReady").toBool()
                                                    && dragModel->property("gridSlotOwner").toString() == owner
                                                    && dragModel->property("gridSlotIndex").toInt() == 2;
                                                if (!ghostOpen || !gridWaiting)
                                                    std::cerr << "  grid slot: owner " << dragModel->property("gridSlotOwner").toString().toStdString()
                                                              << " slot " << dragModel->property("gridSlotIndex").toInt()
                                                              << ", dwell " << dragModel->property("dwellKind").toString().toStdString()
                                                              << " ready " << dragModel->property("dwellReady").toBool() << "\n";
                                                check(ghostOpen && gridWaiting,
                                                    "RAV-53: in a tile grid, a split dwell on the tile before the ghost slot keeps the ghost open");
                                                QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                                    Q_ARG(QVariant, overT1Middle.x()), Q_ARG(QVariant, overT1Middle.y()));
                                                QCoreApplication::processEvents();
                                                if (curTabList)
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                QCoreApplication::processEvents();
                                                QQuickItem* gridAfter = gridFor();
                                                auto const* landed = tabMgr->tabById(looseGridTab);
                                                bool const inGhost = landed && landed->groupId == gridGid && !tabMgr->activeTabIsSplit()
                                                    && tileTab(gridAfter, 1) == t1 && tileTab(gridAfter, 2) == looseGridTab
                                                    && tileTab(gridAfter, 3) == t2;
                                                if (!inGhost)
                                                    std::cerr << "  grid slot drop: tiles " << tileTab(gridAfter, 0) << " " << tileTab(gridAfter, 1)
                                                              << " " << tileTab(gridAfter, 2) << " " << tileTab(gridAfter, 3)
                                                              << " (dragged " << looseGridTab << ", hovered " << t1 << "), folder "
                                                              << (landed ? landed->groupId.toStdString() : std::string("?")) << "\n";
                                                check(inGhost, "RAV-53: letting go there before the split arms lands the tab in the grid's ghost slot, not before the hovered tile");
                                            }
                                            if (dragModel && dragModel->property("active").toBool())
                                                QMetaObject::invokeMethod(curSidebar, "cancelActiveDrag");
                                            tabMgr->closeGroup(gridGid);
                                            tabMgr->closeTab(looseGridTab);
                                            QCoreApplication::processEvents();
                                            if (curTabList) {
                                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                curTabList->setProperty("contentY", gridPrevContentY);
                                            }
                                            QCoreApplication::processEvents();
                                        }

                                        // RAV-53 review: a tab drag survives its row going into the reuse pool
                                        // (a long Space scrolled far mid-drag, as edge auto-scroll does). Real
                                        // mouse events, so the row's own grab carries the drag; the list then
                                        // scrolls to its end, the dragged row leaves the view and its cache,
                                        // and the release over a row there still drops the tab.
                                        {
                                            auto* listModel = static_cast<Ravel::SidebarListModel*>(
                                                curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                                            QObject* dragModel = curSidebar->property("dragModel").value<QObject*>();
                                            QString const poolPrevWs = tabMgr->activeWorkspaceId();
                                            QString const poolWs = tabMgr->createWorkspace(QStringLiteral("Pool drag"), QStringLiteral("D"));
                                            tabMgr->switchWorkspace(poolWs);
                                            QCoreApplication::processEvents();
                                            std::vector<int> longTabs;
                                            for (int i = 0; i < 90; ++i)
                                                longTabs.push_back(tabMgr->createTab(QStringLiteral("https://pool-drag-%1.example.com").arg(i), false));
                                            QCoreApplication::processEvents();
                                            auto settle = [&]() {
                                                for (int i = 0; i < 6; ++i) {
                                                    if (curTabList)
                                                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                    QThread::msleep(5);
                                                }
                                            };
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "positionViewAtBeginning");
                                            settle();
                                            std::sort(longTabs.begin(), longTabs.end(), [&](int a, int b) {
                                                return listModel->rowIndexForTab(a) < listModel->rowIndexForTab(b);
                                            });
                                            int const dragged = longTabs.front();
                                            int const draggedIdx0 = listModel->rowIndexForTab(dragged);
                                            QVariant rv;
                                            QMetaObject::invokeMethod(curSidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, dragged));
                                            QPointer<QQuickItem> src(qobject_cast<QQuickItem*>(rv.value<QObject*>()));
                                            bool started = false;
                                            if (src && dragModel) {
                                                QPointF const p0 = src->mapToScene(QPointF(src->width() * 0.5, src->height() * 0.5));
                                                auto send = [&](QEvent::Type type, QPointF const& pt, Qt::MouseButton b, Qt::MouseButtons bs) {
                                                    QMouseEvent ev(type, pt, rootWindow->mapToGlobal(pt), b, bs, Qt::NoModifier);
                                                    QCoreApplication::sendEvent(rootWindow, &ev);
                                                    QCoreApplication::processEvents();
                                                };
                                                send(QEvent::MouseButtonPress, p0, Qt::LeftButton, Qt::LeftButton);
                                                send(QEvent::MouseMove, p0 + QPointF(0, 6), Qt::NoButton, Qt::LeftButton);
                                                send(QEvent::MouseMove, p0 + QPointF(0, 24), Qt::NoButton, Qt::LeftButton);
                                                started = dragModel->property("active").toBool() && dragModel->property("tabId").toInt() == dragged;
                                                check(started, "RAV-53: a real mouse drag on a tab row starts a sidebar drag");
                                                if (started) {
                                                    if (curTabList)
                                                        QMetaObject::invokeMethod(curTabList, "positionViewAtEnd");
                                                    settle();
                                                    bool const left = !src || src->property("pooled").toBool()
                                                        || src->property("tabId").toInt() != dragged;
                                                    std::cerr << "  pooled drag: source row "
                                                              << (!src ? "destroyed" : (src->property("pooled").toBool() ? "pooled" : "reused or kept"))
                                                              << ", drag active " << dragModel->property("active").toBool() << "\n";
                                                    check(left, "RAV-53: scrolling to the end of a 90-tab Space takes the dragged row out of the view and its cache");
                                                    // Let go over the row five above the last one, at its lower part.
                                                    int const anchor = longTabs[longTabs.size() - 5];
                                                    QMetaObject::invokeMethod(curSidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, anchor));
                                                    auto* anchorRow = qobject_cast<QQuickItem*>(rv.value<QObject*>());
                                                    QPointF const p1 = anchorRow
                                                        ? anchorRow->mapToScene(QPointF(anchorRow->width() * 0.5, anchorRow->height() * 0.85))
                                                        : p0;
                                                    send(QEvent::MouseMove, p1, Qt::NoButton, Qt::LeftButton);
                                                    send(QEvent::MouseButtonRelease, p1, Qt::LeftButton, Qt::NoButton);
                                                    settle();
                                                    bool const ended = !dragModel->property("active").toBool();
                                                    int const draggedIdx1 = listModel->rowIndexForTab(dragged);
                                                    bool const dropped = anchorRow && draggedIdx1 == listModel->rowIndexForTab(anchor) + 1;
                                                    if (!ended || !dropped)
                                                        std::cerr << "  pooled drag: active " << !ended << ", tab at " << draggedIdx0 << " -> " << draggedIdx1
                                                                  << ", anchor at " << listModel->rowIndexForTab(anchor) << "\n";
                                                    check(ended, "RAV-53: letting go ends a drag whose row went into the pool (no Escape needed)");
                                                    check(dropped, "RAV-53: ...and the tab lands where it was let go, below the row under the pointer");
                                                    if (!ended)
                                                        QMetaObject::invokeMethod(curSidebar, "cancelActiveDrag");
                                                }
                                            } else {
                                                check(false, "RAV-53: a real mouse drag on a tab row starts a sidebar drag");
                                            }
                                            tabMgr->switchWorkspace(poolPrevWs);
                                            tabMgr->deleteWorkspace(poolWs);
                                            QCoreApplication::processEvents();
                                            settle();
                                        }

                                        // RAV-29 review: a split-row drag survives far scrolling (pool/reuse) and drops cleanly.
                                        {
                                            auto* listModel = static_cast<Ravel::SidebarListModel*>(
                                                curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                                            QObject* dragModel = curSidebar->property("dragModel").value<QObject*>();
                                            QString const prevWs = tabMgr->activeWorkspaceId();
                                            QString const ws = tabMgr->createWorkspace(QStringLiteral("Pool split drag"), QStringLiteral("S"));
                                            tabMgr->switchWorkspace(ws);
                                            QCoreApplication::processEvents();
                                            int const splitA = tabMgr->createTab(QStringLiteral("https://pool-split-a.example.com"), false);
                                            int const splitB = tabMgr->createTab(QStringLiteral("https://pool-split-b.example.com"), false);
                                            QString const splitId = tabMgr->splitTabs(splitA, splitB, false, true);
                                            std::vector<int> longTabs;
                                            for (int i = 0; i < 90; ++i)
                                                longTabs.push_back(tabMgr->createTab(QStringLiteral("https://pool-split-%1.example.com").arg(i), false));
                                            QCoreApplication::processEvents();
                                            std::sort(longTabs.begin(), longTabs.end(), [&](int a, int b) {
                                                return listModel->rowIndexForTab(a) < listModel->rowIndexForTab(b);
                                            });
                                            tabMgr->reorderSplitGroupRelative(splitId, longTabs.front(), false);
                                            QCoreApplication::processEvents();
                                            auto settle = [&]() {
                                                for (int i = 0; i < 6; ++i) {
                                                    if (curTabList)
                                                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                    QThread::msleep(5);
                                                }
                                            };
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "positionViewAtBeginning");
                                            settle();
                                            (void)rootWindow->grabWindow();
                                            QCoreApplication::processEvents();
                                            int const splitIdx0 = listModel->rowIndexForTab(splitA);
                                            QVariant rv;
                                            QMetaObject::invokeMethod(curSidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, splitA));
                                            QPointer<QQuickItem> src(qobject_cast<QQuickItem*>(rv.value<QObject*>()));
                                            auto findChildVisualItem = [](QQuickItem* root, QString const& objName) -> QQuickItem* {
                                                if (!root)
                                                    return nullptr;
                                                QVector<QQuickItem*> stack { root };
                                                while (!stack.isEmpty()) {
                                                    QQuickItem* cur = stack.takeLast();
                                                    if (cur->objectName() == objName)
                                                        return cur;
                                                    for (QQuickItem* ch : cur->childItems())
                                                        stack.append(ch);
                                                }
                                                return nullptr;
                                            };
                                            QQuickItem* pill = src
                                                ? findChildVisualItem(src, QStringLiteral("splitMiniTabMouse_%1").arg(splitA))
                                                : nullptr;
                                            bool started = false;
                                            if (src && pill && dragModel) {
                                                QPointF const p0 = pill->mapToScene(QPointF(pill->width() * 0.5, pill->height() * 0.5));
                                                auto send = [&](QEvent::Type type, QPointF const& pt, Qt::MouseButton b, Qt::MouseButtons bs) {
                                                    QMouseEvent ev(type, pt, rootWindow->mapToGlobal(pt), b, bs, Qt::NoModifier);
                                                    QCoreApplication::sendEvent(rootWindow, &ev);
                                                    QCoreApplication::processEvents();
                                                };
                                                send(QEvent::MouseButtonPress, p0, Qt::LeftButton, Qt::LeftButton);
                                                send(QEvent::MouseMove, p0 + QPointF(0, 6), Qt::NoButton, Qt::LeftButton);
                                                send(QEvent::MouseMove, p0 + QPointF(0, 24), Qt::NoButton, Qt::LeftButton);
                                                started = dragModel->property("active").toBool()
                                                    && dragModel->property("isSplit").toBool()
                                                    && dragModel->property("splitGroupId").toString() == splitId;
                                                if (!started)
                                                    std::cerr << "  pooled split drag start failed: pillRect=" << pill->width() << "x" << pill->height()
                                                              << " active=" << dragModel->property("active").toBool()
                                                              << " isSplit=" << dragModel->property("isSplit").toBool()
                                                              << " dragSg=" << dragModel->property("splitGroupId").toString().toStdString()
                                                              << " expected=" << splitId.toStdString() << "\n";
                                                check(started, "RAV-29: a vertical mouse drag on a split pill starts a sidebar split drag");
                                                if (started) {
                                                    if (curTabList)
                                                        QMetaObject::invokeMethod(curTabList, "positionViewAtEnd");
                                                    settle();
                                                    bool const left = !src || src->property("pooled").toBool()
                                                        || src->property("splitGroupId").toString() != splitId;
                                                    check(left, "RAV-29: scrolling to the end of a 90-tab Space pools or removes the dragged split row");
                                                    int const anchor = longTabs[longTabs.size() - 5];
                                                    QMetaObject::invokeMethod(curSidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, anchor));
                                                    auto* anchorRow = qobject_cast<QQuickItem*>(rv.value<QObject*>());
                                                    QPointF const p1 = anchorRow
                                                        ? anchorRow->mapToScene(QPointF(anchorRow->width() * 0.5, anchorRow->height() * 0.85))
                                                        : p0;
                                                    send(QEvent::MouseMove, p1, Qt::NoButton, Qt::LeftButton);
                                                    send(QEvent::MouseButtonRelease, p1, Qt::LeftButton, Qt::NoButton);
                                                    settle();
                                                    bool const ended = !dragModel->property("active").toBool();
                                                    int const splitIdx1 = listModel->rowIndexForTab(splitA);
                                                    bool const dropped = anchorRow && splitIdx1 == listModel->rowIndexForTab(anchor) + 1;
                                                    if (!ended || !dropped)
                                                        std::cerr << "  pooled split drag: active=" << !ended << " split " << splitIdx0
                                                                  << "->" << splitIdx1 << " anchor=" << listModel->rowIndexForTab(anchor) << "\n";
                                                    check(ended, "RAV-29: letting go ends a split drag after far scroll without hanging");
                                                    check(dropped, "RAV-29: ...and the split row lands cleanly below the target row");
                                                    if (!ended)
                                                        QMetaObject::invokeMethod(curSidebar, "cancelActiveDrag");
                                                }
                                            } else {
                                                std::cerr << "  pooled split drag setup failed: src=" << (src != nullptr)
                                                          << " pill=" << (pill != nullptr)
                                                          << " dragModel=" << (dragModel != nullptr)
                                                          << " splitIdx0=" << splitIdx0 << "\n";
                                                check(false, "RAV-29: a vertical mouse drag on a split pill starts a sidebar split drag");
                                            }
                                            tabMgr->switchWorkspace(prevWs);
                                            tabMgr->deleteWorkspace(ws);
                                            QCoreApplication::processEvents();
                                            settle();
                                        }

                                        // RAV-29 review: a folder-header drag survives far scrolling (pool/reuse) and drops cleanly.
                                        {
                                            auto* listModel = static_cast<Ravel::SidebarListModel*>(
                                                curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                                            QObject* dragModel = curSidebar->property("dragModel").value<QObject*>();
                                            QString const prevWs = tabMgr->activeWorkspaceId();
                                            QString const ws = tabMgr->createWorkspace(QStringLiteral("Pool folder drag"), QStringLiteral("F"));
                                            tabMgr->switchWorkspace(ws);
                                            QCoreApplication::processEvents();
                                            QString const grpId = tabMgr->createGroup(QStringLiteral("Fold"), false);
                                            tabMgr->setGroupExpanded(grpId, false);
                                            tabMgr->createTabInGroup(grpId, QStringLiteral("https://pool-folder-child.example.com"), false);
                                            std::vector<int> longTabs;
                                            for (int i = 0; i < 90; ++i)
                                                longTabs.push_back(tabMgr->createTab(QStringLiteral("https://pool-folder-%1.example.com").arg(i), false));
                                            QCoreApplication::processEvents();
                                            std::sort(longTabs.begin(), longTabs.end(), [&](int a, int b) {
                                                return listModel->rowIndexForTab(a) < listModel->rowIndexForTab(b);
                                            });
                                            QVariantMap gOpts;
                                            gOpts.insert(QStringLiteral("anchorTabId"), longTabs.front());
                                            gOpts.insert(QStringLiteral("insertAfter"), false);
                                            tabMgr->moveGroupToWorkspace(grpId, ws, gOpts);
                                            QCoreApplication::processEvents();
                                            auto settle = [&]() {
                                                for (int i = 0; i < 6; ++i) {
                                                    if (curTabList)
                                                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                    QThread::msleep(5);
                                                }
                                            };
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "positionViewAtBeginning");
                                            settle();
                                            int const grpIdx0 = listModel->rowIndexForGroup(grpId);
                                            QVariant rv;
                                            QMetaObject::invokeMethod(curSidebarList, "rowItemForGroup", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, grpId));
                                            QPointer<QQuickItem> src(qobject_cast<QQuickItem*>(rv.value<QObject*>()));
                                            bool started = false;
                                            if (src && dragModel) {
                                                // Press on the folder header's left half (x = 24px), safely away from the chevron toggle.
                                                QPointF const p0 = src->mapToScene(QPointF(24.0, src->height() * 0.5));
                                                auto send = [&](QEvent::Type type, QPointF const& pt, Qt::MouseButton b, Qt::MouseButtons bs) {
                                                    QMouseEvent ev(type, pt, rootWindow->mapToGlobal(pt), b, bs, Qt::NoModifier);
                                                    QCoreApplication::sendEvent(rootWindow, &ev);
                                                    QCoreApplication::processEvents();
                                                };
                                                send(QEvent::MouseButtonPress, p0, Qt::LeftButton, Qt::LeftButton);
                                                send(QEvent::MouseMove, p0 + QPointF(0, 6), Qt::NoButton, Qt::LeftButton);
                                                send(QEvent::MouseMove, p0 + QPointF(0, 24), Qt::NoButton, Qt::LeftButton);
                                                started = dragModel->property("active").toBool()
                                                    && dragModel->property("isGroup").toBool()
                                                    && dragModel->property("groupId").toString() == grpId;
                                                check(started, "RAV-29: a mouse drag on a folder header starts a sidebar folder drag");
                                                if (started) {
                                                    if (curTabList)
                                                        QMetaObject::invokeMethod(curTabList, "positionViewAtEnd");
                                                    settle();
                                                    bool const left = !src || src->property("pooled").toBool()
                                                        || src->property("groupId").toString() != grpId;
                                                    check(left, "RAV-29: scrolling to the end of a 90-tab Space pools or removes the dragged folder header");
                                                    int const anchor = longTabs[longTabs.size() - 5];
                                                    QMetaObject::invokeMethod(curSidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, anchor));
                                                    auto* anchorRow = qobject_cast<QQuickItem*>(rv.value<QObject*>());
                                                    QPointF const p1 = anchorRow
                                                        ? anchorRow->mapToScene(QPointF(anchorRow->width() * 0.5, anchorRow->height() * 0.85))
                                                        : p0;
                                                    send(QEvent::MouseMove, p1, Qt::NoButton, Qt::LeftButton);
                                                    send(QEvent::MouseButtonRelease, p1, Qt::LeftButton, Qt::NoButton);
                                                    settle();
                                                    bool const ended = !dragModel->property("active").toBool();
                                                    int const grpIdx1 = listModel->rowIndexForGroup(grpId);
                                                    bool const dropped = anchorRow && grpIdx1 == listModel->rowIndexForTab(anchor) + 1;
                                                    if (!ended || !dropped)
                                                        std::cerr << "  pooled folder drag: active=" << !ended << " grp " << grpIdx0
                                                                  << "->" << grpIdx1 << " anchor=" << listModel->rowIndexForTab(anchor) << "\n";
                                                    check(ended, "RAV-29: letting go ends a folder drag after far scroll without hanging");
                                                    check(dropped, "RAV-29: ...and the folder lands cleanly below the target row");
                                                    if (!ended)
                                                        QMetaObject::invokeMethod(curSidebar, "cancelActiveDrag");
                                                }
                                            } else {
                                                check(false, "RAV-29: a mouse drag on a folder header starts a sidebar folder drag");
                                            }
                                            tabMgr->switchWorkspace(prevWs);
                                            tabMgr->deleteWorkspace(ws);
                                            QCoreApplication::processEvents();
                                            settle();
                                        }

                                        // The folder was closed and opened again above: fetch its rows anew.
                                        if (curTabList)
                                            QMetaObject::invokeMethod(curTabList, "forceLayout");
                                        QCoreApplication::processEvents();
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                            Q_RETURN_ARG(QVariant, childAItemVar), Q_ARG(QVariant, childA));
                                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                            Q_RETURN_ARG(QVariant, outsideItemVar), Q_ARG(QVariant, outsideTab));
                                        childARow = qobject_cast<QQuickItem*>(childAItemVar.value<QObject*>());
                                        outsideRow = qobject_cast<QQuickItem*>(outsideItemVar.value<QObject*>());

                                        // 3. Hover-only "–" (unload) -> "×" (close) flow
                                        // Park cursor away on canvas so outsideRow (active tab) is strictly unhovered
                                        {
                                            QPointF const parkPt(rootWindow->width() * 0.75, rootWindow->height() * 0.5);
                                            QMouseEvent parkEv(QEvent::MouseMove, parkPt, rootWindow->mapToGlobal(parkPt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                            QCoreApplication::sendEvent(rootWindow, &parkEv);
                                            QCoreApplication::processEvents();
                                        }
                                        auto* closeBtnActive = outsideRow ? outsideRow->findChild<QQuickItem*>(QStringLiteral("tabCloseButton")) : nullptr;
                                        check(closeBtnActive != nullptr && outsideRow && !outsideRow->property("showClose").toBool()
                                                && closeBtnActive->opacity() < 0.01,
                                            "RAV-32: active tab hides trailing action button at rest when show_close_on_active=false");

                                        // Hover childA -> button shows "–" (unload); clicking unloads tab & morphs to "×" (close); second click closes tab!
                                        if (childARow) {
                                            QPointF const childACenter = childARow->mapToScene(QPointF(childARow->width() * 0.5, childARow->height() * 0.5));
                                            QMouseEvent hoverChildA(QEvent::MouseMove, childACenter, rootWindow->mapToGlobal(childACenter), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                            QCoreApplication::sendEvent(rootWindow, &hoverChildA);
                                            QCoreApplication::processEvents();

                                            auto* childACloseBtn = childARow->findChild<QQuickItem*>(QStringLiteral("tabCloseButton"));
                                            auto* childAGlyph = childARow->findChild<QQuickItem*>(QStringLiteral("tabActionGlyph"));
                                            check(childACloseBtn != nullptr && childAGlyph != nullptr
                                                    && childARow->property("rowHovered").toBool()
                                                    && childARow->property("showClose").toBool()
                                                    && std::abs(childACloseBtn->width() - 22.0) < 0.5
                                                    && std::abs(childACloseBtn->height() - 22.0) < 0.5
                                                    && std::abs(childAGlyph->width() - 16.0) < 0.5
                                                    && std::abs(childAGlyph->height() - 16.0) < 0.5
                                                    && childACloseBtn->property("actionKind").toString() == QStringLiteral("unload")
                                                    && childAGlyph->property("text").toString() == QStringLiteral("\u2013"),
                                                "RAV-32: hovering loaded tab reveals crisp 22x22 '–' (unload) action button with 16px Wonder vector icon");

                                            if (childACloseBtn && childAGlyph) {
                                                // Click 1 on '–' -> unloads tab (stays in list) and morphs button under pointer to '×' (close)!
                                                QPointF const btnCenter = childACloseBtn->mapToScene(QPointF(childACloseBtn->width() * 0.5, childACloseBtn->height() * 0.5));
                                                QMouseEvent hoverBtn(QEvent::MouseMove, btnCenter, rootWindow->mapToGlobal(btnCenter), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &hoverBtn);
                                                QMouseEvent press1(QEvent::MouseButtonPress, btnCenter, rootWindow->mapToGlobal(btnCenter), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent release1(QEvent::MouseButtonRelease, btnCenter, rootWindow->mapToGlobal(btnCenter), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &press1);
                                                QCoreApplication::sendEvent(rootWindow, &release1);
                                                QCoreApplication::processEvents();
                                                check(tabMgr->tabById(childA) != nullptr
                                                        && tabMgr->isTabUnloaded(childA)
                                                        && childACloseBtn->property("actionKind").toString() == QStringLiteral("close")
                                                        && childAGlyph->property("text").toString() == QStringLiteral("\u00D7"),
                                                    "RAV-32: clicking '–' unloads tab (0 RAM) and immediately morphs action button to '×'");

                                                // Click 2 on '×' -> closes the unloaded tab cleanly!
                                                QMouseEvent press2(QEvent::MouseButtonPress, btnCenter, rootWindow->mapToGlobal(btnCenter), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent release2(QEvent::MouseButtonRelease, btnCenter, rootWindow->mapToGlobal(btnCenter), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &press2);
                                                QCoreApplication::sendEvent(rootWindow, &release2);
                                                QCoreApplication::processEvents();
                                                check(tabMgr->tabById(childA) == nullptr,
                                                    "RAV-32: second click on morphed '×' closes the unloaded tab cleanly");
                                            }
                                        }

                                        // 3a. RAV-56 (bug 01a283d9): a tab that can never be unloaded (a Ravel page such as Settings)
                                        // shows the close ×, never the unload −, and clicking it closes the tab. Tabs that can be unloaded
                                        // keep the RAV-32 − (a loaded Today tab, a pinned tab, a tab in a folder). Runs in a Space of its
                                        // own so every row sits near the top of the list.
                                        {
                                            QString const r56PrevWs = tabMgr->activeWorkspaceId();
                                            QString const r56Ws = tabMgr->createWorkspace(QStringLiteral("Close x"), QStringLiteral("C"));
                                            tabMgr->switchWorkspace(r56Ws);
                                            QCoreApplication::processEvents();
                                            auto* r56Model = static_cast<Ravel::SidebarListModel*>(
                                                curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                                            int const r56Active = tabMgr->createTab(QStringLiteral("https://active-rav56.example.com"), true);
                                            int const r56Settings = tabMgr->createTab(QStringLiteral("ravel://settings"), false);
                                            int const r56Plain = tabMgr->createTab(QStringLiteral("https://plain-rav56.example.com"), false);
                                            int const r56Pinned = tabMgr->createTab(QStringLiteral("https://pinned-rav56.example.com"), false);
                                            tabMgr->setTabPinned(r56Pinned, true);
                                            QString const r56Folder = tabMgr->createGroup(QStringLiteral("Kept"), false);
                                            int const r56FolderWeb = tabMgr->createTabInGroup(r56Folder, QStringLiteral("https://folder-rav56.example.com"), false);
                                            int const r56FolderSettings = tabMgr->createTabInGroup(r56Folder, QStringLiteral("about:settings"), false);
                                            tabMgr->setGroupExpanded(r56Folder, true);
                                            QCoreApplication::processEvents();
                                            (void)r56Active;

                                            auto r56Row = [&](int tid) -> QQuickItem* {
                                                if (curTabList && r56Model) {
                                                    int const idx = r56Model->rowIndexForTab(tid);
                                                    if (idx >= 0)
                                                        QMetaObject::invokeMethod(curTabList, "positionViewAtIndex", Q_ARG(int, idx), Q_ARG(int, 1 /* ListView.Contain */));
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                }
                                                QCoreApplication::processEvents();
                                                QVariant v;
                                                QMetaObject::invokeMethod(curSidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                                                return qobject_cast<QQuickItem*>(v.value<QObject*>());
                                            };
                                            auto r56Move = [&](QPointF const& pt) {
                                                QMouseEvent mv(QEvent::MouseMove, pt, rootWindow->mapToGlobal(pt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &mv);
                                                QCoreApplication::processEvents();
                                            };
                                            // Hover the row; returns its button's "actionKind|glyph" (empty when the row is missing).
                                            auto r56Hover = [&](int tid) -> QString {
                                                QQuickItem* row = r56Row(tid);
                                                if (!row)
                                                    return {};
                                                r56Move(row->mapToScene(QPointF(row->width() * 0.5, row->height() * 0.5)));
                                                auto* btn = row->findChild<QQuickItem*>(QStringLiteral("tabCloseButton"));
                                                auto* glyph = row->findChild<QQuickItem*>(QStringLiteral("tabActionGlyph"));
                                                if (!btn || !glyph || !row->property("showClose").toBool())
                                                    return QStringLiteral("hidden");
                                                return btn->property("actionKind").toString() + QLatin1Char('|') + glyph->property("text").toString();
                                            };
                                            auto r56ClickButton = [&](int tid) -> bool {
                                                QQuickItem* row = r56Row(tid);
                                                auto* btn = row ? row->findChild<QQuickItem*>(QStringLiteral("tabCloseButton")) : nullptr;
                                                if (!btn)
                                                    return false;
                                                r56Move(row->mapToScene(QPointF(row->width() * 0.5, row->height() * 0.5)));
                                                QPointF const c = btn->mapToScene(QPointF(btn->width() * 0.5, btn->height() * 0.5));
                                                r56Move(c);
                                                QMouseEvent press(QEvent::MouseButtonPress, c, rootWindow->mapToGlobal(c), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent release(QEvent::MouseButtonRelease, c, rootWindow->mapToGlobal(c), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &press);
                                                QCoreApplication::sendEvent(rootWindow, &release);
                                                QCoreApplication::processEvents();
                                                return true;
                                            };
                                            QString const closeGlyph = QStringLiteral("close|\u00D7");
                                            QString const unloadGlyph = QStringLiteral("unload|\u2013");

                                            QString const settingsLook = r56Hover(r56Settings);
                                            std::cerr << "  RAV-56 Settings row button: " << settingsLook.toStdString() << "\n";
                                            // Optional screenshot of the hovered Settings row (RAVEL_RAV56_SHOT_DIR=/some/dir).
                                            if (QString const shotDir = qEnvironmentVariable("RAVEL_RAV56_SHOT_DIR"); !shotDir.isEmpty()) {
                                                QDir().mkpath(shotDir);
                                                QImage const shot = rootWindow->grabWindow();
                                                QRectF const sidebarRect = curSidebar->mapRectToScene(QRectF(0, 0, curSidebar->width(), curSidebar->height()));
                                                qreal const dpr = shot.devicePixelRatio() > 0 ? shot.devicePixelRatio() : 1.0;
                                                shot.copy(QRectF(sidebarRect.x() * dpr, sidebarRect.y() * dpr, sidebarRect.width() * dpr, sidebarRect.height() * dpr).toAlignedRect())
                                                    .save(QDir(shotDir).filePath(QStringLiteral("settings-row-hover.png")));
                                            }
                                            check(settingsLook == closeGlyph,
                                                "RAV-56: hovering a Settings tab row (ravel://settings) shows the close \u00D7, not the unload \u2013");
                                            check(r56Hover(r56FolderSettings) == closeGlyph,
                                                "RAV-56: a Settings tab in a folder (about:settings) also shows the close \u00D7");
                                            check(r56Hover(r56Plain) == unloadGlyph,
                                                "RAV-56: an ordinary loaded tab keeps the RAV-32 unload \u2013");
                                            check(r56Hover(r56Pinned) == unloadGlyph && r56Hover(r56FolderWeb) == unloadGlyph,
                                                "RAV-56: pinned and folder tabs that can be unloaded keep their unload \u2013");

                                            check(r56ClickButton(r56Settings) && tabMgr->tabById(r56Settings) == nullptr,
                                                "RAV-56: clicking the Settings row's \u00D7 closes the tab (one click, no right-click needed)");
                                            check(r56ClickButton(r56FolderSettings) && tabMgr->tabById(r56FolderSettings) == nullptr,
                                                "RAV-56: clicking the \u00D7 on a Settings tab in a folder closes it");
                                            // Middle-click on a Settings row still closes it.
                                            int const r56Middle = tabMgr->createTab(QStringLiteral("ravel://settings"), false);
                                            QCoreApplication::processEvents();
                                            if (QQuickItem* mrow = r56Row(r56Middle)) {
                                                QPointF const c = mrow->mapToScene(QPointF(mrow->width() * 0.3, mrow->height() * 0.5));
                                                r56Move(c);
                                                QMouseEvent press(QEvent::MouseButtonPress, c, rootWindow->mapToGlobal(c), Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
                                                QMouseEvent release(QEvent::MouseButtonRelease, c, rootWindow->mapToGlobal(c), Qt::MiddleButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &press);
                                                QCoreApplication::sendEvent(rootWindow, &release);
                                                QCoreApplication::processEvents();
                                            }
                                            check(tabMgr->tabById(r56Middle) == nullptr,
                                                "RAV-56: middle-clicking a Settings row still closes it");
                                            check(r56ClickButton(r56Plain) && tabMgr->tabById(r56Plain) != nullptr && tabMgr->isTabUnloaded(r56Plain)
                                                    && r56Hover(r56Plain) == closeGlyph,
                                                "RAV-56: an ordinary tab's \u2013 still unloads it first, then its button is the \u00D7");

                                            r56Move(QPointF(rootWindow->width() * 0.75, rootWindow->height() * 0.5));
                                            tabMgr->switchWorkspace(r56PrevWs);
                                            tabMgr->deleteWorkspace(r56Ws);
                                            QCoreApplication::processEvents();
                                            // The rows used below were fetched before this block: fetch them anew.
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                            QCoreApplication::processEvents();
                                            QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                                Q_RETURN_ARG(QVariant, outsideItemVar), Q_ARG(QVariant, outsideTab));
                                            outsideRow = qobject_cast<QQuickItem*>(outsideItemVar.value<QObject*>());
                                            closeBtnActive = outsideRow ? outsideRow->findChild<QQuickItem*>(QStringLiteral("tabCloseButton")) : nullptr;
                                        }

                                        // 3a2. RAV-29 (bug 01a2863a): pooled sidebar delegates never stay visible or paint behind rows.
                                        // Reproduces (1) Space switch leaving a pooled Settings row at its stale y overlapping a split row
                                        // inside a folder, and (2) live actions in a folder with a split row + Settings tab (× close,
                                        // right-click Close, rapid close interrupting the 120ms remove fade, move in/out, reuse).
                                        {
                                            Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                                QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"full\"\n[sidebar]\ncollapsed = false\n[tabs]\nclose_button_behavior = \"unload-then-close\"\nshow_close_on_active = false\n"));
                                            QCoreApplication::processEvents();

                                            QString const r29PrevWs = tabMgr->activeWorkspaceId();
                                            auto* r29Model = static_cast<Ravel::SidebarListModel*>(
                                                curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));

                                            auto waitMs = [&](int ms) {
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                if (curTabList)
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                (void)rootWindow->grabWindow();
                                                QElapsedTimer t;
                                                t.start();
                                                while (t.elapsed() < ms) {
                                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                    QThread::msleep(10);
                                                }
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                if (curTabList)
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                (void)rootWindow->grabWindow();
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                            };
                                            auto parkPointer = [&]() {
                                                QPointF const pt(rootWindow->width() * 0.75, rootWindow->height() * 0.5);
                                                QMouseEvent mv(QEvent::MouseMove, pt, rootWindow->mapToGlobal(pt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &mv);
                                                QCoreApplication::processEvents();
                                            };
                                            auto grabListImage = [&]() -> QImage {
                                                if (!curTabList)
                                                    return {};
                                                QImage const full = rootWindow->grabWindow();
                                                QRectF const r = curTabList->mapRectToScene(QRectF(0, 0, curTabList->width(), curTabList->height()));
                                                qreal const dpr = full.devicePixelRatio() > 0 ? full.devicePixelRatio() : 1.0;
                                                return full.copy(QRectF(r.x() * dpr, r.y() * dpr, r.width() * dpr, r.height() * dpr).toAlignedRect())
                                                    .convertToFormat(QImage::Format_ARGB32);
                                            };
                                            auto countDiffPixels = [](QImage const& a, QImage const& b) -> qint64 {
                                                if (a.isNull() || b.isNull() || a.size() != b.size())
                                                    return -1;
                                                qint64 diffs = 0;
                                                for (int y = 0; y < a.height(); ++y) {
                                                    QRgb const* pa = reinterpret_cast<QRgb const*>(a.constScanLine(y));
                                                    QRgb const* pb = reinterpret_cast<QRgb const*>(b.constScanLine(y));
                                                    for (int x = 0; x < a.width(); ++x) {
                                                        if (std::abs(qRed(pa[x]) - qRed(pb[x])) > 4
                                                            || std::abs(qGreen(pa[x]) - qGreen(pb[x])) > 4
                                                            || std::abs(qBlue(pa[x]) - qBlue(pb[x])) > 4) {
                                                            ++diffs;
                                                        }
                                                    }
                                                }
                                                return diffs;
                                            };
                                            auto rowFor = [&](int tid) -> QQuickItem* {
                                                if (curTabList && r29Model) {
                                                    int const idx = r29Model->rowIndexForTab(tid);
                                                    if (idx >= 0)
                                                        QMetaObject::invokeMethod(curTabList, "positionViewAtIndex", Q_ARG(int, idx), Q_ARG(int, 1));
                                                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                }
                                                QCoreApplication::processEvents();
                                                QVariant v;
                                                QMetaObject::invokeMethod(curSidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                                                return qobject_cast<QQuickItem*>(v.value<QObject*>());
                                            };
                                            auto auditDelegates = [&](QString const& label, int* outPooledCount = nullptr) -> bool {
                                                if (!curTabList || !r29Model)
                                                    return false;
                                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                                QCoreApplication::processEvents();
                                                bool ok = true;
                                                int pooledSeen = 0;
                                                if (auto* contentItem = curTabList->property("contentItem").value<QQuickItem*>()) {
                                                    for (QQuickItem* child : contentItem->childItems()) {
                                                        if (!child || child->property("pooled").isNull())
                                                            continue;
                                                        if (child->property("pooled").toBool()) {
                                                            ++pooledSeen;
                                                            if (child->isVisible() || child->opacity() > 0.001) {
                                                                std::cerr << "  RAV-29 [" << label.toStdString() << "] leaked pooled delegate: "
                                                                          << child->objectName().toStdString()
                                                                          << " title=" << child->property("title").toString().toStdString()
                                                                          << " y=" << child->y()
                                                                          << " visible=" << child->isVisible()
                                                                          << " opacity=" << child->opacity() << "\n";
                                                                ok = false;
                                                            }
                                                        }
                                                    }
                                                }
                                                qreal prevBottom = -1e9;
                                                for (int i = 0; i < r29Model->rowCount(); ++i) {
                                                    QQuickItem* it = nullptr;
                                                    QMetaObject::invokeMethod(curTabList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, it), Q_ARG(int, i));
                                                    if (!it || !it->isVisible() || it->property("pooled").toBool()
                                                        || it->opacity() <= 0.99 || it->height() <= 0.0) {
                                                        std::cerr << "  RAV-29 [" << label.toStdString() << "] bad live delegate at row " << i
                                                                  << " it=" << (it != nullptr)
                                                                  << " vis=" << (it && it->isVisible())
                                                                  << " pooled=" << (it && it->property("pooled").toBool())
                                                                  << " op=" << (it ? it->opacity() : -1.0)
                                                                  << " h=" << (it ? it->height() : -1.0) << "\n";
                                                        ok = false;
                                                        continue;
                                                    }
                                                    if (i > 0 && it->y() < prevBottom - 0.5) {
                                                        std::cerr << "  RAV-29 [" << label.toStdString() << "] overlap at row " << i
                                                                  << " y=" << it->y() << " prevBottom=" << prevBottom << "\n";
                                                        ok = false;
                                                    }
                                                    prevBottom = it->y() + it->height();
                                                }
                                                if (outPooledCount)
                                                    *outPooledCount = pooledSeen;
                                                return ok;
                                            };
                                            auto htmlDataUrl = [](QString const& title) {
                                                return QStringLiteral("data:text/html;charset=utf-8,")
                                                    + QString::fromUtf8(QUrl::toPercentEncoding(QStringLiteral("<title>%1</title>").arg(title)));
                                            };

                                            // Scenario 1: Space switch reproducing Erik's exact Social folder layout next to a Space with Settings below the divider.
                                            QColor const sameAccent(QStringLiteral("#7AA2F7"));
                                            QString const wsA = tabMgr->createWorkspace(QStringLiteral("RAV29 Social"), QStringLiteral("S"), sameAccent);
                                            tabMgr->switchWorkspace(wsA);
                                            QCoreApplication::processEvents();

                                            QString const grpA = tabMgr->createGroup(QStringLiteral("Social"), true);
                                            tabMgr->setGroupExpanded(grpA, true);
                                            int const aHome = tabMgr->createTabInGroup(grpA, htmlDataUrl(QStringLiteral("Home")), false);
                                            int const aLeft = tabMgr->createTabInGroup(grpA, htmlDataUrl(QStringLiteral("Left Pane")), false);
                                            int const aRight = tabMgr->createTabInGroup(grpA, htmlDataUrl(QStringLiteral("Right Pane")), false);
                                            int const aBelow = tabMgr->createTabInGroup(grpA, htmlDataUrl(QStringLiteral("Below Split")), false);
                                            tabMgr->splitTabs(aLeft, aRight, false, true);
                                            tabMgr->activateTab(aLeft);

                                            // Wait for wsA's data URLs to finish loading and any Space-accent/glow animations to settle before capturing baselineA.
                                            QElapsedTimer loadTimer;
                                            loadTimer.start();
                                            while (loadTimer.elapsed() < 3000) {
                                                bool done = true;
                                                for (int tid : { aHome, aLeft, aRight, aBelow }) {
                                                    auto const* t = tabMgr->tabById(tid);
                                                    if (t && t->isLoading)
                                                        done = false;
                                                }
                                                if (done)
                                                    break;
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                                QThread::msleep(10);
                                            }
                                            tabMgr->dismissArchiveNotice();
                                            tabMgr->dismissTidyNotice();
                                            if (auto* r29Tray = curSidebar ? curSidebar->findChild<QObject*>(QStringLiteral("sidebarTray")) : nullptr)
                                                QMetaObject::invokeMethod(r29Tray, "dismissChromeError");
                                            QCoreApplication::processEvents();
                                            parkPointer();
                                            waitMs(700);
                                            QImage const baselineA = grabListImage();

                                            // Create wsB matching Automation layout: folder + 1 tab + divider + Settings (y=94, depth=0) + extra tabs so pool retains rows.
                                            QString const wsB = tabMgr->createWorkspace(QStringLiteral("RAV29 Work"), QStringLiteral("W"), sameAccent);
                                            tabMgr->switchWorkspace(wsB);
                                            QCoreApplication::processEvents();
                                            QString const grpB = tabMgr->createGroup(QStringLiteral("Work"), true);
                                            tabMgr->setGroupExpanded(grpB, true);
                                            tabMgr->createTabInGroup(grpB, htmlDataUrl(QStringLiteral("Work Ref")), false);
                                            tabMgr->createTab(QStringLiteral("ravel://settings"), false);
                                            tabMgr->createTab(htmlDataUrl(QStringLiteral("Extra One")), false);
                                            tabMgr->createTab(htmlDataUrl(QStringLiteral("Extra Two")), false);
                                            parkPointer();
                                            waitMs(300);

                                            // Switch back to wsA: multi-range diff pools wsB's Settings & Extra rows.
                                            tabMgr->switchWorkspace(wsA);
                                            tabMgr->activateTab(aLeft);
                                            parkPointer();
                                            waitMs(350);

                                            int switchPooledCount = 0;
                                            bool const switchAuditOk = auditDelegates(QStringLiteral("space-switch"), &switchPooledCount);
                                            QImage const afterSwitchA = grabListImage();
                                            qint64 const switchDiffPixels = countDiffPixels(baselineA, afterSwitchA);
                                            check(switchPooledCount >= 2 && switchAuditOk && switchDiffPixels == 0,
                                                "RAV-29: pooled rows from another Space (Settings below divider) stay completely hidden after Space switch with zero overlap");
                                            if (!switchAuditOk || switchDiffPixels != 0)
                                                std::cerr << "  RAV-29 space-switch: pooled=" << switchPooledCount
                                                          << " audit=" << switchAuditOk << " diffPixels=" << switchDiffPixels << "\n";

                                            // Scenario 1b: Repeated Space switches via both SpaceSwitcher dots and shortcut methods (quickly & slowly),
                                            // then adding a New Tab under Settings in wsB and switching back (reproducing Erik's ghost-rows-2.png).
                                            auto* r29BottomStrip = curSidebar->findChild<QObject*>(QStringLiteral("bottomStrip"));
                                            auto clickSpaceDot = [&](QString const& targetWsId) -> bool {
                                                if (!r29BottomStrip)
                                                    return false;
                                                QVariant dotVar;
                                                QMetaObject::invokeMethod(r29BottomStrip, "spaceDotItemFor",
                                                    Q_RETURN_ARG(QVariant, dotVar), Q_ARG(QVariant, targetWsId));
                                                auto* dotItem = qobject_cast<QQuickItem*>(dotVar.value<QObject*>());
                                                if (!dotItem || dotItem->width() <= 0.0 || dotItem->height() <= 0.0)
                                                    return false;
                                                QPointF const pt = dotItem->mapToScene(QPointF(dotItem->width() * 0.5, dotItem->height() * 0.5));
                                                QMouseEvent mv(QEvent::MouseMove, pt, rootWindow->mapToGlobal(pt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QMouseEvent lp(QEvent::MouseButtonPress, pt, rootWindow->mapToGlobal(pt), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent lr(QEvent::MouseButtonRelease, pt, rootWindow->mapToGlobal(pt), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &mv);
                                                QCoreApplication::sendEvent(rootWindow, &lp);
                                                QCoreApplication::sendEvent(rootWindow, &lr);
                                                QCoreApplication::processEvents();
                                                return tabMgr->activeWorkspaceId() == targetWsId;
                                            };
                                            // Slow switch via Space dots (A -> B -> A)
                                            bool const dotSlowOk = clickSpaceDot(wsB);
                                            parkPointer();
                                            waitMs(300);
                                            bool const dotBackOk = clickSpaceDot(wsA);
                                            parkPointer();
                                            waitMs(300);
                                            // Quick switches via shortcut methods (A -> B -> A -> B -> A)
                                            tabMgr->nextWorkspace();
                                            waitMs(15);
                                            tabMgr->previousWorkspace();
                                            waitMs(15);
                                            tabMgr->nextWorkspace();
                                            waitMs(15);
                                            tabMgr->previousWorkspace();
                                            // Switch to wsB via dot, open a New Tab under Settings, then switch back to wsA via dot
                                            bool const dotToBForNewTab = clickSpaceDot(wsB);
                                            parkPointer();
                                            waitMs(250);
                                            tabMgr->createTab(QString(), true);
                                            parkPointer();
                                            waitMs(250);
                                            bool const dotBackAfterNewTab = clickSpaceDot(wsA);
                                            tabMgr->activateTab(aLeft);
                                            parkPointer();
                                            waitMs(350);
                                            bool const afterNewTabAuditOk = auditDelegates(QStringLiteral("space-switch-new-tab"));
                                            qint64 const afterNewTabDiffPixels = countDiffPixels(baselineA, grabListImage());
                                            check(dotSlowOk && dotBackOk && dotToBForNewTab && dotBackAfterNewTab
                                                    && afterNewTabAuditOk && afterNewTabDiffPixels == 0,
                                                "RAV-29: slow/quick Space switches (dots and shortcuts) plus adding a New Tab in another Space leave zero ghost rows");
                                            if (!afterNewTabAuditOk || afterNewTabDiffPixels != 0)
                                                std::cerr << "  RAV-29 space-switch-new-tab: dots=(" << dotSlowOk << "," << dotBackOk
                                                          << "," << dotToBForNewTab << "," << dotBackAfterNewTab
                                                          << ") audit=" << afterNewTabAuditOk << " diffPixels=" << afterNewTabDiffPixels << "\n";

                                            // Scenario 2a: Open Settings inside the folder next to the split row and close it via the row's × button (RAV-56).
                                            int const sBtn = tabMgr->createTabInGroup(grpA, QStringLiteral("ravel://settings"), false);
                                            tabMgr->reorderTabRelative(sBtn, aLeft, true);
                                            parkPointer();
                                            waitMs(300);
                                            if (QQuickItem* sBtnRow = rowFor(sBtn)) {
                                                auto* closeBtn = sBtnRow->findChild<QQuickItem*>(QStringLiteral("tabCloseButton"));
                                                QPointF const rowPt = sBtnRow->mapToScene(QPointF(sBtnRow->width() * 0.5, sBtnRow->height() * 0.5));
                                                QMouseEvent hoverEv(QEvent::MouseMove, rowPt, rootWindow->mapToGlobal(rowPt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &hoverEv);
                                                waitMs(80);
                                                if (closeBtn) {
                                                    QPointF const btnPt = closeBtn->mapToScene(QPointF(closeBtn->width() * 0.5, closeBtn->height() * 0.5));
                                                    QMouseEvent mvBtn(QEvent::MouseMove, btnPt, rootWindow->mapToGlobal(btnPt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                    QMouseEvent pressBtn(QEvent::MouseButtonPress, btnPt, rootWindow->mapToGlobal(btnPt), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                    QMouseEvent relBtn(QEvent::MouseButtonRelease, btnPt, rootWindow->mapToGlobal(btnPt), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                    QCoreApplication::sendEvent(rootWindow, &mvBtn);
                                                    QCoreApplication::sendEvent(rootWindow, &pressBtn);
                                                    QCoreApplication::sendEvent(rootWindow, &relBtn);
                                                }
                                            }
                                            parkPointer();
                                            waitMs(350);
                                            QQuickItem* splitRowAfterBtn = rowFor(aLeft);
                                            QQuickItem* belowRowAfterBtn = rowFor(aBelow);
                                            bool const closeXAuditOk = auditDelegates(QStringLiteral("close-x"));
                                            qint64 const closeXDiffPixels = countDiffPixels(baselineA, grabListImage());
                                            bool const closeXOk = tabMgr->tabById(sBtn) == nullptr
                                                && closeXAuditOk && closeXDiffPixels == 0
                                                && splitRowAfterBtn && belowRowAfterBtn
                                                && belowRowAfterBtn->y() >= splitRowAfterBtn->y() + splitRowAfterBtn->height() - 0.5;
                                            check(closeXOk,
                                                "RAV-29: closing folder Settings via × next to a split row leaves zero pooled ghost and clean row geometry");
                                            if (!closeXAuditOk || closeXDiffPixels != 0)
                                                std::cerr << "  RAV-29 close-x: audit=" << closeXAuditOk << " diffPixels=" << closeXDiffPixels << "\n";

                                            // Scenario 2b: Close folder Settings via right-click context menu ("Close tab").
                                            int const sCtx = tabMgr->createTabInGroup(grpA, QStringLiteral("ravel://settings"), false);
                                            tabMgr->reorderTabRelative(sCtx, aLeft, true);
                                            parkPointer();
                                            waitMs(300);
                                            auto* r29TabMenu = curSidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu"));
                                            if (QQuickItem* sCtxRow = rowFor(sCtx); sCtxRow && r29TabMenu) {
                                                QPointF const pt = sCtxRow->mapToScene(QPointF(sCtxRow->width() * 0.4, sCtxRow->height() * 0.5));
                                                QMouseEvent rMove(QEvent::MouseMove, pt, rootWindow->mapToGlobal(pt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QMouseEvent rPress(QEvent::MouseButtonPress, pt, rootWindow->mapToGlobal(pt), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
                                                QMouseEvent rRel(QEvent::MouseButtonRelease, pt, rootWindow->mapToGlobal(pt), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &rMove);
                                                QCoreApplication::sendEvent(rootWindow, &rPress);
                                                QCoreApplication::sendEvent(rootWindow, &rRel);
                                                waitMs(180);
                                                QVariant closeItemVar;
                                                QMetaObject::invokeMethod(r29TabMenu, "findRowById",
                                                    Q_RETURN_ARG(QVariant, closeItemVar), Q_ARG(QVariant, QStringLiteral("close")));
                                                if (auto* closeItem = qobject_cast<QQuickItem*>(closeItemVar.value<QObject*>())) {
                                                    QPointF const cPt = closeItem->mapToScene(QPointF(closeItem->width() * 0.5, closeItem->height() * 0.5));
                                                    QMouseEvent mv(QEvent::MouseMove, cPt, rootWindow->mapToGlobal(cPt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                    QMouseEvent lp(QEvent::MouseButtonPress, cPt, rootWindow->mapToGlobal(cPt), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                    QMouseEvent lr(QEvent::MouseButtonRelease, cPt, rootWindow->mapToGlobal(cPt), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                    QCoreApplication::sendEvent(rootWindow, &mv);
                                                    QCoreApplication::sendEvent(rootWindow, &lp);
                                                    QCoreApplication::sendEvent(rootWindow, &lr);
                                                } else {
                                                    QMetaObject::invokeMethod(r29TabMenu, "close");
                                                }
                                            }
                                            parkPointer();
                                            waitMs(350);
                                            bool const closeCtxAuditOk = auditDelegates(QStringLiteral("close-context-menu"));
                                            qint64 const closeCtxDiffPixels = countDiffPixels(baselineA, grabListImage());
                                            check(tabMgr->tabById(sCtx) == nullptr && closeCtxAuditOk && closeCtxDiffPixels == 0,
                                                "RAV-29: closing folder Settings via right-click Close leaves zero pooled ghost and clean layout");
                                            if (!closeCtxAuditOk || closeCtxDiffPixels != 0)
                                                std::cerr << "  RAV-29 close-context-menu: audit=" << closeCtxAuditOk << " diffPixels=" << closeCtxDiffPixels << "\n";

                                            // Scenario 2c: Rapid close interrupting the 120ms remove transition inside the folder next to the split row.
                                            int const sRapid = tabMgr->createTabInGroup(grpA, QStringLiteral("ravel://settings"), false);
                                            int const eRapid = tabMgr->createTabInGroup(grpA, htmlDataUrl(QStringLiteral("Rapid Neighbor")), false);
                                            tabMgr->reorderTabRelative(sRapid, aLeft, true);
                                            tabMgr->reorderTabRelative(eRapid, sRapid, true);
                                            parkPointer();
                                            waitMs(300);
                                            QPointer<QQuickItem> sRapidRow(rowFor(sRapid));
                                            tabMgr->closeTab(sRapid);
                                            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                            QElapsedTimer fadePoll;
                                            fadePoll.start();
                                            bool sawMidFade = false;
                                            double lastObservedFade = -1.0;
                                            while (fadePoll.elapsed() < 250) {
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                                                if (!sRapidRow || sRapidRow->property("pooled").toBool())
                                                    break;
                                                lastObservedFade = sRapidRow->property("listFade").toDouble();
                                                if (lastObservedFade > 0.05 && lastObservedFade < 0.95) {
                                                    sawMidFade = true;
                                                    break;
                                                }
                                                QThread::msleep(5);
                                            }
                                            QThread::msleep(30); // Mid-120ms remove transition
                                            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                            tabMgr->closeTab(eRapid);
                                            parkPointer();
                                            waitMs(350);
                                            bool const rapidAuditOk = auditDelegates(QStringLiteral("rapid-close"));
                                            qint64 const rapidDiffPixels = countDiffPixels(baselineA, grabListImage());
                                            check(sawMidFade && tabMgr->tabById(sRapid) == nullptr && tabMgr->tabById(eRapid) == nullptr
                                                    && rapidAuditOk && rapidDiffPixels == 0,
                                                "RAV-29: interrupting a folder Settings remove transition leaves zero ghost row behind the split row");
                                            if (!sawMidFade || !rapidAuditOk || rapidDiffPixels != 0)
                                                std::cerr << "  RAV-29 rapid-close: sawMidFade=" << sawMidFade
                                                          << " lastFade=" << lastObservedFade
                                                          << " audit=" << rapidAuditOk << " diffPixels=" << rapidDiffPixels << "\n";

                                            // Scenario 2d: Move Settings into and out of the folder, then close.
                                            int const sMove = tabMgr->createTab(QStringLiteral("ravel://settings"), false);
                                            parkPointer();
                                            waitMs(300);
                                            tabMgr->moveTabIntoGroup(sMove, grpA);
                                            waitMs(350);
                                            bool const moveInOk = auditDelegates(QStringLiteral("move-in"));
                                            tabMgr->setTabGroup(sMove, QString());
                                            waitMs(350);
                                            bool const moveOutOk = auditDelegates(QStringLiteral("move-out"));
                                            tabMgr->closeTab(sMove);
                                            parkPointer();
                                            waitMs(350);
                                            bool const moveCloseAuditOk = auditDelegates(QStringLiteral("move-close"));
                                            qint64 const moveCloseDiffPixels = countDiffPixels(baselineA, grabListImage());
                                            bool const moveCloseOk = tabMgr->tabById(sMove) == nullptr && moveCloseAuditOk && moveCloseDiffPixels == 0;
                                            check(moveInOk && moveOutOk && moveCloseOk,
                                                "RAV-29: moving Settings in/out of folder and closing preserves clean delegate pool and geometry");
                                            if (!moveInOk || !moveOutOk || !moveCloseAuditOk || moveCloseDiffPixels != 0)
                                                std::cerr << "  RAV-29 move: in=" << moveInOk << " out=" << moveOutOk
                                                          << " audit=" << moveCloseAuditOk << " diffPixels=" << moveCloseDiffPixels << "\n";

                                            // Scenario 2e: Reuse pooled delegates for new tabs and confirm they appear visibly at opacity 1.
                                            int const r1 = tabMgr->createTab(htmlDataUrl(QStringLiteral("Reuse 1")), false);
                                            int const r2 = tabMgr->createTab(htmlDataUrl(QStringLiteral("Reuse 2")), false);
                                            int const r3 = tabMgr->createTab(htmlDataUrl(QStringLiteral("Reuse 3")), false);
                                            parkPointer();
                                            waitMs(350);
                                            QQuickItem* r1Row = rowFor(r1);
                                            QQuickItem* r2Row = rowFor(r2);
                                            QQuickItem* r3Row = rowFor(r3);
                                            bool const reuseOk = auditDelegates(QStringLiteral("reuse-after-pool"))
                                                && r1Row && r1Row->isVisible() && !r1Row->property("pooled").toBool() && r1Row->opacity() > 0.99
                                                && r2Row && r2Row->isVisible() && !r2Row->property("pooled").toBool() && r2Row->opacity() > 0.99
                                                && r3Row && r3Row->isVisible() && !r3Row->property("pooled").toBool() && r3Row->opacity() > 0.99;
                                            check(reuseOk,
                                                "RAV-29: pooled rows reused for new tabs become cleanly visible at full opacity");

                                            parkPointer();
                                            tabMgr->switchWorkspace(r29PrevWs);
                                            tabMgr->deleteWorkspace(wsA);
                                            tabMgr->deleteWorkspace(wsB);
                                            QCoreApplication::processEvents();
                                            waitMs(100);
                                            Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                                QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n[sidebar]\ncollapsed = false\n[tabs]\nclose_button_behavior = \"unload-then-close\"\nshow_close_on_active = false\n"));
                                            QCoreApplication::processEvents();
                                            if (curTabList)
                                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                            QCoreApplication::processEvents();
                                            QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                                                Q_RETURN_ARG(QVariant, outsideItemVar), Q_ARG(QVariant, outsideTab));
                                            outsideRow = qobject_cast<QQuickItem*>(outsideItemVar.value<QObject*>());
                                            closeBtnActive = outsideRow ? outsideRow->findChild<QQuickItem*>(QStringLiteral("tabCloseButton")) : nullptr;
                                        }

                                        // 3b. Verify close_button_behavior = "close" + show_close_on_active = true config parity in QML
                                        Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                            QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n[sidebar]\ncollapsed = false\n[tabs]\nclose_button_behavior = \"close\"\nshow_close_on_active = true\n"));
                                        QCoreApplication::processEvents();
                                        check(outsideRow && closeBtnActive
                                                && outsideRow->property("showClose").toBool()
                                                && closeBtnActive->property("actionKind").toString() == QStringLiteral("close"),
                                            "RAV-32: tabs.close_button_behavior='close' & show_close_on_active=true immediately shows '×' on active tab");

                                        // Clean up AI test folder
                                        tabMgr->closeGroup(aiGrpId);
                                        QCoreApplication::processEvents();
                                    }

                                    // 4. Fluid Fullscreen Enter & Exit Animation (motion.mode = "full")
                                    Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                        QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"full\"\n[sidebar]\ncollapsed = false\n[window]\ninset = 6\nradius = 10\n"));
                                    rootWindow->showNormal();
                                    if (!tabMgr->activeWebView())
                                        tabMgr->createTab(QStringLiteral("about:blank"), true, -1, true);
                                    QCoreApplication::processEvents();

                                    auto* fsView = tabMgr->activeWebView();
                                    auto* fsSidebarCont = root->findChild<QQuickItem*>(QStringLiteral("sidebarContainer"));
                                    check(fsView != nullptr && fsSidebarCont != nullptr
                                            && std::abs(webCanvas->property("inset").toReal() - 6.0) < 0.5
                                            && std::abs(webCanvas->property("cornerRadius").toReal() - 10.0) < 0.5
                                            && webCanvas->property("rimOpacity").toReal() > 0.99,
                                        "RAV-32: pre-fullscreen state has inset=6, cornerRadius=10, rimOpacity=1.0");

                                    if (fsView && fsSidebarCont) {
                                        auto pumpUntil = [](std::function<bool()> const& pred, int maxMs) -> bool {
                                            QElapsedTimer t;
                                            t.start();
                                            while (t.elapsed() < maxMs) {
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                                                if (pred())
                                                    return true;
                                                QThread::msleep(10);
                                            }
                                            QCoreApplication::processEvents();
                                            return pred();
                                        };

                                        // Enter HTML5 fullscreen -> smoothly animates inset 6->0, radius 10->0, rim 1->0, sidebar slides out
                                        fsView->setHtmlFullscreenForTesting(true);
                                        QCoreApplication::processEvents();
                                        check(root->property("fullscreenAnimating").toBool()
                                                && webCanvas->property("viewportLocked").toBool(),
                                            "RAV-32: entering HTML5 fullscreen with motion=full starts fluid animation and locks viewport once");

                                        bool const enterSettled = pumpUntil([&]() {
                                            return !root->property("fullscreenAnimating").toBool()
                                                && std::abs(webCanvas->property("inset").toReal()) < 0.1
                                                && std::abs(webCanvas->property("cornerRadius").toReal()) < 0.1
                                                && webCanvas->property("rimOpacity").toReal() < 0.01;
                                        }, 1200);
                                        check(enterSettled
                                                && std::abs(fsView->cornerRadius()) < 0.1
                                                && !webCanvas->property("rimVisible").toBool()
                                                && !webCanvas->property("viewportLocked").toBool()
                                                && !fsSidebarCont->isVisible()
                                                && std::abs(webCanvas->x()) < 1.0
                                                && std::abs(webCanvas->y()) < 1.0,
                                            "RAV-32: fluid HTML5 fullscreen enter settles cleanly at inset=0, radius=0, rim=0, hidden sidebar, unlocked viewport");

                                        // Exit HTML5 fullscreen -> smoothly animates back to inset=6, radius=10, rim=1, docked sidebar
                                        QMetaObject::invokeMethod(root, "handleEscapeAction");
                                        QCoreApplication::processEvents();
                                        check(root->property("fullscreenAnimating").toBool(),
                                            "RAV-32: exiting HTML5 fullscreen with motion=full starts fluid exit animation");

                                        bool const exitSettled = pumpUntil([&]() {
                                            return !root->property("fullscreenAnimating").toBool()
                                                && std::abs(webCanvas->property("inset").toReal() - 6.0) < 0.1
                                                && std::abs(webCanvas->property("cornerRadius").toReal() - 10.0) < 0.1
                                                && webCanvas->property("rimOpacity").toReal() > 0.99;
                                        }, 1200);
                                        check(exitSettled
                                                && std::abs(fsView->cornerRadius() - 10.0) < 0.1
                                                && webCanvas->property("rimVisible").toBool()
                                                && !webCanvas->property("viewportLocked").toBool()
                                                && fsSidebarCont->isVisible()
                                                && webCanvas->x() >= 220.0
                                                && (rootWindow->flags() & Qt::WindowStaysOnTopHint) == 0
                                                && (rootWindow->windowStates() & Qt::WindowFullScreen) == 0
                                                && rootWindow->visibility() != QWindow::FullScreen,
                                            "RAV-32: fluid HTML5 fullscreen exit restores inset=6, radius=10, rim=1, docked sidebar, and never sets WindowStaysOnTopHint or stale FullScreen");

                                        // F11 browser fullscreen animated enter & exit cleanly with motion=full
                                        bool const preF11NoTopHint = (rootWindow->flags() & Qt::WindowStaysOnTopHint) == 0;
                                        QMetaObject::invokeMethod(root, "toggleBrowserFullscreen");
                                        QCoreApplication::processEvents();
                                        bool const duringF11NoTopHint = (rootWindow->flags() & Qt::WindowStaysOnTopHint) == 0;
                                        bool const f11EnterSettled = pumpUntil([&]() {
                                            return !root->property("fullscreenAnimating").toBool()
                                                && std::abs(webCanvas->property("inset").toReal()) < 0.1
                                                && std::abs(webCanvas->property("cornerRadius").toReal()) < 0.1;
                                        }, 1200);
                                        check(f11EnterSettled && root->property("browserFullscreen").toBool()
                                                && !webCanvas->property("rimVisible").toBool()
                                                && root->property("sidebarCollapsed").toBool()
                                                && preF11NoTopHint && duringF11NoTopHint,
                                            "RAV-32: fluid F11 fullscreen enter settles cleanly at inset=0, radius=0, collapsed sidebar with zero WindowStaysOnTopHint");

                                        QMetaObject::invokeMethod(root, "toggleBrowserFullscreen");
                                        QCoreApplication::processEvents();
                                        bool const f11ExitSettled = pumpUntil([&]() {
                                            return !root->property("fullscreenAnimating").toBool()
                                                && std::abs(webCanvas->property("inset").toReal() - 6.0) < 0.1
                                                && std::abs(webCanvas->property("cornerRadius").toReal() - 10.0) < 0.1;
                                        }, 1200);
                                        check(f11ExitSettled && !root->property("browserFullscreen").toBool()
                                                && webCanvas->property("rimVisible").toBool()
                                                && !root->property("sidebarCollapsed").toBool()
                                                && (rootWindow->flags() & Qt::WindowStaysOnTopHint) == 0
                                                && (rootWindow->windowStates() & Qt::WindowFullScreen) == 0
                                                && rootWindow->visibility() != QWindow::FullScreen,
                                            "RAV-32: fluid F11 fullscreen exit restores inset=6, radius=10, rim=1, docked sidebar with zero WindowStaysOnTopHint or stale FullScreen");
                                    }

                                    // Restore previous workspace & motion=off for teardown
                                    tabMgr->switchWorkspace(prevWsId);
                                    tabMgr->deleteWorkspace(craftWsId);
                                    Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                        QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n"));
                                    QCoreApplication::processEvents();
                                    check(warnings.isEmpty(),
                                        "RAV-32: Ardia sidebar craft, folder halo, displacement, gliding hover, unload-then-close, and fluid fullscreen emit 0 QML warnings");

                                    // ---- 10. RAV-30: MiniMediaPlayer in SidebarTray & Floating Auto-PiP QML integration ----
                                    {
                                        auto* mediaCtrl = root->findChild<Ravel::MediaController*>(QStringLiteral("mediaController"));
                                        auto* miniPlayer = root->findChild<QQuickItem*>(QStringLiteral("miniMediaPlayer"));
                                        auto* miniCard = root->findChild<QQuickItem*>(QStringLiteral("miniMediaPlayerCard"));
                                        auto* pipWin = root->findChild<QQuickWindow*>(QStringLiteral("pipWindow"));
                                        auto* pipVideoHost = pipWin ? pipWin->findChild<QQuickItem*>(QStringLiteral("pipVideoHost")) : nullptr;
                                        auto* tray = root->findChild<QQuickItem*>(QStringLiteral("sidebarTray"));
                                        check(mediaCtrl != nullptr && miniPlayer != nullptr && miniCard != nullptr
                                                && pipWin != nullptr && pipVideoHost != nullptr && tray != nullptr,
                                            "RAV-30: Main.qml exposes mediaController, MiniMediaPlayer inside SidebarTray, and floating PipWindow");

                                        if (mediaCtrl && miniPlayer && miniCard && pipWin && pipVideoHost && tray) {
                                            // RAV-62: these RAV-30 checks watch the video in its own (active) tab, which
                                            // media.hide_when_watching (on by default) tucks away. Turn it off here.
                                            bool const prevHideWhenWatching = Ravel::RavelConfig::instance()->mediaHideWhenWatching();
                                            Ravel::RavelConfig::instance()->setMediaHideWhenWatching(false);
                                            QString const prevWsId2 = tabMgr->activeWorkspaceId();
                                            QString const mediaWsId = tabMgr->createWorkspace(QStringLiteral("MediaTest"), QStringLiteral("M"));
                                            tabMgr->switchWorkspace(mediaWsId);
                                            int const vidTab = tabMgr->createTab(QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ"), true);
                                            int const docTab = tabMgr->createTab(QStringLiteral("https://docs.example.com/ref"), false);
                                            QCoreApplication::processEvents();

                                            check(!miniPlayer->isVisible() && !pipWin->isVisible(),
                                                "RAV-30: MiniMediaPlayer and PipWindow stay hidden when no media is active");

                                            mediaCtrl->setMediaStateForTesting(vidTab, {
                                                { QStringLiteral("title"), QStringLiteral("Hunting Down Michael Myers") },
                                                { QStringLiteral("artist"), QStringLiteral("SMii7Yplus") },
                                                { QStringLiteral("isPlaying"), true },
                                                { QStringLiteral("hasVideo"), true },
                                                { QStringLiteral("videoWidth"), 1920 },
                                                { QStringLiteral("videoHeight"), 1080 },
                                                { QStringLiteral("positionSec"), 286.0 },
                                                { QStringLiteral("durationSec"), 2053.0 },
                                                { QStringLiteral("playedMs"), Ravel::MediaController::kMinPlayedMs },
                                            });
                                            QCoreApplication::processEvents();

                                            check(tray->isVisible() && miniPlayer->isVisible()
                                                    && std::abs(miniCard->height() - 40.0) < 0.5,
                                                "RAV-30: MiniMediaPlayer appears in SidebarTray at exact 40px compact resting height");

                                            // Verify ZERO stray 1px top line inside miniMediaPlayerCard
                                            bool hasStrayTopLine = false;
                                            for (auto* ch : miniCard->childItems()) {
                                                if (ch->metaObject()->className() == QByteArray("QQuickRectangle")
                                                    && std::abs(ch->height() - 1.0) < 0.1
                                                    && std::abs(ch->y()) < 0.5) {
                                                    hasStrayTopLine = true;
                                                }
                                            }
                                            check(!hasStrayTopLine,
                                                "RAV-30 Polish: MiniMediaPlayer has zero stray 1px top accent line");

                                            // Verify Mac Ardia compact resting state: thumbnail + single-line title + remaining time, NO decoy buttons!
                                            auto* titleLbl = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerTitle"));
                                            auto* artistLbl = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerArtist"));
                                            auto* compactTimeLbl = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerCompactTimeLabel"));
                                            auto* elapsedLbl = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerElapsedLabel"));
                                            auto* durationLbl = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerDurationLabel"));
                                            auto* primaryArtImg = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerPrimaryArtwork"));
                                            auto* volRow = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerVolumeRow"));
                                            auto* volMouse = miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerVolumeMouse"));
                                            check(titleLbl != nullptr
                                                    && titleLbl->property("text").toString() == QStringLiteral("Hunting Down Michael Myers")
                                                    && artistLbl != nullptr && !artistLbl->isVisible()
                                                    && compactTimeLbl != nullptr && compactTimeLbl->isVisible()
                                                    && compactTimeLbl->property("text").toString() == QStringLiteral("-29:27")
                                                    && miniPlayer->findChild<QQuickItem*>(QStringLiteral("miniPlayerCompactPlayPause")) == nullptr
                                                    && primaryArtImg != nullptr
                                                    && primaryArtImg->property("source").toString() == QStringLiteral("https://i.ytimg.com/vi/dQw4w9WgXcQ/mqdefault.jpg"),
                                                "RAV-30 Polish: compact MiniMediaPlayer shows YouTube video thumbnail, single-line title, tabular -29:27, and zero decoy buttons");

                                            // Hover-expand expands cleanly to 124px with 2-line header, scrub bar, transport, AND bottom volume slider!
                                            QMetaObject::invokeMethod(miniPlayer, "setExpandedForTesting", Q_ARG(QVariant, true));
                                            QCoreApplication::processEvents();
                                            check(std::abs(miniCard->height() - 124.0) < 0.5
                                                    && artistLbl->isVisible()
                                                    && artistLbl->property("text").toString() == QStringLiteral("SMii7Yplus")
                                                    && elapsedLbl != nullptr && elapsedLbl->property("text").toString() == QStringLiteral("4:46")
                                                    && durationLbl != nullptr && durationLbl->property("text").toString() == QStringLiteral("34:13")
                                                    && volRow != nullptr && volRow->opacity() > 0.9,
                                                "RAV-30 Polish: expanded MiniMediaPlayer (124px) shows 2-line title/artist, elapsed/total timestamps, and permanent bottom volume slider");

                                            // Interacting with bottom volume slider updates MediaController.volume directly!
                                            // Flush Qt Quick ColumnLayout / RowLayout polish so SidebarTray & volMouse reflect 124px expanded geometry.
                                            (void)rootWindow->grabWindow();
                                            QCoreApplication::processEvents();
                                            if (volMouse) {
                                                QPointF const volMid = volMouse->mapToScene(QPointF(volMouse->width() * 0.4, volMouse->height() * 0.5));
                                                QMouseEvent vp(QEvent::MouseButtonPress, volMid, rootWindow->mapToGlobal(volMid), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                QMouseEvent vr(QEvent::MouseButtonRelease, volMid, rootWindow->mapToGlobal(volMid), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(rootWindow, &vp);
                                                QCoreApplication::sendEvent(rootWindow, &vr);
                                                QCoreApplication::processEvents();
                                                check(std::abs(mediaCtrl->volume() - 0.4) < 0.08,
                                                    "RAV-30 Polish: MiniMediaPlayer bottom volume slider updates MediaController.volume");
                                            }

                                            // Collapse returns cleanly to 40px
                                            QMetaObject::invokeMethod(miniPlayer, "setExpandedForTesting", Q_ARG(QVariant, false));
                                            QCoreApplication::processEvents();
                                            check(std::abs(miniCard->height() - 40.0) < 0.5,
                                                "RAV-30: MiniMediaPlayer collapses cleanly back to 40px");

                                            // Auto-PiP: switching away from playing video tab opens PipWindow and reparents live RavelWebViewItem
                                            auto* vidWebView = tabMgr->webViewForTab(vidTab);
                                            QQuickItem* origParent = vidWebView ? vidWebView->parentItem() : nullptr;
                                            qreal const expectedPipRadius = Ravel::RavelConfig::instance()->isTilingDesktop() ? 0.0 : 12.0;
                                            tabMgr->activateTab(docTab);
                                            QCoreApplication::processEvents();
                                            check(mediaCtrl->pipActive() && mediaCtrl->pipTabId() == vidTab
                                                    && pipWin->isVisible()
                                                    && vidWebView != nullptr
                                                    && vidWebView->parentItem() == pipVideoHost
                                                    && vidWebView->pipHosted()
                                                    && std::abs(vidWebView->width() - pipWin->width()) < 0.5
                                                    && std::abs(vidWebView->height() - pipWin->height()) < 0.5
                                                    && std::abs(vidWebView->cornerRadius() - expectedPipRadius) < 0.1,
                                                "RAV-30: switching away from playing video opens PipWindow, resizes live RavelWebViewItem to PipWindow, and sets desktop-aware cornerRadius");

                                            // RAV-30 Polish: PipWindow 75% screen-clamped generous max size (capped at 1600x900),
                                            // passive WindowPointerTracker hover controls, button clicks, and size persistence across reopen!
                                            {
                                                int const expectedMaxW = (pipWin->screen() && pipWin->screen()->size().width() > 0)
                                                    ? std::clamp(qRound(pipWin->screen()->size().width() * 0.75), 280, 1600)
                                                    : 1600;
                                                int const expectedMaxH = (pipWin->screen() && pipWin->screen()->size().height() > 0)
                                                    ? std::clamp(qRound(pipWin->screen()->size().height() * 0.75), 158, 900)
                                                    : 900;
                                                check(pipWin->maximumWidth() == expectedMaxW
                                                        && pipWin->maximumHeight() == expectedMaxH
                                                        && Ravel::PipGeometryStore::kMaxWidth == 1600
                                                        && Ravel::PipGeometryStore::kMaxHeight == 900,
                                                    "RAV-30 Polish: PipWindow clamps max size cleanly to 75% of screen up to 1600x900");

                                                auto* pipFrameItem = pipWin->findChild<QQuickItem*>(QStringLiteral("pipWindowFrame"));
                                                auto* pipOuterRim = pipWin->findChild<QQuickItem*>(QStringLiteral("pipWindowOuterRim"));
                                                auto* pipTopOv = pipWin->findChild<QQuickItem*>(QStringLiteral("pipTopOverlay"));
                                                auto* pipBotOv = pipWin->findChild<QQuickItem*>(QStringLiteral("pipBottomOverlay"));
                                                auto* pipPlayBtn = pipWin->findChild<QQuickItem*>(QStringLiteral("pipPlayPauseButton"));
                                                auto* pipMuteBtn = pipWin->findChild<QQuickItem*>(QStringLiteral("pipMuteButton"));
                                                auto* pipScrub = pipWin->findChild<QQuickItem*>(QStringLiteral("pipScrubBar"));
                                                check(pipFrameItem != nullptr && pipOuterRim != nullptr
                                                        && pipTopOv != nullptr && pipBotOv != nullptr && pipPlayBtn != nullptr && pipMuteBtn != nullptr && pipScrub != nullptr
                                                        && !pipWin->property("controlsVisible").toBool()
                                                        && std::abs(pipFrameItem->property("radius").toReal() - expectedPipRadius) < 0.1
                                                        && std::abs(pipTopOv->property("topLeftRadius").toReal() - expectedPipRadius) < 0.1
                                                        && std::abs(pipTopOv->property("topRightRadius").toReal() - expectedPipRadius) < 0.1
                                                        && std::abs(pipTopOv->property("bottomLeftRadius").toReal()) < 0.1
                                                        && std::abs(pipBotOv->property("bottomLeftRadius").toReal() - expectedPipRadius) < 0.1
                                                        && std::abs(pipBotOv->property("bottomRightRadius").toReal() - expectedPipRadius) < 0.1
                                                        && std::abs(pipBotOv->property("topLeftRadius").toReal()) < 0.1,
                                                    "RAV-30 Polish: PipWindow starts with hover controls hidden, applies desktop-aware corner radius to frame & scrims, and exposes scrub bar + transport buttons");

                                                // RAV-30: On tiling compositors (Hyprland/Sway/Niri/i3), PipWindow fills
                                                // edge-to-edge (radius 0, no duplicate outer rim); on floating desktops,
                                                // PipWindow rounds frame, scrims, webView, and outer rim cleanly to 12px.
                                                {
                                                    auto* cfg = Ravel::RavelConfig::instance();
                                                    cfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);
                                                    QCoreApplication::processEvents();
                                                    bool const tilingOk = cfg->isTilingDesktop()
                                                        && std::abs(pipFrameItem->property("radius").toReal()) < 0.1
                                                        && !pipOuterRim->isVisible()
                                                        && std::abs(pipTopOv->property("topLeftRadius").toReal()) < 0.1
                                                        && std::abs(pipBotOv->property("bottomRightRadius").toReal()) < 0.1
                                                        && std::abs(vidWebView->cornerRadius()) < 0.1;

                                                    cfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
                                                    QCoreApplication::processEvents();
                                                    bool const floatingOk = !cfg->isTilingDesktop()
                                                        && std::abs(pipFrameItem->property("radius").toReal() - 12.0) < 0.1
                                                        && pipOuterRim->isVisible() && std::abs(pipOuterRim->property("radius").toReal() - 12.0) < 0.1
                                                        && std::abs(pipTopOv->property("topLeftRadius").toReal() - 12.0) < 0.1
                                                        && std::abs(pipBotOv->property("bottomRightRadius").toReal() - 12.0) < 0.1
                                                        && std::abs(vidWebView->cornerRadius() - 12.0) < 0.1;

                                                    cfg->refreshPlatformCapabilities();
                                                    QCoreApplication::processEvents();
                                                    check(tilingOk && floatingOk,
                                                        "RAV-30: PipWindow uses radius 0 + no outer rim on tilingDesktop and radius 12 + outer rim on floating desktop");
                                                }

                                                // Real MouseMove over PipWindow triggers passive WindowPointerTracker -> controlsVisible == true!
                                                QPointF const pipCenter(pipWin->width() * 0.5, pipWin->height() * 0.5);
                                                QMouseEvent pipHoverEv(QEvent::MouseMove, pipCenter, pipWin->mapToGlobal(pipCenter), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                                QCoreApplication::sendEvent(pipWin, &pipHoverEv);
                                                QCoreApplication::processEvents();
                                                check(pipWin->property("pipHovered").toBool()
                                                        && pipWin->property("controlsVisible").toBool()
                                                        && pipTopOv->opacity() > 0.9
                                                        && pipBotOv->opacity() > 0.9,
                                                    "RAV-30 Polish: moving pointer inside PipWindow reveals top & bottom controls via passive WindowPointerTracker");

                                                // Clicking Play/Pause & Mute buttons inside PipWindow works cleanly!
                                                if (pipPlayBtn && pipMuteBtn) {
                                                    QPointF const playPt = pipPlayBtn->mapToScene(QPointF(pipPlayBtn->width() * 0.5, pipPlayBtn->height() * 0.5));
                                                    QMouseEvent pp(QEvent::MouseButtonPress, playPt, pipWin->mapToGlobal(playPt), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                                                    QMouseEvent pr(QEvent::MouseButtonRelease, playPt, pipWin->mapToGlobal(playPt), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                                                    QCoreApplication::sendEvent(pipWin, &pp);
                                                    QCoreApplication::sendEvent(pipWin, &pr);
                                                    QCoreApplication::processEvents();
                                                    bool const pausedFromPip = !mediaCtrl->pipIsPlaying();
                                                    QCoreApplication::sendEvent(pipWin, &pp);
                                                    QCoreApplication::sendEvent(pipWin, &pr);
                                                    QCoreApplication::processEvents();
                                                    check(pausedFromPip && mediaCtrl->pipIsPlaying(),
                                                        "RAV-30 Polish: clicking PipWindow Play/Pause button toggles playback cleanly");
                                                }

                                                // Resizing PipWindow dynamically resizes the hosted RavelWebViewItem (even if the main
                                                // window resizes in the background!), and close -> reopen restores exact resized size!
                                                int const targetResizeW = std::min(560, expectedMaxW);
                                                int const targetResizeH = std::min(315, expectedMaxH);
                                                pipWin->setWidth(targetResizeW);
                                                pipWin->setHeight(targetResizeH);
                                                QCoreApplication::processEvents();
                                                bool const viewTrackedResize = std::abs(vidWebView->width() - targetResizeW) < 0.5
                                                    && std::abs(vidWebView->height() - targetResizeH) < 0.5;
                                                int const origMainW = rootWindow->width();
                                                rootWindow->setWidth(origMainW + 64);
                                                QCoreApplication::processEvents();
                                                bool const viewUnaffectedByMainResize = std::abs(vidWebView->width() - targetResizeW) < 0.5
                                                    && std::abs(vidWebView->height() - targetResizeH) < 0.5;
                                                rootWindow->setWidth(origMainW);
                                                QCoreApplication::processEvents();
                                                mediaCtrl->exitPip(false);
                                                QCoreApplication::processEvents();
                                                mediaCtrl->enterPip(vidTab);
                                                QCoreApplication::processEvents();
                                                check(viewTrackedResize && viewUnaffectedByMainResize
                                                        && pipWin->isVisible() && pipWin->width() == targetResizeW && pipWin->height() == targetResizeH
                                                        && std::abs(vidWebView->width() - targetResizeW) < 0.5
                                                        && std::abs(vidWebView->height() - targetResizeH) < 0.5,
                                                    "RAV-30 Polish: resizing PipWindow resizes hosted RavelWebViewItem cleanly (unaffected by main-window resize) and restores dimensions across reopen");

                                                // RAV-30 Native xdg_toplevel + Optional Hyprland IPC QML integration:
                                                // (1) Offscreen runs cleanly as pure xdg_toplevel (hyprlandActive == false)
                                                auto* hyprPlacement = pipWin->findChild<Ravel::HyprlandPipPlacement*>(QStringLiteral("hyprlandPipPlacement"));
                                                auto* pipGeomStore = root->findChild<Ravel::PipGeometryStore*>(QStringLiteral("pipGeometryStore"));
                                                check(hyprPlacement != nullptr && pipGeomStore != nullptr
                                                        && !hyprPlacement->hyprlandActive()
                                                        && !pipWin->property("hyprlandPlacementActive").toBool()
                                                        && pipWin->title() == QString::fromUtf8(Ravel::HyprlandPipPlacement::kDefaultPipTitle),
                                                    "RAV-30 HyprlandIPC QML: offscreen falls back cleanly to pure xdg_toplevel with exact PiP window title");

                                                // (2) Mock local Hyprland Unix IPC socket round-trip inside Main.qml + PipWindow.qml:
                                                //     proves on-show [[BATCH]] (setfloating + pin + resize + move), simulated compositor
                                                //     drag capture on hide -> hyprland-global v2 restore across 10 cycles, user-drag
                                                //     cancellation of show poll, RAVEL_DISABLE_HYPRLAND_PIP_IPC=1 fallback, and
                                                //     plain xdg-Wayland no-fake-coords!
                                                if (hyprPlacement && pipGeomStore) {
                                                    QTemporaryDir mockSockDir(QStringLiteral("/tmp/rav-hypr-XXXXXX"));
                                                    QString const mockSockPath = mockSockDir.filePath(QStringLiteral("hypr.sock"));
                                                    int const listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
                                                    sockaddr_un saddr {};
                                                    saddr.sun_family = AF_UNIX;
                                                    QByteArray const sockPathUtf8 = mockSockPath.toLocal8Bit();
                                                    std::memcpy(saddr.sun_path, sockPathUtf8.constData(), static_cast<size_t>(sockPathUtf8.size()) + 1);
                                                    bool const sockReady = listenFd >= 0
                                                        && ::bind(listenFd, reinterpret_cast<sockaddr const*>(&saddr), sizeof(saddr)) == 0
                                                        && ::listen(listenFd, 16) == 0;

                                                    std::mutex mockMtx;
                                                    int mockClientX = 10;
                                                    int mockClientY = 10;
                                                    int mockClientW = 420;
                                                    int mockClientH = 236;
                                                    bool mockFloating = false;
                                                    bool mockPinned = false;
                                                    QVector<QByteArray> receivedBatches;
                                                    std::atomic<bool> stopMock { false };
                                                    qint64 const myPid = QCoreApplication::applicationPid();

                                                    std::thread mockThread;
                                                    if (sockReady) {
                                                        mockThread = std::thread([&]() {
                                                            while (!stopMock.load(std::memory_order_acquire)) {
                                                                struct pollfd pfd {};
                                                                pfd.fd = listenFd;
                                                                pfd.events = POLLIN;
                                                                if (::poll(&pfd, 1, 20) <= 0)
                                                                    continue;
                                                                int const cfd = ::accept(listenFd, nullptr, nullptr);
                                                                if (cfd < 0)
                                                                    continue;
                                                                char reqBuf[2048];
                                                                ssize_t const n = ::recv(cfd, reqBuf, sizeof(reqBuf) - 1, 0);
                                                                QByteArray const req(n > 0 ? reqBuf : "", n > 0 ? static_cast<qsizetype>(n) : 0);
                                                                QByteArray resp = QByteArrayLiteral("ok");
                                                                if (req == "j/monitors") {
                                                                    resp = QByteArrayLiteral(
                                                                        "[{\"name\":\"DP-1\",\"x\":0,\"y\":1080,\"width\":3440,\"height\":1440,"
                                                                        "\"scale\":1.0,\"transform\":0,\"reserved\":[0,0,0,0],\"focused\":true,\"disabled\":false},"
                                                                        "{\"name\":\"DP-2\",\"x\":760,\"y\":0,\"width\":1920,\"height\":1080,"
                                                                        "\"scale\":1.0,\"transform\":0,\"reserved\":[0,0,0,0],\"focused\":false,\"disabled\":false}]");
                                                                } else if (req == "j/clients") {
                                                                    std::lock_guard<std::mutex> lock(mockMtx);
                                                                    resp = QStringLiteral(
                                                                        "[{\"address\":\"0xbeef01\",\"mapped\":true,\"hidden\":false,"
                                                                        "\"at\":[%1,%2],\"size\":[%3,%4],\"floating\":%5,\"pinned\":%6,"
                                                                        "\"pid\":%7,\"title\":\"Picture-in-Picture \\u2014 Ravel\"}]")
                                                                               .arg(mockClientX)
                                                                               .arg(mockClientY)
                                                                               .arg(mockClientW)
                                                                               .arg(mockClientH)
                                                                               .arg(mockFloating ? QStringLiteral("true") : QStringLiteral("false"))
                                                                               .arg(mockPinned ? QStringLiteral("true") : QStringLiteral("false"))
                                                                               .arg(myPid)
                                                                               .toUtf8();
                                                                } else if (req.startsWith("[[BATCH]]")) {
                                                                    std::lock_guard<std::mutex> lock(mockMtx);
                                                                    receivedBatches.append(req);
                                                                    QList<QByteArray> const parts = req.mid(9).split(';');
                                                                    for (QByteArray const& part : parts) {
                                                                        if (part.startsWith("dispatch setfloating ")) {
                                                                            mockFloating = true;
                                                                        } else if (part.startsWith("dispatch pin ")) {
                                                                            mockPinned = !mockPinned;
                                                                        } else if (part.startsWith("dispatch resizewindowpixel exact ")) {
                                                                            QByteArray const args = part.mid(33).split(',').first();
                                                                            QList<QByteArray> const wh = args.split(' ');
                                                                            if (wh.size() == 2) {
                                                                                mockClientW = wh[0].toInt();
                                                                                mockClientH = wh[1].toInt();
                                                                            }
                                                                        } else if (part.startsWith("dispatch movewindowpixel exact ")) {
                                                                            QByteArray const args = part.mid(31).split(',').first();
                                                                            QList<QByteArray> const xy = args.split(' ');
                                                                            if (xy.size() == 2) {
                                                                                mockClientX = xy[0].toInt();
                                                                                mockClientY = xy[1].toInt();
                                                                            }
                                                                        }
                                                                    }
                                                                }
                                                                (void)::send(cfd, resp.constData(), static_cast<size_t>(resp.size()), MSG_NOSIGNAL);
                                                                ::close(cfd);
                                                            }
                                                        });
                                                    }

                                                    mediaCtrl->exitPip(false);
                                                    QCoreApplication::processEvents();
                                                    pipGeomStore->resetToDefaults();
                                                    hyprPlacement->setSimulateWaylandForTesting(true);
                                                    hyprPlacement->setSocketPathOverrideForTesting(mockSockPath);

                                                    // First open: should place at DP-1 bottom-right (3440-420-24=2996, 1080+1440-236-24=2260)
                                                    // with floating=true and pinned=true!
                                                    mediaCtrl->enterPip(vidTab);
                                                    QElapsedTimer waitPlace;
                                                    waitPlace.start();
                                                    while (!hyprPlacement->placementApplied() && waitPlace.elapsed() < 800) {
                                                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                                        QThread::msleep(10);
                                                    }
                                                    // Wait briefly for the dispatched [[BATCH]] thread to hit the mock socket
                                                    waitPlace.restart();
                                                    while (waitPlace.elapsed() < 500) {
                                                        std::lock_guard<std::mutex> lock(mockMtx);
                                                        if (!receivedBatches.isEmpty())
                                                            break;
                                                        QThread::msleep(10);
                                                    }
                                                    bool firstOpenOk = false;
                                                    {
                                                        std::lock_guard<std::mutex> lock(mockMtx);
                                                        firstOpenOk = sockReady && hyprPlacement->hyprlandActive()
                                                            && hyprPlacement->placementApplied()
                                                            && mockFloating && mockPinned
                                                            && mockClientX == 2996 && mockClientY == 2260
                                                            && mockClientW == 420 && mockClientH == 236
                                                            && !pipGeomStore->userPositioned();
                                                    }
                                                    check(firstOpenOk,
                                                        "RAV-30 HyprlandIPC QML: first open floats, pins, and places PiP at focused monitor bottom-right (2996, 2260) via [[BATCH]]");

                                                    // Simulate compositor native drag to DP-2 (900, 140) and resize to 560x316, then hide!
                                                    {
                                                        std::lock_guard<std::mutex> lock(mockMtx);
                                                        mockClientX = 900;
                                                        mockClientY = 140;
                                                        mockClientW = 560;
                                                        mockClientH = 316;
                                                        receivedBatches.clear();
                                                    }
                                                    mediaCtrl->exitPip(false);
                                                    QCoreApplication::processEvents();
                                                    bool const capturedOnHide = pipGeomStore->hasHyprlandGlobalPosition()
                                                        && pipGeomStore->userPositioned()
                                                        && pipGeomStore->x() == 900
                                                        && pipGeomStore->y() == 140
                                                        && pipGeomStore->width() == 560
                                                        && pipGeomStore->height() == 316;

                                                    // Reopen: mock resets client to unpinned/tiled (10,10,420x236); HyprlandPipPlacement must
                                                    // float + pin + restore exact (900, 140, 560x316) on DP-2!
                                                    {
                                                        std::lock_guard<std::mutex> lock(mockMtx);
                                                        mockClientX = 10;
                                                        mockClientY = 10;
                                                        mockClientW = 420;
                                                        mockClientH = 236;
                                                        mockFloating = false;
                                                        mockPinned = false;
                                                    }
                                                    mediaCtrl->enterPip(vidTab);
                                                    waitPlace.restart();
                                                    while (!hyprPlacement->placementApplied() && waitPlace.elapsed() < 800) {
                                                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                                        QThread::msleep(10);
                                                    }
                                                    waitPlace.restart();
                                                    while (waitPlace.elapsed() < 500) {
                                                        std::lock_guard<std::mutex> lock(mockMtx);
                                                        if (!receivedBatches.isEmpty())
                                                            break;
                                                        QThread::msleep(10);
                                                    }
                                                    bool restoredOnDp2 = false;
                                                    {
                                                        std::lock_guard<std::mutex> lock(mockMtx);
                                                        restoredOnDp2 = mockFloating && mockPinned
                                                            && mockClientX == 900 && mockClientY == 140
                                                            && mockClientW == 560 && mockClientH == 316;
                                                    }
                                                    check(capturedOnHide && restoredOnDp2,
                                                        "RAV-30 HyprlandIPC QML: closing PiP captures compositor global (x,y,w,h) and reopening restores exact multi-monitor position & pin");

                                                    // RAVEL_DISABLE_HYPRLAND_PIP_IPC=1 cleanly falls back to pure xdg_toplevel with zero fake coords
                                                    mediaCtrl->exitPip(false);
                                                    QCoreApplication::processEvents();
                                                    pipGeomStore->resetToDefaults();
                                                    QByteArray const prevEnv = qgetenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC");
                                                    qputenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC", "1");
                                                    mediaCtrl->enterPip(vidTab);
                                                    QCoreApplication::processEvents();
                                                    pipWin->setPosition(0, 1080);
                                                    pipWin->setWidth(520);
                                                    pipWin->setHeight(293);
                                                    QCoreApplication::processEvents();
                                                    bool const envDisabledFallback = pipWin->isVisible() && !hyprPlacement->hyprlandActive();
                                                    mediaCtrl->exitPip(false);
                                                    QCoreApplication::processEvents();
                                                    bool const xdgNoFakeCoords = !pipGeomStore->userPositioned()
                                                        && pipGeomStore->positionSpace().isEmpty()
                                                        && pipGeomStore->width() == 520
                                                        && pipGeomStore->height() == 293;
                                                    if (prevEnv.isNull())
                                                        qunsetenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC");
                                                    else
                                                        qputenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC", prevEnv);
                                                    check(envDisabledFallback && xdgNoFakeCoords,
                                                        "RAV-30 HyprlandIPC QML: RAVEL_DISABLE_HYPRLAND_PIP_IPC=1 falls back to pure xdg_toplevel with zero fake coords");

                                                    hyprPlacement->setSocketPathOverrideForTesting(QString());
                                                    hyprPlacement->setSimulateWaylandForTesting(false);
                                                    stopMock.store(true, std::memory_order_release);
                                                    if (mockThread.joinable())
                                                        mockThread.join();
                                                    if (listenFd >= 0)
                                                        ::close(listenFd);

                                                    // Smooth PiP Enter/Exit transition test under motion.mode = "full":
                                                    // Enter starts at (opacity=0, scale=0.94) and animates smoothly to (1.0, 1.0);
                                                    // Exit animates smoothly out (pipTransitionExiting=true keeping video hosted)
                                                    // before hiding PipWindow and restoring tabWebView to WebCanvasFrame!
                                                    {
                                                        Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                                            QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"full\"\n"));
                                                        QCoreApplication::processEvents();
                                                        mediaCtrl->enterPip(vidTab);
                                                        QCoreApplication::processEvents();
                                                        bool const startedHiddenScaled = pipWin->isVisible()
                                                            && pipWin->property("cardOpacity").toReal() <= 0.05
                                                            && std::abs(pipWin->property("cardScale").toReal() - 0.94) < 0.02;
                                                        QElapsedTimer animTimer;
                                                        animTimer.start();
                                                        while ((pipWin->property("cardOpacity").toReal() < 0.99 || pipWin->property("cardScale").toReal() < 0.999)
                                                            && animTimer.elapsed() < 600) {
                                                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                                            QThread::msleep(10);
                                                        }
                                                        bool const enteredSmoothly = pipWin->property("cardOpacity").toReal() >= 0.99
                                                            && pipWin->property("cardScale").toReal() >= 0.999;

                                                        mediaCtrl->exitPip(false);
                                                        QCoreApplication::processEvents();
                                                        bool const exitingKeepsHost = pipWin->isVisible()
                                                            && pipWin->property("pipTransitionExiting").toBool()
                                                            && mediaCtrl->hasPendingPipCssRestoreForTesting()
                                                            && vidWebView != nullptr && vidWebView->pipHosted();
                                                        animTimer.restart();
                                                        while ((pipWin->isVisible() || (vidWebView && vidWebView->pipHosted()))
                                                            && animTimer.elapsed() < 500) {
                                                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                                            QThread::msleep(10);
                                                        }
                                                        bool const exitedCleanly = !pipWin->isVisible()
                                                            && !pipWin->property("pipTransitionExiting").toBool()
                                                            && !mediaCtrl->hasPendingPipCssRestoreForTesting()
                                                            && vidWebView != nullptr && !vidWebView->pipHosted();
                                                        check(startedHiddenScaled && enteredSmoothly && exitingKeepsHost && exitedCleanly,
                                                            "RAV-30: smooth PiP enter (0->1 opacity, 0.94->1.0 scale) and exit (130ms out + deferred CSS restore before unmap/restore) work cleanly under full motion");

                                                        Ravel::RavelConfig::instance()->loadFromTomlStrings(
                                                            QStringLiteral("[chrome]\nmode = \"sidebar\"\n[motion]\nmode = \"off\"\n"));
                                                        QCoreApplication::processEvents();
                                                    }

                                                    // Verify resize handles have clean clearance (zero overlap with Back to Tab, x, or Mute)
                                                    {
                                                        auto* trCorner = pipWin->findChild<QQuickItem*>(QStringLiteral("pipResizeTopRightCorner"));
                                                        auto* tlCorner = pipWin->findChild<QQuickItem*>(QStringLiteral("pipResizeTopLeftCorner"));
                                                        auto* brCorner = pipWin->findChild<QQuickItem*>(QStringLiteral("pipResizeBottomRightCorner"));
                                                        auto* closeBtn = pipWin->findChild<QQuickItem*>(QStringLiteral("pipCloseButton"));
                                                        auto* backBtn = pipWin->findChild<QQuickItem*>(QStringLiteral("pipBackToTabButton"));
                                                        auto* muteBtn = pipWin->findChild<QQuickItem*>(QStringLiteral("pipMuteButton"));
                                                        bool const clearanceOk = trCorner && tlCorner && brCorner && closeBtn && backBtn && muteBtn
                                                            && !tlCorner->mapRectToScene(tlCorner->boundingRect()).intersects(backBtn->mapRectToScene(backBtn->boundingRect()))
                                                            && !trCorner->mapRectToScene(trCorner->boundingRect()).intersects(closeBtn->mapRectToScene(closeBtn->boundingRect()))
                                                            && !brCorner->mapRectToScene(brCorner->boundingRect()).intersects(muteBtn->mapRectToScene(muteBtn->boundingRect()));
                                                        check(clearanceOk,
                                                            "RAV-30: PipWindow corner resize handles keep zero overlap with Back to Tab, Close, and Mute buttons");
                                                    }

                                                    // Clean up test override and restore default PiP state for remaining tests
                                                    pipGeomStore->resetToDefaults();
                                                    mediaCtrl->enterPip(vidTab);
                                                    QCoreApplication::processEvents();
                                                }
                                            }

                                            // Switching back to vidTab closes PipWindow and restores RavelWebViewItem to its WebCanvasFrame slot & size
                                            tabMgr->activateTab(vidTab);
                                            QCoreApplication::processEvents();
                                            check(!mediaCtrl->pipActive() && !pipWin->isVisible()
                                                    && vidWebView != nullptr
                                                    && vidWebView->parentItem() == origParent
                                                    && !vidWebView->pipHosted()
                                                    && std::abs(vidWebView->width() - webCanvas->width()) < 0.5
                                                    && std::abs(vidWebView->height() - webCanvas->height()) < 0.5,
                                                "RAV-30: returning to video tab closes PipWindow and restores RavelWebViewItem parent & main-canvas dimensions seamlessly");

                                            // Manual PiP while viewing vidTab displays the source placeholder card with Return to tab button
                                            auto findVisualChild = [](QQuickItem* parent, QString const& name) -> QQuickItem* {
                                                std::function<QQuickItem*(QQuickItem*)> walk = [&](QQuickItem* node) -> QQuickItem* {
                                                    if (!node)
                                                        return nullptr;
                                                    if (node->objectName() == name)
                                                        return node;
                                                    for (auto* child : node->childItems()) {
                                                        if (auto* found = walk(child))
                                                            return found;
                                                    }
                                                    return nullptr;
                                                };
                                                return walk(parent);
                                            };
                                            mediaCtrl->togglePip();
                                            QCoreApplication::processEvents();
                                            auto* pipPlaceholder = findVisualChild(
                                                webCanvas,
                                                QStringLiteral("pipSourcePlaceholder_%1").arg(vidTab));
                                            check(mediaCtrl->pipActive() && pipWin->isVisible()
                                                    && pipPlaceholder != nullptr && pipPlaceholder->isVisible(),
                                                "RAV-30: manual PiP while viewing video tab shows 'Playing in Picture-in-Picture' placeholder card");

                                            mediaCtrl->returnToPipTab();
                                            QCoreApplication::processEvents();
                                            check(!mediaCtrl->pipActive() && !pipWin->isVisible()
                                                    && (!pipPlaceholder || !pipPlaceholder->isVisible()),
                                                "RAV-30: returnToPipTab closes PipWindow and hides source placeholder card");

                                            // Must-Fix 1 regression: PipWindow close lifecycle vs Main.qml close/quit!
                                            // (a) Closing PipWindow directly while PiP is active & Main.qml is visible rejects close
                                            //     and dismisses PiP cleanly without quitting the main browser window.
                                            mediaCtrl->togglePip();
                                            QCoreApplication::processEvents();
                                            check(mediaCtrl->pipActive() && pipWin->isVisible() && rootWindow->isVisible(),
                                                "RAV-30 close lifecycle (a): PiP re-opened cleanly while Main.qml is visible");
                                            {
                                                QCloseEvent pipDirectClose;
                                                QCoreApplication::sendEvent(pipWin, &pipDirectClose);
                                                QCoreApplication::processEvents();
                                                check(!pipDirectClose.isAccepted()
                                                        && !mediaCtrl->pipActive()
                                                        && !pipWin->isVisible()
                                                        && rootWindow->isVisible()
                                                        && vidWebView != nullptr
                                                        && vidWebView->parentItem() == origParent,
                                                    "RAV-30 close lifecycle (a): WM-closing PipWindow while active rejects close, dismisses PiP, and keeps Main.qml open");
                                            }

                                            // (b) After opening & closing PiP once, closing Main.qml sets mainWindowClosing and
                                            //     allows PipWindow to accept close (never aborting Qt 6 quit!).
                                            {
                                                bool const mainClosed = rootWindow->close();
                                                QCoreApplication::processEvents();
                                                QCloseEvent pipCloseAfterMain;
                                                QCoreApplication::sendEvent(pipWin, &pipCloseAfterMain);
                                                QCoreApplication::processEvents();
                                                check(mainClosed
                                                        && root->property("mainWindowClosing").toBool()
                                                        && !rootWindow->isVisible()
                                                        && pipCloseAfterMain.isAccepted(),
                                                    "RAV-30 close lifecycle (b): after a PiP cycle, closing Main.qml lets PipWindow accept close so Qt 6 quits cleanly");
                                            }

                                            // (c) While PiP is actively open, closing Main.qml exits PiP, restores RavelWebViewItem,
                                            //     and allows PipWindow to accept close cleanly!
                                            rootWindow->show();
                                            QCoreApplication::processEvents();
                                            check(rootWindow->isVisible() && !root->property("mainWindowClosing").toBool(),
                                                "RAV-30 close lifecycle (c): re-showing Main.qml resets mainWindowClosing to false");
                                            mediaCtrl->togglePip();
                                            QCoreApplication::processEvents();
                                            check(mediaCtrl->pipActive() && pipWin->isVisible()
                                                    && vidWebView != nullptr && vidWebView->parentItem() == pipVideoHost,
                                                "RAV-30 close lifecycle (c): PiP is actively open before Main.qml close");
                                            {
                                                bool const mainClosedWhilePip = rootWindow->close();
                                                QCoreApplication::processEvents();
                                                QCloseEvent pipCloseDuringMainQuit;
                                                QCoreApplication::sendEvent(pipWin, &pipCloseDuringMainQuit);
                                                QCoreApplication::processEvents();
                                                check(mainClosedWhilePip
                                                        && root->property("mainWindowClosing").toBool()
                                                        && !rootWindow->isVisible()
                                                        && !mediaCtrl->pipActive()
                                                        && !pipWin->isVisible()
                                                        && vidWebView != nullptr
                                                        && vidWebView->parentItem() == origParent
                                                        && pipCloseDuringMainQuit.isAccepted(),
                                                    "RAV-30 close lifecycle (c): closing Main.qml while PiP is open exits PiP, restores view, and lets PipWindow accept close");
                                            }
                                            rootWindow->show();
                                            QCoreApplication::processEvents();

                                            // Config toggle hides MiniMediaPlayer cleanly
                                            Ravel::RavelConfig::instance()->setMediaMiniPlayer(false);
                                            QCoreApplication::processEvents();
                                            check(!miniPlayer->isVisible(),
                                                "RAV-30: [media] mini_player = false hides MiniMediaPlayer in SidebarTray");

                                            Ravel::RavelConfig::instance()->setMediaMiniPlayer(true);
                                            mediaCtrl->clearMediaStateForTesting();
                                            tabMgr->switchWorkspace(prevWsId2);
                                            tabMgr->deleteWorkspace(mediaWsId);
                                            Ravel::RavelConfig::instance()->setMediaHideWhenWatching(prevHideWhenWatching);
                                            QCoreApplication::processEvents();
                                            check(warnings.isEmpty(),
                                                "RAV-30: MiniMediaPlayer, SidebarTray coexistence, and floating PipWindow emit 0 QML warnings");

                                            // RAV-31: Little Arc Floating Peek Window QML lifecycle, URL nav, Copy URL,
                                            // Esc blur-then-close, Promote to active/chosen Space, geometry persistence,
                                            // and Main.qml close lifecycle (never blocks quit!).
                                            auto* peekWin = root->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
                                            auto* peekGeomStore = root->findChild<Ravel::PeekGeometryStore*>(QStringLiteral("peekGeometryStore"));
                                            check(peekWin != nullptr && peekGeomStore != nullptr,
                                                "RAV-31: Main.qml exposes peekWindow and peekGeometryStore");
                                            if (peekWin && peekGeomStore) {
                                                check(!peekWin->isVisible() && !peekWin->property("peekActive").toBool()
                                                        && peekWin->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) == nullptr,
                                                    "RAV-31: PeekWindow starts hidden with 0 live PeekWebView instances");

                                                // Open PeekWindow with URL
                                                QMetaObject::invokeMethod(
                                                    root,
                                                    "openPeekWindow",
                                                    Q_ARG(QVariant, QStringLiteral("https://example.com/peek-demo")),
                                                    Q_ARG(QVariant, false));
                                                QCoreApplication::processEvents();
                                                auto* peekView = peekWin->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView"));
                                                auto* peekTopBar = peekWin->findChild<QQuickItem*>(QStringLiteral("peekTopBar"));
                                                auto* peekFrameItem = peekWin->findChild<QQuickItem*>(QStringLiteral("peekWindowFrame"));
                                                auto* peekTintItem = peekWin->findChild<QQuickItem*>(QStringLiteral("peekWindowTint"));
                                                auto* peekOuterRim = peekWin->findChild<QQuickItem*>(QStringLiteral("peekWindowOuterRim"));
                                                auto* peekCanvas = peekWin->findChild<QQuickItem*>(QStringLiteral("peekCanvasContainer"));
                                                auto* peekCanvasBg = peekWin->findChild<QQuickItem*>(QStringLiteral("peekCanvasBackdrop"));
                                                auto* peekCanvasRim = peekWin->findChild<QQuickItem*>(QStringLiteral("peekCanvasRim"));
                                                qreal const expectedOuterRadius = Ravel::RavelConfig::instance()->isTilingDesktop() ? 0.0 : 14.0;
                                                check(peekWin->isVisible()
                                                        && peekWin->property("peekActive").toBool()
                                                        && peekView != nullptr
                                                        && peekWin->property("hostLabel").toString() == QStringLiteral("example.com")
                                                        && peekTopBar != nullptr && std::abs(peekTopBar->height() - 40.0) < 0.5
                                                        && peekFrameItem != nullptr && std::abs(peekFrameItem->property("radius").toReal() - expectedOuterRadius) < 0.5
                                                        && peekCanvas != nullptr,
                                                    "RAV-31: openPeekWindow shows 40px frosted top bar, desktop-aware outer frame, live peekWebView, and hostLabel");

                                                // RAV-31 (#bug-01a272be): On tiling compositors (Hyprland/Sway/Niri/i3), outer frame & tint
                                                // must fill edge-to-edge (radius 0, no duplicate outer border); on floating desktops, keep radius 14
                                                // + subtle outer rim; inner web canvas stays crisply inset and rounded in BOTH modes.
                                                {
                                                    auto* cfg = Ravel::RavelConfig::instance();
                                                    qreal const expectedCanvasRadius = static_cast<qreal>(cfg->windowRadius());
                                                    cfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);
                                                    QCoreApplication::processEvents();
                                                    bool const tilingOk = cfg->isTilingDesktop()
                                                        && peekFrameItem != nullptr && std::abs(peekFrameItem->property("radius").toReal() - 0.0) < 0.5
                                                        && peekTintItem != nullptr && std::abs(peekTintItem->property("radius").toReal() - 0.0) < 0.5
                                                        && peekOuterRim != nullptr && !peekOuterRim->isVisible()
                                                        && peekCanvasBg != nullptr && std::abs(peekCanvasBg->property("radius").toReal() - expectedCanvasRadius) < 0.5
                                                        && peekCanvasRim != nullptr && std::abs(peekCanvasRim->property("radius").toReal() - expectedCanvasRadius) < 0.5
                                                        && peekView != nullptr && std::abs(peekView->property("cornerRadius").toReal() - expectedCanvasRadius) < 0.5;

                                                    cfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
                                                    QCoreApplication::processEvents();
                                                    bool const floatingOk = !cfg->isTilingDesktop()
                                                        && peekFrameItem != nullptr && std::abs(peekFrameItem->property("radius").toReal() - 14.0) < 0.5
                                                        && peekTintItem != nullptr && std::abs(peekTintItem->property("radius").toReal() - 14.0) < 0.5
                                                        && peekOuterRim != nullptr && peekOuterRim->isVisible() && std::abs(peekOuterRim->property("radius").toReal() - 14.0) < 0.5
                                                        && peekCanvasBg != nullptr && std::abs(peekCanvasBg->property("radius").toReal() - expectedCanvasRadius) < 0.5
                                                        && peekCanvasRim != nullptr && std::abs(peekCanvasRim->property("radius").toReal() - expectedCanvasRadius) < 0.5
                                                        && peekView != nullptr && std::abs(peekView->property("cornerRadius").toReal() - expectedCanvasRadius) < 0.5;

                                                    cfg->refreshPlatformCapabilities();
                                                    QCoreApplication::processEvents();
                                                    check(tilingOk && floatingOk,
                                                        "RAV-31 (#bug-01a272be): peekWindowFrame.radius is 0 (no outer rim) on tilingDesktop and 14 (with outer rim) on floating desktop while inner canvasRadius stays rounded");
                                                }

                                                // Navigate inside PeekWindow
                                                QMetaObject::invokeMethod(
                                                    peekWin,
                                                    "navigateTo",
                                                    Q_ARG(QVariant, QStringLiteral("https://ravelbrowser.com/guide")));
                                                QCoreApplication::processEvents();
                                                check(peekWin->property("currentUrl").toString().contains(QStringLiteral("ravelbrowser.com/guide"))
                                                        && peekWin->property("hostLabel").toString() == QStringLiteral("ravelbrowser.com"),
                                                    "RAV-31: PeekWindow navigateTo updates currentUrl and hostLabel cleanly");

                                                // Copy URL -> QClipboard + checkmark feedback
                                                QVariant copiedOk;
                                                QMetaObject::invokeMethod(peekWin, "copyCurrentUrl", Q_RETURN_ARG(QVariant, copiedOk));
                                                QCoreApplication::processEvents();
                                                auto* clipboard = QGuiApplication::clipboard();
                                                check(copiedOk.toBool()
                                                        && peekWin->property("copiedFeedback").toBool()
                                                        && clipboard != nullptr
                                                        && clipboard->text().contains(QStringLiteral("ravelbrowser.com/guide")),
                                                    "RAV-31: Copy URL copies current URL to QClipboard and activates checkmark feedback");

                                                // Esc blur-then-close: first Esc blurs focused URL bar without closing Peek; second Esc closes Peek!
                                                {
                                                    QEvent activateEv(QEvent::WindowActivate);
                                                    QCoreApplication::sendEvent(peekWin, &activateEv);
                                                    QCoreApplication::processEvents();
                                                    QMetaObject::invokeMethod(peekWin, "focusUrlBar");
                                                    QCoreApplication::processEvents();
                                                    bool const wasUrlFocused = peekWin->property("urlBarFocused").toBool();
                                                    QMetaObject::invokeMethod(peekWin, "handleEscapeAction");
                                                    QCoreApplication::processEvents();
                                                    bool const stayedOpenAfterBlur = peekWin->isVisible() && !peekWin->property("urlBarFocused").toBool();
                                                    QMetaObject::invokeMethod(peekWin, "handleEscapeAction");
                                                    QCoreApplication::processEvents();
                                                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                                                    QCoreApplication::processEvents();
                                                    check(wasUrlFocused
                                                            && stayedOpenAfterBlur
                                                            && !peekWin->isVisible()
                                                            && !peekWin->property("peekActive").toBool()
                                                            && peekWin->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) == nullptr,
                                                        "RAV-31: Esc blurs focused URL bar without closing Peek, then second Esc dismisses Peek and destroys peekWebView");
                                                }

                                                // Size persistence across reopen (respecting screen's 75% maximumWidth/Height)
                                                QMetaObject::invokeMethod(
                                                    root,
                                                    "openPeekWindow",
                                                    Q_ARG(QVariant, QStringLiteral("https://example.com/resize")),
                                                    Q_ARG(QVariant, false));
                                                QCoreApplication::processEvents();
                                                int const targetResizeW = std::min(1040, std::max(480, peekWin->maximumWidth() - 20));
                                                int const targetResizeH = std::min(700, std::max(360, peekWin->maximumHeight() - 20));
                                                peekWin->setWidth(targetResizeW);
                                                peekWin->setHeight(targetResizeH);
                                                QCoreApplication::processEvents();
                                                QMetaObject::invokeMethod(peekWin, "dismissPeek");
                                                QCoreApplication::processEvents();
                                                QMetaObject::invokeMethod(
                                                    root,
                                                    "openPeekWindow",
                                                    Q_ARG(QVariant, QStringLiteral("https://example.com/reopen")),
                                                    Q_ARG(QVariant, false));
                                                QCoreApplication::processEvents();
                                                check(peekWin->isVisible()
                                                        && peekWin->width() == targetResizeW
                                                        && peekWin->height() == targetResizeH,
                                                    "RAV-31: PeekWindow remembers resized geometry across dismiss & reopen");

                                                // Promote to active Space
                                                int const countBeforePromote = tabMgr->rowCount();
                                                QString const origSpaceId = tabMgr->activeWorkspaceId();
                                                QVariant promotedIdVar;
                                                QMetaObject::invokeMethod(
                                                    peekWin,
                                                    "promoteToSpace",
                                                    Q_RETURN_ARG(QVariant, promotedIdVar),
                                                    Q_ARG(QVariant, origSpaceId));
                                                QCoreApplication::processEvents();
                                                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                                                QCoreApplication::processEvents();
                                                int const promotedId = promotedIdVar.toInt();
                                                check(promotedId > 0
                                                        && tabMgr->rowCount() == countBeforePromote + 1
                                                        && tabMgr->activeTabId() == promotedId
                                                        && tabMgr->tabById(promotedId) != nullptr
                                                        && tabMgr->tabById(promotedId)->workspaceId == origSpaceId
                                                        && tabMgr->tabById(promotedId)->url.contains(QStringLiteral("example.com/reopen"))
                                                        && !peekWin->isVisible()
                                                        && !peekWin->property("peekActive").toBool()
                                                        && peekWin->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) == nullptr,
                                                    "RAV-31: promoteToSpace moves Peek URL into active Space, activates it, and tears down PeekWindow");

                                                // Promote to a NON-ACTIVE chosen Space via the Space picker popover UI
                                                QString const peekSpaceId = tabMgr->createWorkspace(
                                                    QStringLiteral("PeekTarget"), QStringLiteral("P"), QColor(QStringLiteral("#34D399")));
                                                QCoreApplication::processEvents();
                                                check(tabMgr->activeWorkspaceId() == origSpaceId && origSpaceId != peekSpaceId,
                                                    "RAV-31: secondary Space created while original Space stays active");
                                                QMetaObject::invokeMethod(
                                                    root,
                                                    "openPeekWindow",
                                                    Q_ARG(QVariant, QStringLiteral("https://example.com/second-space")),
                                                    Q_ARG(QVariant, false));
                                                QCoreApplication::processEvents();
                                                auto* pickerBtn = peekWin->findChild<QQuickItem*>(QStringLiteral("peekSpacePickerButton"));
                                                check(pickerBtn != nullptr && pickerBtn->isVisible(),
                                                    "RAV-31: Space picker chevron becomes visible when > 1 Space exists");
                                                peekWin->setProperty("spacePickerOpen", true);
                                                QCoreApplication::processEvents();
                                                auto* pickerPopover = peekWin->findChild<QQuickItem*>(QStringLiteral("peekSpacePickerPopover"));
                                                std::function<QQuickItem*(QQuickItem*, QString const&)> findVisualByName =
                                                    [&](QQuickItem* item, QString const& targetName) -> QQuickItem* {
                                                    if (!item)
                                                        return nullptr;
                                                    if (item->objectName() == targetName)
                                                        return item;
                                                    for (auto* child : item->childItems()) {
                                                        if (auto* found = findVisualByName(child, targetName))
                                                            return found;
                                                    }
                                                    return nullptr;
                                                };
                                                auto* secondChoice = findVisualByName(pickerPopover, QStringLiteral("peekSpaceChoice_") + peekSpaceId);
                                                check(pickerPopover != nullptr && pickerPopover->isVisible()
                                                        && secondChoice != nullptr && secondChoice->isVisible(),
                                                    "RAV-31: Space picker popover opens and displays non-active chosen Space item");
                                                if (secondChoice) {
                                                    QPointF const choiceCenter = secondChoice->mapToScene(
                                                        QPointF(secondChoice->width() * 0.5, secondChoice->height() * 0.5));
                                                    QMouseEvent pressEv(
                                                        QEvent::MouseButtonPress,
                                                        choiceCenter,
                                                        peekWin->mapToGlobal(choiceCenter),
                                                        Qt::LeftButton,
                                                        Qt::LeftButton,
                                                        Qt::NoModifier);
                                                    QMouseEvent releaseEv(
                                                        QEvent::MouseButtonRelease,
                                                        choiceCenter,
                                                        peekWin->mapToGlobal(choiceCenter),
                                                        Qt::LeftButton,
                                                        Qt::NoButton,
                                                        Qt::NoModifier);
                                                    QCoreApplication::sendEvent(peekWin, &pressEv);
                                                    QCoreApplication::sendEvent(peekWin, &releaseEv);
                                                    QCoreApplication::processEvents();
                                                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                                                    QCoreApplication::processEvents();
                                                }
                                                int const promotedSecondId = tabMgr->activeTabId();
                                                check(promotedSecondId > 0
                                                        && tabMgr->activeWorkspaceId() == peekSpaceId
                                                        && tabMgr->tabById(promotedSecondId) != nullptr
                                                        && tabMgr->tabById(promotedSecondId)->workspaceId == peekSpaceId
                                                        && tabMgr->tabById(promotedSecondId)->url.contains(QStringLiteral("example.com/second-space"))
                                                        && !peekWin->isVisible()
                                                        && !peekWin->property("peekActive").toBool()
                                                        && !peekWin->property("spacePickerOpen").toBool()
                                                        && peekWin->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) == nullptr,
                                                    "RAV-31: clicking non-active Space in Space picker promotes tab into that Space, switches workspace, and tears down Peek");

                                                // Main-window close lifecycle safety for PeekWindow (never blocks Qt 6 quit!):
                                                // (a) Closing PeekWindow while main window is visible intercepts close & dismisses Peek cleanly.
                                                QMetaObject::invokeMethod(
                                                    root,
                                                    "openPeekWindow",
                                                    Q_ARG(QVariant, QStringLiteral("https://example.com/close-a")),
                                                    Q_ARG(QVariant, false));
                                                QCoreApplication::processEvents();
                                                {
                                                    QCloseEvent peekCloseEv;
                                                    QCoreApplication::sendEvent(peekWin, &peekCloseEv);
                                                    QCoreApplication::processEvents();
                                                    check(!peekCloseEv.isAccepted()
                                                            && !peekWin->isVisible()
                                                            && !peekWin->property("peekActive").toBool()
                                                            && rootWindow->isVisible(),
                                                        "RAV-31 close lifecycle (a): WM close on PeekWindow dismisses Peek without closing Main.qml");
                                                }
                                                // (b) After a Peek cycle, closing Main.qml lets PeekWindow accept close cleanly.
                                                {
                                                    bool const mainClosed = rootWindow->close();
                                                    QCoreApplication::processEvents();
                                                    QCloseEvent peekCloseAfterMain;
                                                    QCoreApplication::sendEvent(peekWin, &peekCloseAfterMain);
                                                    QCoreApplication::processEvents();
                                                    check(mainClosed
                                                            && root->property("mainWindowClosing").toBool()
                                                            && !rootWindow->isVisible()
                                                            && peekCloseAfterMain.isAccepted(),
                                                        "RAV-31 close lifecycle (b): after a Peek cycle, closing Main.qml lets PeekWindow accept close cleanly");
                                                }
                                                // (c) Closing Main.qml while PeekWindow is actively open tears down Peek and accepts close cleanly.
                                                rootWindow->show();
                                                QCoreApplication::processEvents();
                                                QMetaObject::invokeMethod(
                                                    root,
                                                    "openPeekWindow",
                                                    Q_ARG(QVariant, QStringLiteral("https://example.com/close-c")),
                                                    Q_ARG(QVariant, false));
                                                QCoreApplication::processEvents();
                                                check(peekWin->isVisible() && peekWin->property("peekActive").toBool(),
                                                    "RAV-31 close lifecycle (c): PeekWindow is actively open before Main.qml close");
                                                {
                                                    bool const mainClosedWhilePeek = rootWindow->close();
                                                    QCoreApplication::processEvents();
                                                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                                                    QCoreApplication::processEvents();
                                                    QCloseEvent peekCloseDuringQuit;
                                                    QCoreApplication::sendEvent(peekWin, &peekCloseDuringQuit);
                                                    QCoreApplication::processEvents();
                                                    check(mainClosedWhilePeek
                                                            && root->property("mainWindowClosing").toBool()
                                                            && !rootWindow->isVisible()
                                                            && !peekWin->isVisible()
                                                            && !peekWin->property("peekActive").toBool()
                                                            && peekWin->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) == nullptr
                                                            && peekCloseDuringQuit.isAccepted(),
                                                        "RAV-31 close lifecycle (c): closing Main.qml while Peek is open tears down Peek and lets PeekWindow accept close");
                                                }
                                                rootWindow->show();
                                                QCoreApplication::processEvents();

                                                // [peek] enabled = false routes openPeekWindow cleanly into a main-window tab instead of PeekWindow.
                                                Ravel::RavelConfig::instance()->setPeekEnabled(false);
                                                int const tabsBeforeDisabled = tabMgr->rowCount();
                                                QMetaObject::invokeMethod(
                                                    root,
                                                    "openPeekWindow",
                                                    Q_ARG(QVariant, QStringLiteral("https://example.com/disabled-fallback")),
                                                    Q_ARG(QVariant, false));
                                                QCoreApplication::processEvents();
                                                check(!peekWin->isVisible()
                                                        && tabMgr->rowCount() == tabsBeforeDisabled + 1
                                                        && tabMgr->activeUrl().contains(QStringLiteral("disabled-fallback")),
                                                    "RAV-31: [peek] enabled = false opens URL in main window tab instead of PeekWindow");

                                                Ravel::RavelConfig::instance()->setPeekEnabled(true);
                                                peekGeomStore->resetToDefaults();
                                                tabMgr->closeTab(promotedId);
                                                tabMgr->switchWorkspace(origSpaceId);
                                                tabMgr->deleteWorkspace(peekSpaceId);
                                                QCoreApplication::processEvents();
                                                check(warnings.isEmpty(),
                                                    "RAV-31: PeekWindow lifecycle, URL nav, Copy URL, Promote to Space, and close tests emit 0 QML warnings");
                                            }

                                            // RAV-6 QML UI checks: 1-click theme toggle, EssentialTile essential_glow modes,
                                            // TabRow & UrlPill fallback context menus, and ToastBanner action / warning states.
                                            {
                                                auto* ravelCfg = Ravel::RavelConfig::instance();
                                                ravelCfg->loadFromTomlStrings(QString());
                                                QCoreApplication::processEvents();

                                                // (a) TopUtilityRow App Menu (`···`) replaces permanent BottomStrip theme/settings buttons
                                                //     and RavelConfig.cycleThemeMode still cycles system -> dark -> light -> system.
                                                auto* appMenuBtn = root->findChild<QQuickItem*>(QStringLiteral("appMenuButton"));
                                                check(appMenuBtn != nullptr, "RAV-6 / RAV-36 QML: TopUtilityRow exposes quiet appMenuButton");
                                                check(root->findChild<QQuickItem*>(QStringLiteral("themeModeToggleButton")) == nullptr
                                                        && root->findChild<QQuickItem*>(QStringLiteral("settingsButton")) == nullptr,
                                                    "RAV-36 QML: permanent themeModeToggleButton and settingsButton removed from BottomStrip");
                                                check(ravelCfg->themeMode() == QStringLiteral("system"),
                                                    "RAV-6 QML: initial themeMode is system");
                                                ravelCfg->cycleThemeMode();
                                                check(ravelCfg->themeMode() == QStringLiteral("dark") && ravelCfg->darkMode(),
                                                    "RAV-6 QML: cycleThemeMode switches system -> dark");
                                                ravelCfg->cycleThemeMode();
                                                check(ravelCfg->themeMode() == QStringLiteral("light") && !ravelCfg->darkMode(),
                                                    "RAV-6 QML: cycleThemeMode switches dark -> light");
                                                ravelCfg->cycleThemeMode();
                                                check(ravelCfg->themeMode() == QStringLiteral("system"),
                                                    "RAV-6 QML: cycleThemeMode switches light -> system");

                                                // (b) EssentialTile + TileSurface react live to all 4 [tabs] essential_glow modes.
                                                int const essTabId = tabMgr->createTab(QStringLiteral("https://ravelbrowser.com/ess"), true);
                                                tabMgr->setTabEssential(essTabId, true);
                                                QCoreApplication::processEvents();
                                                auto* essGrid = root->findChild<QQuickItem*>(QStringLiteral("essentialsGrid"));
                                                QQuickItem* tileSurface = nullptr;
                                                if (essGrid) {
                                                    QVariant tileVar;
                                                    QMetaObject::invokeMethod(essGrid, "tileAt", Q_RETURN_ARG(QVariant, tileVar), Q_ARG(QVariant, 0));
                                                    if (auto* tile0 = qobject_cast<QQuickItem*>(tileVar.value<QObject*>()))
                                                        tileSurface = tile0->findChild<QQuickItem*>(QStringLiteral("tileSurface"));
                                                }
                                                check(tileSurface != nullptr, "RAV-6 QML: EssentialTile creates TileSurface");
                                                if (tileSurface) {
                                                    ravelCfg->setEssentialGlow(QStringLiteral("favicon"));
                                                    QCoreApplication::processEvents();
                                                    check(tileSurface->property("glowEnabled").toBool(),
                                                        "RAV-6 QML: essential_glow=favicon enables TileSurface glow");
                                                    ravelCfg->setEssentialGlow(QStringLiteral("workspace"));
                                                    QCoreApplication::processEvents();
                                                    check(tileSurface->property("glowEnabled").toBool(),
                                                        "RAV-6 QML: essential_glow=workspace enables TileSurface glow");
                                                    ravelCfg->setEssentialGlow(QStringLiteral("os-theme"));
                                                    QCoreApplication::processEvents();
                                                    check(tileSurface->property("glowEnabled").toBool(),
                                                        "RAV-6 QML: essential_glow=os-theme enables TileSurface glow");
                                                    ravelCfg->setEssentialGlow(QStringLiteral("none"));
                                                    QCoreApplication::processEvents();
                                                    check(!tileSurface->property("glowEnabled").toBool(),
                                                        "RAV-6 QML: essential_glow=none disables TileSurface jewel ring for quiet glass");
                                                    ravelCfg->setEssentialGlow(QStringLiteral("favicon"));
                                                }
                                                tabMgr->closeTab(essTabId);
                                                QCoreApplication::processEvents();

                                                // (c) UrlPill right-click menu exposes Fallback Browser + Appearance items.
                                                auto* urlPillItem = root->findChild<QQuickItem*>(QStringLiteral("urlPill"));
                                                auto* urlMenu = root->findChild<QObject*>(QStringLiteral("urlPillContextMenu"));
                                                check(urlPillItem != nullptr && urlMenu != nullptr,
                                                    "RAV-6 QML: UrlPill exposes urlPillContextMenu PopoverCard");
                                                if (urlPillItem && urlMenu) {
                                                    int const fbTab = tabMgr->createTab(QStringLiteral("https://netflix.com/browse"), true);
                                                    QCoreApplication::processEvents();
                                                    QMetaObject::invokeMethod(
                                                        urlPillItem,
                                                        "openUrlContextMenu",
                                                        Q_ARG(QVariant, 10.0),
                                                        Q_ARG(QVariant, 10.0));
                                                    QCoreApplication::processEvents();
                                                    QVariantList const items = urlMenu->property("menuItems").toList();
                                                    bool hasOpenFallback = false;
                                                    bool hasToggleDomain = false;
                                                    bool hasThemeDark = false;
                                                    for (QVariant const& entry : items) {
                                                        QVariantMap const m = entry.toMap();
                                                        QString const id = m.value(QStringLiteral("id")).toString();
                                                        if (id == QStringLiteral("open-fallback"))
                                                            hasOpenFallback = true;
                                                        if (id == QStringLiteral("toggle-fallback-domain"))
                                                            hasToggleDomain = true;
                                                        if (id == QStringLiteral("theme-dark"))
                                                            hasThemeDark = true;
                                                    }
                                                    check(hasOpenFallback && hasToggleDomain && hasThemeDark,
                                                        "RAV-6 QML: UrlPill context menu exposes Open in Fallback Browser, Always Open domain toggle, and Theme switcher");
                                                    QMetaObject::invokeMethod(urlMenu, "close");
                                                    tabMgr->closeTab(fbTab);
                                                    QCoreApplication::processEvents();
                                                }

                                                // (d) FallbackToastBanner reacts to FallbackLauncher signals cleanly, and
                                                //     "Keep in Ravel" / "Disable for site" after a middle-click auto-redirect
                                                //     leaves the active tab untouched and opens in a new background tab inside the source folder!
                                                auto* fbToast = root->findChild<QQuickItem*>(QStringLiteral("fallbackToastBanner"));
                                                check(fbToast != nullptr, "RAV-6 QML: Main.qml hosts fallbackToastBanner");
                                                if (fbToast) {
                                                    QString const fbFolderId = tabMgr->createGroup(QStringLiteral("Media"), /*isPinned=*/true);
                                                    int const ytTabId = tabMgr->createTabInGroup(fbFolderId, QStringLiteral("https://youtube.com"), true);
                                                    QCoreApplication::processEvents();
                                                    int const countBeforeKeep = tabMgr->rowCount();

                                                    ravelCfg->loadFromTomlStrings(QStringLiteral(
                                                        "[fallback]\ndomains = [\"netflix.com\"]\nauto_redirect = true\n"));
                                                    emit Ravel::FallbackLauncher::instance()->fallbackLaunched(
                                                        QStringLiteral("netflix.com"),
                                                        QStringLiteral("Firefox"),
                                                        QStringLiteral("https://netflix.com/watch/77"),
                                                        /*wasAutoRedirect=*/true,
                                                        /*fromNewTab=*/true,
                                                        /*sourceTabId=*/ytTabId,
                                                        /*activateNewTab=*/false);
                                                    QCoreApplication::processEvents();
                                                    check(fbToast->property("showing").toBool()
                                                            && fbToast->property("message").toString().contains(QStringLiteral("netflix.com"))
                                                            && fbToast->property("message").toString().contains(QStringLiteral("Firefox"))
                                                            && fbToast->property("primaryActionLabel").toString() == QStringLiteral("Keep in Ravel")
                                                            && fbToast->property("secondaryActionLabel").toString() == QStringLiteral("Disable for site"),
                                                        "RAV-6 QML: fallbackToastBanner displays host, browser name, Keep in Ravel, and Disable for site actions");

                                                    // Trigger "Keep in Ravel" -> must NOT overwrite youtube.com; opens background tab in Media folder!
                                                    QMetaObject::invokeMethod(fbToast, "primaryActionClicked");
                                                    QCoreApplication::processEvents();
                                                    int const ytIdx = tabMgr->indexOfTab(ytTabId);
                                                    auto const* keptTab = tabMgr->tabAt(ytIdx + 1);
                                                    check(tabMgr->rowCount() == countBeforeKeep + 1
                                                            && tabMgr->activeTabId() == ytTabId
                                                            && tabMgr->activeUrl() == QStringLiteral("https://youtube.com")
                                                            && keptTab != nullptr
                                                            && keptTab->url == QStringLiteral("https://netflix.com/watch/77")
                                                            && keptTab->groupId == fbFolderId
                                                            && keptTab->isPinned,
                                                        "RAV-6 QML: Keep in Ravel after middle-click auto-redirect preserves active tab and opens new background tab inside source folder");

                                                    // Trigger "Disable for site" after another middle-click auto-redirect -> removes rule & opens background tab in Media!
                                                    int const countBeforeDisable = tabMgr->rowCount();
                                                    emit Ravel::FallbackLauncher::instance()->fallbackLaunched(
                                                        QStringLiteral("netflix.com"),
                                                        QStringLiteral("Firefox"),
                                                        QStringLiteral("https://netflix.com/watch/88"),
                                                        /*wasAutoRedirect=*/true,
                                                        /*fromNewTab=*/true,
                                                        /*sourceTabId=*/ytTabId,
                                                        /*activateNewTab=*/false);
                                                    QCoreApplication::processEvents();
                                                    QMetaObject::invokeMethod(fbToast, "secondaryActionClicked");
                                                    QCoreApplication::processEvents();
                                                    auto const* disabledTab = tabMgr->tabAt(tabMgr->indexOfTab(ytTabId) + 2);
                                                    check(!Ravel::FallbackLauncher::instance()->matchesConfiguredDomain(QStringLiteral("https://netflix.com"))
                                                            && tabMgr->rowCount() == countBeforeDisable + 1
                                                            && tabMgr->activeTabId() == ytTabId
                                                            && tabMgr->activeUrl() == QStringLiteral("https://youtube.com")
                                                            && disabledTab != nullptr
                                                            && disabledTab->url == QStringLiteral("https://netflix.com/watch/88")
                                                            && disabledTab->groupId == fbFolderId
                                                            && disabledTab->isPinned,
                                                        "RAV-6 QML: Disable for site after middle-click auto-redirect disables rule, keeps active tab, and opens background tab inside source folder");

                                                    tabMgr->closeGroup(fbFolderId);
                                                    ravelCfg->loadFromTomlStrings(QString());
                                                    QMetaObject::invokeMethod(fbToast, "dismiss");
                                                    QCoreApplication::processEvents();
                                                }

                                                check(warnings.isEmpty(),
                                                    "RAV-6 QML: all theme, essential_glow, fallback menu, and toast tests emit 0 QML warnings");
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // RAV-34: Wonder Icons & 120fps micro-motion verification (§8.2)
                {
                    auto waitUntilRav34 = [](auto&& pred, int timeoutMs) -> bool {
                        QElapsedTimer timer;
                        timer.start();
                        while (timer.elapsed() < timeoutMs) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                            if (pred())
                                return true;
                            QThread::msleep(8);
                        }
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        return pred();
                    };

                    auto* ravelCfg = Ravel::RavelConfig::instance();
                    auto* appMenuIcon = root->findChild<QQuickItem*>(QStringLiteral("appMenuButtonIcon"));
                    auto* reloadIcon = root->findChild<QQuickItem*>(QStringLiteral("reloadButtonIcon"));
                    auto* sidebarIcon = root->findChild<QQuickItem*>(QStringLiteral("sidebarToggleButtonIcon"));
                    auto* backIcon = root->findChild<QQuickItem*>(QStringLiteral("backButtonIcon"));
                    auto* forwardIcon = root->findChild<QQuickItem*>(QStringLiteral("forwardButtonIcon"));
                    auto* downloadIcon = root->findChild<QQuickItem*>(QStringLiteral("downloadsButtonIcon"));
                    auto* newWsIcon = root->findChild<QQuickItem*>(QStringLiteral("newWorkspaceButtonIcon"));
                    auto* miniPlayIcon = root->findChild<QQuickItem*>(QStringLiteral("miniPlayerPlayPauseButtonIcon"));

                    // Create a folder group in a clean workspace so groupFolderIcon_<id> is materialized at top of SidebarList
                    QString const prevWsRav34 = tabMgr->activeWorkspaceId();
                    QString const rav34WsId = tabMgr->createWorkspace(QStringLiteral("WonderSpace"), QStringLiteral("W"));
                    tabMgr->switchWorkspace(rav34WsId);
                    QString const rav34GroupId = tabMgr->createGroup(QStringLiteral("WonderGroup"), /*isPinned=*/true);
                    int const rav34TabId = tabMgr->createTabInGroup(rav34GroupId, QStringLiteral("https://wonder.ravel.test"), true);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    if (auto* lv = root->findChild<QQuickItem*>(QStringLiteral("tabList")))
                        QMetaObject::invokeMethod(lv, "forceLayout");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    std::function<QQuickItem*(QQuickItem*, QString const&)> findVisualRav34;
                    findVisualRav34 = [&](QQuickItem* node, QString const& objName) -> QQuickItem* {
                        if (!node)
                            return nullptr;
                        if (node->objectName() == objName)
                            return node;
                        for (QQuickItem* child : node->childItems()) {
                            if (auto* hit = findVisualRav34(child, objName))
                                return hit;
                        }
                        return nullptr;
                    };
                    auto* tabListItem = root->findChild<QQuickItem*>(QStringLiteral("tabList"));
                    auto* folderIcon = findVisualRav34(tabListItem, QStringLiteral("groupFolderIcon_") + rav34GroupId);

                    // Check 1: Every host exposes its icon and every WonderIcon in the tree is valid
                    check(appMenuIcon && reloadIcon && sidebarIcon && backIcon && forwardIcon && downloadIcon
                            && newWsIcon && miniPlayIcon && folderIcon,
                        "RAV-34 #1: all primary chrome, folder, and media hosts expose their animated/Wonder icon objectNames");

                    int wonderIconCount = 0;
                    int invalidWonderIconCount = 0;
                    for (auto* item : root->findChildren<QQuickItem*>()) {
                        QString const cls = QString::fromLatin1(item->metaObject()->className());
                        if (cls.startsWith(QLatin1String("WonderIcon"))) {
                            ++wonderIconCount;
                            if (!item->property("valid").toBool())
                                ++invalidWonderIconCount;
                        }
                    }
                    check(wonderIconCount >= 10 && invalidWonderIconCount == 0,
                        "RAV-34 #1: every instantiated WonderIcon in Main.qml tree has valid == true");

                    // Also verify PeekWindow & PipWindow icons directly via QML components
                    auto* peekCopyIcon = root->findChild<QQuickItem*>(QStringLiteral("peekCopyButtonIcon"));
                    auto* pipPlayIcon = root->findChild<QQuickItem*>(QStringLiteral("pipPlayPauseButtonIcon"));
                    // Open/close check if lazily instantiated via Loader
                    if (!peekCopyIcon) {
                        QQmlComponent peekComp(&engine, QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/PeekWindow.qml")));
                        std::unique_ptr<QObject> peekObj(peekComp.create());
                        check(peekObj != nullptr && peekObj->findChild<QQuickItem*>(QStringLiteral("peekCopyButtonIcon")) != nullptr,
                            "RAV-34 #1: PeekWindow exposes peekCopyButtonIcon");
                    }
                    if (!pipPlayIcon) {
                        QQmlComponent pipComp(&engine, QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/PipWindow.qml")));
                        std::unique_ptr<QObject> pipObj(pipComp.create());
                        check(pipObj != nullptr && pipObj->findChild<QQuickItem*>(QStringLiteral("pipPlayPauseButtonIcon")) != nullptr,
                            "RAV-34 #1: PipWindow exposes pipPlayPauseButtonIcon");
                    }

                    // Check 6 baseline: record host button geometries before animations
                    QStringList const hostNames = {
                        QStringLiteral("appMenuButton"),
                        QStringLiteral("sidebarToggleButton"),
                        QStringLiteral("backButton"),
                        QStringLiteral("forwardButton"),
                        QStringLiteral("reloadButton"),
                        QStringLiteral("downloadsButton"),
                        QStringLiteral("newWorkspaceButton"),
                    };
                    QHash<QString, QRectF> beforeRects;
                    for (QString const& hn : hostNames) {
                        if (auto* btn = root->findChild<QQuickItem*>(hn))
                            beforeRects.insert(hn, QRectF(btn->x(), btn->y(), btn->width(), btn->height()));
                    }

                    if (appMenuIcon && reloadIcon && sidebarIcon && backIcon && forwardIcon && downloadIcon
                        && newWsIcon && miniPlayIcon && folderIcon) {
                        // Check 2: Reduced/off snap in 0ms
                        ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        bool const wasExpanded = folderIcon->property("open").toBool();
                        tabMgr->toggleGroupExpanded(rav34GroupId);
                        ravelCfg->setSidebarCollapsed(true);
                        reloadIcon->setProperty("loading", true);
                        reloadIcon->setProperty("hovered", false);
                        miniPlayIcon->setProperty("playing", true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        qreal const offFolderProg = folderIcon->property("progress").toReal();
                        qreal const offBarX = sidebarIcon->property("barX").toReal();
                        qreal const offRestBarX = sidebarIcon->property("restBarX").toReal();
                        bool const offBarValid = qFuzzyCompare(offBarX, offRestBarX)
                            && (qFuzzyCompare(offBarX, 5.5) || qFuzzyCompare(offBarX, 9.0)
                                || qFuzzyCompare(offBarX, 15.0) || qFuzzyCompare(offBarX, 18.5));
                        bool const offOk = !folderIcon->property("animating").toBool()
                            && !sidebarIcon->property("animating").toBool()
                            && !reloadIcon->property("animating").toBool()
                            && !miniPlayIcon->property("animating").toBool()
                            && (qFuzzyIsNull(offFolderProg) || qFuzzyCompare(offFolderProg + 1.0, 2.0))
                            && (folderIcon->property("open").toBool() != wasExpanded)
                            && offBarValid
                            && qFuzzyIsNull(reloadIcon->property("angle").toReal())
                            && !reloadIcon->property("spinning").toBool()
                            && reloadIcon->property("showingStop").toBool()
                            && qFuzzyCompare(miniPlayIcon->property("progress").toReal() + 1.0, 2.0);
                        check(offOk,
                            "RAV-34 #2: motion.mode=off snaps all animated icons in 0ms to exact rest readouts");

                        // Check 5: Transient suppression under mode = "reduced"
                        ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"reduced\"\n"));
                        reloadIcon->setProperty("loading", false);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        backIcon->setProperty("enabled", true);
                        QMetaObject::invokeMethod(backIcon, "impulse");
                        QMetaObject::invokeMethod(downloadIcon, "pulse");
                        QMetaObject::invokeMethod(newWsIcon, "impulse");
                        QMetaObject::invokeMethod(reloadIcon, "impulse");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        check(!backIcon->property("animating").toBool()
                                && !downloadIcon->property("animating").toBool()
                                && !newWsIcon->property("animating").toBool()
                                && !reloadIcon->property("animating").toBool()
                                && qFuzzyIsNull(backIcon->property("offsetX").toReal())
                                && qFuzzyIsNull(downloadIcon->property("arrowOffsetY").toReal())
                                && qFuzzyIsNull(newWsIcon->property("angle").toReal())
                                && qFuzzyIsNull(reloadIcon->property("angle").toReal()),
                            "RAV-34 #5: motion.mode=reduced suppresses all transient impulses/pulses");

                        // Check 3: Full motion completes cleanly to pixel-exact rest poses
                        ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        tabMgr->toggleGroupExpanded(rav34GroupId);
                        ravelCfg->setSidebarCollapsed(false);
                        miniPlayIcon->setProperty("playing", false);
                        QMetaObject::invokeMethod(newWsIcon, "impulse");
                        QMetaObject::invokeMethod(downloadIcon, "pulse");

                        bool const fullCompleted = waitUntilRav34([&]() {
                            return !folderIcon->property("animating").toBool()
                                && !sidebarIcon->property("animating").toBool()
                                && !miniPlayIcon->property("animating").toBool()
                                && !newWsIcon->property("animating").toBool()
                                && !downloadIcon->property("animating").toBool();
                        }, 2000);

                        qreal const fullFolderProg = folderIcon->property("progress").toReal();
                        qreal const fullBarX = sidebarIcon->property("barX").toReal();
                        qreal const fullRestBarX = sidebarIcon->property("restBarX").toReal();
                        bool const fullBarValid = qFuzzyCompare(fullBarX, fullRestBarX)
                            && (qFuzzyCompare(fullBarX, 5.5) || qFuzzyCompare(fullBarX, 9.0)
                                || qFuzzyCompare(fullBarX, 15.0) || qFuzzyCompare(fullBarX, 18.5));
                        check(fullCompleted
                                && (qFuzzyIsNull(fullFolderProg) || qFuzzyCompare(fullFolderProg + 1.0, 2.0))
                                && fullBarValid
                                && qFuzzyIsNull(miniPlayIcon->property("progress").toReal())
                                && qFuzzyIsNull(newWsIcon->property("angle").toReal())
                                && qFuzzyIsNull(downloadIcon->property("arrowOffsetY").toReal()),
                            "RAV-34 #3: motion.mode=full completes within deadline to exact rest readouts");

                        // Check 4: Reload loop gating under live motion-mode switching
                        reloadIcon->setProperty("hovered", false);
                        reloadIcon->setProperty("loading", true);
                        bool const loopStarted = waitUntilRav34([&]() {
                            return reloadIcon->property("spinning").toBool()
                                && !reloadIcon->property("showingStop").toBool();
                        }, 1000);

                        ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        bool const loopStoppedInOff = !reloadIcon->property("spinning").toBool()
                            && qFuzzyIsNull(reloadIcon->property("angle").toReal())
                            && reloadIcon->property("showingStop").toBool();

                        ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        reloadIcon->setProperty("loading", false);
                        bool const loopSettled = waitUntilRav34([&]() {
                            return !reloadIcon->property("animating").toBool()
                                && qFuzzyIsNull(reloadIcon->property("angle").toReal());
                        }, 1500);
                        check(loopStarted && loopStoppedInOff && loopSettled,
                            "RAV-34 #4: AnimatedReloadIcon loop gates cleanly off under reducedMotion and settles upright");

                        // Check 6: Zero layout shift & fixed implicitWidth == opticalSize
                        bool layoutUnchanged = true;
                        for (QString const& hn : hostNames) {
                            if (auto* btn = root->findChild<QQuickItem*>(hn)) {
                                QRectF const afterRect(btn->x(), btn->y(), btn->width(), btn->height());
                                if (afterRect != beforeRects.value(hn))
                                    layoutUnchanged = false;
                            }
                        }
                        bool const fixedBoxes = qFuzzyCompare(appMenuIcon->implicitWidth(), appMenuIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(reloadIcon->implicitWidth(), reloadIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(sidebarIcon->implicitWidth(), sidebarIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(backIcon->implicitWidth(), backIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(forwardIcon->implicitWidth(), forwardIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(downloadIcon->implicitWidth(), downloadIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(newWsIcon->implicitWidth(), newWsIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(folderIcon->implicitWidth(), folderIcon->property("opticalSize").toReal())
                            && qFuzzyCompare(miniPlayIcon->implicitWidth(), miniPlayIcon->property("opticalSize").toReal());
                        check(layoutUnchanged && fixedBoxes,
                            "RAV-34 #6: zero layout shift on all host buttons and fixed opticalSize boxes");
                    }

                    // Cleanup synthetic RAV-34 group/tab/workspace & restore default config
                    tabMgr->closeTab(rav34TabId);
                    tabMgr->closeGroup(rav34GroupId);
                    tabMgr->switchWorkspace(prevWsRav34);
                    tabMgr->deleteWorkspace(rav34WsId);
                    ravelCfg->loadFromTomlStrings(QString());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    // RAV-36: Minimal BottomStrip hover-reveal & TopUtilityRow App Menu (`···`) verification
                    {
                        auto* bottomStripItem = root->findChild<QQuickItem*>(QStringLiteral("bottomStrip"));
                        auto* dlBtn = root->findChild<QQuickItem*>(QStringLiteral("downloadsButton"));
                        auto* newWsBtn = root->findChild<QQuickItem*>(QStringLiteral("newWorkspaceButton"));
                        auto* spaceSw = root->findChild<QQuickItem*>(QStringLiteral("spaceSwitcher"));
                        auto* topUtil = root->findChild<QQuickItem*>(QStringLiteral("topUtilityRow"));
                        auto* appMenuBtnItem = root->findChild<QQuickItem*>(QStringLiteral("appMenuButton"));
                        auto* appMenuPopup = root->findChild<QObject*>(QStringLiteral("appMenuPopover"));
                        auto* sidebarItemObj = root->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                        auto* chromeHostObj = root->findChild<QQuickItem*>(QStringLiteral("chromeHost"));

                        check(bottomStripItem && dlBtn && newWsBtn && spaceSw && topUtil && appMenuBtnItem && appMenuPopup,
                            "RAV-36: minimal BottomStrip and TopUtilityRow app menu controls exist");

                        if (bottomStripItem && dlBtn && newWsBtn && spaceSw && topUtil && appMenuBtnItem && appMenuPopup) {
                            // Use reduced motion for crisp deterministic opacity assertions first, then full motion
                            ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                            // At rest: only SpaceSwitcher is visible; downloads & newWorkspace are hidden & disabled
                            QRectF const spaceRestRect(spaceSw->x(), spaceSw->y(), spaceSw->width(), spaceSw->height());
                            check(!dlBtn->isVisible() && !dlBtn->isEnabled() && qFuzzyIsNull(dlBtn->opacity())
                                    && !newWsBtn->isVisible() && !newWsBtn->isEnabled() && qFuzzyIsNull(newWsBtn->opacity())
                                    && spaceSw->isVisible(),
                                "RAV-36: BottomStrip at rest hides downloadsButton and newWorkspaceButton while showing centered SpaceSwitcher");

                            // Hover BottomStrip -> reveals both buttons with ZERO shift of SpaceSwitcher
                            bottomStripItem->setProperty("hoveredForTesting", true);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            QRectF const spaceHoverRect(spaceSw->x(), spaceSw->y(), spaceSw->width(), spaceSw->height());
                            check(dlBtn->isVisible() && dlBtn->isEnabled() && qFuzzyCompare(dlBtn->opacity(), 1.0)
                                    && newWsBtn->isVisible() && newWsBtn->isEnabled() && qFuzzyCompare(newWsBtn->opacity(), 1.0)
                                    && spaceHoverRect == spaceRestRect,
                                "RAV-36: hovering BottomStrip reveals downloads & newWorkspace without shifting SpaceSwitcher");

                            // Unhover + untouched downloads -> only downloadsButton stays revealed
                            bottomStripItem->setProperty("hoveredForTesting", false);
                            bottomStripItem->setProperty("hasUntouchedDownloads", true);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            check(dlBtn->isVisible() && dlBtn->isEnabled()
                                    && !newWsBtn->isVisible() && !newWsBtn->isEnabled(),
                                "RAV-36: hasUntouchedDownloads keeps downloadsButton revealed at rest while newWorkspaceButton stays hidden");
                            bottomStripItem->setProperty("hasUntouchedDownloads", false);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            check(!dlBtn->isVisible() && !newWsBtn->isVisible(),
                                "RAV-36: clearing hasUntouchedDownloads returns BottomStrip to clean rest state");

                            // Top-left `···` App Menu opens PopoverCard, sets hasOpenOverlay chain, supports live Theme submenu keepOpen
                            ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            QMetaObject::invokeMethod(topUtil, "openAppMenu");
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                            bool const menuOpen = appMenuPopup->property("visible").toBool();
                            bool const overlayChain = topUtil->property("hasOpenOverlay").toBool()
                                && (!sidebarItemObj || sidebarItemObj->property("hasOpenOverlay").toBool())
                                && (!chromeHostObj || chromeHostObj->property("canvasHasOpenOverlay").toBool());
                            QVariantList const menuItems = appMenuPopup->property("menuItems").toList();
                            bool hasSettings = false, hasThemeSub = false, hasPalette = false, hasPeek = false;
                            bool hasNewSpace = false, hasArchive = false, hasDownloads = false;
                            QVariantMap themeEntry;
                            for (QVariant const& v : menuItems) {
                                QVariantMap const m = v.toMap();
                                QString const id = m.value(QStringLiteral("id")).toString();
                                if (id == QStringLiteral("settings")) hasSettings = true;
                                if (id == QStringLiteral("theme")) {
                                    hasThemeSub = m.value(QStringLiteral("submenu")).toList().size() == 3;
                                    themeEntry = m;
                                }
                                if (id == QStringLiteral("command-palette")) hasPalette = true;
                                if (id == QStringLiteral("mini-ravel")) hasPeek = true;
                                if (id == QStringLiteral("new-space")) hasNewSpace = true;
                                if (id == QStringLiteral("archive")) hasArchive = true;
                                if (id == QStringLiteral("downloads")) hasDownloads = true;
                            }
                            check(menuOpen && overlayChain && hasSettings && hasThemeSub && hasPalette && hasPeek
                                    && hasNewSpace && hasArchive && hasDownloads,
                                "RAV-36: appMenuPopover opens with all expected entries and sets TopUtilityRow/Sidebar/ChromeHost hasOpenOverlay");

                            // Trigger Theme -> Dark (keepOpen: true) -> menu stays open, label updates to "Theme · Dark", checkmark moves
                            QVariant themeRowVar;
                            QMetaObject::invokeMethod(appMenuPopup, "findRowById",
                                Q_RETURN_ARG(QVariant, themeRowVar), Q_ARG(QVariant, QStringLiteral("theme")));
                            QObject* themeRowObj = themeRowVar.value<QObject*>();
                            if (themeRowObj) {
                                QMetaObject::invokeMethod(appMenuPopup, "openSubmenuForRow",
                                    Q_ARG(QVariant, themeEntry), Q_ARG(QVariant, QVariant::fromValue(themeRowObj)));
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            }
                            QMetaObject::invokeMethod(appMenuPopup, "menuItemTriggered", Q_ARG(QString, QStringLiteral("theme-dark")));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            QString updatedThemeLabel;
                            bool darkCheckedInSub = false;
                            for (QVariant const& v : appMenuPopup->property("menuItems").toList()) {
                                QVariantMap const m = v.toMap();
                                if (m.value(QStringLiteral("id")).toString() == QStringLiteral("theme")) {
                                    updatedThemeLabel = m.value(QStringLiteral("label")).toString();
                                    for (QVariant const& sv : m.value(QStringLiteral("submenu")).toList()) {
                                        QVariantMap const sm = sv.toMap();
                                        if (sm.value(QStringLiteral("id")).toString() == QStringLiteral("theme-dark"))
                                            darkCheckedInSub = sm.value(QStringLiteral("checked")).toBool();
                                    }
                                }
                            }
                            check(ravelCfg->themeMode() == QStringLiteral("dark")
                                    && appMenuPopup->property("visible").toBool()
                                    && updatedThemeLabel.contains(QStringLiteral("Dark"))
                                    && darkCheckedInSub,
                                "RAV-36: Theme submenu switches mode live with keepOpen=true, updated label, and active checkmark");

                            // Close menu and verify hasOpenOverlay clears cleanly after exit transition
                            QMetaObject::invokeMethod(topUtil, "closeAppMenu");
                            bool const menuClosed = waitUntilRav34([&]() {
                                return !appMenuPopup->property("visible").toBool()
                                    && !topUtil->property("hasOpenOverlay").toBool();
                            }, 800);
                            bool const overlayCleared = !topUtil->property("hasOpenOverlay").toBool()
                                && (!sidebarItemObj || !sidebarItemObj->property("hasOpenOverlay").toBool())
                                && (!chromeHostObj || !chromeHostObj->property("canvasHasOpenOverlay").toBool());
                            check(menuClosed && overlayCleared,
                                "RAV-36: closing appMenuPopover clears hasOpenOverlay cleanly");

                            // Trigger Downloads & Archive & New Space from App Menu -> opens respective UI cleanly
                            QMetaObject::invokeMethod(appMenuPopup, "menuItemTriggered", Q_ARG(QString, QStringLiteral("downloads")));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                            auto* dlPopup = root->findChild<QObject*>(QStringLiteral("downloadsPopover"));
                            check(dlPopup && dlPopup->property("visible").toBool() && dlBtn->isVisible(),
                                "RAV-36: Downloads action in App Menu opens Downloads popover and reveals downloadsButton");
                            if (dlPopup) {
                                QMetaObject::invokeMethod(dlPopup, "close");
                                waitUntilRav34([&]() { return !dlPopup->property("visible").toBool(); }, 600);
                            }

                            ravelCfg->loadFromTomlStrings(QString());
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        }
                    }

                    // RAV-36: UpdateWatcher + SidebarTray "Update ready" pill verification
                    {
                        auto* uw = Ravel::UpdateWatcher::instance();
                        auto* updateCard = root->findChild<QQuickItem*>(QStringLiteral("updateReadyCard"));
                        auto* updateRestartBtn = root->findChild<QQuickItem*>(QStringLiteral("updateRestartButton"));
                        auto* updateDismissBtn = root->findChild<QQuickItem*>(QStringLiteral("updateDismissButton"));
                        auto* updateIcon = root->findChild<QQuickItem*>(QStringLiteral("updateReadyIcon"));

                        check(!uw->isWatching() && !uw->updateAvailable(),
                            "RAV-36 UpdateWatcher: strictly disabled and updateAvailable==false by default in tests");
                        check(updateCard && updateRestartBtn && updateDismissBtn && updateIcon
                                && updateIcon->property("valid").toBool()
                                && !updateCard->isVisible(),
                            "RAV-36 UpdateWatcher: SidebarTray exposes hidden updateReadyCard with valid WonderIcon, Restart, and Dismiss controls");

                        QTemporaryDir updateDir;
                        QString const fakeBin = updateDir.filePath(QStringLiteral("ravel-shell"));
                        auto writeFakeBinary = [&](QString const& path, QByteArray const& bytes, bool executable) {
                            QFile f(path);
                            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                                f.write(bytes);
                                f.flush();
                                f.close();
                            }
                            ::chmod(QFile::encodeName(path).constData(), executable ? 0755 : 0644);
                        };
                        QByteArray const elfV1 = QByteArray("\x7f""ELF\x02\x01\x01\x00ravel-build-v1", 22);
                        QByteArray const elfV2 = QByteArray("\x7f""ELF\x02\x01\x01\x00ravel-build-v2-longer", 29);
                        QByteArray const elfV3 = QByteArray("\x7f""ELF\x02\x01\x01\x00ravel-build-v3-even-longer", 34);
                        writeFakeBinary(fakeBin, elfV1, true);

                        uw->setWatchedPathForTesting(fakeBin, /*debounceMs=*/30);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(uw->isWatching() && !uw->updateAvailable(),
                            "RAV-36 UpdateWatcher: baseline ELF binary does not trigger false updateAvailable");

                        // Mid-link partial / non-ELF / non-executable writes must NOT trigger updateAvailable!
                        writeFakeBinary(fakeBin, QByteArrayLiteral("partial-not-elf"), true);
                        uw->checkForUpdateNowForTesting();
                        check(!uw->updateAvailable(),
                            "RAV-36 UpdateWatcher: rejects non-ELF partial writes");

                        writeFakeBinary(fakeBin, elfV2, false);
                        uw->checkForUpdateNowForTesting();
                        check(!uw->updateAvailable(),
                            "RAV-36 UpdateWatcher: rejects non-executable binary writes");

                        // Atomic replacement with a newer valid executable ELF triggers debounced updateAvailable + shows pill!
                        QString const stagedV2 = updateDir.filePath(QStringLiteral("ravel-shell.new"));
                        writeFakeBinary(stagedV2, elfV2, true);
                        ::rename(QFile::encodeName(stagedV2).constData(), QFile::encodeName(fakeBin).constData());
                        bool const detectedV2 = waitUntilRav34([&]() { return uw->updateAvailable(); }, 800);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(detectedV2 && updateCard && updateCard->isVisible(),
                            "RAV-36 UpdateWatcher: atomic ELF replacement flips updateAvailable=true after debounce and reveals updateReadyCard");

                        // Dismiss hides pill and stays hidden for the same build
                        uw->dismissUpdate();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        uw->checkForUpdateNowForTesting();
                        check(!uw->updateAvailable() && updateCard && !updateCard->isVisible(),
                            "RAV-36 UpdateWatcher: dismissUpdate hides pill and suppresses re-trigger for same build");

                        // An even newer build v3 re-triggers updateAvailable!
                        QString const stagedV3 = updateDir.filePath(QStringLiteral("ravel-shell.v3"));
                        writeFakeBinary(stagedV3, elfV3, true);
                        ::rename(QFile::encodeName(stagedV3).constData(), QFile::encodeName(fakeBin).constData());
                        bool const detectedV3 = waitUntilRav34([&]() { return uw->updateAvailable(); }, 800);
                        check(detectedV3 && updateCard && updateCard->isVisible(),
                            "RAV-36 UpdateWatcher: newer build after dismiss re-triggers updateAvailable");

                        // restartToUpdate in test mode invokes saveSessionCallback then preRestartCallback and records restart without quitting
                        QStringList restartOrder;
                        uw->setSaveSessionCallback([&]() { restartOrder.append(QStringLiteral("saveSession")); });
                        uw->setPreRestartCallback([&]() { restartOrder.append(QStringLiteral("stopSockets")); });
                        bool const restarted = uw->restartToUpdate();
                        check(restarted
                                && restartOrder == QStringList({ QStringLiteral("saveSession"), QStringLiteral("stopSockets") })
                                && uw->restartRequestedForTesting()
                                && uw->lastRestartProgramForTesting() == fakeBin,
                            "RAV-36 UpdateWatcher: restartToUpdate flushes session then runs preRestart socket-stop callback before spawn in test mode");

                        uw->resetForTesting();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(!uw->isWatching() && !uw->updateAvailable() && updateCard && !updateCard->isVisible(),
                            "RAV-36 UpdateWatcher: resetForTesting restores clean disabled state");

                        // RAV-13a: Immutable /nix/store paths with no matching profile symlink stay safely idle without false prompts.
                        uw->startWatching(QStringLiteral("/nix/store/00000000000000000000000000000000-ravel-shell-0.1.0/bin/.ravel-shell-wrapped"), /*debounceMs=*/30);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(!uw->isWatching() && !uw->updateAvailable() && uw->watchedPath().isEmpty(),
                            "RAV-13a UpdateWatcher: skips unmatched immutable /nix/store binary cleanly without false update prompts");

                        // RAV-36: Nix-style atomic parent-dir symlink flip reveals SidebarTray updateReadyCard and restarts via launch symlink
                        {
                            QTemporaryDir nixRoot;
                            QString const hashAWrapper = nixRoot.filePath(QStringLiteral("store/hash-a/bin/ravel-shell"));
                            QString const hashAWrapped = nixRoot.filePath(QStringLiteral("store/hash-a/bin/.ravel-shell-wrapped"));
                            QString const hashBWrapper = nixRoot.filePath(QStringLiteral("store/hash-b/bin/ravel-shell"));
                            QString const hashBWrapped = nixRoot.filePath(QStringLiteral("store/hash-b/bin/.ravel-shell-wrapped"));
                            QDir().mkpath(QFileInfo(hashAWrapper).absolutePath());
                            QDir().mkpath(QFileInfo(hashBWrapper).absolutePath());
                            writeFakeBinary(hashAWrapper, elfV1, true);
                            writeFakeBinary(hashAWrapped, elfV1, true);
                            writeFakeBinary(hashBWrapper, elfV2, true);
                            writeFakeBinary(hashBWrapped, elfV2, true);

                            QString const gen1 = nixRoot.filePath(QStringLiteral("profiles/gen-1"));
                            QString const gen2 = nixRoot.filePath(QStringLiteral("profiles/gen-2"));
                            QDir().mkpath(gen1 + QStringLiteral("/sw/bin"));
                            QDir().mkpath(gen2 + QStringLiteral("/sw/bin"));
                            bool const symlinksOk = ::symlink(QFile::encodeName(hashAWrapper).constData(),
                                                        QFile::encodeName(gen1 + QStringLiteral("/sw/bin/ravel-shell")).constData()) == 0
                                && ::symlink(QFile::encodeName(hashBWrapper).constData(),
                                       QFile::encodeName(gen2 + QStringLiteral("/sw/bin/ravel-shell")).constData()) == 0;

                            QString const currentSym = nixRoot.filePath(QStringLiteral("current"));
                            QString const currentNext = nixRoot.filePath(QStringLiteral("current.next"));
                            QString const nixLaunchPath = currentSym + QStringLiteral("/sw/bin/ravel-shell");
                            bool const initialSymOk = ::symlink(QFile::encodeName(gen1).constData(), QFile::encodeName(currentSym).constData()) == 0;

                            uw->setSymlinkWatchForTesting(hashAWrapped, nixLaunchPath, /*pollIntervalMs=*/35, /*debounceMs=*/20);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            check(symlinksOk && initialSymOk
                                    && uw->isWatching() && uw->isSymlinkMode() && !uw->updateAvailable()
                                    && updateCard && !updateCard->isVisible(),
                                "RAV-36 UpdateWatcher (Nix symlink): matching generation keeps updateReadyCard hidden");

                            bool const swapOk = ::symlink(QFile::encodeName(gen2).constData(), QFile::encodeName(currentNext).constData()) == 0
                                && ::rename(QFile::encodeName(currentNext).constData(), QFile::encodeName(currentSym).constData()) == 0;
                            bool const detectedNixSwap = swapOk && waitUntilRav34([&]() { return uw->updateAvailable(); }, 800);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            check(detectedNixSwap
                                    && updateCard && updateCard->isVisible()
                                    && uw->restartExecutablePath() == nixLaunchPath
                                    && QFileInfo(uw->restartExecutablePath()).canonicalFilePath() == QFileInfo(hashBWrapper).canonicalFilePath(),
                                "RAV-36 UpdateWatcher (Nix symlink): atomic parent-dir swap reveals updateReadyCard and targets launch symlink");

                            uw->resetForTesting();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        }
                    }

                    // RAV-24: Tiling desktop HTML5 & browser fullscreen exit must NEVER restore Window.Maximized
                    {
                        ravelCfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);
                        ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(ravelCfg->isTilingDesktop() && ravelCfg->effectiveWindowControls() == QStringLiteral("none"),
                            "RAV-24: RavelConfig exposes tilingDesktop == true on tiling WM");

                        int const fsTabId = tabMgr->activeTabId();
                        // Simulate pre-existing Window.Maximized state (e.g. compositor monocle / stray maximize)
                        rootWindow->setWindowStates(Qt::WindowMaximized);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        // Enter HTML5 fullscreen -> _preHtmlFullscreenVisibility must be sanitized to Window.Windowed!
                        tabMgr->setTabHtmlFullscreenForTesting(fsTabId, true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(root->property("_preHtmlFullscreenVisibility").toInt() == static_cast<int>(QWindow::Windowed),
                            "RAV-24: tiling desktop never captures Window.Maximized into _preHtmlFullscreenVisibility");

                        // Even if _preHtmlFullscreenVisibility is forced to Window.Maximized, exiting HTML5 fullscreen
                        // MUST restore Window.Windowed with both FullScreen & Maximized states cleared!
                        root->setProperty("_preHtmlFullscreenVisibility", static_cast<int>(QWindow::Maximized));
                        tabMgr->setTabHtmlFullscreenForTesting(fsTabId, false);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        Qt::WindowStates const postHtmlStates = rootWindow->windowStates();
                        check(rootWindow->visibility() == QWindow::Windowed
                                && !postHtmlStates.testFlag(Qt::WindowFullScreen)
                                && !postHtmlStates.testFlag(Qt::WindowMaximized),
                            "RAV-24: exiting HTML5 fullscreen on tiling desktop restores Window.Windowed with zero FullScreen/Maximized flags");

                        // Direct ensureNormalTiledWindow clears combined FullScreen | Maximized cleanly
                        rootWindow->setWindowStates(Qt::WindowFullScreen | Qt::WindowMaximized);
                        ravelCfg->ensureNormalTiledWindow(rootWindow);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        Qt::WindowStates const cleanedStates = rootWindow->windowStates();
                        check(rootWindow->visibility() == QWindow::Windowed
                                && !cleanedStates.testFlag(Qt::WindowFullScreen)
                                && !cleanedStates.testFlag(Qt::WindowMaximized),
                            "RAV-24: ensureNormalTiledWindow clears both WindowFullScreen and WindowMaximized flags");

                        // Floating desktop still preserves Window.Maximized even when window controls are hidden ("none")
                        ravelCfg->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
                        ravelCfg->loadFromTomlStrings(QStringLiteral("[window]\ncontrols = \"none\"\n[motion]\nmode = \"off\"\n"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        QVariant floatingVis;
                        QMetaObject::invokeMethod(
                            root,
                            "sanitizePreFullscreenVisibility",
                            Q_RETURN_ARG(QVariant, floatingVis),
                            Q_ARG(QVariant, static_cast<int>(QWindow::Maximized)));
                        check(!ravelCfg->isTilingDesktop()
                                && ravelCfg->effectiveWindowControls() == QStringLiteral("none")
                                && floatingVis.toInt() == static_cast<int>(QWindow::Maximized),
                            "RAV-24: floating desktop with hidden window controls still preserves Window.Maximized on fullscreen exit");

                        // Restore default capabilities & config
                        ravelCfg->refreshPlatformCapabilities();
                        ravelCfg->loadFromTomlStrings(QString());
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    }

                    // Check 7: Zero QML warnings matching WonderIcon/Animated/Shape/PathSvg/Animator
                    bool hasIconWarning = false;
                    static QRegularExpression const iconWarnRe(QStringLiteral("WonderIcon|Animated|Shape|PathSvg|Animator"));
                    for (auto const& w : warnings) {
                        if (iconWarnRe.match(w.toString()).hasMatch())
                            hasIconWarning = true;
                    }
                    check(!hasIconWarning && warnings.isEmpty(),
                        "RAV-34 #7: zero QML warnings across WonderIcon, Animated*, Shape, PathSvg, and Animators");

                    // Check 8: settings-tab.svg parses as stroked Lucide settings gear with stroke #8A8A8F
                    {
                        QFile f(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/icons/settings-tab.svg"));
                        bool const opened = f.open(QIODevice::ReadOnly);
                        QString const svgText = opened ? QString::fromUtf8(f.readAll()) : QString();
                        check(opened
                                && svgText.contains(QStringLiteral("stroke=\"#8A8A8F\""))
                                && svgText.contains(QStringLiteral("M12.22 2")),
                            "RAV-34 #8: settings-tab.svg regenerated as stroked Lucide settings gear with #8A8A8F stroke");
                    }
                }

                // Future modal overlays can still drive overlayCovered explicitly.
                webView->setOverlayCovered(true);
                check(webView->overlayCovered(), "explicit setOverlayCovered(true) remains functional");
                webView->setOverlayCovered(false);
                check(!webView->overlayCovered(), "explicit setOverlayCovered(false) remains functional");

                webView->shutdown();
            }
        }

        // 6. Standalone cold-start `--peek` launch visibility, null transientParent (Qt 6.12 / Wayland fix),
        //    clean window title (no double "Ravel"), and Promote revealing Main.qml with the promoted tab.
        {
            qsizetype const warningsBeforeStandalone = warnings.size();
            QQmlComponent standaloneComp(&engine, QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/Main.qml")));
            QScopedPointer<QObject> standaloneObj(standaloneComp.createWithInitialProperties({
                { QStringLiteral("startInPeekMode"), true },
                { QStringLiteral("initialPeekUrl"), QStringLiteral("https://example.com/standalone-peek") },
                { QStringLiteral("sessionPersistenceEnabled"), false },
            }));
            QCoreApplication::processEvents();

            check(!standaloneObj.isNull(), "RAV-31 standalone: Main.qml loads cleanly in startInPeekMode");
            if (!standaloneObj.isNull()) {
                auto* sRoot = qobject_cast<QQuickWindow*>(standaloneObj.data());
                auto* sPeek = sRoot ? sRoot->findChild<QQuickWindow*>(QStringLiteral("peekWindow")) : nullptr;
                auto* sTabs = sRoot ? sRoot->findChild<Ravel::TabManager*>(QStringLiteral("tabManager")) : nullptr;
                check(sRoot != nullptr && sPeek != nullptr && sTabs != nullptr,
                    "RAV-31 standalone: exposes hidden Main window, PeekWindow, and TabManager");
                if (sRoot && sPeek && sTabs) {
                    auto* sPeekView = sPeek->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView"));
                    check(!sRoot->isVisible()
                            && sPeek->isVisible()
                            && sPeek->property("standaloneMode").toBool()
                            && sPeek->property("peekActive").toBool()
                            && sPeek->transientParent() == nullptr
                            && !sPeek->title().contains(QStringLiteral("Ravel"))
                            && sPeekView != nullptr,
                        "RAV-31 standalone: hidden Main.qml starts PeekWindow visibly with transientParent == null and single non-Ravel title");

                    // Promote from standalone Peek -> reveals Main.qml with the promoted tab and tears down Peek!
                    QVariant promotedVar;
                    QMetaObject::invokeMethod(
                        sPeek,
                        "promoteToSpace",
                        Q_RETURN_ARG(QVariant, promotedVar),
                        Q_ARG(QVariant, sTabs->activeWorkspaceId()));
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    QCoreApplication::processEvents();
                    int const promotedId = promotedVar.toInt();
                    auto const* promotedTab = sTabs->tabById(promotedId);
                    check(promotedId > 0
                            && promotedTab != nullptr
                            && promotedTab->url.contains(QStringLiteral("example.com/standalone-peek"))
                            && sRoot->isVisible()
                            && sTabs->activeTabId() == promotedId
                            && !sPeek->isVisible()
                            && !sPeek->property("standaloneMode").toBool()
                            && !sPeek->property("peekActive").toBool()
                            && sPeek->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) == nullptr,
                        "RAV-31 standalone: promoteToSpace reveals Main.qml with promoted tab and tears down PeekWindow cleanly");

                    // Re-opening Peek now in normal mode restores transientParent == Main.qml!
                    QMetaObject::invokeMethod(
                        sRoot,
                        "openPeekWindow",
                        Q_ARG(QVariant, QStringLiteral("https://example.com/after-promote")),
                        Q_ARG(QVariant, false));
                    QCoreApplication::processEvents();
                    check(sPeek->isVisible()
                            && !sPeek->property("standaloneMode").toBool()
                            && sPeek->transientParent() == sRoot,
                        "RAV-31 standalone: reopening Peek after promote binds transientParent back to Main.qml");

                    sRoot->close();
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    QCoreApplication::processEvents();
                    check(!sRoot->isVisible()
                            && !sPeek->isVisible()
                            && !sPeek->property("peekActive").toBool()
                            && warnings.size() == warningsBeforeStandalone,
                        "RAV-31 standalone: closing revealed Main.qml tears down Peek cleanly with 0 QML warnings");
                }
            }
        }
        // 7. RAV-33 Fix 1 & Fix 2 regressions:
        //    - SettingsDropdown first-click height is exact immediately on click #1 and reacts to dynamic model updates.
        //    - SettingsPage vertical scrollbar stays hidden (visible=false, opacity=0) when hovered on a non-scrollable pane,
        //      and appears cleanly inset when contentHeight > height.
        {
            qsizetype const warningsBeforeSettingsUi = warnings.size();
            QQmlComponent ddHostComp(&engine);
            ddHostComp.setData(
                "import QtQuick\n"
                "import QtQuick.Controls\n"
                "import Ravel.Shell\n"
                "Window {\n"
                "    id: testWin\n"
                "    width: 640\n"
                "    height: 480\n"
                "    visible: true\n"
                "    Item {\n"
                "        id: clampHost\n"
                "        objectName: 'clampHost'\n"
                "        anchors.fill: parent\n"
                "        SettingsDropdown {\n"
                "            id: freshDropdown\n"
                "            objectName: 'freshDropdown'\n"
                "            x: 40\n"
                "            y: 40\n"
                "            clampContainer: clampHost\n"
                "            currentValue: 'opt2'\n"
                "            footerActionLabel: 'Custom command…'\n"
                "            model: [\n"
                "                { value: 'opt1', label: 'Option 1' },\n"
                "                { value: 'opt2', label: 'Option 2', detail: '/usr/bin/browser' },\n"
                "                { value: 'opt3', label: 'Option 3' },\n"
                "                { value: 'opt4', label: 'Option 4', detail: '/usr/bin/other' },\n"
                "                { value: 'opt5', label: 'Option 5' },\n"
                "                { value: 'opt6', label: 'Option 6' }\n"
                "            ]\n"
                "        }\n"
                "    }\n"
                "}\n",
                QUrl(QStringLiteral("qrc:/test_settings_dropdown.qml")));

            QScopedPointer<QObject> ddWinObj(ddHostComp.create());
            check(!ddWinObj.isNull(), "RAV-33 Fix 1: standalone SettingsDropdown test window instantiates cleanly");
            if (!ddWinObj.isNull()) {
                auto* ddWin = qobject_cast<QQuickWindow*>(ddWinObj.data());
                auto* freshDd = ddWinObj->findChild<QQuickItem*>(QStringLiteral("freshDropdown"));
                auto* ddPopup = ddWinObj->findChild<QObject*>(QStringLiteral("freshDropdown_popup"));
                check(ddWin != nullptr && freshDd != nullptr && ddPopup != nullptr,
                    "RAV-33 Fix 1: exposes freshDropdown and its popup before first open");
                if (ddWin && freshDd && ddPopup) {
                    QCoreApplication::processEvents();
                    // Very first click on brand-new SettingsDropdown (never opened/laid out before!)
                    QPointF const ddCenter = freshDd->mapToScene(QPointF(freshDd->width() * 0.5, freshDd->height() * 0.5));
                    QPointF const ddGlobal = ddWin->mapToGlobal(ddCenter);
                    QMouseEvent ddPress(QEvent::MouseButtonPress, ddCenter, ddGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent ddRel(QEvent::MouseButtonRelease, ddCenter, ddGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(ddWin, &ddPress);
                    QCoreApplication::sendEvent(ddWin, &ddRel);
                    QCoreApplication::processEvents();

                    // 4 plain rows (4*30=120) + 2 detail rows (2*44=88) + footer (1+30=31) + 7 gaps (7*2=14) + pad (12) = 265 px
                    qreal const firstOpenH = ddPopup->property("height").toReal();
                    check(ddPopup->property("visible").toBool() && qRound(firstOpenH) == 265,
                        "RAV-33 Fix 1: brand-new SettingsDropdown sizes menuPopup to exact height (265px) for ALL rows on very first click");

                    // Dynamic model update while open (e.g. Fallback browser discovery finishing): height grows & stays clamped!
                    freshDd->setY(360.0);
                    QVariantList expandedModel = freshDd->property("model").toList();
                    expandedModel.append(QVariantMap {
                        { QStringLiteral("value"), QStringLiteral("opt7") },
                        { QStringLiteral("label"), QStringLiteral("Option 7") },
                        { QStringLiteral("detail"), QStringLiteral("/usr/bin/extra-browser") },
                    });
                    expandedModel.append(QVariantMap {
                        { QStringLiteral("value"), QStringLiteral("opt8") },
                        { QStringLiteral("label"), QStringLiteral("Option 8") },
                        { QStringLiteral("detail"), QStringLiteral("/usr/bin/extra-browser-2") },
                    });
                    freshDd->setProperty("model", expandedModel);
                    QCoreApplication::processEvents();
                    qreal const expandedH = ddPopup->property("height").toReal();
                    qreal const clampedY = ddPopup->property("y").toReal();
                    check(expandedH > firstOpenH
                            && clampedY >= 6.0
                            && clampedY + expandedH <= ddWin->height() - 6.0 + 0.5,
                        "RAV-33 Fix 1: dynamic model growth while open updates menuPopup.height and re-clamps menuPopup.y within host bounds");

                    QMetaObject::invokeMethod(ddPopup, "close");
                    ddWin->close();
                    QCoreApplication::processEvents();
                }
            }

            // Fix 2: SettingsPage vertical scrollbar hidden when hovered on non-scrollable pane, visible when scrollable
            QQmlComponent spHostComp(&engine);
            spHostComp.setData(
                "import QtQuick\n"
                "import Ravel.Shell\n"
                "Window {\n"
                "    id: spWin\n"
                "    width: 960\n"
                "    height: 1100\n"
                "    visible: true\n"
                "    SettingsPage {\n"
                "        id: sp\n"
                "        objectName: 'testSettingsPage'\n"
                "        anchors.fill: parent\n"
                "        section: 'media'\n"
                "        hostMode: 'tab'\n"
                "    }\n"
                "}\n",
                QUrl(QStringLiteral("qrc:/test_settings_scrollbar.qml")));

            QScopedPointer<QObject> spWinObj(spHostComp.create());
            check(!spWinObj.isNull(), "RAV-33 Fix 2: standalone SettingsPage test window instantiates cleanly");
            if (!spWinObj.isNull()) {
                auto* spWin = qobject_cast<QQuickWindow*>(spWinObj.data());
                auto* flick = spWinObj->findChild<QQuickItem*>(QStringLiteral("settingsContentFlickable"));
                auto* vScroll = spWinObj->findChild<QQuickItem*>(QStringLiteral("settingsVerticalScrollBar"));
                check(spWin != nullptr && flick != nullptr && vScroll != nullptr,
                    "RAV-33 Fix 2: SettingsPage exposes settingsContentFlickable and settingsVerticalScrollBar");
                if (spWin && flick && vScroll) {
                    QCoreApplication::processEvents();
                    check(flick->property("contentHeight").toReal() <= flick->height(),
                        "RAV-33 Fix 2: tall Media Settings pane does not require scrolling (contentHeight <= height)");

                    // Hover right over the non-scrollable Settings pane
                    QPointF const hoverPt = flick->mapToScene(QPointF(flick->width() * 0.5, flick->height() * 0.5));
                    QHoverEvent hoverEv(QEvent::HoverMove, hoverPt, hoverPt, QPointF(0, 0));
                    QCoreApplication::sendEvent(spWin, &hoverEv);
                    QCoreApplication::processEvents();

                    check(!vScroll->isVisible() && vScroll->property("opacity").toReal() <= 0.001,
                        "RAV-33 Fix 2: vertical scrollbar stays hidden (visible=false, opacity=0) when hovered on non-scrollable Settings pane");

                    // Shrink window height so contentHeight > height -> scrollbar becomes visible and cleanly inset!
                    spWin->resize(960, 220);
                    QCoreApplication::processEvents();
                    check(wait_until([&]() {
                              return flick->property("contentHeight").toReal() > flick->height() + 1.0
                                  && vScroll->isVisible();
                          }),
                        "RAV-33 Fix 2: vertical scrollbar becomes visible when contentHeight > height");
                    check(vScroll->x() <= flick->width() - vScroll->width() - 2.0
                            && vScroll->property("topPadding").toReal() >= 6.0
                            && vScroll->property("bottomPadding").toReal() >= 6.0,
                        "RAV-33 Fix 2: visible vertical scrollbar is inset from right edge and padded inside rounded corners");

                    spWin->close();
                    QCoreApplication::processEvents();
                }
            }

            check(warnings.size() == warningsBeforeSettingsUi,
                "RAV-33 Fix 1 & Fix 2: SettingsDropdown and SettingsPage regression tests emit 0 QML warnings");

            // RAV-33 (#bug-01a272dc-77c5 & #bug-01a272dc-bab9): Shortcuts keycaps render visibly inside row bounds
            // AND narrow Settings (460px & 280px) wraps all 7 category pills with zero clipping!
            {
                auto findQuickByPrefix = [](QQuickItem* rootItem, QString const& prefix) -> QVector<QQuickItem*> {
                    QVector<QQuickItem*> out;
                    if (!rootItem)
                        return out;
                    QVector<QQuickItem*> stack;
                    stack.append(rootItem);
                    while (!stack.isEmpty()) {
                        QQuickItem* cur = stack.takeLast();
                        if (cur->objectName().startsWith(prefix))
                            out.append(cur);
                        for (QQuickItem* ch : cur->childItems()) {
                            if (ch)
                                stack.append(ch);
                        }
                    }
                    return out;
                };
                auto findQuickExact = [&](QQuickItem* rootItem, QString const& name) -> QQuickItem* {
                    for (QQuickItem* item : findQuickByPrefix(rootItem, name)) {
                        if (item->objectName() == name)
                            return item;
                    }
                    return nullptr;
                };

                qsizetype const warningsBeforeQaSettings = warnings.size();
                QQmlComponent qaSettingsComp(&engine);
                qaSettingsComp.setData(QByteArrayLiteral(
                    "import QtQuick\n"
                    "import Ravel.Shell\n"
                    "Window {\n"
                    "    width: 960; height: 760; visible: true\n"
                    "    SettingsPage {\n"
                    "        id: sp\n"
                    "        objectName: 'qaSettingsPage'\n"
                    "        anchors.fill: parent\n"
                    "        section: 'shortcuts'\n"
                    "        hostMode: 'tab'\n"
                    "    }\n"
                    "}\n"),
                    QUrl(QStringLiteral("qrc:/test_qa_settings.qml")));
                QScopedPointer<QObject> qaWinObj(qaSettingsComp.create());
                auto* qaWin = qobject_cast<QQuickWindow*>(qaWinObj.data());
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                auto* qaPage = qaWin ? findQuickExact(qaWin->contentItem(), QStringLiteral("qaSettingsPage")) : nullptr;
                auto* scCat = qaPage ? findQuickExact(qaPage, QStringLiteral("settingsCategory_shortcuts")) : nullptr;
                int scRows = 0;
                int scCaps = 0;
                int scBadRows = 0;
                if (scCat) {
                    for (auto* item : findQuickByPrefix(scCat, QStringLiteral("settingsShortcutRow_"))) {
                        if (!item || !item->isVisible())
                            continue;
                        ++scRows;
                        QPointF const rTL = item->mapToScene(QPointF(0.0, 0.0));
                        QRectF const rRect(rTL.x(), rTL.y(), item->width(), item->height());
                        int rowCapCount = 0;
                        for (auto* cap : findQuickByPrefix(item, QStringLiteral("settingsKeyCapLabel"))) {
                            if (!cap || cap->objectName() != QStringLiteral("settingsKeyCapLabel"))
                                continue;
                            QString const t = cap->property("text").toString().trimmed();
                            QPointF const cTL = cap->mapToScene(QPointF(0.0, 0.0));
                            QRectF const cRect(cTL.x(), cTL.y(), cap->width(), cap->height());
                            if (cap->isVisible() && !t.isEmpty() && cap->width() > 0.0 && cap->height() > 0.0
                                && cRect.left() >= rRect.left() - 1.5 && cRect.right() <= rRect.right() + 1.5) {
                                ++rowCapCount;
                                ++scCaps;
                            }
                        }
                        if (rowCapCount == 0)
                            ++scBadRows;
                    }
                }
                check(scRows >= 25 && scCaps >= 50 && scBadRows == 0,
                    "RAV-33 (#bug-01a272dc-77c5): SettingsShortcuts renders non-empty visible keycap badges strictly inside row bounds");

                // RAV-45: ReaderToolbar compact mode (< 560 px) and reduced-motion zero-running-animations check
                {
                    int const warningsBefore = warnings.size();
                    QString const prevMotion = Ravel::RavelConfig::instance()->motionMode();
                    Ravel::RavelConfig::instance()->setMotionMode(QStringLiteral("reduced"));
                    QQmlComponent tbComp(&engine);
                    tbComp.setData(
                        "import QtQuick\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    width: 720; height: 240; visible: true\n"
                        "    ReaderToolbar {\n"
                        "        id: tb\n"
                        "        objectName: 'testReaderToolbar'\n"
                        "        anchors.horizontalCenter: parent.horizontalCenter\n"
                        "        paneWidth: parent.width\n"
                        "        shown: true\n"
                        "    }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav45_reader_toolbar.qml")));
                    QScopedPointer<QObject> tbWinObj(tbComp.create());
                    auto* tbWin = qobject_cast<QQuickWindow*>(tbWinObj.data());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* tbItem = tbWin ? findQuickExact(tbWin->contentItem(), QStringLiteral("testReaderToolbar")) : nullptr;
                    auto* fullRow = tbItem ? findQuickExact(tbItem, QStringLiteral("readerToolbarFullRow")) : nullptr;
                    auto* compactRow = tbItem ? findQuickExact(tbItem, QStringLiteral("readerToolbarCompactRow")) : nullptr;
                    check(tbWin != nullptr && tbItem != nullptr && fullRow != nullptr && compactRow != nullptr
                            && !tbItem->property("compactMode").toBool()
                            && fullRow->isVisible()
                            && !compactRow->isVisible(),
                        "RAV-45: ReaderToolbar shows full layout at >= 560 px");

                    if (tbWin && tbItem && fullRow && compactRow) {
                        tbWin->resize(480, 240);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        check(tbItem->property("compactMode").toBool()
                                && !fullRow->isVisible()
                                && compactRow->isVisible(),
                            "RAV-45: ReaderToolbar switches to compact [Aa][x] layout below 560 px");

                        tbItem->setProperty("shown", false);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        check(tbItem->opacity() < 0.01 && qFuzzyCompare(tbItem->y(), 14.0),
                            "RAV-45: ReaderToolbar honors reduced motion (instant opacity, no y-slide)");
                    }
                    Ravel::RavelConfig::instance()->setMotionMode(prevMotion);
                    check(warnings.size() == warningsBefore,
                        "RAV-45: ReaderToolbar standalone presentation check emits 0 QML warnings");
                }

                // RAV-45: UrlPill readerBadge visibility, restRightInset +26, and rightMargin glide on revealed
                {
                    int const warningsBefore = warnings.size();
                    QString const prevMotion = Ravel::RavelConfig::instance()->motionMode();
                    Ravel::RavelConfig::instance()->setMotionMode(QStringLiteral("reduced"));
                    QQmlComponent pillComp(&engine);
                    pillComp.setData(
                        "import QtQuick\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    width: 340; height: 80; visible: true\n"
                        "    UrlPill {\n"
                        "        id: p\n"
                        "        objectName: 'testReaderUrlPill'\n"
                        "        anchors.centerIn: parent\n"
                        "        width: 280\n"
                        "        url: 'https://example.com/article'\n"
                        "        readerState: 'off'\n"
                        "    }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav45_url_pill.qml")));
                    QScopedPointer<QObject> pillWinObj(pillComp.create());
                    auto* pillWin = qobject_cast<QQuickWindow*>(pillWinObj.data());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* pillItem = pillWin ? findQuickExact(pillWin->contentItem(), QStringLiteral("testReaderUrlPill")) : nullptr;
                    auto* badge = pillItem ? findQuickExact(pillItem, QStringLiteral("urlPillReaderBadge")) : nullptr;
                    check(pillItem != nullptr && badge != nullptr && !badge->isVisible(),
                        "RAV-45: UrlPill hides urlPillReaderBadge when readerState=off");
                    if (pillItem && badge) {
                        qreal const insetOff = pillItem->property("restRightInset").toReal();
                        pillItem->setProperty("readerState", QStringLiteral("on"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        qreal const insetOn = pillItem->property("restRightInset").toReal();
                        qreal const badgeXRest = badge->x();
                        check(badge->isVisible() && qAbs((insetOn - insetOff) - 26.0) < 0.5,
                            "RAV-45: UrlPill shows urlPillReaderBadge at rest and grows restRightInset by 26 px");
                        pillItem->setProperty("forceRevealForTesting", true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        qreal const badgeXRevealed = badge->x();
                        check(badgeXRevealed < badgeXRest - 10.0,
                            "RAV-45: urlPillReaderBadge glides left when hover action cluster reveals");
                    }
                    Ravel::RavelConfig::instance()->setMotionMode(prevMotion);
                    check(warnings.size() == warningsBefore,
                        "RAV-45: UrlPill readerBadge presentation check emits 0 QML warnings");
                }

                // RAV-45: SiteControlPopover reader row subtitles across states + zoom tile disabled while reader is on
                {
                    int const warningsBefore = warnings.size();
                    Ravel::TabManager scTm;
                    scTm.setConfigForTesting(Ravel::RavelConfig::instance());
                    QString const validJson = QStringLiteral(
                        "{\"v\":1,\"ok\":true,\"title\":\"SC Article\",\"blocks\":["
                        "{\"t\":\"p\",\"r\":[{\"x\":\"") + QString(200, QLatin1Char('a')) + QStringLiteral("\"}]},"
                        "{\"t\":\"p\",\"r\":[{\"x\":\"") + QString(200, QLatin1Char('b')) + QStringLiteral("\"}]},"
                        "{\"t\":\"p\",\"r\":[{\"x\":\"") + QString(200, QLatin1Char('c')) + QStringLiteral("\"}]}"
                        "]}");
                    std::function<void(QString)> pendingCb;
                    scTm.setReaderExtractHookForTesting([&](int, std::function<void(QString)> cb) {
                        pendingCb = std::move(cb);
                    });
                    int const tid = scTm.createTab(QStringLiteral("https://example.com/sc-article"), true);
                    QQmlComponent scComp(&engine);
                    scComp.setData(
                        "import QtQuick\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    id: scTestWin\n"
                        "    width: 640; height: 720; visible: true\n"
                        "    property var tm: null\n"
                        "    Item { id: hostCanvas; anchors.fill: parent }\n"
                        "    Item { id: hostSidebar; width: 280; height: parent.height }\n"
                        "    SiteControlPopover {\n"
                        "        id: sc\n"
                        "        objectName: 'testReaderSiteControls'\n"
                        "        tabManager: scTestWin.tm\n"
                        "        canvasItem: hostCanvas\n"
                        "        sidebarItem: hostSidebar\n"
                        "    }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav45_site_controls.qml")));
                    QScopedPointer<QObject> scWinObj(scComp.create());
                    auto* scWin = qobject_cast<QQuickWindow*>(scWinObj.data());
                    if (scWin)
                        scWin->setProperty("tm", QVariant::fromValue<QObject*>(&scTm));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* scPop = scWin ? scWin->findChild<QObject*>(QStringLiteral("testReaderSiteControls")) : nullptr;
                    if (scPop) {
                        QMetaObject::invokeMethod(scPop, "refresh");
                        QMetaObject::invokeMethod(scPop, "open");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    }
                    auto* scContent = scPop ? qobject_cast<QQuickItem*>(scPop->property("contentItem").value<QObject*>()) : nullptr;
                    auto* rRow = scContent ? findQuickExact(scContent, QStringLiteral("siteControlRow_reader")) : nullptr;
                    auto* zTile = scContent ? findQuickExact(scContent, QStringLiteral("siteControlsTile_zoom")) : nullptr;
                    check(rRow != nullptr && zTile != nullptr
                            && rRow->property("subtitle").toString() == QStringLiteral("Ctrl+Alt+R")
                            && zTile->isEnabled(),
                        "RAV-45: SiteControlPopover shows 'Ctrl+Alt+R' subtitle and enabled zoom tile when reader is off");
                    if (rRow && zTile) {
                        scTm.toggleReaderMode(tid);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        check(rRow->property("subtitle").toString() == QStringLiteral("Preparing\u2026"),
                            "RAV-45: SiteControlPopover shows 'Preparing...' subtitle while loading");
                        if (pendingCb)
                            pendingCb(validJson);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        check(rRow->property("subtitle").toString().startsWith(QStringLiteral("On \u00B7 "))
                                && !zTile->isEnabled(),
                            "RAV-45: SiteControlPopover shows 'On · N min read' subtitle and disables zoom tile when reader is on");
                        scTm.exitReaderMode(tid);
                        scTm.setTabInPip(tid, true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        check(rRow->property("subtitle").toString() == QStringLiteral("Not available during Picture-in-Picture"),
                            "RAV-45: SiteControlPopover shows PiP unavailable reason subtitle");
                        scTm.setTabInPip(tid, false);
                    }
                    scTm.setReaderExtractHookForTesting({});
                    check(warnings.size() == warningsBefore,
                        "RAV-45: SiteControlPopover reader presentation check emits 0 QML warnings");
                }

                // Narrow 460px (720px window with sidebar) & 280px floor: the RAV-51 page list shows every page, unclipped and clickable.
                QStringList const sections {
                    QStringLiteral("appearance"),
                    QStringLiteral("tabs"),
                    QStringLiteral("media"),
                    QStringLiteral("passwords"),
                    QStringLiteral("fallback"),
                    QStringLiteral("automation"),
                    QStringLiteral("shortcuts"),
                };
                auto checkNarrowPills = [&](int winW) -> bool {
                    if (!qaWin || !qaPage)
                        return false;
                    qaWin->resize(winW, 760);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    QMetaObject::invokeMethod(qaPage, "openNarrowList");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    auto* bar = findQuickExact(qaPage, QStringLiteral("settingsNarrowList"));
                    if (!bar || !bar->isVisible() || bar->width() <= 0.0 || bar->height() <= 0.0)
                        return false;
                    QPointF const bTL = bar->mapToScene(QPointF(0.0, 0.0));
                    QRectF const bRect(bTL.x(), bTL.y(), bar->width(), bar->height());
                    for (QString const& sec : sections) {
                        auto* pill = findQuickExact(qaPage, QStringLiteral("settingsListItem_") + sec);
                        if (!pill || !pill->isVisible() || pill->width() <= 0.0 || pill->height() <= 0.0)
                            return false;
                        QPointF const pTL = pill->mapToScene(QPointF(0.0, 0.0));
                        QRectF const pRect(pTL.x(), pTL.y(), pill->width(), pill->height());
                        if (pRect.left() < bRect.left() - 1.5 || pRect.right() > bRect.right() + 1.5
                            || pRect.top() < bRect.top() - 1.5 || pRect.bottom() > bRect.bottom() + 1.5) {
                            return false;
                        }
                    }
                    return true;
                };
                bool const narrow460Ok = checkNarrowPills(460);
                bool const narrow280Ok = checkNarrowPills(280);
                if (qaWin && qaPage) {
                    qaWin->resize(460, 760);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QMetaObject::invokeMethod(qaPage, "openNarrowList");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    if (auto* fbPill = findQuickExact(qaPage, QStringLiteral("settingsListItem_fallback"))) {
                        QPointF const c = fbPill->mapToScene(QPointF(fbPill->width() * 0.5, fbPill->height() * 0.5));
                        QMouseEvent press(QEvent::MouseButtonPress, c, c, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent release(QEvent::MouseButtonRelease, c, c, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(qaWin, &press);
                        QCoreApplication::sendEvent(qaWin, &release);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    }
                }
                check(narrow460Ok && narrow280Ok && qaPage && qaPage->property("activeCategory").toString() == QStringLiteral("fallback"),
                    "RAV-33 (#bug-01a272dc-bab9) / RAV-51: narrow Settings (460px & 280px) lists every page with zero clipping and a clickable Fallback row");
                if (qaWin) {
                    qaWin->close();
                    QCoreApplication::processEvents();
                }
                check(warnings.size() == warningsBeforeQaSettings,
                    "RAV-33 QA regression tests emit 0 QML warnings");
            }

            // RAV-39: Live Search Engine dropdown & Custom URL validation in SettingsPage #tabs
            {
                qsizetype const warningsBeforeSearchSettings = warnings.size();
                auto* cfg = Ravel::RavelConfig::instance();
                cfg->setSearchEngine(QStringLiteral("duckduckgo"));
                cfg->setSearchCustomUrl(QString());
                QQmlComponent searchSettingsComp(&engine);
                searchSettingsComp.setData(
                    "import QtQuick\n"
                    "import Ravel.Shell\n"
                    "Window {\n"
                    "    width: 960\n"
                    "    height: 760\n"
                    "    visible: true\n"
                    "    SettingsPage {\n"
                    "        objectName: 'rav39SearchSettingsPage'\n"
                    "        anchors.fill: parent\n"
                    "        section: 'general'\n"
                    "        hostMode: 'tab'\n"
                    "    }\n"
                    "}\n",
                    QUrl(QStringLiteral("qrc:/test_rav39_search_settings.qml")));
                QScopedPointer<QObject> searchSettingsWinObj(searchSettingsComp.create());
                auto* searchSettingsWin = qobject_cast<QQuickWindow*>(searchSettingsWinObj.data());
                QCoreApplication::processEvents();
                QQuickItem* searchDropdown = nullptr;
                QQuickItem* customUrlRow = nullptr;
                QQuickItem* customUrlInput = nullptr;
                // RAV-51: pages live in Repeater-made Loaders, which QObject::findChild can't see; walk the item tree.
                auto findVisualItem = [&](QString const& name) -> QQuickItem* {
                    if (!searchSettingsWin)
                        return nullptr;
                    QVector<QQuickItem*> stack { searchSettingsWin->contentItem() };
                    while (!stack.isEmpty()) {
                        QQuickItem* cur = stack.takeLast();
                        if (cur->objectName() == name)
                            return cur;
                        for (QQuickItem* ch : cur->childItems())
                            stack.append(ch);
                    }
                    return nullptr;
                };
                check(searchSettingsWin != nullptr
                        && wait_until([&]() {
                            searchDropdown = findVisualItem(QStringLiteral("settingsControl_search_engine"));
                            customUrlRow = findVisualItem(QStringLiteral("settingsRow_search_custom_url"));
                            customUrlInput = findVisualItem(QStringLiteral("settingsControl_search_custom_url"));
                            return searchDropdown != nullptr && customUrlRow != nullptr && customUrlInput != nullptr;
                        }),
                    "RAV-39: Settings Search card controls mount cleanly in SettingsPage /general (moved from #tabs in RAV-51)");

                if (searchDropdown && customUrlRow && customUrlInput) {
                    QMetaObject::invokeMethod(searchDropdown, "activate", Q_ARG(QVariant, QStringLiteral("kagi")));
                    QCoreApplication::processEvents();
                    check(cfg->searchEngine() == QStringLiteral("kagi")
                            && cfg->searchEngineDisplayName() == QStringLiteral("Kagi")
                            && !customUrlRow->isVisible(),
                        "RAV-39: Settings Search dropdown switches engine to Kagi and hides custom URL row");

                    QMetaObject::invokeMethod(searchDropdown, "activate", Q_ARG(QVariant, QStringLiteral("custom")));
                    QCoreApplication::processEvents();
                    check(cfg->searchEngine() == QStringLiteral("custom") && customUrlRow->isVisible(),
                        "RAV-39: Choosing Custom reveals Custom search URL row");

                    customUrlInput->setProperty("text", QStringLiteral("https://example.com/search"));
                    QMetaObject::invokeMethod(customUrlInput, "textEdited");
                    QCoreApplication::processEvents();
                    check(customUrlRow->property("caption").toString().contains(QStringLiteral("%s"))
                            && customUrlRow->property("captionDanger").toBool()
                            && cfg->searchCustomUrl().isEmpty(),
                        "RAV-39: Invalid custom URL shows plain-English %s hint and does not persist");

                    customUrlInput->setProperty("text", QStringLiteral("https://kagi.com/search?q=%s"));
                    QMetaObject::invokeMethod(customUrlInput, "textEdited");
                    QCoreApplication::processEvents();
                    check(!customUrlRow->property("captionDanger").toBool()
                            && cfg->searchCustomUrl() == QStringLiteral("https://kagi.com/search?q=%s"),
                        "RAV-39: Valid custom URL clears error and syncs live to RavelConfig");
                }
                if (searchSettingsWin)
                    searchSettingsWin->close();
                cfg->setSearchEngine(QStringLiteral("duckduckgo"));
                cfg->setSearchCustomUrl(QString());
                QCoreApplication::processEvents();
                check(warnings.size() == warningsBeforeSearchSettings,
                    "RAV-39: Settings Search card dropdown and custom URL validation emit 0 QML warnings");
            }

            // RAV-37 AOT UI regression: real SettingsAutomation.qml layout (Create Automation Space
            // button not squished across Wide/Medium/Narrow) AND per-Space card reactivity on click!
            {
                int const warningsBeforeAutoUi = warnings.size();
                auto* cfg = Ravel::RavelConfig::instance();
                bool const prevAutoEnabled = cfg->automationEnabled();
                cfg->resetCategory(QStringLiteral("automation"));
                cfg->setAutomationEnabled(true);

                QQmlComponent autoComp(&engine);
                autoComp.setData(
                    "import QtQuick\n"
                    "import Ravel.Shell\n"
                    "Window {\n"
                    "    id: autoWin\n"
                    "    width: 900\n"
                    "    height: 760\n"
                    "    visible: true\n"
                    "    TabManager {\n"
                    "        id: autoTm\n"
                    "        objectName: 'autoTestTabManager'\n"
                    "    }\n"
                    "    Item {\n"
                    "        id: host\n"
                    "        anchors.fill: parent\n"
                    "        anchors.margins: 16\n"
                    "        SettingsAutomation {\n"
                    "            id: autoView\n"
                    "            objectName: 'testSettingsAutomation'\n"
                    "            width: parent.width\n"
                    "            stacked: autoWin.width < 600\n"
                    "            controlsEnabled: true\n"
                    "            clampContainer: host\n"
                    "            tabManager: autoTm\n"
                    "        }\n"
                    "    }\n"
                    "}\n",
                    QUrl(QStringLiteral("qrc:/test_settings_automation_aot.qml")));

                QScopedPointer<QObject> autoWinObj(autoComp.create());
                check(!autoWinObj.isNull(),
                    "RAV-37 AOT: standalone SettingsAutomation test window instantiates cleanly");
                if (!autoWinObj.isNull()) {
                    auto* autoWin = qobject_cast<QQuickWindow*>(autoWinObj.data());
                    auto* autoTm = autoWinObj->findChild<Ravel::TabManager*>(QStringLiteral("autoTestTabManager"));
                    std::function<QQuickItem*(QQuickItem*, QString const&)> findVisual = [&](QQuickItem* node, QString const& name) -> QQuickItem* {
                        if (!node)
                            return nullptr;
                        if (node->objectName() == name)
                            return node;
                        for (QQuickItem* child : node->childItems()) {
                            if (auto* found = findVisual(child, name))
                                return found;
                        }
                        return nullptr;
                    };
                    QCoreApplication::processEvents();
                    QQuickItem* autoRoot = autoWin ? autoWin->contentItem() : nullptr;
                    auto* autoSpaceRow = findVisual(autoRoot, QStringLiteral("settingsRow_automation_space_enabled"));
                    auto* autoSpaceToggle = findVisual(autoRoot, QStringLiteral("settingsControl_automation_space_enabled"));
                    auto* perSpaceHeader = findVisual(autoRoot, QStringLiteral("settingsAutomationPerSpaceHeader"));
                    auto* perSpaceTitle = findVisual(autoRoot, QStringLiteral("settingsAutomationPerSpaceTitle"));
                    auto* defaultCard = findVisual(autoRoot, QStringLiteral("settingsAutomationSpaceCard_default"));
                    auto* defaultNameTxt = findVisual(autoRoot, QStringLiteral("settingsAutomationSpaceName_default"));
                    auto* defaultBadge = findVisual(autoRoot, QStringLiteral("settingsAutomationSpaceBadge_default"));
                    auto* trustSeg = findVisual(autoRoot, QStringLiteral("settingsControl_space_trust_default"));
                    auto* loginsRow = findVisual(autoRoot, QStringLiteral("settingsRow_space_logins_default"));
                    auto* loginsSeg = findVisual(autoRoot, QStringLiteral("settingsControl_space_logins_default"));
                    auto* domainsRow = findVisual(autoRoot, QStringLiteral("settingsRow_space_domains_default"));
                    auto* domChips = findVisual(autoRoot, QStringLiteral("settingsControl_space_domains_default"));
                    auto* removedDupToggle = findVisual(autoRoot, QStringLiteral("settingsControl_space_allow_auth_default"));
                    check(autoWin && autoTm && autoSpaceRow && autoSpaceToggle && perSpaceHeader && perSpaceTitle
                            && defaultCard && defaultNameTxt && defaultBadge && trustSeg && loginsRow && loginsSeg
                            && domainsRow && domChips && removedDupToggle == nullptr,
                        "RAV-37/42 AOT: SettingsAutomation exposes Dedicated Automation Space toggle, Per-Space Controls header, Space card header, trust/logins/domains, and zero duplicate allow-auth toggle");

                    if (autoWin && autoTm && autoSpaceToggle && defaultCard && trustSeg && loginsRow && loginsSeg && domainsRow && domChips) {
                        QCoreApplication::processEvents();
                        check(perSpaceTitle->property("text").toString() == QStringLiteral("Per-Space Controls")
                                && perSpaceTitle->property("textFormat").toInt() == static_cast<int>(Qt::PlainText)
                                && defaultNameTxt->property("textFormat").toInt() == static_cast<int>(Qt::PlainText),
                            "RAV-42 UX: Per-Space Controls header and Space name use strict Text.PlainText");

                        // Responsive widths: Wide (900), Medium (650), Narrow (280) with zero overflow
                        for (int w : { 900, 650, 280 }) {
                            autoWin->resize(w, 760);
                            QCoreApplication::processEvents();
                            check(autoSpaceRow->width() <= w + 1.0 && defaultCard->width() <= w + 1.0,
                                "RAV-42 UX: SettingsAutomation cards fit cleanly without overflow across wide/medium/narrow widths");
                        }
                        autoWin->resize(900, 760);
                        QCoreApplication::processEvents();

                        // Initially default Space trust is "off", so Logins and Allowed websites rows are cleanly collapsed!
                        check(defaultCard->property("currentTrust").toString() == QStringLiteral("off")
                                && !loginsRow->isVisible()
                                && !domainsRow->isVisible(),
                            "RAV-42 UX: default Space starts at trust='off' with Logins and Allowed websites rows collapsed");

                        // Click "Read-only" segment inside SettingsSegmented via real QMouseEvent!
                        std::function<QQuickItem*(QQuickItem*)> findReadOnlySeg = [&](QQuickItem* node) -> QQuickItem* {
                            if (!node)
                                return nullptr;
                            if (node->isVisible() && node->property("text").toString() == QStringLiteral("Read-only"))
                                return node->parentItem();
                            for (QQuickItem* child : node->childItems()) {
                                if (auto* found = findReadOnlySeg(child))
                                    return found;
                            }
                            return nullptr;
                        };
                        QQuickItem* readOnlySegItem = findReadOnlySeg(trustSeg);
                        check(readOnlySegItem != nullptr,
                            "RAV-37 AOT: located clickable 'Read-only' segment in SettingsSegmented");
                        if (readOnlySegItem) {
                            QPointF const pt = readOnlySegItem->mapToScene(
                                QPointF(readOnlySegItem->width() * 0.5, readOnlySegItem->height() * 0.5));
                            QMouseEvent press(QEvent::MouseButtonPress, pt, pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QMouseEvent release(QEvent::MouseButtonRelease, pt, pt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(autoWin, &press);
                            QCoreApplication::sendEvent(autoWin, &release);
                            QCoreApplication::processEvents();
                        }

                        // Changing Access MUST NOT silently escalate allow_agent_auth from false -> true,
                        // and legacy/default (shared, allow_agent_auth=false) Spaces must NOT falsely display "Share saved logins"!
                        check(defaultCard->property("currentTrust").toString() == QStringLiteral("read-only")
                                && loginsRow->isVisible()
                                && domainsRow->isVisible()
                                && domChips->isEnabled()
                                && !cfg->spaceAutomationAllowAuth(QStringLiteral("default"))
                                && loginsSeg->property("currentValue").toString().isEmpty(),
                            "RAV-42 UX: clicking 'Read-only' expands Logins & Allowed websites without silently escalating allowAgentAuth");

                        // Explicitly selecting "Share saved logins" grants allowAgentAuth=true; "Sandboxed" clears it!
                        QVariantList const loginsModel = loginsSeg->property("model").toList();
                        bool const shortLoginsLabelsOk = loginsModel.size() == 2
                            && loginsModel[0].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Sandboxed (no logins)")
                            && loginsModel[1].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Share saved logins");
                        QMetaObject::invokeMethod(loginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("shared")));
                        QCoreApplication::processEvents();
                        bool const explicitSharedSynced = cfg->spaceLoginsMode(QStringLiteral("default")) == QStringLiteral("shared")
                            && cfg->spaceAutomationAllowAuth(QStringLiteral("default"))
                            && loginsSeg->property("currentValue").toString() == QStringLiteral("shared");
                        QMetaObject::invokeMethod(loginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("sandboxed")));
                        QCoreApplication::processEvents();
                        bool const sandboxedSynced = cfg->spaceLoginsMode(QStringLiteral("default")) == QStringLiteral("sandboxed")
                            && !cfg->spaceAutomationAllowAuth(QStringLiteral("default"))
                            && loginsSeg->property("currentValue").toString() == QStringLiteral("sandboxed");
                        QMetaObject::invokeMethod(loginsSeg, "activate", Q_ARG(QVariant, QStringLiteral("shared")));
                        QCoreApplication::processEvents();
                        bool const sharedSynced = cfg->spaceLoginsMode(QStringLiteral("default")) == QStringLiteral("shared")
                            && cfg->spaceAutomationAllowAuth(QStringLiteral("default"))
                            && loginsSeg->property("currentValue").toString() == QStringLiteral("shared");
                        check(shortLoginsLabelsOk && explicitSharedSynced && sandboxedSynced && sharedSynced,
                            "RAV-42 UX: Logins control uses short non-truncating labels and only grants allowAgentAuth on explicit Share saved logins");

                        // RAV-37 URL auto-trim: paste full URL into live SettingsDomainChips and press Enter -> emits domainAdded("netflix.com") with zero error!
                        {
                            auto* domInput = findVisual(domChips, QStringLiteral("fallbackDomainInput"));
                            QQmlComponent spyComp(&engine);
                            spyComp.setData(QByteArrayLiteral(
                                "import QtQuick\n"
                                "QtObject {\n"
                                "  property var targetObj: null\n"
                                "  property var captured: []\n"
                                "  property Connections conn: Connections {\n"
                                "    target: targetObj\n"
                                "    function onDomainAdded(dom) { captured = captured.concat([dom]) }\n"
                                "  }\n"
                                "}\n"),
                                QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/TestDomainSpy.qml")));
                            std::unique_ptr<QObject> domSpy(spyComp.create());
                            if (domSpy)
                                domSpy->setProperty("targetObj", QVariant::fromValue(static_cast<QObject*>(domChips)));

                            check(domInput != nullptr && domSpy != nullptr,
                                "RAV-37 URL trim: SettingsDomainChips exposes fallbackDomainInput and domainAdded signal");
                            if (domInput && domSpy) {
                                domInput->forceActiveFocus();
                                domInput->setProperty("text", QStringLiteral("https://www.netflix.com/settings/viewed"));
                                QCoreApplication::processEvents();
                                QKeyEvent enterPress(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                                QKeyEvent enterRelease(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                                QCoreApplication::sendEvent(autoWin, &enterPress);
                                QCoreApplication::sendEvent(autoWin, &enterRelease);
                                QCoreApplication::processEvents();

                                QVariantList const captured1 = domSpy->property("captured").toList();
                                bool const emittedNetflix = captured1.size() == 1
                                    && captured1.first().toString() == QStringLiteral("netflix.com");
                                check(emittedNetflix
                                        && domChips->property("errorMessage").toString().isEmpty()
                                        && domInput->property("text").toString().isEmpty()
                                        && cfg->spaceAutomationAllowedDomains(QStringLiteral("default")).contains(QStringLiteral("netflix.com")),
                                    "RAV-37 URL trim: pasting https://www.netflix.com/settings/viewed + Enter emits domainAdded('netflix.com') with zero error");

                                // Invalid userinfo URL must still show error and NOT emit domainAdded
                                domInput->forceActiveFocus();
                                domInput->setProperty("text", QStringLiteral("https://user:pass@netflix.com/foo"));
                                QCoreApplication::processEvents();
                                QCoreApplication::sendEvent(autoWin, &enterPress);
                                QCoreApplication::sendEvent(autoWin, &enterRelease);
                                QCoreApplication::processEvents();
                                check(domSpy->property("captured").toList().size() == 1
                                        && !domChips->property("errorMessage").toString().isEmpty(),
                                    "RAV-37 URL trim: pasting https://user:pass@netflix.com/foo shows inline error and does not add domain");

                                // Non-strict Fallback mode also trims full URLs cleanly
                                QQmlComponent fbChipsComp(&engine, QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/SettingsDomainChips.qml")));
                                std::unique_ptr<QObject> fbChipsObj(fbChipsComp.create());
                                auto* fbChips = qobject_cast<QQuickItem*>(fbChipsObj.get());
                                check(fbChips != nullptr, "RAV-37 URL trim: standalone SettingsDomainChips creates cleanly");
                                if (fbChips) {
                                    fbChips->setParentItem(autoRoot);
                                    fbChips->setWidth(320);
                                    std::unique_ptr<QObject> fbSpy(spyComp.create());
                                    if (fbSpy)
                                        fbSpy->setProperty("targetObj", QVariant::fromValue(static_cast<QObject*>(fbChips)));
                                    auto* fbInput = findVisual(fbChips, QStringLiteral("fallbackDomainInput"));
                                    if (fbInput) {
                                        fbInput->setProperty("text", QStringLiteral("https://www.amazon.com/gp/css/order-history"));
                                        QMetaObject::invokeMethod(fbChips, "tryAddDomain");
                                        QCoreApplication::processEvents();
                                    }
                                    QVariantList const fbCaptured = fbSpy ? fbSpy->property("captured").toList() : QVariantList {};
                                    check(fbCaptured.size() == 1
                                            && fbCaptured.first().toString() == QStringLiteral("amazon.com")
                                            && fbChips->property("errorMessage").toString().isEmpty(),
                                        "RAV-37 URL trim: Fallback SettingsDomainChips trims full URL to 'amazon.com' with zero error");
                                }
                            }
                        }

                        // Toggle Dedicated Automation Space OFF -> ON: hides then ensures & reveals Automation Space card cleanly!
                        QMetaObject::invokeMethod(autoSpaceToggle, "activate", Q_ARG(QVariant, false));
                        QCoreApplication::processEvents();
                        bool const hiddenWhenOff = !cfg->automationSpaceEnabled()
                            && findVisual(autoRoot, QStringLiteral("settingsAutomationSpaceCard_automation")) == nullptr;

                        QMetaObject::invokeMethod(autoSpaceToggle, "activate", Q_ARG(QVariant, true));
                        QCoreApplication::processEvents();

                        auto* autoCard = findVisual(autoRoot, QStringLiteral("settingsAutomationSpaceCard_automation"));
                        QString autoIcon = QStringLiteral("unset");
                        for (auto const& ws : autoTm->workspaces()) {
                            if (ws.id == QStringLiteral("automation"))
                                autoIcon = ws.icon;
                        }
                        check(hiddenWhenOff
                                && autoCard != nullptr
                                && autoCard->property("currentTrust").toString() == QStringLiteral("read-only")
                                && autoCard->property("currentAllowAuth").toBool()
                                && autoIcon.isEmpty(),
                            "RAV-42 UX: toggling Dedicated Automation Space OFF hides it and ON creates/restores read-only + allowAuth=true card with empty Space icon");

                        // Turning master automation OFF collapses Per-Space list cleanly
                        cfg->setAutomationEnabled(false);
                        QCoreApplication::processEvents();
                        auto* perSpaceList = findVisual(autoRoot, QStringLiteral("settingsAutomationPerSpaceList"));
                        check(perSpaceList && !perSpaceList->isVisible(),
                            "RAV-42 UX: turning master automation OFF collapses Per-Space Controls cleanly");
                    }

                    autoWin->close();
                    QCoreApplication::processEvents();
                }

                cfg->resetCategory(QStringLiteral("automation"));
                cfg->setAutomationEnabled(prevAutoEnabled);
                check(warnings.size() == warningsBeforeAutoUi,
                    "RAV-37 AOT: SettingsAutomation regression test emits 0 QML warnings");
            }

            // RAV-8: CommandPalette open/filter/execute/Esc & external launcher auto-disable in live Main.qml.
            if (!engine.rootObjects().isEmpty()) {
                int const warningsBeforePalette = warnings.size();
                auto* cfg = Ravel::RavelConfig::instance();
                auto* pp = Ravel::PaletteProvider::instance();
                cfg->setPaletteProvider(QStringLiteral("builtin"));
                cfg->setPaletteDisableBuiltinWhenExternal(true);
                cfg->setPaletteEnabled(true);

                auto* root = engine.rootObjects().first();
                auto* tabMgr = root->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* paletteObj = root->findChild<QObject*>(QStringLiteral("commandPalette"));
                if (tabMgr)
                    pp->bind(tabMgr, cfg, Ravel::TabLifecycleManager::instance(), Ravel::FallbackLauncher::instance());
                check(tabMgr != nullptr && paletteObj != nullptr,
                    "RAV-8: Main.qml exposes tabManager and commandPalette");

                if (tabMgr && paletteObj) {
                    int const tabA = tabMgr->createTab(QStringLiteral("https://alpha.example.com"), true, -1, true);
                    int const tabB = tabMgr->createTab(QStringLiteral("https://beta.example.com"), false, -1, true);
                    check(tabMgr->activeTabId() == tabA, "RAV-8: tabA starts active");

                    // 1. Open palette -> visible & populated
                    QMetaObject::invokeMethod(root, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(paletteObj->property("isOpen").toBool(),
                        "RAV-8: CommandPalette opens on toggleCommandPalette()");
                    check(paletteObj->property("results").toList().size() >= 2,
                        "RAV-8: CommandPalette populates initial results");

                    // 2. Filter for "beta" -> top item is tabB -> executeSelected() switches active tab and closes palette
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("beta")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    QVariantList const filtered = paletteObj->property("results").toList();
                    QString const firstId = filtered.isEmpty()
                        ? QStringLiteral("<empty>")
                        : filtered.first().toMap().value(QStringLiteral("id")).toString();
                    check(!filtered.isEmpty() && firstId == QStringLiteral("tab:%1").arg(tabB),
                        "RAV-8: filtering 'beta' ranks tabB first");

                    QVariant execOk;
                    QMetaObject::invokeMethod(paletteObj, "executeSelected", Q_RETURN_ARG(QVariant, execOk));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(execOk.toBool() && tabMgr->activeTabId() == tabB && !paletteObj->property("isOpen").toBool(),
                        "RAV-8: executeSelected() switches to tabB and closes CommandPalette");

                    // 3. Re-open and dismiss with handleEscapeAction() (Esc)
                    QMetaObject::invokeMethod(root, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(paletteObj->property("isOpen").toBool(), "RAV-8: CommandPalette re-opens cleanly");
                    QMetaObject::invokeMethod(root, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(!paletteObj->property("isOpen").toBool(), "RAV-8: Escape closes CommandPalette");

                    // 4. External OS launcher auto-disables built-in CommandPalette. palette.sock
                    // follows only the launcher switch, not automation (RAV-57 M5), so this holds
                    // with automation off (the default).
                    cfg->setPaletteProvider(QStringLiteral("runic"));
                    cfg->setPaletteDisableBuiltinWhenExternal(true);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(!pp->builtinPaletteActive(),
                        "RAV-8: builtinPaletteActive becomes false for runic + disable_builtin_when_external=true");
                    QMetaObject::invokeMethod(root, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(!paletteObj->property("isOpen").toBool(),
                        "RAV-8: CommandPalette refuses to open when auto-disabled for external OS launcher");

                    // Restore default config state cleanly
                    cfg->setPaletteProvider(QStringLiteral("builtin"));
                    cfg->setPaletteDisableBuiltinWhenExternal(true);
                }
                check(warnings.size() == warningsBeforePalette,
                    "RAV-8: CommandPalette interactions emit 0 QML warnings");
            }

            // RAV-10: Native frosted WebCanvasFrame context menu, overlayCovered, custom actions, and Settings Actions card.
            if (!engine.rootObjects().isEmpty()) {
                int const warningsBeforeActions = warnings.size();
                auto* cfg = Ravel::RavelConfig::instance();
                auto* actionsMgr = Ravel::ContextActionsManager::instance();
                auto* root = engine.rootObjects().first();
                auto* rootWindow = qobject_cast<QQuickWindow*>(root);
                auto* tabMgr = root->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = root->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* webContextMenu = root->findChild<QObject*>(QStringLiteral("webContextMenu"));
                auto* actionToast = root->findChild<QObject*>(QStringLiteral("actionToastBanner"));

                check(rootWindow && tabMgr && webCanvas && webContextMenu && actionToast,
                    "RAV-10: Main.qml exposes webCanvasFrame, webContextMenu, and actionToastBanner");

                if (rootWindow && tabMgr && webCanvas && webContextMenu && actionToast) {
                    QTemporaryDir actionsTmp;
                    QString const customTomlPath = actionsTmp.filePath(QStringLiteral("send-notes.toml"));
                    {
                        QFile f(customTomlPath);
                        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                            f.write(
                                "id = \"pres-notes\"\n"
                                "label = \"Send to Notes\"\n"
                                "scopes = [\"link\", \"page\"]\n"
                                "command = [\"/bin/true\", \"{target_url}\"]\n"
                                "stdin_json = true\n");
                            f.close();
                        }
                    }
                    actionsMgr->setActionsDirForTesting(actionsTmp.path(), false);
                    actionsMgr->setSearchPathsForTesting({});
                    QString const prevMotionMode = cfg->motionMode();
                    cfg->setMotionMode(QStringLiteral("off"));
                    cfg->setActionsEnabled(true);

                    QString copiedMarkdown;
                    actionsMgr->setClipboardHookForTesting([&](QString const& text) {
                        copiedMarkdown = text;
                        return true;
                    });
                    QString openedActionsDir;
                    actionsMgr->setOpenFolderHookForTesting([&](QString const& dirPath) {
                        openedActionsDir = dirPath;
                        return true;
                    });

                    int const ctxTab = tabMgr->createTab(QStringLiteral("https://ravelbrowser.com/guide"), true, -1, true);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    auto* activeView = tabMgr->activeWebView();
                    check(activeView != nullptr && activeView->tabId() == ctxTab,
                        "RAV-10: created live tab with active RavelWebViewItem");

                    if (activeView) {
                        activeView->setUsesWaylandSubsurfaceForTesting(true);
                        check(!activeView->overlayCovered(),
                            "RAV-10: overlayCovered starts false before context menu opens");

                        QVariantMap ctx;
                        ctx.insert(QStringLiteral("x"), 140.0);
                        ctx.insert(QStringLiteral("y"), 120.0);
                        ctx.insert(QStringLiteral("tabId"), ctxTab);
                        ctx.insert(QStringLiteral("kind"), QStringLiteral("link"));
                        ctx.insert(QStringLiteral("scopes"), QStringList({
                            QStringLiteral("link"),
                            QStringLiteral("image"),
                            QStringLiteral("selection"),
                            QStringLiteral("page"),
                        }));
                        ctx.insert(QStringLiteral("pageUrl"), QStringLiteral("https://ravelbrowser.com/guide"));
                        ctx.insert(QStringLiteral("pageTitle"), QStringLiteral("Ravel Guide"));
                        ctx.insert(QStringLiteral("linkUrl"), QStringLiteral("https://ravelbrowser.com/docs"));
                        ctx.insert(QStringLiteral("linkText"), QStringLiteral("Ravel Docs"));
                        ctx.insert(QStringLiteral("imageUrl"), QStringLiteral("https://ravelbrowser.com/hero.png"));
                        ctx.insert(QStringLiteral("imageCanBeCopied"), true);
                        ctx.insert(QStringLiteral("hasSelection"), true);
                        ctx.insert(QStringLiteral("selectedText"), QStringLiteral("Composed for Linux"));
                        ctx.insert(QStringLiteral("canGoBack"), true);
                        ctx.insert(QStringLiteral("canGoForward"), false);

                        activeView->triggerContextMenuForTesting(ctx);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                        bool const menuVisible = webContextMenu->property("visible").toBool();
                        qreal const menuX = webContextMenu->property("x").toReal();
                        qreal const menuY = webContextMenu->property("y").toReal();
                        qreal const menuW = webContextMenu->property("width").toReal();
                        qreal const menuH = webContextMenu->property("height").toReal();
                        check(menuVisible, "RAV-10: frosted PopoverCard webContextMenu opens on contextMenuRequested");
                        check(menuX >= 0 && menuY >= 0 && menuX + menuW <= rootWindow->width() && menuY + menuH <= rootWindow->height(),
                            "RAV-10: webContextMenu clamps cleanly inside window bounds");
                        check(activeView->overlayCovered(),
                            "RAV-10: opening webContextMenu sets overlayCovered == true for Wayland subsurface safety");

                        QVariantList const menuItems = webContextMenu->property("menuItems").toList();
                        QStringList itemIds;
                        for (QVariant const& entry : menuItems) {
                            QString const id = entry.toMap().value(QStringLiteral("id")).toString();
                            if (!id.isEmpty())
                                itemIds.append(id);
                        }
                        check(itemIds.contains(QStringLiteral("web:open-link-new-tab"))
                                && itemIds.contains(QStringLiteral("web:copy-link"))
                                && itemIds.contains(QStringLiteral("web:open-image-new-tab"))
                                && itemIds.contains(QStringLiteral("web:copy-image"))
                                && itemIds.contains(QStringLiteral("web:copy-selection"))
                                && itemIds.contains(QStringLiteral("web:back"))
                                && itemIds.contains(QStringLiteral("web:reload"))
                                && itemIds.contains(QStringLiteral("web:open-fallback"))
                                && itemIds.contains(QStringLiteral("action:builtin:copy-markdown-link"))
                                && itemIds.contains(QStringLiteral("action:builtin:copy-selection-markdown"))
                                && itemIds.contains(QStringLiteral("action:pres-notes")),
                            "RAV-10: webContextMenu populates link, image, selection, page, built-in, and custom Send-To-Anything items");

                        // Trigger Open Link in New Tab -> creates background tab cleanly
                        int const countBeforeOpen = tabMgr->rowCount();
                        QMetaObject::invokeMethod(
                            webCanvas,
                            "handleWebContextMenuAction",
                            Q_ARG(QVariant, QStringLiteral("web:open-link-new-tab")));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(tabMgr->rowCount() == countBeforeOpen + 1 && tabMgr->activeTabId() == ctxTab,
                            "RAV-10: Open Link in New Tab opens background tab without stealing focus");

                        // Trigger built-in Copy Markdown Link -> formats [Ravel Docs](https://ravelbrowser.com/docs) + toast
                        QMetaObject::invokeMethod(
                            webCanvas,
                            "handleWebContextMenuAction",
                            Q_ARG(QVariant, QStringLiteral("action:builtin:copy-markdown-link")));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        check(copiedMarkdown == QStringLiteral("[Ravel Docs](https://ravelbrowser.com/docs)"),
                            "RAV-10: Copy Markdown Link formats [Title](URL) cleanly");
                        check(actionToast->property("message").toString() == QStringLiteral("Copied Markdown link"),
                            "RAV-10: actionToastBanner displays Copy Markdown Link confirmation");

                        // Dismiss context menu via Escape -> overlayCovered clears back to false
                        QMetaObject::invokeMethod(root, "handleEscapeAction");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(!webContextMenu->property("visible").toBool() && !activeView->overlayCovered(),
                            "RAV-10: closing webContextMenu clears overlayCovered back to false");
                        activeView->setUsesWaylandSubsurfaceForTesting(false);

                        // MUST-FIX 1 regression: HiDPI DPR=2.0 + zoom=1.5 device -> logical -> CSS coordinate round-trip
                        {
                            // CSS (100, 80) * zoom 1.5 * DPR 2.0 == device (300, 240)
                            QPointF const logical = Ravel::RavelWebViewItem::mapDevicePointToLogicalItem(
                                QPointF(300.0, 240.0), 2.0, 800.0, 600.0);
                            QPoint const css = Ravel::RavelWebViewItem::mapLogicalItemPointToCss(
                                logical.x(), logical.y(), 1.5);
                            QPointF const clamped = Ravel::RavelWebViewItem::mapDevicePointToLogicalItem(
                                QPointF(3000.0, 2000.0), 2.0, 800.0, 600.0);
                            check(std::abs(logical.x() - 150.0) < 0.01 && std::abs(logical.y() - 120.0) < 0.01
                                    && css == QPoint(100, 80)
                                    && std::abs(clamped.x() - 800.0) < 0.01 && std::abs(clamped.y() - 600.0) < 0.01,
                                "RAV-10 MUST-FIX 1: DPR=2.0 + zoom=1.5 maps device (300,240) -> logical (150,120) -> CSS (100,80) and clamps bounds");
                        }

                        // MUST-FIX 3 regression: WebCanvasFrame strictly blocks file:// and javascript: for Open Link/Image in New Tab
                        {
                            QVariantMap unsafeCtx;
                            unsafeCtx.insert(QStringLiteral("x"), 60.0);
                            unsafeCtx.insert(QStringLiteral("y"), 60.0);
                            unsafeCtx.insert(QStringLiteral("tabId"), ctxTab);
                            unsafeCtx.insert(QStringLiteral("kind"), QStringLiteral("link"));
                            unsafeCtx.insert(QStringLiteral("scopes"), QStringList({
                                QStringLiteral("link"),
                                QStringLiteral("image"),
                                QStringLiteral("page"),
                            }));
                            unsafeCtx.insert(QStringLiteral("pageUrl"), QStringLiteral("https://ravelbrowser.com/guide"));
                            unsafeCtx.insert(QStringLiteral("pageTitle"), QStringLiteral("Ravel Guide"));
                            unsafeCtx.insert(QStringLiteral("linkUrl"), QStringLiteral("file:///etc/passwd"));
                            unsafeCtx.insert(QStringLiteral("imageUrl"), QStringLiteral("javascript:alert(1)"));
                            unsafeCtx.insert(QStringLiteral("canGoBack"), false);
                            unsafeCtx.insert(QStringLiteral("canGoForward"), false);

                            activeView->triggerContextMenuForTesting(unsafeCtx);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            QVariantList const unsafeItems = webContextMenu->property("menuItems").toList();
                            QStringList unsafeIds;
                            for (QVariant const& entry : unsafeItems) {
                                QString const id = entry.toMap().value(QStringLiteral("id")).toString();
                                if (!id.isEmpty())
                                    unsafeIds.append(id);
                            }
                            check(!unsafeIds.contains(QStringLiteral("web:open-link-new-tab"))
                                    && !unsafeIds.contains(QStringLiteral("web:open-link-peek"))
                                    && !unsafeIds.contains(QStringLiteral("web:open-image-new-tab")),
                                "RAV-10 MUST-FIX 3: WebCanvasFrame hides Open Link/Image in New Tab and Mini Ravel for file:// and javascript: URLs");

                            int const countBeforeUnsafe = tabMgr->rowCount();
                            QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:open-link-new-tab")));
                            QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:open-link-peek")));
                            QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:open-image-new-tab")));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            check(tabMgr->rowCount() == countBeforeUnsafe,
                                "RAV-10 MUST-FIX 3: WebCanvasFrame rejects file:///etc/passwd and javascript:alert(1) in direct action dispatch");
                            QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        }

                        // MUST-FIX 3 regression: PeekWindow blocks file://, javascript:, ravel:// and honors link_open_position
                        if (auto* peekWinObj = root->findChild<QObject*>(QStringLiteral("peekWindow"))) {
                            QVariantMap peekUnsafe;
                            peekUnsafe.insert(QStringLiteral("x"), 40.0);
                            peekUnsafe.insert(QStringLiteral("y"), 40.0);
                            peekUnsafe.insert(QStringLiteral("pageUrl"), QStringLiteral("https://ravelbrowser.com/peek"));
                            peekUnsafe.insert(QStringLiteral("pageTitle"), QStringLiteral("Peek Page"));
                            peekUnsafe.insert(QStringLiteral("linkUrl"), QStringLiteral("file:///etc/passwd"));
                            peekUnsafe.insert(QStringLiteral("imageUrl"), QStringLiteral("javascript:alert(1)"));
                            peekUnsafe.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("link"), QStringLiteral("image"), QStringLiteral("page") }));

                            QMetaObject::invokeMethod(
                                peekWinObj,
                                "openPeekContextMenu",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                                Q_ARG(QVariant, peekUnsafe));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                            auto* peekMenu = peekWinObj->findChild<QObject*>(QStringLiteral("peekWebContextMenu"));
                            QStringList peekUnsafeIds;
                            if (peekMenu) {
                                for (QVariant const& entry : peekMenu->property("menuItems").toList()) {
                                    QString const id = entry.toMap().value(QStringLiteral("id")).toString();
                                    if (!id.isEmpty())
                                        peekUnsafeIds.append(id);
                                }
                            }
                            int const countBeforePeekUnsafe = tabMgr->rowCount();
                            QMetaObject::invokeMethod(peekWinObj, "handlePeekContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:open-link-new-tab")));
                            QMetaObject::invokeMethod(peekWinObj, "handlePeekContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:open-image-new-tab")));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            check(!peekUnsafeIds.contains(QStringLiteral("web:open-link-new-tab"))
                                    && !peekUnsafeIds.contains(QStringLiteral("web:open-image-new-tab"))
                                    && tabMgr->rowCount() == countBeforePeekUnsafe,
                                "RAV-10 MUST-FIX 3: PeekWindow hides and rejects file:// and javascript: Open Link/Image in New Tab");

                            // Also reject ravel://settings via openUrlFromPeekInMainWindow
                            QVariant peekInternalRes;
                            QMetaObject::invokeMethod(root, "openUrlFromPeekInMainWindow",
                                Q_RETURN_ARG(QVariant, peekInternalRes),
                                Q_ARG(QVariant, QStringLiteral("ravel://settings")));
                            check(peekInternalRes.toInt() == -1 && tabMgr->rowCount() == countBeforePeekUnsafe,
                                "RAV-10 MUST-FIX 3: PeekWindow rejects ravel://settings in openUrlFromPeekInMainWindow");

                            // Valid https:// link in Peek honors [tabs] link_open_position = "top" via openUrlFromSource
                            QString const prevLinkPos = cfg->linkOpenPosition();
                            cfg->setLinkOpenPosition(QStringLiteral("top"));
                            QVariantMap peekSafe;
                            peekSafe.insert(QStringLiteral("x"), 40.0);
                            peekSafe.insert(QStringLiteral("y"), 40.0);
                            peekSafe.insert(QStringLiteral("pageUrl"), QStringLiteral("https://ravelbrowser.com/peek"));
                            peekSafe.insert(QStringLiteral("pageTitle"), QStringLiteral("Peek Page"));
                            peekSafe.insert(QStringLiteral("linkUrl"), QStringLiteral("https://ravelbrowser.com/from-peek"));
                            peekSafe.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("link"), QStringLiteral("page") }));
                            QMetaObject::invokeMethod(
                                peekWinObj,
                                "openPeekContextMenu",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                                Q_ARG(QVariant, peekSafe));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            int const countBeforePeekSafe = tabMgr->rowCount();
                            QMetaObject::invokeMethod(peekWinObj, "handlePeekContextMenuAction",
                                Q_ARG(QVariant, QStringLiteral("web:open-link-new-tab")));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            bool const openedAtTop = (tabMgr->rowCount() == countBeforePeekSafe + 1)
                                && (tabMgr->activeTabId() == ctxTab)
                                && (tabMgr->tabAt(0) != nullptr)
                                && (tabMgr->tabAt(0)->url == QStringLiteral("https://ravelbrowser.com/from-peek"));
                            check(openedAtTop,
                                "RAV-10 MUST-FIX 3: PeekWindow Open Link in New Tab honors link_open_position='top' via openUrlFromSource");
                            cfg->setLinkOpenPosition(prevLinkPos);
                            if (peekMenu) {
                                QMetaObject::invokeMethod(peekMenu, "closeInternally");
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            }
                        }

                        // RAV-10 (#bug-01a272c1): PopoverCard must compute deterministic height on openAt()
                        // and reactively resize/re-clamp without stale tall height or stale scroll offset
                        // when transitioning tall -> short or short -> tall.
                        {
                            QVariantList tallItems;
                            tallItems.append(QVariantMap { { QStringLiteral("header"), QStringLiteral("Primary Actions") } });
                            for (int i = 0; i < 7; ++i) {
                                tallItems.append(QVariantMap {
                                    { QStringLiteral("id"), QStringLiteral("tall:a%1").arg(i) },
                                    { QStringLiteral("label"), QStringLiteral("Action A%1").arg(i) },
                                });
                            }
                            tallItems.append(QVariantMap { { QStringLiteral("separator"), true } });
                            tallItems.append(QVariantMap { { QStringLiteral("header"), QStringLiteral("Secondary Actions") } });
                            for (int i = 0; i < 5; ++i) {
                                tallItems.append(QVariantMap {
                                    { QStringLiteral("id"), QStringLiteral("tall:b%1").arg(i) },
                                    { QStringLiteral("label"), QStringLiteral("Action B%1").arg(i) },
                                });
                            }
                            tallItems.append(QVariantMap { { QStringLiteral("separator"), true } });
                            tallItems.append(QVariantMap {
                                { QStringLiteral("id"), QStringLiteral("tall:c0") },
                                { QStringLiteral("label"), QStringLiteral("Action C0") },
                            });
                            tallItems.append(QVariantMap {
                                { QStringLiteral("id"), QStringLiteral("tall:c1") },
                                { QStringLiteral("label"), QStringLiteral("Close tab") },
                                { QStringLiteral("destructive"), true },
                            });

                            QVariantList shortItems;
                            for (int i = 0; i < 4; ++i) {
                                shortItems.append(QVariantMap {
                                    { QStringLiteral("id"), QStringLiteral("short:%1").arg(i) },
                                    { QStringLiteral("label"), QStringLiteral("Short Action %1").arg(i) },
                                });
                            }

                            // 14 rows * 28 + 2 headers * 22 + 2 separators * 9 + 17 gaps * 2 + 8 vertical padding = 496
                            qreal const expectedTallHeight = 14 * 28 + 2 * 22 + 2 * 9 + 17 * 2 + 8;
                            // 4 rows * 28 + 3 gaps * 2 + 8 vertical padding = 126
                            qreal const expectedShortHeight = 4 * 28 + 3 * 2 + 8;

                            auto* menuScroll = webContextMenu->findChild<QObject*>(QStringLiteral("popoverMenuScroll"));

                            // 1) Open tall menu (14 items + 2 headers + 2 separators)
                            webContextMenu->setProperty("menuItems", tallItems);
                            QMetaObject::invokeMethod(
                                webContextMenu,
                                "openAt",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(webCanvas))),
                                Q_ARG(QVariant, 40.0),
                                Q_ARG(QVariant, 40.0));
                            qreal const tallHeightImmediate = webContextMenu->property("height").toReal();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            qreal const tallHeight = webContextMenu->property("height").toReal();
                            if (menuScroll)
                                menuScroll->setProperty("contentY", 36.0);

                            // 2) Close and immediately reopen with short 4-item menu -> ZERO stale tall height or scroll offset
                            QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                            webContextMenu->setProperty("menuItems", shortItems);
                            QMetaObject::invokeMethod(
                                webContextMenu,
                                "openAt",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(webCanvas))),
                                Q_ARG(QVariant, 40.0),
                                Q_ARG(QVariant, 40.0));
                            qreal const shortHeightImmediate = webContextMenu->property("height").toReal();
                            qreal const scrollAfterReopenImmediate = menuScroll ? menuScroll->property("contentY").toReal() : 0.0;
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            qreal const shortHeightSettled = webContextMenu->property("height").toReal();
                            qreal const scrollAfterReopenSettled = menuScroll ? menuScroll->property("contentY").toReal() : 0.0;

                            check(std::abs(tallHeightImmediate - expectedTallHeight) <= 2.0
                                    && std::abs(tallHeight - expectedTallHeight) <= 2.0
                                    && shortHeightImmediate < tallHeight
                                    && std::abs(shortHeightImmediate - expectedShortHeight) <= 2.0
                                    && std::abs(shortHeightSettled - expectedShortHeight) <= 2.0
                                    && std::abs(scrollAfterReopenImmediate) < 0.5
                                    && std::abs(scrollAfterReopenSettled) < 0.5,
                                "RAV-10 (#bug-01a272c1): PopoverCard shrinks immediately from 14+2+2 tall menu to 4-item short menu on first open with zero dead bottom space and reset contentY");

                            // 3) Direct reopen short -> tall (without closing first) -> expands immediately
                            webContextMenu->setProperty("menuItems", tallItems);
                            QMetaObject::invokeMethod(
                                webContextMenu,
                                "openAt",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(webCanvas))),
                                Q_ARG(QVariant, 40.0),
                                Q_ARG(QVariant, 40.0));
                            qreal const reopenedTallImmediate = webContextMenu->property("height").toReal();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            qreal const reopenedTallSettled = webContextMenu->property("height").toReal();

                            // 4) Direct reopen tall -> short near bottom edge -> shrinks and clamps Y cleanly for short height
                            qreal const nearBottomY = std::max(40.0, rootWindow->height() - 160.0);
                            webContextMenu->setProperty("menuItems", shortItems);
                            QMetaObject::invokeMethod(
                                webContextMenu,
                                "openAt",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(webCanvas))),
                                Q_ARG(QVariant, 40.0),
                                Q_ARG(QVariant, nearBottomY));
                            qreal const directShortImmediate = webContextMenu->property("height").toReal();
                            qreal const directShortY = webContextMenu->property("y").toReal();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            qreal const directShortSettled = webContextMenu->property("height").toReal();

                            // 5) Reactive resize while open when menuItems mutates dynamically
                            webContextMenu->setProperty("menuItems", tallItems);
                            qreal const liveGrowHeight = webContextMenu->property("height").toReal();
                            qreal const liveGrowY = webContextMenu->property("y").toReal();
                            bool const liveGrowClamped = liveGrowY >= 6.0 && (liveGrowY + liveGrowHeight) <= (rootWindow->height() - 6.0);
                            webContextMenu->setProperty("menuItems", shortItems);
                            qreal const liveShrinkHeight = webContextMenu->property("height").toReal();

                            check(reopenedTallImmediate > shortHeightSettled
                                    && std::abs(reopenedTallImmediate - expectedTallHeight) <= 2.0
                                    && std::abs(reopenedTallSettled - expectedTallHeight) <= 2.0
                                    && directShortImmediate < reopenedTallSettled
                                    && std::abs(directShortImmediate - expectedShortHeight) <= 2.0
                                    && std::abs(directShortSettled - expectedShortHeight) <= 2.0
                                    && directShortY > (rootWindow->height() - expectedTallHeight)
                                    && (directShortY + directShortImmediate) <= (rootWindow->height() - 6.0)
                                    && std::abs(liveGrowHeight - expectedTallHeight) <= 2.0
                                    && liveGrowClamped
                                    && std::abs(liveShrinkHeight - expectedShortHeight) <= 2.0,
                                "RAV-10 (#bug-01a272c1): PopoverCard handles short->tall, direct tall->short near bottom edge, and live menuItems resize/re-clamping cleanly");

                            QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                            // 6) RAV-10 (#bug-01a272dc-7967): Dynamic width sizing fits long labels + shortcuts without premature truncation!
                            QVariantList wideMenuItems;
                            wideMenuItems.append(QVariantMap {
                                { QStringLiteral("id"), QStringLiteral("split-next") },
                                { QStringLiteral("label"), QStringLiteral("Split View with next tab") },
                            });
                            wideMenuItems.append(QVariantMap {
                                { QStringLiteral("id"), QStringLiteral("open-fallback") },
                                { QStringLiteral("label"), QStringLiteral("Open in Fallback Browser") },
                                { QStringLiteral("shortcut"), QStringLiteral("Ctrl+Shift+F") },
                            });
                            webContextMenu->setProperty("menuItems", wideMenuItems);
                            QMetaObject::invokeMethod(
                                webContextMenu,
                                "openAt",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                                Q_ARG(QVariant, 80.0),
                                Q_ARG(QVariant, 80.0));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            qreal const wideCardW = webContextMenu->property("width").toReal();
                            QVariant fallbackRowVar;
                            QMetaObject::invokeMethod(
                                webContextMenu,
                                "findRowById",
                                Q_RETURN_ARG(QVariant, fallbackRowVar),
                                Q_ARG(QVariant, QStringLiteral("open-fallback")));
                            auto* fallbackRow = qobject_cast<QQuickItem*>(fallbackRowVar.value<QObject*>());
                            bool fallbackNotTruncated = false;
                            if (fallbackRow) {
                                for (auto* child : fallbackRow->findChildren<QQuickItem*>()) {
                                    if (child && child->property("text").toString() == QStringLiteral("Open in Fallback Browser")) {
                                        fallbackNotTruncated = !child->property("truncated").toBool()
                                            && child->width() >= child->implicitWidth() - 1.0;
                                        break;
                                    }
                                }
                            }
                            check(wideCardW > 248.0 && wideCardW <= 340.0 && fallbackNotTruncated,
                                "RAV-10 (#bug-01a272dc-7967): PopoverCard widens dynamically up to 340px so 'Open in Fallback Browser' + shortcut renders untruncated");
                            QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        }

                        // RAV-9: Frosted inline AutofillPopup (non-focus-stealing inline mode, typing auto-dismiss, manual focused keyboard navigation, TOTP action, Escape dismiss, CSS->logical zoom math)
                        if (auto* autofillPopup = webCanvas->findChild<QObject*>(QStringLiteral("autofillPopup"))) {
                            activeView->setUsesWaylandSubsurfaceForTesting(true);
                            rootWindow->requestActivate();
                            activeView->forceActiveFocus();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                            QVariantList credEntries;
                            credEntries.append(QVariantMap {
                                { QStringLiteral("providerId"), QStringLiteral("1password") },
                                { QStringLiteral("providerName"), QStringLiteral("1Password") },
                                { QStringLiteral("itemId"), QStringLiteral("item-alpha") },
                                { QStringLiteral("title"), QStringLiteral("GitHub Work") },
                                { QStringLiteral("username"), QStringLiteral("alice@work.example") },
                                { QStringLiteral("hasTotp"), true },
                            });
                            credEntries.append(QVariantMap {
                                { QStringLiteral("providerId"), QStringLiteral("1password") },
                                { QStringLiteral("providerName"), QStringLiteral("1Password") },
                                { QStringLiteral("itemId"), QStringLiteral("item-beta") },
                                { QStringLiteral("title"), QStringLiteral("GitHub Personal") },
                                { QStringLiteral("username"), QStringLiteral("alice@home.example") },
                                { QStringLiteral("hasTotp"), false },
                            });
                            QVariantMap fieldRect {
                                { QStringLiteral("x"), 120.0 },
                                { QStringLiteral("y"), 160.0 },
                                { QStringLiteral("width"), 260.0 },
                                { QStringLiteral("height"), 36.0 },
                            };

                            // 1) Inline auto-open (takeFocus=false): must NOT steal activeFocus from RavelWebViewItem, still sets overlayCovered, auto-dismisses on typing
                            QMetaObject::invokeMethod(
                                autofillPopup,
                                "openForField",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                                Q_ARG(QVariant, fieldRect),
                                Q_ARG(QVariant, QStringLiteral("https://github.com")),
                                Q_ARG(QVariant, QStringLiteral("github.com")),
                                Q_ARG(QVariant, credEntries),
                                Q_ARG(QVariant, QStringLiteral("username")),
                                Q_ARG(QVariant, QString()),
                                Q_ARG(QVariant, false));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                            bool const afInlineOpen = autofillPopup->property("visible").toBool();
                            qreal const afX = autofillPopup->property("x").toReal();
                            qreal const afY = autofillPopup->property("y").toReal();
                            qreal const afW = autofillPopup->property("width").toReal();
                            qreal const afH = autofillPopup->property("height").toReal();
                            check(afInlineOpen, "RAV-9: frosted AutofillPopup opens anchored below login field");
                            check(afX >= 0 && afY >= 0 && afX + afW <= rootWindow->width() && afY + afH <= rootWindow->height(),
                                "RAV-9: AutofillPopup clamps strictly inside window bounds");
                            check(activeView->overlayCovered(),
                                "RAV-9: opening AutofillPopup sets overlayCovered == true for Wayland subsurface safety");
                            check(!autofillPopup->property("manualFocus").toBool()
                                    && !autofillPopup->property("focus").toBool()
                                    && activeView->hasActiveFocus(),
                                "RAV-9 (#bug-01a27583): inline AutofillPopup does NOT steal activeFocus from RavelWebViewItem");

                            emit activeView->inlineAutofillDismissRequested();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                            check(!autofillPopup->property("visible").toBool()
                                    && !activeView->overlayCovered()
                                    && activeView->hasActiveFocus(),
                                "RAV-9 (#bug-01a27583): typing into RavelWebViewItem auto-dismisses inline AutofillPopup and preserves focus");

                            // 2) Manual trigger (takeFocus=true): takes keyboard focus for Down/Up/Enter and Escape returns focus to RavelWebViewItem
                            QMetaObject::invokeMethod(
                                autofillPopup,
                                "openForField",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                                Q_ARG(QVariant, fieldRect),
                                Q_ARG(QVariant, QStringLiteral("https://github.com")),
                                Q_ARG(QVariant, QStringLiteral("github.com")),
                                Q_ARG(QVariant, credEntries),
                                Q_ARG(QVariant, QStringLiteral("username")),
                                Q_ARG(QVariant, QString()),
                                Q_ARG(QVariant, true));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                            check(autofillPopup->property("visible").toBool()
                                    && autofillPopup->property("manualFocus").toBool()
                                    && autofillPopup->property("focus").toBool()
                                    && !activeView->hasActiveFocus(),
                                "RAV-9 (#bug-01a27583): manual AutofillPopup takes keyboard focus for arrow/Enter navigation");

                            // Keyboard navigation: selectNext moves 0 -> 1, selectPrevious moves 1 -> 0
                            check(autofillPopup->property("selectedIndex").toInt() == 0,
                                "RAV-9: AutofillPopup starts with first credential selected");
                            QMetaObject::invokeMethod(autofillPopup, "selectNext");
                            check(autofillPopup->property("selectedIndex").toInt() == 1,
                                "RAV-9: AutofillPopup Down advances selectedIndex to 1");
                            QMetaObject::invokeMethod(autofillPopup, "selectPrevious");
                            check(autofillPopup->property("selectedIndex").toInt() == 0,
                                "RAV-9: AutofillPopup Up returns selectedIndex to 0");

                            // Escape dismisses popup, clears overlayCovered, and restores activeFocus to RavelWebViewItem
                            QMetaObject::invokeMethod(root, "handleEscapeAction");
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                            check(!autofillPopup->property("visible").toBool()
                                    && !activeView->overlayCovered()
                                    && activeView->hasActiveFocus(),
                                "RAV-9: Escape dismisses AutofillPopup, clears overlayCovered, and restores focus to RavelWebViewItem");

                            // 3) Re-open inline for OTP (takeFocus=false) and test explicit Fill Code (totpOnly=true)
                            QMetaObject::invokeMethod(
                                autofillPopup,
                                "openForField",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                                Q_ARG(QVariant, fieldRect),
                                Q_ARG(QVariant, QStringLiteral("https://github.com")),
                                Q_ARG(QVariant, QStringLiteral("github.com")),
                                Q_ARG(QVariant, credEntries),
                                Q_ARG(QVariant, QStringLiteral("otp")),
                                Q_ARG(QVariant, QString()),
                                Q_ARG(QVariant, false));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                            check(autofillPopup->property("visible").toBool() && activeView->hasActiveFocus(),
                                "RAV-9 (#bug-01a27583): inline OTP AutofillPopup keeps RavelWebViewItem focused");
                            QVariant actRes;
                            QMetaObject::invokeMethod(
                                autofillPopup,
                                "activateEntry",
                                Q_RETURN_ARG(QVariant, actRes),
                                Q_ARG(QVariant, 0),
                                Q_ARG(QVariant, true));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                            check(actRes.toBool() && !autofillPopup->property("visible").toBool(),
                                "RAV-9: AutofillPopup explicit TOTP Fill Code selection closes popup cleanly");
                            activeView->setUsesWaylandSubsurfaceForTesting(false);

                            // CSS rect -> logical item rect zoom scaling & clamping check
                            QRectF const scaledRect = Ravel::RavelWebViewItem::mapCssRectToLogicalItem(
                                QRectF(100.0, 80.0, 200.0, 32.0), 1.5, 800.0, 600.0);
                            check(std::abs(scaledRect.x() - 150.0) < 0.01
                                    && std::abs(scaledRect.y() - 120.0) < 0.01
                                    && std::abs(scaledRect.width() - 300.0) < 0.01
                                    && std::abs(scaledRect.height() - 48.0) < 0.01,
                                "RAV-9: mapCssRectToLogicalItem scales CSS rect by zoom=1.5 accurately");

                            // M1 & M3 script hardening assertions: atomic location.origin check & zero TOTP leak on normal login fill
                            QString const loginFillJs = Ravel::RavelWebViewItem::buildSafeFillScript(
                                QStringLiteral("https://github.com"),
                                QStringLiteral("alice"),
                                QStringLiteral("pw"),
                                QStringLiteral("999888"),
                                /*totpOnly=*/false,
                                QStringLiteral("otp"));
                            check(loginFillJs.contains(QStringLiteral("location.origin !== p.origin"))
                                    && loginFillJs.contains(QStringLiteral("\"origin\":\"https://github.com\""))
                                    && !loginFillJs.contains(QStringLiteral("999888")),
                                "RAV-9 M1/M3: buildSafeFillScript enforces atomic location.origin check and never embeds totp when totpOnly=false");
                        }
                    }

                    // Verify Settings -> Shortcuts Right-Click Actions card renders & toggles cleanly
                    QQmlComponent scHostComp(&engine);
                    scHostComp.setData(
                        "import QtQuick\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    width: 960; height: 720; visible: true\n"
                        "    SettingsPage {\n"
                        "        anchors.fill: parent\n"
                        "        section: 'shortcuts'\n"
                        "        hostMode: 'tab'\n"
                        "    }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_settings_actions_card.qml")));
                    QScopedPointer<QObject> scWinObj(scHostComp.create());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    std::function<QQuickItem*(QQuickItem*, QString const&)> findQuickItem =
                        [&](QQuickItem* item, QString const& name) -> QQuickItem* {
                        if (!item)
                            return nullptr;
                        if (item->objectName() == name)
                            return item;
                        for (QQuickItem* child : item->childItems()) {
                            if (auto* found = findQuickItem(child, name))
                                return found;
                        }
                        return nullptr;
                    };
                    auto* scWin = qobject_cast<QQuickWindow*>(scWinObj.data());
                    QQuickItem* scRootItem = scWin ? scWin->contentItem() : nullptr;
                    auto* actionsCard = findQuickItem(scRootItem, QStringLiteral("settingsCard_actions"));
                    auto* actionsToggle = findQuickItem(scRootItem, QStringLiteral("settingsControl_actions_enabled"));
                    auto* builtinRow = findQuickItem(scRootItem, QStringLiteral("settingsRow_action_builtin:copy-markdown-link"));
                    auto* customRow = findQuickItem(scRootItem, QStringLiteral("settingsRow_customAction_pres-notes"));
                    auto* openFolderBtn = findQuickItem(scRootItem, QStringLiteral("settingsButton_openActionsFolder"));
                    check(actionsCard != nullptr && actionsToggle != nullptr && builtinRow != nullptr
                            && customRow != nullptr && openFolderBtn != nullptr,
                        "RAV-10: Settings Shortcuts page renders Right-Click Actions card, built-in toggles, custom action row, and Open Actions Folder button");

                    actionsMgr->setActionEnabled(QStringLiteral("builtin:copy-markdown-link"), false);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(cfg->isActionDisabled(QStringLiteral("builtin:copy-markdown-link")),
                        "RAV-10: toggling built-in action persists disabled ID in RavelConfig");
                    actionsMgr->setActionEnabled(QStringLiteral("builtin:copy-markdown-link"), true);

                    actionsMgr->openActionsFolder();
                    check(openedActionsDir == actionsTmp.path(),
                        "RAV-10: Open Actions Folder invokes sandboxed folder opener cleanly");

                    if (scWin) {
                        scWin->close();
                        QCoreApplication::processEvents();
                    }

                    // RAV-9: Verify Settings -> Passwords & Autofill card renders, toggles cleanly, and fits narrow 280px mode
                    {
                        QQmlComponent pwHostComp(&engine);
                        pwHostComp.setData(
                            "import QtQuick\n"
                            "import Ravel.Shell\n"
                            "Window {\n"
                            "    width: 960; height: 720; visible: true\n"
                            "    SettingsPage {\n"
                            "        objectName: 'pwSettingsPage'\n"
                            "        anchors.fill: parent\n"
                            "        section: 'passwords'\n"
                            "        hostMode: 'tab'\n"
                            "    }\n"
                            "}\n",
                            QUrl(QStringLiteral("qrc:/test_settings_passwords_card.qml")));
                        QScopedPointer<QObject> pwWinObj(pwHostComp.create());
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        auto* pwWin = qobject_cast<QQuickWindow*>(pwWinObj.data());
                        QQuickItem* pwRootItem = pwWin ? pwWin->contentItem() : nullptr;
                        auto* pwCard = findQuickItem(pwRootItem, QStringLiteral("settingsCard_credentials"));
                        auto* pwEnabled = findQuickItem(pwRootItem, QStringLiteral("settingsControl_credentials_enabled"));
                        auto* pwProvider = findQuickItem(pwRootItem, QStringLiteral("settingsControl_credentials_provider"));
                        auto* pwInline = findQuickItem(pwRootItem, QStringLiteral("settingsControl_credentials_inline_popup"));
                        auto* pwTotp = findQuickItem(pwRootItem, QStringLiteral("settingsControl_credentials_fill_totp"));
                        auto* pwRefresh = findQuickItem(pwRootItem, QStringLiteral("settingsButton_refreshCredentials"));
                        check(pwCard != nullptr && pwEnabled != nullptr && pwProvider != nullptr
                                && pwInline != nullptr && pwTotp != nullptr && pwRefresh != nullptr,
                            "RAV-9: Settings Passwords page renders all credentials controls and Refresh button");

                        QMetaObject::invokeMethod(pwProvider, "activate", Q_ARG(QVariant, QStringLiteral("1password")));
                        QMetaObject::invokeMethod(pwInline, "activate", Q_ARG(QVariant, false));
                        QMetaObject::invokeMethod(pwTotp, "activate", Q_ARG(QVariant, false));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(cfg->credentialsProvider() == QStringLiteral("1password")
                                && !cfg->credentialsInlinePopup()
                                && !cfg->credentialsFillTotp(),
                            "RAV-9: Settings Passwords controls update RavelConfig cleanly");
                        cfg->resetCategory(QStringLiteral("passwords"));

                        // Narrow 280px floor: zero row overflow
                        if (pwWin) {
                            pwWin->resize(280, 640);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                            auto* pwPage = findQuickItem(pwRootItem, QStringLiteral("pwSettingsPage"));
                            bool narrowOk = pwPage && pwPage->property("layoutMode").toString() == QStringLiteral("narrow");
                            for (QString const& rName : {
                                     QStringLiteral("settingsRow_credentials_enabled"),
                                     QStringLiteral("settingsRow_credentials_provider"),
                                     QStringLiteral("settingsRow_credentials_status"),
                                     QStringLiteral("settingsRow_credentials_inline_popup"),
                                     QStringLiteral("settingsRow_credentials_fill_totp") }) {
                                if (auto* rItem = findQuickItem(pwPage, rName)) {
                                    QPointF const tl = rItem->mapToItem(pwPage, QPointF(0, 0));
                                    if (tl.x() < -1.0 || tl.x() + rItem->width() > pwPage->width() + 1.5)
                                        narrowOk = false;
                                }
                            }
                            check(narrowOk, "RAV-9: Settings Passwords fits narrow 280px floor with zero row overflow");
                            pwWin->close();
                            QCoreApplication::processEvents();
                        }
                    }

                    actionsMgr->setActionsDirForTesting(cleanActionsDir.path(), false);
                    actionsMgr->setClipboardHookForTesting(nullptr);
                    actionsMgr->setOpenFolderHookForTesting(nullptr);
                    cfg->setMotionMode(prevMotionMode);
                }

                check(warnings.size() == warningsBeforeActions,
                    "RAV-10: web context menu & Settings Right-Click Actions emit 0 QML warnings");
            }

            // RAV-40: Concentric PopoutGeometry, UrlPill isolated + HoverHandler regression,
            // SiteControlPopover AOT reactivity, and FadeText backward-compatibility checks (§7.2).
            {
                int const warningsBeforeRav40 = static_cast<int>(warnings.size());
                auto* ravelCfg = Ravel::RavelConfig::instance();
                QString const prevMotion40 = ravelCfg->motionMode();
                ravelCfg->setMotionMode(QStringLiteral("full"));

                std::function<QQuickItem*(QQuickItem*, QString const&)> findVis40 =
                    [&](QQuickItem* node, QString const& name) -> QQuickItem* {
                    if (!node)
                        return nullptr;
                    if (node->objectName() == name)
                        return node;
                    for (QQuickItem* child : node->childItems()) {
                        if (auto* f = findVis40(child, name))
                            return f;
                    }
                    return nullptr;
                };

                // 1. Geometry (pure JS PopoutGeometry.js): radius table, left/right mirroring, clamping, diagonal d >= g
                {
                    QQmlComponent geoComp(&engine);
                    QString const geoJsUrl = QUrl::fromLocalFile(
                        QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/PopoutGeometry.js")).toString();
                    QString const geoQml = QStringLiteral(
                        "import QtQuick\n"
                        "import \"%1\" as PopoutGeometry\n"
                        "QtObject {\n"
                        "    function testRadius(R, g, rMin, rMax) { return PopoutGeometry.concentricRadius(R, g, rMin, rMax) }\n"
                        "    function testSite(cx, cy, cw, ch, sx, side, w, h, g) {\n"
                        "        return PopoutGeometry.siteControlsRect({ x: cx, y: cy, width: cw, height: ch }, sx, side, w, h, g)\n"
                        "    }\n"
                        "    function testHover(cx, cy, cw, ch, sx, side, w, h, g, rcy, off) {\n"
                        "        return PopoutGeometry.tabHoverRect({ x: cx, y: cy, width: cw, height: ch }, sx, side, w, h, g, rcy, off)\n"
                        "    }\n"
                        "}\n").arg(geoJsUrl);
                    geoComp.setData(geoQml.toUtf8(), QUrl(QStringLiteral("qrc:/test_rav40_geometry.qml")));
                    QScopedPointer<QObject> geoObj(geoComp.create());
                    check(!geoObj.isNull(), "RAV-40: PopoutGeometry.js component loads cleanly");
                    if (!geoObj.isNull()) {
                        struct RadiusRow { int R; int g; int rMin; int expected; };
                        std::vector<RadiusRow> const rows = {
                            { 0, 8, 10, 10 },
                            { 10, 6, 8, 8 },
                            { 10, 8, 10, 10 },
                            { 10, 10, 12, 12 },
                            { 20, 8, 10, 12 },
                            { 24, 8, 10, 16 },
                            { 40, 8, 10, 18 },
                        };
                        bool allRadiusOk = true;
                        for (auto const& row : rows) {
                            QVariant rv;
                            QMetaObject::invokeMethod(geoObj.data(), "testRadius", Q_RETURN_ARG(QVariant, rv),
                                Q_ARG(QVariant, row.R), Q_ARG(QVariant, row.g), Q_ARG(QVariant, row.rMin), Q_ARG(QVariant, 18));
                            int const r = rv.toInt();
                            // Check diagonal separation d >= g for every non-capped concentric case
                            double const invSqrt2 = 1.0 / std::sqrt(2.0);
                            double const d = std::sqrt(2.0) * (row.g + (r - row.R) * (1.0 - invSqrt2));
                            bool const diagOk = (row.R - row.g > 18) || (d >= row.g - 1e-6);
                            if (r != row.expected || !diagOk)
                                allRadiusOk = false;
                        }
                        check(allRadiusOk, "RAV-40: PopoutGeometry concentricRadius table matches spec and guarantees d >= g");

                        QVariant leftRectV, rightRectV, clampTopV, clampBotV;
                        QMetaObject::invokeMethod(geoObj.data(), "testSite", Q_RETURN_ARG(QVariant, leftRectV),
                            Q_ARG(QVariant, 308), Q_ARG(QVariant, 6), Q_ARG(QVariant, 966), Q_ARG(QVariant, 788),
                            Q_ARG(QVariant, 308), Q_ARG(QVariant, QStringLiteral("left")),
                            Q_ARG(QVariant, 288), Q_ARG(QVariant, 300), Q_ARG(QVariant, 8));
                        QMetaObject::invokeMethod(geoObj.data(), "testSite", Q_RETURN_ARG(QVariant, rightRectV),
                            Q_ARG(QVariant, 6), Q_ARG(QVariant, 6), Q_ARG(QVariant, 966), Q_ARG(QVariant, 788),
                            Q_ARG(QVariant, 972), Q_ARG(QVariant, QStringLiteral("right")),
                            Q_ARG(QVariant, 288), Q_ARG(QVariant, 300), Q_ARG(QVariant, 8));
                        QMetaObject::invokeMethod(geoObj.data(), "testHover", Q_RETURN_ARG(QVariant, clampTopV),
                            Q_ARG(QVariant, 308), Q_ARG(QVariant, 6), Q_ARG(QVariant, 966), Q_ARG(QVariant, 788),
                            Q_ARG(QVariant, 308), Q_ARG(QVariant, QStringLiteral("left")),
                            Q_ARG(QVariant, 260), Q_ARG(QVariant, 103), Q_ARG(QVariant, 8),
                            Q_ARG(QVariant, 10), Q_ARG(QVariant, 17));
                        QMetaObject::invokeMethod(geoObj.data(), "testHover", Q_RETURN_ARG(QVariant, clampBotV),
                            Q_ARG(QVariant, 308), Q_ARG(QVariant, 6), Q_ARG(QVariant, 966), Q_ARG(QVariant, 788),
                            Q_ARG(QVariant, 308), Q_ARG(QVariant, QStringLiteral("left")),
                            Q_ARG(QVariant, 260), Q_ARG(QVariant, 103), Q_ARG(QVariant, 8),
                            Q_ARG(QVariant, 790), Q_ARG(QVariant, 17));
                        QVariantMap const lr = leftRectV.toMap();
                        QVariantMap const rr = rightRectV.toMap();
                        QVariantMap const ct = clampTopV.toMap();
                        QVariantMap const cb = clampBotV.toMap();
                        check(lr.value(QStringLiteral("x")).toInt() == 316
                                && lr.value(QStringLiteral("y")).toInt() == 14
                                && lr.value(QStringLiteral("origin")).toString() == QStringLiteral("topLeft")
                                && rr.value(QStringLiteral("x")).toInt() == 676
                                && rr.value(QStringLiteral("origin")).toString() == QStringLiteral("topRight")
                                && ct.value(QStringLiteral("y")).toInt() == 14
                                && cb.value(QStringLiteral("y")).toInt() == (6 + 788 - 8 - 103),
                            "RAV-40: PopoutGeometry left/right mirroring and top/bottom clamping exact");
                    }
                }

                // 2 & 3. UrlPill isolated (two-tone, anti-spoof ElideLeft, reveal + 120ms collapse, quickActionsEnabled=false, HoverHandler regression)
                {
                    QQmlComponent pillComp(&engine);
                    pillComp.setData(
                        "import QtQuick\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    width: 300; height: 140; visible: true\n"
                        "    UrlPill {\n"
                        "        id: p1\n"
                        "        objectName: 'testPill'\n"
                        "        x: 10; y: 10; width: 280\n"
                        "        quickActionsEnabled: true\n"
                        "        url: 'https://www.nullbee.com/p/ravel?x=1#y'\n"
                        "    }\n"
                        "    UrlPill {\n"
                        "        id: p2\n"
                        "        objectName: 'testZeroChromePill'\n"
                        "        x: 10; y: 64; width: 280\n"
                        "        quickActionsEnabled: false\n"
                        "        url: 'https://www.nullbee.com/p/ravel'\n"
                        "    }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav40_urlpill.qml")));
                    QScopedPointer<QObject> pillWinObj(pillComp.create());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* pillWin = qobject_cast<QQuickWindow*>(pillWinObj.data());
                    QQuickItem* pillRoot = pillWin ? pillWin->contentItem() : nullptr;
                    auto* p1 = findVis40(pillRoot, QStringLiteral("testPill"));
                    auto* p2 = findVis40(pillRoot, QStringLiteral("testZeroChromePill"));
                    check(pillWin && p1 && p2, "RAV-40: isolated UrlPill window instantiates cleanly");
                    if (pillWin && p1 && p2) {
                        auto* hostTxt = findVis40(p1, QStringLiteral("urlPillIdleText"));
                        auto* pathTxt = findVis40(p1, QStringLiteral("urlPillPathText"));
                        auto* p2More = findVis40(p2, QStringLiteral("urlPillMore"));
                        auto* p2Acts = findVis40(p2, QStringLiteral("urlPillActions"));
                        check(hostTxt && pathTxt
                                && hostTxt->property("text").toString() == QStringLiteral("nullbee.com")
                                && pathTxt->property("text").toString() == QStringLiteral("/p/ravel")
                                && p2More && !p2More->isVisible()
                                && p2Acts && !p2Acts->isVisible(),
                            "RAV-40: UrlPill renders two-tone host+path and hides all quick actions when quickActionsEnabled=false");

                        // Anti-spoof 85-char valid multi-label host -> ElideLeft, path hidden
                        p1->setProperty("url", QStringLiteral("https://login-verify-account-security-check-1234567890.abcdef-ghijkl-mnopqr.paypal.com.evil.io/login"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        check(hostTxt && hostTxt->property("elide").toInt() == static_cast<int>(Qt::ElideLeft)
                                && pathTxt && !pathTxt->isVisible(),
                            "RAV-40: anti-spoof 85-char host switches to ElideLeft and hides path");

                        // IDN homograph, backslash authority, and ravel:// spoofing guards in rendered UrlPill
                        p1->setProperty("url", QStringLiteral("https://xn--80ak6aa92e.com/"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        QString const idnRendered = hostTxt ? hostTxt->property("text").toString() : QString();
                        bool idnPureAscii = !idnRendered.isEmpty();
                        for (QChar ch : idnRendered) {
                            if (ch.unicode() >= 0x80)
                                idnPureAscii = false;
                        }
                        p1->setProperty("url", QStringLiteral("https://evil.com\\@bank.com/"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        QString const bsRendered = hostTxt ? hostTxt->property("text").toString() : QString();
                        p1->setProperty("url", QStringLiteral("ravel://bank.com"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        QString const spoofRendered = hostTxt ? hostTxt->property("text").toString() : QString();
                        check(idnRendered == QStringLiteral("xn--80ak6aa92e.com") && idnPureAscii
                                && bsRendered == QStringLiteral("evil.com")
                                && spoofRendered == QStringLiteral("ravel://")
                                && !p1->property("showMore").toBool(),
                            "RAV-40 security: UrlPill renders IDN punycode, normalizes backslash authority, and rejects spoofed ravel:// hosts");

                        // Restore normal URL, test reveal + 120ms collapse delay
                        p1->setProperty("url", QStringLiteral("https://www.nullbee.com/p/ravel"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        p1->setProperty("forceRevealForTesting", true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        check(p1->property("revealed").toBool(), "RAV-40: UrlPill reveals immediately on forceRevealForTesting");
                        p1->setProperty("forceRevealForTesting", false);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        check(p1->property("revealed").toBool(), "RAV-40: UrlPill holds reveal during 120ms collapse delay");
                        QElapsedTimer tCol;
                        tCol.start();
                        while (tCol.elapsed() < 260 && p1->property("revealed").toBool()) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            QThread::msleep(10);
                        }
                        check(!p1->property("revealed").toBool(), "RAV-40: UrlPill collapses cleanly after 120ms delay");

                        // RAV-40 Bug 1 regression: hovering URL text or Reader Mode badge MUST NOT expand
                        // the action tray or shift the Reader Mode badge; ONLY hovering/clicking "..." expands
                        // the tray, and gliding onto urlPillCopyButton keeps it open with zero flicker!
                        p1->setProperty("readerState", QStringLiteral("on"));
                        auto* readerBadge = findVis40(p1, QStringLiteral("urlPillReaderBadge"));
                        auto* moreIcon = findVis40(p1, QStringLiteral("urlPillMore"));
                        auto* moreTrigger = findVis40(p1, QStringLiteral("urlPillMoreTrigger"));
                        auto* copyBtn = findVis40(p1, QStringLiteral("urlPillCopyButton"));
                        auto* urlInput1 = findVis40(p1, QStringLiteral("urlInput"));
                        {
                            QElapsedTimer tBadge;
                            tBadge.start();
                            while (tBadge.elapsed() < 400
                                && (!readerBadge || !readerBadge->isVisible() || readerBadge->opacity() < 0.95)) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                                QThread::msleep(10);
                            }
                        }
                        qreal const badgeRestX = readerBadge ? readerBadge->x() : -1.0;

                        // (a) Hover URL text -> tray stays collapsed and Reader Mode badge stays stationary
                        QPointF const textPt = p1->mapToScene(QPointF(40.0, p1->height() * 0.5));
                        QHoverEvent enterText(QEvent::HoverMove, textPt, textPt, textPt, Qt::NoModifier);
                        QCoreApplication::sendEvent(pillWin, &enterText);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        qreal const badgeXOnTextHover = readerBadge ? readerBadge->x() : -2.0;
                        bool const textHoverStayedCollapsed = !p1->property("revealed").toBool()
                            && readerBadge != nullptr && readerBadge->isVisible()
                            && qAbs(badgeXOnTextHover - badgeRestX) < 0.1;

                        // (b) Hover directly over Reader Mode badge -> tray stays collapsed and badge stays 100% stationary
                        bool badgeHoverStationary = false;
                        if (readerBadge) {
                            QPointF const badgePt = readerBadge->mapToScene(QPointF(readerBadge->width() * 0.5, readerBadge->height() * 0.5));
                            QHoverEvent enterBadge(QEvent::HoverMove, badgePt, badgePt, textPt, Qt::NoModifier);
                            QCoreApplication::sendEvent(pillWin, &enterBadge);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                            qreal const badgeXOnSelfHover = readerBadge->x();
                            badgeHoverStationary = !p1->property("revealed").toBool()
                                && qAbs(badgeXOnSelfHover - badgeRestX) < 0.1;
                        }
                        check(textHoverStayedCollapsed && badgeHoverStationary,
                            "RAV-40 Bug 1 regression: hovering URL text or Reader Mode badge never expands action tray or shifts Reader Mode badge X");

                        // (c) Hover trailing "..." -> expands tray; gliding onto urlPillCopyButton stays open; leaving collapses
                        bool moreRevealAndGlideOk = false;
                        bool leaveCollapsesOk = false;
                        if (moreIcon && copyBtn) {
                            QPointF const morePt = moreIcon->mapToScene(QPointF(moreIcon->width() * 0.5, moreIcon->height() * 0.5));
                            QHoverEvent enterMore(QEvent::HoverMove, morePt, morePt, textPt, Qt::NoModifier);
                            QCoreApplication::sendEvent(pillWin, &enterMore);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                            bool const revealedOnMore = p1->property("revealed").toBool();

                            QPointF const btnPt = copyBtn->mapToScene(QPointF(copyBtn->width() * 0.5, copyBtn->height() * 0.5));
                            QHoverEvent moveToBtn(QEvent::HoverMove, btnPt, btnPt, morePt, Qt::NoModifier);
                            QCoreApplication::sendEvent(pillWin, &moveToBtn);
                            QElapsedTimer tHold;
                            tHold.start();
                            while (tHold.elapsed() < 180) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                QThread::msleep(10);
                            }
                            moreRevealAndGlideOk = revealedOnMore && p1->property("revealed").toBool();

                            // Move pointer back onto URL text -> collapses cleanly after 120ms grace delay
                            QHoverEvent leaveTray(QEvent::HoverMove, textPt, textPt, btnPt, Qt::NoModifier);
                            QCoreApplication::sendEvent(pillWin, &leaveTray);
                            QElapsedTimer tLeave;
                            tLeave.start();
                            while (tLeave.elapsed() < 300 && p1->property("revealed").toBool()) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                                QThread::msleep(10);
                            }
                            leaveCollapsesOk = !p1->property("revealed").toBool();
                        }
                        check(moreRevealAndGlideOk && leaveCollapsesOk,
                            "RAV-40 Bug 1 regression: hovering '...' expands action tray, gliding to urlPillCopyButton holds open with zero flicker, and leaving collapses cleanly");

                        // (d) Direct click/tap on "..." trigger without prior hover reveals tray cleanly without focusing urlInput
                        bool clickMoreRevealOk = false;
                        if (moreTrigger) {
                            QPointF const clickPt = moreTrigger->mapToScene(QPointF(moreTrigger->width() * 0.5, moreTrigger->height() * 0.5));
                            QMouseEvent press(QEvent::MouseButtonPress, clickPt, clickPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QMouseEvent release(QEvent::MouseButtonRelease, clickPt, clickPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(pillWin, &press);
                            QCoreApplication::sendEvent(pillWin, &release);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                            clickMoreRevealOk = p1->property("revealed").toBool()
                                && (!urlInput1 || !urlInput1->hasActiveFocus());
                        }
                        check(clickMoreRevealOk,
                            "RAV-40 Bug 1 regression: clicking '...' directly reveals action tray cleanly without focusing URL editor");

                        pillWin->close();
                        QCoreApplication::processEvents();
                    }
                }

                // 4. SiteControlPopover AOT reactivity against stub TabManager (BoostsManager.setDomainEnabled flips subtitle without reopening)
                {
                    QTemporaryDir boostTmp;
                    QString const bDir = boostTmp.filePath(QStringLiteral("boosts"));
                    QDir().mkpath(bDir);
                    {
                        QFile f(bDir + QStringLiteral("/example.com.css"));
                        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                            f.write("body { color: #fff; }\n");
                            f.close();
                        }
                    }
                    auto* bMgr = Ravel::BoostsManager::instance();
                    bMgr->setBoostsDirForTesting(bDir, /*watchDir=*/false);
                    ravelCfg->setBoostsEnabled(true);
                    bMgr->setDomainEnabled(QStringLiteral("example.com"), true);

                    QQmlComponent scAotComp(&engine);
                    scAotComp.setData(
                        "import QtQuick\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    width: 900; height: 640; visible: true\n"
                        "    QtObject {\n"
                        "        id: stubTm\n"
                        "        property string activeUrl: 'https://example.com/article'\n"
                        "        property string activeTitle: 'Example Article'\n"
                        "        property int activeTabId: 1\n"
                        "        property string activeWorkspaceId: 'default'\n"
                        "        property string activeWorkspaceName: 'Work'\n"
                        "        property real activeZoomLevel: 1.0\n"
                        "        property bool activeTabIsSplit: false\n"
                        "        property var activeSplitPanes: []\n"
                        "        property string activeInternalPage: ''\n"
                        "    }\n"
                        "    Item { id: fakeSidebar; x: 0; y: 0; width: 280; height: parent.height }\n"
                        "    Item { id: fakeCanvas; x: 280; y: 6; width: 614; height: 628 }\n"
                        "    SiteControlPopover {\n"
                        "        id: scPop\n"
                        "        objectName: 'aotSiteControls'\n"
                        "        tabManager: stubTm\n"
                        "        canvasItem: fakeCanvas\n"
                        "        sidebarItem: fakeSidebar\n"
                        "        side: 'left'\n"
                        "    }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav40_sitecontrols_aot.qml")));
                    QScopedPointer<QObject> scAotObj(scAotComp.create());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* scAotWin = qobject_cast<QQuickWindow*>(scAotObj.data());
                    auto* scPop = scAotObj ? scAotObj->findChild<QObject*>(QStringLiteral("aotSiteControls")) : nullptr;
                    if (scAotWin && scPop) {
                        QMetaObject::invokeMethod(scPop, "openNear",
                            Q_ARG(QQuickItem*, nullptr),
                            Q_ARG(bool, false));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        auto* scContent = qobject_cast<QQuickItem*>(scPop->property("contentItem").value<QObject*>());
                        auto* boostRow = findVis40(scContent, QStringLiteral("siteControlRow_boost"));
                        QString const beforeSub = boostRow ? boostRow->property("subtitle").toString() : QString();
                        bMgr->setDomainEnabled(QStringLiteral("example.com"), false);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        QString const afterSub = boostRow ? boostRow->property("subtitle").toString() : QString();
                        check(scPop->property("visible").toBool()
                                && beforeSub == QStringLiteral("On \u00B7 example.com.css")
                                && afterSub == QStringLiteral("Off \u00B7 example.com.css"),
                            "RAV-40 AOT reactivity: BoostsManager.setDomainEnabled flips SiteControlPopover row subtitle live without reopening");
                        QMetaObject::invokeMethod(scPop, "close");
                        scAotWin->close();
                        QCoreApplication::processEvents();
                    } else {
                        check(false, "RAV-40 AOT reactivity: SiteControlPopover instantiated cleanly");
                    }
                    bMgr->setDomainEnabled(QStringLiteral("example.com"), true);
                    bMgr->clearTestingOverrides();
                }

                // 5. FadeText backward compatibility: single-text implicitWidth unchanged when secondaryText is empty
                {
                    QQmlComponent ftComp(&engine);
                    ftComp.setData(
                        "import QtQuick\n"
                        "import Ravel.Shell\n"
                        "Item {\n"
                        "    width: 240; height: 40\n"
                        "    FadeText { id: ftSingle; objectName: 'ftSingle'; text: 'Ravel Browser'; width: 200; height: 24 }\n"
                        "    FadeText { id: ftTwo; objectName: 'ftTwo'; text: 'Ravel Browser'; secondaryText: '/docs'; width: 200; height: 24 }\n"
                        "    Text {\n"
                        "        id: refTxt; objectName: 'refTxt'; text: 'Ravel Browser'\n"
                        "        font.family: Theme.fontFamily; font.pixelSize: Theme.fontBody; font.weight: Theme.fontWeightMedium\n"
                        "        font.hintingPreference: Font.PreferNoHinting\n"
                        "    }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav40_fadetext_compat.qml")));
                    QScopedPointer<QObject> ftObj(ftComp.create());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    auto* ftRoot = qobject_cast<QQuickItem*>(ftObj.data());
                    auto* ftSingle = findVis40(ftRoot, QStringLiteral("ftSingle"));
                    auto* ftTwo = findVis40(ftRoot, QStringLiteral("ftTwo"));
                    auto* refTxt = findVis40(ftRoot, QStringLiteral("refTxt"));
                    check(ftSingle && ftTwo && refTxt
                            && qAbs(ftSingle->implicitWidth() - refTxt->implicitWidth()) < 0.5
                            && ftTwo->implicitWidth() > ftSingle->implicitWidth() + 10.0,
                        "RAV-40 FadeText back-compat: single-text implicitWidth matches plain Text and two-tone extends cleanly");
                }

                // 6. RAV-40 global styled hover tooltips (pixel-level non-yellow check on dark & light themes,
                //    shortcut keycap splitting, Text.PlainText injection guard, explicit RavelToolTip, PeekWindow host)
                {
                    QString const prevTheme40 = ravelCfg->themeMode();
                    ravelCfg->setThemeMode(QStringLiteral("dark"));
                    ravelCfg->setMotionMode(QStringLiteral("reduced"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    auto hasBasicYellowPixels = [](QImage const& img) -> bool {
                        if (img.isNull())
                            return true;
                        for (int y = 0; y < img.height(); ++y) {
                            for (int x = 0; x < img.width(); ++x) {
                                QColor const c = img.pixelColor(x, y);
                                if (c.alpha() > 200
                                    && c.red() >= 245 && c.green() >= 245
                                    && c.blue() >= 200 && c.blue() <= 235) {
                                    return true;
                                }
                            }
                        }
                        return false;
                    };

                    // Verify Main.qml and PeekWindow.qml both mount RavelToolTipHost
                    QObject* mainRoot = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
                    QObject* peekWinObj = mainRoot ? mainRoot->findChild<QObject*>(QStringLiteral("peekWindow")) : nullptr;
                    check(mainRoot && mainRoot->findChild<QObject*>(QStringLiteral("ravelToolTipHost")) != nullptr
                            && peekWinObj && peekWinObj->findChild<QObject*>(QStringLiteral("ravelToolTipHost")) != nullptr,
                        "RAV-40 tooltips: MainWindow and PeekWindow mount RavelToolTipHost");

                    QQmlComponent tipComp(&engine);
                    tipComp.setData(
                        "import QtQuick\n"
                        "import QtQuick.Controls\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    id: w\n"
                        "    width: 340; height: 180; visible: true; color: '#0B0D12'\n"
                        "    property var sharedTip: probeItem.ToolTip.toolTip\n"
                        "    Item { id: probeItem; width: 1; height: 1 }\n"
                        "    UrlPill {\n"
                        "        id: pTip\n"
                        "        objectName: 'tipTestPill'\n"
                        "        x: 20; y: 92; width: 290\n"
                        "        quickActionsEnabled: true\n"
                        "        forceRevealForTesting: true\n"
                        "        url: 'https://www.nullbee.com/p/ravel'\n"
                        "    }\n"
                        "    Item {\n"
                        "        id: explicitAnchor\n"
                        "        x: 120; y: 120; width: 40; height: 24\n"
                        "        RavelToolTip {\n"
                        "            id: explicitTip\n"
                        "            objectName: 'explicitRavelToolTip'\n"
                        "            text: 'Site Controls'\n"
                        "        }\n"
                        "    }\n"
                        "    function findCopyBtn() {\n"
                        "        var stack = [pTip]\n"
                        "        while (stack.length > 0) {\n"
                        "            var cur = stack.pop()\n"
                        "            if (cur.objectName === 'urlPillCopyButton') return cur\n"
                        "            for (var i = 0; i < cur.children.length; ++i) stack.push(cur.children[i])\n"
                        "        }\n"
                        "        return null\n"
                        "    }\n"
                        "    function showAttachedOnCopyBtn(customText) {\n"
                        "        var copyBtn = findCopyBtn()\n"
                        "        if (!copyBtn) return false\n"
                        "        var txt = (customText !== undefined && customText !== '') ? customText : copyBtn.tooltipText\n"
                        "        copyBtn.ToolTip.show(txt)\n"
                        "        return true\n"
                        "    }\n"
                        "    function hideAttached() {\n"
                        "        var copyBtn = findCopyBtn()\n"
                        "        if (copyBtn) copyBtn.ToolTip.hide()\n"
                        "        var tip = probeItem.ToolTip.toolTip\n"
                        "        if (tip) tip.hide()\n"
                        "    }\n"
                        "    function openExplicit() { explicitTip.open() }\n"
                        "    function closeExplicit() { explicitTip.close() }\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav40_styled_tooltips.qml")));
                    QScopedPointer<QObject> tipWinObj(tipComp.create());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* tipWin = qobject_cast<QQuickWindow*>(tipWinObj.data());
                    auto* sharedTip = tipWinObj ? tipWinObj->property("sharedTip").value<QObject*>() : nullptr;
                    check(tipWin != nullptr && sharedTip != nullptr,
                        "RAV-40 tooltips: styled tooltip probe window and shared ToolTip.toolTip instantiate cleanly");

                    if (tipWin && sharedTip) {
                        // First test real pointer hover on UrlPill's Copy URL button -> waits past 450ms ToolTip.delay
                        auto* tipPill = findVis40(tipWin->contentItem(), QStringLiteral("tipTestPill"));
                        auto* tipCopyBtn = tipPill ? findVis40(tipPill, QStringLiteral("urlPillCopyButton")) : nullptr;
                        bool realHoverTriggered = false;
                        if (tipCopyBtn) {
                            QPointF const btnCenter = tipCopyBtn->mapToScene(QPointF(tipCopyBtn->width() * 0.5, tipCopyBtn->height() * 0.5));
                            QHoverEvent hoverCopy(QEvent::HoverMove, btnCenter, btnCenter, btnCenter, Qt::NoModifier);
                            QCoreApplication::sendEvent(tipWin, &hoverCopy);
                            QElapsedTimer tTip;
                            tTip.start();
                            while (tTip.elapsed() < 900 && !sharedTip->property("visible").toBool()) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                                QThread::msleep(10);
                            }
                            realHoverTriggered = sharedTip->property("visible").toBool();
                        }
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                        auto* tipBg = qobject_cast<QQuickItem*>(sharedTip->property("background").value<QObject*>());
                        auto* tipContent = qobject_cast<QQuickItem*>(sharedTip->property("contentItem").value<QObject*>());
                        auto* tipSurface = tipBg ? findVis40(tipBg, QStringLiteral("ravelToolTipSurface")) : nullptr;
                        auto* tipLabel = tipContent ? findVis40(tipContent, QStringLiteral("ravelToolTipLabel")) : nullptr;
                        auto* tipShortcut = tipContent ? findVis40(tipContent, QStringLiteral("ravelToolTipShortcut")) : nullptr;
                        auto* tipShortcutLabel = tipContent ? findVis40(tipContent, QStringLiteral("ravelToolTipShortcutLabel")) : nullptr;

                        QColor const darkBgColor = tipSurface ? tipSurface->property("color").value<QColor>() : QColor();
                        bool const attachedStyledOk = realHoverTriggered
                            && sharedTip->property("visible").toBool()
                            && !sharedTip->property("focus").toBool()
                            && sharedTip->property("margins").toInt() == 8
                            && sharedTip->property("z").toDouble() >= 2000000.0
                            && tipBg && tipBg->objectName() == QStringLiteral("ravelToolTipBackground")
                            && tipSurface && qAbs(tipSurface->property("radius").toDouble() - 8.0) < 0.1
                            && tipSurface->width() >= 100.0 && tipSurface->height() >= 24.0
                            && darkBgColor.isValid() && darkBgColor.red() < 60 && darkBgColor.green() < 60 && darkBgColor.blue() < 65
                            && tipLabel && tipLabel->property("text").toString() == QStringLiteral("Copy URL")
                            && tipLabel->property("textFormat").toInt() == static_cast<int>(Qt::PlainText)
                            && tipShortcut && tipShortcut->isVisible()
                            && tipShortcutLabel && tipShortcutLabel->property("text").toString() == QStringLiteral("Ctrl+Shift+C")
                            && tipShortcutLabel->property("textFormat").toInt() == static_cast<int>(Qt::PlainText);
                        if (!attachedStyledOk) {
                            std::cerr << "  [diag attachedStyledOk] hover=" << realHoverTriggered
                                      << " vis=" << sharedTip->property("visible").toBool()
                                      << " surf=" << (tipSurface ? tipSurface->width() : -1) << "x" << (tipSurface ? tipSurface->height() : -1)
                                      << " bg=" << (tipBg ? tipBg->objectName().toStdString() : "null")
                                      << " darkBg=" << darkBgColor.name(QColor::HexArgb).toStdString()
                                      << " label='" << (tipLabel ? tipLabel->property("text").toString().toStdString() : "null") << "'"
                                      << " fmt=" << (tipLabel ? tipLabel->property("textFormat").toInt() : -1)
                                      << " scVis=" << (tipShortcut ? tipShortcut->isVisible() : false)
                                      << " sc='" << (tipShortcutLabel ? tipShortcutLabel->property("text").toString().toStdString() : "null") << "'\n";
                        }
                        check(attachedStyledOk,
                            "RAV-40 tooltips: hovering UrlPill Copy URL button opens frosted dark pill with PlainText label and Ctrl+Shift+C keycap");

                        // Pixel-level check on dark theme: ZERO Basic #ffffdc yellow pixels + dark obsidian surface pixel
                        QImage const darkGrab = tipWin->grabWindow();
                        bool darkPixelOk = !darkGrab.isNull() && !hasBasicYellowPixels(darkGrab)
                            && tipSurface && tipSurface->width() >= 100.0 && tipSurface->height() >= 24.0;
                        if (darkPixelOk) {
                            qreal const dpr = tipWin->devicePixelRatio();
                            // Sample inside left 10px padding gutter (x=5, y=mid) -> pure tooltip surface fill
                            QPointF const sampleScene = tipSurface->mapToScene(QPointF(5.0, tipSurface->height() * 0.5));
                            int const sx = qBound(0, qRound(sampleScene.x() * dpr), darkGrab.width() - 1);
                            int const sy = qBound(0, qRound(sampleScene.y() * dpr), darkGrab.height() - 1);
                            QColor const sampled = darkGrab.pixelColor(sx, sy);
                            darkPixelOk = sampled.red() >= 15 && sampled.red() < 65
                                && sampled.green() >= 15 && sampled.green() < 65
                                && sampled.blue() >= 15 && sampled.blue() < 70;
                        }
                        check(darkPixelOk,
                            "RAV-40 tooltips (dark pixel check): grabWindow proves 0 Basic #ffffdc yellow pixels and dark obsidian tooltip surface");

                        // Switch live to light theme -> crisp alabaster pill, STILL 0 Basic #ffffdc yellow pixels
                        ravelCfg->setThemeMode(QStringLiteral("light"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        QThread::msleep(20);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        QColor const lightBgColor = tipSurface ? tipSurface->property("color").value<QColor>() : QColor();
                        QImage const lightGrab = tipWin->grabWindow();
                        bool lightPixelOk = lightBgColor.isValid()
                            && lightBgColor.red() > 235 && lightBgColor.green() > 235 && lightBgColor.blue() > 235
                            && qAbs(lightBgColor.red() - lightBgColor.blue()) < 15
                            && !lightGrab.isNull() && !hasBasicYellowPixels(lightGrab)
                            && tipSurface && tipSurface->width() >= 100.0 && tipSurface->height() >= 24.0;
                        if (lightPixelOk) {
                            qreal const dpr = tipWin->devicePixelRatio();
                            QPointF const sampleScene = tipSurface->mapToScene(QPointF(5.0, tipSurface->height() * 0.5));
                            int const sx = qBound(0, qRound(sampleScene.x() * dpr), lightGrab.width() - 1);
                            int const sy = qBound(0, qRound(sampleScene.y() * dpr), lightGrab.height() - 1);
                            QColor const sampled = lightGrab.pixelColor(sx, sy);
                            lightPixelOk = sampled.red() > 225 && sampled.green() > 225 && sampled.blue() > 225
                                && qAbs(sampled.red() - sampled.blue()) < 15;
                            if (!lightPixelOk) {
                                std::cerr << "  [diag lightPixelOk] lightBg=" << lightBgColor.name(QColor::HexArgb).toStdString()
                                          << " surf=(" << tipSurface->width() << "x" << tipSurface->height() << ")"
                                          << " scene=(" << sampleScene.x() << "," << sampleScene.y() << ")"
                                          << " sampled=" << sampled.name(QColor::HexArgb).toStdString() << "\n";
                            }
                        }
                        check(lightPixelOk,
                            "RAV-40 tooltips (light pixel check): grabWindow proves crisp alabaster pill and 0 Basic #ffffdc yellow pixels");

                        // Security: untrusted HTML payload MUST render strictly as Text.PlainText (never rich text, never mis-split)
                        QVariant shownVar;
                        QString const htmlPayload = QStringLiteral("<b>Evil</b> <img src='x'>  <i>not-a-key</i>");
                        QMetaObject::invokeMethod(tipWin, "showAttachedOnCopyBtn",
                            Q_RETURN_ARG(QVariant, shownVar),
                            Q_ARG(QVariant, htmlPayload));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        bool const plainTextOk = shownVar.toBool()
                            && sharedTip->property("visible").toBool()
                            && tipLabel
                            && tipLabel->property("textFormat").toInt() == static_cast<int>(Qt::PlainText)
                            && tipLabel->property("text").toString() == htmlPayload
                            && tipShortcut && !tipShortcut->isVisible();
                        check(plainTextOk,
                            "RAV-40 tooltips security: adversarial HTML payload stays literal Text.PlainText without mis-splitting");

                        // Reduced motion: enter & exit transitions are null (instant settle); full motion restores transitions
                        bool const reducedNullOk = sharedTip->property("enter").value<QObject*>() == nullptr
                            && sharedTip->property("exit").value<QObject*>() == nullptr;
                        ravelCfg->setMotionMode(QStringLiteral("full"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        bool const fullAnimOk = sharedTip->property("enter").value<QObject*>() != nullptr
                            && sharedTip->property("exit").value<QObject*>() != nullptr;
                        ravelCfg->setMotionMode(QStringLiteral("reduced"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        check(reducedNullOk && fullAnimOk,
                            "RAV-40 tooltips motion: respects Motion.reducedMotion (null transitions) and full motion fade transitions");

                        QMetaObject::invokeMethod(tipWin, "hideAttached");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        // Explicit RavelToolTip component shares identical frosted pill styling & PlainText guarantee
                        auto* explicitTip = tipWinObj->findChild<QObject*>(QStringLiteral("explicitRavelToolTip"));
                        QMetaObject::invokeMethod(tipWin, "openExplicit");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        auto* expBg = explicitTip ? qobject_cast<QQuickItem*>(explicitTip->property("background").value<QObject*>()) : nullptr;
                        auto* expContent = explicitTip ? qobject_cast<QQuickItem*>(explicitTip->property("contentItem").value<QObject*>()) : nullptr;
                        auto* expLabel = expContent ? findVis40(expContent, QStringLiteral("ravelToolTipLabel")) : nullptr;
                        auto* expShortcut = expContent ? findVis40(expContent, QStringLiteral("ravelToolTipShortcut")) : nullptr;
                        check(explicitTip && explicitTip->property("visible").toBool()
                                && expBg && expBg->objectName() == QStringLiteral("ravelToolTipBackground")
                                && expLabel && expLabel->property("text").toString() == QStringLiteral("Site Controls")
                                && expLabel->property("textFormat").toInt() == static_cast<int>(Qt::PlainText)
                                && expShortcut && !expShortcut->isVisible(),
                            "RAV-40 tooltips: explicit RavelToolTip component renders frosted pill with PlainText and hides shortcut badge when absent");
                        QMetaObject::invokeMethod(tipWin, "closeExplicit");

                        tipWin->close();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    }

                    // RAV-42 UX: SpaceSwitcher hover tooltips (PlainText, working/needs-you states,
                    // rendered ABOVE bottom strip, suppressed on drag/editor) + Automation Space dot hide/show!
                    {
                        bool const prevAuto42 = ravelCfg->automationEnabled();
                        bool const prevAutoSpace42 = ravelCfg->automationSpaceEnabled();
                        ravelCfg->setThemeMode(QStringLiteral("dark"));
                        ravelCfg->setMotionMode(QStringLiteral("reduced"));
                        ravelCfg->setAutomationEnabled(true);
                        ravelCfg->setAutomationSpaceEnabled(true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        QQmlComponent ssTipComp(&engine);
                        ssTipComp.setData(
                            "import QtQuick\n"
                            "import QtQuick.Controls\n"
                            "import Ravel.Shell\n"
                            "Window {\n"
                            "    id: w\n"
                            "    width: 360; height: 260; visible: true; color: '#0B0D12'\n"
                            "    RavelToolTipHost {}\n"
                            "    property var sharedTip: probeItem.ToolTip.toolTip\n"
                            "    Item { id: probeItem; width: 1; height: 1 }\n"
                            "    TabManager { id: ssTm; objectName: 'ssTooltipTm' }\n"
                            "    SpaceSwitcher {\n"
                            "        id: ss\n"
                            "        objectName: 'ssTooltipSwitcher'\n"
                            "        anchors.left: parent.left\n"
                            "        anchors.right: parent.right\n"
                            "        anchors.bottom: parent.bottom\n"
                            "        anchors.bottomMargin: 4\n"
                            "        tabManager: ssTm\n"
                            "    }\n"
                            "    function showTipForItem(item) {\n"
                            "        if (!item) return false\n"
                            "        RavelToolTipStyle.apply(item.ToolTip.toolTip)\n"
                            "        item.ToolTip.show(item.tooltipText)\n"
                            "        return Boolean(item.ToolTip.toolTip && item.ToolTip.toolTip.visible)\n"
                            "    }\n"
                            "    function hideTip() { if (sharedTip) sharedTip.hide() }\n"
                            "}\n",
                            QUrl(QStringLiteral("qrc:/test_rav42_space_switcher_tooltip.qml")));

                        QScopedPointer<QObject> ssObj(ssTipComp.create());
                        auto* ssWin = qobject_cast<QQuickWindow*>(ssObj.data());
                        auto* ssTm = ssObj ? ssObj->findChild<Ravel::TabManager*>(QStringLiteral("ssTooltipTm")) : nullptr;
                        auto* ssSwitcher = ssObj ? ssObj->findChild<QQuickItem*>(QStringLiteral("ssTooltipSwitcher")) : nullptr;
                        check(ssWin && ssTm && ssSwitcher,
                            "RAV-42 UX: SpaceSwitcher tooltip test harness mounts cleanly");

                        if (ssWin && ssTm && ssSwitcher) {
                            QString const evilWs = ssTm->createWorkspace(QStringLiteral("<b>Evil</b>"), QString(), QColor(QStringLiteral("#F7768E")));
                            QString const autoWs = ssTm->ensureAutomationSpace();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                            int const countWithAuto = ssSwitcher->property("count").toInt();
                            QQuickItem* personalDot = findVis40(ssSwitcher, QStringLiteral("spaceItem_0"));
                            QQuickItem* evilDot = findVis40(ssSwitcher, QStringLiteral("spaceItem_1"));
                            QQuickItem* autoDot = findVis40(ssSwitcher, QStringLiteral("spaceItem_2"));
                            check(countWithAuto == 3 && personalDot && evilDot && autoDot,
                                "RAV-42 UX: SpaceSwitcher shows Personal, custom, and Automation Space dots when enabled");

                            if (personalDot && evilDot && autoDot) {
                                // 1. Real pointer hover triggers SpaceSwitcher tooltip after 300ms delay -> PlainText & above bottom strip!
                                QString const pText = personalDot->property("tooltipText").toString();
                                QString const evilText = evilDot->property("tooltipText").toString();
                                auto* sharedTip = ssWin->property("sharedTip").value<QObject*>();
                                QPointF const evilCenter = evilDot->mapToScene(QPointF(evilDot->width() * 0.5, evilDot->height() * 0.5));
                                QHoverEvent hoverEvil(QEvent::HoverMove, evilCenter, evilCenter, evilCenter, Qt::NoModifier);
                                QCoreApplication::sendEvent(ssWin, &hoverEvil);
                                QElapsedTimer tSpaceTip;
                                tSpaceTip.start();
                                while (tSpaceTip.elapsed() < 800 && (!sharedTip || !sharedTip->property("visible").toBool())) {
                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                                    QThread::msleep(10);
                                }
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                                bool const hoverOpened = sharedTip && sharedTip->property("visible").toBool();
                                auto* tipContent = sharedTip ? qobject_cast<QQuickItem*>(sharedTip->property("contentItem").value<QObject*>()) : nullptr;
                                auto* tipLabel = tipContent ? findVis40(tipContent, QStringLiteral("ravelToolTipLabel")) : nullptr;
                                auto* tipBg = sharedTip ? qobject_cast<QQuickItem*>(sharedTip->property("background").value<QObject*>()) : nullptr;
                                QPointF const dotTopScene = evilDot->mapToScene(QPointF(0, 0));
                                QPointF const tipTopScene = tipBg ? tipBg->mapToScene(QPointF(0, 0)) : QPointF(0, -1);
                                QPointF const tipBottomScene = tipBg ? tipBg->mapToScene(QPointF(0, tipBg->height())) : QPointF(0, 9999);
                                bool const aboveDot = tipBg && tipBottomScene.y() <= dotTopScene.y() - 2.0
                                    && tipTopScene.y() >= 0.0;

                                bool const tipCheckOk = hoverOpened
                                    && pText == QStringLiteral("Personal \u00B7 Right-click to edit")
                                    && evilText == QStringLiteral("<b>Evil</b> \u00B7 Right-click to edit")
                                    && tipLabel
                                    && tipLabel->property("textFormat").toInt() == static_cast<int>(Qt::PlainText)
                                    && tipLabel->property("text").toString() == evilText
                                    && aboveDot;
                                if (!tipCheckOk) {
                                    std::cerr << "  [diag ssTip] hoverOpened=" << hoverOpened
                                              << " pText='" << pText.toStdString()
                                              << "' evilText='" << evilText.toStdString()
                                              << "' tipLabelText='" << (tipLabel ? tipLabel->property("text").toString().toStdString() : "<null>")
                                              << "' dotTopY=" << dotTopScene.y()
                                              << " tipTopY=" << tipTopScene.y()
                                              << " tipBottomY=" << tipBottomScene.y() << "\n";
                                }
                                check(tipCheckOk,
                                    "RAV-42 UX: SpaceSwitcher hover tooltip renders PlainText above bottom strip with Right-click to edit hint");

                                // 2. Drag or workspaceEditorPopup suppression immediately hides the tooltip!
                                ssSwitcher->setProperty("dragActive", true);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                                bool const suppressedOnDrag = !sharedTip || !sharedTip->property("visible").toBool();
                                ssSwitcher->setProperty("dragActive", false);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                                check(suppressedOnDrag,
                                    "RAV-42 UX: SpaceSwitcher hover tooltip is suppressed while dragActive is true");

                                // 3. Working & Needs-you states reflected in Automation Space tooltip
                                int const bgTab = ssTm->createAgentTab(autoWs, QStringLiteral("https://example.com/bg"));
                                ssTm->setTabAgentActive(bgTab, true);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                                QString const busyText = autoDot->property("tooltipText").toString();
                                ssTm->setSpaceAttention(autoWs, QStringLiteral("login"));
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                                QString const attnText = autoDot->property("tooltipText").toString();
                                check(busyText == QStringLiteral("Automation \u00B7 Working \u00B7 Right-click to edit")
                                        && attnText == QStringLiteral("Automation \u00B7 Needs you \u00B7 Right-click to edit"),
                                    "RAV-42 UX: SpaceSwitcher tooltip shows Working when agentBusy and Needs you when needsAttention");

                                QMetaObject::invokeMethod(ssWin, "hideTip");
                                QHoverEvent leaveEvt(QEvent::HoverLeave, QPointF(-10, -10), QPointF(-10, -10), evilCenter, Qt::NoModifier);
                                QCoreApplication::sendEvent(ssWin, &leaveEvt);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                                // 4. Toggling Automation Space OFF hides its dot immediately; toggling back ON shows it again!
                                ravelCfg->setAutomationSpaceEnabled(false);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                                int const countWhenOff = ssSwitcher->property("count").toInt();
                                ravelCfg->setAutomationSpaceEnabled(true);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                                int const countBackOn = ssSwitcher->property("count").toInt();
                                check(countWhenOff == 2 && countBackOn == 3,
                                    "RAV-42 UX: toggling automationSpaceEnabled OFF/ON immediately hides/shows Automation Space dot in SpaceSwitcher");
                            }

                            ssWin->close();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        }

                        ravelCfg->setAutomationSpaceEnabled(prevAutoSpace42);
                        ravelCfg->setAutomationEnabled(prevAuto42);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    }

                    // Tooltip triggered from inside SiteControlPopover MUST stack strictly ABOVE SiteControlPopover
                    // (both z-order AND offscreen grabWindow pixel check over the overlap region!).
                    {
                        ravelCfg->setThemeMode(QStringLiteral("dark"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        QQmlComponent scTipComp(&engine);
                        scTipComp.setData(
                            "import QtQuick\n"
                            "import QtQuick.Controls\n"
                            "import Ravel.Shell\n"
                            "Window {\n"
                            "    id: w\n"
                            "    width: 900; height: 640; visible: true; color: '#0B0D12'\n"
                            "    RavelToolTipHost {}\n"
                            "    property var sharedTip: probeItem.ToolTip.toolTip\n"
                            "    Item { id: probeItem; width: 1; height: 1 }\n"
                            "    QtObject {\n"
                            "        id: stubTm\n"
                            "        property string activeUrl: 'https://example.com/article'\n"
                            "        property string activeTitle: 'Example Article'\n"
                            "        property int activeTabId: 1\n"
                            "        property string activeWorkspaceId: 'default'\n"
                            "        property string activeWorkspaceName: 'Work'\n"
                            "        property real activeZoomLevel: 1.0\n"
                            "        property bool activeTabIsSplit: false\n"
                            "        property var activeSplitPanes: []\n"
                            "        property string activeInternalPage: ''\n"
                            "    }\n"
                            "    Item { id: fakeSidebar; x: 0; y: 0; width: 260; height: parent.height }\n"
                            "    Item { id: fakeCanvas; x: 260; y: 6; width: 634; height: 628 }\n"
                            "    SiteControlPopover {\n"
                            "        id: scPop\n"
                            "        objectName: 'tipZSiteControls'\n"
                            "        tabManager: stubTm\n"
                            "        canvasItem: fakeCanvas\n"
                            "        sidebarItem: fakeSidebar\n"
                            "        side: 'left'\n"
                            "    }\n"
                            "}\n",
                            QUrl(QStringLiteral("qrc:/test_rav40_tooltip_above_sitecontrols.qml")));
                        QScopedPointer<QObject> scTipObj(scTipComp.create());
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        auto* scTipWin = qobject_cast<QQuickWindow*>(scTipObj.data());
                        auto* scPop = scTipObj ? scTipObj->findChild<QObject*>(QStringLiteral("tipZSiteControls")) : nullptr;
                        auto* scSharedTip = scTipObj ? scTipObj->property("sharedTip").value<QObject*>() : nullptr;
                        if (scTipWin && scPop && scSharedTip) {
                            QMetaObject::invokeMethod(scPop, "openNear",
                                Q_ARG(QQuickItem*, nullptr),
                                Q_ARG(bool, false));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                            QImage const beforeGrab = scTipWin->grabWindow();
                            auto* scContent = qobject_cast<QQuickItem*>(scPop->property("contentItem").value<QObject*>());
                            auto* fbTile = findVis40(scContent, QStringLiteral("siteControlsTile_fallback"));
                            if (fbTile) {
                                QPointF const tileCenter = fbTile->mapToScene(QPointF(fbTile->width() * 0.5, fbTile->height() * 0.5));
                                QHoverEvent hoverTile(QEvent::HoverMove, tileCenter, tileCenter, tileCenter, Qt::NoModifier);
                                QCoreApplication::sendEvent(scTipWin, &hoverTile);
                                QElapsedTimer tWait;
                                tWait.start();
                                while (tWait.elapsed() < 950 && !scSharedTip->property("visible").toBool()) {
                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                                    QThread::msleep(10);
                                }
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                            }

                            auto* scBg = qobject_cast<QQuickItem*>(scPop->property("background").value<QObject*>());
                            auto* scPopupItem = scBg ? scBg->parentItem() : nullptr;
                            auto* tipBg2 = qobject_cast<QQuickItem*>(scSharedTip->property("background").value<QObject*>());
                            auto* tipPopupItem = tipBg2 ? tipBg2->parentItem() : nullptr;
                            auto* tipSurface2 = tipBg2 ? findVis40(tipBg2, QStringLiteral("ravelToolTipSurface")) : nullptr;

                            qreal const scZ = scPop->property("z").toDouble();
                            qreal const scItemZ = scPopupItem ? scPopupItem->z() : -1.0;
                            qreal const tipZ = scSharedTip->property("z").toDouble();
                            qreal const tipItemZ = tipPopupItem ? tipPopupItem->z() : -1.0;
                            bool const sameOverlayParent = scPopupItem && tipPopupItem
                                && scPopupItem->parentItem() != nullptr
                                && scPopupItem->parentItem() == tipPopupItem->parentItem();

                            QImage const afterGrab = scTipWin->grabWindow();
                            int overlapChangedPixels = 0;
                            QRect overlapRect;
                            if (scPopupItem && tipSurface2 && !beforeGrab.isNull() && !afterGrab.isNull()) {
                                qreal const dpr = scTipWin->devicePixelRatio();
                                QPointF const scTL = scPopupItem->mapToScene(QPointF(0, 0));
                                QRect const scPx(qRound(scTL.x() * dpr), qRound(scTL.y() * dpr),
                                    qRound(scPopupItem->width() * dpr), qRound(scPopupItem->height() * dpr));
                                QPointF const tipTL = tipSurface2->mapToScene(QPointF(0, 0));
                                QRect const tipPx(qRound(tipTL.x() * dpr), qRound(tipTL.y() * dpr),
                                    qRound(tipSurface2->width() * dpr), qRound(tipSurface2->height() * dpr));
                                overlapRect = scPx.intersected(tipPx).intersected(afterGrab.rect());
                                for (int y = overlapRect.top(); y <= overlapRect.bottom(); ++y) {
                                    for (int x = overlapRect.left(); x <= overlapRect.right(); ++x) {
                                        QColor const c0 = beforeGrab.pixelColor(x, y);
                                        QColor const c1 = afterGrab.pixelColor(x, y);
                                        int const diff = qAbs(c0.red() - c1.red())
                                            + qAbs(c0.green() - c1.green())
                                            + qAbs(c0.blue() - c1.blue());
                                        if (diff >= 12)
                                            ++overlapChangedPixels;
                                    }
                                }
                            }

                            bool const tipAboveScOk = scSharedTip->property("visible").toBool()
                                && sameOverlayParent
                                && tipZ >= 2000000.0
                                && tipItemZ >= 2000000.0
                                && tipZ > scZ
                                && tipItemZ > scItemZ
                                && overlapRect.width() >= 20 && overlapRect.height() >= 15
                                && overlapChangedPixels >= 150;
                            if (!tipAboveScOk) {
                                std::cerr << "  [diag tipAboveSC] tipVis=" << scSharedTip->property("visible").toBool()
                                          << " scZ=" << scZ << " scItemZ=" << scItemZ
                                          << " tipZ=" << tipZ << " tipItemZ=" << tipItemZ
                                          << " sameParent=" << sameOverlayParent
                                          << " overlap=" << overlapRect.width() << "x" << overlapRect.height()
                                          << " changedPx=" << overlapChangedPixels << "\n";
                            }
                            check(tipAboveScOk,
                                "RAV-40 tooltips: tooltip triggered inside SiteControlPopover stacks strictly above SiteControlPopover and renders on top in overlap pixels");

                            QMetaObject::invokeMethod(scSharedTip, "hide");
                            QMetaObject::invokeMethod(scPop, "close");
                            scTipWin->close();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        } else {
                            check(false, "RAV-40 tooltips: SiteControlPopover tooltip stacking probe instantiated cleanly");
                        }
                    }

                    ravelCfg->setThemeMode(prevTheme40);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    // RAV-71: Shared InfoTip component (hover, pinned click, Tab focus, Space/Enter toggle, Esc close, Accessible.Button)
                    int const warningsBeforeInfoTip = static_cast<int>(warnings.size());
                    QQmlComponent infoTipComp(&engine);
                    infoTipComp.setData(
                        "import QtQuick\n"
                        "import QtQuick.Controls\n"
                        "import Ravel.Shell\n"
                        "Window {\n"
                        "    id: infoWin\n"
                        "    width: 360; height: 220; visible: true\n"
                        "    RavelToolTipHost { id: tipHost; anchors.fill: parent }\n"
                        "    Rectangle { anchors.fill: parent; color: Theme.bgBase }\n"
                        "    FocusScope {\n"
                        "        anchors.fill: parent\n"
                        "        focus: true\n"
                        "        InfoTip {\n"
                        "            id: tip\n"
                        "            objectName: 'testSharedInfoTip'\n"
                        "            x: 120; y: 120\n"
                        "            text: 'Stored offline on your device.'\n"
                        "            accessibleName: 'More information about offline lists'\n"
                        "            readonly property bool a11yRoleOk: Accessible.role === Accessible.Button\n"
                        "            readonly property string a11yNameCheck: Accessible.name\n"
                        "        }\n"
                        "    }\n"
                        "    property alias sharedInfoTip: tip\n"
                        "}\n",
                        QUrl(QStringLiteral("qrc:/test_rav71_shared_infotip.qml")));
                    QScopedPointer<QObject> infoWinObj(infoTipComp.create());
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* infoWin = qobject_cast<QQuickWindow*>(infoWinObj.data());
                    auto* infoItem = infoWin ? findVis40(infoWin->contentItem(), QStringLiteral("testSharedInfoTip")) : nullptr;
                    auto* infoPopup = infoItem ? infoItem->findChild<QObject*>(QStringLiteral("infoTipPopup")) : nullptr;
                    if (infoWin) {
                        infoWin->requestActivate();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    }
                    bool const infoInstOk = infoWin != nullptr && infoItem != nullptr && infoPopup != nullptr
                        && infoItem->activeFocusOnTab()
                        && infoItem->property("a11yRoleOk").toBool()
                        && infoItem->property("a11yNameCheck").toString() == QStringLiteral("More information about offline lists")
                        && !infoItem->property("tipOpen").toBool()
                        && !infoPopup->property("visible").toBool();
                    check(infoInstOk, "RAV-71 InfoTip: shared component mounts with activeFocusOnTab, Accessible.Button, and closed tooltip");

                    if (infoInstOk) {
                        auto sendKey = [&](Qt::Key key) {
                            QKeyEvent kp(QEvent::KeyPress, key, Qt::NoModifier);
                            QKeyEvent kr(QEvent::KeyRelease, key, Qt::NoModifier);
                            QCoreApplication::sendEvent(infoWin, &kp);
                            QCoreApplication::sendEvent(infoWin, &kr);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        };
                        auto sendMouseClick = [&](QPointF scenePt) {
                            QPointF const globalPt = infoWin->mapToGlobal(scenePt);
                            QMouseEvent mp(QEvent::MouseButtonPress, scenePt, globalPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QMouseEvent mr(QEvent::MouseButtonRelease, scenePt, globalPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(infoWin, &mp);
                            QCoreApplication::sendEvent(infoWin, &mr);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        };

                        // Keyboard focus opens tooltip; Esc closes; Space opens; Return closes.
                        infoItem->forceActiveFocus(Qt::TabFocusReason);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        bool const openOnFocus = infoItem->hasActiveFocus()
                            && infoItem->property("tipOpen").toBool()
                            && infoPopup->property("visible").toBool();
                        sendKey(Qt::Key_Escape);
                        bool const closedOnEsc = !infoItem->property("tipOpen").toBool()
                            && !infoPopup->property("visible").toBool();
                        sendKey(Qt::Key_Space);
                        bool const openOnSpace = infoItem->property("tipOpen").toBool()
                            && infoPopup->property("visible").toBool();
                        sendKey(Qt::Key_Return);
                        bool const closedOnReturn = !infoItem->property("tipOpen").toBool()
                            && !infoPopup->property("visible").toBool();
                        check(openOnFocus && closedOnEsc && openOnSpace && closedOnReturn,
                            "RAV-71 InfoTip: keyboard focus opens tooltip, Esc closes it, and Space/Return toggle it");

                        // Click pins open even after mouse moves away; second click closes.
                        QPointF const centerPt = infoItem->mapToScene(QPointF(infoItem->width() * 0.5, infoItem->height() * 0.5));
                        QHoverEvent hoverIn(QEvent::HoverMove, centerPt, centerPt, centerPt, Qt::NoModifier);
                        QCoreApplication::sendEvent(infoWin, &hoverIn);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        sendMouseClick(centerPt);
                        bool const pinnedAfterClick = infoItem->property("pinnedOpen").toBool()
                            && infoItem->property("tipOpen").toBool()
                            && infoPopup->property("visible").toBool();
                        QPointF const outsidePt(10, 10);
                        QHoverEvent hoverOut(QEvent::HoverMove, outsidePt, centerPt, outsidePt, Qt::NoModifier);
                        QCoreApplication::sendEvent(infoWin, &hoverOut);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        bool const staysPinnedOnExit = infoItem->property("pinnedOpen").toBool()
                            && infoItem->property("tipOpen").toBool()
                            && infoPopup->property("visible").toBool();
                        QHoverEvent hoverBack(QEvent::HoverMove, centerPt, outsidePt, centerPt, Qt::NoModifier);
                        QCoreApplication::sendEvent(infoWin, &hoverBack);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        sendMouseClick(centerPt);
                        bool const unpinnedOnSecondClick = !infoItem->property("pinnedOpen").toBool()
                            && !infoItem->property("tipOpen").toBool()
                            && !infoPopup->property("visible").toBool();
                        check(pinnedAfterClick && staysPinnedOnExit && unpinnedOnSecondClick,
                            "RAV-71 InfoTip: click pins tooltip across mouse leave and second click closes it");

                        // Under full motion (100ms enter, 80ms exit fade), Space mid-fade after Esc must reopen cleanly.
                        QHoverEvent hoverAway(QEvent::HoverMove, outsidePt, centerPt, outsidePt, Qt::NoModifier);
                        QCoreApplication::sendEvent(infoWin, &hoverAway);
                        ravelCfg->setMotionMode(QStringLiteral("full"));
                        infoItem->setFocus(false);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        infoItem->forceActiveFocus(Qt::TabFocusReason);
                        QElapsedTimer tEnter;
                        tEnter.start();
                        while (tEnter.elapsed() < 250 && !infoPopup->property("opened").toBool()) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                            QThread::msleep(10);
                        }
                        bool const fullOpenFocus = infoItem->property("tipOpen").toBool()
                            && infoPopup->property("visible").toBool()
                            && infoPopup->property("opened").toBool();
                        sendKey(Qt::Key_Escape);
                        bool const fullEscClosed = !infoItem->property("tipOpen").toBool()
                            && !infoPopup->property("opened").toBool();
                        QThread::msleep(30);
                        sendKey(Qt::Key_Space);
                        tEnter.restart();
                        while (tEnter.elapsed() < 250 && !infoPopup->property("opened").toBool()) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                            QThread::msleep(10);
                        }
                        bool const fullSpaceOpened = infoItem->property("tipOpen").toBool()
                            && infoPopup->property("visible").toBool()
                            && infoPopup->property("opened").toBool();
                        sendKey(Qt::Key_Return);
                        bool const fullReturnClosed = !infoItem->property("tipOpen").toBool()
                            && !infoPopup->property("opened").toBool();
                        check(fullOpenFocus && fullEscClosed && fullSpaceOpened && fullReturnClosed,
                            "RAV-71 InfoTip: rapid Esc -> Space -> Return toggles cleanly during full-motion exit transition");

                        infoWin->close();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    }
                    check(warnings.size() == warningsBeforeInfoTip,
                        "RAV-71 InfoTip: shared InfoTip checks emit 0 QML warnings");
                }

                ravelCfg->setMotionMode(prevMotion40);
                check(warnings.size() == warningsBeforeRav40,
                    "RAV-40: PopoutGeometry, UrlPill, SiteControlPopover, FadeText, and styled tooltip tests emit 0 QML warnings");
            }

            // RAV-35: Daily-Driver Browser Essentials QML presentation & overlayCovered checks
            if (!engine.rootObjects().isEmpty()) {
                int const warningsBeforeRav35 = static_cast<int>(warnings.size());
                auto* root = engine.rootObjects().first();
                auto* tabMgr = root->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* ravelCfg = Ravel::RavelConfig::instance();
                QString const prevMotion = ravelCfg->motionMode();
                ravelCfg->setMotionMode(QStringLiteral("reduced"));
                QCoreApplication::processEvents();

                auto* findBar = root->findChild<QQuickItem*>(QStringLiteral("findBar"));
                auto* historyPopover = root->findChild<QObject*>(QStringLiteral("historyPopover"));
                auto* bottomStrip = root->findChild<QQuickItem*>(QStringLiteral("bottomStrip"));
                auto* actionToast = root->findChild<QQuickItem*>(QStringLiteral("actionToastBanner"));
                auto* topUtilityRow = root->findChild<QQuickItem*>(QStringLiteral("topUtilityRow"));
                check(tabMgr != nullptr && findBar != nullptr && historyPopover != nullptr && bottomStrip != nullptr
                        && actionToast != nullptr && topUtilityRow != nullptr,
                    "RAV-35: Main.qml exposes tabManager, findBar, historyPopover, bottomStrip, actionToastBanner, and topUtilityRow");

                if (tabMgr && findBar && historyPopover && bottomStrip && actionToast && topUtilityRow) {
                    int const essTab = tabMgr->createTab(QStringLiteral("https://essentials.ravel.test/page"), true);
                    QCoreApplication::processEvents();
                    auto* webView = tabMgr->activeWebView();
                    check(webView != nullptr, "RAV-35: active tab provides live RavelWebViewItem");

                    if (webView) {
                        webView->setUsesWaylandSubsurfaceForTesting(true);
                        QCoreApplication::processEvents();

                        // 1. FindBar open/query/no-matches/overlayCovered/close
                        QMetaObject::invokeMethod(root, "openFindBar");
                        QCoreApplication::processEvents();
                        check(findBar->property("open").toBool() && findBar->isVisible(),
                            "RAV-35: openFindBar opens visible floating FindBar capsule");
                        check(webView->overlayCovered(),
                            "RAV-35: open FindBar sets webView.overlayCovered == true for Wayland subsurface safety");

                        QMetaObject::invokeMethod(findBar, "setQueryText", Q_ARG(QVariant, QStringLiteral("needle")));
                        QCoreApplication::processEvents();
                        check(findBar->property("query").toString() == QStringLiteral("needle")
                                && findBar->property("matchCounterText").toString() == QStringLiteral("No matches"),
                            "RAV-35: FindBar updates query and shows 'No matches' when matchCount == 0");

                        QMetaObject::invokeMethod(root, "closeFindBar");
                        QCoreApplication::processEvents();
                        check(!findBar->property("open").toBool() && !webView->overlayCovered(),
                            "RAV-35: closing FindBar clears open state and webView.overlayCovered");

                        // Should-Fix #6: Switching tabs while FindBar is open ends find on the OLD tab cleanly
                        QMetaObject::invokeMethod(root, "openFindBar");
                        QCoreApplication::processEvents();
                        QMetaObject::invokeMethod(findBar, "setQueryText", Q_ARG(QVariant, QStringLiteral("oldtabquery")));
                        QCoreApplication::processEvents();
                        check(webView->findQuery() == QStringLiteral("oldtabquery"),
                            "RAV-35: FindBar sets active findQuery on old tab before tab switch");
                        int const secondFindTab = tabMgr->createTab(QStringLiteral("https://second.ravel.test/"), true);
                        QCoreApplication::processEvents();
                        check(!findBar->property("open").toBool() && webView->findQuery().isEmpty(),
                            "RAV-35: switching tabs closes FindBar and clears findQuery/highlights on the OLD tab");
                        tabMgr->closeTab(secondFindTab);
                        tabMgr->activateTab(essTab);
                        QCoreApplication::processEvents();

                        // 2. HistoryPopover + TopUtilityRow App Menu + two-click Clear History
                        QVariant menuItemsVar;
                        QMetaObject::invokeMethod(topUtilityRow, "buildAppMenuItems", Q_RETURN_ARG(QVariant, menuItemsVar));
                        bool appMenuHasHistory = false;
                        for (QVariant const& itemVar : menuItemsVar.toList()) {
                            QVariantMap const m = itemVar.toMap();
                            if (m.value(QStringLiteral("id")).toString() == QStringLiteral("history")
                                && m.value(QStringLiteral("shortcut")).toString() == QStringLiteral("Ctrl+H")) {
                                appMenuHasHistory = true;
                            }
                        }
                        check(appMenuHasHistory,
                            "RAV-35: TopUtilityRow app menu includes History (Ctrl+H) alongside Archive & Downloads");

                        auto* historyStore = Ravel::HistoryStore::instance();
                        historyStore->clearForTesting();
                        historyStore->recordVisit(
                            QStringLiteral("https://archlinux.org/packages/"),
                            QStringLiteral("Arch Linux Packages"),
                            {},
                            QStringLiteral("default"),
                            1700000010000LL);
                        QMetaObject::invokeMethod(root, "openHistoryPopover");
                        QCoreApplication::processEvents();
                        check(historyPopover->property("isOpen").toBool() && webView->overlayCovered(),
                            "RAV-35: HistoryPopover opens and sets webView.overlayCovered == true");
                        check(historyPopover->property("entries").toList().size() == 1,
                            "RAV-35: HistoryPopover lists recorded HistoryStore visits");

                        // Two-click clear confirm: first click arms confirmClearArmed without deleting; second clears!
                        QMetaObject::invokeMethod(historyPopover, "handleClearClicked");
                        QCoreApplication::processEvents();
                        check(historyPopover->property("confirmClearArmed").toBool() && historyStore->count() == 1,
                            "RAV-35: HistoryPopover Clear History requires two-click confirmation (first click arms)");
                        QMetaObject::invokeMethod(historyPopover, "handleClearClicked");
                        QCoreApplication::processEvents();
                        check(!historyPopover->property("confirmClearArmed").toBool() && historyStore->count() == 0,
                            "RAV-35: HistoryPopover second click clears HistoryStore cleanly");
                        QMetaObject::invokeMethod(root, "closeHistoryPopover");
                        QCoreApplication::processEvents();
                        check(!historyPopover->property("isOpen").toBool() && !webView->overlayCovered(),
                            "RAV-35: closing HistoryPopover clears overlayCovered");

                        // 3. BottomStrip real DownloadsManager untouched badge & popover
                        auto* dlMgr = Ravel::DownloadsManager::instance();
                        dlMgr->clearForTesting();
                        QTemporaryDir dlTmp;
                        dlMgr->setDownloadsDirectoryForTesting(dlTmp.path());
                        QCoreApplication::processEvents();
                        check(!dlMgr->hasUntouched(), "RAV-35: DownloadsManager starts with hasUntouched == false");

                        QString const sampleFile = dlTmp.filePath(QStringLiteral("archive.tar.zst"));
                        {
                            QFile f(sampleFile);
                            if (f.open(QIODevice::WriteOnly)) {
                                f.write("sample-download-bytes");
                                f.close();
                            }
                        }
                        dlMgr->upsertDownloadForTesting(
                            QStringLiteral("dl-pres-1"),
                            QStringLiteral("archive.tar.zst"),
                            QStringLiteral("https://essentials.ravel.test/archive.tar.zst"),
                            sampleFile,
                            21,
                            21,
                            QStringLiteral("completed"));
                        QCoreApplication::processEvents();

                        auto* dlBadge = bottomStrip->findChild<QQuickItem*>(QStringLiteral("downloadsUntouchedBadge"));
                        check(dlMgr->hasUntouched()
                                && bottomStrip->property("hasUntouchedDownloads").toBool()
                                && bottomStrip->property("downloadsRevealed").toBool()
                                && dlBadge != nullptr && dlBadge->isVisible(),
                            "RAV-35: new download flips hasUntouched, reveals BottomStrip Downloads button, and shows accent badge");

                        QMetaObject::invokeMethod(bottomStrip, "openDownloadsPopover");
                        QCoreApplication::processEvents();
                        auto* dlPopup = root->findChild<QObject*>(QStringLiteral("downloadsPopover"));
                        check(!dlMgr->hasUntouched()
                                && dlPopup != nullptr
                                && dlPopup->property("visible").toBool()
                                && dlPopup->property("downloadItems").toList().size() == 1,
                            "RAV-35: opening BottomStrip Downloads popover clears hasUntouched and displays real download row");
                        if (dlPopup)
                            QMetaObject::invokeMethod(dlPopup, "close");

                        // Should-Fix #12: Plain-English download error mapping
                        QVariant friendlyTimeout;
                        QMetaObject::invokeMethod(bottomStrip, "friendlyDownloadError",
                            Q_RETURN_ARG(QVariant, friendlyTimeout),
                            Q_ARG(QVariant, QStringLiteral("ETIMEDOUT: socket timed out")));
                        QVariant friendlyUnknown;
                        QMetaObject::invokeMethod(bottomStrip, "friendlyDownloadError",
                            Q_RETURN_ARG(QVariant, friendlyUnknown),
                            Q_ARG(QVariant, QStringLiteral("internal_err_0x99")));
                        check(friendlyTimeout.toString() == QStringLiteral("Connection timed out")
                                && friendlyUnknown.toString() == QStringLiteral("Download failed"),
                            "RAV-35: BottomStrip maps raw download error strings to clean plain English");

                        dlMgr->clearForTesting();
                        QCoreApplication::processEvents();

                        // 4. Quick Copy URL (Ctrl+Shift+C) toast & clipboard feedback
                        QVariant copyOk;
                        QMetaObject::invokeMethod(root, "copyActiveUrlWithToast", Q_RETURN_ARG(QVariant, copyOk));
                        QCoreApplication::processEvents();
                        auto* clipboard = QGuiApplication::clipboard();
                        check(copyOk.toBool()
                                && clipboard != nullptr
                                && clipboard->text(QClipboard::Clipboard) == QStringLiteral("https://essentials.ravel.test/page")
                                && actionToast->property("showing").toBool()
                                && actionToast->property("message").toString() == QStringLiteral("Copied URL")
                                && actionToast->property("iconName").toString() == QStringLiteral("check"),
                            "RAV-35: Ctrl+Shift+C copies active URL to clipboard and shows 'Copied URL' toast with check icon");
                        QMetaObject::invokeMethod(actionToast, "dismiss");

                        webView->setUsesWaylandSubsurfaceForTesting(false);
                    }

                    tabMgr->closeTab(essTab);
                    tabMgr->clearClosedTabsForTesting();
                }

                ravelCfg->setMotionMode(prevMotion);
                QCoreApplication::processEvents();
                check(warnings.size() == warningsBeforeRav35,
                    "RAV-35: FindBar, HistoryPopover, BottomStrip Downloads, and Copy URL toast emit 0 QML warnings");
            }

            // RAV-39 (#bug-01a272dc-780f) & RAV-35 (#bug-01a272dc-784b):
            // 1) URL-bar Kagi search submit hands focus cleanly to active RavelWebViewItem so Ctrl+L & typing never strand.
            // 2) Closing split panes (Ctrl+Alt+S -> Ctrl+W) immediately syncs UrlPill back to active tab's host (never stuck on empty placeholder).
            // 3) Cross-Space Ctrl+Shift+T stays strictly scoped to active Space without yanking Spaces or desyncing UrlPill.
            if (!engine.rootObjects().isEmpty()) {
                qsizetype const warningsBeforeQaFocus = warnings.size();
                auto* rootObj = engine.rootObjects().first();
                auto* rootWin = qobject_cast<QQuickWindow*>(rootObj);
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* urlPill = rootObj->findChild<QQuickItem*>(QStringLiteral("urlPill"));
                auto* urlInput = urlPill ? urlPill->findChild<QQuickItem*>(QStringLiteral("urlInput")) : nullptr;
                auto* urlIdleText = urlPill ? urlPill->findChild<QQuickItem*>(QStringLiteral("urlPillIdleText")) : nullptr;

                if (rootWin && tabMgr && urlPill && urlInput && urlIdleText) {
                    auto* cfg = Ravel::RavelConfig::instance();
                    QString const prevSearch = cfg->searchEngine();
                    cfg->setSearchEngine(QStringLiteral("kagi"));
                    rootWin->requestActivate();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    // 1) Ctrl+T -> type "ladybird browser" in StartPage draft -> Return -> focus lands on active RavelWebViewItem and Ctrl+L re-focuses URL bar!
                    QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    auto* spSearch = rootObj->findChild<QQuickItem*>(QStringLiteral("startPageSearchInput"));
                    bool const urlFocusedOnNewTab = (tabMgr->startPageState() == QStringLiteral("draft"))
                        && spSearch != nullptr && spSearch->hasActiveFocus();
                    if (spSearch)
                        spSearch->setProperty("text", QStringLiteral("ladybird browser"));
                    QKeyEvent retPress(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                    QKeyEvent retRelease(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                    QCoreApplication::sendEvent(rootWin, &retPress);
                    QCoreApplication::sendEvent(rootWin, &retRelease);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    int const searchTabId = tabMgr->activeTabId();

                    auto* activeView = tabMgr->activeWebView();
                    bool const navigatedKagi = tabMgr->activeUrl().startsWith(QStringLiteral("https://kagi.com/search?q="));
                    bool const focusLandedOnWebView = activeView != nullptr
                        && !urlPill->property("editing").toBool()
                        && rootWin->activeFocusItem() == activeView
                        && urlIdleText->property("text").toString() == QStringLiteral("kagi.com");

                    // Simulate post-load focus check & Ctrl+L re-focus
                    QMetaObject::invokeMethod(rootObj, "focusUrlBarAndReveal");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    bool const ctrlLRefocused = urlPill->property("editing").toBool() && urlInput->hasActiveFocus();

                    check(urlFocusedOnNewTab && navigatedKagi && focusLandedOnWebView && ctrlLRefocused,
                        "RAV-39 (#bug-01a272dc-780f): Ctrl+T -> Kagi search -> Return hands focus cleanly to active RavelWebViewItem and Ctrl+L stays responsive");

                    // 2) Split View close URL bar sync: Wikipedia tab -> Ctrl+Alt+S (focuses empty URL bar) -> Ctrl+W -> UrlPill immediately shows en.wikipedia.org!
                    int const wikiTab = tabMgr->createTab(QStringLiteral("https://en.wikipedia.org/wiki/Ladybird_(web_browser)"), true);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    int const splitNewPane = tabMgr->createSplitWithNewTab(wikiTab);
                    QMetaObject::invokeMethod(rootObj, "focusUrlBarAndReveal");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const splitPaneUrlEmptyFocused = urlPill->property("editing").toBool()
                        && urlInput->property("text").toString().isEmpty();
                    tabMgr->closeTab(splitNewPane);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const wikiUrlRestoredSync = tabMgr->activeTabId() == wikiTab
                        && !urlPill->property("editing").toBool()
                        && urlIdleText->property("text").toString() == QStringLiteral("en.wikipedia.org");
                    check(splitPaneUrlEmptyFocused && wikiUrlRestoredSync,
                        "RAV-35 (#bug-01a272dc-784b): closing Split View pane exits stale URL edit and synchronously restores en.wikipedia.org in UrlPill");

                    // 3) Cross-Space Ctrl+Shift+T isolation & URL bar sync
                    QString const origWs = tabMgr->activeWorkspaceId();
                    QString const spaceTest = tabMgr->createWorkspace(QStringLiteral("Test"), QString());
                    QString const spaceAuto = tabMgr->createWorkspace(QStringLiteral("QaAuto"), QString());
                    tabMgr->switchWorkspace(spaceTest);
                    int const testWebTab = tabMgr->createTabInWorkspace(spaceTest, QStringLiteral("https://example.org/test"), true);
                    tabMgr->closeTab(testWebTab);
                    tabMgr->switchWorkspace(spaceAuto);
                    int const autoAnchor = tabMgr->createTabInWorkspace(spaceAuto, QStringLiteral("https://news.ycombinator.com/"), true);
                    QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    tabMgr->cancelDraft();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    int const crossReopen = tabMgr->reopenLastClosedTab();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    check(crossReopen < 0
                            && tabMgr->activeWorkspaceId() == spaceAuto
                            && tabMgr->activeTabId() == autoAnchor
                            && !urlPill->property("editing").toBool()
                            && urlIdleText->property("text").toString() == QStringLiteral("news.ycombinator.com"),
                        "RAV-35 (#bug-01a272dc-784b): Ctrl+Shift+T never switches Spaces across live Spaces and UrlPill stays synced to active host");

                    tabMgr->switchWorkspace(origWs);
                    tabMgr->deleteWorkspace(spaceAuto);
                    tabMgr->deleteWorkspace(spaceTest);
                    tabMgr->closeTab(wikiTab);
                    tabMgr->closeTab(searchTabId);
                    tabMgr->clearClosedTabsForTesting();
                    cfg->setSearchEngine(prevSearch);
                    QCoreApplication::processEvents();

                    // 4) RAV-35 (#bug-01a272dc-ba6e): Stacked Essential wake becomes visible BEFORE deferredLoad clears
                    //    (so RavelPageView starts Visible, never blank Hidden!) AND Ctrl+Shift+T restores back into stack!
                    {
                        auto* essGrid = rootObj->findChild<QQuickItem*>(QStringLiteral("essentialsGrid"));
                        int const anchorTab = tabMgr->createTab(QStringLiteral("https://example.org/anchor"), true);
                        int const amzTab = tabMgr->createTab(QStringLiteral("https://www.amazon.com/"), false);
                        int const mailTab = tabMgr->createTab(QStringLiteral("https://mail.example.com/"), false);
                        int const calTab = tabMgr->createTab(QStringLiteral("https://cal.example.com/"), false);
                        tabMgr->setTabEssential(amzTab, true);
                        tabMgr->setTabEssential(mailTab, true);
                        tabMgr->setTabEssential(calTab, true);
                        QString const essStackId = tabMgr->stackTabs(amzTab, mailTab);
                        tabMgr->stackTabs(amzTab, calTab);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                        // Simulate background-discarded Amazon Essential inside the stack
                        tabMgr->unloadTab(amzTab);
                        tabMgr->unloadTab(mailTab);
                        tabMgr->unloadTab(calTab);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                        auto* amzView = tabMgr->webViewForTab(amzTab);
                        bool visibleAtWakeMoment = false;
                        bool sawDeferredClear = false;
                        QMetaObject::Connection wakeConn;
                        if (amzView) {
                            wakeConn = QObject::connect(amzView, &Ravel::RavelWebViewItem::deferredLoadChanged, [&, amzView]() {
                                if (!amzView->deferredLoad()) {
                                    sawDeferredClear = true;
                                    visibleAtWakeMoment = amzView->isVisible() && amzView->width() > 2.0 && amzView->height() > 2.0;
                                }
                            });
                        }

                        tabMgr->activateStack(essStackId);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        if (wakeConn)
                            QObject::disconnect(wakeConn);

                        check(tabMgr->activeTabId() == amzTab
                                && sawDeferredClear
                                && visibleAtWakeMoment
                                && amzView != nullptr
                                && amzView->isVisible()
                                && !amzView->deferredLoad()
                                && tabMgr->activeUrl() == QStringLiteral("https://www.amazon.com/")
                                && amzView->initialUrl() == QStringLiteral("https://www.amazon.com/"),
                            "RAV-35 (#bug-01a272dc-ba6e): activating unloaded stacked Essential makes RavelWebViewItem visible with real geometry BEFORE clearing deferredLoad");

                        int const slotsBeforeClose = essGrid ? essGrid->property("count").toInt() : -1;
                        tabMgr->closeTab(calTab);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        int const reopenedCal = tabMgr->reopenLastClosedTab();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        int const slotsAfterReopen = essGrid ? essGrid->property("count").toInt() : -1;
                        auto const* stackNow = tabMgr->stackById(essStackId);
                        check(reopenedCal >= 0
                                && stackNow != nullptr
                                && stackNow->memberTabIds.size() == 3
                                && slotsBeforeClose > 0
                                && slotsAfterReopen == slotsBeforeClose,
                            "RAV-35 (#bug-01a272dc-ba6e): Essential Stack Ctrl+Shift+T restores member inside stack with zero extra row-2 tile");

                        tabMgr->closeStack(essStackId);
                        tabMgr->closeTab(anchorTab);
                        tabMgr->clearClosedTabsForTesting();
                        QCoreApplication::processEvents();
                    }

                    // 5) RAV-33 (#bug-01a26f1b-7f44): Real Ctrl+, QKeyEvent opens ravel://settings immediately while
                    //    RavelWebViewItem has active focus, toggles back from SettingsPage, and works from UrlPill.
                    {
                        int const webAnchorTab = tabMgr->createTab(QStringLiteral("https://example.org/settings-shortcut"), true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                        auto* wv = tabMgr->activeWebView();
                        bool wvIgnoredDirect = false;
                        bool wvOpenedSettings = false;
                        if (wv) {
                            wv->forceActiveFocus();
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            QKeyEvent directPress(QEvent::KeyPress, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                            QCoreApplication::sendEvent(wv, &directPress);
                            wvIgnoredDirect = !directPress.isAccepted();
                            bool const hadFocus = wv->hasActiveFocus();
                            QKeyEvent winPress(QEvent::KeyPress, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                            QKeyEvent winRelease(QEvent::KeyRelease, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                            QCoreApplication::sendEvent(rootWin, &winPress);
                            QCoreApplication::sendEvent(rootWin, &winRelease);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                            wvOpenedSettings = hadFocus
                                && tabMgr->activeInternalPage() == QStringLiteral("settings")
                                && tabMgr->activeUrl().startsWith(QStringLiteral("ravel://settings"));
                        }

                        // Pressing Ctrl+, while SettingsPage has focus toggles back to previous web tab
                        int const settingsTabId = tabMgr->activeTabId();
                        QKeyEvent closePress(QEvent::KeyPress, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                        QKeyEvent closeRelease(QEvent::KeyRelease, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                        QCoreApplication::sendEvent(rootWin, &closePress);
                        QCoreApplication::sendEvent(rootWin, &closeRelease);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        bool const toggledBackToWeb = tabMgr->activeInternalPage().isEmpty()
                            && tabMgr->activeTabId() == webAnchorTab;

                        // Pressing Ctrl+, while UrlPill input has focus opens Settings
                        urlInput->forceActiveFocus();
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        QKeyEvent urlPress(QEvent::KeyPress, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                        QKeyEvent urlRelease(QEvent::KeyRelease, Qt::Key_Comma, Qt::ControlModifier, QStringLiteral(","));
                        QCoreApplication::sendEvent(rootWin, &urlPress);
                        QCoreApplication::sendEvent(rootWin, &urlRelease);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        bool const urlOpenedSettings = tabMgr->activeInternalPage() == QStringLiteral("settings");

                        check(wvIgnoredDirect && wvOpenedSettings && toggledBackToWeb && urlOpenedSettings,
                            "RAV-33 (#bug-01a26f1b-7f44): Ctrl+, opens ravel://settings from focused RavelWebViewItem and UrlPill, and toggles back cleanly");

                        tabMgr->closeTab(settingsTabId);
                        tabMgr->closeTab(webAnchorTab);
                        tabMgr->clearClosedTabsForTesting();
                        QCoreApplication::processEvents();
                    }

                    // 6) RAV-39 (#bug-01a2728e-4243): Selection highlight accent resolution rejects invisible dark/gray colors
                    {
                        QColor const vivid = Ravel::RavelWebApplication::resolve_selection_accent(QColor(QStringLiteral("#7AA2F7")));
                        QColor const fromNearBlack = Ravel::RavelWebApplication::resolve_selection_accent(QColor(QStringLiteral("#14141a")));
                        QColor const fromGray = Ravel::RavelWebApplication::resolve_selection_accent(QColor(QStringLiteral("#555555")));
                        QColor const fromInvalid = Ravel::RavelWebApplication::resolve_selection_accent(QColor());
                        check(vivid == QColor(QStringLiteral("#7AA2F7"))
                                && fromNearBlack.isValid() && fromNearBlack.lightnessF() >= 0.22f && fromNearBlack.saturationF() >= 0.12f
                                && fromGray.isValid() && fromGray.saturationF() >= 0.12f
                                && fromInvalid.isValid() && fromInvalid.lightnessF() >= 0.22f,
                            "RAV-39 (#bug-01a2728e-4243): resolve_selection_accent preserves vivid accents and replaces dark/gray/invalid colors with visible highlight");
                    }

                    // 7) RAV-44 regression: WebCanvasFrame true one-way load-latch keeps RavelWebViewItem alive when an already-loaded tab is discarded
                    {
                        int const latchAnchor = tabMgr->createTab(QStringLiteral("https://latch-anchor.example.test/"), true);
                        int const latchTab = tabMgr->createTab(QStringLiteral("https://latch-target.example.test/"), true);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                        auto* webCanvas = rootObj->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                        std::function<QQuickItem*(QQuickItem*, QString const&)> findByName = [&](QQuickItem* node, QString const& name) -> QQuickItem* {
                            if (!node)
                                return nullptr;
                            if (node->objectName() == name)
                                return node;
                            for (QQuickItem* ch : node->childItems()) {
                                if (auto* hit = findByName(ch, name))
                                    return hit;
                            }
                            return nullptr;
                        };
                        QQuickItem* pane = findByName(webCanvas, QStringLiteral("webCanvasPane_%1").arg(latchTab));
                        Ravel::RavelWebViewItem* viewBeforeDiscard = tabMgr->webViewForTab(latchTab);
                        bool const initiallyLatched = pane != nullptr
                            && viewBeforeDiscard != nullptr
                            && pane->property("everLoaded").toBool()
                            && pane->property("slotMaterialized").toBool();

                        tabMgr->activateTab(latchAnchor);
                        tabMgr->setTabLoaded(latchTab, false);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                        Ravel::RavelWebViewItem* viewAfterDiscard = tabMgr->webViewForTab(latchTab);
                        bool const stayedLatchedAfterDiscard = pane != nullptr
                            && viewAfterDiscard == viewBeforeDiscard
                            && pane->property("everLoaded").toBool()
                            && pane->property("slotMaterialized").toBool()
                            && viewAfterDiscard->deferredLoad();
                        check(initiallyLatched && stayedLatchedAfterDiscard,
                            "RAV-44: tab created loaded keeps everLoaded/slotMaterialized latched and RavelWebViewItem intact when discarded");

                        tabMgr->closeTab(latchTab);
                        tabMgr->closeTab(latchAnchor);
                        tabMgr->clearClosedTabsForTesting();
                        QCoreApplication::processEvents();
                    }

                    // 8) RAV-44 regression: SettingsDropdown enforces Text.PlainText on trigger label and popup option rows (blocks RichText/<img> SSRF)
                    {
                        QQmlComponent ddComp(&engine, QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/SettingsDropdown.qml")));
                        std::unique_ptr<QObject> ddObj(ddComp.create());
                        auto* ddItem = qobject_cast<QQuickItem*>(ddObj.get());
                        bool ddOk = false;
                        if (ddItem) {
                            ddItem->setParentItem(rootWin->contentItem());
                            ddItem->setProperty("clampContainer", QVariant::fromValue<QQuickItem*>(rootWin->contentItem()));
                            QVariantList hostileModel;
                            hostileModel.append(QVariantMap {
                                { QStringLiteral("value"), QStringLiteral("p1") },
                                { QStringLiteral("label"), QStringLiteral("<b>Work</b><img src=\"http://127.0.0.1:1/tracker.png\">") },
                                { QStringLiteral("detail"), QStringLiteral("<i>Default</i><img src=\"http://127.0.0.1:1/detail.png\">") },
                            });
                            ddItem->setProperty("model", hostileModel);
                            ddItem->setProperty("currentValue", QStringLiteral("p1"));
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                            QMetaObject::invokeMethod(ddItem, "openMenu");
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                            int matchedHostileTexts = 0;
                            int allPlainText = 0;
                            std::function<void(QObject*)> inspectTexts = [&](QObject* obj) {
                                if (!obj)
                                    return;
                                if (obj->property("textFormat").isValid() && obj->property("text").isValid()) {
                                    QString const txt = obj->property("text").toString();
                                    if (txt.contains(QStringLiteral("tracker.png")) || txt.contains(QStringLiteral("detail.png"))) {
                                        ++matchedHostileTexts;
                                        if (obj->property("textFormat").toInt() == 0 /* Text.PlainText */)
                                            ++allPlainText;
                                    }
                                }
                                if (auto* qi = qobject_cast<QQuickItem*>(obj)) {
                                    for (QQuickItem* ch : qi->childItems())
                                        inspectTexts(ch);
                                }
                                for (QObject* ch : obj->children())
                                    inspectTexts(ch);
                            };
                            inspectTexts(ddItem);
                            if (auto* popupObj = rootWin->contentItem()->findChild<QObject*>(QStringLiteral("settingsDropdownPopup"))) {
                                inspectTexts(popupObj);
                                QMetaObject::invokeMethod(popupObj, "close");
                            }
                            ddOk = (matchedHostileTexts >= 3) && (matchedHostileTexts == allPlainText);
                        }
                        check(ddOk,
                            "RAV-44: SettingsDropdown renders untrusted label/detail with Text.PlainText (zero RichText/<img> SSRF)");
                        ddObj.reset();
                        QCoreApplication::processEvents();
                    }
                }

                check(warnings.size() == warningsBeforeQaFocus,
                    "RAV-39 & RAV-35 focus/URL-sync QA regression tests emit 0 QML warnings");
            }

            // RAV-43: Tile-Grid Folders (visuals, toggle, menus, collapsed peek, reduced motion & list icon dot-cap render)
            if (!engine.rootObjects().isEmpty()) {
                auto* root = engine.rootObjects().first();
                auto* tabMgr = root->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* ravelCfg = Ravel::RavelConfig::instance();
                int const warningsBeforeRav43 = warnings.size();
                static int rav43BindingOrTypeErrors = 0;
                rav43BindingOrTypeErrors = 0;
                static QtMessageHandler prevRav43Handler = nullptr;
                prevRav43Handler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (msg.contains(QStringLiteral("Binding loop detected"))
                        || msg.contains(QStringLiteral("TypeError"))) {
                        ++rav43BindingOrTypeErrors;
                        std::cerr << "RAV-43 message error: " << msg.toStdString() << '\n';
                    }
                    if (prevRav43Handler)
                        prevRav43Handler(type, ctx, msg);
                });

                auto waitMsRav43 = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                };
                auto waitUntilRav43 = [](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        if (pred())
                            return true;
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                    return pred();
                };

                auto* curSidebarList = root->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                auto* curTabList = curSidebarList ? curSidebarList->findChild<QQuickItem*>(QStringLiteral("tabList")) : nullptr;
                check(curSidebarList != nullptr && curTabList != nullptr,
                    "RAV-43: sidebarList and tabList exist in Main.qml");

                if (curSidebarList && curTabList && tabMgr) {
                    QString const prevWsId = tabMgr->activeWorkspaceId();
                    QString const prevMotionMode = ravelCfg->motionMode();
                    QString const prevCollapsedShows = ravelCfg->collapsedGroupShows();

                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[tabs]\ncollapsed_group_shows = \"active\"\n"));
                    QString const tileWsId = tabMgr->createWorkspace(QStringLiteral("RAV43Tiles"));
                    tabMgr->switchWorkspace(tileWsId);
                    QCoreApplication::processEvents();

                    // Create pinned folder "Banking" with 5 tabs (t0 active, t3 unloaded)
                    QString const bankGid = tabMgr->createGroup(QStringLiteral("Banking"), /*isPinned=*/true, QColor(QStringLiteral("#9ECE6A")));
                    int const bt0 = tabMgr->createTabInGroup(bankGid, QStringLiteral("https://bank.example/a"), true);
                    int const bt1 = tabMgr->createTabInGroup(bankGid, QStringLiteral("https://cards.example/b"), false);
                    int const bt2 = tabMgr->createTabInGroup(bankGid, QStringLiteral("https://invest.example/c"), false);
                    int const bt3 = tabMgr->createTabInGroup(bankGid, QStringLiteral("https://tax.example/d"), false);
                    int const bt4 = tabMgr->createTabInGroup(bankGid, QStringLiteral("https://bills.example/e"), false);
                    tabMgr->setTabLoaded(bt3, false);
                    tabMgr->setTabLoaded(bt4, false);
                    QCoreApplication::processEvents();
                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                    QCoreApplication::processEvents();

                    // Folder context menu in List mode -> offers "Switch to Tile Grid"
                    QObject* grpMenuObj = curSidebarList->findChild<QObject*>(QStringLiteral("groupContextMenu"));
                    QVariant grpRowVar;
                    QMetaObject::invokeMethod(curSidebarList, "rowItemForGroup",
                        Q_RETURN_ARG(QVariant, grpRowVar), Q_ARG(QVariant, bankGid));
                    auto* grpRowItem = qobject_cast<QQuickItem*>(grpRowVar.value<QObject*>());
                    check(grpMenuObj != nullptr && grpRowItem != nullptr,
                        "RAV-43: Banking group header and groupContextMenu exist");
                    if (grpMenuObj && grpRowItem) {
                        QMetaObject::invokeMethod(curSidebarList, "openGroupContextMenu",
                            Q_ARG(QVariant, bankGid), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(grpRowItem))));
                        QCoreApplication::processEvents();
                        QVariantList const listMenuItems = grpMenuObj->property("menuItems").toList();
                        bool foundSwitchToGrid = false;
                        for (auto const& itemVar : listMenuItems) {
                            if (itemVar.toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Switch to Tile Grid"))
                                foundSwitchToGrid = true;
                        }
                        check(foundSwitchToGrid, "RAV-43: folder context menu offers 'Switch to Tile Grid' in list mode");
                        QMetaObject::invokeMethod(grpMenuObj, "close");
                        QCoreApplication::processEvents();
                    }

                    // Toggle to Tile Grid and wait through Motion.folderGridMorph
                    QMetaObject::invokeMethod(curSidebarList, "toggleGroupViewMode", Q_ARG(QVariant, bankGid));
                    waitUntilRav43([&]() {
                        QVariant v;
                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTileGrid",
                            Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, bankGid));
                        auto* g = qobject_cast<QQuickItem*>(v.value<QObject*>());
                        return g != nullptr && !g->property("_morphing").toBool()
                            && std::abs(g->height() - g->property("targetHeight").toReal()) < 0.5;
                    }, 700);
                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                    QCoreApplication::processEvents();

                    auto getGridItem = [&](QString const& gid) -> QQuickItem* {
                        QVariant v;
                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTileGrid",
                            Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, gid));
                        return qobject_cast<QQuickItem*>(v.value<QObject*>());
                    };
                    auto getTabItem = [&](int tid) -> QQuickItem* {
                        QVariant v;
                        QMetaObject::invokeMethod(curSidebarList, "rowItemForTab",
                            Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                        return qobject_cast<QQuickItem*>(v.value<QObject*>());
                    };
                    auto getGroupItem = [&](QString const& gid) -> QQuickItem* {
                        QVariant v;
                        QMetaObject::invokeMethod(curSidebarList, "rowItemForGroup",
                            Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, gid));
                        return qobject_cast<QQuickItem*>(v.value<QObject*>());
                    };

                    auto* gridItem = getGridItem(bankGid);
                    check(gridItem != nullptr
                            && gridItem->objectName() == (QStringLiteral("folderTileGrid_") + bankGid),
                        "RAV-43: folderTileGrid_<gid> is materialized after toggle");

                    if (gridItem) {
                        QQuickItem* tItems[5] = {
                            getTabItem(bt0),
                            getTabItem(bt1),
                            getTabItem(bt2),
                            getTabItem(bt3),
                            getTabItem(bt4),
                        };
                        bool const allTilesExist = tItems[0] && tItems[1] && tItems[2] && tItems[3] && tItems[4]
                            && tItems[0]->objectName() == QStringLiteral("folderTile_%1").arg(bt0)
                            && tItems[4]->objectName() == QStringLiteral("folderTile_%1").arg(bt4);
                        check(allTilesExist, "RAV-43: all 5 folderTile_<tabId> delegates exist inside grid");

                        // Verify list tabRow items for direct members are gone from SidebarListModel
                        auto* lm = qobject_cast<Ravel::SidebarListModel*>(
                            curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                        bool anyMemberTabRow = false;
                        if (lm) {
                            for (int r = 0; r < lm->rowCount(); ++r) {
                                auto const* row = lm->rowAt(r);
                                if (row && row->kind == QStringLiteral("tab") && row->groupId == bankGid)
                                    anyMemberTabRow = true;
                            }
                        }
                        check(!anyMemberTabRow, "RAV-43: list tabRow delegates for grid folder members are removed");

                        if (allTilesExist) {
                            int const tileW = gridItem->property("tileW").toInt();
                            int const tileH = gridItem->property("tileH").toInt();
                            int const gap = gridItem->property("gap").toInt();
                            int const expectedGridH = 2 * 2 + 2 * tileH + gap;
                            check(std::abs(tItems[0]->height() - tileH) < 0.5
                                    && std::abs((tItems[1]->x() - tItems[0]->x()) - (tileW + gap)) < 0.5
                                    && std::abs((tItems[2]->x() - tItems[1]->x()) - (tileW + gap)) < 0.5
                                    && std::abs(tItems[3]->x() - tItems[0]->x()) < 0.5
                                    && std::abs((tItems[3]->y() - tItems[0]->y()) - (tileH + gap)) < 0.5
                                    && std::abs(gridItem->height() - expectedGridH) < 0.5,
                                "RAV-43: 3-column tile geometry, line-2 wrap, and grid height match spec exactly");

                            // 4. Faviconless tile monogram from host ("B" for bank.example)
                            auto* monoText = tItems[0]->findChild<QQuickItem*>(QStringLiteral("tileMonogramText"));
                            check(monoText != nullptr && monoText->property("text").toString() == QStringLiteral("B"),
                                "RAV-43: faviconless tile displays host monogram 'B' for bank.example");

                            // 5. Active tile TileSurface.active == true; unloaded tile favicon block opacity == 0.55
                            auto* surf0 = tItems[0]->findChild<QQuickItem*>(QStringLiteral("tileSurface"));
                            auto* favBlock3 = tItems[3]->findChild<QQuickItem*>(QStringLiteral("folderTileFaviconBlock"));
                            check(surf0 != nullptr && surf0->property("active").toBool()
                                    && favBlock3 != nullptr && std::abs(favBlock3->opacity() - 0.55) < 0.02,
                                "RAV-43: active tile sets TileSurface.active=true and unloaded tile dims favicon block to 0.55");

                            // 8b. Folder menu in Grid mode -> "Switch to List View"
                            auto* curGrpRow = getGroupItem(bankGid);
                            if (grpMenuObj && curGrpRow) {
                                QMetaObject::invokeMethod(curSidebarList, "openGroupContextMenu",
                                    Q_ARG(QVariant, bankGid), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0),
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(curGrpRow))));
                                QCoreApplication::processEvents();
                                QVariantList const gridMenuItems = grpMenuObj->property("menuItems").toList();
                                bool foundSwitchToList = false;
                                for (auto const& itemVar : gridMenuItems) {
                                    if (itemVar.toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Switch to List View"))
                                        foundSwitchToList = true;
                                }
                                check(foundSwitchToList, "RAV-43: folder context menu offers 'Switch to List View' in grid mode");
                                QMetaObject::invokeMethod(grpMenuObj, "close");
                                QCoreApplication::processEvents();
                            }

                            // 9. Tile context menu (A9 regression): pinned grid tile gets "Unpin tab" + "Remove from group"
                            QObject* tabMenuObj = curSidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu"));
                            if (tabMenuObj) {
                                QVariantMap tileInfo;
                                tileInfo.insert(QStringLiteral("tabId"), bt0);
                                tileInfo.insert(QStringLiteral("isStack"), false);
                                tileInfo.insert(QStringLiteral("stackId"), QString());
                                tileInfo.insert(QStringLiteral("isPinned"), true);
                                tileInfo.insert(QStringLiteral("isMuted"), false);
                                tileInfo.insert(QStringLiteral("isLoaded"), true);
                                tileInfo.insert(QStringLiteral("isActive"), true);
                                tileInfo.insert(QStringLiteral("agentTakenOver"), false);
                                tileInfo.insert(QStringLiteral("lifecycleState"), QStringLiteral("active"));
                                tileInfo.insert(QStringLiteral("groupId"), bankGid);
                                tileInfo.insert(QStringLiteral("url"), QStringLiteral("https://bank.example/a"));
                                QMetaObject::invokeMethod(curSidebarList, "openTabContextMenuFor",
                                    Q_ARG(QVariant, tileInfo), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0),
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tItems[0]))));
                                QCoreApplication::processEvents();
                                QVariantList const tileMenuItems = tabMenuObj->property("menuItems").toList();
                                bool hasUnpin = false;
                                bool hasRemoveFromGroup = false;
                                for (auto const& itemVar : tileMenuItems) {
                                    QString const lbl = itemVar.toMap().value(QStringLiteral("label")).toString();
                                    if (lbl == QStringLiteral("Unpin tab"))
                                        hasUnpin = true;
                                    if (lbl == QStringLiteral("Remove from group"))
                                        hasRemoveFromGroup = true;
                                }
                                check(hasUnpin && hasRemoveFromGroup,
                                    "RAV-43 A9 regression: pinned grid tile context menu includes 'Unpin tab' and 'Remove from group'");
                                QMetaObject::invokeMethod(tabMenuObj, "close");
                                QCoreApplication::processEvents();
                            }

                            // 10. Collapsed modes ("active", "active-and-loaded", "none")
                            tabMgr->setGroupExpanded(bankGid, false);
                            QCoreApplication::processEvents();
                            auto* collapsedGrid = getGridItem(bankGid);
                            check(collapsedGrid != nullptr
                                    && collapsedGrid->property("isPeek").toBool()
                                    && collapsedGrid->property("count").toInt() == 1,
                                "RAV-43: collapsed grid ('active') shows 1 peek tile");

                            ravelCfg->loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active-and-loaded\"\n"));
                            QCoreApplication::processEvents();
                            collapsedGrid = getGridItem(bankGid);
                            check(collapsedGrid != nullptr
                                    && collapsedGrid->property("isPeek").toBool()
                                    && collapsedGrid->property("count").toInt() == 3,
                                "RAV-43: collapsed grid ('active-and-loaded') shows 3 loaded peek tiles");

                            ravelCfg->loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"none\"\n"));
                            QCoreApplication::processEvents();
                            collapsedGrid = getGridItem(bankGid);
                            check(collapsedGrid == nullptr,
                                "RAV-43: collapsed grid ('none') removes tileGrid delegate cleanly");

                            ravelCfg->loadFromTomlStrings(QStringLiteral("[tabs]\ncollapsed_group_shows = \"active\"\n"));
                            tabMgr->setGroupExpanded(bankGid, true);
                            QCoreApplication::processEvents();
                        }
                    }

                    // 6. Reduced motion: height snaps to targetHeight in the same event-loop turn (no animation)
                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"reduced\"\n"));
                    QCoreApplication::processEvents();
                    QMetaObject::invokeMethod(curSidebarList, "toggleGroupViewMode", Q_ARG(QVariant, bankGid));
                    QCoreApplication::processEvents();
                    QMetaObject::invokeMethod(curSidebarList, "toggleGroupViewMode", Q_ARG(QVariant, bankGid));
                    QCoreApplication::processEvents();
                    QMetaObject::invokeMethod(curTabList, "forceLayout");
                    QCoreApplication::processEvents();
                    auto* rmGrid = getGridItem(bankGid);
                    check(rmGrid != nullptr
                            && !rmGrid->property("_morphing").toBool()
                            && std::abs(rmGrid->height() - rmGrid->property("targetHeight").toReal()) < 0.5,
                        "RAV-43: reduced motion snaps grid height to targetHeight immediately without morph animation");

                    // 7. Header view toggle button: iconName == "list" in grid mode; clicking returns to list without changing isExpanded
                    auto* curGrpRowForToggle = getGroupItem(bankGid);
                    auto* toggleBtn = curGrpRowForToggle
                        ? curGrpRowForToggle->findChild<QQuickItem*>(QStringLiteral("groupViewToggle_") + bankGid)
                        : nullptr;
                    bool const wasExpanded = tabMgr->groupById(bankGid)->isExpanded;
                    check(toggleBtn != nullptr && toggleBtn->property("iconName").toString() == QStringLiteral("list"),
                        "RAV-43: groupViewToggle_<gid> exists with iconName=='list' in grid mode");
                    if (toggleBtn) {
                        QMetaObject::invokeMethod(toggleBtn, "clicked");
                        QCoreApplication::processEvents();
                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                        QCoreApplication::processEvents();
                        auto* returnedTabRow = getTabItem(bt0);
                        check(tabMgr->groupViewMode(bankGid) == QStringLiteral("list")
                                && tabMgr->groupById(bankGid)->isExpanded == wasExpanded
                                && returnedTabRow != nullptr
                                && returnedTabRow->findChild<QQuickItem*>(QStringLiteral("tabRowMouse_%1").arg(bt0)) != nullptr,
                            "RAV-43: clicking header view toggle returns folder to List View without changing isExpanded");
                    }

                    // 11–15. Hover card alignment, sideways retarget guard, DnD reorder (move diff) & drop into grid folder
                    {
                        ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[tabs]\ncollapsed_group_shows = \"active\"\n"));
                        QCoreApplication::processEvents();
                        QMetaObject::invokeMethod(curSidebarList, "toggleGroupViewMode", Q_ARG(QVariant, bankGid));
                        waitUntilRav43([&]() {
                            auto* g = getGridItem(bankGid);
                            return g != nullptr && !g->property("_morphing").toBool()
                                && std::abs(g->height() - g->property("targetHeight").toReal()) < 0.5;
                        }, 700);
                        QMetaObject::invokeMethod(curTabList, "forceLayout");
                        QCoreApplication::processEvents();

                        auto* quickWin = qobject_cast<QQuickWindow*>(root);
                        auto* curSidebar = root->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                        auto* tabHoverCard = root->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                        auto* dropGap = curSidebarList->findChild<QQuickItem*>(QStringLiteral("folderDropGapIndicator"));
                        auto* lm = qobject_cast<Ravel::SidebarListModel*>(
                            curSidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));

                        auto* tile0 = getTabItem(bt0);
                        auto* tile1 = getTabItem(bt1);
                        auto* tile2 = getTabItem(bt2);
                        auto* tile3 = getTabItem(bt3);
                        int const gridRowIdx = lm ? lm->rowIndexForTab(bt0) : -1;

                        // 11. Hover card alignment on tile0 (<= 1.0 px vertical, tucked against sidebar edge + popoutGap)
                        if (quickWin && curSidebar && tabHoverCard && tile0 && tile1 && tile2 && tile3 && gridRowIdx >= 0) {
                            QPointF const t0Scene = tile0->mapToScene(QPointF(tile0->width() * 0.5, tile0->height() * 0.5));
                            {
                                QMouseEvent ev0(QEvent::MouseMove, t0Scene, t0Scene, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(quickWin, &ev0);
                            }
                            tile0->setProperty("forceHoverForTesting", true);
                            QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                Q_ARG(QVariant, gridRowIdx),
                                Q_ARG(QVariant, true));
                            waitUntilRav43([&]() {
                                return tabHoverCard->property("visible").toBool()
                                    && tabHoverCard->property("tabId").toInt() == bt0;
                            }, 800);

                            qreal const cardCenterY = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                            qreal const cardX = tabHoverCard->property("x").toDouble();
                            qreal const sidebarRightEdge = curSidebar->mapToScene(QPointF(curSidebar->width(), 0)).x();
                            check(tabHoverCard->property("visible").toBool()
                                    && tabHoverCard->property("tabId").toInt() == bt0
                                    && qAbs(cardCenterY - t0Scene.y()) <= 1.0
                                    && qAbs(cardX - (sidebarRightEdge + 8.0)) <= 1.5,
                                "RAV-43 #11: hover card on tile aligns vertically (<=1px) and sits at sidebar edge + popoutGap");

                            // 12. Same-line sibling sideways guard (holds tile0 for <110ms while moving toward card, retargets after 140ms; line-2 glides y)
                            QPointF const t1Scene = tile1->mapToScene(QPointF(tile1->width() * 0.5, tile1->height() * 0.5));
                            {
                                QMouseEvent ev1(QEvent::MouseMove, t1Scene, t1Scene, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(quickWin, &ev1);
                            }
                            tile0->setProperty("forceHoverForTesting", false);
                            QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                Q_ARG(QVariant, gridRowIdx),
                                Q_ARG(QVariant, false));
                            tile1->setProperty("forceHoverForTesting", true);
                            QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile1))),
                                Q_ARG(QVariant, gridRowIdx),
                                Q_ARG(QVariant, true));
                            waitMsRav43(40);
                            bool const heldAt50ms = (tabHoverCard->property("tabId").toInt() == bt0);
                            bool const retargetedAfter140ms = waitUntilRav43([&]() {
                                return tabHoverCard->property("tabId").toInt() == bt1;
                            }, 400);

                            // Hover tile on line 2 (tile3): card glides y to line 2
                            qreal const yLine1 = tabHoverCard->property("y").toDouble();
                            tile1->setProperty("forceHoverForTesting", false);
                            QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile1))),
                                Q_ARG(QVariant, gridRowIdx),
                                Q_ARG(QVariant, false));
                            tile3->setProperty("forceHoverForTesting", true);
                            QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile3))),
                                Q_ARG(QVariant, gridRowIdx),
                                Q_ARG(QVariant, true));
                            qreal const t3CenterY = tile3->mapToScene(QPointF(0, tile3->height() * 0.5)).y();
                            waitUntilRav43([&]() {
                                return tabHoverCard->property("tabId").toInt() == bt3
                                    && qAbs(tabHoverCard->property("titleCenterYInOverlay").toDouble() - t3CenterY) <= 1.5;
                            }, 500);
                            qreal const yLine2 = tabHoverCard->property("y").toDouble();
                            qreal const cardCenterYLine2 = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                            check(heldAt50ms && retargetedAfter140ms
                                    && tabHoverCard->property("tabId").toInt() == bt3
                                    && yLine2 > yLine1 + 20.0
                                    && qAbs(cardCenterYLine2 - t3CenterY) <= 1.5,
                                "RAV-43 #12: sideways retarget guard holds tile0 during transit (<110ms), retargets after dwell, and glides y across lines");

                            tile3->setProperty("forceHoverForTesting", false);
                            QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile3))),
                                Q_ARG(QVariant, gridRowIdx),
                                Q_ARG(QVariant, false));
                            QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
                            QCoreApplication::processEvents();

                            // 12b. Leave-before-110ms sideways-retarget regression: leaving tile0 (entering "grace"),
                            // crossing tile1 toward the card (<110ms), then leaving tile1 without entering the card
                            // must NEVER leave TabHoverPopover stranded open in "grace".
                            {
                                QMouseEvent evReset0(QEvent::MouseMove, t0Scene, t0Scene, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(quickWin, &evReset0);
                                tile0->setProperty("forceHoverForTesting", true);
                                QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                    Q_ARG(QVariant, gridRowIdx),
                                    Q_ARG(QVariant, true));
                                bool const reopened0 = waitUntilRav43([&]() {
                                    return tabHoverCard->property("visible").toBool()
                                        && tabHoverCard->property("tabId").toInt() == bt0
                                        && tabHoverCard->property("stateName").toString() == QStringLiteral("open");
                                }, 800);

                                // Leave tile0 (enters "grace"), move sideways toward card onto tile1 (<110ms), then leave tile1 away from card.
                                QMouseEvent evToward1(QEvent::MouseMove, t1Scene, t1Scene, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(quickWin, &evToward1);
                                tile0->setProperty("forceHoverForTesting", false);
                                QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                                    Q_ARG(QVariant, gridRowIdx),
                                    Q_ARG(QVariant, false));
                                tile1->setProperty("forceHoverForTesting", true);
                                QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile1))),
                                    Q_ARG(QVariant, gridRowIdx),
                                    Q_ARG(QVariant, true));
                                waitMsRav43(35);
                                QMouseEvent evAway(QEvent::MouseMove, QPointF(6.0, 6.0), QPointF(6.0, 6.0), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                                QCoreApplication::sendEvent(quickWin, &evAway);
                                tile1->setProperty("forceHoverForTesting", false);
                                QMetaObject::invokeMethod(curSidebarList, "setTileHovered",
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile1))),
                                    Q_ARG(QVariant, gridRowIdx),
                                    Q_ARG(QVariant, false));

                                bool const closedCleanly = waitUntilRav43([&]() {
                                    return !tabHoverCard->property("visible").toBool()
                                        && tabHoverCard->property("stateName").toString() == QStringLiteral("idle");
                                }, 600);
                                check(reopened0 && closedCleanly,
                                    "RAV-43 #12b: leaving transient sideways-retarget tile before 110ms dismisses hover card cleanly after grace delay (never stuck in 'grace')");
                            }

                            // Reactive folderName nit check: renaming the folder updates tile.folderName live
                            tabMgr->renameGroup(bankGid, QStringLiteral("Banking Renamed"));
                            QCoreApplication::processEvents();
                            check(tile0->property("folderName").toString() == QStringLiteral("Banking Renamed"),
                                "RAV-43: renaming grid folder updates FolderTile.folderName reactively");
                            tabMgr->renameGroup(bankGid, QStringLiteral("Banking"));
                            QCoreApplication::processEvents();

                            // 13. DnD reorder inside grid: right 25% of tile2 sets gridReorderRowKey="tab:<bt2>", edge="right",
                            //     folderDropGapIndicator.opacity == 0, and preserves tile1 & tile2 delegate objects (move diff!)
                            QPointer<QQuickItem> keepTile1(tile1);
                            QPointer<QQuickItem> keepTile2(tile2);
                            QPointF const dragStartG = tile0->mapToGlobal(QPointF(tile0->width() * 0.5, tile0->height() * 0.5));
                            QPointF const overTile2RightG = tile2->mapToGlobal(QPointF(tile2->width() * 0.88, tile2->height() * 0.5));
                            QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1),
                                Q_ARG(QVariant, bt0), Q_ARG(QVariant, true), Q_ARG(QVariant, false),
                                Q_ARG(QVariant, QString()), Q_ARG(QVariant, QStringLiteral("Bank")),
                                Q_ARG(QVariant, QString()), Q_ARG(QVariant, dragStartG.x()), Q_ARG(QVariant, dragStartG.y()));
                            QMetaObject::invokeMethod(curSidebar, "updateDragPosition",
                                Q_ARG(QVariant, overTile2RightG.x()), Q_ARG(QVariant, overTile2RightG.y()));
                            QCoreApplication::processEvents();
                            QString const rKey = curSidebarList->property("gridReorderRowKey").toString();
                            QString const rEdge = curSidebarList->property("gridReorderEdge").toString();
                            bool const noListGap = dropGap && dropGap->opacity() < 0.01;
                            QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                Q_ARG(QVariant, overTile2RightG.x()), Q_ARG(QVariant, overTile2RightG.y()));
                            waitMsRav43(180);
                            auto* afterTile1 = getTabItem(bt1);
                            auto* afterTile2 = getTabItem(bt2);
                            check(rKey == QStringLiteral("tab:%1").arg(bt2)
                                    && rEdge == QStringLiteral("right")
                                    && noListGap
                                    && tabMgr->indexOfTab(bt0) > tabMgr->indexOfTab(bt2)
                                    && !keepTile1.isNull() && afterTile1 == keepTile1.data()
                                    && !keepTile2.isNull() && afterTile2 == keepTile2.data(),
                                "RAV-43 #13: DnD reorder inside grid shows right edge bar, suppresses list drop gap, updates order, and keeps tile delegates alive via move diff");

                            // 14. DnD Today tab onto expanded grid folder header body -> joins at slot 0;
                            //     DnD onto collapsed grid folder header (>=24%) + 450ms dwell -> auto-expands!
                            int const todayTab = tabMgr->createTab(QStringLiteral("https://today-drop.example"), false);
                            int const todayTab2 = tabMgr->createTab(QStringLiteral("https://today-dwell.example"), false);
                            QCoreApplication::processEvents();
                            QMetaObject::invokeMethod(curTabList, "forceLayout");
                            QCoreApplication::processEvents();
                            auto* grpHeader = getGroupItem(bankGid);
                            if (grpHeader) {
                                QPointF const hdrBodyG = grpHeader->mapToGlobal(QPointF(grpHeader->width() * 0.5, grpHeader->height() * 0.65));
                                QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1),
                                    Q_ARG(QVariant, todayTab), Q_ARG(QVariant, false), Q_ARG(QVariant, false),
                                    Q_ARG(QVariant, QString()), Q_ARG(QVariant, QStringLiteral("TodayDrop")),
                                    Q_ARG(QVariant, QString()), Q_ARG(QVariant, hdrBodyG.x()), Q_ARG(QVariant, hdrBodyG.y()));
                                QMetaObject::invokeMethod(curSidebar, "finishDrag",
                                    Q_ARG(QVariant, hdrBodyG.x()), Q_ARG(QVariant, hdrBodyG.y()));
                                waitMsRav43(80);
                                auto* gridAfterDrop = getGridItem(bankGid);
                                QVariant firstIdVar;
                                if (gridAfterDrop)
                                    QMetaObject::invokeMethod(gridAfterDrop, "firstTabId", Q_RETURN_ARG(QVariant, firstIdVar));
                                check(tabMgr->tabById(todayTab)->groupId == bankGid
                                        && firstIdVar.toInt() == todayTab,
                                    "RAV-43 #14a: dropping Today tab on expanded grid folder header inserts at slot 0");

                                // Collapsed grid folder dwell auto-expand (450ms)
                                tabMgr->setGroupExpanded(bankGid, false);
                                QCoreApplication::processEvents();
                                QMetaObject::invokeMethod(curTabList, "forceLayout");
                                QCoreApplication::processEvents();
                                grpHeader = getGroupItem(bankGid);
                                QPointF const collapsedHdrG = grpHeader->mapToGlobal(QPointF(grpHeader->width() * 0.5, grpHeader->height() * 0.65));
                                QMetaObject::invokeMethod(curSidebar, "beginDrag",
                                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1),
                                    Q_ARG(QVariant, todayTab2), Q_ARG(QVariant, false), Q_ARG(QVariant, false),
                                    Q_ARG(QVariant, QString()), Q_ARG(QVariant, QStringLiteral("TodayDwell")),
                                    Q_ARG(QVariant, QString()), Q_ARG(QVariant, collapsedHdrG.x()), Q_ARG(QVariant, collapsedHdrG.y()));
                                bool const autoExpanded = waitUntilRav43([&]() {
                                    return tabMgr->groupById(bankGid) && tabMgr->groupById(bankGid)->isExpanded;
                                }, 900);
                                QMetaObject::invokeMethod(curSidebar, "cancelActiveDrag");
                                QCoreApplication::processEvents();
                                check(autoExpanded,
                                    "RAV-43 #14b: dragging onto collapsed grid folder header body auto-expands after 450ms dwell");
                            }
                        }

                        // 15. Toggle back to list cleanly
                        QMetaObject::invokeMethod(curSidebarList, "toggleGroupViewMode", Q_ARG(QVariant, bankGid));
                        waitMsRav43(100);
                        check(tabMgr->groupViewMode(bankGid) == QStringLiteral("list"),
                            "RAV-43 #15: final toggle returns folder cleanly to List View");
                    }

                    // 11. Verify Lucide `list` icon dot-cap rendering at 16px (1x and 2x) under Shape.CurveRenderer (§6)
                    {
                        QQmlComponent listProbeComp(&engine);
                        listProbeComp.setData(
                            "import QtQuick\n"
                            "import Ravel.Shell\n"
                            "Window {\n"
                            "    width: 64; height: 64; visible: true; color: \"transparent\"\n"
                            "    WonderIcon { id: ic; objectName: \"listProbeIcon\"; x: 0; y: 0; name: \"list\"; opticalSize: 16; color: \"#FFFFFF\" }\n"
                            "}\n",
                            QUrl(QStringLiteral("qrc:/rav43_list_probe.qml")));
                        std::unique_ptr<QObject> probeObj(listProbeComp.create());
                        auto* probeWin = qobject_cast<QQuickWindow*>(probeObj.get());
                        auto* probeIcon = probeWin ? probeWin->findChild<QQuickItem*>(QStringLiteral("listProbeIcon")) : nullptr;
                        QCoreApplication::processEvents();
                        bool dots1xOk = false;
                        bool dots2xOk = false;
                        if (probeWin && probeIcon) {
                            auto sampleDots = [&](QSize const& targetSize) -> bool {
                                auto grab = probeIcon->grabToImage(targetSize);
                                if (!grab)
                                    return false;
                                QElapsedTimer gt;
                                gt.start();
                                while (grab->image().isNull() && gt.elapsed() < 1500) {
                                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                                    QThread::msleep(8);
                                }
                                QImage const img = grab->image();
                                if (img.isNull())
                                    return false;
                                // Three dot caps sit at viewBox x=3, y=6/12/18 -> scaled to targetSize (16x16 or 32x32)
                                int const colX = qRound(3.0 * img.width() / 24.0);
                                int hits = 0;
                                for (double vy : { 6.0, 12.0, 18.0 }) {
                                    int const cy = qRound(vy * img.height() / 24.0);
                                    bool foundNear = false;
                                    for (int dx = -1; dx <= 1 && !foundNear; ++dx) {
                                        for (int dy = -1; dy <= 1 && !foundNear; ++dy) {
                                            int const px = qBound(0, colX + dx, img.width() - 1);
                                            int const py = qBound(0, cy + dy, img.height() - 1);
                                            if (qAlpha(img.pixel(px, py)) > 20)
                                                foundNear = true;
                                        }
                                    }
                                    if (foundNear)
                                        ++hits;
                                }
                                return hits == 3;
                            };
                            dots1xOk = sampleDots(QSize(16, 16));
                            dots2xOk = sampleDots(QSize(32, 32));
                            probeWin->close();
                        }
                        check(dots1xOk && dots2xOk,
                            "RAV-43 §6: Lucide `list` icon dot caps render cleanly at both 1x (16px) and 2x (32px)");
                    }

                    // Clean up test workspace & restore config
                    tabMgr->switchWorkspace(prevWsId);
                    tabMgr->deleteWorkspace(tileWsId);
                    ravelCfg->loadFromTomlStrings(
                        QStringLiteral("[motion]\nmode = \"%1\"\n[tabs]\ncollapsed_group_shows = \"%2\"\n")
                            .arg(prevMotionMode, prevCollapsedShows));
                    QCoreApplication::processEvents();
                }

                qInstallMessageHandler(prevRav43Handler);
                check(rav43BindingOrTypeErrors == 0 && warnings.size() == warningsBeforeRav43,
                    "RAV-43 Commit 3: zero QML warnings, zero binding loops, zero TypeErrors");
            }

            // ---- RAV-47 §6.2: Side-by-Side Space Organizer ChromeHost presentation tests ----
            if (!engine.rootObjects().isEmpty()) {
                auto* root = engine.rootObjects().first();
                auto* tabMgr = root->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                int const warningsBeforeRav47 = static_cast<int>(warnings.size());
                static int rav47BindingLoops = 0;
                rav47BindingLoops = 0;
                static QtMessageHandler prevRav47Handler = nullptr;
                prevRav47Handler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (msg.contains(QStringLiteral("Binding loop detected"))
                        || msg.contains(QStringLiteral("TypeError"))) {
                        ++rav47BindingLoops;
                    }
                    if (prevRav47Handler)
                        prevRav47Handler(type, ctx, msg);
                });

                auto waitUntilRav47 = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        if (pred())
                            return true;
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                    return pred();
                };

                auto* curChromeHost = root->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
                auto* curWebCanvas = root->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* curSidebarContainer = root->findChild<QQuickItem*>(QStringLiteral("sidebarContainer"));
                auto* curWebView = tabMgr ? tabMgr->activeWebView() : nullptr;

                check(curChromeHost != nullptr && curWebCanvas != nullptr && curSidebarContainer != nullptr && tabMgr != nullptr,
                    "RAV-47 §6.2: ChromeHost, webCanvasFrame, sidebarContainer exist");

                if (curChromeHost && curWebCanvas && curSidebarContainer && tabMgr) {
                    auto* ravelCfg = Ravel::RavelConfig::instance();
                    QString const prevWsId = tabMgr->activeWorkspaceId();
                    QString const orgWorkWs = tabMgr->createWorkspace(QStringLiteral("OrgWork"));
                    QCoreApplication::processEvents();

                    // 1. Closed baseline regression lock (left/right, collapsed/not collapsed, zero-chrome)
                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n[chrome]\nmode = \"sidebar\"\n[sidebar]\nside = \"left\"\n"));
                    QCoreApplication::processEvents();
                    int const sbW = curChromeHost->property("sidebarWidth").toInt();
                    int const inset = curChromeHost->property("effectiveInset").toInt();
                    double const hostW = curChromeHost->width();
                    bool const closedLeftOk = std::abs(curChromeHost->property("canvasTargetX").toDouble() - sbW) < 0.5
                        && std::abs(curChromeHost->property("canvasTargetWidth").toDouble() - (hostW - sbW - inset)) < 0.5
                        && root->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn")) == nullptr;

                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n[chrome]\nmode = \"sidebar\"\n[sidebar]\nside = \"right\"\n"));
                    QCoreApplication::processEvents();
                    bool const closedRightOk = std::abs(curChromeHost->property("canvasTargetX").toDouble() - inset) < 0.5
                        && std::abs(curChromeHost->property("canvasTargetWidth").toDouble() - (hostW - sbW - inset)) < 0.5;

                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n[chrome]\nmode = \"none\"\n"));
                    QCoreApplication::processEvents();
                    bool const closedZeroOk = std::abs(curChromeHost->property("canvasTargetX").toDouble()) < 0.5
                        && std::abs(curChromeHost->property("canvasTargetWidth").toDouble() - hostW) < 0.5;

                    check(closedLeftOk && closedRightOk && closedZeroOk,
                        "RAV-47 §6.2 #1: closed organizer preserves exact pre-RAV-47 canvasTargetX/Width across left, right, and Zero-Chrome");

                    // 2 & 3. Open animation (full motion): left & right canvas geometry, constant sidebarContainer.x, viewportLocked & single resize
                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[chrome]\nmode = \"sidebar\"\n[sidebar]\nside = \"left\"\n"));
                    QCoreApplication::processEvents();
                    int const orgW = 248; // Theme.organizerWidth at default density
                    double const sbXBefore = curSidebarContainer->x();

                    int viewportLockReleases = 0;
                    bool sawWebViewViewportLocked = false;
                    QMetaObject::Connection wvConn;
                    if (curWebView) {
                        wvConn = QObject::connect(curWebView, &Ravel::RavelWebViewItem::viewportLockedChanged, &app, [&]() {
                            if (curWebView->viewportLocked())
                                sawWebViewViewportLocked = true;
                            else
                                ++viewportLockReleases;
                        });
                    }

                    QMetaObject::invokeMethod(curChromeHost, "openOrganizer");
                    bool sawViewportLocked = curWebCanvas->property("viewportLocked").toBool();
                    if (curWebView && curWebView->viewportLocked())
                        sawWebViewViewportLocked = true;
                    bool sbXConstant = true;
                    for (int frame = 0; frame < 5; ++frame) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (curWebCanvas->property("viewportLocked").toBool())
                            sawViewportLocked = true;
                        if (curWebView && curWebView->viewportLocked())
                            sawWebViewViewportLocked = true;
                        if (std::abs(curSidebarContainer->x() - sbXBefore) > 0.5)
                            sbXConstant = false;
                        QThread::msleep(35);
                    }
                    bool const openSettled = waitUntilRav47([&]() {
                        return !curChromeHost->property("organizerAnimating").toBool()
                            && !curChromeHost->property("canvasAnimating").toBool();
                    }, 1200);
                    if (wvConn)
                        QObject::disconnect(wvConn);

                    double const openLeftX = curChromeHost->property("canvasTargetX").toDouble();
                    double const openLeftW = curChromeHost->property("canvasTargetWidth").toDouble();
                    bool const leftOpenGeomOk = std::abs(openLeftX - (sbW + orgW)) < 0.5
                        && std::abs(openLeftW - (hostW - sbW - orgW - inset)) < 0.5;

                    check(openSettled && leftOpenGeomOk && sbXConstant,
                        "RAV-47 §6.2 #2a: left organizer open grows canvasTargetX by organizerWidth and keeps sidebarContainer.x constant");
                    check(sawViewportLocked && sawWebViewViewportLocked
                            && !curWebCanvas->property("viewportLocked").toBool()
                            && (!curWebView || !curWebView->viewportLocked())
                            && viewportLockReleases == 1,
                        "RAV-47 §6.2 #3: webCanvas/webView viewportLocked during open animation and releases exactly once on settle");

                    // 4. Overlay policy: qt-dmabuf steady-state overlayCovered == false; wayland-dmabuf picker popover -> true -> false
                    auto* orgCol = root->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn"));
                    bool overlayOk = false;
                    if (curWebView && orgCol) {
                        // RAV-58 bug 4: each step used to be read after a single processEvents(),
                        // which a slow machine can answer before the popup's open/close and the
                        // bindings behind overlayCovered have run. Wait (bounded) for the expected
                        // state, then require it to hold for a further 150 ms, so a state that only
                        // flickers by still fails.
                        auto settlesTo = [&](bool covered) {
                            if (!waitUntilRav47([&]() { return curWebView->overlayCovered() == covered; }, 3000))
                                return false;
                            QElapsedTimer hold;
                            hold.start();
                            while (hold.elapsed() < 150) {
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                                if (curWebView->overlayCovered() != covered)
                                    return false;
                                QThread::msleep(8);
                            }
                            return true;
                        };
                        curWebView->setUsesWaylandSubsurfaceForTesting(false);
                        curWebView->setPresentationModeForTesting(QStringLiteral("qt-dmabuf"));
                        bool const steadyFalse = settlesTo(false);

                        curWebView->setUsesWaylandSubsurfaceForTesting(true);
                        curWebView->setPresentationModeForTesting(QStringLiteral("wayland-dmabuf"));
                        bool const steadyWaylandFalse = settlesTo(false);
                        QMetaObject::invokeMethod(orgCol, "openSpacePicker");
                        bool const pickerTrue = settlesTo(true);
                        QMetaObject::invokeMethod(orgCol, "closePopovers");
                        bool const pickerClosedFalse = settlesTo(false);
                        if (!(steadyFalse && steadyWaylandFalse && pickerTrue && pickerClosedFalse)) {
                            std::cerr << "RAV-47 §6.2 #4 detail: steadyFalse=" << steadyFalse
                                      << " steadyWaylandFalse=" << steadyWaylandFalse
                                      << " pickerTrue=" << pickerTrue
                                      << " pickerClosedFalse=" << pickerClosedFalse << '\n';
                        }
                        overlayOk = steadyFalse && steadyWaylandFalse && pickerTrue && pickerClosedFalse;
                        curWebView->setUsesWaylandSubsurfaceForTesting(false);
                        curWebView->setPresentationModeForTesting(QStringLiteral("qt-dmabuf"));
                        QCoreApplication::processEvents();
                    }
                    check(overlayOk,
                        "RAV-47 §6.2 #4: qt-dmabuf organizer steady-state keeps overlayCovered=false; wayland-dmabuf picker toggles overlayCovered cleanly");

                    // Right-side organizer geometry check
                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"off\"\n[chrome]\nmode = \"sidebar\"\n[sidebar]\nside = \"right\"\n"));
                    QCoreApplication::processEvents();
                    bool const rightOpenGeomOk = std::abs(curChromeHost->property("canvasTargetX").toDouble() - inset) < 0.5
                        && std::abs(curChromeHost->property("canvasTargetWidth").toDouble() - (hostW - sbW - orgW - inset)) < 0.5;
                    check(rightOpenGeomOk,
                        "RAV-47 §6.2 #2b: right-side organizer keeps canvasTargetX==inset and reduces width by organizerWidth");

                    // 5. Reduced motion: close & reopen settle in the same event-loop turn with no running animations
                    auto* orgLoaderObj = root->findChild<QObject*>(QStringLiteral("organizerLoader"));
                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"reduced\"\n[chrome]\nmode = \"sidebar\"\n[sidebar]\nside = \"left\"\n"));
                    QCoreApplication::processEvents();
                    QMetaObject::invokeMethod(curChromeHost, "closeOrganizer", Q_ARG(QVariant, false));
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    bool const reducedCloseOk = !curChromeHost->property("organizerOpen").toBool()
                        && !curChromeHost->property("organizerAnimating").toBool()
                        && (!orgLoaderObj || orgLoaderObj->property("item").value<QObject*>() == nullptr)
                        && root->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn")) == nullptr;
                    QMetaObject::invokeMethod(curChromeHost, "openOrganizer");
                    QCoreApplication::processEvents();
                    bool const reducedOpenOk = curChromeHost->property("organizerOpen").toBool()
                        && !curChromeHost->property("organizerAnimating").toBool()
                        && root->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn")) != nullptr;
                    QMetaObject::invokeMethod(curChromeHost, "closeOrganizer", Q_ARG(QVariant, true));
                    QCoreApplication::processEvents();
                    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                    check(reducedCloseOk && reducedOpenOk,
                        "RAV-47 §6.2 #5: reduced motion open/close settle synchronously in the same event-loop turn");

                    tabMgr->switchWorkspace(prevWsId);
                    tabMgr->deleteWorkspace(orgWorkWs);
                    ravelCfg->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[chrome]\nmode = \"sidebar\"\n[sidebar]\nside = \"left\"\n"));
                    QCoreApplication::processEvents();
                }

                qInstallMessageHandler(prevRav47Handler);
                check(rav47BindingLoops == 0 && warnings.size() == warningsBeforeRav47,
                    "RAV-47 §6.2: zero QML warnings and zero binding loops across Space Organizer presentation tests");
            }
        }
    }

    test_shell_handoff_and_peek_geometry_store();
}

void test_resize_coalescer_and_uv_anchoring()
{
    // 1. 1-in-flight resize coalescing: rapid burst of 20 size updates sends size #1 immediately,
    //    coalesces #2..#19, and dispatches #20 the instant frame #1 arrives.
    {
        Ravel::ViewportResizeCoalescer coalescer;
        coalescer.setInitialViewport(QSize(1280, 800), 1.0);

        int dispatchCount = 0;
        QSize lastDispatched;

        for (int i = 1; i <= 20; ++i) {
            auto req = coalescer.requestResize(QSize(1280 + i, 800), 1.0);
            if (req.has_value()) {
                ++dispatchCount;
                lastDispatched = req->pixelSize;
            }
        }
        check(dispatchCount == 1
                && lastDispatched == QSize(1281, 800)
                && coalescer.isInFlight()
                && coalescer.hasPending()
                && coalescer.pendingSize() == QSize(1300, 800),
            "ViewportResizeCoalescer sends #1 immediately and coalesces #2..#20 into single pending latest size");

        auto flushed = coalescer.onFrameReady();
        check(flushed.has_value() && flushed->pixelSize == QSize(1300, 800) && coalescer.isInFlight() && !coalescer.hasPending(),
            "ViewportResizeCoalescer dispatches final size #20 immediately when frame #1 arrives");

        auto afterFinal = coalescer.onFrameReady();
        check(!afterFinal.has_value() && !coalescer.isInFlight() && !coalescer.hasPending(),
            "ViewportResizeCoalescer settles idle after final frame returns");

        // Polish 2: stale unrelated video/animation frame at old size must NOT flush premature IPC
        {
            Ravel::ViewportResizeCoalescer matchCoalescer;
            matchCoalescer.setInitialViewport(QSize(1200, 800), 1.0);
            auto first = matchCoalescer.requestResize(QSize(1281, 800), 1.0);
            auto second = matchCoalescer.requestResize(QSize(1300, 800), 1.0);
            check(first.has_value() && !second.has_value() && matchCoalescer.isInFlight() && matchCoalescer.hasPending(),
                "Polish 2: coalescer tracks 1281x800 in-flight with 1300x800 pending");

            auto stale = matchCoalescer.onFrameReady(QSize(1200, 800));
            check(!stale.has_value() && matchCoalescer.isInFlight() && matchCoalescer.hasPending(),
                "Polish 2: stale frame at old size 1200x800 does not clear in-flight or flush premature IPC");

            auto matchedWithDprTolerance = matchCoalescer.onFrameReady(QSize(1282, 800));
            check(matchedWithDprTolerance.has_value()
                    && matchedWithDprTolerance->pixelSize == QSize(1300, 800),
                "Polish 2: frame matching in-flight size within +/-2px DPR tolerance flushes pending resize immediately");
        }

        // Watchdog timeout recovers cleanly if Ladybird coalesces/drops a frame
        auto reqA = coalescer.requestResize(QSize(1400, 900), 1.0);
        auto reqB = coalescer.requestResize(QSize(1450, 920), 1.0);
        check(reqA.has_value() && !reqB.has_value() && coalescer.hasPending(),
            "ViewportResizeCoalescer queues second resize while first is in flight");
        auto recovered = coalescer.onWatchdogTimeout();
        check(recovered.has_value() && recovered->pixelSize == QSize(1450, 920),
            "ViewportResizeCoalescer watchdog flushes pending resize if frame callback never arrives");
        (void)coalescer.onFrameReady();

        // Viewport lock (resize-once animation policy) defers resizes until unlock, while forceImmediate bypasses lock
        (void)coalescer.setLocked(true);
        auto deferred = coalescer.requestResize(QSize(1100, 920), 1.0);
        check(!deferred.has_value() && coalescer.hasPending(),
            "ViewportResizeCoalescer defers resize while viewportLocked is true");
        auto unlocked = coalescer.setLocked(false);
        check(unlocked.has_value() && unlocked->pixelSize == QSize(1100, 920),
            "ViewportResizeCoalescer flushes deferred resize immediately on unlock");
        (void)coalescer.onFrameReady();

        (void)coalescer.setLocked(true);
        auto forced = coalescer.requestResize(QSize(1268, 920), 1.0, /*forceImmediate=*/true);
        check(forced.has_value() && forced->pixelSize == QSize(1268, 920),
            "ViewportResizeCoalescer forceImmediate dispatches collapse-start resize while locked");
    }

    // 2. 1:1 top-left UV anchoring math (steady state, growing, shrinking, padded dma-buf)
    {
        // Steady state: itemSize == contentSize == 1000x700
        auto const sMid = Ravel::compute_anchored_uv(500.0f, 350.0f, 1000.0f, 700.0f);
        check(sMid.in_content && std::abs(sMid.u - 0.5f) < 0.0001f && std::abs(sMid.v - 0.5f) < 0.0001f,
            "compute_anchored_uv maps steady-state center to (0.5, 0.5)");

        // Growing (item 1200x800 > content 1000x700): top-left maps 1:1 with zero stretch; exposed edges return in_content=false
        auto const gInside = Ravel::compute_anchored_uv(500.0f, 350.0f, 1000.0f, 700.0f);
        auto const gRightEdge = Ravel::compute_anchored_uv(1100.0f, 350.0f, 1000.0f, 700.0f);
        auto const gBottomEdge = Ravel::compute_anchored_uv(500.0f, 750.0f, 1000.0f, 700.0f);
        check(gInside.in_content && std::abs(gInside.u - 0.5f) < 0.0001f && std::abs(gInside.v - 0.5f) < 0.0001f
                && !gRightEdge.in_content && !gBottomEdge.in_content,
            "compute_anchored_uv anchors growing canvas 1:1 from top-left and fills newly exposed edges");

        // Shrinking (item 800x600 < content 1000x700): maps 1:1 (cropping right/bottom with zero squishing!)
        auto const shCorner = Ravel::compute_anchored_uv(800.0f, 600.0f, 1000.0f, 700.0f);
        check(shCorner.in_content
                && std::abs(shCorner.u - 0.8f) < 0.0001f
                && std::abs(shCorner.v - (600.0f / 700.0f)) < 0.0001f,
            "compute_anchored_uv crops shrinking canvas 1:1 from top-left without stretching");

        // Padded dma-buf uvRect (frame 960x640 inside 1280x800 buffer)
        QRectF const paddedUv(0.0, 0.0, 0.75, 0.8);
        auto const padEnd = Ravel::compute_anchored_uv(960.0f, 640.0f, 960.0f, 640.0f, paddedUv);
        check(padEnd.in_content && std::abs(padEnd.u - 0.75f) < 0.0001f && std::abs(padEnd.v - 0.8f) < 0.0001f,
            "compute_anchored_uv respects padded dma-buf uvRect bounds cleanly");
    }

    // 3. M2: Premultiplied Porter-Duff compositing math in frosted_backdrop.frag (zero double-premultiplication!)
    {
        auto const opaqueWhite = Ravel::PremulRgba { 1.0f, 1.0f, 1.0f, 1.0f };
        auto const lightTint = Ravel::premultiply_color(QColor(255, 255, 255, 214)); // alpha ~0.839
        auto const noTint = Ravel::premultiply_color(QColor(0, 0, 0, 0));
        auto const lightOut = Ravel::compose_frosted_backdrop_premul(opaqueWhite, lightTint, noTint, noTint, 0.0f);
        check(std::abs(lightOut.r - 1.0f) < 0.002f
                && std::abs(lightOut.g - 1.0f) < 0.002f
                && std::abs(lightOut.b - 1.0f) < 0.002f
                && std::abs(lightOut.a - 1.0f) < 0.002f,
            "M2: frosted_backdrop premultiplied light mode preserves pure white with zero 16% darkening");

        // Off-canvas edge (acc.a == 0) resolves cleanly to straight lightTint RGB, not darkened premul RGB
        auto const offCanvasLight = Ravel::compose_frosted_backdrop_premul(
            Ravel::PremulRgba { 0.0f, 0.0f, 0.0f, 0.0f }, lightTint, noTint, noTint, 0.0f);
        check(std::abs(offCanvasLight.r - 1.0f) < 0.002f && std::abs(offCanvasLight.a - 1.0f) < 0.002f,
            "M2: frosted_backdrop off-canvas edge unpremultiplies tintColor without dark fringe");

        // Dark mode Space tint (alpha 0.08) applies full 8% accent blend, not 0.08^2 = 0.64%
        auto const opaqueBlack = Ravel::PremulRgba { 0.0f, 0.0f, 0.0f, 1.0f };
        auto const darkTint = Ravel::premultiply_color(QColor(0x26, 0x26, 0x27, 214));
        auto const wsBlue = Ravel::premultiply_color(QColor(0x7A, 0xA2, 0xF7, 20)); // alpha ~0.0784
        auto const darkUntinted = Ravel::compose_frosted_backdrop_premul(opaqueBlack, darkTint, noTint, noTint, 0.0f);
        auto const darkTinted = Ravel::compose_frosted_backdrop_premul(opaqueBlack, darkTint, wsBlue, noTint, 0.0f);
        float const blueDelta = darkTinted.b - darkUntinted.b;
        check(blueDelta > 0.055f && blueDelta < 0.085f,
            "M2: frosted_backdrop applies full ~8% premultiplied Space tint without double-premultiplication");

        // Light hairline rim (white alpha 0.12) brightens the rim edge instead of darkening it
        auto const rimWhite = Ravel::premultiply_color(QColor(255, 255, 255, 31)); // alpha ~0.1216
        auto const darkRim = Ravel::compose_frosted_backdrop_premul(opaqueBlack, darkTint, noTint, rimWhite, 1.0f);
        check((darkRim.r - darkUntinted.r) > 0.09f && (darkRim.g - darkUntinted.g) > 0.09f,
            "M2: frosted_backdrop light hairline rim composites brighter than dark card interior");
    }
}

void test_shell_handoff_and_peek_geometry_store()
{
    // 1. ShellHandoff strict URL validation & request parsing (HTTP(S)/domain/search allowed; unsafe schemes & >8 KiB rejected)
    {
        QString norm;
        QString err;
        check(Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("https://example.com/path?a=1"), norm, &err)
                && norm == QStringLiteral("https://example.com/path?a=1"),
            "RAV-31: ShellHandoff accepts https:// URL");
        check(Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("http://127.0.0.1:8080/peek"), norm, &err)
                && norm == QStringLiteral("http://127.0.0.1:8080/peek"),
            "RAV-31: ShellHandoff accepts http:// loopback URL");
        check(Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("localhost:8080/api"), norm, &err)
                && norm == QStringLiteral("http://localhost:8080/api"),
            "RAV-31: ShellHandoff normalizes localhost:port cleanly");
        check(Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("example.com"), norm, &err)
                && norm == QStringLiteral("https://example.com/"),
            "RAV-31: ShellHandoff normalizes bare domain to https://");
        check(Ravel::ShellHandoff::validateHandoffUrl(QStringLiteral("ravel linux browser"), norm, &err)
                && norm.startsWith(QStringLiteral("https://")),
            "RAV-31: ShellHandoff normalizes plain search phrase to safe https:// search URL");
        check(Ravel::ShellHandoff::validateHandoffUrl(QString(), norm, &err) && norm.isEmpty(),
            "RAV-31: ShellHandoff allows empty URL for empty focused Peek");

        for (char const* unsafe : {
                 "javascript:alert(1)",
                 "JaVaScRiPt:alert(1)",
                 "file:///etc/passwd",
                 "/etc/passwd",
                 "data:text/html,<script>alert(1)</script>",
                 "vbscript:msgbox(1)",
                 "blob:https://example.com/1234",
                 "about:blank",
                 "ftp://example.com/file",
                 "https://example.com/\r\nInjected: 1",
             }) {
            QString rejectedNorm;
            QString rejectedErr;
            bool const accepted = Ravel::ShellHandoff::validateHandoffUrl(QString::fromLatin1(unsafe), rejectedNorm, &rejectedErr);
            check(!accepted && !rejectedErr.isEmpty(),
                "RAV-31: ShellHandoff rejects unsafe URL scheme / local path / control chars");
        }

        // Oversized (> 160 KiB) payload rejection; a 120 KiB link (under Linux's 128 KiB
        // single-argument limit) parses.
        QByteArray const hugePayload = QByteArrayLiteral("{\"action\":\"peek\",\"url\":\"https://example.com/")
            + QByteArray(170 * 1024, 'a')
            + QByteArrayLiteral("\"}");
        Ravel::ShellHandoff::ParsedRequest parsed;
        QString parseErr;
        check(!Ravel::ShellHandoff::parseRequestLine(hugePayload, parsed, &parseErr),
            "RAV-31: ShellHandoff rejects payloads larger than 160 KiB");
        {
            QByteArray const longPayload = QByteArrayLiteral("{\"action\":\"open\",\"url\":\"https://example.com/?q=")
                + QByteArray(120 * 1024, 'a') + QByteArrayLiteral("\"}");
            Ravel::ShellHandoff::ParsedRequest longParsed;
            QString longErr;
            check(Ravel::ShellHandoff::parseRequestLine(longPayload, longParsed, &longErr)
                    && longParsed.normalizedUrl.size() > 120 * 1024,
                "RAV-57 M3: ShellHandoff accepts a 120 KiB link (any single command-line argument fits)");
        }
        check(!Ravel::ShellHandoff::parseRequestLine(QByteArrayLiteral("{\"action\":\"exec\",\"url\":\"https://example.com\"}"), parsed, &parseErr),
            "RAV-31: ShellHandoff rejects unknown action");
        check(!Ravel::ShellHandoff::parseRequestLine(QByteArrayLiteral("not json"), parsed, &parseErr),
            "RAV-31: ShellHandoff rejects malformed JSON");
        check(Ravel::ShellHandoff::parseRequestLine(QByteArrayLiteral("{\"action\":\"raise\",\"url\":\"\"}"), parsed, &parseErr)
                && parsed.action == QStringLiteral("raise") && parsed.normalizedUrl.isEmpty(),
            "RAV-56: ShellHandoff accepts `raise` with no URL (a second plain launch)");
        check(!Ravel::ShellHandoff::parseRequestLine(QByteArrayLiteral("{\"action\":\"raise\",\"url\":\"https://example.com\"}"), parsed, &parseErr),
            "RAV-56: ShellHandoff rejects `raise` with a URL");
    }

    // 2. Live Unix socket round-trip, 0700/0600 perms, live-peer protection, stale-socket recovery, and non-socket safety
    {
        // Use a short temp dir template so the Unix socket path always stays well under sockaddr_un::sun_path (108 bytes).
        QTemporaryDir tempDir(QStringLiteral("/tmp/rav-ipc-XXXXXX"));
        check(tempDir.isValid(), "RAV-31: created isolated temp dir for ShellHandoff tests");
        QString const sockPath = tempDir.filePath(QStringLiteral("ravel/shell-handoff.sock"));

        Ravel::ShellHandoff server;
        QString listenErr;
        bool alreadyRunning = false;
        bool const started = server.startListening(sockPath, &listenErr, &alreadyRunning);
        check(started && server.isListening() && !alreadyRunning,
            "RAV-31: ShellHandoff binds isolated Unix socket cleanly");

        struct stat dirSt {};
        struct stat sockSt {};
        QByteArray const dirUtf8 = QFile::encodeName(QFileInfo(sockPath).absolutePath());
        QByteArray const sockUtf8 = QFile::encodeName(sockPath);
        check(::lstat(dirUtf8.constData(), &dirSt) == 0 && (dirSt.st_mode & 0777) == 0700,
            "RAV-31: ShellHandoff enforces 0700 permissions on parent socket directory");
        check(::lstat(sockUtf8.constData(), &sockSt) == 0 && S_ISSOCK(sockSt.st_mode) && (sockSt.st_mode & 0777) == 0600,
            "RAV-31: ShellHandoff enforces 0600 permissions on Unix socket file");

        // Live-peer protection: a second server MUST detect alreadyRunning and NEVER unlink/overwrite live socket!
        {
            Ravel::ShellHandoff rival;
            QString rivalErr;
            bool rivalSawRunning = false;
            bool const rivalStarted = rival.startListening(sockPath, &rivalErr, &rivalSawRunning);
            check(!rivalStarted && rivalSawRunning && !rival.isListening(),
                "RAV-31: ShellHandoff detects live running peer and refuses to unlink or steal its socket");
        }

        // Round-trip valid + rejected requests over live socket using worker thread while main loop services QSocketNotifier
        QVector<QPair<QString, QString>> received;
        QObject::connect(&server, &Ravel::ShellHandoff::requestReceived, [&](QString const& action, QString const& url) {
            received.append({ action, url });
        });

        std::atomic<bool> clientFinished { false };
        Ravel::ShellHandoff::SendStatus stPeek = Ravel::ShellHandoff::SendStatus::NoRunningInstance;
        Ravel::ShellHandoff::SendStatus stOpen = Ravel::ShellHandoff::SendStatus::NoRunningInstance;
        Ravel::ShellHandoff::SendStatus stJs = Ravel::ShellHandoff::SendStatus::Accepted;
        Ravel::ShellHandoff::SendStatus stFile = Ravel::ShellHandoff::SendStatus::Accepted;
        Ravel::ShellHandoff::SendStatus stHuge = Ravel::ShellHandoff::SendStatus::Accepted;
        Ravel::ShellHandoff::SendStatus stLong = Ravel::ShellHandoff::SendStatus::NoRunningInstance;
        QString const longUrl = QStringLiteral("https://example.com/?q=") + QString(120 * 1024, QLatin1Char('y'));

        std::thread clientThread([&]() {
            stPeek = Ravel::ShellHandoff::sendRequest(sockPath, QStringLiteral("peek"), QStringLiteral("https://example.com/a"));
            stOpen = Ravel::ShellHandoff::sendRequest(sockPath, QStringLiteral("open"), QStringLiteral("example.org"));
            stJs = Ravel::ShellHandoff::sendRequest(sockPath, QStringLiteral("peek"), QStringLiteral("javascript:alert(1)"));
            stFile = Ravel::ShellHandoff::sendRequest(sockPath, QStringLiteral("peek"), QStringLiteral("file:///etc/passwd"));
            stHuge = Ravel::ShellHandoff::sendRequest(sockPath, QStringLiteral("peek"), QStringLiteral("https://example.com/") + QString(170 * 1024, QLatin1Char('x')));
            stLong = Ravel::ShellHandoff::sendRequest(sockPath, QStringLiteral("open"), longUrl);
            clientFinished.store(true, std::memory_order_release);
        });
        check(wait_until([&]() { return clientFinished.load(std::memory_order_acquire); }, 3000),
            "RAV-31: live ShellHandoff client requests completed within timeout");
        clientThread.join();
        QCoreApplication::processEvents();

        check(stPeek == Ravel::ShellHandoff::SendStatus::Accepted
                && stOpen == Ravel::ShellHandoff::SendStatus::Accepted
                && stJs == Ravel::ShellHandoff::SendStatus::Rejected
                && stFile == Ravel::ShellHandoff::SendStatus::Rejected
                && stHuge == Ravel::ShellHandoff::SendStatus::Rejected,
            "RAV-31: live ShellHandoff accepts valid peek/open and rejects javascript:/file:/oversized payloads");
        check(stLong == Ravel::ShellHandoff::SendStatus::Accepted,
            "RAV-57 M3: live ShellHandoff accepts a 120 KiB link");
        check(received.size() == 3
                && received.at(0).first == QStringLiteral("peek")
                && received.at(0).second == QStringLiteral("https://example.com/a")
                && received.at(1).first == QStringLiteral("open")
                && received.at(1).second == QStringLiteral("https://example.org/")
                && received.at(2).first == QStringLiteral("open")
                && received.at(2).second == longUrl,
            "RAV-31: live ShellHandoff emits only validated normalized requests");

        server.stop();
        check(!QFileInfo::exists(sockPath),
            "RAV-31: ShellHandoff cleanly unlinks its Unix socket on stop()");

        // RAV-57 M3: the 160 KiB limit belongs to the handoff channel. With no Ravel running, an
        // over-long link is not "rejected": the caller starts Ravel and opens it itself.
        {
            QString hugeErr;
            auto const stNoPeer = Ravel::ShellHandoff::sendRequest(
                sockPath, QStringLiteral("open"), QStringLiteral("https://example.com/?q=") + QString(170 * 1024, QLatin1Char('a')), &hugeErr);
            check(stNoPeer == Ravel::ShellHandoff::SendStatus::NoRunningInstance,
                "RAV-57: an over-160-KiB link with no running Ravel reports NoRunningInstance (opened by this process)");
        }

        // Stale-socket recovery: create an orphaned bound socket (closed fd, inode remains), then recover cleanly!
        QString const staleSockPath = tempDir.filePath(QStringLiteral("ravel/stale.sock"));
        {
            int const deadFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            sockaddr_un addr {};
            addr.sun_family = AF_UNIX;
            QByteArray const utf8 = QFile::encodeName(staleSockPath);
            std::memcpy(addr.sun_path, utf8.constData(), static_cast<size_t>(utf8.size()));
            bool const boundDead = deadFd >= 0 && ::bind(deadFd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) == 0;
            if (deadFd >= 0)
                ::close(deadFd);
            check(boundDead && QFileInfo::exists(staleSockPath),
                "RAV-31: created stale Unix socket fixture for recovery test");
        }
        Ravel::ShellHandoff recovered;
        bool staleSawRunning = false;
        QString staleErr;
        check(recovered.startListening(staleSockPath, &staleErr, &staleSawRunning) && !staleSawRunning,
            "RAV-31: ShellHandoff recovers stale Unix socket cleanly after connect-test");
        recovered.stop();

        // Refusal to unlink or overwrite a non-socket regular file
        QString const regularFilePath = tempDir.filePath(QStringLiteral("ravel/not-a-socket"));
        {
            QFile f(regularFilePath);
            if (f.open(QIODevice::WriteOnly)) {
                f.write("keep me");
                f.close();
            }
        }
        Ravel::ShellHandoff refuseRegular;
        QString regErr;
        check(!refuseRegular.startListening(regularFilePath, &regErr) && QFileInfo::exists(regularFilePath),
            "RAV-31: ShellHandoff refuses to overwrite or unlink a regular file");

        // Refusal to chmod an existing overly permissive parent directory (e.g. $HOME at 0755)
        QString const existingLooseDir = tempDir.filePath(QStringLiteral("loose-existing"));
        check(QDir().mkpath(existingLooseDir), "RAV-31: created existing 0755 directory fixture");
        QByteArray const looseDirUtf8 = QFile::encodeName(existingLooseDir);
        ::chmod(looseDirUtf8.constData(), 0755);
        Ravel::ShellHandoff refuseLooseDir;
        QString looseErr;
        bool const boundLoose = refuseLooseDir.startListening(existingLooseDir + QStringLiteral("/handoff.sock"), &looseErr);
        struct stat looseSt {};
        check(!boundLoose
                && !looseErr.isEmpty()
                && ::lstat(looseDirUtf8.constData(), &looseSt) == 0
                && (looseSt.st_mode & 0777) == 0755,
            "RAV-31: ShellHandoff refuses existing 0755 parent dir without mutating its permissions");

        // Connected peer that closes/stalls without replying MUST return PeerError (NEVER NoRunningInstance!)
        QString const silentSockPath = tempDir.filePath(QStringLiteral("ravel/silent.sock"));
        int const silentListenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un silentAddr {};
        silentAddr.sun_family = AF_UNIX;
        QByteArray const silentUtf8 = QFile::encodeName(silentSockPath);
        std::memcpy(silentAddr.sun_path, silentUtf8.constData(), static_cast<size_t>(silentUtf8.size()));
        bool const silentReady = silentListenFd >= 0
            && ::bind(silentListenFd, reinterpret_cast<sockaddr const*>(&silentAddr), sizeof(silentAddr)) == 0
            && ::chmod(silentUtf8.constData(), 0600) == 0
            && ::listen(silentListenFd, 4) == 0;
        check(silentReady, "RAV-31: created silent connected Unix socket fixture");
        if (silentReady) {
            std::thread silentPeer([silentListenFd]() {
                int const cfd = ::accept(silentListenFd, nullptr, nullptr);
                if (cfd >= 0) {
                    // Close immediately without writing a response line (EOF on connected peer).
                    ::close(cfd);
                }
            });
            QString peerErr;
            auto const silentStatus = Ravel::ShellHandoff::sendRequest(
                silentSockPath, QStringLiteral("peek"), QStringLiteral("https://example.com/silent"), &peerErr, 300);
            silentPeer.join();
            ::close(silentListenFd);
            ::unlink(silentUtf8.constData());
            check(silentStatus == Ravel::ShellHandoff::SendStatus::PeerError && !peerErr.isEmpty(),
                "RAV-31: ShellHandoff returns PeerError (never NoRunningInstance) when a connected peer disconnects/times out");
        } else if (silentListenFd >= 0) {
            ::close(silentListenFd);
        }
    }

    // 3. PeekGeometryStore atomic 0700/0600 persistence, clamping, and RAVEL_NO_SESSION / persistenceEnabled=false opt-out
    {
        QTemporaryDir tempDir;
        QString const geomPath = tempDir.filePath(QStringLiteral("ravel/peek-geometry.json"));

        Ravel::PeekGeometryStore defaults;
        check(defaults.width() == 960 && defaults.height() == 680,
            "RAV-31: PeekGeometryStore defaults to 960x680");
        check(Ravel::PeekGeometryStore::clampWidth(200, 1920) == 480
                && Ravel::PeekGeometryStore::clampHeight(120, 1080) == 360,
            "RAV-31: PeekGeometryStore clamps below minimum to 480x360");
        check(Ravel::PeekGeometryStore::clampWidth(2000, 1280) == 960
                && Ravel::PeekGeometryStore::clampHeight(1200, 800) == 600,
            "RAV-31: PeekGeometryStore clamps maximum to 75% of screen size");
        check(Ravel::PeekGeometryStore::clampWidth(3000, 2560) == 1440
                && Ravel::PeekGeometryStore::clampHeight(2000, 1600) == 1000,
            "RAV-31: PeekGeometryStore caps maximum at 1440x1000 on large displays");

        // Disabled persistence MUST NOT touch disk (default path protection under RAVEL_NO_SESSION=1)
        Ravel::PeekGeometryStore disabledStore;
        disabledStore.setPersistenceEnabled(false);
        disabledStore.recordSize(1100, 720, 1920, 1080);
        check(!disabledStore.saveNow(),
            "RAV-31: PeekGeometryStore suppresses disk writes when persistenceEnabled is false");

        // Atomic 0700/0600 save + load round-trip
        Ravel::PeekGeometryStore writer;
        writer.setGeometryPathForTesting(geomPath);
        writer.setPersistenceEnabled(true);
        writer.recordSize(1120, 740, 1920, 1080);
        check(writer.saveNow(), "RAV-31: PeekGeometryStore writes peek-geometry.json atomically");

        QFileInfo const fileInfo(geomPath);
        QFile::Permissions const fPerms = fileInfo.permissions();
        QFile::Permissions const dPerms = QFileInfo(fileInfo.absolutePath()).permissions();
        check((fPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                && (dPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                               | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0,
            "RAV-31: PeekGeometryStore enforces 0700 state directory and 0600 JSON file permissions");

        Ravel::PeekGeometryStore reader;
        reader.setGeometryPathForTesting(geomPath);
        reader.setPersistenceEnabled(true);
        check(reader.load() && reader.width() == 1120 && reader.height() == 740,
            "RAV-31: PeekGeometryStore reloads persisted size cleanly");
    }

    // RAV-33: Shortcut catalog parity check against CoreShortcuts.qml and PeekWindow.qml (§2.6 E)
    {
        auto readFileText = [](QString const& relPath) -> QString {
            QFile f(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/") + relPath);
            if (!f.open(QIODevice::ReadOnly))
                return {};
            return QString::fromUtf8(f.readAll());
        };
        QString const catalogSrc = readFileText(QStringLiteral("qml/components/SettingsShortcutCatalog.js"));
        check(!catalogSrc.isEmpty(), "RAV-33: SettingsShortcutCatalog.js is readable");

        QStringList extractedSequences;
        QRegularExpression const singleSeqRe(QStringLiteral(R"re(\bsequence\s*:\s*("([^"]+)"|(RavelConfig\.\w+)))re"));
        QRegularExpression const multiSeqRe(QStringLiteral(R"re(\bsequences\s*:\s*\[([^\]]+)\])re"));
        QRegularExpression const itemTokenRe(QStringLiteral(R"re("([^"]+)"|(StandardKey\.\w+))re"));

        for (QString const& rel : { QStringLiteral("qml/CoreShortcuts.qml"), QStringLiteral("qml/components/PeekWindow.qml") }) {
            QString const src = readFileText(rel);
            check(!src.isEmpty(), "RAV-33: shortcut source file is readable");
            auto it1 = singleSeqRe.globalMatch(src);
            while (it1.hasNext()) {
                auto const m = it1.next();
                QString const tok = !m.captured(2).isEmpty() ? m.captured(2) : m.captured(3);
                if (!tok.isEmpty() && !extractedSequences.contains(tok))
                    extractedSequences.append(tok);
            }
            auto it2 = multiSeqRe.globalMatch(src);
            while (it2.hasNext()) {
                QString const inside = it2.next().captured(1);
                auto itTok = itemTokenRe.globalMatch(inside);
                while (itTok.hasNext()) {
                    auto const tm = itTok.next();
                    QString const tok = !tm.captured(1).isEmpty() ? tm.captured(1) : tm.captured(2);
                    if (!tok.isEmpty() && !extractedSequences.contains(tok))
                        extractedSequences.append(tok);
                }
            }
        }

        check(extractedSequences.size() >= 20, "RAV-33: extracted Shortcut sequences from CoreShortcuts & PeekWindow");
        QStringList missing;
        for (QString const& seq : extractedSequences) {
            QString const quoted = QStringLiteral("\"") + seq + QStringLiteral("\"");
            if (!catalogSrc.contains(quoted))
                missing.append(seq);
        }
        if (!missing.isEmpty())
            std::cerr << "Missing shortcut sequences in SettingsShortcutCatalog.js: " << missing.join(", ").toStdString() << "\n";
        check(missing.isEmpty(),
            "RAV-33: every Shortcut sequence in CoreShortcuts.qml and PeekWindow.qml is listed in SettingsShortcutCatalog.js");
    }

    // RAV-45: Static security & text-format lint over ReaderOverlay.qml and ReaderToolbar.qml.
    // Guarantees zero QML Image/AnimatedImage, zero RichText/MarkdownText/AutoText, every Text
    // declares explicit textFormat, and StyledText appears only on ReaderText.markup(...) bindings.
    {
        QString const shellSrcDir = QStringLiteral(RAVEL_SHELL_SOURCE_DIR);
        QStringList const readerQmlFiles = {
            shellSrcDir + QStringLiteral("/qml/components/ReaderOverlay.qml"),
            shellSrcDir + QStringLiteral("/qml/components/ReaderToolbar.qml"),
        };
        static QRegularExpression const forbiddenRe(
            QStringLiteral("\\b(?:Image\\s*\\{|AnimatedImage\\b|Text\\.RichText|Text\\.MarkdownText|Text\\.AutoText)"));
        static QRegularExpression const textBlockRe(QStringLiteral("\\bText\\s*\\{"));

        for (QString const& path : readerQmlFiles) {
            QFile f(path);
            check(f.open(QIODevice::ReadOnly),
                QStringLiteral("RAV-45 lint: readable %1").arg(path).toStdString().c_str());
            if (!f.isOpen())
                continue;
            QString const src = QString::fromUtf8(f.readAll());
            auto const forbMatch = forbiddenRe.match(src);
            check(!forbMatch.hasMatch(),
                QStringLiteral("RAV-45 lint: no Image/AnimatedImage/RichText/MarkdownText/AutoText in %1 (matched: %2)")
                    .arg(path, forbMatch.captured(0))
                    .toStdString()
                    .c_str());

            int textBlockCount = 0;
            auto it = textBlockRe.globalMatch(src);
            while (it.hasNext()) {
                auto const m = it.next();
                ++textBlockCount;
                qsizetype const openBrace = src.indexOf(QLatin1Char('{'), m.capturedStart());
                int depth = 0;
                qsizetype closeBrace = -1;
                for (qsizetype pos = openBrace; pos < src.size(); ++pos) {
                    QChar const c = src.at(pos);
                    if (c == QLatin1Char('{'))
                        ++depth;
                    else if (c == QLatin1Char('}')) {
                        --depth;
                        if (depth == 0) {
                            closeBrace = pos;
                            break;
                        }
                    }
                }
                check(closeBrace > openBrace, "RAV-45 lint: balanced braces on Text block");
                if (closeBrace <= openBrace)
                    continue;
                QString const body = src.mid(openBrace, closeBrace - openBrace + 1);
                bool const hasPlain = body.contains(QStringLiteral("textFormat: Text.PlainText"));
                bool const hasStyled = body.contains(QStringLiteral("textFormat: Text.StyledText"));
                check(hasPlain || hasStyled,
                    QStringLiteral("RAV-45 lint: Text block #%1 in %2 declares explicit PlainText or StyledText")
                        .arg(textBlockCount)
                        .arg(path)
                        .toStdString()
                        .c_str());
                if (hasStyled) {
                    check(body.contains(QStringLiteral("text: ReaderText.markup(")),
                        QStringLiteral("RAV-45 lint: StyledText block #%1 in %2 binds text exclusively to ReaderText.markup(...)")
                            .arg(textBlockCount)
                            .arg(path)
                            .toStdString()
                            .c_str());
                }
            }
            check(textBlockCount > 0, "RAV-45 lint: found Text blocks to validate");
        }
    }
}

// RAV-55: the presentation GPU cache must re-probe whenever the GPU, its driver or a Vulkan driver changes.
void test_presentation_gpu_cache()
{
    QTemporaryDir dir;
    check(dir.isValid(), "RAV-55 gpu cache: temp dir");
    if (!dir.isValid())
        return;

    char const* const variables[] = { "VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_ADD_DRIVER_FILES", "VK_LOADER_DRIVERS_SELECT" };
    QList<QPair<QByteArray, Optional<QByteArray>>> saved;
    for (auto const* variable : variables) {
        saved.append({ variable, qEnvironmentVariableIsSet(variable) ? Optional<QByteArray>(qgetenv(variable)) : Optional<QByteArray>() });
        qunsetenv(variable);
    }

    auto write_file = [](QString const& path, QByteArray const& contents) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        file.write(contents);
        return true;
    };
    auto set_mtime = [](QString const& path, qint64 seconds) {
        QFile file(path);
        if (!file.open(QIODevice::ReadWrite))
            return false;
        return file.setFileTime(QDateTime::fromSecsSinceEpoch(seconds), QFileDevice::FileModificationTime);
    };

    QString const library = dir.filePath(QStringLiteral("libvulkan_fake.so"));
    QString const manifest = dir.filePath(QStringLiteral("fake_icd.json"));
    write_file(library, "ELF");
    write_file(manifest, QStringLiteral(R"({"file_format_version":"1.0.0","ICD":{"library_path":"%1","api_version":"1.3.0"}})").arg(library).toUtf8());
    set_mtime(library, 1700000000);
    set_mtime(manifest, 1700000000);
    qputenv("VK_DRIVER_FILES", QFile::encodeName(manifest));

    dev_t const render_node = makedev(226, 128);
    auto const key = Ravel::presentation_gpu_cache_key(render_node);
    check(key.size() == 64, "RAV-55 gpu cache: key is a hex SHA-256");
    check(Ravel::presentation_gpu_cache_key(render_node) == key, "RAV-55 gpu cache: key is stable when nothing changed");
    check(Ravel::presentation_gpu_cache_key(makedev(226, 129)) != key, "RAV-55 gpu cache: another DRM device changes the key");

    set_mtime(manifest, 1700000100);
    auto const touched_manifest_key = Ravel::presentation_gpu_cache_key(render_node);
    check(touched_manifest_key != key, "RAV-55 gpu cache: touching an ICD manifest changes the key");

    set_mtime(library, 1700000100);
    auto const touched_library_key = Ravel::presentation_gpu_cache_key(render_node);
    check(touched_library_key != touched_manifest_key, "RAV-55 gpu cache: replacing the driver library changes the key");

    write_file(manifest, QStringLiteral(R"({"file_format_version":"1.0.0","ICD":{"library_path":"%1","api_version":"1.4.0"}})").arg(library).toUtf8());
    set_mtime(manifest, 1700000100);
    auto const rewritten_key = Ravel::presentation_gpu_cache_key(render_node);
    check(rewritten_key != touched_library_key, "RAV-55 gpu cache: a rewritten manifest with the same mtime changes the key");

    qputenv("VK_LOADER_DRIVERS_SELECT", "*nvidia*");
    check(Ravel::presentation_gpu_cache_key(render_node) != rewritten_key, "RAV-55 gpu cache: VK_LOADER_DRIVERS_SELECT changes the key");
    qunsetenv("VK_LOADER_DRIVERS_SELECT");

    qputenv("VK_ADD_DRIVER_FILES", QFile::encodeName(dir.filePath(QStringLiteral("added_icd.json"))));
    auto const missing_added_key = Ravel::presentation_gpu_cache_key(render_node);
    check(missing_added_key != rewritten_key, "RAV-55 gpu cache: an added driver file changes the key");
    write_file(dir.filePath(QStringLiteral("added_icd.json")), "{}");
    check(Ravel::presentation_gpu_cache_key(render_node) != missing_added_key, "RAV-55 gpu cache: an added driver that appears changes the key");
    qunsetenv("VK_ADD_DRIVER_FILES");

    u8 identity_bytes[32];
    for (size_t i = 0; i < sizeof(identity_bytes); ++i)
        identity_bytes[i] = static_cast<u8>(i * 7 + 1);
    Ravel::PresentationGpuInfo const info {
        .drm_device = render_node,
        .identity = Gfx::GpuDeviceIdentity { MUST(ByteBuffer::copy(identity_bytes, sizeof(identity_bytes))) },
        .drm_format_modifiers = { 1, 2, 3 },
        .device_name = ByteString("Fake GPU \"quoted\""),
        .vendor_id = 0x10de,
        .device_id = 0x2783,
    };
    QString const cache = dir.filePath(QStringLiteral("cache/ravel/gpu.json"));
    check(Ravel::write_presentation_gpu_cache(cache, rewritten_key, info), "RAV-55 gpu cache: writes the cache, creating its directory");
    auto const hit = Ravel::read_presentation_gpu_cache(cache, rewritten_key, render_node);
    check(hit.has_value() && hit->identity == info.identity && hit->device_name == info.device_name
            && hit->vendor_id == info.vendor_id && hit->device_id == info.device_id && hit->drm_device == render_node,
        "RAV-55 gpu cache: a matching key reads back the same device");
    check(hit.has_value() && hit->drm_format_modifiers.is_empty(), "RAV-55 gpu cache: modifiers are never cached (they come from the compositor)");
    check(!Ravel::read_presentation_gpu_cache(cache, key, render_node).has_value(), "RAV-55 gpu cache: a different key misses");
    check(!Ravel::read_presentation_gpu_cache(dir.filePath(QStringLiteral("missing.json")), rewritten_key, render_node).has_value(),
        "RAV-55 gpu cache: a missing file misses");
    write_file(cache, "{ not json");
    check(!Ravel::read_presentation_gpu_cache(cache, rewritten_key, render_node).has_value(), "RAV-55 gpu cache: a corrupt file misses");
    write_file(cache, QStringLiteral(R"({"format":1,"key":"%1","identity":"zz"})").arg(QString::fromLatin1(rewritten_key)).toUtf8());
    check(!Ravel::read_presentation_gpu_cache(cache, rewritten_key, render_node).has_value(), "RAV-55 gpu cache: an unusable identity misses");

    for (auto const& [variable, value] : saved) {
        if (value.has_value())
            qputenv(variable.constData(), *value);
        else
            qunsetenv(variable.constData());
    }
}


// Runs work on another thread and gives it `seconds` to finish. A read that blocks on a FIFO would
// hang the test binary for good, so a hang ends the process with a named failure instead.
template <typename Work>
auto finishes_without_blocking(char const* name, Work&& work, int seconds = 5)
{
    auto pending = std::async(std::launch::async, std::forward<Work>(work));
    if (pending.wait_for(std::chrono::seconds(seconds)) != std::future_status::ready) {
        std::cerr << "FAIL: " << name << " (still blocked after " << seconds << " s)\n";
        std::cerr.flush();
        std::_Exit(1);
    }
    return pending.get();
}

// RAV-55 review: the cache key tells identical cards apart, the cache and the ICD scan never open
// anything but small regular files, the cache is owner-only, and the GUI thread's wait is bounded.
void test_presentation_gpu_cache_hardening()
{
    QTemporaryDir dir;
    check(dir.isValid(), "RAV-55 gpu cache hardening: temp dir");
    if (!dir.isValid())
        return;

    char const* const variables[] = { "VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_ADD_DRIVER_FILES", "VK_LOADER_DRIVERS_SELECT", "LADYBIRD_RENDER_DEVICE" };
    QList<QPair<QByteArray, Optional<QByteArray>>> saved;
    for (auto const* variable : variables) {
        saved.append({ variable, qEnvironmentVariableIsSet(variable) ? Optional<QByteArray>(qgetenv(variable)) : Optional<QByteArray>() });
        qunsetenv(variable);
    }
    auto write_file = [](QString const& path, QByteArray const& contents) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        return file.write(contents) == contents.size();
    };
    auto mode_of = [](QString const& path) {
        struct stat st {};
        if (::stat(QFile::encodeName(path).constData(), &st) != 0)
            return -1;
        return static_cast<int>(st.st_mode & 07777);
    };
    auto make_fifo = [](QString const& path) {
        return ::mkfifo(QFile::encodeName(path).constData(), 0600) == 0;
    };

    // An empty ICD directory, so the key depends on nothing on this machine's Vulkan setup.
    QString const icd_dir = dir.filePath(QStringLiteral("icd.d"));
    QDir().mkpath(icd_dir);
    qputenv("VK_DRIVER_FILES", QFile::encodeName(icd_dir));

    // Must-fix 1: two identical cards. Same vendor/device/revision/driver files, different PCI
    // address; the render node 226:128 points at the first card in one boot, the second in another.
    dev_t const render_node = makedev(226, 128);
    QString const sysfs = dir.filePath(QStringLiteral("sys"));
    auto add_card = [&](QString const& pci_address) {
        auto const device = QStringLiteral("%1/devices/pci0000:00/%2").arg(sysfs, pci_address);
        auto const node_dir = device + QStringLiteral("/drm/renderD128");
        bool ok = QDir().mkpath(node_dir) && QDir().mkpath(sysfs + QStringLiteral("/bus/pci/drivers/amdgpu"));
        ok = ok && write_file(device + QStringLiteral("/vendor"), "0x1002\n") && write_file(device + QStringLiteral("/device"), "0x744c\n")
            && write_file(device + QStringLiteral("/subsystem_vendor"), "0x1002\n") && write_file(device + QStringLiteral("/subsystem_device"), "0x0e3b\n")
            && write_file(device + QStringLiteral("/revision"), "0xc8\n");
        // As in sysfs: the DRM node's "device" link points at its PCI device, and the driver link
        // at the (shared) driver directory.
        ok = ok && QFile::link(QStringLiteral("../.."), node_dir + QStringLiteral("/device"));
        ok = ok && QFile::link(QStringLiteral("../../../bus/pci/drivers/amdgpu"), device + QStringLiteral("/driver"));
        return ok;
    };
    // /sys/dev/char/226:128 is a link to the DRM node's directory under whichever card has it.
    auto point_render_node_at = [&](QString const& pci_address) {
        auto const link = sysfs + QStringLiteral("/dev/char/226:128");
        QFile::remove(link);
        return QDir().mkpath(sysfs + QStringLiteral("/dev/char"))
            && QFile::link(QStringLiteral("../../devices/pci0000:00/%1/drm/renderD128").arg(pci_address), link);
    };
    check(add_card(QStringLiteral("0000:03:00.0")) && add_card(QStringLiteral("0000:0a:00.0")) && point_render_node_at(QStringLiteral("0000:03:00.0")),
        "RAV-55 gpu cache hardening: fake sysfs with two identical cards");
    auto const key_a = Ravel::presentation_gpu_cache_key(render_node, sysfs);
    check(key_a.size() == 64 && key_a == Ravel::presentation_gpu_cache_key(render_node, sysfs),
        "RAV-55 gpu cache hardening: key over a fake sysfs is stable");
    point_render_node_at(QStringLiteral("0000:0a:00.0"));
    auto const key_b = Ravel::presentation_gpu_cache_key(render_node, sysfs);
    check(key_a != key_b, "RAV-55 gpu cache hardening: the render node moving to an identical card at another PCI address changes the key");
    point_render_node_at(QStringLiteral("0000:03:00.0"));
    check(Ravel::presentation_gpu_cache_key(render_node, sysfs) == key_a,
        "RAV-55 gpu cache hardening: moving back to the first card gives the first key again");

    // Must-fix 2: the cache file is only read when it is a small regular file.
    QString const cache = dir.filePath(QStringLiteral("cache/ravel/gpu.json"));
    u8 identity_bytes[16];
    for (size_t i = 0; i < sizeof(identity_bytes); ++i)
        identity_bytes[i] = static_cast<u8>(0xa0 + i);
    Ravel::PresentationGpuInfo const info {
        .drm_device = render_node,
        .identity = Gfx::GpuDeviceIdentity { MUST(ByteBuffer::copy(identity_bytes, sizeof(identity_bytes))) },
        .drm_format_modifiers = {},
        .device_name = ByteString("Fake\x1b[31m GPU\nsecond line\x7f"),
        .vendor_id = 0x1002,
        .device_id = 0x744c,
    };
    QDir().mkpath(QFileInfo(cache).absolutePath());
    write_file(cache, "{}");
    ::chmod(QFile::encodeName(cache).constData(), 0644);
    check(Ravel::write_presentation_gpu_cache(cache, key_a, info), "RAV-55 gpu cache hardening: writes over an existing 0644 file");
    check(mode_of(cache) == 0600, "RAV-55 gpu cache hardening: the written cache is owner-only (0600)");
    auto const hit = Ravel::read_presentation_gpu_cache(cache, key_a, render_node);
    check(hit.has_value() && hit->identity == info.identity, "RAV-55 gpu cache hardening: the owner-only cache reads back");
    QByteArray const read_name = hit.has_value() ? QByteArray(hit->device_name.characters(), static_cast<qsizetype>(hit->device_name.length())) : QByteArray();
    bool clean_name = !read_name.isEmpty();
    for (auto c : read_name)
        clean_name = clean_name && static_cast<unsigned char>(c) >= 0x20 && c != 0x7f;
    check(clean_name && read_name.startsWith("Fake?[31m GPU?second line"),
        "RAV-55 gpu cache hardening: control characters in a cached device name are replaced");

    QFile cached_file(cache);
    cached_file.open(QIODevice::ReadOnly);
    auto const valid = cached_file.readAll();
    cached_file.close();
    auto padded = [&](qsizetype total) {
        auto body = valid;
        body.chop(1); // the closing brace
        body += QByteArray(total - body.size() - 1, ' ');
        body += '}';
        return body;
    };
    write_file(cache, padded(64 * 1024));
    check(Ravel::read_presentation_gpu_cache(cache, key_a, render_node).has_value(), "RAV-55 gpu cache hardening: a 64 KiB cache file is read");
    write_file(cache, padded(64 * 1024 + 1));
    check(!Ravel::read_presentation_gpu_cache(cache, key_a, render_node).has_value(), "RAV-55 gpu cache hardening: a cache file over 64 KiB is refused");

    QString const cache_dir_path = dir.filePath(QStringLiteral("dir-cache/gpu.json"));
    QDir().mkpath(cache_dir_path);
    check(!Ravel::read_presentation_gpu_cache(cache_dir_path, key_a, render_node).has_value(), "RAV-55 gpu cache hardening: a directory at the cache path is refused");

    QString const cache_fifo = dir.filePath(QStringLiteral("fifo-cache.json"));
    check(make_fifo(cache_fifo), "RAV-55 gpu cache hardening: mkfifo at the cache path");
    auto const fifo_read = finishes_without_blocking("RAV-55 gpu cache hardening: a FIFO at the cache path does not block", [&] {
        return Ravel::read_presentation_gpu_cache(cache_fifo, key_a, render_node);
    });
    check(!fifo_read.has_value(), "RAV-55 gpu cache hardening: a FIFO at the cache path is refused without blocking");

    // The ICD scan: a FIFO named *.json in a scanned directory is skipped, and one named directly
    // in VK_DRIVER_FILES is fingerprinted by stat only, never opened for reading.
    auto const empty_dir_key = Ravel::presentation_gpu_cache_key(render_node, sysfs);
    check(make_fifo(icd_dir + QStringLiteral("/evil_icd.json")), "RAV-55 gpu cache hardening: mkfifo in an ICD directory");
    auto const fifo_dir_key = finishes_without_blocking("RAV-55 gpu cache hardening: a FIFO in an ICD directory does not block the key", [&] {
        return Ravel::presentation_gpu_cache_key(render_node, sysfs);
    });
    check(fifo_dir_key == empty_dir_key, "RAV-55 gpu cache hardening: a FIFO named *.json in an ICD directory is not a manifest");
    qputenv("VK_DRIVER_FILES", QFile::encodeName(icd_dir + QStringLiteral("/evil_icd.json")));
    auto const fifo_file_key = finishes_without_blocking("RAV-55 gpu cache hardening: a FIFO in VK_DRIVER_FILES does not block the key", [&] {
        return Ravel::presentation_gpu_cache_key(render_node, sysfs);
    });
    check(fifo_file_key.size() == 64, "RAV-55 gpu cache hardening: a FIFO in VK_DRIVER_FILES still gives a key");
    qputenv("VK_DRIVER_FILES", QFile::encodeName(icd_dir));

    // Nice-to-have: the GUI thread's wait for the worker is bounded.
    {
        std::promise<Optional<Ravel::PresentationGpuInfo>> promise;
        auto future = promise.get_future();
        bool timed_out = false;
        QElapsedTimer timer;
        timer.start();
        auto const waited = Ravel::wait_for_presentation_gpu(future, std::chrono::milliseconds(50), timed_out);
        check(!waited.has_value() && timed_out && timer.elapsed() < 2000, "RAV-55 gpu cache hardening: a slow probe times out with no device");
        promise.set_value(info);
        auto const ready = Ravel::wait_for_presentation_gpu(future, std::chrono::milliseconds(50), timed_out);
        check(ready.has_value() && !timed_out && ready->identity == info.identity, "RAV-55 gpu cache hardening: a finished probe is returned");
        std::future<Optional<Ravel::PresentationGpuInfo>> never_started;
        auto const none = Ravel::wait_for_presentation_gpu(never_started, std::chrono::milliseconds(50), timed_out);
        check(!none.has_value() && !timed_out, "RAV-55 gpu cache hardening: no probe started means no device and no timeout");
    }

    // Off Wayland (no QGuiApplication here) with no LADYBIRD_RENDER_DEVICE: nothing to probe.
    auto const& offscreen = finishes_without_blocking("RAV-55 gpu cache hardening: start and join off Wayland return at once", [] {
        return &Ravel::presentation_gpu_info();
    });
    check(!offscreen->has_value() && qstrcmp(Ravel::presentation_gpu_source(), "none") == 0,
        "RAV-55 gpu cache hardening: off Wayland the probe gives no device and source \"none\"");
    check(Ravel::presentation_drm_format_modifiers().is_empty(),
        "RAV-55 gpu cache hardening: with no device and no timeout there are no modifiers");

    for (auto const& [variable, value] : saved) {
        if (value.has_value())
            qputenv(variable.constData(), *value);
        else
            qunsetenv(variable.constData());
    }
}

}

int main()
{
    test_modifier_selection();
    test_opaque_drm_formats();
    test_presentation_gpu_cache();
    test_presentation_gpu_cache_hardening();
    test_backing_store_release_lease();
    test_rounded_rect_sdf_and_dmabuf_importer_helpers();
    test_resize_coalescer_and_uv_anchoring();
    test_off_wayland_and_zero_telemetry();
    test_hover_overlay_and_qml_policy();

    if (failures > 0) {
        std::cerr << failures << " presentation/telemetry test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all Wayland presentation & zero-telemetry checks passed\n";
    return 0;
}
