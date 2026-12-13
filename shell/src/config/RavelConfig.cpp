#include "config/RavelConfig.h"

#include "engine/GlassBridge.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>

namespace Ravel {

namespace {

// Strips a TOML `# ...` comment outside single/double quotes.
QString strip_toml_comment(QString const& line)
{
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (qsizetype i = 0; i < line.size(); ++i) {
        QChar const ch = line.at(i);
        if (escaped) {
            escaped = false;
            continue;
        }
        if (inDouble && ch == QLatin1Char('\\')) {
            escaped = true;
            continue;
        }
        if (!inSingle && ch == QLatin1Char('"')) {
            inDouble = !inDouble;
            continue;
        }
        if (!inDouble && ch == QLatin1Char('\'')) {
            inSingle = !inSingle;
            continue;
        }
        if (!inDouble && !inSingle && ch == QLatin1Char('#'))
            return line.left(i);
    }
    return line;
}

QString unquote_toml_string(QString const& raw)
{
    QString const trimmed = raw.trimmed();
    if (trimmed.size() >= 2 && trimmed.startsWith(QLatin1Char('"')) && trimmed.endsWith(QLatin1Char('"'))) {
        QString out;
        out.reserve(trimmed.size() - 2);
        bool escaped = false;
        for (qsizetype i = 1; i + 1 < trimmed.size(); ++i) {
            QChar const ch = trimmed.at(i);
            if (escaped) {
                switch (ch.unicode()) {
                case 'n':
                    out.append(QLatin1Char('\n'));
                    break;
                case 't':
                    out.append(QLatin1Char('\t'));
                    break;
                case 'r':
                    out.append(QLatin1Char('\r'));
                    break;
                case '\\':
                    out.append(QLatin1Char('\\'));
                    break;
                case '"':
                    out.append(QLatin1Char('"'));
                    break;
                default:
                    out.append(ch);
                    break;
                }
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else {
                out.append(ch);
            }
        }
        return out;
    }
    if (trimmed.size() >= 2 && trimmed.startsWith(QLatin1Char('\'')) && trimmed.endsWith(QLatin1Char('\'')))
        return trimmed.mid(1, trimmed.size() - 2);
    return trimmed;
}

bool parse_toml_bool(QString const& raw, bool& out)
{
    QString const trimmed = raw.trimmed();
    if (trimmed == QStringLiteral("true")) {
        out = true;
        return true;
    }
    if (trimmed == QStringLiteral("false")) {
        out = false;
        return true;
    }
    return false;
}

bool parse_toml_int(QString const& raw, int& out)
{
    bool ok = false;
    int const parsed = raw.trimmed().toInt(&ok);
    if (ok)
        out = parsed;
    return ok;
}

bool parse_toml_double(QString const& raw, double& out)
{
    bool ok = false;
    double const parsed = raw.trimmed().toDouble(&ok);
    if (ok && std::isfinite(parsed)) {
        out = parsed;
        return true;
    }
    return false;
}

void parse_simple_toml(QString const& content, std::function<void(QString const&, QString const&, QString const&)> const& visitor)
{
    QString currentSection;
    QStringList const lines = content.split(QLatin1Char('\n'));
    for (QString const& rawLine : lines) {
        QString const line = strip_toml_comment(rawLine).trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
            // Skip array-of-tables [[...]] for now.
            if (line.startsWith(QStringLiteral("[[")))
                continue;
            currentSection = line.mid(1, line.size() - 2).trimmed();
            continue;
        }
        qsizetype const eqIdx = line.indexOf(QLatin1Char('='));
        if (eqIdx <= 0)
            continue;
        QString const key = line.left(eqIdx).trimmed();
        QString const value = line.mid(eqIdx + 1).trimmed();
        if (!key.isEmpty() && !value.isEmpty())
            visitor(currentSection, key, value);
    }
}

QString expand_include_path(QString const& includeRaw, QString const& baseDir)
{
    QString expanded = includeRaw.trimmed();
    if (expanded.startsWith(QStringLiteral("~/")))
        expanded = QDir::homePath() + expanded.mid(1);
    QFileInfo const info(expanded);
    if (info.isRelative() && !baseDir.isEmpty())
        return QDir(baseDir).filePath(expanded);
    return expanded;
}

QString read_file_utf8(QString const& path)
{
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    return QString::fromUtf8(file.readAll());
}

}

RavelConfig::RavelConfig(bool autoLoadFromDisk, QObject* parent)
    : QObject(parent)
{
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](QString const&) {
        // Atomic editor saves replace files; reload on next tick and re-arm watchers.
        QTimer::singleShot(50, this, [this]() {
            reload();
        });
    });

    resetToDefaults();
    if (autoLoadFromDisk) {
        loadFromPaths(defaultConfigPath(), defaultThemePath(), true);
    } else {
        recomputeDerivedState();
    }
}

