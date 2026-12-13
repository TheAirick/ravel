#include "config/RavelConfig.h"

#include "engine/GlassBridge.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QStandardPaths>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

constexpr qint64 kMaxConfigFileBytes = 1024 * 1024;
constexpr qint64 kMaxThemeFileBytes = 256 * 1024;
constexpr int kMaxThemeIncludeDepth = 4;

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

bool is_balanced_toml_array(QString const& raw)
{
    int depth = 0;
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (qsizetype i = 0; i < raw.size(); ++i) {
        QChar const ch = raw.at(i);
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
        if (!inDouble && !inSingle) {
            if (ch == QLatin1Char('['))
                ++depth;
            else if (ch == QLatin1Char(']'))
                --depth;
        }
    }
    return depth <= 0 && !inDouble && !inSingle;
}

bool parse_quoted_toml_string(QString const& raw, QString& out)
{
    QString const trimmed = raw.trimmed();
    if (trimmed.size() >= 2 && trimmed.startsWith(QLatin1Char('"')) && trimmed.endsWith(QLatin1Char('"'))) {
        QString result;
        result.reserve(trimmed.size() - 2);
        bool escaped = false;
        for (qsizetype i = 1; i + 1 < trimmed.size(); ++i) {
            QChar const ch = trimmed.at(i);
            if (escaped) {
                switch (ch.unicode()) {
                case 'n':
                    result.append(QLatin1Char('\n'));
                    break;
                case 't':
                    result.append(QLatin1Char('\t'));
                    break;
                case 'r':
                    result.append(QLatin1Char('\r'));
                    break;
                case '\\':
                    result.append(QLatin1Char('\\'));
                    break;
                case '"':
                    result.append(QLatin1Char('"'));
                    break;
                default:
                    result.append(ch);
                    break;
                }
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                return false;
            } else {
                result.append(ch);
            }
        }
        if (escaped)
            return false;
        out = result;
        return true;
    }
    if (trimmed.size() >= 2 && trimmed.startsWith(QLatin1Char('\'')) && trimmed.endsWith(QLatin1Char('\''))) {
        QString const inner = trimmed.mid(1, trimmed.size() - 2);
        if (inner.contains(QLatin1Char('\'')))
            return false;
        out = inner;
        return true;
    }
    return false;
}

QString unquote_toml_string(QString const& raw)
{
    QString parsed;
    if (parse_quoted_toml_string(raw, parsed))
        return parsed;
    return raw.trimmed();
}

bool parse_toml_string_array(QString const& raw, QStringList& out)
{
    QString const trimmed = raw.trimmed();
    if (!trimmed.startsWith(QLatin1Char('[')) || !trimmed.endsWith(QLatin1Char(']')))
        return false;

    QString const inner = trimmed.mid(1, trimmed.size() - 2).trimmed();
    out.clear();
    if (inner.isEmpty())
        return true;

    qsizetype i = 0;
    qsizetype const n = inner.size();
    while (i < n) {
        while (i < n && inner.at(i).isSpace())
            ++i;
        if (i >= n)
            break;

        QChar const quote = inner.at(i);
        if (quote != QLatin1Char('"') && quote != QLatin1Char('\''))
            return false;

        qsizetype const start = i;
        ++i;
        bool escaped = false;
        bool closed = false;
        while (i < n) {
            QChar const ch = inner.at(i);
            if (quote == QLatin1Char('"') && escaped) {
                escaped = false;
                ++i;
                continue;
            }
            if (quote == QLatin1Char('"') && ch == QLatin1Char('\\')) {
                escaped = true;
                ++i;
                continue;
            }
            if (ch == quote) {
                closed = true;
                ++i;
                break;
            }
            ++i;
        }
        if (!closed)
            return false;

        QString elem;
        if (!parse_quoted_toml_string(inner.mid(start, i - start), elem))
            return false;
        out.append(elem);

        while (i < n && inner.at(i).isSpace())
            ++i;
        if (i < n) {
            if (inner.at(i) != QLatin1Char(','))
                return false;
            ++i;
        }
    }
    return true;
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

bool is_valid_hex_rgb(QString const& value)
{
    if (value.size() != 7 || value.at(0) != QLatin1Char('#'))
        return false;
    for (qsizetype i = 1; i < 7; ++i) {
        char const c = value.at(i).toLatin1();
        bool const hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex)
            return false;
    }
    return true;
}

bool has_ascii_control_chars(QString const& value)
{
    for (QChar const ch : value) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
    }
    return false;
}

