#include "config/PrivateFolders.h"
#include <QRegularExpression>
#include <QKeySequence>
#include "config/RavelConfig.h"

#include "config/RavelConfigInternal.h"
#include "config/SafeFileRead.h"
#include "config/TomlLite.h"
#include "config/TomlReader.h"

#include <QFileInfo>

#include <cmath>
#include <functional>
#include <limits>

namespace Ravel {

// Reading config.toml and theme.toml: every key is checked here, and what doesn't fit is refused or skipped
// with a warning. Nothing here touches the disk except loading theme files.

using namespace RavelConfigInternal;

bool RavelConfigInternal::allowedThemePath(QString const& path)
{
    auto const cache = QDir::homePath() + "/.cache";
    QStringList const roots { QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation),
        QDir::homePath() + "/.config", cache + "/wal", cache + "/matugen", "/nix/store" };
    auto const parent = QFileInfo(nearestExistingFolder(QFileInfo(path).absolutePath())).canonicalFilePath();
    auto const target = QFileInfo(path).canonicalFilePath();
    auto allowed = [&](QString const& location) {
        for (auto const& root : roots) {
            if (!root.isEmpty() && (location == root || location.startsWith(root + '/')))
                return true;
        }
        return false;
    };
    return !path.split('/').contains("..") && allowed(QDir::cleanPath(path)) && allowed(parent)
        && (target.isEmpty() ? !QFileInfo(path).isSymLink() : allowed(target) && QFileInfo(target).isFile());
}

namespace {

constexpr int kMaxThemeIncludeDepth = 4;
constexpr int kMaxTotalThemeIncludes = 16;

bool unsafeShortcut(QString const& value)
{
    static QRegularExpression const reserved("^(esc(ape)?|return|enter|space|tab|f11)$", QRegularExpression::CaseInsensitiveOption);
    auto const sequence = QKeySequence::fromString(value.trimmed(), QKeySequence::PortableText);
    return TomlLite::hasAsciiControlChars(value) || reserved.match(value.trimmed()).hasMatch()
        || sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown;
}

bool unsafeFont(QString const& family)
{
    static QRegularExpression const unsafe(QStringLiteral("[,:=\\\\\u202a-\u202e\u2066-\u2069]"));
    return family.size() > 128 || TomlLite::hasAsciiControlChars(family) || unsafe.match(family).hasMatch();
}

// The top-level sections of config.toml, in the same order as Rust's KNOWN_SECTION_FIELDS
// (crates/ravel-ipc/src/config.rs). Only these are walked into: a section missing here is skipped
// as unknown. ravel-config-parity-tests checks this list against Rust's
// (tests/fixtures/config-parity/known-sections.json).
QStringList const kKnownConfigSections = {
    QStringLiteral("chrome"),
    QStringLiteral("zero_chrome"),
    QStringLiteral("sidebar"),
    QStringLiteral("window"),
    QStringLiteral("theme"),
    QStringLiteral("appearance"),
    QStringLiteral("search"),
    QStringLiteral("tabs"),
    QStringLiteral("lifecycle"),
    QStringLiteral("palette"),
    QStringLiteral("actions"),
    QStringLiteral("credentials"),
    QStringLiteral("motion"),
    QStringLiteral("scrolling"),
    QStringLiteral("media"),
    QStringLiteral("peek"),
    QStringLiteral("fallback"),
    QStringLiteral("keys"),
    QStringLiteral("boosts"),
    QStringLiteral("vim"),
    QStringLiteral("reader"),
    QStringLiteral("workspaces"),
    QStringLiteral("rules"),
    QStringLiteral("privacy"),
    QStringLiteral("automation"),
};

// RAV-48 tab-kind sleep tables under [lifecycle].
QStringList const kLifecycleKindTables = {
    QStringLiteral("essentials"),
    QStringLiteral("pinned"),
    QStringLiteral("today"),
};

// RAV-57 C1/M2: typed accessors over the real TOML tree (config/TomlReader). Each one refuses a
// value of the wrong TOML type, as serde does for the Rust loader, so `enabled = "true"` or a table
// where a string belongs fails the file on both sides.
bool parse_quoted_toml_string(Toml::Value const& value, QString& out)
{
    if (!value.isString())
        return false;
    out = value.string;
    return true;
}

// The string itself, or a display form of a non-string (for error messages, and for enum checks a
// non-string can never pass).
QString unquote_toml_string(Toml::Value const& value)
{
    if (value.isString())
        return value.string;
    return QStringLiteral("<%1 %2>").arg(value.typeName(), value.display());
}

bool parse_toml_string_array(Toml::Value const& value, QStringList& out)
{
    if (!value.isArray())
        return false;
    QStringList result;
    result.reserve(value.items.size());
    for (Toml::Value const& item : value.items) {
        if (!item.isString())
            return false;
        result.append(item.string);
    }
    out = result;
    return true;
}

bool parse_toml_bool(Toml::Value const& value, bool& out)
{
    if (value.type != Toml::Value::Type::Boolean)
        return false;
    out = value.boolean;
    return true;
}

bool parse_toml_int(Toml::Value const& value, int& out)
{
    if (value.type != Toml::Value::Type::Integer)
        return false;
    if (value.integer < std::numeric_limits<int>::min() || value.integer > std::numeric_limits<int>::max())
        return false;
    out = static_cast<int>(value.integer);
    return true;
}

bool parse_toml_double(Toml::Value const& value, double& out)
{
    // serde reads a TOML integer into an f64 too (`line_height = 2`).
    if (value.type == Toml::Value::Type::Integer) {
        out = static_cast<double>(value.integer);
        return true;
    }
    if (value.type != Toml::Value::Type::Float || !std::isfinite(value.floating))
        return false;
    out = value.floating;
    return true;
}

using TomlVisitor = std::function<void(QString const& section, QString const& key, Toml::Value const& value)>;

// Walks a parsed TOML document the way the old line reader presented it: one visitor call per
// key, with `section` the dotted path of the table holding it. Every table is also passed to the
// visitor (so a table where a scalar belongs fails its type check, and empty tables still count);
// only tables for which `descend(path)` is true are walked into. Quoted keys, dotted keys and inline
// tables all arrive here in the same shape as `[section]` + `key = value`.
void walk_toml_table(
    Toml::Value const& table,
    QStringList& path,
    std::function<bool(QStringList const&)> const& descend,
    TomlVisitor const& visitor)
{
    QString const section = path.join(QLatin1Char('.'));
    for (auto const& [key, value] : table.entries) {
        visitor(section, key, value);
        if (!value.isTable())
            continue;
        path.append(key);
        if (descend(path))
            walk_toml_table(value, path, descend, visitor);
        path.removeLast();
    }
}

bool visit_toml_document(
    QString const& content,
    std::function<bool(QStringList const&)> const& descend,
    TomlVisitor const& visitor,
    QString* syntaxErrorOut)
{
    Toml::ParseResult const parsed = Toml::parse(content);
    if (!parsed.ok) {
        if (syntaxErrorOut)
            *syntaxErrorOut = parsed.error;
        return false;
    }
    QStringList path;
    walk_toml_table(parsed.root, path, descend, visitor);
    return true;
}

}

QStringList RavelConfig::knownConfigSections()
{
    return kKnownConfigSections;
}

