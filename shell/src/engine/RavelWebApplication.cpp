#include "RavelWebApplication.h"

#include "EventLoopManagerQt.h"
#include "StringUtils.h"
#include "WaylandGpu.h"

#include <AK/LexicalPath.h>
#include <AK/Vector.h>
#include <LibCore/Environment.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibGfx/SystemTheme.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/UpdateCheck.h>
#include <LibWebView/ViewImplementation.h>

#include <QBuffer>
#include <QClipboard>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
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

ErrorOr<Core::AnonymousBuffer> RavelWebApplication::load_default_system_theme()
{
    auto const theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    return Gfx::load_system_theme(theme_path.string());
}

ErrorOr<Core::AnonymousBuffer> RavelWebApplication::load_system_theme(bool dark)
{
    if (dark) {
        auto const dark_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Dark.ini"sv);
        if (FileSystem::exists(dark_path.string())) {
            if (auto loaded = Gfx::load_system_theme(dark_path.string()); !loaded.is_error())
                return loaded;
        }
    }
    return load_default_system_theme();
}

RavelWebApplication::RavelWebApplication(
    ByteString ladybird_libexec_dir,
    EventLoopMode loop_mode,
    ProcessCoordination coordination)
    : WebView::Application(move(ladybird_libexec_dir))
    , m_event_loop_mode(loop_mode)
    , m_process_coordination(coordination)
{
}

RavelWebApplication::~RavelWebApplication() = default;

Core::EventLoop& RavelWebApplication::create_platform_event_loop()
{
    if (!should_coordinate_browser_process())
        enforce_zero_telemetry_defaults();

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
    enforce_zero_telemetry_defaults();
}

void RavelWebApplication::enforce_zero_telemetry_defaults()
{
    // Zero-telemetry guardrail (AGENTS.md): disable upstream Ladybird's
    // UpdateChecker so it never pings download.ladybird.org/releases.json,
    // and keep crash report submission disabled.
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    settings().set_update_checks_enabled(false);
    if (auto* checker = update_checker())
        checker->settings_changed();
#endif
    settings().set_crash_report_sending(WebView::CrashReportSending::NeverSend);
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
    if (m_on_open_url_in_new_tab)
        m_on_open_url_in_new_tab(url, activate_tab, source_view);
    else if (m_on_open_url)
        m_on_open_url(url);
    else if (m_active_view)
        m_active_view->load_from_browser_ui(url);
}

void RavelWebApplication::open_url_in_new_window(URL::URL const& url, WebView::IsPrivate)
{
    if (m_on_open_url_in_new_tab)
        m_on_open_url_in_new_tab(url, Web::HTML::ActivateTab::Yes, m_active_view);
    else if (m_on_open_url)
        m_on_open_url(url);
    else if (m_active_view)
        m_active_view->load_from_browser_ui(url);
}

void RavelWebApplication::open_navigation_in_new_tab(
    Web::HTML::PreparedNavigationDescriptor navigation,
    Web::HTML::ActivateTab activate_tab,
    WebView::ViewImplementation const* source_view) const
{
    open_url_in_new_tab(navigation.url, activate_tab, source_view);
}

void RavelWebApplication::open_navigation_in_new_window(
    Web::HTML::PreparedNavigationDescriptor navigation,
    WebView::IsPrivate is_private)
{
    open_url_in_new_window(navigation.url, is_private);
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
