#include "RavelWebApplication.h"

#include "EngineSettings.h"
#include "EventLoopManagerQt.h"
#include "StringUtils.h"
#include "WaylandGpu.h"
#include "model/UrlDisplayParts.h"

#include <AK/Format.h>
#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <AK/Vector.h>
#include <LibCore/Environment.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibGfx/Palette.h>
#include <LibGfx/SystemTheme.h>
#include <LibWebCommon/CSS/SystemColor.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/UpdateCheck.h>
#include <LibWebView/ViewImplementation.h>

#include <QBuffer>
#include <QClipboard>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <QPalette>
#include <QSet>

#include <unistd.h>

namespace Ravel {

namespace {

bool has_required_helpers(ByteString const& dir)
{
    static constexpr AK::StringView modern_required[] = {
        "ladybird-render"sv,
        "ladybird-net"sv,
        "ladybird-gpu"sv,
    };
    static constexpr AK::StringView legacy_required[] = {
        "WebContent"sv,
        "RequestServer"sv,
        "Compositor"sv,
    };

    if (!FileSystem::is_directory(dir))
        return false;

    auto has_all = [&](auto const& names) {
        for (auto const helper : names) {
            auto const candidate = LexicalPath::join(dir, helper).string();
            if (::access(candidate.characters(), X_OK) != 0)
                return false;
        }
        return true;
    };

    return has_all(modern_required) || has_all(legacy_required);
}

}

ErrorOr<ByteString> RavelWebApplication::resolve_ladybird_libexec_dir()
{
    Vector<ByteString> candidates;

    if (auto env_libexec = Core::Environment::get("LADYBIRD_LIBEXEC_DIR"sv); env_libexec.has_value() && !env_libexec->is_empty())
        candidates.append(ByteString(*env_libexec));

    if (auto env_sdk = Core::Environment::get("LADYBIRD_SDK_DIR"sv); env_sdk.has_value() && !env_sdk->is_empty())
        candidates.append(LexicalPath::join(*env_sdk, "libexec"sv).string());

    if (auto env_prefix = Core::Environment::get("LADYBIRD_PREFIX"sv); env_prefix.has_value() && !env_prefix->is_empty())
        candidates.append(LexicalPath::join(*env_prefix, "libexec"sv).string());

    if (auto exe = Core::System::current_executable_path(); !exe.is_error()) {
        auto const exe_dir = LexicalPath(exe.value()).parent();
        candidates.append(LexicalPath::join(exe_dir.string(), "libexec"sv).string());
        candidates.append(LexicalPath::join(exe_dir.parent().string(), "libexec"sv).string());
    }

#ifdef RAVEL_DEFAULT_LADYBIRD_LIBEXEC_DIR
    candidates.append(ByteString(RAVEL_DEFAULT_LADYBIRD_LIBEXEC_DIR));
#endif

    for (auto const& candidate : candidates) {
        if (has_required_helpers(candidate))
            return candidate;
    }

    return Error::from_string_literal(
        "Unable to locate Ladybird helper binaries (ladybird-render/WebContent, ladybird-net/RequestServer, ladybird-gpu/Compositor). "
        "Set LADYBIRD_LIBEXEC_DIR or run inside 'nix develop'.");
}

QColor RavelWebApplication::resolve_selection_accent(QColor const& preferredAccent)
{
    auto isUsableHighlight = [](QColor const& c) -> bool {
        if (!c.isValid() || c.alpha() == 0)
            return false;
        // Reject near-black, near-white, or washed-out gray accents that disappear on dark/light pages.
        float const l = c.lightnessF();
        float const s = c.saturationF();
        return l >= 0.22f && l <= 0.90f && s >= 0.12f;
    };

    if (isUsableHighlight(preferredAccent)) {
        QColor opaque = preferredAccent;
        opaque.setAlpha(255);
        return opaque;
    }

    if (QGuiApplication::instance()) {
        QColor const qtHighlight = QGuiApplication::palette().color(QPalette::Active, QPalette::Highlight);
        if (isUsableHighlight(qtHighlight)) {
            QColor opaque = qtHighlight;
            opaque.setAlpha(255);
            return opaque;
        }
    }

    // Crisp fallback blue matching Ladybird Qt / KDE highlight when accent is unset or low-contrast.
    return QColor(0x3d, 0xae, 0xe9);
}

ErrorOr<Core::AnonymousBuffer> RavelWebApplication::load_default_system_theme()
{
    auto const theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    return Gfx::load_system_theme(theme_path.string());
}

ErrorOr<Core::AnonymousBuffer> RavelWebApplication::load_system_theme(bool dark, QColor const& accentColor)
{
    Core::AnonymousBuffer theme;
    bool loadedDark = false;
    if (dark) {
        auto const dark_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Dark.ini"sv);
        if (FileSystem::exists(dark_path.string())) {
            if (auto loaded = Gfx::load_system_theme(dark_path.string()); !loaded.is_error()) {
                theme = loaded.release_value();
                loadedDark = true;
            }
        }
    }
    if (!loadedDark)
        theme = TRY(load_default_system_theme());

    // Mirror upstream Ladybird UI/Qt/WebContentView.cpp::make_system_theme_from_qt_palette:
    // Raw Dark.ini ships DarkSelection=#14141a (invisible on dark sites like Reddit #0e1113)
    // and Default.ini ships opaque brown LightSelection=#84351a. Populate high-contrast
    // Selection / LightSelection / DarkSelection / InactiveSelection from the active accent.
    auto palette_impl = Gfx::PaletteImpl::create_with_anonymous_buffer(theme);
    Gfx::Palette palette(move(palette_impl));

    auto selection_color = [](QColor const& highlight, Web::CSS::PreferredColorScheme color_scheme) -> Gfx::Color {
        auto color = Gfx::Color::from_bgra(highlight.rgba());
        if (color.alpha() < 255)
            return color;
        if (color_scheme == Web::CSS::PreferredColorScheme::Dark) {
            auto canvas = Web::CSS::SystemColor::canvas(color_scheme);
            auto selection = canvas.blend(Web::CSS::SystemColor::transform_selection_background_color(color, color_scheme));
            if (Web::CSS::SystemColor::canvas_text(color_scheme).contrast_ratio(selection) >= 4.5)
                return color;
            return color.with_alpha(115); // 45%
        }
        if (highlight.lightnessF() < 0.75f)
            return color.with_alpha(77); // 30%
        return color;
    };

    QColor const activeHighlight = resolve_selection_accent(accentColor);
    auto const scheme = dark ? Web::CSS::PreferredColorScheme::Dark : Web::CSS::PreferredColorScheme::Light;
    palette.set_color(Gfx::ColorRole::Accent, Gfx::Color::from_bgra(activeHighlight.rgba()));
    palette.set_color(Gfx::ColorRole::Selection, selection_color(activeHighlight, scheme));
    palette.set_color(Gfx::ColorRole::LightSelection, selection_color(activeHighlight, Web::CSS::PreferredColorScheme::Light));
    palette.set_color(Gfx::ColorRole::DarkSelection, selection_color(activeHighlight, Web::CSS::PreferredColorScheme::Dark));
    palette.set_color(
        Gfx::ColorRole::InactiveSelection,
        dark ? Gfx::Color(0x60, 0x60, 0x60) : Gfx::Color(0xd4, 0xd4, 0xd4));
    palette.set_flag(Gfx::FlagRole::IsDark, dark);

    return theme;
}

class RavelWebApplication::ZeroTelemetrySettingsObserver final : public WebView::SettingsObserver {
public:
    AK_ALLOC_WITH_KMALLOC;

