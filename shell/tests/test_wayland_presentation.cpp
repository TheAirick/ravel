#include "config/RavelConfig.h"
#include "engine/BackingStoreRelease.h"
#include "engine/HoverOverlayRenderer.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/WaylandGpu.h"
#include "model/TabManager.h"

#include <AK/Array.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Vector.h>
#include <LibMain/Main.h>

#include <QColor>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QUrl>
#include <QtQml>

#include <cmath>
#include <cstring>
#include <iostream>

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

    // 5. Real Main.qml + RavelWebViewItem: hovering links in wayland-dmabuf mode never flips
    //    overlayCovered to true and keeps the QML fallback pill hidden.
    {
        qmlRegisterType<Ravel::RavelWebViewItem>("Ravel.Shell", 1, 0, "RavelWebViewItem");
        qmlRegisterType<Ravel::TabManager>("Ravel.Shell", 1, 0, "TabManager");
        qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "RavelConfig", Ravel::RavelConfig::instance());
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
        for (char const* comp : { "IconButton", "LoadingLine", "Sidebar", "TopUtilityRow", "UrlPill", "WebCanvasFrame", "WindowControls" }) {
            qmlRegisterType(
                QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/") + QString::fromLatin1(comp) + QStringLiteral(".qml")),
                "Ravel.Shell",
                1,
                0,
                comp);
        }

        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app, [&](QList<QQmlError> const& list) {
            for (auto const& w : list)
                std::cerr << "QML warning in presentation test: " << w.toString().toStdString() << '\n';
            warnings.append(list);
        });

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

                // In qsg-texture fallback mode, the QML hoverPreviewPill displays normally while overlayCovered remains false.
                webView->setPresentationModeForTesting(QStringLiteral("qsg-texture"));
                webView->setHoveredUrl(QStringLiteral("https://example.com"));
                check(hoverPill->isVisible() && !webView->overlayCovered(),
                    "qsg-texture fallback shows QML hoverPreviewPill without toggling overlayCovered");
                webView->setHoveredUrl(QString());
                check(!hoverPill->isVisible(),
                    "qsg-texture fallback hides QML hoverPreviewPill on unhover");

                // Future modal overlays can still drive overlayCovered explicitly.
                webView->setOverlayCovered(true);
                check(webView->overlayCovered(), "explicit setOverlayCovered(true) remains functional");
                webView->setOverlayCovered(false);
                check(!webView->overlayCovered(), "explicit setOverlayCovered(false) remains functional");

                webView->shutdown();
            }
        }
    }
}

}

int main()
{
    test_modifier_selection();
    test_opaque_drm_formats();
    test_backing_store_release_lease();
    test_off_wayland_and_zero_telemetry();
    test_hover_overlay_and_qml_policy();

    if (failures > 0) {
        std::cerr << failures << " presentation/telemetry test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all Wayland presentation & zero-telemetry checks passed\n";
    return 0;
}
