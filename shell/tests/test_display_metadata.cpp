// RAV-69: Per-screen display metadata (refresh rate, display_id, scale) unit & offscreen tests.
// Runs fully sandboxed in a throwaway HOME/XDG dir under QT_QPA_PLATFORM=offscreen.

#include "engine/DisplayMetadata.h"
#include "engine/WaylandGpu.h"
#include "engine/StringUtils.h"
#include "model/UrlDisplayParts.h"
#include <LibWebCommon/HTML/SelectItem.h>
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"

#include <AK/Vector.h>
#include <LibMain/Main.h>
#include <LibWebView/ViewImplementation.h>

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QMetaObject>
#include <QQmlParserStatus>
#include <QQuickWindow>
#include <QScreen>
#include <QTemporaryDir>

#include <cmath>
#include <csignal>
#include <cstring>
#include <iostream>
#include <limits>

namespace {

int g_failed = 0;

bool approx(double a, double b, double eps = 1e-6)
{
    return std::fabs(a - b) <= eps;
}

void check(bool condition, char const* name, QString const& detail = {})
{
    if (condition) {
        std::cout << "PASS " << name << '\n';
        return;
    }
    ++g_failed;
    std::cerr << "FAIL " << name;
    if (!detail.isEmpty())
        std::cerr << " (" << detail.toStdString() << ')';
    std::cerr << '\n';
}

template<typename Predicate>
bool wait_until(Predicate&& pred, int timeout_ms = 600)
{
    if (pred())
        return true;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout_ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (pred())
            return true;
    }
    return pred();
}

void test_sanitization_and_registry()
{
    using Ravel::DisplayMetadataRegistry;

    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(60.0), 60.0),
        "sanitize preserves 60.0 Hz");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(59.94), 59.94),
        "sanitize preserves fractional 59.94 Hz");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(143.998), 143.998),
        "sanitize preserves fractional 143.998 Hz");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(164.9), 164.9),
        "sanitize preserves fractional 164.9 Hz (DP-1)");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(240.0), 240.0),
        "sanitize preserves 240.0 Hz");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(1.0), 1.0),
        "sanitize preserves 1.0 Hz lower bound");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(1000.0), 1000.0),
        "sanitize preserves 1000.0 Hz upper bound");

    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(0.0), 60.0),
        "sanitize falls back to 60 Hz for 0.0");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(-165.0), 60.0),
        "sanitize falls back to 60 Hz for negative rate");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(0.5), 60.0),
        "sanitize falls back to 60 Hz for sub-1 Hz");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(1500.0), 60.0),
        "sanitize falls back to 60 Hz for >1000 Hz");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(std::numeric_limits<double>::quiet_NaN()), 60.0),
        "sanitize falls back to 60 Hz for NaN");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(std::numeric_limits<double>::infinity()), 60.0),
        "sanitize falls back to 60 Hz for +Inf");
    check(approx(DisplayMetadataRegistry::sanitize_refresh_rate(-std::numeric_limits<double>::infinity()), 60.0),
        "sanitize falls back to 60 Hz for -Inf");

    check(approx(DisplayMetadataRegistry::sanitize_device_pixel_ratio(1.5), 1.5),
        "sanitize preserves fractional 1.5x DPR");
    check(approx(DisplayMetadataRegistry::sanitize_device_pixel_ratio(0.0), 1.0),
        "sanitize falls back to 1.0 DPR for 0.0");
    check(approx(DisplayMetadataRegistry::sanitize_device_pixel_ratio(-2.0), 1.0),
        "sanitize falls back to 1.0 DPR for negative");
    check(approx(DisplayMetadataRegistry::sanitize_device_pixel_ratio(std::numeric_limits<double>::quiet_NaN()), 1.0),
        "sanitize falls back to 1.0 DPR for NaN");

    auto& reg = DisplayMetadataRegistry::instance();
    QScreen* primary = QGuiApplication::primaryScreen();
    check(primary != nullptr, "offscreen QGuiApplication has a primaryScreen");
    auto id1 = reg.display_id_for_screen(primary);
    auto id2 = reg.display_id_for_screen(primary);
    check(id1.has_value() && id2.has_value() && *id1 == *id2 && *id1 >= 1,
        "display_id_for_screen returns a stable positive ID for the same QScreen");
    check(!reg.display_id_for_screen(nullptr).has_value(),
        "display_id_for_screen returns empty for nullptr");
}