bool RavelConfig::applyConfigToml(ConfigState& target, QString const& content, QString& errorOut, QStringList* warningsOut)
{
    bool sidebarSideExplicit = false;
    bool valid = true;

    auto fail = [&](QString const& msg) {
        if (valid) {
            valid = false;
            errorOut = msg;
        }
    };
    // RAV-6 / RAV-49: unknown sections and keys (written by a newer Ravel) are skipped with a
    // warning instead of invalidating the whole file, matching the Rust runtime loader. Wrong
    // types and out-of-range values for KNOWN keys still fail.
    auto unknown = [&](QString const& entry) {
        QString clean;
        clean.reserve(entry.size());
        for (QChar const ch : entry) {
            ushort const u = ch.unicode();
            if (u < 0x20 || (u >= 0x7f && u <= 0x9f) || ch.category() == QChar::Other_Format)
                continue;
            clean.append(ch);
        }
        if (warningsOut && !warningsOut->contains(clean))
            warningsOut->append(clean);
    };

    // Tables the schema has: the top-level sections, [lifecycle.<kind>], [automation.spaces] and
    // [automation.spaces.<id>]. Anything else that is a table is handed to the visitor as a value
    // (an unknown entry, or a type error where a scalar belongs), like the Rust loader does.
    auto descend = [](QStringList const& path) {
        if (path.size() == 1)
            return kKnownConfigSections.contains(path.at(0));
        if (path.size() == 2) {
            if (path.at(0) == QStringLiteral("lifecycle"))
                return kLifecycleKindTables.contains(path.at(1));
            if (path.at(0) == QStringLiteral("peek"))
                return path.at(1) == QStringLiteral("sites");
            return path.at(0) == QStringLiteral("automation") && path.at(1) == QStringLiteral("spaces");
        }
        if (path.size() == 3) {
            return path.at(0) == QStringLiteral("automation") && path.at(1) == QStringLiteral("spaces")
                && !path.at(2).contains(QLatin1Char('.'));
        }
        return false;
    };

    QString syntaxError;
    bool const parsedOk = visit_toml_document(
        content,
        descend,
        [&](QString const& section, QString const& key, Toml::Value const& rawValue) {
            if (!valid)
                return;

            if (section.isEmpty()) {
                if (kKnownConfigSections.contains(key)) {
                    if (!rawValue.isTable())
                        fail(QStringLiteral("[%1] must be a table, not a %2").arg(key, rawValue.typeName()));
                    return;
                }
                bool isSection = rawValue.isTable();
                for (Toml::Value const& item : rawValue.items)
                    isSection = isSection || item.isTable();
                unknown(isSection ? QLatin1Char('[') + key + QLatin1Char(']') : key);
                return;
            }

            if (section == QStringLiteral("chrome")) {
                if (key == "allow_custom_qml") {
                    if (!parse_toml_bool(rawValue, target.allowCustomQml))
                        fail(QStringLiteral("chrome.allow_custom_qml must be a boolean"));
                } else if (key == QStringLiteral("mode")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("sidebar") || v == QStringLiteral("none")
                        || v == QStringLiteral("compact") || v == QStringLiteral("top-bar")) {
                        target.chromeMode = (v == QStringLiteral("none")) ? QStringLiteral("none") : QStringLiteral("sidebar");
                    } else {
                        fail(QStringLiteral("invalid chrome.mode '%1'").arg(v));
                    }
                } else if (key == QStringLiteral("sidebar_position")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("left") || v == QStringLiteral("right")) {
                        if (!sidebarSideExplicit)
                            target.sidebarSide = v;
                    } else {
                        fail(QStringLiteral("invalid chrome.sidebar_position '%1'").arg(v));
                    }
                } else {
                    unknown(QStringLiteral("chrome.") + key);
                }
                return;
            }

            if (section == QStringLiteral("zero_chrome")) {
                if (key == QStringLiteral("command_bar")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("zero_chrome.command_bar must be a boolean"));
                    else
                        target.zeroChromeCommandBar = enabled;
                } else {
                    unknown(QStringLiteral("zero_chrome.") + key);
                }
                return;
            }

            if (section == QStringLiteral("sidebar")) {
                if (key == QStringLiteral("side")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("left") || v == QStringLiteral("right")) {
                        target.sidebarSide = v;
                        sidebarSideExplicit = true;
                    } else {
                        fail(QStringLiteral("invalid sidebar.side '%1'").arg(v));
                    }
                } else if (key == QStringLiteral("width")) {
                    int w = 0;
                    if (!parse_toml_int(rawValue, w) || w < 220 || w > 420) {
                        fail(QStringLiteral("sidebar.width must be between 220 and 420"));
                    } else {
                        target.sidebarWidth = w;
                        target.sidebarWidthExplicit = true;
                    }
                } else if (key == QStringLiteral("collapsed")) {
                    bool collapsed = false;
                    if (!parse_toml_bool(rawValue, collapsed)) {
                        fail(QStringLiteral("sidebar.collapsed must be a boolean"));
                    } else {
                        target.sidebarCollapsed = collapsed;
                        target.sidebarCollapsedExplicit = true;
                    }
                } else if (key == QStringLiteral("density")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("compact") || v == QStringLiteral("default") || v == QStringLiteral("comfortable"))
                        target.density = v;
                    else
                        fail(QStringLiteral("invalid sidebar.density '%1'").arg(v));
                } else if (key == QStringLiteral("new_tab_position")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("bottom") || v == QStringLiteral("top"))
                        target.newTabPosition = v;
                    else
                        fail(QStringLiteral("invalid sidebar.new_tab_position '%1'").arg(v));
                } else if (key == QStringLiteral("stack_popover_trigger")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("click") || v == QStringLiteral("hover"))
                        target.stackPopoverTrigger = v;
                    else
                        fail(QStringLiteral("invalid sidebar.stack_popover_trigger '%1'").arg(v));
                } else {
                    unknown(QStringLiteral("sidebar.") + key);
                }
                return;
            }

            if (section == QStringLiteral("window")) {
                if (key == QStringLiteral("controls")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("auto") || v == QStringLiteral("none")
                        || v == QStringLiteral("left") || v == QStringLiteral("right")) {
                        target.windowControls = v;
                    } else {
                        fail(QStringLiteral("invalid window.controls '%1'").arg(v));
                    }
                } else if (key == QStringLiteral("glass")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("auto") || v == QStringLiteral("on") || v == QStringLiteral("off"))
                        target.glassMode = v;
                    else
                        fail(QStringLiteral("invalid window.glass '%1'").arg(v));
                } else if (key == QStringLiteral("inset")) {
                    int inset = 0;
                    if (!parse_toml_int(rawValue, inset) || inset < 0 || inset > 32)
                        fail(QStringLiteral("window.inset must be between 0 and 32"));
                    else
                        target.windowInset = inset;
                } else if (key == QStringLiteral("radius")) {
                    int radius = 0;
                    if (!parse_toml_int(rawValue, radius) || radius < 0 || radius > 32)
                        fail(QStringLiteral("window.radius must be between 0 and 32"));
                    else
                        target.windowRadius = radius;
                } else {
                    unknown(QStringLiteral("window.") + key);
                }
                return;
            }

            if (section == QStringLiteral("theme")) {
                if (key == QStringLiteral("mode")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("system") && v != QStringLiteral("dark") && v != QStringLiteral("light"))) {
                        fail(QStringLiteral("invalid theme.mode '%1' (expected \"system\", \"dark\", or \"light\")").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.themeMode = v;
                        target.themeModeExplicitInConfig = true;
                    }
                } else if (key == QStringLiteral("accent")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("system") && !is_valid_hex_rgb(v))) {
                        fail(QStringLiteral("invalid theme.accent '%1' (expected \"system\" or \"#rrggbb\")").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.themeAccent = v;
                        target.themeAccentExplicitInConfig = true;
                    }
                } else if (key == QStringLiteral("glass_opacity")) {
                    double op = 0.0;
                    if (!parse_toml_double(rawValue, op) || op < 0.0 || op > 1.0)
                        fail(QStringLiteral("theme.glass_opacity must be between 0.0 and 1.0"));
                    else
                        target.themeGlassOpacity = op;
                } else if (key == QStringLiteral("glass_tint")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (!v.isEmpty() && !is_valid_hex_rgb(v))) {
                        fail(QStringLiteral("invalid theme.glass_tint '%1' (expected \"\" or \"#rrggbb\")").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.themeGlassTint = v;
                        target.themeGlassTintExplicitInConfig = true;
                    }
                } else if (key == QStringLiteral("font_family")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v))
                        fail(QStringLiteral("theme.font_family must be a string"));
                    else
                        target.themeFontFamily = v.trimmed();
                } else if (key == QStringLiteral("include")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v))
                        fail(QStringLiteral("theme.include must be a string"));
                    else
                        target.themeInclude = v.trimmed();
                } else {
                    unknown(QStringLiteral("theme.") + key);
                }
                return;
            }

            if (section == QStringLiteral("search")) {
                if (key == QStringLiteral("engine")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidSearchEngine(v))
                        fail(QStringLiteral("invalid search.engine '%1'").arg(v));
                    else
                        target.searchEngine = v;
                } else if (key == QStringLiteral("custom_url")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)) {
                        fail(QStringLiteral("search.custom_url must be a string"));
                    } else {
                        QString const trimmed = v.trimmed();
                        QString err;
                        if (!trimmed.isEmpty() && !isValidSearchCustomUrl(trimmed, &err))
                            fail(QStringLiteral("invalid search.custom_url '%1'").arg(trimmed));
                        else
                            target.searchCustomUrl = trimmed;
                    }
                } else {
                    unknown(QStringLiteral("search.") + key);
                }
                return;
            }

            if (section == QStringLiteral("tabs")) {
                if (key == QStringLiteral("collapsed_group_shows")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("active-and-loaded")
                        || v == QStringLiteral("active")
                        || v == QStringLiteral("none")) {
                        target.collapsedGroupShows = v;
                    } else {
                        fail(QStringLiteral("invalid tabs.collapsed_group_shows '%1'").arg(v));
                    }
                } else if (key == QStringLiteral("archive_after")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("12h")
                        || v == QStringLiteral("24h")
                        || v == QStringLiteral("7d")
                        || v == QStringLiteral("30d")
                        || v == QStringLiteral("never")) {
                        target.archiveAfter = v;
                    } else {
                        fail(QStringLiteral("invalid tabs.archive_after '%1'").arg(v));
                    }
                } else if (key == QStringLiteral("middle_click")) {
                    // Owned by the tabs schema; kept for backward compatibility (a string, as in Rust).
                    if (!rawValue.isString())
                        fail(QStringLiteral("tabs.middle_click must be a string"));
                } else if (key == QStringLiteral("close_button_behavior")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("unload-then-close") || v == QStringLiteral("close"))
                        target.closeButtonBehavior = v;
                    else
                        fail(QStringLiteral("invalid tabs.close_button_behavior '%1'").arg(v));
                } else if (key == QStringLiteral("show_close_on_active")) {
                    bool show = false;
                    if (!parse_toml_bool(rawValue, show))
                        fail(QStringLiteral("tabs.show_close_on_active must be a boolean"));
                    else
                        target.showCloseOnActive = show;
                } else if (key == QStringLiteral("essential_glow")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("favicon")
                            && v != QStringLiteral("workspace")
                            && v != QStringLiteral("os-theme")
                            && v != QStringLiteral("none"))) {
                        fail(QStringLiteral("invalid tabs.essential_glow '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.essentialGlow = v;
                    }
                } else if (key == QStringLiteral("link_open_position")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("below-active")
                            && v != QStringLiteral("bottom")
                            && v != QStringLiteral("top"))) {
                        fail(QStringLiteral("invalid tabs.link_open_position '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.linkOpenPosition = v;
                    }
                } else if (key == QStringLiteral("switch_on_middle_click")) {
                    bool enabled = false;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("tabs.switch_on_middle_click must be a boolean"));
                    else
                        target.switchOnMiddleClick = enabled;
                } else if (key == QStringLiteral("inherit_folder")) {
                    bool inherit = true;
                    if (!parse_toml_bool(rawValue, inherit))
                        fail(QStringLiteral("tabs.inherit_folder must be a boolean"));
                    else
                        target.inheritFolder = inherit;
                } else if (key == QStringLiteral("hover_cards")) {
                    bool hoverCards = true;
                    if (!parse_toml_bool(rawValue, hoverCards))
                        fail(QStringLiteral("tabs.hover_cards must be a boolean"));
                    else
                        target.tabHoverCards = hoverCards;
                } else if (key == QStringLiteral("new_tab_page")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("start-page")
                            && v != QStringLiteral("website")
                            && v != QStringLiteral("search-box"))) {
                        fail(QStringLiteral("invalid tabs.new_tab_page '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.newTabPage = v;
                    }
                } else if (key == QStringLiteral("new_tab_url")) {
                    QString v;
                    QString urlErr;
                    if (!parse_quoted_toml_string(rawValue, v)) {
                        fail(QStringLiteral("tabs.new_tab_url must be a string"));
                    } else {
                        QString const norm = normalizeNewTabUrl(v, &urlErr);
                        if (!urlErr.isEmpty())
                            fail(urlErr);
                        else
                            target.newTabUrl = norm;
                    }
                } else if (key == QStringLiteral("start_page_layout")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("search-only")
                            && v != QStringLiteral("search-and-shortcuts")
                            && v != QStringLiteral("full"))) {
                        fail(QStringLiteral("invalid tabs.start_page_layout '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.startPageLayout = v;
                    }
                } else if (key == QStringLiteral("start_page_shortcut_labels")) {
                    bool show = false;
                    if (!parse_toml_bool(rawValue, show))
                        fail(QStringLiteral("tabs.start_page_shortcut_labels must be a boolean"));
                    else
                        target.startPageShortcutLabels = show;
                } else if (key == QStringLiteral("start_page_shortcuts")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("essentials")
                            && v != QStringLiteral("custom")
                            && v != QStringLiteral("both"))) {
                        fail(QStringLiteral("invalid tabs.start_page_shortcuts '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.startPageShortcuts = v;
                    }
                } else {
                    unknown(QStringLiteral("tabs.") + key);
                }
                return;
            }

            if (section == QStringLiteral("lifecycle")) {
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("lifecycle.enabled must be a boolean"));
                    else
                        target.lifecycleEnabled = enabled;
                } else if (key == QStringLiteral("freeze_after")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("30s")
                            && v != QStringLiteral("1m")
                            && v != QStringLiteral("2m")
                            && v != QStringLiteral("5m")
                            && v != QStringLiteral("10m")
                            && v != QStringLiteral("30m")
                            && v != QStringLiteral("never"))) {
                        fail(QStringLiteral("invalid lifecycle.freeze_after '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.lifecycleFreezeAfter = v;
                    }
                } else if (key == QStringLiteral("discard_after")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("5m")
                            && v != QStringLiteral("15m")
                            && v != QStringLiteral("30m")
                            && v != QStringLiteral("1h")
                            && v != QStringLiteral("2h")
                            && v != QStringLiteral("never"))) {
                        fail(QStringLiteral("invalid lifecycle.discard_after '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.lifecycleDiscardAfter = v;
                        target.lifecycleDiscardAfterExplicit = true;
                    }
                } else if (key == QStringLiteral("psi_discard")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("lifecycle.psi_discard must be a boolean"));
                    else
                        target.lifecyclePsiDiscard = enabled;
                } else if (key == QStringLiteral("psi_level")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("some") && v != QStringLiteral("full"))) {
                        fail(QStringLiteral("invalid lifecycle.psi_level '%1' (expected \"some\" or \"full\")")
                                 .arg(unquote_toml_string(rawValue)));
                    } else {
                        target.lifecyclePsiLevel = v;
                    }
                } else if (key == QStringLiteral("psi_stall_ms")) {
                    int stallMs = 0;
                    if (!parse_toml_int(rawValue, stallMs) || stallMs < 20 || stallMs > 500)
                        fail(QStringLiteral("lifecycle.psi_stall_ms must be between 20 and 500"));
                    else
                        target.lifecyclePsiStallMs = stallMs;
                } else if (key == QStringLiteral("exempt_pinned")) {
                    bool exempt = true;
                    if (!parse_toml_bool(rawValue, exempt))
                        fail(QStringLiteral("lifecycle.exempt_pinned must be a boolean"));
                    else {
                        target.lifecycleExemptPinned = exempt;
                        target.lifecycleExemptPinnedExplicit = true;
                    }
                } else if (key == QStringLiteral("exempt_audio")) {
                    bool exempt = true;
                    if (!parse_toml_bool(rawValue, exempt))
                        fail(QStringLiteral("lifecycle.exempt_audio must be a boolean"));
                    else
                        target.lifecycleExemptAudio = exempt;
                } else if (key == QStringLiteral("notifications_doze")) {
                    bool doze = true;
                    if (!parse_toml_bool(rawValue, doze))
                        fail(QStringLiteral("lifecycle.notifications_doze must be a boolean"));
                    else
                        target.lifecycleNotificationsDoze = doze;
                } else if (key == QStringLiteral("memory_budget")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidMemoryBudget(v)) {
                        fail(QStringLiteral("invalid lifecycle.memory_budget '%1' (expected \"auto\", \"off\", or a size like \"2gb\" or \"1536mb\" between 512mb and 128gb)")
                                 .arg(unquote_toml_string(rawValue)));
                    } else {
                        target.lifecycleMemoryBudget = v;
                    }
                } else if (kLifecycleKindTables.contains(key)) {
                    if (!rawValue.isTable())
                        fail(QStringLiteral("lifecycle.%1 must be a table").arg(key));
                } else {
                    unknown(QStringLiteral("lifecycle.") + key);
                }
                return;
            }

            // RAV-48: [lifecycle.essentials], [lifecycle.pinned] (pinned and folder tabs), [lifecycle.today].
            if (section == QStringLiteral("lifecycle.essentials") || section == QStringLiteral("lifecycle.pinned")
                || section == QStringLiteral("lifecycle.today")) {
                QString* sleepField = &target.lifecycleTodaySleep;
                QString* unloadField = &target.lifecycleTodayUnloadAfter;
                if (section == QStringLiteral("lifecycle.essentials")) {
                    sleepField = &target.lifecycleEssentialsSleep;
                    unloadField = &target.lifecycleEssentialsUnloadAfter;
                } else if (section == QStringLiteral("lifecycle.pinned")) {
                    sleepField = &target.lifecyclePinnedSleep;
                    unloadField = &target.lifecyclePinnedUnloadAfter;
                }
                if (key == QStringLiteral("sleep")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v))
                        fail(QStringLiteral("%1.sleep must be a string (\"always-awake\", \"doze\", \"freeze\" or \"unload\")").arg(section));
                    else if (!isValidSleepLevel(v))
                        unknown(section + QStringLiteral(".sleep")); // a newer level: keep the default
                    else
                        *sleepField = v;
                } else if (key == QStringLiteral("unload_after")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v))
                        fail(QStringLiteral("%1.unload_after must be a string (\"<n>m\", \"<n>h\" or \"<n>d\")").arg(section));
                    else if (!isValidSleepDuration(v))
                        unknown(section + QStringLiteral(".unload_after")); // a newer form ("never", "30s"): keep the default
                    else
                        *unloadField = v;
                } else {
                    unknown(section + QLatin1Char('.') + key);
                }
                return;
            }

            if (section == QStringLiteral("palette")) {
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("palette.enabled must be a boolean"));
                    else
                        target.paletteEnabled = enabled;
                } else if (key == QStringLiteral("provider")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidPaletteProvider(v)) {
                        fail(QStringLiteral("invalid palette.provider '%1'").arg(unquote_toml_string(rawValue)));
                    } else {
                        target.paletteProvider = v;
                    }
                } else if (key == QStringLiteral("disable_builtin_when_external")) {
                    bool disable = true;
                    if (!parse_toml_bool(rawValue, disable))
                        fail(QStringLiteral("palette.disable_builtin_when_external must be a boolean"));
                    else
                        target.paletteDisableBuiltinWhenExternal = disable;
                } else if (key == QStringLiteral("shortcut")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || v.trimmed().isEmpty() || unsafeShortcut(v))
                        fail(QStringLiteral("palette.shortcut must be a non-empty string without control characters"));
                    else
                        target.paletteShortcut = v.trimmed();
                } else {
                    unknown(QStringLiteral("palette.") + key);
                }
                return;
            }

            if (section == QStringLiteral("actions")) {
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("actions.enabled must be a boolean"));
                    else
                        target.actionsEnabled = enabled;
                } else if (key == QStringLiteral("disabled")) {
                    QStringList rawIds;
                    if (!parse_toml_string_array(rawValue, rawIds)) {
                        fail(QStringLiteral("actions.disabled must be a string array"));
                    } else {
                        QStringList normalized;
                        normalized.reserve(rawIds.size());
                        for (QString const& item : rawIds) {
                            QString const trimmed = item.trimmed();
                            if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed)) {
                                fail(QStringLiteral("invalid actions.disabled entry '%1'").arg(item));
                                return;
                            }
                            if (!normalized.contains(trimmed))
                                normalized.append(trimmed);
                        }
                        target.actionsDisabled = normalized;
                    }
                } else {
                    unknown(QStringLiteral("actions.") + key);
                }
                return;
            }

            if (section == QStringLiteral("credentials")) {
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("credentials.enabled must be a boolean"));
                    else
                        target.credentialsEnabled = enabled;
                } else if (key == QStringLiteral("provider")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidCredentialsProvider(v))
                        fail(QStringLiteral("invalid credentials.provider '%1'").arg(unquote_toml_string(rawValue)));
                    else
                        target.credentialsProvider = v;
                } else if (key == QStringLiteral("inline_popup")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("credentials.inline_popup must be a boolean"));
                    else
                        target.credentialsInlinePopup = enabled;
                } else if (key == QStringLiteral("fill_totp")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("credentials.fill_totp must be a boolean"));
                    else
                        target.credentialsFillTotp = enabled;
                } else {
                    unknown(QStringLiteral("credentials.") + key);
                }
                return;
            }

            if (section == QStringLiteral("motion")) {
                if (key == QStringLiteral("mode")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (isValidMotionMode(v))
                        target.motionMode = v;
                    else
                        fail(QStringLiteral("invalid motion.mode '%1'").arg(v));
                } else if (key == QStringLiteral("bounce")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (isValidMotionBounce(v))
                        target.motionBounce = v;
                    else
                        fail(QStringLiteral("invalid motion.bounce '%1'").arg(v));
                } else {
                    unknown(QStringLiteral("motion.") + key);
                }
                return;
            }

            if (section == QStringLiteral("scrolling")) {
                if (key == QStringLiteral("smooth")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("scrolling.smooth must be a boolean"));
                    else
                        target.scrollingSmooth = enabled;
                } else {
                    unknown(QStringLiteral("scrolling.") + key);
                }
                return;
            }

            if (section == QStringLiteral("media")) {
                if (key == QStringLiteral("auto_pip")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("media.auto_pip must be a boolean"));
                    else
                        target.mediaAutoPip = enabled;
                } else if (key == QStringLiteral("mini_player")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("media.mini_player must be a boolean"));
                    else
                        target.mediaMiniPlayer = enabled;
                } else if (key == QStringLiteral("mpris")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("media.mpris must be a boolean"));
                    else
                        target.mediaMpris = enabled;
                } else if (key == QStringLiteral("hide_when_watching")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("media.hide_when_watching must be a boolean"));
                    else
                        target.mediaHideWhenWatching = enabled;
                } else if (key == QStringLiteral("playing_elsewhere") || key == QStringLiteral("paused_elsewhere")
                    || key == QStringLiteral("left_paused") || key == QStringLiteral("keep_paused")) {
                    // RAV-62: a value this version doesn't know (a newer Ravel's, or a typo) keeps the
                    // default with a warning, like the Rust loader; a non-string fails as usual.
                    if (!rawValue.isString()) {
                        fail(QStringLiteral("media.%1 must be a string").arg(key));
                    } else {
                        QString const v = unquote_toml_string(rawValue);
                        if (key == QStringLiteral("playing_elsewhere") && isValidMediaPlayingElsewhere(v))
                            target.mediaPlayingElsewhere = v;
                        else if (key == QStringLiteral("paused_elsewhere") && isValidMediaPausedElsewhere(v))
                            target.mediaPausedElsewhere = v;
                        else if (key == QStringLiteral("left_paused") && isValidMediaLeftPaused(v))
                            target.mediaLeftPaused = v;
                        else if (key == QStringLiteral("keep_paused") && isValidMediaKeepPaused(v))
                            target.mediaKeepPaused = v;
                        else
                            unknown(QStringLiteral("media.") + key);
                    }
                } else {
                    unknown(QStringLiteral("media.") + key);
                }
                return;
            }

            if (section == QStringLiteral("peek")) {
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("peek.enabled must be a boolean"));
                    else
                        target.peekEnabled = enabled;
                } else if (key == QStringLiteral("open_external_links_in_peek")) {
                    bool openExternal = true;
                    if (!parse_toml_bool(rawValue, openExternal))
                        fail(QStringLiteral("peek.open_external_links_in_peek must be a boolean"));
                    else
                        target.peekOpenExternalLinks = openExternal;
                } else if (key == QStringLiteral("new_tab_links")) {
                    bool newTabLinks = true;
                    if (!parse_toml_bool(rawValue, newTabLinks))
                        fail(QStringLiteral("peek.new_tab_links must be a boolean"));
                    else
                        target.peekNewTabLinks = newTabLinks;
                } else if (key == QStringLiteral("pinned_links")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidPeekLinkTarget(v))
                        fail(QStringLiteral("invalid peek.pinned_links '%1' (expected \"peek\" or \"normal\")").arg(unquote_toml_string(rawValue)));
                    else
                        target.peekPinnedLinks = v;
                } else if (key == QStringLiteral("tab_links")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidPeekLinkTarget(v))
                        fail(QStringLiteral("invalid peek.tab_links '%1' (expected \"peek\" or \"normal\")").arg(unquote_toml_string(rawValue)));
                    else
                        target.peekTabLinks = v;
                } else if (key == QStringLiteral("sites")) {
                    if (!rawValue.isTable())
                        fail(QStringLiteral("peek.sites must be a table"));
                } else {
                    unknown(QStringLiteral("peek.") + key);
                }
                return;
            }

            if (section == QStringLiteral("peek.sites")) {
                bool ok = false;
                QString const normalizedKey = normalizePeekSiteKey(key, &ok);
                if (!ok || normalizedKey != key) {
                    fail(QStringLiteral("invalid peek.sites key '%1' (expected lowercase domain, 'localhost', or IPv4)").arg(key));
                    return;
                }
                QString v;
                if (!parse_quoted_toml_string(rawValue, v) || !isValidPeekLinkTarget(v)) {
                    fail(QStringLiteral("invalid peek.sites.\"%1\" value '%2' (expected \"peek\" or \"normal\")")
                             .arg(key, unquote_toml_string(rawValue)));
                    return;
                }
                target.peekSiteOverrides.insert(normalizedKey, v);
                return;
            }

            if (section == QStringLiteral("fallback")) {
                if (key == QStringLiteral("browser")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || v.trimmed().isEmpty() || TomlLite::hasAsciiControlChars(v))
                        fail(QStringLiteral("fallback.browser must be a non-empty string"));
                    else
                        target.fallbackBrowser = v.trimmed();
                } else if (key == QStringLiteral("domains")) {
                    QStringList rawDomains;
                    if (!parse_toml_string_array(rawValue, rawDomains)) {
                        fail(QStringLiteral("fallback.domains must be a string array"));
                    } else {
                        QStringList normalized;
                        normalized.reserve(rawDomains.size());
                        for (QString const& item : rawDomains) {
                            bool ok = false;
                            QString const clean = normalizeFallbackDomainPattern(item, &ok);
                            if (!ok) {
                                fail(QStringLiteral("invalid fallback.domains pattern '%1'").arg(item));
                                return;
                            }
                            if (!normalized.contains(clean))
                                normalized.append(clean);
                        }
                        target.fallbackDomains = normalized;
                    }
                } else if (key == QStringLiteral("auto_redirect")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("fallback.auto_redirect must be a boolean"));
                    else
                        target.fallbackAutoRedirect = enabled;
                } else {
                    unknown(QStringLiteral("fallback.") + key);
                }
                return;
            }

            if (section == QStringLiteral("keys")) {
                QString* keyField = nullptr;
                if (key == QStringLiteral("toggle_sidebar"))
                    keyField = &target.toggleSidebarKey;
                else if (key == QStringLiteral("workspace_prev"))
                    keyField = &target.workspacePrevKey;
                else if (key == QStringLiteral("workspace_next"))
                    keyField = &target.workspaceNextKey;
                if (keyField || key == QStringLiteral("workspace_n")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || unsafeShortcut(key == "workspace_n" ? QString(v).replace("{n}", "1") : v))
                        fail(QStringLiteral("keys.%1 must be a string").arg(key));
                    else if (keyField && !v.trimmed().isEmpty())
                        *keyField = v.trimmed();
                } else {
                    unknown(QStringLiteral("keys.") + key);
                }
                return;
            }

            if (section == QStringLiteral("boosts")) {
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("boosts.enabled must be a boolean"));
                    else
                        target.boostsEnabled = enabled;
                } else if (key == QStringLiteral("allow_js")) {
                    bool allowJs = false;
                    if (!parse_toml_bool(rawValue, allowJs))
                        fail(QStringLiteral("boosts.allow_js must be a boolean"));
                    else
                        target.boostsAllowJs = allowJs;
                } else if (key == QStringLiteral("disabled_domains")) {
                    QStringList rawDomains;
                    if (!parse_toml_string_array(rawValue, rawDomains)) {
                        fail(QStringLiteral("boosts.disabled_domains must be a string array"));
                    } else {
                        QStringList normalized;
                        normalized.reserve(rawDomains.size());
                        for (QString const& item : rawDomains) {
                            bool ok = false;
                            QString const clean = normalizeBoostDomain(item, &ok);
                            if (!ok) {
                                fail(QStringLiteral("invalid boosts.disabled_domains entry '%1'").arg(item));
                                return;
                            }
                            if (!normalized.contains(clean))
                                normalized.append(clean);
                        }
                        target.boostsDisabledDomains = normalized;
                    }
                } else {
                    unknown(QStringLiteral("boosts.") + key);
                }
                return;
            }

            if (section == QStringLiteral("vim")) {
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("vim.enabled must be a boolean"));
                    else
                        target.vimEnabled = enabled;
                } else if (key == QStringLiteral("hint_chars")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)) {
                        fail(QStringLiteral("vim.hint_chars must be a string"));
                    } else {
                        bool ok = false;
                        QString const normalized = normalizeVimHintChars(v, &ok);
                        if (!ok)
                            fail(QStringLiteral("invalid vim.hint_chars '%1' (expected 4..=26 unique ASCII letters)").arg(v));
                        else
                            target.vimHintChars = normalized;
                    }
                } else {
                    unknown(QStringLiteral("vim.") + key);
                }
                return;
            }

            if (section == QStringLiteral("reader")) {
                if (key == QStringLiteral("theme")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("match") && v != QStringLiteral("light")
                            && v != QStringLiteral("dark") && v != QStringLiteral("sepia"))) {
                        fail(QStringLiteral("invalid reader.theme '%1' (expected \"match\", \"light\", \"dark\", or \"sepia\")")
                                 .arg(unquote_toml_string(rawValue)));
                    } else {
                        target.readerTheme = v;
                    }
                } else if (key == QStringLiteral("font")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v)
                        || (v != QStringLiteral("sans") && v != QStringLiteral("serif")
                            && v != QStringLiteral("mono"))) {
                        fail(QStringLiteral("invalid reader.font '%1' (expected \"sans\", \"serif\", or \"mono\")")
                                 .arg(unquote_toml_string(rawValue)));
                    } else {
                        target.readerFont = v;
                    }
                } else if (key == QStringLiteral("font_size")) {
                    int v = 18;
                    if (!parse_toml_int(rawValue, v) || v < 14 || v > 26)
                        fail(QStringLiteral("reader.font_size must be between 14 and 26"));
                    else
                        target.readerFontSize = v;
                } else if (key == QStringLiteral("max_width")) {
                    int v = 680;
                    if (!parse_toml_int(rawValue, v) || v < 560 || v > 840)
                        fail(QStringLiteral("reader.max_width must be between 560 and 840"));
                    else
                        target.readerMaxWidth = v;
                } else if (key == QStringLiteral("line_height")) {
                    double v = 1.65;
                    if (!parse_toml_double(rawValue, v) || v < 1.4 || v > 2.0)
                        fail(QStringLiteral("reader.line_height must be between 1.4 and 2.0"));
                    else
                        target.readerLineHeight = v;
                } else {
                    unknown(QStringLiteral("reader.") + key);
                }
                return;
            }

            if (section == QStringLiteral("rules")) {
                // RAV-48 step 5: switches for rules.toml. They live here, never in the rules file,
                // so a rules file can't turn on its own powers.
                if (key == QStringLiteral("enabled")) {
                    bool enabled = true;
                    if (!parse_toml_bool(rawValue, enabled))
                        fail(QStringLiteral("rules.enabled must be a boolean"));
                    else
                        target.rulesEnabled = enabled;
                } else if (key == QStringLiteral("allow_run")) {
                    bool allow = false;
                    if (!parse_toml_bool(rawValue, allow))
                        fail(QStringLiteral("rules.allow_run must be a boolean"));
                    else
                        target.rulesAllowRun = allow;
                } else if (key == QStringLiteral("editor")) {
                    QStringList argv;
                    bool ok = parse_toml_string_array(rawValue, argv);
                    for (QString const& arg : argv) {
                        if (TomlLite::hasAsciiControlChars(arg))
                            ok = false;
                    }
                    if (ok && !argv.isEmpty()) {
                        auto const program = QFileInfo(argv.first().trimmed()).fileName();
                        static QRegularExpression const interpreter(
                            QStringLiteral("^(?:sh|bash|dash|zsh|fish|env|python[0-9.]*|perl|ruby|node)$"));
                        if (program.isEmpty() || program.contains('{') || interpreter.match(program).hasMatch())
                            ok = false;
                    }
                    if (!ok)
                        fail(QStringLiteral("rules.editor must be a list of words like [\"code\", \"--goto\", \"{file}:{line}\"]"));
                    else
                        target.rulesEditor = argv;
                } else {
                    unknown(QStringLiteral("rules.") + key);
                }
                return;
            }

            if (section == QStringLiteral("workspaces")) {
                if (key == QStringLiteral("default_workspace")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v))
                        fail(QStringLiteral("workspaces.default_workspace must be a string"));
                    else if (v.trimmed().isEmpty())
                        fail(QStringLiteral("workspaces.default_workspace must not be empty"));
                } else {
                    unknown(QStringLiteral("workspaces.") + key);
                }
                return;
            }

            if (section == QStringLiteral("privacy")) {
                if (key == QStringLiteral("block_ads_and_trackers")) {
                    bool b = true;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("privacy.block_ads_and_trackers must be a boolean"));
                    else
                        target.privacyBlockAdsAndTrackers = b;
                } else if (key == QStringLiteral("hide_cookie_popups")) {
                    bool b = true;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("privacy.hide_cookie_popups must be a boolean"));
                    else
                        target.privacyHideCookiePopups = b;
                } else if (key == QStringLiteral("update_lists_daily")) {
                    bool b = false;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("privacy.update_lists_daily must be a boolean"));
                    else
                        target.privacyUpdateListsDaily = b;
                } else if (key == QStringLiteral("allowed_sites")) {
                    QStringList rawSites;
                    if (!parse_toml_string_array(rawValue, rawSites)) {
                        fail(QStringLiteral("privacy.allowed_sites must be a string array"));
                    } else {
                        QStringList normalized;
                        normalized.reserve(rawSites.size());
                        for (QString const& item : rawSites) {
                            bool siteOk = false;
                            QString const clean = normalizePrivacySitePattern(item, &siteOk);
                            if (!siteOk) {
                                fail(QStringLiteral("invalid privacy.allowed_sites entry '%1'").arg(item));
                                return;
                            }
                            if (!normalized.contains(clean))
                                normalized.append(clean);
                        }
                        target.privacyAllowedSites = normalized;
                    }
                } else {
                    unknown(QStringLiteral("privacy.") + key);
                }
                return;
            }

            if (section == QStringLiteral("automation")) {
                if (key == QStringLiteral("enabled")) {
                    bool b = false;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("automation.enabled must be a boolean"));
                    else
                        target.automationEnabled = b;
                } else if (key == QStringLiteral("automation_space_enabled")) {
                    bool b = true;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("automation.automation_space_enabled must be a boolean"));
                    else
                        target.automationSpaceEnabled = b;
                } else if (key == QStringLiteral("allow_agent_auth")) {
                    bool b = false;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("automation.allow_agent_auth must be a boolean"));
                    else
                        target.automationAllowAgentAuth = b;
                } else if (key == QStringLiteral("default_trust")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidAutomationTrust(v))
                        fail(QStringLiteral("invalid automation.default_trust '%1'").arg(unquote_toml_string(rawValue)));
                    else
                        target.automationDefaultTrust = v;
                } else if (key == QStringLiteral("upload_folders")) {
                    QStringList rawFolders;
                    if (!parse_toml_string_array(rawValue, rawFolders)) {
                        fail(QStringLiteral("automation.upload_folders must be a string array"));
                    } else {
                        QStringList normalized;
                        normalized.reserve(rawFolders.size());
                        for (QString const& item : rawFolders) {
                            bool folderOk = false;
                            QString const cleanFolder = normalizeAutomationUploadFolderPattern(item, &folderOk);
                            if (!folderOk) {
                                fail(QStringLiteral("invalid automation.upload_folders entry '%1'").arg(item));
                                return;
                            }
                            if (!normalized.contains(cleanFolder))
                                normalized.append(cleanFolder);
                        }
                        target.automationUploadFolders = normalized;
                    }
                } else if (key == QStringLiteral("spaces")) {
                    if (!rawValue.isTable())
                        fail(QStringLiteral("automation.spaces must be a table"));
                } else {
                    unknown(QStringLiteral("automation.") + key);
                }
                return;
            }

            // [automation.spaces.<id>] itself: every Space key must be a table with a clean id, even
            // an empty one (Rust: `BTreeMap<String, SpaceAutomationConfig>` + validate()).
            if (section == QStringLiteral("automation.spaces")) {
                bool keyOk = false;
                QString const cleanSpaceKey = normalizeSpaceAutomationKey(key, &keyOk);
                if (!keyOk || cleanSpaceKey != key) {
                    fail(QStringLiteral("invalid automation space key '%1' (expected lowercase ASCII [a-z0-9_-])").arg(key));
                    return;
                }
                if (!rawValue.isTable()) {
                    fail(QStringLiteral("automation.spaces.%1 must be a table").arg(key));
                    return;
                }
                target.automationSpaces[cleanSpaceKey];
                return;
            }

            if (section.startsWith(QStringLiteral("automation.spaces."))) {
                QString const rawSpaceKey = section.mid(QStringLiteral("automation.spaces.").size());
                bool keyOk = false;
                QString const cleanSpaceKey = normalizeSpaceAutomationKey(rawSpaceKey, &keyOk);
                if (!keyOk || cleanSpaceKey != rawSpaceKey) {
                    fail(QStringLiteral("invalid automation space key '%1' (expected lowercase ASCII [a-z0-9_-])").arg(rawSpaceKey));
                    return;
                }
                SpaceAutomationPolicy& policy = target.automationSpaces[cleanSpaceKey];
                if (key == QStringLiteral("trust")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidAutomationTrust(v))
                        fail(QStringLiteral("invalid automation.spaces.%1.trust '%2'").arg(cleanSpaceKey, unquote_toml_string(rawValue)));
                    else
                        policy.trust = v;
                } else if (key == QStringLiteral("allow_agent_auth")) {
                    bool b = false;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("automation.spaces.%1.allow_agent_auth must be a boolean").arg(cleanSpaceKey));
                    else
                        policy.allowAgentAuth = b;
                } else if (key == QStringLiteral("shared_only")) {
                    if (!parse_toml_bool(rawValue, policy.sharedOnly))
                        fail(QStringLiteral("shared_only must be a boolean"));
                } else if (key == QStringLiteral("agent_mode")) {
                    QString choice;
                    if (!parse_quoted_toml_string(rawValue, choice) || !(policy.agentMode = parseAgentMode(choice)))
                        fail(QStringLiteral("Invalid agent mode"));
                } else if (key == QStringLiteral("allow_silent_upload")) {
                    if (!parse_toml_bool(rawValue, policy.allowSilentUpload))
                        fail(QStringLiteral("allow_silent_upload must be a boolean"));
                } else if (key == QStringLiteral("allowed_domains")) {
                    QStringList rawDomains;
                    if (!parse_toml_string_array(rawValue, rawDomains)) {
                        fail(QStringLiteral("automation.spaces.%1.allowed_domains must be a string array").arg(cleanSpaceKey));
                    } else {
                        QStringList normalized;
                        normalized.reserve(rawDomains.size());
                        for (QString const& item : rawDomains) {
                            bool domOk = false;
                            QString const cleanDom = normalizeAutomationDomainPattern(item, &domOk);
                            if (!domOk) {
                                fail(QStringLiteral("invalid automation.spaces.%1.allowed_domains entry '%2'").arg(cleanSpaceKey, item));
                                return;
                            }
                            if (!normalized.contains(cleanDom))
                                normalized.append(cleanDom);
                        }
                        policy.allowedDomains = normalized;
                    }
                } else if (key == QStringLiteral("logins")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidLoginsMode(v))
                        fail(QStringLiteral("invalid automation.spaces.%1.logins '%2'").arg(cleanSpaceKey, unquote_toml_string(rawValue)));
                    else if (v == QStringLiteral("own") && !isAutomationSpaceKey(cleanSpaceKey))
                        fail(QStringLiteral("automation.spaces.%1.logins 'own' only works for the Automation Space for now").arg(cleanSpaceKey));
                    else
                        policy.logins = v;
                } else if (key == QStringLiteral("web")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v))
                        fail(QStringLiteral("automation.spaces.%1.web must be a string (\"allowed-only\" or \"public\")").arg(cleanSpaceKey));
                    else if (!isValidWebMode(v))
                        unknown(section + QStringLiteral(".web")); // future value: ignore, stay allowed-only
                    else
                        policy.web = v;
                } else {
                    unknown(section + QLatin1Char('.') + key);
                }
                return;
            }

            if (section == QStringLiteral("appearance")) {
                if (key == QStringLiteral("app_icon")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || !isValidAppIcon(v))
                        fail(QStringLiteral("invalid appearance.app_icon '%1'").arg(unquote_toml_string(rawValue)));
                    else
                        target.appIcon = v;
                } else if (key == QStringLiteral("app_icon_desktop")) {
                    bool b = true;
                    if (!parse_toml_bool(rawValue, b))
                        fail(QStringLiteral("appearance.app_icon_desktop must be a boolean"));
                    else
                        target.appIconDesktop = b;
                } else {
                    unknown(QStringLiteral("appearance.") + key);
                }
                return;
            }

            unknown(QLatin1Char('[') + section + QLatin1Char(']'));
        },
        &syntaxError);

    if (!parsedOk) {
        if (valid)
            errorOut = syntaxError;
        return false;
    }

    if (!valid)
        return false;

    if (!target.sidebarWidthExplicit)
        target.sidebarWidth = defaultSidebarWidthForDensityValue(target.density);
    return true;
}

