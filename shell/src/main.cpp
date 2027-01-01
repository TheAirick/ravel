#include "automation/AgentBridgeService.h"
#include "automation/AuthReadService.h"
#include "automation/AutomationServer.h"
#include "config/AppIconManager.h"
#include "config/BuildInfo.h"
#include "config/ChromeResolver.h"
#include "importer/ProfileSnapshot.h"
#include <sys/stat.h>
#include <signal.h>
#include <cerrno>
#include <unistd.h>
#include "config/FallbackLauncher.h"
#include "config/HostEnvironment.h"
#include "config/OnboardingManager.h"
#include "config/PrivateFolders.h"
#include "config/RavelConfig.h"
#include "config/SystemThemeBridge.h"
#include "config/UiFont.h"
#include "config/UpdateWatcher.h"
#include "importer/BrowserImportService.h"
#include "importer/ImportSafety.h"
#include "credentials/SecretServiceClient.h"
#include "engine/AgentSessionGate.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/CrashDiagnostics.h"
#include "engine/CrashLogStore.h"
#include "engine/DmaBufTextureImporter.h"
#include "engine/GlassBridge.h"
#include "engine/HeadlessRunner.h"
#include "engine/PrivateSessionKeeper.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/ShellNetworkBlock.h"
#include "engine/WaylandGpu.h"
#include "engine/WaylandPageSurface.h"
#include "ipc/ShellHandoff.h"
#include "ipc/StuckRavelNotice.h"
#include "lifecycle/TabLifecycleManager.h"
#include "lifecycle/TabMemorySampler.h"
#include "rules/RulesManager.h"
#include "media/MediaController.h"
#include "media/PipGeometryStore.h"
#include "model/DownloadsManager.h"
#include "model/DownloadGuard.h"
#include "config/ExternalProtocolHandler.h"
#include "model/HistoryStore.h"
#include "model/PeekGeometryStore.h"
#include "model/AgentSessionStore.h"
#include "model/SessionCookiesStore.h"
#include "model/SessionStore.h"
#include "model/OpenFileLimit.h"
#include "engine/HelperLauncherDir.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"
#include "palette/LauncherHookup.h"
#include "palette/PaletteProvider.h"
#include "palette/PaletteServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#if RAVEL_BUILD_TESTS
#include "engine/AddressRetryVerify.h"
#include "engine/BeforeUnloadVerify.h"
#include "engine/ContentBlockerVerify.h"
#include "engine/DownloadFloodVerify.h"
#include "engine/ExternalSchemeVerify.h"
#include "engine/PageProblemVerify.h"
#include "engine/SelectDropdownVerify.h"
#include "lifecycle/SleepUiVerify.h"
#include "lifecycle/SmartResumeVerify.h"
#include "media/MediaSpacesVerify.h"
#include "model/StartPageVerify.h"
#include "motion/MotionHarness.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/ReadmeShots.h"
#endif

#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibMain/Main.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/Process.h>
#include <LibWebView/ProcessManager.h>

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <csignal>
#include <cstring>
#include <ctime>
#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <optional>
#include <string_view>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <utility>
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

#if defined(RAVEL_DEFAULT_QT_PLUGIN_PATH) || defined(RAVEL_DEFAULT_QML_IMPORT_PATH)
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
#endif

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

static void removeAbandonedPrivateStorage()
{
    QDir const tmp("/tmp");
    QString const prefix = QStringLiteral("ladybird-file-system-");
    for (auto const& name : tmp.entryList({ prefix + "*" }, QDir::Dirs | QDir::NoSymLinks)) {
        auto const pid = name.mid(prefix.size()).toInt();
        auto const path = tmp.filePath(name);
        struct stat st {};
        if (pid <= 0 || name != prefix + QString::number(pid)
            || ::lstat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid())
            continue;
        if (::kill(pid, 0) == -1 && errno == ESRCH)
            QDir(path).removeRecursively();
    }
}

int main(int argc, char* argv[])
{
    qputenv("QT_ENABLE_REGEXP_JIT", "0");
    qputenv("QV4_FORCE_INTERPRETER", "1");
    Ravel::HostEnvironment::scrubSecrets();
    // Separate desktop targets before any pre-parser or Qt (which also
    // consumes its own options) sees argv. Never reparse these as switches.
    QStringList targets;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) != "--")
            continue;
        for (int j = i + 1; j < argc; ++j) {
            QString const target = QString::fromLocal8Bit(argv[j]).trimmed();
            if (target.startsWith(QLatin1Char('-'))) {
                std::cerr << "ravel-shell: expected an address after --\n";
                return 2;
            }
            targets.append(target);
        }
        argc = i;
        argv[argc] = nullptr;
        break;
    }

#if !RAVEL_BUILD_TESTS
    // Production always uses the profile's directories and default sockets.
    for (auto name : { "RAVEL_DOWNLOADS_DIR", "RAVEL_BIN", "RAVEL_PALETTE_SOCKET", "RAVEL_AUTOMATION_SOCKET", "RAVEL_TEST_SANDBOX" })
        qunsetenv(name);
#endif

    // Never terminate the browser process on SIGPIPE when an external action or IPC peer closes early.
    ::signal(SIGPIPE, SIG_IGN);
    // RAV-224: before anything looks for a config, data, state or cache folder.
    Ravel::HostEnvironment::ignoreRelativeXdgFolders();
    // RAV-98 (S5): disable core dumps for Ravel and every Ladybird helper it spawns so crashed
    // Sandboxed renderers never leave cookies or page text in systemd-coredump. Restored for
    // host programs by HostEnvironment. Set RAVEL_ALLOW_CORE_DUMPS=1 to keep dumps on.
    Ravel::HostEnvironment::disableCoreDumpsForRavel();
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
    Ravel::CrashDiagnostics::setBuildInfo(
        Ravel::BuildInfo::versionLine(),
        Ravel::BuildInfo::buildRev(),
        Ravel::BuildInfo::engineDate(),
        Ravel::BuildInfo::engineRev());
    QString const launchWrapperBinary = Ravel::UpdateWatcher::validatedLaunchWrapperPath(
        QString::fromLocal8Bit(Ravel::HostEnvironment::takeForRavel("RAVEL_LAUNCH_WRAPPER")));
    Ravel::HostEnvironment::setLaunchWrapperPath(launchWrapperBinary);
    // RAV-103: the Nix wrapper sets RAVEL_QML_SKIP_AOT_VALIDATION=1 (same Qt closure as
    // qmlcachegen). Apply QV4_SKIP_AOT_VALIDATION=1 via HostEnvironment::setForRavelOnly so
    // host programs Ravel launches (xdg-open, context actions, editors) never inherit it.
    if (Ravel::HostEnvironment::takeForRavel("RAVEL_QML_SKIP_AOT_VALIDATION") == "1"
        && !qEnvironmentVariableIsSet("QV4_SKIP_AOT_VALIDATION")) {
        Ravel::HostEnvironment::setForRavelOnly("QV4_SKIP_AOT_VALIDATION", "1");
    }
    // Offscreen headless worker modes never create a QGuiApplication or QQuickWindow,
    // ensuring they cannot steal focus or require a display server.
    QString headlessUrl;
    auto const headlessMode = find_headless_arg(argc, argv, headlessUrl);
    if (headlessMode != HeadlessCliMode::None) {
        qunsetenv("RAVEL_HEADLESS_PROFILE");
        for (int i = 1; i + 1 < argc; ++i) {
            if (std::string_view(argv[i]) == "--profile-path") {
                qputenv("RAVEL_HEADLESS_PROFILE", argv[i + 1]);
                break;
            }
        }
    }
    switch (headlessMode) {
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

#if RAVEL_BUILD_TESTS
    // RAV-59: --verify-screen-share must never open a real "share your screen" dialog. libdbus reads
    // the bus address once, so this has to happen before Qt first connects.
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i] ? argv[i] : "") == "--verify-screen-share" && !qEnvironmentVariableIsSet("RAVEL_TEST_SCREEN_SHARE_BUS"))
            qputenv("DBUS_SESSION_BUS_ADDRESS", "disabled:");
    }

    // RAV-148: Sandbox-only probe for --verify-crash to check restart persistence and corrupt recovery.
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i] ? argv[i] : "") == "--verify-crash-log-probe") {
            if (qEnvironmentVariable("RAVEL_TEST_SANDBOX") != QStringLiteral("1")
                || qEnvironmentVariable("XDG_DATA_HOME").trimmed().isEmpty()) {
                std::cerr << "ravel-shell: refusing --verify-crash-log-probe outside RAVEL_TEST_SANDBOX\n";
                return 2;
            }
            QCoreApplication probeApp(argc, argv);
            auto* log = Ravel::CrashLogStore::instance();
            log->setPersistenceEnabled(true);
            log->load();
            QJsonObject out;
            out.insert(QStringLiteral("count"), log->count());
            out.insert(QStringLiteral("corrupt_recovered"), log->lastLoadRecoveredCorrupt());
            out.insert(QStringLiteral("crashes"), log->toProbeJsonArray());
            std::cout << QJsonDocument(out).toJson(QJsonDocument::Compact).toStdString() << '\n'
                      << std::flush;
            return 0;
        }
    }

#endif
    // RAV-144: capture renderer crash/abort/panic lines from stderr in memory (passing all bytes
    // straight through to the original stderr) so "Copy details" on the crash card includes the
    // engine's VERIFY / panic message without touching disk or enabling telemetry.
    Ravel::CrashDiagnostics::installStderrCapture();

#if RAVEL_BUILD_TESTS
    // RAV-53 §5.2/§5.3: the motion harness and --verify-welcome drive the animation clock, which needs the
    // basic (GUI-thread) render loop. Must be set before the application starts.
    for (int i = 1; i < argc; ++i) {
        std::string_view const arg(argv[i] ? argv[i] : "");
        if (arg == "--verify-motion" || arg == "--verify-welcome" || arg == "--record-motion" || arg.starts_with("--record-motion=")) {
            qputenv("QSG_RENDER_LOOP", "basic");
            break;
        }
    }