bool parse_simple_toml(
    QString const& content,
    std::function<void(QString const&, QString const&, QString const&)> const& visitor,
    QString* syntaxErrorOut = nullptr)
{
    QString currentSection;
    QStringList const lines = content.split(QLatin1Char('\n'));
    for (qsizetype lineIdx = 0; lineIdx < lines.size(); ++lineIdx) {
        QString const line = strip_toml_comment(lines.at(lineIdx)).trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith(QLatin1Char('['))) {
            if (!line.endsWith(QLatin1Char(']'))) {
                if (syntaxErrorOut)
                    *syntaxErrorOut = QStringLiteral("malformed section header '%1'").arg(line);
                return false;
            }
            // Skip array-of-tables [[...]] for now.
            if (line.startsWith(QStringLiteral("[[")))
                continue;
            currentSection = line.mid(1, line.size() - 2).trimmed();
            if (currentSection.isEmpty()) {
                if (syntaxErrorOut)
                    *syntaxErrorOut = QStringLiteral("empty section header []");
                return false;
            }
            continue;
        }
        qsizetype const eqIdx = line.indexOf(QLatin1Char('='));
        if (eqIdx <= 0) {
            if (syntaxErrorOut)
                *syntaxErrorOut = QStringLiteral("expected key = value on line %1").arg(lineIdx + 1);
            return false;
        }
        QString const key = line.left(eqIdx).trimmed();
        QString value = line.mid(eqIdx + 1).trimmed();

        // Support multi-line TOML arrays (`domains = [\n "a",\n "b",\n]`).
        if (value.startsWith(QLatin1Char('[')) && !is_balanced_toml_array(value)) {
            while (lineIdx + 1 < lines.size() && !is_balanced_toml_array(value)) {
                ++lineIdx;
                QString const nextPart = strip_toml_comment(lines.at(lineIdx)).trimmed();
                if (!nextPart.isEmpty())
                    value += QLatin1Char(' ') + nextPart;
            }
            if (!is_balanced_toml_array(value)) {
                if (syntaxErrorOut)
                    *syntaxErrorOut = QStringLiteral("unterminated array for key '%1'").arg(key);
                return false;
            }
        }

        if (key.isEmpty() || value.isEmpty()) {
            if (syntaxErrorOut)
                *syntaxErrorOut = QStringLiteral("incomplete assignment on line %1").arg(lineIdx + 1);
            return false;
        }
        visitor(currentSection, key, value);
    }
    return true;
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

enum class ReadFileStatus {
    Ok,
    NotFound,
    NotRegularFile,
    TooLarge,
    IoError,
};

struct ReadFileResult {
    ReadFileStatus status { ReadFileStatus::NotFound };
    QString content;
    QString error;
};

// Opens target non-blocking, verifies S_ISREG on the open fd (rejecting FIFOs,
// character/block devices, sockets, and directories without ever blocking), and
// performs a strictly bounded read up to maxBytes + 1 bytes.
ReadFileResult read_regular_file_utf8(QString const& path, qint64 maxBytes)
{
    ReadFileResult result;
    QByteArray const encoded = QFile::encodeName(path);
    if (encoded.isEmpty()) {
        result.status = ReadFileStatus::NotFound;
        return result;
    }

    int const fd = ::open(encoded.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int const errNo = errno;
        if (errNo == ENOENT) {
            result.status = ReadFileStatus::NotFound;
            return result;
        }
        if (errNo == EISDIR || errNo == ENXIO || errNo == EOPNOTSUPP) {
            result.status = ReadFileStatus::NotRegularFile;
            result.error = QStringLiteral("'%1' is not a regular file").arg(path);
            return result;
        }
        result.status = ReadFileStatus::IoError;
        result.error = QStringLiteral("unable to open '%1'").arg(path);
        return result;
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        result.status = ReadFileStatus::IoError;
        result.error = QStringLiteral("unable to stat '%1'").arg(path);
        return result;
    }

    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        result.status = ReadFileStatus::NotRegularFile;
        result.error = QStringLiteral("'%1' is not a regular file").arg(path);
        return result;
    }

    if (maxBytes > 0 && st.st_size > maxBytes) {
        ::close(fd);
        result.status = ReadFileStatus::TooLarge;
        result.error = QStringLiteral("'%1' exceeds maximum size of %2 bytes").arg(path).arg(maxBytes);
        return result;
    }

    QByteArray data;
    if (st.st_size > 0 && (maxBytes <= 0 || st.st_size <= maxBytes))
        data.reserve(static_cast<qsizetype>(st.st_size));

    char buf[8192];
    for (;;) {
        ssize_t const n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ::close(fd);
            result.status = ReadFileStatus::IoError;
            result.error = QStringLiteral("failed reading '%1'").arg(path);
            return result;
        }
        if (n == 0)
            break;
        if (maxBytes > 0 && static_cast<qint64>(data.size()) + static_cast<qint64>(n) > maxBytes) {
            ::close(fd);
            result.status = ReadFileStatus::TooLarge;
            result.error = QStringLiteral("'%1' exceeds maximum size of %2 bytes").arg(path).arg(maxBytes);
            return result;
        }
        data.append(buf, static_cast<qsizetype>(n));
    }

    ::close(fd);
    result.status = ReadFileStatus::Ok;
    result.content = QString::fromUtf8(data);
    return result;
}

}

