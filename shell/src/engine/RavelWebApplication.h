#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/Optional.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibURL/URL.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebView/Application.h>

#include <QColor>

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

    static ErrorOr<ByteString> resolve_ladybird_libexec_dir();
    static QColor resolve_selection_accent(QColor const& preferredAccent);
    static ErrorOr<Core::AnonymousBuffer> load_default_system_theme();
    static ErrorOr<Core::AnonymousBuffer> load_system_theme(bool dark, QColor const& accentColor = QColor());
    static Web::Clipboard::SystemClipboardItem read_qt_clipboard_item();
    static void write_qt_clipboard_item(Web::Clipboard::SystemClipboardItem const& item);

    ~RavelWebApplication() override;

    void set_preferred_color_scheme(Web::CSS::PreferredColorScheme scheme) { m_preferred_color_scheme = scheme; }
    Web::CSS::PreferredColorScheme preferred_color_scheme() const { return m_preferred_color_scheme; }

    void set_active_view(WebView::ViewImplementation* view) { m_active_view = view; }
    void clear_active_view(WebView::ViewImplementation* view)
    {
        if (m_active_view == view)
            m_active_view = nullptr;
    }
    void set_open_url_handler(Function<void(URL::URL const&)> handler) { m_on_open_url = move(handler); }
    void set_open_url_in_new_tab_handler(
        Function<void(URL::URL const&, Web::HTML::ActivateTab, WebView::ViewImplementation const*)> handler)
    {
        m_on_open_url_in_new_tab = move(handler);
    }
    void set_download_path_resolver(Function<ByteString(ByteString const&)> resolver)
    {
        m_download_path_resolver = move(resolver);
    }
    void set_auth_read_download_guard(Function<bool(ByteString const&)> guard)
    {
        m_auth_read_download_guard = move(guard);
    }
    // RAV-57 M6: the multiple-downloads gate. Asked before the path resolver: Proceed (resolve
    // as usual), Cancel, or Hold at the path it gives (one that can't be written, so nothing
    // reaches the disk; the gate learns the URL when the download is added and fails).
    struct DownloadGateAnswer {
        enum class Kind : u8 {
            Proceed,
            Cancel,
            Hold,
        };
        Kind kind { Kind::Proceed };
        ByteString hold_path;
    };
    void set_download_gate(Function<DownloadGateAnswer(ByteString const&)> gate)
    {
        m_download_gate = move(gate);
    }

private:
    RavelWebApplication(ByteString ladybird_libexec_dir, EventLoopMode loop_mode, ProcessCoordination coordination);

    Core::EventLoop& create_platform_event_loop() override;
    void create_platform_actions() override;
    bool should_coordinate_browser_process() const override
    {
        return m_process_coordination == ProcessCoordination::Enabled;
    }
    bool supports_private_browsing_windows() const override { return true; }

    Optional<Gfx::GpuDeviceIdentity> platform_presentation_gpu_device() const override;
    Vector<u64> platform_presentation_drm_format_modifiers() const override;

    Optional<WebView::ViewImplementation&> active_web_view() const override;
    Web::CSS::PreferredColorScheme interface_color_scheme() const override { return m_preferred_color_scheme; }
    void open_url_in_new_tab(URL::URL const&, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view = nullptr) const override;
    void open_url_in_new_window(URL::URL const&, WebView::IsPrivate) override;
    void open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor, Web::HTML::ActivateTab, WebView::ViewImplementation const* source_view = nullptr) const override;
    void open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor, WebView::IsPrivate) override;

    bool supports_clipboard_type(ClipboardType) const override;
    Utf16String clipboard_text(ClipboardType = ClipboardType::Text) const override;
    void set_clipboard_text(String, ClipboardType = ClipboardType::Text) override;
    Web::Clipboard::SystemClipboardItem clipboard_item() const override;
    void read_clipboard_text(ClipboardType, Function<void(Utf16String)>) const override;
    void read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)>) const override;
    void insert_clipboard_item(Web::Clipboard::SystemClipboardItem) override;

    ErrorOr<LexicalPath> default_path_for_downloaded_file(ByteString const& file) const override;
    NonnullRefPtr<Core::Promise<ByteString>> ask_user_for_download_path(ByteString const& file) const override;
    void display_download_confirmation_dialog(StringView download_name, LexicalPath const& path) const override;

    void enforce_zero_telemetry_defaults();

    EventLoopMode m_event_loop_mode { EventLoopMode::QtGui };
    ProcessCoordination m_process_coordination { ProcessCoordination::Isolated };
    Web::CSS::PreferredColorScheme m_preferred_color_scheme { Web::CSS::PreferredColorScheme::Dark };
    WebView::ViewImplementation* m_active_view { nullptr };
    Function<void(URL::URL const&)> m_on_open_url;
    Function<void(URL::URL const&, Web::HTML::ActivateTab, WebView::ViewImplementation const*)> m_on_open_url_in_new_tab;
    Function<ByteString(ByteString const&)> m_download_path_resolver;
    Function<bool(ByteString const&)> m_auth_read_download_guard;
    Function<DownloadGateAnswer(ByteString const&)> m_download_gate;
};

}