#endif
    QApplication app(argc, argv);
    removeAbandonedPrivateStorage();
    Ravel::removeAbandonedImportSnapshots();
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, &removeAbandonedPrivateStorage);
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
        QStringLiteral("Load optional [url] (or a local test page) in RavelWebViewItem, verify a real WebContent frame renders through the Qt Quick scene graph, and exit cleanly."));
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
#if RAVEL_BUILD_TESTS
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
        QStringLiteral("Verify floating Mini Ravel window rendering, isolated Unix IPC handoff (including unsafe scheme rejection), Promote to Space, and clean main-window close."));
    const QCommandLineOption verifyLinkRoutingOption(
        QStringLiteral("verify-link-routing"),
        QStringLiteral("Verify RAV-113 cross-site link routing to Mini Ravel or tab, Settings and Site Controls overrides, privacy isolation, and Promote to source Space."));
    const QCommandLineOption verifyThemeSyncOption(
        QStringLiteral("verify-theme-sync"),
        QStringLiteral("Verify live prefers-color-scheme dark/light sync in real Ladybird WebContent and middle-click folder-inheriting tab creation."));
    const QCommandLineOption verifySettingsOption(
        QStringLiteral("verify-settings"),
        QStringLiteral("Verify native ravel://settings UI, atomic sandboxed persistence, zero WebContent spawn, dark/light/split/narrow/Mini Ravel/Zero-Chrome modes, fallback discovery, and shortcut catalog parity."));
    const QCommandLineOption verifyLifecycleOption(
        QStringLiteral("verify-lifecycle"),
        QStringLiteral("Verify two-stage Linux kernel cgroup v2 tab freezing (0.0% CPU, <50ms thaw), exemptions, and Stage-2 PSI 0-RAM discard with safe in-memory snapshot restore."));
    const QCommandLineOption verifyResumeOption(
        QStringLiteral("verify-resume"),
        QStringLiteral("Verify RAV-48 smart resume: an unloaded tab comes back with its video position (paused), scroll, form text and choices and sessionStorage; passwords never kept; POST pages and dropped files block automatic unload; video and scroll survive a sandboxed restart, form text doesn't."));
    const QCommandLineOption verifyMediaWakeOption(
        QStringLiteral("verify-media-wake"),
        QStringLiteral("Verify RAV-161 YouTube-like media wake: frozen, discarded-playing, and discarded-paused tabs resume once at the saved position without a second load or play/pause flip."));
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
    const QCommandLineOption verifyScreenShareOption(
        QStringLiteral("verify-screen-share"),
        QStringLiteral("Verify RAV-59: a page that asks for the screen (getDisplayMedia) is refused without a click, and refused when the desktop has no dialog to ask the person through."));
    const QCommandLineOption verifyPrivateSessionOption(
        QStringLiteral("verify-private-session"),
        QStringLiteral("Verify RAV-54 Step A: a Sandboxed login survives unloading every Sandboxed tab (read --auth still sends the cookie), and no private session is held without a Sandboxed Space."));
    const QCommandLineOption verifyAgentLoginsOption(
        QStringLiteral("verify-agent-logins"),
        QStringLiteral("Verify RAV-130: the Automation Space's own logins come back after a restart and a crash, encrypted, and stay apart from the person's; sign-out, Private, a missing, locked or hanging keyring and a damaged file. Uses a fake keyring on a private D-Bus."));
    const QCommandLineOption verifyAgentLoginsPhaseOption(
        QStringLiteral("verify-agent-logins-phase"),
        QStringLiteral("Internal: one child shell of --verify-agent-logins. Refuses to run outside RAVEL_VERIFY_AGENT_LOGINS_SANDBOX."),
        QStringLiteral("phase"));
    const QCommandLineOption verifyAgentLoginsFixtureOption(
        QStringLiteral("verify-agent-logins-fixture"),
        QStringLiteral("Internal: the local login server of --verify-agent-logins."),
        QStringLiteral("url"));
    const QCommandLineOption verifySessionCookiesOption(
        QStringLiteral("verify-session-cookies"),
        QStringLiteral("Verify RAV-81 session-only cookies survive restart when restoring tabs, stay isolated from Sandboxed Spaces, drop on --reset-session, and survive SIGKILL after a session save."));
    const QCommandLineOption verifySessionCookiesPhaseOption(
        QStringLiteral("verify-session-cookies-phase"),
        QStringLiteral("Internal: one child shell (save|load|reset-load|crash-save|crash-load) of --verify-session-cookies. Refuses to run outside RAVEL_VERIFY_SESSION_COOKIES_SANDBOX."),
        QStringLiteral("phase"));
    const QCommandLineOption verifySessionCookiesFixtureOption(
        QStringLiteral("verify-session-cookies-fixture"),
        QStringLiteral("Internal: the fixture site base URL for --verify-session-cookies-phase."),
        QStringLiteral("url"));
    const QCommandLineOption verifyMiniRavelStartOption(
        QStringLiteral("verify-mini-ravel-start"),
        QStringLiteral("Verify RAV-304: with Ravel closed, a link from another app opens only Mini Ravel; the saved session is never touched, and the full Ravel opens with it on the next plain start or Ctrl+O. Real shells in throwaway folders."));
    const QCommandLineOption verifyMiniRavelStartChildOption(
        QStringLiteral("verify-mini-ravel-start-child"),
        QStringLiteral("Internal: a child shell of --verify-mini-ravel-start, which says what it shows and does what it is told. Refuses to run outside RAVEL_VERIFY_MINI_RAVEL_START_SANDBOX."));
    const QCommandLineOption verifyAgentBridgeOption(
        QStringLiteral("verify-agent-bridge"),
        QStringLiteral("Verify RAV-11b interactive live-shell agent bridge: kill switch, read-only vs full-control policy, password redaction, click/fill/type/key/wait/screenshot, colored rim + Pause/Take Over UI, split/switch-space/sleep-tab, and strict isolation."));
    const QCommandLineOption verifyClipboardOption(
        QStringLiteral("verify-clipboard"),
        QStringLiteral("Verify end-to-end Ladybird web copy/paste round-trip (Gmail -> Netflix OTP input & onpaste listener, external-to-web paste, Ctrl+X cut, Ctrl+Shift+V plain-text paste, and editable context menu)."));
    const QCommandLineOption verifyWelcomeOption(
        QStringLiteral("verify-welcome"),
        QStringLiteral("Verify RAV-182: the welcome, every choice really applied, every way through and out of it, and its ending."));
    const QCommandLineOption verifyRicingOnboardingOption(
        QStringLiteral("verify-ricing-onboarding"),
        QStringLiteral("Verify RAV-12 Site Boosts hot-reload & JS opt-in, Vim link hints f/F + editable/URL guards, the welcome with read-only config tolerance, and strict isolation."));
    const QCommandLineOption verifyPopoutsOption(
        QStringLiteral("verify-popouts"),
        QStringLiteral("Verify RAV-40 URL pill hover reveal, sidebar-adjacent frosted Site Controls card, concentric corner nesting, and sidebar tab hover quick-action card."));
    const QCommandLineOption verifyZoomOption(
        QStringLiteral("verify-zoom"),
        QStringLiteral("Verify RAV-116 single zoom source of truth across Ctrl+wheel, shortcuts, Site Controls, Tab hover pop-out, ZoomIndicator, same-site sync, and restart/Private persistence."));
    const QCommandLineOption verifyZoomPhaseOption(
        QStringLiteral("verify-zoom-phase"),
        QStringLiteral("Internal: run one child phase (save|load) of --verify-zoom inside an isolated sandbox."),
        QStringLiteral("phase"));
    const QCommandLineOption verifyZoomFixtureOption(
        QStringLiteral("verify-zoom-fixture"),
        QStringLiteral("Internal: loopback fixture URLs (siteA|siteB) for --verify-zoom-phase."),
        QStringLiteral("urls"));
    const QCommandLineOption verifyGlassOption(
        QStringLiteral("verify-glass"),
        QStringLiteral("Verify RAV-86 glass foundation tokens, components, contrast guard math, SpaceTintHeader contrast, 31-surface audit (reporting-only), and warn-only source lint."));
    const QCommandLineOption verifyTileFoldersOption(
        QStringLiteral("verify-tile-folders"),
        QStringLiteral("Verify RAV-43 Tile-Grid Folders end-to-end: 3-column grid geometry, monogram/favicon rendering, session persistence, collapsed peek, hover card alignment, drag reorder move-diff, and zero QML warnings."));
    const QCommandLineOption verifyTabDragOption(
        QStringLiteral("verify-tab-drag"),
        QStringLiteral("Verify RAV-263: dragging any tab, stack or tile keeps the page in front and doesn't open, wake or mark the dragged tab; drops on a tab make a Split View; a cancelled drag changes nothing; a click opens on the release. Screenshots to $RAVEL_TAB_DRAG_SHOT_DIR."));
    const QCommandLineOption verifySplitViewOption(
        QStringLiteral("verify-split-view"),
        QStringLiteral("Verify RAV-264 with real pointer events: the hover card of each half of a split and its Close split question, the handle in the frame above each page, moving pages and halves, keys, palette and menu; no page is resized while one moves and a site's own top bar keeps its clicks. Screenshots to $RAVEL_SPLIT_VIEW_SHOT_DIR."));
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
    const QCommandLineOption readmeShotsOption(
        QStringLiteral("readme-shots"),
        QStringLiteral("RAV-139: stage a demo profile in a throwaway sandbox, load real public pages and save raw window grabs plus manifest.json to <dir> for the README images (run it through scripts/readme-shots.sh)."),
        QStringLiteral("dir"));
    const QCommandLineOption verifyAddressRetryOption(
        QStringLiteral("verify-address-retry"),
        QStringLiteral("Verify RAV-193: after a site's address wasn't found, each new try the person makes in Ravel itself (Try again, reload, address bar, start page, search, Mini Ravel's address bar) asks the network again; a missing site still fails promptly; pages, their links and agents cause no extra lookups, and a page can't tell which sites failed. Uses a local lookup server."));
    const QCommandLineOption verifyBeforeUnloadOption(
        QStringLiteral("verify-before-unload"),
        QStringLiteral("Verify RAV-73 beforeunload prompts (Leave/Stay), pagehide beacon delivery, sleep/unload bypass, Automation Space prompt focus, hung-page close timeout, and multi-tab quit preflight/drain. Screenshots to $RAVEL_BEFORE_UNLOAD_SHOT_DIR."));
    const QCommandLineOption verifyExternalSchemeOption(
        QStringLiteral("verify-external-scheme"),
        QStringLiteral("Verify RAV-471 external desktop app protocol handoff end to end: direct links, HTTP 302 and JS redirects, target=_blank staging views, Split View, Mini Ravel, Private Space isolation, TOCTOU/handler-identity binding, denied/shell/loopback refusal, and OAuth token privacy."));
    const QCommandLineOption verifyMiniRavelsOption(
        QStringLiteral("verify-mini-ravels"),
        QStringLiteral("Verify RAV-305: every link from another app gets its own Mini Ravel, with one list of the open ones: bring, open as tab, close, undo, the limit, sleep, restart, palette and assistants."));
    const QCommandLineOption verifyMiniRavelMoveOption(
        QStringLiteral("verify-mini-ravel-move"),
        QStringLiteral("Verify RAV-192: a tab's live page moves into Mini Ravel and back without a copy or a reload, keeps its spot, and never crosses into different logins. Animation frames to $RAVEL_MINI_RAVEL_FRAMES_DIR."));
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
#endif
    const QCommandLineOption showOnboardingOption(
        QStringLiteral("show-onboarding"),
        QStringLiteral("Show the welcome on launch."));
    const QCommandLineOption peekOption(
        QStringLiteral("peek"),
        QStringLiteral("Open optional [url] (or focused empty URL bar) in a floating Mini Ravel window (forwarding to an existing running instance if available)."));
    const QCommandLineOption rulesFileOption(
        QStringLiteral("rules"),
        QStringLiteral("Read site rules only from this file (instead of ~/.config/ravel/rules.toml and rules.d)."),
        QStringLiteral("file"));