RavelConfig::RavelConfig(bool autoLoadFromDisk, QObject* parent)
    : QObject(parent)
{
    m_reloadDebounceTimer.setSingleShot(true);
    m_reloadDebounceTimer.setInterval(120);
    connect(&m_reloadDebounceTimer, &QTimer::timeout, this, [this]() {
        reloadInternal(/*preservePreviousOnError=*/m_hasLoadedSuccessfullyOnce);
    });

    auto scheduleReload = [this](QString const&) {
        if (m_watchFiles)
            m_reloadDebounceTimer.start();
    };
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, scheduleReload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, scheduleReload);

    m_state = ConfigState {};
    if (autoLoadFromDisk) {
        loadFromPaths(defaultConfigPath(), defaultThemePath(), true);
    } else {
        recomputeDerivedState(m_state);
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

QString RavelConfig::normalizeFallbackDomainPattern(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return fail();

    QString const lowered = trimmed.toLower();
    QString const host = lowered.startsWith(QStringLiteral("*.")) ? lowered.mid(2) : lowered;
    if (host.isEmpty()
        || host.startsWith(QLatin1Char('.'))
        || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))
        || host.contains(QLatin1Char('*'))) {
        return fail();
    }

    for (QChar const ch : host) {
        ushort const u = ch.unicode();
        bool const validChar = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '-'
            || u == '.';
        if (!validChar)
            return fail();
    }

    if (ok)
        *ok = true;
    return lowered;
}

int RavelConfig::defaultSidebarWidthForDensityValue(QString const& density)
{
    if (density == QStringLiteral("compact"))
        return 280;
    if (density == QStringLiteral("comfortable"))
        return 336;
    return 308;
}

int RavelConfig::defaultSidebarWidthForDensity() const
{
    return defaultSidebarWidthForDensityValue(m_state.density);
}

void RavelConfig::loadFromPaths(QString const& configPath, QString const& themePath, bool watchFiles)
{
    m_reloadDebounceTimer.stop();
    m_configPath = configPath;
    m_themePath = themePath;
    m_watchFiles = watchFiles;
    m_hasLoadedSuccessfullyOnce = false;
    reloadInternal(/*preservePreviousOnError=*/false);
}

bool RavelConfig::loadFromTomlStrings(QString const& configToml, QString const& themeToml)
{
    m_reloadDebounceTimer.stop();
    m_configPath.clear();
    m_themePath.clear();
    m_includedThemePaths.clear();
    m_watchFiles = false;
    m_hasLoadedSuccessfullyOnce = false;
    updateFileWatchers();

    int const prevWidth = m_state.sidebarWidth;
    bool const prevCollapsed = m_state.sidebarCollapsed;
    bool const prevDark = m_state.darkMode;

    ConfigState candidate;
    m_lastConfigValid = true;
    m_lastConfigError.clear();

    if (!configToml.isEmpty()) {
        QString err;
        if (!applyConfigToml(candidate, configToml, err)) {
            candidate = ConfigState {};
            m_lastConfigValid = false;
            m_lastConfigError = err;
        }
    }
    if (m_lastConfigValid && !themeToml.isEmpty()) {
        QSet<QString> visited;
        QStringList includes;
        QString themeErr;
        if (!applyThemeToml(candidate, themeToml, QString(), 0, visited, includes, themeErr)) {
            candidate = ConfigState {};
            m_lastConfigValid = false;
            m_lastConfigError = themeErr;
        }
    }
    recomputeDerivedState(candidate);
    m_state = candidate;

    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
    if (m_state.sidebarWidth != prevWidth)
        emit sidebarWidthChanged();
    if (m_state.sidebarCollapsed != prevCollapsed)
        emit sidebarCollapsedChanged();
    return m_lastConfigValid;
}

void RavelConfig::reload()
{
    reloadInternal(/*preservePreviousOnError=*/m_hasLoadedSuccessfullyOnce);
}

