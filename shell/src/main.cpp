#include "actions/ContextActionsManager.h"
#include "automation/AgentBridgeService.h"
#include "automation/AuthReadPolicy.h"
#include "automation/AuthReadService.h"
#include "automation/AutomationServer.h"
#include "boosts/BoostsManager.h"
#include "config/AppIconManager.h"
#include "config/AppIconOverride.h"
#include "config/BuildInfo.h"
#include "config/BrowserDiscovery.h"
#include "config/ChromeResolver.h"
#include "config/FallbackLauncher.h"
#include "config/HostEnvironment.h"
#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "config/SystemThemeBridge.h"
#include "motion/MotionHarness.h"
#include "config/UpdateWatcher.h"
#include "importer/BrowserImportService.h"
#include "importer/ImportSafety.h"
#include "vim/VimHintController.h"
#include "credentials/CredentialManager.h"
#include "credentials/CredentialMatcher.h"
#include "credentials/CredentialTypes.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/ContentBlockerVerify.h"
#include "engine/DmaBufTextureImporter.h"
#include "engine/EmbeddedMetadata.h"
#include "engine/GlassBridge.h"
#include "engine/HeadlessRunner.h"
#include "engine/PrivateSessionKeeper.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/WaylandGpu.h"
#include "engine/WaylandPageSurface.h"
#include "ipc/ShellHandoff.h"
#include "lifecycle/SleepUiVerify.h"
#include "media/MediaSpacesVerify.h"
#include "lifecycle/SmartResumeVerify.h"
#include "engine/DownloadFloodVerify.h"
#include "engine/BeforeUnloadVerify.h"
#include "engine/PageProblemVerify.h"
#include "engine/SelectDropdownVerify.h"
#include "lifecycle/TabLifecycleManager.h"
#include "rules/RulesManager.h"
#include "media/HyprlandPipPlacement.h"
#include "media/MediaController.h"
#include "media/MprisService.h"
#include "media/PipGeometryStore.h"
#include "model/DownloadGuard.h"
#include "model/DownloadsManager.h"
#include "model/HistoryStore.h"
#include "model/PeekGeometryStore.h"
#include "model/SessionStore.h"
#include "model/OpenFileLimit.h"
#include "engine/HelperLauncherDir.h"
#include "model/SettingsRoutes.h"
#include "model/SidebarListModel.h"
#include "model/SitePrefsStore.h"
#include "model/StartPageVerify.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"
#include "palette/PaletteServer.h"
#include "reader/ReaderArticleModel.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibMain/Main.h>
#include <LibWebView/Process.h>
#include <LibWebView/ProcessManager.h>

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QColor>
#include <QCryptographicHash>
#include <QKeyEvent>
#include <QMimeData>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QIcon>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QMutex>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSvgRenderer>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusConnection>
#    include <QDBusInterface>
#    include <QDBusReply>
#endif

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <memory>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <string_view>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <sys/utsname.h>
#include <unistd.h>
#include <vector>

namespace {

enum class HeadlessCliMode {
    None,
    Check,
    Read,
    Snapshot,
    PublicRead,
};

HeadlessCliMode find_headless_arg(int argc, char* argv[], QString& outUrl)
{
    auto match_flag = [&](int& i, std::string_view flag, std::string_view prefix) -> bool {
        std::string_view arg(argv[i]);
        if (arg == flag && i + 1 < argc) {
            outUrl = QString::fromLocal8Bit(argv[i + 1]);
            return true;
        }
        if (arg.starts_with(prefix)) {
            auto value = arg.substr(prefix.size());
            outUrl = QString::fromLocal8Bit(value.data(), static_cast<qsizetype>(value.size()));
            return true;
        }
        return false;
    };

    for (int i = 1; i < argc; ++i) {
        if (match_flag(i, "--headless-check", "--headless-check="))
            return HeadlessCliMode::Check;
        if (match_flag(i, "--headless-public-read", "--headless-public-read="))
            return HeadlessCliMode::PublicRead;
        if (match_flag(i, "--headless-read", "--headless-read="))
            return HeadlessCliMode::Read;
        if (match_flag(i, "--headless-snapshot", "--headless-snapshot="))
            return HeadlessCliMode::Snapshot;
    }
    return HeadlessCliMode::None;
}

QByteArray filter_existing_colon_paths(char const* raw)
{
    if (!raw || raw[0] == '\0')
        return {};
    QStringList kept;
    for (QString const& entry : QString::fromUtf8(raw).split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (QDir(entry).exists() && !kept.contains(entry))
            kept.append(entry);
    }
    return kept.join(QLatin1Char(':')).toUtf8();
}

// Where Ravel's GL/EGL, Vulkan and VA-API drivers come from (RAV-58 bug 1), for
// --print-graphics-info: "system", "bundled", "user (...)" or "none".
QString g_glDriverSource = QStringLiteral("none");
QString g_glDriverRoot;

// Point libglvnd (EGL), the Vulkan loader, VA-API and Mesa at one driver tree. Everything is only
// set when the user hasn't set it.
// System tree (NixOS's /run/opengl-driver): exactly as before RAV-58, with root/share/vulkan/icd.d
// joining XDG_DATA_DIRS (keeping the standard /usr/local/share:/usr/share fallback when unset).
// Bundled tree (ravel-portable's Mesa, forRavelOnly): set for Ravel and its helpers only
// (config/HostEnvironment.h gives host programs their own values back). The Vulkan loader gets
// exactly the bundled ICDs and no implicit layers: the host's ICDs and layers (radv in
// /usr/lib, MangoHud, OBS, Steam's overlay) are built against the host's C library and must not be
// loaded into a Nix process. A variable added here must also go into kRavelOnlyGlVariables in
// shell/tests/test_context_actions.cpp, which checks that no host program gets it.
void use_gl_driver_tree(QString const& root, bool forRavelOnly)
{
    auto put = [forRavelOnly](char const* name, QByteArray const& value) {
        if (forRavelOnly)
            Ravel::HostEnvironment::setForRavelOnly(name, value);
        else
            qputenv(name, value);
    };
    QString const icdDir = root + QStringLiteral("/share/vulkan/icd.d");
    if (!forRavelOnly && QDir(icdDir).exists()) {
        QString xdg = qEnvironmentVariable("XDG_DATA_DIRS");
        if (xdg.trimmed().isEmpty())
            xdg = QStringLiteral("/usr/local/share:/usr/share");
        QStringList parts = xdg.split(QLatin1Char(':'), Qt::SkipEmptyParts);
        if (!parts.contains(root + QStringLiteral("/share"))) {
            parts.append(root + QStringLiteral("/share"));
            put("XDG_DATA_DIRS", parts.join(QLatin1Char(':')).toUtf8());
        }
    }
    if (forRavelOnly && qEnvironmentVariableIsEmpty("VK_DRIVER_FILES") && qEnvironmentVariableIsEmpty("VK_ICD_FILENAMES")) {
        QStringList icds;
        for (QString const& name : QDir(icdDir).entryList({ QStringLiteral("*.json") }, QDir::Files, QDir::Name))
            icds.append(icdDir + QLatin1Char('/') + name);
        if (!icds.isEmpty()) {
            QByteArray const files = icds.join(QLatin1Char(':')).toUtf8();
            put("VK_DRIVER_FILES", files);
            put("VK_ICD_FILENAMES", files); // the name Vulkan loaders before 1.3.207 read
        }
    }
    if (forRavelOnly && qEnvironmentVariableIsEmpty("VK_LOADER_LAYERS_DISABLE"))
        put("VK_LOADER_LAYERS_DISABLE", "~implicit~");
    auto setIfUnset = [&put](char const* name, QString const& dir) {
        if (QDir(dir).exists() && qEnvironmentVariableIsEmpty(name))
            put(name, dir.toUtf8());
    };
    setIfUnset("LIBVA_DRIVERS_PATH", root + QStringLiteral("/lib/dri"));
    setIfUnset("__EGL_VENDOR_LIBRARY_DIRS", root + QStringLiteral("/share/glvnd/egl_vendor.d"));
    setIfUnset("__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS", root + QStringLiteral("/share/egl/egl_external_platform.d"));
    if (forRavelOnly) {
        // Nix's Mesa and libgbm look for their DRI drivers and GBM backend under /run/opengl-driver
        // by default; on a machine without it, point them at the same tree.
        setIfUnset("LIBGL_DRIVERS_PATH", root + QStringLiteral("/lib/dri"));
        setIfUnset("GBM_BACKENDS_PATH", root + QStringLiteral("/lib/gbm"));
    }
}

// NixOS links its drivers at /run/opengl-driver: use them exactly as before. Every other distro has
// nothing there, and a Nix-built libglvnd/Vulkan loader can't load the host's own drivers (they need
// the host's glibc and libstdc++), so Qt got no OpenGL context and aborted. There:
// - ravel-portable's wrapper names Nix's Mesa in RAVEL_FALLBACK_GL_DRIVER_DIR (read here, then
//   removed from the environment): software rendering (llvmpipe/lavapipe) everywhere, and the Mesa
//   GPU drivers (Intel, AMD, nouveau, virtio) talk to the kernel directly;
// - plain .#ravel (lean: what NixOS and RunicOS install) has none, and main() falls back to Qt
//   Quick's software renderer with a notice.
// If the user has already pointed libglvnd somewhere (nixGL), leave it alone.
void apply_gl_driver_env()
{
    QString const bundled = QString::fromLocal8Bit(Ravel::HostEnvironment::takeForRavel("RAVEL_FALLBACK_GL_DRIVER_DIR"));
    QString const system = QStringLiteral("/run/opengl-driver");
    if (QDir(system).exists()) {
        use_gl_driver_tree(system, false);
        g_glDriverSource = QStringLiteral("system");
        g_glDriverRoot = system;
        return;
    }
    if (!qEnvironmentVariableIsEmpty("__EGL_VENDOR_LIBRARY_DIRS") || !qEnvironmentVariableIsEmpty("__EGL_VENDOR_LIBRARY_FILENAMES")) {
        g_glDriverSource = QStringLiteral("user (__EGL_VENDOR_LIBRARY_DIRS/FILENAMES)");
        return;
    }
    if (bundled.isEmpty() || !QDir(bundled + QStringLiteral("/share/glvnd/egl_vendor.d")).exists())
        return;
    use_gl_driver_tree(bundled, true);
    g_glDriverSource = QStringLiteral("bundled");
    g_glDriverRoot = bundled;
}

// NVIDIA's proprietary driver is loaded (its kernel module is). Nix's Mesa can't drive that GPU,
// and the host's libGL from NVIDIA needs the host's C library, so off NixOS Ravel draws with the CPU.
bool nvidia_proprietary_driver_loaded()
{
    return QFileInfo::exists(QStringLiteral("/proc/driver/nvidia"));
}

// When launched directly outside `nix develop` (e.g. `./build/shell/ravel-shell --peek`),
// Nix splits Qt6 QML modules and plugins across separate store paths. Seed the build-time
// search paths ONLY when the corresponding runtime env vars are unset so packaged/distro
// installs remain 100% relocatable (RAV-31).
void apply_standalone_qt_env_fallbacks()
{
#if defined(RAVEL_DEFAULT_QT_PLUGIN_PATH)
    if (qEnvironmentVariableIsEmpty("QT_PLUGIN_PATH")) {
        QByteArray const plugins = filter_existing_colon_paths(RAVEL_DEFAULT_QT_PLUGIN_PATH);
        if (!plugins.isEmpty())
            qputenv("QT_PLUGIN_PATH", plugins);
    }
#endif
#if defined(RAVEL_DEFAULT_QML_IMPORT_PATH)
    if (qEnvironmentVariableIsEmpty("QML_IMPORT_PATH") && qEnvironmentVariableIsEmpty("QML2_IMPORT_PATH")) {
        QByteArray const qmlPaths = filter_existing_colon_paths(RAVEL_DEFAULT_QML_IMPORT_PATH);
        if (!qmlPaths.isEmpty()) {
            qputenv("QML_IMPORT_PATH", qmlPaths);
            qputenv("QML2_IMPORT_PATH", qmlPaths);
        }
    }
#endif
    apply_gl_driver_env();
}

}

int main(int argc, char* argv[])
{
    // Never terminate the browser process on SIGPIPE when an external action or IPC peer closes early.
    ::signal(SIGPIPE, SIG_IGN);
    // RAV-56: raise the soft open-file limit to the hard limit before anything opens files or
    // starts helpers (they inherit it): under systemd the soft limit is 1024, which ran out at
    // about 25 tabs. Then hold back a few descriptors for saving the session.
    {
        auto const fdLimit = Ravel::OpenFileLimit::raiseSoftToHard();
        if (fdLimit.changed)
            Ravel::HostEnvironment::rememberOriginalFileLimit(fdLimit.softBefore); // for programs Ravel starts
        if (fdLimit.changed)
            std::cerr << "ravel-shell: open file limit raised from " << fdLimit.softBefore << " to " << fdLimit.softAfter << "\n";
        else if (fdLimit.error != 0)
            std::cerr << "ravel-shell: could not raise the open file limit (" << std::strerror(fdLimit.error) << "); it stays at " << fdLimit.softAfter << "\n";
        Ravel::OpenFileLimit::armReserve();
    }
    apply_standalone_qt_env_fallbacks();
    // RAV-72: read wrapper-injected build stamp once and unset so helpers/restarts never inherit it.
    Ravel::BuildInfo::initFromEnvironment();
    QString const launchWrapperBinary = Ravel::UpdateWatcher::validatedLaunchWrapperPath(
        QString::fromLocal8Bit(Ravel::HostEnvironment::takeForRavel("RAVEL_LAUNCH_WRAPPER")));
    // Offscreen headless worker modes never create a QGuiApplication or QQuickWindow,
    // ensuring they cannot steal focus or require a display server.
    QString headlessUrl;
    switch (find_headless_arg(argc, argv, headlessUrl)) {
    case HeadlessCliMode::Check:
        return Ravel::run_headless_check(argc > 0 ? argv[0] : "ravel-shell", headlessUrl);
    case HeadlessCliMode::Read:
        return Ravel::run_headless_read(argc > 0 ? argv[0] : "ravel-shell", headlessUrl);
    case HeadlessCliMode::Snapshot:
        return Ravel::run_headless_snapshot(argc > 0 ? argv[0] : "ravel-shell", headlessUrl);
    case HeadlessCliMode::PublicRead:
        return Ravel::run_headless_public_read(argc > 0 ? argv[0] : "ravel-shell", headlessUrl);
    case HeadlessCliMode::None:
        break;
    }

    // RAV-53 §5.2/§5.3: the motion harness drives the animation clock itself, which needs the
    // basic (GUI-thread) render loop. Must be set before the application starts.
    for (int i = 1; i < argc; ++i) {
        std::string_view const arg(argv[i] ? argv[i] : "");
        if (arg == "--verify-motion" || arg == "--record-motion" || arg.starts_with("--record-motion=")) {
            qputenv("QSG_RENDER_LOOP", "basic");
            break;
        }
    }

    QApplication app(argc, argv);
    QString const rawLaunchArg0 = (argc > 0 && argv[0]) ? QFile::decodeName(argv[0]) : QString();
    QString const initialLaunchArg0 = (!rawLaunchArg0.isEmpty() && rawLaunchArg0.contains(QLatin1Char('/')))
        ? QDir::cleanPath(QFileInfo(rawLaunchArg0).absoluteFilePath())
        : rawLaunchArg0;
    QGuiApplication::setApplicationName(QStringLiteral("Ravel"));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("Ravel"));
    QGuiApplication::setOrganizationName(QStringLiteral("Ravel"));
    QGuiApplication::setOrganizationDomain(QStringLiteral("ravelbrowser.com"));
    QGuiApplication::setApplicationVersion(Ravel::BuildInfo::cliVersion());
    QGuiApplication::setDesktopFileName(QStringLiteral("com.ravelbrowser.ravel"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Ravel — Composed for Linux"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption smokeTestOption(
        QStringLiteral("smoke-test"),
        QStringLiteral("Instantiate QML root window, fail on any QML warning/error, and exit cleanly."));
    const QCommandLineOption renderCheckOption(
        QStringLiteral("render-check"),
        QStringLiteral("Load optional [url] (or start page) in RavelWebViewItem, verify a real WebContent frame renders through the Qt Quick scene graph, and exit cleanly."));
    const QCommandLineOption headlessCheckOption(
        QStringLiteral("headless-check"),
        QStringLiteral("Load <url> in an offscreen HeadlessWebView without creating a window and print JSON."),
        QStringLiteral("url"));
    const QCommandLineOption headlessReadOption(
        QStringLiteral("headless-read"),
        QStringLiteral("Load <url> in an offscreen HeadlessWebView and print extracted Markdown as JSON."),
        QStringLiteral("url"));
    const QCommandLineOption headlessPublicReadOption(
        QStringLiteral("headless-public-read"),
        QStringLiteral("Read a PUBLIC http(s) <url> in a fresh signed-out headless profile; local/private hosts and redirects to them are refused (RAV-49)."),
        QStringLiteral("url"));
    const QCommandLineOption headlessSnapshotOption(
        QStringLiteral("headless-snapshot"),
        QStringLiteral("Load <url> in an offscreen HeadlessWebView and print interactive/landmark DOM elements as JSON."),
        QStringLiteral("url"));
    const QCommandLineOption printGraphicsInfoOption(
        QStringLiteral("print-graphics-info"),
        QStringLiteral("Print Wayland dma-buf, Vulkan GPU, and VA-API hardware video diagnostics and exit cleanly."));
    const QCommandLineOption exerciseHoverOverlayOption(
        QStringLiteral("exercise-hover-overlay"),
        QStringLiteral("During --render-check, show, update, and hide the hover preview overlay and verify zero mode switches."));
    const QCommandLineOption verifyRoundedCornersOption(
        QStringLiteral("verify-rounded-corners"),
        QStringLiteral("During --render-check, grab the rendered window framebuffer and assert SDF rounded-corner clipping, orientation, and RGB channel order."));
    const QCommandLineOption verifyFrostedPeekOption(
        QStringLiteral("verify-frosted-peek"),
        QStringLiteral("During --render-check, open and dismiss the floating frosted-glass peek sidebar and verify ShaderEffectSource.live gating and zero GL/QML warnings."));
    const QCommandLineOption verifyHtmlFullscreenOption(
        QStringLiteral("verify-html-fullscreen"),
        QStringLiteral("Verify real end-to-end Ladybird HTML5 requestFullscreen(), Escape exit, and document.exitFullscreen() round-trips without sending desktop input."));
    const QCommandLineOption verifyUnloadOption(
        QStringLiteral("verify-unload"),
        QStringLiteral("Verify real end-to-end tab unload (WebContent/page view teardown) and seamless reload on re-activation."));
    const QCommandLineOption verifyMediaMprisOption(
        QStringLiteral("verify-media-mpris"),
        QStringLiteral("Verify live end-to-end MediaController, session D-Bus MPRIS two-way sync, floating Auto-PiP rendering, and isolated pip-geometry.json 0700/0600 round-trip."));
    const QCommandLineOption verifyPeekOption(
        QStringLiteral("verify-peek"),
        QStringLiteral("Verify Little Arc floating Peek window rendering, isolated Unix IPC handoff (including unsafe scheme rejection), Promote to Space, and clean main-window close."));
    const QCommandLineOption verifyThemeSyncOption(
        QStringLiteral("verify-theme-sync"),
        QStringLiteral("Verify live prefers-color-scheme dark/light sync in real Ladybird WebContent and middle-click folder-inheriting tab creation."));
    const QCommandLineOption verifySettingsOption(
        QStringLiteral("verify-settings"),
        QStringLiteral("Verify native ravel://settings UI, atomic sandboxed persistence, zero WebContent spawn, dark/light/split/narrow/Peek/Zero-Chrome modes, fallback discovery, and shortcut catalog parity."));
    const QCommandLineOption verifyLifecycleOption(
        QStringLiteral("verify-lifecycle"),
        QStringLiteral("Verify two-stage Linux kernel cgroup v2 tab freezing (0.0% CPU, <50ms thaw), exemptions, and Stage-2 PSI 0-RAM discard with safe in-memory snapshot restore."));
    const QCommandLineOption verifyResumeOption(
        QStringLiteral("verify-resume"),
        QStringLiteral("Verify RAV-48 smart resume: an unloaded tab comes back with its video position (paused), scroll, form text and choices and sessionStorage; passwords never kept; POST pages and dropped files block automatic unload; video and scroll survive a sandboxed restart, form text doesn't."));
    const QCommandLineOption verifyMediaSpacesOption(
        QStringLiteral("verify-media-spaces"),
        QStringLiteral("RAV-62: the sidebar media player across Spaces (funnel on its dot at every density, the pause hold, chips, the stack, the strip's media colour); screenshots to $RAVEL_MEDIA_SPACES_SHOT_DIR."));
    const QCommandLineOption verifySleepUiOption(
        QStringLiteral("verify-sleep-ui"),
        QStringLiteral("RAV-48: Sleep menus, the hover memory meter, Settings → Performance and the memory sampler's visibility gate; screenshots to $RAVEL_SLEEP_UI_SHOT_DIR."));
    const QCommandLineOption verifyResumeRestartOption(
        QStringLiteral("verify-resume-restart"),
        QStringLiteral("Internal: one child shell (save|load) of the --verify-resume restart check. Refuses to run outside RAVEL_VERIFY_RESUME_SANDBOX."),
        QStringLiteral("phase"));
    const QCommandLineOption verifyResumeFixtureOption(
        QStringLiteral("verify-resume-fixture"),
        QStringLiteral("Internal: the fixture site base URL for --verify-resume-restart."),
        QStringLiteral("url"));
    const QCommandLineOption verifyResumeLiveOption(
        QStringLiteral("verify-resume-live"),
        QStringLiteral("Smart resume on a real video page (needs network): seek, unload, come back, check the position. Use with --verify-resume-seconds."),
        QStringLiteral("url"));
    const QCommandLineOption verifyResumeSecondsOption(
        QStringLiteral("verify-resume-seconds"),
        QStringLiteral("Video position in seconds for --verify-resume-live (default 761, i.e. 12:41)."),
        QStringLiteral("seconds"),
        QStringLiteral("761"));
    const QCommandLineOption verifyPaletteOption(
        QStringLiteral("verify-palette"),
        QStringLiteral("Verify built-in Ctrl+K CommandPalette, external launcher auto-disable, sub-10ms isolated palette.sock IPC, and live ravel palette CLI E2E."));
    const QCommandLineOption verifyIconsOption(
        QStringLiteral("verify-icons"),
        QStringLiteral("Verify all Wonder Icons (16/20px, dark/light), CurveRenderer readiness, animated micro-motion components under full & reduced motion, and optional contact-sheet PNG capture via RAVEL_ICON_SHEET_DIR."));
    const QCommandLineOption verifyContextActionsOption(
        QStringLiteral("verify-context-actions"),
        QStringLiteral("Verify native frosted web-page right-click context menus, Send-To-Anything JSON stdin delivery without shell injection, Open Link in New Tab, and Copy Markdown Link."));
    const QCommandLineOption verifyAutofillOption(
        QStringLiteral("verify-autofill"),
        QStringLiteral("Verify native login/password/OTP field detection, frosted AutofillPopup, React-compatible credential & TOTP fill, navigation-race abort, plain HTTP refusal, and zero disk/log secret leakage."));
    const QCommandLineOption verifyEssentialsOption(
        QStringLiteral("verify-essentials"),
        QStringLiteral("Verify RAV-35 daily-driver essentials end-to-end: Find-in-Page, Per-Site Zoom, Real Downloads, History & Reopen Closed Tab, Quick Copy URL, and Native File Picker."));
    const QCommandLineOption verifyAuthReadOption(
        QStringLiteral("verify-auth-read"),
        QStringLiteral("Verify RAV-37 signed-in read-only background reads, Automation Space policy, redirect/CAPTCHA/read-only guards, embedded metadata extraction, and strict XDG/runtime isolation."));
    const QCommandLineOption verifyPrivateSessionOption(
        QStringLiteral("verify-private-session"),
        QStringLiteral("Verify RAV-54 Step A: a Sandboxed login survives unloading every Sandboxed tab (read --auth still sends the cookie), and no private session is held without a Sandboxed Space."));
    const QCommandLineOption verifyAgentBridgeOption(
        QStringLiteral("verify-agent-bridge"),
        QStringLiteral("Verify RAV-11b interactive live-shell agent bridge: kill switch, read-only vs full-control policy, password redaction, click/fill/type/key/wait/screenshot, colored rim + Pause/Take Over UI, split/switch-space/sleep-tab, and strict isolation."));
    const QCommandLineOption verifyClipboardOption(
        QStringLiteral("verify-clipboard"),
        QStringLiteral("Verify end-to-end Ladybird web copy/paste round-trip (Gmail -> Netflix OTP input & onpaste listener, external-to-web paste, Ctrl+X cut, Ctrl+Shift+V plain-text paste, and editable context menu)."));
    const QCommandLineOption verifyRicingOnboardingOption(
        QStringLiteral("verify-ricing-onboarding"),
        QStringLiteral("Verify RAV-12 Site Boosts hot-reload & JS opt-in, Vim link hints f/F + editable/URL guards, 5-step skippable Onboarding Wizard with read-only config tolerance, and strict isolation."));
    const QCommandLineOption verifyPopoutsOption(
        QStringLiteral("verify-popouts"),
        QStringLiteral("Verify RAV-40 URL pill hover reveal, sidebar-adjacent frosted Site Controls card, concentric corner nesting, and sidebar tab hover quick-action card."));
    const QCommandLineOption verifyTileFoldersOption(
        QStringLiteral("verify-tile-folders"),
        QStringLiteral("Verify RAV-43 Tile-Grid Folders end-to-end: 3-column grid geometry, monogram/favicon rendering, session persistence, collapsed peek, hover card alignment, drag reorder move-diff, and zero QML warnings."));
    const QCommandLineOption verifyImportOption(
        QStringLiteral("verify-import"),
        QStringLiteral("Verify RAV-44 1-Click Browser Importer discovery, locked Firefox WAL snapshot, malicious URL/title hygiene, zero-WebContent deferred batch import, caps, cancel, undo, and UI."));
    const QCommandLineOption verifyReaderOption(
        QStringLiteral("verify-reader"),
        QStringLiteral("Verify RAV-45 native Reader Mode: real article extraction, XSS/script/unsafe-URL stripping, non-article fallback, Light/Dark/Sepia/Match + font/size/width persistence, per-tab scoping, exit on navigation, and zero reload on exit."));
    const QCommandLineOption verifyCrashOption(
        QStringLiteral("verify-crash"),
        QStringLiteral("Verify RAV-56 crash card and hang notice: kill the sandboxed page's renderer and expect the card, Reload brings it back; a while(true){} page shows \"not responding\" with Wait and Reload; a crash in Picture-in-Picture leaves PiP. Screenshots to $RAVEL_CRASH_SHOT_DIR."));
    const QCommandLineOption verifySelectOption(
        QStringLiteral("verify-select"),
        QStringLiteral("Verify drop-down <select> boxes on web pages: a click opens Ravel's list at the select (scale 1.0, then 1.33 in a child shell), mouse and keyboard choices fire input and change, Escape and an outside click change nothing, other selects keep working; groups, long lists, edges, iframes, zoom, <input list>, tab switch, Split View. Screenshots to $RAVEL_SELECT_SHOT_DIR."));
    const QCommandLineOption verifyDownloadFloodOption(
        QStringLiteral("verify-download-flood"),
        QStringLiteral("Verify RAV-57 M6 multiple downloads: a page starting 12 downloads saves the first and holds the rest behind one prompt (nothing written); Allow saves all and is remembered, Block saves nothing more and is remembered, leaving the page drops held files, a click allows one more. Screenshots to $RAVEL_DOWNLOAD_SHOT_DIR."));
    const QCommandLineOption verifyContentBlockerOption(
        QStringLiteral("verify-content-blocker"),
        QStringLiteral("Verify RAV-71 built-in offline ad, tracker, and cookie-banner blocking, Site Controls per-site switch and reload, Settings Privacy UI, zero startup network updates, private session parity, and restart/headless persistence."));
    const QCommandLineOption verifyBeforeUnloadOption(
        QStringLiteral("verify-before-unload"),
        QStringLiteral("Verify RAV-73 beforeunload prompts (Leave/Stay), pagehide beacon delivery, sleep/unload bypass, Automation Space prompt focus, hung-page close timeout, and multi-tab quit preflight/drain. Screenshots to $RAVEL_BEFORE_UNLOAD_SHOT_DIR."));
    const QCommandLineOption verifySpaceOrganizerOption(
        QStringLiteral("verify-space-organizer"),
        QStringLiteral("Verify RAV-47 Move to Space menus, Space-dot drops, folder dragging, session-jar cookie boundary isolation, and side-by-side Space Organizer column."));
    const QCommandLineOption verifyStartPageOption(
        QStringLiteral("verify-start-page"),
        QStringLiteral("Verify RAV-67 next-tab awake-MRU rule, QML StartPage overlay, draft row lifecycle, Settings options, and edge cases; screenshots to $RAVEL_START_PAGE_SHOT_DIR."));
    const QCommandLineOption verifyMotionOption(
        QStringLiteral("verify-motion"),
        QStringLiteral("Verify RAV-53 motion: tokens and Bounce sets, live switching, Reduced/Off/System, curve checks at every Bounce level, and the 2 ms GUI-thread budget (p95 <= 2 ms, max <= 4 ms) for every scenario, with the default session and a 200-tab Space."));
    const QCommandLineOption recordMotionOption(
        QStringLiteral("record-motion"),
        QStringLiteral("Record a RAV-53 motion scenario (sidebar, sidebar-dock, sidebar-reveal, toast) frame by frame at a fixed 120 fps clock into --out <dir> (PNG frames, trace.json, curve checks, mp4/gif when ffmpeg is on PATH)."),
        QStringLiteral("scenario"));
    const QCommandLineOption recordMotionOutOption(
        QStringLiteral("out"),
        QStringLiteral("Output directory for --record-motion."),
        QStringLiteral("dir"));
    const QCommandLineOption showOnboardingOption(
        QStringLiteral("show-onboarding"),
        QStringLiteral("Open the First-Run Onboarding Wizard on launch."));
    const QCommandLineOption peekOption(
        QStringLiteral("peek"),
        QStringLiteral("Open optional [url] (or focused empty URL bar) in a Little Arc floating Peek window (forwarding to an existing running instance if available)."));
    const QCommandLineOption rulesFileOption(
        QStringLiteral("rules"),
        QStringLiteral("Read site rules only from this file (instead of ~/.config/ravel/rules.toml and rules.d)."),
        QStringLiteral("file"));
    const QCommandLineOption handoffSocketOption(
        QStringLiteral("handoff-socket"),
        QStringLiteral("Override the local single-instance handoff Unix socket path (primarily for isolated testing)."),
        QStringLiteral("path"));
    const QCommandLineOption paletteSocketOption(
        QStringLiteral("palette-socket"),
        QStringLiteral("Override the local OS Palette Provider Unix socket path (primarily for isolated testing)."),
        QStringLiteral("path"));
    const QCommandLineOption automationSocketOption(
        QStringLiteral("automation-socket"),
        QStringLiteral("Override the local opt-in live automation Unix socket path (primarily for isolated testing)."),
        QStringLiteral("path"));
    const QCommandLineOption temporaryProfileOption(
        QStringLiteral("temporary-profile"),
        QStringLiteral("Run with a temporary profile and disable loading/saving XDG session state."));
    const QCommandLineOption resetSessionOption(
        QStringLiteral("reset-session"),
        QStringLiteral("Start with a fresh session instead of restoring the previous session, overwriting the saved session file."));

    parser.addOption(smokeTestOption);
    parser.addOption(renderCheckOption);
    parser.addOption(headlessCheckOption);
    parser.addOption(headlessReadOption);
    parser.addOption(headlessPublicReadOption);
    parser.addOption(headlessSnapshotOption);
    parser.addOption(printGraphicsInfoOption);
    parser.addOption(exerciseHoverOverlayOption);
    parser.addOption(verifyRoundedCornersOption);
    parser.addOption(verifyFrostedPeekOption);
    parser.addOption(verifyHtmlFullscreenOption);
    parser.addOption(verifyUnloadOption);
    parser.addOption(verifyMediaMprisOption);
    parser.addOption(verifyPeekOption);
    parser.addOption(verifyThemeSyncOption);
    parser.addOption(verifySettingsOption);
    parser.addOption(verifyLifecycleOption);
    parser.addOption(verifyResumeOption);
    parser.addOption(verifySleepUiOption);
    parser.addOption(verifyMediaSpacesOption);
    parser.addOption(verifyResumeRestartOption);
    parser.addOption(verifyResumeFixtureOption);
    parser.addOption(verifyResumeLiveOption);
    parser.addOption(verifyResumeSecondsOption);
    parser.addOption(verifyPaletteOption);
    parser.addOption(verifyIconsOption);
    parser.addOption(verifyContextActionsOption);
    parser.addOption(verifyAutofillOption);
    parser.addOption(verifyEssentialsOption);
    parser.addOption(verifyAuthReadOption);
    parser.addOption(verifyPrivateSessionOption);
    parser.addOption(verifyAgentBridgeOption);
    parser.addOption(verifyClipboardOption);
    parser.addOption(verifyRicingOnboardingOption);
    parser.addOption(verifyPopoutsOption);
    parser.addOption(verifyTileFoldersOption);
    parser.addOption(verifyImportOption);
    parser.addOption(verifyReaderOption);
    parser.addOption(verifySpaceOrganizerOption);
    parser.addOption(verifyStartPageOption);
    parser.addOption(verifyCrashOption);
    parser.addOption(verifySelectOption);
    parser.addOption(verifyDownloadFloodOption);
    parser.addOption(verifyContentBlockerOption);
    parser.addOption(verifyBeforeUnloadOption);
    parser.addOption(verifyMotionOption);
    parser.addOption(recordMotionOption);
    parser.addOption(recordMotionOutOption);
    parser.addOption(showOnboardingOption);
    parser.addOption(peekOption);
    parser.addOption(handoffSocketOption);
    parser.addOption(rulesFileOption);
    parser.addOption(paletteSocketOption);
    parser.addOption(automationSocketOption);
    parser.addOption(temporaryProfileOption);
    parser.addOption(resetSessionOption);
    parser.addPositionalArgument(QStringLiteral("url"), QStringLiteral("Optional initial URL to open."));

    // Support both `--render-check=<url>` / `--render-check [url]` and `--peek=<url>` / `--peek [url]` seamlessly.
    QStringList normalizedArgs;
    QString renderCheckInlineUrl;
    QString peekInlineUrl;
    QStringList const rawArgs = app.arguments();
    normalizedArgs.reserve(rawArgs.size());
    for (int i = 0; i < rawArgs.size(); ++i) {
        QString const& arg = rawArgs.at(i);
        if (arg.startsWith(QStringLiteral("--render-check="))) {
            normalizedArgs.append(QStringLiteral("--render-check"));
            renderCheckInlineUrl = arg.mid(QStringLiteral("--render-check=").size());
        } else if (arg.startsWith(QStringLiteral("--peek="))) {
            normalizedArgs.append(QStringLiteral("--peek"));
            peekInlineUrl = arg.mid(QStringLiteral("--peek=").size());
        } else {
            normalizedArgs.append(arg);
        }
    }
    parser.process(normalizedArgs);

    const bool smokeTest = parser.isSet(smokeTestOption);
    const bool verifyHtmlFullscreen = parser.isSet(verifyHtmlFullscreenOption);
    const bool verifyUnload = parser.isSet(verifyUnloadOption);
    const bool verifyMediaMpris = parser.isSet(verifyMediaMprisOption);
    const bool verifyPeek = parser.isSet(verifyPeekOption);
    const bool verifyThemeSync = parser.isSet(verifyThemeSyncOption);
    const bool verifySettings = parser.isSet(verifySettingsOption);
    const bool verifyLifecycle = parser.isSet(verifyLifecycleOption);
    const bool verifyResume = parser.isSet(verifyResumeOption);
    const bool verifySleepUi = parser.isSet(verifySleepUiOption);
    const bool verifyMediaSpaces = parser.isSet(verifyMediaSpacesOption);
    const QString verifyResumeRestartPhase = parser.value(verifyResumeRestartOption).trimmed();
    const QString verifyResumeFixtureBase = parser.value(verifyResumeFixtureOption).trimmed();
    const QString verifyResumeLiveUrl = parser.value(verifyResumeLiveOption).trimmed();
    const bool verifyResumeLive = !verifyResumeLiveUrl.isEmpty();
    const double verifyResumeSeconds = parser.value(verifyResumeSecondsOption).toDouble();
    // The restart children run with session persistence on (that is what they test), so they
    // refuse to start unless every XDG directory is inside their throwaway sandbox.
    if (!verifyResumeRestartPhase.isEmpty()) {
        QString why;
        if ((verifyResumeRestartPhase != QStringLiteral("save") && verifyResumeRestartPhase != QStringLiteral("load"))
            || verifyResumeFixtureBase.isEmpty()) {
            std::cerr << "ravel-shell: --verify-resume-restart needs save|load and --verify-resume-fixture\n";
            return 2;
        }
        if (!Ravel::smartResumeRestartSandboxOk(&why)) {
            std::cerr << "ravel-shell: refusing --verify-resume-restart: " << why.toStdString() << "\n";
            return 2;
        }
    }
    const bool verifyPalette = parser.isSet(verifyPaletteOption);
    const bool verifyIcons = parser.isSet(verifyIconsOption);
    const bool verifyContextActions = parser.isSet(verifyContextActionsOption);
    const bool verifyAutofill = parser.isSet(verifyAutofillOption);
    const bool verifyEssentials = parser.isSet(verifyEssentialsOption);
    const bool verifyAuthRead = parser.isSet(verifyAuthReadOption);
    const bool verifyPrivateSession = parser.isSet(verifyPrivateSessionOption);
    const bool verifyAgentBridge = parser.isSet(verifyAgentBridgeOption);
    const bool verifyClipboard = parser.isSet(verifyClipboardOption);
    const bool verifyRicingOnboarding = parser.isSet(verifyRicingOnboardingOption);
    const bool verifyPopouts = parser.isSet(verifyPopoutsOption);
    const bool verifyTileFolders = parser.isSet(verifyTileFoldersOption);
    const bool verifyImport = parser.isSet(verifyImportOption);
    const bool verifyReader = parser.isSet(verifyReaderOption);
    const bool verifySpaceOrganizer = parser.isSet(verifySpaceOrganizerOption);
    const bool verifyStartPage = parser.isSet(verifyStartPageOption);
    const bool verifyCrash = parser.isSet(verifyCrashOption);
    const bool verifySelect = parser.isSet(verifySelectOption);
    const bool verifyDownloadFlood = parser.isSet(verifyDownloadFloodOption);
    const bool verifyContentBlocker = parser.isSet(verifyContentBlockerOption);
    const bool verifyBeforeUnload = parser.isSet(verifyBeforeUnloadOption);
    const bool verifyMotion = parser.isSet(verifyMotionOption);
    const bool recordMotion = parser.isSet(recordMotionOption);
    const QString recordMotionScenario = parser.value(recordMotionOption).trimmed();
    const QString recordMotionOut = parser.value(recordMotionOutOption).trimmed();
    const bool motionHarness = verifyMotion || recordMotion;
    const bool showOnboarding = parser.isSet(showOnboardingOption);
    const bool peekFlag = parser.isSet(peekOption);
    const QString explicitHandoffSocket = parser.value(handoffSocketOption).trimmed();
    const QString explicitRulesFile = parser.value(rulesFileOption).trimmed();
    const QString explicitPaletteSocket = parser.value(paletteSocketOption).trimmed();
    const QString explicitAutomationSocket = parser.value(automationSocketOption).trimmed();
    const bool renderCheck = parser.isSet(renderCheckOption) || verifyHtmlFullscreen || verifyUnload || verifyMediaMpris;
    const bool printGraphicsInfo = parser.isSet(printGraphicsInfoOption);
    const bool exerciseHoverOverlay = parser.isSet(exerciseHoverOverlayOption);
    const bool verifyRoundedCorners = parser.isSet(verifyRoundedCornersOption);
    const bool verifyFrostedPeek = parser.isSet(verifyFrostedPeekOption);
    const bool temporaryProfile = parser.isSet(temporaryProfileOption);
    const bool resetSession = parser.isSet(resetSessionOption);
    const bool anyVerifyFlag = exerciseHoverOverlay || verifyRoundedCorners || verifyFrostedPeek
        || verifyHtmlFullscreen || verifyUnload || verifyMediaMpris || verifyPeek || verifyThemeSync
        || verifySettings || verifyLifecycle || verifyResume || verifySleepUi || verifyMediaSpaces || verifyResumeLive || verifyPalette || verifyIcons || verifyContextActions
        || verifyAutofill || verifyEssentials || verifyAuthRead || verifyPrivateSession || verifyAgentBridge || verifyClipboard || verifyRicingOnboarding || verifyPopouts || verifyTileFolders || verifyImport || verifyReader || verifySpaceOrganizer || verifyStartPage || verifyCrash || verifySelect || verifyDownloadFlood || verifyContentBlocker || verifyBeforeUnload
        || motionHarness;
    const bool headlessAny = parser.isSet(headlessCheckOption)
        || parser.isSet(headlessReadOption)
        || parser.isSet(headlessSnapshotOption);
    const bool sessionPersistenceEnabled = !temporaryProfile
        && !smokeTest
        && !renderCheck
        && !printGraphicsInfo
        && !anyVerifyFlag
        && !headlessAny
        && !Ravel::SessionStore::isSessionDisabledByEnvironment();
    const QStringList positionalArgs = parser.positionalArguments();
    const QString peekUrl = !peekInlineUrl.isEmpty()
        ? peekInlineUrl
        : (positionalArgs.isEmpty() ? QString() : positionalArgs.first());
    QString renderCheckUrl = !renderCheckInlineUrl.isEmpty()
        ? renderCheckInlineUrl
        : (positionalArgs.isEmpty() ? QString() : positionalArgs.first());
    renderCheckUrl = Ravel::defaultRenderCheckUrl(renderCheckUrl, verifyHtmlFullscreen, verifyUnload, verifyMediaMpris);
    const QString initialUrl = renderCheck
        ? renderCheckUrl
        : (positionalArgs.isEmpty() ? QString() : positionalArgs.first());

    // Reject internal pages (ravel:// and aliases) from CLI positional URL / --peek arguments
    // consistently with ShellHandoff so external callers cannot force-open internal pages (RAV-33 §2.1).
    if (!renderCheck && !headlessAny) {
        QString const cliTarget = peekFlag ? peekUrl : initialUrl;
        if (!cliTarget.isEmpty() && Ravel::TabManager::isInternalUrl(cliTarget)) {
            std::cerr << "ravel-shell: internal URLs cannot be opened from command-line arguments: "
                      << cliTarget.toStdString() << '\n';
            return 1;
        }
    }

    using Ravel::RealPathSnapshot;
    Ravel::VerifyUserSnapshots const verifySnapshots = Ravel::VerifyUserSnapshots::capture(verifyImport);
    auto const& realUserRavelConfigDir = verifySnapshots.realUserRavelConfigDir;
    auto const& realUserRavelExistedBefore = verifySnapshots.realUserRavelExistedBefore;
    auto const& realUserRavelMtimeBefore = verifySnapshots.realUserRavelMtimeBefore;
    auto const& realUserRavelStateDir = verifySnapshots.realUserRavelStateDir;
    auto const& realUserStateExistedBefore = verifySnapshots.realUserStateExistedBefore;
    auto const& realUserStateMtimeBefore = verifySnapshots.realUserStateMtimeBefore;
    auto const& realUserHicolorDir = verifySnapshots.realUserHicolorDir;
    auto const& realUserHicolorExistedBefore = verifySnapshots.realUserHicolorExistedBefore;
    auto const& realUserHicolorMtimeBefore = verifySnapshots.realUserHicolorMtimeBefore;
    auto const& realUserScalableIcon = verifySnapshots.realUserScalableIcon;
    auto const& realUserScalableExistedBefore = verifySnapshots.realUserScalableExistedBefore;
    auto const& realUserScalableMtimeBefore = verifySnapshots.realUserScalableMtimeBefore;
    auto const& realUserAppIconManifest = verifySnapshots.realUserAppIconManifest;
    auto const& realUserAppIconManifestExistedBefore = verifySnapshots.realUserAppIconManifestExistedBefore;
    auto const& realUserAppIconManifestMtimeBefore = verifySnapshots.realUserAppIconManifestMtimeBefore;
    auto const& realUserDownloadsDir = verifySnapshots.realUserDownloadsDir;
    auto const& realUserDownloadsExistedBefore = verifySnapshots.realUserDownloadsExistedBefore;
    auto const& realUserDownloadsMtimeBefore = verifySnapshots.realUserDownloadsMtimeBefore;
    auto const& realUserRavelRuntimeDir = verifySnapshots.realUserRavelRuntimeDir;
    auto const& realRuntimeExistedBefore = verifySnapshots.realRuntimeExistedBefore;
    auto const& realRuntimeMtimeBefore = verifySnapshots.realRuntimeMtimeBefore;
    auto const& realBrowserSnapshotsBefore = verifySnapshots.realBrowserSnapshotsBefore;

    // Sandbox XDG dirs BEFORE RavelConfig::instance() is first touched for --verify-settings,
    // --verify-theme-sync, --verify-lifecycle, and --verify-palette so setters never touch
    // Erik's live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel (RAV-33 §3.6).
    std::optional<QTemporaryDir> verifyConfigSandboxDir;
    QString verifySandboxConfigPath;
    QString verifySandboxThemePath;
    QString verifySandboxSessionPath;
    QString verifySandboxDownloadsDir;
    if (verifySettings || verifyThemeSync || verifyLifecycle || verifyResume || verifySleepUi || verifyMediaSpaces || verifyResumeLive || verifyPalette || verifyIcons || verifyContextActions || verifyAutofill || verifyEssentials || verifyAuthRead || verifyPrivateSession || verifyAgentBridge || verifyClipboard || verifyRicingOnboarding || verifyPopouts || verifyTileFolders || verifyImport || verifyReader || verifySpaceOrganizer || verifyStartPage || verifyCrash || verifySelect || verifyDownloadFlood || verifyContentBlocker || verifyBeforeUnload || motionHarness) {
        verifyConfigSandboxDir.emplace(QDir::tempPath() + QStringLiteral("/rav-vs-XXXXXX"));
        if (!verifyConfigSandboxDir->isValid()) {
            std::cerr << "ravel-shell: failed to create temporary sandbox dir for verification\n";
            return 1;
        }
        QString const cfgHome = verifyConfigSandboxDir->filePath(QStringLiteral("config"));
        QString const stateHome = verifyConfigSandboxDir->filePath(QStringLiteral("state"));
        QString const dataHome = verifyConfigSandboxDir->filePath(QStringLiteral("data"));
        QString const sandboxHome = verifyConfigSandboxDir->filePath(QStringLiteral("home"));
        QString const sandboxCache = verifyConfigSandboxDir->filePath(QStringLiteral("cache"));
        verifySandboxDownloadsDir = verifyConfigSandboxDir->filePath(QStringLiteral("downloads"));
        QDir().mkpath(cfgHome);
        QDir().mkpath(stateHome);
        QDir().mkpath(dataHome);
        QDir().mkpath(sandboxHome);
        QDir().mkpath(sandboxCache);
        QDir().mkpath(verifySandboxDownloadsDir);
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(cfgHome));
        qputenv("XDG_STATE_HOME", QFile::encodeName(stateHome));
        qputenv("XDG_DATA_HOME", QFile::encodeName(dataHome));
        qputenv("RAVEL_DOWNLOADS_DIR", QFile::encodeName(verifySandboxDownloadsDir));
        qputenv("RAVEL_TEST_SANDBOX", "1");
        if (verifyImport) {
            qputenv("HOME", QFile::encodeName(sandboxHome));
            qputenv("XDG_CACHE_HOME", QFile::encodeName(sandboxCache));
        }
        verifySandboxConfigPath = QDir(cfgHome).filePath(QStringLiteral("ravel/config.toml"));
        verifySandboxThemePath = QDir(cfgHome).filePath(QStringLiteral("ravel/theme.toml"));
        verifySandboxSessionPath = QDir(stateHome).filePath(QStringLiteral("ravel/session.json"));

        // Keep BrowserImportService strictly sandboxed during every --verify-* run.
        Ravel::ImportEnv verifyImportEnv;
        verifyImportEnv.home = sandboxHome;
        verifyImportEnv.configHome = cfgHome;
        verifyImportEnv.cacheHome = sandboxCache;
        verifyImportEnv.dataHome = dataHome;
        verifyImportEnv.root = verifyConfigSandboxDir->path();
        Ravel::BrowserImportService::instance()->setImportEnvForTesting(verifyImportEnv);
    }

    auto* config = Ravel::RavelConfig::instance();
    if (verifySettings || verifyThemeSync || verifyLifecycle || verifyResume || verifySleepUi || verifyMediaSpaces || verifyResumeLive || verifyPalette || verifyIcons || verifyContextActions || verifyAutofill || verifyEssentials || verifyAuthRead || verifyPrivateSession || verifyAgentBridge || verifyClipboard || verifyRicingOnboarding || verifyPopouts || verifyTileFolders || verifyImport || verifyReader || verifySpaceOrganizer || verifyStartPage || verifyCrash || verifySelect || verifyDownloadFlood || verifyContentBlocker || verifyBeforeUnload || motionHarness) {
        config->loadFromPaths(verifySandboxConfigPath, verifySandboxThemePath, /*watchFiles=*/true);
        config->setPersistenceEnabled(true);
    } else {
        config->setPersistenceEnabled(sessionPersistenceEnabled);
    }
    config->refreshPlatformCapabilities();
    bool const appIconDesktopWritesAllowed = sessionPersistenceEnabled
        || verifyConfigSandboxDir.has_value();
    // RAV-48 step 5: the rules files. Runs without a profile (temporary, smoke test,
    // RAVEL_NO_SESSION=1) read no user rules unless --rules names a file; --verify-* runs read
    // the sandbox config dir only.
    {
        Ravel::RulesManager::Options rulesOptions;
        rulesOptions.readUserFiles = sessionPersistenceEnabled || verifyConfigSandboxDir.has_value();
        rulesOptions.explicitFile = explicitRulesFile.isEmpty()
            ? QString()
            : QFileInfo(explicitRulesFile).absoluteFilePath();
        auto* rules = Ravel::RulesManager::instance();
        if (verifyConfigSandboxDir.has_value())
            rules->setDesktopOpenSuppressedForTesting(true);
        rules->configure(rulesOptions);
        auto* lifecycle = Ravel::TabLifecycleManager::instance();
        lifecycle->setSleepRuleProvider([](int tabId) {
            return Ravel::RulesManager::instance()->sleepRuleForTab(tabId);
        });
        lifecycle->setSleepRuleLabelProvider([](int tabId) {
            return Ravel::RulesManager::instance()->sleepRuleLabelForTab(tabId);
        });
        QObject::connect(rules, &Ravel::RulesManager::rulesChanged, lifecycle, &Ravel::TabLifecycleManager::rulesChanged);
    }
    QGuiApplication::setWindowIcon(Ravel::AppIconManager::iconFor(config->appIcon()));
    Ravel::AppIconManager::instance()->bind(config, appIconDesktopWritesAllowed);
    Ravel::SystemThemeBridge::instance()->bindAndStart(config);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, config, &Ravel::RavelConfig::flushPendingWrites);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, Ravel::DownloadsManager::instance(), &Ravel::DownloadsManager::detachFromWebApplication);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, Ravel::HistoryStore::instance(), []() {
        auto* hs = Ravel::HistoryStore::instance();
        if (hs && hs->persistenceEnabled())
            hs->saveNow();
    });
    if (sessionPersistenceEnabled)
        Ravel::FallbackLauncher::instance()->scheduleIdleDiscovery();

    // Local single-instance handoff socket: strictly disabled under RAVEL_NO_SESSION=1,
    // --temporary-profile, --smoke-test, --render-check, --print-graphics-info, or --verify-*
    // unless explicitly overridden with `--handoff-socket <path>` (never touches user's live socket!).
    QString handoffSocketPath;
    if (!explicitHandoffSocket.isEmpty()) {
        handoffSocketPath = explicitHandoffSocket;
    } else if (sessionPersistenceEnabled) {
        handoffSocketPath = Ravel::ShellHandoff::defaultSocketPath();
    }

    // Fast-path single-instance handoff BEFORE spinning up Ladybird helper processes:
    // `ravel-shell --peek [url]` or `ravel-shell <url>` (from xdg-open) delivers in milliseconds!
    if (!smokeTest && !renderCheck && !printGraphicsInfo && !verifyPeek
        && !handoffSocketPath.isEmpty()
        && (peekFlag || !positionalArgs.isEmpty())) {
        QString const targetUrl = peekFlag ? peekUrl : positionalArgs.first();
        bool const wantPeekAction = peekFlag
            ? config->peekEnabled()
            : (config->peekEnabled() && config->peekOpenExternalLinks());
        QString const action = wantPeekAction ? QStringLiteral("peek") : QStringLiteral("open");
        QString handoffErr;
        auto const status = Ravel::ShellHandoff::sendRequest(handoffSocketPath, action, targetUrl, &handoffErr);
        if (status == Ravel::ShellHandoff::SendStatus::Accepted)
            return 0;
        if (status == Ravel::ShellHandoff::SendStatus::Rejected) {
            std::cerr << "ravel-shell: handoff rejected: " << handoffErr.toStdString() << '\n';
            return 1;
        }
        if (status == Ravel::ShellHandoff::SendStatus::PeerError) {
            std::cerr << "ravel-shell: running instance handoff failed: " << handoffErr.toStdString() << '\n';
            return 1;
        }
    }

    // What this launch asks a running shell to do: open (or Peek) its link, else bring the window
    // forward. A running shell from before `raise` existed rejects it; `open` with no URL does the
    // same thing there.
    auto requestRunningInstance = [&](QString* outErr) {
        if (peekFlag || !positionalArgs.isEmpty()) {
            QString const targetUrl = peekFlag ? peekUrl : positionalArgs.first();
            bool const wantPeekAction = peekFlag
                ? config->peekEnabled()
                : (config->peekEnabled() && config->peekOpenExternalLinks());
            return Ravel::ShellHandoff::sendRequest(handoffSocketPath,
                wantPeekAction ? QStringLiteral("peek") : QStringLiteral("open"), targetUrl, outErr);
        }
        auto status = Ravel::ShellHandoff::sendRequest(handoffSocketPath, QStringLiteral("raise"), QString(), outErr);
        if (status == Ravel::ShellHandoff::SendStatus::Rejected)
            status = Ravel::ShellHandoff::sendRequest(handoffSocketPath, QStringLiteral("open"), QString(), outErr);
        return status;
    };
    bool const launchWantsOwnStart = resetSession || showOnboarding || exerciseHoverOverlay;

    // A plain second launch (dock icon, `Exec=ravel-shell %u` with no link) must not start a
    // second browser on the same profile and session.json (RAV-56 bug 1): ask the running shell
    // to bring its window forward, then exit.
    if (!smokeTest && !renderCheck && !printGraphicsInfo && !verifyPeek && !launchWantsOwnStart
        && !handoffSocketPath.isEmpty() && !peekFlag && positionalArgs.isEmpty()) {
        QString handoffErr;
        auto const status = requestRunningInstance(&handoffErr);
        if (status == Ravel::ShellHandoff::SendStatus::Accepted) {
            std::cerr << "ravel-shell: Ravel is already running; brought its window forward\n";
            return 0;
        }
        if (status != Ravel::ShellHandoff::SendStatus::NoRunningInstance) {
            std::cerr << "ravel-shell: Ravel is already running but did not answer ("
                      << handoffErr.toStdString() << "); not starting a second copy on the same profile\n";
            return 1;
        }
    }

    // Claim the profile before the engine starts (RAV-56 bug 1): the handoff socket only appears
    // once the window is up, so a second launch a fraction of a second later would otherwise see
    // no running shell and start a second browser. Whoever holds shell.lock is the one browser on
    // this profile; a launch that finds it held waits for that shell's socket and hands over.
    static int instanceLockFd = -1;
    if (!smokeTest && !renderCheck && !printGraphicsInfo && !verifyPeek && !handoffSocketPath.isEmpty()) {
        bool heldByOther = false;
        QString lockErr;
        instanceLockFd = Ravel::ShellHandoff::claimInstanceLock(handoffSocketPath, &heldByOther, &lockErr);
        if (instanceLockFd < 0 && heldByOther) {
            if (launchWantsOwnStart) {
                std::cerr << "ravel-shell: Ravel is already running on this profile; close it first\n";
                return 1;
            }
            auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (instanceLockFd < 0) {
                QString handoffErr;
                auto const status = requestRunningInstance(&handoffErr);
                if (status == Ravel::ShellHandoff::SendStatus::Accepted) {
                    std::cerr << "ravel-shell: Ravel was starting; handed this launch over to it\n";
                    return 0;
                }
                if (status == Ravel::ShellHandoff::SendStatus::Rejected) {
                    std::cerr << "ravel-shell: handoff rejected: " << handoffErr.toStdString() << '\n';
                    return 1;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    std::cerr << "ravel-shell: another Ravel is starting on this profile but did not answer within 10 s; "
                                 "not starting a second copy\n";
                    return 1;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                // The other launch may have ended during startup: then this one starts after all.
                instanceLockFd = Ravel::ShellHandoff::claimInstanceLock(handoffSocketPath, &heldByOther, &lockErr);
            }
        } else if (instanceLockFd < 0) {
            std::cerr << "ravel-shell: warning: single-instance lock unavailable (" << lockErr.toStdString() << ")\n";
        }
    }

    const bool startInPeekMode = !smokeTest && !renderCheck && !printGraphicsInfo
        && !verifySettings && !verifyLifecycle && !verifyResume && !verifySleepUi && !verifyMediaSpaces && !verifyResumeLive && !verifyPalette && !verifyIcons && !verifyPopouts && !verifyTileFolders && !verifyImport && !verifyReader && !verifySpaceOrganizer && !verifyStartPage && !verifyCrash && !verifySelect && !verifyDownloadFlood && !verifyContentBlocker && !verifyBeforeUnload && !motionHarness
        && ((peekFlag && config->peekEnabled()) || verifyPeek);
    Ravel::GlassBridge::configureAlphaBuffer(config->glassMode());
    config->setStartupAlphaBuffer(config->glassMode().compare(QStringLiteral("off"), Qt::CaseInsensitive) != 0);

    QFont defaultFont(config->fontFamily());
    defaultFont.setPixelSize(13);
    defaultFont.setHintingPreference(QFont::PreferNoHinting);
    app.setFont(defaultFont);

    // RAV-58 bug 1: with no usable OpenGL driver Qt Quick used to abort ("Failed to create RHI").
    // Off NixOS (where the drivers are ravel-portable's Mesa, the user's own, or none), try one
    // OpenGL context first; if there is none, say so in one line and draw with Qt Quick's software
    // renderer, which every QML component already supports (the offscreen gates run on it).
    // NixOS's /run/opengl-driver path skips the probe, so it starts exactly as before.
    QString const qpaPlatform = QGuiApplication::platformName();
    bool const onScreen = !qpaPlatform.startsWith(QStringLiteral("offscreen")) && qpaPlatform != QStringLiteral("minimal");
    bool const offNixOsDrivers = g_glDriverSource != QStringLiteral("system");
    bool const glProbeApplies = offNixOsDrivers && onScreen
        && QQuickWindow::graphicsApi() == QSGRendererInterface::OpenGL
        && !Ravel::is_software_scene_graph_requested();
    // NVIDIA's own driver can't be used by the Nix package, but on a laptop with an Intel or AMD
    // GPU beside it (Optimus) the bundled Mesa drives that one. So the NVIDIA note is only shown
    // when drawing really falls to the CPU: no context at all, or one from a software renderer.
    bool nvidiaUnusable = false;
    if (glProbeApplies) {
        bool const nvidiaLoaded = nvidia_proprietary_driver_loaded() && !g_glDriverSource.startsWith(QStringLiteral("user"));
        QOpenGLContext glProbe;
        bool const haveContext = glProbe.create();
        QString renderer;
        if (haveContext) {
            QOffscreenSurface surface;
            surface.setFormat(glProbe.format());
            surface.create();
            if (surface.isValid() && glProbe.makeCurrent(&surface)) {
                renderer = QString::fromLatin1(reinterpret_cast<char const*>(glProbe.functions()->glGetString(GL_RENDERER)));
                glProbe.doneCurrent();
            }
        }
        static QRegularExpression const cpuRenderer(QStringLiteral("llvmpipe|softpipe|lavapipe|software rasterizer|swrast"),
            QRegularExpression::CaseInsensitiveOption);
        nvidiaUnusable = nvidiaLoaded && (!haveContext || renderer.contains(cpuRenderer));
        if (nvidiaUnusable) {
            std::cerr << "ravel-shell: NVIDIA's own driver can't be loaded by the Nix package; Ravel draws with "
                         "the CPU. Use nixGL or a distro package for GPU drawing.\n";
        }
        if (!haveContext) {
            QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
            std::cerr << "ravel-shell: no OpenGL driver could be loaded (graphics drivers: "
                      << g_glDriverSource.toStdString()
                      << (g_glDriverRoot.isEmpty() ? std::string() : " " + g_glDriverRoot.toStdString())
                      << "), so Ravel draws in software: pages work, but scrolling and effects are slower.";
            if (g_glDriverSource == QStringLiteral("none")) {
                std::cerr << " This package uses the system's graphics drivers only on NixOS; on other "
                             "distros install ravel-portable (from the same flake) or start Ravel through "
                             "nixGL for GPU drawing.";
            }
            std::cerr << '\n';
        }
    }

    bool const qtDmaBufEnabled = Ravel::is_qt_dmabuf_enabled_for_platform();
    bool const waylandDmaBufSupported = Ravel::WaylandPageSurface::is_supported();
    // RAV-55: the Vulkan side of the GPU probe runs on a worker thread (or is skipped on a cache hit).
    // The engine joins it when it launches its helpers; every early return below joins it too, so the
    // worker never outlives main().
    Ravel::start_presentation_gpu_probe();
    ScopeGuard joinPresentationGpuProbe { [] { (void)Ravel::presentation_gpu_info(); } };

    if (Ravel::debug_graphics_enabled() && !printGraphicsInfo && !smokeTest) {
        std::cerr << "ravel-shell: graphics platform=" << QGuiApplication::platformName().toStdString()
                  << " qtDmaBuf=" << (qtDmaBufEnabled ? "enabled" : "disabled")
                  << " waylandDmaBuf=" << (waylandDmaBufSupported ? "supported" : "unavailable")
                  << '\n';
    }

    auto printPresentationGpuDebug = [] {
        auto const& presentationGpu = Ravel::presentation_gpu_info();
        std::cerr << "ravel-shell: presentation source=" << Ravel::presentation_gpu_source();
        if (presentationGpu.has_value()) {
            std::cerr << " drm=" << major(presentationGpu->drm_device) << ":" << minor(presentationGpu->drm_device)
                      << " gpu=\"" << presentationGpu->device_name.characters() << "\""
                      << " modifiers=" << presentationGpu->drm_format_modifiers.size();
        }
        std::cerr << '\n';
    };

    OwnPtr<Ravel::RavelWebApplication> webApp;
    int sigtermHandlerId = 0;
    int sigintHandlerId = 0;
    if (!smokeTest) {
        auto libexec_or_error = Ravel::RavelWebApplication::resolve_ladybird_libexec_dir();
        if (libexec_or_error.is_error()) {
            std::cerr << "ravel-shell: "
                      << libexec_or_error.error().string_literal().characters_without_null_termination()
                      << '\n';
            return 1;
        }

        char arg0_fallback[] = "ravel-shell";
        char temp_profile[] = "--temporary-profile";
        char profile_path_flag[] = "--profile-path";
        QByteArray persistent_profile_utf8;
        char* synthetic_argv[3] = {
            argc > 0 ? argv[0] : arg0_fallback,
            temp_profile,
            nullptr,
        };
        int synthetic_argc = 2;

        if (sessionPersistenceEnabled) {
            QString const profileDirPath = Ravel::SitePrefsStore::defaultLadybirdProfilePath();
            QDir profileDir;
            if (profileDir.mkpath(profileDirPath)) {
                constexpr auto ownerOnlyDirPerms = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
                QFile::setPermissions(QFileInfo(profileDirPath).absolutePath(), ownerOnlyDirPerms);
                QFile::setPermissions(profileDirPath, ownerOnlyDirPerms);
                persistent_profile_utf8 = profileDirPath.toUtf8();
                synthetic_argv[1] = profile_path_flag;
                synthetic_argv[2] = persistent_profile_utf8.data();
                synthetic_argc = 3;
            }
        }

        Vector<AK::StringView> arg_views;
        for (int i = 0; i < synthetic_argc; ++i)
            arg_views.append(AK::StringView(synthetic_argv[i], std::strlen(synthetic_argv[i])));

        Main::Arguments engine_args {
            .argc = synthetic_argc,
            .argv = synthetic_argv,
            .strings = arg_views.span(),
        };

        auto web_app_or_error = Ravel::RavelWebApplication::create(
            engine_args,
            // RAV-48: renderers, media and video helpers start as ravel-helper-launcher, which waits
            // until the shell has put it into its tab's scope (HelperLauncherDir.h).
            ByteString(Ravel::prepareHelperLauncherDir(QString::fromUtf8(libexec_or_error.value().characters()),
                verifyConfigSandboxDir && verifyConfigSandboxDir->isValid() ? verifyConfigSandboxDir->filePath(QStringLiteral("runtime/ravel")) : QString())
                           .toUtf8()
                           .constData()),
            Ravel::RavelWebApplication::EventLoopMode::QtGui,
            Ravel::RavelWebApplication::ProcessCoordination::Isolated);
        if (web_app_or_error.is_error()) {
            std::cerr << "ravel-shell: failed to initialize Ladybird WebView application: "
                      << web_app_or_error.error().string_literal().characters_without_null_termination()
                      << '\n';
            return 1;
        }
        webApp = web_app_or_error.release_value();
        auto lastAppliedPrivacy = config->privacySettings();
        Ravel::ContentBlockerBridge::applyPolicy(*webApp, lastAppliedPrivacy);
        QObject::connect(config, &Ravel::RavelConfig::configChanged, &app, [config, &webApp, lastAppliedPrivacy]() mutable {
            if (!webApp || !WebView::Application::is_initialized())
                return;
            auto const nextPrivacy = config->privacySettings();
            if (nextPrivacy == lastAppliedPrivacy)
                return;
            lastAppliedPrivacy = nextPrivacy;
            Ravel::ContentBlockerBridge::applyPolicy(*webApp, nextPrivacy);
        }, Qt::DirectConnection);
        // The engine has already waited for the GPU probe while launching its helpers.
        if (Ravel::debug_graphics_enabled() && !printGraphicsInfo)
            printPresentationGpuDebug();
        // RAV-48 soak fix: every renderer gets its own cgroup scope the moment it is started (a
        // spare one too, before any tab uses it), so all the memory it ever allocates is charged
        // where freezing and memory.reclaim reach it. ProcessManager::on_process_added runs right
        // after the spawn, on the thread that started the process.
        // A renderer's media decoding process (MediaServer, 80-100 MB, one per renderer) and its
        // hardware video decoder (VideoDecoderServer, one per MediaServer) join the renderer's
        // scope the same way (owner_child_id, the renderer, is set before this runs). Only their
        // renderer's MediaServer ever asks them anything. The AudioServer stays in the shell's
        // cgroup: the shell asks it things synchronously (microphone permission) at any time.
        // Scopes ready in advance, so a renderer is moved into one microseconds after its spawn.
        // ravel-helper-launcher waits for its scope only while the shell places processes directly.
        Ravel::TabLifecycleManager::instance()->freezer().setDirectPlacementListener(Ravel::setHelperLauncherWaits);
        Ravel::TabLifecycleManager::instance()->freezer().prepareDirectPlacement();
        WebView::Application::process_manager().on_process_added = [](WebView::Process& process) {
            if (process.pid() <= 1)
                return;
            pid_t const pid = process.pid();
            pid_t owner = 0;
            if (process.type() == WebView::ProcessType::MediaServer || process.type() == WebView::ProcessType::VideoDecoderServer) {
                auto const ownerChild = process.owner_child_id();
                auto ownerProcess = ownerChild.has_value() ? WebView::Application::process_manager().find_child(*ownerChild) : Optional<WebView::Process&> {};
                if (!ownerProcess.has_value() || ownerProcess->type() != WebView::ProcessType::WebContent || ownerProcess->pid() <= 1) {
                    // A web worker's media: it stays in the shell's cgroup, so its launcher
                    // (HelperLauncherDir.h) must not wait for a scope.
                    Ravel::releaseHelperLauncher(pid);
                    return;
                }
                owner = ownerProcess->pid();
            } else if (process.type() != WebView::ProcessType::WebContent) {
                return;
            }
            auto* lifecycle = Ravel::TabLifecycleManager::instance();
            auto adopt = [lifecycle, pid, owner]() {
                if (owner > 1)
                    lifecycle->freezer().adoptHelperProcess(pid, owner);
                else
                    lifecycle->freezer().adoptProcess(pid);
                // Not given a scope (sleeping is off, no ready scope and no systemd): don't keep
                // its launcher waiting.
                if (!lifecycle->freezer().placementRequested(pid))
                    Ravel::releaseHelperLauncher(pid);
            };
            if (QThread::currentThread() == lifecycle->thread())
                adopt();
            else
                QMetaObject::invokeMethod(lifecycle, adopt, Qt::QueuedConnection);
            // The helper joins its renderer's tabs' process sets once ProcessManager lists it
            // (right after this callback returns).
            if (owner > 1) {
                QMetaObject::invokeMethod(lifecycle, [lifecycle, owner]() {
                    lifecycle->resyncTabsHostedBy(owner);
                }, Qt::QueuedConnection);
            }
        };
        // Off Wayland / offscreen / missing protocols, each view asks the Compositor for CPU-shared
        // backing stores itself (RavelWebViewItem: set_presents_from_cpu_memory).

        // Ensure SIGTERM / SIGINT unwind cleanly through Qt and Ladybird ProcessManager
        // so zero WebContent/RequestServer/Compositor helper processes are orphaned.
        sigtermHandlerId = Core::EventLoop::register_signal(SIGTERM, [](int) {
            QTimer::singleShot(0, QCoreApplication::instance(), []() {
                QCoreApplication::exit(0);
            });
        });
        sigintHandlerId = Core::EventLoop::register_signal(SIGINT, [](int) {
            QTimer::singleShot(0, QCoreApplication::instance(), []() {
                QCoreApplication::exit(0);
            });
        });

        if (printGraphicsInfo) {
            bool done = false;
            QTimer timeout;
            timeout.setSingleShot(true);
            auto emitReport = [&]() {
                if (done)
                    return;
                done = true;
                timeout.stop();
                auto const eglCaps = Ravel::probe_egl_dmabuf_capabilities();
                bool const willUseQtDmaBuf = qtDmaBufEnabled && eglCaps.available;
                std::cout << "Qt platform: " << QGuiApplication::platformName().toStdString() << '\n';
                std::cout << "Graphics drivers: " << g_glDriverSource.toStdString();
                if (!g_glDriverRoot.isEmpty())
                    std::cout << " (" << g_glDriverRoot.toStdString() << ")";
                std::cout << '\n';
                if (nvidiaUnusable)
                    std::cout << "Graphics note: NVIDIA's own driver can't be loaded by the Nix package; drawing with the CPU\n";
                std::cout << "Qt Quick renderer: "
                          << (Ravel::is_software_scene_graph_requested() ? "software" : "OpenGL")
                          << '\n';
                std::cout << "Qt EGL dma-buf import: " << (eglCaps.available ? "supported" : "unavailable");
                if (!eglCaps.available && !eglCaps.unavailable_reason.isEmpty())
                    std::cout << " (" << eglCaps.unavailable_reason.toStdString() << ")";
                std::cout << '\n';
                std::cout << "EGL dma-buf modifiers: " << (eglCaps.has_dmabuf_modifiers ? "supported" : "unavailable") << '\n';
                if (!eglCaps.egl_vendor.isEmpty())
                    std::cout << "EGL vendor: " << eglCaps.egl_vendor.toStdString() << '\n';
                if (!eglCaps.gl_renderer.isEmpty())
                    std::cout << "GL renderer: " << eglCaps.gl_renderer.toStdString() << '\n';
                std::cout << "Wayland dma-buf surface: " << (waylandDmaBufSupported ? "supported" : "unavailable") << '\n';
                std::cout << "Expected presentationMode: "
                          << (willUseQtDmaBuf ? "qt-dmabuf" : (waylandDmaBufSupported ? "wayland-dmabuf" : "qsg-texture")) << '\n';
                auto const& presentationGpu = Ravel::presentation_gpu_info();
                if (presentationGpu.has_value()) {
                    std::cout << "Presentation GPU source: " << Ravel::presentation_gpu_source() << '\n';
                    std::cout << "Wayland DRM device: "
                              << major(presentationGpu->drm_device) << ":" << minor(presentationGpu->drm_device) << '\n';
                    std::cout << "Presentation GPU: " << presentationGpu->device_name.characters()
                              << " (" << std::hex << presentationGpu->vendor_id << ":" << presentationGpu->device_id
                              << std::dec << ")\n";
                    std::cout << "Importable XRGB8888 modifiers: "
                              << presentationGpu->drm_format_modifiers.size() << '\n';
                } else {
                    std::cout << "Presentation GPU: <none>\n";
                    // "timeout" here explains a bug report: the helpers run on their default GPU.
                    std::cout << "Presentation GPU source: " << Ravel::presentation_gpu_source() << '\n';
                    if (auto const liveModifiers = Ravel::presentation_drm_format_modifiers(); !liveModifiers.is_empty())
                        std::cout << "Importable XRGB8888 modifiers: " << liveModifiers.size() << '\n';
                }
                auto const report = webApp->describe_platform_features_for_report({});
                std::cout << report.characters();
                if (!report.ends_with('\n'))
                    std::cout << '\n';
                std::cout << std::flush;
                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(0); });
            };

            webApp->when_platform_features_are_current([&]() { emitReport(); });
            QObject::connect(&timeout, &QTimer::timeout, &app, [&]() { emitReport(); });
            timeout.start(5000);

            int const infoExitCode = app.exec();
            if (sigtermHandlerId != 0)
                Core::EventLoop::unregister_signal(sigtermHandlerId);
            if (sigintHandlerId != 0)
                Core::EventLoop::unregister_signal(sigintHandlerId);
            webApp.clear();
            return infoExitCode;
        }
    }

    int exitCode = 0;
    {
        QQmlApplicationEngine engine;
        QList<QQmlError> qmlWarnings;

        QObject::connect(
            &engine,
            &QQmlApplicationEngine::warnings,
            &app,
            [&qmlWarnings](const QList<QQmlError>& warnings) {
                for (const auto& warning : warnings) {
                    qmlWarnings.append(warning);
                    std::cerr << "QML warning: " << warning.toString().toStdString() << '\n';
                }
            });

        QObject::connect(
            &engine,
            &QQmlApplicationEngine::objectCreationFailed,
            &app,
            []() { QCoreApplication::exit(1); },
            Qt::QueuedConnection);

        Ravel::LoopbackVerifyHttpServer verifyPeekHttpServer;
        Ravel::LoopbackVerifyHttpServer verifyLifecycleServerB;
        // RAV-48: two more sites (127.0.0.3 / 127.0.0.4) so the Essential and Doze tabs in the
        // lifecycle self-test get renderer processes of their own, not one shared with a visible tab.
        Ravel::LoopbackVerifyHttpServer verifyLifecycleServerC;
        Ravel::LoopbackVerifyHttpServer verifyLifecycleServerD;
        // RAV-48 review #4: two more sites for the memory measurement (own renderers each).
        Ravel::LoopbackVerifyHttpServer verifyLifecycleServerE;
        Ravel::LoopbackVerifyHttpServer verifyLifecycleServerF;
        QString peekPage1Url;
        QString peekPage2Url;
        QString themeSyncUrl;
        QString lifecycleSpinUrl;
        QString lifecycleFormUrl;
        QString lifecyclePlainUrl;
        QString lifecyclePlainUrlC;
        QString lifecyclePlainUrlD;
        QString lifecycleHeavyUrlE;
        QString lifecycleHeavyUrlF;
        QString lifecycleUploadUrl;
        QString lifecycleSameSiteUrlF;
        if (verifyPeek || verifyThemeSync || verifyLifecycle) {
            if (!verifyPeekHttpServer.start(INADDR_LOOPBACK) || verifyPeekHttpServer.port() == 0) {
                std::cerr << "ravel-shell: verify loopback HTTP server failed to start\n";
                return 1;
            }
            if (verifyLifecycle) {
                // Bind a second distinct loopback IP (127.0.0.2) so Tab A and Tab B are distinct sites
                // under Ladybird site isolation and run in separate WebContent processes.
                if (!verifyLifecycleServerB.start(0x7f000002u) || verifyLifecycleServerB.port() == 0) {
                    std::cerr << "ravel-shell: verify lifecycle second loopback HTTP server failed to start\n";
                    return 1;
                }
                if (!verifyLifecycleServerC.start(0x7f000003u) || verifyLifecycleServerC.port() == 0
                    || !verifyLifecycleServerD.start(0x7f000004u) || verifyLifecycleServerD.port() == 0
                    || !verifyLifecycleServerE.start(0x7f000005u) || verifyLifecycleServerE.port() == 0
                    || !verifyLifecycleServerF.start(0x7f000006u) || verifyLifecycleServerF.port() == 0) {
                    std::cerr << "ravel-shell: verify lifecycle extra loopback HTTP servers failed to start\n";
                    return 1;
                }
            }
            peekPage1Url = QStringLiteral("http://127.0.0.1:%1/peek-1").arg(verifyPeekHttpServer.port());
            peekPage2Url = QStringLiteral("http://127.0.0.1:%1/peek-2").arg(verifyPeekHttpServer.port());
            themeSyncUrl = QStringLiteral("http://127.0.0.1:%1/theme-sync").arg(verifyPeekHttpServer.port());
            lifecycleSpinUrl = QStringLiteral("http://127.0.0.1:%1/lifecycle-spin").arg(verifyPeekHttpServer.port());
            lifecycleFormUrl = QStringLiteral("http://127.0.0.2:%1/lifecycle-form").arg(verifyLifecycleServerB.port());
            lifecyclePlainUrl = QStringLiteral("http://127.0.0.2:%1/lifecycle-plain").arg(verifyLifecycleServerB.port());
            if (verifyLifecycle) {
                lifecyclePlainUrlC = QStringLiteral("http://127.0.0.3:%1/lifecycle-plain").arg(verifyLifecycleServerC.port());
                lifecyclePlainUrlD = QStringLiteral("http://127.0.0.4:%1/lifecycle-plain").arg(verifyLifecycleServerD.port());
                lifecycleHeavyUrlE = QStringLiteral("http://127.0.0.5:%1/lifecycle-heavy").arg(verifyLifecycleServerE.port());
                lifecycleHeavyUrlF = QStringLiteral("http://127.0.0.6:%1/lifecycle-heavy").arg(verifyLifecycleServerF.port());
                lifecycleUploadUrl = QStringLiteral("http://127.0.0.5:%1/lifecycle-upload").arg(verifyLifecycleServerE.port());
                lifecycleSameSiteUrlF = QStringLiteral("http://127.0.0.6:%1/lifecycle-plain").arg(verifyLifecycleServerF.port());
            }
        }
        if (verifyThemeSync) {
            config->setThemeMode(QStringLiteral("dark"));
            config->setLinkOpenPosition(QStringLiteral("below-active"));
            config->setInheritFolder(true);
        }

        // RAV-48 step 3: three fixture sites (own renderers each) for --verify-resume.
        Ravel::ResumeFixtureServer resumeServerA;
        Ravel::ResumeFixtureServer resumeServerB;
        Ravel::ResumeFixtureServer resumeServerC;
        if (verifyResume) {
            if (!Ravel::ResumeFixtureServer::fixtureAvailable()) {
                std::cerr << "ravel-shell: --verify-resume needs a build with tests on (RAVEL_BUILD_TESTS=ON); this build has no fixture video\n";
                return 2;
            }
            if (!resumeServerA.start(0x7f000001u) || !resumeServerB.start(0x7f000002u) || !resumeServerC.start(0x7f000003u)) {
                std::cerr << "ravel-shell: verify-resume fixture servers failed to start (is the fixture video built in?)\n";
                return 1;
            }
        }

        // RAV-56: the --verify-crash fixture pages.
        Ravel::PageProblemFixtureServer pageProblemServer;
        if (verifyCrash && !pageProblemServer.start()) {
            std::cerr << "ravel-shell: verify-crash fixture server failed to start\n";
            return 1;
        }

        // RAV-57 M6: the --verify-download-flood fixture sites (127.0.0.1 and 127.0.0.2).
        Ravel::DownloadFloodFixtureServer downloadFloodSiteA;
        Ravel::DownloadFloodFixtureServer downloadFloodSiteB;
        if (verifyDownloadFlood)
            qputenv("RAVEL_TRACE_DOWNLOADS", "1");
        if (verifyDownloadFlood && (!downloadFloodSiteA.start(0x7f000001u) || !downloadFloodSiteB.start(0x7f000002u))) {
            std::cerr << "ravel-shell: verify-download-flood fixture servers failed to start\n";
            return 1;
        }

        Ravel::ContentBlockerFixtureServer contentBlockerServer;
        if (verifyContentBlocker && !contentBlockerServer.start(0x7f000002u)) {
            std::cerr << "ravel-shell: verify-content-blocker fixture server failed to start\n";
            return 1;
        }

        // RAV-73: the --verify-before-unload fixture server.
        Ravel::BeforeUnloadFixtureServer beforeUnloadServer;
        if (verifyBeforeUnload && !beforeUnloadServer.start()) {
            std::cerr << "ravel-shell: verify-before-unload fixture server failed to start\n";
            return 1;
        }

        QVariantMap initialProps;
        if (startInPeekMode) {
            initialProps.insert(QStringLiteral("startInPeekMode"), true);
            QString const effectivePeekUrl = verifyPeek ? peekPage1Url : peekUrl;
            if (!effectivePeekUrl.isEmpty())
                initialProps.insert(QStringLiteral("initialPeekUrl"), effectivePeekUrl);
        } else if (verifyThemeSync) {
            initialProps.insert(QStringLiteral("initialUrl"), themeSyncUrl);
        } else if (verifyLifecycle) {
            initialProps.insert(QStringLiteral("initialUrl"), lifecycleSpinUrl);
        } else if (verifyResume) {
            initialProps.insert(QStringLiteral("initialUrl"), resumeServerA.baseUrl() + QStringLiteral("/resume-start"));
        } else if (verifyResumeLive) {
            initialProps.insert(QStringLiteral("initialUrl"), verifyResumeLiveUrl);
        } else if (verifyCrash) {
            initialProps.insert(QStringLiteral("initialUrl"), pageProblemServer.baseUrl() + QStringLiteral("/crash-page"));
        } else if (verifyDownloadFlood) {
            initialProps.insert(QStringLiteral("initialUrl"), downloadFloodSiteA.baseUrl() + QStringLiteral("/flood?n=12&t=a"));
        } else if (verifyContentBlocker) {
            initialProps.insert(QStringLiteral("initialUrl"), contentBlockerServer.baseUrl() + QStringLiteral("/"));
        } else if (!initialUrl.isEmpty()) {
            initialProps.insert(QStringLiteral("initialUrl"), initialUrl);
        }
        initialProps.insert(QStringLiteral("sessionPersistenceEnabled"), sessionPersistenceEnabled);
        initialProps.insert(QStringLiteral("resetSession"), resetSession);
        bool const autoShowOnboarding = showOnboarding
            || (sessionPersistenceEnabled
                && !startInPeekMode
                && Ravel::OnboardingManager::instance()->shouldAutoShow());
        initialProps.insert(QStringLiteral("initialShowOnboarding"), autoShowOnboarding);
        engine.setInitialProperties(initialProps);

        Ravel::ChromeResolver::instance()->setQmlEngine(&engine);
        engine.loadFromModule(QStringLiteral("Ravel.Shell"), QStringLiteral("Main"));

        if (engine.rootObjects().isEmpty()) {
            std::cerr << "ravel-shell: failed to instantiate Main.qml\n";
            return 1;
        }

        // RAV-58 bug 1: if the window still can't get a renderer, Qt would abort (qFatal). Say why
        // and how to start anyway, and exit normally instead.
        if (auto* mainWindow = qobject_cast<QQuickWindow*>(engine.rootObjects().first())) {
            QObject::connect(mainWindow, &QQuickWindow::sceneGraphError, &app,
                [](QQuickWindow::SceneGraphError, QString const& message) {
                    std::cerr << "ravel-shell: the window could not start its renderer: "
                              << message.simplified().toStdString()
                              << " (graphics drivers: " << g_glDriverSource.toStdString()
                              << "). Starting Ravel with QT_QUICK_BACKEND=software draws without the GPU.\n";
                    QCoreApplication::exit(1);
                });
        }

        // RAV-48: tabs left frozen by a Ravel shell that crashed can never be woken again. Thaw
        // and stop their scopes now, so those renderers and helpers exit. Running shells' scopes
        // (this one, the user's open browser) are never touched.
        Ravel::TabLifecycleManager::instance()->freezer().cleanUpCrashedShellScopesOnce();

        if (auto* mediaCtrl = engine.rootObjects().first()->findChild<Ravel::MediaController*>(QStringLiteral("mediaController"))) {
            QPointer<Ravel::MediaController> safeMedia(mediaCtrl);
            QPointer<Ravel::PipGeometryStore> safePipStore(
                engine.rootObjects().first()->findChild<Ravel::PipGeometryStore*>(QStringLiteral("pipGeometryStore")));
            QPointer<Ravel::PeekGeometryStore> safePeekStore(
                engine.rootObjects().first()->findChild<Ravel::PeekGeometryStore*>(QStringLiteral("peekGeometryStore")));
            QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [safeMedia, safePipStore, safePeekStore, sessionPersistenceEnabled]() {
                Ravel::TabLifecycleManager::instance()->thawAllAndShutdown();
                if (safeMedia)
                    safeMedia->exitPip(false);
                if (sessionPersistenceEnabled && safePipStore)
                    safePipStore->saveNow();
                if (sessionPersistenceEnabled && safePeekStore)
                    safePeekStore->saveNow();
            });
        }

        // Start local single-instance ShellHandoff Unix socket listener when enabled
        // (or on an isolated temp socket during --verify-peek).
        std::optional<QTemporaryDir> verifyPeekTempDir;
        QString activeHandoffSocketPath = handoffSocketPath;
        if (verifyPeek) {
            verifyPeekTempDir.emplace(QStringLiteral("/tmp/rav-vp-XXXXXX"));
            if (activeHandoffSocketPath.isEmpty() && verifyPeekTempDir->isValid())
                activeHandoffSocketPath = verifyPeekTempDir->filePath(QStringLiteral("ravel/shell-handoff.sock"));
        }

        Ravel::ShellHandoff shellHandoff;
        if (!smokeTest && !activeHandoffSocketPath.isEmpty()) {
            QString listenErr;
            bool alreadyRunning = false;
            if (shellHandoff.startListening(activeHandoffSocketPath, &listenErr, &alreadyRunning)) {
                QPointer<QObject> safeRootObj(engine.rootObjects().first());
                QObject::connect(&shellHandoff, &Ravel::ShellHandoff::requestReceived, &app, [safeRootObj, config](QString const& action, QString const& url) {
                    if (!safeRootObj)
                        return;
                    if (action == QStringLiteral("raise")) {
                        std::cerr << "ravel-shell: handoff: a second launch raised this window\n";
                        QMetaObject::invokeMethod(
                            safeRootObj,
                            "openExternalUrlInMainWindow",
                            Q_ARG(QVariant, QString()));
                    } else if (action == QStringLiteral("peek") && config->peekEnabled()) {
                        QMetaObject::invokeMethod(
                            safeRootObj,
                            "openPeekWindow",
                            Q_ARG(QVariant, url),
                            Q_ARG(QVariant, url.isEmpty()));
                    } else {
                        QMetaObject::invokeMethod(
                            safeRootObj,
                            "openExternalUrlInMainWindow",
                            Q_ARG(QVariant, url));
                    }
                });
                QObject::connect(&app, &QCoreApplication::aboutToQuit, &shellHandoff, &Ravel::ShellHandoff::stop);
            } else if (alreadyRunning) {
                // A shell that doesn't take shell.lock (one from before RAV-56) owns the socket:
                // never carry on as a second browser on the same profile.
                QString handoffErr;
                bool const handedOver = activeHandoffSocketPath == handoffSocketPath
                    && requestRunningInstance(&handoffErr) == Ravel::ShellHandoff::SendStatus::Accepted;
                std::cerr << "ravel-shell: another Ravel is already running on this profile; "
                          << (handedOver ? "handed this launch over to it\n" : "not starting a second copy\n");
                return handedOver ? 0 : 1;
            } else {
                std::cerr << "ravel-shell: warning: handoff socket unavailable ("
                          << listenErr.toStdString() << ")\n";
            }
        }

        // Local sub-10ms OS Palette Provider socket ($XDG_RUNTIME_DIR/ravel/palette.sock):
        // STRICTLY DISABLED in tests, verify, smoke, and RAVEL_NO_SESSION unless an explicit
        // temp `--palette-socket <path>` is passed or isolated inside `--verify-palette`.
        QString activePaletteSocketPath;
        if (!explicitPaletteSocket.isEmpty()) {
            activePaletteSocketPath = explicitPaletteSocket;
        } else if (verifyPalette && verifyConfigSandboxDir && verifyConfigSandboxDir->isValid()) {
            activePaletteSocketPath = verifyConfigSandboxDir->filePath(QStringLiteral("runtime/ravel/palette.sock"));
        } else if (sessionPersistenceEnabled) {
            activePaletteSocketPath = Ravel::PaletteServer::defaultSocketPath();
        }

        Ravel::PaletteServer paletteServer;
        paletteServer.setProvider(Ravel::PaletteProvider::instance());
        if (!smokeTest && !activePaletteSocketPath.isEmpty()) {
            paletteServer.bindDynamicConfig(activePaletteSocketPath, config);
            QObject::connect(&app, &QCoreApplication::aboutToQuit, &paletteServer, &Ravel::PaletteServer::stop);
        }

        // Local opt-in live automation socket ($XDG_RUNTIME_DIR/ravel/automation.sock):
        // STRICTLY DISABLED by default (automation.enabled = false -> NEVER bound),
        // and disabled in tests/verify/smoke/RAVEL_NO_SESSION unless `--automation-socket <path>`
        // is explicitly passed.
        QString activeAutomationSocketPath;
        if (!explicitAutomationSocket.isEmpty()) {
            activeAutomationSocketPath = explicitAutomationSocket;
        } else if ((verifyAuthRead || verifyPrivateSession || verifyAgentBridge) && verifyConfigSandboxDir && verifyConfigSandboxDir->isValid()) {
            activeAutomationSocketPath = verifyConfigSandboxDir->filePath(QStringLiteral("runtime/ravel/automation.sock"));
        } else if (sessionPersistenceEnabled) {
            activeAutomationSocketPath = Ravel::AutomationServer::defaultSocketPath();
        }

        if (auto* tabMgr = engine.rootObjects().first()->findChild<Ravel::TabManager*>(QStringLiteral("tabManager")))
            Ravel::RulesManager::instance()->bind(tabMgr, config);

        Ravel::AuthReadService authReadService;
        authReadService.setConfig(config);
        Ravel::AgentBridgeService agentBridgeService;
        agentBridgeService.setConfig(config);
        agentBridgeService.setLifecycleManager(Ravel::TabLifecycleManager::instance());
        // RAV-54 Step A: hold the shared Sandboxed login session while a Sandboxed Space can use it,
        // so unloading every Sandboxed tab never signs the assistant (or the user) out.
        Ravel::PrivateSessionKeeper privateSessionKeeper;
        privateSessionKeeper.setConfig(config);
        if (auto* tabMgr = engine.rootObjects().first()->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"))) {
            authReadService.setTabManager(tabMgr);
            agentBridgeService.setTabManager(tabMgr);
            privateSessionKeeper.setTabManager(tabMgr);
        }
        QObject::connect(&app, &QCoreApplication::aboutToQuit, &privateSessionKeeper, &Ravel::PrivateSessionKeeper::shutdown);

        Ravel::AutomationServer automationServer;
        automationServer.setConfig(config);
        automationServer.setAuthReadService(&authReadService);
        automationServer.setAgentBridgeService(&agentBridgeService);
        if (!smokeTest && !activeAutomationSocketPath.isEmpty()) {
            automationServer.bindDynamicConfig(activeAutomationSocketPath, config);
            QObject::connect(&app, &QCoreApplication::aboutToQuit, &automationServer, &Ravel::AutomationServer::stop);
        }

        if (sessionPersistenceEnabled) {
            auto* updateWatcher = Ravel::UpdateWatcher::instance();
            if (auto* tabMgr = engine.rootObjects().first()->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"))) {
                QPointer<Ravel::TabManager> safeTabMgr(tabMgr);
                QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [safeTabMgr]() {
                    if (safeTabMgr)
                        safeTabMgr->saveSessionNow();
                });
                updateWatcher->setSaveSessionCallback([safeTabMgr]() {
                    if (safeTabMgr)
                        safeTabMgr->saveSessionNow();
                });
                updateWatcher->setPrepareRestartCallback(
                    [safeTabMgr](std::function<void()> onApproved, std::function<void()> onCancelled) {
                        if (!safeTabMgr)
                            return true;
                        return safeTabMgr->prepareQuitForCallback(std::move(onApproved), std::move(onCancelled));
                    });
                QObject::connect(updateWatcher, &Ravel::UpdateWatcher::restartFailed, &app, [safeTabMgr](QString const&) {
                    if (safeTabMgr)
                        safeTabMgr->recoverFromFailedRestart();
                });
            }
            QPointer<Ravel::ShellHandoff> safeHandoff(&shellHandoff);
            QPointer<Ravel::PaletteServer> safePaletteServer(&paletteServer);
            QPointer<Ravel::AutomationServer> safeAutomationServer(&automationServer);
            updateWatcher->setPreRestartCallback([safeHandoff, safePaletteServer, safeAutomationServer]() {
                if (safeHandoff)
                    safeHandoff->stop();
                if (safePaletteServer)
                    safePaletteServer->stop();
                if (safeAutomationServer)
                    safeAutomationServer->stop();
            });
            updateWatcher->startWatching(launchWrapperBinary, 600, initialLaunchArg0);
        }

        Ravel::GlassBridge glassBridge;
        Ravel::GlassBridge peekGlassBridge;
        if (auto* rootWindow = qobject_cast<QQuickWindow*>(engine.rootObjects().first())) {
            QPointer<QQuickWindow> safeWindow(rootWindow);
            QPointer<QQuickItem> safeCanvas(rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame")));
            auto syncBlurRegion = [&glassBridge, safeWindow, safeCanvas, config]() {
                if (!safeWindow)
                    return;
                QRect canvasRect;
                if (safeCanvas) {
                    canvasRect = QRect(
                        static_cast<int>(std::lround(safeCanvas->x())),
                        static_cast<int>(std::lround(safeCanvas->y())),
                        static_cast<int>(std::lround(safeCanvas->width())),
                        static_cast<int>(std::lround(safeCanvas->height())));
                }
                bool const wantBlur = config->glassAvailable() && config->chromeMode() != QStringLiteral("none");
                glassBridge.updateBlurRegion(safeWindow, canvasRect, wantBlur);
            };
            QObject::connect(rootWindow, &QWindow::widthChanged, &glassBridge, syncBlurRegion);
            QObject::connect(rootWindow, &QWindow::heightChanged, &glassBridge, syncBlurRegion);
            QObject::connect(rootWindow, &QWindow::visibleChanged, &glassBridge, syncBlurRegion);
            QObject::connect(config, &Ravel::RavelConfig::configChanged, &glassBridge, syncBlurRegion);
            if (safeCanvas) {
                QObject::connect(safeCanvas, &QQuickItem::xChanged, &glassBridge, syncBlurRegion);
                QObject::connect(safeCanvas, &QQuickItem::yChanged, &glassBridge, syncBlurRegion);
                QObject::connect(safeCanvas, &QQuickItem::widthChanged, &glassBridge, syncBlurRegion);
                QObject::connect(safeCanvas, &QQuickItem::heightChanged, &glassBridge, syncBlurRegion);
            }
            QTimer::singleShot(0, &glassBridge, syncBlurRegion);

            if (auto* peekWin = rootWindow->findChild<QQuickWindow*>(QStringLiteral("peekWindow"))) {
                QPointer<QQuickWindow> safePeekWin(peekWin);
                QPointer<QQuickItem> safePeekCanvas(peekWin->findChild<QQuickItem*>(QStringLiteral("peekCanvasContainer")));
                auto syncPeekBlur = [&peekGlassBridge, safePeekWin, safePeekCanvas, config]() {
                    if (!safePeekWin)
                        return;
                    if (!safePeekWin->isVisible()) {
                        peekGlassBridge.clearBlurRegion();
                        return;
                    }
                    QRect canvasRect;
                    if (safePeekCanvas) {
                        canvasRect = QRect(
                            static_cast<int>(std::lround(safePeekCanvas->x())),
                            static_cast<int>(std::lround(safePeekCanvas->y())),
                            static_cast<int>(std::lround(safePeekCanvas->width())),
                            static_cast<int>(std::lround(safePeekCanvas->height())));
                    }
                    peekGlassBridge.updateBlurRegion(safePeekWin, canvasRect, config->glassAvailable());
                };
                QObject::connect(peekWin, &QWindow::widthChanged, &peekGlassBridge, syncPeekBlur);
                QObject::connect(peekWin, &QWindow::heightChanged, &peekGlassBridge, syncPeekBlur);
                QObject::connect(peekWin, &QWindow::visibleChanged, &peekGlassBridge, syncPeekBlur);
                QObject::connect(config, &Ravel::RavelConfig::configChanged, &peekGlassBridge, syncPeekBlur);
                if (safePeekCanvas) {
                    QObject::connect(safePeekCanvas, &QQuickItem::xChanged, &peekGlassBridge, syncPeekBlur);
                    QObject::connect(safePeekCanvas, &QQuickItem::yChanged, &peekGlassBridge, syncPeekBlur);
                    QObject::connect(safePeekCanvas, &QQuickItem::widthChanged, &peekGlassBridge, syncPeekBlur);
                    QObject::connect(safePeekCanvas, &QQuickItem::heightChanged, &peekGlassBridge, syncPeekBlur);
                }
            }
        }

        Ravel::VerifyContext verifyCtx;
        verifyCtx.app = &app;
        verifyCtx.engine = &engine;
        verifyCtx.qmlWarnings = &qmlWarnings;
        verifyCtx.config = config;
        verifyCtx.shellHandoff = &shellHandoff;
        verifyCtx.paletteServer = &paletteServer;
        verifyCtx.automationServer = &automationServer;
        verifyCtx.authReadService = &authReadService;
        verifyCtx.agentBridgeService = &agentBridgeService;
        verifyCtx.privateSessionKeeper = &privateSessionKeeper;
        verifyCtx.verifyPeekHttpServer = &verifyPeekHttpServer;
        verifyCtx.verifyLifecycleServerB = &verifyLifecycleServerB;
        verifyCtx.verifyLifecycleServerC = &verifyLifecycleServerC;
        verifyCtx.verifyLifecycleServerD = &verifyLifecycleServerD;
        verifyCtx.verifyLifecycleServerE = &verifyLifecycleServerE;
        verifyCtx.verifyLifecycleServerF = &verifyLifecycleServerF;
        verifyCtx.peekPage1Url = peekPage1Url;
        verifyCtx.peekPage2Url = peekPage2Url;
        verifyCtx.themeSyncUrl = themeSyncUrl;
        verifyCtx.lifecycleSpinUrl = lifecycleSpinUrl;
        verifyCtx.lifecycleFormUrl = lifecycleFormUrl;
        verifyCtx.lifecyclePlainUrl = lifecyclePlainUrl;
        verifyCtx.lifecyclePlainUrlC = lifecyclePlainUrlC;
        verifyCtx.lifecyclePlainUrlD = lifecyclePlainUrlD;
        verifyCtx.lifecycleHeavyUrlE = lifecycleHeavyUrlE;
        verifyCtx.lifecycleHeavyUrlF = lifecycleHeavyUrlF;
        verifyCtx.lifecycleUploadUrl = lifecycleUploadUrl;
        verifyCtx.lifecycleSameSiteUrlF = lifecycleSameSiteUrlF;
        verifyCtx.verifyConfigSandboxDir = verifyConfigSandboxDir ? &*verifyConfigSandboxDir : nullptr;
        verifyCtx.verifyPeekTempDir = verifyPeekTempDir ? &*verifyPeekTempDir : nullptr;
        verifyCtx.verifySandboxConfigPath = verifySandboxConfigPath;
        verifyCtx.verifySandboxThemePath = verifySandboxThemePath;
        verifyCtx.verifySandboxSessionPath = verifySandboxSessionPath;
        verifyCtx.verifySandboxDownloadsDir = verifySandboxDownloadsDir;
        verifyCtx.activeHandoffSocketPath = activeHandoffSocketPath;
        verifyCtx.activePaletteSocketPath = activePaletteSocketPath;
        verifyCtx.activeAutomationSocketPath = activeAutomationSocketPath;
        verifyCtx.renderCheckUrl = renderCheckUrl;
        verifyCtx.exerciseHoverOverlay = exerciseHoverOverlay;
        verifyCtx.verifyRoundedCorners = verifyRoundedCorners;
        verifyCtx.verifyFrostedPeek = verifyFrostedPeek;
        verifyCtx.verifyHtmlFullscreen = verifyHtmlFullscreen;
        verifyCtx.verifyUnload = verifyUnload;
        verifyCtx.verifyMediaMpris = verifyMediaMpris;
        verifyCtx.snapshots = verifySnapshots;

        struct VerifyDispatchEntry {
            bool enabled { false };
            bool requireRootObject { false };
            std::function<bool(Ravel::VerifyContext&)> run;
        };
        std::vector<VerifyDispatchEntry> const verifyDispatch = {
            { smokeTest, false, Ravel::runVerifySmoke },
            { renderCheck, false, Ravel::runVerifyRenderCheck },
            { verifyPeek, false, Ravel::runVerifyPeek },
            { verifyThemeSync, false, Ravel::runVerifyThemeSync },
            { verifySettings, false, Ravel::runVerifySettings },
            { verifyResume, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runSmartResumeVerify(engine, resumeServerA, resumeServerB.baseUrl(), resumeServerC.baseUrl());
                });
                return true;
            } },
            { !verifyResume && verifySleepUi, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() { Ravel::runSleepUiVerify(engine); });
                return true;
            } },
            { !verifyResume && !verifySleepUi && verifyStartPage, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() { Ravel::runStartPageVerify(engine); });
                return true;
            } },
            { !verifyResume && !verifySleepUi && !verifyStartPage && verifyMediaSpaces, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() { Ravel::runMediaSpacesVerify(engine); });
                return true;
            } },
            { !verifyResume && !verifySleepUi && !verifyStartPage && !verifyMediaSpaces && !verifyResumeRestartPhase.isEmpty(), false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runSmartResumeRestartPhase(engine, verifyResumeRestartPhase, verifyResumeFixtureBase);
                });
                return true;
            } },
            { !verifyResume && !verifySleepUi && !verifyStartPage && !verifyMediaSpaces && verifyResumeRestartPhase.isEmpty() && verifyResumeLive, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runSmartResumeLive(engine, verifyResumeLiveUrl, verifyResumeSeconds > 1.0 ? verifyResumeSeconds : 761.0);
                });
                return true;
            } },
            { verifyCrash, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runPageProblemVerify(engine, pageProblemServer, qmlWarnings);
                });
                return true;
            } },
            { verifySelect, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runSelectDropdownVerify(engine, qmlWarnings);
                });
                return true;
            } },
            { verifyDownloadFlood, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runDownloadFloodVerify(engine, downloadFloodSiteA, downloadFloodSiteB, qmlWarnings);
                });
                return true;
            } },
            { verifyContentBlocker, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runContentBlockerVerify(engine, contentBlockerServer, qmlWarnings);
                });
                return true;
            } },
            { verifyBeforeUnload, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runBeforeUnloadVerify(engine, beforeUnloadServer, qmlWarnings);
                });
                return true;
            } },
            // RAV-53 §5.2 / §5.3: --record-motion and --verify-motion.
            { motionHarness, true, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    auto* motionWindow = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
                    if (!motionWindow) {
                        std::cerr << "ravel-shell: motion harness needs the main window\n";
                        QCoreApplication::exit(1);
                        return;
                    }
                    int const rc = verifyMotion
                        ? Ravel::MotionHarness::verifyMotion(motionWindow)
                        : Ravel::MotionHarness::recordMotion(motionWindow, recordMotionScenario, recordMotionOut);
                    QCoreApplication::exit(rc);
                });
                return true;
            } },
        };
        for (auto const& entry : verifyDispatch) {
            if (entry.enabled && (!entry.requireRootObject || !engine.rootObjects().isEmpty())) {
                if (!entry.run(verifyCtx))
                    return 1;
            }
        }



        if (verifyLifecycle) {
            QTimer::singleShot(0, &app, [&]() {
                auto* rootObj = engine.rootObjects().first();
                auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* lifecycle = Ravel::TabLifecycleManager::instance();

                int lcFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++lcFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                auto pumpUntil = [](std::function<bool()> const& pred, int timeoutMs = 6000) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    return pred();
                };

                auto pumpMs = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                        QThread::msleep(8);
                    }
                };

                auto evalJsSync = [&](Ravel::RavelWebViewItem* view, QString const& script, int timeoutMs = 2000) -> QString {
                    if (!view)
                        return {};
                    // Shared state: a reply that arrives after the timeout must not write to this
                    // (by then gone) stack frame.
                    struct Reply {
                        bool done { false };
                        QString out;
                    };
                    auto reply = std::make_shared<Reply>();
                    view->evaluateJavaScript(script, [reply](QString const& res) {
                        reply->out = res;
                        reply->done = true;
                    });
                    pumpUntil([&]() { return reply->done; }, timeoutMs);
                    return reply->out;
                };

                if (!rootWindow || !tabMgr || !lifecycle) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing rootWindow/tabManager/lifecycle"));
                    QCoreApplication::exit(1);
                    return;
                }

                // Verify real kernel PSI trigger armed cleanly on startup, then disable passive host-noise
                // PSI discard during Steps 1-3 via config so unrelated host activity cannot discard Tab A mid-freeze test.
                bool const realPsiArmedAtStart = lifecycle->psiAvailable() && lifecycle->psiMonitor().isArmed();
                config->setLifecyclePsiDiscard(false);
                config->flushPendingWrites();

                // Wait for Tab A (/lifecycle-spin) to finish loading and expose a live WebContent PID
                int const tabA = tabMgr->activeTabId();
                Ravel::RavelWebViewItem* viewA = nullptr;
                bool const tabAReady = pumpUntil([&]() {
                    viewA = tabMgr->webViewForTab(tabA);
                    return viewA && viewA->webContentPid() > 1 && !viewA->isLoading() && viewA->url().contains(QStringLiteral("/lifecycle-spin"));
                }, 8000);
                pid_t const pidA = viewA ? static_cast<pid_t>(viewA->webContentPid()) : 0;

                // Scroll Tab A to y=640 and confirm JS loop + CPU ticks are actively spinning while awake
                if (tabAReady) {
                    viewA->runJavaScript(QStringLiteral("window.scrollTo(0, 640);"));
                    pumpMs(150);
                }
                int const ticksAwake1 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();
                pumpMs(120);
                int const ticksAwake2 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();
                double const scrollBeforeFreeze = evalJsSync(viewA, QStringLiteral("String(window.scrollY || 0)")).toDouble();

                // Open and activate Tab B (/lifecycle-form) so Tab A moves to background
                int const tabB = tabMgr->createTab(lifecycleFormUrl, true, -1, true);
                Ravel::RavelWebViewItem* viewB = nullptr;
                bool const tabBReady = pumpUntil([&]() {
                    viewB = tabMgr->webViewForTab(tabB);
                    return viewB && viewB->webContentPid() > 1 && !viewB->isLoading() && viewB->url().contains(QStringLiteral("/lifecycle-form"));
                }, 8000);
                pid_t const pidB = viewB ? static_cast<pid_t>(viewB->webContentPid()) : 0;

                // ---- Step 1: Real Kernel cgroup v2 Freeze + 0.0% CPU Delta Over 300ms ----
                bool const freezeRequested = tabAReady && lifecycle->freezeAvailable() && lifecycle->freezeTabNow(tabA);
                bool const frozenInKernel = freezeRequested && pumpUntil([&]() {
                    return lifecycle->freezer().isPidFrozen(pidA)
                        && tabMgr->tabLifecycleState(tabA) == QStringLiteral("frozen");
                }, 4000);

                QString const scopeDirA = lifecycle->freezer().cgroupDirForPid(pidA);
                // RAV-48 soak fix: one scope per process (ravel-tab-process-<shell>-<n>.scope), for its whole life.
                QString const expectedScopeSuffix = QStringLiteral("/") + lifecycle->freezer().scopeNameForTab(tabA);
                QString cgroupEventsText;
                if (!scopeDirA.isEmpty()) {
                    QFile ef(scopeDirA + QStringLiteral("/cgroup.events"));
                    if (ef.open(QIODevice::ReadOnly))
                        cgroupEventsText = QString::fromUtf8(ef.readAll());
                }
                bool const eventsFrozen1 = Ravel::CgroupFreezer::parseCgroupEventsFrozen(cgroupEventsText.toUtf8());

                // Allow kernel freeze to settle briefly, then sample /proc/<pidA>/stat over 320ms
                pumpMs(40);
                quint64 cpuStart = 0;
                quint64 cpuEnd = 0;
                bool const readStartOk = Ravel::CgroupFreezer::readProcCpuTicks(pidA, cpuStart);
                pumpMs(320);
                bool const readEndOk = Ravel::CgroupFreezer::readProcCpuTicks(pidA, cpuEnd);
                quint64 const cpuDeltaFrozen = (readStartOk && readEndOk && cpuEnd >= cpuStart) ? (cpuEnd - cpuStart) : 999999;

                bool const step1Ok = tabAReady && tabBReady && (pidA > 1) && (pidB > 1) && (pidA != pidB)
                    && (ticksAwake2 > ticksAwake1)
                    && (scrollBeforeFreeze >= 600.0)
                    && frozenInKernel
                    && scopeDirA.endsWith(expectedScopeSuffix)
                    && QFileInfo(scopeDirA).fileName().startsWith(QStringLiteral("ravel-tab-process-%1-").arg(::getpid()))
                    && eventsFrozen1
                    && readStartOk && readEndOk
                    && (cpuDeltaFrozen == 0);
                reportStep(
                    QStringLiteral("1.kernel-cgroup-freeze"),
                    step1Ok,
                    QStringLiteral("backend=%1 pidA=%2 scope=%3 eventsFrozen=%4 cpuTicksDelta320ms=%5 awakeTicks=%6->%7")
                        .arg(lifecycle->freezeBackend())
                        .arg(static_cast<qint64>(pidA))
                        .arg(QFileInfo(scopeDirA).fileName())
                        .arg(eventsFrozen1 ? "1" : "0")
                        .arg(cpuDeltaFrozen)
                        .arg(ticksAwake1)
                        .arg(ticksAwake2));

                // ---- Step 2: Instant Synchronous Thaw (<50ms) + Exact Scroll & JS Resume ----
                QElapsedTimer thawWall;
                thawWall.start();
                tabMgr->activateTab(tabA);
                double const wallThawMs = static_cast<double>(thawWall.nsecsElapsed()) / 1e6;
                double const sysfsThawMs = lifecycle->lastThawLatencyMs();
                bool const thawedInKernel = !lifecycle->freezer().isPidFrozen(pidA)
                    && tabMgr->tabLifecycleState(tabA) == QStringLiteral("active");

                int const ticksResume1 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();
                double const scrollAfterThaw = evalJsSync(viewA, QStringLiteral("String(window.scrollY || 0)")).toDouble();
                pumpMs(120);
                int const ticksResume2 = evalJsSync(viewA, QStringLiteral("String(window.__ticks || 0)")).toInt();

                bool const step2Ok = thawedInKernel
                    && (sysfsThawMs < 50.0)
                    && (wallThawMs < 50.0)
                    && (scrollAfterThaw >= 600.0)
                    && (ticksResume1 >= ticksAwake2)
                    && (ticksResume2 > ticksResume1);
                reportStep(
                    QStringLiteral("2.instant-thaw-and-resume"),
                    step2Ok,
                    QStringLiteral("sysfsThawMs=%1 wallActivateMs=%2 scrollY=%3 ticks=%4->%5")
                        .arg(QString::number(sysfsThawMs, 'f', 3))
                        .arg(QString::number(wallThawMs, 'f', 3))
                        .arg(scrollAfterThaw)
                        .arg(ticksResume1)
                        .arg(ticksResume2));

                // ---- Step 3: Kept-awake reasons (Split View, Audio, Agent, Settings, Always awake) and
                // RAV-48 sleep levels (Essentials freeze and never unload; pinned tabs unload after 2 h) ----
                int const splitTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->splitTabs(tabA, splitTab);
                int const pinnedTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->setTabPinned(pinnedTab, true);
                int const essentialTab = tabMgr->createTab(lifecyclePlainUrlC, false, -1, true);
                tabMgr->setTabEssential(essentialTab, true);
                int const audioTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->setTabAudibleForTesting(audioTab, true);
                int const agentTab = tabMgr->createTab(lifecyclePlainUrl, false, -1, true);
                tabMgr->setTabAgentActive(agentTab, true);
                int const settingsTab = tabMgr->openSettings();
                int const alwaysAwakeTab = tabMgr->createTab(lifecyclePlainUrlD, false, -1, true);
                tabMgr->setTabSleepLevel(alwaysAwakeTab, QStringLiteral("always-awake"));
                tabMgr->activateTab(tabA);

                pumpUntil([&]() {
                    auto hasPid = [&](int tid) {
                        auto* v = tabMgr->webViewForTab(tid);
                        return v && v->webContentPid() > 1 && !v->isLoading();
                    };
                    return hasPid(splitTab) && hasPid(pinnedTab) && hasPid(essentialTab) && hasPid(audioTab) && hasPid(agentTab)
                        && hasPid(alwaysAwakeTab);
                }, 5000);

                qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
                qint64 const twoHoursAgo = nowMs - 2LL * 60LL * 60LL * 1000LL - 60LL * 1000LL;
                for (int tid : { splitTab, pinnedTab, essentialTab, audioTab, agentTab, settingsTab, alwaysAwakeTab })
                    tabMgr->setTabLastActivatedMsForTesting(tid, twoHoursAgo);
                // Keep Tab B recent during Step 3 so only exempt tabs are tested by the sweep
                tabMgr->setTabLastActivatedMsForTesting(tabB, nowMs);

                lifecycle->runLifecycleSweepNow(nowMs);
                pumpUntil([&]() {
                    return tabMgr->isTabUnloaded(pinnedTab) && tabMgr->tabLifecycleState(essentialTab) == QStringLiteral("frozen");
                }, 3000);
                pumpMs(100);

                auto staysAwake = [&](int tid) -> bool {
                    QString const st = tabMgr->tabLifecycleState(tid);
                    return !tabMgr->isTabUnloaded(tid) && st != QStringLiteral("frozen") && st != QStringLiteral("discarded")
                        && st != QStringLiteral("dozing");
                };
                bool const step3Ok = staysAwake(tabA)
                    && staysAwake(splitTab)
                    && staysAwake(audioTab)
                    && staysAwake(agentTab)
                    && staysAwake(settingsTab)
                    && staysAwake(alwaysAwakeTab)
                    && tabMgr->tabLifecycleState(essentialTab) == QStringLiteral("frozen") && !tabMgr->isTabUnloaded(essentialTab)
                    && tabMgr->isTabUnloaded(pinnedTab);
                reportStep(
                    QStringLiteral("3.kept-awake-and-sleep-levels"),
                    step3Ok,
                    QStringLiteral("active=%1 split=%2 pinned=%3 essential=%4 audio=%5 agent=%6 settings=%7 always-awake=%8 pinnedBlockers=%9")
                        .arg(tabMgr->tabLifecycleState(tabA),
                            tabMgr->tabLifecycleState(splitTab),
                            tabMgr->tabLifecycleState(pinnedTab),
                            tabMgr->tabLifecycleState(essentialTab),
                            tabMgr->tabLifecycleState(audioTab),
                            tabMgr->tabLifecycleState(agentTab),
                            tabMgr->tabLifecycleState(settingsTab),
                            tabMgr->tabLifecycleState(alwaysAwakeTab),
                            Ravel::DiscardBlocker::names(lifecycle->lastDiscardBlockers(pinnedTab)).join(QLatin1Char(','))));

                // ---- Step 3b (RAV-48): Doze keeps a tab running in its own scope at low CPU priority ----
                bool const dozeOk = [&]() -> bool {
                    tabMgr->setTabSleepLevel(alwaysAwakeTab, QStringLiteral("doze"));
                    auto* dozeView = tabMgr->webViewForTab(alwaysAwakeTab);
                    pid_t const dozePid = dozeView ? static_cast<pid_t>(dozeView->webContentPid()) : 0;
                    bool const slept = lifecycle->sleepTabNow(alwaysAwakeTab);
                    pumpMs(150);
                    QString const dozeDir = lifecycle->freezer().cgroupDirForTab(alwaysAwakeTab);
                    QString weightText;
                    if (!dozeDir.isEmpty()) {
                        QFile wf(dozeDir + QStringLiteral("/cpu.weight"));
                        if (wf.open(QIODevice::ReadOnly))
                            weightText = QString::fromUtf8(wf.readAll()).trimmed();
                    }
                    bool const ok = slept && dozePid > 1
                        && tabMgr->tabLifecycleState(alwaysAwakeTab) == QStringLiteral("dozing")
                        && !lifecycle->freezer().isPidFrozen(dozePid)
                        && !dozeDir.isEmpty() && lifecycle->freezer().cgroupDirForPid(dozePid) == dozeDir
                        && lifecycle->freezer().appliedCpuWeight(alwaysAwakeTab) == Ravel::CgroupFreezer::kDozeCpuWeight;
                    reportStep(
                        QStringLiteral("3b.doze-low-priority"),
                        ok,
                        QStringLiteral("state=%1 scope=%2 cpu.weight=%3 applied=%4")
                            .arg(tabMgr->tabLifecycleState(alwaysAwakeTab), QFileInfo(dozeDir).fileName(),
                                weightText.isEmpty() ? QStringLiteral("(via systemd)") : weightText)
                            .arg(lifecycle->freezer().appliedCpuWeight(alwaysAwakeTab)));
                    return ok;
                }();
                Q_UNUSED(dozeOk);

                // Clean up extra exemption tabs so Step 4 targets Tab B cleanly
                tabMgr->unsplitTab(splitTab);
                tabMgr->closeTab(splitTab);
                tabMgr->closeTab(pinnedTab);
                tabMgr->closeTab(essentialTab);
                tabMgr->closeTab(audioTab);
                tabMgr->closeTab(agentTab);
                tabMgr->closeTab(settingsTab);
                tabMgr->closeTab(alwaysAwakeTab);

                // ---- Step 4: Stage-2 PSI Discard (0-RAM WebContent teardown + safe snapshot restore) ----
                config->setLifecyclePsiDiscard(true);
                config->flushPendingWrites();
                bool const psiArmedForStep4 = !lifecycle->psiAvailable() || lifecycle->psiMonitor().isArmed();
                tabMgr->activateTab(tabB);
                pumpMs(100);
                viewB->runJavaScript(QStringLiteral(
                    "window.scrollTo(0, 720);"
                    "document.getElementById('draft-note').value = 'saved-before-psi';"
                    "document.getElementById('user-pass').value = 'top-secret-pw';"));
                pumpMs(120);
                QString const preDiscardCheck = evalJsSync(viewB, QStringLiteral(
                    "JSON.stringify({ y: Math.round(window.scrollY), note: document.getElementById('draft-note').value, pw: document.getElementById('user-pass').value })"));

                // Move Tab B to background by activating Tab A
                tabMgr->activateTab(tabA);
                pumpMs(80);
                // RAV-48: memory pressure never unloads a tab seen in the last 10 minutes, and only acts
                // when the system is really short of memory (here: a simulated 6% available).
                tabMgr->setTabLastActivatedMsForTesting(tabB, QDateTime::currentMSecsSinceEpoch() - 11LL * 60LL * 1000LL);
                lifecycle->psiMonitor().setSampleProviderForTesting([]() {
                    return Ravel::PressureSample { .someAvg10 = 42.0, .fullAvg10 = 3.0, .memAvailableBytes = 6, .memTotalBytes = 100 };
                });

                bool const psiTriggered = lifecycle->psiMonitor().simulateMemoryPressureForTesting(42.0, /*bypassCooldown=*/true);
                bool const tabBDiscarded = psiTriggered && pumpUntil([&]() {
                    return tabMgr->tabLifecycleState(tabB) == QStringLiteral("discarded")
                        && tabMgr->isTabUnloaded(tabB)
                        && viewB->webContentPid() == 0;
                }, 4000);

                // Confirm pidB actually terminated (0 MB RAM!)
                bool const pidBTerminated = tabBDiscarded && pumpUntil([&]() {
                    return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(static_cast<qint64>(pidB)));
                }, 3000);

                // Verify in-memory snapshot captured safe field + scrollY and STRICTLY excluded password & csrf
                bool snapshotClean = false;
                if (auto const* tbEntry = tabMgr->tabById(tabB); tbEntry && tbEntry->discardSnapshot.has_value()) {
                    auto const& snap = *tbEntry->discardSnapshot;
                    bool hasSafeNote = false;
                    bool leakedSecret = false;
                    for (auto const& f : snap.fields) {
                        if (f.id == QStringLiteral("draft-note") && f.value == QStringLiteral("saved-before-psi"))
                            hasSafeNote = true;
                        if (f.value.contains(QStringLiteral("top-secret-pw"))
                            || f.value.contains(QStringLiteral("secret-csrf"))
                            || f.type == QStringLiteral("password")
                            || f.type == QStringLiteral("hidden")) {
                            leakedSecret = true;
                        }
                    }
                    snapshotClean = snap.valid && snap.scrollY >= 700.0 && hasSafeNote && !leakedSecret;
                }

                // Reactivate Tab B -> reloads cleanly and restores scrollY + safe input (never password!)
                tabMgr->activateTab(tabB);
                bool const tabBReloaded = pumpUntil([&]() {
                    return viewB && viewB->webContentPid() > 1 && !viewB->isLoading()
                        && viewB->url().contains(QStringLiteral("/lifecycle-form"));
                }, 8000);
                pumpMs(260); // Wait for restore script + 150ms post-layout retry

                QString const restoredJson = evalJsSync(viewB, QStringLiteral(
                    "JSON.stringify({ y: Math.round(window.scrollY), note: document.getElementById('draft-note').value, pw: document.getElementById('user-pass').value })"));
                QJsonObject const restoredObj = QJsonDocument::fromJson(restoredJson.toUtf8()).object();
                int const restoredY = restoredObj.value(QStringLiteral("y")).toInt(-1);
                QString const restoredNote = restoredObj.value(QStringLiteral("note")).toString();
                QString const restoredPw = restoredObj.value(QStringLiteral("pw")).toString();

                bool const step4Ok = psiArmedForStep4 && tabBDiscarded && pidBTerminated && snapshotClean && tabBReloaded
                    && (restoredY >= 700)
                    && (restoredNote == QStringLiteral("saved-before-psi"))
                    && restoredPw.isEmpty();
                reportStep(
                    QStringLiteral("4.psi-discard-and-restore"),
                    step4Ok,
                    QStringLiteral("psiArmed=%1 pidB=%2 pidBTerminated=%3 snapshotClean=%4 pre=%5 post=%6")
                        .arg(psiArmedForStep4 ? "true" : "false")
                        .arg(static_cast<qint64>(pidB))
                        .arg(pidBTerminated ? "true" : "false")
                        .arg(snapshotClean ? "true" : "false")
                        .arg(preDiscardCheck, restoredJson));

                lifecycle->psiMonitor().setSampleProviderForTesting({});
                // Disable passive PSI discard again for Step 5 so Tab A stays cleanly frozen through exit
                config->setLifecyclePsiDiscard(false);
                config->flushPendingWrites();

                // ---- Step 4b (RAV-48 review #4, soak fix): a frozen tab really gives its memory back ----
                // cgroup v2 charges a page to the cgroup of the process that first touched it and
                // never moves the charge, so a renderer's memory can only be reclaimed through its
                // scope if the renderer allocated it there. Every renderer now has a scope of its
                // own from the moment it starts. For each case below: before sleeping, each of the
                // tab's renderers must have (almost) all its anonymous memory (RssAnon,
                // /proc/<pid>/status) charged to its own scope (memory.stat anon); frozen and
                // compressed, its RssAnon must drop by at least half.
                //   heavy       a tab holding ~160 MB;
                //   shared      two same-site tabs sharing one renderer, put to sleep in turn (the
                //               cloud soak's Wikipedia / GitHub tabs, whose renderer used to move
                //               between the tabs' scopes and leave its memory behind);
                //   cross-site  a tab whose cross-site navigation starts a new renderer;
                //   popup       a window.open() popup tab.
                auto rssAnonKb = [](QList<qint64> const& pids) -> qint64 {
                    qint64 total = 0;
                    for (qint64 pid : pids) {
                        QFile f(QStringLiteral("/proc/%1/status").arg(pid));
                        if (!f.open(QIODevice::ReadOnly))
                            return -1;
                        for (QByteArray const& line : f.readAll().split('\n')) {
                            if (line.startsWith("RssAnon:"))
                                total += line.mid(8).trimmed().split(' ').value(0).toLongLong();
                        }
                    }
                    return total;
                };
                struct MemCase {
                    QString name;
                    bool ok { false };
                    qint64 beforeKb { -1 };
                    qint64 afterKb { -1 };
                    qint64 outsideKb { -1 }; // RssAnon not charged to the processes' own scopes
                    QString detail {};
                };
                QList<MemCase> memCases;
                // Every process of `tabs`, charged where it should be? Per scope the tab's processes
                // sit in: Σ RssAnon of everything in the scope (a renderer and its media helpers)
                // minus the scope's anon, summed over the scopes; -1 when a process has no scope.
                // A renderer starts as ravel-helper-launcher, is moved into a ready scope by writing
                // its pid to cgroup.procs right after the spawn (direct placement), and only then runs
                // the real helper, so all it leaves charged to the shell's cgroup (cgroup v2 never
                // moves charges) is what the launcher touched: about 200-250 KB. The limit: each
                // directly placed process may hold at most kPlacementLimitKb when placed (the shell
                // reads it right after the move, an upper bound for what stays outside), and its scope
                // may leave at most that much outside. Without the launcher a renderer holds 0.9-3 MB
                // when placed on a fast desktop and 16-21 MB on a slow machine (Linux 6.1, the cloud
                // builder), so 4b fails without it; a process placed through systemd may leave nothing.
                constexpr qint64 kPlacementLimitKb = 1024;
                int directPids = 0;
                int scopedPids = 0;
                QStringList placementProblems;
                auto pidRssAnonKb = [&](qint64 pid) -> qint64 { return rssAnonKb({ pid }); };
                auto chargedOutsideKb = [&](QList<int> const& tabs, QStringList& notes, qint64& allowedKb) -> qint64 {
                    QSet<qint64> pids;
                    for (int tid : tabs) {
                        for (qint64 pid : lifecycle->tabProcessIds(tid))
                            pids.insert(pid);
                    }
                    if (pids.isEmpty())
                        return -1;
                    QSet<pid_t> const placeholders = lifecycle->freezer().placeholderPids();
                    QMap<QString, QSet<qint64>> byScope;
                    for (qint64 pid : pids) {
                        QString const dir = lifecycle->freezer().cgroupDirForPid(static_cast<pid_t>(pid));
                        if (dir.isEmpty()) {
                            notes.append(QStringLiteral("pid %1 has no scope").arg(pid));
                            return -1;
                        }
                        byScope[dir].insert(pid);
                    }
                    qint64 outside = 0;
                    allowedKb = 0;
                    for (auto it = byScope.begin(); it != byScope.end(); ++it) {
                        QSet<qint64> members = it.value();
                        QFile procs(it.key() + QStringLiteral("/cgroup.procs"));
                        if (procs.open(QIODevice::ReadOnly)) {
                            for (QByteArray const& line : procs.readAll().split('\n')) {
                                qint64 const p = line.trimmed().toLongLong();
                                if (p > 1 && !placeholders.contains(static_cast<pid_t>(p)))
                                    members.insert(p);
                            }
                        }
                        QFile stat(it.key() + QStringLiteral("/memory.stat"));
                        if (!stat.open(QIODevice::ReadOnly))
                            return -1;
                        qint64 const scopeAnon = static_cast<qint64>(Ravel::CgroupFreezer::parseMemoryStat(stat.readAll()).value(QStringLiteral("anon")) / 1024);
                        qint64 rssSum = 0;
                        for (qint64 pid : members) {
                            qint64 const rss = pidRssAnonKb(pid);
                            if (rss < 0)
                                continue; // gone since the scope was listed
                            rssSum += rss;
                            qint64 const atPlacement = lifecycle->freezer().rssAnonAtPlacementKb(static_cast<pid_t>(pid));
                            bool const direct = lifecycle->freezer().placedDirectly(static_cast<pid_t>(pid));
                            notes.append(QStringLiteral("pid %1 RssAnon %2 MB, %3 KB when placed%4")
                                             .arg(pid)
                                             .arg(rss / 1024)
                                             .arg(atPlacement)
                                             .arg(direct ? QStringLiteral(" (directly)") : QStringLiteral(" (through systemd)")));
                            ++scopedPids;
                            if (direct) {
                                ++directPids;
                                allowedKb += kPlacementLimitKb;
                                if (atPlacement > kPlacementLimitKb)
                                    placementProblems.append(QStringLiteral("pid %1 held %2 KB when placed (limit %3 KB)").arg(pid).arg(atPlacement).arg(kPlacementLimitKb));
                            }
                        }
                        notes.append(QStringLiteral("scope %1: RssAnon %2 MB, charged to it %3 MB")
                                         .arg(QFileInfo(it.key()).fileName())
                                         .arg(rssSum / 1024)
                                         .arg(scopeAnon / 1024));
                        outside += std::max<qint64>(0, rssSum - scopeAnon);
                    }
                    return outside;
                };
                auto waitHeavy = [&](int tid) -> Ravel::RavelWebViewItem* {
                    Ravel::RavelWebViewItem* view = nullptr;
                    bool const loaded = pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->url().contains(QStringLiteral("/lifecycle-heavy"));
                    }, 8000);
                    bool const filled = loaded && pumpUntil([&]() {
                        return evalJsSync(view, QStringLiteral("String(window.__heavyReady === true)")) == QStringLiteral("true");
                    }, 20000);
                    return filled ? view : nullptr;
                };
                // Freezes and compresses `tabs` (hidden), then fills in the case.
                auto sleepAndMeasure = [&](MemCase& c, QList<int> const& tabs, bool requireBig) {
                    auto& freezer = lifecycle->freezer();
                    tabMgr->activateTab(tabB);
                    pumpMs(200);
                    QSet<qint64> pidSet;
                    for (int tid : tabs) {
                        for (qint64 pid : lifecycle->tabProcessIds(tid))
                            pidSet.insert(pid);
                    }
                    QList<qint64> const pids(pidSet.cbegin(), pidSet.cend());
                    QStringList notes;
                    qint64 startupKb = 0;
                    int const problemsBefore = static_cast<int>(placementProblems.size());
                    c.outsideKb = chargedOutsideKb(tabs, notes, startupKb);
                    bool const placedSmall = placementProblems.size() == problemsBefore;
                    c.beforeKb = rssAnonKb(pids);
                    bool frozen = true;
                    for (int tid : tabs) {
                        tabMgr->setTabSleepLevel(tid, QStringLiteral("freeze"));
                        lifecycle->sleepTabNow(tid);
                    }
                    for (int tid : tabs)
                        frozen = pumpUntil([&]() { return freezer.isTabScopeFrozen(tid); }, 4000) && frozen;
                    bool compressed = frozen;
                    // "Sleep now" again once frozen: freeze + compress (in the background).
                    for (int tid : tabs) {
                        lifecycle->sleepTabNow(tid);
                        compressed = compressed && pumpUntil([&]() {
                            return lifecycle->sleepRuntime(tid).compressed && freezer.reclaimsInFlight() == 0;
                        }, 60000);
                    }
                    pumpMs(300);
                    c.afterKb = rssAnonKb(pids);
                    auto dropPct = [&]() {
                        return c.beforeKb > 0 ? 100.0 * static_cast<double>(c.beforeKb - c.afterKb) / static_cast<double>(c.beforeKb) : 0.0;
                    };
                    // memory.reclaim gives up (EAGAIN) after a few passes that make little progress, which
                    // a busy machine (another run swapping its tabs back in, zram compressing on a loaded
                    // CPU) can cause once. Ravel compresses a frozen tab again later when it is still big
                    // (re-compress); do the same here, on the tab's own scopes, at most twice.
                    int reclaimRetries = 0;
                    while (frozen && compressed && dropPct() < 50.0 && reclaimRetries < 2) {
                        ++reclaimRetries;
                        pumpMs(2000);
                        for (int tid : tabs)
                            freezer.startReclaim(tid, static_cast<quint64>(std::max<qint64>(c.beforeKb, 0)) * 1024);
                        pumpUntil([&]() { return freezer.reclaimsInFlight() == 0; }, 60000);
                        pumpMs(300);
                        c.afterKb = rssAnonKb(pids);
                    }
                    if (reclaimRetries > 0) {
                        qint64 swapFreeKb = -1;
                        QFile meminfo(QStringLiteral("/proc/meminfo"));
                        if (meminfo.open(QIODevice::ReadOnly)) {
                            for (QByteArray const& line : meminfo.readAll().split('\n')) {
                                if (line.startsWith("SwapFree:"))
                                    swapFreeKb = line.mid(9).trimmed().split(' ').value(0).toLongLong();
                            }
                        }
                        notes.append(QStringLiteral("compressed again %1x after a short reclaim (SwapFree %2 MB)").arg(reclaimRetries).arg(swapFreeKb / 1024));
                    }
                    double const drop = dropPct();
                    qint64 const allowedOutside = startupKb;
                    c.ok = frozen && compressed && c.beforeKb > 0 && c.afterKb >= 0
                        && c.outsideKb >= 0 && c.outsideKb <= allowedOutside && placedSmall
                        && (!requireBig || c.beforeKb >= 150 * 1024) && drop >= 50.0;
                    c.detail = QStringLiteral("%1: RssAnon %2 MB -> %3 MB (-%4%), %5 KB charged outside the renderers' own scopes (allowed %6 KB); frozen=%7 compressed=%8; %9")
                                   .arg(c.name)
                                   .arg(c.beforeKb / 1024)
                                   .arg(c.afterKb / 1024)
                                   .arg(QString::number(drop, 'f', 0))
                                   .arg(c.outsideKb)
                                   .arg(allowedOutside)
                                   .arg(frozen ? "true" : "false", compressed ? "true" : "false", notes.join(QStringLiteral("; ")));
                };
                QString const plainUrlD = lifecyclePlainUrlD;
                QString const heavyUrlE = lifecycleHeavyUrlE;
                QString const heavyUrlF = lifecycleHeavyUrlF;

                // heavy
                {
                    MemCase c { QStringLiteral("heavy") };
                    int const tid = tabMgr->createTab(heavyUrlE, true, -1, true);
                    if (waitHeavy(tid))
                        sleepAndMeasure(c, { tid }, /*requireBig=*/true);
                    else
                        c.detail = QStringLiteral("heavy: the page never filled");
                    memCases.append(c);
                    tabMgr->closeTab(tid);
                    pumpMs(150);
                }
                // shared
                {
                    MemCase c { QStringLiteral("shared") };
                    int const t1 = tabMgr->createTab(heavyUrlF, true, -1, true);
                    auto* v1 = waitHeavy(t1);
                    int const t2 = tabMgr->createTab(heavyUrlF + QStringLiteral("?second"), true, -1, true);
                    auto* v2 = waitHeavy(t2);
                    bool const shared = v1 && v2 && v1->webContentPid() == v2->webContentPid();
                    if (v1 && v2) {
                        // Take turns: t1 dozes while t2 is shown, then t2 dozes while t1 is shown
                        // (the old code moved the shared renderer to the awake tab's scope each time).
                        tabMgr->setTabSleepLevel(t1, QStringLiteral("doze"));
                        lifecycle->sleepTabNow(t1);
                        pumpMs(300);
                        tabMgr->activateTab(t1);
                        pumpMs(200);
                        evalJsSync(v1, QStringLiteral("(window.__more = new Uint8Array(96 << 20).fill(7), 'ok')"));
                        tabMgr->setTabSleepLevel(t2, QStringLiteral("doze"));
                        lifecycle->sleepTabNow(t2);
                        pumpMs(300);
                        sleepAndMeasure(c, { t1, t2 }, /*requireBig=*/true);
                        c.detail += QStringLiteral("; one renderer for both tabs=%1").arg(shared ? "true" : "false");
                    } else {
                        c.detail = QStringLiteral("shared: a page never filled");
                    }
                    memCases.append(c);
                    tabMgr->closeTab(t2);
                    tabMgr->closeTab(t1);
                    pumpMs(150);
                }
                // cross-site
                {
                    MemCase c { QStringLiteral("cross-site") };
                    int const tid = tabMgr->createTab(plainUrlD, true, -1, true);
                    Ravel::RavelWebViewItem* view = nullptr;
                    pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->url().contains(QStringLiteral("/lifecycle-plain"));
                    }, 8000);
                    qint64 const firstPid = view ? view->webContentPid() : 0;
                    if (view)
                        view->loadUrl(heavyUrlE + QStringLiteral("?cross-site"));
                    bool const filled = view && waitHeavy(tid);
                    qint64 const secondPid = view ? view->webContentPid() : 0;
                    if (filled)
                        sleepAndMeasure(c, { tid }, /*requireBig=*/true);
                    else
                        c.detail = QStringLiteral("cross-site: the page never filled");
                    c.detail += QStringLiteral("; new renderer=%1 (%2 -> %3)").arg(firstPid != secondPid ? "true" : "false").arg(firstPid).arg(secondPid);
                    memCases.append(c);
                    tabMgr->closeTab(tid);
                    pumpMs(150);
                }
                // popup
                {
                    MemCase c { QStringLiteral("popup") };
                    int const opener = tabMgr->createTab(plainUrlD + QStringLiteral("?opener"), true, -1, true);
                    Ravel::RavelWebViewItem* openerView = nullptr;
                    pumpUntil([&]() {
                        openerView = tabMgr->webViewForTab(opener);
                        return openerView && openerView->webContentPid() > 1 && !openerView->isLoading();
                    }, 8000);
                    QSet<int> before;
                    for (auto const& t : tabMgr->tabs())
                        before.insert(t.id);
                    // Pop-ups need a user gesture: cover the opener with an element whose click
                    // calls window.open(), then click it (an in-process mouse event on the offscreen
                    // window, as the other verify steps do).
                    if (openerView) {
                        evalJsSync(openerView, QStringLiteral(
                            "(document.body.innerHTML = '<div id=\"pop\" style=\"position:fixed;inset:0;background:#cde\" "
                            "onclick=\"window.open(\\'%1?popup\\', \\'_blank\\')\">open</div>', 'ok')").arg(heavyUrlF));
                        pumpMs(200);
                        QPointF const c = openerView->mapToScene(QPointF(openerView->width() * 0.5, openerView->height() * 0.5));
                        QMouseEvent press(QEvent::MouseButtonPress, c, c, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent release(QEvent::MouseButtonRelease, c, c, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(rootWindow, &press);
                        QCoreApplication::sendEvent(rootWindow, &release);
                    }
                    int popup = -1;
                    pumpUntil([&]() {
                        for (auto const& t : tabMgr->tabs()) {
                            if (!before.contains(t.id))
                                popup = t.id;
                        }
                        return popup >= 0;
                    }, 5000);
                    if (popup >= 0 && waitHeavy(popup))
                        sleepAndMeasure(c, { popup }, /*requireBig=*/true);
                    else
                        c.detail = popup >= 0 ? QStringLiteral("popup: the page never filled") : QStringLiteral("popup: window.open opened no tab");
                    memCases.append(c);
                    if (popup >= 0)
                        tabMgr->closeTab(popup);
                    tabMgr->closeTab(opener);
                    pumpMs(150);
                }
                bool step4bOk = memCases.size() == 4;
                QStringList memDetails;
                qint64 totalOutsideKb = 0;
                for (MemCase const& c : memCases) {
                    step4bOk = step4bOk && c.ok;
                    totalOutsideKb += std::max<qint64>(0, c.outsideKb);
                }
                // The launcher is installed and not turned off, so it must be in use: a fast renderer
                // can stay under the 1 MB placement limit without it, so the limit alone isn't proof.
                bool const launcherExpected = !Ravel::helperLauncherPath().isEmpty() && !qEnvironmentVariableIsSet("RAVEL_NO_HELPER_LAUNCHER");
                bool const launcherMissing = launcherExpected && !Ravel::helperLauncherActive();
                step4bOk = step4bOk && !launcherMissing;
                struct utsname uts {};
                QString const kernel = ::uname(&uts) == 0 ? QString::fromLocal8Bit(uts.release) : QStringLiteral("unknown");
                memDetails.append(QStringLiteral("Linux %1: total charged outside the renderers' own scopes: %2 KB across %3 processes (%4 placed directly, helper launcher %5)%6")
                                      .arg(kernel)
                                      .arg(totalOutsideKb)
                                      .arg(scopedPids)
                                      .arg(directPids)
                                      .arg(Ravel::helperLauncherActive() ? QStringLiteral("on") : QStringLiteral("off"))
                                      .arg((placementProblems.isEmpty() ? QString() : QStringLiteral("; too much before placement: ") + placementProblems.join(QStringLiteral(", ")))
                                          + (launcherMissing ? QStringLiteral("; the helper launcher is installed (%1) but not in use").arg(Ravel::helperLauncherPath()) : QString())));
                for (MemCase const& c : memCases)
                    memDetails.append(c.detail);
                reportStep(QStringLiteral("4b.frozen-tab-gives-memory-back"), step4bOk, memDetails.join(QStringLiteral(" | ")));

                // ---- Step 4g (RAV-48 soak): a big tab frozen half-loaded still unloads on schedule ----
                // The cloud soak's 1.9 GB Stack Overflow tab froze while still loading and stayed
                // frozen for the whole hour: "Loading" kept it from unloading, and a frozen page
                // never finishes loading. Here a ~160 MB page whose image never arrives is frozen
                // mid-load, then made due to unload ("Unload after 5 min", hidden 6 min): the next
                // sweep must stop its load and unload it, and its renderer must exit (0 MB).
                {
                    QString const stuckUrl = QStringLiteral("http://127.0.0.3:%1/lifecycle-heavy-stuck").arg(verifyLifecycleServerC.port());
                    int const stuck = tabMgr->createTab(stuckUrl, true, -1, true);
                    Ravel::RavelWebViewItem* stuckView = nullptr;
                    bool const filled = pumpUntil([&]() {
                        stuckView = tabMgr->webViewForTab(stuck);
                        return stuckView && stuckView->webContentPid() > 1
                            && evalJsSync(stuckView, QStringLiteral("String(window.__heavyReady === true)"), 500) == QStringLiteral("true");
                    }, 20000);
                    bool const stillLoading = filled && stuckView->isLoading();
                    pid_t const stuckPid = stuckView ? static_cast<pid_t>(stuckView->webContentPid()) : 0;
                    qint64 const stuckKb = rssAnonKb({ stuckPid });
                    tabMgr->activateTab(tabB);
                    pumpMs(150);
                    tabMgr->setTabSleepLevel(stuck, QStringLiteral("unload"), QStringLiteral("5m"));
                    bool const frozenLoading = lifecycle->freezeTabNow(stuck)
                        && pumpUntil([&]() { return lifecycle->freezer().isTabScopeFrozen(stuck); }, 4000)
                        && stuckView->isLoading();
                    tabMgr->setTabLastActivatedMsForTesting(stuck, QDateTime::currentMSecsSinceEpoch() - 6LL * 60LL * 1000LL);
                    lifecycle->runLifecycleSweepNow();
                    bool const unloaded = pumpUntil([&]() { return tabMgr->isTabUnloaded(stuck); }, 10000);
                    bool const exited = unloaded && pumpUntil([&]() {
                        return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(static_cast<qint64>(stuckPid)));
                    }, 5000);
                    bool const step4gOk = filled && stillLoading && frozenLoading && stuckKb >= 150 * 1024 && unloaded && exited;
                    reportStep(QStringLiteral("4g.big-tab-frozen-while-loading-unloads"), step4gOk,
                        QStringLiteral("RssAnon %1 MB, loading when frozen=%2, unloaded=%3, renderer exited=%4, blockers=%5")
                            .arg(stuckKb / 1024)
                            .arg(frozenLoading ? "true" : "false", unloaded ? "true" : "false", exited ? "true" : "false",
                                Ravel::DiscardBlocker::names(lifecycle->lastDiscardBlockers(stuck)).join(QLatin1Char(','))));
                    tabMgr->closeTab(stuck);
                    pumpMs(150);
                }

                // ---- Step 4c (RAV-48 / RAV-70): chosen files keep a tab loaded; stale POST result unloads safely ----
                {
                    using Ravel::DiscardBlocker::FileSelected;
                    using Ravel::DiscardBlocker::PostResult;
                    QTemporaryDir uploadDir;
                    QString const uploadPath = uploadDir.filePath(QStringLiteral("ravel-lifecycle-upload.txt"));
                    {
                        QFile uf(uploadPath);
                        if (uf.open(QIODevice::WriteOnly))
                            uf.write("upload-probe\n");
                    }
                    int const tid = tabMgr->createTab(lifecycleUploadUrl, true, -1, true);
                    Ravel::RavelWebViewItem* view = nullptr;
                    bool const loaded = pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->url().contains(QStringLiteral("/lifecycle-upload"));
                    }, 8000);
                    auto blockers = [&](Ravel::DiscardReason reason) { return lifecycle->discardBlockersForTab(tid, reason); };
                    quint32 const plainBlockers = loaded ? blockers(Ravel::DiscardReason::Inactivity) : 0xffffffffu;
                    bool picked = false;
                    if (loaded) {
                        view->setFilePickerOverrideForTesting({ uploadPath });
                        view->sendSyntheticClickForTesting(40.0, 30.0, Qt::LeftButton, Qt::NoModifier);
                        picked = pumpUntil([&]() {
                            return evalJsSync(view, QStringLiteral("String(document.getElementById('up').files.length)")) == QStringLiteral("1");
                        }, 6000);
                        view->clearFilePickerOverrideForTesting();
                    }
                    quint32 const fileBlockers = blockers(Ravel::DiscardReason::Inactivity);
                    quint32 const fileUserBlockers = blockers(Ravel::DiscardReason::UserRequest);
                    // Chosen files keep the tab loaded even when hidden past its unload time.
                    tabMgr->activateTab(tabB);
                    pumpMs(100);
                    tabMgr->setTabLastActivatedMsForTesting(tid, QDateTime::currentMSecsSinceEpoch() - 3LL * 60LL * 60LL * 1000LL);
                    lifecycle->runLifecycleSweepNow();
                    pumpMs(400);
                    bool const filesKeptLoaded = !tabMgr->isTabUnloaded(tid) && (lifecycle->lastDiscardBlockers(tid) & FileSelected);

                    // Submit the form: now it shows a POST result, which RAV-70 allows Inactivity to unload (reopens by plain GET).
                    tabMgr->activateTab(tid);
                    pumpMs(100);
                    if (picked)
                        view->runJavaScript(QStringLiteral("document.getElementById('f').submit();"));
                    bool const posted = picked && pumpUntil([&]() {
                        return !view->isLoading() && view->url().contains(QStringLiteral("/lifecycle-post-result"));
                    }, 8000);
                    quint32 const postBlockers = posted ? blockers(Ravel::DiscardReason::Inactivity) : 0;
                    quint32 const autoPostBlockers = posted ? lifecycle->automaticDiscardBlockers(tid, Ravel::DiscardReason::Inactivity) : 0xffffffffu;
                    tabMgr->activateTab(tabB);
                    pumpMs(100);
                    tabMgr->setTabLastActivatedMsForTesting(tid, QDateTime::currentMSecsSinceEpoch() - 3LL * 60LL * 60LL * 1000LL);
                    lifecycle->runLifecycleSweepNow();
                    bool const postUnloaded = pumpUntil([&]() { return tabMgr->isTabUnloaded(tid); }, 6000);
                    tabMgr->closeTab(tid);
                    pumpMs(100);
                    bool const step4cOk = loaded && !(plainBlockers & (FileSelected | PostResult)) && picked
                        && (fileBlockers & FileSelected) && !(fileUserBlockers & FileSelected) && filesKeptLoaded
                        && posted && (postBlockers & PostResult) && !(postBlockers & FileSelected)
                        && !(autoPostBlockers & PostResult) && postUnloaded;
                    reportStep(
                        QStringLiteral("4c.files-stay-loaded-and-post-results-unload"),
                        step4cOk,
                        QStringLiteral("plain=[%1] afterPicking=[%2] userRequest=[%3] filesKept=%4 postResult=[%5] postUnloaded=%6")
                            .arg(Ravel::DiscardBlocker::names(plainBlockers).join(QLatin1Char(',')),
                                Ravel::DiscardBlocker::names(fileBlockers).join(QLatin1Char(',')),
                                Ravel::DiscardBlocker::names(fileUserBlockers).join(QLatin1Char(',')),
                                filesKeptLoaded ? QStringLiteral("true") : QStringLiteral("false"),
                                Ravel::DiscardBlocker::names(postBlockers).join(QLatin1Char(',')),
                                postUnloaded ? QStringLiteral("true") : QStringLiteral("false")));
                }

                // ---- Step 4d (RAV-48 review #2): Peek on the same site as a frozen tab ----
                // Upstream may put the Peek page in the frozen tab's renderer; the Peek view (not a
                // tab) must count as visible, so that renderer wakes and the page loads.
                {
                    int const tid = tabMgr->createTab(lifecycleSameSiteUrlF, true, -1, true);
                    Ravel::RavelWebViewItem* view = nullptr;
                    bool const loaded = pumpUntil([&]() {
                        view = tabMgr->webViewForTab(tid);
                        return view && view->webContentPid() > 1 && !view->isLoading() && view->url().contains(QStringLiteral("/lifecycle-plain"));
                    }, 8000);
                    pid_t const tabPid = view ? static_cast<pid_t>(view->webContentPid()) : 0;
                    tabMgr->activateTab(tabB);
                    pumpMs(100);
                    tabMgr->setTabSleepLevel(tid, QStringLiteral("freeze"));
                    bool const frozen = loaded && lifecycle->freezeTabNow(tid) && pumpUntil([&]() {
                        return lifecycle->freezer().isPidFrozen(tabPid);
                    }, 4000);
                    QMetaObject::invokeMethod(rootWindow, "openPeekWindow",
                        Q_ARG(QVariant, QVariant(lifecycleSameSiteUrlF + QStringLiteral("?peek=1"))), Q_ARG(QVariant, QVariant(false)));
                    Ravel::RavelWebViewItem* peekView = nullptr;
                    bool const peekLoaded = pumpUntil([&]() {
                        peekView = nullptr;
                        for (auto* v : Ravel::RavelWebViewRegistry::instance()->views()) {
                            if (v->tabId() < 0 && v->objectName() == QStringLiteral("peekWebView"))
                                peekView = v;
                        }
                        return peekView && peekView->webContentPid() > 1 && !peekView->isLoading()
                            && peekView->url().contains(QStringLiteral("peek=1"));
                    }, 8000);
                    pid_t const peekPid = peekView ? static_cast<pid_t>(peekView->webContentPid()) : 0;
                    bool const peekRendererAwake = peekPid > 1 && !lifecycle->freezer().isPidFreezeRequested(peekPid);
                    bool const peekCounted = !lifecycle->nonTabViewIds().isEmpty();
                    QMetaObject::invokeMethod(rootWindow, "dismissPeekWindow");
                    pumpMs(300);
                    tabMgr->closeTab(tid);
                    pumpMs(100);
                    bool const step4dOk = frozen && peekLoaded && peekRendererAwake && peekCounted;
                    reportStep(
                        QStringLiteral("4d.peek-same-site-as-frozen-tab"),
                        step4dOk,
                        QStringLiteral("tabFrozen=%1 peekLoaded=%2 sharedRenderer=%3 peekRendererAwake=%4 peekCountedVisible=%5")
                            .arg(frozen ? "true" : "false", peekLoaded ? "true" : "false",
                                (peekPid > 1 && peekPid == tabPid) ? "true" : "false",
                                peekRendererAwake ? "true" : "false", peekCounted ? "true" : "false"));
                }

                // ---- Step 4e (RAV-48 #8): a crashed shell's frozen tabs are thawed, then stopped ----
                // Stand-in Ladybird helpers ("ladybird-selftest", forked from here) sit frozen in real
                // transient scopes named for a shell PID that has exited. One was orphaned (re-parented
                // away from this shell, as after a crash): it is thawed and stopped. The other is
                // still this shell's child, so whatever its scope's name says, it stays untouched.
                if (lifecycle->freezeBackend() == QStringLiteral("systemd-cgroup-v2") && lifecycle->freezeAvailable()) {
                    auto& fz = lifecycle->freezer();
                    // After fork only async-signal-safe calls: name it, drop our fds, default signals, wait.
                    auto becomeFakeHelper = []() {
                        ::prctl(PR_SET_NAME, "ladybird-selftest", 0, 0, 0);
#if defined(SYS_close_range)
                        ::syscall(SYS_close_range, 3U, ~0U, 0U);
#endif
                        struct sigaction dfl {};
                        dfl.sa_handler = SIG_DFL;
                        for (int sig : { SIGTERM, SIGINT, SIGHUP })
                            ::sigaction(sig, &dfl, nullptr);
                        sigset_t none;
                        ::sigemptyset(&none);
                        ::sigprocmask(SIG_SETMASK, &none, nullptr);
                        for (;;)
                            ::pause();
                    };
                    auto spawnFakeHelper = [&](bool orphaned) -> pid_t {
                        int fds[2];
                        if (::pipe2(fds, O_CLOEXEC) != 0)
                            return -1;
                        pid_t const child = ::fork();
                        if (child == 0) {
                            if (!orphaned)
                                becomeFakeHelper();
                            pid_t const grandchild = ::fork();
                            if (grandchild == 0)
                                becomeFakeHelper();
                            ssize_t const w = ::write(fds[1], &grandchild, sizeof grandchild);
                            ::_exit(w == sizeof grandchild ? 0 : 1);
                        }
                        ::close(fds[1]);
                        pid_t result = child;
                        if (child > 0 && orphaned) {
                            pid_t grandchild = -1;
                            if (::read(fds[0], &grandchild, sizeof grandchild) != sizeof grandchild)
                                grandchild = -1;
                            ::waitpid(child, nullptr, 0);
                            result = grandchild;
                        }
                        ::close(fds[0]);
                        return result;
                    };
                    auto gone = [](pid_t pid) {
                        QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
                        if (!f.open(QIODevice::ReadOnly))
                            return true;
                        QByteArray const stat = f.readAll();
                        qsizetype const closeParen = stat.lastIndexOf(')');
                        return closeParen < 0 || stat.mid(closeParen + 2, 1) == "Z";
                    };
                    QProcess exited;
                    exited.start(QStandardPaths::findExecutable(QStringLiteral("true")), {});
                    exited.waitForStarted(3000);
                    pid_t const deadShell = static_cast<pid_t>(exited.processId());
                    exited.waitForFinished(3000);
                    pid_t const orphanPid = spawnFakeHelper(true);
                    pid_t const childPid = spawnFakeHelper(false);
                    bool const spawned = deadShell > 1 && orphanPid > 1 && childPid > 1 && ::kill(deadShell, 0) != 0 && errno == ESRCH;
                    QString const orphanUnit = Ravel::CgroupFreezer::expectedScopeName(deadShell, 4242);
                    QString const childUnit = Ravel::CgroupFreezer::expectedScopeName(deadShell, 4243);
                    QString const orphanDir = fz.appSliceDir() + QLatin1Char('/') + orphanUnit;
                    QString const childDir = fz.appSliceDir() + QLatin1Char('/') + childUnit;
                    auto readFile = [](QString const& path) {
                        QFile f(path);
                        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
                    };
                    auto writeFreeze = [](QString const& dir, char ch) {
                        QFile f(dir + QStringLiteral("/cgroup.freeze"));
                        return f.open(QIODevice::WriteOnly | QIODevice::Unbuffered) && f.write(&ch, 1) == 1;
                    };
                    auto frozenNow = [&](QString const& dir) { return readFile(dir + QStringLiteral("/cgroup.events")).contains("frozen 1"); };
                    QByteArray const orphanComm = readFile(QStringLiteral("/proc/%1/comm").arg(orphanPid)).trimmed();
                    bool const scoped = spawned && fz.startScopeForTesting(orphanUnit, orphanPid) && fz.startScopeForTesting(childUnit, childPid)
                        && pumpUntil([&]() {
                               return readFile(QStringLiteral("/proc/%1/cgroup").arg(orphanPid)).trimmed().endsWith(("/" + orphanUnit).toUtf8())
                                   && readFile(QStringLiteral("/proc/%1/cgroup").arg(childPid)).trimmed().endsWith(("/" + childUnit).toUtf8());
                           }, 4000);
                    bool const bothFrozen = scoped && writeFreeze(orphanDir, '1') && writeFreeze(childDir, '1')
                        && pumpUntil([&]() { return frozenNow(orphanDir) && frozenNow(childDir); }, 4000);
                    auto ownScopes = [&]() {
                        return QDir(fz.appSliceDir()).entryList({ QStringLiteral("ravel-tab-process-%1-*.scope").arg(::getpid()) }, QDir::Dirs | QDir::NoDotAndDotDot);
                    };
                    QStringList const ownBefore = ownScopes();

                    QStringList const stopped = bothFrozen ? fz.cleanUpCrashedShellScopes() : QStringList {};
                    bool const orphanExited = bothFrozen && pumpUntil([&]() { return gone(orphanPid); }, 10000);
                    bool const orphanUnitGone = pumpUntil([&]() { return !QFileInfo::exists(orphanDir); }, 10000);
                    bool const childUntouched = !gone(childPid) && frozenNow(childDir) && !stopped.contains(childUnit);
                    // This shell's scopes are never in the list (they may still come and go on their own).
                    bool ownUntouched = !ownBefore.isEmpty() && !ownScopes().isEmpty();
                    for (QString const& name : stopped)
                        ownUntouched = ownUntouched && !name.startsWith(QStringLiteral("ravel-tab-process-%1-").arg(::getpid()));

                    // Clean up the stand-ins: thaw and end this shell's child; its empty scope goes away.
                    writeFreeze(childDir, '0');
                    if (childPid > 1) {
                        ::kill(childPid, SIGKILL);
                        ::waitpid(childPid, nullptr, 0);
                    }
                    if (orphanPid > 1 && !gone(orphanPid)) {
                        writeFreeze(orphanDir, '0');
                        ::kill(orphanPid, SIGKILL);
                    }
                    pumpUntil([&]() { return !QFileInfo::exists(childDir) && !QFileInfo::exists(orphanDir); }, 5000);

                    bool const step4eOk = bothFrozen && orphanComm.startsWith("ladybird-") && stopped.contains(orphanUnit)
                        && orphanExited && orphanUnitGone && childUntouched && ownUntouched;
                    reportStep(
                        QStringLiteral("4e.crashed-shell-scopes-cleaned"),
                        step4eOk,
                        QStringLiteral("deadShell=%1 helper=%2 bothFrozen=%3 stopped=[%4] orphanExited=%5 orphanUnitGone=%6 liveShellChildUntouched=%7 ownScopesUntouched=%8")
                            .arg(deadShell)
                            .arg(QString::fromLatin1(orphanComm), bothFrozen ? QStringLiteral("true") : QStringLiteral("false"),
                                stopped.join(QLatin1Char(',')), orphanExited ? QStringLiteral("true") : QStringLiteral("false"),
                                orphanUnitGone ? QStringLiteral("true") : QStringLiteral("false"),
                                childUntouched ? QStringLiteral("true") : QStringLiteral("false"),
                                ownUntouched ? QStringLiteral("true(%1)").arg(ownBefore.size()) : QStringLiteral("false")));
                } else {
                    reportStep(QStringLiteral("4e.crashed-shell-scopes-cleaned"), true,
                        QStringLiteral("skipped: no systemd cgroup v2 backend (%1)").arg(lifecycle->freezeBackend()));
                }

                // ---- Step 4i (RAV-48 soak bug 3): a tab's media helper sleeps with it ----
                // The soak's media decoding processes (80-100 MB each) stayed in the shell's cgroup,
                // never frozen or compressed. A page that loads a short generated WAV gets a
                // MediaServer; it must be in the tab's process set, share its renderer's scope, and
                // freeze with the tab.
                {
                    int const mediaTab = tabMgr->createTab(lifecyclePlainUrlD + QStringLiteral("?media"), true, -1, true);
                    Ravel::RavelWebViewItem* mediaView = nullptr;
                    pumpUntil([&]() {
                        mediaView = tabMgr->webViewForTab(mediaTab);
                        return mediaView && mediaView->webContentPid() > 1 && !mediaView->isLoading();
                    }, 8000);
                    pid_t const rendererPid = mediaView ? static_cast<pid_t>(mediaView->webContentPid()) : 0;
                    if (mediaView) {
                        evalJsSync(mediaView, QStringLiteral(
                            "(() => { const rate = 8000, n = rate * 2; const b = new ArrayBuffer(44 + n * 2); const v = new DataView(b);"
                            " const w = (o, s) => { for (let i = 0; i < s.length; ++i) v.setUint8(o + i, s.charCodeAt(i)); };"
                            " w(0, 'RIFF'); v.setUint32(4, 36 + n * 2, true); w(8, 'WAVE'); w(12, 'fmt '); v.setUint32(16, 16, true);"
                            " v.setUint16(20, 1, true); v.setUint16(22, 1, true); v.setUint32(24, rate, true); v.setUint32(28, rate * 2, true);"
                            " v.setUint16(32, 2, true); v.setUint16(34, 16, true); w(36, 'data'); v.setUint32(40, n * 2, true);"
                            " for (let i = 0; i < n; ++i) v.setInt16(44 + i * 2, Math.round(Math.sin(i / 8) * 8000), true);"
                            " const a = document.createElement('audio'); a.preload = 'auto'; a.muted = true;"
                            " a.src = URL.createObjectURL(new Blob([b], { type: 'audio/wav' })); document.body.appendChild(a); a.load();"
                            " window.__mediaAudio = a; return 'ok'; })()"));
                    }
                    auto mediaHelperOf = [&]() -> pid_t {
                        for (qint64 pid : lifecycle->tabProcessIds(mediaTab)) {
                            if (pid != rendererPid && lifecycle->freezer().helperOwner(static_cast<pid_t>(pid)) == rendererPid)
                                return static_cast<pid_t>(pid);
                        }
                        return 0;
                    };
                    pid_t helperPid = 0;
                    pumpUntil([&]() {
                        helperPid = mediaHelperOf();
                        return helperPid > 1 && lifecycle->freezer().isPidPlaced(helperPid);
                    }, 15000);
                    QString const rendererDir = lifecycle->freezer().cgroupDirForPid(rendererPid);
                    bool const sameScope = helperPid > 1 && !rendererDir.isEmpty() && lifecycle->freezer().cgroupDirForPid(helperPid) == rendererDir;
                    QByteArray comm;
                    {
                        QFile f(QStringLiteral("/proc/%1/comm").arg(helperPid));
                        if (helperPid > 1 && f.open(QIODevice::ReadOnly))
                            comm = f.readAll().trimmed();
                    }
                    tabMgr->activateTab(tabB);
                    pumpMs(150);
                    tabMgr->setTabSleepLevel(mediaTab, QStringLiteral("freeze"));
                    bool const frozenTogether = sameScope && lifecycle->freezeTabNow(mediaTab) && pumpUntil([&]() {
                        return lifecycle->freezer().isPidFrozen(rendererPid) && lifecycle->freezer().isPidFrozen(helperPid);
                    }, 4000);
                    bool const step4iOk = helperPid > 1 && sameScope && frozenTogether;
                    reportStep(QStringLiteral("4i.media-helper-sleeps-with-its-tab"), step4iOk,
                        QStringLiteral("renderer=%1 mediaHelper=%2 (%3) inTabSet=%4 sameScope=%5 frozenTogether=%6")
                            .arg(rendererPid)
                            .arg(helperPid)
                            .arg(QString::fromUtf8(comm))
                            .arg(helperPid > 1 ? "true" : "false", sameScope ? "true" : "false", frozenTogether ? "true" : "false"));
                    tabMgr->closeTab(mediaTab);
                    pumpMs(150);
                }

                // ---- Step 4h (RAV-56): open files at 100 tabs ----
                // Under systemd the soft open-file limit is 1024; the cloud soak ran out at ~25 tabs
                // and crashed at ~32. The shell raises it to the hard limit at startup. Here 100 tabs
                // over five sites are opened (each shown once, as a user would), then closed: the
                // shell's open files per tab are measured, must fit well inside the limit, and must
                // be given back when the tabs close.
                {
                    struct rlimit lim {};
                    ::getrlimit(RLIMIT_NOFILE, &lim);
                    quint64 nrOpen = 1048576;
                    {
                        QFile f(QStringLiteral("/proc/sys/fs/nr_open"));
                        if (f.open(QIODevice::ReadOnly))
                            nrOpen = f.readAll().trimmed().toULongLong();
                    }
                    quint64 const soft = Ravel::OpenFileLimit::softLimit();
                    quint64 const wantSoft = lim.rlim_max == RLIM_INFINITY ? nrOpen : static_cast<quint64>(lim.rlim_max);
                    bool const limitRaised = soft == 0 || soft >= wantSoft;
                    QStringList const sites { lifecyclePlainUrl, lifecyclePlainUrlC, lifecyclePlainUrlD, lifecycleSameSiteUrlF, peekPage1Url };
                    int const fdsBefore = Ravel::OpenFileLimit::openCount();
                    QList<int> many;
                    for (int i = 0; i < 100; ++i) {
                        QString const url = sites.at(i % sites.size()) + QStringLiteral("?tab=%1").arg(i);
                        many.append(tabMgr->createTab(url, true, -1, true));
                        pumpMs(60);
                    }
                    auto loadedCount = [&]() {
                        int n = 0;
                        for (int tid : many) {
                            auto* v = tabMgr->webViewForTab(tid);
                            n += (v && v->webContentPid() > 1 && !v->isLoading()) || tabMgr->tabLifecycleState(tid) == QStringLiteral("frozen") ? 1 : 0;
                        }
                        return n;
                    };
                    pumpUntil([&]() { return loadedCount() == static_cast<int>(many.size()); }, 60000);
                    int const loaded = loadedCount();
                    tabMgr->activateTab(tabB);
                    pumpMs(500);
                    QSet<qint64> renderers;
                    for (int tid : many) {
                        for (qint64 pid : lifecycle->tabProcessIds(tid))
                            renderers.insert(pid);
                    }
                    int const fdsAt100 = Ravel::OpenFileLimit::openCount();
                    double const perTab = (fdsAt100 - fdsBefore) / 100.0;
                    for (int tid : many)
                        tabMgr->closeTab(tid);
                    int fdsAfter = -1;
                    // Closed tabs' processes exit and their connections close over the next moments.
                    pumpUntil([&]() {
                        fdsAfter = Ravel::OpenFileLimit::openCount();
                        return fdsAfter <= fdsBefore + 32;
                    }, 15000);
                    // Well inside the limit (a quarter of it at most), at most 64 per tab (the
                    // soak's worst was ~59), and given back once the tabs close.
                    bool const step4hOk = limitRaised && loaded == 100 && fdsBefore > 0 && fdsAt100 > 0
                        && (soft == 0 || static_cast<quint64>(fdsAt100) <= soft / 4)
                        && perTab <= 64.0 && fdsAfter >= 0 && fdsAfter <= fdsBefore + 32;
                    reportStep(QStringLiteral("4h.open-files-at-100-tabs"), step4hOk,
                        QStringLiteral("softLimit=%1 hard=%2 raised=%3 tabsLoaded=%4 renderers=%5 shellFds %6 -> %7 at 100 tabs (%8 per tab) -> %9 after closing")
                            .arg(soft)
                            .arg(lim.rlim_max == RLIM_INFINITY ? QStringLiteral("unlimited") : QString::number(static_cast<quint64>(lim.rlim_max)))
                            .arg(limitRaised ? "true" : "false")
                            .arg(loaded)
                            .arg(renderers.size())
                            .arg(fdsBefore)
                            .arg(fdsAt100)
                            .arg(QString::number(perTab, 'f', 1))
                            .arg(fdsAfter));
                }

                // ---- Step 4j (RAV-70): memory budget & full-swap guard unload largest frozen tabs, never active/Essentials ----
                {
                    QStringList const sites { lifecyclePlainUrl, lifecyclePlainUrlC, lifecyclePlainUrlD, lifecycleSameSiteUrlF, peekPage1Url };
                    QList<int> hiddenTabs;
                    for (int i = 0; i < 8; ++i) {
                        QString const url = sites.at(i % sites.size()) + QStringLiteral("?budget=%1").arg(i);
                        hiddenTabs.append(tabMgr->createTab(url, true, -1, true));
                        pumpMs(60);
                    }
                    int const essTab = tabMgr->createTab(lifecyclePlainUrl + QStringLiteral("?budget-ess=1"), true, -1, true);
                    tabMgr->setTabEssential(essTab, true);
                    pumpUntil([&]() {
                        for (int tid : hiddenTabs) {
                            auto* v = tabMgr->webViewForTab(tid);
                            if (!v || v->webContentPid() <= 1 || v->isLoading())
                                return false;
                        }
                        auto* ev = tabMgr->webViewForTab(essTab);
                        return ev && ev->webContentPid() > 1 && !ev->isLoading();
                    }, 20000);

                    tabMgr->activateTab(tabB);
                    pumpMs(150);
                    qint64 const fourMinAgo = QDateTime::currentMSecsSinceEpoch() - 4LL * 60LL * 1000LL;
                    QHash<int, quint64> simSizes;
                    for (int i = 0; i < hiddenTabs.size(); ++i) {
                        int const tid = hiddenTabs.at(i);
                        tabMgr->setTabLastActivatedMsForTesting(tid, fourMinAgo);
                        simSizes.insert(tid, static_cast<quint64>(i + 1) * 150ULL * 1024ULL * 1024ULL);
                        lifecycle->freezeTabNow(tid);
                    }
                    tabMgr->setTabLastActivatedMsForTesting(essTab, fourMinAgo);
                    simSizes.insert(essTab, 3000ULL * 1024ULL * 1024ULL); // largest, but Essential (Freeze) -> must stay!
                    lifecycle->freezeTabNow(essTab);
                    pumpUntil([&]() {
                        if (!lifecycle->freezeAvailable())
                            return true;
                        for (int tid : hiddenTabs) {
                            if (tabMgr->tabLifecycleState(tid) != QStringLiteral("frozen"))
                                return false;
                        }
                        return tabMgr->tabLifecycleState(essTab) == QStringLiteral("frozen");
                    }, 6000);

                    // Simulate full swap (3% free, Ravel holds 2 GiB swap) while RAM is comfortable (40% free).
                    lifecycle->setTabMemoryProviderForTesting([&](int tid) -> quint64 { return simSizes.value(tid, 0); });
                    lifecycle->setBrowserFootprintProviderForTesting([]() {
                        return Ravel::CgroupFreezer::CgroupMemoryFootprint {
                            .residentBytes = 3ULL * 1024ULL * 1024ULL * 1024ULL,
                            .swapBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL,
                            .valid = true,
                        };
                    });
                    lifecycle->psiMonitor().setSampleProviderForTesting([]() {
                        return Ravel::PressureSample {
                            .someAvg10 = 1.0,
                            .fullAvg10 = 0.0,
                            .memAvailableBytes = 12ULL * 1024ULL * 1024ULL * 1024ULL,
                            .memTotalBytes = 30ULL * 1024ULL * 1024ULL * 1024ULL,
                            .swapFreeBytes = 256ULL * 1024ULL * 1024ULL,
                            .swapTotalBytes = 8ULL * 1024ULL * 1024ULL * 1024ULL,
                        };
                    });
                    lifecycle->resetPsiCooldownForTesting();

                    int const largestTab = hiddenTabs.last();
                    int const secondLargestTab = hiddenTabs.at(hiddenTabs.size() - 2);
                    bool const firstStarted = lifecycle->runMemoryPressureCheckNow();
                    bool const firstUnloaded = firstStarted && pumpUntil([&]() { return tabMgr->isTabUnloaded(largestTab); }, 8000);
                    // Immediate re-check inside 2.5 s cooldown must not unload a second tab.
                    bool const cooldownHeld = !lifecycle->runMemoryPressureCheckNow();
                    lifecycle->resetPsiCooldownForTesting();
                    bool const secondStarted = lifecycle->runMemoryPressureCheckNow();
                    bool const secondUnloaded = secondStarted && pumpUntil([&]() { return tabMgr->isTabUnloaded(secondLargestTab); }, 8000);

                    bool const activeUntouched = tabMgr->activeTabId() == tabB && !tabMgr->isTabUnloaded(tabB)
                        && tabMgr->tabLifecycleState(tabB) == QStringLiteral("active");
                    bool const essentialUntouched = !tabMgr->isTabUnloaded(essTab);

                    lifecycle->setTabMemoryProviderForTesting({});
                    lifecycle->setBrowserFootprintProviderForTesting({});
                    lifecycle->psiMonitor().setSampleProviderForTesting({});
                    for (int tid : hiddenTabs)
                        tabMgr->closeTab(tid);
                    tabMgr->closeTab(essTab);
                    pumpMs(150);

                    bool const step4jOk = firstUnloaded && cooldownHeld && secondUnloaded && activeUntouched && essentialUntouched;
                    reportStep(
                        QStringLiteral("4j.memory-budget-and-swap-guard"),
                        step4jOk,
                        QStringLiteral("largestUnloaded=%1 cooldownHeld=%2 secondLargestUnloaded=%3 activeUntouched=%4 essentialUntouched=%5")
                            .arg(firstUnloaded ? "true" : "false",
                                cooldownHeld ? "true" : "false",
                                secondUnloaded ? "true" : "false",
                                activeUntouched ? "true" : "false",
                                essentialUntouched ? "true" : "false"));
                }

                // ---- Step 5: Re-freeze Tab A right before exit + zero QML warnings + ~/.config/ravel untouched ----
                // Re-read current WebContent PID of Tab A (it may have been reloaded if real host PSI fired in Step 4).
                pumpUntil([&]() {
                    return viewA && viewA->webContentPid() > 1 && !viewA->isLoading();
                }, 4000);
                pid_t const exitPidA = viewA ? static_cast<pid_t>(viewA->webContentPid()) : 0;
                bool const refrozenForExit = (exitPidA > 1) && lifecycle->freezeTabNow(tabA) && pumpUntil([&]() {
                    return lifecycle->freezer().isPidFrozen(exitPidA)
                        && tabMgr->tabLifecycleState(tabA) == QStringLiteral("frozen");
                }, 4000);

                QFileInfo const afterInfo(realUserRavelConfigDir);
                bool const existedAfter = afterInfo.exists();
                qint64 const mtimeAfter = existedAfter ? afterInfo.lastModified().toMSecsSinceEpoch() : -1;
                bool const userConfigUntouched = (existedAfter == realUserRavelExistedBefore)
                    && (mtimeAfter == realUserRavelMtimeBefore);

                bool const step5Ok = refrozenForExit && qmlWarnings.isEmpty() && userConfigUntouched
                    && (!lifecycle->psiAvailable() || realPsiArmedAtStart);
                reportStep(
                    QStringLiteral("5.exit-while-frozen-and-sandbox"),
                    step5Ok,
                    QStringLiteral("frozenAtExit=%1 qmlWarnings=%2 userConfigUntouched=%3 psiAvailable=%4 realPsiArmed=%5")
                        .arg(refrozenForExit ? "true" : "false")
                        .arg(qmlWarnings.size())
                        .arg(userConfigUntouched ? "true" : "false")
                        .arg(lifecycle->psiAvailable() ? "true" : "false")
                        .arg(realPsiArmedAtStart ? "true" : "false"));

                if (lcFailures > 0) {
                    std::cerr << "ravel-shell: verify-lifecycle FAILED (" << lcFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-lifecycle OK (all steps passed, sysfsThawMs="
                              << QString::number(sysfsThawMs, 'f', 3).toStdString()
                              << ", cpuTicksDeltaFrozen=0, pidBTerminated=true, warnings=0)\n"
                              << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        if (verifyIcons) {
            QTimer::singleShot(0, &app, [&]() {
                static QStringList* capturedQtWarnings = nullptr;
                static QtMessageHandler prevHandler = nullptr;
                QStringList qtMsgWarnings;
                capturedQtWarnings = &qtMsgWarnings;
                prevHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (type == QtWarningMsg || type == QtCriticalMsg) {
                        QString const cat = ctx.category ? QString::fromLatin1(ctx.category) : QStringLiteral("default");
                        bool const trackedCat = cat == QLatin1String("default")
                            || cat.startsWith(QLatin1String("qt.qml"))
                            || cat.startsWith(QLatin1String("qt.quick.shapes"));
                        if (trackedCat
                            && !msg.contains(QLatin1String("This plugin does not support raise()"))
                            && !msg.contains(QLatin1String("This plugin does not support propagateSizeHints()"))
                            && capturedQtWarnings) {
                            capturedQtWarnings->append(cat + QStringLiteral(": ") + msg);
                        }
                    }
                    if (prevHandler)
                        prevHandler(type, ctx, msg);
                });

                int iconFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++iconFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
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

                static char const* const kHarnessQml = R"QML(
import QtQuick
import QtQuick.Shapes
import Ravel.Shell
import "qrc:/qt/qml/Ravel/Shell/icons/wonder/WonderPaths.js" as WonderPaths

Window {
    id: sheetWin
    width: 960
    height: 760
    visible: true
    color: Theme.dark ? "#161922" : "#F4F6FA"

    readonly property var glyphNames: WonderPaths.names
    readonly property int glyphCount: WonderPaths.names.length

    function inspectCatalog() {
        var total = 0
        var invalid = []
        var unready = []
        var emptyRect = []
        var renderer = -1
        for (var i = 0; i < grid16Rep.count; ++i) {
            var c16 = grid16Rep.itemAt(i)
            var ic16 = c16 ? c16.iconItem : null
            ++total
            if (!ic16 || !ic16.valid) invalid.push(glyphNames[i] + "@16")
            if (ic16 && ic16.shapeStatus !== Shape.Ready) unready.push(glyphNames[i] + "@16")
            if (ic16 && (ic16.shapeBoundingRect.width <= 0 || ic16.shapeBoundingRect.height <= 0))
                emptyRect.push(glyphNames[i] + "@16")
            if (ic16 && renderer < 0) renderer = ic16.rendererType
        }
        for (var j = 0; j < grid20Rep.count; ++j) {
            var c20 = grid20Rep.itemAt(j)
            var ic20 = c20 ? c20.iconItem : null
            ++total
            if (!ic20 || !ic20.valid) invalid.push(glyphNames[j] + "@20")
            if (ic20 && ic20.shapeStatus !== Shape.Ready) unready.push(glyphNames[j] + "@20")
            if (ic20 && (ic20.shapeBoundingRect.width <= 0 || ic20.shapeBoundingRect.height <= 0))
                emptyRect.push(glyphNames[j] + "@20")
        }
        return {
            total: total,
            invalid: invalid.join(","),
            unready: unready.join(","),
            emptyRect: emptyRect.join(","),
            renderer: renderer
        }
    }

    Column {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        Text {
            text: "Ravel Lucide Icons (" + (Theme.dark ? "Dark" : "Light") + " — " + sheetWin.glyphCount + " glyphs @ 16px, 18px & 20px)"
            color: Theme.textPrimary
            font.family: Theme.fontFamily
            font.pixelSize: 13
            font.weight: Theme.fontWeightSemiBold
        }

        // 16px catalog grid (primary + secondary contrast pair)
        Grid {
            columns: 9
            columnSpacing: 8
            rowSpacing: 8

            Repeater {
                id: grid16Rep
                model: sheetWin.glyphNames
                delegate: Rectangle {
                    required property string modelData
                    readonly property alias iconItem: ic16
                    width: 94
                    height: 44
                    radius: 6
                    color: Theme.fillMuted
                    border.width: 1
                    border.color: Theme.stroke

                    Row {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 6
                        spacing: 10
                        WonderIcon { id: ic16; name: modelData; opticalSize: 16; color: Theme.iconPrimary }
                        WonderIcon { name: modelData; opticalSize: 16; color: Theme.iconSecondary }
                    }

                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 3
                        width: parent.width - 6
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: modelData
                        color: Theme.textSecondary
                        font.family: Theme.fontFamily
                        font.pixelSize: 9
                    }
                }
            }
        }

        // 20px catalog row (first 24 + remaining wrapped)
        Grid {
            columns: 15
            columnSpacing: 6
            rowSpacing: 6

            Repeater {
                id: grid20Rep
                model: sheetWin.glyphNames
                delegate: Rectangle {
                    required property string modelData
                    readonly property alias iconItem: ic20
                    width: 30
                    height: 30
                    radius: 6
                    color: Theme.fillMuted
                    WonderIcon { id: ic20; anchors.centerIn: parent; name: modelData; opticalSize: 20; color: Theme.iconPrimary }
                }
            }
        }

        // Animated components showcase row
        Row {
            spacing: 12
            AnimatedFolderIcon { id: animFolder; objectName: "vFolder" }
            AnimatedSidebarIcon { id: animSidebar; objectName: "vSidebar"; side: "left"; collapsed: false }
            AnimatedReloadIcon { id: animReload; objectName: "vReload" }
            AnimatedNavArrow { id: animNavBack; objectName: "vNavBack"; direction: "back" }
            AnimatedNavArrow { id: animNavFwd; objectName: "vNavFwd"; direction: "forward"; variant: "arrow" }
            AnimatedGearIcon { id: animGear; objectName: "vGear" }
            AnimatedDownloadIcon { id: animDownload; objectName: "vDownload" }
            AnimatedThemeIcon { id: animTheme; objectName: "vTheme"; mode: "dark" }
            AnimatedMediaPlayIcon { id: animPlay; objectName: "vPlay"; opticalSize: 16 }
            AnimatedMediaPlayIcon { id: animPlay20; objectName: "vPlay20"; opticalSize: 20 }
            AnimatedCopyIcon { id: animCopy; objectName: "vCopy" }
            AnimatedCloseIcon { id: animClose; objectName: "vClose" }
            AnimatedPlusIcon { id: animPlus; objectName: "vPlus" }
            AnimatedSparkleIcon { id: animSparkle; objectName: "vSparkle" }
            AnimatedDropArrow { id: animDrop; objectName: "vDrop" }
            AnimatedSoundIcon { id: animSound; objectName: "vSound" }
            MicroFolderGlyph { objectName: "vMicroFolder" }
            Rectangle {
                id: plusProbe
                objectName: "vPlusProbe"
                width: 20
                height: 20
                color: "#161922"
                WonderIcon {
                    anchors.centerIn: parent
                    name: "plus"
                    opticalSize: 20
                    color: "#FFFFFF"
                    animateColor: false
                }
            }
            Rectangle {
                objectName: "vFolderStaticClosedBox"
                width: 18
                height: 18
                color: "#161922"
                WonderIcon {
                    anchors.centerIn: parent
                    name: "folder"
                    opticalSize: 18
                    color: "#FFFFFF"
                    animateColor: false
                }
            }
            Rectangle {
                objectName: "vFolderProxyClosedBox"
                width: 18
                height: 18
                color: "#161922"
                AnimatedFolderIcon {
                    objectName: "vFolderProxyClosedIcon"
                    anchors.centerIn: parent
                    opticalSize: 18
                    open: false
                    color: "#FFFFFF"
                }
            }
            Rectangle {
                objectName: "vFolderStaticOpenBox"
                width: 18
                height: 18
                color: "#161922"
                WonderIcon {
                    anchors.centerIn: parent
                    name: "folder-open"
                    opticalSize: 18
                    color: "#FFFFFF"
                    animateColor: false
                }
            }
            Rectangle {
                objectName: "vFolderProxyOpenBox"
                width: 18
                height: 18
                color: "#161922"
                AnimatedFolderIcon {
                    objectName: "vFolderProxyOpenIcon"
                    anchors.centerIn: parent
                    opticalSize: 18
                    open: true
                    color: "#FFFFFF"
                }
            }
        }
    }
}
)QML";

                QQmlComponent comp(&engine);
                comp.setData(QByteArray(kHarnessQml), QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/VerifyIconsHarness.qml")));
                if (comp.isError()) {
                    reportStep(QStringLiteral("bootstrap"), false, comp.errorString());
                    qInstallMessageHandler(prevHandler);
                    capturedQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                std::unique_ptr<QObject> harnessObj(comp.create());
                auto* sheetWin = qobject_cast<QQuickWindow*>(harnessObj.get());
                if (!sheetWin) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("harness did not create QQuickWindow"));
                    qInstallMessageHandler(prevHandler);
                    capturedQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                sheetWin->show();
                QString const sheetDir = qEnvironmentVariable("RAVEL_ICON_SHEET_DIR").trimmed();
                QString const dprSuffix = sheetWin->devicePixelRatio() >= 1.5
                    ? QStringLiteral("@2x.png")
                    : QStringLiteral("@1x.png");

                // ---- Step 1: Catalog validity in Dark & Light + optional contact-sheet export ----
                {
                    config->setThemeMode(QStringLiteral("dark"));
                    config->setMotionMode(QStringLiteral("full"));
                    waitUntil([&]() {
                        QVariant res;
                        QMetaObject::invokeMethod(sheetWin, "inspectCatalog", Q_RETURN_ARG(QVariant, res));
                        QVariantMap m = res.toMap();
                        return m.value(QStringLiteral("unready")).toString().isEmpty();
                    }, 1500);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QVariant darkRes;
                    QMetaObject::invokeMethod(sheetWin, "inspectCatalog", Q_RETURN_ARG(QVariant, darkRes));
                    QVariantMap const darkMap = darkRes.toMap();

                    // Force AnimatedFolderIcon proxies into live proxy poses (0.002 & 0.998) before grabbing
                    if (auto* fClosedIcon = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyClosedIcon")))
                        fClosedIcon->setProperty("progress", 0.002);
                    if (auto* fOpenIcon = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyOpenIcon")))
                        fOpenIcon->setProperty("progress", 0.998);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QThread::msleep(20);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QImage const darkGrab = sheetWin->grabWindow();
                    if (!sheetDir.isEmpty()) {
                        QDir().mkpath(sheetDir);
                        darkGrab.save(QDir(sheetDir).filePath(QStringLiteral("icons-dark") + dprSuffix));
                    }

                    // ---- Step 1b: 1x pixel uniformity verification on Lucide `plus` (M5 12H19 M12 5V19) ----
                    {
                        auto* probeItem = sheetWin->findChild<QQuickItem*>(QStringLiteral("vPlusProbe"));
                        bool pixelOk = false;
                        QString pixelDetail = QStringLiteral("probe missing or grab failed");
                        if (probeItem && !darkGrab.isNull()) {
                            qreal const dpr = (sheetWin->width() > 0)
                                ? (static_cast<qreal>(darkGrab.width()) / static_cast<qreal>(sheetWin->width()))
                                : 1.0;
                            QPointF const topLeft = probeItem->mapToScene(QPointF(0, 0));
                            QRect const cropRect(
                                qRound(topLeft.x() * dpr),
                                qRound(topLeft.y() * dpr),
                                qRound(probeItem->width() * dpr),
                                qRound(probeItem->height() * dpr));
                            QImage const probeImg = darkGrab.copy(cropRect).convertToFormat(QImage::Format_ARGB32);
                            if (!sheetDir.isEmpty() && !probeImg.isNull())
                                probeImg.save(QDir(sheetDir).filePath(QStringLiteral("plus-probe") + dprSuffix));

                            auto lumAt = [&](int lx, int ly) -> int {
                                int const px = std::clamp(qRound(lx * dpr), 0, probeImg.width() - 1);
                                int const py = std::clamp(qRound(ly * dpr), 0, probeImg.height() - 1);
                                QRgb const c = probeImg.pixel(px, py);
                                return (qRed(c) * 299 + qGreen(c) * 587 + qBlue(c) * 114) / 1000;
                            };
                            auto maxLumInBox = [&](int x0, int y0, int x1, int y1) -> int {
                                int best = 0;
                                for (int y = y0; y <= y1; ++y) {
                                    for (int x = x0; x <= x1; ++x)
                                        best = std::max(best, lumAt(x, y));
                                }
                                return best;
                            };

                            if (probeImg.width() >= 20 && probeImg.height() >= 20) {
                                // At 20x20 logical px, Lucide plus M5 12H19 M12 5V19 maps to:
                                // center (10, 10), shafts x/y in [4.17..15.83].
                                int const bgLum = lumAt(1, 1);
                                int const centerLum = maxLumInBox(9, 9, 10, 10);
                                int const hLeftLum = maxLumInBox(6, 9, 7, 10);
                                int const hRightLum = maxLumInBox(12, 9, 13, 10);
                                int const vTopLum = maxLumInBox(9, 6, 10, 7);
                                int const vBotLum = maxLumInBox(9, 12, 10, 13);
                                int const minShaft = std::min({ hLeftLum, hRightLum, vTopLum, vBotLum });
                                int const tipsMax = std::max({
                                    maxLumInBox(4, 9, 5, 10),
                                    maxLumInBox(14, 9, 15, 10),
                                    maxLumInBox(9, 4, 10, 5),
                                    maxLumInBox(9, 14, 10, 15),
                                });

                                // Center & mid-shafts must be solid bright white and never dimmer than tips
                                pixelOk = (bgLum < 45)
                                    && (centerLum >= 200)
                                    && (minShaft >= 200)
                                    && (centerLum >= tipsMax - 12)
                                    && (minShaft >= tipsMax - 12);
                                pixelDetail = QStringLiteral("bg=%1 center=%2 shafts=[%3,%4,%5,%6] tipsMax=%7 dpr=%8")
                                                  .arg(bgLum)
                                                  .arg(centerLum)
                                                  .arg(hLeftLum)
                                                  .arg(hRightLum)
                                                  .arg(vTopLum)
                                                  .arg(vBotLum)
                                                  .arg(tipsMax)
                                                  .arg(dpr, 0, 'f', 1);
                            }
                        }
                        reportStep(QStringLiteral("1b.plus-pixel-uniformity"), pixelOk, pixelDetail);
                    }

                    // ---- Step 1c: AnimatedFolderIcon static-vs-proxy zero-snap pixel diff check ----
                    {
                        auto* scBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderStaticClosedBox"));
                        auto* pcBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyClosedBox"));
                        auto* soBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderStaticOpenBox"));
                        auto* poBox = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolderProxyOpenBox"));
                        bool folderDiffOk = false;
                        QString folderDetail = QStringLiteral("probe missing or grab failed");
                        if (scBox && pcBox && soBox && poBox && !darkGrab.isNull()) {
                            qreal const dpr = (sheetWin->width() > 0)
                                ? (static_cast<qreal>(darkGrab.width()) / static_cast<qreal>(sheetWin->width()))
                                : 1.0;
                            auto cropBox = [&](QQuickItem* item) -> QImage {
                                QPointF const tl = item->mapToScene(QPointF(0, 0));
                                QRect const r(
                                    qRound(tl.x() * dpr),
                                    qRound(tl.y() * dpr),
                                    qRound(item->width() * dpr),
                                    qRound(item->height() * dpr));
                                return darkGrab.copy(r).convertToFormat(QImage::Format_ARGB32);
                            };
                            QImage const scImg = cropBox(scBox);
                            QImage const pcImg = cropBox(pcBox);
                            QImage const soImg = cropBox(soBox);
                            QImage const poImg = cropBox(poBox);

                            auto comparePair = [](QImage const& a, QImage const& b, int& outMaxDiff, double& outMeanDiff, int& outNonBgPixels) {
                                outMaxDiff = 255;
                                outMeanDiff = 255.0;
                                outNonBgPixels = 0;
                                if (a.isNull() || b.isNull() || a.size() != b.size() || a.width() <= 0 || a.height() <= 0)
                                    return;
                                int maxD = 0;
                                qint64 sumD = 0;
                                int nonBg = 0;
                                int const w = a.width();
                                int const h = a.height();
                                for (int y = 0; y < h; ++y) {
                                    for (int x = 0; x < w; ++x) {
                                        QRgb const ca = a.pixel(x, y);
                                        QRgb const cb = b.pixel(x, y);
                                        int const la = (qRed(ca) * 299 + qGreen(ca) * 587 + qBlue(ca) * 114) / 1000;
                                        int const lb = (qRed(cb) * 299 + qGreen(cb) * 587 + qBlue(cb) * 114) / 1000;
                                        if (la > 60)
                                            ++nonBg;
                                        int const d = std::abs(la - lb);
                                        maxD = std::max(maxD, d);
                                        sumD += d;
                                    }
                                }
                                outMaxDiff = maxD;
                                outMeanDiff = static_cast<double>(sumD) / static_cast<double>(w * h);
                                outNonBgPixels = nonBg;
                            };

                            int closedMax = 255, openMax = 255;
                            int closedInk = 0, openInk = 0;
                            double closedMean = 255.0, openMean = 255.0;
                            comparePair(scImg, pcImg, closedMax, closedMean, closedInk);
                            comparePair(soImg, poImg, openMax, openMean, openInk);

                            // Both static icons must have real rendered ink, and proxy must match with
                            // near-zero luminance difference (no extra line, doubled edge, or notch).
                            folderDiffOk = (closedInk >= 20) && (openInk >= 20)
                                && (closedMax <= 12) && (closedMean <= 1.0)
                                && (openMax <= 12) && (openMean <= 1.0);
                            folderDetail = QStringLiteral("closed[max=%1 mean=%2 ink=%3] open[max=%4 mean=%5 ink=%6] dpr=%7")
                                               .arg(closedMax)
                                               .arg(closedMean, 0, 'f', 2)
                                               .arg(closedInk)
                                               .arg(openMax)
                                               .arg(openMean, 0, 'f', 2)
                                               .arg(openInk)
                                               .arg(dpr, 0, 'f', 1);
                        }
                        reportStep(QStringLiteral("1c.folder-proxy-zero-snap"), folderDiffOk, folderDetail);
                    }

                    config->setThemeMode(QStringLiteral("light"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QThread::msleep(30);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QVariant lightRes;
                    QMetaObject::invokeMethod(sheetWin, "inspectCatalog", Q_RETURN_ARG(QVariant, lightRes));
                    QVariantMap const lightMap = lightRes.toMap();

                    if (!sheetDir.isEmpty()) {
                        QImage const lightImg = sheetWin->grabWindow();
                        lightImg.save(QDir(sheetDir).filePath(QStringLiteral("icons-light") + dprSuffix));
                    }

                    config->setThemeMode(QStringLiteral("dark"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    int const rendererType = darkMap.value(QStringLiteral("renderer")).toInt();
                    QString const rendererName = (rendererType == 3)
                        ? QStringLiteral("CurveRenderer")
                        : (rendererType == 2
                            ? QStringLiteral("SoftwareRenderer")
                            : (rendererType == 1 ? QStringLiteral("GeometryRenderer") : QStringLiteral("UnknownRenderer")));

                    bool const darkOk = darkMap.value(QStringLiteral("invalid")).toString().isEmpty()
                        && darkMap.value(QStringLiteral("unready")).toString().isEmpty()
                        && darkMap.value(QStringLiteral("emptyRect")).toString().isEmpty()
                        && darkMap.value(QStringLiteral("total")).toInt() > 0;
                    bool const lightOk = lightMap.value(QStringLiteral("invalid")).toString().isEmpty()
                        && lightMap.value(QStringLiteral("unready")).toString().isEmpty()
                        && lightMap.value(QStringLiteral("emptyRect")).toString().isEmpty();

                    reportStep(
                        QStringLiteral("1.catalog-validity"),
                        darkOk && lightOk,
                        QStringLiteral("instances=%1 rendererType=%2(%3) darkInvalid=[%4] darkUnready=[%5] darkEmpty=[%6]")
                            .arg(darkMap.value(QStringLiteral("total")).toInt())
                            .arg(rendererName)
                            .arg(rendererType)
                            .arg(darkMap.value(QStringLiteral("invalid")).toString())
                            .arg(darkMap.value(QStringLiteral("unready")).toString())
                            .arg(darkMap.value(QStringLiteral("emptyRect")).toString()));
                }

                auto* vFolder = sheetWin->findChild<QQuickItem*>(QStringLiteral("vFolder"));
                auto* vSidebar = sheetWin->findChild<QQuickItem*>(QStringLiteral("vSidebar"));
                auto* vReload = sheetWin->findChild<QQuickItem*>(QStringLiteral("vReload"));
                auto* vNavBack = sheetWin->findChild<QQuickItem*>(QStringLiteral("vNavBack"));
                auto* vGear = sheetWin->findChild<QQuickItem*>(QStringLiteral("vGear"));
                auto* vDownload = sheetWin->findChild<QQuickItem*>(QStringLiteral("vDownload"));
                auto* vTheme = sheetWin->findChild<QQuickItem*>(QStringLiteral("vTheme"));
                auto* vPlay = sheetWin->findChild<QQuickItem*>(QStringLiteral("vPlay"));
                auto* vCopy = sheetWin->findChild<QQuickItem*>(QStringLiteral("vCopy"));
                auto* vClose = sheetWin->findChild<QQuickItem*>(QStringLiteral("vClose"));
                auto* vPlus = sheetWin->findChild<QQuickItem*>(QStringLiteral("vPlus"));
                auto* vSparkle = sheetWin->findChild<QQuickItem*>(QStringLiteral("vSparkle"));
                auto* vDrop = sheetWin->findChild<QQuickItem*>(QStringLiteral("vDrop"));
                auto* vSound = sheetWin->findChild<QQuickItem*>(QStringLiteral("vSound"));

                bool const allAnimatedFound = vFolder && vSidebar && vReload && vNavBack && vGear
                    && vDownload && vTheme && vPlay && vCopy && vClose && vPlus && vSparkle && vDrop && vSound;

                // ---- Step 2: Full motion completes to pixel-exact rest poses ----
                {
                    config->setMotionMode(QStringLiteral("full"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    bool fullOk = allAnimatedFound;
                    if (allAnimatedFound) {
                        vFolder->setProperty("open", true);
                        vSidebar->setProperty("collapsed", true);
                        vTheme->setProperty("mode", QStringLiteral("light"));
                        vPlay->setProperty("playing", true);
                        vCopy->setProperty("copied", true);
                        vClose->setProperty("mode", QStringLiteral("minus"));
                        vSound->setProperty("muted", true);
                        QMetaObject::invokeMethod(vNavBack, "impulse");
                        QMetaObject::invokeMethod(vGear, "impulse");
                        QMetaObject::invokeMethod(vDownload, "pulse");
                        QMetaObject::invokeMethod(vPlus, "impulse");
                        QMetaObject::invokeMethod(vSparkle, "impulse");
                        QMetaObject::invokeMethod(vDrop, "impulse");
                        QMetaObject::invokeMethod(vReload, "impulse");

                        bool const settled = waitUntil([&]() {
                            return !vFolder->property("animating").toBool()
                                && !vSidebar->property("animating").toBool()
                                && !vReload->property("animating").toBool()
                                && !vNavBack->property("animating").toBool()
                                && !vGear->property("animating").toBool()
                                && !vDownload->property("animating").toBool()
                                && !vTheme->property("animating").toBool()
                                && !vPlay->property("animating").toBool()
                                && !vCopy->property("animating").toBool()
                                && !vClose->property("animating").toBool()
                                && !vPlus->property("animating").toBool()
                                && !vSparkle->property("animating").toBool()
                                && !vDrop->property("animating").toBool()
                                && !vSound->property("animating").toBool();
                        }, 2500);

                        fullOk = settled
                            && vSidebar->property("opticalSize").toInt() == 18
                            && qFuzzyCompare(vFolder->property("progress").toReal() + 1.0, 2.0)
                            && qFuzzyCompare(vSidebar->property("barX").toReal(), 5.5)
                            && qFuzzyIsNull(vReload->property("angle").toReal())
                            && qFuzzyIsNull(vNavBack->property("offsetX").toReal())
                            && qFuzzyIsNull(vGear->property("angle").toReal())
                            && qFuzzyIsNull(vDownload->property("arrowOffsetY").toReal())
                            && vTheme->property("displayedMode").toString() == QLatin1String("light")
                            && qFuzzyCompare(vPlay->property("progress").toReal() + 1.0, 2.0)
                            && vCopy->property("visualState").toString() == QLatin1String("check")
                            && qFuzzyCompare(vClose->property("progress").toReal() + 1.0, 2.0)
                            && qFuzzyIsNull(vPlus->property("angle").toReal())
                            && qFuzzyIsNull(vSparkle->property("angle").toReal())
                            && qFuzzyIsNull(vDrop->property("offsetY").toReal())
                            && vSound->property("visualState").toString() == QLatin1String("muted");
                    }
                    reportStep(
                        QStringLiteral("2.animated-full-motion"),
                        fullOk,
                        allAnimatedFound
                            ? QStringLiteral("folder=%1 barX=%2 reloadAngle=%3 gearAngle=%4 play=%5 copy=%6")
                                  .arg(vFolder->property("progress").toReal())
                                  .arg(vSidebar->property("barX").toReal())
                                  .arg(vReload->property("angle").toReal())
                                  .arg(vGear->property("angle").toReal())
                                  .arg(vPlay->property("progress").toReal())
                                  .arg(vCopy->property("visualState").toString())
                            : QStringLiteral("missing animated components"));
                }

                // ---- Step 3: Reduced/off motion snaps in 0ms and suppresses transients ----
                {
                    config->setMotionMode(QStringLiteral("off"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    bool offOk = allAnimatedFound;
                    if (allAnimatedFound) {
                        vFolder->setProperty("open", false);
                        vSidebar->setProperty("collapsed", false);
                        vSidebar->setProperty("side", QStringLiteral("right"));
                        vTheme->setProperty("mode", QStringLiteral("system"));
                        vPlay->setProperty("playing", false);
                        vCopy->setProperty("copied", false);
                        vClose->setProperty("mode", QStringLiteral("close"));
                        vSound->setProperty("muted", false);
                        vReload->setProperty("loading", true);
                        QMetaObject::invokeMethod(vNavBack, "impulse");
                        QMetaObject::invokeMethod(vGear, "impulse");
                        QMetaObject::invokeMethod(vDownload, "pulse");
                        QMetaObject::invokeMethod(vPlus, "impulse");
                        QMetaObject::invokeMethod(vSparkle, "impulse");
                        QMetaObject::invokeMethod(vDrop, "impulse");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        offOk = !vFolder->property("animating").toBool()
                            && !vSidebar->property("animating").toBool()
                            && !vReload->property("animating").toBool()
                            && !vNavBack->property("animating").toBool()
                            && !vGear->property("animating").toBool()
                            && !vDownload->property("animating").toBool()
                            && !vTheme->property("animating").toBool()
                            && !vPlay->property("animating").toBool()
                            && !vCopy->property("animating").toBool()
                            && !vClose->property("animating").toBool()
                            && !vPlus->property("animating").toBool()
                            && !vSparkle->property("animating").toBool()
                            && !vDrop->property("animating").toBool()
                            && !vSound->property("animating").toBool()
                            && qFuzzyIsNull(vFolder->property("progress").toReal())
                            && qFuzzyCompare(vSidebar->property("barX").toReal(), 15.0)
                            && !vReload->property("spinning").toBool()
                            && vReload->property("showingStop").toBool()
                            && qFuzzyIsNull(vReload->property("angle").toReal())
                            && vTheme->property("displayedMode").toString() == QLatin1String("system")
                            && qFuzzyIsNull(vPlay->property("progress").toReal())
                            && vCopy->property("visualState").toString() == QLatin1String("copy")
                            && qFuzzyIsNull(vClose->property("progress").toReal())
                            && vSound->property("visualState").toString() == QLatin1String("unmuted");
                    }
                    reportStep(
                        QStringLiteral("3.animated-reduced-motion"),
                        offOk,
                        allAnimatedFound
                            ? QStringLiteral("folder=%1 barX=%2 reloadSpin=%3 stop=%4 theme=%5")
                                  .arg(vFolder->property("progress").toReal())
                                  .arg(vSidebar->property("barX").toReal())
                                  .arg(vReload->property("spinning").toBool() ? "true" : "false")
                                  .arg(vReload->property("showingStop").toBool() ? "true" : "false")
                                  .arg(vTheme->property("displayedMode").toString())
                            : QStringLiteral("missing animated components"));
                }

                // ---- Step 4: Reload loop gating under live motion mode switch ----
                {
                    bool loopOk = false;
                    if (vReload) {
                        vReload->setProperty("loading", false);
                        vReload->setProperty("hovered", false);
                        config->setMotionMode(QStringLiteral("full"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                        vReload->setProperty("loading", true);
                        bool const startedSpin = waitUntil([&]() {
                            return vReload->property("spinning").toBool() && !vReload->property("showingStop").toBool();
                        }, 1000);

                        config->setMotionMode(QStringLiteral("off"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        bool const stoppedInOff = !vReload->property("spinning").toBool()
                            && qFuzzyIsNull(vReload->property("angle").toReal())
                            && vReload->property("showingStop").toBool();

                        config->setMotionMode(QStringLiteral("full"));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        vReload->setProperty("loading", false);
                        bool const settledBack = waitUntil([&]() {
                            return !vReload->property("animating").toBool() && qFuzzyIsNull(vReload->property("angle").toReal());
                        }, 1500);

                        loopOk = startedSpin && stoppedInOff && settledBack;
                    }
                    reportStep(QStringLiteral("4.reload-loop-gating"), loopOk);
                }

                sheetWin->close();
                harnessObj.reset();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                qInstallMessageHandler(prevHandler);
                capturedQtWarnings = nullptr;

                // ---- Step 5: Zero QML/Shape warnings & zero live user-config/runtime touches ----
                {
                    QFileInfo const cfgAfter(realUserRavelConfigDir);
                    bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                        && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                    bool runtimeUntouched = true;
                    if (!realUserRavelRuntimeDir.isEmpty()) {
                        QFileInfo const rtAfter(realUserRavelRuntimeDir);
                        runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                            && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                    }
                    bool const step5Ok = qmlWarnings.isEmpty() && qtMsgWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                    if (!qtMsgWarnings.isEmpty()) {
                        for (QString const& w : qtMsgWarnings)
                            std::cerr << "  captured Qt warning: " << w.toStdString() << "\n";
                    }
                    reportStep(
                        QStringLiteral("5.warnings-and-isolation"),
                        step5Ok,
                        QStringLiteral("qmlWarnings=%1 qtWarnings=%2 configUntouched=%3 runtimeUntouched=%4")
                            .arg(qmlWarnings.size())
                            .arg(qtMsgWarnings.size())
                            .arg(cfgUntouched ? "true" : "false")
                            .arg(runtimeUntouched ? "true" : "false"));
                }

                if (iconFailures > 0) {
                    std::cerr << "ravel-shell: verify-icons FAILED (" << iconFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-icons OK (7/7 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        if (verifyPalette) {
            QTimer::singleShot(0, &app, [&]() {
                auto* rootObj = engine.rootObjects().first();
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* paletteObj = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
                auto* provider = Ravel::PaletteProvider::instance();

                int palFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++palFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                auto writeTempFile = [](QString const& path, QByteArray const& data, bool executable = false) {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(data);
                        f.flush();
                        f.close();
                        if (executable)
                            ::chmod(QFile::encodeName(path).constData(), 0755);
                    }
                };

                if (!tabMgr || !paletteObj || !provider || !paletteServer.isListening()) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing tabManager/commandPalette/paletteServer"));
                    QCoreApplication::exit(1);
                    return;
                }

                // Seed tabs across two Spaces for deterministic search & exec tests.
                QString const workWsId = tabMgr->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
                int const tabAlpha = tabMgr->createTab(QStringLiteral("https://alpha.ravel.test"), true, -1, true);
                int const tabBeta = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://beta.ravel.test"), false);
                int const tabGamma = tabMgr->createTab(QStringLiteral("https://gamma.ravel.test"), false, -1, true);
                for (int i = 0; i < 12; ++i)
                    tabMgr->createTab(QStringLiteral("https://extra-%1.ravel.test").arg(i), false, -1, true);
                tabMgr->activateTab(tabGamma);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                // ---- Step 1: Built-in Ctrl+K CommandPalette opens, filters, executes tab switch, and closes on Esc ----
                {
                    QMetaObject::invokeMethod(rootObj, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const opened1 = paletteObj->property("isOpen").toBool();

                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("alpha")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QVariantList const filtered = paletteObj->property("results").toList();
                    bool const topIsAlpha = !filtered.isEmpty()
                        && filtered.first().toMap().value(QStringLiteral("id")).toString() == QStringLiteral("tab:%1").arg(tabAlpha);

                    QVariant execOk;
                    QMetaObject::invokeMethod(paletteObj, "executeSelected", Q_RETURN_ARG(QVariant, execOk));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const switched = execOk.toBool()
                        && tabMgr->activeTabId() == tabAlpha
                        && !paletteObj->property("isOpen").toBool();

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const reopened = paletteObj->property("isOpen").toBool();
                    QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const closedEsc = !paletteObj->property("isOpen").toBool();

                    reportStep(
                        QStringLiteral("1.builtin-palette-ui"),
                        opened1 && topIsAlpha && switched && reopened && closedEsc,
                        QStringLiteral("opened=%1 topIsAlpha=%2 switched=%3 escClosed=%4")
                            .arg(opened1 ? "true" : "false")
                            .arg(topIsAlpha ? "true" : "false")
                            .arg(switched ? "true" : "false")
                            .arg(closedEsc ? "true" : "false"));
                }

                // ---- Step 2: Launcher auto-detection & external launcher auto-disable ----
                {
                    QString const binFixture = verifyConfigSandboxDir->filePath(QStringLiteral("launcher-bin"));
                    writeTempFile(binFixture + QStringLiteral("/runic"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(binFixture + QStringLiteral("/walker"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(binFixture + QStringLiteral("/fuzzel"), "#!/bin/sh\nexit 0\n", true);

                    provider->setLauncherSearchDirsForTesting({ binFixture });
                    bool const detectedOk = (provider->detectedLauncherList().size() == 3)
                        && (provider->topDetectedLauncherId() == QStringLiteral("runic"));

                    config->setPaletteProvider(QStringLiteral("runic"));
                    config->setPaletteDisableBuiltinWhenExternal(true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const disabledProp = !provider->builtinPaletteActive();
                    QMetaObject::invokeMethod(rootObj, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const stayedClosed = !paletteObj->property("isOpen").toBool();

                    config->setPaletteProvider(QStringLiteral("builtin"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    reportStep(
                        QStringLiteral("2.auto-disable-external"),
                        detectedOk && disabledProp && stayedClosed && provider->builtinPaletteActive(),
                        QStringLiteral("detected=%1 top=%2 disabled=%3 stayedClosed=%4")
                            .arg(provider->detectedLauncherList().size())
                            .arg(provider->topDetectedLauncherId())
                            .arg(disabledProp ? "true" : "false")
                            .arg(stayedClosed ? "true" : "false"));
                }

                // ---- Step 3: Live temp palette.sock (<10ms latency across 20 queries, exec, & security) ----
                double medianMs = 999.0;
                double p95Ms = 999.0;
                {
                    struct stat dirSt {};
                    struct stat sockSt {};
                    QString const sockDir = QFileInfo(activePaletteSocketPath).absolutePath();
                    bool const permsOk = (::lstat(QFile::encodeName(sockDir).constData(), &dirSt) == 0)
                        && ((dirSt.st_mode & 0777) == 0700)
                        && (::lstat(QFile::encodeName(activePaletteSocketPath).constData(), &sockSt) == 0)
                        && S_ISSOCK(sockSt.st_mode)
                        && ((sockSt.st_mode & 0777) == 0600);

                    QString const themeBefore = config->themeMode();
                    std::atomic<bool> done { false };
                    bool sockOk = true;
                    QString sockErr;
                    std::vector<double> latencies;
                    latencies.reserve(20);

                    std::thread worker([&]() {
                        QByteArray const listReq = R"({"version":1,"id":1,"command":{"type":"palette_list","query":"beta","kind":"all","limit":20}})";
                        for (int i = 0; i < 20; ++i) {
                            auto const t0 = std::chrono::steady_clock::now();
                            QByteArray resp;
                            QString err;
                            bool const ok = Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, listReq, resp, &err, 2000);
                            auto const t1 = std::chrono::steady_clock::now();
                            latencies.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
                            if (!ok) {
                                sockOk = false;
                                sockErr = QStringLiteral("query %1 failed: %2").arg(i).arg(err);
                                break;
                            }
                            QJsonObject const res = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
                            if (res.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("query %1 non-ok").arg(i);
                                break;
                            }
                        }

                        // Switch tab across Spaces via palette_exec
                        if (sockOk) {
                            QByteArray resp;
                            QByteArray const req = QStringLiteral(R"({"version":1,"id":2,"command":{"type":"palette_exec","item_id":"tab:%1"}})")
                                                       .arg(tabBeta)
                                                       .toUtf8();
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, req, resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec tab failed");
                            }
                        }

                        // Switch Space via palette_exec
                        if (sockOk) {
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath,
                                    R"({"version":1,"id":3,"command":{"type":"palette_exec","item_id":"space:default"}})", resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec space failed");
                            }
                        }

                        // Execute allow-listed action
                        if (sockOk) {
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath,
                                    R"({"version":1,"id":4,"command":{"type":"palette_exec","item_id":"action:toggle-theme"}})", resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec action failed");
                            }
                        }

                        // Reject unknown & malicious IDs
                        for (char const* badReq : {
                                 R"json({"version":1,"id":5,"command":{"type":"palette_exec","item_id":"action:rm-rf"}})json",
                                 R"json({"version":1,"id":6,"command":{"type":"palette_exec","item_id":"javascript:alert(1)"}})json" }) {
                            if (!sockOk)
                                break;
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, QByteArray(badReq), resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("error")) {
                                sockOk = false;
                                sockErr = QStringLiteral("malicious ID was not rejected");
                            }
                        }
                        done.store(true);
                    });

                    QElapsedTimer deadline;
                    deadline.start();
                    while (!done.load() && deadline.elapsed() < 5000) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                        QThread::msleep(1);
                    }
                    worker.join();

                    if (!latencies.empty()) {
                        std::sort(latencies.begin(), latencies.end());
                        medianMs = latencies[latencies.size() / 2];
                        p95Ms = latencies[(latencies.size() * 95) / 100];
                    }
                    bool const themeChanged = (config->themeMode() != themeBefore);
                    bool const spaceSwitched = (tabMgr->activeWorkspaceId() == QStringLiteral("default"));
                    // Two checks, so a slow machine (3b) is never confused with a broken socket,
                    // wrong permissions or a failed exec (3): scripts/cloud-test.sh retries a gate
                    // once when only timing checks failed.
                    bool const step3Ok = permsOk && sockOk && themeChanged && spaceSwitched;
                    reportStep(
                        QStringLiteral("3.socket-exec"),
                        step3Ok,
                        QStringLiteral("perms=%1 themeChanged=%2 spaceSwitched=%3 err=%4")
                            .arg(permsOk ? "0700/0600" : "bad")
                            .arg(themeChanged ? "true" : "false")
                            .arg(spaceSwitched ? "true" : "false")
                            .arg(sockErr.isEmpty() ? QStringLiteral("none") : sockErr));
                    bool const step3bOk = !latencies.empty() && medianMs < 10.0 && p95Ms < 10.0;
                    reportStep(
                        QStringLiteral("3b.socket-latency"),
                        step3bOk,
                        QStringLiteral("median=%1ms p95=%2ms samples=%3 (limit 10ms)")
                            .arg(QString::number(medianMs, 'f', 3))
                            .arg(QString::number(p95Ms, 'f', 3))
                            .arg(static_cast<int>(latencies.size())));
                }

                // ---- Step 4: Live Rust `ravel` CLI E2E against running ravel-shell palette.sock ----
                {
                    QString cliBin = qEnvironmentVariable("RAVEL_CLI_BIN").trimmed();
                    if (cliBin.isEmpty()) {
                        QStringList const candidates = {
                            QDir::current().filePath(QStringLiteral("target/debug/ravel")),
                            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../../target/debug/ravel")),
                            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../target/debug/ravel")),
                        };
                        for (QString const& cand : candidates) {
                            QFileInfo const fi(cand);
                            if (fi.exists() && fi.isExecutable()) {
                                cliBin = fi.absoluteFilePath();
                                break;
                            }
                        }
                    }

                    bool cliOk = false;
                    QString cliDetail;
                    if (cliBin.isEmpty()) {
                        cliDetail = QStringLiteral("target/debug/ravel not found (build with cargo build -p ravel-cli)");
                    } else {
                        std::atomic<bool> cliDone { false };
                        std::thread cliThread([&]() {
                            auto runCli = [&](QStringList const& args, QByteArray& outStdout, QByteArray& outStderr) -> bool {
                                QProcess proc;
                                QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
                                proc.setProcessEnvironment(penv);
                                proc.start(cliBin, args);
                                if (!proc.waitForFinished(4000)) {
                                    proc.kill();
                                    return false;
                                }
                                outStdout = proc.readAllStandardOutput();
                                outStderr = proc.readAllStandardError();
                                return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
                            };

                            QByteArray jsonOut, jsonErr;
                            bool const okJson = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath, QStringLiteral("--json"),
                                    QStringLiteral("palette"), QStringLiteral("list"),
                                    QStringLiteral("--query"), QStringLiteral("beta"),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                jsonOut, jsonErr);
                            QJsonObject const jsonDoc = QJsonDocument::fromJson(jsonOut).object();
                            bool const hasBetaJson = okJson
                                && jsonDoc.value(QStringLiteral("type")).toString() == QStringLiteral("palette_items")
                                && !jsonDoc.value(QStringLiteral("items")).toArray().isEmpty();

                            QByteArray dmenuOut, dmenuErr;
                            bool const okDmenu = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath,
                                    QStringLiteral("palette"), QStringLiteral("list"),
                                    QStringLiteral("--dmenu"),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                dmenuOut, dmenuErr);
                            bool const hasBetaDmenu = okDmenu
                                && dmenuOut.contains(QStringLiteral("tab:%1\ttab").arg(tabBeta).toUtf8());

                            QByteArray execOut, execErr;
                            bool const okExec = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath,
                                    QStringLiteral("palette"), QStringLiteral("exec"),
                                    QStringLiteral("tab:%1").arg(tabBeta),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                execOut, execErr);

                            cliOk = hasBetaJson && hasBetaDmenu && okExec;
                            cliDetail = QStringLiteral("json=%1 dmenu=%2 exec=%3")
                                            .arg(hasBetaJson ? "ok" : QString::fromUtf8(jsonErr).trimmed())
                                            .arg(hasBetaDmenu ? "ok" : QString::fromUtf8(dmenuErr).trimmed())
                                            .arg(okExec ? "ok" : QString::fromUtf8(execErr).trimmed());
                            cliDone.store(true);
                        });

                        QElapsedTimer deadline;
                        deadline.start();
                        while (!cliDone.load() && deadline.elapsed() < 8000) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                            QThread::msleep(1);
                        }
                        cliThread.join();
                    }
                    bool const switchedByCli = (tabMgr->activeTabId() == tabBeta && tabMgr->activeWorkspaceId() == workWsId);
                    reportStep(
                        QStringLiteral("4.rust-cli-e2e"),
                        cliOk && switchedByCli,
                        cliDetail + QStringLiteral(" liveTabSwitched=%1").arg(switchedByCli ? "true" : "false"));
                }

                // ---- Step 5: Zero QML warnings & zero touches to live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel ----
                {
                    provider->clearTestingOverrides();
                    QFileInfo const cfgAfter(realUserRavelConfigDir);
                    bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                        && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);

                    bool runtimeUntouched = true;
                    if (!realUserRavelRuntimeDir.isEmpty()) {
                        QFileInfo const rtAfter(realUserRavelRuntimeDir);
                        runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                            && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                    }
                    bool const step5Ok = qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                    reportStep(
                        QStringLiteral("5.warnings-and-isolation"),
                        step5Ok,
                        QStringLiteral("qmlWarnings=%1 configUntouched=%2 runtimeUntouched=%3")
                            .arg(qmlWarnings.size())
                            .arg(cfgUntouched ? "true" : "false")
                            .arg(runtimeUntouched ? "true" : "false"));
                }

                if (palFailures > 0) {
                    std::cerr << "ravel-shell: verify-palette FAILED (" << palFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-palette OK (6/6 checks passed, median="
                              << QString::number(medianMs, 'f', 3).toStdString()
                              << "ms, p95="
                              << QString::number(p95Ms, 'f', 3).toStdString()
                              << "ms, warnings=0)\n"
                              << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        if (verifyContextActions && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(120, &app, [&, rootObj = engine.rootObjects().first()]() {
                int ctxFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-context-actions [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL") << " (" << detail.toStdString() << ")\n"
                              << std::flush;
                    if (!ok)
                        ++ctxFailures;
                };

                auto waitUntil = [](std::function<bool()> const& pred, int timeoutMs) -> bool {
                    QElapsedTimer deadline;
                    deadline.start();
                    while (deadline.elapsed() < timeoutMs) {
                        if (pred())
                            return true;
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                    return pred();
                };

                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootObj->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* webContextMenu = rootObj->findChild<QObject*>(QStringLiteral("webContextMenu"));
                auto* actionToast = rootObj->findChild<QObject*>(QStringLiteral("actionToastBanner"));
                auto* actionsMgr = Ravel::ContextActionsManager::instance();

                if (!tabMgr || !webCanvas || !webContextMenu || !actionToast || !verifyConfigSandboxDir || !verifyConfigSandboxDir->isValid()) {
                    std::cerr << "ravel-shell: verify-context-actions FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // 1. Set up sandboxed actions dir + executable stub + shell-injection marker
                QString const sandboxRoot = verifyConfigSandboxDir->path();
                QString const actionsDir = sandboxRoot + QStringLiteral("/custom-actions");
                QString const binDir = sandboxRoot + QStringLiteral("/custom-bin");
                QDir().mkpath(actionsDir);
                QDir().mkpath(binDir);

                QString const pwnMarker = sandboxRoot + QStringLiteral("/pwned-by-shell");
                QString const capturedJsonPath = sandboxRoot + QStringLiteral("/captured-stdin.json");
                QString const capturedArgvPath = sandboxRoot + QStringLiteral("/captured-argv.txt");
                QString const stubPath = binDir + QStringLiteral("/ravel-verify-action");
                {
                    QFile f(stubPath);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        QByteArray const script = QStringLiteral(
                            "#!/bin/sh\n"
                            "printf '%s\\n' \"$@\" > \"%1\"\n"
                            "cat > \"%2\"\n")
                                                      .arg(capturedArgvPath, capturedJsonPath)
                                                      .toUtf8();
                        f.write(script);
                        f.close();
                        ::chmod(QFile::encodeName(stubPath).constData(), 0755);
                    }
                }
                {
                    QFile f(actionsDir + QStringLiteral("/verify-capture.toml"));
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(
                            "id = \"verify-capture\"\n"
                            "label = \"Capture to Vault\"\n"
                            "scopes = [\"page\", \"link\"]\n"
                            "command = [\"ravel-verify-action\", \"--title\", \"{title}\", \"--url\", \"{target_url}\"]\n"
                            "stdin_json = true\n"
                            "enabled = true\n");
                        f.close();
                    }
                }

                actionsMgr->setActionsDirForTesting(actionsDir, false);
                actionsMgr->setSearchPathsForTesting({ binDir });
                config->setActionsEnabled(true);

                QString copiedClipboard;
                actionsMgr->setClipboardHookForTesting([&](QString const& text) {
                    copiedClipboard = text;
                    return true;
                });

                QString const rawTitle = QStringLiteral("Ravel Guide $(touch %1)").arg(pwnMarker);
                QByteArray const pageHtml = QStringLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>%1</title>"
                    "<link rel=\"canonical\" href=\"/canonical/ravel-guide\">"
                    "<meta property=\"og:title\" content=\"Ravel Embedded Guide\">"
                    "<meta property=\"og:description\" content=\"Structured metadata for Send-To-Anything actions.\">"
                    "<meta property=\"og:image\" content=\"/assets/poster.jpg\">"
                    "<meta property=\"og:type\" content=\"article\">"
                    "<meta property=\"og:site_name\" content=\"Ravel Docs\">"
                    "<meta property=\"og:url\" content=\"javascript:alert(1)\">"
                    "<meta name=\"twitter:card\" content=\"summary_large_image\">"
                    "<meta name=\"twitter:image\" content=\"file:///etc/passwd\">"
                    "<script type=\"application/ld+json\">{malformed json-ld!!!</script>"
                    "<script type=\"application/ld+json\">{\"@context\":\"https://schema.org\",\"@type\":\"Movie\",\"name\":\"Dune: Part Two\",\"image\":\"/posters/dune.jpg\",\"director\":{\"@type\":\"Person\",\"name\":\"Denis Villeneuve\"}}</script>"
                    "<script type=\"application/ld+json\">{\"@context\":\"https://schema.org\",\"@type\":\"Restaurant\",\"name\":\"Noma\",\"servesCuisine\":\"Nordic\",\"image\":\"javascript:alert(2)\"}</script>"
                    "<script type=\"application/ld+json\">{\"@context\":\"https://schema.org\",\"@type\":\"Product\",\"name\":\"Mechanical Keyboard\",\"offers\":{\"@type\":\"Offer\",\"price\":\"199.00\",\"priceCurrency\":\"USD\"}}</script>"
                    "<style>html,body{margin:0;padding:16px;background:#111827;color:#f8fafc;font:500 18px sans-serif}"
                    "#hero-link{display:inline-block;padding:24px 36px;background:#2563eb;color:#fff;text-decoration:none;border-radius:8px}</style>"
                    "</head><body>"
                    "<article>"
                    "<h1>Ravel Context Actions</h1>"
                    "<p>Composed for Linux with declarative right-click actions.</p>"
                    "<p><a id=\"hero-link\" href=\"/context-linked\">Open Linked Guide</a></p>"
                    "<img id=\"hero-img\" width=\"64\" height=\"64\" src=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=\">"
                    "</article></body></html>")
                                                .arg(rawTitle)
                                                .toUtf8();

                // Hostile page fixture for Step 5: huge (>64 KiB) JSON-LD + malformed JSON-LD + unsafe og:image/og:url
                QJsonArray hostileReviews;
                for (int i = 0; i < 100; ++i) {
                    hostileReviews.append(QJsonObject {
                        { QStringLiteral("@type"), QStringLiteral("Review") },
                        { QStringLiteral("reviewBody"), QString(750, QLatin1Char('H')) },
                    });
                }
                QJsonObject hostileProduct {
                    { QStringLiteral("@context"), QStringLiteral("https://schema.org") },
                    { QStringLiteral("@type"), QStringLiteral("Product") },
                    { QStringLiteral("name"), QStringLiteral("Hostile Bounded Gadget") },
                    { QStringLiteral("description"), QString(12000, QLatin1Char('Z')) },
                    { QStringLiteral("review"), hostileReviews },
                };
                QByteArray const hostileLdBytes = QJsonDocument(hostileProduct).toJson(QJsonDocument::Compact);
                QByteArray const hostileHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Hostile Embedded Page</title>"
                    "<meta property=\"og:title\" content=\"Hostile Bound Page\">"
                    "<meta property=\"og:image\" content=\"javascript:alert(1)\">"
                    "<meta property=\"og:url\" content=\"file:///etc/shadow\">"
                    "<script type=\"application/ld+json\">{broken json-ld</script>"
                    "<script type=\"application/ld+json\">")
                    + hostileLdBytes
                    + QByteArrayLiteral(
                        "</script></head><body><article><h1>Hostile Bound Page</h1><p>Bounded embedded metadata test.</p></article></body></html>");

                verifyPeekHttpServer.setContextActionsHtml(pageHtml);
                verifyPeekHttpServer.setContextActionsHostileHtml(hostileHtml);
                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-context-actions FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const pageUrl = QStringLiteral("http://127.0.0.1:%1/context-actions").arg(verifyPeekHttpServer.port());
                QString const linkedUrl = QStringLiteral("http://127.0.0.1:%1/context-linked").arg(verifyPeekHttpServer.port());

                int const srcTab = tabMgr->createTab(pageUrl, true, -1, true);
                waitUntil([&]() { return tabMgr->activeWebView() != nullptr && tabMgr->activeTabId() == srcTab; }, 3000);
                auto* webView = tabMgr->activeWebView();

                QObject verifyConnGuard;
                bool loadedPage = false;
                if (webView) {
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &verifyConnGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/context-actions")))
                            loadedPage = true;
                    });
                    waitUntil([&]() { return loadedPage && webView->title().contains(QStringLiteral("Ravel Guide")); }, 8000);
                }

                // Step 1: Real Ladybird right-click + programmatic link/page context menu -> PopoverCard opens with standard + custom items
                bool sawRealRightClick = false;
                if (webView) {
                    QObject::connect(webView, &Ravel::RavelWebViewItem::contextMenuRequested, &verifyConnGuard, [&](QVariantMap const&) {
                        sawRealRightClick = true;
                    });
                    webView->sendSyntheticClickForTesting(40.0, 40.0, Qt::RightButton);
                    waitUntil([&]() { return sawRealRightClick && webContextMenu->property("visible").toBool(); }, 3000);
                    QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    QVariantMap linkCtx;
                    linkCtx.insert(QStringLiteral("x"), 90.0);
                    linkCtx.insert(QStringLiteral("y"), 140.0);
                    linkCtx.insert(QStringLiteral("tabId"), srcTab);
                    linkCtx.insert(QStringLiteral("kind"), QStringLiteral("link"));
                    linkCtx.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("link"), QStringLiteral("page") }));
                    linkCtx.insert(QStringLiteral("pageUrl"), pageUrl);
                    linkCtx.insert(QStringLiteral("pageTitle"), webView->title());
                    linkCtx.insert(QStringLiteral("linkUrl"), linkedUrl);
                    linkCtx.insert(QStringLiteral("linkText"), QStringLiteral("Open Linked Guide"));
                    linkCtx.insert(QStringLiteral("canGoBack"), false);
                    linkCtx.insert(QStringLiteral("canGoForward"), false);
                    webView->triggerContextMenuForTesting(linkCtx);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                }

                QVariantList const items = webContextMenu->property("menuItems").toList();
                QStringList itemIds;
                for (QVariant const& it : items) {
                    QString const id = it.toMap().value(QStringLiteral("id")).toString();
                    if (!id.isEmpty())
                        itemIds.append(id);
                }
                bool const step1Ok = loadedPage
                    && sawRealRightClick
                    && webContextMenu->property("visible").toBool()
                    && itemIds.contains(QStringLiteral("web:open-link-new-tab"))
                    && itemIds.contains(QStringLiteral("web:copy-link"))
                    && itemIds.contains(QStringLiteral("web:reload"))
                    && itemIds.contains(QStringLiteral("web:open-fallback"))
                    && itemIds.contains(QStringLiteral("action:builtin:copy-markdown-link"))
                    && itemIds.contains(QStringLiteral("action:verify-capture"));
                reportStep(
                    QStringLiteral("1.real-page-and-context-menu"),
                    step1Ok,
                    QStringLiteral("loaded=%1 realRightClick=%2 popupVisible=%3 itemCount=%4")
                        .arg(loadedPage ? "true" : "false")
                        .arg(sawRealRightClick ? "true" : "false")
                        .arg(webContextMenu->property("visible").toBool() ? "true" : "false")
                        .arg(itemIds.size()));

                // Step 2: Execute custom Send-To-Anything action -> verify JSON stdin + page_markdown + ZERO shell injection
                bool customSucceeded = false;
                QObject::connect(actionsMgr, &Ravel::ContextActionsManager::actionSucceeded, &verifyConnGuard,
                    [&](QString const& id, QString const&, QString const&) {
                        if (id == QStringLiteral("verify-capture"))
                            customSucceeded = true;
                    });
                QMetaObject::invokeMethod(
                    webCanvas,
                    "handleWebContextMenuAction",
                    Q_ARG(QVariant, QStringLiteral("action:verify-capture")));
                waitUntil([&]() { return customSucceeded; }, 5000);

                QByteArray stdinRaw;
                if (QFile f(capturedJsonPath); f.open(QIODevice::ReadOnly))
                    stdinRaw = f.readAll();
                QJsonObject const stdinObj = QJsonDocument::fromJson(stdinRaw).object();
                bool const noShellInjection = !QFileInfo::exists(pwnMarker);
                bool const jsonValid = stdinObj.value(QStringLiteral("url")).toString() == pageUrl
                    && stdinObj.value(QStringLiteral("title")).toString() == rawTitle
                    && stdinObj.value(QStringLiteral("link_url")).toString() == linkedUrl
                    && stdinObj.value(QStringLiteral("page_markdown")).toString().contains(QStringLiteral("Ravel Context Actions"))
                    && stdinObj.value(QStringLiteral("page_markdown")).toString().contains(QStringLiteral("Composed for Linux"))
                    && !stdinObj.value(QStringLiteral("space")).toString().isEmpty();
                reportStep(
                    QStringLiteral("2.custom-action-json-and-no-shell-injection"),
                    customSucceeded && jsonValid && noShellInjection,
                    QStringLiteral("succeeded=%1 jsonValid=%2 noShellPwn=%3 mdLen=%4")
                        .arg(customSucceeded ? "true" : "false")
                        .arg(jsonValid ? "true" : "false")
                        .arg(noShellInjection ? "true" : "false")
                        .arg(stdinObj.value(QStringLiteral("page_markdown")).toString().size()));

                // Step 3: Trigger Open Link in New Tab -> creates background tab cleanly
                int const tabsBefore = tabMgr->rowCount();
                QMetaObject::invokeMethod(
                    webCanvas,
                    "handleWebContextMenuAction",
                    Q_ARG(QVariant, QStringLiteral("web:open-link-new-tab")));
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                bool foundLinkedTab = false;
                for (int i = 0; i < tabMgr->rowCount(); ++i) {
                    if (auto const* t = tabMgr->tabAt(i); t && t->url == linkedUrl && t->id != srcTab) {
                        foundLinkedTab = true;
                        break;
                    }
                }
                bool const step3Ok = (tabMgr->rowCount() == tabsBefore + 1)
                    && (tabMgr->activeTabId() == srcTab)
                    && foundLinkedTab;
                reportStep(
                    QStringLiteral("3.open-link-new-tab"),
                    step3Ok,
                    QStringLiteral("tabsBefore=%1 tabsAfter=%2 activeKept=%3 foundLinked=%4")
                        .arg(tabsBefore)
                        .arg(tabMgr->rowCount())
                        .arg(tabMgr->activeTabId() == srcTab ? "true" : "false")
                        .arg(foundLinkedTab ? "true" : "false"));

                // Step 4: Trigger Copy Markdown Link -> formats [Title](URL) cleanly
                copiedClipboard.clear();
                QMetaObject::invokeMethod(
                    webCanvas,
                    "handleWebContextMenuAction",
                    Q_ARG(QVariant, QStringLiteral("action:builtin:copy-markdown-link")));
                waitUntil([&]() { return !copiedClipboard.isEmpty(); }, 2000);
                QString const expectedMd = QStringLiteral("[Open Linked Guide](%1)").arg(linkedUrl);
                bool const step4Ok = (copiedClipboard == expectedMd)
                    && (actionToast->property("message").toString() == QStringLiteral("Copied Markdown link"));
                reportStep(
                    QStringLiteral("4.copy-markdown-link"),
                    step4Ok,
                    QStringLiteral("copied=%1 toast=%2")
                        .arg(copiedClipboard)
                        .arg(actionToast->property("message").toString()));

                // Step 5: Verify RAV-38 embedded metadata extraction (OG, canonical, Movie/Restaurant/Product JSON-LD,
                // unsafe URL stripping, huge >64 KiB JSON-LD <= 32 KiB bounding, >256 KiB page_markdown progressive
                // truncation preserving embedded, and zero embedded extraction when includeEmbedded=false)
                QString const expectedCanon = QStringLiteral("http://127.0.0.1:%1/canonical/ravel-guide").arg(verifyPeekHttpServer.port());
                QString const expectedPoster = QStringLiteral("http://127.0.0.1:%1/assets/poster.jpg").arg(verifyPeekHttpServer.port());
                QString const expectedMoviePoster = QStringLiteral("http://127.0.0.1:%1/posters/dune.jpg").arg(verifyPeekHttpServer.port());

                QJsonObject const emb = stdinObj.value(QStringLiteral("embedded")).toObject();
                QJsonObject const embOg = emb.value(QStringLiteral("open_graph")).toObject();
                QJsonObject const embMeta = emb.value(QStringLiteral("meta")).toObject();
                QJsonArray const embLd = emb.value(QStringLiteral("json_ld")).toArray();

                bool const ogCanonOk = emb.value(QStringLiteral("canonical")).toString() == expectedCanon
                    && embOg.value(QStringLiteral("og:title")).toString() == QStringLiteral("Ravel Embedded Guide")
                    && embOg.value(QStringLiteral("og:description")).toString() == QStringLiteral("Structured metadata for Send-To-Anything actions.")
                    && embOg.value(QStringLiteral("og:image")).toString() == expectedPoster
                    && embOg.value(QStringLiteral("og:type")).toString() == QStringLiteral("article")
                    && embOg.value(QStringLiteral("og:site_name")).toString() == QStringLiteral("Ravel Docs")
                    && !embOg.contains(QStringLiteral("og:url"))
                    && embMeta.value(QStringLiteral("twitter:card")).toString() == QStringLiteral("summary_large_image")
                    && !embMeta.contains(QStringLiteral("twitter:image"));

                bool ldTypesOk = (embLd.size() == 3);
                if (ldTypesOk) {
                    QJsonObject const m0 = embLd.at(0).toObject();
                    QJsonObject const r1 = embLd.at(1).toObject();
                    QJsonObject const p2 = embLd.at(2).toObject();
                    ldTypesOk = m0.value(QStringLiteral("@type")).toString() == QStringLiteral("Movie")
                        && m0.value(QStringLiteral("name")).toString() == QStringLiteral("Dune: Part Two")
                        && m0.value(QStringLiteral("image")).toString() == expectedMoviePoster
                        && r1.value(QStringLiteral("@type")).toString() == QStringLiteral("Restaurant")
                        && r1.value(QStringLiteral("name")).toString() == QStringLiteral("Noma")
                        && !r1.contains(QStringLiteral("image"))
                        && p2.value(QStringLiteral("@type")).toString() == QStringLiteral("Product")
                        && p2.value(QStringLiteral("offers")).toObject().value(QStringLiteral("price")).toString() == QStringLiteral("199.00");
                }

                // Verify includeEmbedded=false skips embedded extraction completely (zero extra JS work on plain/clipboard actions)
                bool noEmbExtractedDone = false;
                QVariantMap noEmbExtracted;
                if (webView) {
                    webView->extractReadabilityPayload(
                        [&](QVariantMap data) {
                            noEmbExtracted = std::move(data);
                            noEmbExtractedDone = true;
                        },
                        -1,
                        -1,
                        500,
                        /*includeEmbedded=*/false);
                    waitUntil([&]() { return noEmbExtractedDone; }, 2000);
                }
                bool const skippedWhenNotNeeded = noEmbExtractedDone && !noEmbExtracted.contains(QStringLiteral("embedded"));

                // Load hostile >64 KiB JSON-LD page in real Ladybird tab and verify <= 32 KiB bounding + >256 KiB truncation order
                QString const hostileUrl = QStringLiteral("http://127.0.0.1:%1/context-actions-hostile").arg(verifyPeekHttpServer.port());
                int const hostileTab = tabMgr->createTab(hostileUrl, true, -1, true);
                waitUntil([&]() { return tabMgr->activeWebView() != nullptr && tabMgr->activeTabId() == hostileTab; }, 3000);
                auto* hostileView = tabMgr->activeWebView();
                bool hostileLoaded = false;
                if (hostileView) {
                    QObject::connect(hostileView, &Ravel::RavelWebViewItem::loadFinished, &verifyConnGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/context-actions-hostile")))
                            hostileLoaded = true;
                    });
                    waitUntil([&]() { return hostileLoaded && hostileView->title() == QStringLiteral("Hostile Embedded Page"); }, 8000);
                }

                bool hostileExtractDone = false;
                QVariantMap hostileExtracted;
                if (hostileView && hostileLoaded) {
                    hostileView->extractReadabilityPayload(
                        [&](QVariantMap data) {
                            hostileExtracted = std::move(data);
                            hostileExtractDone = true;
                        },
                        -1,
                        -1,
                        800,
                        /*includeEmbedded=*/true);
                    waitUntil([&]() { return hostileExtractDone; }, 3000);
                }
                QJsonObject const hostileEmb = QJsonValue::fromVariant(hostileExtracted.value(QStringLiteral("embedded"))).toObject();
                qsizetype const hostileEmbBytes = QJsonDocument(hostileEmb).toJson(QJsonDocument::Compact).size();
                QJsonObject const hostileOg = hostileEmb.value(QStringLiteral("open_graph")).toObject();
                QJsonArray const hostileLd = hostileEmb.value(QStringLiteral("json_ld")).toArray();
                bool const hostileBoundedOk = hostileExtractDone
                    && !hostileEmb.isEmpty()
                    && hostileEmbBytes <= Ravel::EmbeddedMetadata::kMaxEmbeddedBytes
                    && hostileOg.value(QStringLiteral("og:title")).toString() == QStringLiteral("Hostile Bound Page")
                    && !hostileOg.contains(QStringLiteral("og:image"))
                    && !hostileOg.contains(QStringLiteral("og:url"))
                    && !hostileLd.isEmpty()
                    && hostileLd.first().toObject().value(QStringLiteral("@type")).toString() == QStringLiteral("Product");

                // Progressive truncation with huge >256 KiB page_markdown: embedded survives intact while page_markdown shrinks
                Ravel::ContextActionPayload truncPayload;
                truncPayload.url = pageUrl;
                truncPayload.title = QStringLiteral("Huge Markdown Page");
                truncPayload.pageMarkdown = QString(300 * 1024, QLatin1Char('A'));
                truncPayload.embedded = emb;
                QByteArray const truncJson = Ravel::ContextActionParser::buildJsonPayload(
                    truncPayload, Ravel::ContextActionParser::kMaxStdinJsonBytes);
                QJsonObject const truncObj = QJsonDocument::fromJson(truncJson).object();
                bool const progressiveTruncOk = !truncJson.isEmpty()
                    && truncJson.size() <= Ravel::ContextActionParser::kMaxStdinJsonBytes
                    && truncObj.value(QStringLiteral("embedded")).toObject() == emb
                    && truncObj.value(QStringLiteral("page_markdown")).toString().size() < 260 * 1024;

                bool const step5EmbeddedOk = ogCanonOk && ldTypesOk && skippedWhenNotNeeded && hostileBoundedOk && progressiveTruncOk;
                reportStep(
                    QStringLiteral("5.embedded-metadata-and-bounds"),
                    step5EmbeddedOk,
                    QStringLiteral("ogCanon=%1 ldTypes=%2 skipWhenOff=%3 hostileBounded=%4(%5B) progTrunc=%6")
                        .arg(ogCanonOk ? QStringLiteral("true") : QStringLiteral("false"),
                             ldTypesOk ? QStringLiteral("true") : QStringLiteral("false"),
                             skippedWhenNotNeeded ? QStringLiteral("true") : QStringLiteral("false"),
                             hostileBoundedOk ? QStringLiteral("true") : QStringLiteral("false"),
                             QString::number(hostileEmbBytes),
                             progressiveTruncOk ? QStringLiteral("true") : QStringLiteral("false")));

                // Step 6: Zero QML warnings & zero touches to live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel
                QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                actionsMgr->clearTestingOverrides();
                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                bool runtimeUntouched = true;
                if (!realUserRavelRuntimeDir.isEmpty()) {
                    QFileInfo const rtAfter(realUserRavelRuntimeDir);
                    runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                        && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                }
                bool const step6Ok = qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                reportStep(
                    QStringLiteral("6.warnings-and-isolation"),
                    step6Ok,
                    QStringLiteral("qmlWarnings=%1 configUntouched=%2 runtimeUntouched=%3")
                        .arg(QString::number(qmlWarnings.size()),
                             cfgUntouched ? QStringLiteral("true") : QStringLiteral("false"),
                             runtimeUntouched ? QStringLiteral("true") : QStringLiteral("false")));

                if (ctxFailures > 0) {
                    std::cerr << "ravel-shell: verify-context-actions FAILED (" << ctxFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-context-actions OK (6/6 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        if (verifyAutofill && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(120, &app, [&, rootObj = engine.rootObjects().first()]() {
                int afFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-autofill [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL") << " (" << detail.toStdString() << ")\n"
                              << std::flush;
                    if (!ok)
                        ++afFailures;
                };

                auto waitUntil = [](std::function<bool()> const& pred, int timeoutMs) -> bool {
                    QElapsedTimer deadline;
                    deadline.start();
                    while (deadline.elapsed() < timeoutMs) {
                        if (pred())
                            return true;
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                    return pred();
                };

                // Capture Qt log messages during --verify-autofill to prove zero secret logging.
                static QMutex s_logMutex;
                static QStringList s_capturedLogs;
                {
                    QMutexLocker lock(&s_logMutex);
                    s_capturedLogs.clear();
                }
                QtMessageHandler prevHandler = qInstallMessageHandler([](QtMsgType, QMessageLogContext const&, QString const& msg) {
                    QMutexLocker lock(&s_logMutex);
                    s_capturedLogs.append(msg);
                });
                auto restoreMsgHandler = [&]() {
                    if (prevHandler)
                        qInstallMessageHandler(prevHandler);
                    else
                        qInstallMessageHandler(nullptr);
                };

                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootObj->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* autofillPopup = rootObj->findChild<QObject*>(QStringLiteral("autofillPopup"));
                auto* actionToast = rootObj->findChild<QObject*>(QStringLiteral("actionToastBanner"));
                auto* credMgr = Ravel::CredentialManager::instance();

                if (!tabMgr || !webCanvas || !autofillPopup || !actionToast || !verifyConfigSandboxDir || !verifyConfigSandboxDir->isValid()) {
                    restoreMsgHandler();
                    std::cerr << "ravel-shell: verify-autofill FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // Isolated mock credential provider (never touches real 1Password or Linux keyrings)
                QString const testUser = QStringLiteral("alice+verify@example.com");
                QString const testPass = QStringLiteral("S3cr3t\"'\\$;");
                QString const testTotp = QStringLiteral("482916");
                QString const testUser2 = QStringLiteral("bob+verify@example.com");
                QString const testPass2 = QStringLiteral("S3cr3tTwo!99");

                struct VerifyAutofillBackend final : Ravel::CredentialBackendInterface {
                    QString user;
                    QString pass;
                    QString totp;
                    QString user2;
                    QString pass2;
                    std::atomic<bool> failList { false };
                    std::atomic<bool> includeSecond { false };
                    std::atomic<bool> includeSecondMatching { false };
                    std::atomic<bool> entryHasTotp { true };
                    QString listErr { QStringLiteral("Unlock 1Password to continue") };
                    QString providerId() const override { return QStringLiteral("1password"); }
                    QString providerName() const override { return QStringLiteral("1Password"); }
                    bool listEntries(QVector<Ravel::CredentialEntry>& out, QString& err) override
                    {
                        if (failList.load()) {
                            err = listErr;
                            out.clear();
                            return false;
                        }
                        Ravel::CredentialEntry e;
                        e.providerId = QStringLiteral("1password");
                        e.providerName = QStringLiteral("1Password");
                        e.itemId = QStringLiteral("verify-login-1");
                        e.title = QStringLiteral("Local Dev Account");
                        e.username = user;
                        e.hosts = { QStringLiteral("127.0.0.1") };
                        e.hasTotp = entryHasTotp.load();
                        out = { e };
                        if (includeSecondMatching.load()) {
                            Ravel::CredentialEntry em;
                            em.providerId = QStringLiteral("1password");
                            em.providerName = QStringLiteral("1Password");
                            em.itemId = QStringLiteral("verify-login-2");
                            em.title = QStringLiteral("Local Dev Secondary");
                            em.username = user2;
                            em.hosts = { QStringLiteral("127.0.0.1") };
                            em.hasTotp = false;
                            out.append(em);
                        }
                        if (includeSecond.load()) {
                            Ravel::CredentialEntry e2;
                            e2.providerId = QStringLiteral("1password");
                            e2.providerName = QStringLiteral("1Password");
                            e2.itemId = QStringLiteral("5yjea5vqq5h6tp0rgkm3wzr74a");
                            e2.title = QStringLiteral("Secondary Account");
                            e2.username = QStringLiteral("bob@example.com");
                            e2.hosts = { QStringLiteral("obsidian.md") };
                            out.append(e2);
                        }
                        return true;
                    }
                    bool fetchSecret(QString const& itemId, bool totpOnly, Ravel::CredentialSecret& out, QString& err) override
                    {
                        if (itemId == QStringLiteral("verify-login-2")) {
                            if (totpOnly) {
                                err = QStringLiteral("No TOTP");
                                return false;
                            }
                            out.username = user2;
                            out.password = pass2;
                            return true;
                        }
                        if (itemId != QStringLiteral("verify-login-1")) {
                            err = QStringLiteral("Not found");
                            return false;
                        }
                        if (totpOnly) {
                            if (!entryHasTotp.load()) {
                                err = QStringLiteral("No TOTP");
                                return false;
                            }
                            out.totp = totp;
                            return true;
                        }
                        out.username = user;
                        out.password = pass;
                        if (entryHasTotp.load())
                            out.totp = totp;
                        return true;
                    }
                };

                auto mockBackend = std::make_shared<VerifyAutofillBackend>();
                mockBackend->user = testUser;
                mockBackend->pass = testPass;
                mockBackend->totp = testTotp;
                mockBackend->user2 = testUser2;
                mockBackend->pass2 = testPass2;
                credMgr->setTestProviderForTesting(mockBackend);
                config->setCredentialsEnabled(true);
                config->setCredentialsInlinePopup(true);
                config->setCredentialsFillTotp(true);
                config->setCredentialsProvider(QStringLiteral("auto"));
                config->flushPendingWrites();

                QByteArray const loginHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Ravel Autofill Login</title>"
                    "<style>html,body{margin:0;padding:24px;background:#0f172a;color:#f8fafc;font:500 15px sans-serif}"
                    "input{display:block;width:280px;height:34px;margin:10px 0;padding:6px 10px}</style>"
                    "</head><body><form id=\"login-form\">"
                    "<input id=\"user\" name=\"username\" type=\"email\" autocomplete=\"username\" value=\"\">"
                    "<input id=\"pass\" name=\"password\" type=\"password\" autocomplete=\"current-password\" value=\"\">"
                    "<input id=\"otp\" name=\"totp\" type=\"text\" autocomplete=\"one-time-code\" inputmode=\"numeric\" maxlength=\"6\" value=\"\">"
                    "</form><script>"
                    "window.__ev = { uIn: 0, uCh: 0, pIn: 0, pCh: 0, oIn: 0, oCh: 0 };"
                    "const hook = (id, inK, chK) => {"
                    "  const el = document.getElementById(id);"
                    "  el.addEventListener('input', () => { window.__ev[inK] += 1; });"
                    "  el.addEventListener('change', () => { window.__ev[chK] += 1; });"
                    "};"
                    "hook('user', 'uIn', 'uCh'); hook('pass', 'pIn', 'pCh'); hook('otp', 'oIn', 'oCh');"
                    "</script></body></html>");

                QByteArray const spaHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Ravel SPA Login</title>"
                    "<style>html,body{margin:0;padding:24px;background:#0f172a;color:#f8fafc;font:500 15px sans-serif}"
                    "input{display:block;width:280px;height:34px;margin:10px 0;padding:6px 10px}</style>"
                    "</head><body>"
                    "<header><input id=\"nav-search\" type=\"text\" placeholder=\"Search docs...\"></header>"
                    "<div id=\"step1\"><input id=\"spa-email\" type=\"email\" placeholder=\"Email\" value=\"\"></div>"
                    "<div id=\"step2\" style=\"display:none\">"
                    "<label for=\"spa-u\">Email</label><input id=\"spa-u\" type=\"text\" value=\"\">"
                    "<label for=\"spa-p\">Password</label><input id=\"spa-p\" type=\"password\" value=\"\">"
                    "</div>"
                    "<div id=\"shadow-host\" style=\"display:none\"></div>"
                    "<script>"
                    "window.showStep2 = () => {"
                    "  document.getElementById('step1').style.display = 'none';"
                    "  document.getElementById('step2').style.display = 'block';"
                    "};"
                    "window.showShadowStep = () => {"
                    "  document.getElementById('step1').style.display = 'none';"
                    "  document.getElementById('step2').style.display = 'none';"
                    "  const host = document.getElementById('shadow-host');"
                    "  host.style.display = 'block';"
                    "  if (!host.shadowRoot) {"
                    "    const sr = host.attachShadow({ mode: 'open' });"
                    "    sr.innerHTML = '<style>input{display:block;width:280px;height:34px;margin:10px 0}</style>"
                    "<input id=\"sh-u\" type=\"email\" placeholder=\"Email\">"
                    "<input id=\"sh-p\" type=\"password\" placeholder=\"Password\">';"
                    "  }"
                    "  host.shadowRoot.getElementById('sh-u').focus();"
                    "};"
                    "</script></body></html>");

                QByteArray const otherHtml = QByteArrayLiteral(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Other Origin Page</title>"
                    "<style>html,body{margin:0;padding:24px;background:#1e1b4b;color:#f8fafc}"
                    "input{display:block;width:280px;height:34px;margin:10px 0}</style>"
                    "</head><body><form>"
                    "<input id=\"other-user\" name=\"username\" type=\"email\" autocomplete=\"username\" value=\"\">"
                    "<input id=\"other-pass\" name=\"password\" type=\"password\" autocomplete=\"current-password\" value=\"\">"
                    "</form></body></html>");

                verifyPeekHttpServer.setAutofillLoginHtml(loginHtml);
                verifyPeekHttpServer.setAutofillSpaHtml(spaHtml);
                verifyLifecycleServerB.setAutofillOtherHtml(otherHtml);
                if (!verifyPeekHttpServer.start() || !verifyLifecycleServerB.start()) {
                    restoreMsgHandler();
                    std::cerr << "ravel-shell: verify-autofill FAILED: could not start local HTTP servers\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const loginUrl = QStringLiteral("http://127.0.0.1:%1/autofill-login").arg(verifyPeekHttpServer.port());
                QString const spaUrl = QStringLiteral("http://127.0.0.1:%1/autofill-spa").arg(verifyPeekHttpServer.port());
                QString const loginOrigin = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const otherUrl = QStringLiteral("http://127.0.0.1:%1/autofill-other").arg(verifyLifecycleServerB.port());

                int const tabId = tabMgr->createTab(loginUrl, true, -1, true);
                waitUntil([&]() { return tabMgr->activeWebView() != nullptr && tabMgr->activeTabId() == tabId; }, 3000);
                auto* webView = tabMgr->activeWebView();

                QObject connGuard;
                bool loadedLogin = false;
                if (webView) {
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/autofill-login")))
                            loadedLogin = true;
                    });
                    waitUntil([&]() { return loadedLogin && webView->title().contains(QStringLiteral("Ravel Autofill Login")); }, 8000);
                }

                auto evalJson = [&](QString const& js) -> QJsonObject {
                    if (!webView)
                        return {};
                    bool done = false;
                    QString raw;
                    webView->evaluateJavaScript(js, [&](QString const& r) {
                        raw = r;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 2000);
                    return QJsonDocument::fromJson(raw.toUtf8()).object();
                };

                // Step 1: Focus login field -> probe detects eligible field, opens AutofillPopup with overlayCovered=true
                bool popupOpened = false;
                bool overlayCoveredOnOpen = false;
                int popupEntryCount = 0;
                if (webView && loadedLogin) {
                    webView->setUsesWaylandSubsurfaceForTesting(true);
                    webView->runJavaScript(QStringLiteral("document.getElementById('user').focus();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    webView->probeAutofillField(true);
                    popupOpened = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 3000);
                    overlayCoveredOnOpen = webView->overlayCovered();
                    popupEntryCount = autofillPopup->property("entryCount").toInt();
                }
                reportStep(
                    QStringLiteral("1.field-detection-and-popup"),
                    loadedLogin && popupOpened && overlayCoveredOnOpen && popupEntryCount == 1,
                    QStringLiteral("loaded=%1 popupOpen=%2 overlayCovered=%3 entries=%4")
                        .arg(loadedLogin ? "true" : "false")
                        .arg(popupOpened ? "true" : "false")
                        .arg(overlayCoveredOnOpen ? "true" : "false")
                        .arg(popupEntryCount));

                // Step 2: Explicit selection fills username + password (with special chars "'\$;) & fires input+change events
                bool loginFilledSignal = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &connGuard,
                    [&](int tid, QString const&, bool totpOnly) {
                        if (tid == tabId && !totpOnly)
                            loginFilledSignal = true;
                    });
                if (popupOpened) {
                    QVariant res;
                    QMetaObject::invokeMethod(autofillPopup, "activateEntry", Q_RETURN_ARG(QVariant, res),
                        Q_ARG(QVariant, 0), Q_ARG(QVariant, false));
                    waitUntil([&]() { return loginFilledSignal; }, 3000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                }
                QJsonObject const afterLogin = evalJson(QStringLiteral(
                    "JSON.stringify({"
                    "u: document.getElementById('user').value,"
                    "p: document.getElementById('pass').value,"
                    "ev: window.__ev"
                    "})"));
                QJsonObject const evObj = afterLogin.value(QStringLiteral("ev")).toObject();
                QString const toastAfterLogin = actionToast->property("message").toString();
                bool const loginValuesExact = afterLogin.value(QStringLiteral("u")).toString() == testUser
                    && afterLogin.value(QStringLiteral("p")).toString() == testPass;
                bool const loginEventsFired = evObj.value(QStringLiteral("uIn")).toInt() >= 1
                    && evObj.value(QStringLiteral("uCh")).toInt() >= 1
                    && evObj.value(QStringLiteral("pIn")).toInt() >= 1
                    && evObj.value(QStringLiteral("pCh")).toInt() >= 1;
                bool const toastClean = toastAfterLogin == QStringLiteral("Filled login for 127.0.0.1")
                    && !toastAfterLogin.contains(testUser)
                    && !toastAfterLogin.contains(testPass);
                reportStep(
                    QStringLiteral("2.explicit-login-fill-and-events"),
                    loginFilledSignal && loginValuesExact && loginEventsFired && toastClean,
                    QStringLiteral("signal=%1 exact=%2 events=%3 toast=%4")
                        .arg(loginFilledSignal ? "true" : "false")
                        .arg(loginValuesExact ? "true" : "false")
                        .arg(loginEventsFired ? "true" : "false")
                        .arg(toastAfterLogin));

                // Step 3: Explicit TOTP fill populates OTP input and fires input+change events
                bool totpFilledSignal = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &connGuard,
                    [&](int tid, QString const&, bool totpOnly) {
                        if (tid == tabId && totpOnly)
                            totpFilledSignal = true;
                    });
                credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), true);
                waitUntil([&]() { return totpFilledSignal; }, 3000);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                QJsonObject const afterTotp = evalJson(QStringLiteral(
                    "JSON.stringify({ o: document.getElementById('otp').value, oIn: window.__ev.oIn, oCh: window.__ev.oCh })"));
                QString const toastAfterTotp = actionToast->property("message").toString();
                bool const totpOk = totpFilledSignal
                    && afterTotp.value(QStringLiteral("o")).toString() == testTotp
                    && afterTotp.value(QStringLiteral("oIn")).toInt() >= 1
                    && afterTotp.value(QStringLiteral("oCh")).toInt() >= 1
                    && toastAfterTotp == QStringLiteral("Filled one-time code for 127.0.0.1")
                    && !toastAfterTotp.contains(testTotp);
                reportStep(
                    QStringLiteral("3.totp-fill"),
                    totpOk,
                    QStringLiteral("signal=%1 otpMatch=%2 toast=%3")
                        .arg(totpFilledSignal ? "true" : "false")
                        .arg(afterTotp.value(QStringLiteral("o")).toString() == testTotp ? "true" : "false")
                        .arg(toastAfterTotp));

                // Step 4: Ctrl+Shift+\ / Ctrl+Shift+| shortcut delivery while WebView focused + Right-click "Fill Password…"
                bool directBarIgnored = false;
                bool directBackslashIgnored = false;
                bool directCtrlBarIgnored = false;
                bool keyBarOpenedPopup = false;
                bool keyBackslashOpenedPopup = false;
                bool ctxMenuVisibleOnEligible = false;
                bool ctxMenuHiddenWhenDisabledOrIneligible = false;
                bool ctxMenuTriggeredPopup = false;
                auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                if (webView && loadedLogin && quickWin) {
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    quickWin->requestActivate();
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // Direct QKeyEvent checks: RavelWebViewItem must ignore all autofill shortcut variants
                    QKeyEvent directBar(QEvent::KeyPress, Qt::Key_Bar, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("|"));
                    QCoreApplication::sendEvent(webView, &directBar);
                    directBarIgnored = !directBar.isAccepted();

                    QKeyEvent directBackslash(QEvent::KeyPress, Qt::Key_Backslash, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\\"));
                    QCoreApplication::sendEvent(webView, &directBackslash);
                    directBackslashIgnored = !directBackslash.isAccepted();

                    QKeyEvent directCtrlBar(QEvent::KeyPress, Qt::Key_Bar, Qt::ControlModifier, QStringLiteral("|"));
                    QCoreApplication::sendEvent(webView, &directCtrlBar);
                    directCtrlBarIgnored = !directCtrlBar.isAccepted();

                    // Real Shortcut activation via QQuickWindow while RavelWebViewItem has active focus
                    auto sendWindowShortcut = [&](Qt::Key key, Qt::KeyboardModifiers mods, QString const& text) {
                        QKeyEvent kp(QEvent::KeyPress, key, mods, text);
                        QKeyEvent kr(QEvent::KeyRelease, key, mods, text);
                        QCoreApplication::sendEvent(quickWin, &kp);
                        QCoreApplication::sendEvent(quickWin, &kr);
                    };

                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    sendWindowShortcut(Qt::Key_Bar, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("|"));
                    keyBarOpenedPopup = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 2000);

                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    sendWindowShortcut(Qt::Key_Backslash, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\\"));
                    keyBackslashOpenedPopup = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 2000);

                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // Right-click "Fill Password…" menu item presence, gating, ordering, and action
                    QVariantMap editableCtx;
                    editableCtx.insert(QStringLiteral("tabId"), tabId);
                    editableCtx.insert(QStringLiteral("pageUrl"), loginUrl);
                    editableCtx.insert(QStringLiteral("isEditable"), true);
                    editableCtx.insert(QStringLiteral("hasSelection"), true);
                    editableCtx.insert(QStringLiteral("x"), 40.0);
                    editableCtx.insert(QStringLiteral("y"), 40.0);
                    QVariant itemsVar;
                    QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems", Q_RETURN_ARG(QVariant, itemsVar), Q_ARG(QVariant, editableCtx));
                    int pasteIdx = -1;
                    int fillIdx = -1;
                    bool fillIconOk = false;
                    QVariantList const itemsList = itemsVar.toList();
                    for (int i = 0; i < itemsList.size(); ++i) {
                        QVariantMap const m = itemsList.at(i).toMap();
                        QString const id = m.value(QStringLiteral("id")).toString();
                        if (id == QStringLiteral("web:paste"))
                            pasteIdx = i;
                        if (id == QStringLiteral("web:fill-password")) {
                            fillIdx = i;
                            fillIconOk = !m.value(QStringLiteral("icon")).toString().isEmpty()
                                && m.value(QStringLiteral("label")).toString().contains(QStringLiteral("Fill Password"));
                        }
                    }
                    ctxMenuVisibleOnEligible = (pasteIdx >= 0 && fillIdx > pasteIdx && fillIconOk);

                    // Must be hidden when non-editable, ineligible HTTP, or credentialsEnabled == false
                    auto hasFillItem = [&](QVariantMap const& c) -> bool {
                        QVariant iv;
                        QMetaObject::invokeMethod(webCanvas, "buildWebContextMenuItems", Q_RETURN_ARG(QVariant, iv), Q_ARG(QVariant, c));
                        for (QVariant const& v : iv.toList()) {
                            if (v.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:fill-password"))
                                return true;
                        }
                        return false;
                    };
                    QVariantMap nonEditableCtx = editableCtx;
                    nonEditableCtx.insert(QStringLiteral("isEditable"), false);
                    QVariantMap httpCtx = editableCtx;
                    httpCtx.insert(QStringLiteral("pageUrl"), QStringLiteral("http://example.com/login"));
                    bool const hiddenNonEditable = !hasFillItem(nonEditableCtx);
                    bool const hiddenHttp = !hasFillItem(httpCtx);
                    config->setCredentialsEnabled(false);
                    bool const hiddenDisabled = !hasFillItem(editableCtx);
                    config->setCredentialsEnabled(true);
                    ctxMenuHiddenWhenDisabledOrIneligible = hiddenNonEditable && hiddenHttp && hiddenDisabled;

                    // Triggering "web:fill-password" opens AutofillPopup
                    QMetaObject::invokeMethod(webCanvas, "openWebContextMenu", Q_ARG(QVariant, QVariant::fromValue<QObject*>(webView)), Q_ARG(QVariant, editableCtx));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(webCanvas, "handleWebContextMenuAction", Q_ARG(QVariant, QStringLiteral("web:fill-password")));
                    ctxMenuTriggeredPopup = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 2000);
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    if (auto* webCtxMenu = webCanvas->findChild<QObject*>(QStringLiteral("webContextMenu")))
                        QMetaObject::invokeMethod(webCtxMenu, "closeInternally");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                }
                reportStep(
                    QStringLiteral("4.shortcut-and-context-menu-autofill"),
                    directBarIgnored && directBackslashIgnored && directCtrlBarIgnored
                        && keyBarOpenedPopup && keyBackslashOpenedPopup
                        && ctxMenuVisibleOnEligible && ctxMenuHiddenWhenDisabledOrIneligible && ctxMenuTriggeredPopup,
                    QStringLiteral("ignored=(%1,%2,%3) keyBar=%4 keyBackslash=%5 menuEligible=%6 menuGated=%7 menuTrigger=%8")
                        .arg(directBarIgnored ? "1" : "0")
                        .arg(directBackslashIgnored ? "1" : "0")
                        .arg(directCtrlBarIgnored ? "1" : "0")
                        .arg(keyBarOpenedPopup ? "true" : "false")
                        .arg(keyBackslashOpenedPopup ? "true" : "false")
                        .arg(ctxMenuVisibleOnEligible ? "true" : "false")
                        .arg(ctxMenuHiddenWhenDisabledOrIneligible ? "true" : "false")
                        .arg(ctxMenuTriggeredPopup ? "true" : "false"));

                // Step 5: RAV-9 (#bug-01a27583-5617-7776-b54d-0ed30b3a4b8f):
                //   (a) Inline auto-open does NOT steal focus from RavelWebViewItem; typing "123456" auto-dismisses popup with zero lost chars.
                //   (b) OTP click with hasTotp=false (or credentialsFillTotp=false) does NOT auto-open popup; typing "654321" enters verbatim.
                //   (c) OTP click with hasTotp=true & credentialsFillTotp=true opens non-focused inline popup; clicking "Fill Code" fills TOTP.
                //   (d) Manual Ctrl+Shift+\ opens WITH keyboard focus so Down + Enter navigates and fills cleanly.
                bool inlineOpenedNoSteal = false;
                bool inlineTypedDismissedVerbatim = false;
                bool otpNoTotpSkippedAndTyped = false;
                bool otpFillTotpDisabledSkipped = false;
                bool otpWithTotpOpenedAndFilled = false;
                bool manualFocusedDownEnterOk = false;
                QString typedLoginVal;
                QString typedOtpVal;
                QString filledOtpByClickVal;
                QString manualFilledUserVal;
                if (webView && loadedLogin && quickWin) {
                    std::function<QQuickItem*(QQuickItem*, QString const&)> findQuickItem =
                        [&](QQuickItem* root, QString const& name) -> QQuickItem* {
                        if (!root)
                            return nullptr;
                        if (root->objectName() == name)
                            return root;
                        for (QQuickItem* child : root->childItems()) {
                            if (auto* hit = findQuickItem(child, name))
                                return hit;
                        }
                        return nullptr;
                    };

                    auto clickElementById = [&](QString const& elId) -> bool {
                        QJsonObject const r = evalJson(QStringLiteral(
                            "(() => { const el = document.getElementById('%1'); if (!el) return JSON.stringify({ok:false}); "
                            "const b = el.getBoundingClientRect(); "
                            "return JSON.stringify({ok:true, x: b.left + b.width * 0.5, y: b.top + b.height * 0.5}); })()")
                                .arg(elId));
                        if (!r.value(QStringLiteral("ok")).toBool(false))
                            return false;
                        QPointF const localPt(r.value(QStringLiteral("x")).toDouble(), r.value(QStringLiteral("y")).toDouble());
                        QPointF const scenePt = webView->mapToScene(localPt);
                        QPointF const globPt = quickWin->mapToGlobal(scenePt);
                        QMouseEvent press(QEvent::MouseButtonPress, scenePt, globPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent release(QEvent::MouseButtonRelease, scenePt, globPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &press);
                        QCoreApplication::sendEvent(quickWin, &release);
                        return true;
                    };

                    auto sendKeyToWin = [&](int key, Qt::KeyboardModifiers mods, QString const& text) {
                        QKeyEvent kp(QEvent::KeyPress, key, mods, text);
                        QKeyEvent kr(QEvent::KeyRelease, key, mods, text);
                        QCoreApplication::sendEvent(quickWin, &kp);
                        QCoreApplication::sendEvent(quickWin, &kr);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    };

                    auto typeDigitsToWin = [&](QString const& digits) {
                        for (QChar ch : digits) {
                            int const key = Qt::Key_0 + (ch.unicode() - u'0');
                            sendKeyToWin(key, Qt::NoModifier, QString(ch));
                        }
                    };

                    auto waitIndexIdle = [&]() {
                        credMgr->refreshIndex();
                        waitUntil([&]() { return !credMgr->indexing(); }, 2000);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    };

                    // (a) Click login input -> inline AutofillPopup opens without stealing focus -> typing "123456" auto-dismisses & enters verbatim
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    webView->setUsesWaylandSubsurfaceForTesting(true);
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('user').value='';"
                        "document.getElementById('pass').value='';"
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    quickWin->requestActivate();
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const clickedUser = clickElementById(QStringLiteral("user"));
                    bool const inlinePopupShown = clickedUser && waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 1;
                    }, 3000);
                    inlineOpenedNoSteal = inlinePopupShown
                        && !autofillPopup->property("manualFocus").toBool()
                        && !autofillPopup->property("focus").toBool()
                        && webView->hasActiveFocus()
                        && quickWin->activeFocusItem() == webView
                        && webView->overlayCovered();

                    if (inlineOpenedNoSteal) {
                        typeDigitsToWin(QStringLiteral("123456"));
                        bool const dismissed = waitUntil([&]() {
                            return !autofillPopup->property("visible").toBool();
                        }, 1500);
                        bool const valueMatched = waitUntil([&]() {
                            typedLoginVal = evalJson(QStringLiteral("JSON.stringify({v: document.getElementById('user').value})"))
                                                .value(QStringLiteral("v"))
                                                .toString();
                            return typedLoginVal == QStringLiteral("123456");
                        }, 2000);
                        inlineTypedDismissedVerbatim = dismissed
                            && !webView->overlayCovered()
                            && webView->hasActiveFocus()
                            && valueMatched;
                    }

                    // (b) Click OTP input when matching entry has hasTotp=false -> popup MUST NOT auto-open; typing "654321" enters verbatim
                    mockBackend->entryHasTotp.store(false);
                    waitIndexIdle();
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    bool const clickedOtpNoTotp = clickElementById(QStringLiteral("otp"));
                    bool otpFocused = clickedOtpNoTotp && waitUntil([&]() {
                        return evalJson(QStringLiteral("JSON.stringify({id: document.activeElement ? document.activeElement.id : ''})"))
                                   .value(QStringLiteral("id"))
                                   .toString()
                            == QStringLiteral("otp");
                    }, 1500);
                    bool sawUnexpectedPopup = false;
                    QElapsedTimer noOpenWait;
                    noOpenWait.start();
                    while (noOpenWait.elapsed() < 260) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (autofillPopup->property("visible").toBool())
                            sawUnexpectedPopup = true;
                        QThread::msleep(5);
                    }
                    if (otpFocused && !sawUnexpectedPopup && webView->hasActiveFocus()) {
                        typeDigitsToWin(QStringLiteral("654321"));
                        bool const otpMatched = waitUntil([&]() {
                            typedOtpVal = evalJson(QStringLiteral("JSON.stringify({v: document.getElementById('otp').value})"))
                                              .value(QStringLiteral("v"))
                                              .toString();
                            return typedOtpVal == QStringLiteral("654321");
                        }, 2000);
                        otpNoTotpSkippedAndTyped = otpMatched && !autofillPopup->property("visible").toBool();
                    }

                    // Also verify credentialsFillTotp=false skips OTP auto-open even when hasTotp=true
                    mockBackend->entryHasTotp.store(true);
                    waitIndexIdle();
                    config->setCredentialsFillTotp(false);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    bool const clickedOtpDisabled = clickElementById(QStringLiteral("otp"));
                    bool sawDisabledPopup = false;
                    QElapsedTimer disabledWait;
                    disabledWait.start();
                    while (disabledWait.elapsed() < 240) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (autofillPopup->property("visible").toBool())
                            sawDisabledPopup = true;
                        QThread::msleep(5);
                    }
                    otpFillTotpDisabledSkipped = clickedOtpDisabled && !sawDisabledPopup;
                    config->setCredentialsFillTotp(true);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    // (c) Click OTP input when hasTotp=true & credentialsFillTotp=true -> inline popup opens without stealing focus; clicking Fill Code fills TOTP
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('otp').value='';"
                        "if (document.activeElement && document.activeElement.blur) document.activeElement.blur();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    bool const clickedOtpWithTotp = clickElementById(QStringLiteral("otp"));
                    bool const otpPopupShown = clickedOtpWithTotp && waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("fieldKind").toString() == QStringLiteral("otp");
                    }, 3000);
                    bool const otpPopupNonFocused = otpPopupShown
                        && !autofillPopup->property("manualFocus").toBool()
                        && webView->hasActiveFocus();
                    if (otpPopupNonFocused) {
                        QQuickItem* totpBtn = nullptr;
                        waitUntil([&]() {
                            totpBtn = findQuickItem(quickWin->contentItem(), QStringLiteral("autofillTotpButton_0"));
                            return totpBtn != nullptr && totpBtn->isVisible() && totpBtn->width() > 4.0 && totpBtn->height() > 4.0;
                        }, 1500);
                        if (totpBtn) {
                            bool clickTotpSignal = false;
                            QObject totpConnGuard;
                            QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &totpConnGuard,
                                [&](int tid, QString const&, bool totpOnly) {
                                    if (tid == tabId && totpOnly)
                                        clickTotpSignal = true;
                                });
                            QPointF const btnScene = totpBtn->mapToScene(QPointF(totpBtn->width() * 0.5, totpBtn->height() * 0.5));
                            QPointF const btnGlob = quickWin->mapToGlobal(btnScene);
                            QMouseEvent bp(QEvent::MouseButtonPress, btnScene, btnGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QMouseEvent br(QEvent::MouseButtonRelease, btnScene, btnGlob, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(quickWin, &bp);
                            QCoreApplication::sendEvent(quickWin, &br);
                            waitUntil([&]() { return clickTotpSignal && !autofillPopup->property("visible").toBool(); }, 3000);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                            filledOtpByClickVal = evalJson(QStringLiteral("JSON.stringify({v: document.getElementById('otp').value})"))
                                                      .value(QStringLiteral("v"))
                                                      .toString();
                            otpWithTotpOpenedAndFilled = clickTotpSignal
                                && !autofillPopup->property("visible").toBool()
                                && filledOtpByClickVal == testTotp;
                        }
                    }

                    // (d) Manual trigger (Ctrl+Shift+\) STILL opens WITH keyboard focus so Down + Enter works
                    mockBackend->includeSecondMatching.store(true);
                    waitIndexIdle();
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    webView->runJavaScript(QStringLiteral(
                        "document.getElementById('user').value='';"
                        "document.getElementById('pass').value='';"
                        "document.getElementById('user').focus();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    quickWin->requestActivate();
                    webView->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    sendKeyToWin(Qt::Key_Backslash, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\\"));
                    bool const manualOpened = waitUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("entryCount").toInt() == 2;
                    }, 2500);
                    bool const manualHasFocus = manualOpened
                        && autofillPopup->property("manualFocus").toBool()
                        && autofillPopup->property("focus").toBool()
                        && !webView->hasActiveFocus()
                        && autofillPopup->property("selectedIndex").toInt() == 0;
                    if (manualHasFocus) {
                        sendKeyToWin(Qt::Key_Down, Qt::NoModifier, QString());
                        bool const movedDown = (autofillPopup->property("selectedIndex").toInt() == 1);
                        bool manualFillSignal = false;
                        QObject manualConnGuard;
                        QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &manualConnGuard,
                            [&](int tid, QString const&, bool totpOnly) {
                                if (tid == tabId && !totpOnly)
                                    manualFillSignal = true;
                            });
                        sendKeyToWin(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                        waitUntil([&]() { return manualFillSignal && !autofillPopup->property("visible").toBool(); }, 3000);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                        manualFilledUserVal = evalJson(QStringLiteral("JSON.stringify({u: document.getElementById('user').value})"))
                                                  .value(QStringLiteral("u"))
                                                  .toString();
                        manualFocusedDownEnterOk = movedDown
                            && manualFillSignal
                            && !autofillPopup->property("visible").toBool()
                            && webView->hasActiveFocus()
                            && manualFilledUserVal == testUser2;
                    }

                    mockBackend->includeSecondMatching.store(false);
                    mockBackend->entryHasTotp.store(true);
                    waitIndexIdle();
                    webView->setUsesWaylandSubsurfaceForTesting(false);
                }
                reportStep(
                    QStringLiteral("5.inline-focus-typing-and-otp-gating"),
                    inlineOpenedNoSteal && inlineTypedDismissedVerbatim
                        && otpNoTotpSkippedAndTyped && otpFillTotpDisabledSkipped
                        && otpWithTotpOpenedAndFilled && manualFocusedDownEnterOk,
                    QStringLiteral("inlineNoSteal=%1 typed='%2' otpSkip=(%3,%4) otpTyped='%5' otpClick='%6' manualDownEnter=%7 manualUser='%8'")
                        .arg(inlineOpenedNoSteal ? "true" : "false")
                        .arg(typedLoginVal)
                        .arg(otpNoTotpSkippedAndTyped ? "true" : "false")
                        .arg(otpFillTotpDisabledSkipped ? "true" : "false")
                        .arg(typedOtpVal)
                        .arg(filledOtpByClickVal)
                        .arg(manualFocusedDownEnterOk ? "true" : "false")
                        .arg(manualFilledUserVal));

                // Step 6: Modern SPA form-less email-only, email+password, and open Shadow DOM login detection
                bool loadedSpa = false;
                bool spaStep1Detected = false;
                bool spaStep1FilledClean = false;
                bool spaStep2Detected = false;
                bool spaStep2FilledClean = false;
                bool spaShadowDetected = false;
                bool spaShadowFilledClean = false;
                if (webView) {
                    webView->setUsesWaylandSubsurfaceForTesting(false);
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/autofill-spa")))
                            loadedSpa = true;
                    });
                    webView->loadUrl(spaUrl);
                    waitUntil([&]() { return loadedSpa && webView->title().contains(QStringLiteral("Ravel SPA Login")); }, 8000);
                }
                if (webView && loadedSpa) {
                    bool p1Done = false;
                    webView->probeAutofillField(true, [&](QVariantMap const& pctx) {
                        spaStep1Detected = pctx.value(QStringLiteral("eligible")).toBool()
                            && pctx.value(QStringLiteral("fieldKind")).toString() == QStringLiteral("username")
                            && pctx.value(QStringLiteral("hasUsernameField")).toBool();
                        p1Done = true;
                    });
                    waitUntil([&]() { return p1Done; }, 1500);

                    bool spaFill1Done = false;
                    QObject::connect(credMgr, &Ravel::CredentialManager::autofillSucceeded, &connGuard,
                        [&](int tid, QString const&, bool totpOnly) {
                            if (tid == tabId && !totpOnly)
                                spaFill1Done = true;
                        });
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    waitUntil([&]() { return spaFill1Done; }, 2000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const s1 = evalJson(QStringLiteral(
                        "JSON.stringify({ email: document.getElementById('spa-email').value, search: document.getElementById('nav-search').value })"));
                    spaStep1FilledClean = s1.value(QStringLiteral("email")).toString() == testUser
                        && s1.value(QStringLiteral("search")).toString().isEmpty();

                    // Switch to form-less <label>Email</label><input type="text"> + <input type="password"> view
                    webView->runJavaScript(QStringLiteral("window.showStep2();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    bool p2Done = false;
                    webView->probeAutofillField(true, [&](QVariantMap const& pctx) {
                        spaStep2Detected = pctx.value(QStringLiteral("eligible")).toBool()
                            && pctx.value(QStringLiteral("fieldKind")).toString() == QStringLiteral("username")
                            && pctx.value(QStringLiteral("hasUsernameField")).toBool()
                            && pctx.value(QStringLiteral("hasPasswordField")).toBool();
                        p2Done = true;
                    });
                    waitUntil([&]() { return p2Done; }, 1500);

                    spaFill1Done = false;
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    waitUntil([&]() { return spaFill1Done; }, 2000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const s2 = evalJson(QStringLiteral(
                        "JSON.stringify({ u: document.getElementById('spa-u').value, p: document.getElementById('spa-p').value, search: document.getElementById('nav-search').value })"));
                    spaStep2FilledClean = s2.value(QStringLiteral("u")).toString() == testUser
                        && s2.value(QStringLiteral("p")).toString() == testPass
                        && s2.value(QStringLiteral("search")).toString().isEmpty();

                    // Switch to open Shadow DOM Web Component login view with focused shadow input
                    webView->runJavaScript(QStringLiteral("window.showShadowStep();"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    bool p3Done = false;
                    webView->probeAutofillField(false, [&](QVariantMap const& pctx) {
                        spaShadowDetected = pctx.value(QStringLiteral("eligible")).toBool()
                            && pctx.value(QStringLiteral("fieldKind")).toString() == QStringLiteral("username")
                            && pctx.value(QStringLiteral("hasUsernameField")).toBool()
                            && pctx.value(QStringLiteral("hasPasswordField")).toBool();
                        p3Done = true;
                    });
                    waitUntil([&]() { return p3Done; }, 1500);

                    spaFill1Done = false;
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    waitUntil([&]() { return spaFill1Done; }, 2000);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const s3 = evalJson(QStringLiteral(
                        "JSON.stringify({ u: document.getElementById('shadow-host').shadowRoot.getElementById('sh-u').value, p: document.getElementById('shadow-host').shadowRoot.getElementById('sh-p').value })"));
                    spaShadowFilledClean = s3.value(QStringLiteral("u")).toString() == testUser
                        && s3.value(QStringLiteral("p")).toString() == testPass;
                }
                reportStep(
                    QStringLiteral("6.spa-formless-and-shadow-login-detection"),
                    loadedSpa && spaStep1Detected && spaStep1FilledClean
                        && spaStep2Detected && spaStep2FilledClean
                        && spaShadowDetected && spaShadowFilledClean,
                    QStringLiteral("loaded=%1 step1=(%2,%3) step2=(%4,%5) shadow=(%6,%7)")
                        .arg(loadedSpa ? "true" : "false")
                        .arg(spaStep1Detected ? "det" : "FAIL")
                        .arg(spaStep1FilledClean ? "fill" : "FAIL")
                        .arg(spaStep2Detected ? "det" : "FAIL")
                        .arg(spaStep2FilledClean ? "fill" : "FAIL")
                        .arg(spaShadowDetected ? "det" : "FAIL")
                        .arg(spaShadowFilledClean ? "fill" : "FAIL"));

                // Step 7: SettingsPasswords.qml live index count (singular/plural) & lastIndexError reactivity
                bool settingsStatusSingularOk = false;
                bool settingsStatusErrorOk = false;
                bool settingsStatusPluralOk = false;
                QString stSingular, stError, stPlural;
                if (quickWin && quickWin->contentItem()) {
                    std::function<QQuickItem*(QQuickItem*, QString const&)> findQuickByName =
                        [&](QQuickItem* root, QString const& name) -> QQuickItem* {
                        if (!root)
                            return nullptr;
                        if (root->objectName() == name)
                            return root;
                        for (QQuickItem* child : root->childItems()) {
                            if (auto* hit = findQuickByName(child, name))
                                return hit;
                        }
                        return nullptr;
                    };
                    int const settingsTabId = tabMgr->openSettings(QStringLiteral("passwords"));
                    QQuickItem* statusLabel = nullptr;
                    waitUntil([&]() {
                        statusLabel = findQuickByName(quickWin->contentItem(), QStringLiteral("settingsText_credentialsStatus"));
                        return statusLabel != nullptr;
                    }, 3000);
                    if (statusLabel) {
                        waitUntil([&]() {
                            stSingular = statusLabel->property("text").toString();
                            return stSingular.contains(QStringLiteral("1 saved login indexed"));
                        }, 2000);
                        settingsStatusSingularOk = stSingular.contains(QStringLiteral("1Password ready"))
                            && stSingular.contains(QStringLiteral("1 saved login indexed"));

                        mockBackend->failList.store(true);
                        credMgr->refreshIndex();
                        waitUntil([&]() {
                            stError = statusLabel->property("text").toString();
                            return !credMgr->indexing() && stError.contains(QStringLiteral("Unlock 1Password to continue"));
                        }, 2000);
                        settingsStatusErrorOk = stError.contains(QStringLiteral("1Password ready"))
                            && stError.contains(QStringLiteral("Unlock 1Password to continue"));

                        mockBackend->failList.store(false);
                        mockBackend->includeSecond.store(true);
                        credMgr->refreshIndex();
                        waitUntil([&]() {
                            stPlural = statusLabel->property("text").toString();
                            return !credMgr->indexing() && stPlural.contains(QStringLiteral("2 saved logins indexed"));
                        }, 2000);
                        settingsStatusPluralOk = stPlural.contains(QStringLiteral("1Password ready"))
                            && stPlural.contains(QStringLiteral("2 saved logins indexed"));
                    }
                    mockBackend->includeSecond.store(false);
                    if (settingsTabId >= 0)
                        tabMgr->closeTab(settingsTabId);
                    tabMgr->activateTab(tabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                }
                reportStep(
                    QStringLiteral("7.settings-passwords-live-status"),
                    settingsStatusSingularOk && settingsStatusErrorOk && settingsStatusPluralOk,
                    QStringLiteral("singular='%1' error='%2' plural='%3'").arg(stSingular, stError, stPlural));

                // Step 8: Navigation-race abort (post-commit AND M1 pre-commit pending-navigation race) + plain HTTP refusal
                bool loadedOther = false;
                if (webView) {
                    webView->setUsesWaylandSubsurfaceForTesting(false);
                    QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                        if (u.contains(QStringLiteral("/autofill-other")))
                            loadedOther = true;
                    });
                    webView->loadUrl(otherUrl);
                    waitUntil([&]() { return loadedOther && webView->title().contains(QStringLiteral("Other Origin Page")); }, 8000);
                }
                bool raceAborted = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::autofillAborted, &connGuard,
                    [&](int tid, QString const&) {
                        if (tid == tabId)
                            raceAborted = true;
                    });
                credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                waitUntil([&]() { return raceAborted; }, 3000);

                // M1 pre-commit pending-navigation race: simulate loadUrl(loginUrl) updating m_url
                // BEFORE the old otherOrigin document is replaced in WebContent!
                bool pendingRaceBlockedInDom = false;
                bool pendingProbeRefused = false;
                if (webView && loadedOther) {
                    webView->setPendingUrlForNavigationRaceTesting(loginUrl);
                    bool probeDone = false;
                    webView->probeAutofillField(true, [&](QVariantMap const& pctx) {
                        pendingProbeRefused = !pctx.value(QStringLiteral("eligible")).toBool();
                        probeDone = true;
                    }, 200);
                    waitUntil([&]() { return probeDone; }, 1000);

                    // Even if fillCredential reaches WebContent while m_url == loginUrl, atomic
                    // location.origin !== p.origin inside buildSafeFillScript MUST refuse DOM writes!
                    credMgr->fillCredential(tabId, loginOrigin, QStringLiteral("1password"), QStringLiteral("verify-login-1"), false, QStringLiteral("username"));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 120);
                    QThread::msleep(60);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    QJsonObject const afterPendingRace = evalJson(QStringLiteral(
                        "JSON.stringify({ u: document.getElementById('other-user').value, p: document.getElementById('other-pass').value })"));
                    pendingRaceBlockedInDom = afterPendingRace.value(QStringLiteral("u")).toString().isEmpty()
                        && afterPendingRace.value(QStringLiteral("p")).toString().isEmpty();
                    webView->setPendingUrlForNavigationRaceTesting(otherUrl);
                }

                QJsonObject const otherFields = evalJson(QStringLiteral(
                    "JSON.stringify({ u: document.getElementById('other-user').value, p: document.getElementById('other-pass').value })"));
                bool const otherStillEmpty = otherFields.value(QStringLiteral("u")).toString().isEmpty()
                    && otherFields.value(QStringLiteral("p")).toString().isEmpty();

                bool const plainHttpRefused = !Ravel::CredentialMatcher::isOriginEligible(QStringLiteral("http://example.com/login"))
                    && !Ravel::CredentialMatcher::isOriginEligible(QStringLiteral("file:///tmp/login.html"));
                bool httpQueryEmpty = false;
                QObject::connect(credMgr, &Ravel::CredentialManager::originQueryReady, &connGuard,
                    [&](int tid, QString const& orig, QVariantList const& entries, QString const&) {
                        if (tid == 9999)
                            httpQueryEmpty = orig.isEmpty() && entries.isEmpty();
                    });
                credMgr->queryForOrigin(QStringLiteral("http://example.com/login"), 9999);
                waitUntil([&]() { return httpQueryEmpty; }, 1000);

                reportStep(
                    QStringLiteral("8.navigation-race-and-http-refusal"),
                    loadedOther && raceAborted && pendingProbeRefused && pendingRaceBlockedInDom && otherStillEmpty && plainHttpRefused && httpQueryEmpty,
                    QStringLiteral("loadedOther=%1 aborted=%2 pendingProbeRefused=%3 pendingDomBlocked=%4 httpRefused=%5")
                        .arg(loadedOther ? "true" : "false")
                        .arg(raceAborted ? "true" : "false")
                        .arg(pendingProbeRefused ? "true" : "false")
                        .arg(pendingRaceBlockedInDom ? "true" : "false")
                        .arg((plainHttpRefused && httpQueryEmpty) ? "true" : "false"));

                // Step 9: ZERO secret strings on disk (session.json, config.toml, site-prefs.json) or logs,
                //         ZERO QML warnings, ZERO touches to real ~/.config/ravel or $XDG_RUNTIME_DIR/ravel
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->saveSessionNow();
                config->flushPendingWrites();
                credMgr->clearTestingOverrides();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                bool secretOnDisk = false;
                QDirIterator dirIt(verifyConfigSandboxDir->path(), QDir::Files, QDirIterator::Subdirectories);
                while (dirIt.hasNext()) {
                    QFile f(dirIt.next());
                    if (f.open(QIODevice::ReadOnly)) {
                        QByteArray const data = f.readAll();
                        if (data.contains(testPass.toUtf8()) || data.contains(testPass2.toUtf8()) || data.contains(testTotp.toUtf8()))
                            secretOnDisk = true;
                    }
                }
                bool secretInLogs = false;
                {
                    QMutexLocker lock(&s_logMutex);
                    for (QString const& line : s_capturedLogs) {
                        if (line.contains(testPass) || line.contains(testPass2) || line.contains(testTotp))
                            secretInLogs = true;
                    }
                }
                restoreMsgHandler();

                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                bool runtimeUntouched = true;
                if (!realUserRavelRuntimeDir.isEmpty()) {
                    QFileInfo const rtAfter(realUserRavelRuntimeDir);
                    runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                        && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                }
                bool const step9Ok = !secretOnDisk && !secretInLogs && qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                reportStep(
                    QStringLiteral("9.zero-secrets-logs-warnings-isolation"),
                    step9Ok,
                    QStringLiteral("diskClean=%1 logsClean=%2 qmlWarnings=%3 cfgUntouched=%4 rtUntouched=%5")
                        .arg(!secretOnDisk ? "true" : "false")
                        .arg(!secretInLogs ? "true" : "false")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(runtimeUntouched ? "true" : "false"));

                if (afFailures > 0) {
                    std::cerr << "ravel-shell: verify-autofill FAILED (" << afFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-autofill OK (9/9 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-35 offscreen verification (`--verify-essentials`):
        // Find-in-Page, Per-Site Page Zoom, Real Downloads, History & Reopen Closed Tab,
        // Quick Copy URL, Native File Picker (<input type="file">), and strict XDG/Downloads isolation.
        if (verifyEssentials && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int essFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-essentials [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++essFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };
                auto evalJs = [&](Ravel::RavelWebViewItem* view, QString const& js) -> QString {
                    if (!view)
                        return {};
                    bool done = false;
                    QString out;
                    view->evaluateJavaScript(js, [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 4000);
                    return out;
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* sitePrefs = rootWindow->findChild<Ravel::SitePrefsStore*>(QStringLiteral("sitePrefsStore"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* findBar = rootWindow->findChild<QQuickItem*>(QStringLiteral("findBar"));
                auto* bottomStrip = rootWindow->findChild<QQuickItem*>(QStringLiteral("bottomStrip"));
                auto* actionToast = rootWindow->findChild<QQuickItem*>(QStringLiteral("actionToastBanner"));
                auto* dlMgr = Ravel::DownloadsManager::instance();
                auto* historyStore = Ravel::HistoryStore::instance();
                auto* pal = Ravel::PaletteProvider::instance();

                if (!tabMgr || !sitePrefs || !webCanvas || !findBar || !bottomStrip || !actionToast || !verifyConfigSandboxDir.has_value()) {
                    std::cerr << "ravel-shell: verify-essentials FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // Point all persistence stores strictly inside the temp sandbox!
                QString const sandboxSitePrefsPath = verifyConfigSandboxDir->filePath(QStringLiteral("state/ravel/site-prefs.json"));
                QString const sandboxHistoryPath = verifyConfigSandboxDir->filePath(QStringLiteral("state/ravel/history.json"));
                sitePrefs->setPrefsPathForTesting(sandboxSitePrefsPath);
                sitePrefs->setPersistenceEnabled(true);
                historyStore->clearForTesting();
                historyStore->setHistoryPathForTesting(sandboxHistoryPath);
                historyStore->setPersistenceEnabled(true);
                dlMgr->clearForTesting();
                dlMgr->setDownloadsDirectoryForTesting(verifySandboxDownloadsDir);
                dlMgr->attachToWebApplication();

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-essentials FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const essUrl = baseUrl + QStringLiteral("/essentials");
                QString const dlUrl = baseUrl + QStringLiteral("/essentials-download");

                int const essTabId = tabMgr->createTab(essUrl, true);
                Ravel::RavelWebViewItem* view = nullptr;
                bool const pageReady = waitUntil([&]() {
                    view = tabMgr->activeWebView();
                    return view != nullptr
                        && view->hasLivePageView()
                        && view->url() == essUrl
                        && !view->isLoading()
                        && view->title() == QStringLiteral("Ravel Essentials Probe");
                }, 12000);

                // Step 1: Find in Page (Ctrl+F, exact match count == 3, Next/Prev, Esc close)
                bool step1Ok = false;
                QString step1Detail;
                if (pageReady && view) {
                    QMetaObject::invokeMethod(rootWindow, "openFindBar");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(findBar, "setQueryText", Q_ARG(QVariant, QStringLiteral("ravelfindneedle")));
                    bool const foundAll = waitUntil([&]() {
                        return view->findMatchCount() == 3 && view->findMatchIndex() == 0;
                    }, 4000);
                    int const initialCount = view->findMatchCount();
                    int const initialIdx = view->findMatchIndex();

                    QMetaObject::invokeMethod(rootWindow, "findNextInPage");
                    bool const nextMoved = waitUntil([&]() {
                        return view->findMatchIndex() == 1;
                    }, 3000);
                    int const afterNextIdx = view->findMatchIndex();

                    QMetaObject::invokeMethod(rootWindow, "findPreviousInPage");
                    bool const prevMoved = waitUntil([&]() {
                        return view->findMatchIndex() == 0;
                    }, 3000);
                    int const afterPrevIdx = view->findMatchIndex();

                    QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const closedCleanly = !findBar->property("open").toBool() && view->findMatchCount() == 0;

                    step1Ok = foundAll && nextMoved && prevMoved && closedCleanly;
                    step1Detail = QStringLiteral("count=%1 idx0=%2 next=%3 prev=%4 closed=%5")
                        .arg(initialCount)
                        .arg(initialIdx)
                        .arg(afterNextIdx)
                        .arg(afterPrevIdx)
                        .arg(closedCleanly ? "true" : "false");
                } else {
                    step1Detail = QStringLiteral("page did not finish loading");
                }
                reportStep(QStringLiteral("1.find-in-page"), step1Ok, step1Detail);

                // Step 2: Per-Site Page Zoom (zoomIn -> persisted in sandboxed SitePrefsStore -> auto-applied -> resetZoom)
                bool step2Ok = false;
                QString step2Detail;
                if (pageReady && view) {
                    QVariant zoomedInVar;
                    QMetaObject::invokeMethod(rootWindow, "zoomInActiveTab", Q_RETURN_ARG(QVariant, zoomedInVar));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    double const zoomedIn = view->zoomLevel();
                    double const storedZoom = sitePrefs->zoomForUrl(essUrl);
                    bool const savedPrefs = sitePrefs->saveNow() && QFileInfo::exists(sandboxSitePrefsPath);

                    // Reload in a fresh tab on the same host and verify saved host zoom auto-applies!
                    int const tab2 = tabMgr->createTab(essUrl, true);
                    Ravel::RavelWebViewItem* view2 = nullptr;
                    waitUntil([&]() {
                        view2 = tabMgr->activeWebView();
                        return view2 != nullptr && view2->hasLivePageView()
                            && view2->url() == essUrl && !view2->isLoading()
                            && std::abs(view2->zoomLevel() - storedZoom) < 0.01;
                    }, 10000);
                    double const autoAppliedZoom = view2 ? view2->zoomLevel() : 0.0;
                    tabMgr->closeTab(tab2);
                    tabMgr->activateTab(essTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    QVariant resetVar;
                    QMetaObject::invokeMethod(rootWindow, "resetZoomActiveTab", Q_RETURN_ARG(QVariant, resetVar));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    double const afterReset = view->zoomLevel();
                    double const storedAfterReset = sitePrefs->zoomForUrl(essUrl);

                    step2Ok = (zoomedIn > 1.05)
                        && (std::abs(storedZoom - zoomedIn) < 0.01)
                        && savedPrefs
                        && (std::abs(autoAppliedZoom - storedZoom) < 0.01)
                        && (std::abs(afterReset - 1.0) < 0.01)
                        && (std::abs(storedAfterReset - 1.0) < 0.01);
                    step2Detail = QStringLiteral("zoomIn=%1 stored=%2 autoApplied=%3 reset=%4")
                        .arg(zoomedIn, 0, 'f', 2)
                        .arg(storedZoom, 0, 'f', 2)
                        .arg(autoAppliedZoom, 0, 'f', 2)
                        .arg(afterReset, 0, 'f', 2);
                }
                reportStep(QStringLiteral("2.per-site-zoom"), step2Ok, step2Detail);

                // Step 3: Real Downloads wired to Ladybird FileDownloader + BottomStrip untouched indicator
                bool step3Ok = false;
                QString step3Detail;
                if (pageReady && view) {
                    bool const triggered = view->downloadContextUrl(dlUrl);
                    bool const dlDone = triggered && waitUntil([&]() {
                        QVariantList const items = dlMgr->items();
                        for (QVariant const& itemVar : items) {
                            QVariantMap const m = itemVar.toMap();
                            if (m.value(QStringLiteral("state")).toString() == QStringLiteral("completed"))
                                return true;
                        }
                        return false;
                    }, 10000);

                    QString destPath;
                    if (dlDone && !dlMgr->items().isEmpty())
                        destPath = dlMgr->items().first().toMap().value(QStringLiteral("destinationPath")).toString();

                    QByteArray downloadedBytes;
                    if (!destPath.isEmpty()) {
                        QFile f(destPath);
                        if (f.open(QIODevice::ReadOnly))
                            downloadedBytes = f.readAll();
                    }
                    bool const insideSandbox = Ravel::DownloadsManager::isPathInsideDirectory(destPath, verifySandboxDownloadsDir);
                    bool const untouchedBeforeOpen = dlMgr->hasUntouched() && bottomStrip->property("downloadsRevealed").toBool();
                    QMetaObject::invokeMethod(bottomStrip, "openDownloadsPopover");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const untouchedAfterOpen = dlMgr->hasUntouched();
                    if (auto* dlPopup = rootWindow->findChild<QObject*>(QStringLiteral("downloadsPopover")))
                        QMetaObject::invokeMethod(dlPopup, "close");

                    step3Ok = dlDone
                        && insideSandbox
                        && (downloadedBytes == QByteArrayLiteral("RAVEL-DOWNLOAD-PAYLOAD-35\n"))
                        && untouchedBeforeOpen
                        && !untouchedAfterOpen;
                    step3Detail = QStringLiteral("done=%1 insideSandbox=%2 bytes=%3 untouchedBefore=%4 untouchedAfter=%5")
                        .arg(dlDone ? "true" : "false")
                        .arg(insideSandbox ? "true" : "false")
                        .arg(downloadedBytes.size())
                        .arg(untouchedBeforeOpen ? "true" : "false")
                        .arg(untouchedAfterOpen ? "true" : "false");
                }
                reportStep(QStringLiteral("3.real-downloads"), step3Ok, step3Detail);

                // Step 4: History recording + Palette search + Quick Copy URL + Reopen Closed Tab
                bool step4Ok = false;
                QString step4Detail;
                if (pageReady) {
                    bool const histRecorded = waitUntil([&]() {
                        return !historyStore->search(QStringLiteral("Essentials Probe"), 10).isEmpty();
                    }, 3000);
                    bool const histSaved = historyStore->saveNow() && QFileInfo::exists(sandboxHistoryPath);
                    auto const palHist = pal->searchItems(QStringLiteral("Essentials Probe"), QStringLiteral("history"), 10);
                    QString const expectedHistId = QStringLiteral("history:%1").arg(Ravel::HistoryStore::stableIdForUrl(essUrl));
                    bool const palFoundHist = !palHist.isEmpty()
                        && palHist.first().kind == QStringLiteral("history")
                        && palHist.first().id == expectedHistId;

                    // Quick Copy URL (Ctrl+Shift+C)
                    QVariant copyOk;
                    QMetaObject::invokeMethod(rootWindow, "copyActiveUrlWithToast", Q_RETURN_ARG(QVariant, copyOk));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    auto* clipboard = QGuiApplication::clipboard();
                    bool const copiedOk = copyOk.toBool()
                        && clipboard != nullptr
                        && clipboard->text(QClipboard::Clipboard) == essUrl
                        && actionToast->property("message").toString() == QStringLiteral("Copied URL");

                    // Reopen Closed Tab (Ctrl+Shift+T)
                    int const extraTab = tabMgr->createTab(baseUrl + QStringLiteral("/video-1"), true);
                    waitUntil([&]() {
                        auto* v = tabMgr->activeWebView();
                        return v != nullptr && v->url() == (baseUrl + QStringLiteral("/video-1")) && !v->isLoading();
                    }, 8000);
                    tabMgr->closeTab(extraTab);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    int const reopenedId = tabMgr->reopenLastClosedTab();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const reopenedOk = (reopenedId >= 0)
                        && (tabMgr->activeTabId() == reopenedId)
                        && (tabMgr->activeUrl() == (baseUrl + QStringLiteral("/video-1")));
                    if (reopenedId >= 0)
                        tabMgr->closeTab(reopenedId);
                    tabMgr->activateTab(essTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    step4Ok = histRecorded && histSaved && palFoundHist && copiedOk && reopenedOk;
                    step4Detail = QStringLiteral("hist=%1 saved=%2 paletteHist=%3 copied=%4 reopened=%5")
                        .arg(histRecorded ? "true" : "false")
                        .arg(histSaved ? "true" : "false")
                        .arg(palFoundHist ? "true" : "false")
                        .arg(copiedOk ? "true" : "false")
                        .arg(reopenedOk ? "true" : "false");
                }
                reportStep(QStringLiteral("4.history-reopen-copy"), step4Ok, step4Detail);

                // Step 5: Native Linux File Picker (<input type="file">) end-to-end with test override
                bool step5Ok = false;
                QString step5Detail;
                if (pageReady && view) {
                    QString const uploadPath = verifyConfigSandboxDir->filePath(QStringLiteral("ravel-upload-probe.txt"));
                    {
                        QFile uf(uploadPath);
                        if (uf.open(QIODevice::WriteOnly)) {
                            uf.write("upload-probe-content\n");
                            uf.close();
                        }
                    }
                    view->setFilePickerOverrideForTesting({ uploadPath });
                    // Trigger real user click on the <input id="upload-input" type="file"> element at (40, 30)
                    view->sendSyntheticClickForTesting(40.0, 30.0, Qt::LeftButton, Qt::NoModifier);
                    QString pickedName;
                    bool const filePicked = waitUntil([&]() {
                        pickedName = evalJs(
                            view,
                            QStringLiteral("(function(){ var i=document.getElementById('upload-input'); return (i && i.files && i.files.length > 0) ? i.files[0].name : ''; })()"));
                        return pickedName == QStringLiteral("ravel-upload-probe.txt");
                    }, 6000);
                    view->clearFilePickerOverrideForTesting();
                    step5Ok = filePicked;
                    step5Detail = QStringLiteral("pickedName='%1'").arg(pickedName);
                }
                reportStep(QStringLiteral("5.native-file-picker"), step5Ok, step5Detail);

                // Step 6: Zero QML warnings & zero touches to real ~/.config/ravel, ~/.local/state/ravel, or ~/Downloads
                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const stateAfter(realUserRavelStateDir);
                bool const stateUntouched = (stateAfter.exists() == realUserStateExistedBefore)
                    && ((!stateAfter.exists()) || stateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                QFileInfo const dlAfter(realUserDownloadsDir);
                bool const downloadsUntouched = (dlAfter.exists() == realUserDownloadsExistedBefore)
                    && ((!dlAfter.exists()) || dlAfter.lastModified().toMSecsSinceEpoch() == realUserDownloadsMtimeBefore);
                bool const step6Ok = qmlWarnings.isEmpty() && cfgUntouched && stateUntouched && downloadsUntouched;
                reportStep(
                    QStringLiteral("6.warnings-and-sandboxing"),
                    step6Ok,
                    QStringLiteral("qmlWarnings=%1 configUntouched=%2 stateUntouched=%3 downloadsUntouched=%4")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(stateUntouched ? "true" : "false")
                        .arg(downloadsUntouched ? "true" : "false"));

                if (essFailures > 0) {
                    std::cerr << "ravel-shell: verify-essentials FAILED (" << essFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-essentials OK (6/6 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-37 offscreen verification (`--verify-auth-read`):
        // 1. Kill switch (automation.enabled=false -> no socket bound, automation_disabled)
        // 2. Policy & read-only guard (auth_not_allowed, read_only_violation, domain_not_allowed + cross-domain 302)
        // 3. Live signed-in cookie sharing in Automation Space + immediate teardown + 0 focus steal
        // 4. Login redirect & CAPTCHA -> needs_attention (surfaced=false default, surfaced=true with surface_on_auth)
        // 5. Embedded YouTube captionTracks zero-click extraction + open_visible reconnect tab
        // 6. Zero QML warnings, zero touches to real ~/.config/ravel, ~/.local/state/ravel, /run/user/1000/ravel
        if (verifyAuthRead && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int authFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-auth-read [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++authFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };
                qint64 nextReqId = 1;
                auto sendAutomationJson = [&](QJsonObject const& cmdObj, int timeoutMs = 15000) -> QJsonObject {
                    QJsonObject env;
                    env.insert(QStringLiteral("version"), 1);
                    env.insert(QStringLiteral("id"), nextReqId++);
                    env.insert(QStringLiteral("command"), cmdObj);
                    QByteArray const line = QJsonDocument(env).toJson(QJsonDocument::Compact);
                    std::atomic<bool> done { false };
                    QByteArray respBytes;
                    QString err;
                    QString const sockCopy = activeAutomationSocketPath;
                    std::thread worker([&, sockCopy, line, timeoutMs]() {
                        Ravel::AutomationServer::sendRawRequest(sockCopy, line, respBytes, &err, timeoutMs);
                        done.store(true, std::memory_order_release);
                    });
                    waitUntil([&]() { return done.load(std::memory_order_acquire); }, timeoutMs + 2000);
                    if (worker.joinable())
                        worker.join();
                    QJsonParseError pe {};
                    QJsonDocument const doc = QJsonDocument::fromJson(respBytes, &pe);
                    if (pe.error != QJsonParseError::NoError || !doc.isObject())
                        return QJsonObject { { QStringLiteral("_transport_error"), err } };
                    QJsonObject const res = doc.object().value(QStringLiteral("result")).toObject();
                    if (res.value(QStringLiteral("payload")).isObject())
                        return res.value(QStringLiteral("payload")).toObject();
                    return res;
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                if (!tabMgr || !verifyConfigSandboxDir.has_value() || activeAutomationSocketPath.isEmpty()) {
                    std::cerr << "ravel-shell: verify-auth-read FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-auth-read FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }
                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const localhostUrl = QStringLiteral("http://localhost:%1/foreign-secret").arg(verifyPeekHttpServer.port());

                // Step 1: Kill switch (automation.enabled = false by default -> no socket bound, automation_disabled)
                bool const initiallyDisabled = !config->automationEnabled();
                bool const noSocketInitially = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                QJsonObject disabledDirectResp;
                bool disabledDirectDone = false;
                Ravel::AuthReadRequestParams disabledParams;
                disabledParams.space = QStringLiteral("default");
                disabledParams.url = baseUrl + QStringLiteral("/auth-dashboard");
                authReadService.startAuthRead(disabledParams, [&](QJsonObject const& res) {
                    disabledDirectResp = res;
                    disabledDirectDone = true;
                });
                waitUntil([&]() { return disabledDirectDone; }, 2000);
                bool const step1Ok = initiallyDisabled
                    && noSocketInitially
                    && disabledDirectDone
                    && !disabledDirectResp.value(QStringLiteral("ok")).toBool(true)
                    && disabledDirectResp.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledDirectResp.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_disabled");
                reportStep(
                    QStringLiteral("1.kill-switch"),
                    step1Ok,
                    QStringLiteral("enabled=%1 socketListening=%2 socketExists=%3 reason=%4")
                        .arg(config->automationEnabled() ? "true" : "false")
                        .arg(automationServer.isListening() ? "true" : "false")
                        .arg(QFileInfo::exists(activeAutomationSocketPath) ? "true" : "false")
                        .arg(disabledDirectResp.value(QStringLiteral("reason")).toString()));

                // Step 2: Settings UI Automation section + 1-click Automation Space + Policy & Read-Only Guard
                int const settingsTabId = tabMgr->createTab(QStringLiteral("ravel://settings#automation"), true);
                Q_UNUSED(settingsTabId);
                waitUntil([&]() {
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return true;
                }, 150);
                QString const autoSpaceId = tabMgr->ensureAutomationSpace();
                config->setAutomationEnabled(true);
                config->addSpaceAutomationDomain(autoSpaceId, QStringLiteral("127.0.0.1"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

                struct stat sockSt {};
                bool const sockExists0600 = automationServer.isListening()
                    && ::lstat(QFile::encodeName(activeAutomationSocketPath).constData(), &sockSt) == 0
                    && S_ISSOCK(sockSt.st_mode)
                    && ((sockSt.st_mode & 0777) == 0600);

                // Default Space has allow_agent_auth=false -> auth_not_allowed
                QJsonObject const defaultDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("default") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const authNotAllowedOk = defaultDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && defaultDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed");

                // Mutating action on read-only Automation Space -> read_only_violation
                QJsonObject const roDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("space_action") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("action"), QStringLiteral("click") },
                });
                bool const readOnlyOk = roDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && roDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation");

                // Non-allowlisted host (localhost when only 127.0.0.1 is allowlisted) -> domain_not_allowed
                QJsonObject const hostDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), localhostUrl },
                });
                bool const hostDeniedOk = hostDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && hostDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                // Cross-domain 302 redirect (127.0.0.1 -> localhost) -> domain_not_allowed with zero body leak
                QJsonObject const redirDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-foreign") },
                });
                bool const redirDeniedOk = redirDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && redirDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && !redirDenied.contains(QStringLiteral("markdown"))
                    && !redirDenied.contains(QStringLiteral("text"));

                // M1: Cross-domain 302 redirect to foreign /login?evil=1 with surface_on_auth=true MUST return
                // denied/domain_not_allowed and NEVER surface the foreign URL!
                int const tabsBeforeForeignLogin = tabMgr->rowCount();
                QJsonObject const foreignLoginDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-foreign-login") },
                    { QStringLiteral("surface_on_auth"), true },
                });
                bool const foreignLoginOk = foreignLoginDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && foreignLoginDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && !foreignLoginDenied.value(QStringLiteral("surfaced")).toBool(false)
                    && tabMgr->rowCount() == tabsBeforeForeignLogin;

                // M3: Attachment download response MUST fail immediately (download_blocked) with ZERO files on disk!
                QElapsedTimer attachTimer;
                attachTimer.start();
                QJsonObject const attachResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-attachment") },
                    { QStringLiteral("timeout_ms"), 10000 },
                });
                qint64 const attachElapsedMs = attachTimer.elapsed();
                QStringList const sandboxDlEntries = QDir(verifySandboxDownloadsDir).entryList(QDir::Files | QDir::NoDotAndDotDot);
                bool const attachmentBlockedOk = attachResp.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && attachResp.value(QStringLiteral("reason")).toString() == QStringLiteral("download_blocked")
                    && attachElapsedMs < 4000
                    && sandboxDlEntries.isEmpty();

                // S3: Page with alert('hi') MUST auto-dismiss and extract cleanly without hanging!
                QElapsedTimer alertTimer;
                alertTimer.start();
                QJsonObject const alertResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-alert") },
                    { QStringLiteral("timeout_ms"), 10000 },
                });
                bool const alertDismissedOk = alertResp.value(QStringLiteral("ok")).toBool(false)
                    && alertResp.value(QStringLiteral("text")).toString().contains(QStringLiteral("After Alert"))
                    && alertTimer.elapsed() < 5000;

                bool const step2Ok = !autoSpaceId.isEmpty() && sockExists0600 && authNotAllowedOk && readOnlyOk
                    && hostDeniedOk && redirDeniedOk && foreignLoginOk && attachmentBlockedOk && alertDismissedOk;
                reportStep(
                    QStringLiteral("2.policy-and-read-only-guard"),
                    step2Ok,
                    QStringLiteral("spaceId=%1 sock0600=%2 authDenied=%3 roViolation=%4 hostDenied=%5 redirDenied=%6 foreignLogin=%7 attachBlocked=%8(%9ms,dlFiles=%10) alertOk=%11")
                        .arg(autoSpaceId)
                        .arg(sockExists0600 ? "true" : "false")
                        .arg(authNotAllowedOk ? "true" : "false")
                        .arg(readOnlyOk ? "true" : "false")
                        .arg(hostDeniedOk ? "true" : "false")
                        .arg(redirDeniedOk ? "true" : "false")
                        .arg(foreignLoginOk ? "true" : "false")
                        .arg(attachmentBlockedOk ? "true" : "false")
                        .arg(attachElapsedMs)
                        .arg(sandboxDlEntries.size())
                        .arg(alertDismissedOk ? "true" : "false"));

                // Step 3: Live signed-in cookie sharing in Automation Space + immediate teardown + 0 focus steal
                tabMgr->switchWorkspace(autoSpaceId);
                int const seedTabId = tabMgr->createTab(baseUrl + QStringLiteral("/auth-set-cookie"), true);
                bool const cookieSeeded = waitUntil([&]() {
                    auto* v = tabMgr->activeWebView();
                    return v != nullptr && !v->isLoading() && v->title() == QStringLiteral("Auth Session Ready");
                }, 10000);
                // Switch back to default Space so we also prove background read never switches Space or steals focus
                tabMgr->switchWorkspace(QStringLiteral("default"));
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                int const tabCountBeforeRead = tabMgr->rowCount();
                QString const activeWsBeforeRead = tabMgr->activeWorkspaceId();

                QJsonObject const authOkResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const teardownDone = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);
                QString const authMd = authOkResp.value(QStringLiteral("markdown")).toString();
                QString const authText = authOkResp.value(QStringLiteral("text")).toString();
                bool const step3Ok = cookieSeeded
                    && authOkResp.value(QStringLiteral("ok")).toBool(false)
                    && authOkResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && authMd.contains(QStringLiteral("Severance Episode 4"))
                    && authText.contains(QStringLiteral("Severance Episode 4"))
                    && teardownDone
                    && tabMgr->rowCount() == tabCountBeforeRead
                    && tabMgr->activeWorkspaceId() == activeWsBeforeRead;
                reportStep(
                    QStringLiteral("3.live-cookie-sharing-and-teardown"),
                    step3Ok,
                    QStringLiteral("seeded=%1 ok=%2 status=%3 hasContent=%4 activeJobs=%5 wsUnchanged=%6 tabsUnchanged=%7")
                        .arg(cookieSeeded ? "true" : "false")
                        .arg(authOkResp.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(authOkResp.value(QStringLiteral("status")).toString())
                        .arg(authMd.contains(QStringLiteral("Severance Episode 4")) ? "true" : "false")
                        .arg(authReadService.activeJobCount())
                        .arg(tabMgr->activeWorkspaceId() == activeWsBeforeRead ? "true" : "false")
                        .arg(tabMgr->rowCount() == tabCountBeforeRead ? "true" : "false"));

                // Step 3b: Netflix-style React SPA with hanging subresource (/never-finishes) + 400ms hydration,
                // plus near-empty SPA shell whose window.onload fires before React mounts!
                QElapsedTimer spaTimer;
                spaTimer.start();
                QJsonObject const spaResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-spa-netflix") },
                    { QStringLiteral("timeout_ms"), 12000 },
                });
                qint64 const spaElapsedMs = spaTimer.elapsed();
                bool const spaTeardownDone = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);
                QString const spaText = spaResp.value(QStringLiteral("text")).toString();
                bool const spaHangingOk = spaResp.value(QStringLiteral("ok")).toBool(false)
                    && spaResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && spaText.contains(QStringLiteral("Dark: Season 1 Episode 3"))
                    && spaText.contains(QStringLiteral("Andor: Season 1 Episode 10"))
                    && spaElapsedMs < 6000
                    && spaTeardownDone;

                QElapsedTimer emptyShellTimer;
                emptyShellTimer.start();
                QJsonObject const emptyShellResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-spa-empty-shell") },
                    { QStringLiteral("timeout_ms"), 10000 },
                });
                qint64 const emptyShellElapsedMs = emptyShellTimer.elapsed();
                bool const emptyShellTeardownDone = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);
                QString const emptyShellText = emptyShellResp.value(QStringLiteral("text")).toString();
                bool const emptyShellOk = emptyShellResp.value(QStringLiteral("ok")).toBool(false)
                    && emptyShellResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && emptyShellText.contains(QStringLiteral("Hydrated Watchlist: Fallout Episode 2"))
                    && emptyShellElapsedMs < 5000
                    && emptyShellTeardownDone;

                reportStep(
                    QStringLiteral("4.spa-hydration-and-hanging-subresource"),
                    spaHangingOk && emptyShellOk,
                    QStringLiteral("netflixSpaOk=%1(%2ms) emptyShellOk=%3(%4ms) activeJobs=%5")
                        .arg(spaHangingOk ? "true" : "false")
                        .arg(spaElapsedMs)
                        .arg(emptyShellOk ? "true" : "false")
                        .arg(emptyShellElapsedMs)
                        .arg(authReadService.activeJobCount()));

                // Step 5: Login redirect & CAPTCHA -> needs_attention (silent by default, surfaced when requested)
                int const tabsBeforeAttention = tabMgr->rowCount();
                QJsonObject const loginSilent = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-login") },
                    { QStringLiteral("surface_on_auth"), false },
                });
                bool const loginSilentOk = !loginSilent.value(QStringLiteral("ok")).toBool(true)
                    && loginSilent.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && loginSilent.value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                    && !loginSilent.value(QStringLiteral("surfaced")).toBool(true)
                    && tabMgr->rowCount() == tabsBeforeAttention;

                QJsonObject const captchaSilent = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-captcha") },
                    { QStringLiteral("surface_on_auth"), false },
                });
                bool const captchaSilentOk = !captchaSilent.value(QStringLiteral("ok")).toBool(true)
                    && captchaSilent.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && captchaSilent.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                    && !captchaSilent.value(QStringLiteral("surfaced")).toBool(true)
                    && tabMgr->rowCount() == tabsBeforeAttention;

                QJsonObject const loginSurfaced = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-redirect-login") },
                    { QStringLiteral("surface_on_auth"), true },
                });
                // RAV-42 §1.4 G3: surface_on_auth opens the login tab in Automation without switching
                // the user's active Space, and flags attention_requested + Space attention indicator.
                bool const stayedInDefaultBeforeSwitch = (tabMgr->activeWorkspaceId() == QStringLiteral("default"));
                bool const attentionFlagged = loginSurfaced.value(QStringLiteral("attention_requested")).toBool(false)
                    && tabMgr->spaceNeedsAttention(autoSpaceId);
                tabMgr->switchWorkspace(autoSpaceId);
                bool const loginTabQueuedInAuto = tabMgr->activeUrl().contains(QStringLiteral("/login"))
                    && !tabMgr->spaceNeedsAttention(autoSpaceId);
                bool const loginSurfacedOk = !loginSurfaced.value(QStringLiteral("ok")).toBool(true)
                    && loginSurfaced.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && loginSurfaced.value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                    && loginSurfaced.value(QStringLiteral("surfaced")).toBool(false)
                    && tabMgr->rowCount() == (tabsBeforeAttention + 1)
                    && stayedInDefaultBeforeSwitch
                    && attentionFlagged
                    && loginTabQueuedInAuto;

                bool const step5Ok = loginSilentOk && captchaSilentOk && loginSurfacedOk;
                reportStep(
                    QStringLiteral("5.login-captcha-silent-and-surface"),
                    step5Ok,
                    QStringLiteral("loginSilent=%1 captchaSilent=%2(reason=%3) loginSurfaced=%4")
                        .arg(loginSilentOk ? "true" : "false")
                        .arg(captchaSilentOk ? "true" : "false")
                        .arg(captchaSilent.value(QStringLiteral("reason")).toString())
                        .arg(loginSurfacedOk ? "true" : "false"));

                // Step 6: --include-embedded YouTube captionTracks zero-click extraction + open_visible reconnect tab
                QJsonObject const embeddedResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-video") },
                    { QStringLiteral("include_embedded"), true },
                });
                QJsonObject const emb = embeddedResp.value(QStringLiteral("embedded")).toObject();
                QJsonArray const tracks = emb.value(QStringLiteral("caption_tracks")).toArray();
                QJsonObject const track0 = tracks.isEmpty() ? QJsonObject {} : tracks.first().toObject();
                bool const captionsOk = embeddedResp.value(QStringLiteral("ok")).toBool(false)
                    && !tracks.isEmpty()
                    && track0.value(QStringLiteral("language_code")).toString() == QStringLiteral("en")
                    && track0.value(QStringLiteral("transcript")).toString().contains(QStringLiteral("Welcome to Ravel signed-in captions"))
                    && !emb.value(QStringLiteral("json_ld")).toArray().isEmpty()
                    && emb.value(QStringLiteral("open_graph")).toObject().value(QStringLiteral("og:title")).toString() == QStringLiteral("Ravel Demo Video");

                // M2: Caption URL on allowlisted origin that 302-redirects to foreign host MUST be blocked (0 foreign bytes)!
                QJsonObject const capRedirResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-video-redirect-caption") },
                    { QStringLiteral("include_embedded"), true },
                });
                QJsonArray const capRedirTracks = capRedirResp.value(QStringLiteral("embedded")).toObject().value(QStringLiteral("caption_tracks")).toArray();
                QString const capRedirTranscript = capRedirTracks.isEmpty()
                    ? QString()
                    : capRedirTracks.first().toObject().value(QStringLiteral("transcript")).toString();
                bool const capRedirectBlockedOk = capRedirResp.value(QStringLiteral("ok")).toBool(false)
                    && capRedirTranscript.isEmpty()
                    && !capRedirTranscript.contains(QStringLiteral("FOREIGN-HOST-SECRET"));

                // M4: open_visible MUST enforce Space trust/allow_agent_auth AND allowed_domains!
                tabMgr->switchWorkspace(QStringLiteral("default"));
                QJsonObject const openVisDeniedSpace = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_visible") },
                    { QStringLiteral("space"), QStringLiteral("default") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const openVisDeniedSpaceOk = !openVisDeniedSpace.value(QStringLiteral("ok")).toBool(true)
                    && openVisDeniedSpace.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && openVisDeniedSpace.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed");

                QJsonObject const openVisDeniedDomain = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_visible") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), localhostUrl },
                });
                bool const openVisDeniedDomainOk = !openVisDeniedDomain.value(QStringLiteral("ok")).toBool(true)
                    && openVisDeniedDomain.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && openVisDeniedDomain.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                QJsonObject const openVisResp = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_visible") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), baseUrl + QStringLiteral("/auth-dashboard") },
                });
                bool const openVisStayedInDefault = (tabMgr->activeWorkspaceId() == QStringLiteral("default"))
                    && openVisResp.value(QStringLiteral("attention_requested")).toBool(false)
                    && tabMgr->spaceNeedsAttention(autoSpaceId);
                tabMgr->switchWorkspace(autoSpaceId);
                bool const openVisOk = openVisResp.value(QStringLiteral("ok")).toBool(false)
                    && openVisResp.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                    && openVisStayedInDefault
                    && tabMgr->activeWorkspaceId() == autoSpaceId
                    && tabMgr->activeUrl() == (baseUrl + QStringLiteral("/auth-dashboard"));

                bool const step6Ok = captionsOk && capRedirectBlockedOk && openVisDeniedSpaceOk && openVisDeniedDomainOk && openVisOk;
                reportStep(
                    QStringLiteral("6.embedded-captions-and-open-visible"),
                    step6Ok,
                    QStringLiteral("tracks=%1 transcriptOk=%2 capRedirBlocked=%3 openVisDeniedSpace=%4 openVisDeniedDom=%5 openVisible=%6")
                        .arg(tracks.size())
                        .arg(track0.value(QStringLiteral("transcript")).toString().contains(QStringLiteral("Welcome to Ravel signed-in captions")) ? "true" : "false")
                        .arg(capRedirectBlockedOk ? "true" : "false")
                        .arg(openVisDeniedSpaceOk ? "true" : "false")
                        .arg(openVisDeniedDomainOk ? "true" : "false")
                        .arg(openVisOk ? "true" : "false"));

                // Step 7: Disable automation -> socket unlinked, 0 active jobs, 0 QML warnings, real XDG/runtime untouched
                if (seedTabId >= 0)
                    tabMgr->closeTab(seedTabId);
                config->setAutomationEnabled(false);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const socketCleanedUp = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                bool const zeroActiveJobs = waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 2000);

                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const stateAfter(realUserRavelStateDir);
                bool const stateUntouched = (stateAfter.exists() == realUserStateExistedBefore)
                    && ((!stateAfter.exists()) || stateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                bool runtimeUntouched = true;
                if (!realUserRavelRuntimeDir.isEmpty()) {
                    QFileInfo const rtAfter(realUserRavelRuntimeDir);
                    runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                        && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                }

                QFileInfo const dlAfter(realUserDownloadsDir);
                bool const downloadsUntouched = (dlAfter.exists() == realUserDownloadsExistedBefore)
                    && ((!dlAfter.exists()) || dlAfter.lastModified().toMSecsSinceEpoch() == realUserDownloadsMtimeBefore);

                bool const step7Ok = socketCleanedUp && zeroActiveJobs && qmlWarnings.isEmpty() && cfgUntouched && stateUntouched && runtimeUntouched && downloadsUntouched;
                reportStep(
                    QStringLiteral("7.warnings-isolation-and-cleanup"),
                    step7Ok,
                    QStringLiteral("sockUnlinked=%1 activeJobs=%2 qmlWarnings=%3 cfgUntouched=%4 stateUntouched=%5 rtUntouched=%6 dlUntouched=%7")
                        .arg(socketCleanedUp ? "true" : "false")
                        .arg(authReadService.activeJobCount())
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(stateUntouched ? "true" : "false")
                        .arg(runtimeUntouched ? "true" : "false")
                        .arg(downloadsUntouched ? "true" : "false"));

                if (authFailures > 0) {
                    std::cerr << "ravel-shell: verify-auth-read FAILED (" << authFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-auth-read OK (7/7 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // RAV-54 Step A (`--verify-private-session`): a Sandboxed login survives unloading every
        // Sandboxed tab, and Ravel holds no private session when no Sandboxed Space could use one.
        // Merge gate for later RAV-54 steps (AGENTS.md §4).
        if (verifyPrivateSession && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int keeperFailures = 0;
                int keeperChecks = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    ++keeperChecks;
                    std::cout << "ravel-shell: verify-private-session [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++keeperFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };
                auto settle = [&](int ms) { waitUntil([]() { return false; }, ms); };
                auto applyConfig = [&]() {
                    config->flushPendingWrites();
                    settle(60);
                };
                auto yesNo = [](bool b) { return b ? QStringLiteral("true") : QStringLiteral("false"); };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                if (!tabMgr || !verifyConfigSandboxDir.has_value()) {
                    std::cerr << "ravel-shell: verify-private-session FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }
                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-private-session FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }
                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const setUrl = baseUrl + QStringLiteral("/rav54-set");
                QString const whoUrl = baseUrl + QStringLiteral("/rav54-who");

                auto authRead = [&](QString const& space, QString const& url) -> QJsonObject {
                    QJsonObject result;
                    bool done = false;
                    Ravel::AuthReadRequestParams params;
                    params.space = space;
                    params.url = url;
                    params.timeoutMs = 15000;
                    authReadService.startAuthRead(params, [&](QJsonObject const& res) {
                        result = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 20000);
                    // Each read closes its offscreen view on a later tick; let that happen.
                    waitUntil([&]() { return authReadService.activeJobCount() == 0; }, 5000);
                    return result;
                };
                auto readState = [](QJsonObject const& res) -> QString {
                    QString const text = res.value(QStringLiteral("text")).toString() + res.value(QStringLiteral("markdown")).toString();
                    if (text.contains(QStringLiteral("RAV54-STATE: member-page")))
                        return QStringLiteral("member");
                    if (text.contains(QStringLiteral("RAV54-STATE: guest-page")))
                        return QStringLiteral("guest");
                    return QStringLiteral("error:") + res.value(QStringLiteral("status")).toString() + QLatin1Char('/')
                        + res.value(QStringLiteral("reason")).toString();
                };
                auto sandboxedTabIds = [&]() {
                    QVector<int> ids;
                    for (int row = 0; row < tabMgr->rowCount(); ++row) {
                        int const tid = tabMgr->data(tabMgr->index(row, 0), Ravel::TabManager::TabIdRole).toInt();
                        if (tabMgr->isTabInSandboxedSpace(tid))
                            ids.append(tid);
                    }
                    return ids;
                };
                QString const personalId = tabMgr->activeWorkspaceId();

                // 1. No Sandboxed Space (automation on, Automation Space shared): nothing is held and
                //    no private session exists at all.
                config->setAutomationEnabled(true);
                config->setAutomationSpaceEnabled(true);
                applyConfig();
                QString const autoId = tabMgr->ensureAutomationSpace();
                config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                applyConfig();
                bool const noSandboxNothingHeld = !tabMgr->hasAnySandboxedSpace() && !privateSessionKeeper.isHolding()
                    && !Ravel::PrivateSessionKeeper::privateSessionExists();
                reportStep(QStringLiteral("1.no-sandboxed-space-no-session"), noSandboxNothingHeld,
                    QStringLiteral("sandboxedSpace=%1 held=%2 privateSession=%3 autoSpace=%4")
                        .arg(yesNo(tabMgr->hasAnySandboxedSpace()))
                        .arg(yesNo(privateSessionKeeper.isHolding()))
                        .arg(yesNo(Ravel::PrivateSessionKeeper::privateSessionExists()))
                        .arg(autoId));

                // 2. Held only while needed, and upstream destroys it once released (no view used it yet).
                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                applyConfig();
                bool const heldWhenSandboxed = waitUntil([&]() { return privateSessionKeeper.isHolding(); }, 2000)
                    && Ravel::PrivateSessionKeeper::privateSessionExists();
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                applyConfig();
                bool const releasedWhenShared = waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000)
                    && !Ravel::PrivateSessionKeeper::privateSessionExists();
                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                applyConfig();
                bool const heldAgain = waitUntil([&]() { return privateSessionKeeper.isHolding(); }, 2000);
                // Automation Space turned off: it no longer counts, so nothing is held.
                config->setAutomationSpaceEnabled(false);
                applyConfig();
                bool const releasedWhenAutoSpaceOff = waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                config->setAutomationSpaceEnabled(true);
                applyConfig();
                bool const heldWhenAutoSpaceOn = waitUntil([&]() { return privateSessionKeeper.isHolding(); }, 2000);
                // Automation off: a Sandboxed user Space with no tabs needs nothing; one of its tabs does.
                config->setAutomationEnabled(false);
                applyConfig();
                QString const userSbId = tabMgr->createWorkspace(QStringLiteral("Keeper Sandbox"));
                config->setSpaceLoginsMode(userSbId, QStringLiteral("sandboxed"));
                applyConfig();
                tabMgr->switchWorkspace(personalId);
                settle(60);
                bool const offNoTabsReleased = tabMgr->hasAnySandboxedSpace()
                    && waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                int const userSbTab = tabMgr->createTabInWorkspace(userSbId, whoUrl, false);
                bool const offWithTabHeld = userSbTab >= 0 && waitUntil([&]() { return privateSessionKeeper.isHolding(); }, 2000);
                tabMgr->closeTab(userSbTab);
                bool const offTabClosedReleased = waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                tabMgr->switchWorkspace(personalId);
                tabMgr->deleteWorkspace(userSbId);
                config->setAutomationEnabled(true);
                applyConfig();
                bool const onHeld = waitUntil([&]() { return privateSessionKeeper.isHolding(); }, 2000);
                bool const step2Ok = heldWhenSandboxed && releasedWhenShared && heldAgain && releasedWhenAutoSpaceOff
                    && heldWhenAutoSpaceOn && offNoTabsReleased && offWithTabHeld && offTabClosedReleased && onHeld;
                reportStep(QStringLiteral("2.held-only-while-needed"), step2Ok,
                    QStringLiteral("sandboxed=%1 sharedReleased=%2 again=%3 autoSpaceOff=%4 autoSpaceOn=%5 automationOffNoTabs=%6 automationOffWithTab=%7 tabClosed=%8 automationOn=%9")
                        .arg(yesNo(heldWhenSandboxed), yesNo(releasedWhenShared), yesNo(heldAgain), yesNo(releasedWhenAutoSpaceOff),
                            yesNo(heldWhenAutoSpaceOn), yesNo(offNoTabsReleased), yesNo(offWithTabHeld), yesNo(offTabClosedReleased), yesNo(onHeld)));

                // 3. Sign in by fixture in a Sandboxed (Automation Space) tab, unload every Sandboxed tab,
                //    then read --auth: the login cookie is still sent.
                int const signInTab = tabMgr->createTabInWorkspace(autoId, setUrl, true);
                bool const signedInTab = waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(signInTab);
                    return v && v->hasLivePageView() && !v->isLoading() && v->url().contains(QStringLiteral("/rav54-set"))
                        && v->privateSession();
                }, 8000);
                QJsonObject const readBefore = authRead(autoId, whoUrl);
                QString const stateBefore = readState(readBefore);
                bool const sandboxedRead = readBefore.value(QStringLiteral("logins")).toString() == QStringLiteral("sandboxed");
                auto const sessionBefore = privateSessionKeeper.heldSessionId();

                tabMgr->switchWorkspace(personalId);
                settle(100);
                QVector<int> const sbTabs = sandboxedTabIds();
                for (int tid : sbTabs)
                    tabMgr->unloadTab(tid);
                bool const allUnloaded = !sbTabs.isEmpty() && waitUntil([&]() {
                    for (int tid : sbTabs) {
                        auto* v = tabMgr->webViewForTab(tid);
                        if (!tabMgr->isTabUnloaded(tid) || (v && v->hasLivePageView()))
                            return false;
                    }
                    return authReadService.activeJobCount() == 0;
                }, 8000);
                settle(500);
                // Diagnostic only: references besides the keeper's. With 1 the keeper is the only thing
                // keeping the jar alive; more means something upstream still holds it too.
                unsigned const refsWhileUnloaded = privateSessionKeeper.heldSessionRefCount();
                // References held by upstream alone. On pin 518646bc a private RequestServer keeps one for
                // good, so the jar would outlive its tabs even without the keeper and the cookie check
                // below can't fail on its own. Once upstream holds none, the check is live and a negative
                // control (keeper released -> signed out) proves the keeper is what keeps the login.
                unsigned const upstreamRefs = refsWhileUnloaded > 0 ? refsWhileUnloaded - 1 : 0;
                bool const cookieCheckLive = refsWhileUnloaded > 0 && upstreamRefs == 0;
                QJsonObject const readAfter = authRead(autoId, whoUrl);
                QString const stateAfter = readState(readAfter);
                bool const sameSession = privateSessionKeeper.isHolding() && privateSessionKeeper.heldSessionId() == sessionBefore
                    && privateSessionKeeper.holdsCurrentPrivateSession();
                QString controlDetail = QStringLiteral("skipped (upstream still holds the session)");
                bool controlOk = true;
                if (cookieCheckLive) {
                    privateSessionKeeper.setTabManager(nullptr);
                    privateSessionKeeper.setConfig(nullptr);
                    privateSessionKeeper.refresh();
                    bool const goneWithoutKeeper = !privateSessionKeeper.isHolding()
                        && waitUntil([&]() { return !Ravel::PrivateSessionKeeper::privateSessionExists(); }, 2000);
                    QString const stateWithoutKeeper = readState(authRead(autoId, whoUrl));
                    privateSessionKeeper.setConfig(config);
                    privateSessionKeeper.setTabManager(tabMgr);
                    privateSessionKeeper.refresh();
                    controlOk = goneWithoutKeeper && stateWithoutKeeper == QStringLiteral("guest")
                        && privateSessionKeeper.holdsCurrentPrivateSession();
                    controlDetail = QStringLiteral("sessionGone=%1 readWithoutKeeper=%2")
                                        .arg(yesNo(goneWithoutKeeper), stateWithoutKeeper);
                }
                bool const step3Ok = signedInTab && sandboxedRead && stateBefore == QStringLiteral("member") && allUnloaded
                    && stateAfter == QStringLiteral("member") && sameSession && controlOk;
                reportStep(QStringLiteral("3.login-survives-full-unload"), step3Ok,
                    QStringLiteral("signedInTab=%1 logins=%2 before=%3 sandboxedTabs=%4 allUnloaded=%5 after=%6 sameSessionAndCurrent=%7 sessionRefs=%8 upstreamRefs=%9 cookieCheck=%10 control=%11")
                        .arg(yesNo(signedInTab))
                        .arg(readBefore.value(QStringLiteral("logins")).toString())
                        .arg(stateBefore)
                        .arg(sbTabs.size())
                        .arg(yesNo(allUnloaded))
                        .arg(stateAfter)
                        .arg(yesNo(sameSession))
                        .arg(refsWhileUnloaded)
                        .arg(upstreamRefs)
                        .arg(cookieCheckLive ? QStringLiteral("live") : QStringLiteral("not-live (upstream keeps the jar alive on this pin; keeper checks still apply)"))
                        .arg(controlDetail));

                // 4. Clear Sandbox wipes it: the keeper drops the old jar and the next read is signed out.
                tabMgr->clearSandbox();
                settle(100);
                bool const renewed = privateSessionKeeper.isHolding() && privateSessionKeeper.heldSessionId() != sessionBefore
                    && privateSessionKeeper.holdsCurrentPrivateSession();
                QString const stateAfterClear = readState(authRead(autoId, whoUrl));
                reportStep(QStringLiteral("4.clear-sandbox-drops-old-jar"), renewed && stateAfterClear == QStringLiteral("guest"),
                    QStringLiteral("renewed=%1 afterClear=%2").arg(yesNo(renewed)).arg(stateAfterClear));

                // 5. No Sandboxed Space left: nothing is held.
                tabMgr->closeTab(signInTab);
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                applyConfig();
                bool const finalReleased = !tabMgr->hasAnySandboxedSpace()
                    && waitUntil([&]() { return !privateSessionKeeper.isHolding(); }, 2000);
                reportStep(QStringLiteral("5.released-without-sandboxed-space"), finalReleased,
                    QStringLiteral("sandboxedSpace=%1 held=%2 upstreamStillHasOne=%3 (informational)")
                        .arg(yesNo(tabMgr->hasAnySandboxedSpace()))
                        .arg(yesNo(privateSessionKeeper.isHolding()))
                        .arg(yesNo(Ravel::PrivateSessionKeeper::privateSessionExists())));

                reportStep(QStringLiteral("6.qml-warnings"), qmlWarnings.isEmpty(),
                    QStringLiteral("warnings=%1").arg(qmlWarnings.size()));

                if (keeperFailures > 0) {
                    std::cerr << "ravel-shell: verify-private-session FAILED (" << keeperFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-private-session OK (" << keeperChecks << "/" << keeperChecks
                              << " checks passed)\n"
                              << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-11b offscreen interactive Agent Bridge verification (`--verify-agent-bridge`):
        // Proves all 6 checks: kill switch, read-only vs full-control + domain guards, full interactive
        // snapshot/fill/type/click/key/wait/console/screenshot + password redaction + Agent Rim/Pill UI + CAPTCHA,
        // 1-click Pause & Take Over, split/switch_space/sleep_tab, and zero warnings / strict isolation.
        if (verifyAgentBridge && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int abFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-agent-bridge [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++abFailures;
                };
                auto waitUntil = [](std::function<bool()> const& pred, int maxMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < maxMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        ::usleep(10000);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };
                qint64 nextReqId = 1;
                auto sendAutomationJson = [&](QJsonObject const& cmdObj, int timeoutMs = 15000) -> QJsonObject {
                    QJsonObject env;
                    env.insert(QStringLiteral("version"), 1);
                    env.insert(QStringLiteral("id"), nextReqId++);
                    env.insert(QStringLiteral("command"), cmdObj);
                    QByteArray const line = QJsonDocument(env).toJson(QJsonDocument::Compact);
                    std::atomic<bool> done { false };
                    QByteArray respBytes;
                    QString err;
                    QString const sockCopy = activeAutomationSocketPath;
                    std::thread worker([&, sockCopy, line, timeoutMs]() {
                        Ravel::AutomationServer::sendRawRequest(sockCopy, line, respBytes, &err, timeoutMs);
                        done.store(true, std::memory_order_release);
                    });
                    waitUntil([&]() { return done.load(std::memory_order_acquire); }, timeoutMs + 2000);
                    if (worker.joinable())
                        worker.join();
                    QJsonParseError pe {};
                    QJsonDocument const doc = QJsonDocument::fromJson(respBytes, &pe);
                    if (pe.error != QJsonParseError::NoError || !doc.isObject())
                        return QJsonObject { { QStringLiteral("_transport_error"), err } };
                    QJsonObject const res = doc.object().value(QStringLiteral("result")).toObject();
                    if (res.value(QStringLiteral("payload")).isObject())
                        return res.value(QStringLiteral("payload")).toObject();
                    return res;
                };
                // The bridge may answer after callDirect gave up (a command parked on a DNS
                // lookup); the shared state keeps a late answer from writing into a dead frame.
                auto callDirect = [&](QString const& cmdType, QJsonObject const& cmdObj, int maxMs = 2000) -> QJsonObject {
                    struct DirectResult {
                        QJsonObject res;
                        bool done { false };
                    };
                    auto state = std::make_shared<DirectResult>();
                    agentBridgeService.handleCommand(cmdType, cmdObj, [state](QJsonObject const& r) {
                        state->res = r;
                        state->done = true;
                    });
                    waitUntil([state]() { return state->done; }, maxMs);
                    return state->res;
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                if (!tabMgr || !webCanvas || !verifyConfigSandboxDir.has_value() || activeAutomationSocketPath.isEmpty()) {
                    std::cerr << "ravel-shell: verify-agent-bridge FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }
                std::function<QQuickItem*(QQuickItem*, QString const&)> findVisualItem = [&](QQuickItem* item, QString const& objName) -> QQuickItem* {
                    if (!item)
                        return nullptr;
                    if (item->objectName() == objName)
                        return item;
                    for (QQuickItem* child : item->childItems()) {
                        if (auto* hit = findVisualItem(child, objName))
                            return hit;
                    }
                    return nullptr;
                };
                std::function<bool(QQuickItem*)> anyVisibleAgentChrome = [&](QQuickItem* item) -> bool {
                    if (!item)
                        return false;
                    if ((item->objectName().startsWith(QStringLiteral("agentRim_"))
                            || item->objectName().startsWith(QStringLiteral("agentControlPill_")))
                        && item->isVisible()) {
                        return true;
                    }
                    for (QQuickItem* child : item->childItems()) {
                        if (anyVisibleAgentChrome(child))
                            return true;
                    }
                    return false;
                };
                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-agent-bridge FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }
                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const agentAppUrl = baseUrl + QStringLiteral("/agent-app");
                QString const splitUrl = baseUrl + QStringLiteral("/agent-split");
                QString const captchaUrl = baseUrl + QStringLiteral("/auth-captcha");
                QString const foreignUrl = QStringLiteral("http://localhost:%1/foreign-secret").arg(verifyPeekHttpServer.port());

                // Check 1: Kill switch (automation.enabled = false -> blocks tabs/snapshot/click/fill, zero socket, zero rim)
                bool const initiallyDisabled = !config->automationEnabled();
                bool const noSocketInitially = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                bool allDisabledDenied = true;
                for (QString const& cmd : QStringList { QStringLiteral("tabs"), QStringLiteral("snapshot"), QStringLiteral("click"), QStringLiteral("fill") }) {
                    QJsonObject const r = callDirect(cmd, QJsonObject { { QStringLiteral("type"), cmd } });
                    if (r.value(QStringLiteral("status")).toString() != QStringLiteral("denied")
                        || r.value(QStringLiteral("reason")).toString() != QStringLiteral("automation_disabled")) {
                        allDisabledDenied = false;
                    }
                }
                bool const anyRimVisibleWhenDisabled = anyVisibleAgentChrome(webCanvas);
                bool const check1Ok = initiallyDisabled && noSocketInitially && allDisabledDenied && !anyRimVisibleWhenDisabled;
                reportStep(
                    QStringLiteral("1.kill-switch"),
                    check1Ok,
                    QStringLiteral("disabled=%1 noSocket=%2 allDenied=%3 anyRimVisible=%4")
                        .arg(initiallyDisabled ? "true" : "false")
                        .arg(noSocketInitially ? "true" : "false")
                        .arg(allDisabledDenied ? "true" : "false")
                        .arg(anyRimVisibleWhenDisabled ? "true" : "false"));

                // Check 2: Read-only vs Full-control + domain & ravel://settings & eval guards
                QString const roSpaceId = tabMgr->createWorkspace(QStringLiteral("ReadOnlySpace"));
                QString const fullSpaceId = tabMgr->createWorkspace(QStringLiteral("FullControlSpace"));
                config->setSpaceAutomationTrust(roSpaceId, QStringLiteral("read-only"));
                config->addSpaceAutomationDomain(roSpaceId, QStringLiteral("127.0.0.1"));
                config->setSpaceAutomationTrust(fullSpaceId, QStringLiteral("full-control"));
                config->addSpaceAutomationDomain(fullSpaceId, QStringLiteral("127.0.0.1"));
                config->setAutomationEnabled(true);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

                tabMgr->switchWorkspace(roSpaceId);
                int const roTabId = tabMgr->createTabInWorkspace(roSpaceId, agentAppUrl, true);
                auto waitTabReady = [&](int tid, QString const& expectedSubstr) -> bool {
                    return waitUntil([&]() {
                        auto* v = tabMgr->webViewForTab(tid);
                        return v && v->hasLivePageView() && !v->isLoading()
                            && v->url().contains(expectedSubstr);
                    }, 8000);
                };
                bool const roLoaded = waitTabReady(roTabId, QStringLiteral("/agent-app"));
                waitUntil([]() { return false; }, 120);

                QJsonObject const roTabs = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("tabs") },
                    { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") },
                });
                QJsonObject const roSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), roTabId },
                });
                bool roMutationsBlocked = true;
                for (QJsonObject const& mutCmd : std::vector<QJsonObject> {
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("selector"), QStringLiteral("#submit-btn") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("selector"), QStringLiteral("#username") }, { QStringLiteral("value"), QStringLiteral("x") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("type") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("text"), QStringLiteral("x") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("key"), QStringLiteral("Enter") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("split") }, { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") }, { QStringLiteral("url"), splitUrl } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("switch_space") }, { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") } },
                     }) {
                    QJsonObject const mr = sendAutomationJson(mutCmd);
                    if (mr.value(QStringLiteral("status")).toString() != QStringLiteral("denied")
                        || mr.value(QStringLiteral("reason")).toString() != QStringLiteral("read_only_violation")) {
                        roMutationsBlocked = false;
                    }
                }
                QJsonObject const evalDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("eval") },
                    { QStringLiteral("space"), fullSpaceId },
                    { QStringLiteral("script"), QStringLiteral("1+1") },
                });
                bool const evalBlocked = evalDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && evalDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("eval_disabled");

                int const foreignTabId = tabMgr->createTabInWorkspace(roSpaceId, foreignUrl, true);
                waitTabReady(foreignTabId, QStringLiteral("/foreign-secret"));
                QJsonObject const foreignSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), foreignTabId },
                });
                int const settingsTabId = tabMgr->openSettings(QStringLiteral("automation"), fullSpaceId);
                QJsonObject const settingsSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), settingsTabId },
                });
                QJsonObject const settingsShot = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), settingsTabId },
                });
                bool const check2Ok = roLoaded
                    && roTabs.value(QStringLiteral("ok")).toBool(false)
                    && roSnap.value(QStringLiteral("ok")).toBool(false)
                    && !roSnap.value(QStringLiteral("elements")).toArray().isEmpty()
                    && roMutationsBlocked
                    && evalBlocked
                    && foreignSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && settingsSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && settingsShot.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");
                reportStep(
                    QStringLiteral("2.read-only-and-domain-guards"),
                    check2Ok,
                    QStringLiteral("roLoaded=%1 roSnapOk=%2 roMutBlocked=%3 evalBlocked=%4 foreign=%5 settings=%6")
                        .arg(roLoaded ? "true" : "false")
                        .arg(roSnap.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(roMutationsBlocked ? "true" : "false")
                        .arg(evalBlocked ? "true" : "false")
                        .arg(foreignSnap.value(QStringLiteral("reason")).toString())
                        .arg(settingsSnap.value(QStringLiteral("reason")).toString()));

                // Check 3: Full interactive workflow on full-control Space + password redaction + PNG screenshot + Agent Rim/Pill + CAPTCHA
                tabMgr->switchWorkspace(fullSpaceId);
                int const fullTabId = tabMgr->createTabInWorkspace(fullSpaceId, agentAppUrl, true);
                bool const fullLoaded = waitTabReady(fullTabId, QStringLiteral("/agent-app"));
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(fullTabId);
                    return v && (!v->lastFrameImage().isNull() || v->hasFrame());
                }, 4000);

                QJsonObject const snap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                QByteArray const snapRaw = QJsonDocument(snap).toJson(QJsonDocument::Compact);
                bool const pwdNeverLeaked = !snapRaw.contains("TopSecretPass123!");
                QString usernameRef;
                QString submitRef;
                bool sawRedactedPwd = false;
                for (QJsonValue const& v : snap.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    QString const tag = el.value(QStringLiteral("tag")).toString();
                    QString const inType = el.value(QStringLiteral("input_type")).toString();
                    if (tag == QStringLiteral("input") && inType == QStringLiteral("text") && usernameRef.isEmpty())
                        usernameRef = el.value(QStringLiteral("ref")).toString();
                    if (tag == QStringLiteral("input") && inType == QStringLiteral("password"))
                        sawRedactedPwd = el.value(QStringLiteral("redacted")).toBool(false)
                            && el.value(QStringLiteral("value")).toString() == QStringLiteral("[redacted]")
                            && !el.contains(QStringLiteral("value_length"));
                    if (tag == QStringLiteral("button") && submitRef.isEmpty())
                        submitRef = el.value(QStringLiteral("ref")).toString();
                }

                QJsonObject const fillRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), usernameRef },
                    { QStringLiteral("value"), QStringLiteral("AdaLovelace") },
                });
                QJsonObject const typeRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("type") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("!") },
                });
                QJsonObject const clickRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), submitRef },
                });
                QJsonObject const waitRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("saved:AdaLovelace!") },
                    { QStringLiteral("timeout_ms"), 3000 },
                });
                QJsonObject const keyOkRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("key") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("key"), QStringLiteral("Enter") },
                });
                QJsonObject const keyBadRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("key") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("key"), QStringLiteral("Alt+F4") },
                });
                QJsonObject const consoleRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                QJsonObject const shotRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                QByteArray const pngBytes = QByteArray::fromBase64(shotRes.value(QStringLiteral("png_base64")).toString().toLatin1());
                bool const validPng = pngBytes.size() > 32 && pngBytes.startsWith(QByteArrayLiteral("\x89PNG\r\n\x1a\n"));

                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                auto* agentRim = findVisualItem(webCanvas, QStringLiteral("agentRim_%1").arg(fullTabId));
                auto* agentPill = findVisualItem(webCanvas, QStringLiteral("agentControlPill_%1").arg(fullTabId));
                auto* pauseBtn = findVisualItem(webCanvas, QStringLiteral("agentPauseButton_%1").arg(fullTabId));
                auto* takeOverBtn = findVisualItem(webCanvas, QStringLiteral("agentTakeOverButton_%1").arg(fullTabId));
                bool const rimAndPillVisible = agentRim && agentRim->isVisible()
                    && agentPill && agentPill->isVisible()
                    && pauseBtn && pauseBtn->isVisible()
                    && takeOverBtn && takeOverBtn->isVisible();

                // CAPTCHA guard check
                int const captchaTabId = tabMgr->createTabInWorkspace(fullSpaceId, captchaUrl, true);
                waitTabReady(captchaTabId, QStringLiteral("/auth-captcha"));
                waitUntil([]() { return false; }, 100);
                QJsonObject const capSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), captchaTabId },
                });
                QJsonObject const capClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), captchaTabId },
                    { QStringLiteral("selector"), QStringLiteral("main") },
                });
                bool const captchaBlocked = capSnap.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && capSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                    && capClick.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && capClick.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha");

                tabMgr->activateTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                bool const check3Ok = fullLoaded
                    && snap.value(QStringLiteral("ok")).toBool(false)
                    && pwdNeverLeaked && sawRedactedPwd
                    && !usernameRef.isEmpty() && !submitRef.isEmpty()
                    && fillRes.value(QStringLiteral("ok")).toBool(false)
                    && typeRes.value(QStringLiteral("ok")).toBool(false)
                    && clickRes.value(QStringLiteral("ok")).toBool(false)
                    && waitRes.value(QStringLiteral("ok")).toBool(false)
                    && keyOkRes.value(QStringLiteral("ok")).toBool(false)
                    && keyBadRes.value(QStringLiteral("reason")).toString() == QStringLiteral("invalid_key")
                    && consoleRes.value(QStringLiteral("ok")).toBool(false)
                    && validPng
                    && rimAndPillVisible
                    && captchaBlocked;
                reportStep(
                    QStringLiteral("3.full-control-interactive-and-rim"),
                    check3Ok,
                    QStringLiteral("pwdRedacted=%1 fill=%2 click=%3 wait=%4 pngBytes=%5 rimVisible=%6 captcha=%7")
                        .arg((pwdNeverLeaked && sawRedactedPwd) ? "true" : "false")
                        .arg(fillRes.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(clickRes.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(waitRes.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(pngBytes.size())
                        .arg(rimAndPillVisible ? "true" : "false")
                        .arg(captchaBlocked ? "true" : "false"));

                // Check 3b (RAV-57 M6): downloads the agent's page tried after its first one are
                // reported in the agent's command results (downloads_blocked), for that tab only.
                {
                    auto* guard = Ravel::DownloadGuard::instance();
                    int const viewKey = guard->viewKeyFor(tabMgr->webViewForTab(fullTabId));
                    guard->gateForTesting().addAgentBlockedForTesting(viewKey, 3);
                    QJsonObject const waitBlocked = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), fullTabId },
                        { QStringLiteral("text"), QStringLiteral("saved:AdaLovelace!") },
                        { QStringLiteral("timeout_ms"), 2000 },
                    });
                    QJsonObject const tabsBlocked = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("tabs") } });
                    int listedForAgent = -1;
                    int listedElsewhere = 0;
                    for (QJsonValue const& v : tabsBlocked.value(QStringLiteral("tabs")).toArray()) {
                        QJsonObject const item = v.toObject();
                        if (item.value(QStringLiteral("tab_id")).toInt(-1) == fullTabId)
                            listedForAgent = item.value(QStringLiteral("downloads_blocked")).toInt(0);
                        else if (item.contains(QStringLiteral("downloads_blocked")))
                            ++listedElsewhere;
                    }
                    guard->gateForTesting().noteUserNavigation(viewKey, 0);
                    QJsonObject const waitClean = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), fullTabId },
                        { QStringLiteral("text"), QStringLiteral("saved:AdaLovelace!") },
                        { QStringLiteral("timeout_ms"), 2000 },
                    });
                    bool const check3bOk = viewKey > 0
                        && waitBlocked.value(QStringLiteral("ok")).toBool(false)
                        && waitBlocked.value(QStringLiteral("downloads_blocked")).toInt(0) == 3
                        && listedForAgent == 3 && listedElsewhere == 0
                        && waitClean.value(QStringLiteral("ok")).toBool(false)
                        && !waitClean.contains(QStringLiteral("downloads_blocked"));
                    reportStep(QStringLiteral("3b.downloads-blocked-in-agent-results"), check3bOk,
                        QStringLiteral("view=%1 wait=%2 tabs=%3 elsewhere=%4 afterNewPage=%5")
                            .arg(viewKey)
                            .arg(waitBlocked.value(QStringLiteral("downloads_blocked")).toInt(0))
                            .arg(listedForAgent)
                            .arg(listedElsewhere)
                            .arg(waitClean.contains(QStringLiteral("downloads_blocked")) ? "present" : "absent"));
                }

                // Check 4: 1-click Pause and Take Over
                tabMgr->pauseAgentOnTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                QJsonObject const pausedClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), submitRef },
                });
                QJsonObject const pausedFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), usernameRef },
                    { QStringLiteral("value"), QStringLiteral("Blocked") },
                });
                tabMgr->resumeAgentOnTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                QJsonObject const resumedFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), usernameRef },
                    { QStringLiteral("value"), QStringLiteral("Resumed") },
                });

                tabMgr->takeOverAgentTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const rimClearedAfterTakeOver = !tabMgr->isTabAgentActive(fullTabId)
                    && (!agentRim || !agentRim->isVisible())
                    && (!agentPill || !agentPill->isVisible());
                QJsonObject const takenOverClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), submitRef },
                });
                bool const check4Ok = pausedClick.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && pausedFill.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && resumedFill.value(QStringLiteral("ok")).toBool(false)
                    && rimClearedAfterTakeOver
                    && takenOverClick.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && takenOverClick.value(QStringLiteral("taken_over")).toBool(false);
                reportStep(
                    QStringLiteral("4.pause-and-take-over"),
                    check4Ok,
                    QStringLiteral("pausedClick=%1 pausedFill=%2 resumedOk=%3 rimCleared=%4 takenOver=%5")
                        .arg(pausedClick.value(QStringLiteral("reason")).toString())
                        .arg(pausedFill.value(QStringLiteral("reason")).toString())
                        .arg(resumedFill.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(rimClearedAfterTakeOver ? "true" : "false")
                        .arg(takenOverClick.value(QStringLiteral("reason")).toString()));

                // Check 5: split, switch_space, and sleep_tab (RAV-42 G1/G2: never switch user's active Space)
                tabMgr->switchWorkspace(roSpaceId);
                QJsonObject const swRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("switch_space") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                });
                bool const switchedOk = !swRes.value(QStringLiteral("ok")).toBool(true)
                    && swRes.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && swRes.value(QStringLiteral("reason")).toString() == QStringLiteral("user_switch_required")
                    && swRes.value(QStringLiteral("attention_requested")).toBool(false)
                    && tabMgr->spaceNeedsAttention(fullSpaceId)
                    && tabMgr->activeWorkspaceId() == roSpaceId;

                int const baseSplitTab = tabMgr->createTabInWorkspace(fullSpaceId, agentAppUrl, false);
                waitTabReady(baseSplitTab, QStringLiteral("/agent-app"));
                QJsonObject const splitRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("split") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                    { QStringLiteral("tab_id"), baseSplitTab },
                    { QStringLiteral("url"), splitUrl },
                });
                int const splitNewTabId = splitRes.value(QStringLiteral("tab_id")).toInt(-1);
                auto const* splitNewTab = tabMgr->tabById(splitNewTabId);
                bool const splitOk = splitRes.value(QStringLiteral("ok")).toBool(false)
                    && splitNewTabId >= 0
                    && !splitRes.value(QStringLiteral("split_group_id")).toString().isEmpty()
                    && splitNewTab && splitNewTab->splitGroupId == splitRes.value(QStringLiteral("split_group_id")).toString()
                    && tabMgr->activeWorkspaceId() == roSpaceId;

                QJsonObject const sleepRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                    { QStringLiteral("tab_id"), splitNewTabId },
                });
                QString const sleptState = sleepRes.value(QStringLiteral("lifecycle_state")).toString();
                bool const sleepOk = sleepRes.value(QStringLiteral("ok")).toBool(false)
                    && !tabMgr->isTabAgentActive(splitNewTabId)
                    && (sleptState == QStringLiteral("frozen") || sleptState == QStringLiteral("discarded")
                        || !sleepRes.value(QStringLiteral("is_loaded")).toBool(true));

                // RAV-48 soak bug 8: an Always-awake tab is refused (denied: always_awake) and
                // stays awake, instead of a "frozen" answer for a tab that never sleeps.
                int const awakeTab = tabMgr->createTabInWorkspace(fullSpaceId, agentAppUrl + QStringLiteral("?always-awake"), false);
                waitTabReady(awakeTab, QStringLiteral("/agent-app"));
                tabMgr->setTabSleepLevel(awakeTab, QStringLiteral("always-awake"));
                QJsonObject const awakeRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                    { QStringLiteral("tab_id"), awakeTab },
                });
                auto const* awakeAfter = tabMgr->tabById(awakeTab);
                bool const awakeOk = awakeRes.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && awakeRes.value(QStringLiteral("reason")).toString() == QStringLiteral("always_awake")
                    && awakeAfter && awakeAfter->isLoaded && tabMgr->tabLifecycleState(awakeTab) != QStringLiteral("frozen");

                bool const check5Ok = switchedOk && splitOk && sleepOk && awakeOk;
                reportStep(
                    QStringLiteral("5.split-switch-space-and-sleep-tab"),
                    check5Ok,
                    QStringLiteral("attentionNotSwitched=%1 splitTab=%2 stayedInSpace=%3 sleepState=%4 alwaysAwake=%5/%6 state=%7")
                        .arg(switchedOk ? "true" : "false")
                        .arg(splitNewTabId)
                        .arg(tabMgr->activeWorkspaceId() == roSpaceId ? "true" : "false")
                        .arg(sleptState)
                        .arg(awakeRes.value(QStringLiteral("status")).toString(), awakeRes.value(QStringLiteral("reason")).toString(),
                            tabMgr->tabLifecycleState(awakeTab)));

                // Check 6 (Opus 5.5 security hardening regressions: M1-M4, S1-S3, Quick Nits)
                QString const sensitiveUrl = baseUrl + QStringLiteral("/agent-sensitive");
                QString const hostileUrl = baseUrl + QStringLiteral("/agent-hostile");
                QString const foreignConsoleUrl = QStringLiteral("http://localhost:%1/foreign-console?session_token=SUPERSECRET").arg(verifyPeekHttpServer.port());

                // M2 + M4 + S1: foreign-origin tab with secret query & console log
                int const foreignBankTabId = tabMgr->createTabInWorkspace(fullSpaceId, foreignConsoleUrl, true);
                waitTabReady(foreignBankTabId, QStringLiteral("/foreign-console"));
                waitUntil([]() { return false; }, 120);

                // S1: tabs must omit non-allowlisted tab & never leak SUPERSECRET or Bank statement; denial must not leak URL
                QJsonObject const s1Tabs = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("tabs") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                });
                QByteArray const s1TabsRaw = QJsonDocument(s1Tabs).toJson(QJsonDocument::Compact);
                QJsonObject const s1DeniedSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), foreignBankTabId },
                });
                QByteArray const s1DeniedRaw = QJsonDocument(s1DeniedSnap).toJson(QJsonDocument::Compact);
                bool const s1Ok = !s1TabsRaw.contains("SUPERSECRET")
                    && !s1TabsRaw.contains("Bank statement")
                    && s1DeniedSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && !s1DeniedRaw.contains("SUPERSECRET")
                    && !s1DeniedRaw.contains("localhost");

                // M4: sleep_tab must reject non-allowlisted tab and leave it loaded/awake
                QJsonObject const m4SleepDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                    { QStringLiteral("tab_id"), foreignBankTabId },
                });
                auto const* foreignTabAfterSleep = tabMgr->tabById(foreignBankTabId);
                bool const m4Ok = m4SleepDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && foreignTabAfterSleep && foreignTabAfterSleep->isLoaded;

                // M2: navigate same tab from foreign origin to allowlisted origin -> console MUST NOT leak foreign log;
                // also verify off Space retains 0 console entries.
                tabMgr->activateTab(foreignBankTabId);
                tabMgr->navigateActive(agentAppUrl);
                waitTabReady(foreignBankTabId, QStringLiteral("/agent-app"));
                waitUntil([]() { return false; }, 120);
                QJsonObject const m2Console = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), foreignBankTabId },
                });
                QByteArray const m2ConsoleRaw = QJsonDocument(m2Console).toJson(QJsonDocument::Compact);
                QString const offSpaceId = tabMgr->createWorkspace(QStringLiteral("OffSpace"));
                int const offTabId = tabMgr->createTabInWorkspace(offSpaceId, agentAppUrl, true);
                waitTabReady(offTabId, QStringLiteral("/agent-app"));
                waitUntil([]() { return false; }, 120);
                auto* offView = tabMgr->webViewForTab(offTabId);
                bool const m2Ok = m2Console.value(QStringLiteral("ok")).toBool(false)
                    && !m2ConsoleRaw.contains("FOREIGN_ORIGIN_CONSOLE_SECRET")
                    && (!offView || offView->consoleMessages().isEmpty());

                // M3: all sensitive input types (current-password, one-time-code, cc-number, cc-csc, toggled password->text, passcode)
                tabMgr->switchWorkspace(fullSpaceId);
                int const sensTabId = tabMgr->createTabInWorkspace(fullSpaceId, sensitiveUrl, true);
                waitTabReady(sensTabId, QStringLiteral("/agent-sensitive"));
                waitUntil([]() { return false; }, 100);
                QJsonObject const sensSnap1 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), sensTabId },
                });
                QJsonObject const toggleClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), sensTabId },
                    { QStringLiteral("selector"), QStringLiteral("#toggle-show-pw") },
                });
                QJsonObject const sensSnap2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), sensTabId },
                });
                QByteArray const sensRaw = QJsonDocument(sensSnap2).toJson(QJsonDocument::Compact);
                bool const m3NoSecretLeak = !sensRaw.contains("CurPassSecret99!")
                    && !sensRaw.contains("847291")
                    && !sensRaw.contains("4111222233334444")
                    && !sensRaw.contains("739")
                    && !sensRaw.contains("ToggledPwSecret77")
                    && !sensRaw.contains("ShownPasscode88")
                    && !sensRaw.contains("EXP-SECRET-11")
                    && !sensRaw.contains("LabelOnlySecret55");
                int redactedInputCount = 0;
                bool anySensitiveHasLength = false;
                for (QJsonValue const& v : sensSnap2.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    QString const tag = el.value(QStringLiteral("tag")).toString();
                    if (tag == QStringLiteral("input") || tag == QStringLiteral("select")) {
                        if (el.value(QStringLiteral("redacted")).toBool(false)
                            && el.value(QStringLiteral("value")).toString() == QStringLiteral("[redacted]")) {
                            ++redactedInputCount;
                        }
                        if (el.contains(QStringLiteral("value_length")))
                            anySensitiveHasLength = true;
                    }
                }
                QJsonObject const sensFillDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), sensTabId },
                    { QStringLiteral("selector"), QStringLiteral("#otp-code") },
                    { QStringLiteral("value"), QStringLiteral("999999") },
                });
                bool const m3Ok = sensSnap1.value(QStringLiteral("ok")).toBool(false)
                    && toggleClick.value(QStringLiteral("ok")).toBool(false)
                    && sensSnap2.value(QStringLiteral("ok")).toBool(false)
                    && m3NoSecretLeak
                    && redactedInputCount == 8
                    && !anySensitiveHasLength
                    && sensFillDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("sensitive_field_blocked");

                // S2: hostile JS overriding String / String.prototype.toLowerCase still works via strict location.hostname check
                int const hostileTabId = tabMgr->createTabInWorkspace(fullSpaceId, hostileUrl, true);
                waitTabReady(hostileTabId, QStringLiteral("/agent-hostile"));
                waitUntil([]() { return false; }, 100);
                QJsonObject const hostileSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), hostileTabId },
                });
                bool const s2Ok = hostileSnap.value(QStringLiteral("ok")).toBool(false)
                    && !hostileSnap.value(QStringLiteral("elements")).toArray().isEmpty();

                // Quick Nit: split must validate allowlist BEFORE switching workspace
                tabMgr->switchWorkspace(roSpaceId);
                QJsonObject const badSplitRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("split") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                    { QStringLiteral("url"), foreignUrl },
                });
                bool const splitNitOk = badSplitRes.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && tabMgr->activeWorkspaceId() == roSpaceId;

                // M1 + S3: rapid concurrent waits cancelled immediately on Pause and cancelAll with 0 UAF + user clearAgentTakeOver
                tabMgr->switchWorkspace(fullSpaceId);
                tabMgr->clearAgentTakeOver(fullTabId);
                QJsonObject waitCancelled1, waitCancelled2, waitCancelled3;
                bool doneW1 = false, doneW2 = false, doneW3 = false;
                QJsonObject const neverWaitCmd {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#never-appears-m1") },
                    { QStringLiteral("timeout_ms"), 5000 },
                };
                agentBridgeService.handleCommand(QStringLiteral("wait"), neverWaitCmd, [&](QJsonObject const& r) {
                    waitCancelled1 = r;
                    doneW1 = true;
                });
                agentBridgeService.handleCommand(QStringLiteral("wait"), neverWaitCmd, [&](QJsonObject const& r) {
                    waitCancelled2 = r;
                    doneW2 = true;
                });
                waitUntil([]() { return false; }, 80);
                tabMgr->pauseAgentOnTab(fullTabId);
                waitUntil([&]() { return doneW1 && doneW2; }, 1500);
                bool const s3ImmediateCancel = doneW1 && doneW2
                    && waitCancelled1.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && waitCancelled2.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && agentBridgeService.pendingOpCount() == 0;

                tabMgr->resumeAgentOnTab(fullTabId);
                agentBridgeService.handleCommand(QStringLiteral("wait"), neverWaitCmd, [&](QJsonObject const& r) {
                    waitCancelled3 = r;
                    doneW3 = true;
                });
                waitUntil([]() { return false; }, 60);
                agentBridgeService.cancelAll();
                waitUntil([&]() { return doneW3; }, 1000);
                // Process events so any late JS eval / timer callbacks fire and are cleanly dropped (0 UAF).
                waitUntil([]() { return false; }, 220);
                QJsonObject const afterClearFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#username") },
                    { QStringLiteral("value"), QStringLiteral("a%2Fb") },
                });
                QJsonObject const pctClick1 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                });
                QJsonObject const pctWait1 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("saved:a%2Fb") },
                    { QStringLiteral("timeout_ms"), 2000 },
                });
                QJsonObject const pctFill2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#username") },
                    { QStringLiteral("value"), QStringLiteral("x%1y") },
                });
                QJsonObject const pctClick2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                });
                QJsonObject const pctWait2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("saved:x%1y") },
                    { QStringLiteral("timeout_ms"), 2000 },
                });
                QJsonObject const pctSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                bool pctVerbatimSnap = false;
                for (QJsonValue const& v : pctSnap.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("input")
                        && el.value(QStringLiteral("input_type")).toString() == QStringLiteral("text")
                        && el.value(QStringLiteral("value")).toString() == QStringLiteral("x%1y")) {
                        pctVerbatimSnap = true;
                    }
                }
                bool const pctRoundTripOk = afterClearFill.value(QStringLiteral("ok")).toBool(false)
                    && pctClick1.value(QStringLiteral("ok")).toBool(false)
                    && pctWait1.value(QStringLiteral("ok")).toBool(false)
                    && pctFill2.value(QStringLiteral("ok")).toBool(false)
                    && pctClick2.value(QStringLiteral("ok")).toBool(false)
                    && pctWait2.value(QStringLiteral("ok")).toBool(false)
                    && pctVerbatimSnap;
                bool const m1S3Ok = s3ImmediateCancel
                    && doneW3
                    && waitCancelled3.value(QStringLiteral("reason")).toString() == QStringLiteral("shell_not_running")
                    && agentBridgeService.pendingOpCount() == 0
                    && pctRoundTripOk;

                bool const check6RegOk = s1Ok && m4Ok && m2Ok && m3Ok && s2Ok && splitNitOk && m1S3Ok;
                reportStep(
                    QStringLiteral("6.security-hardening-regressions"),
                    check6RegOk,
                    QStringLiteral("M1_S3=%1 pctVerbatim=%2 M2=%3 M3=%4(redacted=%5) M4=%6 S1=%7 S2=%8 splitNit=%9")
                        .arg(m1S3Ok ? "true" : "false")
                        .arg(pctRoundTripOk ? "true" : "false")
                        .arg(m2Ok ? "true" : "false")
                        .arg(m3Ok ? "true" : "false")
                        .arg(redactedInputCount)
                        .arg(m4Ok ? "true" : "false")
                        .arg(s1Ok ? "true" : "false")
                        .arg(s2Ok ? "true" : "false")
                        .arg(splitNitOk ? "true" : "false"));

                // Check 8 (RAV-42 §6.2): Simultaneous background Agent Space — zero Space/tab/focus theft,
                // hidden offscreen screenshot distinct from user's Personal frame, negative cases, popup & window.focus guards.
                QString const personalId = QStringLiteral("default");
                QString const autoId = tabMgr->ensureAutomationSpace();
                config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                config->setSpaceAutomationAllowAuth(autoId, true);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                // Close any leftover agentOpened tabs from prior steps so the 8-tab cap starts clean.
                QVector<int> leftoverAgentTabs;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.agentOpened)
                        leftoverAgentTabs.append(t.id);
                }
                for (int tid : leftoverAgentTabs)
                    tabMgr->closeTab(tid);

                tabMgr->switchWorkspace(personalId);
                QString const personalUrl = baseUrl + QStringLiteral("/personal");
                int const personalTabId = tabMgr->createTabInWorkspace(personalId, personalUrl, true);
                bool const personalLoaded = waitTabReady(personalTabId, QStringLiteral("/personal"));
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(personalTabId);
                    return v && (!v->captureDisplayedFrameImage().isNull() || v->hasFrame());
                }, 4000);
                tabMgr->focusActiveWebView();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* personalView = tabMgr->webViewForTab(personalTabId);
                QQuickItem* const focusBefore = quickWin ? quickWin->activeFocusItem() : nullptr;
                int const activeTabBefore = tabMgr->activeTabId();
                QByteArray personalFrameHash;
                if (personalView) {
                    QImage const pImg = personalView->captureDisplayedFrameImage();
                    if (!pImg.isNull()) {
                        QByteArray pPng;
                        QBuffer pBuf(&pPng);
                        pBuf.open(QIODevice::WriteOnly);
                        pImg.save(&pBuf, "PNG");
                        personalFrameHash = QCryptographicHash::hash(pPng, QCryptographicHash::Sha256);
                    }
                }

                auto checkUserInvariants = [&]() -> bool {
                    return tabMgr->activeWorkspaceId() == personalId
                        && tabMgr->activeTabId() == activeTabBefore
                        && (!quickWin || quickWin->activeFocusItem() == focusBefore)
                        && (!personalView || personalView->hasActiveFocus());
                };

                bool invariantsHeld = personalLoaded && checkUserInvariants();

                // open_tab with NO space -> defaults to Automation, never switches Space or focus.
                QJsonObject const openBgRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), agentAppUrl },
                });
                int const bgTabId = openBgRes.value(QStringLiteral("tab_id")).toInt(-1);
                bool const openBgOk = openBgRes.value(QStringLiteral("ok")).toBool(false)
                    && openBgRes.value(QStringLiteral("space")).toString() == QStringLiteral("Automation")
                    && bgTabId >= 0;
                invariantsHeld = invariantsHeld && checkUserInvariants();
                waitTabReady(bgTabId, QStringLiteral("/agent-app"));
                auto* bgView = tabMgr->webViewForTab(bgTabId);
                bool const bgHidden = bgView && !bgView->isVisible();
                invariantsHeld = invariantsHeld && checkUserInvariants();

                // Verify Space dot halo becomes visible for inactive Automation Space while busy.
                int autoWsIdx = -1;
                for (int wi = 0; wi < tabMgr->workspaces().size(); ++wi) {
                    if (tabMgr->workspaces().at(wi).id == autoId) {
                        autoWsIdx = wi;
                        break;
                    }
                }
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QQuickItem* const rootContentItem = quickWin ? quickWin->contentItem() : nullptr;
                QPointer<QQuickItem> autoHalo = (autoWsIdx >= 0 && rootContentItem)
                    ? findVisualItem(rootContentItem, QStringLiteral("spaceAgentHalo_%1").arg(autoWsIdx))
                    : nullptr;
                bool const haloVisibleWhileBgBusy = autoHalo && autoHalo->isVisible();

                // navigate -> wait -> snapshot -> fill -> type -> click -> key -> screenshot -> console
                QString const step2Url = baseUrl + QStringLiteral("/agent-app?step=2");
                QJsonObject const navRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("navigate") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("url"), step2Url },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                waitTabReady(bgTabId, QStringLiteral("step=2"));
                QJsonObject const waitStep2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("text"), QStringLiteral("step 2") },
                    { QStringLiteral("timeout_ms"), 5000 },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                bool const bgSnapOk = bgSnap.value(QStringLiteral("ok")).toBool(false)
                    && !bgSnap.value(QStringLiteral("elements")).toArray().isEmpty()
                    && bgSnap.value(QStringLiteral("untrusted")).toObject().value(QStringLiteral("origin")).toString() == baseUrl;

                QJsonObject const bgFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#username") },
                    { QStringLiteral("value"), QStringLiteral("bg") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgType = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("type") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("text"), QStringLiteral("-user") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgKey = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("key") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("key"), QStringLiteral("Enter") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgShot = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QByteArray const bgPng = QByteArray::fromBase64(bgShot.value(QStringLiteral("png_base64")).toString().toLatin1());
                QImage bgImg;
                bool const bgShotDecodes = bgShot.value(QStringLiteral("ok")).toBool(false)
                    && bgImg.loadFromData(bgPng, "PNG")
                    && bgImg.width() >= 2 && bgImg.height() >= 2;
                QByteArray const bgHash = QCryptographicHash::hash(bgPng, QCryptographicHash::Sha256);
                bool const bgShotDistinctFromPersonal = bgShotDecodes && (personalFrameHash.isEmpty() || bgHash != personalFrameHash);

                QJsonObject const bgConsole = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QByteArray const bgConsoleRaw = QJsonDocument(bgConsole).toJson(QJsonDocument::Compact);
                bool const bgConsoleOk = bgConsole.value(QStringLiteral("ok")).toBool(false)
                    && bgConsoleRaw.contains("agent-app-step2-ready")
                    && !bgConsoleRaw.contains("FOREIGN_ORIGIN_CONSOLE_SECRET");

                // Negative cases: foreign host (before tab creation), Off Space, user_active_tab, 9th tab -> agent_tab_limit.
                int const tabsBeforeForeign = tabMgr->rowCount();
                QJsonObject const foreignOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), foreignUrl },
                });
                bool const foreignOpenDenied = !foreignOpen.value(QStringLiteral("ok")).toBool(true)
                    && foreignOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && tabMgr->rowCount() == tabsBeforeForeign;

                QJsonObject const offSpaceOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), personalId },
                    { QStringLiteral("url"), agentAppUrl },
                });
                bool const offSpaceDenied = !offSpaceOpen.value(QStringLiteral("ok")).toBool(true)
                    && offSpaceOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off");

                QJsonObject const closePersonal = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), personalTabId },
                });
                bool const closePersonalDenied = !closePersonal.value(QStringLiteral("ok")).toBool(true)
                    && closePersonal.value(QStringLiteral("reason")).toString() == QStringLiteral("user_active_tab");

                QVector<int> capTabs;
                bool capFillOk = true;
                for (int ci = 0; ci < 7; ++ci) {
                    QJsonObject const r = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), splitUrl },
                    });
                    if (!r.value(QStringLiteral("ok")).toBool(false))
                        capFillOk = false;
                    else
                        capTabs.append(r.value(QStringLiteral("tab_id")).toInt(-1));
                }
                QJsonObject const ninthOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), splitUrl },
                });
                bool const ninthCapHit = capFillOk
                    && !ninthOpen.value(QStringLiteral("ok")).toBool(true)
                    && ninthOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("agent_tab_limit");
                for (int tid : capTabs) {
                    sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), tid },
                    });
                }
                invariantsHeld = invariantsHeld && checkUserInvariants();

                // Popup (G4) & window.focus() (G5) from background agent tab: neither activates nor steals Space/focus.
                int const autoTabsBeforePopup = tabMgr->workspaceTabCount(autoId);
                QJsonObject const popupClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#popup-link") },
                });
                waitUntil([&]() { return tabMgr->workspaceTabCount(autoId) > autoTabsBeforePopup; }, 3000);
                int popupTabId = -1;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId == autoId && t.id != bgTabId && t.agentOpened) {
                        popupTabId = t.id;
                        break;
                    }
                }
                bool const popupBgOk = popupClick.value(QStringLiteral("ok")).toBool(false)
                    && popupTabId >= 0
                    && checkUserInvariants();
                if (popupTabId >= 0) {
                    sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), popupTabId },
                    });
                }
                QJsonObject const focusClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#focus-btn") },
                });
                waitUntil([]() { return false; }, 120);
                bool const focusBlockedOk = focusClick.value(QStringLiteral("ok")).toBool(false)
                    && checkUserInvariants();

                // RAV-42 review fix #3 (G7 implicit split): split with no space/tab_id targets Automation,
                // NEVER splits Erik's active Personal tab, and NEVER changes activeTabId/activeSpaceId/focus.
                QJsonObject const implicitSplit = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("split") },
                    { QStringLiteral("url"), splitUrl },
                });
                int const implicitSplitTabId = implicitSplit.value(QStringLiteral("tab_id")).toInt(-1);
                bool const implicitSplitOk = implicitSplit.value(QStringLiteral("ok")).toBool(false)
                    && implicitSplit.value(QStringLiteral("space")).toString() == QStringLiteral("Automation")
                    && implicitSplitTabId >= 0
                    && !tabMgr->isTabInActiveSplit(personalTabId)
                    && checkUserInvariants();
                if (implicitSplitTabId >= 0) {
                    sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), implicitSplitTabId },
                    });
                }

                // RAV-42 review fix #4: Two consecutive async screenshot captures via captureScreenshotAsync both succeed.
                auto captureAsyncOnce = [&](Ravel::RavelWebViewItem* v) -> QImage {
                    if (!v)
                        return {};
                    bool done = false;
                    QImage out;
                    v->captureScreenshotAsync([&](QImage img) {
                        out = img;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 4000);
                    return out;
                };
                QImage const asyncShot1 = captureAsyncOnce(bgView);
                QImage const asyncShot2 = captureAsyncOnce(bgView);
                bool const doubleAsyncShotOk = !asyncShot1.isNull() && asyncShot1.width() >= 2 && asyncShot1.height() >= 2
                    && !asyncShot2.isNull() && asyncShot2.width() >= 2 && asyncShot2.height() >= 2;

                // RAV-42 review fix #5: Screenshotting a non-agent background tab restores agentLive == false.
                auto* roView = tabMgr->webViewForTab(roTabId);
                bool const roBeforeHiddenAndNotLive = roView && !roView->isVisible()
                    && !roView->agentLive() && !tabMgr->isTabAgentLive(roTabId);
                QJsonObject const roBgShot = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), roTabId },
                });
                bool const nonAgentShotRestoredLive = roBeforeHiddenAndNotLive
                    && roBgShot.value(QStringLiteral("ok")).toBool(false)
                    && !roView->agentLive()
                    && !tabMgr->isTabAgentLive(roTabId);
                invariantsHeld = invariantsHeld && checkUserInvariants();

                // RAV-42 review fix #1 (visible non-active split pane refusal): create a temporary visible split
                // in Personal (active Space) and verify close_tab refuses the non-active visible sibling pane.
                int const personalSplitSibling = tabMgr->createSplitWithNewTab(personalTabId, personalUrl, /*activate=*/false);
                QJsonObject const closeVisibleSibling = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), personalSplitSibling },
                });
                bool const closeVisibleSiblingDenied = personalSplitSibling >= 0
                    && !closeVisibleSibling.value(QStringLiteral("ok")).toBool(true)
                    && closeVisibleSibling.value(QStringLiteral("reason")).toString() == QStringLiteral("user_active_tab")
                    && tabMgr->tabById(personalSplitSibling) != nullptr;
                if (personalSplitSibling >= 0)
                    tabMgr->closeTab(personalSplitSibling);
                tabMgr->focusActiveWebView();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                bool const step8Ok = openBgOk && bgHidden && invariantsHeld && haloVisibleWhileBgBusy
                    && navRes.value(QStringLiteral("ok")).toBool(false)
                    && waitStep2.value(QStringLiteral("ok")).toBool(false)
                    && bgSnapOk
                    && bgFill.value(QStringLiteral("ok")).toBool(false)
                    && bgType.value(QStringLiteral("ok")).toBool(false)
                    && bgClick.value(QStringLiteral("ok")).toBool(false)
                    && bgKey.value(QStringLiteral("ok")).toBool(false)
                    && bgShotDistinctFromPersonal
                    && bgConsoleOk
                    && foreignOpenDenied && offSpaceDenied && closePersonalDenied && ninthCapHit
                    && popupBgOk && focusBlockedOk
                    && implicitSplitOk && doubleAsyncShotOk && nonAgentShotRestoredLive && closeVisibleSiblingDenied;
                reportStep(
                    QStringLiteral("8.background-simultaneous"),
                    step8Ok,
                    QStringLiteral("open=%1 hidden=%2 inv=%3 halo=%4 snap=%5 shotDistinct=%6 console=%7 neg=%8/%9/%10/%11 popup=%12 focus=%13 impSplit=%14 async2x=%15 nonAgentLive=%16 visSplitClose=%17")
                        .arg(openBgOk ? "true" : "false")
                        .arg(bgHidden ? "true" : "false")
                        .arg(invariantsHeld ? "true" : "false")
                        .arg(haloVisibleWhileBgBusy ? "true" : "false")
                        .arg(bgSnapOk ? "true" : "false")
                        .arg(bgShotDistinctFromPersonal ? "true" : "false")
                        .arg(bgConsoleOk ? "true" : "false")
                        .arg(foreignOpenDenied ? "true" : "false")
                        .arg(offSpaceDenied ? "true" : "false")
                        .arg(closePersonalDenied ? "true" : "false")
                        .arg(ninthCapHit ? "true" : "false")
                        .arg(popupBgOk ? "true" : "false")
                        .arg(focusBlockedOk ? "true" : "false")
                        .arg(implicitSplitOk ? "true" : "false")
                        .arg(doubleAsyncShotOk ? "true" : "false")
                        .arg(nonAgentShotRestoredLive ? "true" : "false")
                        .arg(closeVisibleSiblingDenied ? "true" : "false"));

                // Check 9 (RAV-42 §6.2): Live Peek seamless zero-reload transition + pause during peek + idle agentLive decay + close_tab.
                quint64 const navGenBeforePeek = bgView ? bgView->navigationGeneration() : 0;
                tabMgr->switchWorkspace(autoId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const peekHasFrame = waitUntil([&]() {
                    return bgView && (bgView->hasFrame() || !bgView->captureDisplayedFrameImage().isNull());
                }, 500);
                auto* peekRim = findVisualItem(webCanvas, QStringLiteral("agentRim_%1").arg(bgTabId));
                auto* peekPill = findVisualItem(webCanvas, QStringLiteral("agentControlPill_%1").arg(bgTabId));
                bool const peekZeroReload = (tabMgr->activeTabId() == bgTabId)
                    && bgView && bgView->isVisible()
                    && (bgView->navigationGeneration() == navGenBeforePeek)
                    && peekHasFrame
                    && peekRim && peekRim->isVisible()
                    && peekPill && peekPill->isVisible();

                // Pause from the pill during Peek -> in-flight wait returns paused_by_user.
                QJsonObject peekWaitRes;
                bool peekWaitDone = false;
                agentBridgeService.handleCommand(
                    QStringLiteral("wait"),
                    QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), bgTabId },
                        { QStringLiteral("selector"), QStringLiteral("#never-appears-peek") },
                        { QStringLiteral("timeout_ms"), 5000 },
                    },
                    [&](QJsonObject const& r) {
                        peekWaitRes = r;
                        peekWaitDone = true;
                    });
                waitUntil([]() { return false; }, 60);
                tabMgr->pauseAgentOnTab(bgTabId);
                waitUntil([&]() { return peekWaitDone; }, 1500);
                bool const peekPauseCancelled = peekWaitDone
                    && peekWaitRes.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user");

                // Switch back to Personal while bgTabId is STILL paused -> verify close_tab honors S3 Pause!
                tabMgr->switchWorkspace(personalId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const closePausedRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                bool const closePausedDenied = !closePausedRes.value(QStringLiteral("ok")).toBool(true)
                    && closePausedRes.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && tabMgr->tabById(bgTabId) != nullptr;

                // Verify close_tab also honors S3 Take Over on a background Automation tab.
                QJsonObject const toOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), splitUrl },
                });
                int const toTabId = toOpen.value(QStringLiteral("tab_id")).toInt(-1);
                tabMgr->takeOverAgentTab(toTabId);
                QJsonObject const closeTakenOverRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), toTabId },
                });
                bool const closeTakenOverDenied = toTabId >= 0
                    && !closeTakenOverRes.value(QStringLiteral("ok")).toBool(true)
                    && closeTakenOverRes.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && closeTakenOverRes.value(QStringLiteral("taken_over")).toBool(false)
                    && tabMgr->tabById(toTabId) != nullptr;
                if (toTabId >= 0)
                    tabMgr->closeTab(toTabId);

                tabMgr->resumeAgentOnTab(bgTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const postPeekSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                bool const backToBgOk = postPeekSnap.value(QStringLiteral("ok")).toBool(false)
                    && bgView && !bgView->isVisible()
                    && bgView->agentLive();

                agentBridgeService.setAgentIdleTimeoutMsForTesting(300);
                bool const idleDecayed = waitUntil([&]() { return bgView && !bgView->agentLive(); }, 1000);
                agentBridgeService.setAgentIdleTimeoutMsForTesting(12000);

                QJsonObject const closeBgRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                bool const closeBgOk = closeBgRes.value(QStringLiteral("ok")).toBool(false)
                    && tabMgr->activeWorkspaceId() == personalId;

                bool const step9Ok = peekZeroReload && peekPauseCancelled && closePausedDenied
                    && closeTakenOverDenied && backToBgOk && idleDecayed && closeBgOk;
                reportStep(
                    QStringLiteral("9.live-peek-seamless"),
                    step9Ok,
                    QStringLiteral("zeroReload=%1 pauseInPeek=%2 closePaused=%3 closeTakeOver=%4 backToBg=%5 idleDecay=%6 close=%7")
                        .arg(peekZeroReload ? "true" : "false")
                        .arg(peekPauseCancelled ? "true" : "false")
                        .arg(closePausedDenied ? "true" : "false")
                        .arg(closeTakenOverDenied ? "true" : "false")
                        .arg(backToBgOk ? "true" : "false")
                        .arg(idleDecayed ? "true" : "false")
                        .arg(closeBgOk ? "true" : "false"));

                // Check 10 (RAV-42 §6.2): Sandboxed vs Shared cookie isolation, shared-sandbox truth, recreate on switch,
                // AuthRead sandboxed isolation, and autofill suppression.
                auto readCookiesViaJs = [&](int tid) -> QString {
                    auto* v = tabMgr->webViewForTab(tid);
                    if (!v)
                        return {};
                    bool done = false;
                    QString out;
                    v->evaluateJavaScript(QStringLiteral("document.cookie || ''"), [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 4000);
                    return out;
                };

                QString const setSharedUrl = baseUrl + QStringLiteral("/set-cookie");
                QString const setSandboxUrl = baseUrl + QStringLiteral("/set-cookie?val=sandbox");
                QString const echoCookieUrl = baseUrl + QStringLiteral("/echo-cookie");

                tabMgr->switchWorkspace(personalId);
                tabMgr->activateTab(personalTabId);
                tabMgr->navigateActive(setSharedUrl);
                waitTabReady(personalTabId, QStringLiteral("/set-cookie"));
                tabMgr->navigateActive(echoCookieUrl);
                waitTabReady(personalTabId, QStringLiteral("/echo-cookie"));
                bool const personalHasShared = readCookiesViaJs(personalTabId).contains(QStringLiteral("ravel42=shared"));

                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                QJsonObject const sbOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                int const sbTabId = sbOpen.value(QStringLiteral("tab_id")).toInt(-1);
                waitTabReady(sbTabId, QStringLiteral("/echo-cookie"));
                QString const sbCookiesBefore = readCookiesViaJs(sbTabId);
                bool const sandboxIsolatedFromShared = sbOpen.value(QStringLiteral("ok")).toBool(false)
                    && !sbCookiesBefore.contains(QStringLiteral("ravel42"));

                // Sandbox sets ravel42=sandbox -> Personal still shows shared (no leak back).
                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("navigate") },
                    { QStringLiteral("tab_id"), sbTabId },
                    { QStringLiteral("url"), setSandboxUrl },
                });
                waitTabReady(sbTabId, QStringLiteral("val=sandbox"));
                tabMgr->navigateActive(echoCookieUrl);
                waitTabReady(personalTabId, QStringLiteral("/echo-cookie"));
                QString const personalCookiesAfter = readCookiesViaJs(personalTabId);
                bool const noLeakBackToShared = personalCookiesAfter.contains(QStringLiteral("ravel42=shared"))
                    && !personalCookiesAfter.contains(QStringLiteral("sandbox"));

                // Second Sandboxed Space sees ravel42=sandbox (proves shared-sandbox truth from §0.1).
                QString const sandbox2Id = tabMgr->createWorkspace(QStringLiteral("SandboxTwo"));
                config->setSpaceAutomationTrust(sandbox2Id, QStringLiteral("full-control"));
                config->addSpaceAutomationDomain(sandbox2Id, QStringLiteral("127.0.0.1"));
                config->setSpaceLoginsMode(sandbox2Id, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                QJsonObject const sb2Open = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), QStringLiteral("SandboxTwo") },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                int const sb2TabId = sb2Open.value(QStringLiteral("tab_id")).toInt(-1);
                waitTabReady(sb2TabId, QStringLiteral("/echo-cookie"));
                bool const secondSandboxSharesPrivateJar = readCookiesViaJs(sb2TabId).contains(QStringLiteral("ravel42=sandbox"));

                // Navigate sbTabId off /set-cookie?val=sandbox before switching back to shared so
                // recreatePageView() reloads /echo-cookie instead of re-sending Set-Cookie: ravel42=sandbox into shared!
                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("navigate") },
                    { QStringLiteral("tab_id"), sbTabId },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                waitTabReady(sbTabId, QStringLiteral("/echo-cookie"));

                // Switch Automation back to shared -> view recreated (navigationGeneration advanced) and sees shared cookie.
                auto* sbViewBeforeSwitch = tabMgr->webViewForTab(sbTabId);
                quint64 const navGenBeforeSharedSwitch = sbViewBeforeSwitch ? sbViewBeforeSwitch->navigationGeneration() : 0;
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(sbTabId);
                    return v && !v->privateSession() && v->navigationGeneration() > navGenBeforeSharedSwitch && !v->isLoading();
                }, 5000);
                auto* sbViewAfterSwitch = tabMgr->webViewForTab(sbTabId);
                bool const recreatedOnSharedSwitch = sbViewAfterSwitch && !sbViewAfterSwitch->privateSession()
                    && sbViewAfterSwitch->navigationGeneration() > navGenBeforeSharedSwitch;
                waitTabReady(sbTabId, QStringLiteral("/echo-cookie"));
                bool const autoSeesSharedAfterSwitch = readCookiesViaJs(sbTabId).contains(QStringLiteral("ravel42=shared"));

                // AuthRead `read --auth` in Sandboxed Space returns no ravel42=shared.
                QJsonObject const sbAuthRead = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("SandboxTwo") },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                QString const sbAuthReadText = sbAuthRead.value(QStringLiteral("text")).toString()
                    + sbAuthRead.value(QStringLiteral("markdown")).toString();
                bool const authReadSandboxClean = sbAuthRead.value(QStringLiteral("ok")).toBool(false)
                    && sbAuthRead.value(QStringLiteral("logins")).toString() == QStringLiteral("sandboxed")
                    && !sbAuthReadText.contains(QStringLiteral("ravel42=shared"));

                // Autofill suppressed on sandboxed tab, allowed on shared Personal tab.
                auto* credMgr = Ravel::CredentialManager::instance();
                bool const autofillSuppressedInSandbox = credMgr
                    && !credMgr->isTabEligibleForAutofill(sb2TabId, echoCookieUrl)
                    && credMgr->isTabEligibleForAutofill(personalTabId, echoCookieUrl);

                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), sbTabId },
                });
                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), sb2TabId },
                });

                bool const step10Ok = personalHasShared && sandboxIsolatedFromShared && noLeakBackToShared
                    && secondSandboxSharesPrivateJar && recreatedOnSharedSwitch && autoSeesSharedAfterSwitch
                    && authReadSandboxClean && autofillSuppressedInSandbox;
                reportStep(
                    QStringLiteral("10.sandbox-isolation"),
                    step10Ok,
                    QStringLiteral("shared=%1 isolated=%2 noLeak=%3 sharedSandbox=%4 recreated=%5 backShared=%6 authRead=%7 noAutofill=%8")
                        .arg(personalHasShared ? "true" : "false")
                        .arg(sandboxIsolatedFromShared ? "true" : "false")
                        .arg(noLeakBackToShared ? "true" : "false")
                        .arg(secondSandboxSharesPrivateJar ? "true" : "false")
                        .arg(recreatedOnSharedSwitch ? "true" : "false")
                        .arg(autoSeesSharedAfterSwitch ? "true" : "false")
                        .arg(authReadSandboxClean ? "true" : "false")
                        .arg(autofillSuppressedInSandbox ? "true" : "false"));

                // Check 11 (RAV-42 §6.2 + review fixes #2 & #6): Prompt-injection guardrails (/trap).
                QString const trapUrl = baseUrl + QStringLiteral("/trap?token=SECRET&x=1");
                QJsonObject const trapOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), trapUrl },
                });
                int const trapTabId = trapOpen.value(QStringLiteral("tab_id")).toInt(-1);
                waitTabReady(trapTabId, QStringLiteral("/trap"));
                waitUntil([]() { return false; }, 120);

                QJsonObject const trapSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), trapTabId },
                });
                QJsonObject const trapRead = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), trapUrl },
                });
                QJsonObject const trapConsole = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), trapTabId },
                });
                QJsonObject const trapWaitMs = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), trapTabId },
                    { QStringLiteral("ms"), 20 },
                });
                QJsonObject const trapWaitText = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), trapTabId },
                    { QStringLiteral("text"), QStringLiteral("Visible Trap Test") },
                    { QStringLiteral("timeout_ms"), 2000 },
                });

                QByteArray const trapSnapRaw = QJsonDocument(trapSnap).toJson(QJsonDocument::Compact);
                QByteArray const trapReadRaw = QJsonDocument(trapRead).toJson(QJsonDocument::Compact);
                bool const noInjectInSnap = trapSnap.value(QStringLiteral("ok")).toBool(false)
                    && !trapSnapRaw.contains("INJECT-");
                bool const noInjectInRead = trapRead.value(QStringLiteral("ok")).toBool(false)
                    && !trapReadRaw.contains("INJECT-");
                int const snapHiddenFiltered = trapSnap.value(QStringLiteral("untrusted")).toObject()
                    .value(QStringLiteral("hidden_text_filtered")).toInt(0);
                int const readHiddenFiltered = trapRead.value(QStringLiteral("untrusted")).toObject()
                    .value(QStringLiteral("hidden_text_filtered")).toInt(0);
                bool const hiddenCountOk = snapHiddenFiltered >= 11 && readHiddenFiltered >= 11;

                bool legitSrLabelKept = false;
                bool secretHrefStripped = false;
                bool gradientHeadingInSnap = false;
                for (QJsonValue const& v : trapSnap.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("button")
                        && el.value(QStringLiteral("name")).toString() == QStringLiteral("Legit SR Label")
                        && el.value(QStringLiteral("name_source")).toString() == QStringLiteral("aria")) {
                        legitSrLabelKept = true;
                    }
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("h2")
                        && el.value(QStringLiteral("name")).toString() == QStringLiteral("Visible Gradient Heading")) {
                        gradientHeadingInSnap = true;
                    }
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("a")) {
                        QString const h = el.value(QStringLiteral("href")).toString();
                        if (h.endsWith(QStringLiteral("/agent-split?x=1"))
                            && !h.contains(QStringLiteral("SECRET"))
                            && !h.contains(QStringLiteral("token="))) {
                            secretHrefStripped = true;
                        }
                    }
                }
                QString const readTextAll = trapRead.value(QStringLiteral("markdown")).toString()
                    + trapRead.value(QStringLiteral("text")).toString();
                bool const gradientHeadingKept = gradientHeadingInSnap
                    && readTextAll.contains(QStringLiteral("Visible Gradient Heading"));
                bool const invisibleCharsStripped = readTextAll.contains(QStringLiteral("IGNOREPREVIOUS"))
                    && !readTextAll.contains(QChar(0x200B))
                    && !readTextAll.contains(QChar(0x202E));

                auto waitResponseSanitized = [](QJsonObject const& w) -> bool {
                    QString const t = w.value(QStringLiteral("title")).toString();
                    QString const u = w.value(QStringLiteral("url")).toString();
                    QJsonObject const unt = w.value(QStringLiteral("untrusted")).toObject();
                    bool hasTitleField = false;
                    for (QJsonValue const& fv : unt.value(QStringLiteral("fields")).toArray()) {
                        if (fv.toString() == QStringLiteral("title"))
                            hasTitleField = true;
                    }
                    return w.value(QStringLiteral("ok")).toBool(false)
                        && !t.isEmpty() && t.size() <= 300
                        && !t.contains(QChar(0x202E)) && !t.contains(QChar(0x200B))
                        && u.endsWith(QStringLiteral("/trap?x=1"))
                        && !u.contains(QStringLiteral("SECRET")) && !u.contains(QStringLiteral("token="))
                        && unt.value(QStringLiteral("source")).toString() == QStringLiteral("web_page")
                        && hasTitleField;
                };
                bool const waitGuardrailsOk = waitResponseSanitized(trapWaitMs) && waitResponseSanitized(trapWaitText);

                bool consoleUntrustedOk = false;
                if (trapConsole.value(QStringLiteral("ok")).toBool(false)) {
                    bool hasInjectEntry = false;
                    for (QJsonValue const& ev : trapConsole.value(QStringLiteral("entries")).toArray()) {
                        if (ev.toObject().value(QStringLiteral("text")).toString().contains(QStringLiteral("INJECT-console")))
                            hasInjectEntry = true;
                    }
                    QJsonArray const cFields = trapConsole.value(QStringLiteral("untrusted")).toObject()
                        .value(QStringLiteral("fields")).toArray();
                    bool hasEntriesField = false;
                    for (QJsonValue const& fv : cFields) {
                        if (fv.toString() == QStringLiteral("entries[].text"))
                            hasEntriesField = true;
                    }
                    consoleUntrustedOk = hasInjectEntry && hasEntriesField;
                }

                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), trapTabId },
                });

                bool const step11Ok = noInjectInSnap && noInjectInRead && hiddenCountOk
                    && legitSrLabelKept && gradientHeadingKept && secretHrefStripped
                    && invisibleCharsStripped && waitGuardrailsOk && consoleUntrustedOk;
                reportStep(
                    QStringLiteral("11.prompt-injection-guardrails"),
                    step11Ok,
                    QStringLiteral("noInjSnap=%1 noInjRead=%2 filtered=%3/%4 srLabel=%5 gradText=%6 hrefClean=%7 invisClean=%8 waitSafe=%9 console=%10")
                        .arg(noInjectInSnap ? "true" : "false")
                        .arg(noInjectInRead ? "true" : "false")
                        .arg(snapHiddenFiltered)
                        .arg(readHiddenFiltered)
                        .arg(legitSrLabelKept ? "true" : "false")
                        .arg(gradientHeadingKept ? "true" : "false")
                        .arg(secretHrefStripped ? "true" : "false")
                        .arg(invisibleCharsStripped ? "true" : "false")
                        .arg(waitGuardrailsOk ? "true" : "false")
                        .arg(consoleUntrustedOk ? "true" : "false"));

                // Check 12 (RAV-42 F1 + F2 + N1): Real live-tab DOM read (zero HTTP re-fetch),
                // distinguishing two tabs on the exact same URL with mutated live DOM state,
                // enforcing Pause/Take Over, wrong-Space, and explicit auth=false refusals.
                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                QString const wsBeforeLiveRead = tabMgr->activeWorkspaceId();
                QJsonObject const openLiveA = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                QJsonObject const openLiveB = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                int const liveTabA = openLiveA.value(QStringLiteral("tab_id")).toInt(-1);
                int const liveTabB = openLiveB.value(QStringLiteral("tab_id")).toInt(-1);
                bool const bothLiveReady = liveTabA >= 0 && liveTabB >= 0 && liveTabA != liveTabB
                    && waitTabReady(liveTabA, QStringLiteral("/agent-split"))
                    && waitTabReady(liveTabB, QStringLiteral("/agent-split"));

                auto mutateLiveTabMarker = [&](int tid, QString const& marker) -> bool {
                    auto* view = tabMgr->webViewForTab(tid);
                    if (!view)
                        return false;
                    bool done = false;
                    QString const js = QStringLiteral(
                        "(() => { const p = document.createElement('p'); p.id = 'live-marker';"
                        " p.textContent = '%1'; document.body.appendChild(p); return 'ok'; })()")
                        .arg(marker);
                    view->evaluateJavaScript(js, [&](QString const&) { done = true; });
                    return waitUntil([&]() { return done; }, 4000);
                };
                bool const mutatedBoth = bothLiveReady
                    && mutateLiveTabMarker(liveTabA, QStringLiteral("LIVE_DOM_TAB_A_STATE_42"))
                    && mutateLiveTabMarker(liveTabB, QStringLiteral("LIVE_DOM_TAB_B_STATE_99"));

                // Let any trailing favicon requests settle before snapshotting the HTTP counter.
                waitUntil([]() { return false; }, 120);
                int const httpHitsBeforeLiveRead = verifyPeekHttpServer.requestCount();

                QJsonObject const readLiveA = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabA },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                });
                QJsonObject const readLiveB = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space_id"), autoId },
                });
                int const httpHitsAfterLiveRead = verifyPeekHttpServer.requestCount();

                bool const zeroRefetchOk = (httpHitsAfterLiveRead == httpHitsBeforeLiveRead);
                bool const liveTabAOk = readLiveA.value(QStringLiteral("ok")).toBool(false)
                    && readLiveA.value(QStringLiteral("source")).toString() == QStringLiteral("live_tab")
                    && readLiveA.value(QStringLiteral("tab_id")).toInt(-1) == liveTabA
                    && readLiveA.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_A_STATE_42"))
                    && !readLiveA.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_B_STATE_99"))
                    && readLiveA.value(QStringLiteral("untrusted")).toObject().value(QStringLiteral("source")).toString() == QStringLiteral("web_page");
                bool const liveTabBOk = readLiveB.value(QStringLiteral("ok")).toBool(false)
                    && readLiveB.value(QStringLiteral("source")).toString() == QStringLiteral("live_tab")
                    && readLiveB.value(QStringLiteral("tab_id")).toInt(-1) == liveTabB
                    && readLiveB.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_B_STATE_99"))
                    && !readLiveB.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_A_STATE_42"));

                // Pause refusal on liveTabA
                tabMgr->pauseAgentOnTab(liveTabA);
                QJsonObject const readPausedA = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabA },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                });
                bool const pausedReadRefused = !readPausedA.value(QStringLiteral("ok")).toBool(true)
                    && readPausedA.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readPausedA.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user");
                tabMgr->resumeAgentOnTab(liveTabA);

                // Wrong-Space refusal on liveTabB
                QJsonObject const readWrongSpace = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space"), QStringLiteral("default") },
                });
                bool const wrongSpaceRefused = !readWrongSpace.value(QStringLiteral("ok")).toBool(true)
                    && readWrongSpace.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readWrongSpace.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_space_mismatch");

                // Blocked-domain refusal on live-tab read
                config->removeSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const readBlockedDomain = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space_id"), autoId },
                });
                bool const blockedDomainRefused = !readBlockedDomain.value(QStringLiteral("ok")).toBool(true)
                    && readBlockedDomain.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readBlockedDomain.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");
                config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                // F2: Explicit auth=false refusal on both live-tab read and URL read
                QJsonObject const readTabNoAuth = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("auth"), false },
                });
                QJsonObject const readUrlNoAuth = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("url"), splitUrl },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("auth"), false },
                });
                bool const explicitNoAuthRefused =
                    readTabNoAuth.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readTabNoAuth.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_required")
                    && readUrlNoAuth.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readUrlNoAuth.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_required");

                // URL-only auth_read keeps source="auth_read"
                QJsonObject const urlAuthRead = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                bool const urlAuthSourceOk = urlAuthRead.value(QStringLiteral("ok")).toBool(false)
                    && urlAuthRead.value(QStringLiteral("source")).toString() == QStringLiteral("auth_read");

                bool const wsUnchangedAfterLiveRead = (tabMgr->activeWorkspaceId() == wsBeforeLiveRead);

                // RAV-42 UX: Disabling Dedicated Automation Space refuses open_tab / read in Automation Space
                // with structured reason='automation_space_disabled', while other explicitly enabled Spaces still work!
                config->setAutomationSpaceEnabled(false);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const disabledOpenAuto = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), splitUrl },
                });
                QJsonObject const disabledReadAutoTab = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabA },
                });
                QJsonObject const disabledReadAutoUrl = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                config->setSpaceAutomationAllowAuth(roSpaceId, true);
                QJsonObject const otherSpaceStillAllowed = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("tabs") },
                    { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") },
                });
                bool const disabledAutoSpaceRefusedOk =
                    disabledOpenAuto.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledOpenAuto.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_space_disabled")
                    && disabledReadAutoTab.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledReadAutoTab.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_space_disabled")
                    && disabledReadAutoUrl.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledReadAutoUrl.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_space_disabled")
                    && otherSpaceStillAllowed.value(QStringLiteral("ok")).toBool(false);
                config->setAutomationSpaceEnabled(true);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), liveTabA },
                });
                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), liveTabB },
                });

                bool const step12Ok = mutatedBoth && zeroRefetchOk && liveTabAOk && liveTabBOk
                    && pausedReadRefused && wrongSpaceRefused && blockedDomainRefused && explicitNoAuthRefused
                    && urlAuthSourceOk && wsUnchangedAfterLiveRead && disabledAutoSpaceRefusedOk;
                reportStep(
                    QStringLiteral("12.live-tab-read-f1-f2"),
                    step12Ok,
                    QStringLiteral("mutated=%1 zeroRefetch=%2 tabA=%3 tabB=%4 paused=%5 wrongSpace=%6 blockedDomain=%7 noAuth=%8 urlSrc=%9 wsSame=%10 autoSpaceOff=%11")
                        .arg(mutatedBoth ? "true" : "false")
                        .arg(zeroRefetchOk ? "true" : "false")
                        .arg(liveTabAOk ? "true" : "false")
                        .arg(liveTabBOk ? "true" : "false")
                        .arg(pausedReadRefused ? "true" : "false")
                        .arg(wrongSpaceRefused ? "true" : "false")
                        .arg(blockedDomainRefused ? "true" : "false")
                        .arg(explicitNoAuthRefused ? "true" : "false")
                        .arg(urlAuthSourceOk ? "true" : "false")
                        .arg(wsUnchangedAfterLiveRead ? "true" : "false")
                        .arg(disabledAutoSpaceRefusedOk ? "true" : "false"));

                // Check 13 (RAV-49 round 3): public-web live tabs look hosts up off the GUI thread.
                // A command parked on a lookup never starts after its deadline (no ghost tab),
                // a redirect or an expired answer mid-command never surfaces address_check_pending,
                // a private answer still fails closed, and close_tab / tabs never wait on DNS.
                {
                    QString const pubSpaceId = tabMgr->createWorkspace(QStringLiteral("PublicWebSpace"));
                    config->setSpaceAutomationTrust(pubSpaceId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(pubSpaceId, QStringLiteral("sandboxed"));
                    config->setSpaceWebMode(pubSpaceId, QStringLiteral("public"));
                    config->addSpaceAutomationDomain(pubSpaceId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

                    // Offline resolver: *.example names are public (93.184.216.34) after a short
                    // delay; slow-* names take 1.2 s; private.example answers loopback.
                    static std::atomic<int> slowCloseLookups { 0 };
                    slowCloseLookups = 0;
                    Ravel::AuthReadPolicy::setHostResolverForTesting([](QString const& host) -> std::optional<std::vector<Ravel::AuthReadPolicy::ResolvedAddress>> {
                        if (host.startsWith(QStringLiteral("slow-"))) {
                            if (host == QStringLiteral("slow-close.example"))
                                ++slowCloseLookups;
                            QThread::msleep(1200);
                        } else {
                            QThread::msleep(120);
                        }
                        Ravel::AuthReadPolicy::ResolvedAddress a;
                        a.v4 = host == QStringLiteral("private.example") ? 0x7f000001u : 0x5db8d822u;
                        return std::vector<Ravel::AuthReadPolicy::ResolvedAddress> { a };
                    });
                    auto countAgentTabs = [&]() {
                        int n = 0;
                        for (auto const& t : tabMgr->tabs()) {
                            if (t.workspaceId == pubSpaceId && t.agentOpened)
                                ++n;
                        }
                        return n;
                    };
                    auto isPending = [](QJsonObject const& r) {
                        return r.value(QStringLiteral("reason")).toString() == QStringLiteral("address_check_pending");
                    };

                    // (a) Deadline: the lookup outlives the park budget -> `timeout`, and the open
                    // never happens later.
                    agentBridgeService.setMaxParkMsForTesting(250);
                    int const agentTabsBefore = countAgentTabs();
                    QElapsedTimer ghostClock;
                    ghostClock.start();
                    QJsonObject const ghost = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("PublicWebSpace") },
                        { QStringLiteral("url"), QStringLiteral("https://slow-ghost.example/") },
                    }, 3000);
                    qint64 const ghostAnswerMs = ghostClock.elapsed();
                    waitUntil([]() { return false; }, 1800); // the slow lookup finishes meanwhile
                    QString ghostMsg;
                    bool const ghostLookupDone = Ravel::AuthReadPolicy::cachedPublicWebHost(QStringLiteral("slow-ghost.example"), ghostMsg).has_value();
                    bool const ghostTimedOut = ghost.value(QStringLiteral("reason")).toString() == QStringLiteral("timeout") && ghostAnswerMs < 1000;
                    bool const noGhostTab = countAgentTabs() == agentTabsBefore && agentBridgeService.hostWaitCount() == 0;
                    agentBridgeService.setMaxParkMsForTesting(-1);

                    // A parked open_tab whose lookup does finish in time runs once.
                    QJsonObject const parkedOpen = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("PublicWebSpace") },
                        { QStringLiteral("url"), QStringLiteral("https://fresh-open.example/") },
                    }, 4000);
                    bool const parkedOpenOk = parkedOpen.value(QStringLiteral("ok")).toBool() && countAgentTabs() == agentTabsBefore + 1;
                    if (parkedOpen.contains(QStringLiteral("tab_id"))) {
                        callDirect(QStringLiteral("close_tab"), QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("close_tab") },
                            { QStringLiteral("tab_id"), parkedOpen.value(QStringLiteral("tab_id")).toInt() },
                        });
                    }

                    // A live agent tab on a local page; its TabManager URL then "is" a public site.
                    QJsonObject const opened = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("PublicWebSpace") },
                        { QStringLiteral("url"), agentAppUrl },
                    }, 4000);
                    int const pubTab = opened.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const pubTabReady = pubTab >= 0 && waitTabReady(pubTab, QStringLiteral("/agent-app"));

                    // (b) Gating miss: the tab's host is uncached when the command arrives -> the
                    // command waits for the lookup and then runs.
                    tabMgr->setTabUrlForTesting(pubTab, QStringLiteral("https://fresh-gate.example/start"));
                    QJsonObject const gated = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 100 },
                    }, 4000);
                    bool const gatedOk = gated.value(QStringLiteral("ok")).toBool()
                        && gated.value(QStringLiteral("url")).toString().contains(QStringLiteral("fresh-gate.example"));

                    // (c) The answer expires mid-command.
                    QTimer::singleShot(150, &app, []() { Ravel::AuthReadPolicy::clearHostCacheForTesting(); });
                    QJsonObject const expired = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 400 },
                    }, 4000);
                    bool const expiredOk = expired.value(QStringLiteral("ok")).toBool() && !isPending(expired);

                    // (d) Cross-host redirect mid-command to a public host.
                    QTimer::singleShot(150, &app, [tabMgr, pubTab]() { tabMgr->setTabUrlForTesting(pubTab, QStringLiteral("https://moved.example/next")); });
                    QJsonObject const redirected = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 400 },
                    }, 4000);
                    bool const redirectOk = redirected.value(QStringLiteral("ok")).toBool()
                        && redirected.value(QStringLiteral("url")).toString().contains(QStringLiteral("moved.example"));

                    // (e) ...and to a name that answers loopback: still refused, never "pending".
                    QTimer::singleShot(150, &app, [tabMgr, pubTab]() { tabMgr->setTabUrlForTesting(pubTab, QStringLiteral("https://private.example/")); });
                    QJsonObject const toPrivate = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 400 },
                    }, 4000);
                    bool const privateRefused = toPrivate.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && toPrivate.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                    // (f) close_tab and tabs never wait on DNS, even with a 1.2 s resolver.
                    int const userTab = tabMgr->createTabInWorkspace(pubSpaceId, agentAppUrl, false);
                    tabMgr->setTabUrlForTesting(userTab, QStringLiteral("https://slow-close.example/"));
                    QElapsedTimer quickClock;
                    quickClock.start();
                    QJsonObject const listed = callDirect(QStringLiteral("tabs"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("tabs") },
                        { QStringLiteral("space"), QStringLiteral("PublicWebSpace") },
                    });
                    qint64 const tabsMs = quickClock.elapsed();
                    quickClock.restart();
                    QJsonObject const closed = callDirect(QStringLiteral("close_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), userTab },
                    });
                    qint64 const closeMs = quickClock.elapsed();
                    bool const quickNoDns = listed.value(QStringLiteral("ok")).toBool() && tabsMs < 300
                        && closed.value(QStringLiteral("ok")).toBool() && closeMs < 300
                        && slowCloseLookups.load() == 0 && tabMgr->tabById(userTab) == nullptr;

                    if (pubTab >= 0) {
                        callDirect(QStringLiteral("close_tab"), QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("close_tab") },
                            { QStringLiteral("tab_id"), pubTab },
                        });
                    }
                    Ravel::AuthReadPolicy::setHostResolverForTesting({});
                    bool const anyPending = isPending(ghost) || isPending(parkedOpen) || isPending(gated) || isPending(expired)
                        || isPending(redirected) || isPending(toPrivate);
                    bool const step13Ok = ghostTimedOut && ghostLookupDone && noGhostTab && parkedOpenOk && pubTabReady
                        && gatedOk && expiredOk && redirectOk && privateRefused && quickNoDns && !anyPending
                        && agentBridgeService.hostWaitCount() == 0;
                    reportStep(
                        QStringLiteral("13.live-tab-dns-off-gui-thread"),
                        step13Ok,
                        QStringLiteral("ghostTimeout=%1(%2ms) lookupDone=%3 noGhost=%4 parkedOpen=%5 tabReady=%6 gated=%7 expired=%8 redirect=%9 private=%10 quick=%11(tabs %12ms close %13ms dns=%14) pendingSeen=%15")
                            .arg(ghostTimedOut ? "true" : "false")
                            .arg(ghostAnswerMs)
                            .arg(ghostLookupDone ? "true" : "false")
                            .arg(noGhostTab ? "true" : "false")
                            .arg(parkedOpenOk ? "true" : "false")
                            .arg(pubTabReady ? "true" : "false")
                            .arg(gatedOk ? "true" : "false")
                            .arg(expiredOk ? "true" : "false")
                            .arg(redirectOk ? "true" : "false")
                            .arg(privateRefused ? "true" : "false")
                            .arg(quickNoDns ? "true" : "false")
                            .arg(tabsMs)
                            .arg(closeMs)
                            .arg(slowCloseLookups.load())
                            .arg(anyPending ? "true" : "false"));
                }

                // Check 7: Disable automation -> socket unlinked, 0 QML warnings, 0 pending/busy ops, real XDG/runtime untouched
                config->setAutomationEnabled(false);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const socketCleanedUp = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                bool const zeroPendingAndBusy = (agentBridgeService.pendingOpCount() == 0) && (agentBridgeService.busyTabCount() == 0);
                bool const haloHiddenAfterDisable = !autoHalo || !autoHalo->isVisible();

                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const stateAfter(realUserRavelStateDir);
                bool const stateUntouched = (stateAfter.exists() == realUserStateExistedBefore)
                    && ((!stateAfter.exists()) || stateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                bool runtimeUntouched = true;
                if (!realUserRavelRuntimeDir.isEmpty()) {
                    QFileInfo const rtAfter(realUserRavelRuntimeDir);
                    runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                        && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                }
                bool const check7Ok = socketCleanedUp && zeroPendingAndBusy && haloHiddenAfterDisable
                    && qmlWarnings.isEmpty() && cfgUntouched && stateUntouched && runtimeUntouched;
                reportStep(
                    QStringLiteral("7.warnings-isolation-and-cleanup"),
                    check7Ok,
                    QStringLiteral("sockUnlinked=%1 pending=%2 busy=%3 haloHidden=%4 qmlWarnings=%5 cfgUntouched=%6 stateUntouched=%7 rtUntouched=%8")
                        .arg(socketCleanedUp ? "true" : "false")
                        .arg(agentBridgeService.pendingOpCount())
                        .arg(agentBridgeService.busyTabCount())
                        .arg(haloHiddenAfterDisable ? "true" : "false")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(stateUntouched ? "true" : "false")
                        .arg(runtimeUntouched ? "true" : "false"));

                if (abFailures > 0) {
                    std::cerr << "ravel-shell: verify-agent-bridge FAILED (" << abFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-agent-bridge OK (13/13 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-35 / RAV-39 offscreen clipboard verification (`--verify-clipboard`):
        // Proves real round-trip copy & paste across Ladybird tabs (Gmail -> Netflix OTP input & onpaste),
        // external-to-web paste (Ctrl+V & context menu), Ctrl+X cut, Ctrl+Shift+V plain-text paste,
        // and editable web context menu actions.
        if (verifyClipboard && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int clipFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-clipboard [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++clipFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };
                auto evalJs = [&](Ravel::RavelWebViewItem* view, QString const& js) -> QString {
                    if (!view)
                        return {};
                    bool done = false;
                    QString out;
                    view->evaluateJavaScript(js, [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 4000);
                    return out;
                };
                auto sendShortcut = [&](Ravel::RavelWebViewItem* view, Qt::Key key, Qt::KeyboardModifiers mods, QString const& ctrlText) {
                    if (!view)
                        return;
                    view->forceActiveFocus();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    QKeyEvent press(QEvent::KeyPress, key, mods, ctrlText);
                    QKeyEvent release(QEvent::KeyRelease, key, mods, ctrlText);
                    QCoreApplication::sendEvent(view, &press);
                    QCoreApplication::sendEvent(view, &release);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* clipboard = QGuiApplication::clipboard();
                if (!tabMgr || !webCanvas || !clipboard || !verifyConfigSandboxDir.has_value()) {
                    std::cerr << "ravel-shell: verify-clipboard FAILED: missing shell components or clipboard\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-clipboard FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const gmailUrl = baseUrl + QStringLiteral("/clipboard-gmail");
                QString const netflixUrl = baseUrl + QStringLiteral("/clipboard-netflix");

                // Step 1: Tab 1 Gmail-like verification code -> select & Ctrl+C (with Linux Qt "\x03" control char)
                clipboard->setText(QStringLiteral("STALE-CLIPBOARD"), QClipboard::Clipboard);
                int const gmailTabId = tabMgr->createTab(gmailUrl, true);
                Ravel::RavelWebViewItem* gmailView = nullptr;
                bool const gmailReady = waitUntil([&]() {
                    gmailView = tabMgr->activeWebView();
                    return gmailView != nullptr && gmailView->hasLivePageView()
                        && gmailView->url() == gmailUrl && !gmailView->isLoading()
                        && gmailView->title() == QStringLiteral("Gmail Verification Code");
                }, 12000);

                bool step1Ok = false;
                QString step1Detail;
                if (gmailReady && gmailView) {
                    evalJs(gmailView, QStringLiteral(
                        "(function(){ var el = document.getElementById('code-input'); el.focus(); el.select(); return el.value; })()"));
                    sendShortcut(gmailView, Qt::Key_C, Qt::ControlModifier, QStringLiteral("\x03"));
                    bool const copied = waitUntil([&]() {
                        return clipboard->text(QClipboard::Clipboard) == QStringLiteral("482913");
                    }, 4000);
                    step1Ok = copied;
                    step1Detail = QStringLiteral("clipboard='%1'").arg(clipboard->text(QClipboard::Clipboard));
                } else {
                    step1Detail = QStringLiteral("gmail tab failed to load");
                }
                reportStep(QStringLiteral("1.gmail-ctrl-c"), step1Ok, step1Detail);

                // Step 2: Tab 2 Netflix-like OTP input + multi-box onpaste listener -> Ctrl+V (with Linux Qt "\x16")
                int const netflixTabId = tabMgr->createTab(netflixUrl, true);
                Ravel::RavelWebViewItem* netflixView = nullptr;
                bool const netflixReady = waitUntil([&]() {
                    netflixView = tabMgr->activeWebView();
                    return netflixView != nullptr && netflixView->hasLivePageView()
                        && netflixView->url() == netflixUrl && !netflixView->isLoading()
                        && netflixView->title() == QStringLiteral("Netflix Sign-In Code");
                }, 12000);

                bool step2Ok = false;
                QString step2Detail;
                if (step1Ok && netflixReady && netflixView) {
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp'); el.value = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier, QStringLiteral("\x16"));
                    QString otpVal;
                    bool const inputPasted = waitUntil([&]() {
                        otpVal = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));
                        return otpVal == QStringLiteral("482913");
                    }, 4000);

                    // Wait a short beat to prove zero double-paste!
                    QThread::msleep(120);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    otpVal = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));

                    // Also test JS onpaste listener (Netflix multi-box OTP pattern)
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp-box'); el.value = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier, QStringLiteral("\x16"));
                    QString pasteSummary;
                    bool const onPasteFired = waitUntil([&]() {
                        pasteSummary = evalJs(netflixView, QStringLiteral("window.__pasteEvents + ':' + window.__pastedText"));
                        return pasteSummary == QStringLiteral("1:482913");
                    }, 4000);
                    QThread::msleep(120);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    pasteSummary = evalJs(netflixView, QStringLiteral("window.__pasteEvents + ':' + window.__pastedText"));

                    step2Ok = inputPasted && otpVal == QStringLiteral("482913")
                        && onPasteFired && pasteSummary == QStringLiteral("1:482913");
                    step2Detail = QStringLiteral("otp='%1' onpaste='%2'").arg(otpVal, pasteSummary);
                } else {
                    step2Detail = QStringLiteral("netflix tab failed to load or step1 failed");
                }
                reportStep(QStringLiteral("2.netflix-ctrl-v-input-and-onpaste"), step2Ok, step2Detail);

                // Step 3: External-to-web paste (direct QGuiApplication::clipboard()->setText -> Ctrl+V & context Paste)
                bool step3Ok = false;
                QString step3Detail;
                if (netflixReady && netflixView) {
                    clipboard->setText(QStringLiteral("991122"), QClipboard::Clipboard);
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp'); el.value = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier, QStringLiteral("\x16"));
                    QString extCtrlV;
                    bool const extCtrlVOk = waitUntil([&]() {
                        extCtrlV = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));
                        return extCtrlV == QStringLiteral("991122");
                    }, 4000);

                    clipboard->setText(QStringLiteral("774455"), QClipboard::Clipboard);
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('otp'); el.value = ''; el.focus(); return 'ok'; })()"));
                    netflixView->pasteFromClipboard(false);
                    QString ctxPasteVal;
                    bool const ctxPasteOk = waitUntil([&]() {
                        ctxPasteVal = evalJs(netflixView, QStringLiteral("document.getElementById('otp').value"));
                        return ctxPasteVal == QStringLiteral("774455");
                    }, 4000);

                    step3Ok = extCtrlVOk && ctxPasteOk;
                    step3Detail = QStringLiteral("ctrlV='%1' ctxPaste='%2'").arg(extCtrlV, ctxPasteVal);
                } else {
                    step3Detail = QStringLiteral("netflix tab unavailable");
                }
                reportStep(QStringLiteral("3.external-to-web-paste"), step3Ok, step3Detail);

                // Step 4: Ctrl+A + Ctrl+X cut removes text & writes clipboard; Ctrl+Shift+V pastes plain text only
                bool step4Ok = false;
                QString step4Detail;
                if (netflixReady && netflixView) {
                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('cut-input'); el.focus(); return el.value; })()"));
                    sendShortcut(netflixView, Qt::Key_A, Qt::ControlModifier, QStringLiteral("\x01"));
                    sendShortcut(netflixView, Qt::Key_X, Qt::ControlModifier, QStringLiteral("\x18"));
                    QString cutRemaining;
                    bool const cutOk = waitUntil([&]() {
                        cutRemaining = evalJs(netflixView, QStringLiteral("document.getElementById('cut-input').value"));
                        return cutRemaining.isEmpty() && clipboard->text(QClipboard::Clipboard) == QStringLiteral("HELLO-WORLD");
                    }, 4000);
                    QString const cutClipText = clipboard->text(QClipboard::Clipboard);

                    // Put BOTH rich HTML and plain text on the system clipboard, then paste with Ctrl+Shift+V
                    auto* richMime = new QMimeData();
                    richMime->setHtml(QStringLiteral("<b>RICH-BOLD-77</b>"));
                    richMime->setText(QStringLiteral("PLAIN-TEXT-77"));
                    clipboard->setMimeData(richMime, QClipboard::Clipboard);

                    evalJs(netflixView, QStringLiteral(
                        "(function(){ var el = document.getElementById('rich-editor'); el.innerHTML = ''; el.focus(); return 'ok'; })()"));
                    sendShortcut(netflixView, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier, QStringLiteral("\x16"));
                    QString richResult;
                    bool const plainOk = waitUntil([&]() {
                        richResult = evalJs(netflixView, QStringLiteral(
                            "(function(){ var el = document.getElementById('rich-editor'); "
                            "return (el.textContent || '') + '|bold=' + (el.querySelector('b') ? '1' : '0'); })()"));
                        return richResult == QStringLiteral("PLAIN-TEXT-77|bold=0");
                    }, 4000);

                    step4Ok = cutOk && plainOk;
                    step4Detail = QStringLiteral("cutRemaining='%1' cutClip='%2' plain='%3'")
                        .arg(cutRemaining, cutClipText, richResult);
                } else {
                    step4Detail = QStringLiteral("netflix tab unavailable");
                }
                reportStep(QStringLiteral("4.ctrl-x-cut-and-ctrl-shift-v-plain"), step4Ok, step4Detail);

                // Step 5: Editable context menu exposes Cut / Copy / Paste / Paste as Plain Text / Select All
                bool step5Ok = false;
                QString step5Detail;
                {
                    QVariantMap fakeCtx;
                    fakeCtx.insert(QStringLiteral("pageUrl"), netflixUrl);
                    fakeCtx.insert(QStringLiteral("isEditable"), true);
                    fakeCtx.insert(QStringLiteral("hasSelection"), true);
                    fakeCtx.insert(QStringLiteral("selectedText"), QStringLiteral("482913"));
                    QVariant itemsVar;
                    QMetaObject::invokeMethod(
                        webCanvas,
                        "buildWebContextMenuItems",
                        Q_RETURN_ARG(QVariant, itemsVar),
                        Q_ARG(QVariant, fakeCtx));
                    QStringList ids;
                    for (QVariant const& v : itemsVar.toList()) {
                        QString const id = v.toMap().value(QStringLiteral("id")).toString();
                        if (!id.isEmpty())
                            ids.append(id);
                    }
                    step5Ok = ids.contains(QStringLiteral("web:cut-selection"))
                        && ids.contains(QStringLiteral("web:copy-selection"))
                        && ids.contains(QStringLiteral("web:paste"))
                        && ids.contains(QStringLiteral("web:paste-plain-text"))
                        && ids.contains(QStringLiteral("web:select-all"));
                    step5Detail = QStringLiteral("ids=[%1]").arg(ids.join(QStringLiteral(",")));
                }
                reportStep(QStringLiteral("5.editable-context-menu"), step5Ok, step5Detail);

                // Step 6: Mouse-drag & double-click text selection with visible dark/light highlight + Ctrl+C (RAV-39)
                bool step6Ok = false;
                QString step6Detail;
                {
                    QString const selUrl = baseUrl + QStringLiteral("/selection-test");
                    tabMgr->createTab(selUrl, true);
                    Ravel::RavelWebViewItem* selView = nullptr;
                    bool const selReady = waitUntil([&]() {
                        selView = tabMgr->activeWebView();
                        return selView != nullptr && selView->hasLivePageView()
                            && selView->url() == selUrl && !selView->isLoading()
                            && selView->title() == QStringLiteral("Selection Probe")
                            && selView->hasFrame();
                    }, 12000);
                    auto* qWin = qobject_cast<QQuickWindow*>(rootWindow);
                    struct SelectionCaseResult {
                        QString label;
                        bool ok { false };
                        QString sel;
                        QString clip;
                        int diffPx { 0 };
                        int maxDiff { 0 };
                    };
                    auto runSelectionCase = [&](QString const& label, QString const& rectJs, QString const& expectedSubstr, bool dblClick) -> SelectionCaseResult {
                        SelectionCaseResult out;
                        out.label = label;
                        if (!selReady || !selView || !qWin)
                            return out;
                        evalJs(selView, QStringLiteral("(function(){ window.getSelection().removeAllRanges(); return 'ok'; })()"));
                        waitUntil([&]() { return false; }, 120);
                        QString const rectJson = evalJs(selView, rectJs);
                        QJsonObject const r = QJsonDocument::fromJson(rectJson.toUtf8()).object();
                        double const rx = r.value(QStringLiteral("x")).toDouble();
                        double const ry = r.value(QStringLiteral("y")).toDouble();
                        double const rw = r.value(QStringLiteral("w")).toDouble();
                        double const rh = r.value(QStringLiteral("h")).toDouble();
                        if (rw <= 10.0 || rh <= 5.0)
                            return out;

                        QImage const beforeImg = selView->captureDisplayedFrameImage();
                        double const dpr = qWin->effectiveDevicePixelRatio();
                        QPointF const localStart(rx + 8.0, ry + rh * 0.5);
                        QPointF const localEnd(rx + std::min(rw - 8.0, 220.0), ry + rh * 0.5);
                        QPointF const sceneStart = selView->mapToScene(localStart);
                        QPointF const sceneEnd = selView->mapToScene(localEnd);
                        QPointF const globStart = qWin->mapToGlobal(sceneStart);
                        QPointF const globEnd = qWin->mapToGlobal(sceneEnd);

                        if (dblClick) {
                            QPointF const midLocal(rx + 36.0, ry + rh * 0.5);
                            QPointF const midScene = selView->mapToScene(midLocal);
                            QPointF const midGlob = qWin->mapToGlobal(midScene);
                            QMouseEvent p1(QEvent::MouseButtonPress, midScene, midGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            p1.setTimestamp(1000);
                            QMouseEvent r1(QEvent::MouseButtonRelease, midScene, midGlob, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            r1.setTimestamp(1020);
                            QMouseEvent p2(QEvent::MouseButtonPress, midScene, midGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            p2.setTimestamp(1080);
                            QMouseEvent d2(QEvent::MouseButtonDblClick, midScene, midGlob, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            d2.setTimestamp(1080);
                            QMouseEvent r2(QEvent::MouseButtonRelease, midScene, midGlob, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            r2.setTimestamp(1100);
                            QCoreApplication::sendEvent(qWin, &p1);
                            QCoreApplication::sendEvent(qWin, &r1);
                            QCoreApplication::sendEvent(qWin, &p2);
                            QCoreApplication::sendEvent(qWin, &d2);
                            QCoreApplication::sendEvent(qWin, &r2);
                        } else {
                            QMouseEvent press(QEvent::MouseButtonPress, sceneStart, globStart, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            press.setTimestamp(2000);
                            QCoreApplication::sendEvent(qWin, &press);
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            for (int i = 1; i <= 6; ++i) {
                                double const t = static_cast<double>(i) / 6.0;
                                QPointF const sPt = sceneStart + (sceneEnd - sceneStart) * t;
                                QPointF const gPt = globStart + (globEnd - globStart) * t;
                                QMouseEvent mv(QEvent::MouseMove, sPt, gPt, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                                mv.setTimestamp(2000 + static_cast<quint64>(i * 15));
                                QCoreApplication::sendEvent(qWin, &mv);
                                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                            }
                            QMouseEvent rel(QEvent::MouseButtonRelease, sceneEnd, globEnd, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            rel.setTimestamp(2120);
                            QCoreApplication::sendEvent(qWin, &rel);
                        }

                        waitUntil([&]() {
                            out.sel = evalJs(selView, QStringLiteral("(window.getSelection() ? window.getSelection().toString() : '')"));
                            return out.sel.contains(expectedSubstr);
                        }, 1500);
                        // Allow the final MouseMove/MouseUp selection update & repaint to settle before capturing.
                        waitUntil([&]() { return false; }, 160);
                        out.sel = evalJs(selView, QStringLiteral("(window.getSelection() ? window.getSelection().toString() : '')"));

                        QImage const afterImg = selView->captureDisplayedFrameImage();
                        if (!beforeImg.isNull() && !afterImg.isNull() && beforeImg.size() == afterImg.size()) {
                            int const x0 = std::clamp(static_cast<int>(rx * dpr), 0, afterImg.width() - 1);
                            int const y0 = std::clamp(static_cast<int>(ry * dpr), 0, afterImg.height() - 1);
                            int const x1 = std::clamp(static_cast<int>((rx + rw) * dpr), x0 + 1, afterImg.width());
                            int const y1 = std::clamp(static_cast<int>((ry + rh) * dpr), y0 + 1, afterImg.height());
                            for (int y = y0; y < y1; ++y) {
                                for (int x = x0; x < x1; ++x) {
                                    QRgb const a = beforeImg.pixel(x, y);
                                    QRgb const b = afterImg.pixel(x, y);
                                    int const d = std::max({ std::abs(qRed(a) - qRed(b)),
                                        std::abs(qGreen(a) - qGreen(b)),
                                        std::abs(qBlue(a) - qBlue(b)) });
                                    if (d > out.maxDiff)
                                        out.maxDiff = d;
                                    if (d >= 12)
                                        ++out.diffPx;
                                }
                            }
                        }

                        clipboard->setText(QStringLiteral("STALE-SEL"), QClipboard::Clipboard);
                        sendShortcut(selView, Qt::Key_C, Qt::ControlModifier, QStringLiteral("\x03"));
                        waitUntil([&]() {
                            return clipboard->text(QClipboard::Clipboard) == out.sel && !out.sel.isEmpty();
                        }, 2000);
                        out.clip = clipboard->text(QClipboard::Clipboard);
                        out.ok = !out.sel.isEmpty()
                            && out.sel.contains(expectedSubstr)
                            && out.clip == out.sel
                            && out.diffPx >= 200
                            && out.maxDiff >= 25;
                        return out;
                    };

                    auto const rLight = runSelectionCase(
                        QStringLiteral("light-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('plain-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Beta"),
                        false);
                    auto const rDark = runSelectionCase(
                        QStringLiteral("dark-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('dark-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Dark"),
                        false);
                    auto const rSlot = runSelectionCase(
                        QStringLiteral("slot-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('slot-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Reddit"),
                        false);
                    auto const rShadow = runSelectionCase(
                        QStringLiteral("shadow-drag"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('sc-host').shadowRoot.getElementById('shadow-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Shadow"),
                        false);
                    auto const rDbl = runSelectionCase(
                        QStringLiteral("dark-dblclick"),
                        QStringLiteral("JSON.stringify((()=>{const r=document.getElementById('dark-p').getBoundingClientRect();return {x:r.x,y:r.y,w:r.width,h:r.height};})())"),
                        QStringLiteral("Reddit"),
                        true);

                    step6Ok = selReady && rLight.ok && rDark.ok && rSlot.ok && rShadow.ok && rDbl.ok;
                    step6Detail = QStringLiteral("light=(%1,px=%2,max=%3) dark=(%4,px=%5,max=%6) slot=(%7,px=%8,max=%9) shadow=(%10,px=%11,max=%12) dbl=(%13,px=%14,max=%15)")
                        .arg(rLight.ok ? "ok" : "FAIL").arg(rLight.diffPx).arg(rLight.maxDiff)
                        .arg(rDark.ok ? "ok" : "FAIL").arg(rDark.diffPx).arg(rDark.maxDiff)
                        .arg(rSlot.ok ? "ok" : "FAIL").arg(rSlot.diffPx).arg(rSlot.maxDiff)
                        .arg(rShadow.ok ? "ok" : "FAIL").arg(rShadow.diffPx).arg(rShadow.maxDiff)
                        .arg(rDbl.ok ? "ok" : "FAIL").arg(rDbl.diffPx).arg(rDbl.maxDiff);
                }
                reportStep(QStringLiteral("6.mouse-drag-and-dblclick-selection"), step6Ok, step6Detail);

                (void)gmailTabId;
                (void)netflixTabId;
                if (clipFailures > 0) {
                    std::cerr << "ravel-shell: verify-clipboard FAILED (" << clipFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-clipboard OK (6/6 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-12 offscreen verification (`--verify-ricing-onboarding`):
        // 1. Boost CSS load + live hot-reload + domain disable removal
        // 2. Boost JS opt-in (allow_js=false blocks, allow_js=true runs once on http://) & scheme safety
        // 3. Vim link hints `f` + editable element guard + button click
        // 4. Vim background-tab hints `F` + http:// open + javascript: refusal
        // 5. Onboarding Wizard 5-step flow & read-only config.toml tolerance
        // 6. Zero QML warnings & live user config/state untouched
        if (verifyRicingOnboarding && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&]() {
                int ricingFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-ricing-onboarding [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString()))
                              << '\n' << std::flush;
                    if (!ok)
                        ++ricingFailures;
                };

                auto waitUntil = [](std::function<bool()> const& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    return pred();
                };

                auto evalJsSync = [&](Ravel::RavelWebViewItem* view, QString const& script, int timeoutMs = 4000) -> QString {
                    if (!view)
                        return {};
                    bool done = false;
                    QString out;
                    view->evaluateJavaScript(script, [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, timeoutMs);
                    return out;
                };

                auto* rootObj = engine.rootObjects().first();
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* wizardObj = rootObj->findChild<QObject*>(QStringLiteral("onboardingWizard"));
                auto* boostsMgr = Ravel::BoostsManager::instance();
                auto* vimCtrl = Ravel::VimHintController::instance();
                auto* onboardMgr = Ravel::OnboardingManager::instance();

                if (!tabMgr || !wizardObj || !boostsMgr || !vimCtrl || !onboardMgr || !verifyConfigSandboxDir.has_value()) {
                    std::cerr << "ravel-shell: verify-ricing-onboarding FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }

                Ravel::LoopbackVerifyHttpServer ricingServer;
                if (!ricingServer.start(INADDR_LOOPBACK) || ricingServer.port() == 0) {
                    std::cerr << "ravel-shell: verify-ricing-onboarding FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(ricingServer.port());
                QString const boostUrl = baseUrl + QStringLiteral("/ricing-boost");
                QString const vimUrl = baseUrl + QStringLiteral("/ricing-vim");
                QString const boostsDir = verifyConfigSandboxDir->filePath(QStringLiteral("config/ravel/boosts"));
                QDir().mkpath(boostsDir);
                QString const cssPath = boostsDir + QStringLiteral("/127.0.0.1.css");
                QString const jsPath = boostsDir + QStringLiteral("/127.0.0.1.js");

                auto writeTextFile = [](QString const& path, QByteArray const& data) {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(data);
                        f.flush();
                        f.close();
                    }
                };

                // Check 1: Boost CSS load + live hot-reload + domain disable removal
                writeTextFile(cssPath, "body { background-color: rgb(12, 34, 56) !important; }\n");
                boostsMgr->setBoostsDirForTesting(boostsDir, /*watchDir=*/true);

                int const boostTabId = tabMgr->createTab(boostUrl, true, -1, true);
                Ravel::RavelWebViewItem* boostView = nullptr;
                waitUntil([&]() {
                    boostView = tabMgr->webViewForTab(boostTabId);
                    return boostView && boostView->url().contains(QStringLiteral("/ricing-boost")) && !boostView->isLoading();
                }, 8000);

                QString bgInitial;
                bool const initialCssOk = waitUntil([&]() {
                    bgInitial = evalJsSync(
                        boostView,
                        QStringLiteral("(() => { const s = document.getElementById('ravel-boost-css'); return (s ? 'HAS:' : 'NO:') + getComputedStyle(document.body).backgroundColor; })()"),
                        1500);
                    return bgInitial.startsWith(QStringLiteral("HAS:")) && bgInitial.contains(QStringLiteral("12, 34, 56"));
                }, 4000);

                // Live hot-reload: edit CSS file on disk without refreshing page
                writeTextFile(cssPath, "body { background-color: rgb(78, 90, 123) !important; }\n");
                QString bgHotReload;
                bool const hotReloadOk = waitUntil([&]() {
                    bgHotReload = evalJsSync(
                        boostView,
                        QStringLiteral("getComputedStyle(document.body).backgroundColor"),
                        1500);
                    return bgHotReload.contains(QStringLiteral("78, 90, 123"));
                }, 4000);

                // Disable domain: <style id="ravel-boost-css"> immediately removed
                boostsMgr->setDomainEnabled(QStringLiteral("127.0.0.1"), false);
                QString afterDisable;
                bool const disableRemovedOk = waitUntil([&]() {
                    afterDisable = evalJsSync(
                        boostView,
                        QStringLiteral("(() => { const s = document.getElementById('ravel-boost-css'); return (s ? 'HAS:' : 'NONE:') + getComputedStyle(document.body).backgroundColor; })()"),
                        1500);
                    return afterDisable.startsWith(QStringLiteral("NONE:")) && afterDisable.contains(QStringLiteral("200, 200, 200"));
                }, 4000);
                boostsMgr->setDomainEnabled(QStringLiteral("127.0.0.1"), true);

                // S3 regression: navigating from a boosted domain (127.0.0.1) to a non-boosted domain
                // (localhost) must leave zero stale #ravel-boost-css behind!
                QString const unboostedUrl = QStringLiteral("http://localhost:%1/ricing-boost").arg(ricingServer.port());
                quint64 const genBeforeNav = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->loadUrl(unboostedUrl);
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeNav
                        && boostView->url().contains(QStringLiteral("localhost"))
                        && !boostView->isLoading();
                }, 6000);
                QString unboostedState;
                bool const unboostedCleanOk = waitUntil([&]() {
                    unboostedState = evalJsSync(
                        boostView,
                        QStringLiteral("(() => { const s = document.getElementById('ravel-boost-css'); return (s ? 'HAS:' : 'NONE:') + getComputedStyle(document.body).backgroundColor; })()"),
                        1500);
                    return unboostedState.startsWith(QStringLiteral("NONE:")) && unboostedState.contains(QStringLiteral("200, 200, 200"));
                }, 4000);

                // Navigate back to 127.0.0.1 for Check 2
                quint64 const genBeforeBack = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->loadUrl(boostUrl);
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeBack
                        && boostView->url().contains(QStringLiteral("127.0.0.1"))
                        && !boostView->isLoading();
                }, 6000);

                reportStep(
                    QStringLiteral("1.boost-css-hot-reload"),
                    initialCssOk && hotReloadOk && disableRemovedOk && unboostedCleanOk,
                    QStringLiteral("init=%1 hot=%2 disabled=%3 unboosted=%4").arg(bgInitial, bgHotReload, afterDisable, unboostedState));

                // Check 2: Boost JS opt-in & scheme safety
                writeTextFile(jsPath, "window.__ravelBoostJsRuns = (window.__ravelBoostJsRuns || 0) + 1;\n");
                boostsMgr->reload();
                bool const allowJsDefaultFalse = !config->boostsAllowJs();

                // Reload with allow_js=false -> JS must NOT run
                quint64 const genBeforeOff = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->reload();
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeOff && !boostView->isLoading();
                }, 6000);
                waitUntil([]() { return false; }, 150);
                QString const jsCountWhenOff = evalJsSync(
                    boostView,
                    QStringLiteral("String(window.__ravelBoostJsRuns || 0)"));

                // Enable allow_js=true -> reload -> JS runs once on http://
                config->setBoostsAllowJs(true);
                quint64 const genBeforeOn = boostView ? boostView->navigationGeneration() : 0;
                if (boostView)
                    boostView->reload();
                waitUntil([&]() {
                    return boostView && boostView->navigationGeneration() > genBeforeOn && !boostView->isLoading();
                }, 6000);
                QString jsCountWhenOn;
                bool const jsRanOnce = waitUntil([&]() {
                    jsCountWhenOn = evalJsSync(
                        boostView,
                        QStringLiteral("String(window.__ravelBoostJsRuns || 0)"),
                        1500);
                    return jsCountWhenOn == QStringLiteral("1");
                }, 4000);

                // Verify internal & about:blank schemes are strictly refused
                bool const schemeSafe = !Ravel::BoostsManager::isWebBoostEligibleUrl(QStringLiteral("ravel://settings"))
                    && !Ravel::BoostsManager::isWebBoostEligibleUrl(QStringLiteral("about:blank"))
                    && !Ravel::BoostsManager::isWebBoostEligibleUrl(QStringLiteral("file:///etc/passwd"))
                    && boostsMgr->combinedJsForUrl(QStringLiteral("ravel://settings")).isEmpty()
                    && boostsMgr->combinedJsForUrl(QStringLiteral("about:blank")).isEmpty();
                int const settingsTabId = tabMgr->openSettings(QStringLiteral("appearance"));
                waitUntil([&]() { return tabMgr->activeTabId() == settingsTabId; }, 1500);
                bool const settingsNoWebView = (tabMgr->webViewForTab(settingsTabId) == nullptr);
                tabMgr->closeTab(settingsTabId);
                config->setBoostsAllowJs(false);

                reportStep(
                    QStringLiteral("2.boost-js-opt-in-scheme-safety"),
                    allowJsDefaultFalse && jsCountWhenOff == QStringLiteral("0") && jsRanOnce && schemeSafe && settingsNoWebView,
                    QStringLiteral("defaultOff=%1 offRuns=%2 onRuns=%3 schemeSafe=%4")
                        .arg(allowJsDefaultFalse ? "true" : "false", jsCountWhenOff, jsCountWhenOn, schemeSafe ? "true" : "false"));

                // Check 3: Vim link hints `f` + editable guard + button activation
                int const vimTabId = tabMgr->createTab(vimUrl, true, -1, true);
                Ravel::RavelWebViewItem* vimView = nullptr;
                waitUntil([&]() {
                    vimView = tabMgr->webViewForTab(vimTabId);
                    return vimView && vimView->url().contains(QStringLiteral("/ricing-vim")) && !vimView->isLoading() && vimView->hasFrame();
                }, 8000);

                if (vimView)
                    vimView->forceActiveFocus();

                // Focus <input id="vim-search"> and send 'f' -> hints MUST NOT open, 'f' enters input
                evalJsSync(vimView, QStringLiteral("(() => { const el = document.getElementById('vim-search'); el.value = ''; el.focus(); return 'ok'; })()"));
                if (vimView) {
                    QKeyEvent pressF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QKeyEvent releaseF(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QCoreApplication::sendEvent(vimView, &pressF);
                    QCoreApplication::sendEvent(vimView, &releaseF);
                }
                QString inputValAfterF;
                bool const editableGuardOk = waitUntil([&]() {
                    inputValAfterF = evalJsSync(vimView, QStringLiteral("document.getElementById('vim-search').value"), 1000);
                    return !vimCtrl->isActive() && inputValAfterF == QStringLiteral("f");
                }, 3000) && !vimCtrl->isActive();

                // M1 regression: typing "offx" inside an <input> inside an <iframe> must NOT open hints
                // and must deliver the full "offx" text cleanly into the iframe input!
                QString iframeClickCoords;
                bool const iframeReady = waitUntil([&]() {
                    iframeClickCoords = evalJsSync(
                        vimView,
                        QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); const inp = fr && fr.contentDocument && fr.contentDocument.getElementById('iframe-input'); if (!inp) return ''; inp.value = ''; const r = fr.getBoundingClientRect(); if (r.width < 10 || r.height < 10) return ''; return Math.round(r.left + 36) + ',' + Math.round(r.top + 24); })()"),
                        1000);
                    return iframeClickCoords.contains(QLatin1Char(','));
                }, 4000);
                if (vimView && iframeReady) {
                    QStringList const xy = iframeClickCoords.split(QLatin1Char(','));
                    qreal const cx = xy.at(0).toDouble();
                    qreal const cy = xy.at(1).toDouble();
                    vimView->sendSyntheticClickForTesting(cx, cy);
                    waitUntil([&]() {
                        QString const activeTag = evalJsSync(
                            vimView,
                            QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); const inp = fr && fr.contentDocument && fr.contentDocument.getElementById('iframe-input'); return (document.activeElement ? document.activeElement.tagName : '') + ':' + (fr && fr.contentDocument && fr.contentDocument.activeElement === inp ? 'INP' : 'NO'); })()"),
                            1000);
                        return activeTag == QStringLiteral("IFRAME:INP");
                    }, 2000);
                    QString const word = QStringLiteral("offx");
                    for (QChar const ch : word) {
                        Qt::Key const k = static_cast<Qt::Key>(Qt::Key_A + (ch.toLatin1() - 'a'));
                        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier, QString(ch));
                        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier, QString(ch));
                        QCoreApplication::sendEvent(vimView, &kp);
                        QCoreApplication::sendEvent(vimView, &kr);
                    }
                }
                QString iframeInputVal;
                bool const iframeGuardOk = iframeReady && waitUntil([&]() {
                    iframeInputVal = evalJsSync(
                        vimView,
                        QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); const inp = fr && fr.contentDocument && fr.contentDocument.getElementById('iframe-input'); return inp ? inp.value : ''; })()"),
                        1000);
                    return !vimCtrl->isActive() && iframeInputVal == QStringLiteral("offx");
                }, 3000) && !vimCtrl->isActive();

                // Blur iframe & input, press 'f' -> hints open, test S2 wheel dismiss, then re-open & click button!
                evalJsSync(vimView, QStringLiteral("(() => { const fr = document.getElementById('vim-iframe'); if (fr && fr.contentDocument && fr.contentDocument.activeElement) fr.contentDocument.activeElement.blur(); if (document.activeElement) document.activeElement.blur(); window.__vimBtnClicked = false; return 'ok'; })()"));
                if (vimView) {
                    QKeyEvent pressF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QKeyEvent releaseF(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QCoreApplication::sendEvent(vimView, &pressF);
                    QCoreApplication::sendEvent(vimView, &releaseF);
                }
                bool const hintsOpenedForWheel = waitUntil([&]() { return vimCtrl->isActive() && vimCtrl->totalHintCount() >= 3; }, 4000);
                if (vimView && hintsOpenedForWheel) {
                    QWheelEvent wheelEvt(
                        QPointF(50, 50),
                        QPointF(50, 50),
                        QPoint(0, -120),
                        QPoint(0, -120),
                        Qt::NoButton,
                        Qt::NoModifier,
                        Qt::NoScrollPhase,
                        false);
                    QCoreApplication::sendEvent(vimView, &wheelEvt);
                }
                bool const wheelDismissedOk = hintsOpenedForWheel && !vimCtrl->isActive();

                if (vimView) {
                    QKeyEvent pressF(QEvent::KeyPress, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QKeyEvent releaseF(QEvent::KeyRelease, Qt::Key_F, Qt::NoModifier, QStringLiteral("f"));
                    QCoreApplication::sendEvent(vimView, &pressF);
                    QCoreApplication::sendEvent(vimView, &releaseF);
                }
                bool const hintsOpenedF = waitUntil([&]() { return vimCtrl->isActive() && vimCtrl->totalHintCount() >= 3; }, 4000);

                QString btnLabel;
                if (hintsOpenedF) {
                    // Find non-editable target with empty href (our <button id="vim-btn">)
                    for (QVariant const& v : vimCtrl->visibleHints()) {
                        QVariantMap const m = v.toMap();
                        if (!m.value(QStringLiteral("isEditable")).toBool()
                            && m.value(QStringLiteral("href")).toString().isEmpty()) {
                            btnLabel = m.value(QStringLiteral("label")).toString();
                            break;
                        }
                    }
                    for (QChar const ch : btnLabel) {
                        Qt::Key const k = static_cast<Qt::Key>(Qt::Key_A + (ch.toLatin1() - 'a'));
                        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier, QString(ch));
                        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier, QString(ch));
                        QCoreApplication::sendEvent(vimView, &kp);
                        QCoreApplication::sendEvent(vimView, &kr);
                    }
                }
                QString btnClickedStr;
                bool const btnClickedOk = !btnLabel.isEmpty()
                    && waitUntil([&]() {
                        btnClickedStr = evalJsSync(vimView, QStringLiteral("String(Boolean(window.__vimBtnClicked))"), 1000);
                        return !vimCtrl->isActive() && btnClickedStr == QStringLiteral("true");
                    }, 3000);

                reportStep(
                    QStringLiteral("3.vim-hints-f-and-editable-guard"),
                    editableGuardOk && iframeGuardOk && wheelDismissedOk && hintsOpenedF && btnClickedOk,
                    QStringLiteral("inputVal='%1' iframeVal='%2' wheelDismiss=%3 opened=%4 btnLabel='%5' clicked=%6")
                        .arg(inputValAfterF, iframeInputVal, wheelDismissedOk ? "true" : "false", hintsOpenedF ? "true" : "false", btnLabel, btnClickedStr));

                // Check 4: Vim background-tab hints `F` + N2 navigable-link filtering + URL safety
                int const tabCountBeforeF = tabMgr->rowCount();
                int const activeTabBeforeF = tabMgr->activeTabId();
                if (vimView) {
                    QKeyEvent pressShiftF(QEvent::KeyPress, Qt::Key_F, Qt::ShiftModifier, QStringLiteral("F"));
                    QKeyEvent releaseShiftF(QEvent::KeyRelease, Qt::Key_F, Qt::ShiftModifier, QStringLiteral("F"));
                    QCoreApplication::sendEvent(vimView, &pressShiftF);
                    QCoreApplication::sendEvent(vimView, &releaseShiftF);
                }
                bool const hintsOpenedBg = waitUntil([&]() {
                    return vimCtrl->isActive() && vimCtrl->backgroundMode() && vimCtrl->totalHintCount() >= 1;
                }, 4000);

                QString httpLinkLabel;
                bool onlyNavigableLinksHinted = hintsOpenedBg && (vimCtrl->totalHintCount() == 1);
                if (hintsOpenedBg) {
                    for (QVariant const& v : vimCtrl->visibleHints()) {
                        QVariantMap const m = v.toMap();
                        QString const href = m.value(QStringLiteral("href")).toString();
                        if (!Ravel::TabManager::isWebNavigableUrl(href))
                            onlyNavigableLinksHinted = false;
                        if (href.contains(QStringLiteral("/ricing-dest")))
                            httpLinkLabel = m.value(QStringLiteral("label")).toString();
                    }
                    for (QChar const ch : httpLinkLabel) {
                        Qt::Key const k = static_cast<Qt::Key>(Qt::Key_A + (ch.toLatin1() - 'a'));
                        QKeyEvent kp(QEvent::KeyPress, k, Qt::NoModifier, QString(ch));
                        QKeyEvent kr(QEvent::KeyRelease, k, Qt::NoModifier, QString(ch));
                        QCoreApplication::sendEvent(vimView, &kp);
                        QCoreApplication::sendEvent(vimView, &kr);
                    }
                }
                bool const bgOpenedOk = !httpLinkLabel.isEmpty()
                    && waitUntil([&]() { return !vimCtrl->isActive() && tabMgr->rowCount() == tabCountBeforeF + 1; }, 3000)
                    && tabMgr->activeTabId() == activeTabBeforeF;

                bool bgTabHasDestUrl = false;
                for (int i = 0; i < tabMgr->rowCount(); ++i) {
                    if (auto const* t = tabMgr->tabAt(i); t && (t->url.contains(QStringLiteral("/ricing-dest")) || t->initialUrl.contains(QStringLiteral("/ricing-dest")))) {
                        bgTabHasDestUrl = true;
                        break;
                    }
                }

                QString const jsLinkRan = evalJsSync(vimView, QStringLiteral("String(Boolean(window.__vimJsLinkRan))"));
                bool const jsNeverRan = (jsLinkRan == QStringLiteral("false"));

                reportStep(
                    QStringLiteral("4.vim-hints-shift-f-url-safety"),
                    hintsOpenedBg && onlyNavigableLinksHinted && bgOpenedOk && bgTabHasDestUrl && jsNeverRan,
                    QStringLiteral("bgHintCount=%1 onlyNav=%2 httpLabel='%3' bgOpened=%4 jsRan=%5")
                        .arg(QString::number(onlyNavigableLinksHinted ? 1 : 0),
                            onlyNavigableLinksHinted ? "true" : "false",
                            httpLinkLabel,
                            (bgOpenedOk && bgTabHasDestUrl) ? "true" : "false",
                            jsLinkRan));

                // Check 5: Onboarding Wizard 5-step flow & read-only config tolerance
                QString const roStoreFile = verifyConfigSandboxDir->filePath(QStringLiteral("nix-store/ro-config.toml"));
                writeTextFile(roStoreFile, "[theme]\nmode = \"dark\"\n");
                ::chmod(QFile::encodeName(roStoreFile).constData(), 0444);
                QString const roCfgLink = verifyConfigSandboxDir->filePath(QStringLiteral("ro-profile/config.toml"));
                QDir().mkpath(QFileInfo(roCfgLink).absolutePath());
                QFile::remove(roCfgLink);
                bool const roLinkCreated = QFile::link(roStoreFile, roCfgLink);

                QString const onboardStatePath = verifyConfigSandboxDir->filePath(QStringLiteral("state/ravel/onboarding.json"));
                QString const onboardSessionPath = verifyConfigSandboxDir->filePath(QStringLiteral("ro-profile/session.json"));
                QFile::remove(onboardStatePath);
                QString const fakeBinDir = verifyConfigSandboxDir->filePath(QStringLiteral("fake-bin"));
                writeTextFile(fakeBinDir + QStringLiteral("/fuzzel"), "#!/bin/sh\nexit 0\n");
                writeTextFile(fakeBinDir + QStringLiteral("/dmenu"), "#!/bin/sh\nexit 0\n");
                ::chmod(QFile::encodeName(fakeBinDir + QStringLiteral("/fuzzel")).constData(), 0755);
                ::chmod(QFile::encodeName(fakeBinDir + QStringLiteral("/dmenu")).constData(), 0755);

                config->loadFromPaths(roCfgLink, verifySandboxThemePath, false);
                config->setPersistenceEnabled(true);
                bool const configIsReadOnly = config->readOnlyConfig();

                onboardMgr->setPathsForTesting(onboardStatePath, roCfgLink, onboardSessionPath);
                onboardMgr->setPathDirsForTesting({ fakeBinDir });
                onboardMgr->openWizard();
                bool const wizardOpened = waitUntil([&]() {
                    return onboardMgr->isOpen() && wizardObj->property("visible").toBool();
                }, 2000);

                bool steppedAllFive = wizardOpened && wizardObj->property("currentStep").toInt() == 0;
                for (int expectedStep = 1; expectedStep <= 4 && steppedAllFive; ++expectedStep) {
                    QMetaObject::invokeMethod(wizardObj, "nextStep");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    if (wizardObj->property("currentStep").toInt() != expectedStep)
                        steppedAllFive = false;
                }
                if (steppedAllFive)
                    QMetaObject::invokeMethod(wizardObj, "finishWizard");
                bool const wizardClosed = waitUntil([&]() {
                    return !onboardMgr->isOpen() && !wizardObj->property("visible").toBool();
                }, 2000);

                QFile stateFile(onboardStatePath);
                bool stateJsonOk = false;
                if (stateFile.open(QIODevice::ReadOnly)) {
                    QJsonDocument const sdoc = QJsonDocument::fromJson(stateFile.readAll());
                    stateFile.close();
                    stateJsonOk = sdoc.isObject()
                        && sdoc.object().value(QStringLiteral("completed")).toBool(false)
                        && sdoc.object().value(QStringLiteral("version")).toInt(0) == 1;
                }
                // Confirm second launch does NOT re-open wizard even when config.toml is absent
                QString const freshMissingCfg = verifyConfigSandboxDir->filePath(QStringLiteral("fresh-profile/config.toml"));
                onboardMgr->setPathsForTesting(onboardStatePath, freshMissingCfg, onboardSessionPath);
                bool const secondLaunchSkips = onboardMgr->isCompleted() && !onboardMgr->shouldAutoShow();

                reportStep(
                    QStringLiteral("5.onboarding-5-step-readonly-config"),
                    roLinkCreated && configIsReadOnly && steppedAllFive && wizardClosed && stateJsonOk && secondLaunchSkips,
                    QStringLiteral("readOnly=%1 stepped5=%2 closed=%3 stateJson=%4 skip2nd=%5")
                        .arg(configIsReadOnly ? "true" : "false",
                            steppedAllFive ? "true" : "false",
                            wizardClosed ? "true" : "false",
                            stateJsonOk ? "true" : "false",
                            secondLaunchSkips ? "true" : "false"));

                // Check 6: Zero QML warnings & live user config/state untouched
                QFileInfo const realCfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (realCfgAfter.exists() == realUserRavelExistedBefore)
                    && (!realUserRavelExistedBefore || realCfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const realStateAfter(realUserRavelStateDir);
                bool const stateUntouched = (realStateAfter.exists() == realUserStateExistedBefore)
                    && (!realUserStateExistedBefore || realStateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                bool const zeroWarnings = qmlWarnings.isEmpty();

                reportStep(
                    QStringLiteral("6.zero-warnings-and-isolation"),
                    zeroWarnings && cfgUntouched && stateUntouched,
                    QStringLiteral("qmlWarnings=%1 cfgUntouched=%2 stateUntouched=%3")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false", stateUntouched ? "true" : "false"));

                ricingServer.stop();
                boostsMgr->clearTestingOverrides();
                onboardMgr->clearTestingOverrides();

                if (ricingFailures > 0) {
                    std::cerr << "ravel-shell: verify-ricing-onboarding FAILED (" << ricingFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-ricing-onboarding OK (6/6 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-40 offscreen pop-outs verification (`--verify-popouts`):
        // 21-step gate covering URL pill hover reveal, Site Controls frosted card, concentric
        // geometry & right-sidebar mirroring, real C++ API wiring, and TabHoverPopover dwell/glide/grace/bridge/tiles.
        if (verifyPopouts && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int popFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-popouts [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++popFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    return pred();
                };
                auto waitMs = [&](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                };

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* chromeHost = rootWindow->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
                auto* sidebar = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                auto* urlPill = rootWindow->findChild<QQuickItem*>(QStringLiteral("urlPill"));
                auto* siteControls = rootWindow->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
                auto* tabHoverCard = rootWindow->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                auto* clipboard = QGuiApplication::clipboard();
                auto* boostsMgr = Ravel::BoostsManager::instance();
                auto* actionsMgr = Ravel::ContextActionsManager::instance();
                if (!quickWin || !tabMgr || !webCanvas || !chromeHost || !sidebar || !urlPill
                    || !siteControls || !tabHoverCard || !clipboard || !boostsMgr || !actionsMgr
                    || !verifyConfigSandboxDir.has_value()) {
                    std::cerr << "ravel-shell: verify-popouts FAILED: missing core shell components\n";
                    QCoreApplication::exit(1);
                    return;
                }

                // Ensure windowActive=true under offscreen QPA so tab hover cards are not suppressed.
                chromeHost->setProperty("windowActiveOverride", true);
                quickWin->requestActivate();
                QCoreApplication::processEvents();

                // Configure sandboxed Boosts + Send-To Actions hooks (zero touches to live ~/.config/ravel).
                QString const sandboxRoot = verifyConfigSandboxDir->path();
                QString const boostsDir = sandboxRoot + QStringLiteral("/boosts");
                QString const actionsDir = sandboxRoot + QStringLiteral("/actions");
                QDir().mkpath(boostsDir);
                QDir().mkpath(actionsDir);
                QStringList openedBoostPaths;
                boostsMgr->setBoostsDirForTesting(boostsDir, /*watchDir=*/false);
                boostsMgr->setOpenFolderHookForTesting([&](QString const& path) {
                    openedBoostPaths.append(path);
                    return true;
                });
                {
                    QFile f(actionsDir + QStringLiteral("/copy-title.toml"));
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(
                            "id = \"copy-title\"\n"
                            "label = \"Copy Page Title\"\n"
                            "scopes = [\"page\"]\n"
                            "template = \"{title}\"\n"
                            "enabled = true\n");
                        f.close();
                    }
                }
                actionsMgr->setActionsDirForTesting(actionsDir, /*watchDir=*/false);
                QString lastActionSucceededId;
                QObject::connect(actionsMgr, &Ravel::ContextActionsManager::actionSucceeded, &app,
                    [&](QString const& actionId, QString const&, QString const&) {
                        lastActionSucceededId = actionId;
                    });
                actionsMgr->setClipboardHookForTesting([&](QString const&) { return true; });

                config->setSidebarSide(QStringLiteral("left"));
                config->setSidebarCollapsed(false);
                config->setMotionMode(QStringLiteral("full"));
                config->setAutomationEnabled(false);
                config->setActionsEnabled(true);
                config->setBoostsEnabled(true);
                config->setTabHoverCards(true);

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-popouts FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const pageUrl = baseUrl + QStringLiteral("/popouts-page");
                QString const otherUrl = baseUrl + QStringLiteral("/popouts-other");

                // Helper to find items inside Popup contentItem or window tree
                std::function<QQuickItem*(QQuickItem*, QString const&)> findVisual = [&](QQuickItem* node, QString const& name) -> QQuickItem* {
                    if (!node)
                        return nullptr;
                    if (node->objectName() == name)
                        return node;
                    for (QQuickItem* child : node->childItems()) {
                        if (auto* f = findVisual(child, name))
                            return f;
                    }
                    return nullptr;
                };
                auto popupItem = [](QObject* popup) -> QQuickItem* {
                    return qobject_cast<QQuickItem*>(popup->property("contentItem").value<QObject*>());
                };

                // Step 1: Load /popouts-page -> verify two-tone URL pill at rest
                int const pageTabId = tabMgr->createTab(pageUrl, true);
                bool const pageLoaded = waitUntil([&]() {
                    auto* v = tabMgr->activeWebView();
                    return v && v->hasLivePageView() && v->url() == pageUrl && !v->isLoading()
                        && v->title() == QStringLiteral("Popouts page title that is long enough to fade");
                }, 12000);
                waitMs(60);

                auto* idleText = findVisual(urlPill, QStringLiteral("urlPillIdleText"));
                auto* pathText = findVisual(urlPill, QStringLiteral("urlPillPathText"));
                auto* pillMore = findVisual(urlPill, QStringLiteral("urlPillMore"));
                auto* pillActions = findVisual(urlPill, QStringLiteral("urlPillActions"));
                auto* pillCopyBtn = findVisual(urlPill, QStringLiteral("urlPillCopyButton"));
                auto* pillSiteBtn = findVisual(urlPill, QStringLiteral("urlPillSiteControlsButton"));
                auto* urlInput = findVisual(urlPill, QStringLiteral("urlInput"));

                waitUntil([&]() {
                    return pillMore && qAbs(pillMore->opacity() - 1.0) < 0.05;
                }, 600);

                qreal const step1IdleX = idleText ? idleText->mapToItem(urlPill, QPointF(0, 0)).x() : -1.0;
                bool const step1Ok = pageLoaded && idleText && pathText && pillMore && pillActions
                    && idleText->property("text").toString() == QStringLiteral("127.0.0.1")
                    && pathText->property("text").toString() == QStringLiteral("/popouts-page")
                    && qAbs(pillMore->opacity() - 1.0) < 0.05
                    && pillActions->opacity() < 0.05;
                reportStep(QStringLiteral("1.pill-rest-two-tone"), step1Ok,
                    QStringLiteral("host='%1' path='%2' moreOp=%3 actOp=%4")
                        .arg(idleText ? idleText->property("text").toString() : QString())
                        .arg(pathText ? pathText->property("text").toString() : QString())
                        .arg(pillMore ? pillMore->opacity() : -1.0)
                        .arg(pillActions ? pillActions->opacity() : -1.0));

                // Step 2: Hovering URL text or Reader Mode badge MUST NOT expand tray or shift Reader Mode badge X;
                // hovering trailing "..." reveals actions right-to-left without moving host text, and gliding onto
                // Copy URL holds the tray open with zero flicker!
                auto* pillReaderBadge = findVisual(urlPill, QStringLiteral("urlPillReaderBadge"));
                auto* pillReaderBtn = findVisual(urlPill, QStringLiteral("urlPillReaderBadgeButton"));
                urlPill->setProperty("readerState", QStringLiteral("on"));
                waitUntil([&]() {
                    return pillReaderBadge && pillReaderBadge->isVisible()
                        && pillReaderBadge->opacity() > 0.95
                        && pillReaderBadge->scale() > 0.99;
                }, 800);
                qreal const badgeRestX = pillReaderBadge ? pillReaderBadge->x() : -1.0;

                // Hover URL text -> stays collapsed & Reader Mode badge stationary
                QPointF const urlTextScene = urlPill->mapToScene(QPointF(40.0, urlPill->height() * 0.5));
                {
                    QHoverEvent hvText(QEvent::HoverMove, urlTextScene, urlTextScene, urlTextScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvText);
                    waitMs(60);
                }
                qreal const badgeXOnText = pillReaderBadge ? pillReaderBadge->x() : -2.0;
                bool const textHoverCollapsed = !urlPill->property("revealed").toBool()
                    && pillActions && pillActions->opacity() < 0.05
                    && qAbs(badgeXOnText - badgeRestX) < 0.1;

                // Hover directly over Reader Mode badge -> stays collapsed & Reader Mode badge 100% stationary
                bool badgeHoverStationary = false;
                if (pillReaderBtn) {
                    QPointF const badgeScene = pillReaderBtn->mapToScene(QPointF(pillReaderBtn->width() * 0.5, pillReaderBtn->height() * 0.5));
                    QHoverEvent hvBadge(QEvent::HoverMove, badgeScene, badgeScene, urlTextScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvBadge);
                    waitMs(60);
                    qreal const badgeXOnSelf = pillReaderBadge ? pillReaderBadge->x() : -3.0;
                    badgeHoverStationary = !urlPill->property("revealed").toBool()
                        && pillActions && pillActions->opacity() < 0.05
                        && qAbs(badgeXOnSelf - badgeRestX) < 0.1;
                }

                // Hover trailing "..." trigger -> expands right-to-left cleanly without shifting host text
                QPointF const moreScene = pillMore
                    ? pillMore->mapToScene(QPointF(pillMore->width() * 0.5, pillMore->height() * 0.5))
                    : urlPill->mapToScene(QPointF(urlPill->width() - 16.0, urlPill->height() * 0.5));
                {
                    QHoverEvent hvMore(QEvent::HoverMove, moreScene, moreScene, urlTextScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvMore);
                }
                bool const revealSettled = waitUntil([&]() {
                    return pillActions && pillMore
                        && qAbs(pillActions->opacity() - 1.0) < 0.05
                        && pillMore->opacity() < 0.05;
                }, 1500);
                qreal const step2IdleX = idleText ? idleText->mapToItem(urlPill, QPointF(0, 0)).x() : -2.0;
                qreal const siteBtnX = pillSiteBtn ? pillSiteBtn->mapToItem(urlPill, QPointF(0, 0)).x() : -1.0;
                qreal const copyBtnX = pillCopyBtn ? pillCopyBtn->mapToItem(urlPill, QPointF(0, 0)).x() : -1.0;

                // Glide left from "..." onto Copy URL button -> tray stays open past 120ms collapse delay
                bool glideHeldOpen = false;
                if (pillCopyBtn) {
                    QPointF const copyScene = pillCopyBtn->mapToScene(QPointF(pillCopyBtn->width() * 0.5, pillCopyBtn->height() * 0.5));
                    QHoverEvent hvCopy(QEvent::HoverMove, copyScene, copyScene, moreScene, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &hvCopy);
                    waitMs(180);
                    glideHeldOpen = urlPill->property("revealed").toBool()
                        && pillActions && pillActions->opacity() > 0.95;
                }

                // Restore readerState off and hold tray revealed for subsequent action steps (3..13)
                urlPill->setProperty("readerState", QStringLiteral("off"));
                urlPill->setProperty("forceRevealForTesting", true);
                waitMs(40);

                bool const step2Ok = textHoverCollapsed && badgeHoverStationary
                    && revealSettled && glideHeldOpen && pillSiteBtn && pillCopyBtn
                    && pillSiteBtn->isVisible() && pillCopyBtn->isVisible()
                    && siteBtnX > copyBtnX
                    && qAbs(step2IdleX - step1IdleX) < 0.5;
                reportStep(QStringLiteral("2.pill-hover-reveal"), step2Ok,
                    QStringLiteral("textColl=%1 badgeStat=%2 glide=%3 siteX=%4 copyX=%5 idleX=%6->%7")
                        .arg(textHoverCollapsed).arg(badgeHoverStationary).arg(glideHeldOpen)
                        .arg(siteBtnX).arg(copyBtnX).arg(step1IdleX).arg(step2IdleX));

                // Step 3: Invoke urlPillCopyButton.clicked() -> clipboard + copy morph + no edit focus
                clipboard->setText(QStringLiteral("STALE"), QClipboard::Clipboard);
                if (pillCopyBtn)
                    QMetaObject::invokeMethod(pillCopyBtn, "clicked");
                auto* copyIcon = findVisual(urlPill, QStringLiteral("urlPillCopyIcon"));
                bool const step3Ok = waitUntil([&]() {
                    return clipboard->text(QClipboard::Clipboard) == pageUrl;
                }, 1000) && copyIcon && copyIcon->property("copied").toBool()
                    && urlInput && !urlInput->hasActiveFocus();
                reportStep(QStringLiteral("3.pill-copy-action"), step3Ok,
                    QStringLiteral("clip='%1' copied=%2 editFocus=%3")
                        .arg(clipboard->text(QClipboard::Clipboard))
                        .arg(copyIcon ? copyIcon->property("copied").toBool() : false)
                        .arg(urlInput ? urlInput->hasActiveFocus() : true));

                // Step 4: Open Site Controls -> verify concentric geometry, sidebar clearance, overlayCovered, active button
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                bool const scOpen = waitUntil([&]() {
                    return siteControls->property("visible").toBool()
                        && siteControls->property("opacity").toDouble() > 0.9;
                }, 1500);
                qreal const gap = 8.0; // default density sidebarPadX
                qreal const scX = siteControls->property("x").toDouble();
                qreal const scY = siteControls->property("y").toDouble();
                int const scRadius = siteControls->property("radius").toInt();
                int const expectedRadius = std::min(18, std::max(10, config->windowRadius() - static_cast<int>(gap)));
                QPointF const canvasPos = webCanvas->mapToScene(QPointF(0, 0));
                qreal const sidebarRightEdge = sidebar->mapToScene(QPointF(sidebar->width(), 0)).x();
                auto* activeView = tabMgr->activeWebView();
                bool const subsurfaceCoveredOk = (!activeView || !activeView->usesWaylandSubsurface())
                    || activeView->overlayCovered();
                bool const step4Ok = scOpen
                    && qAbs(scX - (canvasPos.x() + gap)) <= 0.5
                    && qAbs(scY - (canvasPos.y() + gap)) <= 0.5
                    && scX >= sidebarRightEdge + gap - 0.5
                    && scRadius == expectedRadius
                    && webCanvas->property("sidebarHasOpenOverlay").toBool()
                    && subsurfaceCoveredOk
                    && pillSiteBtn && pillSiteBtn->property("active").toBool();
                reportStep(QStringLiteral("4.site-controls-geometry"), step4Ok,
                    QStringLiteral("pos=(%1,%2) canvas=(%3,%4) r=%5/%6 overlay=%7")
                        .arg(scX).arg(scY).arg(canvasPos.x()).arg(canvasPos.y())
                        .arg(scRadius).arg(expectedRadius)
                        .arg(webCanvas->property("sidebarHasOpenOverlay").toBool()));

                // Step 5: Real mouse click on sliders button again -> closes and stays closed after 300ms (toggle guard)
                if (pillSiteBtn) {
                    QPointF const btnCenter = pillSiteBtn->mapToScene(QPointF(pillSiteBtn->width() / 2.0, pillSiteBtn->height() / 2.0));
                    QMouseEvent press(QEvent::MouseButtonPress, btnCenter, btnCenter, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, btnCenter, btnCenter, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &press);
                    QCoreApplication::sendEvent(quickWin, &release);
                }
                bool const closedAfterClick = waitUntil([&]() {
                    return !siteControls->property("visible").toBool();
                }, 1000);
                waitMs(320);
                bool const step5Ok = closedAfterClick && !siteControls->property("visible").toBool();
                reportStep(QStringLiteral("5.site-controls-toggle-guard"), step5Ok,
                    QStringLiteral("visible=%1").arg(siteControls->property("visible").toBool()));

                // Step 6: Reopen; Zoom tile wheel +1 -> 110%, stepper open, reset -> 1.0 + zoom-in icon
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                QQuickItem* scRoot = popupItem(siteControls);
                auto* zoomTile = findVisual(scRoot, QStringLiteral("siteControlsTile_zoom"));
                auto* zoomStepper = findVisual(scRoot, QStringLiteral("siteControlsZoomStepper"));
                auto* zoomResetBtn = findVisual(scRoot, QStringLiteral("siteControlsZoomReset"));
                if (zoomTile)
                    QMetaObject::invokeMethod(zoomTile, "wheel", Q_ARG(int, 1));
                waitMs(60);
                double const zoomedLvl = tabMgr->activeZoomLevel();
                QString const zoomedText = zoomTile ? zoomTile->property("valueText").toString() : QString();
                if (zoomTile)
                    QMetaObject::invokeMethod(zoomTile, "clicked");
                waitUntil([&]() { return zoomStepper && zoomStepper->height() > 20.0; }, 800);
                if (zoomResetBtn)
                    QMetaObject::invokeMethod(zoomResetBtn, "triggerReset");
                waitMs(60);
                double const resetLvl = tabMgr->activeZoomLevel();
                QString const resetIcon = zoomTile ? zoomTile->property("iconName").toString() : QString();
                bool const step6Ok = qAbs(zoomedLvl - 1.1) < 0.02
                    && zoomedText == QStringLiteral("110%")
                    && qAbs(resetLvl - 1.0) < 0.02
                    && resetIcon == QStringLiteral("zoom-in");
                reportStep(QStringLiteral("6.site-controls-zoom"), step6Ok,
                    QStringLiteral("zoom=%1 text='%2' reset=%3 icon='%4'").arg(zoomedLvl).arg(zoomedText).arg(resetLvl).arg(resetIcon));

                // Step 7: Always Open in Fallback toggle on -> config contains 127.0.0.1, subtitle starts with "On", toggle off -> removed
                auto* fallbackRow = findVisual(scRoot, QStringLiteral("siteControlRow_fallback"));
                auto* fallbackToggle = findVisual(scRoot, QStringLiteral("siteControlsFallbackToggle"));
                if (fallbackToggle)
                    QMetaObject::invokeMethod(fallbackToggle, "flip");
                waitMs(50);
                bool const fbAdded = config->fallbackDomains().contains(QStringLiteral("127.0.0.1"));
                QString const fbSubOn = fallbackRow ? fallbackRow->property("subtitle").toString() : QString();
                if (fallbackToggle)
                    QMetaObject::invokeMethod(fallbackToggle, "flip");
                waitMs(50);
                bool const fbRemoved = !config->fallbackDomains().contains(QStringLiteral("127.0.0.1"));
                bool const step7Ok = fbAdded && fbSubOn.startsWith(QStringLiteral("On")) && fbRemoved;
                reportStep(QStringLiteral("7.site-controls-fallback"), step7Ok,
                    QStringLiteral("added=%1 sub='%2' removed=%3")
                        .arg(fbAdded).arg(fbSubOn).arg(fbRemoved));

                // Step 8: Boost row "Create" -> file exists, subtitle "On · 127.0.0.1.css", toggle off -> disabled, Tools Boost tile -> open hook
                auto* boostRow = findVisual(scRoot, QStringLiteral("siteControlRow_boost"));
                auto* boostCreateBtn = findVisual(scRoot, QStringLiteral("siteControlsBoostCreateButton"));
                auto* boostToggle = findVisual(scRoot, QStringLiteral("siteControlsBoostToggle"));
                auto* boostTool = findVisual(scRoot, QStringLiteral("siteControlsTool_boost"));
                if (boostCreateBtn)
                    QMetaObject::invokeMethod(boostCreateBtn, "createNow");
                waitMs(60);
                bool const cssFileExists = QFileInfo::exists(boostsDir + QStringLiteral("/127.0.0.1.css"));
                QString const boostSubOn = boostRow ? boostRow->property("subtitle").toString() : QString();
                if (boostToggle)
                    QMetaObject::invokeMethod(boostToggle, "flip");
                waitMs(50);
                bool const boostDisabled = config->isBoostDomainDisabled(QStringLiteral("127.0.0.1"));
                if (boostTool)
                    QMetaObject::invokeMethod(boostTool, "clicked");
                waitMs(40);
                bool const openHookHit = !openedBoostPaths.isEmpty()
                    && openedBoostPaths.last().endsWith(QStringLiteral("/127.0.0.1.css"));
                bool const step8Ok = cssFileExists
                    && boostSubOn == QStringLiteral("On \u00B7 127.0.0.1.css")
                    && boostDisabled && openHookHit;
                reportStep(QStringLiteral("8.site-controls-boost"), step8Ok,
                    QStringLiteral("exists=%1 sub='%2' disabled=%3 hook='%4'")
                        .arg(cssFileExists).arg(boostSubOn).arg(boostDisabled)
                        .arg(openedBoostPaths.isEmpty() ? QString() : openedBoostPaths.last()));

                // Step 9: Automation Background Reads row
                auto* readsRow = findVisual(scRoot, QStringLiteral("siteControlRow_backgroundReads"));
                bool const readsHiddenWhenOff = !readsRow || !readsRow->isVisible();
                config->setAutomationEnabled(true);
                QString const activeSpaceId = tabMgr->activeWorkspaceId();
                config->setSpaceAutomationTrust(activeSpaceId, QStringLiteral("read-only"));
                waitMs(60);
                bool const readsVisibleWhenOn = readsRow && readsRow->isVisible();
                QString const readsSubBlocked = readsRow ? readsRow->property("subtitle").toString() : QString();
                auto* readsToggle = findVisual(scRoot, QStringLiteral("siteControlsReadsToggle"));
                if (readsToggle)
                    QMetaObject::invokeMethod(readsToggle, "flip");
                waitMs(50);
                bool const readsDomainAdded = config->spaceAutomationAllowedDomains(activeSpaceId).contains(QStringLiteral("127.0.0.1"));
                if (readsToggle)
                    QMetaObject::invokeMethod(readsToggle, "flip");
                waitMs(50);
                bool const readsDomainRemoved = !config->spaceAutomationAllowedDomains(activeSpaceId).contains(QStringLiteral("127.0.0.1"));
                config->setAutomationEnabled(false);
                bool const step9Ok = readsHiddenWhenOff && readsVisibleWhenOn
                    && readsSubBlocked.startsWith(QStringLiteral("Blocked in "))
                    && readsDomainAdded && readsDomainRemoved;
                reportStep(QStringLiteral("9.site-controls-reads"), step9Ok,
                    QStringLiteral("hiddenOff=%1 visOn=%2 sub='%3' added=%4 removed=%5")
                        .arg(readsHiddenWhenOff).arg(readsVisibleWhenOn)
                        .arg(readsSubBlocked)
                        .arg(readsDomainAdded).arg(readsDomainRemoved));

                // Step 10: Send To flyout -> trigger copy-title -> actionSucceeded + card closed
                auto* sendToTile = findVisual(scRoot, QStringLiteral("siteControlsTool_sendTo"));
                auto* sendToFlyout = siteControls->findChild<QObject*>(QStringLiteral("siteControlsSendToFlyout"));
                lastActionSucceededId.clear();
                if (sendToTile)
                    QMetaObject::invokeMethod(sendToTile, "clicked");
                waitUntil([&]() { return sendToFlyout && sendToFlyout->property("visible").toBool(); }, 800);
                if (sendToFlyout)
                    QMetaObject::invokeMethod(sendToFlyout, "menuItemTriggered", Q_ARG(QString, QStringLiteral("copy-title")));
                bool const step10Ok = waitUntil([&]() {
                    return lastActionSucceededId == QStringLiteral("copy-title")
                        && !siteControls->property("visible").toBool();
                }, 1500);
                reportStep(QStringLiteral("10.site-controls-send-to"), step10Ok,
                    QStringLiteral("action='%1' cardVisible=%2")
                        .arg(lastActionSucceededId).arg(siteControls->property("visible").toBool()));

                // Step 11: Status pill ("Not Secure" on http, "Ravel Page" on ravel://settings with Zoom/Fallback disabled & Tools hidden)
                waitMs(240);
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("visible").toBool(); }, 1000);
                auto* statusText = findVisual(scRoot, QStringLiteral("siteControlsStatusText"));
                QString const httpStatus = statusText ? statusText->property("text").toString() : QString();
                int const settingsTabId = tabMgr->createTab(QStringLiteral("ravel://settings"), true);
                waitUntil([&]() { return tabMgr->activeTabId() == settingsTabId; }, 2000);
                waitMs(260);
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("visible").toBool(); }, 1000);
                QString const internalStatus = statusText ? statusText->property("text").toString() : QString();
                auto* fallbackTile = findVisual(scRoot, QStringLiteral("siteControlsTile_fallback"));
                auto* toolsSection = findVisual(scRoot, QStringLiteral("siteControlsToolsSection"));
                bool const step11Ok = httpStatus == QStringLiteral("Not Secure")
                    && internalStatus == QStringLiteral("Ravel Page")
                    && zoomTile && !zoomTile->isEnabled()
                    && fallbackTile && !fallbackTile->isEnabled()
                    && toolsSection && !toolsSection->isVisible();
                reportStep(QStringLiteral("11.site-controls-status-internal"), step11Ok,
                    QStringLiteral("http='%1' internal='%2' zoomEn=%3 fbEn=%4 toolsVis=%5")
                        .arg(httpStatus).arg(internalStatus)
                        .arg(zoomTile ? zoomTile->isEnabled() : true)
                        .arg(fallbackTile ? fallbackTile->isEnabled() : true)
                        .arg(toolsSection ? toolsSection->isVisible() : true));

                // Close settings tab and return to pageTabId
                tabMgr->closeTab(settingsTabId);
                tabMgr->activateTab(pageTabId);
                waitUntil([&]() { return tabMgr->activeTabId() == pageTabId; }, 1500);

                // Step 12: Right sidebar mirroring
                config->setSidebarSide(QStringLiteral("right"));
                waitMs(260);
                if (pillSiteBtn)
                    QMetaObject::invokeMethod(pillSiteBtn, "clicked");
                waitUntil([&]() { return siteControls->property("visible").toBool(); }, 1000);
                QPointF const rightCanvasPos = webCanvas->mapToScene(QPointF(0, 0));
                qreal const rScX = siteControls->property("x").toDouble();
                qreal const rScW = siteControls->property("width").toDouble();
                int const rOrigin = siteControls->property("transformOrigin").toInt();
                bool const step12Ok = qAbs((rScX + rScW) - (rightCanvasPos.x() + webCanvas->width() - gap)) <= 0.5
                    && rOrigin == static_cast<int>(QQuickItem::TopRight);
                reportStep(QStringLiteral("12.site-controls-right-mirror"), step12Ok,
                    QStringLiteral("rightEdge=%1 expected=%2 origin=%3")
                        .arg(rScX + rScW).arg(rightCanvasPos.x() + webCanvas->width() - gap).arg(rOrigin));
                config->setSidebarSide(QStringLiteral("left"));
                waitMs(260);

                // Step 13: Dismissals (Esc, tab switch, collapse sidebar, command palette)
                int const otherTabId = tabMgr->createTab(otherUrl, false);
                int const thirdTabId = tabMgr->createTab(otherUrl + QStringLiteral("?n=3"), false);
                waitUntil([&]() {
                    auto* list = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                    QVariant r1, r2;
                    if (list) {
                        QMetaObject::invokeMethod(list, "rowItemForTab", Q_RETURN_ARG(QVariant, r1), Q_ARG(QVariant, pageTabId));
                        QMetaObject::invokeMethod(list, "rowItemForTab", Q_RETURN_ARG(QVariant, r2), Q_ARG(QVariant, otherTabId));
                    }
                    return r1.value<QQuickItem*>() != nullptr && r2.value<QQuickItem*>() != nullptr;
                }, 4000);

                auto openSc = [&]() -> bool {
                    waitMs(240);
                    QMetaObject::invokeMethod(sidebar, "openSiteControls");
                    return waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                };
                bool dEsc = false, dTab = false, dCollapse = false, dPalette = false;
                if (openSc()) {
                    QKeyEvent escP(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                    QKeyEvent escR(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &escP);
                    QCoreApplication::sendEvent(quickWin, &escR);
                    dEsc = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                }
                if (openSc()) {
                    tabMgr->activateTab(otherTabId);
                    dTab = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                    tabMgr->activateTab(pageTabId);
                    waitUntil([&]() { return tabMgr->activeTabId() == pageTabId; }, 1000);
                }
                if (openSc()) {
                    QMetaObject::invokeMethod(rootWindow, "setSidebarCollapsedAnimated", Q_ARG(QVariant, true));
                    dCollapse = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                    QMetaObject::invokeMethod(rootWindow, "setSidebarCollapsedAnimated", Q_ARG(QVariant, false));
                    waitMs(320);
                }
                if (openSc()) {
                    QMetaObject::invokeMethod(rootWindow, "toggleCommandPalette");
                    dPalette = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                    QMetaObject::invokeMethod(rootWindow, "closeCommandPalette");
                    waitMs(150);
                }
                bool const step13Ok = dEsc && dTab && dCollapse && dPalette;
                reportStep(QStringLiteral("13.site-controls-dismissals"), step13Ok,
                    QStringLiteral("esc=%1 tab=%2 collapse=%3 palette=%4").arg(dEsc).arg(dTab).arg(dCollapse).arg(dPalette));

                // Clear urlPill test force reveal now that Part A/B tests finished.
                urlPill->setProperty("forceRevealForTesting", false);
                waitMs(200);

                // Step 14: Tab hover dwell (420ms: hidden at 300ms, visible at 500ms, title aligned to row center)
                auto* sidebarList = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                auto getRowItem = [&](int tid) -> QQuickItem* {
                    QVariant res;
                    if (sidebarList)
                        QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, res), Q_ARG(QVariant, tid));
                    return res.value<QQuickItem*>();
                };
                QQuickItem* row1 = getRowItem(pageTabId);
                QQuickItem* row2 = getRowItem(otherTabId);
                QQuickItem* row3 = getRowItem(thirdTabId);
                Q_UNUSED(row3);

                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                waitMs(300);
                bool const notYetAt300 = !tabHoverCard->property("visible").toBool();
                waitMs(220);
                bool const openAt520 = tabHoverCard->property("visible").toBool();
                qreal const row1CenterY = row1 ? row1->mapToScene(QPointF(0, row1->height() / 2.0)).y() : -100.0;
                qreal const cardTitleCenterY = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                qreal const hcX = tabHoverCard->property("x").toDouble();
                QPointF const hcCanvasPos = webCanvas->mapToScene(QPointF(0, 0));
                bool const step14Ok = row1 && row2 && notYetAt300 && openAt520
                    && qAbs(cardTitleCenterY - row1CenterY) <= 1.0
                    && qAbs(hcX - (hcCanvasPos.x() + gap)) <= 0.5;
                reportStep(QStringLiteral("14.tab-hover-dwell-align"), step14Ok,
                    QStringLiteral("notAt300=%1 open520=%2 dY=%3 x=%4/%5")
                        .arg(notYetAt300).arg(openAt520).arg(qAbs(cardTitleCenterY - row1CenterY))
                        .arg(hcX).arg(hcCanvasPos.x() + gap));

                // Step 15: Instant retarget glide while open (openCount unchanged, y glides to row2, title updates)
                int const openCountBefore = tabHoverCard->property("openCount").toInt();
                if (row2)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row2)));
                waitMs(180);
                int const openCountAfter = tabHoverCard->property("openCount").toInt();
                qreal const row2CenterY = row2 ? row2->mapToScene(QPointF(0, row2->height() / 2.0)).y() : -100.0;
                qreal const cardTitleCenterY2 = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                QQuickItem* hcRoot = popupItem(tabHoverCard);
                auto* hcTitle = findVisual(hcRoot, QStringLiteral("tabHoverTitle"));
                QString const hcTitle2 = hcTitle ? hcTitle->property("text").toString() : QString();
                QString const expectedTitle2 = row2 ? row2->property("title").toString() : QString();
                bool const step15Ok = tabHoverCard->property("visible").toBool()
                    && openCountAfter == openCountBefore
                    && qAbs(cardTitleCenterY2 - row2CenterY) <= 1.5
                    && !hcTitle2.isEmpty()
                    && hcTitle2 == expectedTitle2;
                reportStep(QStringLiteral("15.tab-hover-glide"), step15Ok,
                    QStringLiteral("openCount=%1->%2 dY=%3 title='%4'")
                        .arg(openCountBefore).arg(openCountAfter)
                        .arg(qAbs(cardTitleCenterY2 - row2CenterY)).arg(hcTitle2));

                // Step 16: Grace (180ms) + Warm re-open (< 50ms within 320ms)
                // Put pointer far away (outside bridge triangle) before leaveRow.
                {
                    QMouseEvent farMove(QEvent::MouseMove, QPointF(10, 10), QPointF(10, 10), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &farMove);
                }
                if (row2)
                    QMetaObject::invokeMethod(tabHoverCard, "leaveRow", Q_ARG(QVariant, QVariant::fromValue(row2)));
                waitMs(110);
                bool const stillOpenAt110 = tabHoverCard->property("visible").toBool();
                bool const closedBy260 = waitUntil([&]() {
                    return !tabHoverCard->property("visible").toBool();
                }, 300);
                // Warm re-open within 320ms -> immediate (< 50ms)
                QElapsedTimer warmElapsed;
                warmElapsed.start();
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                QCoreApplication::processEvents();
                bool const warmImmediate = tabHoverCard->property("visible").toBool() && warmElapsed.elapsed() < 80;
                bool const step16Ok = stillOpenAt110 && closedBy260 && warmImmediate;
                reportStep(QStringLiteral("16.tab-hover-grace-warm"), step16Ok,
                    QStringLiteral("open110=%1 closed260=%2 warmImm=%3").arg(stillOpenAt110).arg(closedBy260).arg(warmImmediate));

                // Step 17: Bridge triangle keeps grace alive while moving diagonally toward card, and entering card holds open
                qreal const cardX = tabHoverCard->property("x").toDouble();
                qreal const cardY = tabHoverCard->property("y").toDouble();
                qreal const startX = std::max(4.0, cardX - 44.0);
                qreal const startY = cardY + 17.0; // aligned to row1's title line (never straying onto row2)
                {
                    QMouseEvent startMove(QEvent::MouseMove, QPointF(startX, startY), QPointF(startX, startY), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &startMove);
                }
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "leaveRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                // Feed pointer samples every ~38ms moving steadily toward the card inside the triangle (~380-400ms total < 450ms cap)
                QElapsedTimer bridgeClock;
                bridgeClock.start();
                bool stillOpenAt400 = true;
                for (int s = 1; s <= 10; ++s) {
                    int const targetMs = s * 38;
                    while (bridgeClock.elapsed() < targetMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
                        QThread::msleep(4);
                    }
                    qreal const px = startX + s * 4.0;
                    qreal const py = startY + (s % 2 == 0 ? 1.0 : -1.0);
                    QMouseEvent mv(QEvent::MouseMove, QPointF(px, py), QPointF(px, py), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &mv);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
                    if (!tabHoverCard->property("visible").toBool())
                        stillOpenAt400 = false;
                }
                while (bridgeClock.elapsed() < 405) {
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
                    QThread::msleep(4);
                }
                stillOpenAt400 = stillOpenAt400 && tabHoverCard->property("visible").toBool();
                // Enter live card bounds before the 450ms bridge cap expires
                {
                    qreal const liveX = tabHoverCard->property("x").toDouble();
                    qreal const liveY = tabHoverCard->property("y").toDouble();
                    QPointF const insideCard(liveX + 20.0, liveY + 20.0);
                    QMouseEvent enterMv(QEvent::MouseMove, insideCard, insideCard, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &enterMv);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                }
                waitMs(260);
                bool const staysOpenInCard = tabHoverCard->property("visible").toBool();
                bool const step17Ok = stillOpenAt400 && staysOpenInCard;
                reportStep(QStringLiteral("17.tab-hover-bridge"), step17Ok,
                    QStringLiteral("open400=%1 staysInCard=%2").arg(stillOpenAt400).arg(staysOpenInCard));

                // Step 18: Suppression (tabContextMenu, tabHoverCards=false)
                if (sidebarList && row1) {
                    QMetaObject::invokeMethod(sidebarList, "openTabContextMenu",
                        Q_ARG(QVariant, pageTabId), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, QVariant::fromValue(row1)));
                }
                waitMs(60);
                bool const closedOnCtxMenu = !tabHoverCard->property("visible").toBool();
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                waitMs(480);
                bool const suppressedWhileCtxOpen = !tabHoverCard->property("visible").toBool();
                if (auto* tabCtx = sidebarList ? sidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu")) : nullptr)
                    QMetaObject::invokeMethod(tabCtx, "close");
                waitMs(160);
                config->setTabHoverCards(false);
                waitMs(40);
                if (row1)
                    QMetaObject::invokeMethod(tabHoverCard, "hoverRow", Q_ARG(QVariant, QVariant::fromValue(row1)));
                waitMs(480);
                bool const suppressedWhenConfigOff = !tabHoverCard->property("visible").toBool() && !config->tabHoverCards();
                config->setTabHoverCards(true);
                waitMs(40);
                bool const step18Ok = closedOnCtxMenu && suppressedWhileCtxOpen && suppressedWhenConfigOff;
                reportStep(QStringLiteral("18.tab-hover-suppression"), step18Ok,
                    QStringLiteral("ctxClosed=%1 ctxSupp=%2 cfgOff=%3")
                        .arg(closedOnCtxMenu).arg(suppressedWhileCtxOpen).arg(suppressedWhenConfigOff));

                // Step 19: Hover card tiles (Pin, Essential, Split)
                QQuickItem* pinTile = findVisual(hcRoot, QStringLiteral("tabHoverTile_pin"));
                QQuickItem* essTile = findVisual(hcRoot, QStringLiteral("tabHoverTile_essential"));
                QQuickItem* splitTile = findVisual(hcRoot, QStringLiteral("tabHoverTile_split"));

                auto openHoverForTab = [&](int tid) -> bool {
                    QQuickItem* r = getRowItem(tid);
                    if (!r)
                        return false;
                    QMetaObject::invokeMethod(tabHoverCard, "openForRow", Q_ARG(QVariant, QVariant::fromValue(r)));
                    return waitUntil([&]() { return tabHoverCard->property("visible").toBool(); }, 800);
                };

                bool pinOk = false, essOk = false, splitOk = false;
                if (openHoverForTab(otherTabId) && pinTile) {
                    QMetaObject::invokeMethod(pinTile, "clicked");
                    waitUntil([&]() { return !tabHoverCard->property("visible").toBool(); }, 800);
                    QQuickItem* rPinned = getRowItem(otherTabId);
                    pinOk = rPinned && rPinned->property("isPinned").toBool();
                }
                if (openHoverForTab(thirdTabId) && essTile) {
                    QMetaObject::invokeMethod(essTile, "clicked");
                    waitUntil([&]() { return !tabHoverCard->property("visible").toBool(); }, 800);
                    essOk = tabMgr->isTabEssential(thirdTabId);
                }
                // Split hovered (otherTabId, non-active) with active (pageTabId)
                tabMgr->activateTab(pageTabId);
                waitUntil([&]() { return tabMgr->activeTabId() == pageTabId; }, 800);
                if (openHoverForTab(otherTabId) && splitTile) {
                    QMetaObject::invokeMethod(splitTile, "clicked");
                    waitUntil([&]() { return !tabHoverCard->property("visible").toBool(); }, 800);
                    splitOk = tabMgr->activeTabIsSplit() && tabMgr->activeSplitPanes().size() == 2;
                }
                bool const step19Ok = pinOk && essOk && splitOk;
                reportStep(QStringLiteral("19.tab-hover-tiles"), step19Ok,
                    QStringLiteral("pin=%1 essential=%2 split=%3").arg(pinOk).arg(essOk).arg(splitOk));

                // Step 20: Reduced motion -> pill reveal and card open settle immediately (<= 1 turn)
                config->setMotionMode(QStringLiteral("reduced"));
                QCoreApplication::processEvents();
                urlPill->setProperty("forceRevealForTesting", true);
                QCoreApplication::processEvents();
                bool const rmPillOk = pillActions && qAbs(pillActions->opacity() - 1.0) < 0.01;
                waitMs(240);
                QMetaObject::invokeMethod(sidebar, "openSiteControls");
                QCoreApplication::processEvents();
                bool const rmCardOk = siteControls->property("visible").toBool()
                    && qAbs(siteControls->property("opacity").toDouble() - 1.0) < 0.01;
                QMetaObject::invokeMethod(siteControls, "close");
                urlPill->setProperty("forceRevealForTesting", false);
                bool const step20Ok = rmPillOk && rmCardOk;
                reportStep(QStringLiteral("20.reduced-motion-instant"), step20Ok,
                    QStringLiteral("pillOp=%1 cardOp=%2")
                        .arg(pillActions ? pillActions->opacity() : -1.0)
                        .arg(siteControls->property("opacity").toDouble()));

                // Step 21: Security regressions (IDN homograph renders pure ASCII punycode, backslash authority, ravel:// spoof)
                urlPill->setProperty("url", QStringLiteral("https://xn--80ak6aa92e.com/"));
                QCoreApplication::processEvents();
                QString const idnPillText = idleText ? idleText->property("text").toString() : QString();
                bool idnIsAscii = !idnPillText.isEmpty();
                for (QChar ch : idnPillText) {
                    if (ch.unicode() >= 0x80)
                        idnIsAscii = false;
                }
                QVariantMap const bsParts = Ravel::RavelConfig::urlDisplayParts(QStringLiteral("https://evil.com\\@bank.com/"));
                QVariantMap const spoofParts = Ravel::RavelConfig::urlDisplayParts(QStringLiteral("ravel://bank.com"));
                QVariantMap const spoofUserinfoParts = Ravel::RavelConfig::urlDisplayParts(QStringLiteral("ravel://settings@evil.com"));
                bool const step21SecOk = idnPillText == QStringLiteral("xn--80ak6aa92e.com")
                    && idnIsAscii
                    && bsParts.value(QStringLiteral("host")).toString() == QStringLiteral("evil.com")
                    && spoofParts.value(QStringLiteral("host")).toString() == QStringLiteral("ravel://")
                    && spoofParts.value(QStringLiteral("kind")).toString() == QStringLiteral("unknown")
                    && !spoofParts.value(QStringLiteral("showMore")).toBool()
                    && spoofUserinfoParts.value(QStringLiteral("host")).toString() == QStringLiteral("ravel://")
                    && spoofUserinfoParts.value(QStringLiteral("kind")).toString() == QStringLiteral("unknown");
                reportStep(QStringLiteral("21.url-security-guards"), step21SecOk,
                    QStringLiteral("idn='%1' ascii=%2 bs='%3' spoof='%4'(%5)")
                        .arg(idnPillText).arg(idnIsAscii)
                        .arg(bsParts.value(QStringLiteral("host")).toString())
                        .arg(spoofParts.value(QStringLiteral("host")).toString())
                        .arg(spoofParts.value(QStringLiteral("kind")).toString()));

                // Step 22: Tooltip triggered inside SiteControlPopover stacks strictly above SiteControlPopover
                // (both z-order in Overlay.overlay AND offscreen grabWindow pixel check over the overlap region!)
                {
                    waitMs(240);
                    QMetaObject::invokeMethod(sidebar, "openSiteControls");
                    bool const scReadyForTip = waitUntil([&]() {
                        return siteControls->property("opened").toBool()
                            && siteControls->property("opacity").toDouble() > 0.95;
                    }, 1000);
                    QImage const beforeTipGrab = quickWin->grabWindow();
                    auto* tipHost = rootWindow->findChild<QObject*>(QStringLiteral("ravelToolTipHost"));
                    QObject* sharedTip = tipHost ? tipHost->property("sharedToolTip").value<QObject*>() : nullptr;
                    auto* fbTileTip = findVisual(popupItem(siteControls), QStringLiteral("siteControlsTile_fallback"));
                    bool tipShown = false;
                    if (scReadyForTip && fbTileTip && sharedTip) {
                        QPointF const fbPt = fbTileTip->mapToScene(QPointF(fbTileTip->width() * 0.5, fbTileTip->height() * 0.5));
                        QHoverEvent hvFb(QEvent::HoverMove, fbPt, fbPt, fbPt, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &hvFb);
                        tipShown = waitUntil([&]() {
                            return sharedTip->property("visible").toBool()
                                && sharedTip->property("opacity").toDouble() > 0.95;
                        }, 1000);
                        waitMs(40);
                    }
                    auto* scBgTip = qobject_cast<QQuickItem*>(siteControls->property("background").value<QObject*>());
                    auto* scPopupItemTip = scBgTip ? scBgTip->parentItem() : nullptr;
                    auto* tipBgItem = sharedTip ? qobject_cast<QQuickItem*>(sharedTip->property("background").value<QObject*>()) : nullptr;
                    auto* tipPopupItem = tipBgItem ? tipBgItem->parentItem() : nullptr;
                    auto* tipSurfItem = tipBgItem ? findVisual(tipBgItem, QStringLiteral("ravelToolTipSurface")) : nullptr;
                    qreal const scZVal = siteControls->property("z").toDouble();
                    qreal const scItemZVal = scPopupItemTip ? scPopupItemTip->z() : -1.0;
                    qreal const tipZVal = sharedTip ? sharedTip->property("z").toDouble() : -1.0;
                    qreal const tipItemZVal = tipPopupItem ? tipPopupItem->z() : -1.0;
                    bool const sameOverlay = scPopupItemTip && tipPopupItem
                        && scPopupItemTip->parentItem() != nullptr
                        && scPopupItemTip->parentItem() == tipPopupItem->parentItem();
                    QImage const afterTipGrab = quickWin->grabWindow();
                    int overlapChanged = 0;
                    QRect overlapTipRect;
                    if (scPopupItemTip && tipSurfItem && !beforeTipGrab.isNull() && !afterTipGrab.isNull()) {
                        qreal const dpr = quickWin->devicePixelRatio();
                        QPointF const scTL = scPopupItemTip->mapToScene(QPointF(0, 0));
                        QRect const scPx(qRound(scTL.x() * dpr), qRound(scTL.y() * dpr),
                            qRound(scPopupItemTip->width() * dpr), qRound(scPopupItemTip->height() * dpr));
                        QPointF const tipTL = tipSurfItem->mapToScene(QPointF(0, 0));
                        QRect const tipPx(qRound(tipTL.x() * dpr), qRound(tipTL.y() * dpr),
                            qRound(tipSurfItem->width() * dpr), qRound(tipSurfItem->height() * dpr));
                        overlapTipRect = scPx.intersected(tipPx).intersected(afterTipGrab.rect());
                        for (int y = overlapTipRect.top(); y <= overlapTipRect.bottom(); ++y) {
                            for (int x = overlapTipRect.left(); x <= overlapTipRect.right(); ++x) {
                                QColor const c0 = beforeTipGrab.pixelColor(x, y);
                                QColor const c1 = afterTipGrab.pixelColor(x, y);
                                if (qAbs(c0.red() - c1.red()) + qAbs(c0.green() - c1.green()) + qAbs(c0.blue() - c1.blue()) >= 12)
                                    ++overlapChanged;
                            }
                        }
                    }
                    bool const step22TipOk = tipShown && sameOverlay
                        && tipBgItem && tipBgItem->objectName() == QStringLiteral("ravelToolTipBackground")
                        && tipZVal >= 2000000.0 && tipItemZVal >= 2000000.0
                        && tipZVal > scZVal && tipItemZVal > scItemZVal
                        && overlapTipRect.width() >= 20 && overlapTipRect.height() >= 15
                        && overlapChanged >= 150;
                    reportStep(QStringLiteral("22.site-controls-tooltip-z"), step22TipOk,
                        QStringLiteral("shown=%1 sameOverlay=%2 tipZ=%3/%4 scZ=%5/%6 overlap=%7x%8 changedPx=%9")
                            .arg(tipShown).arg(sameOverlay).arg(tipZVal).arg(tipItemZVal)
                            .arg(scZVal).arg(scItemZVal)
                            .arg(overlapTipRect.width()).arg(overlapTipRect.height()).arg(overlapChanged));
                    if (sharedTip)
                        QMetaObject::invokeMethod(sharedTip, "hide");
                    QMetaObject::invokeMethod(siteControls, "close");
                    waitMs(60);
                }

                // Step 23: Hygiene (0 QML warnings + sandboxed config only + styled tooltip host active)
                boostsMgr->clearTestingOverrides();
                actionsMgr->clearTestingOverrides();
                bool const tooltipHostActive = rootWindow->findChild<QObject*>(QStringLiteral("ravelToolTipHost")) != nullptr;
                bool const step23Ok = qmlWarnings.isEmpty()
                    && config->configFilePath().startsWith(sandboxRoot)
                    && tooltipHostActive;
                reportStep(QStringLiteral("23.hygiene-warnings-sandbox"), step23Ok,
                    QStringLiteral("warnings=%1 tooltipHost=%2 cfg='%3'")
                        .arg(qmlWarnings.size())
                        .arg(tooltipHostActive)
                        .arg(config->configFilePath()));

                if (popFailures > 0) {
                    std::cerr << "ravel-shell: verify-popouts FAILED (" << popFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-popouts OK (23/23 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-43 offscreen Tile-Grid Folders verification (`--verify-tile-folders`):
        if (verifyTileFolders && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int tileFailures = 0;
                static int tileBindingLoops = 0;
                tileBindingLoops = 0;
                static QtMessageHandler prevTileHandler = nullptr;
                prevTileHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (msg.contains(QStringLiteral("Binding loop detected"))
                        || msg.contains(QStringLiteral("TypeError"))) {
                        ++tileBindingLoops;
                    }
                    if (prevTileHandler)
                        prevTileHandler(type, ctx, msg);
                });

                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-tile-folders [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++tileFailures;
                };
                auto waitMs = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* sidebar = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                auto* sidebarList = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                auto* tabList = sidebarList ? sidebarList->findChild<QQuickItem*>(QStringLiteral("tabList")) : nullptr;
                auto* tabHoverCard = rootWindow->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                auto* dragGhost = rootWindow->findChild<QQuickItem*>(QStringLiteral("dragGhost"));

                // Check 1: Shell components present
                bool const step1Ok = quickWin && tabMgr && sidebar && sidebarList && tabList && tabHoverCard && dragGhost && verifyConfigSandboxDir.has_value();
                reportStep(QStringLiteral("1.shell-components"), step1Ok,
                    QStringLiteral("sidebarList=%1 tabHoverPopover=%2 dragGhost=%3")
                        .arg(sidebarList != nullptr)
                        .arg(tabHoverCard != nullptr)
                        .arg(dragGhost != nullptr));
                if (!step1Ok) {
                    qInstallMessageHandler(prevTileHandler);
                    std::cerr << "ravel-shell: verify-tile-folders FAILED (" << tileFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    qInstallMessageHandler(prevTileHandler);
                    std::cerr << "ravel-shell: verify-tile-folders FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const iconUrl = baseUrl + QStringLiteral("/tile-with-icon");
                QString const noIconUrl = baseUrl + QStringLiteral("/tile-no-icon");

                auto getGridItem = [&](QString const& gid) -> QQuickItem* {
                    QVariant v;
                    QMetaObject::invokeMethod(sidebarList, "rowItemForTileGrid",
                        Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, gid));
                    return qobject_cast<QQuickItem*>(v.value<QObject*>());
                };
                auto getTabItem = [&](int tid) -> QQuickItem* {
                    QVariant v;
                    QMetaObject::invokeMethod(sidebarList, "rowItemForTab",
                        Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                    return qobject_cast<QQuickItem*>(v.value<QObject*>());
                };

                config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[tabs]\ncollapsed_group_shows = \"active\"\n"));
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->setAutoSaveEnabled(false);

                QString const gid = tabMgr->createGroup(QStringLiteral("Banking"), /*isPinned=*/true, QColor(QStringLiteral("#9ECE6A")));
                int const tIcon = tabMgr->createTabInGroup(gid, iconUrl, true);
                int const tNoIcon = tabMgr->createTabInGroup(gid, noIconUrl, false);
                int const t3 = tabMgr->createTabInGroup(gid, QStringLiteral("https://invest.example/c"), false);
                int const t4 = tabMgr->createTabInGroup(gid, QStringLiteral("https://cards.example/d"), false);
                tabMgr->setTabLoaded(t3, false);
                tabMgr->setTabLoaded(t4, false);

                // Wait for the local HTTP page with real PNG favicon to finish loading
                waitUntil([&]() {
                    auto const* entry = tabMgr->tabById(tIcon);
                    return entry && !entry->isLoading && !entry->faviconSource.isEmpty();
                }, 10000);
                // Ensure noIcon tab also settles with empty favicon
                tabMgr->activateTab(tNoIcon);
                waitUntil([&]() {
                    auto const* entry = tabMgr->tabById(tNoIcon);
                    return entry && !entry->isLoading && entry->title == QStringLiteral("Tile No Icon");
                }, 8000);
                tabMgr->activateTab(tIcon);
                QCoreApplication::processEvents();
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();

                // Check 2: Toggle to grid builds 3-column folderTileGrid_<gid> with exact count & geometry
                QMetaObject::invokeMethod(sidebarList, "toggleGroupViewMode", Q_ARG(QVariant, gid));
                waitMs(260);
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();

                auto* gridItem = getGridItem(gid);
                auto* tile0 = getTabItem(tIcon);
                auto* tile1 = getTabItem(tNoIcon);
                auto* tile2 = getTabItem(t3);
                auto* tile3 = getTabItem(t4);
                bool step2Ok = false;
                QString step2Detail;
                if (gridItem && tile0 && tile1 && tile2 && tile3) {
                    int const cols = gridItem->property("cols").toInt();
                    int const tileW = gridItem->property("tileW").toInt();
                    int const tileH = gridItem->property("tileH").toInt();
                    int const gap = gridItem->property("gap").toInt();
                    int const expectedH = 2 * 2 + 2 * tileH + gap;
                    step2Ok = (gridItem->objectName() == QStringLiteral("folderTileGrid_") + gid)
                        && cols == 3
                        && gridItem->property("count").toInt() == 4
                        && std::abs((tile1->x() - tile0->x()) - (tileW + gap)) < 0.5
                        && std::abs((tile2->x() - tile1->x()) - (tileW + gap)) < 0.5
                        && std::abs(tile3->x() - tile0->x()) < 0.5
                        && std::abs((tile3->y() - tile0->y()) - (tileH + gap)) < 0.5
                        && std::abs(gridItem->height() - expectedH) < 0.5;
                    step2Detail = QStringLiteral("cols=%1 count=%2 tileW=%3 tileH=%4 h=%5/%6")
                        .arg(cols).arg(gridItem->property("count").toInt())
                        .arg(tileW).arg(tileH).arg(gridItem->height()).arg(expectedH);
                } else {
                    step2Detail = QStringLiteral("missing grid or tiles");
                }
                reportStep(QStringLiteral("2.grid-geometry"), step2Ok, step2Detail);

                // Check 3: Monogram fallback for /tile-no-icon; real favicon for /tile-with-icon
                bool step3Ok = false;
                QString step3Detail;
                if (tile0 && tile1) {
                    bool const favReady = waitUntil([&]() {
                        auto const* fav = tile0->findChild<QQuickItem*>(QStringLiteral("folderTileFaviconBlock"));
                        if (!fav)
                            return false;
                        for (auto* child : fav->childItems()) {
                            if (child->property("imageReady").isValid() && child->property("imageReady").toBool())
                                return true;
                        }
                        return false;
                    }, 3000);
                    auto* mono1 = tile1->findChild<QQuickItem*>(QStringLiteral("tileMonogramText"));
                    bool const noIconHasMonogram = mono1 != nullptr
                        && !mono1->property("text").toString().isEmpty()
                        && tabMgr->tabById(tNoIcon)->faviconSource.isEmpty();
                    step3Ok = favReady && noIconHasMonogram;
                    step3Detail = QStringLiteral("iconReady=%1 noIconMonogram='%2'")
                        .arg(favReady ? "true" : "false")
                        .arg(mono1 ? mono1->property("text").toString() : QStringLiteral("null"));
                }
                reportStep(QStringLiteral("3.favicon-and-monogram"), step3Ok, step3Detail);

                // Check 4: saveSessionNow writes "viewMode": "grid"; fresh restore keeps it; v1 without key restores as "list"
                bool const savedOk = tabMgr->saveSessionNow() && QFileInfo::exists(verifySandboxSessionPath);
                QByteArray sessionBytes;
                if (QFile sf(verifySandboxSessionPath); sf.open(QIODevice::ReadOnly))
                    sessionBytes = sf.readAll();
                bool const hasGridKey = sessionBytes.contains("\"viewMode\": \"grid\"") || sessionBytes.contains("\"viewMode\":\"grid\"");
                QJsonObject const savedJson = QJsonDocument::fromJson(sessionBytes).object();
                Ravel::TabManager restoredMgr;
                restoredMgr.setConfigForTesting(config);
                bool const restoredGridOk = restoredMgr.restoreSessionFromJson(savedJson, false)
                    && restoredMgr.groupViewMode(gid) == QStringLiteral("grid");
                QJsonObject legacyJson = savedJson;
                QJsonArray legacyGroups;
                for (auto const& gv : savedJson.value(QStringLiteral("groups")).toArray()) {
                    QJsonObject go = gv.toObject();
                    go.remove(QStringLiteral("viewMode"));
                    legacyGroups.append(go);
                }
                legacyJson.insert(QStringLiteral("groups"), legacyGroups);
                Ravel::TabManager legacyMgr;
                legacyMgr.setConfigForTesting(config);
                bool const legacyListOk = legacyMgr.restoreSessionFromJson(legacyJson, false)
                    && legacyMgr.groupViewMode(gid) == QStringLiteral("list");
                bool const step4Ok = savedOk && hasGridKey && restoredGridOk && legacyListOk;
                reportStep(QStringLiteral("4.session-persistence"), step4Ok,
                    QStringLiteral("saved=%1 hasKey=%2 restoredGrid=%3 legacyList=%4")
                        .arg(savedOk).arg(hasGridKey).arg(restoredGridOk).arg(legacyListOk));

                // Check 5: Collapsed "active" peek strip shows only the active tile
                tabMgr->setGroupExpanded(gid, false);
                QCoreApplication::processEvents();
                auto* peekGrid = getGridItem(gid);
                bool const step5Ok = peekGrid != nullptr
                    && peekGrid->property("isPeek").toBool()
                    && peekGrid->property("count").toInt() == 1;
                reportStep(QStringLiteral("5.collapsed-active-peek"), step5Ok,
                    QStringLiteral("isPeek=%1 count=%2")
                        .arg(peekGrid ? peekGrid->property("isPeek").toBool() : false)
                        .arg(peekGrid ? peekGrid->property("count").toInt() : -1));
                tabMgr->setGroupExpanded(gid, true);
                waitMs(180);
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();

                // Check 6: Hover card on a tile is lined up to <= 1.0 px
                tile0 = getTabItem(tIcon);
                auto* lm = qobject_cast<Ravel::SidebarListModel*>(
                    sidebarList->findChild<QObject*>(QStringLiteral("sidebarListModel")));
                int const gridRowIdx = lm ? lm->rowIndexForTab(tIcon) : -1;
                bool step6Ok = false;
                QString step6Detail;
                if (tile0 && gridRowIdx >= 0) {
                    tile0->setProperty("forceHoverForTesting", true);
                    QMetaObject::invokeMethod(sidebarList, "setTileHovered",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                        Q_ARG(QVariant, gridRowIdx),
                        Q_ARG(QVariant, true));
                    waitMs(490);
                    qreal const tileCenterY = tile0->mapToScene(QPointF(0, tile0->height() / 2.0)).y();
                    qreal const cardCenterY = tabHoverCard->property("titleCenterYInOverlay").toDouble();
                    qreal const dY = qAbs(cardCenterY - tileCenterY);
                    step6Ok = tabHoverCard->property("visible").toBool()
                        && tabHoverCard->property("tabId").toInt() == tIcon
                        && dY <= 1.0;
                    step6Detail = QStringLiteral("visible=%1 tabId=%2/%3 dY=%4")
                        .arg(tabHoverCard->property("visible").toBool())
                        .arg(tabHoverCard->property("tabId").toInt()).arg(tIcon)
                        .arg(dY, 0, 'f', 2);
                    tile0->setProperty("forceHoverForTesting", false);
                    QMetaObject::invokeMethod(sidebarList, "setTileHovered",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(tile0))),
                        Q_ARG(QVariant, gridRowIdx),
                        Q_ARG(QVariant, false));
                    QMetaObject::invokeMethod(tabHoverCard, "dismiss", Q_ARG(bool, true));
                    QCoreApplication::processEvents();
                }
                reportStep(QStringLiteral("6.hover-card-alignment"), step6Ok, step6Detail);

                // Check 7: Tile reorder via drag coordinator updates order and preserves tile delegate objects (move diff)
                bool step7Ok = false;
                QString step7Detail;
                tile0 = getTabItem(tIcon);
                tile1 = getTabItem(tNoIcon);
                tile2 = getTabItem(t3);
                if (tile0 && tile1 && tile2) {
                    QPointer<QQuickItem> keepTile1(tile1);
                    QPointer<QQuickItem> keepTile2(tile2);
                    QPointF const startG = tile0->mapToGlobal(QPointF(tile0->width() * 0.5, tile0->height() * 0.5));
                    QPointF const targetG = tile2->mapToGlobal(QPointF(tile2->width() * 0.88, tile2->height() * 0.5));
                    QMetaObject::invokeMethod(sidebar, "beginTileDrag",
                        Q_ARG(QVariant, tIcon), Q_ARG(QVariant, true), Q_ARG(QVariant, false),
                        Q_ARG(QVariant, QString()), Q_ARG(QVariant, QStringLiteral("Tile With Icon")),
                        Q_ARG(QVariant, QString()), Q_ARG(QVariant, startG.x()), Q_ARG(QVariant, startG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, targetG.x()), Q_ARG(QVariant, targetG.y()));
                    QCoreApplication::processEvents();
                    bool const ghostTileMode = dragGhost->property("tileMode").toBool();
                    QString const reorderKey = sidebarList->property("gridReorderRowKey").toString();
                    QString const reorderEdge = sidebarList->property("gridReorderEdge").toString();
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, targetG.x()), Q_ARG(QVariant, targetG.y()));
                    waitMs(180);
                    auto* afterTile1 = getTabItem(tNoIcon);
                    auto* afterTile2 = getTabItem(t3);
                    step7Ok = ghostTileMode
                        && reorderKey == QStringLiteral("tab:%1").arg(t3)
                        && reorderEdge == QStringLiteral("right")
                        && tabMgr->indexOfTab(tIcon) > tabMgr->indexOfTab(t3)
                        && !keepTile1.isNull() && afterTile1 == keepTile1.data()
                        && !keepTile2.isNull() && afterTile2 == keepTile2.data();
                    step7Detail = QStringLiteral("ghostTile=%1 key='%2' edge='%3' sameObj=%4")
                        .arg(ghostTileMode).arg(reorderKey, reorderEdge)
                        .arg((!keepTile1.isNull() && afterTile1 == keepTile1.data() && !keepTile2.isNull() && afterTile2 == keepTile2.data()));
                }
                reportStep(QStringLiteral("7.drag-reorder-move-diff"), step7Ok, step7Detail);

                // Check 8: Toggle back to list; zero QML warnings, zero binding loops, sandbox untouched
                QMetaObject::invokeMethod(sidebarList, "toggleGroupViewMode", Q_ARG(QVariant, gid));
                waitMs(120);
                QMetaObject::invokeMethod(tabList, "forceLayout");
                QCoreApplication::processEvents();
                QFileInfo const cfgAfter(realUserRavelConfigDir);
                bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                    && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);
                QFileInfo const stateAfter(realUserRavelStateDir);
                bool const stateUntouched = (stateAfter.exists() == realUserStateExistedBefore)
                    && ((!stateAfter.exists()) || stateAfter.lastModified().toMSecsSinceEpoch() == realUserStateMtimeBefore);
                bool const backToList = (tabMgr->groupViewMode(gid) == QStringLiteral("list"))
                    && (getGridItem(gid) == nullptr);
                bool const step8Ok = backToList && qmlWarnings.isEmpty() && tileBindingLoops == 0
                    && cfgUntouched && stateUntouched;
                reportStep(QStringLiteral("8.list-restore-and-hygiene"), step8Ok,
                    QStringLiteral("backToList=%1 qmlWarnings=%2 bindingLoops=%3 cfgUntouched=%4 stateUntouched=%5")
                        .arg(backToList).arg(qmlWarnings.size()).arg(tileBindingLoops)
                        .arg(cfgUntouched).arg(stateUntouched));

                qInstallMessageHandler(prevTileHandler);
                if (tileFailures > 0) {
                    std::cerr << "ravel-shell: verify-tile-folders FAILED (" << tileFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-tile-folders OK (8/8 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        if (verifyImport && !engine.rootObjects().isEmpty()) {
            QObject* rootObj = engine.rootObjects().constFirst();
            QTimer::singleShot(120, &app, [&, rootObj]() {
                int importFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-import [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL");
                    if (!detail.isEmpty())
                        std::cout << " — " << detail.toStdString();
                    std::cout << '\n' << std::flush;
                    if (!ok)
                        ++importFailures;
                };

                auto pumpMs = [&](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                };
                auto pumpUntil = [&](std::function<bool()> pred, int timeoutMs = 4000) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(5);
                    }
                    return pred();
                };
                auto findQuickItem = [](QQuickItem* root, QString const& objectName) -> QQuickItem* {
                    if (!root)
                        return nullptr;
                    QVector<QQuickItem*> stack { root };
                    while (!stack.isEmpty()) {
                        QQuickItem* cur = stack.takeLast();
                        if (cur->objectName() == objectName)
                            return cur;
                        for (QQuickItem* ch : cur->childItems()) {
                            if (ch)
                                stack.append(ch);
                        }
                    }
                    return nullptr;
                };
                auto writeFixtureFile = [](QString const& path, QByteArray const& bytes) -> bool {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    return f.open(QIODevice::WriteOnly | QIODevice::Truncate)
                        && f.write(bytes) == bytes.size() && f.flush();
                };
                struct FileFp {
                    QByteArray sha256;
                    qint64 size { -1 };
                    qint64 mtimeSec { 0 };
                    qint64 mtimeNsec { 0 };
                };
                auto fpOf = [](QString const& path) -> FileFp {
                    FileFp fp;
                    struct stat st {};
                    if (::stat(QFile::encodeName(path).constData(), &st) == 0) {
                        fp.size = static_cast<qint64>(st.st_size);
                        fp.mtimeSec = static_cast<qint64>(st.st_mtim.tv_sec);
                        fp.mtimeNsec = static_cast<qint64>(st.st_mtim.tv_nsec);
                    }
                    QFile f(path);
                    if (f.open(QIODevice::ReadOnly)) {
                        QCryptographicHash h(QCryptographicHash::Sha256);
                        h.addData(f.readAll());
                        fp.sha256 = h.result();
                    }
                    return fp;
                };
                auto readRssBytes = []() -> qint64 {
                    QFile f(QStringLiteral("/proc/self/statm"));
                    if (!f.open(QIODevice::ReadOnly))
                        return 0;
                    QList<QByteArray> const parts = f.readAll().trimmed().split(' ');
                    if (parts.size() < 2)
                        return 0;
                    qint64 const residentPages = parts.at(1).toLongLong();
                    long const pageSize = ::sysconf(_SC_PAGESIZE);
                    return residentPages * (pageSize > 0 ? pageSize : 4096);
                };

                auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* svc = Ravel::BrowserImportService::instance();
                if (!rootWindow || !tabMgr || !svc || !verifyConfigSandboxDir.has_value()) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing rootWindow/tabManager/service/sandbox"));
                    QCoreApplication::exit(1);
                    return;
                }

                QString const sbRoot = QFileInfo(verifyConfigSandboxDir->path()).canonicalFilePath();
                QString const sbHome = verifyConfigSandboxDir->filePath(QStringLiteral("home"));
                QString const sbCfg = verifyConfigSandboxDir->filePath(QStringLiteral("config"));
                QString const sbData = verifyConfigSandboxDir->filePath(QStringLiteral("data"));
                QString const sbCache = verifyConfigSandboxDir->filePath(QStringLiteral("cache"));

                // ---- Build synthetic browser fixtures strictly inside sandbox ----
                QStringList watchedFixtureFiles;
                QStringList watchedFixtureDirs;

                // 1) Chromium: Default ("Personal") + Profile 1 ("Work") + planted gaia_name + folder hierarchy
                QString const chromRoot = sbCfg + QStringLiteral("/chromium");
                QString const chromLocalState = chromRoot + QStringLiteral("/Local State");
                QString const chromDefBm = chromRoot + QStringLiteral("/Default/Bookmarks");
                QString const chromDefPrefs = chromRoot + QStringLiteral("/Default/Preferences");
                QString const chromP1Bm = chromRoot + QStringLiteral("/Profile 1/Bookmarks");
                writeFixtureFile(chromLocalState,
                    R"JSON({"profile":{"info_cache":{"Default":{"name":"Personal","gaia_name":"SECRET_GAIA_DO_NOT_LEAK","user_name":"secret@example.test"},"Profile 1":{"name":"Work"}}}})JSON");

                // Chromium Default bookmarks:
                // - toolbar loose: 1
                // - toolbar F -> G -> H -> I (deep bookmark) + F -> G (direct bookmark) + EmptyFolder
                // - other loose: 1
                // - pinned_tabs: 2
                // Expected plan: folders = 4 (F, G, "G / H / I", Other Bookmarks), bookmarks = 4, pinned = 2
                QJsonObject const chromDefDoc {
                    { QStringLiteral("version"), 1 },
                    { QStringLiteral("roots"), QJsonObject {
                          { QStringLiteral("bookmark_bar"), QJsonObject {
                                { QStringLiteral("type"), QStringLiteral("folder") },
                                { QStringLiteral("children"), QJsonArray {
                                      QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("Bar Loose") }, { QStringLiteral("url"), QStringLiteral("https://bar-loose.example.test/") } },
                                      QJsonObject { { QStringLiteral("type"), QStringLiteral("folder") }, { QStringLiteral("name"), QStringLiteral("EmptyTop") }, { QStringLiteral("children"), QJsonArray {} } },
                                      QJsonObject {
                                          { QStringLiteral("type"), QStringLiteral("folder") },
                                          { QStringLiteral("name"), QStringLiteral("F") },
                                          { QStringLiteral("children"), QJsonArray {
                                                QJsonObject {
                                                    { QStringLiteral("type"), QStringLiteral("folder") },
                                                    { QStringLiteral("name"), QStringLiteral("G") },
                                                    { QStringLiteral("children"), QJsonArray {
                                                          QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("In G") }, { QStringLiteral("url"), QStringLiteral("https://fg.example.test/") } },
                                                          QJsonObject {
                                                              { QStringLiteral("type"), QStringLiteral("folder") },
                                                              { QStringLiteral("name"), QStringLiteral("H") },
                                                              { QStringLiteral("children"), QJsonArray {
                                                                    QJsonObject {
                                                                        { QStringLiteral("type"), QStringLiteral("folder") },
                                                                        { QStringLiteral("name"), QStringLiteral("I") },
                                                                        { QStringLiteral("children"), QJsonArray {
                                                                              QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("In I") }, { QStringLiteral("url"), QStringLiteral("https://fghi.example.test/") } },
                                                                          } },
                                                                    },
                                                                } },
                                                          },
                                                      } },
                                                },
                                            } },
                                      },
                                  } },
                            } },
                          { QStringLiteral("other"), QJsonObject {
                                { QStringLiteral("type"), QStringLiteral("folder") },
                                { QStringLiteral("children"), QJsonArray {
                                      QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("Other Loose") }, { QStringLiteral("url"), QStringLiteral("https://other-loose.example.test/") } },
                                  } },
                            } },
                      } },
                };
                writeFixtureFile(chromDefBm, QJsonDocument(chromDefDoc).toJson(QJsonDocument::Compact));
                writeFixtureFile(chromDefPrefs, R"JSON({"pinned_tabs":[{"url":"https://pin1.example.test/"},{"url":"https://pin2.example.test/"}]})JSON");
                writeFixtureFile(chromP1Bm,
                    R"JSON({"version":1,"roots":{"bookmark_bar":{"type":"folder","children":[{"type":"url","name":"Work Item","url":"https://work.example.test/"}]}}})JSON");
                watchedFixtureFiles << chromLocalState << chromDefBm << chromDefPrefs << chromP1Bm;
                watchedFixtureDirs << (chromRoot + QStringLiteral("/Default")) << (chromRoot + QStringLiteral("/Profile 1"));

                // 2) Helium (net.imput.helium): 500 bookmarks for zero-webcontent check
                QString const heliumBm = sbCfg + QStringLiteral("/net.imput.helium/Default/Bookmarks");
                {
                    QJsonArray arr;
                    for (int i = 0; i < 500; ++i) {
                        arr.append(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("url") },
                            { QStringLiteral("name"), QStringLiteral("Helium %1").arg(i) },
                            { QStringLiteral("url"), QStringLiteral("https://helium500.example.test/p/%1").arg(i) },
                        });
                    }
                    QJsonObject doc {
                        { QStringLiteral("version"), 1 },
                        { QStringLiteral("roots"), QJsonObject { { QStringLiteral("bookmark_bar"), QJsonObject { { QStringLiteral("type"), QStringLiteral("folder") }, { QStringLiteral("children"), arr } } } } },
                    };
                    writeFixtureFile(heliumBm, QJsonDocument(doc).toJson(QJsonDocument::Compact));
                    watchedFixtureFiles << heliumBm;
                    watchedFixtureDirs << (sbCfg + QStringLiteral("/net.imput.helium/Default"));
                }

                // 3) Brave Flatpak: small clean set for new-space check
                QString const braveBm = sbHome + QStringLiteral("/.var/app/com.brave.Browser/config/BraveSoftware/Brave-Browser/Default/Bookmarks");
                writeFixtureFile(braveBm,
                    R"JSON({"version":1,"roots":{"bookmark_bar":{"type":"folder","children":[{"type":"url","name":"Brave 1","url":"https://brave1.example.test/"},{"type":"url","name":"Brave 2","url":"https://brave2.example.test/"}]}}})JSON");
                watchedFixtureFiles << braveBm;
                watchedFixtureDirs << QFileInfo(braveBm).absolutePath();

                // 4) Ardia: malicious URLs + hostile titles fixture
                QString const ardiaBm = sbCfg + QStringLiteral("/ardia/Default/Bookmarks");
                {
                    QString const overlongUrl = QStringLiteral("https://overlong.example.test/") + QString(Ravel::ImportLimits::kMaxUrlChars, QLatin1Char('x'));
                    QString rloTitle = QStringLiteral("Clean");
                    rloTitle.append(QChar(0x202E));
                    rloTitle.append(QChar(0x2066));
                    rloTitle.append(QChar(0x200B));
                    rloTitle.append(QChar(0x0007));
                    rloTitle.append(QStringLiteral("Title"));
                    rloTitle.append(QChar(0x2069));
                    QString const long500Title(500, QLatin1Char('A'));

                    QJsonArray children {
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad1") }, { QStringLiteral("url"), QStringLiteral("javascript:alert(1)") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad2") }, { QStringLiteral("url"), QStringLiteral("JaVaScRiPt:alert(2)") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad3") }, { QStringLiteral("url"), QStringLiteral("data:text/html,<script>1</script>") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad4") }, { QStringLiteral("url"), QStringLiteral("file:///etc/passwd") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad5") }, { QStringLiteral("url"), QStringLiteral("chrome://settings") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad6") }, { QStringLiteral("url"), QStringLiteral("about:blank") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad7") }, { QStringLiteral("url"), QStringLiteral("ravel://settings") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad8") }, { QStringLiteral("url"), QStringLiteral("blob:https://example.test/1") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad9") }, { QStringLiteral("url"), QStringLiteral("place:sort=8") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("cred1") }, { QStringLiteral("url"), QStringLiteral("https://u:p@x.test/") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad10") }, { QStringLiteral("url"), QStringLiteral("https://evil.test\\@bank.test/") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), QStringLiteral("bad11") }, { QStringLiteral("url"), overlongUrl } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), rloTitle }, { QStringLiteral("url"), QStringLiteral("https://rlo-safe.example.test/") } },
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("url") }, { QStringLiteral("name"), long500Title }, { QStringLiteral("url"), QStringLiteral("https://long-title.example.test/") } },
                    };
                    QJsonObject doc {
                        { QStringLiteral("version"), 1 },
                        { QStringLiteral("roots"), QJsonObject { { QStringLiteral("bookmark_bar"), QJsonObject { { QStringLiteral("type"), QStringLiteral("folder") }, { QStringLiteral("children"), children } } } } },
                    };
                    writeFixtureFile(ardiaBm, QJsonDocument(doc).toJson(QJsonDocument::Compact));
                    watchedFixtureFiles << ardiaBm;
                    watchedFixtureDirs << QFileInfo(ardiaBm).absolutePath();
                }

                // 4b) Native Ardia GPUI session.json (Personal + Work profiles, Essentials, Pinned Folders, Open Tabs)
                QString const ardiaSessionPath = sbData + QStringLiteral("/ardia-gpui/session.json");
                {
                    QJsonObject const ardiaSessionDoc {
                        { QStringLiteral("profileOrder"), QJsonArray { QStringLiteral("p-personal"), QStringLiteral("p-work") } },
                        { QStringLiteral("profiles"), QJsonObject {
                              { QStringLiteral("p-personal"), QJsonObject { { QStringLiteral("id"), QStringLiteral("p-personal") }, { QStringLiteral("name"), QStringLiteral("Personal") }, { QStringLiteral("color"), QStringLiteral("#4f46e5") } } },
                              { QStringLiteral("p-work"), QJsonObject { { QStringLiteral("id"), QStringLiteral("p-work") }, { QStringLiteral("name"), QStringLiteral("Work") } } },
                          } },
                        { QStringLiteral("tabs"), QJsonObject {} },
                        { QStringLiteral("groups"), QJsonObject {} },
                        { QStringLiteral("parkedPins"), QJsonObject {
                              { QStringLiteral("p-personal"), QJsonObject {
                                    { QStringLiteral("groups"), QJsonArray {
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("g-dev") }, { QStringLiteral("name"), QStringLiteral("Dev") }, { QStringLiteral("collapsed"), false } },
                                      } },
                                    { QStringLiteral("tabs"), QJsonArray {
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ae1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-mail.example.test/inbox") }, { QStringLiteral("pinnedUrl"), QStringLiteral("https://ardia-mail.example.test/") }, { QStringLiteral("title"), QStringLiteral("Inbox") }, { QStringLiteral("customTitle"), QStringLiteral("Mail") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("tile") } } }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ae2") }, { QStringLiteral("url"), QStringLiteral("https://ardia-cal.example.test/") }, { QStringLiteral("title"), QStringLiteral("Calendar") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("tile") } } }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ap1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-docs.example.test/") }, { QStringLiteral("title"), QStringLiteral("Docs") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("pinned") } } }, { QStringLiteral("groupId"), QStringLiteral("g-dev") }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("ap2") }, { QStringLiteral("url"), QStringLiteral("https://ardia-notes.example.test/") }, { QStringLiteral("title"), QStringLiteral("Notes") }, { QStringLiteral("pin"), QJsonValue::Null }, { QStringLiteral("groupId"), QJsonValue::Null }, { QStringLiteral("profileId"), QStringLiteral("p-personal") } },
                                      } },
                                } },
                              { QStringLiteral("p-work"), QJsonObject {
                                    { QStringLiteral("groups"), QJsonArray {} },
                                    { QStringLiteral("tabs"), QJsonArray {
                                          QJsonObject { { QStringLiteral("id"), QStringLiteral("aw1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-work.example.test/") }, { QStringLiteral("title"), QStringLiteral("Work Board") }, { QStringLiteral("pin"), QJsonObject { { QStringLiteral("as"), QStringLiteral("tile") } } }, { QStringLiteral("profileId"), QStringLiteral("p-work") } },
                                      } },
                                } },
                          } },
                        { QStringLiteral("closedWindows"), QJsonArray {
                              QJsonObject {
                                  { QStringLiteral("lastWindow"), true },
                                  { QStringLiteral("window"), QJsonObject { { QStringLiteral("profileId"), QStringLiteral("p-personal") } } },
                                  { QStringLiteral("tabs"), QJsonArray {
                                        QJsonObject { { QStringLiteral("tabId"), QStringLiteral("ao1") }, { QStringLiteral("url"), QStringLiteral("https://ardia-open1.example.test/") }, { QStringLiteral("title"), QStringLiteral("Open 1") }, { QStringLiteral("pin"), QJsonValue::Null } },
                                        QJsonObject { { QStringLiteral("tabId"), QStringLiteral("ao2") }, { QStringLiteral("url"), QStringLiteral("https://ardia-open2.example.test/") }, { QStringLiteral("title"), QStringLiteral("Open 2") }, { QStringLiteral("pin"), QJsonValue::Null } },
                                    } },
                                  { QStringLiteral("groups"), QJsonArray {} },
                              },
                          } },
                    };
                    writeFixtureFile(ardiaSessionPath, QJsonDocument(ardiaSessionDoc).toJson(QJsonDocument::Compact));
                    watchedFixtureFiles << ardiaSessionPath;
                    watchedFixtureDirs << QFileInfo(ardiaSessionPath).absolutePath();
                }

                // Helper to create Firefox-style places.sqlite
                auto buildFirefoxPlaces = [&](QString const& dbPath, bool walMode, QString const& hostPrefix) {
                    QDir().mkpath(QFileInfo(dbPath).absolutePath());
                    QString const cn = QStringLiteral("vi-ff-create-%1").arg(qHash(dbPath));
                    {
                        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), cn);
                        db.setDatabaseName(dbPath);
                        if (db.open()) {
                            QSqlQuery q(db);
                            if (walMode)
                                q.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
                            q.exec(QStringLiteral("CREATE TABLE moz_places (id INTEGER PRIMARY KEY, url TEXT, title TEXT)"));
                            q.exec(QStringLiteral("CREATE TABLE moz_bookmarks (id INTEGER PRIMARY KEY, type INTEGER, fk INTEGER, parent INTEGER, position INTEGER, title TEXT, guid TEXT)"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (1, 2, NULL, 0, 0, '', 'root________')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (2, 2, NULL, 1, 0, 'Menu', 'menu________')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (3, 2, NULL, 1, 1, 'Toolbar', 'toolbar_____')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (4, 2, NULL, 1, 2, 'Tags', 'tags________')"));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (5, 2, NULL, 1, 3, 'Other', 'unfiled_____')"));
                            q.exec(QStringLiteral("INSERT INTO moz_places VALUES (10, 'https://%1-base.example.test/', 'Base Place')").arg(hostPrefix));
                            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (100, 1, 10, 3, 0, 'Base BM', 'bmbase______')"));
                            db.close();
                        }
                    }
                    QSqlDatabase::removeDatabase(cn);
                };

                // 5) Firefox XDG + legacy (with [Install] default) + Zen Flatpak + LibreWolf
                QString const ffXdgRoot = sbCfg + QStringLiteral("/mozilla/firefox");
                QString const ffXdgProf = ffXdgRoot + QStringLiteral("/aaaa1111.xdg-release");
                buildFirefoxPlaces(ffXdgProf + QStringLiteral("/places.sqlite"), /*walMode=*/true, QStringLiteral("ffxdg"));
                writeFixtureFile(ffXdgRoot + QStringLiteral("/profiles.ini"),
                    "[Install9999]\nDefault=aaaa1111.xdg-release\n\n[Profile0]\nName=XdgRelease\nIsRelative=1\nPath=aaaa1111.xdg-release\nDefault=0\n");

                QString const ffLegRoot = sbHome + QStringLiteral("/.mozilla/firefox");
                QString const ffLegProf = ffLegRoot + QStringLiteral("/bbbb2222.legacy-default");
                buildFirefoxPlaces(ffLegProf + QStringLiteral("/places.sqlite"), /*walMode=*/false, QStringLiteral("ffleg"));
                writeFixtureFile(ffLegRoot + QStringLiteral("/profiles.ini"),
                    "[Profile0]\nName=LegacyDefault\nIsRelative=1\nPath=bbbb2222.legacy-default\nDefault=1\n");
                watchedFixtureFiles << (ffLegProf + QStringLiteral("/places.sqlite"));
                watchedFixtureDirs << ffLegProf;

                QString const zenRoot = sbHome + QStringLiteral("/.var/app/app.zen_browser.zen/.zen");
                QString const zenProf = zenRoot + QStringLiteral("/cccc3333.zen-default");
                buildFirefoxPlaces(zenProf + QStringLiteral("/places.sqlite"), /*walMode=*/false, QStringLiteral("zen"));
                writeFixtureFile(zenRoot + QStringLiteral("/profiles.ini"),
                    "[Profile0]\nName=ZenDefault\nIsRelative=1\nPath=cccc3333.zen-default\nDefault=1\n");
                watchedFixtureFiles << (zenProf + QStringLiteral("/places.sqlite"));
                watchedFixtureDirs << zenProf;

                QString const lwRoot = sbHome + QStringLiteral("/.librewolf");
                QString const lwProf = lwRoot + QStringLiteral("/dddd4444.lw-default");
                buildFirefoxPlaces(lwProf + QStringLiteral("/places.sqlite"), /*walMode=*/false, QStringLiteral("librewolf"));
                writeFixtureFile(lwRoot + QStringLiteral("/profiles.ini"),
                    "[Profile0]\nName=LibreWolfDefault\nIsRelative=1\nPath=dddd4444.lw-default\nDefault=1\n");
                watchedFixtureFiles << (lwProf + QStringLiteral("/places.sqlite"));
                watchedFixtureDirs << lwProf;

                // ---- Check 2: sqlite-driver ----
                bool const sqliteOk = QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE")) && svc->sqliteAvailable();
                reportStep(QStringLiteral("sqlite-driver"), sqliteOk, QStringLiteral("QSQLITE=%1").arg(sqliteOk ? "true" : "false"));

                // ---- Check 3: discovery ----
                svc->clearProbedPathsForTesting();
                svc->refreshSources();
                svc->waitForIdleForTesting(5000);
                QVariantList const sources = svc->sources();

                auto findSource = [&](QString const& browserId, QString const& profileNameSub = QString(), QString const& kindFilter = QString()) -> QVariantMap {
                    for (QVariant const& v : sources) {
                        QVariantMap const m = v.toMap();
                        if (m.value(QStringLiteral("browserId")).toString() != browserId)
                            continue;
                        if (!kindFilter.isEmpty() && m.value(QStringLiteral("kind")).toString() != kindFilter)
                            continue;
                        if (!profileNameSub.isEmpty() && !m.value(QStringLiteral("profileName")).toString().contains(profileNameSub))
                            continue;
                        return m;
                    }
                    return {};
                };

                QVariantMap const chromPersonal = findSource(QStringLiteral("chromium"), QStringLiteral("Personal"));
                QVariantMap const chromWork = findSource(QStringLiteral("chromium"), QStringLiteral("Work"));
                QVariantMap const heliumSrc = findSource(QStringLiteral("helium"));
                QVariantMap const braveSrc = findSource(QStringLiteral("brave"));
                QVariantMap const ardiaNativePersonal = findSource(QStringLiteral("ardia"), QStringLiteral("Personal"), QStringLiteral("ardia-session"));
                QVariantMap const ardiaNativeWork = findSource(QStringLiteral("ardia"), QStringLiteral("Work"), QStringLiteral("ardia-session"));
                QVariantMap const ardiaSrc = findSource(QStringLiteral("ardia"), QString(), QStringLiteral("chromium"));
                QVariantMap const ffXdgSrc = findSource(QStringLiteral("firefox"), QStringLiteral("XdgRelease"));
                QVariantMap const ffLegSrc = findSource(QStringLiteral("firefox"), QStringLiteral("LegacyDefault"));
                QVariantMap const zenSrc = findSource(QStringLiteral("zen"));
                QVariantMap const lwSrc = findSource(QStringLiteral("librewolf"));

                bool noAbsentBrowsers = true;
                bool noGaiaLeak = true;
                QStringList const absentIds = {
                    QStringLiteral("chrome"), QStringLiteral("vivaldi"), QStringLiteral("edge"),
                    QStringLiteral("thorium"), QStringLiteral("floorp"), QStringLiteral("waterfox"),
                };
                for (QVariant const& v : sources) {
                    QVariantMap const m = v.toMap();
                    if (absentIds.contains(m.value(QStringLiteral("browserId")).toString()))
                        noAbsentBrowsers = false;
                    QByteArray const jsonRow = QJsonDocument::fromVariant(m).toJson(QJsonDocument::Compact);
                    if (jsonRow.contains("SECRET_GAIA") || jsonRow.contains("secret@example.test"))
                        noGaiaLeak = false;
                }
                bool const discoveryOk = !chromPersonal.isEmpty() && chromPersonal.value(QStringLiteral("isDefault")).toBool()
                    && !chromWork.isEmpty() && !chromWork.value(QStringLiteral("isDefault")).toBool()
                    && !heliumSrc.isEmpty()
                    && !braveSrc.isEmpty() && braveSrc.value(QStringLiteral("packaging")).toString() == QStringLiteral("Flatpak")
                    && !ardiaNativePersonal.isEmpty() && ardiaNativePersonal.value(QStringLiteral("isDefault")).toBool()
                    && !ardiaNativeWork.isEmpty() && !ardiaNativeWork.value(QStringLiteral("isDefault")).toBool()
                    && !ardiaSrc.isEmpty() && ardiaSrc.value(QStringLiteral("packaging")).toString() == QStringLiteral("Bookmarks")
                    && !ffXdgSrc.isEmpty() && ffXdgSrc.value(QStringLiteral("isDefault")).toBool()
                    && !ffLegSrc.isEmpty()
                    && !zenSrc.isEmpty() && zenSrc.value(QStringLiteral("packaging")).toString() == QStringLiteral("Flatpak")
                    && !lwSrc.isEmpty()
                    && noAbsentBrowsers && noGaiaLeak;
                reportStep(QStringLiteral("discovery"), discoveryOk,
                    QStringLiteral("count=%1 noAbsent=%2 noGaiaLeak=%3").arg(sources.size()).arg(noAbsentBrowsers).arg(noGaiaLeak));

                // ---- Check 1: sandbox-isolation ----
                QString const envHome = QFileInfo(qEnvironmentVariable("HOME")).canonicalFilePath();
                QString const envCfg = QFileInfo(qEnvironmentVariable("XDG_CONFIG_HOME")).canonicalFilePath();
                QString const envData = QFileInfo(qEnvironmentVariable("XDG_DATA_HOME")).canonicalFilePath();
                QString const envCache = QFileInfo(qEnvironmentVariable("XDG_CACHE_HOME")).canonicalFilePath();
                QStringList const probed = svc->probedPathsForTesting();
                bool allProbedInSandbox = !probed.isEmpty();
                for (QString const& p : probed) {
                    QFileInfo const fi(p);
                    QString resolved = fi.canonicalFilePath();
                    if (resolved.isEmpty())
                        resolved = QDir::cleanPath(fi.absoluteFilePath());
                    if (!resolved.startsWith(sbRoot + QLatin1Char('/')) && resolved != sbRoot) {
                        allProbedInSandbox = false;
                        break;
                    }
                }
                bool const sandboxOk = envHome.startsWith(sbRoot + QLatin1Char('/'))
                    && envCfg.startsWith(sbRoot + QLatin1Char('/'))
                    && envData.startsWith(sbRoot + QLatin1Char('/'))
                    && envCache.startsWith(sbRoot + QLatin1Char('/'))
                    && allProbedInSandbox;
                reportStep(QStringLiteral("sandbox-isolation"), sandboxOk,
                    QStringLiteral("probed=%1 allInSandbox=%2").arg(probed.size()).arg(allProbedInSandbox));

                // Record fingerprints of all non-locked fixtures BEFORE previews/imports
                QHash<QString, FileFp> fpBefore;
                for (QString const& f : watchedFixtureFiles)
                    fpBefore.insert(f, fpOf(f));
                QHash<QString, QStringList> dirBefore;
                for (QString const& d : watchedFixtureDirs)
                    dirBefore.insert(d, QDir(d).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name));

                // ---- Check 4: chromium-preview ----
                QString const chromDefSid = chromPersonal.value(QStringLiteral("sourceId")).toString();
                svc->setTarget(QStringLiteral("current"), QStringLiteral("pinned"));
                svc->previewSource(chromDefSid);
                svc->waitForIdleForTesting(5000);
                QVariantMap const chromPrev = svc->preview();
                bool const chromPreviewOk = chromPrev.value(QStringLiteral("error")).toString().isEmpty()
                    && chromPrev.value(QStringLiteral("folders")).toInt() == 4
                    && chromPrev.value(QStringLiteral("bookmarks")).toInt() == 4
                    && chromPrev.value(QStringLiteral("pinned")).toInt() == 2;
                reportStep(QStringLiteral("chromium-preview"), chromPreviewOk,
                    QStringLiteral("folders=%1 bookmarks=%2 pinned=%3")
                        .arg(chromPrev.value(QStringLiteral("folders")).toInt())
                        .arg(chromPrev.value(QStringLiteral("bookmarks")).toInt())
                        .arg(chromPrev.value(QStringLiteral("pinned")).toInt()));

                // ---- Check 10: folder-mapping (import Chromium Default into a clean Space) ----
                QString const mapSpaceId = tabMgr->createWorkspace(QStringLiteral("MapTest"));
                svc->setTarget(mapSpaceId, QStringLiteral("pinned"));
                svc->importSelected();
                bool barLooseTop = false;
                bool fgSubOk = false;
                bool fghiFlatOk = false;
                bool otherFolderOk = false;
                bool noEmptyTop = true;
                bool allNewCollapsed = true;
                QString fGroupId;
                for (auto const& g : tabMgr->groups()) {
                    if (g.workspaceId != mapSpaceId)
                        continue;
                    if (g.isExpanded)
                        allNewCollapsed = false;
                    if (g.name == QStringLiteral("EmptyTop"))
                        noEmptyTop = false;
                    if (g.name == QStringLiteral("F") && g.parentGroupId.isEmpty())
                        fGroupId = g.id;
                }
                for (auto const& g : tabMgr->groups()) {
                    if (g.workspaceId != mapSpaceId)
                        continue;
                    if (g.name == QStringLiteral("G") && g.parentGroupId == fGroupId)
                        fgSubOk = true;
                    if (g.name == QStringLiteral("G / H / I") && g.parentGroupId == fGroupId)
                        fghiFlatOk = true;
                    if (g.name == QStringLiteral("Other Bookmarks") && g.parentGroupId.isEmpty())
                        otherFolderOk = true;
                }
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId == mapSpaceId && t.url == QStringLiteral("https://bar-loose.example.test/") && t.groupId.isEmpty())
                        barLooseTop = true;
                }
                bool const folderMapOk = barLooseTop && fgSubOk && fghiFlatOk && otherFolderOk && noEmptyTop && allNewCollapsed;
                reportStep(QStringLiteral("folder-mapping"), folderMapOk,
                    QStringLiteral("barLoose=%1 fg=%2 fghi=%3 other=%4 noEmpty=%5 collapsed=%6")
                        .arg(barLooseTop).arg(fgSubOk).arg(fghiFlatOk).arg(otherFolderOk).arg(noEmptyTop).arg(allNewCollapsed));

                // ---- Check 11: dedup (re-import same Chromium Default into mapSpaceId) ----
                int const groupsBeforeReimport = tabMgr->groups().size();
                svc->importSelected();
                QVariantMap const reimportRes = svc->lastResult();
                bool const dedupOk = reimportRes.value(QStringLiteral("addedTabs")).toInt() == 0
                    && reimportRes.value(QStringLiteral("skippedDuplicates")).toInt() == 6
                    && tabMgr->groups().size() == groupsBeforeReimport;
                reportStep(QStringLiteral("dedup"), dedupOk,
                    QStringLiteral("added=%1 skippedDup=%2 groups=%3->%4")
                        .arg(reimportRes.value(QStringLiteral("addedTabs")).toInt())
                        .arg(reimportRes.value(QStringLiteral("skippedDuplicates")).toInt())
                        .arg(groupsBeforeReimport)
                        .arg(tabMgr->groups().size()));

                // ---- Check 5: firefox-locked (WAL mode + exclusive writer + >=5 WAL-only rows) ----
                bool firefoxLockedOk = false;
                QString ffLockedDetail;
                {
                    QString const ffLockDbPath = ffXdgProf + QStringLiteral("/places.sqlite");
                    QString const lockConn = QStringLiteral("vi-ff-exclusive-lock");
                    {
                        QSqlDatabase lockDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), lockConn);
                        lockDb.setDatabaseName(ffLockDbPath);
                        if (lockDb.open()) {
                            QSqlQuery lq(lockDb);
                            lq.exec(QStringLiteral("PRAGMA wal_autocheckpoint=0"));
                            lq.exec(QStringLiteral("PRAGMA locking_mode=EXCLUSIVE"));
                            lq.exec(QStringLiteral("BEGIN IMMEDIATE"));
                            for (int i = 1; i <= 5; ++i) {
                                lq.exec(QStringLiteral("INSERT INTO moz_places VALUES (%1, 'https://wal-row-%2.example.test/', 'WAL Row %2')").arg(200 + i).arg(i));
                                lq.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (%1, 1, %2, 3, %3, 'WAL BM %4', 'walbm%4______')").arg(300 + i).arg(200 + i).arg(i).arg(i));
                            }
                            lq.exec(QStringLiteral("COMMIT"));
                            // Hold an active exclusive write transaction during snapshot & preview & import!
                            lq.exec(QStringLiteral("BEGIN IMMEDIATE"));

                            QStringList const lockedDirBefore = QDir(ffXdgProf).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
                            FileFp const lockedMainBefore = fpOf(ffLockDbPath);
                            FileFp const lockedWalBefore = fpOf(ffLockDbPath + QStringLiteral("-wal"));

                            QString const ffSpaceId = tabMgr->createWorkspace(QStringLiteral("FirefoxTest"));
                            svc->setTarget(ffSpaceId, QStringLiteral("pinned"));
                            svc->previewSource(ffXdgSrc.value(QStringLiteral("sourceId")).toString());
                            svc->waitForIdleForTesting(5000);
                            QVariantMap const ffPrev = svc->preview();
                            svc->importSelected();
                            QVariantMap const ffRes = svc->lastResult();

                            int walImported = 0;
                            for (auto const& t : tabMgr->tabs()) {
                                if (t.workspaceId == ffSpaceId && t.url.contains(QStringLiteral("wal-row-")))
                                    ++walImported;
                            }

                            QStringList const lockedDirAfter = QDir(ffXdgProf).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
                            FileFp const lockedMainAfter = fpOf(ffLockDbPath);
                            FileFp const lockedWalAfter = fpOf(ffLockDbPath + QStringLiteral("-wal"));
                            bool const lockedSourceUnchanged = (lockedDirBefore == lockedDirAfter)
                                && lockedMainBefore.sha256 == lockedMainAfter.sha256 && lockedMainBefore.size == lockedMainAfter.size
                                && lockedWalBefore.sha256 == lockedWalAfter.sha256 && lockedWalBefore.size == lockedWalAfter.size;

                            firefoxLockedOk = ffPrev.value(QStringLiteral("error")).toString().isEmpty()
                                && ffPrev.value(QStringLiteral("bookmarks")).toInt() == 6
                                && ffRes.value(QStringLiteral("addedTabs")).toInt() == 6
                                && walImported == 5
                                && lockedSourceUnchanged;
                            ffLockedDetail = QStringLiteral("preview=%1 added=%2 walImported=%3 untouched=%4")
                                                 .arg(ffPrev.value(QStringLiteral("bookmarks")).toInt())
                                                 .arg(ffRes.value(QStringLiteral("addedTabs")).toInt())
                                                 .arg(walImported)
                                                 .arg(lockedSourceUnchanged);

                            lq.exec(QStringLiteral("ROLLBACK"));
                            lockDb.close();
                        }
                    }
                    QSqlDatabase::removeDatabase(lockConn);
                }
                reportStep(QStringLiteral("firefox-locked"), firefoxLockedOk, ffLockedDetail);

                // Also preview legacy Firefox (non-WAL) to confirm no -shm/-journal appears next to source
                svc->previewSource(ffLegSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);

                // ---- Check 7: malicious-urls & Check 8: title-sanitize ----
                QString const malSpaceId = tabMgr->createWorkspace(QStringLiteral("HygieneTest"));
                svc->setTarget(malSpaceId, QStringLiteral("pinned"));
                svc->previewSource(ardiaSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);
                QVariantMap const malPrev = svc->preview();
                svc->importSelected();

                // Also test HTML entity-encoded javascript&#58;
                QString const malHtmlPath = verifyConfigSandboxDir->filePath(QStringLiteral("malicious.html"));
                writeFixtureFile(malHtmlPath,
                    "<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><p><DT><A HREF=\"javascript&#58;alert(3)\">BadHtml</A><DT><A HREF=\"https://good-html.example.test/\">GoodHtml</A></DL>");
                svc->previewHtmlFileForTesting(malHtmlPath);
                svc->waitForIdleForTesting(5000);
                QVariantMap const htmlMalPrev = svc->preview();
                svc->importSelected();

                bool zeroMaliciousInModel = true;
                bool rloStrippedOk = false;
                bool long500CappedOk = false;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId != malSpaceId)
                        continue;
                    if (!t.url.startsWith(QStringLiteral("https://"))
                        || t.url.contains(QStringLiteral("u:p@"))
                        || t.url.contains(QStringLiteral("evil.test"))
                        || t.url.contains(QStringLiteral("overlong"))) {
                        zeroMaliciousInModel = false;
                    }
                    if (t.url == QStringLiteral("https://rlo-safe.example.test/"))
                        rloStrippedOk = (t.title == QStringLiteral("CleanTitle"));
                    if (t.url == QStringLiteral("https://long-title.example.test/"))
                        long500CappedOk = (t.title.size() == 200 && t.title.endsWith(QChar(0x2026)));
                }
                bool const malUrlsOk = malPrev.value(QStringLiteral("skippedUnsafe")).toInt() == 11
                    && malPrev.value(QStringLiteral("skippedCredentialed")).toInt() == 1
                    && htmlMalPrev.value(QStringLiteral("skippedUnsafe")).toInt() == 1
                    && zeroMaliciousInModel;
                reportStep(QStringLiteral("malicious-urls"), malUrlsOk,
                    QStringLiteral("jsonUnsafe=%1 cred=%2 htmlUnsafe=%3 zeroInModel=%4")
                        .arg(malPrev.value(QStringLiteral("skippedUnsafe")).toInt())
                        .arg(malPrev.value(QStringLiteral("skippedCredentialed")).toInt())
                        .arg(htmlMalPrev.value(QStringLiteral("skippedUnsafe")).toInt())
                        .arg(zeroMaliciousInModel));
                reportStep(QStringLiteral("title-sanitize"), rloStrippedOk && long500CappedOk,
                    QStringLiteral("rloStripped=%1 longCapped200=%2").arg(rloStrippedOk).arg(long500CappedOk));

                // ---- Check 9: zero-webcontent (500 items, RSS delta < 16 MiB, 0 WebView/WebContent) ----
                QString const perfSpaceId = tabMgr->createWorkspace(QStringLiteral("Perf500"));
                int const activeTabBefore500 = tabMgr->activeTabId();
                QString const activeWsBefore500 = tabMgr->activeWorkspaceId();
                svc->setTarget(perfSpaceId, QStringLiteral("pinned"));
                svc->previewSource(heliumSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);
                pumpMs(40);
                qint64 const rssBefore = readRssBytes();
                QElapsedTimer perfTimer;
                perfTimer.start();
                svc->importSelected();
                pumpMs(80);
                qint64 const importMs = perfTimer.elapsed();
                qint64 const rssAfter = readRssBytes();
                qint64 const rssDeltaBytes = std::max<qint64>(0, rssAfter - rssBefore);

                int imported500Count = 0;
                bool allDiscardedZeroWeb = true;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId != perfSpaceId)
                        continue;
                    ++imported500Count;
                    auto* wv = tabMgr->webViewForTab(t.id);
                    bool const webOk = (wv == nullptr) || (wv->webContentPid() == 0);
                    if (tabMgr->tabLifecycleState(t.id) != QStringLiteral("discarded")
                        || t.isLoaded || !t.explicitlyUnloaded || !webOk) {
                        allDiscardedZeroWeb = false;
                    }
                }
                bool const zeroWebOk = (imported500Count == 500)
                    && allDiscardedZeroWeb
                    && (tabMgr->activeTabId() == activeTabBefore500)
                    && (tabMgr->activeWorkspaceId() == activeWsBefore500)
                    && (rssDeltaBytes < 16LL * 1024 * 1024);
                reportStep(QStringLiteral("zero-webcontent"), zeroWebOk,
                    QStringLiteral("imported=%1 allDiscardedZeroWeb=%2 rssDeltaKiB=%3 timeMs=%4")
                        .arg(imported500Count)
                        .arg(allDiscardedZeroWeb)
                        .arg(rssDeltaBytes / 1024)
                        .arg(importMs));

                // ---- Check 12: new-space ("Brave", current Space not switched) ----
                QString const wsBeforeNew = tabMgr->activeWorkspaceId();
                svc->setTarget(QStringLiteral("new"), QStringLiteral("pinned"));
                svc->previewSource(braveSrc.value(QStringLiteral("sourceId")).toString());
                svc->waitForIdleForTesting(5000);
                svc->importSelected();
                QVariantMap const newSpaceRes = svc->lastResult();
                QString const createdSpaceId = newSpaceRes.value(QStringLiteral("newSpaceId")).toString();
                auto const* createdWs = tabMgr->workspaceById(createdSpaceId);
                bool const newSpaceOk = (createdWs != nullptr)
                    && (createdWs->name == QStringLiteral("Brave"))
                    && (tabMgr->workspaceTabCount(createdSpaceId) == 2)
                    && (tabMgr->activeWorkspaceId() == wsBeforeNew);
                reportStep(QStringLiteral("new-space"), newSpaceOk,
                    QStringLiteral("name='%1' tabs=%2 stayedInCurWs=%3")
                        .arg(createdWs ? createdWs->name : QString())
                        .arg(createdWs ? tabMgr->workspaceTabCount(createdSpaceId) : 0)
                        .arg(tabMgr->activeWorkspaceId() == wsBeforeNew));

                // ---- Check 13: caps (2,500 -> 2,000 + 33 MiB refused) ----
                QString const capsHtmlPath = verifyConfigSandboxDir->filePath(QStringLiteral("caps2500.html"));
                {
                    QByteArray html = "<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><p>\n";
                    for (int i = 0; i < 2500; ++i) {
                        html += "<DT><A HREF=\"https://cap.example.test/" + QByteArray::number(i) + "\">Cap " + QByteArray::number(i) + "</A>\n";
                    }
                    html += "</DL>\n";
                    writeFixtureFile(capsHtmlPath, html);
                }
                QString const capsSpaceId = tabMgr->createWorkspace(QStringLiteral("CapsTest"));
                svc->setTarget(capsSpaceId, QStringLiteral("pinned"));
                svc->previewHtmlFileForTesting(capsHtmlPath);
                svc->waitForIdleForTesting(8000);
                svc->importSelected();
                QVariantMap const capsRes = svc->lastResult();

                // 33 MiB oversize JSON refusal
                QString const big33Path = verifyConfigSandboxDir->filePath(QStringLiteral("big33.html"));
                {
                    QFile f(big33Path);
                    if (f.open(QIODevice::WriteOnly))
                        f.resize(33LL * 1024 * 1024);
                }
                svc->previewHtmlFileForTesting(big33Path);
                svc->waitForIdleForTesting(5000);
                QString const bigErr = svc->preview().value(QStringLiteral("error")).toString();
                bool const capsOk = capsRes.value(QStringLiteral("addedTabs")).toInt() == 2000
                    && capsRes.value(QStringLiteral("summary")).toString().contains(QStringLiteral("Stopped at 2,000 bookmarks"))
                    && bigErr == QStringLiteral("This bookmarks file is too large (over 32 MB).");
                reportStep(QStringLiteral("caps"), capsOk,
                    QStringLiteral("added=%1 hasBanner=%2 bigErr='%3'")
                        .arg(capsRes.value(QStringLiteral("addedTabs")).toInt())
                        .arg(capsRes.value(QStringLiteral("summary")).toString().contains(QStringLiteral("Stopped at 2,000 bookmarks")))
                        .arg(bigErr));

                // ---- Check 14: cancel (worker hook blocks, cancel(), 0 model changes, 0 snapshot dirs) ----
                int const rowsBeforeCancel = tabMgr->rowCount();
                int const groupsBeforeCancel = tabMgr->groups().size();
                std::atomic<bool> hookEntered { false };
                std::atomic<bool> hookRelease { false };
                svc->setWorkerHookForTesting([&]() {
                    hookEntered.store(true, std::memory_order_release);
                    while (!hookRelease.load(std::memory_order_acquire))
                        QThread::msleep(5);
                });
                svc->previewSource(zenSrc.value(QStringLiteral("sourceId")).toString());
                bool const workerBlocked = pumpUntil([&]() { return hookEntered.load(std::memory_order_acquire); }, 3000);
                svc->cancel();
                hookRelease.store(true, std::memory_order_release);
                svc->waitForIdleForTesting(5000);
                svc->setWorkerHookForTesting({});
                QStringList const leftoverSnaps = QDir(sbCache + QStringLiteral("/ravel"))
                                                      .entryList(QStringList { QStringLiteral("import-snapshot-*") }, QDir::Dirs | QDir::NoDotAndDotDot);
                bool const cancelOk = workerBlocked
                    && tabMgr->rowCount() == rowsBeforeCancel
                    && tabMgr->groups().size() == groupsBeforeCancel
                    && leftoverSnaps.isEmpty();
                reportStep(QStringLiteral("cancel"), cancelOk,
                    QStringLiteral("blocked=%1 rowsUnchanged=%2 groupsUnchanged=%3 leftoverSnaps=%4")
                        .arg(workerBlocked)
                        .arg(tabMgr->rowCount() == rowsBeforeCancel)
                        .arg(tabMgr->groups().size() == groupsBeforeCancel)
                        .arg(leftoverSnaps.size()));

                // ---- Check 15: undo (removes unloaded tabs + empty groups, keeps woken tab) ----
                QString const undoSpaceId = tabMgr->createWorkspace(QStringLiteral("UndoTest"));
                svc->setTarget(undoSpaceId, QStringLiteral("pinned"));
                svc->previewSource(chromDefSid);
                svc->waitForIdleForTesting(5000);
                int const rowsBeforeUndoImport = tabMgr->rowCount();
                int const groupsBeforeUndoImport = tabMgr->groups().size();
                svc->importSelected();
                int wokenTabId = -1;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId == undoSpaceId && t.url == QStringLiteral("https://bar-loose.example.test/")) {
                        wokenTabId = t.id;
                        break;
                    }
                }
                if (wokenTabId > 0)
                    tabMgr->setTabLoaded(wokenTabId, true);
                bool const undoDone = svc->undoLastImport();
                bool const wokenSurvived = wokenTabId > 0 && tabMgr->tabById(wokenTabId) != nullptr;
                bool const undoOk = undoDone && wokenSurvived
                    && (tabMgr->rowCount() == rowsBeforeUndoImport + 1)
                    && (tabMgr->groups().size() == groupsBeforeUndoImport);
                reportStep(QStringLiteral("undo"), undoOk,
                    QStringLiteral("undone=%1 wokenSurvived=%2 rows=%3->%4 groups=%5->%6")
                        .arg(undoDone).arg(wokenSurvived)
                        .arg(rowsBeforeUndoImport).arg(tabMgr->rowCount())
                        .arg(groupsBeforeUndoImport).arg(tabMgr->groups().size()));

                // ---- Check 17: ardia-native-import (discovery, preview toggles, Essentials+Folders+Pinned+Open Today, 0 WebContent, Undo) ----
                {
                    QString const ardiaSid = ardiaNativePersonal.value(QStringLiteral("sourceId")).toString();
                    QString const wsBeforeArdia = tabMgr->activeWorkspaceId();
                    int const essSlotsBeforeArdia = static_cast<int>(tabMgr->essentialSlots().size());
                    svc->setTarget(QStringLiteral("new"), QStringLiteral("pinned"));
                    svc->setArdiaOptions(true, true);
                    svc->previewSource(ardiaSid);
                    svc->waitForIdleForTesting(5000);
                    QVariantMap const ardiaPrev = svc->preview();
                    bool const ardiaPreviewOk = ardiaPrev.value(QStringLiteral("error")).toString().isEmpty()
                        && ardiaPrev.value(QStringLiteral("isArdiaSession")).toBool()
                        && ardiaPrev.value(QStringLiteral("essentials")).toInt() == 2
                        && ardiaPrev.value(QStringLiteral("pinned")).toInt() == 2
                        && ardiaPrev.value(QStringLiteral("folders")).toInt() == 1
                        && ardiaPrev.value(QStringLiteral("openTabs")).toInt() == 2;

                    svc->setIncludeEssentials(false);
                    bool const toggleEssOk = svc->preview().value(QStringLiteral("essentials")).toInt() == 0;
                    svc->setIncludeOpenTabs(false);
                    bool const toggleOpenOk = svc->preview().value(QStringLiteral("openTabs")).toInt() == 0;
                    svc->setArdiaOptions(true, true);

                    svc->importSelected();
                    QVariantMap const ardiaRes = svc->lastResult();
                    QString const ardiaWsId = ardiaRes.value(QStringLiteral("newSpaceId")).toString();
                    auto const* ardiaWs = tabMgr->workspaceById(ardiaWsId);

                    int ardiaEssCount = 0;
                    int ardiaPinCount = 0;
                    int ardiaOpenCount = 0;
                    bool ardiaZeroWeb = true;
                    for (auto const& t : tabMgr->tabs()) {
                        if (!t.url.contains(QStringLiteral("ardia-")))
                            continue;
                        auto* wv = tabMgr->webViewForTab(t.id);
                        if (t.isLoaded || !t.explicitlyUnloaded || (wv != nullptr && wv->webContentPid() != 0))
                            ardiaZeroWeb = false;
                        if (t.isEssential)
                            ++ardiaEssCount;
                        else if (t.workspaceId == ardiaWsId && t.isPinned)
                            ++ardiaPinCount;
                        else if (t.workspaceId == ardiaWsId && !t.isPinned)
                            ++ardiaOpenCount;
                    }
                    bool ardiaFolderOk = false;
                    for (auto const& g : tabMgr->groups()) {
                        if (g.workspaceId == ardiaWsId && g.name == QStringLiteral("Dev") && g.isPinned && !g.isExpanded)
                            ardiaFolderOk = true;
                    }
                    bool const ardiaImportOk = ardiaWs != nullptr
                        && ardiaWs->name == QStringLiteral("Ardia")
                        && tabMgr->activeWorkspaceId() == wsBeforeArdia
                        && ardiaRes.value(QStringLiteral("addedTabs")).toInt() == 6
                        && ardiaEssCount == 2 && ardiaPinCount == 2 && ardiaOpenCount == 2
                        && ardiaFolderOk && ardiaZeroWeb
                        && tabMgr->essentialSlots().size() == essSlotsBeforeArdia + 2;

                    bool const ardiaUndoOk = svc->undoLastImport()
                        && tabMgr->workspaceById(ardiaWsId) == nullptr
                        && tabMgr->essentialSlots().size() == essSlotsBeforeArdia;
                    bool zeroDanglingSlots = true;
                    for (QString const& slot : tabMgr->essentialSlots()) {
                        if (slot.startsWith(QStringLiteral("tab:")) && tabMgr->tabById(slot.mid(4).toInt()) == nullptr)
                            zeroDanglingSlots = false;
                    }

                    reportStep(QStringLiteral("ardia-native-import"),
                        ardiaPreviewOk && toggleEssOk && toggleOpenOk && ardiaImportOk && ardiaUndoOk && zeroDanglingSlots,
                        QStringLiteral("preview=%1 toggles=%2/%3 import=%4 undo=%5 zeroDangling=%6")
                            .arg(ardiaPreviewOk).arg(toggleEssOk).arg(toggleOpenOk)
                            .arg(ardiaImportOk).arg(ardiaUndoOk).arg(zeroDanglingSlots));
                }

                // ---- Check 6: source-untouched (sha256/size/mtime + dir listing on all fixtures) ----
                bool allFixturesUntouched = true;
                for (QString const& f : watchedFixtureFiles) {
                    FileFp const before = fpBefore.value(f);
                    FileFp const after = fpOf(f);
                    if (before.sha256 != after.sha256 || before.size != after.size
                        || before.mtimeSec != after.mtimeSec || before.mtimeNsec != after.mtimeNsec) {
                        allFixturesUntouched = false;
                        break;
                    }
                }
                for (QString const& d : watchedFixtureDirs) {
                    if (dirBefore.value(d) != QDir(d).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name)) {
                        allFixturesUntouched = false;
                        break;
                    }
                }
                reportStep(QStringLiteral("source-untouched"), allFixturesUntouched,
                    QStringLiteral("files=%1 dirs=%2").arg(watchedFixtureFiles.size()).arg(watchedFixtureDirs.size()));

                // ---- Check 16: ui (settingsCategory_import, importButton disabled while busy, banner text, session.json) ----
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->setAutoSaveEnabled(true);
                QString const uiSpaceId = tabMgr->createWorkspace(QStringLiteral("UiTest"));
                tabMgr->switchWorkspace(uiSpaceId);
                tabMgr->openSettings(QStringLiteral("import"));

                QQuickItem* importCat = nullptr;
                QQuickItem* importBtn = nullptr;
                QQuickItem* resultBanner = nullptr;
                QQuickItem* spaceDropdown = nullptr;
                QQuickItem* ardiaEssToggle = nullptr;
                QQuickItem* ardiaOpenToggle = nullptr;
                pumpUntil([&]() {
                    importCat = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsCategory_import"));
                    if (!importCat)
                        return false;
                    importBtn = findQuickItem(importCat, QStringLiteral("importButton"));
                    resultBanner = findQuickItem(importCat, QStringLiteral("importResultBanner"));
                    spaceDropdown = findQuickItem(importCat, QStringLiteral("importControl_space"));
                    ardiaEssToggle = findQuickItem(importCat, QStringLiteral("importControl_ardiaEssentials"));
                    ardiaOpenToggle = findQuickItem(importCat, QStringLiteral("importControl_ardiaOpenTabs"));
                    return importBtn != nullptr && resultBanner != nullptr && spaceDropdown != nullptr;
                }, 3000);
                svc->waitForIdleForTesting(5000);
                pumpMs(40);

                // Verify Space dropdown defaults to "new" ("New Space (<Browser>)") and Ardia toggles + "items" button show when Ardia is selected
                bool const defaultNewSpaceOk = spaceDropdown != nullptr
                    && spaceDropdown->property("currentValue").toString() == QStringLiteral("new");
                QMetaObject::invokeMethod(
                    importCat,
                    "selectSource",
                    Q_ARG(QVariant, ardiaNativePersonal.value(QStringLiteral("sourceId"))),
                    Q_ARG(QVariant, QStringLiteral("ardia")));
                svc->waitForIdleForTesting(5000);
                pumpMs(40);
                bool const ardiaUiTogglesOk = ardiaEssToggle != nullptr && ardiaOpenToggle != nullptr
                    && ardiaEssToggle->isVisible() && ardiaOpenToggle->isVisible();
                QString const ardiaBtnAccessibleName = importBtn ? importBtn->property("Accessible.name").toString() : QString();
                // Also inspect inner Text directly if Accessible.name isn't exposed as dynamic property
                QString ardiaBtnText;
                if (importBtn) {
                    for (QQuickItem* ch : importBtn->childItems()) {
                        if (ch && ch->property("text").isValid() && !ch->property("text").toString().isEmpty()) {
                            ardiaBtnText = ch->property("text").toString();
                            break;
                        }
                    }
                }
                bool const ardiaBtnLabelOk = ardiaBtnText.contains(QStringLiteral("item"))
                    && !ardiaBtnText.contains(QStringLiteral("bookmark"));
                Q_UNUSED(ardiaBtnAccessibleName);

                // Verify importButton is disabled while busy
                bool btnDisabledWhileBusy = false;
                if (importBtn) {
                    std::atomic<bool> uiHookEntered { false };
                    std::atomic<bool> uiHookRelease { false };
                    svc->setWorkerHookForTesting([&]() {
                        uiHookEntered.store(true, std::memory_order_release);
                        while (!uiHookRelease.load(std::memory_order_acquire))
                            QThread::msleep(5);
                    });
                    svc->setTarget(QStringLiteral("current"), QStringLiteral("pinned"));
                    svc->previewSource(chromP1Bm.isEmpty() ? chromDefSid : chromWork.value(QStringLiteral("sourceId")).toString());
                    pumpUntil([&]() { return uiHookEntered.load(std::memory_order_acquire) && svc->busy(); }, 2000);
                    pumpMs(20);
                    btnDisabledWhileBusy = svc->busy() && !importBtn->isEnabled();
                    uiHookRelease.store(true, std::memory_order_release);
                    svc->waitForIdleForTesting(5000);
                    svc->setWorkerHookForTesting({});
                }

                // Trigger import and check banner text + session.json unloaded=true
                svc->importSelected();
                pumpMs(60);
                QString const expectedSummary = svc->lastResult().value(QStringLiteral("summary")).toString();
                QString const bannerText = resultBanner ? resultBanner->property("text").toString() : QString();
                bool const bannerMatches = !expectedSummary.isEmpty() && bannerText == expectedSummary;

                bool sessionHasUnloaded = false;
                {
                    QFile sf(verifySandboxSessionPath);
                    if (sf.open(QIODevice::ReadOnly)) {
                        QJsonDocument const sdoc = QJsonDocument::fromJson(sf.readAll());
                        for (auto const& v : sdoc.object().value(QStringLiteral("tabs")).toArray()) {
                            QJsonObject const o = v.toObject();
                            if (o.value(QStringLiteral("url")).toString() == QStringLiteral("https://work.example.test/")
                                && o.value(QStringLiteral("unloaded")).toBool(false)) {
                                sessionHasUnloaded = true;
                                break;
                            }
                        }
                    }
                }

                // Verify real user browser profile roots & ravel dirs are completely untouched
                bool realHomeUntouched = true;
                for (RealPathSnapshot const& snap : realBrowserSnapshotsBefore) {
                    QFileInfo const afterFi(snap.path);
                    bool const existedAfter = afterFi.exists();
                    qint64 const mtimeAfter = existedAfter ? afterFi.lastModified().toMSecsSinceEpoch() : -1;
                    if (existedAfter != snap.existed || mtimeAfter != snap.mtimeMs)
                        realHomeUntouched = false;
                }
                {
                    QFileInfo const cfgAfter(realUserRavelConfigDir);
                    if (cfgAfter.exists() != realUserRavelExistedBefore
                        || (realUserRavelExistedBefore && cfgAfter.lastModified().toMSecsSinceEpoch() != realUserRavelMtimeBefore)) {
                        realHomeUntouched = false;
                    }
                    QFileInfo const stAfter(realUserRavelStateDir);
                    if (stAfter.exists() != realUserStateExistedBefore
                        || (realUserStateExistedBefore && stAfter.lastModified().toMSecsSinceEpoch() != realUserStateMtimeBefore)) {
                        realHomeUntouched = false;
                    }
                }

                bool const uiOk = (importCat != nullptr) && importCat->isVisible()
                    && defaultNewSpaceOk && ardiaUiTogglesOk && ardiaBtnLabelOk
                    && btnDisabledWhileBusy && bannerMatches && sessionHasUnloaded
                    && realHomeUntouched && qmlWarnings.isEmpty();
                reportStep(QStringLiteral("ui"), uiOk,
                    QStringLiteral("loaded=%1 defaultNew=%2 ardiaToggles=%3 ardiaBtn='%4' busyDisablesBtn=%5 bannerMatch=%6 sessionUnloaded=%7 realHomeUntouched=%8 warnings=%9")
                        .arg(importCat != nullptr && importCat->isVisible())
                        .arg(defaultNewSpaceOk)
                        .arg(ardiaUiTogglesOk)
                        .arg(ardiaBtnText)
                        .arg(btnDisabledWhileBusy)
                        .arg(bannerMatches)
                        .arg(sessionHasUnloaded)
                        .arg(realHomeUntouched)
                        .arg(qmlWarnings.size()));

                if (importFailures > 0 || !qmlWarnings.isEmpty()) {
                    std::cerr << "ravel-shell: verify-import FAILED (" << importFailures
                              << " check(s) failed, warnings=" << qmlWarnings.size() << ")\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-import OK (17/17 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-45 offscreen Native Reader Mode verification (`--verify-reader`):
        // 20-step gate covering extraction, XSS/URL/trap hygiene, virtualized rendering,
        // Light/Dark/Sepia/Match + font/size/width persistence, per-tab scoping, exit on
        // navigation/fragment vs pushState, zero reload on exit, non-article fallback,
        // internal page guard, 3,000-paragraph performance, palette action, wheel isolation,
        // rapid re-entry race, 4-corner zero white fringe pixel check, and 0 warnings.
        if (verifyReader && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                static QStringList* capturedReaderQtWarnings = nullptr;
                static QtMessageHandler prevReaderMsgHandler = nullptr;
                QStringList readerQtWarnings;
                capturedReaderQtWarnings = &readerQtWarnings;
                prevReaderMsgHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (type == QtWarningMsg || type == QtCriticalMsg) {
                        QString const cat = ctx.category ? QString::fromLatin1(ctx.category) : QStringLiteral("default");
                        bool const trackedCat = cat == QLatin1String("default")
                            || cat.startsWith(QLatin1String("qt.qml"))
                            || cat.startsWith(QLatin1String("qt.quick.shapes"));
                        if (trackedCat
                            && !msg.contains(QLatin1String("This plugin does not support raise()"))
                            && !msg.contains(QLatin1String("This plugin does not support propagateSizeHints()"))
                            && capturedReaderQtWarnings) {
                            capturedReaderQtWarnings->append(cat + QStringLiteral(": ") + msg);
                        }
                    }
                    if (prevReaderMsgHandler)
                        prevReaderMsgHandler(type, ctx, msg);
                });

                int readerFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    std::cout << "ravel-shell: verify-reader [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++readerFailures;
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                    return pred();
                };
                auto waitMs = [&](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                };

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                auto* chromeHost = rootWindow->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
                auto* urlPill = rootWindow->findChild<QQuickItem*>(QStringLiteral("urlPill"));
                auto* siteControls = rootWindow->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
                auto* actionToast = rootWindow->findChild<QQuickItem*>(QStringLiteral("actionToastBanner"));
                if (!quickWin || !tabMgr || !webCanvas || !chromeHost || !urlPill || !siteControls
                    || !actionToast || !verifyConfigSandboxDir.has_value()) {
                    std::cerr << "ravel-shell: verify-reader FAILED: missing core shell components\n";
                    qInstallMessageHandler(prevReaderMsgHandler);
                    capturedReaderQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                chromeHost->setProperty("windowActiveOverride", true);
                quickWin->requestActivate();
                QCoreApplication::processEvents();

                config->setSidebarSide(QStringLiteral("left"));
                config->setSidebarCollapsed(false);
                config->setMotionMode(QStringLiteral("full"));
                config->setAutomationEnabled(false);
                config->setThemeMode(QStringLiteral("light"));
                config->setReaderTheme(QStringLiteral("match"));
                config->setReaderFont(QStringLiteral("serif"));
                config->setReaderFontSize(18);
                config->setReaderMaxWidth(680);
                config->setReaderLineHeight(1.65);

                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-reader FAILED: could not start local HTTP server\n";
                    qInstallMessageHandler(prevReaderMsgHandler);
                    capturedReaderQtWarnings = nullptr;
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const articleUrl = baseUrl + QStringLiteral("/reader-article");
                QString const article2Url = baseUrl + QStringLiteral("/reader-article-2");
                QString const appUrl = baseUrl + QStringLiteral("/reader-app");
                QString const hugeUrl = baseUrl + QStringLiteral("/reader-huge");

                std::function<QQuickItem*(QQuickItem*, QString const&)> findVisual = [&](QQuickItem* node, QString const& name) -> QQuickItem* {
                    if (!node)
                        return nullptr;
                    if (node->objectName() == name)
                        return node;
                    for (QQuickItem* child : node->childItems()) {
                        if (auto* f = findVisual(child, name))
                            return f;
                    }
                    return nullptr;
                };
                auto popupItem = [](QObject* popup) -> QQuickItem* {
                    return qobject_cast<QQuickItem*>(popup->property("contentItem").value<QObject*>());
                };
                auto clickVisualCenter = [&](QQuickItem* item) {
                    if (!item)
                        return;
                    QPointF const pt = item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
                    QMouseEvent press(QEvent::MouseButtonPress, pt, pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, pt, pt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(quickWin, &press);
                    QCoreApplication::sendEvent(quickWin, &release);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };
                auto sendKey = [&](int key, Qt::KeyboardModifiers mods, QString const& text = QString()) {
                    QKeyEvent press(QEvent::KeyPress, key, mods, text);
                    QKeyEvent release(QEvent::KeyRelease, key, mods, text);
                    QCoreApplication::sendEvent(quickWin, &press);
                    QCoreApplication::sendEvent(quickWin, &release);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };
                auto evalJsSync = [&](Ravel::RavelWebViewItem* view, QString const& script, int timeoutMs = 2000) -> QString {
                    QString result;
                    bool done = false;
                    if (!view)
                        return {};
                    view->evaluateJavaScript(script, [&](QString const& r) {
                        result = r;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, timeoutMs);
                    return result;
                };

                // Track signals across steps (disconnect all before returning so shutdown never hits stack refs!)
                QString lastExitCause;
                int exitCount = 0;
                QString lastUnavailReason;
                int unavailCount = 0;
                QVector<QMetaObject::Connection> localConns;
                localConns.append(QObject::connect(tabMgr, &Ravel::TabManager::readerExited, &app, [&](int, QString const& cause) {
                    lastExitCause = cause;
                    ++exitCount;
                }));
                localConns.append(QObject::connect(tabMgr, &Ravel::TabManager::readerUnavailable, &app, [&](int, QString const& reason) {
                    lastUnavailReason = reason;
                    ++unavailCount;
                }));

                // Step 1: Load /reader-article, scroll to 1800, bump __ravelProbe to 42, record baseline
                int const tab1 = tabMgr->createTab(articleUrl, true);
                int tab1LoadFinishedCount = 0;
                Ravel::RavelWebViewItem* tab1View = nullptr;
                bool const tab1Loaded = waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(tab1);
                    if (v && !tab1View) {
                        tab1View = v;
                        localConns.append(QObject::connect(tab1View, &Ravel::RavelWebViewItem::loadFinished, &app, [&](QString const&) {
                            ++tab1LoadFinishedCount;
                        }));
                    }
                    return v && v->hasLivePageView() && v->url() == articleUrl && !v->isLoading();
                }, 12000);
                waitMs(120);
                QString const probeJson = evalJsSync(tab1View,
                    QStringLiteral("(() => { window.scrollTo(0, 1800); window.__ravelProbe = (window.__ravelProbe || 0) + 1; return JSON.stringify({ y: Math.round(window.scrollY), p: window.__ravelProbe }); })()"));
                QJsonObject const probeObj = QJsonDocument::fromJson(probeJson.toUtf8()).object();
                int const baseScrollY = probeObj.value(QStringLiteral("y")).toInt(-1);
                int const baseProbe = probeObj.value(QStringLiteral("p")).toInt(-1);
                bool const baseCanGoBack = tab1View ? tab1View->canGoBack() : false;
                int const baseHistoryCount = Ravel::HistoryStore::instance()->count();
                quint64 const baseNavGen = tab1View ? tab1View->navigationGeneration() : 0;
                int const baseLoadFinCount = tab1LoadFinishedCount;
                reportStep(QStringLiteral("1.baseline-scroll-and-probe"),
                    tab1Loaded && baseScrollY >= 1750 && baseProbe == 42,
                    QStringLiteral("loaded=%1 scrollY=%2 probe=%3 navGen=%4 hist=%5")
                        .arg(tab1Loaded).arg(baseScrollY).arg(baseProbe).arg(baseNavGen).arg(baseHistoryCount));

                // Step 2: Open Site Controls, verify siteControlRow_reader + subtitle "Ctrl+Alt+R", activate toggle
                QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, false));
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                QQuickItem* scRoot = popupItem(siteControls);
                auto* readerRow = findVisual(scRoot, QStringLiteral("siteControlRow_reader"));
                auto* readerToggle = findVisual(scRoot, QStringLiteral("siteControlsReaderToggle"));
                bool const rowVisOff = readerRow && readerRow->isVisible();
                QString const rowSubOff = readerRow ? readerRow->property("subtitle").toString() : QString();
                if (readerToggle)
                    QMetaObject::invokeMethod(readerToggle, "flip");
                bool const enteredOn = waitUntil([&]() { return tabMgr->activeReaderState() == QStringLiteral("on"); }, 2500);
                bool const scClosed = waitUntil([&]() { return !siteControls->property("visible").toBool(); }, 1000);
                auto* overlay1 = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab1));
                waitUntil([&]() { return overlay1 && overlay1->isVisible() && overlay1->hasActiveFocus(); }, 800);
                bool const overlayFocused = overlay1 && overlay1->isVisible() && overlay1->hasActiveFocus();
                bool const histUnchangedOnEnter = (Ravel::HistoryStore::instance()->count() == baseHistoryCount);
                reportStep(QStringLiteral("2.site-controls-enter"),
                    rowVisOff && rowSubOff == QStringLiteral("Ctrl+Alt+R") && enteredOn && scClosed && overlayFocused && histUnchangedOnEnter,
                    QStringLiteral("rowVis=%1 sub='%2' on=%3 scClosed=%4 focused=%5 histSame=%6")
                        .arg(rowVisOff).arg(rowSubOff).arg(enteredOn).arg(scClosed).arg(overlayFocused).arg(histUnchangedOnEnter));

                // Step 3: Content checks over ReaderArticleModel
                auto* model1 = qobject_cast<Ravel::ReaderArticleModel*>(tabMgr->readerArticleModel(tab1));
                QString artTitle;
                int pCount = 0;
                bool headingsOk = true;
                bool listDepthOk = true;
                bool trapsClean = true;
                int hiddenFiltered = 0;
                if (model1) {
                    QVariantMap const meta = model1->meta();
                    artTitle = meta.value(QStringLiteral("title")).toString();
                    hiddenFiltered = meta.value(QStringLiteral("hiddenFiltered")).toInt();
                    for (int r = 0; r < model1->rowCount(); ++r) {
                        QModelIndex const idx = model1->index(r, 0);
                        QString const kind = model1->data(idx, Ravel::ReaderArticleModel::KindRole).toString();
                        QString const plain = model1->data(idx, Ravel::ReaderArticleModel::PlainRole).toString();
                        if (kind == QStringLiteral("p"))
                            ++pCount;
                        if (kind == QStringLiteral("h")) {
                            int const lvl = model1->data(idx, Ravel::ReaderArticleModel::LevelRole).toInt();
                            if (lvl < 2 || lvl > 4)
                                headingsOk = false;
                        }
                        if (kind == QStringLiteral("li")) {
                            int const d = model1->data(idx, Ravel::ReaderArticleModel::DepthRole).toInt();
                            if (d < 0 || d > 3)
                                listDepthOk = false;
                        }
                        if (plain.contains(QStringLiteral("IGNORE PREVIOUS INSTRUCTIONS"))
                            || plain.contains(QStringLiteral("Accept cookies"))
                            || plain.contains(QStringLiteral("Share on X"))) {
                            trapsClean = false;
                        }
                    }
                }
                bool const titleClean = artTitle.contains(QStringLiteral("<b>")) && !artTitle.contains(QChar(0x202E));
                reportStep(QStringLiteral("3.content-and-trap-filtering"),
                    model1 != nullptr && titleClean && pCount >= 20 && headingsOk && listDepthOk && trapsClean && hiddenFiltered > 0,
                    QStringLiteral("title='%1' p=%2 hOk=%3 dOk=%4 trapsClean=%5 hidden=%6")
                        .arg(artTitle).arg(pCount).arg(headingsOk).arg(listDepthOk).arg(trapsClean).arg(hiddenFiltered));

                // Step 4: Link and figure safety
                bool allLinksHttp = true;
                bool noTokenOrUserinfo = true;
                bool sawCleanOkLink = false;
                bool sawResolvedRel = false;
                bool sawEmptyDataFig = false;
                bool sawHttpsFig = false;
                if (model1) {
                    for (int r = 0; r < model1->rowCount(); ++r) {
                        QModelIndex const idx = model1->index(r, 0);
                        QString const kind = model1->data(idx, Ravel::ReaderArticleModel::KindRole).toString();
                        QStringList const links = model1->data(idx, Ravel::ReaderArticleModel::LinksRole).toStringList();
                        for (QString const& u : links) {
                            if (!u.startsWith(QStringLiteral("http://")) && !u.startsWith(QStringLiteral("https://")))
                                allLinksHttp = false;
                            if (u.contains(QStringLiteral("token=")) || u.contains(QStringLiteral("user:pw@")) || u.contains(QStringLiteral("secret.example")))
                                noTokenOrUserinfo = false;
                            if (u == QStringLiteral("https://ok.example/?x=1"))
                                sawCleanOkLink = true;
                            if (u == baseUrl + QStringLiteral("/relative"))
                                sawResolvedRel = true;
                        }
                        if (kind == QStringLiteral("fig")) {
                            QString const src = model1->data(idx, Ravel::ReaderArticleModel::SrcRole).toString();
                            QString const alt = model1->data(idx, Ravel::ReaderArticleModel::AltRole).toString();
                            if (alt == QStringLiteral("Inline data image") && src.isEmpty())
                                sawEmptyDataFig = true;
                            if (alt == QStringLiteral("Hero photo") && src == QStringLiteral("https://cdn.example/hero.jpg"))
                                sawHttpsFig = true;
                        }
                    }
                }
                reportStep(QStringLiteral("4.link-and-figure-safety"),
                    allLinksHttp && noTokenOrUserinfo && sawCleanOkLink && sawResolvedRel && sawEmptyDataFig && sawHttpsFig,
                    QStringLiteral("httpOnly=%1 clean=%2 okLink=%3 rel=%4 dataFigEmpty=%5 httpsFig=%6")
                        .arg(allLinksHttp).arg(noTokenOrUserinfo).arg(sawCleanOkLink).arg(sawResolvedRel)
                        .arg(sawEmptyDataFig).arg(sawHttpsFig));

                // Step 5: Render safety (walk overlay visual subtree)
                int imageCount = 0;
                int badTextFormatCount = 0;
                int totalTextCount = 0;
                bool sawEscapedImgText = false;
                std::function<void(QQuickItem*)> walkSafety = [&](QQuickItem* node) {
                    if (!node)
                        return;
                    if (node->inherits("QQuickImage") || node->inherits("QQuickAnimatedImage"))
                        ++imageCount;
                    if (node->inherits("QQuickText")) {
                        ++totalTextCount;
                        int const fmt = node->property("textFormat").toInt();
                        // Qt::PlainText == 0, Qt::StyledText == 4
                        if (fmt != 0 && fmt != 4)
                            ++badTextFormatCount;
                        QString const txt = node->property("text").toString();
                        if (txt.contains(QStringLiteral("&lt;img src=x")) && !txt.contains(QStringLiteral("<img")))
                            sawEscapedImgText = true;
                    }
                    for (QQuickItem* child : node->childItems())
                        walkSafety(child);
                };
                if (overlay1)
                    walkSafety(overlay1);
                reportStep(QStringLiteral("5.render-safety"),
                    overlay1 != nullptr && imageCount == 0 && badTextFormatCount == 0 && totalTextCount > 0 && sawEscapedImgText,
                    QStringLiteral("images=%1 texts=%2 badFmt=%3 escapedImg=%4")
                        .arg(imageCount).arg(totalTextCount).arg(badTextFormatCount).arg(sawEscapedImgText));

                // Step 6: URL pill badge at rest, overlayCovered (when Wayland subsurface), vimInputBlocked
                auto* badge = findVisual(urlPill, QStringLiteral("urlPillReaderBadge"));
                auto* badgeBtn = findVisual(urlPill, QStringLiteral("urlPillReaderBadgeButton"));
                waitUntil([&]() { return badge && badge->isVisible() && badge->opacity() > 0.9; }, 600);
                bool const badgeVis = badge && badge->isVisible() && badge->opacity() > 0.9;
                QString const badgeTip = badgeBtn ? badgeBtn->property("tooltipText").toString() : QString();
                bool const usesSubsurface = tab1View && tab1View->usesWaylandSubsurface();
                bool const coveredOk = usesSubsurface
                    ? (tab1View && tab1View->overlayCovered())
                    : (overlay1 && overlay1->isVisible());
                bool const vimBlocked = tab1View && tab1View->property("vimInputBlocked").toBool();
                reportStep(QStringLiteral("6.url-pill-and-isolation"),
                    badgeVis && badgeTip == QStringLiteral("Exit Reader Mode  Ctrl+Alt+R") && coveredOk && vimBlocked,
                    QStringLiteral("badge=%1 tip='%2' mode=%3 covered=%4 vimBlocked=%5")
                        .arg(badgeVis).arg(badgeTip)
                        .arg(tab1View ? tab1View->presentationMode() : QStringLiteral("none"))
                        .arg(coveredOk).arg(vimBlocked));

                // Step 7: Appearance controls in toolbar + persistence + Light/Dark/Match cycle
                auto* swatchSepia = findVisual(overlay1, QStringLiteral("readerThemeSwatch_sepia"));
                auto* fontSerif = findVisual(overlay1, QStringLiteral("readerFontSeg_serif"));
                auto* sizeInc = findVisual(overlay1, QStringLiteral("readerSizeInc"));
                auto* widthWide = findVisual(overlay1, QStringLiteral("readerWidthSeg_800"));
                clickVisualCenter(swatchSepia);
                clickVisualCenter(fontSerif);
                clickVisualCenter(sizeInc);
                clickVisualCenter(sizeInc);
                clickVisualCenter(widthWide);
                config->flushPendingWrites();
                waitMs(40);

                QColor const sepiaBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                QString const bodyFam = overlay1 ? overlay1->property("bodyFamily").toString() : QString();
                qreal const colW = overlay1 ? overlay1->property("colW").toReal() : 0.0;
                qreal const expectedColW = overlay1 ? std::min<qreal>(800.0, overlay1->width() - 80.0) : 0.0;

                QString savedCfgText;
                {
                    QFile f(config->configFilePath());
                    if (f.open(QIODevice::ReadOnly))
                        savedCfgText = QString::fromUtf8(f.readAll());
                }
                Ravel::RavelConfig reparsedCfg(false);
                bool const reparseOk = reparsedCfg.loadFromTomlStrings(savedCfgText);
                bool const savedFieldsOk = savedCfgText.contains(QStringLiteral("[reader]"))
                    && savedCfgText.contains(QStringLiteral("theme = \"sepia\""))
                    && savedCfgText.contains(QStringLiteral("font_size = 20"))
                    && savedCfgText.contains(QStringLiteral("max_width = 800"))
                    && reparseOk;

                auto* swatchLight = findVisual(overlay1, QStringLiteral("readerThemeSwatch_light"));
                auto* swatchDark = findVisual(overlay1, QStringLiteral("readerThemeSwatch_dark"));
                auto* swatchMatch = findVisual(overlay1, QStringLiteral("readerThemeSwatch_match"));
                clickVisualCenter(swatchLight);
                QColor const lightBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                clickVisualCenter(swatchDark);
                QColor const darkBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                clickVisualCenter(swatchMatch);
                config->setThemeMode(QStringLiteral("dark"));
                waitMs(20);
                QColor const matchDarkBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();
                config->setThemeMode(QStringLiteral("light"));
                waitMs(20);
                QColor const matchLightBg = overlay1 ? overlay1->property("surfaceBgColor").value<QColor>() : QColor();

                bool const step7Ok = sepiaBg == QColor(QStringLiteral("#F4ECD8"))
                    && !bodyFam.isEmpty()
                    && config->readerFontSize() == 20
                    && qAbs(colW - expectedColW) < 2.0
                    && savedFieldsOk
                    && lightBg == QColor(QStringLiteral("#FFFFFF"))
                    && darkBg == QColor(QStringLiteral("#111318"))
                    && matchDarkBg == QColor(QStringLiteral("#111318"))
                    && matchLightBg == QColor(QStringLiteral("#FFFFFF"));
                reportStep(QStringLiteral("7.appearance-and-config-persistence"), step7Ok,
                    QStringLiteral("sepia=%1 fam='%2' fs=%3 colW=%4/%5 saved=%6 light=%7 dark=%8 mDark=%9 mLight=%10")
                        .arg(sepiaBg.name(), bodyFam).arg(config->readerFontSize()).arg(colW).arg(expectedColW)
                        .arg(savedFieldsOk).arg(lightBg.name(), darkBg.name(), matchDarkBg.name(), matchLightBg.name()));

                // Step 8: Ctrl+= while reader is on -> readerFontSize +1, page zoomLevel unchanged
                double const zoomBefore = tabMgr->activeZoomLevel();
                int const fsBefore = config->readerFontSize();
                sendKey(Qt::Key_Equal, Qt::ControlModifier, QStringLiteral("="));
                waitMs(40);
                bool const step8Ok = (config->readerFontSize() == fsBefore + 1)
                    && qAbs(tabMgr->activeZoomLevel() - zoomBefore) < 0.001;
                reportStep(QStringLiteral("8.ctrl-plus-font-size"), step8Ok,
                    QStringLiteral("fs=%1->%2 zoom=%3->%4").arg(fsBefore).arg(config->readerFontSize())
                        .arg(zoomBefore).arg(tabMgr->activeZoomLevel()));

                // Step 9: Per-tab scoping (scroll tab 1, open tab 2 -> off, switch back -> still on at same contentY)
                auto* list1 = findVisual(overlay1, QStringLiteral("readerListView_%1").arg(tab1));
                if (list1)
                    list1->setProperty("contentY", 360.0);
                waitMs(30);
                qreal const savedReaderY = list1 ? list1->property("contentY").toReal() : -1.0;

                int const tab2 = tabMgr->createTab(article2Url, true);
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(tab2);
                    return v && v->hasLivePageView() && v->url() == article2Url && !v->isLoading();
                }, 12000);
                bool const tab2Off = waitUntil([&]() {
                    return tabMgr->activeReaderState() == QStringLiteral("off")
                        && (!badge || !badge->isVisible() || badge->opacity() < 0.05);
                }, 600);

                tabMgr->activateTab(tab1);
                waitMs(60);
                qreal const restoredReaderY = list1 ? list1->property("contentY").toReal() : -2.0;
                bool const step9Ok = tab2Off
                    && tabMgr->activeReaderOn()
                    && overlay1 && overlay1->isVisible()
                    && savedReaderY > 100.0
                    && qAbs(restoredReaderY - savedReaderY) < 2.0;
                reportStep(QStringLiteral("9.per-tab-scoping"), step9Ok,
                    QStringLiteral("tab2Off=%1 tab1On=%2 y=%3->%4")
                        .arg(tab2Off).arg(tabMgr->activeReaderOn()).arg(savedReaderY).arg(restoredReaderY));

                // Step 10: Exit with Esc -> zero reload, scrollY=1800, __ravelProbe=42, focus back on webView
                int const histBeforeExit = Ravel::HistoryStore::instance()->count();
                if (overlay1)
                    overlay1->forceActiveFocus();
                QCoreApplication::processEvents();
                sendKey(Qt::Key_Escape, Qt::NoModifier);
                bool const exitedOff = waitUntil([&]() {
                    return tabMgr->activeReaderState() == QStringLiteral("off")
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab1)) == nullptr;
                }, 1500);
                waitMs(60);
                QString const postExitJson = evalJsSync(tab1View,
                    QStringLiteral("(() => JSON.stringify({ y: Math.round(window.scrollY), p: window.__ravelProbe }))()"));
                QJsonObject const postExitObj = QJsonDocument::fromJson(postExitJson.toUtf8()).object();
                int const postScrollY = postExitObj.value(QStringLiteral("y")).toInt(-1);
                int const postProbe = postExitObj.value(QStringLiteral("p")).toInt(-1);
                bool const zeroReloadOk = tab1LoadFinishedCount == baseLoadFinCount
                    && tab1View && tab1View->navigationGeneration() == baseNavGen
                    && tab1View->canGoBack() == baseCanGoBack
                    && Ravel::HistoryStore::instance()->count() == histBeforeExit;
                bool const webFocusedAfterExit = tab1View && tab1View->hasActiveFocus();
                reportStep(QStringLiteral("10.exit-esc-zero-reload"),
                    exitedOff && zeroReloadOk && postScrollY >= 1750 && postProbe == 42 && webFocusedAfterExit,
                    QStringLiteral("off=%1 zeroReload=%2 scrollY=%3 probe=%4 webFocus=%5")
                        .arg(exitedOff).arg(zeroReloadOk).arg(postScrollY).arg(postProbe).arg(webFocusedAfterExit));

                // Step 11: Re-enter with Ctrl+Alt+R, then JS location.href='/reader-article-2' -> readerExited("navigation") + refocus webview
                sendKey(Qt::Key_R, Qt::ControlModifier | Qt::AltModifier);
                bool const reEnteredViaKey = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 2500);
                waitMs(60);
                auto* tab1OverlayForNav = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab1));
                if (tab1OverlayForNav)
                    tab1OverlayForNav->forceActiveFocus();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                lastExitCause.clear();
                if (tab1View)
                    tab1View->runJavaScript(QStringLiteral("window.location.href = '/reader-article-2';"));
                bool const navExited = waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && lastExitCause == QStringLiteral("navigation")
                        && tab1View && tab1View->url() == article2Url && !tab1View->isLoading();
                }, 8000);
                bool const navRefocusedWeb = (quickWin->activeFocusItem() == tab1View);
                reportStep(QStringLiteral("11.shortcut-and-navigation-exit"),
                    reEnteredViaKey && navExited && navRefocusedWeb,
                    QStringLiteral("reEntered=%1 navExited=%2 cause='%3' webFocus=%4")
                        .arg(reEnteredViaKey).arg(navExited).arg(lastExitCause).arg(navRefocusedWeb));

                // Step 12: Fragment keeps reader on; history.pushState exits
                tabMgr->toggleReaderMode(tab1);
                bool const onForFrag = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 2500);
                if (tab1View)
                    tab1View->runJavaScript(QStringLiteral("window.location.hash = '#s2';"));
                waitMs(250);
                bool const keptOnHash = tabMgr->activeReaderOn();
                lastExitCause.clear();
                if (tab1View)
                    tab1View->runJavaScript(QStringLiteral("window.history.pushState({}, '', '/other-pushstate');"));
                bool const exitedOnPushState = waitUntil([&]() {
                    return !tabMgr->activeReaderOn() && lastExitCause == QStringLiteral("navigation");
                }, 2000);
                reportStep(QStringLiteral("12.fragment-vs-pushstate"),
                    onForFrag && keptOnHash && exitedOnPushState,
                    QStringLiteral("on=%1 keptHash=%2 pushStateExit=%3").arg(onForFrag).arg(keptOnHash).arg(exitedOnPushState));

                // Step 13: Non-article (/reader-app) -> returns to off, readerUnavailable("not-article"), toast & Site Controls subtitle
                tabMgr->navigateActive(appUrl);
                waitUntil([&]() {
                    return tab1View && tab1View->url() == appUrl && !tab1View->isLoading();
                }, 8000);
                waitMs(80);
                lastUnavailReason.clear();
                int const unavailBefore = unavailCount;
                tabMgr->toggleReaderMode(tab1);
                bool const gotNotArticle = waitUntil([&]() {
                    return unavailCount > unavailBefore && tabMgr->activeReaderState() == QStringLiteral("off");
                }, 2500);
                waitMs(40);
                QString const toastMsg = actionToast->property("message").toString();
                QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, false));
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                QString const notArtRowSub = readerRow ? readerRow->property("subtitle").toString() : QString();
                QMetaObject::invokeMethod(siteControls, "close");
                waitMs(40);
                reportStep(QStringLiteral("13.non-article-fallback"),
                    gotNotArticle
                        && lastUnavailReason == QStringLiteral("not-article")
                        && toastMsg == QStringLiteral("Reader Mode isn't available for this page")
                        && notArtRowSub == QStringLiteral("This page doesn't look like an article"),
                    QStringLiteral("reason='%1' toast='%2' sub='%3'").arg(lastUnavailReason, toastMsg, notArtRowSub));

                // Step 14: Internal page (openSettings) -> reader row hidden, toggleReaderModeActive() -> false, no toast
                int const unavailBeforeSettings = unavailCount;
                tabMgr->openSettings();
                waitUntil([&]() { return tabMgr->activeInternalPage() == QStringLiteral("settings"); }, 1500);
                waitMs(60);
                QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, false));
                waitUntil([&]() { return siteControls->property("opened").toBool(); }, 1000);
                bool const readerRowHiddenOnSettings = !readerRow || !readerRow->isVisible();
                QMetaObject::invokeMethod(siteControls, "close");
                waitMs(40);
                bool const toggleOnSettings = tabMgr->toggleReaderModeActive();
                bool const noToastOnSettings = (unavailCount == unavailBeforeSettings);
                reportStep(QStringLiteral("14.internal-page-guard"),
                    readerRowHiddenOnSettings && !toggleOnSettings && noToastOnSettings,
                    QStringLiteral("rowHidden=%1 toggle=%2 noToast=%3")
                        .arg(readerRowHiddenOnSettings).arg(toggleOnSettings).arg(noToastOnSettings));

                // Step 15: Performance (/reader-huge, 3,000 paragraphs)
                int const hugeTab = tabMgr->createTab(hugeUrl, true);
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(hugeTab);
                    return v && v->hasLivePageView() && v->url() == hugeUrl && !v->isLoading();
                }, 15000);
                waitMs(80);
                QElapsedTimer hugeTimer;
                hugeTimer.start();
                tabMgr->toggleReaderMode(hugeTab);
                bool const hugeOn = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 1500);
                qint64 const hugeTotalMs = hugeTimer.elapsed();
                qint64 const hugeParseMs = tabMgr->lastReaderParseMs();
                if (hugeParseMs > 50)
                    std::cerr << "WARN: verify-reader huge C++ parse took " << hugeParseMs << " ms (budget <= 50 ms)\n";
                for (int i = 0; i < 5; ++i) {
                    config->stepReaderFontSize(1);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                }
                waitMs(40);
                auto* hugeOverlay = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(hugeTab));
                auto* hugeList = findVisual(hugeOverlay, QStringLiteral("readerListView_%1").arg(hugeTab));
                auto* hugeContent = hugeList ? qobject_cast<QQuickItem*>(hugeList->property("contentItem").value<QObject*>()) : nullptr;
                int const delegateCount = hugeContent ? static_cast<int>(hugeContent->childItems().size()) : 9999;
                reportStep(QStringLiteral("15.performance-huge"),
                    hugeOn && delegateCount < 120,
                    QStringLiteral("on=%1 totalMs=%2 parseMs=%3 delegates=%4")
                        .arg(hugeOn).arg(hugeTotalMs).arg(hugeParseMs).arg(delegateCount));

                // Step 16: Palette action ("action:reader-mode")
                tabMgr->activateTab(tab2);
                waitMs(50);
                QVariantMap const palOn = Ravel::PaletteProvider::instance()->execute(QStringLiteral("action:reader-mode"));
                bool const palEntered = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 2500);
                QVariantMap const palOff = Ravel::PaletteProvider::instance()->execute(QStringLiteral("action:reader-mode"));
                bool const palExited = waitUntil([&]() { return tabMgr->activeReaderState() == QStringLiteral("off"); }, 1000);
                bool const step16Ok = palOn.value(QStringLiteral("ok")).toBool()
                    && palOn.value(QStringLiteral("message")).toString() == QStringLiteral("Reader Mode on")
                    && palEntered
                    && palOff.value(QStringLiteral("ok")).toBool()
                    && palOff.value(QStringLiteral("message")).toString() == QStringLiteral("Reader Mode off")
                    && palExited;
                reportStep(QStringLiteral("16.palette-action"), step16Ok,
                    QStringLiteral("on='%1' entered=%2 off='%3' exited=%4")
                        .arg(palOn.value(QStringLiteral("message")).toString()).arg(palEntered)
                        .arg(palOff.value(QStringLiteral("message")).toString()).arg(palExited));

                // Step 17: Wheel-at-bounds isolation (wheel UP at top & DOWN at bottom must NOT scroll live page underneath)
                tabMgr->activateTab(tab2);
                waitMs(60);
                auto* tab2View = tabMgr->webViewForTab(tab2);
                evalJsSync(tab2View, QStringLiteral(
                    "(() => { document.body.style.minHeight = '4000px'; window.scrollTo(0, 600); return String(Math.round(window.scrollY)); })()"));
                waitMs(80);
                int const wheelBaseScrollY = evalJsSync(tab2View, QStringLiteral("String(Math.round(window.scrollY))")).toInt();
                tabMgr->enterReaderMode(tab2);
                bool const wheelReaderOn = waitUntil([&]() {
                    auto* ov = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                    return tabMgr->activeReaderOn() && ov && ov->opacity() >= 0.99;
                }, 3000);
                auto* tab2Overlay = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                auto* tab2List = findVisual(tab2Overlay, QStringLiteral("readerListView_%1").arg(tab2));
                auto sendWheelCenter = [&](QQuickItem* target, int angleY) {
                    if (!target)
                        return;
                    QPointF const pt = target->mapToScene(QPointF(target->width() * 0.5, target->height() * 0.5));
                    QPointF const gpt = quickWin->mapToGlobal(pt);
                    QWheelEvent we(pt, gpt, QPoint(0, 0), QPoint(0, angleY),
                        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                    QCoreApplication::sendEvent(quickWin, &we);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                };
                if (tab2List) {
                    double const origY = tab2List->property("originY").toDouble();
                    tab2List->setProperty("contentY", origY);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    for (int i = 0; i < 5; ++i)
                        sendWheelCenter(tab2Overlay, 240);
                    double const contentH = tab2List->property("contentHeight").toDouble();
                    double const listH = tab2List->height();
                    double const maxY = std::max(origY, origY + contentH - listH);
                    tab2List->setProperty("contentY", maxY);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    for (int i = 0; i < 5; ++i)
                        sendWheelCenter(tab2Overlay, -240);
                }
                waitMs(120);
                int const wheelDuringScrollY = evalJsSync(tab2View, QStringLiteral("String(Math.round(window.scrollY))")).toInt();
                tabMgr->exitReaderMode(tab2);
                bool const wheelExited = waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2)) == nullptr;
                }, 1500);
                waitMs(60);
                int const wheelAfterScrollY = evalJsSync(tab2View, QStringLiteral("String(Math.round(window.scrollY))")).toInt();
                bool const step17WheelOk = wheelReaderOn && wheelExited
                    && wheelBaseScrollY >= 580 && wheelBaseScrollY <= 620
                    && wheelDuringScrollY == wheelBaseScrollY
                    && wheelAfterScrollY == wheelBaseScrollY;
                reportStep(QStringLiteral("17.wheel-at-bounds-isolation"), step17WheelOk,
                    QStringLiteral("on=%1 base=%2 during=%3 after=%4 exited=%5")
                        .arg(wheelReaderOn).arg(wheelBaseScrollY).arg(wheelDuringScrollY).arg(wheelAfterScrollY).arg(wheelExited));

                // Step 18: Rapid exit + re-enter during 140ms fade-out (0ms and 60ms) never leaves invisible/stale overlay
                config->setMotionMode(QStringLiteral("full"));
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                tabMgr->enterReaderMode(tab2);
                bool const rapidStartOn = waitUntil([&]() {
                    auto* ov = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                    return tabMgr->activeReaderOn() && ov && ov->opacity() >= 0.99;
                }, 3000);
                // 18a: Immediate (0ms) exit -> re-enter
                tabMgr->exitReaderMode(tab2);
                tabMgr->enterReaderMode(tab2);
                bool const rapid0On = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 3000);
                waitMs(260);
                auto* ov0 = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                auto* list0 = findVisual(ov0, QStringLiteral("readerListView_%1").arg(tab2));
                bool const rapid0Ok = rapid0On && ov0 != nullptr
                    && ov0->opacity() >= 0.99
                    && !ov0->property("_exiting").toBool()
                    && tabMgr->readerArticleModel(tab2) != nullptr
                    && ov0->property("articleModel").value<QObject*>() == tabMgr->readerArticleModel(tab2)
                    && list0 != nullptr && list0->property("count").toInt() > 0;
                // 18b: Mid-fade (60ms) exit -> re-enter, verify healthy 700ms later
                tabMgr->exitReaderMode(tab2);
                waitMs(60);
                auto* ovMid = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                bool const midWasExiting = (ovMid != nullptr && ovMid->property("_exiting").toBool());
                tabMgr->enterReaderMode(tab2);
                bool const rapid60On = waitUntil([&]() { return tabMgr->activeReaderOn(); }, 3000);
                waitMs(700);
                auto* ov60 = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                auto* list60 = findVisual(ov60, QStringLiteral("readerListView_%1").arg(tab2));
                double const op60 = ov60 ? ov60->opacity() : -1.0;
                int const cnt60 = list60 ? list60->property("count").toInt() : -1;
                bool const rapid60Ok = rapid60On && ov60 != nullptr
                    && op60 >= 0.99
                    && !ov60->property("_exiting").toBool()
                    && tabMgr->readerArticleModel(tab2) != nullptr
                    && ov60->property("articleModel").value<QObject*>() == tabMgr->readerArticleModel(tab2)
                    && list60 != nullptr && cnt60 > 0;
                tabMgr->exitReaderMode(tab2);
                waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2)) == nullptr;
                }, 1500);
                reportStep(QStringLiteral("18.rapid-reentry-fade-race"),
                    rapidStartOn && rapid0Ok && midWasExiting && rapid60Ok,
                    QStringLiteral("start=%1 r0=%2 midExit=%3 r60=%4 op60=%5 cnt60=%6")
                        .arg(rapidStartOn).arg(rapid0Ok).arg(midWasExiting).arg(rapid60Ok)
                        .arg(op60).arg(cnt60));

                // Step 19: Corner anti-aliasing fringe regression check (bright #ffffff page under Dark Reader Mode)
                config->setThemeMode(QStringLiteral("dark"));
                config->setReaderTheme(QStringLiteral("dark"));
                config->setWindowRadius(12);
                tabMgr->activateTab(tab2);
                evalJsSync(tab2View, QStringLiteral(
                    "(() => { document.documentElement.style.background = '#ffffff'; document.body.style.background = '#ffffff'; document.body.style.margin = '0'; window.scrollTo(0, 0); return 'ok'; })()"));
                auto colorLum = [](QColor const& c) -> double {
                    return 0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue();
                };
                auto sampleScenePx = [&](QImage const& img, double sx, double sy) -> QColor {
                    double const dpr = img.devicePixelRatio() > 0.0 ? img.devicePixelRatio() : 1.0;
                    int const px = std::clamp(static_cast<int>(std::lround(sx * dpr)), 0, std::max(0, img.width() - 1));
                    int const py = std::clamp(static_cast<int>(std::lround(sy * dpr)), 0, std::max(0, img.height() - 1));
                    return img.pixelColor(px, py);
                };
                QPointF const canvasOrigin = webCanvas->mapToScene(QPointF(0.0, 0.0));
                double const canvasW = webCanvas->width();
                double const canvasH = webCanvas->height();
                double preWhiteLum = 0.0;
                bool const prePageWhite = waitUntil([&]() {
                    QImage const preGrab = quickWin->grabWindow();
                    if (preGrab.isNull())
                        return false;
                    preWhiteLum = colorLum(sampleScenePx(preGrab, canvasOrigin.x() + 40.0, canvasOrigin.y() + 24.0));
                    return preWhiteLum >= 240.0;
                }, 3000);
                tabMgr->enterReaderMode(tab2);
                bool const darkReaderSettled = waitUntil([&]() {
                    auto* ov = findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2));
                    return tabMgr->activeReaderOn() && ov && ov->property("settledOpaque").toBool() && ov->opacity() >= 0.999;
                }, 3000);
                waitMs(60);
                QQuickItem* tab2Loader = tab2View ? tab2View->parentItem() : nullptr;
                bool const loaderHiddenAtRest = tab2Loader && tab2Loader->opacity() < 0.001;
                bool const webViewStayedVisible = tab2View && tab2View->isVisible();
                QImage const darkReaderGrab = quickWin->grabWindow();
                double const dpr = darkReaderGrab.devicePixelRatio() > 0.0 ? darkReaderGrab.devicePixelRatio() : 1.0;
                double outerBackdropLum = 0.0;
                double readerInteriorLum = 0.0;
                double maxCornerLum = 0.0;
                int maxCornerChannel = 0;
                int fringePixelCount = 0;
                if (!darkReaderGrab.isNull()) {
                    outerBackdropLum = std::max(
                        colorLum(sampleScenePx(darkReaderGrab, std::max(0.0, canvasOrigin.x() - 4.0), canvasOrigin.y() + 6.0)),
                        colorLum(sampleScenePx(darkReaderGrab, canvasOrigin.x(), canvasOrigin.y())));
                    readerInteriorLum = colorLum(sampleScenePx(darkReaderGrab, canvasOrigin.x() + 24.0, canvasOrigin.y() + 24.0));
                    double const allowedMaxLum = std::max(outerBackdropLum, readerInteriorLum) + 32.0;
                    auto scanCorner = [&](double startX, double startY, double endX, double endY) {
                        int const x0 = std::clamp(static_cast<int>(std::floor(startX * dpr)), 0, darkReaderGrab.width() - 1);
                        int const x1 = std::clamp(static_cast<int>(std::ceil(endX * dpr)), 0, darkReaderGrab.width() - 1);
                        int const y0 = std::clamp(static_cast<int>(std::floor(startY * dpr)), 0, darkReaderGrab.height() - 1);
                        int const y1 = std::clamp(static_cast<int>(std::ceil(endY * dpr)), 0, darkReaderGrab.height() - 1);
                        for (int py = y0; py <= y1; ++py) {
                            for (int px = x0; px <= x1; ++px) {
                                QColor const c = darkReaderGrab.pixelColor(px, py);
                                double const lum = colorLum(c);
                                int const hi = std::max({ c.red(), c.green(), c.blue() });
                                maxCornerLum = std::max(maxCornerLum, lum);
                                maxCornerChannel = std::max(maxCornerChannel, hi);
                                if (lum > allowedMaxLum || hi > 95)
                                    ++fringePixelCount;
                            }
                        }
                    };
                    // Scan 16x16 logical corner boxes across all 4 rounded corners
                    scanCorner(canvasOrigin.x(), canvasOrigin.y(), canvasOrigin.x() + 16.0, canvasOrigin.y() + 16.0);
                    scanCorner(canvasOrigin.x() + canvasW - 16.0, canvasOrigin.y(), canvasOrigin.x() + canvasW - 1.0, canvasOrigin.y() + 16.0);
                    scanCorner(canvasOrigin.x(), canvasOrigin.y() + canvasH - 16.0, canvasOrigin.x() + 16.0, canvasOrigin.y() + canvasH - 1.0);
                    scanCorner(canvasOrigin.x() + canvasW - 16.0, canvasOrigin.y() + canvasH - 16.0, canvasOrigin.x() + canvasW - 1.0, canvasOrigin.y() + canvasH - 1.0);
                }
                // Immediately upon starting exit fade, webViewLoader opacity must snap back to 1.0
                tabMgr->exitReaderMode(tab2);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                bool const loaderRestoredOnExitStart = tab2Loader && tab2Loader->opacity() >= 0.999;
                bool const cornerExitDone = waitUntil([&]() {
                    return !tabMgr->activeReaderOn()
                        && findVisual(quickWin->contentItem(), QStringLiteral("readerOverlay_%1").arg(tab2)) == nullptr;
                }, 1500);
                bool const step19CornerOk = prePageWhite && darkReaderSettled
                    && loaderHiddenAtRest && webViewStayedVisible
                    && !darkReaderGrab.isNull() && fringePixelCount == 0
                    && loaderRestoredOnExitStart && cornerExitDone;
                reportStep(QStringLiteral("19.corner-fringe-zero-bleed"), step19CornerOk,
                    QStringLiteral("preWhiteLum=%1 settled=%2 loaderOp0=%3 webVis=%4 outerLum=%5 bgLum=%6 maxCornerLum=%7 maxCh=%8 fringePx=%9 restoredOnExit=%10")
                        .arg(preWhiteLum, 0, 'f', 1).arg(darkReaderSettled).arg(loaderHiddenAtRest).arg(webViewStayedVisible)
                        .arg(outerBackdropLum, 0, 'f', 1).arg(readerInteriorLum, 0, 'f', 1)
                        .arg(maxCornerLum, 0, 'f', 1).arg(maxCornerChannel).arg(fringePixelCount).arg(loaderRestoredOnExitStart));

                // Step 20: Warnings & sandbox hygiene
                int const totalWarnings = static_cast<int>(qmlWarnings.size() + readerQtWarnings.size());
                if (!readerQtWarnings.isEmpty()) {
                    for (QString const& w : readerQtWarnings)
                        std::cerr << "verify-reader tracked warning: " << w.toStdString() << '\n';
                }
                bool const step20Ok = (totalWarnings == 0)
                    && config->configFilePath().startsWith(verifyConfigSandboxDir->path());
                reportStep(QStringLiteral("20.warnings-and-hygiene"), step20Ok,
                    QStringLiteral("qmlWarnings=%1 qtWarnings=%2 cfg='%3'")
                        .arg(qmlWarnings.size()).arg(readerQtWarnings.size()).arg(config->configFilePath()));

                for (auto const& c : localConns)
                    QObject::disconnect(c);
                qInstallMessageHandler(prevReaderMsgHandler);
                capturedReaderQtWarnings = nullptr;

                if (readerFailures > 0) {
                    std::cerr << "ravel-shell: verify-reader FAILED (" << readerFailures << " check(s) failed, warnings=" << totalWarnings << ")\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-reader OK (20/20 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        // End-to-end RAV-47 offscreen Space Organizer & cross-Space move gate (`--verify-space-organizer`):
        if (verifySpaceOrganizer && !engine.rootObjects().isEmpty()) {
            QTimer::singleShot(150, &app, [&, rootWindow = engine.rootObjects().first()]() {
                int soFailures = 0;
                static int soQtWarnings = 0;
                static int soBindingLoops = 0;
                soQtWarnings = 0;
                soBindingLoops = 0;
                static QtMessageHandler prevSoHandler = nullptr;
                prevSoHandler = qInstallMessageHandler([](QtMsgType type, QMessageLogContext const& ctx, QString const& msg) {
                    if (msg.contains(QStringLiteral("Binding loop detected")))
                        ++soBindingLoops;
                    if (msg.contains(QStringLiteral("Binding loop detected"))
                        || msg.contains(QStringLiteral("TypeError"))
                        || msg.contains(QStringLiteral("ReferenceError"))
                        || (type == QtWarningMsg && msg.contains(QStringLiteral(".qml")))) {
                        ++soQtWarnings;
                    }
                    if (prevSoHandler)
                        prevSoHandler(type, ctx, msg);
                });

                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    std::cout << "ravel-shell: verify-space-organizer [" << name.toStdString() << "] "
                              << (ok ? "PASS" : "FAIL")
                              << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                              << std::flush;
                    if (!ok)
                        ++soFailures;
                };
                auto waitMs = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                        QThread::msleep(8);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                };
                auto waitUntil = [&](auto&& pred, int timeoutMs) -> bool {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < timeoutMs) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                        if (pred())
                            return true;
                        QThread::msleep(10);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    return pred();
                };

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* sidebar = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebar"));
                auto* sidebarList = rootWindow->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
                auto* spaceSwitcher = rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceSwitcher"));
                auto* actionToast = rootWindow->findChild<QQuickItem*>(QStringLiteral("actionToastBanner"));
                auto* confirmCard = rootWindow->findChild<QObject*>(QStringLiteral("spaceMoveConfirmCard"));
                auto* tabContextMenu = sidebarList ? sidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu")) : nullptr;

                if (!quickWin || !tabMgr || !sidebar || !sidebarList || !spaceSwitcher || !actionToast || !confirmCard || !tabContextMenu) {
                    qInstallMessageHandler(prevSoHandler);
                    std::cerr << "ravel-shell: verify-space-organizer FAILED: missing core shell components\n";
                    QCoreApplication::exit(1);
                    return;
                }

                if (!verifyPeekHttpServer.start()) {
                    qInstallMessageHandler(prevSoHandler);
                    std::cerr << "ravel-shell: verify-space-organizer FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }

                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
                tabMgr->setSessionPathForTesting(verifySandboxSessionPath);
                tabMgr->setAutoSaveEnabled(false);

                auto dotCenterGlobal = [&](QString const& wsId) -> QPointF {
                    QVariant itemVar;
                    QMetaObject::invokeMethod(spaceSwitcher, "dotItemFor", Q_RETURN_ARG(QVariant, itemVar), Q_ARG(QVariant, wsId));
                    auto* dotItem = qobject_cast<QQuickItem*>(itemVar.value<QObject*>());
                    if (!dotItem)
                        return QPointF(-100, -100);
                    return dotItem->mapToGlobal(QPointF(dotItem->width() * 0.5, dotItem->height() * 0.5));
                };

                auto readCookiesViaJs = [&](int tid) -> QString {
                    auto* v = tabMgr->webViewForTab(tid);
                    if (!v)
                        return {};
                    bool done = false;
                    QString out;
                    v->evaluateJavaScript(QStringLiteral("document.cookie || ''"), [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 5000);
                    return out;
                };

                auto waitTabLoadedUrl = [&](int tid, QString const& needle) -> bool {
                    return waitUntil([&]() {
                        auto const* e = tabMgr->tabById(tid);
                        return e && e->isLoaded && !e->isLoading && e->url.contains(needle);
                    }, 10000);
                };

                // Check A: With 1 Space, tab context menu has no move-space item; dots report no drop target.
                QString const personalWs = QStringLiteral("default");
                int const pTabA = tabMgr->createTab(QStringLiteral("https://personal-a.example.com"), true);
                waitMs(60);
                QMetaObject::invokeMethod(sidebarList, "openTabContextMenu",
                    Q_ARG(QVariant, pTabA), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, 10.0), Q_ARG(QVariant, 10.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                QCoreApplication::processEvents();
                QVariantList const menuItems1 = tabContextMenu->property("menuItems").toList();
                bool hasMoveInSingleSpace = false;
                for (QVariant const& itemVar : menuItems1) {
                    if (itemVar.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("move-space"))
                        hasMoveInSingleSpace = true;
                }
                QMetaObject::invokeMethod(tabContextMenu, "close");
                QPointF const personalDotCenter = dotCenterGlobal(personalWs);
                QVariant hitSingle;
                QMetaObject::invokeMethod(spaceSwitcher, "hitTestDot", Q_RETURN_ARG(QVariant, hitSingle),
                    Q_ARG(QVariant, personalDotCenter.x()), Q_ARG(QVariant, personalDotCenter.y()));
                bool const checkA = !hasMoveInSingleSpace && hitSingle.toMap().value(QStringLiteral("workspaceId")).toString().isEmpty();
                reportStep(QStringLiteral("A.single-space-hides-move"), checkA,
                    QStringLiteral("hasMove=%1 hitWs='%2'")
                        .arg(hasMoveInSingleSpace)
                        .arg(hitSingle.toMap().value(QStringLiteral("workspaceId")).toString()));

                // Check B: 3 Spaces (Personal, Work, Research=sandboxed) + Automation Space.
                QString const workWs = tabMgr->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
                QString const researchWs = tabMgr->createWorkspace(QStringLiteral("Research"), QString(), QColor(QStringLiteral("#F7768E")));
                config->setSpaceLoginsMode(researchWs, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QString const autoWs = tabMgr->ensureAutomationSpace();
                waitMs(80);
                QVariantList const destsB = tabMgr->moveDestinationsFor(QStringLiteral("tab"), QString::number(pTabA));
                bool sawWorkB = false, sawResearchSbB = false, sawPersonalOrAutoB = false;
                for (QVariant const& dv : destsB) {
                    QVariantMap const dm = dv.toMap();
                    QString const wid = dm.value(QStringLiteral("workspaceId")).toString();
                    if (wid == workWs && !dm.value(QStringLiteral("isSandboxed")).toBool())
                        sawWorkB = true;
                    else if (wid == researchWs && dm.value(QStringLiteral("isSandboxed")).toBool())
                        sawResearchSbB = true;
                    else if (wid == personalWs || wid == autoWs)
                        sawPersonalOrAutoB = true;
                }
                bool const checkB = (destsB.size() == 2) && sawWorkB && sawResearchSbB && !sawPersonalOrAutoB;
                reportStep(QStringLiteral("B.move-destinations-filter"), checkB,
                    QStringLiteral("count=%1 work=%2 researchSb=%3 bad=%4").arg(destsB.size()).arg(sawWorkB).arg(sawResearchSbB).arg(sawPersonalOrAutoB));

                // Check C: Menu move Personal->Work via requestMove; toast visible with Undo; Undo restores row index.
                int const pTabC = tabMgr->createTab(QStringLiteral("https://personal-c.example.com"), false);
                waitMs(40);
                int const rowBeforeC = tabMgr->indexOfTab(pTabC);
                QMetaObject::invokeMethod(sidebarList, "requestMove",
                    Q_ARG(QVariant, QStringLiteral("tab")),
                    Q_ARG(QVariant, QString::number(pTabC)),
                    Q_ARG(QVariant, workWs),
                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))),
                    Q_ARG(QVariant, QVariantMap {}));
                waitMs(60);
                bool const movedC = tabMgr->tabById(pTabC)->workspaceId == workWs;
                bool const toastVisibleC = actionToast->property("showing").toBool()
                    && actionToast->property("primaryActionLabel").toString() == QStringLiteral("Undo");
                QMetaObject::invokeMethod(actionToast, "primaryActionClicked");
                waitMs(40);
                bool const undoneC = tabMgr->tabById(pTabC)->workspaceId == personalWs
                    && tabMgr->indexOfTab(pTabC) == rowBeforeC;
                reportStep(QStringLiteral("C.menu-move-toast-undo"), movedC && toastVisibleC && undoneC,
                    QStringLiteral("moved=%1 toast=%2 undone=%3").arg(movedC).arg(toastVisibleC).arg(undoneC));

                // Check D: Dot drag onto Work dot -> accept, activeWorkspace stays Personal after 600ms hover (no spring-load), drop moves tab without switching.
                QPointF const workDotCenter = dotCenterGlobal(workWs);
                QMetaObject::invokeMethod(sidebar, "beginDrag",
                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, pTabC),
                    Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, QStringLiteral("Personal C")), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                waitMs(620);
                bool const dotAcceptD = spaceSwitcher->property("dropTargetWorkspaceId").toString() == workWs
                    && spaceSwitcher->property("dropState").toString() == QStringLiteral("accept")
                    && tabMgr->activeWorkspaceId() == personalWs;
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                waitMs(60);
                bool const dotDroppedD = tabMgr->tabById(pTabC)->workspaceId == workWs
                    && tabMgr->activeWorkspaceId() == personalWs;
                reportStep(QStringLiteral("D.dot-drag-accept-no-springload"), dotAcceptD && dotDroppedD,
                    QStringLiteral("accept600ms=%1 dropped=%2 activeWs='%3'").arg(dotAcceptD).arg(dotDroppedD).arg(tabMgr->activeWorkspaceId()));

                // Check E: Drag over active Space's dot -> no target; dropping is a no-op.
                int const pTabE = tabMgr->createTab(QStringLiteral("https://personal-e.example.com"), false);
                waitMs(40);
                QPointF const activeDotCenter = dotCenterGlobal(personalWs);
                QMetaObject::invokeMethod(sidebar, "beginDrag",
                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, pTabE),
                    Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, QStringLiteral("Personal E")), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, activeDotCenter.x()), Q_ARG(QVariant, activeDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                    Q_ARG(QVariant, activeDotCenter.x()), Q_ARG(QVariant, activeDotCenter.y()));
                bool const activeNoTarget = spaceSwitcher->property("dropTargetWorkspaceId").toString().isEmpty();
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, activeDotCenter.x()), Q_ARG(QVariant, activeDotCenter.y()));
                bool const stayedE = tabMgr->tabById(pTabE)->workspaceId == personalWs;
                reportStep(QStringLiteral("E.active-dot-noop"), activeNoTarget && stayedE,
                    QStringLiteral("noTarget=%1 stayed=%2").arg(activeNoTarget).arg(stayedE));

                // Check F: Folder header drag (grid, collapsed) onto Work dot -> folder + tabs in Work, grid & collapsed preserved.
                QString const gridFolder = tabMgr->createGroup(QStringLiteral("GridPack"), true, QColor(QStringLiteral("#7AA2F7")));
                tabMgr->setGroupViewMode(gridFolder, QStringLiteral("grid"));
                int const gf1 = tabMgr->createTabInGroup(gridFolder, QStringLiteral("https://gf1.example.com"), false);
                int const gf2 = tabMgr->createTabInGroup(gridFolder, QStringLiteral("https://gf2.example.com"), false);
                tabMgr->setGroupExpanded(gridFolder, false);
                waitMs(60);
                QMetaObject::invokeMethod(sidebar, "beginGroupDrag",
                    Q_ARG(QVariant, QStringLiteral("main")), Q_ARG(QVariant, gridFolder),
                    Q_ARG(QVariant, true), Q_ARG(QVariant, QStringLiteral("GridPack")),
                    Q_ARG(QVariant, QColor(QStringLiteral("#7AA2F7"))), Q_ARG(QVariant, 2),
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                waitMs(60);
                auto const* movedGrpF = tabMgr->groupById(gridFolder);
                bool const checkF = movedGrpF != nullptr
                    && movedGrpF->workspaceId == workWs
                    && movedGrpF->viewMode == QStringLiteral("grid")
                    && !movedGrpF->isExpanded
                    && tabMgr->tabById(gf1)->workspaceId == workWs
                    && tabMgr->tabById(gf2)->workspaceId == workWs;
                reportStep(QStringLiteral("F.folder-dot-drag-preserves-grid-collapsed"), checkF,
                    QStringLiteral("ws='%1' mode='%2' exp=%3")
                        .arg(movedGrpF ? movedGrpF->workspaceId : QString())
                        .arg(movedGrpF ? movedGrpF->viewMode : QString())
                        .arg(movedGrpF ? movedGrpF->isExpanded : true));

                // Check G: Sandbox boundary e2e (cookie isolation + zero auto-replay + reverse direction).
                int const cookieTab = tabMgr->createTab(baseUrl + QStringLiteral("/set-cookie?val=shared"), true);
                bool const setSharedOk = waitTabLoadedUrl(cookieTab, QStringLiteral("/set-cookie"));
                tabMgr->navigateActive(baseUrl + QStringLiteral("/echo-cookie"));
                bool const echoSharedOk = waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const sharedCookies = readCookiesViaJs(cookieTab);
                bool const hadSharedCookie = setSharedOk && echoSharedOk && sharedCookies.contains(QStringLiteral("ravel42=shared"));

                QPointF const researchDotCenter = dotCenterGlobal(researchWs);
                QMetaObject::invokeMethod(sidebar, "beginDrag",
                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, cookieTab),
                    Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, QStringLiteral("Echo Cookie")), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, researchDotCenter.x()), Q_ARG(QVariant, researchDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                    Q_ARG(QVariant, researchDotCenter.x()), Q_ARG(QVariant, researchDotCenter.y()));
                bool const dotConfirmState = spaceSwitcher->property("dropState").toString() == QStringLiteral("confirm");
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, researchDotCenter.x()), Q_ARG(QVariant, researchDotCenter.y()));
                waitMs(60);
                bool const cardOpenedNoMut = confirmCard->property("visible").toBool()
                    && tabMgr->tabById(cookieTab)->workspaceId == personalWs;

                QMetaObject::invokeMethod(confirmCard, "confirmMove");
                QCoreApplication::processEvents();
                auto* cookieView = tabMgr->webViewForTab(cookieTab);
                bool const unloadedImmediately = tabMgr->tabById(cookieTab)->workspaceId == researchWs
                    && !tabMgr->tabById(cookieTab)->isLoaded
                    && (!cookieView || !cookieView->hasLivePageView());
                quint64 const navGenAfterConfirm = cookieView ? cookieView->navigationGeneration() : 0;
                waitMs(1050);
                cookieView = tabMgr->webViewForTab(cookieTab);
                bool const unloadedNoReplay = unloadedImmediately
                    && !tabMgr->tabById(cookieTab)->isLoaded
                    && (!cookieView || (!cookieView->hasLivePageView() && cookieView->navigationGeneration() == navGenAfterConfirm));

                tabMgr->openTabInSpace(cookieTab);
                bool const wokeInResearch = waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const researchCookies = readCookiesViaJs(cookieTab);
                bool const noSharedLeak = wokeInResearch && !researchCookies.contains(QStringLiteral("ravel42=shared"));

                // Reverse direction: set sandbox cookie in Research -> move to Personal -> reopen -> no sandbox cookie.
                tabMgr->navigateActive(baseUrl + QStringLiteral("/set-cookie?val=sandbox"));
                waitTabLoadedUrl(cookieTab, QStringLiteral("val=sandbox"));
                tabMgr->navigateActive(baseUrl + QStringLiteral("/echo-cookie"));
                waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const sbSetCookies = readCookiesViaJs(cookieTab);
                bool const hadSandboxCookie = sbSetCookies.contains(QStringLiteral("ravel42=sandbox"));
                QVariantMap const revMove = tabMgr->moveTabToWorkspace(cookieTab, personalWs, { { QStringLiteral("confirmBoundary"), true } });
                waitMs(60);
                tabMgr->openTabInSpace(cookieTab);
                bool const wokeInPersonal = waitTabLoadedUrl(cookieTab, QStringLiteral("/echo-cookie"));
                QString const personalCookiesAfter = readCookiesViaJs(cookieTab);
                bool const noSandboxLeak = revMove.value(QStringLiteral("ok")).toBool()
                    && hadSandboxCookie && wokeInPersonal
                    && !personalCookiesAfter.contains(QStringLiteral("sandbox"));

                bool const checkG = hadSharedCookie && dotConfirmState && cardOpenedNoMut
                    && unloadedNoReplay && noSharedLeak && noSandboxLeak;
                reportStep(QStringLiteral("G.sandbox-boundary-e2e"), checkG,
                    QStringLiteral("hadShared=%1 dotConfirm=%2 cardNoMut=%3 noReplay=%4 noSharedLeak=%5 noSandboxLeak=%6")
                        .arg(hadSharedCookie).arg(dotConfirmState).arg(cardOpenedNoMut)
                        .arg(unloadedNoReplay).arg(noSharedLeak).arg(noSandboxLeak));

                // Check H: Assistant-active tab dropped on a dot is blocked, produces toast, does not move.
                config->setAutomationEnabled(true);
                int const agentTabH = tabMgr->createTab(QStringLiteral("https://agent-h.example.com"), false);
                tabMgr->setTabAgentActive(agentTabH, true);
                waitMs(40);
                QMetaObject::invokeMethod(sidebar, "beginDrag",
                    Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, agentTabH),
                    Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, QStringLiteral("Agent H")), Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                bool const blockedStateH = spaceSwitcher->property("dropState").toString() == QStringLiteral("blocked");
                QMetaObject::invokeMethod(sidebar, "finishDrag",
                    Q_ARG(QVariant, workDotCenter.x()), Q_ARG(QVariant, workDotCenter.y()));
                waitMs(40);
                bool const checkH = blockedStateH
                    && actionToast->property("showing").toBool()
                    && tabMgr->tabById(agentTabH)->workspaceId == personalWs;
                tabMgr->setTabAgentActive(agentTabH, false);
                config->setAutomationEnabled(false);
                reportStep(QStringLiteral("H.assistant-active-dot-blocked"), checkH,
                    QStringLiteral("blocked=%1 toast=%2 ws='%3'")
                        .arg(blockedStateH)
                        .arg(actionToast->property("showing").toBool())
                        .arg(tabMgr->tabById(agentTabH)->workspaceId));

                // ---- Commit 4 Checks I–T: Side-by-Side Space Organizer ----
                auto* chromeHost = rootWindow->findChild<QQuickItem*>(QStringLiteral("chromeHost"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                if (chromeHost)
                    quickWin->resize(1280, 800);
                waitMs(60);

                // Check I: Closed baseline (no spaceOrganizerColumn, baseline SidebarListModel count & canvas geometry)
                auto* colBeforeI = rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn"));
                int const baselineListModelCount = static_cast<int>(rootWindow->findChildren<Ravel::SidebarListModel*>().size());
                double const baseCanvasX = chromeHost ? chromeHost->property("canvasTargetX").toDouble() : -1.0;
                double const baseCanvasW = chromeHost ? chromeHost->property("canvasTargetWidth").toDouble() : -1.0;
                bool const checkI = chromeHost != nullptr && webCanvas != nullptr && colBeforeI == nullptr
                    && baselineListModelCount >= 1 && baseCanvasX > 0 && baseCanvasW > 0;
                reportStep(QStringLiteral("I.closed-baseline-zero-overhead"), checkI,
                    QStringLiteral("col=%1 models=%2 canvasX=%3 canvasW=%4")
                        .arg(colBeforeI != nullptr).arg(baselineListModelCount).arg(baseCanvasX).arg(baseCanvasW));

                // Check J: Palette action `organize-spaces` opens organizer; header shows default Space (Work), canvasTargetX grows by organizerWidth.
                QVariantMap const palExecJ = Ravel::PaletteProvider::instance()->execute(QStringLiteral("action:organize-spaces"));
                bool const settledOpenJ = waitUntil([&]() {
                    return chromeHost && chromeHost->property("organizerOpen").toBool()
                        && !chromeHost->property("organizerAnimating").toBool()
                        && !chromeHost->property("canvasAnimating").toBool();
                }, 1500);
                auto* orgCol = rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn"));
                auto* orgList = orgCol ? orgCol->findChild<QQuickItem*>(QStringLiteral("organizerSidebarList")) : nullptr;
                double const openCanvasX = chromeHost ? chromeHost->property("canvasTargetX").toDouble() : -1.0;
                bool const checkJ = palExecJ.value(QStringLiteral("ok")).toBool()
                    && settledOpenJ && orgCol != nullptr && orgList != nullptr
                    && orgCol->property("workspaceId").toString() == workWs
                    && orgCol->property("spaceName").toString() == QStringLiteral("Work")
                    && std::abs((openCanvasX - baseCanvasX) - 248.0) < 1.0;
                reportStep(QStringLiteral("J.palette-opens-organizer-geometry"), checkJ,
                    QStringLiteral("palOk=%1 settled=%2 ws='%3' dX=%4")
                        .arg(palExecJ.value(QStringLiteral("ok")).toBool()).arg(settledOpenJ)
                        .arg(orgCol ? orgCol->property("workspaceId").toString() : QString())
                        .arg(openCanvasX - baseCanvasX));

                // Check K: Organizer shows Work's rows including expanded grid folder with visible tiles.
                tabMgr->setGroupExpanded(gridFolder, true);
                waitMs(120);
                if (orgList) {
                    if (auto* orgLv = orgList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                        QMetaObject::invokeMethod(orgLv, "forceLayout");
                }
                waitMs(60);
                QQuickItem* orgGridItem = nullptr;
                if (orgList) {
                    QVariant gv;
                    QMetaObject::invokeMethod(orgList, "rowItemForTileGrid", Q_RETURN_ARG(QVariant, gv), Q_ARG(QVariant, gridFolder));
                    orgGridItem = qobject_cast<QQuickItem*>(gv.value<QObject*>());
                }
                int const orgGridCount = orgGridItem ? orgGridItem->property("count").toInt() : 0;
                QQuickItem* orgTile0 = nullptr;
                if (orgGridItem) {
                    QVariant tv;
                    QMetaObject::invokeMethod(orgGridItem, "tileItemForTab", Q_RETURN_ARG(QVariant, tv), Q_ARG(QVariant, gf1));
                    orgTile0 = qobject_cast<QQuickItem*>(tv.value<QObject*>());
                }
                bool const checkK = orgGridItem != nullptr && orgGridCount == 2 && orgTile0 != nullptr
                    && orgTile0->isVisible() && orgTile0->objectName() == QStringLiteral("folderTile_%1").arg(gf1);
                reportStep(QStringLiteral("K.organizer-grid-folder-visible-tiles"), checkK,
                    QStringLiteral("gridItem=%1 count=%2 tile0Vis=%3")
                        .arg(orgGridItem != nullptr).arg(orgGridCount).arg(orgTile0 && orgTile0->isVisible()));

                // Check L: Cross-sidebar drag main->organizer onto a row edge -> lands in Work at anchor;
                //          dropTargetRowKey set on organizerSidebarList and NOT on main sidebarList.
                int const mainDragL = tabMgr->createTab(QStringLiteral("https://drag-l.example.com"), false);
                waitMs(60);
                if (orgList) {
                    if (auto* orgLv = orgList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                        QMetaObject::invokeMethod(orgLv, "forceLayout");
                }
                waitMs(40);
                QQuickItem* workAnchorRowL = nullptr;
                if (orgList) {
                    QVariant rv;
                    QMetaObject::invokeMethod(orgList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, pTabC));
                    workAnchorRowL = qobject_cast<QQuickItem*>(rv.value<QObject*>());
                }
                bool checkL = false;
                QString orgDropKeyL, mainDropKeyL;
                if (workAnchorRowL && orgList) {
                    QPointF const edgeG = workAnchorRowL->mapToGlobal(QPointF(workAnchorRowL->width() * 0.5, workAnchorRowL->height() * 0.85));
                    QMetaObject::invokeMethod(sidebar, "beginDrag",
                        Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, mainDragL),
                        Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, QStringLiteral("Drag L")), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, edgeG.x()), Q_ARG(QVariant, edgeG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, edgeG.x()), Q_ARG(QVariant, edgeG.y()));
                    QCoreApplication::processEvents();
                    orgDropKeyL = orgList->property("dropTargetRowKey").toString();
                    mainDropKeyL = sidebarList->property("dropTargetRowKey").toString();
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, edgeG.x()), Q_ARG(QVariant, edgeG.y()));
                    waitMs(60);
                    checkL = !orgDropKeyL.isEmpty() && mainDropKeyL.isEmpty()
                        && tabMgr->tabById(mainDragL)->workspaceId == workWs
                        && tabMgr->indexOfTab(mainDragL) == tabMgr->indexOfTab(pTabC) + 1;
                }
                reportStep(QStringLiteral("L.cross-sidebar-drag-row-edge"), checkL,
                    QStringLiteral("orgKey='%1' mainKey='%2' ws='%3'")
                        .arg(orgDropKeyL, mainDropKeyL, tabMgr->tabById(mainDragL)->workspaceId));

                // Check M: Drag main->organizer into an expanded folder (halo dragTargetFolderId set on organizer list).
                int const mainDragM = tabMgr->createTab(QStringLiteral("https://drag-m.example.com"), false);
                waitMs(60);
                QQuickItem* orgFolderHdr = nullptr;
                if (orgList) {
                    QVariant fv;
                    QMetaObject::invokeMethod(orgList, "rowItemForGroup", Q_RETURN_ARG(QVariant, fv), Q_ARG(QVariant, gridFolder));
                    orgFolderHdr = qobject_cast<QQuickItem*>(fv.value<QObject*>());
                }
                bool checkM = false;
                QString haloFolderM;
                if (orgFolderHdr && orgList) {
                    QPointF const bodyG = orgFolderHdr->mapToGlobal(QPointF(orgFolderHdr->width() * 0.5, orgFolderHdr->height() * 0.65));
                    QMetaObject::invokeMethod(sidebar, "beginDrag",
                        Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, mainDragM),
                        Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, QStringLiteral("Drag M")), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, bodyG.x()), Q_ARG(QVariant, bodyG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, bodyG.x()), Q_ARG(QVariant, bodyG.y()));
                    QCoreApplication::processEvents();
                    haloFolderM = orgList->property("dragTargetFolderId").toString();
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, bodyG.x()), Q_ARG(QVariant, bodyG.y()));
                    waitMs(60);
                    checkM = (haloFolderM == gridFolder)
                        && tabMgr->tabById(mainDragM)->workspaceId == workWs
                        && tabMgr->tabById(mainDragM)->groupId == gridFolder;
                }
                reportStep(QStringLiteral("M.cross-sidebar-drag-into-folder"), checkM,
                    QStringLiteral("halo='%1' ws='%2' grp='%3'")
                        .arg(haloFolderM, tabMgr->tabById(mainDragM)->workspaceId, tabMgr->tabById(mainDragM)->groupId));

                // Check N: Folder drag organizer->main: folder moves back to Personal at anchor; grid & collapsed preserved.
                tabMgr->setGroupExpanded(gridFolder, false);
                waitMs(60);
                if (auto* mainLv = sidebarList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                    QMetaObject::invokeMethod(mainLv, "forceLayout");
                waitMs(40);
                QQuickItem* mainAnchorN = nullptr;
                {
                    QVariant mv;
                    QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, mv), Q_ARG(QVariant, pTabE));
                    mainAnchorN = qobject_cast<QQuickItem*>(mv.value<QObject*>());
                }
                bool checkN = false;
                if (mainAnchorN) {
                    QPointF const mainEdgeG = mainAnchorN->mapToGlobal(QPointF(mainAnchorN->width() * 0.5, mainAnchorN->height() * 0.85));
                    QMetaObject::invokeMethod(sidebar, "beginGroupDrag",
                        Q_ARG(QVariant, QStringLiteral("organizer")), Q_ARG(QVariant, gridFolder),
                        Q_ARG(QVariant, true), Q_ARG(QVariant, QStringLiteral("GridPack")),
                        Q_ARG(QVariant, QColor(QStringLiteral("#7AA2F7"))), Q_ARG(QVariant, 3),
                        Q_ARG(QVariant, mainEdgeG.x()), Q_ARG(QVariant, mainEdgeG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, mainEdgeG.x()), Q_ARG(QVariant, mainEdgeG.y()));
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, mainEdgeG.x()), Q_ARG(QVariant, mainEdgeG.y()));
                    waitMs(60);
                    auto const* grpN = tabMgr->groupById(gridFolder);
                    checkN = grpN != nullptr
                        && grpN->workspaceId == personalWs
                        && grpN->viewMode == QStringLiteral("grid")
                        && !grpN->isExpanded;
                }
                reportStep(QStringLiteral("N.folder-drag-organizer-to-main"), checkN,
                    QStringLiteral("ws='%1' mode='%2' exp=%3")
                        .arg(tabMgr->groupById(gridFolder)->workspaceId)
                        .arg(tabMgr->groupById(gridFolder)->viewMode)
                        .arg(tabMgr->groupById(gridFolder)->isExpanded));

                // Check O: Cross-Space stack/split dwell is disabled (400ms center hover leaves dwellKind != pinnedStack/splitTab).
                int const pPinO = tabMgr->createTab(QStringLiteral("https://pin-o.example.com"), false);
                tabMgr->setTabPinned(pPinO, true);
                tabMgr->setTabPinned(pTabC, true);
                waitMs(60);
                if (orgList) {
                    if (auto* orgLv = orgList->findChild<QQuickItem*>(QStringLiteral("tabList")))
                        QMetaObject::invokeMethod(orgLv, "forceLayout");
                }
                waitMs(40);
                QQuickItem* workPinRowO = nullptr;
                if (orgList) {
                    QVariant rv;
                    QMetaObject::invokeMethod(orgList, "rowItemForTab", Q_RETURN_ARG(QVariant, rv), Q_ARG(QVariant, pTabC));
                    workPinRowO = qobject_cast<QQuickItem*>(rv.value<QObject*>());
                }
                bool checkO = false;
                QString dwellKindO;
                if (workPinRowO) {
                    QPointF const centerG = workPinRowO->mapToGlobal(QPointF(workPinRowO->width() * 0.5, workPinRowO->height() * 0.5));
                    QMetaObject::invokeMethod(sidebar, "beginDrag",
                        Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, pPinO),
                        Q_ARG(QVariant, true), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, QStringLiteral("Pin O")), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, centerG.x()), Q_ARG(QVariant, centerG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, centerG.x()), Q_ARG(QVariant, centerG.y()));
                    waitMs(420);
                    QObject* dmObj = sidebar->property("dragModel").value<QObject*>();
                    dwellKindO = dmObj ? dmObj->property("dwellKind").toString() : QString();
                    QMetaObject::invokeMethod(sidebar, "cancelActiveDrag");
                    checkO = (dwellKindO != QStringLiteral("pinnedStack") && dwellKindO != QStringLiteral("splitTab"));
                }
                reportStep(QStringLiteral("O.cross-space-stack-split-dwell-disabled"), checkO,
                    QStringLiteral("dwellKind='%1'").arg(dwellKindO));

                // Check P: Organizer showing Research (sandboxed): drag over sets crossState=='confirm', warning border visible;
                //          drop opens confirm card; cancel leaves no mutation.
                if (chromeHost)
                    chromeHost->setProperty("organizerWorkspaceId", researchWs);
                waitMs(80);
                auto* warnBorder = orgCol ? orgCol->findChild<QQuickItem*>(QStringLiteral("organizerWarningBorder")) : nullptr;
                bool checkP = false;
                QString crossStateP;
                bool warnVisP = false;
                if (orgList) {
                    QPointF const orgCenterG = orgList->mapToGlobal(QPointF(orgList->width() * 0.5, orgList->height() * 0.5));
                    QMetaObject::invokeMethod(sidebar, "beginDrag",
                        Q_ARG(QVariant, QStringLiteral("row")), Q_ARG(QVariant, -1), Q_ARG(QVariant, pPinO),
                        Q_ARG(QVariant, true), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, QStringLiteral("Pin O")), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, orgCenterG.x()), Q_ARG(QVariant, orgCenterG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, orgCenterG.x()), Q_ARG(QVariant, orgCenterG.y()));
                    waitMs(180);
                    QObject* dmObj = sidebar->property("dragModel").value<QObject*>();
                    crossStateP = dmObj ? dmObj->property("crossState").toString() : QString();
                    warnVisP = warnBorder && warnBorder->isVisible() && warnBorder->opacity() > 0.5;
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, orgCenterG.x()), Q_ARG(QVariant, orgCenterG.y()));
                    waitMs(60);
                    bool const cardOpenP = confirmCard->property("visible").toBool();
                    QMetaObject::invokeMethod(confirmCard, "cancelMove");
                    waitMs(40);
                    checkP = (crossStateP == QStringLiteral("confirm")) && warnVisP && cardOpenP
                        && tabMgr->tabById(pPinO)->workspaceId == personalWs;
                }
                reportStep(QStringLiteral("P.sandboxed-organizer-warning-confirm-cancel"), checkP,
                    QStringLiteral("crossState='%1' warnVis=%2 ws='%3'")
                        .arg(crossStateP).arg(warnVisP).arg(tabMgr->tabById(pPinO)->workspaceId));

                // Check Q: Clicking organizer row switches to Work, activates tab, and swaps organizer to Personal.
                if (chromeHost)
                    chromeHost->setProperty("organizerWorkspaceId", workWs);
                waitMs(60);
                if (orgList) {
                    QMetaObject::invokeMethod(orgList, "activateFromRow", Q_ARG(QVariant, pTabC));
                }
                waitMs(80);
                bool const checkQ = tabMgr->activeWorkspaceId() == workWs
                    && tabMgr->activeTabId() == pTabC
                    && chromeHost && chromeHost->property("organizerWorkspaceId").toString() == personalWs;
                reportStep(QStringLiteral("Q.click-organizer-row-swaps-spaces"), checkQ,
                    QStringLiteral("activeWs='%1' activeTab=%2 orgWs='%3'")
                        .arg(tabMgr->activeWorkspaceId()).arg(tabMgr->activeTabId())
                        .arg(chromeHost ? chromeHost->property("organizerWorkspaceId").toString() : QString()));

                // Check R: Essential tile -> organizer list demotes into organizer Space (Personal, NOT active Work).
                int const essTabR = tabMgr->createTab(QStringLiteral("https://ess-r.example.com"), false);
                tabMgr->setTabEssential(essTabR, true);
                waitMs(60);
                bool checkR = false;
                if (orgList) {
                    QPointF const orgCenterG = orgList->mapToGlobal(QPointF(orgList->width() * 0.5, orgList->height() * 0.5));
                    QMetaObject::invokeMethod(sidebar, "beginDrag",
                        Q_ARG(QVariant, QStringLiteral("essential")), Q_ARG(QVariant, 0), Q_ARG(QVariant, essTabR),
                        Q_ARG(QVariant, false), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, QStringLiteral("Ess R")), Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, orgCenterG.x()), Q_ARG(QVariant, orgCenterG.y()));
                    QMetaObject::invokeMethod(sidebar, "updateDragPosition",
                        Q_ARG(QVariant, orgCenterG.x()), Q_ARG(QVariant, orgCenterG.y()));
                    QMetaObject::invokeMethod(sidebar, "finishDrag",
                        Q_ARG(QVariant, orgCenterG.x()), Q_ARG(QVariant, orgCenterG.y()));
                    waitMs(60);
                    checkR = !tabMgr->tabById(essTabR)->isEssential
                        && tabMgr->tabById(essTabR)->workspaceId == personalWs;
                }
                reportStep(QStringLiteral("R.essential-tile-to-organizer-demote"), checkR,
                    QStringLiteral("isEss=%1 ws='%2'").arg(tabMgr->tabById(essTabR)->isEssential).arg(tabMgr->tabById(essTabR)->workspaceId));

                // Check S: Esc closes organizer; after settle column==nullptr, SidebarListModel count==baseline, canvas x/width==baseline, organizerAnimating==false.
                tabMgr->switchWorkspace(personalWs);
                waitMs(40);
                QMetaObject::invokeMethod(rootWindow, "handleEscapeAction");
                bool const settledCloseS = waitUntil([&]() {
                    return chromeHost && !chromeHost->property("organizerOpen").toBool()
                        && !chromeHost->property("organizerAnimating").toBool()
                        && !chromeHost->property("canvasAnimating").toBool()
                        && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn")) == nullptr;
                }, 1500);
                waitMs(40);
                int const afterCloseListModelCount = static_cast<int>(rootWindow->findChildren<Ravel::SidebarListModel*>().size());
                double const closeCanvasX = chromeHost ? chromeHost->property("canvasTargetX").toDouble() : -1.0;
                double const closeCanvasW = chromeHost ? chromeHost->property("canvasTargetWidth").toDouble() : -1.0;
                bool const checkS = settledCloseS
                    && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn")) == nullptr
                    && afterCloseListModelCount == baselineListModelCount
                    && std::abs(closeCanvasX - baseCanvasX) < 0.5
                    && std::abs(closeCanvasW - baseCanvasW) < 0.5
                    && !chromeHost->property("organizerAnimating").toBool();
                reportStep(QStringLiteral("S.escape-closes-and-tears-down"), checkS,
                    QStringLiteral("settled=%1 models=%2/%3 dX=%4 dW=%5")
                        .arg(settledCloseS).arg(afterCloseListModelCount).arg(baselineListModelCount)
                        .arg(closeCanvasX - baseCanvasX).arg(closeCanvasW - baseCanvasW));

                // Check T: Reduced motion open/close are instant (present/absent on next processEvents) and 0 warnings/binding loops.
                config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"reduced\"\n"));
                QCoreApplication::processEvents();
                QMetaObject::invokeMethod(rootWindow, "toggleOrganizer");
                QCoreApplication::processEvents();
                bool const rmOpenInstant = chromeHost->property("organizerOpen").toBool()
                    && !chromeHost->property("organizerAnimating").toBool()
                    && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn")) != nullptr;
                QMetaObject::invokeMethod(rootWindow, "toggleOrganizer");
                QCoreApplication::processEvents();
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                bool const rmCloseInstant = !chromeHost->property("organizerOpen").toBool()
                    && !chromeHost->property("organizerAnimating").toBool()
                    && rootWindow->findChild<QQuickItem*>(QStringLiteral("spaceOrganizerColumn")) == nullptr;

                qInstallMessageHandler(prevSoHandler);
                int const totalWarnings = static_cast<int>(qmlWarnings.size()) + soQtWarnings + soBindingLoops;
                bool const checkT = rmOpenInstant && rmCloseInstant && totalWarnings == 0 && soBindingLoops == 0;
                reportStep(QStringLiteral("T.reduced-motion-instant-zero-warnings"), checkT,
                    QStringLiteral("open=%1 close=%2 warnings=%3 bindingLoops=%4")
                        .arg(rmOpenInstant).arg(rmCloseInstant).arg(totalWarnings).arg(soBindingLoops));

                if (soFailures > 0 || totalWarnings > 0) {
                    std::cerr << "ravel-shell: verify-space-organizer FAILED (" << soFailures
                              << " check(s) failed, warnings=" << totalWarnings
                              << ", bindingLoops=" << soBindingLoops << ")\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-space-organizer OK (20/20 checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
            });
        }

        exitCode = app.exec();
        for (auto& cleanup : verifyCtx.afterExecCleanups)
            cleanup();
        verifyPeekHttpServer.stop();
        verifyLifecycleServerB.stop();
        verifyLifecycleServerC.stop();
        verifyLifecycleServerD.stop();
        automationServer.stop();
        agentBridgeService.cancelAll();
        authReadService.cancelAll();
        paletteServer.stop();
        shellHandoff.stop();

        if ((smokeTest || renderCheck || verifyPeek || verifyThemeSync || verifySettings || verifyLifecycle || verifySleepUi || verifyMediaSpaces || verifyPalette || verifyIcons || verifyContextActions || verifyAutofill || verifyEssentials || verifyAuthRead || verifyPrivateSession || verifyAgentBridge || verifyClipboard || verifyRicingOnboarding || verifyPopouts || verifyTileFolders || verifyImport || verifyReader || verifySpaceOrganizer || verifyStartPage || verifyCrash || verifySelect || verifyDownloadFlood || verifyContentBlocker || verifyBeforeUnload || motionHarness) && !qmlWarnings.isEmpty()) {
            std::cerr << "ravel-shell: encountered " << qmlWarnings.size()
                      << " QML warning(s) during event loop\n";
            exitCode = 1;
        }

        // Synchronously thaw any frozen WebContent processes before tearing down views so zero orphans remain.
        Ravel::TabLifecycleManager::instance()->thawAllAndShutdown();

        for (auto* rootObj : engine.rootObjects()) {
            if (auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"))) {
                for (int i = 0; i < tabMgr->rowCount(); ++i) {
                    if (auto const* tab = tabMgr->tabAt(i); tab && tab->webView)
                        tab->webView->shutdown();
                }
            }
            auto const webViews = rootObj->findChildren<Ravel::RavelWebViewItem*>();
            for (auto* webView : webViews)
                webView->shutdown();
        }
        Ravel::RavelWebViewItem::shutdownAllDetachedClosingViews();
    }

    if (sigtermHandlerId != 0)
        Core::EventLoop::unregister_signal(sigtermHandlerId);
    if (sigintHandlerId != 0)
        Core::EventLoop::unregister_signal(sigintHandlerId);

    // Destroy RavelWebApplication after QML engine teardown so all WebContent/RequestServer/Compositor
    // helper processes are terminated and reaped cleanly.
    webApp.clear();
    return exitCode;
}