void test_webview_screen_metadata_lifecycle()
{
    auto& reg = Ravel::DisplayMetadataRegistry::instance();
    reg.clear_all_simulated_screens();

    QQuickWindow mainWin;
    mainWin.resize(1280, 800);
    QQuickWindow peekWin;
    peekWin.resize(640, 480);
    QQuickWindow pipWin;
    pipWin.setObjectName(QStringLiteral("pipWindow"));
    pipWin.resize(420, 236);

    Ravel::DisplayMetadataSnapshot const screenA {
        .display_id = 101ULL,
        .refresh_rate = 164.9,
        .device_pixel_ratio = 1.5,
        .high_dynamic_range_headroom = {},
    };
    Ravel::DisplayMetadataSnapshot const screenB {
        .display_id = 102ULL,
        .refresh_rate = 60.0,
        .device_pixel_ratio = 1.0,
        .high_dynamic_range_headroom = {},
    };
    Ravel::DisplayMetadataSnapshot const screenC {
        .display_id = 103ULL,
        .refresh_rate = 120.0,
        .device_pixel_ratio = 1.25,
        .high_dynamic_range_headroom = {},
    };
    Ravel::DisplayMetadataSnapshot const screenD {
        .display_id = 104ULL,
        .refresh_rate = 60.0,
        .device_pixel_ratio = 1.0,
        .high_dynamic_range_headroom = {},
    };

    reg.set_simulated_screen_for_window(&mainWin, screenA);
    reg.set_simulated_screen_for_window(&peekWin, screenC);
    reg.set_simulated_screen_for_window(&pipWin, screenD);

    // 1. Initial pickup on a 164.9 Hz / 1.5x monitor.
    auto* mainView = new Ravel::RavelWebViewItem();
    mainView->setParentItem(mainWin.contentItem());
    mainView->setWidth(1280);
    mainView->setHeight(800);
    mainView->setSkipInitialStartPage(true);
    mainView->setVisible(true);
    static_cast<QQmlParserStatus*>(mainView)->componentComplete();

    check(mainView->hasLivePageView() && mainView->pageViewPtr() != nullptr,
        "visible web view creates live Ladybird ViewImplementation");
    if (!mainView->pageViewPtr()) {
        reg.clear_all_simulated_screens();
        return;
    }

    check(approx(mainView->pageViewPtr()->maximum_frames_per_second(), 164.9),
        "initial view picks up screen A fractional refresh rate (164.9 Hz)",
        QStringLiteral("got %1").arg(mainView->pageViewPtr()->maximum_frames_per_second()));
    check(mainView->pageViewPtr()->display_id() == Optional<u64>(101ULL),
        "initial view picks up screen A display_id (101)");
    check(approx(mainView->pageViewPtr()->device_pixel_ratio(), 1.5),
        "initial view picks up screen A scale (1.5x DPR)",
        QStringLiteral("got %1").arg(mainView->pageViewPtr()->device_pixel_ratio()));
    int const syncsAfterInit = mainView->displayMetadataSyncCountForTesting();
    check(syncsAfterInit >= 1, "initial view synced display metadata at least once");

    // 2. Window moves from Screen A (164.9 Hz, 1.5x) to Screen B (60.0 Hz, 1.0x).
    //    Emit the real QWindow::screenChanged signal to verify the Qt signal connection itself.
    reg.set_simulated_screen_for_window(&mainWin, screenB);
    bool const screenSigOk = QMetaObject::invokeMethod(
        &mainWin,
        "screenChanged",
        Qt::DirectConnection,
        Q_ARG(QScreen*, mainWin.screen()));
    check(screenSigOk, "real QWindow::screenChanged signal emitted cleanly");

    check(approx(mainView->pageViewPtr()->maximum_frames_per_second(), 60.0),
        "screen change updates view to screen B refresh rate (60.0 Hz)",
        QStringLiteral("got %1").arg(mainView->pageViewPtr()->maximum_frames_per_second()));
    check(mainView->pageViewPtr()->display_id() == Optional<u64>(102ULL),
        "screen change updates view to screen B display_id (102)");
    check(approx(mainView->pageViewPtr()->device_pixel_ratio(), 1.0),
        "screen change updates view to screen B scale (1.0x DPR)",
        QStringLiteral("got %1").arg(mainView->pageViewPtr()->device_pixel_ratio()));

    // 3. Mode / refresh-rate change on the same screen (60.0 -> 143.998 Hz).
    //    Emit the real QScreen::refreshRateChanged signal when a QScreen is attached.
    Ravel::DisplayMetadataSnapshot screenBMode2 = screenB;
    screenBMode2.refresh_rate = 143.998;
    reg.set_simulated_screen_for_window(&mainWin, screenBMode2);
    if (QScreen* realScreen = mainWin.screen()) {
        bool const rateSigOk = QMetaObject::invokeMethod(
            realScreen,
            "refreshRateChanged",
            Qt::DirectConnection,
            Q_ARG(qreal, static_cast<qreal>(143.998)));
        check(rateSigOk, "real QScreen::refreshRateChanged signal emitted cleanly");
    } else {
        mainView->notifyRefreshRateChangedForTesting();
    }

    check(approx(mainView->pageViewPtr()->maximum_frames_per_second(), 143.998),
        "refreshRateChanged updates view to fractional 143.998 Hz",
        QStringLiteral("got %1").arg(mainView->pageViewPtr()->maximum_frames_per_second()));
    check(mainView->pageViewPtr()->display_id() == Optional<u64>(102ULL),
        "refreshRateChanged keeps screen B display_id (102)");

    // 4. Deduplication: unchanged metadata does not re-send set_display_metadata.
    int const syncsBeforeNoop = mainView->displayMetadataSyncCountForTesting();
    mainView->notifyRefreshRateChangedForTesting();
    check(mainView->displayMetadataSyncCountForTesting() == syncsBeforeNoop,
        "unchanged display metadata is deduplicated without redundant IPC");

    // 5. Scale-only change on the same screen (1.0x -> 2.0x DPR).
    //    ViewportResizeCoalescer keeps at most one resize in flight and flushes pending scale changes
    //    on the next rendered frame or its 150 ms watchdog.
    Ravel::DisplayMetadataSnapshot screenBScale2 = screenBMode2;
    screenBScale2.device_pixel_ratio = 2.0;
    reg.set_simulated_screen_for_window(&mainWin, screenBScale2);
    mainView->notifyScreenScaleChangedForTesting();
    check(wait_until([&] { return approx(mainView->pageViewPtr()->device_pixel_ratio(), 2.0); }),
        "screen scale change updates view DPR to 2.0x",
        QStringLiteral("got %1").arg(mainView->pageViewPtr()->device_pixel_ratio()));

    // 6. Peek / Little Arc floating window tracks its own monitor independently.
    auto* peekView = new Ravel::RavelWebViewItem();
    peekView->setParentItem(peekWin.contentItem());
    peekView->setWidth(640);
    peekView->setHeight(480);
    peekView->setSkipInitialStartPage(true);
    peekView->setVisible(true);
    static_cast<QQmlParserStatus*>(peekView)->componentComplete();

    check(peekView->pageViewPtr() != nullptr
            && approx(peekView->pageViewPtr()->maximum_frames_per_second(), 120.0)
            && peekView->pageViewPtr()->display_id() == Optional<u64>(103ULL)
            && approx(peekView->pageViewPtr()->device_pixel_ratio(), 1.25),
        "Peek window view tracks its own monitor (120.0 Hz, id=103, 1.25x DPR) independently");
    check(approx(mainView->pageViewPtr()->maximum_frames_per_second(), 143.998),
        "main window view remains at its own monitor rate (143.998 Hz)");

    // 7. PiP reparenting across monitors (mainWin 143.998 Hz -> pipWin 60.0 Hz -> pipWin moves to 164.9 Hz -> back to mainWin).
    mainView->setPipHosted(true);
    mainView->setParentItem(pipWin.contentItem());
    check(approx(mainView->pageViewPtr()->maximum_frames_per_second(), 60.0)
            && mainView->pageViewPtr()->display_id() == Optional<u64>(104ULL)
            && wait_until([&] { return approx(mainView->pageViewPtr()->device_pixel_ratio(), 1.0); }),
        "reparenting view into PiP window on another monitor switches to PiP screen (60.0 Hz, id=104, 1.0x)",
        QStringLiteral("got hz=%1 dpr=%2")
            .arg(mainView->pageViewPtr()->maximum_frames_per_second())
            .arg(mainView->pageViewPtr()->device_pixel_ratio()));

    reg.set_simulated_screen_for_window(&pipWin, screenA);
    mainView->notifyScreenChangedForTesting();
    check(approx(mainView->pageViewPtr()->maximum_frames_per_second(), 164.9)
            && mainView->pageViewPtr()->display_id() == Optional<u64>(101ULL),
        "moving PiP window onto 164.9 Hz monitor updates PiP view to 164.9 Hz (id=101)");

    mainView->setPipHosted(false);
    mainView->setParentItem(mainWin.contentItem());
    check(approx(mainView->pageViewPtr()->maximum_frames_per_second(), 143.998)
            && mainView->pageViewPtr()->display_id() == Optional<u64>(102ULL)
            && wait_until([&] { return approx(mainView->pageViewPtr()->device_pixel_ratio(), 2.0); }),
        "returning view from PiP to main window restores main window screen (143.998 Hz, id=102, 2.0x)");

    // 8. Sleeping/frozen (hidden) tab must NOT receive display-metadata updates while hidden,
    //    and must immediately catch up when shown again.
    reg.set_simulated_screen_for_window(&mainWin, screenA);
    auto* hiddenView = new Ravel::RavelWebViewItem();
    hiddenView->setParentItem(mainWin.contentItem());
    hiddenView->setWidth(1280);
    hiddenView->setHeight(800);
    hiddenView->setSkipInitialStartPage(true);
    hiddenView->setVisible(true);
    static_cast<QQmlParserStatus*>(hiddenView)->componentComplete();
    check(hiddenView->pageViewPtr() != nullptr
            && approx(hiddenView->pageViewPtr()->maximum_frames_per_second(), 164.9),
        "tab starts visible at 164.9 Hz before going to sleep/hidden");

    hiddenView->setVisible(false);
    if (auto const* page = hiddenView->pageViewPtr()) {
        bool denied = false;
        page->on_request_paste_confirmation([&](bool allow) { denied = !allow; });
        check(denied && !hiddenView->pasteConfirmationPending(), "hidden page paste is refused immediately");
        page->on_request_select_dropdown({ 5, 5, 100, 20 }, 12.f, {});
        check(!hiddenView->selectDropdownOpen(), "hidden page cannot open a select menu");
        int activations = 0;
        QObject guard;
        QObject::connect(hiddenView, &Ravel::RavelWebViewItem::activateRequested, &guard, [&] { ++activations; });
        page->on_activate_tab();
        check(activations == 0, "a renderer cannot activate a tab");
        int changes = 0;
        QObject::connect(hiddenView, &Ravel::RavelWebViewItem::titleChanged, &guard, [&] { ++changes; });
        auto const title = Ravel::utf16_string_from_qstring(QStringLiteral("ok\u202e\u061c\u0080") + QString(65536, 'a'));
        for (int i = 0; i < 50; ++i)
            page->on_title_change(title);
        check(changes == 0 && wait_until([&] { return changes == 1; }) && hiddenView->title().size() <= 512
                && hiddenView->title().startsWith(QStringLiteral("oka")), "title floods are bounded and coalesced");
    }
    int const syncsWhileHidden = hiddenView->displayMetadataSyncCountForTesting();

    reg.set_simulated_screen_for_window(&mainWin, screenB);
    hiddenView->notifyScreenChangedForTesting();
    Ravel::DisplayMetadataSnapshot screenBMode3 = screenB;
    screenBMode3.refresh_rate = 120.0;
    screenBMode3.device_pixel_ratio = 1.75;
    reg.set_simulated_screen_for_window(&mainWin, screenBMode3);
    hiddenView->notifyRefreshRateChangedForTesting();
    hiddenView->notifyScreenScaleChangedForTesting();

    check(hiddenView->displayMetadataSyncCountForTesting() == syncsWhileHidden,
        "hidden/sleeping tab receives ZERO display-metadata IPC during screen/rate/scale changes");
    check(approx(hiddenView->pageViewPtr()->maximum_frames_per_second(), 164.9),
        "hidden/sleeping tab retains previous rate without waking while hidden");

    hiddenView->setVisible(true);
    check(hiddenView->displayMetadataSyncCountForTesting() == syncsWhileHidden + 1,
        "hidden tab syncs display metadata once when woken/shown");
    check(approx(hiddenView->pageViewPtr()->maximum_frames_per_second(), 120.0)
            && hiddenView->pageViewPtr()->display_id() == Optional<u64>(102ULL)
            && approx(hiddenView->pageViewPtr()->device_pixel_ratio(), 1.75),
        "woken tab immediately catches up to current monitor rate (120.0 Hz, id=102) and scale (1.75x)",
        QStringLiteral("got hz=%1 dpr=%2")
            .arg(hiddenView->pageViewPtr()->maximum_frames_per_second())
            .arg(hiddenView->pageViewPtr()->device_pixel_ratio()));

    // 9. Unloaded / deferred tab never spawns a page view on screen or refresh-rate changes.
    auto* deferredView = new Ravel::RavelWebViewItem();
    deferredView->setParentItem(mainWin.contentItem());
    deferredView->setWidth(1280);
    deferredView->setHeight(800);
    deferredView->setSkipInitialStartPage(true);
    deferredView->setDeferredLoad(true);
    deferredView->setVisible(false);
    static_cast<QQmlParserStatus*>(deferredView)->componentComplete();

    reg.set_simulated_screen_for_window(&mainWin, screenA);
    deferredView->notifyScreenChangedForTesting();
    deferredView->notifyRefreshRateChangedForTesting();
    check(!deferredView->hasLivePageView(),
        "unloaded/deferred tab does not wake or spawn WebContent on screen/rate changes");

    deferredView->shutdown();
    if (auto const* page = hiddenView->pageViewPtr()) {
        for (int count : { 2000, 2001 }) {
            Vector<Web::HTML::SelectItem> items;
            for (int i = 0; i < count; ++i)
                items.append(Web::HTML::SelectItemSeparator {});
            page->on_request_select_dropdown({ 5, 5, 100, 20 }, 12.f, move(items));
            auto const menu = hiddenView->selectDropdown();
            check(hiddenView->selectDropdownOpen() && menu.value(QStringLiteral("items")).toList().size() == 2000
                    && menu.value(QStringLiteral("capped")) == QVariant(count > 2000),
                count == 2000 ? "exactly 2000 select rows fit without truncation" : "overlong select menus are capped at 2000 rows");
            hiddenView->dismissSelectDropdown();
        }
        Web::HTML::SelectItemOptionGroup group;
        for (u32 id = 1; id <= 2000; ++id)
            group.items.append(Web::HTML::SelectItemOption { .id = id });
        Vector<Web::HTML::SelectItem> items;
        items.append(move(group));
        page->on_request_select_dropdown({ 5, 5, 100, 20 }, 12.f, move(items));
        auto const menu = hiddenView->selectDropdown();
        auto const rows = menu.value(QStringLiteral("items")).toList();
        check(hiddenView->selectDropdownOpen() && menu.value(QStringLiteral("capped")).toBool()
                && rows.size() == 2000 && rows.first().toMap().value(QStringLiteral("type")) == QStringLiteral("group")
                && rows.last().toMap().value(QStringLiteral("id")).toInt() == 1999,
            "group headings and options share the 2000-row select limit");
        hiddenView->dismissSelectDropdown();
        hiddenView->setPipHosted(true);
        bool denied = false;
        page->on_request_paste_confirmation([&](bool allow) { denied = !allow; });
        page->on_fullscreen_window();
        check(denied && !hiddenView->htmlFullscreen(), "picture in picture refuses paste and fullscreen");
        hiddenView->setPipHosted(false);
    }
    hiddenView->shutdown();
    peekView->shutdown();
    mainView->shutdown();
    delete deferredView;
    delete hiddenView;
    delete peekView;
    delete mainView;

    reg.clear_all_simulated_screens();
}

}