RavelConfig* RavelConfig::instance()
{
    static RavelConfig* s_instance = new RavelConfig(true);
    return s_instance;
}

RavelConfig* RavelConfig::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString RavelConfig::defaultConfigPath()
{
    QString configBase = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    if (configBase.isEmpty())
        configBase = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (configBase.isEmpty())
        configBase = QDir::homePath() + QStringLiteral("/.config");
    return QDir(configBase).filePath(QStringLiteral("ravel/config.toml"));
}

QString RavelConfig::defaultThemePath()
{
    QString configBase = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    if (configBase.isEmpty())
        configBase = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (configBase.isEmpty())
        configBase = QDir::homePath() + QStringLiteral("/.config");
    return QDir(configBase).filePath(QStringLiteral("ravel/theme.toml"));
}

void RavelConfig::resetToDefaults()
{
    m_chromeMode = QStringLiteral("sidebar");
    m_zeroChromeCommandBar = true;
    m_density = QStringLiteral("default");
    m_darkMode = true;
    m_glassMode = QStringLiteral("auto");

    m_hasCustomGlassColor = false;
    m_hasCustomGlassOpacity = false;
    m_hasCustomElevatedColor = false;
    m_hasCustomPopoverColor = false;
    m_hasCustomAccent = false;
    m_hasCustomAccentText = false;
    m_hasCustomDanger = false;
    m_hasCustomWorkspaceTintAlpha = false;
    m_fontFamily = QStringLiteral("Inter");

    m_sidebarWidth = 308;
    m_sidebarWidthExplicit = false;
    m_sidebarCollapsed = false;
    m_sidebarSide = QStringLiteral("left");
    m_newTabPosition = QStringLiteral("bottom");
    m_stackPopoverTrigger = QStringLiteral("click");
    m_collapsedGroupShows = QStringLiteral("active");
    m_archiveAfter = QStringLiteral("12h");
    m_closeButtonBehavior = QStringLiteral("unload-then-close");
    m_showCloseOnActive = false;

    m_windowControls = QStringLiteral("auto");
    m_windowInset = 6;
    m_windowRadius = 10;
    m_motionMode = QStringLiteral("full");
    m_mediaAutoPip = true;
    m_mediaMiniPlayer = true;
    m_mediaMpris = true;
    m_peekEnabled = true;
    m_peekOpenExternalLinks = true;
    m_toggleSidebarKey = QStringLiteral("Ctrl+Shift+S");
    m_workspacePrevKey = QStringLiteral("Ctrl+Alt+Left");
    m_workspaceNextKey = QStringLiteral("Ctrl+Alt+Right");
}

void RavelConfig::loadFromPaths(QString const& configPath, QString const& themePath, bool watchFiles)
{
    m_configPath = configPath;
    m_themePath = themePath;
    m_watchFiles = watchFiles;
    reload();
}