#if RAVEL_BUILD_TESTS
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
#endif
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
#if RAVEL_BUILD_TESTS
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
    parser.addOption(verifyMediaWakeOption);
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
    parser.addOption(verifyScreenShareOption);
    parser.addOption(verifyPrivateSessionOption);
    parser.addOption(verifyAgentLoginsOption);
    parser.addOption(verifyAgentLoginsPhaseOption);
    parser.addOption(verifyAgentLoginsFixtureOption);
    parser.addOption(verifySessionCookiesOption);
    parser.addOption(verifySessionCookiesPhaseOption);
    parser.addOption(verifySessionCookiesFixtureOption);
    parser.addOption(verifyMiniRavelStartOption);
    parser.addOption(verifyMiniRavelStartChildOption);
    parser.addOption(verifyAgentBridgeOption);
    parser.addOption(verifyClipboardOption);
    parser.addOption(verifyRicingOnboardingOption);
    parser.addOption(verifyWelcomeOption);
    parser.addOption(verifyPopoutsOption);
    parser.addOption(verifyZoomOption);
    parser.addOption(verifyZoomPhaseOption);
    parser.addOption(verifyZoomFixtureOption);
    parser.addOption(verifyGlassOption);
    parser.addOption(verifyTileFoldersOption);
    parser.addOption(verifyTabDragOption);
    parser.addOption(verifySplitViewOption);
    parser.addOption(verifyImportOption);
    parser.addOption(verifyReaderOption);
    parser.addOption(verifySpaceOrganizerOption);
    parser.addOption(verifyLinkRoutingOption);
    parser.addOption(verifyStartPageOption);
    parser.addOption(verifyCrashOption);
    parser.addOption(verifySelectOption);
    parser.addOption(verifyDownloadFloodOption);
    parser.addOption(verifyContentBlockerOption);
    parser.addOption(verifyBeforeUnloadOption);
    parser.addOption(verifyExternalSchemeOption);
    parser.addOption(verifyAddressRetryOption);
    parser.addOption(verifyMiniRavelMoveOption);
    parser.addOption(verifyMiniRavelsOption);
    parser.addOption(readmeShotsOption);
    parser.addOption(verifyMotionOption);
    parser.addOption(recordMotionOption);
    parser.addOption(recordMotionOutOption);
    parser.addOption(handoffSocketOption);
    parser.addOption(paletteSocketOption);
    parser.addOption(automationSocketOption);
#endif
    parser.addOption(showOnboardingOption);
    parser.addOption(peekOption);
    parser.addOption(rulesFileOption);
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
    const bool showOnboarding = parser.isSet(showOnboardingOption);
    const bool peekFlag = parser.isSet(peekOption);
    const QString explicitRulesFile = parser.value(rulesFileOption).trimmed();
    const bool printGraphicsInfo = parser.isSet(printGraphicsInfoOption);
    const bool temporaryProfile = parser.isSet(temporaryProfileOption);
    const bool resetSession = parser.isSet(resetSessionOption);
#if RAVEL_BUILD_TESTS
    const bool verifyHtmlFullscreen = parser.isSet(verifyHtmlFullscreenOption);
    const bool verifyUnload = parser.isSet(verifyUnloadOption);
    const bool verifyMediaMpris = parser.isSet(verifyMediaMprisOption);
    const bool verifyPeek = parser.isSet(verifyPeekOption);
    const bool verifyThemeSync = parser.isSet(verifyThemeSyncOption);
    const bool verifySettings = parser.isSet(verifySettingsOption);
    const bool verifyLifecycle = parser.isSet(verifyLifecycleOption);
    const bool verifyResume = parser.isSet(verifyResumeOption);
    const bool verifyMediaWake = parser.isSet(verifyMediaWakeOption);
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
    const bool verifyScreenShare = parser.isSet(verifyScreenShareOption);
    const bool verifyPrivateSession = parser.isSet(verifyPrivateSessionOption);
    // Runs only child shells, each in a throwaway sandbox, so it needs no window of its own.
    if (parser.isSet(verifyAgentLoginsOption))
        return Ravel::runVerifyAgentLogins();
    const QString verifyAgentLoginsPhase = parser.value(verifyAgentLoginsPhaseOption).trimmed();
    const QString verifyAgentLoginsFixture = parser.value(verifyAgentLoginsFixtureOption).trimmed();
    if (!verifyAgentLoginsPhase.isEmpty()) {
        QString why;
        if (!Ravel::agentLoginsSandboxOk(&why)) {
            std::cerr << "ravel-shell: refusing --verify-agent-logins-phase: " << why.toStdString() << "\n";
            return 2;
        }
    }
    const bool verifySessionCookies = parser.isSet(verifySessionCookiesOption);
    const QString verifySessionCookiesPhase = parser.value(verifySessionCookiesPhaseOption).trimmed();
    const QString verifySessionCookiesFixture = parser.value(verifySessionCookiesFixtureOption).trimmed();
    if (!verifySessionCookiesPhase.isEmpty()) {
        QString why;
        if ((verifySessionCookiesPhase != QStringLiteral("save")
                && verifySessionCookiesPhase != QStringLiteral("load")
                && verifySessionCookiesPhase != QStringLiteral("reset-load")
                && verifySessionCookiesPhase != QStringLiteral("crash-save")
                && verifySessionCookiesPhase != QStringLiteral("crash-load"))
            || verifySessionCookiesFixture.isEmpty()) {
            std::cerr << "ravel-shell: --verify-session-cookies-phase needs save|load|reset-load|crash-save|crash-load and --verify-session-cookies-fixture\n";
            return 2;
        }
        if (!Ravel::sessionCookiesRestartSandboxOk(&why)) {
            std::cerr << "ravel-shell: refusing --verify-session-cookies-phase: " << why.toStdString() << "\n";
            return 2;
        }
    }
    // Runs only child shells, each in a throwaway sandbox, so it needs no window of its own.
    if (parser.isSet(verifyMiniRavelStartOption))
        return Ravel::runVerifyMiniRavelStart();
    const bool verifyMiniRavelStartChild = parser.isSet(verifyMiniRavelStartChildOption);
    if (verifyMiniRavelStartChild) {
        QString why;
        if (!Ravel::miniRavelStartSandboxOk(&why)) {
            std::cerr << "ravel-shell: refusing --verify-mini-ravel-start-child: " << why.toStdString() << "\n";
            return 2;
        }
    }
    const bool verifyAgentBridge = parser.isSet(verifyAgentBridgeOption);
    const bool verifyClipboard = parser.isSet(verifyClipboardOption);
    const bool verifyWelcome = parser.isSet(verifyWelcomeOption);
    const bool verifyRicingOnboarding = parser.isSet(verifyRicingOnboardingOption);
    const bool verifyPopouts = parser.isSet(verifyPopoutsOption);
    const bool verifyZoom = parser.isSet(verifyZoomOption);
    const QString verifyZoomPhase = parser.value(verifyZoomPhaseOption).trimmed();
    const QString verifyZoomFixture = parser.value(verifyZoomFixtureOption).trimmed();
    if (!verifyZoomPhase.isEmpty()) {
        QString why;
        if ((verifyZoomPhase != QStringLiteral("save") && verifyZoomPhase != QStringLiteral("load"))
            || verifyZoomFixture.isEmpty()) {
            std::cerr << "ravel-shell: --verify-zoom-phase needs save|load and --verify-zoom-fixture\n";
            return 2;
        }
        if (!Ravel::zoomRestartSandboxOk(&why)) {
            std::cerr << "ravel-shell: refusing --verify-zoom-phase: " << why.toStdString() << "\n";
            return 2;
        }
    }
    const bool verifyGlass = parser.isSet(verifyGlassOption);
    const bool verifyTileFolders = parser.isSet(verifyTileFoldersOption);
    const bool verifyTabDrag = parser.isSet(verifyTabDragOption);
    const bool verifySplitView = parser.isSet(verifySplitViewOption);
    const bool verifyImport = parser.isSet(verifyImportOption);
    const bool verifyReader = parser.isSet(verifyReaderOption);
    const bool verifySpaceOrganizer = parser.isSet(verifySpaceOrganizerOption);
    const bool verifyLinkRouting = parser.isSet(verifyLinkRoutingOption);
    const bool verifyStartPage = parser.isSet(verifyStartPageOption);
    const bool verifyCrash = parser.isSet(verifyCrashOption);
    const bool verifySelect = parser.isSet(verifySelectOption);
    const bool verifyDownloadFlood = parser.isSet(verifyDownloadFloodOption);
    const bool verifyContentBlocker = parser.isSet(verifyContentBlockerOption);
    const bool verifyBeforeUnload = parser.isSet(verifyBeforeUnloadOption);
    const bool verifyExternalScheme = parser.isSet(verifyExternalSchemeOption);
    const bool verifyAddressRetry = parser.isSet(verifyAddressRetryOption);
    const bool verifyMiniRavelMove = parser.isSet(verifyMiniRavelMoveOption);
    const bool verifyMiniRavels = parser.isSet(verifyMiniRavelsOption);
    const bool readmeShots = parser.isSet(readmeShotsOption);
    const QString readmeShotsDir = parser.value(readmeShotsOption).trimmed();
    const bool verifyMotion = parser.isSet(verifyMotionOption);
    const bool recordMotion = parser.isSet(recordMotionOption);
    const QString recordMotionScenario = parser.value(recordMotionOption).trimmed();
    const QString recordMotionOut = parser.value(recordMotionOutOption).trimmed();
    const bool motionHarness = verifyMotion || recordMotion;
    const QString explicitHandoffSocket = parser.value(handoffSocketOption).trimmed();
    const QString explicitPaletteSocket = parser.value(paletteSocketOption).trimmed();
    const QString explicitAutomationSocket = parser.value(automationSocketOption).trimmed();
    const bool renderCheck = parser.isSet(renderCheckOption) || verifyHtmlFullscreen || verifyUnload || verifyMediaMpris;
    const bool exerciseHoverOverlay = parser.isSet(exerciseHoverOverlayOption);
    const bool verifyRoundedCorners = parser.isSet(verifyRoundedCornersOption);
    const bool verifyFrostedPeek = parser.isSet(verifyFrostedPeekOption);
    // Sandboxed verification gates that fail on any QML warning emitted during the event loop.
    const bool sandboxedQmlWarningVerify = verifySettings || verifyThemeSync || verifyLifecycle
        || verifySleepUi || verifyMediaSpaces || verifyPalette || verifyIcons
        || verifyContextActions || verifyAutofill || verifyEssentials || verifyAuthRead
        || verifyPrivateSession || verifyScreenShare || verifySessionCookies
        || verifyAgentBridge || verifyClipboard || verifyRicingOnboarding || verifyPopouts
        || verifyZoom || verifyGlass || verifyTileFolders || verifyTabDrag || verifySplitView
        || verifyWelcome || verifyImport || verifyReader || verifySpaceOrganizer
        || verifyLinkRouting || verifyStartPage || verifyCrash || verifySelect
        || verifyDownloadFlood || verifyContentBlocker || verifyBeforeUnload || verifyExternalScheme
        || verifyAddressRetry || verifyMiniRavelMove || verifyMiniRavels || motionHarness;
    // Sandboxed verification/capture modes that use a throwaway XDG sandbox without the
    // end-of-loop QML-warning exit gate (live/public pages or SmartResumeVerify self-gating).
    const bool sandboxedNonQmlGateVerify = verifyResume || verifyMediaWake || verifyResumeLive
        || readmeShots;
    // Restart children use their parent's validated temporary profile.
    const bool needsVerifySandbox = sandboxedQmlWarningVerify || sandboxedNonQmlGateVerify
        || exerciseHoverOverlay || verifyRoundedCorners || verifyFrostedPeek
        || verifyHtmlFullscreen || verifyUnload || verifyMediaMpris || verifyPeek;
    // Modes that fail with exit code 1 if any QML warning occurred during the event loop.
    // Intentionally excludes sandboxedNonQmlGateVerify (--verify-resume, --verify-media-wake,
    // --verify-resume-live, --readme-shots).
    const bool failOnQmlWarnings = smokeTest || renderCheck || verifyPeek || sandboxedQmlWarningVerify;