void RavelConfig::reloadInternal(bool preservePreviousOnError)
{
    int const prevWidth = m_state.sidebarWidth;
    bool const prevCollapsed = m_state.sidebarCollapsed;
    bool const prevDark = m_state.darkMode;

    ConfigState candidate;
    bool valid = true;
    QString failedFileLabel = QStringLiteral("config.toml");
    QString err;

    if (!m_configPath.isEmpty()) {
        ReadFileResult const cfgRead = read_regular_file_utf8(m_configPath, kMaxConfigFileBytes);
        if (cfgRead.status == ReadFileStatus::Ok) {
            if (!cfgRead.content.isEmpty() && !applyConfigToml(candidate, cfgRead.content, err))
                valid = false;
        } else if (cfgRead.status != ReadFileStatus::NotFound) {
            valid = false;
            err = cfgRead.error;
        }
    }

    // Load external theme file BEFORE committing candidate so any syntax, validation,
    // FIFO/special-file, or oversized-file error rolls back cleanly with zero half-applied state.
    QSet<QString> visitedThemeFiles;
    QStringList collectedIncludes;
    if (valid) {
        QString const configBaseDir = m_configPath.isEmpty() ? QString() : QFileInfo(m_configPath).absolutePath();
        if (!candidate.themeInclude.isEmpty()) {
            QString const includePath = expand_include_path(candidate.themeInclude, configBaseDir);
            QFileInfo const incInfo(includePath);
            QString const canonical = incInfo.exists() ? incInfo.canonicalFilePath() : incInfo.absoluteFilePath();
            collectedIncludes.append(includePath);
            if (!canonical.isEmpty() && !visitedThemeFiles.contains(canonical)) {
                visitedThemeFiles.insert(canonical);
                ReadFileResult const incRead = read_regular_file_utf8(includePath, kMaxThemeFileBytes);
                if (incRead.status == ReadFileStatus::Ok) {
                    if (!incRead.content.isEmpty()
                        && !applyThemeToml(
                            candidate,
                            incRead.content,
                            incInfo.absolutePath(),
                            1,
                            visitedThemeFiles,
                            collectedIncludes,
                            err)) {
                        valid = false;
                        failedFileLabel = QStringLiteral("theme.toml");
                    }
                } else if (incRead.status != ReadFileStatus::NotFound) {
                    valid = false;
                    failedFileLabel = QStringLiteral("theme.toml");
                    err = incRead.error;
                }
            }
        } else if (!m_themePath.isEmpty()) {
            QFileInfo const themeInfo(m_themePath);
            QString const canonical = themeInfo.exists() ? themeInfo.canonicalFilePath() : themeInfo.absoluteFilePath();
            if (!canonical.isEmpty())
                visitedThemeFiles.insert(canonical);
            ReadFileResult const themeRead = read_regular_file_utf8(m_themePath, kMaxThemeFileBytes);
            if (themeRead.status == ReadFileStatus::Ok) {
                if (!themeRead.content.isEmpty()
                    && !applyThemeToml(
                        candidate,
                        themeRead.content,
                        themeInfo.absolutePath(),
                        0,
                        visitedThemeFiles,
                        collectedIncludes,
                        err)) {
                    valid = false;
                    failedFileLabel = QStringLiteral("theme.toml");
                }
            } else if (themeRead.status != ReadFileStatus::NotFound) {
                valid = false;
                failedFileLabel = QStringLiteral("theme.toml");
                err = themeRead.error;
            }
        }
    }

    if (!valid) {
        m_lastConfigValid = false;
        m_lastConfigError = err;
        if (preservePreviousOnError) {
            std::cerr << "ravel-shell: invalid " << failedFileLabel.toStdString()
                      << " (" << err.toStdString() << "); keeping previous settings\n";
            updateFileWatchers();
            emit configReloadWarning(
                QStringLiteral("%1 error \u2014 keeping previous settings (%2)").arg(failedFileLabel, err));
            return;
        }
        std::cerr << "ravel-shell: invalid " << failedFileLabel.toStdString()
                  << " (" << err.toStdString() << "); using safe defaults\n";
        candidate = ConfigState {};
        collectedIncludes.clear();
    } else {
        m_lastConfigValid = true;
        m_lastConfigError.clear();
        m_hasLoadedSuccessfullyOnce = true;
    }

    m_includedThemePaths = collectedIncludes;
    recomputeDerivedState(candidate);
    m_state = candidate;
    updateFileWatchers();

    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
    if (m_state.sidebarWidth != prevWidth)
        emit sidebarWidthChanged();
    if (m_state.sidebarCollapsed != prevCollapsed)
        emit sidebarCollapsedChanged();
}