bool RavelConfig::loadFromTomlStrings(QString const& configToml, QString const& themeToml)
{
    m_configPath.clear();
    m_themePath.clear();
    m_watchFiles = false;
    updateFileWatchers();

    int const prevWidth = m_sidebarWidth;
    bool const prevCollapsed = m_sidebarCollapsed;

    resetToDefaults();
    m_lastConfigValid = true;
    m_lastConfigError.clear();

    if (!configToml.isEmpty()) {
        QString err;
        if (!applyConfigToml(configToml, err)) {
            resetToDefaults();
            m_lastConfigValid = false;
            m_lastConfigError = err;
        }
    }
    if (!themeToml.isEmpty())
        applyThemeToml(themeToml, QString(), 0);
    recomputeDerivedState();

    emit configChanged();
    if (m_sidebarWidth != prevWidth)
        emit sidebarWidthChanged();
    if (m_sidebarCollapsed != prevCollapsed)
        emit sidebarCollapsedChanged();
    return m_lastConfigValid;
}

void RavelConfig::reload()
{
    int const prevWidth = m_sidebarWidth;
    bool const prevCollapsed = m_sidebarCollapsed;

    resetToDefaults();
    m_lastConfigValid = true;
    m_lastConfigError.clear();

    if (!m_configPath.isEmpty()) {
        QString const configContent = read_file_utf8(m_configPath);
        if (!configContent.isEmpty()) {
            QString err;
            if (!applyConfigToml(configContent, err)) {
                resetToDefaults();
                m_lastConfigValid = false;
                m_lastConfigError = err;
                std::cerr << "ravel-shell: invalid config.toml (" << err.toStdString()
                          << "); using safe defaults\n";
            }
        }
    }

    if (!m_themePath.isEmpty()) {
        QString const themeContent = read_file_utf8(m_themePath);
        if (!themeContent.isEmpty())
            applyThemeToml(themeContent, QFileInfo(m_themePath).absolutePath(), 0);
    }

    recomputeDerivedState();
    updateFileWatchers();

    emit configChanged();
    if (m_sidebarWidth != prevWidth)
        emit sidebarWidthChanged();
    if (m_sidebarCollapsed != prevCollapsed)
        emit sidebarCollapsedChanged();
}

void RavelConfig::refreshPlatformCapabilities()
{
    m_hasCapabilityOverride = false;
    recomputeDerivedState();
    emit configChanged();
}

void RavelConfig::setPlatformCapabilitiesForTesting(bool compositorBlurSupported, bool offscreen, bool tilingDesktop)
{
    m_hasCapabilityOverride = true;
    m_compositorBlurSupported = compositorBlurSupported;
    m_isOffscreen = offscreen;
    m_isTilingDesktop = tilingDesktop;
    recomputeDerivedState();
    emit configChanged();
}

int RavelConfig::defaultSidebarWidthForDensity() const
{
    if (m_density == QStringLiteral("compact"))
        return 280;
    if (m_density == QStringLiteral("comfortable"))
        return 336;
    return 308;
}

void RavelConfig::setSidebarWidth(int width)
{
    int const clamped = std::clamp(width, 220, 420);
    if (m_sidebarWidth == clamped)
        return;
    m_sidebarWidth = clamped;
    m_sidebarWidthExplicit = true;
    emit sidebarWidthChanged();
}

void RavelConfig::setSidebarCollapsed(bool collapsed)
{
    if (m_sidebarCollapsed == collapsed)
        return;
    m_sidebarCollapsed = collapsed;
    emit sidebarCollapsedChanged();
}

void RavelConfig::setArchiveAfter(QString const& value)
{
    if (value != QStringLiteral("12h")
        && value != QStringLiteral("24h")
        && value != QStringLiteral("7d")
        && value != QStringLiteral("30d")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_archiveAfter == value)
        return;
    m_archiveAfter = value;
    emit configChanged();
}

void RavelConfig::setCloseButtonBehavior(QString const& value)
{
    if (value != QStringLiteral("unload-then-close") && value != QStringLiteral("close"))
        return;
    if (m_closeButtonBehavior == value)
        return;
    m_closeButtonBehavior = value;
    emit configChanged();
}

void RavelConfig::setShowCloseOnActive(bool show)
{
    if (m_showCloseOnActive == show)
        return;
    m_showCloseOnActive = show;
    emit configChanged();
}

void RavelConfig::setMediaAutoPip(bool enabled)
{
    if (m_mediaAutoPip == enabled)
        return;
    m_mediaAutoPip = enabled;
    emit configChanged();
}

