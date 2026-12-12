#include "config/RavelConfig.h"
#include "engine/GlassBridge.h"
#include "engine/HoverOverlayRenderer.h"
#include "model/TabManager.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <cmath>
#include <iostream>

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

void test_tab_creation_switching_and_closing()
{
    Ravel::TabManager manager;
    check(manager.rowCount() == 0 && manager.activeTabId() == -1,
        "TabManager starts empty with activeTabId == -1");

    int const t1 = manager.createTab(QStringLiteral("https://example.com"), true);
    check(manager.rowCount() == 1 && manager.activeTabId() == t1 && manager.activeIndex() == 0,
        "createTab creates first tab and activates it");
    check(manager.activeUrl() == QStringLiteral("https://example.com"),
        "activeUrl reflects initial URL of first tab");

    int const t2 = manager.createTab(QStringLiteral("https://nixos.org"), false);
    check(manager.rowCount() == 2 && manager.activeTabId() == t1 && manager.indexOfTab(t2) == 1,
        "createTab(..., activate=false) keeps existing tab active");

    int const t3 = manager.createTab(QStringLiteral("https://ladybird.org"), true);
    check(manager.rowCount() == 3 && manager.activeTabId() == t3 && manager.activeIndex() == 2,
        "createTab(..., activate=true) switches active tab to newly created tab");

    // Cycle next wraps from last -> first; cycle previous wraps from first -> last.
    manager.cycleNextTab();
    check(manager.activeTabId() == t1, "cycleNextTab wraps from last tab to first tab");
    manager.cyclePreviousTab();
    check(manager.activeTabId() == t3, "cyclePreviousTab wraps from first tab to last tab");

    // Activate middle tab, then close it -> adjacent next tab becomes active.
    check(manager.activateTab(t2) && manager.activeTabId() == t2, "activateTab switches to tab 2");
    check(manager.closeTab(t2) && manager.rowCount() == 2, "closeTab removes tab 2");
    check(manager.activeTabId() == t3, "closing active middle tab activates adjacent next tab");

    // Closing an inactive tab preserves the active tab.
    check(manager.closeTab(t1) && manager.rowCount() == 1 && manager.activeTabId() == t3,
        "closing inactive tab keeps active tab unchanged");

    // Closing the last remaining tab creates a fresh welcome tab.
    check(manager.closeTab(t3) && manager.rowCount() == 1 && manager.activeTabId() != t3,
        "closing last remaining tab spawns a fresh welcome tab");
    check(manager.activeUrl().isEmpty() && manager.activeTitle() == QStringLiteral("New Tab"),
        "fresh welcome tab after last close has empty URL and New Tab title");
}

void test_middle_click_smart_placement()
{
    Ravel::TabManager manager;
    int const pinned = manager.createTab(QStringLiteral("https://mail.example.com"), true);
    manager.setTabPinned(pinned, true);
    manager.setTabGroup(pinned, QStringLiteral("pinned-mail"));

    int const a = manager.createTab(QStringLiteral("https://news.ycombinator.com"), true);
    manager.setTabGroup(a, QStringLiteral("today-research"));
    int const d = manager.createTab(QStringLiteral("https://tail.example.com"), false);

    // Three background middle-clicks from tab A should insert in Firefox reading order:
    // pinned, A, B, C, E, D — all inheriting A's groupId and staying in background.
    int const b = manager.openUrlFromSource(QStringLiteral("https://b.example.com"), false, a);
    int const c = manager.openUrlFromSource(QStringLiteral("https://c.example.com"), false, a);
    int const e = manager.openUrlFromSource(QStringLiteral("https://e.example.com"), false, a);

    check(manager.activeTabId() == a, "background middle-click leaves source tab active");
    check(manager.indexOfTab(pinned) == 0
            && manager.indexOfTab(a) == 1
            && manager.indexOfTab(b) == 2
            && manager.indexOfTab(c) == 3
            && manager.indexOfTab(e) == 4
            && manager.indexOfTab(d) == 5,
        "middle-click spawns tabs directly below source in reading order");

    auto const* tabB = manager.tabById(b);
    auto const* tabC = manager.tabById(c);
    check(tabB && tabB->groupId == QStringLiteral("today-research")
            && tabC && tabC->groupId == QStringLiteral("today-research"),
        "middle-click spawned tabs inherit source Today group");

    // Middle-click from a Pinned tab goes to top of Today (right after pinned tabs),
    // and does NOT inherit the pinned folder.
    int const fromPinned = manager.openUrlFromSource(QStringLiteral("https://doc.example.com"), false, pinned);
    check(manager.indexOfTab(fromPinned) == 1,
        "middle-click from pinned tab inserts at top of Today (after pinned tabs)");
    auto const* tabFromPinned = manager.tabById(fromPinned);
    check(tabFromPinned && tabFromPinned->groupId.isEmpty() && !tabFromPinned->isPinned,
        "middle-click from pinned tab does not inherit pinned group or pinned flag");
}