void RavelConfig::refreshPlatformCapabilities()
{
    m_hasCapabilityOverride = false;
    bool const prevDark = m_state.darkMode;
    recomputeDerivedState(m_state);
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
}

void RavelConfig::setPlatformCapabilitiesForTesting(bool compositorBlurSupported, bool offscreen, bool tilingDesktop)
{
    m_hasCapabilityOverride = true;
    m_compositorBlurSupported = compositorBlurSupported;
    m_isOffscreen = offscreen;
    m_isTilingDesktop = tilingDesktop;
    bool const prevDark = m_state.darkMode;
    recomputeDerivedState(m_state);
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
}

void RavelConfig::setOsThemeState(std::optional<bool> osDarkMode, QColor const& osAccent)
{
    bool const darkUnchanged = (m_osDarkMode == osDarkMode);
    bool const accentUnchanged = (m_osAccent == osAccent);
    if (darkUnchanged && accentUnchanged)
        return;

    m_osDarkMode = osDarkMode;
    m_osAccent = osAccent.isValid() ? osAccent : QColor();

    bool const prevDark = m_state.darkMode;
    recomputeDerivedState(m_state);
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
}

void RavelConfig::setThemeMode(QString const& mode)
{
    if (mode != QStringLiteral("system") && mode != QStringLiteral("dark") && mode != QStringLiteral("light"))
        return;
    bool const prevDark = m_state.darkMode;
    if (m_state.themeMode == mode && m_state.themeModeExplicitInConfig)
        return;
    m_state.themeMode = mode;
    m_state.themeModeExplicitInConfig = true;
    recomputeDerivedState(m_state);
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
}

void RavelConfig::cycleThemeMode()
{
    if (m_state.themeMode == QStringLiteral("system"))
        setThemeMode(QStringLiteral("dark"));
    else if (m_state.themeMode == QStringLiteral("dark"))
        setThemeMode(QStringLiteral("light"));
    else
        setThemeMode(QStringLiteral("system"));
}

void RavelConfig::setSidebarWidth(int width)
{
    int const clamped = std::clamp(width, 220, 420);
    if (m_state.sidebarWidth == clamped)
        return;
    m_state.sidebarWidth = clamped;
    m_state.sidebarWidthExplicit = true;
    emit sidebarWidthChanged();
}

void RavelConfig::setSidebarCollapsed(bool collapsed)
{
    if (m_state.sidebarCollapsed == collapsed)
        return;
    m_state.sidebarCollapsed = collapsed;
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
    if (m_state.archiveAfter == value)
        return;
    m_state.archiveAfter = value;
    emit configChanged();
}

void RavelConfig::setCloseButtonBehavior(QString const& value)
{
    if (value != QStringLiteral("unload-then-close") && value != QStringLiteral("close"))
        return;
    if (m_state.closeButtonBehavior == value)
        return;
    m_state.closeButtonBehavior = value;
    emit configChanged();
}

void RavelConfig::setShowCloseOnActive(bool show)
{
    if (m_state.showCloseOnActive == show)
        return;
    m_state.showCloseOnActive = show;
    emit configChanged();
}

void RavelConfig::setEssentialGlow(QString const& mode)
{
    if (mode != QStringLiteral("favicon")
        && mode != QStringLiteral("workspace")
        && mode != QStringLiteral("os-theme")
        && mode != QStringLiteral("none")) {
        return;
    }
    if (m_state.essentialGlow == mode)
        return;
    m_state.essentialGlow = mode;
    emit configChanged();
}

void RavelConfig::setLinkOpenPosition(QString const& position)
{
    if (position != QStringLiteral("below-active")
        && position != QStringLiteral("bottom")
        && position != QStringLiteral("top")) {
        return;
    }
    if (m_state.linkOpenPosition == position)
        return;
    m_state.linkOpenPosition = position;
    emit configChanged();
}

void RavelConfig::setInheritFolder(bool inherit)
{
    if (m_state.inheritFolder == inherit)
        return;
    m_state.inheritFolder = inherit;
    emit configChanged();
}

void RavelConfig::setMediaAutoPip(bool enabled)
{
    if (m_state.mediaAutoPip == enabled)
        return;
    m_state.mediaAutoPip = enabled;
    emit configChanged();
}

void RavelConfig::setMediaMiniPlayer(bool enabled)
{
    if (m_state.mediaMiniPlayer == enabled)
        return;
    m_state.mediaMiniPlayer = enabled;
    emit configChanged();
}

void RavelConfig::setMediaMpris(bool enabled)
{
    if (m_state.mediaMpris == enabled)
        return;
    m_state.mediaMpris = enabled;
    emit configChanged();
}

