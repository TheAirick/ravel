#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/Optional.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibURL/URL.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebCommon/CSS/PreferredMotion.h>
#include <LibWebView/Application.h>

#include <QColor>
#include <functional>

namespace Ravel {

class RavelWebApplication final : public WebView::Application {
    WEB_VIEW_APPLICATION(RavelWebApplication)

public:
    enum class EventLoopMode : u8 {
        QtGui,
        NativeHeadless,
    };

    enum class ProcessCoordination : u8 {
        Enabled,
        Isolated,
    };

    enum class RestoreSessionCookies : u8 {
        No,
        Yes,
    };

    static ErrorOr<ByteString> resolve_ladybird_libexec_dir();
    static ByteString sanitize_error_dialog_message(StringView error_message);
    static bool platform_reports_scroll_momentum_for_qt_platform(QStringView platform_name);
    static Web::CSS::PreferredMotion preferred_motion_for_reduces_motion(bool reduces_motion);
    static QColor resolve_selection_accent(QColor const& preferredAccent);
    static ErrorOr<Core::AnonymousBuffer> load_default_system_theme();
    static ErrorOr<Core::AnonymousBuffer> load_system_theme(bool dark, QColor const& accentColor = QColor());
    // Installed only by the interactive shell. Headless applications have no selection gestures.
    inline static bool (*consumeMiddleClick)() = nullptr;
    inline static void (*publishSelection)(QString const&) = nullptr;
    static Web::Clipboard::SystemClipboardItem read_qt_clipboard_item();
    static void write_qt_clipboard_item(Web::Clipboard::SystemClipboardItem const& item, bool isPrivate = false);
    void clearBrowsingData(std::function<void(bool)> const& finished);
    bool forgetOrigin(QString const& origin);

    ~RavelWebApplication() override;

    void set_preferred_color_scheme(Web::CSS::PreferredColorScheme scheme) { m_preferred_color_scheme = scheme; }
    void sync_preferred_motion(bool reduces_motion);
    Web::CSS::PreferredMotion synced_preferred_motion() const { return m_last_synced_preferred_motion; }

    void set_active_view(WebView::ViewImplementation* view) { m_active_view = view; }
    void clear_active_view(WebView::ViewImplementation* view)
    {
        if (m_active_view == view)
            m_active_view = nullptr;
    }
    void set_open_url_in_new_tab_handler(
        Function<void(URL::URL const&, Web::HTML::ActivateTab, WebView::ViewImplementation const*)> handler)
    {
        m_on_open_url_in_new_tab = move(handler);
    }
    void set_open_navigation_in_new_tab_handler(
        Function<void(WebView::WebContentPage::NavigationFromPage const&, Web::HTML::ActivateTab, WebView::ViewImplementation const*)> handler)
    {
        m_on_open_navigation_in_new_tab = move(handler);
    }
    void set_download_path_resolver(Function<ByteString(ByteString const&)> resolver)
    {
        m_download_path_resolver = move(resolver);
    }
    void set_auth_read_download_guard(Function<bool(ByteString const&)> guard)
    {
        m_auth_read_download_guard = move(guard);
    }
    // RAV-57 M6: the multiple-downloads gate, asked before a download's path is chosen, with its
    // URL and the view whose page started it (pins/ladybird-patches/0001-download-request-hook.patch).
    // True saves it; false skips it (the engine starts nothing, so nothing reaches the disk).
    using DownloadGate = Function<bool(DownloadOrigin const&, URL::URL const&, ByteString const& suggested_filename)>;
    void set_download_gate(DownloadGate gate)
    {
        m_download_gate = move(gate);
    }
    // RAV-471: External desktop app scheme resolver (x-scheme-handler/*).
    using ExternalUrlHandlerResolver = Function<void(URL::URL const&, WebView::ExternalURLHandlerCallback)>;
    void set_external_url_handler_resolver(ExternalUrlHandlerResolver resolver)
    {
        m_external_url_handler_resolver = move(resolver);
    }
    // RAV-98 (S3): Ravel's own [privacy].update_lists_daily opt-in is the only path allowed to
    // enable automatic filter-list updates and background networking; crash-report sending and
    // Ladybird update checks always stay off even if engine settings change at runtime.
    void set_filter_list_updates_allowed(bool allowed);

private:
    class ZeroTelemetrySettingsObserver;
    RavelWebApplication(
        ByteString ladybird_libexec_dir,
        EventLoopMode loop_mode,
        ProcessCoordination coordination,
        RestoreSessionCookies restore_session_cookies = RestoreSessionCookies::No);