#else
    const bool renderCheck = parser.isSet(renderCheckOption);
    const bool failOnQmlWarnings = smokeTest || renderCheck;
    constexpr bool needsVerifySandbox = false;
    constexpr bool verifyPeek = false;
#endif
    const bool sessionPersistenceEnabled = !temporaryProfile
        && !smokeTest
        && !renderCheck
        && !printGraphicsInfo
        && !needsVerifySandbox
        && !Ravel::SessionStore::isSessionDisabledByEnvironment();
    const QStringList positionalArgs = parser.positionalArguments() + targets;
    QString peekUrl = !peekInlineUrl.isEmpty()
        ? peekInlineUrl
        : (positionalArgs.isEmpty() ? QString() : positionalArgs.first());
    QString renderCheckUrl = !renderCheckInlineUrl.isEmpty()
        ? renderCheckInlineUrl
        : (positionalArgs.isEmpty() ? QString() : positionalArgs.first());
#if RAVEL_BUILD_TESTS
    renderCheckUrl = Ravel::defaultRenderCheckUrl(renderCheckUrl, renderCheck, verifyHtmlFullscreen, verifyUnload, verifyMediaMpris);
#else
    if (renderCheck) {
        if (renderCheckUrl.isEmpty())
            renderCheckUrl = QStringLiteral("data:text/html,<h1>Ravel render check</h1>");
        if (!renderCheckUrl.startsWith(QStringLiteral("data:text/html,"))) {
            std::cerr << "ravel-shell: --render-check requires a data:text/html, page\n";
            return 2;
        }
    }
#endif
    QString initialUrl = renderCheck
        ? renderCheckUrl
        : (positionalArgs.isEmpty() ? QString() : positionalArgs.first());

    // Reject internal pages (ravel:// and aliases) from CLI positional URL / --peek arguments
    // consistently with ShellHandoff so external callers cannot force-open internal pages (RAV-33 §2.1).
    if (!renderCheck) {
        QString const cliTarget = peekFlag ? peekUrl : initialUrl;
        if (!cliTarget.isEmpty() && Ravel::TabManager::isInternalUrl(cliTarget)) {
            std::cerr << "ravel-shell: internal URLs cannot be opened from command-line arguments: "
                      << cliTarget.toStdString() << '\n';
            return 1;
        }
    }

    std::optional<QTemporaryDir> verifyConfigSandboxDir;