void RavelConfig::setPeekEnabled(bool enabled)
{
    if (m_state.peekEnabled == enabled)
        return;
    m_state.peekEnabled = enabled;
    emit configChanged();
}

void RavelConfig::setPeekOpenExternalLinks(bool enabled)
{
    if (m_state.peekOpenExternalLinks == enabled)
        return;
    m_state.peekOpenExternalLinks = enabled;
    emit configChanged();
}

void RavelConfig::setFallbackBrowser(QString const& browser)
{
    QString const trimmed = browser.trimmed();
    if (trimmed.isEmpty() || has_ascii_control_chars(trimmed))
        return;
    if (m_state.fallbackBrowser == trimmed)
        return;
    m_state.fallbackBrowser = trimmed;
    emit configChanged();
}

void RavelConfig::setFallbackAutoRedirect(bool enabled)
{
    if (m_state.fallbackAutoRedirect == enabled)
        return;
    m_state.fallbackAutoRedirect = enabled;
    emit configChanged();
}

bool RavelConfig::setFallbackDomainEnabled(QString const& domain, bool enabled)
{
    bool ok = false;
    QString const normalized = normalizeFallbackDomainPattern(domain, &ok);
    if (!ok)
        return false;

    if (enabled) {
        if (m_state.fallbackDomains.contains(normalized))
            return false;
        m_state.fallbackDomains.append(normalized);
        emit configChanged();
        return true;
    }

    // Remove exact pattern or wildcard pattern matching this host.
    bool removedAny = false;
    QStringList kept;
    kept.reserve(m_state.fallbackDomains.size());
    for (QString const& pat : m_state.fallbackDomains) {
        bool matches = (pat == normalized);
        if (!matches && pat.startsWith(QStringLiteral("*."))) {
            QString const suffix = pat.mid(2);
            matches = (normalized == suffix || normalized.endsWith(QLatin1Char('.') + suffix));
        } else if (!matches && normalized.endsWith(QLatin1Char('.') + pat)) {
            matches = true;
        }
        if (matches)
            removedAny = true;
        else
            kept.append(pat);
    }
    if (!removedAny)
        return false;
    m_state.fallbackDomains = kept;
    emit configChanged();
    return true;
}