    ZeroTelemetrySettingsObserver(RavelWebApplication& app, WebView::Settings& settings)
        : WebView::SettingsObserver(settings)
        , m_app(app)
    {
    }

private:
    void crash_report_sending_changed() override { m_app.enforce_zero_telemetry_defaults(); }
    void background_networking_settings_changed() override { m_app.enforce_zero_telemetry_defaults(); }
    void content_blocker_settings_changed() override { m_app.enforce_zero_telemetry_defaults(); }
    void config_variable_changed(WebView::ConfigVariableID) override { m_app.enforce_zero_telemetry_defaults(); }

    RavelWebApplication& m_app;
};

RavelWebApplication::RavelWebApplication(
    ByteString ladybird_libexec_dir,
    EventLoopMode loop_mode,
    ProcessCoordination coordination,
    RestoreSessionCookies restore_session_cookies)
    : WebView::Application(move(ladybird_libexec_dir))
    , m_event_loop_mode(loop_mode)
    , m_process_coordination(coordination)
    , m_restore_session_cookies(restore_session_cookies)
{
}

RavelWebApplication::~RavelWebApplication()
{
    m_zero_telemetry_observer.clear();
}

Core::EventLoop& RavelWebApplication::create_platform_event_loop()
{
    if (!should_coordinate_browser_process()) {
        install_zero_telemetry_observer();
        enforce_zero_telemetry_defaults();
        // RAV-81: runs after Settings::create() and before launch_services() opens CookieJar, so
        // Ladybird chooses PreviousSessionCookies::Restore only when Ravel will restore tabs.
        JsonObject session;
        session.set("restorePreviousSession"sv, m_restore_session_cookies == RestoreSessionCookies::Yes);
        EngineSettings::change(settings(), session);
    }

    if (m_event_loop_mode == EventLoopMode::QtGui) {
        Core::EventLoopManager::install(*new EventLoopManagerQt);
        auto& event_loop = WebView::Application::create_platform_event_loop();
        static_cast<EventLoopImplementationQt&>(event_loop.impl()).set_main_loop();
        return event_loop;
    }

    return WebView::Application::create_platform_event_loop();
}

void RavelWebApplication::create_platform_actions()
{
    install_zero_telemetry_observer();
    enforce_zero_telemetry_defaults();
}

void RavelWebApplication::install_zero_telemetry_observer()
{
    if (!m_zero_telemetry_observer)
        m_zero_telemetry_observer = adopt_own(*new ZeroTelemetrySettingsObserver(*this, settings()));
}

void RavelWebApplication::set_filter_list_updates_allowed(bool allowed)
{
    m_allow_filter_list_updates = allowed;
    enforce_zero_telemetry_defaults();
}

void RavelWebApplication::enforce_zero_telemetry_defaults()
{
    if (m_enforcing_zero_telemetry)
        return;
    m_enforcing_zero_telemetry = true;
    ScopeGuard clear_guard = [this] { m_enforcing_zero_telemetry = false; };

    // Zero-telemetry guardrail (AGENTS.md, RAV-98 S3): disable upstream Ladybird's
    // UpdateChecker so it never pings download.ladybird.org/releases.json, keep crash
    // report submission disabled, and keep automatic filter-list downloads & background
    // networking off unless Ravel's own [privacy].update_lists_daily opt-in is enabled.
    bool const allow_filter_updates = m_allow_filter_list_updates;
    JsonObject features;
    features.set("contentBlockerSubscriptionUpdates"sv, allow_filter_updates);
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    features.set("updateChecks"sv, false);
#endif
    JsonObject background_networking;
    background_networking.set("enabled"sv, allow_filter_updates);
    background_networking.set("features"sv, move(features));
    JsonObject locks;
    locks.set("backgroundNetworking"sv, move(background_networking));
    locks.set("crashReportSending"sv, "never"sv);
    EngineSettings::change(settings(), locks);

    // Ladybird ignores a name it doesn't know, so look at what it decides by. If a lock didn't hold, nothing may use
    // the network in the background at all, filter lists included.
    bool background_locks_hold = allow_filter_updates || !settings().automatic_filter_list_updates_allowed();
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    background_locks_hold = background_locks_hold && !settings().automatic_update_checks_allowed();
#endif
    if (!background_locks_hold) {
        warnln("ravel-shell: Ladybird didn't take Ravel's background network settings, so background networking is off");
        settings().set_background_networking_enabled(false);
    }
    if (settings().crash_report_sending() != WebView::CrashReportSending::NeverSend)
        warnln("ravel-shell: Ladybird didn't take Ravel's setting to never send crash reports");

#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    if (auto* checker = update_checker())
        checker->settings_changed();
#endif
}

Optional<Gfx::GpuDeviceIdentity> RavelWebApplication::platform_presentation_gpu_device() const
{
    if (m_event_loop_mode != EventLoopMode::QtGui)
        return {};
    return presentation_gpu_device();
}

Vector<u64> RavelWebApplication::platform_presentation_drm_format_modifiers() const
{
    if (m_event_loop_mode != EventLoopMode::QtGui)
        return {};
    return presentation_drm_format_modifiers();
}

bool RavelWebApplication::platform_reports_scroll_momentum_for_qt_platform(QStringView platform_name)
{
    // Mirror upstream UI/Qt/Application.cpp:1251 — only Qt on macOS sends native momentum wheel
    // events; Linux/Wayland/X11 need Ladybird's compositor ScrollFlingController so touchpad flicks glide.
    return platform_name == u"cocoa";
}

bool RavelWebApplication::platform_reports_scroll_momentum() const
{
    if (!QGuiApplication::instance())
        return false;
    return platform_reports_scroll_momentum_for_qt_platform(QGuiApplication::platformName());
}

Web::CSS::PreferredMotion RavelWebApplication::preferred_motion_for_reduces_motion(bool reduces_motion)
{
    return reduces_motion ? Web::CSS::PreferredMotion::Reduce : Web::CSS::PreferredMotion::NoPreference;
}

void RavelWebApplication::sync_preferred_motion(bool reduces_motion)
{
    auto const target = preferred_motion_for_reduces_motion(reduces_motion);
    if (m_has_synced_preferred_motion && m_last_synced_preferred_motion == target)
        return;
    m_has_synced_preferred_motion = true;
    m_last_synced_preferred_motion = target;
    set_preferred_motion(target);
}

Optional<WebView::ViewImplementation&> RavelWebApplication::active_web_view() const
{
    if (m_active_view)
        return *m_active_view;
    return {};
}

void RavelWebApplication::open_url_in_new_tab(
    URL::URL const& url,
    Web::HTML::ActivateTab activate_tab,
    WebView::ViewImplementation const* source_view) const
{
    if (is_blocked_about_webui_url(qstring_from_ak_string(url.serialize())))
        return;
    if (m_on_open_url_in_new_tab)
        m_on_open_url_in_new_tab(url, activate_tab, source_view);
    else if (m_active_view)
        m_active_view->load_from_browser_ui(url);
}

void RavelWebApplication::open_url_in_new_window(URL::URL const& url, WebView::IsPrivate)
{
    if (is_blocked_about_webui_url(qstring_from_ak_string(url.serialize())))
        return;
    if (m_on_open_url_in_new_tab)
        m_on_open_url_in_new_tab(url, Web::HTML::ActivateTab::Yes, m_active_view);
    else if (m_active_view)
        m_active_view->load_from_browser_ui(url);
}

void RavelWebApplication::open_navigation_in_new_tab(
    WebView::WebContentPage::NavigationFromPage navigation,
    Web::HTML::ActivateTab activate_tab,
    WebView::ViewImplementation const* source_view) const
{
    if (is_blocked_about_webui_url(qstring_from_ak_string(navigation.descriptor.url.serialize())))
        return;
    if (m_on_open_navigation_in_new_tab) {
        m_on_open_navigation_in_new_tab(navigation, activate_tab, source_view);
        return;
    }
    open_url_in_new_tab(navigation.descriptor.url, activate_tab, source_view);
}

void RavelWebApplication::open_navigation_in_new_window(
    WebView::WebContentPage::NavigationFromPage navigation,
    WebView::IsPrivate is_private)
{
    open_url_in_new_window(navigation.descriptor.url, is_private);
}

void RavelWebApplication::resolve_external_url_handler(
    URL::URL const& url,
    WebView::ExternalURLHandlerCallback callback) const
{
    if (!callback)
        return;
    if (m_external_url_handler_resolver) {
        m_external_url_handler_resolver(url, move(callback));
        return;
    }
    callback(nullptr);
}

ByteString RavelWebApplication::sanitize_error_dialog_message(StringView error_message)
{
    // RAV-471: Never leak raw URLs, opaque scheme targets, fragments (#access_token=...),
    // query strings (?code=...), or userinfo (user:pass@...) into logs or stderr.
    bool has_sensitive = error_message.contains(':')
        || error_message.contains('?')
        || error_message.contains('#')
        || error_message.contains('@');
    if (!has_sensitive) {
        for (char c : error_message) {
            unsigned char const u = static_cast<unsigned char>(c);
            if (u < 0x20 || u == 0x7f) {
                has_sensitive = true;
                break;
            }
        }
    }
    if (has_sensitive
        || error_message.contains("external"sv, CaseSensitivity::CaseInsensitive)
        || error_message.contains("application is registered"sv, CaseSensitivity::CaseInsensitive)) {
        return "ravel-shell: unable to open external link"sv;
    }
    return ByteString(error_message);
}

void RavelWebApplication::display_error_dialog(StringView error_message) const
{
    warnln("{}", sanitize_error_dialog_message(error_message));
}

Web::Clipboard::SystemClipboardItem RavelWebApplication::read_qt_clipboard_item()
{
    Web::Clipboard::SystemClipboardItem item;
    if (!QGuiApplication::instance())
        return item;
    auto const* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return item;
    QMimeData const* mimeData = clipboard->mimeData(QClipboard::Clipboard);
    if (!mimeData)
        return item;

    QSet<QString> addedTypes;
    auto appendRepresentation = [&](QString const& mimeType, QByteArray const& bytes) {
        if (mimeType.isEmpty() || addedTypes.contains(mimeType))
            return;
        addedTypes.insert(mimeType);
        item.system_clipboard_representations.append(Web::Clipboard::SystemClipboardRepresentation {
            .name = ak_string_from_qstring(mimeType),
            .data = ByteString(bytes.constData(), static_cast<size_t>(bytes.size())),
        });
    };

    if (mimeData->hasText()) {
        appendRepresentation(QStringLiteral("text/plain"), mimeData->text().toUtf8());
    } else if (mimeData->hasFormat(QStringLiteral("text/plain"))) {
        appendRepresentation(QStringLiteral("text/plain"), mimeData->data(QStringLiteral("text/plain")));
    } else if (mimeData->hasFormat(QStringLiteral("text/plain;charset=utf-8"))) {
        appendRepresentation(QStringLiteral("text/plain"), mimeData->data(QStringLiteral("text/plain;charset=utf-8")));
    }

    if (mimeData->hasHtml()) {
        appendRepresentation(QStringLiteral("text/html"), mimeData->html().toUtf8());
    } else if (mimeData->hasFormat(QStringLiteral("text/html"))) {
        appendRepresentation(QStringLiteral("text/html"), mimeData->data(QStringLiteral("text/html")));
    }

    if (mimeData->hasFormat(QStringLiteral("image/png"))) {
        QByteArray const png = mimeData->data(QStringLiteral("image/png"));
        if (!png.isEmpty())
            appendRepresentation(QStringLiteral("image/png"), png);
    } else if (mimeData->hasImage()) {
        QImage const img = qvariant_cast<QImage>(mimeData->imageData());
        if (!img.isNull()) {
            QByteArray pngBytes;
            QBuffer buffer(&pngBytes);
            if (buffer.open(QIODevice::WriteOnly) && img.save(&buffer, "PNG") && !pngBytes.isEmpty())
                appendRepresentation(QStringLiteral("image/png"), pngBytes);
        }
    }

    for (QString const& fmt : mimeData->formats()) {
        if (addedTypes.contains(fmt))
            continue;
        if (fmt == QStringLiteral("application/x-qt-image")
            || fmt.startsWith(QStringLiteral("text/plain;"), Qt::CaseInsensitive)
            || fmt.startsWith(QStringLiteral("text/html;"), Qt::CaseInsensitive)) {
            continue;
        }
        // Preserve standard MIME types and web custom formats (`web ...`) while skipping X11 atoms.
        if (!fmt.contains(QLatin1Char('/')))
            continue;
        QByteArray const raw = mimeData->data(fmt);
        if (!raw.isEmpty())
            appendRepresentation(fmt, raw);
    }

    return item;
}

void RavelWebApplication::write_qt_clipboard_item(Web::Clipboard::SystemClipboardItem const& item)
{
    if (!QGuiApplication::instance())
        return;
    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return;

    auto* mime = new QMimeData();
    bool addedAny = false;
    for (auto const& rep : item.system_clipboard_representations) {
        if (!rep.data.has<ByteString>())
            continue;
        auto const& bytes = rep.data.get<ByteString>();
        QString const mimeType = qstring_from_ak_string(rep.name);
        if (mimeType.isEmpty())
            continue;
        QByteArray const raw(bytes.characters(), static_cast<qsizetype>(bytes.length()));
        if (mimeType == QStringLiteral("text/plain")) {
            mime->setText(QString::fromUtf8(raw));
            addedAny = true;
        } else if (mimeType == QStringLiteral("text/html")) {
            mime->setHtml(QString::fromUtf8(raw));
            addedAny = true;
        } else if (mimeType == QStringLiteral("image/png")) {
            QImage img;
            if (img.loadFromData(raw, "PNG"))
                mime->setImageData(img);
            mime->setData(mimeType, raw);
            addedAny = true;
        } else {
            mime->setData(mimeType, raw);
            addedAny = true;
        }
    }

    if (addedAny)
        clipboard->setMimeData(mime, QClipboard::Clipboard);
    else
        delete mime;
}

bool RavelWebApplication::supports_clipboard_type(ClipboardType type) const
{
    if (!QGuiApplication::instance())
        return false;
    auto const* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;
    return type == ClipboardType::Text || clipboard->supportsSelection();
}

Utf16String RavelWebApplication::clipboard_text(ClipboardType type) const
{
    if (!QGuiApplication::instance())
        return {};
    auto const* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return {};
    auto const mode = (type == ClipboardType::Selection && clipboard->supportsSelection())
        ? QClipboard::Selection
        : QClipboard::Clipboard;
    return utf16_string_from_qstring(clipboard->text(mode));
}

void RavelWebApplication::set_clipboard_text(String text, ClipboardType type)
{
    if (!QGuiApplication::instance())
        return;
    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return;
    auto const mode = (type == ClipboardType::Selection && clipboard->supportsSelection())
        ? QClipboard::Selection
        : QClipboard::Clipboard;
    clipboard->setText(qstring_from_ak_string(text), mode);
}

Web::Clipboard::SystemClipboardItem RavelWebApplication::clipboard_item() const
{
    if (QGuiApplication::instance() && QGuiApplication::clipboard())
        return read_qt_clipboard_item();
    return WebView::Application::clipboard_item();
}

void RavelWebApplication::read_clipboard_text(ClipboardType type, Function<void(Utf16String)> callback) const
{
    if (!callback)
        return;
    callback(clipboard_text(type));
}

void RavelWebApplication::read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)> callback) const
{
    if (!callback)
        return;
    callback(clipboard_item());
}