bool RavelConfig::loadThemeFile(ConfigState& target, QString const& path, int includeDepth,
    QSet<QString>& visited, QStringList& includes, QString& errorOut, QString* resolvedPath)
{
    QFileInfo const info(path);
    QString const canonical = info.exists() ? info.canonicalFilePath() : info.absoluteFilePath();
    if (info.exists() && !info.isFile()) {
        errorOut = QStringLiteral("The theme must be a regular file.");
        return false;
    }
    if (((includeDepth > 0 || info.isSymLink()) && (!allowedThemePath(path) || !allowedThemePath(canonical)))
        || includeDepth > kMaxThemeIncludeDepth || includes.size() >= kMaxTotalThemeIncludes) {
        errorOut = QStringLiteral("Theme include is outside the allowed folders or exceeds the limit.");
        return false;
    }
    if (includeDepth > 0)
        includes.append(path);
    // A configured include is watched even when missing. The default theme
    // is reported as resolved only after a successful read.
    if (resolvedPath && includeDepth > 0) {
        *resolvedPath = path;
        if (canonical.isEmpty())
            return true;
    }
    if (!canonical.isEmpty()) {
        if (visited.contains(canonical))
            return true;
        visited.insert(canonical);
    }

    ReadFileResult const file = readRegularFileUtf8(canonical, kMaxThemeFileBytes, { .noFollow = true });
    if (file.status == ReadFileStatus::NotFound)
        return true;
    if (file.status != ReadFileStatus::Ok) {
        errorOut = file.error;
        return false;
    }
    if (!Toml::isValidUtf8(file.rawBytes)) {
        errorOut = QStringLiteral("Theme is not valid UTF-8");
        return false;
    }
    if (resolvedPath)
        *resolvedPath = path;
    return file.content.isEmpty()
        || applyThemeToml(target, file.content, info.absolutePath(), includeDepth, visited, includes, errorOut);
}