int main(int argc, char* argv[])
{
    ::signal(SIGPIPE, SIG_IGN);

    QTemporaryDir sandbox;
    if (!sandbox.isValid()) {
        std::cerr << "FAIL could not create temporary sandbox directory\n";
        return 1;
    }
    auto makeSubdir = [&](char const* name) {
        QString const p = sandbox.filePath(QString::fromLatin1(name));
        QDir().mkpath(p);
        return p.toUtf8();
    };
    qputenv("HOME", makeSubdir("home"));
    qputenv("XDG_CONFIG_HOME", makeSubdir("config"));
    qputenv("XDG_DATA_HOME", makeSubdir("data"));
    qputenv("XDG_STATE_HOME", makeSubdir("state"));
    qputenv("XDG_CACHE_HOME", makeSubdir("cache"));
    qputenv("XDG_RUNTIME_DIR", makeSubdir("run"));
    qputenv("DBUS_SESSION_BUS_ADDRESS", "disabled:");
    qputenv("RAVEL_DISABLE_MPRIS", "1");
    qputenv("RAVEL_DISABLE_HYPRLAND_PIP_IPC", "1");
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");

    QApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("RavelDisplayMetadataTests"));

    test_sanitization_and_registry();
    check(Ravel::clean_hover_url(QStringLiteral("https://user:secret@example.test/\u202ehi\u061c\u0080"))
            == QStringLiteral("https://example.test/hi"), "hover strips credentials and direction controls");
    check(Ravel::valid_dma_buf_plane(10, 10, 0x34325241, 40, 1, 401)
            && !Ravel::valid_dma_buf_plane(10, 10, 0x34325241, 40, 1, 400)
            && !Ravel::valid_dma_buf_plane(16385, 10, 0x34325241, 40, 1, 401)
            && !Ravel::valid_dma_buf_plane(10, 10, 0, 40, 1, 401)
            && !Ravel::valid_dma_buf_plane(10, 10, 0x34325241, 0, 0, 0),
        "dma-buf layout checks format, dimensions, pitch and final byte");
    {
        Ravel::RavelWebViewItem privateView;
        privateView.setPrivateSession(true);
        auto const hints = privateView.inputMethodQuery(Qt::ImHints).value<Qt::InputMethodHints>();
        check(hints.testFlag(Qt::ImhHiddenText) && hints.testFlag(Qt::ImhSensitiveData)
                && hints.testFlag(Qt::ImhNoPredictiveText) && hints.testFlag(Qt::ImhNoAutoUppercase),
            "a private view requests sensitive input even before loading");
    }

    auto libexecOrError = Ravel::RavelWebApplication::resolve_ladybird_libexec_dir();
    if (libexecOrError.is_error()) {
        std::cerr << "FAIL resolve_ladybird_libexec_dir: "
                  << libexecOrError.error().string_literal().characters_without_null_termination() << '\n';
        return 1;
    }

    char arg0[] = "ravel-display-metadata-tests";
    char tempProfile[] = "--temporary-profile";
    char* syntheticArgv[2] = { arg0, tempProfile };
    Vector<AK::StringView> argViews;
    argViews.append(AK::StringView(syntheticArgv[0], std::strlen(syntheticArgv[0])));
    argViews.append(AK::StringView(syntheticArgv[1], std::strlen(syntheticArgv[1])));
    Main::Arguments engineArgs {
        .argc = 2,
        .argv = syntheticArgv,
        .strings = argViews.span(),
    };

    auto webAppOrError = Ravel::RavelWebApplication::create(
        engineArgs,
        libexecOrError.release_value(),
        Ravel::RavelWebApplication::EventLoopMode::QtGui,
        Ravel::RavelWebApplication::ProcessCoordination::Isolated);
    if (webAppOrError.is_error()) {
        std::cerr << "FAIL RavelWebApplication::create: "
                  << webAppOrError.error().string_literal().characters_without_null_termination() << '\n';
        return 1;
    }
    auto webApp = webAppOrError.release_value();

    test_webview_screen_metadata_lifecycle();

    if (g_failed > 0) {
        std::cerr << g_failed << " display metadata test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all per-screen display metadata checks passed\n";
    return 0;
}