void test_url_host_helpers()
{
    check(Ravel::TabManager::displayHostForUrl(QStringLiteral("https://www.nullbee.com/f/RAV-25"))
            == QStringLiteral("nullbee.com"),
        "displayHostForUrl strips scheme, path, and www. prefix");
    check(Ravel::TabManager::displayHostForUrl(QStringLiteral("https://news.ycombinator.com/item?id=1"))
            == QStringLiteral("news.ycombinator.com"),
        "displayHostForUrl preserves non-www subdomains");
    check(Ravel::TabManager::displayHostForUrl(QStringLiteral("about:blank")).isEmpty(),
        "displayHostForUrl returns empty string for about:blank");
    check(Ravel::TabManager::isUrlInsecure(QStringLiteral("http://example.com")),
        "isUrlInsecure detects http:// URLs");
    check(!Ravel::TabManager::isUrlInsecure(QStringLiteral("https://example.com")),
        "isUrlInsecure returns false for https:// URLs");
}

void test_ravel_config_defaults_and_toml_loading()
{
    Ravel::RavelConfig cfg(false);
    cfg.setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/true);

    // Verify Mac-Ardia spec defaults & Erik's 3 locked choices.
    check(cfg.density() == QStringLiteral("default"), "RavelConfig default density is default");
    check(cfg.darkMode(), "RavelConfig defaults to darkMode == true");
    check(cfg.glassMode() == QStringLiteral("auto"), "RavelConfig default glassMode is auto");
    check(cfg.glassAvailable(), "RavelConfig glassAvailable is true when compositor supports blur");
    check(cfg.glassColor() == QColor(QStringLiteral("#1E1D22")), "RavelConfig default glassColor is #1E1D22");
    check(std::abs(cfg.glassOpacity() - 0.78) < 0.001, "RavelConfig default glassOpacity is 0.78");
    check(cfg.accent() == QColor(QStringLiteral("#7AA2F7")), "RavelConfig default accent is #7AA2F7");
    check(cfg.sidebarWidth() == 308, "RavelConfig default sidebarWidth is 308");
    check(!cfg.sidebarCollapsed(), "RavelConfig default sidebarCollapsed is false");
    check(cfg.sidebarSide() == QStringLiteral("left"), "RavelConfig default sidebarSide is left");
    check(cfg.newTabPosition() == QStringLiteral("bottom"),
        "RavelConfig default newTabPosition is bottom (locked choice 1)");
    check(cfg.stackPopoverTrigger() == QStringLiteral("click"),
        "RavelConfig default stackPopoverTrigger is click (locked choice 2)");
    check(cfg.collapsedGroupShows() == QStringLiteral("active-and-loaded"),
        "RavelConfig default collapsedGroupShows is active-and-loaded (locked choice 3)");
    check(cfg.windowControls() == QStringLiteral("auto"), "RavelConfig default windowControls is auto");
    check(cfg.effectiveWindowControls() == QStringLiteral("none"),
        "RavelConfig auto windowControls resolves to none on tiling WM");
    check(cfg.windowInset() == 6, "RavelConfig default windowInset is 6");
    check(cfg.windowRadius() == 10, "RavelConfig default windowRadius is 10");
    check(cfg.motionMode() == QStringLiteral("full"), "RavelConfig default motionMode is full");

    // Parse full TOML strings including hex colors with '#' inside quotes.
    QString const configToml = QStringLiteral(R"TOML(
# User config comment
[sidebar]
side = "right"
width = 290
collapsed = true
density = "compact"
new_tab_position = "top"
stack_popover_trigger = "hover"

[window]
controls = "left"
glass = "off"
inset = 8
radius = 12

[tabs]
collapsed_group_shows = "active"

[motion]
mode = "reduced"
)TOML");

    QString const themeToml = QStringLiteral(R"TOML(
mode = "light"

[colors]
glass = "#F3F2F5" # inline comment after hex color
glass_opacity = 0.85
accent = "#3D6FE0"

[font]
family = "Inter Variable"
)TOML");

    check(cfg.loadFromTomlStrings(configToml, themeToml) && cfg.lastConfigValid(),
        "valid TOML config parses cleanly");
    check(cfg.sidebarSide() == QStringLiteral("right"), "TOML parses sidebar.side");
    check(cfg.sidebarWidth() == 290, "TOML parses sidebar.width");
    check(cfg.sidebarCollapsed(), "TOML parses sidebar.collapsed");
    check(cfg.density() == QStringLiteral("compact"), "TOML parses sidebar.density");
    check(cfg.newTabPosition() == QStringLiteral("top"), "TOML parses sidebar.new_tab_position");
    check(cfg.stackPopoverTrigger() == QStringLiteral("hover"), "TOML parses sidebar.stack_popover_trigger");
    check(cfg.windowControls() == QStringLiteral("left") && cfg.effectiveWindowControls() == QStringLiteral("left"),
        "TOML parses window.controls override");
    check(cfg.glassMode() == QStringLiteral("off") && !cfg.glassAvailable(),
        "TOML window.glass = off disables glassAvailable");
    check(cfg.windowInset() == 8 && cfg.windowRadius() == 12, "TOML parses window inset and radius");
    check(cfg.collapsedGroupShows() == QStringLiteral("active"), "TOML parses tabs.collapsed_group_shows");
    check(cfg.motionMode() == QStringLiteral("reduced"), "TOML parses motion.mode");
    check(!cfg.darkMode(), "theme.toml mode = light sets darkMode == false");
    check(cfg.glassColor() == QColor(QStringLiteral("#F3F2F5")),
        "theme.toml parses #hex color without stripping as TOML comment");
    check(std::abs(cfg.glassOpacity() - 0.85) < 0.001, "theme.toml parses glass_opacity");
    check(cfg.accent() == QColor(QStringLiteral("#3D6FE0")), "theme.toml parses accent color");
    check(cfg.fontFamily() == QStringLiteral("Inter Variable"), "theme.toml parses font.family");

    // Verify loading from disk with include directive & missing file safety.
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "QTemporaryDir created for file loading test");
    if (tempDir.isValid()) {
        QString const missingCfg = tempDir.filePath(QStringLiteral("missing-config.toml"));
        QString const missingTheme = tempDir.filePath(QStringLiteral("missing-theme.toml"));
        cfg.loadFromPaths(missingCfg, missingTheme, false);
        check(cfg.sidebarWidth() == 308 && cfg.darkMode(),
            "loadFromPaths falls back cleanly to defaults when files are absent");

        QString const includedTheme = tempDir.filePath(QStringLiteral("palette.toml"));
        {
            QFile f(includedTheme);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text))
                f.write("[colors]\naccent = \"#9ECE6A\"\n");
        }
        QString const mainTheme = tempDir.filePath(QStringLiteral("theme.toml"));
        {
            QFile f(mainTheme);
            if (f.open(QIODevice::WriteOnly | QIODevice::Text))
                f.write("include = \"palette.toml\"\n");
        }
        cfg.loadFromPaths(missingCfg, mainTheme, false);
        check(cfg.accent() == QColor(QStringLiteral("#9ECE6A")),
            "theme.toml supports relative include = \"...\" files");
    }

    // Verify shared config fixtures match Rust ravel-ipc schema and validation bounds 100%.
    QString const fixturesDir = QStringLiteral(RAVEL_REPO_ROOT_DIR "/tests/fixtures");
    cfg.loadFromPaths(fixturesDir + QStringLiteral("/config-valid.toml"), QString(), false);
    check(cfg.lastConfigValid(), "shared config-valid.toml passes RavelConfig validation");
    check(cfg.chromeMode() == QStringLiteral("sidebar"), "shared fixture parses [chrome] mode");
    check(cfg.sidebarSide() == QStringLiteral("right"), "shared fixture parses [sidebar] side");
    check(cfg.sidebarWidth() == 290, "shared fixture parses [sidebar] width");
    check(cfg.sidebarCollapsed(), "shared fixture parses [sidebar] collapsed");
    check(cfg.density() == QStringLiteral("compact"), "shared fixture parses [sidebar] density");
    check(cfg.newTabPosition() == QStringLiteral("top"), "shared fixture parses [sidebar] new_tab_position");
    check(cfg.stackPopoverTrigger() == QStringLiteral("hover"), "shared fixture parses [sidebar] stack_popover_trigger");
    check(cfg.windowControls() == QStringLiteral("left"), "shared fixture parses [window] controls");
    check(cfg.glassMode() == QStringLiteral("off") && !cfg.glassAvailable(), "shared fixture parses [window] glass = off");
    check(cfg.windowInset() == 8 && cfg.windowRadius() == 12, "shared fixture parses [window] inset and radius");
    check(cfg.collapsedGroupShows() == QStringLiteral("active"), "shared fixture parses [tabs] collapsed_group_shows");
    check(cfg.motionMode() == QStringLiteral("reduced"), "shared fixture parses [motion] mode");

    // Shared invalid fixture (top-level chrome key + out-of-range bounds) is rejected and falls back to safe defaults.
    cfg.loadFromPaths(fixturesDir + QStringLiteral("/config-invalid.toml"), QString(), false);
    check(!cfg.lastConfigValid() && !cfg.lastConfigError().isEmpty(),
        "shared config-invalid.toml is rejected by RavelConfig");
    check(cfg.sidebarWidth() == 308 && cfg.windowInset() == 6 && cfg.chromeMode() == QStringLiteral("sidebar"),
        "rejected config-invalid.toml falls back cleanly to safe defaults");

    // Shared invalid-bounds fixture (width=999, inset=64) is rejected and falls back to safe defaults.
    cfg.loadFromPaths(fixturesDir + QStringLiteral("/config-invalid-bounds.toml"), QString(), false);
    check(!cfg.lastConfigValid() && cfg.lastConfigError().contains(QStringLiteral("sidebar.width")),
        "shared config-invalid-bounds.toml rejects out-of-range sidebar.width");
    check(cfg.sidebarWidth() == 308 && cfg.windowInset() == 6,
        "rejected config-invalid-bounds.toml falls back cleanly to safe defaults");

    // Direct checks for top-level chrome key vs [chrome] mode and negative/excessive window.inset.
    check(!cfg.loadFromTomlStrings(QStringLiteral("chrome = \"none\"\n")),
        "RavelConfig rejects top-level chrome = \"none\" (matches ravel-ipc deny_unknown_fields)");
    check(cfg.loadFromTomlStrings(QStringLiteral("[chrome]\nmode = \"none\"\n"))
            && cfg.chromeMode() == QStringLiteral("none"),
        "RavelConfig accepts [chrome] mode = \"none\"");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[window]\ninset = 33\n")),
        "RavelConfig rejects window.inset > 32");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[window]\ninset = -1\n")),
        "RavelConfig rejects negative window.inset");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\nwidth = 219\n")),
        "RavelConfig rejects sidebar.width < 220");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\nwidth = 421\n")),
        "RavelConfig rejects sidebar.width > 420");

    // Strict case-sensitivity parity with Rust ravel-ipc serde parser (RAV-25 nit).
    check(!cfg.loadFromTomlStrings(QStringLiteral("[Sidebar]\nwidth = 280\n")),
        "RavelConfig rejects uppercase section [Sidebar]");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\nDensity = \"compact\"\n")),
        "RavelConfig rejects uppercase key Density");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\ndensity = \"Compact\"\n")),
        "RavelConfig rejects uppercase enum value Compact");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[sidebar]\ncollapsed = TRUE\n")),
        "RavelConfig rejects uppercase boolean TRUE");
    check(!cfg.loadFromTomlStrings(QStringLiteral("[window]\nglass = \"Off\"\n")),
        "RavelConfig rejects uppercase window.glass enum Off");
}

