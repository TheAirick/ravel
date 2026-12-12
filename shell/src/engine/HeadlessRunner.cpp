#include "HeadlessRunner.h"

#include "RavelWebApplication.h"
#include "StringUtils.h"

#include <AK/JsonObject.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibMain/Main.h>
#include <LibWebView/HeadlessWebView.h>

#include <iostream>
#include <vector>

namespace Ravel {

namespace {

void print_json(JsonObject const& obj)
{
    auto const serialized = obj.serialized();
    auto const view = serialized.bytes_as_string_view();
    std::cout.write(view.characters_without_null_termination(), static_cast<std::streamsize>(view.length()));
    std::cout << '\n'
              << std::flush;
}

void print_error_json(AK::StringView message)
{
    JsonObject obj;
    obj.set("ok"sv, false);
    obj.set("error"sv, message);
    print_json(obj);
}

}

int run_headless_check(char const* argv0, QString const& rawUrl, int timeoutSeconds)
{
    auto parsed_url = parse_user_url(rawUrl);
    if (!parsed_url.has_value()) {
        print_error_json("Invalid URL"sv);
        return 1;
    }

    auto libexec_or_error = RavelWebApplication::resolve_ladybird_libexec_dir();
    if (libexec_or_error.is_error()) {
        print_error_json(libexec_or_error.error().string_literal());
        return 1;
    }

    char arg0_fallback[] = "ravel-shell";
    char temp_profile[] = "--temporary-profile";
    char* synthetic_argv[] = {
        const_cast<char*>(argv0 ? argv0 : arg0_fallback),
        temp_profile,
    };

    Vector<AK::StringView> arg_views;
    for (int i = 0; i < 2; ++i)
        arg_views.append(AK::StringView(synthetic_argv[i], __builtin_strlen(synthetic_argv[i])));

    Main::Arguments arguments {
        .argc = 2,
        .argv = synthetic_argv,
        .strings = arg_views.span(),
    };

    auto app_or_error = RavelWebApplication::create(
        arguments,
        libexec_or_error.release_value(),
        RavelWebApplication::EventLoopMode::NativeHeadless,
        RavelWebApplication::ProcessCoordination::Isolated);
    if (app_or_error.is_error()) {
        print_error_json(app_or_error.error().string_literal());
        return 1;
    }
    auto app = app_or_error.release_value();

    auto theme_or_error = RavelWebApplication::load_default_system_theme();
    if (theme_or_error.is_error()) {
        print_error_json(theme_or_error.error().string_literal());
        return 1;
    }

    int exit_code = 1;
    {
        auto view = WebView::HeadlessWebView::create(theme_or_error.release_value(), { 1280, 720 });
        auto const target_url = *parsed_url;
        bool const target_is_blank = target_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes);
        bool finished = false;
        bool load_requested = false;

        auto timeout_timer = Core::Timer::create_single_shot(
            AK::Duration::from_seconds(timeoutSeconds),
            [&]() {
                if (finished)
                    return;
                finished = true;
                print_error_json("Timed out waiting for headless page load"sv);
                Core::EventLoop::current().quit(1);
            });

        view->on_web_content_crashed = [&](auto) {
            if (finished)
                return;
            finished = true;
            timeout_timer->stop();
            print_error_json("WebContent process crashed during headless load"sv);
            Core::EventLoop::current().quit(1);
        };

        view->on_load_finish = [&](URL::URL const& loaded_url) {
            if (finished || !load_requested)
                return;

            if (!target_is_blank && loaded_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
                return;

            auto const final_url = loaded_url.serialize();
            auto const page_title = view->title().to_utf8();

            view->request_internal_page_info(WebView::PageInfoType::Text)
                ->when_resolved([&, final_url, page_title](AK::String const& page_text) {
                    if (finished)
                        return;
                    finished = true;
                    timeout_timer->stop();

                    JsonObject obj;
                    obj.set("ok"sv, true);
                    obj.set("url"sv, final_url);
                    obj.set("title"sv, page_title);
                    obj.set("text"sv, page_text);
                    print_json(obj);
                    exit_code = 0;
                    Core::EventLoop::current().quit(0);
                })
                .when_rejected([&](AK::Error const& error) {
                    if (finished)
                        return;
                    finished = true;
                    timeout_timer->stop();
                    print_error_json(error.string_literal());
                    Core::EventLoop::current().quit(1);
                });
        };

        timeout_timer->start();
        load_requested = true;
        view->load_from_browser_ui(target_url);

        auto exec_result = app->execute();
        if (!exec_result.is_error() && exit_code != 0)
            exit_code = exec_result.value();

        timeout_timer->stop();
        view->close_child_web_views();
        view->force_close();
    }

    // `view` is destroyed before `app`, and `~RavelWebApplication` cleanly terminates
    // and reaps all child processes via ProcessManager::remove_all_processes().
    return exit_code;
}

}