#if RAVEL_BUILD_TESTS
    Ravel::VerifyUserSnapshots const verifySnapshots = Ravel::VerifyUserSnapshots::capture(verifyImport);

    // Sandbox XDG dirs BEFORE RavelConfig::instance() is first touched for --verify-settings,
    // --verify-theme-sync, --verify-lifecycle, and --verify-palette so setters never touch
    // Erik's live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel (RAV-33 §3.6).
    QString verifySandboxConfigPath;
    QString verifySandboxThemePath;
    QString verifySandboxSessionPath;
    QString verifySandboxDownloadsDir;
    if (needsVerifySandbox) {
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
        verifySandboxDownloadsDir = QDir(sandboxHome).filePath(QStringLiteral("Downloads"));
        QString const pictures = QDir(sandboxHome).filePath(QStringLiteral("Pictures"));
        QString const documents = QDir(sandboxHome).filePath(QStringLiteral("Documents"));
        for (auto const& dir : { cfgHome, stateHome, dataHome, sandboxCache, verifySandboxDownloadsDir, pictures, documents }) {
            if (!QDir().mkpath(dir))
                return 1;
        }
        if (!qputenv("HOME", QFile::encodeName(sandboxHome))
            || !qputenv("XDG_CONFIG_HOME", QFile::encodeName(cfgHome))
            || !qputenv("XDG_STATE_HOME", QFile::encodeName(stateHome))
            || !qputenv("XDG_DATA_HOME", QFile::encodeName(dataHome))
            || !qputenv("XDG_CACHE_HOME", QFile::encodeName(sandboxCache))
            || !qputenv("XDG_PICTURES_DIR", QFile::encodeName(pictures))
            || !qputenv("XDG_DOCUMENTS_DIR", QFile::encodeName(documents))
            || !qputenv("XDG_DOWNLOAD_DIR", QFile::encodeName(verifySandboxDownloadsDir))
            || !qputenv("RAVEL_DOWNLOADS_DIR", QFile::encodeName(verifySandboxDownloadsDir))
            || !qputenv("RAVEL_TEST_SANDBOX", "1"))
            return 1;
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

#endif
    if (sessionPersistenceEnabled)
        Ravel::makeMissingBaseFolders();

    auto* config = Ravel::RavelConfig::instance();
#if RAVEL_BUILD_TESTS
    if (verifyConfigSandboxDir.has_value()) {
        config->loadFromPaths(verifySandboxConfigPath, verifySandboxThemePath, /*watchFiles=*/true);
        config->setPersistenceEnabled(true);
    } else
#endif
    {
        config->setPersistenceEnabled(sessionPersistenceEnabled);
        if (sessionPersistenceEnabled)
            config->migrateAutomationSpaceLoginsOffOnce(Ravel::RavelConfig::defaultMigrationStatePath());
    }

#if RAVEL_BUILD_TESTS
    // The login gate writes its own tiny config before each child starts. Exercise
    // local permission review only inside the validated throwaway child profile.
    if (!verifyAgentLoginsPhase.isEmpty()) {
        for (auto const& review : config->localReviews()) {
            auto const row = review.toMap();
            if (row.value("group").toString() == "automation"
                && !config->approveLocalChange(row.value("token").toString()))
                return 2;
        }
    }
#endif
    Ravel::OnboardingManager::instance()->setPersistenceEnabled(sessionPersistenceEnabled || verifyConfigSandboxDir.has_value());
    Ravel::LauncherHookup::setLaunchWrapper(launchWrapperBinary);

    // RAV-148: Load local crash log from $XDG_DATA_HOME/ravel/crash-log.json (never touches live
    // user data during smoke tests, temporary profiles, or RAVEL_NO_SESSION=1).
    {
        bool const crashLogPersistenceEnabled = sessionPersistenceEnabled || verifyConfigSandboxDir.has_value();
        auto* crashLog = Ravel::CrashLogStore::instance();
        crashLog->setPersistenceEnabled(crashLogPersistenceEnabled);
        if (crashLogPersistenceEnabled)
            crashLog->load();
    }

    // RAV-98 (S6): run first-launch CLI URLs through ShellHandoff::validateHandoffUrl, matching
    // the running-Ravel handoff check so schemes like data:, javascript:, file:, or local paths
    // cannot be opened on first launch either.
    if (!renderCheck) {
        QString const cliTarget = peekFlag ? peekUrl : initialUrl;
        if (!cliTarget.isEmpty()) {
            QString normalizedCliUrl;
            QString cliUrlErr;
            if (!Ravel::ShellHandoff::validateHandoffUrl(cliTarget, normalizedCliUrl, &cliUrlErr)) {
                std::cerr << "ravel-shell: disallowed command-line URL: "
                          << cliTarget.toStdString()
                          << (cliUrlErr.isEmpty() ? "" : (" (" + cliUrlErr.toStdString() + ")")) << '\n';
                return 1;
            }
            if (peekFlag)
                peekUrl = normalizedCliUrl;
            else
                initialUrl = normalizedCliUrl;
        }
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
#if RAVEL_BUILD_TESTS
        if (verifyConfigSandboxDir.has_value())
            rules->setDesktopOpenSuppressedForTesting(true);
#endif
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
    QObject::connect(&app, &QCoreApplication::aboutToQuit, Ravel::DownloadGuard::instance(), &Ravel::DownloadGuard::detachFromWebApplication);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, Ravel::ExternalProtocolHandler::instance(), &Ravel::ExternalProtocolHandler::detachFromWebApplication);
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
#if RAVEL_BUILD_TESTS
    if (!explicitHandoffSocket.isEmpty()) {
        handoffSocketPath = explicitHandoffSocket;
    } else
#endif
    if (sessionPersistenceEnabled) {
        handoffSocketPath = Ravel::ShellHandoff::defaultSocketPath();
    }

    // What this launch asks a running shell to do: open (or Peek) its link, else bring the window
    // forward. A running shell from before `raise` existed rejects it; `open` with no URL does the
    // same thing there.
    bool const launchHasLink = peekFlag || !positionalArgs.isEmpty();
    // Whether this launch's link belongs in Mini Ravel: the one answer for a Ravel that is already
    // running and for this one, if it has to start (RAV-304).
    bool const linkGoesToMiniRavel = launchHasLink && config->peekEnabled()
        && (peekFlag || config->peekOpenExternalLinks());
    auto sayWaiting = [said = std::make_shared<bool>(false)]() {
        if (std::exchange(*said, true))
            return;
        std::cerr << "ravel-shell: another Ravel on this profile is still starting or busy; waiting for it\n" << std::flush;
    };
    auto requestRunningInstance = [&](int timeoutMs, QString* outErr) {
        if (launchHasLink) {
            QString const targetUrl = peekFlag ? peekUrl : positionalArgs.first();
            return Ravel::ShellHandoff::sendRequest(handoffSocketPath,
                linkGoesToMiniRavel ? QStringLiteral("peek") : QStringLiteral("open"), targetUrl, outErr, timeoutMs, sayWaiting);
        }
        auto status = Ravel::ShellHandoff::sendRequest(handoffSocketPath, QStringLiteral("raise"), QString(), outErr, timeoutMs, sayWaiting);
        if (status == Ravel::ShellHandoff::SendStatus::Rejected)
            status = Ravel::ShellHandoff::sendRequest(handoffSocketPath, QStringLiteral("open"), QString(), outErr, timeoutMs, sayWaiting);
        return status;
    };

    // The link was given up on for good: nothing opens it later (see SendStatus::PeerError), so the message
    // on the desktop stays true.
    auto sayLinkNotOpened = [&]() {
        QString const link = peekFlag ? peekUrl : positionalArgs.value(0);
        if (!link.isEmpty() && !Ravel::StuckRavelNotice::forLink(link).show())
            std::cerr << "ravel-shell: this desktop shows no notifications, so only this terminal says so\n";
    };

    // One browser per profile (RAV-56), settled before the engine and its helper processes start: a
    // launch with a link (xdg-open), a plain one (dock icon) or `--peek` goes to the Ravel that is
    // already here, in milliseconds when it is up. Its handoff socket only appears once its window is
    // up, so until then shell.lock says that it is starting, and this launch waits for it (RAV-252).
    // Whoever holds shell.lock is the one browser on this profile.
    static int instanceLockFd = -1;
    bool const launchWantsOwnStart = resetSession || showOnboarding;
    if (!smokeTest && !renderCheck && !printGraphicsInfo && !verifyPeek && !handoffSocketPath.isEmpty()) {
        using Outcome = Ravel::ShellHandoff::LaunchOutcome::Kind;
        Ravel::ShellHandoff::LaunchRequest request;
        if (launchHasLink || !launchWantsOwnStart)
            request = requestRunningInstance;
        auto const outcome = Ravel::ShellHandoff::handOverOrClaim(handoffSocketPath, request, !launchWantsOwnStart,
            Ravel::ShellHandoff::kLaunchPatienceMs, sayWaiting);
        switch (outcome.kind) {
        case Outcome::HandedOver:
            if (outcome.waited)
                std::cerr << "ravel-shell: Ravel was starting; handed this launch over to it\n";
            else if (!launchHasLink)
                std::cerr << "ravel-shell: Ravel is already running; brought its window forward\n";
            return 0;
        case Outcome::Rejected:
            std::cerr << "ravel-shell: handoff rejected: " << outcome.error.toStdString() << '\n';
            return 1;
        case Outcome::InUse:
            std::cerr << "ravel-shell: Ravel is already running on this profile; close it first\n";
            return 1;
        case Outcome::GaveUp:
            std::cerr << "ravel-shell: another Ravel on this profile did not answer within "
                      << Ravel::ShellHandoff::kLaunchPatienceMs / 1000 << " seconds, so "
                      << (launchHasLink ? "the link was not opened" : "its window was not brought forward")
                      << ", and a second copy was not started. If it is stuck, close it and try again.\n";
            sayLinkNotOpened();
            return 1;
        case Outcome::StartHere:
            instanceLockFd = outcome.lockFd;
            if (instanceLockFd < 0) {
                std::cerr << "ravel-shell: cannot lock this profile (" << outcome.error.toStdString() << ")\n";
                return 1;
            }
            break;
        }
    }

    // `ravel-shell <link>`, what the desktop runs, on a profile that takes part in the handoff above.
    // Several links, or a launch that asks for a full start, open the whole browser.
    bool const oneLinkFromAnotherApp = !peekFlag && positionalArgs.size() == 1 && !initialUrl.isEmpty()
        && !handoffSocketPath.isEmpty() && !launchWantsOwnStart;
    const bool startInPeekMode = !smokeTest && !renderCheck && !printGraphicsInfo
        && (verifyPeek || (!needsVerifySandbox && linkGoesToMiniRavel && (peekFlag || oneLinkFromAnotherApp)));
    Ravel::GlassBridge::configureAlphaBuffer(config->glassMode());
    config->setStartupAlphaBuffer(config->glassMode().compare(QStringLiteral("off"), Qt::CaseInsensitive) != 0);

    // RAV-195: before any window exists, so no text is ever drawn in another font first.
    Ravel::loadBundledUiFont();
    config->setUiFontResolver(&Ravel::resolveUiFontFamily);
    QFont defaultFont(QStringList { config->uiFontFamily() });
    // For letters the font doesn't have (Hebrew in a page title): the system's normal text font. Every
    // Text in the QML starts from this font. Without the hint those letters can come out fixed-width.
    defaultFont.setStyleHint(QFont::SansSerif);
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
    struct StartupContentBlockerState {
        bool applied { false };
        Ravel::RavelConfig::PrivacySettings lastAppliedPrivacy;
        QMetaObject::Connection mainFrameConn;
        QMetaObject::Connection peekFrameConn;
    };
    auto blockerState = std::make_shared<StartupContentBlockerState>();
    Ravel::ContentBlockerBridge::resetStartupPolicyState();
    ScopeGuard resetStartupContentBlocker { [blockerState] {
        if (blockerState->mainFrameConn) {
            QObject::disconnect(blockerState->mainFrameConn);
            blockerState->mainFrameConn = {};
        }
        if (blockerState->peekFrameConn) {
            QObject::disconnect(blockerState->peekFrameConn);
            blockerState->peekFrameConn = {};
        }
        blockerState->applied = true;
        Ravel::ContentBlockerBridge::setStartupPolicyPending(false);
    } };
    QString sessionCookiesSnapshotPath;
    QString agentSessionPath;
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

        // RAV-48: renderers, media and video helpers start as ravel-helper-launcher, which waits
        // until the shell has put it into its tab's scope (HelperLauncherDir.h).
        QString const launchedLibexec = Ravel::prepareHelperLauncherDir(
            QString::fromUtf8(libexec_or_error.value().characters()),
            verifyConfigSandboxDir && verifyConfigSandboxDir->isValid()
                ? verifyConfigSandboxDir->filePath(QStringLiteral("runtime/ravel"))
                : QString());

        char arg0_fallback[] = "ravel-shell";
        char temp_profile[] = "--temporary-profile";
        char profile_path_flag[] = "--profile-path";
        char disable_zygote_flag[] = "--disable-zygote";
        char gpu_painting_flag[] = "--force-enable-features=gpu_painting";
        QByteArray persistent_profile_utf8;
        char* synthetic_argv[6] = {
            argc > 0 ? argv[0] : arg0_fallback,
            temp_profile,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
        };
        int synthetic_argc = 2;

        if (sessionPersistenceEnabled) {
            QString const profileDirPath = Ravel::SitePrefsStore::defaultLadybirdProfilePath();
            if (Ravel::makePrivateFolder(profileDirPath)) {
                constexpr auto ownerOnlyDirPerms = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
                QFile::setPermissions(QFileInfo(profileDirPath).absolutePath(), ownerOnlyDirPerms);
                QFile::setPermissions(profileDirPath, ownerOnlyDirPerms);
                persistent_profile_utf8 = profileDirPath.toUtf8();
                synthetic_argv[1] = profile_path_flag;
                synthetic_argv[2] = persistent_profile_utf8.data();
                synthetic_argc = 3;
            }
        }
        // RAV-48 / RAV-59: Ladybird's Linux renderer zygote (9d9bc4d8ee2e) forks renderers inside
        // the shell's cgroup and marks ravel-shell as PR_SET_CHILD_SUBREAPER, bypassing
        // ravel-helper-launcher so ~17-23 MB stays charged outside each tab's cgroup scope and
        // cannot be reclaimed when the tab freezes (and the zygote itself stalls 500 ms waiting on
        // the launcher). Disable the zygote whenever the helper launcher is active.
        if (Ravel::helperLauncherActive())
            synthetic_argv[synthetic_argc++] = disable_zygote_flag;
        // RAV-317: on a software Vulkan driver Ladybird draws pages with the CPU instead, which can't show
        // bugs of its GPU drawing. scripts/blended-tile-check.sh asks for the GPU's way on Mesa's lavapipe.
        if (renderCheck && qEnvironmentVariableIntValue("RAVEL_RENDER_CHECK_GPU_PAINTING") == 1)
            synthetic_argv[synthetic_argc++] = gpu_painting_flag;

        Vector<AK::StringView> arg_views;
        for (int i = 0; i < synthetic_argc; ++i)
            arg_views.append(AK::StringView(synthetic_argv[i], std::strlen(synthetic_argv[i])));

        Main::Arguments engine_args {
            .argc = synthetic_argc,
            .argv = synthetic_argv,
            .strings = arg_views.span(),
        };

        if (resetSession && sessionPersistenceEnabled
            && !Ravel::SessionStore::resetSession(Ravel::SessionStore::defaultSessionPath(), Ravel::SessionCookiesStore::defaultSnapshotPath())) {
            std::cerr << "ravel-shell: could not remove all saved session files\n";
            return 1;
        }
        bool const restoreSessionCookies = Ravel::SessionCookiesStore::shouldRestoreForSession(
            sessionPersistenceEnabled, resetSession, Ravel::SessionStore::defaultSessionPath());

        auto web_app_or_error = Ravel::RavelWebApplication::create(
            engine_args,
            ByteString(launchedLibexec.toUtf8().constData()),
            Ravel::RavelWebApplication::EventLoopMode::QtGui,
            Ravel::RavelWebApplication::ProcessCoordination::Isolated,
            restoreSessionCookies
                ? Ravel::RavelWebApplication::RestoreSessionCookies::Yes
                : Ravel::RavelWebApplication::RestoreSessionCookies::No);
        if (web_app_or_error.is_error()) {
            std::cerr << "ravel-shell: failed to initialize Ladybird WebView application: "
                      << web_app_or_error.error().string_literal().characters_without_null_termination()
                      << '\n';
            return 1;
        }
        webApp = web_app_or_error.release_value();
        // RAV-81: merge crash-safe session-only cookies into the shared jar BEFORE QML loads or
        // restores any tabs (never touches private/sandboxed jars; removed on --reset-session).
        if (sessionPersistenceEnabled) {
            sessionCookiesSnapshotPath = Ravel::SessionCookiesStore::defaultSnapshotPath();
            if (restoreSessionCookies) {
                if (auto* jar = WebView::Application::default_session().cookie_jar.ptr())
                    Ravel::SessionCookiesStore::restoreFileIntoJar(*jar, sessionCookiesSnapshotPath);
            } else {
                Ravel::SessionCookiesStore::removeSnapshot(sessionCookiesSnapshotPath);
            }
        }
        // RAV-130: pages in the Automation Space wait until the agents' saved logins are unlocked.
        if (sessionPersistenceEnabled) {
            agentSessionPath = Ravel::AgentSessionStore::defaultFilePath();
            Ravel::AgentSessionGate::setPending(Ravel::AgentSessionStore::hasLoginsToLoad(*config, agentSessionPath));
        }
        blockerState->lastAppliedPrivacy = config->privacySettings();
        webApp->set_filter_list_updates_allowed(blockerState->lastAppliedPrivacy.updateListsDaily);
        if (!printGraphicsInfo) {
            // RAV-103: defer the ~117 ms UI-process ad-block list compile until right after the
            // first window frame. RavelWebViewItem holds initial navigations until this completes
            // so the very first page load is still filtered.
            Ravel::ContentBlockerBridge::setStartupPolicyPending(true);
        }
        QObject::connect(config, &Ravel::RavelConfig::configChanged, &app, [config, &webApp, blockerState]() {
            if (!blockerState->applied || !webApp || !WebView::Application::is_initialized())
                return;
            auto const nextPrivacy = config->privacySettings();
            if (nextPrivacy == blockerState->lastAppliedPrivacy)
                return;
            blockerState->lastAppliedPrivacy = nextPrivacy;
            webApp->set_filter_list_updates_allowed(nextPrivacy.updateListsDaily);
            if (!Ravel::ContentBlockerBridge::applyPolicy(*webApp, nextPrivacy))
                emit config->configReloadWarning(QObject::tr("Some ads and trackers may get through because Ravel could not load its blocking lists."));
        }, Qt::DirectConnection);
        // The engine has already waited for the GPU probe while launching its helpers.
        if (auto const& gpu = Ravel::presentation_gpu_info(); gpu.has_value())
            Ravel::BuildInfo::instance()->setPresentationGpu(gpu->vendor_id, gpu->device_id);
        if (Ravel::debug_graphics_enabled() && !printGraphicsInfo)
            printPresentationGpuDebug();
        // RAV-48 soak fix: every renderer gets its own cgroup scope the moment it is started (a
        // spare one too, before any tab uses it), so all the memory it ever allocates is charged
        // where freezing and memory.reclaim reach it. ProcessManager::on_process_added runs right
        // after the spawn, on the thread that started the process.
        // A renderer's media decoding process (MediaServer, 80-100 MB, one for each media connection
        // the renderer opens) and its hardware video decoder (VideoDecoderServer, one for each
        // connection the MediaServer opens) join the renderer's scope the same way (owner_child_id,
        // the renderer, is set before this runs). Only their renderer's MediaServer ever asks them
        // anything. The AudioServer stays in the shell's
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
        engine.setNetworkAccessManagerFactory(new Ravel::ShellNetworkBlockFactory(&engine));
#ifdef RAVEL_TEST_QML_SELECTOR
        engine.setExtraFileSelectors({ QStringLiteral("raveltests") });
#endif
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

#if RAVEL_BUILD_TESTS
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
        if (verifyResume || verifyMediaWake) {
            if (!Ravel::ResumeFixtureServer::fixtureAvailable()) {
                std::cerr << "ravel-shell: --verify-resume/--verify-media-wake needs a build with tests on (RAVEL_BUILD_TESTS=ON); this build has no fixture video\n";
                return 2;
            }
            bool const serversOk = verifyResume
                ? (resumeServerA.start(0x7f000001u) && resumeServerB.start(0x7f000002u) && resumeServerC.start(0x7f000003u))
                : (resumeServerA.start(0x7f000001u) && resumeServerB.start(0x7f000002u));
            if (!serversOk) {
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

        // RAV-193: the --verify-address-retry lookup and web servers.
        Ravel::AddressRetryFixtureServer addressRetryServer;
        if (verifyAddressRetry && !addressRetryServer.start()) {
            std::cerr << "ravel-shell: verify-address-retry fixture servers failed to start\n";
            return 1;
        }

        // RAV-73: the --verify-before-unload fixture server.
        Ravel::BeforeUnloadFixtureServer beforeUnloadServer;
        if (verifyBeforeUnload && !beforeUnloadServer.start()) {
            std::cerr << "ravel-shell: verify-before-unload fixture server failed to start\n";
            return 1;
        }

        // RAV-471: the --verify-external-scheme fixture server.
        Ravel::ExternalSchemeFixtureServer externalSchemeServer;
        if (verifyExternalScheme && !externalSchemeServer.start()) {
            std::cerr << "ravel-shell: verify-external-scheme fixture server failed to start\n";
            return 1;
        }

#endif
        QVariantMap initialProps;
        if (startInPeekMode) {
            initialProps.insert(QStringLiteral("startInPeekMode"), true);
            QString effectivePeekUrl = peekFlag ? peekUrl : initialUrl;
#if RAVEL_BUILD_TESTS
            if (verifyPeek)
                effectivePeekUrl = peekPage1Url;
#endif
            if (!effectivePeekUrl.isEmpty())
                initialProps.insert(QStringLiteral("initialPeekUrl"), effectivePeekUrl);
#if RAVEL_BUILD_TESTS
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
#endif
        } else if (!initialUrl.isEmpty()) {
            initialProps.insert(QStringLiteral("initialUrl"), initialUrl);
        }
        initialProps.insert(QStringLiteral("sessionPersistenceEnabled"), sessionPersistenceEnabled);
        initialProps.insert(QStringLiteral("resetSession"), resetSession);
        bool const welcomeIsDue = sessionPersistenceEnabled
#if RAVEL_BUILD_TESTS
            && verifyZoomPhase.isEmpty()
#endif
            && Ravel::OnboardingManager::instance()->shouldAutoShow();
        initialProps.insert(QStringLiteral("initialShowOnboarding"), showOnboarding || (welcomeIsDue && !startInPeekMode));
        if (welcomeIsDue && startInPeekMode) {
            Ravel::OnboardingManager::instance()->waitForMainWindow();
            initialProps.insert(QStringLiteral("welcomeWaits"), true);
        }
        engine.setInitialProperties(initialProps);

        auto* chrome = Ravel::ChromeResolver::instance();
        chrome->setAllowCustomQml(config->allowCustomQml());
        QObject::connect(config, &Ravel::RavelConfig::configChanged, chrome,
            [chrome, config] { chrome->setAllowCustomQml(config->allowCustomQml()); });
        chrome->setQmlEngine(&engine);
        engine.loadFromModule(QStringLiteral("Ravel.Shell"), QStringLiteral("Main"));

        if (engine.rootObjects().isEmpty()) {
            std::cerr << "ravel-shell: failed to instantiate Main.qml\n";
            return 1;
        }

        // RAV-58 bug 1: if the window still can't get a renderer, Qt would abort (qFatal). Say why
        // and how to start anyway, and exit normally instead.
        auto* mainWindow = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        if (mainWindow) {
            QObject::connect(mainWindow, &QQuickWindow::sceneGraphError, &app,
                [](QQuickWindow::SceneGraphError, QString const& message) {
                    std::cerr << "ravel-shell: the window could not start its renderer: "
                              << message.simplified().toStdString()
                              << " (graphics drivers: " << g_glDriverSource.toStdString()
                              << "). Starting Ravel with QT_QUICK_BACKEND=software draws without the GPU.\n";
                    QCoreApplication::exit(1);
                });
        }

        if (webApp && Ravel::ContentBlockerBridge::isStartupPolicyPending()) {
            auto applyStartupBlockerPolicy = [config, &webApp, blockerState](bool afterFirstFrame) {
                if (blockerState->applied)
                    return;
                blockerState->applied = true;
                if (blockerState->mainFrameConn) {
                    QObject::disconnect(blockerState->mainFrameConn);
                    blockerState->mainFrameConn = {};
                }
                if (blockerState->peekFrameConn) {
                    QObject::disconnect(blockerState->peekFrameConn);
                    blockerState->peekFrameConn = {};
                }
                if (webApp && WebView::Application::is_initialized()) {
                    blockerState->lastAppliedPrivacy = config->privacySettings();
                    webApp->set_filter_list_updates_allowed(blockerState->lastAppliedPrivacy.updateListsDaily);
                    if (!Ravel::ContentBlockerBridge::applyPolicy(*webApp, blockerState->lastAppliedPrivacy))
                        emit config->configReloadWarning(QObject::tr("Some ads and trackers may get through because Ravel could not load its blocking lists."));
                    if (afterFirstFrame)
                        Ravel::ContentBlockerBridge::markStartupPolicyAppliedAfterFirstFrame();
                }
                Ravel::ContentBlockerBridge::setStartupPolicyPending(false);
                QList<QPointer<Ravel::RavelWebViewItem>> views;
                for (auto* v : Ravel::RavelWebViewRegistry::instance()->views())
                    views.append(v);
                for (auto const& v : views) {
                    if (v)
                        v->flushPendingStartupNavigation();
                }
            };
            if (mainWindow) {
                blockerState->mainFrameConn = QObject::connect(
                    mainWindow,
                    &QQuickWindow::frameSwapped,
                    &app,
                    [applyStartupBlockerPolicy]() { applyStartupBlockerPolicy(/*afterFirstFrame=*/true); },
                    Qt::QueuedConnection);
                // The link Ravel was started with has a window of its own (RAV-305).
                auto* peekWin = mainWindow->findChild<QQuickWindow*>(QStringLiteral("miniRavelWindow"));
                if (!peekWin)
                    peekWin = mainWindow->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
                if (peekWin) {
                    blockerState->peekFrameConn = QObject::connect(
                        peekWin,
                        &QQuickWindow::frameSwapped,
                        &app,
                        [applyStartupBlockerPolicy]() { applyStartupBlockerPolicy(/*afterFirstFrame=*/true); },
                        Qt::QueuedConnection);
                }
            }
            // Fallback in case no window swaps a frame (e.g. started hidden).
            QTimer::singleShot(mainWindow ? 250 : 0, &app, [applyStartupBlockerPolicy]() {
                applyStartupBlockerPolicy(/*afterFirstFrame=*/false);
            });
        }

        // RAV-48: tabs left frozen by a Ravel shell that crashed can never be woken again. Thaw
        // and stop their scopes now, so those renderers and helpers exit. Running shells' scopes
        // (this one, the user's open browser) are never touched.
        Ravel::TabLifecycleManager::instance()->freezer().cleanUpCrashedShellScopesOnce();

        if (auto* prefs = engine.rootObjects().first()->findChild<Ravel::SitePrefsStore*>("sitePrefsStore"); prefs && sessionPersistenceEnabled)
            QObject::connect(&app, &QCoreApplication::aboutToQuit, prefs, &Ravel::SitePrefsStore::saveNow);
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
        QString activeHandoffSocketPath = handoffSocketPath;
#if RAVEL_BUILD_TESTS
        std::optional<QTemporaryDir> verifyPeekTempDir;
        if (verifyPeek) {
            verifyPeekTempDir.emplace(QStringLiteral("/tmp/rav-vp-XXXXXX"));
            if (activeHandoffSocketPath.isEmpty() && verifyPeekTempDir->isValid())
                activeHandoffSocketPath = verifyPeekTempDir->filePath(QStringLiteral("ravel/shell-handoff.sock"));
        }

#endif
        Ravel::ShellHandoff shellHandoff;
        if (!smokeTest && !activeHandoffSocketPath.isEmpty()) {
            QString listenErr;
            bool alreadyRunning = false;
            if (shellHandoff.startListening(activeHandoffSocketPath, &listenErr, &alreadyRunning)) {
                QPointer<QObject> safeRootObj(engine.rootObjects().first());
                QPointer<Ravel::MediaController> media(safeRootObj->findChild<Ravel::MediaController*>(QStringLiteral("mediaController")));
                QPointer<Ravel::TabManager> reportTabs(safeRootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager")));
                shellHandoff.setReportRequestHandler([reportTabs](QString const& url) {
                    return reportTabs && reportTabs->openProblemReport(url) >= 0;
                });
                shellHandoff.setPipRequestHandler([media](QString const& action, Ravel::PipOptions const& options) {
                    if (media)
                        return media->handlePipRequest(action, options);
                    return QJsonObject { { QStringLiteral("ok"), false }, { QStringLiteral("error"), QStringLiteral("Picture-in-Picture is unavailable") } };
                });
                QObject::connect(&shellHandoff, &Ravel::ShellHandoff::requestReceived, &app, [safeRootObj, config](QString const& action, QString const& url) {
                    if (!safeRootObj)
                        return;
                    if (action == QStringLiteral("raise")) {
                        std::cerr << "ravel-shell: handoff: a second launch raised this window\n";
                        QMetaObject::invokeMethod(
                            safeRootObj,
                            "openExternalUrlInMainWindow",
                            Q_ARG(QVariant, QString()));
                    } else if (action == QStringLiteral("peek") && config->peekEnabled() && !url.isEmpty()) {
                        QMetaObject::invokeMethod(safeRootObj, "openLinkInMiniRavel", Q_ARG(QVariant, url));
                    } else if (action == QStringLiteral("peek") && config->peekEnabled()) {
                        QMetaObject::invokeMethod(
                            safeRootObj,
                            "openPeekWindow",
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, true));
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
                using SendStatus = Ravel::ShellHandoff::SendStatus;
                SendStatus const status = activeHandoffSocketPath == handoffSocketPath
                    ? requestRunningInstance(Ravel::ShellHandoff::kLaunchPatienceMs, &handoffErr)
                    : SendStatus::NoRunningInstance;
                bool const handedOver = status == SendStatus::Accepted;
                std::cerr << "ravel-shell: another Ravel is already running on this profile; "
                          << (handedOver ? "handed this launch over to it\n" : "not starting a second copy\n");
                if (status == SendStatus::PeerError)
                    sayLinkNotOpened();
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
#if RAVEL_BUILD_TESTS
        if (!explicitPaletteSocket.isEmpty()) {
            activePaletteSocketPath = explicitPaletteSocket;
        } else if (verifyPalette && verifyConfigSandboxDir && verifyConfigSandboxDir->isValid()) {
            activePaletteSocketPath = verifyConfigSandboxDir->filePath(QStringLiteral("runtime/ravel/palette.sock"));
        } else
#endif
        if (sessionPersistenceEnabled) {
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
#if RAVEL_BUILD_TESTS
        if (!explicitAutomationSocket.isEmpty()) {
            activeAutomationSocketPath = explicitAutomationSocket;
        } else if ((verifyAuthRead || verifyPrivateSession || verifyAgentBridge) && verifyConfigSandboxDir && verifyConfigSandboxDir->isValid()) {
            activeAutomationSocketPath = verifyConfigSandboxDir->filePath(QStringLiteral("runtime/ravel/automation.sock"));
        } else
#endif
        if (sessionPersistenceEnabled) {
            activeAutomationSocketPath = Ravel::AutomationServer::defaultSocketPath();
        }

        if (auto* tabMgr = engine.rootObjects().first()->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"))) {
            Ravel::RulesManager::instance()->bind(tabMgr, config);
            tabMgr->setMemoryProvider([](int id) { return Ravel::TabMemorySampler::instance()->privateBytes(id); });
        }

        Ravel::AuthReadService authReadService;
        authReadService.setConfig(config);
        Ravel::AgentBridgeService agentBridgeService;
        agentBridgeService.setConfig(config);
        agentBridgeService.setAuthReads(&authReadService);
        agentBridgeService.setLifecycleManager(Ravel::TabLifecycleManager::instance());
        // RAV-54 Step A: hold the shared Sandboxed login session while a Sandboxed Space can use it,
        // so unloading every Sandboxed tab never signs the assistant (or the user) out.
        Ravel::PrivateSessionKeeper privateSessionKeeper;
        privateSessionKeeper.setConfig(config);
        Ravel::SessionCookiesStore sessionCookiesStore;
        Ravel::AutomationServer automationServer;
        QObject::connect(&app, &QCoreApplication::aboutToQuit, &automationServer, &Ravel::AutomationServer::stop);
        if (auto* tabMgr = engine.rootObjects().first()->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"))) {
            if (sessionPersistenceEnabled)
                QObject::connect(&app, &QCoreApplication::aboutToQuit, tabMgr, &Ravel::TabManager::finishAutomationSession);
            authReadService.setTabManager(tabMgr);
            agentBridgeService.setTabManager(tabMgr);
            privateSessionKeeper.setTabManager(tabMgr);
            config->setSiteChangeGuard([tabs = QPointer(tabMgr)] {
                return tabs && !tabs->isActiveContextSandboxed()
                    && !tabs->isAutomationWorkspace(tabs->activeWorkspaceId());
            });
            QObject::connect(tabMgr, &Ravel::TabManager::privateSessionReset, Ravel::DownloadsManager::instance(), &Ravel::DownloadsManager::forgetDetachedDownloads);
            if (sessionPersistenceEnabled && !sessionCookiesSnapshotPath.isEmpty()) {
                sessionCookiesStore.setSnapshotPath(sessionCookiesSnapshotPath);
                sessionCookiesStore.setPersistenceEnabled(true);
                sessionCookiesStore.bindTabManager(tabMgr);
            }
            if (webApp) {
                auto* agentSession = Ravel::AgentSessionStore::instance();
                QObject::connect(agentSession, &Ravel::AgentSessionStore::readyForPages,
                    &authReadService, &Ravel::AuthReadService::flushPendingStartupReads);
                agentSession->start(config, tabMgr, agentSessionPath, Ravel::SecretServiceClient::createDefault(650));
            }
        }
        if (sessionPersistenceEnabled && !sessionCookiesSnapshotPath.isEmpty()) {
            QObject::connect(&app, &QCoreApplication::aboutToQuit, &sessionCookiesStore, [&sessionCookiesStore]() {
                sessionCookiesStore.saveNow();
                sessionCookiesStore.shutdown();
            });
        }
        if (webApp)
            QObject::connect(&app, &QCoreApplication::aboutToQuit, Ravel::AgentSessionStore::instance(), &Ravel::AgentSessionStore::shutdown);
        QObject::connect(&app, &QCoreApplication::aboutToQuit, &privateSessionKeeper, &Ravel::PrivateSessionKeeper::shutdown);

        automationServer.setConfig(config);
        automationServer.setAuthReadService(&authReadService);
        automationServer.setAgentBridgeService(&agentBridgeService);
        if (!smokeTest && !activeAutomationSocketPath.isEmpty()) {
            automationServer.bindDynamicConfig(activeAutomationSocketPath, config);
        }

        if (sessionPersistenceEnabled) {
            auto* updateWatcher = Ravel::UpdateWatcher::instance();
            if (auto* tabMgr = engine.rootObjects().first()->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"))) {
                QPointer<QObject> safeRootObj(engine.rootObjects().first());
                QPointer<Ravel::TabManager> safeTabMgr(tabMgr);
                updateWatcher->setSaveSessionCallback([safeTabMgr]() {
                    if (safeTabMgr)
                        safeTabMgr->saveSessionNow();
                });
                updateWatcher->setPrepareRestartCallback(
                    [safeRootObj, safeTabMgr](std::function<void()> onApproved, std::function<void()> onCancelled) {
                        if (!safeTabMgr)
                            return true;
                        return safeTabMgr->prepareQuitWithPeekForCallback(
                            safeRootObj, std::move(onApproved), std::move(onCancelled));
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

            // Each Mini Ravel window has blur of its own (RAV-305).
            auto blurMiniRavel = [config](QQuickWindow* window) {
                if (!window || window->findChild<Ravel::GlassBridge*>())
                    return;
                QPointer<QQuickWindow> safeWindow(window);
                auto* blur = new Ravel::GlassBridge(window);
                QPointer<QQuickItem> const canvas(window->findChild<QQuickItem*>(QStringLiteral("peekCanvasContainer")));
                QPointer<QQuickItem> const frame(window->findChild<QQuickItem*>(QStringLiteral("peekWindowFrame")));
                QObject::connect(window, &QObject::destroyed, blur, [blur, config, canvas, frame] {
                    QObject::disconnect(config, nullptr, blur, nullptr);
                    if (canvas)
                        QObject::disconnect(canvas, nullptr, blur, nullptr);
                    if (frame)
                        QObject::disconnect(frame, nullptr, blur, nullptr);
                });
                auto sync = [blur, safeWindow, canvas, frame, config]() {
                    if (!safeWindow || !safeWindow->isVisible())
                        return;
                    // The compositor's blur can't fade, so it goes once Mini Ravel is mostly faded out
                    // instead of leaving a blurred shape behind (RAV-192).
                    if (frame && frame->opacity() < 0.5) {
                        blur->clearBlurRegion();
                        return;
                    }
                    QRect canvasRect;
                    if (canvas) {
                        canvasRect = QRect(
                            static_cast<int>(std::lround(canvas->x())),
                            static_cast<int>(std::lround(canvas->y())),
                            static_cast<int>(std::lround(canvas->width())),
                            static_cast<int>(std::lround(canvas->height())));
                    }
                    blur->updateBlurRegion(safeWindow, canvasRect, config->glassAvailable());
                };
                QObject::connect(window, &QWindow::widthChanged, blur, sync);
                QObject::connect(window, &QWindow::heightChanged, blur, sync);
                QObject::connect(window, &QWindow::visibleChanged, blur, sync);
                QObject::connect(config, &Ravel::RavelConfig::configChanged, blur, sync);
                if (frame)
                    QObject::connect(frame, &QQuickItem::opacityChanged, blur, sync);
                if (canvas) {
                    QObject::connect(canvas, &QQuickItem::xChanged, blur, sync);
                    QObject::connect(canvas, &QQuickItem::yChanged, blur, sync);
                    QObject::connect(canvas, &QQuickItem::widthChanged, blur, sync);
                    QObject::connect(canvas, &QQuickItem::heightChanged, blur, sync);
                }
                sync();
            };
            for (auto* window : rootWindow->findChildren<QQuickWindow*>()) {
                if (window->objectName() == QStringLiteral("peekWindow") || window->objectName() == QStringLiteral("miniRavelWindow"))
                    blurMiniRavel(window);
            }
            if (auto* tabManager = rootWindow->findChild<Ravel::TabManager*>()) {
                QObject::connect(tabManager, &Ravel::TabManager::miniRavelWindowOpened, tabManager, [blurMiniRavel](QObject* window) {
                    if (auto* quickWindow = qobject_cast<QQuickWindow*>(window))
                        blurMiniRavel(quickWindow);
                });
            }

            // RAV-101: test-only GUI-thread slowdown hooks (compiled only when RAVEL_BUILD_TESTS=ON,
            // inactive unless RAVEL_TEST_MOTION_WORK_MS or RAVEL_TEST_SPACE_SWITCH_WORK_MS is set)
            // to prove --verify-motion budgets still fail on real per-frame and Space-switch CPU slowdowns.
#ifdef RAVEL_TIMING_FAULT_INJECTION
            auto burnThreadCpuNs = [](qint64 targetNs) {
#if defined(CLOCK_THREAD_CPUTIME_ID)
                auto nowNs = []() -> qint64 {
                    struct timespec ts {};
                    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
                    return static_cast<qint64>(ts.tv_sec) * 1000000000LL + static_cast<qint64>(ts.tv_nsec);
                };
                qint64 const start = nowNs();
                volatile unsigned sink = 0;
                while (nowNs() - start < targetNs) {
                    for (int i = 0; i < 1000; ++i)
                        sink = sink + static_cast<unsigned>(i);
                }
                (void)sink;
#else
                (void)targetNs;
#endif
            };
            double const motionWorkMs = qEnvironmentVariable("RAVEL_TEST_MOTION_WORK_MS").toDouble();
            if (motionWorkMs > 0.0 && motionWorkMs <= 50.0) {
                int const everyN = std::max(1, qEnvironmentVariableIntValue("RAVEL_TEST_MOTION_WORK_EVERY_N"));
                qint64 const targetNs = static_cast<qint64>(motionWorkMs * 1.0e6);
                auto frameCounter = std::make_shared<int>(0);
                QObject::connect(rootWindow, &QQuickWindow::beforeSynchronizing, rootWindow,
                    [targetNs, everyN, frameCounter, burnThreadCpuNs]() {
                        int const n = ++(*frameCounter);
                        if ((n % everyN) != 0)
                            return;
                        burnThreadCpuNs(targetNs);
                    },
                    Qt::DirectConnection);
            }
            double const spaceSwitchWorkMs = qEnvironmentVariable("RAVEL_TEST_SPACE_SWITCH_WORK_MS").toDouble();
            if (spaceSwitchWorkMs > 0.0 && spaceSwitchWorkMs <= 50.0) {
                if (auto* tabMgrForHook = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"))) {
                    qint64 const targetNs = static_cast<qint64>(spaceSwitchWorkMs * 1.0e6);
                    QObject::connect(tabMgrForHook, &Ravel::TabManager::activeWorkspaceChanged, tabMgrForHook,
                        [targetNs, burnThreadCpuNs]() {
                            burnThreadCpuNs(targetNs);
                        },
                        Qt::DirectConnection);
                }
            }
#endif
        }

        Ravel::VerifyContext verifyCtx;
        verifyCtx.app = &app;
        verifyCtx.engine = &engine;
        verifyCtx.qmlWarnings = &qmlWarnings;
        verifyCtx.config = config;
        verifyCtx.renderCheckUrl = renderCheckUrl;
#if RAVEL_BUILD_TESTS
        verifyCtx.shellHandoff = &shellHandoff;
        verifyCtx.paletteServer = &paletteServer;
        verifyCtx.automationServer = &automationServer;
        verifyCtx.authReadService = &authReadService;
        verifyCtx.agentBridgeService = &agentBridgeService;
        verifyCtx.privateSessionKeeper = &privateSessionKeeper;
        verifyCtx.verifyPeekHttpServer = &verifyPeekHttpServer;
        verifyCtx.verifyLifecycleServerB = &verifyLifecycleServerB;
        verifyCtx.verifyLifecycleServerC = &verifyLifecycleServerC;
        verifyCtx.peekPage1Url = peekPage1Url;
        verifyCtx.peekPage2Url = peekPage2Url;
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
        verifyCtx.exerciseHoverOverlay = exerciseHoverOverlay;
        verifyCtx.verifyRoundedCorners = verifyRoundedCorners;
        verifyCtx.verifyFrostedPeek = verifyFrostedPeek;
        verifyCtx.verifyHtmlFullscreen = verifyHtmlFullscreen;
        verifyCtx.verifyUnload = verifyUnload;
        verifyCtx.verifyMediaMpris = verifyMediaMpris;
        verifyCtx.snapshots = verifySnapshots;
#endif
        if ((smokeTest && !Ravel::runVerifySmoke(verifyCtx))
            || (renderCheck && !Ravel::runVerifyRenderCheck(verifyCtx)))
            return 1;

#if RAVEL_BUILD_TESTS
        struct VerifyDispatchEntry {
            bool enabled { false };
            bool requireRootObject { false };
            std::function<bool(Ravel::VerifyContext&)> run;
        };
        std::vector<VerifyDispatchEntry> const verifyDispatch = {
            { verifyPeek, false, Ravel::runVerifyPeek },
            { verifyThemeSync, false, Ravel::runVerifyThemeSync },
            { verifySettings, false, Ravel::runVerifySettings },
            { verifyLifecycle, false, Ravel::runVerifyLifecycle },
            { verifyIcons, false, Ravel::runVerifyIcons },
            { verifyPalette, false, Ravel::runVerifyPalette },
            { verifyContextActions, true, Ravel::runVerifyContextActions },
            { verifyAutofill, true, Ravel::runVerifyAutofill },
            { verifyEssentials, true, Ravel::runVerifyEssentials },
            { verifyAuthRead, true, Ravel::runVerifyAuthRead },
            { verifyPrivateSession, true, Ravel::runVerifyPrivateSession },
            { verifyScreenShare, false, Ravel::runVerifyScreenShare },
            { !verifyAgentLoginsPhase.isEmpty(), false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(100, &app, [&]() {
                    Ravel::runVerifyAgentLoginsPhase(engine, verifyAgentLoginsPhase, verifyAgentLoginsFixture);
                });
                return true;
            } },
            { verifySessionCookies, false, Ravel::runVerifySessionCookies },
            { !verifySessionCookies && !verifySessionCookiesPhase.isEmpty(), false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(100, &app, [&]() {
                    Ravel::runVerifySessionCookiesPhase(engine, verifySessionCookiesPhase, verifySessionCookiesFixture);
                });
                return true;
            } },
            { verifyMiniRavelStartChild, true, Ravel::runVerifyMiniRavelStartChild },
            { verifyAgentBridge, true, Ravel::runVerifyAgentBridge },
            { verifyClipboard, true, Ravel::runVerifyClipboard },
            { verifyRicingOnboarding, true, Ravel::runVerifyRicingOnboarding },
            { verifyWelcome, true, Ravel::runVerifyWelcome },
            { verifyPopouts, true, Ravel::runVerifyPopouts },
            { verifyZoom, true, Ravel::runVerifyZoom },
            { !verifyZoom && !verifyZoomPhase.isEmpty(), false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(150, &app, [&]() {
                    Ravel::runVerifyZoomPhase(engine, verifyZoomPhase, verifyZoomFixture);
                });
                return true;
            } },
            { verifyGlass, true, Ravel::runVerifyGlass },
            { verifyTileFolders, true, Ravel::runVerifyTileFolders },
            { verifyTabDrag, true, Ravel::runVerifyTabDrag },
            { verifySplitView, true, Ravel::runVerifySplitView },
            { verifyImport, true, Ravel::runVerifyImport },
            { verifyReader, true, Ravel::runVerifyReader },
            { verifySpaceOrganizer, true, Ravel::runVerifySpaceOrganizer },
            { verifyLinkRouting, true, Ravel::runVerifyLinkRouting },
            { verifyMiniRavelMove, true, Ravel::runVerifyMiniRavelMove },
            { verifyMiniRavels, true, Ravel::runVerifyMiniRavels },
            { verifyResume, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runSmartResumeVerify(engine, resumeServerA, resumeServerB.baseUrl(), resumeServerC.baseUrl());
                });
                return true;
            } },
            { !verifyResume && verifyMediaWake, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runMediaWakeVerify(engine, resumeServerA, resumeServerB.baseUrl());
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
            { verifyAddressRetry, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runAddressRetryVerify(engine, addressRetryServer, qmlWarnings);
                });
                return true;
            } },
            { verifyBeforeUnload, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runBeforeUnloadVerify(engine, beforeUnloadServer, qmlWarnings);
                });
                return true;
            } },
            { verifyExternalScheme, false, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() {
                    Ravel::runExternalSchemeVerify(engine, externalSchemeServer, qmlWarnings);
                });
                return true;
            } },
            { readmeShots, true, [&](Ravel::VerifyContext&) {
                QTimer::singleShot(0, &app, [&]() { Ravel::runReadmeShots(engine, readmeShotsDir); });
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
        auto const willRun = [&](VerifyDispatchEntry const& entry) {
            return entry.enabled && (!entry.requireRootObject || !engine.rootObjects().isEmpty());
        };
        // Every gate that may click or type waits here, so none can forget to (RAV-230). The smoke test does
        // neither, and the render check waits itself, because it has to listen before its page loads.
        if (!smokeTest && !renderCheck && std::any_of(verifyDispatch.begin(), verifyDispatch.end(), willRun))
            Ravel::waitForEnginePlatformFeatures();
        for (auto const& entry : verifyDispatch) {
            if (willRun(entry)) {
                if (!entry.run(verifyCtx))
                    return 1;
            }
        }

#endif
        exitCode = app.exec();
        for (auto& cleanup : verifyCtx.afterExecCleanups)
            cleanup();
#if RAVEL_BUILD_TESTS
        verifyPeekHttpServer.stop();
        verifyLifecycleServerB.stop();
        verifyLifecycleServerC.stop();
        verifyLifecycleServerD.stop();
#endif
        automationServer.stop();
        agentBridgeService.cancelAll();
        authReadService.cancelAll();
        paletteServer.stop();
        shellHandoff.stop();

        if (failOnQmlWarnings && !qmlWarnings.isEmpty()) {
            std::cerr << "ravel-shell: encountered " << qmlWarnings.size()
                      << " QML warning(s) during event loop\n";
            exitCode = 1;
        }

        // Synchronously thaw any frozen WebContent processes before tearing down views so zero orphans remain.
        Ravel::TabLifecycleManager::instance()->thawAllAndShutdown();

        QList<QPointer<Ravel::RavelWebViewItem>> views;
        for (auto* view : Ravel::RavelWebViewRegistry::instance()->views())
            views.append(view);
        // Include deferred views that have not registered a page yet.
        for (auto* rootObj : engine.rootObjects()) {
            for (auto* view : rootObj->findChildren<Ravel::RavelWebViewItem*>()) {
                if (!views.contains(view))
                    views.append(view);
            }
        }
        for (auto const& view : std::as_const(views)) {
            if (view)
                view->shutdown();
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