void RavelConfig::setMediaMiniPlayer(bool enabled)
{
    if (m_mediaMiniPlayer == enabled)
        return;
    m_mediaMiniPlayer = enabled;
    emit configChanged();
}

void RavelConfig::setMediaMpris(bool enabled)
{
    if (m_mediaMpris == enabled)
        return;
    m_mediaMpris = enabled;
    emit configChanged();
}

void RavelConfig::setPeekEnabled(bool enabled)
{
    if (m_peekEnabled == enabled)
        return;
    m_peekEnabled = enabled;
    emit configChanged();
}

void RavelConfig::setPeekOpenExternalLinks(bool enabled)
{
    if (m_peekOpenExternalLinks == enabled)
        return;
    m_peekOpenExternalLinks = enabled;
    emit configChanged();
}

bool RavelConfig::applyConfigToml(QString const& content, QString& errorOut)
{
    bool sidebarSideExplicit = false;
    bool valid = true;

    auto fail = [&](QString const& msg) {
        if (valid) {
            valid = false;
            errorOut = msg;
        }
    };

    parse_simple_toml(content, [&](QString const& section, QString const& key, QString const& rawValue) {
        if (!valid)
            return;

        if (section.isEmpty()) {
            fail(QStringLiteral("unknown top-level key '%1' (use section tables like [chrome] mode = \"sidebar\")").arg(key));
            return;
        }

        if (section == QStringLiteral("chrome")) {
            if (key == QStringLiteral("mode")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("sidebar") || v == QStringLiteral("none")
                    || v == QStringLiteral("compact") || v == QStringLiteral("top-bar")) {
                    m_chromeMode = (v == QStringLiteral("none")) ? QStringLiteral("none") : QStringLiteral("sidebar");
                } else {
                    fail(QStringLiteral("invalid chrome.mode '%1'").arg(v));
                }
            } else if (key == QStringLiteral("sidebar_position")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("left") || v == QStringLiteral("right")) {
                    if (!sidebarSideExplicit)
                        m_sidebarSide = v;
                } else {
                    fail(QStringLiteral("invalid chrome.sidebar_position '%1'").arg(v));
                }
            } else {
                fail(QStringLiteral("unknown field '%1' in [chrome]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("zero_chrome")) {
            if (key == QStringLiteral("command_bar")) {
                bool enabled = true;
                if (!parse_toml_bool(rawValue, enabled))
                    fail(QStringLiteral("zero_chrome.command_bar must be a boolean"));
                else
                    m_zeroChromeCommandBar = enabled;
            } else {
                fail(QStringLiteral("unknown field '%1' in [zero_chrome]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("sidebar")) {
            if (key == QStringLiteral("side")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("left") || v == QStringLiteral("right")) {
                    m_sidebarSide = v;
                    sidebarSideExplicit = true;
                } else {
                    fail(QStringLiteral("invalid sidebar.side '%1'").arg(v));
                }
            } else if (key == QStringLiteral("width")) {
                int w = 0;
                if (!parse_toml_int(rawValue, w) || w < 220 || w > 420) {
                    fail(QStringLiteral("sidebar.width must be between 220 and 420"));
                } else {
                    m_sidebarWidth = w;
                    m_sidebarWidthExplicit = true;
                }
            } else if (key == QStringLiteral("collapsed")) {
                bool collapsed = false;
                if (!parse_toml_bool(rawValue, collapsed))
                    fail(QStringLiteral("sidebar.collapsed must be a boolean"));
                else
                    m_sidebarCollapsed = collapsed;
            } else if (key == QStringLiteral("density")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("compact") || v == QStringLiteral("default") || v == QStringLiteral("comfortable"))
                    m_density = v;
                else
                    fail(QStringLiteral("invalid sidebar.density '%1'").arg(v));
            } else if (key == QStringLiteral("new_tab_position")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("bottom") || v == QStringLiteral("top"))
                    m_newTabPosition = v;
                else
                    fail(QStringLiteral("invalid sidebar.new_tab_position '%1'").arg(v));
            } else if (key == QStringLiteral("stack_popover_trigger")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("click") || v == QStringLiteral("hover"))
                    m_stackPopoverTrigger = v;
                else
                    fail(QStringLiteral("invalid sidebar.stack_popover_trigger '%1'").arg(v));
            } else {
                fail(QStringLiteral("unknown field '%1' in [sidebar]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("window")) {
            if (key == QStringLiteral("controls")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("auto") || v == QStringLiteral("none")
                    || v == QStringLiteral("left") || v == QStringLiteral("right")) {
                    m_windowControls = v;
                } else {
                    fail(QStringLiteral("invalid window.controls '%1'").arg(v));
                }
            } else if (key == QStringLiteral("glass")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("auto") || v == QStringLiteral("on") || v == QStringLiteral("off"))
                    m_glassMode = v;
                else
                    fail(QStringLiteral("invalid window.glass '%1'").arg(v));
            } else if (key == QStringLiteral("inset")) {
                int inset = 0;
                if (!parse_toml_int(rawValue, inset) || inset < 0 || inset > 32)
                    fail(QStringLiteral("window.inset must be between 0 and 32"));
                else
                    m_windowInset = inset;
            } else if (key == QStringLiteral("radius")) {
                int radius = 0;
                if (!parse_toml_int(rawValue, radius) || radius < 0 || radius > 32)
                    fail(QStringLiteral("window.radius must be between 0 and 32"));
                else
                    m_windowRadius = radius;
            } else {
                fail(QStringLiteral("unknown field '%1' in [window]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("tabs")) {
            if (key == QStringLiteral("collapsed_group_shows")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("active-and-loaded")
                    || v == QStringLiteral("active")
                    || v == QStringLiteral("none")) {
                    m_collapsedGroupShows = v;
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
                    m_archiveAfter = v;
                } else {
                    fail(QStringLiteral("invalid tabs.archive_after '%1'").arg(v));
                }
            } else if (key == QStringLiteral("middle_click")) {
                // Validated/owned by tabs schema; stored in raveld.
            } else if (key == QStringLiteral("close_button_behavior")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("unload-then-close") || v == QStringLiteral("close"))
                    m_closeButtonBehavior = v;
                else
                    fail(QStringLiteral("invalid tabs.close_button_behavior '%1'").arg(v));
            } else if (key == QStringLiteral("show_close_on_active")) {
                bool show = false;
                if (!parse_toml_bool(rawValue, show))
                    fail(QStringLiteral("tabs.show_close_on_active must be a boolean"));
                else
                    m_showCloseOnActive = show;
            } else {
                fail(QStringLiteral("unknown field '%1' in [tabs]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("motion")) {
            if (key == QStringLiteral("mode")) {
                QString const v = unquote_toml_string(rawValue);
                if (v == QStringLiteral("full") || v == QStringLiteral("reduced") || v == QStringLiteral("off"))
                    m_motionMode = v;
                else
                    fail(QStringLiteral("invalid motion.mode '%1'").arg(v));
            } else {
                fail(QStringLiteral("unknown field '%1' in [motion]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("media")) {
            if (key == QStringLiteral("auto_pip")) {
                bool enabled = true;
                if (!parse_toml_bool(rawValue, enabled))
                    fail(QStringLiteral("media.auto_pip must be a boolean"));
                else
                    m_mediaAutoPip = enabled;
            } else if (key == QStringLiteral("mini_player")) {
                bool enabled = true;
                if (!parse_toml_bool(rawValue, enabled))
                    fail(QStringLiteral("media.mini_player must be a boolean"));
                else
                    m_mediaMiniPlayer = enabled;
            } else if (key == QStringLiteral("mpris")) {
                bool enabled = true;
                if (!parse_toml_bool(rawValue, enabled))
                    fail(QStringLiteral("media.mpris must be a boolean"));
                else
                    m_mediaMpris = enabled;
            } else {
                fail(QStringLiteral("unknown field '%1' in [media]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("peek")) {
            if (key == QStringLiteral("enabled")) {
                bool enabled = true;
                if (!parse_toml_bool(rawValue, enabled))
                    fail(QStringLiteral("peek.enabled must be a boolean"));
                else
                    m_peekEnabled = enabled;
            } else if (key == QStringLiteral("open_external_links_in_peek")) {
                bool openExternal = true;
                if (!parse_toml_bool(rawValue, openExternal))
                    fail(QStringLiteral("peek.open_external_links_in_peek must be a boolean"));
                else
                    m_peekOpenExternalLinks = openExternal;
            } else {
                fail(QStringLiteral("unknown field '%1' in [peek]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("keys")) {
            if (key == QStringLiteral("toggle_sidebar")) {
                QString const v = unquote_toml_string(rawValue).trimmed();
                if (!v.isEmpty())
                    m_toggleSidebarKey = v;
            } else if (key == QStringLiteral("workspace_prev")) {
                QString const v = unquote_toml_string(rawValue).trimmed();
                if (!v.isEmpty())
                    m_workspacePrevKey = v;
            } else if (key == QStringLiteral("workspace_next")) {
                QString const v = unquote_toml_string(rawValue).trimmed();
                if (!v.isEmpty())
                    m_workspaceNextKey = v;
            } else if (key == QStringLiteral("workspace_n")) {
                // Accepted keys from shared [keys] schema.
            } else {
                fail(QStringLiteral("unknown field '%1' in [keys]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("workspaces")) {
            if (key == QStringLiteral("default_workspace")) {
                if (unquote_toml_string(rawValue).trimmed().isEmpty())
                    fail(QStringLiteral("workspaces.default_workspace must not be empty"));
            } else {
                fail(QStringLiteral("unknown field '%1' in [workspaces]").arg(key));
            }
            return;
        }

        if (section == QStringLiteral("automation")) {
            if (key == QStringLiteral("enabled") || key == QStringLiteral("allow_agent_auth")) {
                bool b = false;
                if (!parse_toml_bool(rawValue, b))
                    fail(QStringLiteral("automation.%1 must be a boolean").arg(key));
            } else if (key == QStringLiteral("default_trust")) {
                QString const v = unquote_toml_string(rawValue);
                if (v != QStringLiteral("off") && v != QStringLiteral("read-only") && v != QStringLiteral("full-control"))
                    fail(QStringLiteral("invalid automation.default_trust '%1'").arg(v));
            } else {
                fail(QStringLiteral("unknown field '%1' in [automation]").arg(key));
            }
            return;
        }

        fail(QStringLiteral("unknown section [%1]").arg(section));
    });

    if (!valid)
        return false;

    if (!m_sidebarWidthExplicit)
        m_sidebarWidth = defaultSidebarWidthForDensity();
    return true;
}

void RavelConfig::applyThemeToml(QString const& content, QString const& baseDir, int includeDepth)
{
    if (includeDepth > 4)
        return;

    parse_simple_toml(content, [&](QString const& section, QString const& key, QString const& rawValue) {
        if (section.isEmpty() && key == QStringLiteral("include")) {
            QString const includePath = expand_include_path(unquote_toml_string(rawValue), baseDir);
            QString const included = read_file_utf8(includePath);
            if (!included.isEmpty())
                applyThemeToml(included, QFileInfo(includePath).absolutePath(), includeDepth + 1);
            return;
        }

        if ((section.isEmpty() || section == QStringLiteral("colors")) && key == QStringLiteral("mode")) {
            QString const v = unquote_toml_string(rawValue);
            if (v == QStringLiteral("dark"))
                m_darkMode = true;
            else if (v == QStringLiteral("light"))
                m_darkMode = false;
            return;
        }

        if (section == QStringLiteral("colors")) {
            auto parse_color = [&](QColor& target, bool& flag) {
                QColor const c(unquote_toml_string(rawValue));
                if (c.isValid()) {
                    target = c;
                    flag = true;
                }
            };
            if (key == QStringLiteral("glass")) {
                parse_color(m_glassColor, m_hasCustomGlassColor);
            } else if (key == QStringLiteral("glass_opacity")) {
                double op = 0.0;
                if (parse_toml_double(rawValue, op)) {
                    m_glassOpacity = std::clamp(op, 0.0, 1.0);
                    m_hasCustomGlassOpacity = true;
                }
            } else if (key == QStringLiteral("elevated")) {
                parse_color(m_elevatedColor, m_hasCustomElevatedColor);
            } else if (key == QStringLiteral("popover")) {
                parse_color(m_popoverColor, m_hasCustomPopoverColor);
            } else if (key == QStringLiteral("accent")) {
                parse_color(m_accent, m_hasCustomAccent);
            } else if (key == QStringLiteral("accent_text")) {
                parse_color(m_accentText, m_hasCustomAccentText);
            } else if (key == QStringLiteral("danger")) {
                parse_color(m_danger, m_hasCustomDanger);
            } else if (key == QStringLiteral("workspace_tint")) {
                double alpha = 0.0;
                if (parse_toml_double(rawValue, alpha)) {
                    m_workspaceTintAlpha = std::clamp(alpha, 0.0, 1.0);
                    m_hasCustomWorkspaceTintAlpha = true;
                }
            }
            return;
        }

        if (section == QStringLiteral("font") && key == QStringLiteral("family")) {
            QString const fam = unquote_toml_string(rawValue).trimmed();
            if (!fam.isEmpty())
                m_fontFamily = fam;
            return;
        }
    });
}

void RavelConfig::recomputeDerivedState()
{
    if (!m_hasCustomGlassColor)
        m_glassColor = m_darkMode ? QColor(QStringLiteral("#1E1D22")) : QColor(QStringLiteral("#F3F2F5"));
    if (!m_hasCustomGlassOpacity)
        m_glassOpacity = m_darkMode ? 0.78 : 0.80;
    if (!m_hasCustomElevatedColor)
        m_elevatedColor = m_darkMode ? QColor(QStringLiteral("#2B2A30")) : QColor(QStringLiteral("#FFFFFF"));
    if (!m_hasCustomPopoverColor)
        m_popoverColor = m_darkMode ? QColor(QStringLiteral("#262627")) : QColor(QStringLiteral("#FBFBFC"));
    if (!m_hasCustomAccent)
        m_accent = m_darkMode ? QColor(QStringLiteral("#7AA2F7")) : QColor(QStringLiteral("#3D6FE0"));
    if (!m_hasCustomAccentText)
        m_accentText = m_darkMode ? QColor(QStringLiteral("#0B0D12")) : QColor(QStringLiteral("#FFFFFF"));
    if (!m_hasCustomDanger)
        m_danger = m_darkMode ? QColor(QStringLiteral("#F26D6D")) : QColor(QStringLiteral("#D93C3C"));
    if (!m_hasCustomWorkspaceTintAlpha)
        m_workspaceTintAlpha = m_darkMode ? 0.08 : 0.06;

    bool const blurSupported = m_hasCapabilityOverride
        ? m_compositorBlurSupported
        : GlassBridge::compositorSupportsBlur();
    bool const offscreen = m_hasCapabilityOverride
        ? m_isOffscreen
        : GlassBridge::isOffscreenPlatform();
    bool const tiling = m_hasCapabilityOverride
        ? m_isTilingDesktop
        : GlassBridge::isTilingDesktop();

    m_glassAvailable = GlassBridge::resolveGlassAvailable(m_glassMode, blurSupported, offscreen);
    m_effectiveWindowControls = GlassBridge::resolveWindowControls(m_windowControls, tiling);
}

void RavelConfig::updateFileWatchers()
{
    QStringList const watched = m_watcher.files();
    if (!watched.isEmpty())
        m_watcher.removePaths(watched);

    if (!m_watchFiles)
        return;

    if (!m_configPath.isEmpty() && QFileInfo::exists(m_configPath))
        m_watcher.addPath(m_configPath);
    if (!m_themePath.isEmpty() && QFileInfo::exists(m_themePath))
        m_watcher.addPath(m_themePath);
}

}