bool RavelConfig::applyThemeToml(
    ConfigState& target,
    QString const& content,
    QString const& baseDir,
    int includeDepth,
    QSet<QString>& visitedCanonicalPaths,
    QStringList& collectedIncludePaths,
    QString& errorOut)
{
    if (includeDepth > kMaxThemeIncludeDepth)
        return false;

    bool valid = true;
    auto fail = [&](QString const& msg) {
        if (valid) {
            valid = false;
            errorOut = msg;
        }
    };

    QString syntaxError;
    bool const parsedOk = visit_toml_document(
        content,
        [](QStringList const& path) { return path.size() == 1; },
        [&](QString const& section, QString const& key, Toml::Value const& rawValue) {
            if (!valid)
                return;

            if ((section.isEmpty() || section == QStringLiteral("theme")) && key == QStringLiteral("include")) {
                QString includeRaw;
                if (!parse_quoted_toml_string(rawValue, includeRaw)) {
                    fail(QStringLiteral("theme include must be a quoted path string"));
                    return;
                }
                QString const includePath = expand_include_path(includeRaw, baseDir);
                QString nestedError;
                if (!loadThemeFile(target, includePath, includeDepth + 1, visitedCanonicalPaths, collectedIncludePaths, nestedError))
                    fail(nestedError);
                return;
            }

            if ((section.isEmpty() || section == QStringLiteral("colors") || section == QStringLiteral("theme"))
                && key == QStringLiteral("mode")) {
                QString v;
                if (!parse_quoted_toml_string(rawValue, v)
                    || (v != QStringLiteral("dark") && v != QStringLiteral("light") && v != QStringLiteral("system"))) {
                    fail(QStringLiteral("invalid theme mode '%1'").arg(unquote_toml_string(rawValue)));
                } else {
                    target.hasThemeFileMode = true;
                    target.themeFileMode = v;
                }
                return;
            }

            if (section == QStringLiteral("colors") || section == QStringLiteral("theme")) {
                auto parse_color = [&](QColor& dest, bool* flag, std::optional<QColor>* themeRecord = nullptr) {
                    QString rawColor;
                    if (!parse_quoted_toml_string(rawValue, rawColor)) {
                        fail(QStringLiteral("invalid color value for '%1'").arg(key));
                        return;
                    }
                    QColor const c(rawColor);
                    if (!c.isValid()) {
                        fail(QStringLiteral("invalid color '%1' for '%2'").arg(rawColor, key));
                        return;
                    }
                    dest = c;
                    if (flag)
                        *flag = true;
                    if (themeRecord)
                        *themeRecord = c;
                };
                if (key == QStringLiteral("glass") || key == QStringLiteral("glass_tint")) {
                    parse_color(target.glassColor, nullptr, &target.themeFileGlassColor);
                } else if (key == QStringLiteral("glass_opacity")) {
                    double op = 0.0;
                    if (!parse_toml_double(rawValue, op) || op < 0.0 || op > 1.0) {
                        fail(QStringLiteral("theme glass_opacity must be between 0.0 and 1.0"));
                    } else {
                        target.glassOpacity = op;
                        target.themeFileGlassOpacity = op;
                    }
                } else if (key == QStringLiteral("elevated")) {
                    parse_color(target.elevatedColor, &target.hasCustomElevatedColor);
                } else if (key == QStringLiteral("popover")) {
                    parse_color(target.popoverColor, &target.hasCustomPopoverColor);
                } else if (key == QStringLiteral("accent")) {
                    parse_color(target.accent, nullptr, &target.themeFileAccent);
                } else if (key == QStringLiteral("accent_text")) {
                    parse_color(target.accentText, &target.hasCustomAccentText);
                } else if (key == QStringLiteral("danger")) {
                    parse_color(target.danger, &target.hasCustomDanger);
                } else if (key == QStringLiteral("workspace_tint")) {
                    double alpha = 0.0;
                    if (!parse_toml_double(rawValue, alpha) || alpha < 0.0 || alpha > 1.0) {
                        fail(QStringLiteral("theme workspace_tint must be between 0.0 and 1.0"));
                    } else {
                        target.workspaceTintAlpha = alpha;
                        target.hasCustomWorkspaceTintAlpha = true;
                    }
                } else if (key == QStringLiteral("font_family")) {
                    QString fam;
                    if (!parse_quoted_toml_string(rawValue, fam) || unsafeFont(fam)) {
                        fail(QStringLiteral("theme font_family must be a string"));
                    } else if (!fam.trimmed().isEmpty()) {
                        target.fontFamily = fam.trimmed();
                        target.hasCustomFontFamily = true;
                    }
                }
                return;
            }

            if (section == QStringLiteral("font") && key == QStringLiteral("family")) {
                QString fam;
                if (!parse_quoted_toml_string(rawValue, fam) || unsafeFont(fam)) {
                    fail(QStringLiteral("font.family must be a string"));
                } else if (!fam.trimmed().isEmpty()) {
                    target.fontFamily = fam.trimmed();
                    target.hasCustomFontFamily = true;
                }
                return;
            }
        },
        &syntaxError);

    if (!parsedOk) {
        if (valid)
            errorOut = syntaxError;
        return false;
    }
    return valid;
}

}