void RavelWebApplication::insert_clipboard_item(Web::Clipboard::SystemClipboardItem item)
{
    if (QGuiApplication::instance() && QGuiApplication::clipboard())
        write_qt_clipboard_item(item);
    WebView::Application::insert_clipboard_item(move(item));
}

ErrorOr<LexicalPath> RavelWebApplication::default_path_for_downloaded_file(ByteString const& file) const
{
    if (m_auth_read_download_guard && m_auth_read_download_guard(file))
        return Error::from_errno(ECANCELED);
    return resolve_download_path(file);
}

// A download a page (or the user, through "Download Link") started.
// Not every engine download comes through here: Ladybird's extension downloads (ExtensionDownloads.cpp)
// still call default_path_for_downloaded_file, which has no view and so no gate. Ravel has no
// extensions today; if it gets them, those downloads need the gate too.
ErrorOr<LexicalPath> RavelWebApplication::choose_download_destination(DownloadOrigin const& origin, URL::URL const& url, ByteString const& suggested_filename) const
{
    if (m_auth_read_download_guard && m_auth_read_download_guard(suggested_filename))
        return Error::from_errno(ECANCELED);
    if (m_download_gate && !m_download_gate(origin, url, suggested_filename))
        return Error::from_errno(ECANCELED);
    return resolve_download_path(suggested_filename);
}

ErrorOr<LexicalPath> RavelWebApplication::resolve_download_path(ByteString const& file) const
{
    if (m_download_path_resolver) {
        auto resolved = m_download_path_resolver(file);
        if (!resolved.is_empty())
            return LexicalPath(move(resolved));
    }
    return WebView::Application::default_path_for_downloaded_file(file);
}

NonnullRefPtr<Core::Promise<ByteString>> RavelWebApplication::ask_user_for_download_path(ByteString const& file) const
{
    auto promise = Core::Promise<ByteString>::construct();
    auto path_or_error = default_path_for_downloaded_file(file);
    if (path_or_error.is_error())
        promise->reject(path_or_error.release_error());
    else
        promise->resolve(path_or_error.release_value().string());
    return promise;
}

void RavelWebApplication::display_download_confirmation_dialog(StringView, LexicalPath const&) const
{
    // Handled non-blockingly by Ravel's BottomStrip Downloads indicator & popover.
}

}