    Core::EventLoop& create_platform_event_loop() override;
    void create_platform_actions() override;
    bool should_coordinate_browser_process() const override
    {
        return m_process_coordination == ProcessCoordination::Enabled;
    }
    bool supports_private_browsing_windows() const override { return true; }

    Optional<Gfx::GpuDeviceIdentity> platform_presentation_gpu_device() const override;
    Vector<u64> platform_presentation_drm_format_modifiers() const override;
    bool platform_reports_scroll_momentum() const override;

    Optional<WebView::ViewImplementation&> active_web_view() const override;
    Web::CSS::PreferredColorScheme interface_color_scheme() const override { return m_preferred_color_scheme; }
    void open_url_in_new_tab(URL::URL const&, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view = nullptr) const override;
    void open_url_in_new_window(URL::URL const&, WebView::IsPrivate) override;
    void open_navigation_in_new_tab(WebView::WebContentPage::NavigationFromPage, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view = nullptr) const override;
    void open_navigation_in_new_window(WebView::WebContentPage::NavigationFromPage, WebView::IsPrivate) override;
    void resolve_external_url_handler(URL::URL const&, WebView::ExternalURLHandlerCallback) const override;
    void display_error_dialog(StringView error_message) const override;

    bool supports_clipboard_type(ClipboardType) const override;
    Utf16String clipboard_text(ClipboardType = ClipboardType::Text) const override;
    void set_clipboard_text(String, ClipboardType = ClipboardType::Text) override;
    Web::Clipboard::SystemClipboardItem clipboard_item() const override;
    void read_clipboard_text(ClipboardType, Function<void(Utf16String)>) const override;
    void read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)>) const override;
    void insert_clipboard_item(Web::Clipboard::SystemClipboardItem) override;

    ErrorOr<LexicalPath> default_path_for_downloaded_file(ByteString const& file) const override;
    ErrorOr<LexicalPath> choose_download_destination(DownloadOrigin const&, URL::URL const&, ByteString const& suggested_filename) const override;
    ErrorOr<LexicalPath> resolve_download_path(ByteString const& file) const;
    NonnullRefPtr<Core::Promise<ByteString>> ask_user_for_download_path(ByteString const& file) const override;
    void display_download_confirmation_dialog(StringView download_name, LexicalPath const& path) const override;

    void enforce_zero_telemetry_defaults();
    void install_zero_telemetry_observer();

    EventLoopMode m_event_loop_mode { EventLoopMode::QtGui };
    ProcessCoordination m_process_coordination { ProcessCoordination::Isolated };
    RestoreSessionCookies m_restore_session_cookies { RestoreSessionCookies::No };
    bool m_allow_filter_list_updates { false };
    bool m_enforcing_zero_telemetry { false };
    OwnPtr<ZeroTelemetrySettingsObserver> m_zero_telemetry_observer;
    Web::CSS::PreferredColorScheme m_preferred_color_scheme { Web::CSS::PreferredColorScheme::Dark };
    bool m_has_synced_preferred_motion { false };
    Web::CSS::PreferredMotion m_last_synced_preferred_motion { Web::CSS::PreferredMotion::Auto };
    WebView::ViewImplementation* m_active_view { nullptr };
    Function<void(URL::URL const&, Web::HTML::ActivateTab, WebView::ViewImplementation const*)> m_on_open_url_in_new_tab;
    Function<void(WebView::WebContentPage::NavigationFromPage const&, Web::HTML::ActivateTab, WebView::ViewImplementation const*)> m_on_open_navigation_in_new_tab;
    Function<ByteString(ByteString const&)> m_download_path_resolver;
    Function<bool(ByteString const&)> m_auth_read_download_guard;
    DownloadGate m_download_gate;
    ExternalUrlHandlerResolver m_external_url_handler_resolver;
};

}