bool RavelConfig::applyConfigToml(ConfigState& target, QString const& content, QString& errorOut)
{
    bool sidebarSideExplicit = false;
    bool valid = true;

    auto fail = [&](QString const& msg) {
        if (valid) {
            valid = false;
            errorOut = msg;
        }
    };

    QString syntaxError;
    bool const parsedOk = parse_simple_toml(
        content,
        [&](QString const& section, QString const& key, QString const& rawValue) {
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
                        target.zeroChromeCommandBar = enabled;
                } else {
                    fail(QStringLiteral("unknown field '%1' in [zero_chrome]").arg(key));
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
                    if (!parse_toml_bool(rawValue, collapsed))
                        fail(QStringLiteral("sidebar.collapsed must be a boolean"));
                    else
                        target.sidebarCollapsed = collapsed;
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
                    fail(QStringLiteral("unknown field '%1' in [sidebar]").arg(key));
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
                    fail(QStringLiteral("unknown field '%1' in [window]").arg(key));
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
                    fail(QStringLiteral("unknown field '%1' in [theme]").arg(key));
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
                    // Validated/owned by tabs schema; kept for backward compatibility.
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
                } else if (key == QStringLiteral("inherit_folder")) {
                    bool inherit = true;
                    if (!parse_toml_bool(rawValue, inherit))
                        fail(QStringLiteral("tabs.inherit_folder must be a boolean"));
                    else
                        target.inheritFolder = inherit;
                } else {
                    fail(QStringLiteral("unknown field '%1' in [tabs]").arg(key));
                }
                return;
            }

            if (section == QStringLiteral("motion")) {
                if (key == QStringLiteral("mode")) {
                    QString const v = unquote_toml_string(rawValue);
                    if (v == QStringLiteral("full") || v == QStringLiteral("reduced") || v == QStringLiteral("off"))
                        target.motionMode = v;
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
                        target.peekEnabled = enabled;
                } else if (key == QStringLiteral("open_external_links_in_peek")) {
                    bool openExternal = true;
                    if (!parse_toml_bool(rawValue, openExternal))
                        fail(QStringLiteral("peek.open_external_links_in_peek must be a boolean"));
                    else
                        target.peekOpenExternalLinks = openExternal;
                } else {
                    fail(QStringLiteral("unknown field '%1' in [peek]").arg(key));
                }
                return;
            }

            if (section == QStringLiteral("fallback")) {
                if (key == QStringLiteral("browser")) {
                    QString v;
                    if (!parse_quoted_toml_string(rawValue, v) || v.trimmed().isEmpty() || has_ascii_control_chars(v))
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
                    fail(QStringLiteral("unknown field '%1' in [fallback]").arg(key));
                }
                return;
            }

            if (section == QStringLiteral("keys")) {
                if (key == QStringLiteral("toggle_sidebar")) {
                    QString const v = unquote_toml_string(rawValue).trimmed();
                    if (!v.isEmpty())
                        target.toggleSidebarKey = v;
                } else if (key == QStringLiteral("workspace_prev")) {
                    QString const v = unquote_toml_string(rawValue).trimmed();
                    if (!v.isEmpty())
                        target.workspacePrevKey = v;
                } else if (key == QStringLiteral("workspace_next")) {
                    QString const v = unquote_toml_string(rawValue).trimmed();
                    if (!v.isEmpty())
                        target.workspaceNextKey = v;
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
        return true;

    bool valid = true;
    auto fail = [&](QString const& msg) {
        if (valid) {
            valid = false;
            errorOut = msg;
        }
    };

    QString syntaxError;
    bool const parsedOk = parse_simple_toml(
        content,
        [&](QString const& section, QString const& key, QString const& rawValue) {
            if (!valid)
                return;

            if ((section.isEmpty() || section == QStringLiteral("theme")) && key == QStringLiteral("include")) {
                QString includeRaw;
                if (!parse_quoted_toml_string(rawValue, includeRaw)) {
                    fail(QStringLiteral("theme include must be a quoted path string"));
                    return;
                }
                QString const includePath = expand_include_path(includeRaw, baseDir);
                QFileInfo const incInfo(includePath);
                QString const canonical = incInfo.exists() ? incInfo.canonicalFilePath() : incInfo.absoluteFilePath();
                if (!collectedIncludePaths.contains(includePath))
                    collectedIncludePaths.append(includePath);
                if (!canonical.isEmpty() && visitedCanonicalPaths.contains(canonical))
                    return;
                if (!canonical.isEmpty())
                    visitedCanonicalPaths.insert(canonical);
                ReadFileResult const incRead = read_regular_file_utf8(includePath, kMaxThemeFileBytes);
                if (incRead.status == ReadFileStatus::Ok) {
                    if (!incRead.content.isEmpty()) {
                        QString nestedErr;
                        if (!applyThemeToml(
                                target,
                                incRead.content,
                                incInfo.absolutePath(),
                                includeDepth + 1,
                                visitedCanonicalPaths,
                                collectedIncludePaths,
                                nestedErr)) {
                            fail(nestedErr);
                        }
                    }
                } else if (incRead.status != ReadFileStatus::NotFound) {
                    fail(incRead.error);
                }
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
                auto parse_color = [&](QColor& dest, bool& flag) {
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
                    flag = true;
                };
                if (key == QStringLiteral("glass") || key == QStringLiteral("glass_tint")) {
                    parse_color(target.glassColor, target.hasCustomGlassColor);
                } else if (key == QStringLiteral("glass_opacity")) {
                    double op = 0.0;
                    if (!parse_toml_double(rawValue, op) || op < 0.0 || op > 1.0) {
                        fail(QStringLiteral("theme glass_opacity must be between 0.0 and 1.0"));
                    } else {
                        target.glassOpacity = op;
                        target.hasCustomGlassOpacity = true;
                    }
                } else if (key == QStringLiteral("elevated")) {
                    parse_color(target.elevatedColor, target.hasCustomElevatedColor);
                } else if (key == QStringLiteral("popover")) {
                    parse_color(target.popoverColor, target.hasCustomPopoverColor);
                } else if (key == QStringLiteral("accent")) {
                    parse_color(target.accent, target.hasCustomAccent);
                } else if (key == QStringLiteral("accent_text")) {
                    parse_color(target.accentText, target.hasCustomAccentText);
                } else if (key == QStringLiteral("danger")) {
                    parse_color(target.danger, target.hasCustomDanger);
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
                    if (!parse_quoted_toml_string(rawValue, fam)) {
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
                if (!parse_quoted_toml_string(rawValue, fam)) {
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

void RavelConfig::recomputeDerivedState(ConfigState& target) const
{
    QString effectiveMode = target.themeMode;
    if (!target.themeModeExplicitInConfig && target.hasThemeFileMode)
        effectiveMode = target.themeFileMode;

    if (effectiveMode == QStringLiteral("dark"))
        target.darkMode = true;
    else if (effectiveMode == QStringLiteral("light"))
        target.darkMode = false;
    else
        target.darkMode = m_osDarkMode.value_or(true);

    QColor const defaultAccent = target.darkMode
        ? QColor(QStringLiteral("#7AA2F7"))
        : QColor(QStringLiteral("#3D6FE0"));
    const_cast<RavelConfig*>(this)->m_resolvedOsAccent = m_osAccent.isValid() ? m_osAccent : defaultAccent;

    // Glass color precedence: [theme] glass_tint > theme.toml [colors] glass > dark/light default.
    if (!target.themeGlassTint.isEmpty()) {
        QColor const c(target.themeGlassTint);
        if (c.isValid())
            target.glassColor = c;
    } else if (!target.hasCustomGlassColor) {
        target.glassColor = target.darkMode ? QColor(QStringLiteral("#1E1D22")) : QColor(QStringLiteral("#F3F2F5"));
    }

    // Glass opacity precedence: [theme] glass_opacity > theme.toml [colors] glass_opacity > default.
    if (target.themeGlassOpacity.has_value())
        target.glassOpacity = std::clamp(*target.themeGlassOpacity, 0.0, 1.0);
    else if (!target.hasCustomGlassOpacity)
        target.glassOpacity = target.darkMode ? 0.78 : 0.80;

    if (!target.hasCustomElevatedColor)
        target.elevatedColor = target.darkMode ? QColor(QStringLiteral("#2B2A30")) : QColor(QStringLiteral("#FFFFFF"));
    if (!target.hasCustomPopoverColor)
        target.popoverColor = target.darkMode ? QColor(QStringLiteral("#262627")) : QColor(QStringLiteral("#FBFBFC"));

    // Accent precedence: explicit [theme] accent="#rrggbb" > theme.toml [colors] accent > OS portal accent > default.
    if (target.themeAccentExplicitInConfig && target.themeAccent != QStringLiteral("system")) {
        QColor const c(target.themeAccent);
        if (c.isValid())
            target.accent = c;
    } else if (target.hasCustomAccent) {
        // Keep theme.toml [colors] accent.
    } else {
        target.accent = m_resolvedOsAccent;
    }

    if (!target.hasCustomAccentText)
        target.accentText = target.darkMode ? QColor(QStringLiteral("#0B0D12")) : QColor(QStringLiteral("#FFFFFF"));
    if (!target.hasCustomDanger)
        target.danger = target.darkMode ? QColor(QStringLiteral("#F26D6D")) : QColor(QStringLiteral("#D93C3C"));
    if (!target.hasCustomWorkspaceTintAlpha)
        target.workspaceTintAlpha = target.darkMode ? 0.08 : 0.06;

    if (!target.themeFontFamily.isEmpty())
        target.fontFamily = target.themeFontFamily;
    else if (!target.hasCustomFontFamily)
        target.fontFamily = QStringLiteral("Inter");

    bool const blurSupported = m_hasCapabilityOverride
        ? m_compositorBlurSupported
        : GlassBridge::compositorSupportsBlur();
    bool const offscreen = m_hasCapabilityOverride
        ? m_isOffscreen
        : GlassBridge::isOffscreenPlatform();
    bool const tiling = m_hasCapabilityOverride
        ? m_isTilingDesktop
        : GlassBridge::isTilingDesktop();

    target.glassAvailable = GlassBridge::resolveGlassAvailable(target.glassMode, blurSupported, offscreen);
    target.effectiveWindowControls = GlassBridge::resolveWindowControls(target.windowControls, tiling);
}

void RavelConfig::updateFileWatchers()
{
    QStringList const watchedFiles = m_watcher.files();
    if (!watchedFiles.isEmpty())
        m_watcher.removePaths(watchedFiles);
    QStringList const watchedDirs = m_watcher.directories();
    if (!watchedDirs.isEmpty())
        m_watcher.removePaths(watchedDirs);

    if (!m_watchFiles)
        return;

    auto watchFileAndParentDir = [this](QString const& filePath) {
        if (filePath.isEmpty())
            return;
        QFileInfo const info(filePath);
        QString const parentDir = info.absolutePath();
        if (!parentDir.isEmpty() && QDir(parentDir).exists() && !m_watcher.directories().contains(parentDir))
            m_watcher.addPath(parentDir);
        if (info.exists() && info.isFile() && !m_watcher.files().contains(filePath))
            m_watcher.addPath(filePath);
    };

    watchFileAndParentDir(m_configPath);
    watchFileAndParentDir(m_themePath);
    for (QString const& incPath : m_includedThemePaths)
        watchFileAndParentDir(incPath);
}

}