void test_glass_bridge_policies()
{
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("Hyprland"), QString(), false, false, false),
        "GlassBridge detects Hyprland as tiling desktop");
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("sway"), QString(), false, false, false),
        "GlassBridge detects sway as tiling desktop");
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("niri"), QString(), false, false, false),
        "GlassBridge detects niri as tiling desktop");
    check(Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("GNOME"), QString(), true, false, false),
        "GlassBridge detects HYPRLAND_INSTANCE_SIGNATURE as tiling desktop");
    check(!Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("GNOME"), QStringLiteral("gnome"), false, false, false),
        "GlassBridge detects GNOME as floating desktop");
    check(!Ravel::GlassBridge::isTilingDesktopForEnv(QStringLiteral("KDE"), QStringLiteral("plasma"), false, false, false),
        "GlassBridge detects KDE Plasma as floating desktop");

    check(Ravel::GlassBridge::resolveWindowControls(QStringLiteral("auto"), true) == QStringLiteral("none"),
        "auto window controls resolve to none on tiling desktops");
    check(Ravel::GlassBridge::resolveWindowControls(QStringLiteral("auto"), false) == QStringLiteral("right"),
        "auto window controls resolve to right on floating desktops");
    check(Ravel::GlassBridge::resolveWindowControls(QStringLiteral("left"), true) == QStringLiteral("left"),
        "explicit left window controls override tiling auto");

    check(Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, false, true, false),
        "GlassBridge reports blur supported when ext_background_effect_v1 blur is active on Wayland");
    check(Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, false, false, true),
        "GlassBridge reports blur supported on Hyprland Wayland");
    check(!Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, false, false, false),
        "GlassBridge reports blur unsupported when neither active ext_background_effect_v1 nor Hyprland is present");
    check(!Ravel::GlassBridge::compositorBlurSupportedForCapabilities(false, false, true, true),
        "GlassBridge reports blur unsupported off Wayland");
    check(!Ravel::GlassBridge::compositorBlurSupportedForCapabilities(true, true, true, true),
        "GlassBridge reports blur unsupported on offscreen platform");

    check(!Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("auto"), true, true),
        "offscreen platform forces opaque fallback");
    check(!Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("off"), true, false),
        "glass = off forces opaque fallback");
    check(Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("auto"), true, false),
        "glass = auto enables glass when compositor supports blur");
    check(!Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("auto"), false, false),
        "glass = auto falls back to opaque when compositor lacks blur");
    check(Ravel::GlassBridge::resolveGlassAvailable(QStringLiteral("on"), false, false),
        "glass = on enables glass on non-offscreen platforms");
}

void test_huge_url_hover_pretruncation()
{
    QString const hugeDataUrl = QStringLiteral("data:text/html,") + QString(100000, QLatin1Char('x'));
    auto const img = Ravel::render_hover_preview_pill(hugeDataUrl, 320, 1.0);
    check(!img.isNull() && img.width() <= 320,
        "hover pill renderer safely pre-truncates huge >512-char URLs");
}

}

int main(int argc, char* argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    test_tab_creation_switching_and_closing();
    test_middle_click_smart_placement();
    test_url_host_helpers();
    test_ravel_config_defaults_and_toml_loading();
    test_glass_bridge_policies();
    test_huge_url_hover_pretruncation();

    if (failures > 0) {
        std::cerr << failures << " tabmodel/config test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all TabManager, RavelConfig, and GlassBridge tests passed\n";
    return 0;
}
