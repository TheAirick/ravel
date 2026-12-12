#include "engine/RavelWebApplication.h"
#include "engine/WaylandGpu.h"

#include <AK/Array.h>
#include <AK/Vector.h>
#include <LibMain/Main.h>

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

}

int main()
{
    test_modifier_selection();
    test_opaque_drm_formats();
    test_off_wayland_and_zero_telemetry();

    if (failures > 0) {
        std::cerr << failures << " presentation/telemetry test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all Wayland presentation & zero-telemetry checks passed\n";
    return 0;
}
