#include "config/RavelConfig.h"
#include "config/HostEnvironment.h"
#include "model/UrlDisplayParts.h"

#include "config/PrivateFolders.h"
#include "config/PublicWebUrl.h"
#include "config/SafeFileRead.h"
#include "config/TomlLite.h"
#include "config/TomlReader.h"
#include "engine/GlassBridge.h"

#include <AK/String.h>
#include <AK/StringView.h>
#include <LibURL/Parser.h>
#include <LibURL/PublicSuffixData.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <netinet/in.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

constexpr qint64 kMaxConfigFileBytes = 1024 * 1024;
constexpr qint64 kMaxThemeFileBytes = 256 * 1024;
constexpr int kMaxThemeIncludeDepth = 4;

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

QByteArray sha256_bytes(QByteArray const& data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

bool is_test_binary_name(QString const& appName)
{
    QString const lower = appName.trimmed().toLower();
    return lower.contains(QStringLiteral("test"));
}

bool path_is_under_dir(QString const& path, QString const& baseDir)
{
    if (path.isEmpty() || baseDir.isEmpty())
        return false;
    QString const cleanPath = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    QString cleanBase = QDir::cleanPath(QFileInfo(baseDir).absoluteFilePath());
    if (!cleanBase.endsWith(QLatin1Char('/')))
        cleanBase.append(QLatin1Char('/'));
    return cleanPath.startsWith(cleanBase);
}

}

RavelConfig::RavelConfig(bool autoLoadFromDisk, QObject* parent)
    : QObject(parent)
{
    m_reloadDebounceTimer.setSingleShot(true);
    m_reloadDebounceTimer.setInterval(120);
    connect(&m_reloadDebounceTimer, &QTimer::timeout, this, [this]() {
        reloadInternal(/*preservePreviousOnError=*/m_hasLoadedSuccessfullyOnce, /*allowDigestShortCircuit=*/true);
    });

    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(150);
    connect(&m_saveTimer, &QTimer::timeout, this, &RavelConfig::flushPendingWrites);

    m_saveMaxWaitTimer.setSingleShot(true);
    m_saveMaxWaitTimer.setInterval(1000);
    connect(&m_saveMaxWaitTimer, &QTimer::timeout, this, &RavelConfig::flushPendingWrites);

    m_savedResetTimer.setSingleShot(true);
    m_savedResetTimer.setInterval(1500);
    connect(&m_savedResetTimer, &QTimer::timeout, this, [this]() {
        if (m_saveState == QStringLiteral("saved") && m_pendingEdits.isEmpty())
            setSaveState(QStringLiteral("idle"), {}, false);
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

QStringList RavelConfig::knownConfigSections()
{
    return kKnownConfigSections;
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

QString RavelConfig::normalizeFallbackDomain(QString const& raw) const
{
    bool ok = false;
    QString const normalized = extractFallbackDomainFromUserInput(raw, &ok);
    return ok ? normalized : QString();
}

bool RavelConfig::isValidAutomationTrust(QString const& trust)
{
    return trust == QStringLiteral("off")
        || trust == QStringLiteral("read-only")
        || trust == QStringLiteral("full-control");
}

bool RavelConfig::isValidLoginsMode(QString const& mode)
{
    return mode == QStringLiteral("shared")
        || mode == QStringLiteral("sandboxed")
        || mode == QStringLiteral("own");
}

bool RavelConfig::isAutomationSpaceKey(QString const& spaceKey)
{
    return spaceKey.trimmed().compare(QStringLiteral("automation"), Qt::CaseInsensitive) == 0;
}

void RavelConfig::setConfigWarnings(QStringList warnings)
{
    warnings.sort();
    if (warnings == m_configWarnings)
        return;
    m_configWarnings = warnings;
    if (!m_configWarnings.isEmpty()) {
        std::cerr << "ravel-shell: warning: ignoring unknown config entries in "
                  << (m_configPath.isEmpty() ? std::string("config.toml") : m_configPath.toStdString()) << ": "
                  << m_configWarnings.join(QStringLiteral(", ")).toStdString()
                  << " (they may come from a newer Ravel)\n";
    }
    emit persistenceStateChanged();
}

bool RavelConfig::isValidWebMode(QString const& mode)
{
    return mode == QStringLiteral("allowed-only")
        || mode == QStringLiteral("public");
}

bool RavelConfig::isValidSleepLevel(QString const& level)
{
    // Exact, like the Rust parser (serde kebab-case).
    QString const& v = level;
    return v == QStringLiteral("always-awake") || v == QStringLiteral("doze") || v == QStringLiteral("freeze")
        || v == QStringLiteral("unload");
}

bool RavelConfig::isValidSleepDuration(QString const& value)
{
    // Exact, like ravel_ipc::parse_sleep_duration_minutes and SleepPolicy::parseDuration:
    // 1 to 6 digits, then m, h or d, from 1 minute to 7 days. No spaces.
    static QRegularExpression const re(QStringLiteral("^([0-9]{1,6})([mhd])$"));
    QRegularExpressionMatch const m = re.match(value);
    if (!m.hasMatch())
        return false;
    qlonglong minutes = m.captured(1).toLongLong();
    QChar const unit = m.captured(2).at(0);
    if (unit == QLatin1Char('h'))
        minutes *= 60;
    else if (unit == QLatin1Char('d'))
        minutes *= 24 * 60;
    return minutes >= 1 && minutes <= 7 * 24 * 60;
}

std::optional<quint64> RavelConfig::parseMemoryBudgetMib(QString const& value)
{
    // Exact, like ravel_ipc::parse_memory_budget_mib: 1 to 6 ASCII digits, then "mb" or "gb",
    // from 512 MiB to 128 GiB. No spaces.
    static QRegularExpression const re(QStringLiteral("^([0-9]{1,6})(mb|gb)$"));
    QRegularExpressionMatch const m = re.match(value);
    if (!m.hasMatch())
        return std::nullopt;
    bool ok = false;
    quint64 const n = m.captured(1).toULongLong(&ok);
    if (!ok)
        return std::nullopt;
    quint64 const mult = (m.captured(2) == QStringLiteral("gb")) ? 1024ULL : 1ULL;
    if (n > (128ULL * 1024ULL) / mult)
        return std::nullopt;
    quint64 const mib = n * mult;
    if (mib < 512ULL || mib > 128ULL * 1024ULL)
        return std::nullopt;
    return mib;
}

bool RavelConfig::isValidMemoryBudget(QString const& value)
{
    return value == QStringLiteral("auto") || value == QStringLiteral("off")
        || parseMemoryBudgetMib(value).has_value();
}

quint64 RavelConfig::autoMemoryBudgetBytes(quint64 memTotalBytes)
{
    constexpr quint64 kMin = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    constexpr quint64 kMax = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    constexpr quint64 kFallback = 3ULL * 1024ULL * 1024ULL * 1024ULL;
    if (memTotalBytes == 0)
        return kFallback;
    quint64 const target = static_cast<quint64>(static_cast<double>(memTotalBytes) * 0.15);
    return std::clamp(target, kMin, kMax);
}

quint64 RavelConfig::readSystemMemTotalBytes()
{
    QFile f(QStringLiteral("/proc/meminfo"));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    for (QByteArray const& rawLine : f.read(8192).split('\n')) {
        QList<QByteArray> const parts = rawLine.simplified().split(' ');
        if (parts.size() >= 2 && parts.at(0) == "MemTotal:") {
            bool ok = false;
            quint64 const kb = parts.at(1).toULongLong(&ok);
            if (ok)
                return kb * 1024ULL;
        }
    }
    return 0;
}

QString RavelConfig::formatMemoryBudgetLabel(quint64 bytes)
{
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    constexpr double kMiB = 1024.0 * 1024.0;
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        double const gb = static_cast<double>(bytes) / kGiB;
        double const rounded = std::round(gb * 10.0) / 10.0;
        if (std::abs(rounded - std::round(rounded)) < 0.05)
            return QStringLiteral("%1 GB").arg(static_cast<qint64>(std::round(rounded)));
        return QStringLiteral("%1 GB").arg(QString::number(rounded, 'f', 1));
    }
    quint64 const mb = std::max<quint64>(1, static_cast<quint64>(std::round(static_cast<double>(bytes) / kMiB)));
    return QStringLiteral("%1 MB").arg(mb);
}

QString RavelConfig::lifecycleAutoMemoryBudgetLabel() const
{
    return formatMemoryBudgetLabel(autoMemoryBudgetBytes(readSystemMemTotalBytes()));
}

QString RavelConfig::lifecycleKindSleep(QString const& kind) const
{
    if (kind == QStringLiteral("essentials"))
        return m_state.lifecycleEssentialsSleep;
    if (kind == QStringLiteral("pinned"))
        return m_state.lifecyclePinnedSleep;
    if (kind == QStringLiteral("today"))
        return m_state.lifecycleTodaySleep;
    return {};
}

QString RavelConfig::lifecycleKindUnloadAfter(QString const& kind) const
{
    if (kind == QStringLiteral("essentials"))
        return m_state.lifecycleEssentialsUnloadAfter;
    if (kind == QStringLiteral("pinned"))
        return m_state.lifecyclePinnedUnloadAfter;
    if (kind == QStringLiteral("today"))
        return m_state.lifecycleTodayUnloadAfter;
    return {};
}

bool RavelConfig::lifecycleExemptPinnedMigrated() const
{
    // The new tables win over the legacy key; with both pinned and Essentials set explicitly,
    // exempt_pinned no longer changes anything.
    return m_state.lifecycleExemptPinnedExplicit && m_state.lifecycleExemptPinned
        && (m_state.lifecyclePinnedSleep.isEmpty() || m_state.lifecycleEssentialsSleep.isEmpty());
}

QString RavelConfig::normalizeSpaceAutomationKey(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 64)
        return fail();
    QString const lowered = trimmed.toLower();
    for (QChar const ch : lowered) {
        ushort const u = ch.unicode();
        bool const valid = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '-'
            || u == '_';
        if (!valid)
            return fail();
    }
    if (ok)
        *ok = true;
    return lowered;
}

QString RavelConfig::slugifySpaceName(QString const& raw)
{
    QString out;
    bool prevDash = false;
    for (QChar const ch : raw.trimmed()) {
        QChar const lower = ch.toLower();
        ushort const u = lower.unicode();
        if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '_') {
            out.append(lower);
            prevDash = false;
        } else if ((u == '-' || lower.isSpace()) && !out.isEmpty() && !prevDash) {
            out.append(QLatin1Char('-'));
            prevDash = true;
        }
        if (out.size() >= 64)
            break;
    }
    while (out.endsWith(QLatin1Char('-')))
        out.chop(1);
    return out;
}

namespace {

bool is_bare_common_public_suffix(QString const& host)
{
    static const QSet<QString> kPublicSuffixes = {
        // Common multi-label ccTLD public suffixes
        QStringLiteral("co.uk"),
        QStringLiteral("org.uk"),
        QStringLiteral("gov.uk"),
        QStringLiteral("ac.uk"),
        QStringLiteral("me.uk"),
        QStringLiteral("net.uk"),
        QStringLiteral("com.au"),
        QStringLiteral("net.au"),
        QStringLiteral("org.au"),
        QStringLiteral("gov.au"),
        QStringLiteral("edu.au"),
        QStringLiteral("co.nz"),
        QStringLiteral("org.nz"),
        QStringLiteral("net.nz"),
        QStringLiteral("govt.nz"),
        QStringLiteral("ac.nz"),
        QStringLiteral("co.jp"),
        QStringLiteral("ne.jp"),
        QStringLiteral("or.jp"),
        QStringLiteral("go.jp"),
        QStringLiteral("ac.jp"),
        QStringLiteral("com.br"),
        QStringLiteral("org.br"),
        QStringLiteral("gov.br"),
        QStringLiteral("net.br"),
        QStringLiteral("co.in"),
        QStringLiteral("org.in"),
        QStringLiteral("gov.in"),
        QStringLiteral("com.cn"),
        QStringLiteral("org.cn"),
        QStringLiteral("gov.cn"),
        QStringLiteral("net.cn"),
        QStringLiteral("edu.cn"),
        QStringLiteral("com.mx"),
        QStringLiteral("com.sg"),
        QStringLiteral("com.hk"),
        QStringLiteral("com.tw"),
        QStringLiteral("co.kr"),
        QStringLiteral("co.za"),
        QStringLiteral("com.tr"),
        QStringLiteral("com.ar"),
        QStringLiteral("com.pl"),
        QStringLiteral("com.ua"),
        QStringLiteral("org.ua"),
        QStringLiteral("net.ua"),
        QStringLiteral("gov.ua"),
        QStringLiteral("co.at"),
        QStringLiteral("or.at"),
        QStringLiteral("com.es"),
        QStringLiteral("org.es"),
        QStringLiteral("nom.es"),
        QStringLiteral("co.ke"),
        QStringLiteral("or.ke"),
        QStringLiteral("com.pk"),
        QStringLiteral("org.pk"),
        QStringLiteral("net.pk"),
        QStringLiteral("com.co"),
        QStringLiteral("com.pe"),
        QStringLiteral("com.ve"),
        QStringLiteral("com.eg"),
        QStringLiteral("com.ng"),
        QStringLiteral("com.my"),
        QStringLiteral("com.ph"),
        QStringLiteral("com.vn"),
        QStringLiteral("co.id"),
        QStringLiteral("co.th"),
        QStringLiteral("co.il"),
        QStringLiteral("com.ru"),
        QStringLiteral("org.ru"),
        QStringLiteral("com.pt"),
        QStringLiteral("com.gr"),
        QStringLiteral("com.sa"),
        QStringLiteral("com.ae"),
        // Major multi-tenant hosting / PaaS private public suffixes
        QStringLiteral("github.io"),
        QStringLiteral("gitlab.io"),
        QStringLiteral("herokuapp.com"),
        QStringLiteral("blogspot.com"),
        QStringLiteral("ngrok.io"),
        QStringLiteral("ngrok-free.app"),
        QStringLiteral("azurestaticapps.net"),
        QStringLiteral("azurewebsites.net"),
        QStringLiteral("pages.dev"),
        QStringLiteral("workers.dev"),
        QStringLiteral("vercel.app"),
        QStringLiteral("netlify.app"),
        QStringLiteral("appspot.com"),
        QStringLiteral("amazonaws.com"),
        QStringLiteral("s3.amazonaws.com"),
        QStringLiteral("cloudfront.net"),
        QStringLiteral("firebaseapp.com"),
        QStringLiteral("web.app"),
        QStringLiteral("fly.dev"),
        QStringLiteral("onrender.com"),
        QStringLiteral("railway.app"),
        QStringLiteral("replit.dev"),
        QStringLiteral("surge.sh"),
    };
    if (kPublicSuffixes.contains(host))
        return true;

    QByteArray const utf8 = host.toUtf8();
    return URL::PublicSuffixData::is_matching_public_suffix(
        AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())),
        URL::PublicSuffixData::IncludeStarRule::Yes);
}

bool extract_host_from_user_url_input(QString const& raw, QString& outHost)
{
    outHost.clear();
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 2048)
        return false;

    for (QChar const ch : trimmed) {
        ushort const u = ch.unicode();
        if (u <= 0x20 || u == 0x7f || ch.isSpace())
            return false;
    }

    if (trimmed.startsWith(QLatin1Char('/')))
        return false;

    QString candidateUrl;
    qsizetype const schemeSep = trimmed.indexOf(QStringLiteral("://"));
    if (schemeSep >= 0) {
        QString const scheme = trimmed.left(schemeSep).toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return false;
        if (schemeSep + 3 >= trimmed.size() || trimmed.at(schemeSep + 3) == QLatin1Char('/'))
            return false;
        candidateUrl = trimmed;
    } else {
        qsizetype authEnd = trimmed.size();
        for (qsizetype i = 0; i < trimmed.size(); ++i) {
            QChar const c = trimmed.at(i);
            if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
                authEnd = i;
                break;
            }
        }
        QString const authority = trimmed.left(authEnd);
        if (authority.isEmpty() || authority.contains(QLatin1Char(':')))
            return false;
        candidateUrl = QStringLiteral("https://") + trimmed;
    }

    qsizetype const afterScheme = candidateUrl.indexOf(QStringLiteral("://")) + 3;
    qsizetype rawAuthEnd = candidateUrl.size();
    for (qsizetype i = afterScheme; i < candidateUrl.size(); ++i) {
        QChar const c = candidateUrl.at(i);
        if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
            rawAuthEnd = i;
            break;
        }
    }
    QString const rawAuthority = candidateUrl.mid(afterScheme, rawAuthEnd - afterScheme);
    if (rawAuthority.isEmpty()
        || rawAuthority.contains(QLatin1Char(':'))
        || rawAuthority.contains(QLatin1Char('@'))
        || rawAuthority.contains(QLatin1Char('\\'))) {
        return false;
    }

    QUrl const url(candidateUrl, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative() || url.port() != -1)
        return false;
    if (!url.userInfo().isEmpty() || !url.userName().isEmpty() || !url.password().isEmpty())
        return false;

    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    if (host.isEmpty() || host.endsWith(QStringLiteral("..")))
        return false;
    if (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty())
        return false;

    outHost = host;
    return true;
}

}

QString RavelConfig::extractFallbackDomainFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return fail();

    if (trimmed.startsWith(QStringLiteral("*.")))
        return normalizeFallbackDomainPattern(trimmed, ok);

    QString host;
    if (!extract_host_from_user_url_input(trimmed, host))
        return fail();

    if (host.startsWith(QStringLiteral("www."))) {
        QString const stripped = host.mid(4);
        if (!stripped.contains(QLatin1Char('.')) || is_bare_common_public_suffix(stripped))
            return fail();
        host = stripped;
    } else if (host != QStringLiteral("localhost")
        && host != QStringLiteral("127.0.0.1")
        && is_bare_common_public_suffix(host)) {
        return fail();
    }

    return normalizeFallbackDomainPattern(host, ok);
}

static bool isValidIpv4Literal(QString const& lowered)
{
    QStringList const parts = lowered.split(QLatin1Char('.'));
    if (parts.size() != 4)
        return false;
    for (QString const& part : parts) {
        if (part.isEmpty() || part.size() > 3)
            return false;
        if (part.size() > 1 && part.startsWith(QLatin1Char('0')))
            return false;
        bool ok = false;
        int const octet = part.toInt(&ok, 10);
        if (!ok || octet < 0 || octet > 255)
            return false;
        for (QChar const ch : part) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
                return false;
        }
    }
    return true;
}

static QString normalizeHostDomainPattern(QString const& raw, bool allowAnyIpv4, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 253)
        return fail();

    QString const lowered = trimmed.toLower();
    if (lowered == QStringLiteral("localhost")
        || lowered == QStringLiteral("127.0.0.1")
        || (allowAnyIpv4 && isValidIpv4Literal(lowered))) {
        if (ok)
            *ok = true;
        return lowered;
    }

    if (lowered.startsWith(QLatin1Char('.'))
        || lowered.endsWith(QLatin1Char('.'))
        || lowered.contains(QStringLiteral(".."))) {
        return fail();
    }

    for (QChar const ch : lowered) {
        ushort const u = ch.unicode();
        bool const valid = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '-'
            || u == '.';
        if (!valid)
            return fail();
    }

    QStringList const labels = lowered.split(QLatin1Char('.'));
    if (labels.size() < 2)
        return fail();

    for (QString const& label : labels) {
        if (label.isEmpty()
            || label.size() > 63
            || label.startsWith(QLatin1Char('-'))
            || label.endsWith(QLatin1Char('-'))) {
            return fail();
        }
    }

    QString const& tld = labels.last();
    if (tld.size() < 2)
        return fail();
    for (QChar const ch : tld) {
        ushort const u = ch.unicode();
        if (u < 'a' || u > 'z')
            return fail();
    }

    if (is_bare_common_public_suffix(lowered))
        return fail();

    if (ok)
        *ok = true;
    return lowered;
}

QString RavelConfig::normalizeAutomationDomainPattern(QString const& raw, bool* ok)
{
    return normalizeHostDomainPattern(raw, false, ok);
}

QString RavelConfig::extractAutomationDomainFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString host;
    if (!extract_host_from_user_url_input(raw, host))
        return fail();

    if (host.startsWith(QStringLiteral("www."))) {
        QString const stripped = host.mid(4);
        if (!stripped.contains(QLatin1Char('.')))
            return fail();
        host = stripped;
    }

    return normalizeAutomationDomainPattern(host, ok);
}

QString RavelConfig::normalizeBoostDomain(QString const& raw, bool* ok)
{
    return normalizeAutomationDomainPattern(raw, ok);
}

QString RavelConfig::extractBoostDomainFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString host;
    if (!extract_host_from_user_url_input(raw, host))
        return fail();

    return normalizeBoostDomain(host, ok);
}

QString RavelConfig::normalizePrivacySitePattern(QString const& raw, bool* ok)
{
    return normalizeHostDomainPattern(raw, true, ok);
}

QString RavelConfig::extractPrivacySiteFromUserInput(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };

    QString host;
    if (!extract_host_from_user_url_input(raw, host))
        return fail();

    return normalizePrivacySitePattern(host, ok);
}

QString RavelConfig::siteHostForPrivacyUrl(QString const& urlStr)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    bool ok = false;
    QString const normalized = normalizePrivacySitePattern(host, &ok);
    return ok ? normalized : QString();
}

bool RavelConfig::isValidPeekLinkTarget(QString const& value)
{
    return value == QStringLiteral("peek") || value == QStringLiteral("normal");
}

QString RavelConfig::normalizePeekSiteKey(QString const& raw, bool* ok)
{
    return normalizeHostDomainPattern(raw, true, ok);
}

QString RavelConfig::registrableDomainForUrl(QString const& urlStr)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty())
        return {};
    if (host == QStringLiteral("localhost") || isValidIpv4Literal(host) || host.contains(QLatin1Char(':')))
        return host;

    QByteArray const utf8 = host.toUtf8();
    auto const registrable = URL::PublicSuffixData::find_matching_registrable_domain(
        AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())),
        URL::PublicSuffixData::IncludeStarRule::Yes);
    if (registrable.has_value()) {
        auto const view = registrable->bytes_as_string_view();
        QString const domain = QString::fromUtf8(view.characters_without_null_termination(), static_cast<qsizetype>(view.length())).toLower();
        if (!domain.isEmpty())
            return domain;
    }
    return host;
}

bool RavelConfig::isCrossSiteWebNavigation(QString const& sourceUrl, QString const& targetUrl)
{
    QString const sourceSite = registrableDomainForUrl(sourceUrl);
    QString const targetSite = registrableDomainForUrl(targetUrl);
    if (sourceSite.isEmpty() || targetSite.isEmpty())
        return false;
    return sourceSite != targetSite;
}

bool RavelConfig::isLikelyAuthOrOAuthUrl(QString const& urlStr)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString const host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    if (host.startsWith(QStringLiteral("accounts."))
        || host.startsWith(QStringLiteral("auth."))
        || host.startsWith(QStringLiteral("login."))
        || host.startsWith(QStringLiteral("signin."))
        || host.startsWith(QStringLiteral("sso."))
        || host.startsWith(QStringLiteral("idp."))
        || host.startsWith(QStringLiteral("oauth."))) {
        return true;
    }

    static QStringList const kAuthPrefixes = {
        QStringLiteral("login"),
        QStringLiteral("signin"),
        QStringLiteral("sign-in"),
        QStringLiteral("sign_in"),
        QStringLiteral("logout"),
        QStringLiteral("signout"),
        QStringLiteral("sign-out"),
        QStringLiteral("sign_out"),
        QStringLiteral("oauth"),
        QStringLiteral("auth"),
        QStringLiteral("authorize"),
        QStringLiteral("sso"),
        QStringLiteral("saml"),
        QStringLiteral("oidc"),
        QStringLiteral("openid"),
        QStringLiteral("idp"),
        QStringLiteral("consent"),
        QStringLiteral("accounts"),
        QStringLiteral("callback"),
        QStringLiteral("servicelogin"),
    };
    QStringList const segments = url.path().toLower().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (QString const& seg : segments) {
        for (QString const& prefix : kAuthPrefixes) {
            if (seg == prefix)
                return true;
            if (seg.startsWith(prefix) && seg.size() > prefix.size()) {
                QChar const next = seg.at(prefix.size());
                if (next == QLatin1Char('-') || next == QLatin1Char('_')
                    || (next.unicode() >= '0' && next.unicode() <= '9')) {
                    return true;
                }
            }
        }
    }

    if (url.hasQuery()) {
        QUrlQuery const query(url);
        auto const items = query.queryItems(QUrl::FullyEncoded);
        for (auto const& item : items) {
            QString const key = item.first.trimmed().toLower();
            if (key == QStringLiteral("client_id")
                || key == QStringLiteral("redirect_uri")
                || key == QStringLiteral("response_type")
                || key == QStringLiteral("oauth_token")
                || key == QStringLiteral("samlrequest")) {
                return true;
            }
        }
    }
    return false;
}

QString RavelConfig::unwrapCrossSiteRedirectWrapper(QString const& sourceUrl, QString const& targetUrl)
{
    if (registrableDomainForUrl(sourceUrl).isEmpty() || registrableDomainForUrl(targetUrl).isEmpty())
        return {};
    if (isCrossSiteWebNavigation(sourceUrl, targetUrl))
        return {};

    QUrl const url(targetUrl.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative() || !url.hasQuery())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};

    QString const host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    QStringList const segments = url.path().toLower().split(QLatin1Char('/'), Qt::SkipEmptyParts);

    auto isDeniedSegment = [](QString const& seg) -> bool {
        static QStringList const kDeniedPrefixes = {
            QStringLiteral("login"),
            QStringLiteral("signin"),
            QStringLiteral("sign-in"),
            QStringLiteral("sign_in"),
            QStringLiteral("logout"),
            QStringLiteral("signout"),
            QStringLiteral("sign-out"),
            QStringLiteral("sign_out"),
            QStringLiteral("oauth"),
            QStringLiteral("auth"),
            QStringLiteral("authorize"),
            QStringLiteral("sso"),
            QStringLiteral("saml"),
            QStringLiteral("oidc"),
            QStringLiteral("openid"),
            QStringLiteral("idp"),
            QStringLiteral("consent"),
            QStringLiteral("search"),
            QStringLiteral("find"),
            QStringLiteral("account"),
            QStringLiteral("accounts"),
            QStringLiteral("callback"),
            QStringLiteral("session"),
            QStringLiteral("servicelogin"),
        };
        for (QString const& denied : kDeniedPrefixes) {
            if (seg == denied)
                return true;
            if (seg.startsWith(denied) && seg.size() > denied.size()) {
                QChar const next = seg.at(denied.size());
                if (next == QLatin1Char('-') || next == QLatin1Char('_')
                    || (next.unicode() >= '0' && next.unicode() <= '9')) {
                    return true;
                }
            }
        }
        return false;
    };
    for (QString const& seg : segments) {
        if (isDeniedSegment(seg))
            return {};
    }

    bool const isWrapperHost = host.startsWith(QStringLiteral("l."))
        || host.startsWith(QStringLiteral("lm."))
        || host.startsWith(QStringLiteral("out."))
        || host.startsWith(QStringLiteral("away."))
        || host.startsWith(QStringLiteral("redirect."))
        || host.startsWith(QStringLiteral("redir."))
        || host.contains(QStringLiteral(".safelinks."));

    auto isStrongWrapperSegment = [](QString const& seg) -> bool {
        static QStringList const kWrapperSegments = {
            QStringLiteral("url"),
            QStringLiteral("redirect"),
            QStringLiteral("redir"),
            QStringLiteral("out"),
            QStringLiteral("away"),
            QStringLiteral("exit"),
            QStringLiteral("leave"),
            QStringLiteral("jump"),
            QStringLiteral("bounce"),
            QStringLiteral("deref"),
            QStringLiteral("l.php"),
            QStringLiteral("safelink"),
        };
        if (kWrapperSegments.contains(seg))
            return true;
        return seg.startsWith(QStringLiteral("url-redirect"))
            || seg.startsWith(QStringLiteral("url_redirect"))
            || seg.startsWith(QStringLiteral("link-redirect"))
            || seg.startsWith(QStringLiteral("link_redirect"));
    };
    auto isSingleSegmentWrapper = [](QString const& seg) -> bool {
        return seg == QStringLiteral("l")
            || seg == QStringLiteral("go")
            || seg == QStringLiteral("link");
    };
    bool isWrapperPath = false;
    if (!segments.isEmpty()) {
        isWrapperPath = isStrongWrapperSegment(segments.last())
            || (segments.size() == 1 && isSingleSegmentWrapper(segments.first()));
    }
    if (!isWrapperHost && !isWrapperPath)
        return {};

    // Reuse the shared public-web URL guard so public pages never unwrap into private/local
    // addresses (loopback, RFC1918, link-local, ULA, .local/.internal, single-label names)
    // and no page ever unwraps targets with userinfo (user:pass@).
    QUrl const parsedSource(sourceUrl.trimmed(), QUrl::StrictMode);
    QString const encodedSource = parsedSource.isValid()
        ? parsedSource.toString(QUrl::FullyEncoded)
        : sourceUrl.trimmed();
    QString srcNorm, srcHost, srcMsg;
    bool const sourceIsLocal = (PublicWebUrl::checkPublicWebUrl(encodedSource, srcNorm, srcHost, srcMsg) == PublicWebCheck::NotPublic);

    QUrlQuery const query(url);
    auto const items = query.queryItems(QUrl::FullyEncoded);
    for (auto const& item : items) {
        QString const key = item.first.trimmed().toLower();
        if (key != QStringLiteral("q")
            && key != QStringLiteral("url")
            && key != QStringLiteral("u")
            && key != QStringLiteral("target")
            && key != QStringLiteral("dest")
            && key != QStringLiteral("redirect")) {
            continue;
        }
        QString const decoded = QUrl::fromPercentEncoding(item.second.toUtf8()).trimmed();
        if (decoded.isEmpty())
            continue;
        QString resolvedUrl = decoded;
        QUrl candidate(decoded, QUrl::StrictMode);
        if (!candidate.isValid() || candidate.isRelative()) {
            // Gmail data-saferedirecturl often leaves single-encoded %20 etc. inside q=https://...
            // so percent-decoding produces raw spaces; re-encode cleanly while refusing control chars/backslashes.
            bool unsafeChars = false;
            for (QChar const ch : decoded) {
                ushort const u = ch.unicode();
                if (u <= 0x1F || u == 0x7F || u == '\\') {
                    unsafeChars = true;
                    break;
                }
            }
            if (unsafeChars)
                continue;
            QUrl const tolerant(decoded, QUrl::TolerantMode);
            if (!tolerant.isValid() || tolerant.isRelative())
                continue;
            QString const reencoded = tolerant.toString(QUrl::FullyEncoded);
            candidate = QUrl(reencoded, QUrl::StrictMode);
            if (!candidate.isValid() || candidate.isRelative())
                continue;
            resolvedUrl = reencoded;
        }
        QString const candScheme = candidate.scheme().toLower();
        if (candScheme != QStringLiteral("http") && candScheme != QStringLiteral("https"))
            continue;
        if (!candidate.userInfo().isEmpty())
            continue;
        if (registrableDomainForUrl(resolvedUrl).isEmpty())
            continue;

        QString const encodedCandidate = candidate.toString(QUrl::FullyEncoded);
        QString candNorm, candHost, candMsg;
        PublicWebCheck const candCheck = PublicWebUrl::checkPublicWebUrl(encodedCandidate, candNorm, candHost, candMsg);
        if (candCheck == PublicWebCheck::InvalidUrl)
            continue;
        if (candCheck == PublicWebCheck::NotPublic && !sourceIsLocal)
            continue;

        if (isCrossSiteWebNavigation(sourceUrl, resolvedUrl))
            return resolvedUrl;
    }
    return {};
}

QString RavelConfig::normalizeVimHintChars(QString const& raw, bool* ok)
{
    static const QString kDefaultHintChars = QStringLiteral("asdfghjkl");
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return kDefaultHintChars;
    };

    QString const trimmed = raw.trimmed();
    if (trimmed.size() < 4 || trimmed.size() > 26)
        return fail();

    QString const lowered = trimmed.toLower();
    bool seen[26] {};
    for (QChar const ch : lowered) {
        ushort const u = ch.unicode();
        if (u < 'a' || u > 'z')
            return fail();
        int const idx = static_cast<int>(u - 'a');
        if (seen[idx])
            return fail();
        seen[idx] = true;
    }

    if (ok)
        *ok = true;
    return lowered;
}

QString RavelConfig::normalizeAutomationDomain(QString const& raw) const
{
    bool ok = false;
    QString const normalized = extractAutomationDomainFromUserInput(raw, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::normalizePrivacySite(QString const& raw) const
{
    bool ok = false;
    QString const normalized = extractPrivacySiteFromUserInput(raw, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::privacySiteHostForUrl(QString const& urlStr) const
{
    return siteHostForPrivacyUrl(urlStr);
}

RavelConfig::PrivacySettings RavelConfig::privacySettings() const
{
    return PrivacySettings {
        m_state.privacyBlockAdsAndTrackers,
        m_state.privacyHideCookiePopups,
        m_state.privacyUpdateListsDaily,
        m_state.privacyAllowedSites,
    };
}

RavelConfig::PrivacySettings RavelConfig::loadPrivacySettingsFromFile(QString const& configPath)
{
    PrivacySettings defaults;
    if (configPath.isEmpty())
        return defaults;
    ReadFileResult const cfgRead = readRegularFileUtf8(configPath, kMaxConfigFileBytes);
    if (cfgRead.status != ReadFileStatus::Ok || !Toml::isValidUtf8(cfgRead.rawBytes) || cfgRead.content.isEmpty())
        return defaults;
    ConfigState parsed;
    QString err;
    if (!applyConfigToml(parsed, cfgRead.content, err))
        return defaults;
    return PrivacySettings {
        parsed.privacyBlockAdsAndTrackers,
        parsed.privacyHideCookiePopups,
        parsed.privacyUpdateListsDaily,
        parsed.privacyAllowedSites,
    };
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

void RavelConfig::setPersistenceEnabled(bool enabled)
{
    if (enabled) {
        QString const appName = QCoreApplication::instance() ? QCoreApplication::applicationName() : QString();
        if (m_configPath == defaultConfigPath() && is_test_binary_name(appName)) {
            std::cerr << "ravel-shell: refusing to enable config persistence against default user config in test binary '"
                      << appName.toStdString() << "'\n";
            m_persistenceEnabled = false;
            refreshPersistenceStateFromDisk();
            return;
        }
        if (qEnvironmentVariable("RAVEL_TEST_SANDBOX") == QStringLiteral("1")) {
            QString tmpBase = QString::fromLocal8Bit(qgetenv("TMPDIR")).trimmed();
            if (tmpBase.isEmpty())
                tmpBase = QDir::tempPath();
            if (!path_is_under_dir(m_configPath, tmpBase) && !path_is_under_dir(m_configPath, QDir::tempPath())) {
                std::cerr << "ravel-shell: refusing to enable config persistence outside temp sandbox ('"
                          << m_configPath.toStdString() << "')\n";
                m_persistenceEnabled = false;
                refreshPersistenceStateFromDisk();
                return;
            }
        }
    }

    if (m_persistenceEnabled == enabled)
        return;
    m_persistenceEnabled = enabled;
    refreshPersistenceStateFromDisk();
}

void RavelConfig::setStartupAlphaBuffer(bool enabled)
{
    if (m_startupAlphaBuffer == enabled)
        return;
    m_startupAlphaBuffer = enabled;
    emit configChanged();
}

QString RavelConfig::configFileDisplayPath() const
{
    if (m_configPath.isEmpty())
        return QStringLiteral("~/.config/ravel/config.toml");
    QString const home = QDir::homePath();
    if (!home.isEmpty() && m_configPath.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + m_configPath.mid(home.size());
    return m_configPath;
}

QString RavelConfig::configDirDisplayPath() const
{
    QString const file = configFileDisplayPath();
    qsizetype const slash = file.lastIndexOf(QLatin1Char('/'));
    return slash > 0 ? file.left(slash) : file;
}

QString RavelConfig::themeFilePath() const
{
    return m_resolvedThemeFilePath;
}

QVariantMap RavelConfig::themeFileValues() const
{
    QVariantMap map;
    if (m_state.hasThemeFileMode)
        map.insert(QStringLiteral("mode"), m_state.themeFileMode);
    if (m_state.themeFileAccent.has_value())
        map.insert(QStringLiteral("accent"), m_state.themeFileAccent->name().toUpper());
    if (m_state.themeFileGlassColor.has_value())
        map.insert(QStringLiteral("glassColor"), m_state.themeFileGlassColor->name().toUpper());
    if (m_state.themeFileGlassOpacity.has_value())
        map.insert(QStringLiteral("glassOpacity"), *m_state.themeFileGlassOpacity);
    return map;
}

void RavelConfig::setSaveState(QString const& state, QString const& message, bool readOnly)
{
    if (m_saveState == state && m_saveStateMessage == message && m_readOnlyConfig == readOnly)
        return;
    m_saveState = state;
    m_saveStateMessage = message;
    m_readOnlyConfig = readOnly;
    emit persistenceStateChanged();
}

RavelConfig::TargetProbeResult RavelConfig::probeWriteTarget() const
{
    TargetProbeResult result;
    if (m_configPath.isEmpty()) {
        result.status = TargetProbeStatus::BlockedNoPath;
        result.message = QStringLiteral("No config file path is configured.");
        return result;
    }

    QByteArray const encodedPath = QFile::encodeName(m_configPath);
    struct stat lst {};
    if (::lstat(encodedPath.constData(), &lst) != 0) {
        if (errno == ENOENT) {
            // No file yet: it can be made if the nearest folder that exists lets us make things in it.
            QString const folder = nearestExistingFolder(QFileInfo(m_configPath).absolutePath());
            if (folder.isEmpty() || ::access(QFile::encodeName(folder).constData(), W_OK | X_OK) != 0) {
                result.status = TargetProbeStatus::ReadOnlyFile;
                result.message = QStringLiteral("Your config directory is read-only. Changes last until you quit.");
                return result;
            }
            result.status = TargetProbeStatus::WritableCreate;
            result.targetPath = m_configPath;
            return result;
        }
        result.status = TargetProbeStatus::BlockedNotRegular;
        result.message = QStringLiteral("Unable to inspect config.toml.");
        return result;
    }

    if (S_ISLNK(lst.st_mode)) {
        QFileInfo const linkInfo(m_configPath);
        QString const canonical = linkInfo.canonicalFilePath();
        if (canonical.isEmpty()) {
            result.status = TargetProbeStatus::ReadOnlySymlink;
            result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
            return result;
        }
        QByteArray const encodedTarget = QFile::encodeName(canonical);
        struct stat tst {};
        if (::stat(encodedTarget.constData(), &tst) != 0) {
            result.status = TargetProbeStatus::ReadOnlySymlink;
            result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
            return result;
        }
        if (!S_ISREG(tst.st_mode)) {
            result.status = TargetProbeStatus::BlockedNotRegular;
            result.message = QStringLiteral("config.toml target is not a regular file.");
            return result;
        }
        if (tst.st_size > kMaxConfigFileBytes) {
            result.status = TargetProbeStatus::BlockedTooLarge;
            result.message = QStringLiteral("config.toml exceeds 1 MiB.");
            return result;
        }
        QString const targetDir = QFileInfo(canonical).absolutePath();
        if (::access(encodedTarget.constData(), W_OK) == 0
            && ::access(QFile::encodeName(targetDir).constData(), W_OK) == 0) {
            result.status = TargetProbeStatus::WritableExisting;
            result.targetPath = canonical;
            return result;
        }
        result.status = TargetProbeStatus::ReadOnlySymlink;
        result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
        return result;
    }

    if (!S_ISREG(lst.st_mode)) {
        result.status = TargetProbeStatus::BlockedNotRegular;
        result.message = QStringLiteral("config.toml is not a regular file.");
        return result;
    }

    if (lst.st_size > kMaxConfigFileBytes) {
        result.status = TargetProbeStatus::BlockedTooLarge;
        result.message = QStringLiteral("config.toml exceeds 1 MiB.");
        return result;
    }

    QString const parentDir = QFileInfo(m_configPath).absolutePath();
    if (::access(encodedPath.constData(), W_OK) != 0
        || ::access(QFile::encodeName(parentDir).constData(), W_OK) != 0) {
        result.status = TargetProbeStatus::ReadOnlyFile;
        result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
        return result;
    }

    result.status = TargetProbeStatus::WritableExisting;
    result.targetPath = m_configPath;
    return result;
}

void RavelConfig::refreshPersistenceStateFromDisk()
{
    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }
    if (!m_persistenceEnabled) {
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }

    TargetProbeResult const probe = probeWriteTarget();
    switch (probe.status) {
    case TargetProbeStatus::WritableExisting:
    case TargetProbeStatus::WritableCreate:
        if (!m_pendingEdits.isEmpty())
            setSaveState(QStringLiteral("pending"), {}, false);
        else if (m_saveState != QStringLiteral("saved"))
            setSaveState(QStringLiteral("idle"), {}, false);
        else
            m_readOnlyConfig = false;
        break;
    case TargetProbeStatus::ReadOnlySymlink:
    case TargetProbeStatus::ReadOnlyFile:
        setSaveState(QStringLiteral("session-only"), probe.message, true);
        break;
    case TargetProbeStatus::BlockedNotRegular:
    case TargetProbeStatus::BlockedTooLarge:
    case TargetProbeStatus::BlockedNoPath:
        setSaveState(QStringLiteral("blocked"), probe.message, false);
        break;
    }
}

QMap<QString, QByteArray> RavelConfig::computeCurrentFileDigests(bool* allReadableOut) const
{
    QMap<QString, QByteArray> digests;
    bool allReadable = true;

    auto digestPath = [&](QString const& path, qint64 maxBytes) {
        if (path.isEmpty() || digests.contains(path))
            return;
        ReadFileResult const res = readRegularFileUtf8(path, maxBytes);
        if (res.status == ReadFileStatus::Ok) {
            digests.insert(path, sha256_bytes(res.rawBytes));
        } else if (res.status == ReadFileStatus::NotFound) {
            digests.insert(path, QByteArrayLiteral("<missing>"));
        } else {
            allReadable = false;
            digests.insert(path, QByteArrayLiteral("<error>"));
        }
    };

    digestPath(m_configPath, kMaxConfigFileBytes);
    digestPath(m_themePath, kMaxThemeFileBytes);
    for (QString const& inc : m_includedThemePaths)
        digestPath(inc, kMaxThemeFileBytes);

    if (allReadableOut)
        *allReadableOut = allReadable;
    return digests;
}

void RavelConfig::loadFromPaths(QString const& configPath, QString const& themePath, bool watchFiles)
{
    m_reloadDebounceTimer.stop();
    m_saveTimer.stop();
    m_saveMaxWaitTimer.stop();
    m_savedResetTimer.stop();
    m_pendingEdits.clear();
    m_sessionOverrides.clear();
    m_appliedDigests.clear();
    m_configPath = configPath;
    m_themePath = themePath;
    m_resolvedThemeFilePath.clear();
    m_watchFiles = watchFiles;
    m_hasLoadedSuccessfullyOnce = false;
    reloadInternal(/*preservePreviousOnError=*/false, /*allowDigestShortCircuit=*/false);
    emit persistenceStateChanged();
}

bool RavelConfig::loadFromTomlStrings(QString const& configToml, QString const& themeToml)
{
    m_reloadDebounceTimer.stop();
    m_saveTimer.stop();
    m_saveMaxWaitTimer.stop();
    m_savedResetTimer.stop();
    m_pendingEdits.clear();
    m_sessionOverrides.clear();
    m_appliedDigests.clear();
    m_configPath.clear();
    m_themePath.clear();
    m_resolvedThemeFilePath.clear();
    m_includedThemePaths.clear();
    m_watchFiles = false;
    m_hasLoadedSuccessfullyOnce = false;
    updateFileWatchers();

    int const prevWidth = m_state.sidebarWidth;
    bool const prevCollapsed = m_state.sidebarCollapsed;
    bool const prevDark = m_state.darkMode;

    ConfigState candidate;
    m_lastConfigValid = true;
    m_lastConfigFileValid = true;
    m_lastConfigError.clear();
    m_lastThemeError.clear();

    QStringList warnings;
    if (!configToml.isEmpty()) {
        QString err;
        if (!applyConfigToml(candidate, configToml, err, &warnings)) {
            candidate = ConfigState {};
            m_lastConfigValid = false;
            m_lastConfigFileValid = false;
            m_lastConfigError = err;
            warnings.clear();
        }
    }
    setConfigWarnings(warnings);
    if (m_lastConfigValid && !themeToml.isEmpty()) {
        QSet<QString> visited;
        QStringList includes;
        QString themeErr;
        if (!applyThemeToml(candidate, themeToml, QString(), 0, visited, includes, themeErr)) {
            candidate = ConfigState {};
            m_lastConfigValid = false;
            m_lastThemeError = themeErr;
            m_lastConfigError = themeErr;
        }
    }
    recomputeDerivedState(candidate);
    m_state = candidate;
    ++m_automationRevision;
    refreshPersistenceStateFromDisk();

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
    reloadInternal(/*preservePreviousOnError=*/m_hasLoadedSuccessfullyOnce, /*allowDigestShortCircuit=*/false);
}

void RavelConfig::reloadInternal(bool preservePreviousOnError, bool allowDigestShortCircuit)
{
    if (allowDigestShortCircuit && m_hasLoadedSuccessfullyOnce && m_lastConfigValid && m_lastConfigFileValid
        && !m_appliedDigests.isEmpty() && m_pendingEdits.isEmpty()) {
        bool allReadable = false;
        QMap<QString, QByteArray> const currentDigests = computeCurrentFileDigests(&allReadable);
        if (allReadable && currentDigests == m_appliedDigests) {
            updateFileWatchers();
            refreshPersistenceStateFromDisk();
            return;
        }
    }

    int const prevWidth = m_state.sidebarWidth;
    bool const prevCollapsed = m_state.sidebarCollapsed;
    bool const prevDark = m_state.darkMode;

    ConfigState candidate;
    QStringList fileWarnings;
    bool valid = true;
    bool configFileValid = true;
    QString failedFileLabel = QStringLiteral("config.toml");
    QString err;

    ConfigEditMap overlay = m_sessionOverrides;
    for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
        overlay.insert(it.key(), it.value());

    if (!m_configPath.isEmpty()) {
        ReadFileResult const cfgRead = readRegularFileUtf8(m_configPath, kMaxConfigFileBytes);
        if (cfgRead.status == ReadFileStatus::Ok) {
            // Validate raw disk config first so invalid files keep configEditable == false.
            ConfigState rawCheck;
            if (!Toml::isValidUtf8(cfgRead.rawBytes)) {
                // RAV-57 M2: Rust's loader refuses a file that isn't UTF-8; so does the shell.
                valid = false;
                configFileValid = false;
                err = QStringLiteral("config.toml is not valid UTF-8");
            } else if (!cfgRead.content.isEmpty() && !applyConfigToml(rawCheck, cfgRead.content, err)) {
                valid = false;
                configFileValid = false;
            } else {
                QString const candidateText = overlay.isEmpty()
                    ? cfgRead.content
                    : ConfigTomlEditor::apply(cfgRead.content, overlay);
                if (!candidateText.isEmpty() && !applyConfigToml(candidate, candidateText, err, &fileWarnings)) {
                    // Unsaved Settings edits that don't fit this file: the file itself is fine, so
                    // use it as it is (the save then reports the problem) rather than treating
                    // the user's config as broken.
                    std::cerr << "ravel-shell: unsaved settings don't apply to config.toml (" << err.toStdString()
                              << "); using the file as it is\n";
                    candidate = ConfigState {};
                    fileWarnings.clear();
                    err.clear();
                    if (!cfgRead.content.isEmpty())
                        applyConfigToml(candidate, cfgRead.content, err, &fileWarnings);
                }
            }
        } else if (cfgRead.status == ReadFileStatus::NotFound) {
            if (!overlay.isEmpty()) {
                QString const candidateText = ConfigTomlEditor::apply(QString(), overlay);
                if (!candidateText.isEmpty() && !applyConfigToml(candidate, candidateText, err)) {
                    std::cerr << "ravel-shell: unsaved settings don't form a valid config.toml (" << err.toStdString()
                              << "); using defaults\n";
                    candidate = ConfigState {};
                    err.clear();
                }
            }
        } else {
            valid = false;
            configFileValid = false;
            err = cfgRead.error;
        }
    }

    // Load external theme file BEFORE committing candidate so any syntax, validation,
    // FIFO/special-file, or oversized-file error rolls back cleanly with zero half-applied state.
    QSet<QString> visitedThemeFiles;
    QStringList collectedIncludes;
    QString resolvedThemePath;
    if (valid) {
        QString const configBaseDir = m_configPath.isEmpty() ? QString() : QFileInfo(m_configPath).absolutePath();
        if (!candidate.themeInclude.isEmpty()) {
            QString const includePath = expand_include_path(candidate.themeInclude, configBaseDir);
            QFileInfo const incInfo(includePath);
            QString const canonical = incInfo.exists() ? incInfo.canonicalFilePath() : incInfo.absoluteFilePath();
            collectedIncludes.append(includePath);
            resolvedThemePath = includePath;
            if (!canonical.isEmpty() && !visitedThemeFiles.contains(canonical)) {
                visitedThemeFiles.insert(canonical);
                ReadFileResult const incRead = readRegularFileUtf8(includePath, kMaxThemeFileBytes);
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
            ReadFileResult const themeRead = readRegularFileUtf8(m_themePath, kMaxThemeFileBytes);
            if (themeRead.status == ReadFileStatus::Ok) {
                resolvedThemePath = m_themePath;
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
        if (!configFileValid) {
            m_lastConfigFileValid = false;
            m_lastConfigError = err;
            setSaveState(QStringLiteral("blocked"), err, false);
        } else {
            m_lastConfigFileValid = true;
            m_lastConfigError = err;
            m_lastThemeError = err;
            refreshPersistenceStateFromDisk();
        }
        if (preservePreviousOnError) {
            // RAV-57 M1: a config that breaks while Ravel runs keeps the last good *looks* (theme,
            // sidebar, tabs, ...) so the window doesn't jump, but automation fails closed: the
            // agent bridge turns off, exactly as `ravel status` / raveld see a broken file. When
            // only theme.toml broke, config.toml itself read fine, so its automation settings apply.
            bool const prevAutomation = m_state.automationEnabled;
            if (!configFileValid) {
                m_state.automationEnabled = false;
            } else {
                m_state.automationEnabled = candidate.automationEnabled;
                m_state.automationSpaceEnabled = candidate.automationSpaceEnabled;
                m_state.automationDefaultTrust = candidate.automationDefaultTrust;
                m_state.automationAllowAgentAuth = candidate.automationAllowAgentAuth;
                m_state.automationUploadFolders = candidate.automationUploadFolders;
                m_state.automationSpaces = candidate.automationSpaces;
            }
            ++m_automationRevision;
            std::cerr << "ravel-shell: invalid " << failedFileLabel.toStdString()
                      << " (" << err.toStdString() << "); keeping previous settings"
                      << (!configFileValid && prevAutomation ? ", automation is off until it is fixed" : "") << "\n";
            updateFileWatchers();
            emit configChanged();
            emit persistenceStateChanged();
            emit configReloadWarning(!configFileValid && prevAutomation
                    ? QStringLiteral("%1 error \u2014 keeping previous settings; automation is off until it is fixed (%2)")
                          .arg(failedFileLabel, err)
                    : QStringLiteral("%1 error \u2014 keeping previous settings (%2)").arg(failedFileLabel, err));
            return;
        }
        std::cerr << "ravel-shell: invalid " << failedFileLabel.toStdString()
                  << " (" << err.toStdString() << "); using safe defaults\n";
        candidate = ConfigState {};
        collectedIncludes.clear();
        resolvedThemePath.clear();
    } else {
        m_lastConfigValid = true;
        m_lastConfigFileValid = true;
        m_lastConfigError.clear();
        m_lastThemeError.clear();
        setConfigWarnings(fileWarnings);
        // Carry runtime-only fields across reloads when not explicitly set in config.toml.
        if (m_hasLoadedSuccessfullyOnce) {
            if (!candidate.sidebarWidthExplicit)
                candidate.sidebarWidth = m_state.sidebarWidth;
            if (!candidate.sidebarCollapsedExplicit)
                candidate.sidebarCollapsed = m_state.sidebarCollapsed;
        }
        m_hasLoadedSuccessfullyOnce = true;
    }

    m_includedThemePaths = collectedIncludes;
    m_resolvedThemeFilePath = resolvedThemePath;
    recomputeDerivedState(candidate);
    m_state = candidate;
    if (valid)
        m_appliedDigests = computeCurrentFileDigests();
    updateFileWatchers();
    refreshPersistenceStateFromDisk();

    if (valid && !m_pendingEdits.isEmpty() && m_persistenceEnabled && !m_readOnlyConfig) {
        setSaveState(QStringLiteral("pending"), {}, false);
        m_saveTimer.start();
        if (!m_saveMaxWaitTimer.isActive())
            m_saveMaxWaitTimer.start();
    }

    ++m_automationRevision;
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
    if (m_state.sidebarWidth != prevWidth)
        emit sidebarWidthChanged();
    if (m_state.sidebarCollapsed != prevCollapsed)
        emit sidebarCollapsedChanged();
}

void RavelConfig::commitSetting(
    QString const& section,
    QString const& key,
    ConfigTomlValue const& value,
    std::function<void(ConfigState&)> const& mutate)
{
    bool const prevDark = m_state.darkMode;
    mutate(m_state);
    recomputeDerivedState(m_state);
    ++m_automationRevision;

    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();

    m_savedResetTimer.stop();
    m_pendingEdits.insert({ section, key }, value);

    if (!m_persistenceEnabled) {
        m_sessionOverrides.insert({ section, key }, value);
        m_pendingEdits.remove({ section, key });
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }

    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }

    setSaveState(QStringLiteral("pending"), {}, m_readOnlyConfig);
    m_saveTimer.start();
    if (!m_saveMaxWaitTimer.isActive())
        m_saveMaxWaitTimer.start();
}

void RavelConfig::flushPendingWrites()
{
    m_saveTimer.stop();
    m_saveMaxWaitTimer.stop();

    if (m_pendingEdits.isEmpty())
        return;

    if (!m_persistenceEnabled) {
        for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
            m_sessionOverrides.insert(it.key(), it.value());
        m_pendingEdits.clear();
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }

    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }

    TargetProbeResult const probe = probeWriteTarget();
    if (probe.status == TargetProbeStatus::ReadOnlySymlink || probe.status == TargetProbeStatus::ReadOnlyFile) {
        for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
            m_sessionOverrides.insert(it.key(), it.value());
        m_pendingEdits.clear();
        setSaveState(QStringLiteral("session-only"), probe.message, true);
        return;
    }
    if (probe.status == TargetProbeStatus::BlockedNotRegular
        || probe.status == TargetProbeStatus::BlockedTooLarge
        || probe.status == TargetProbeStatus::BlockedNoPath) {
        setSaveState(QStringLiteral("blocked"), probe.message, false);
        return;
    }

    QString diskText;
    QFileDevice::Permissions existingPerms = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    bool const creatingNewFile = (probe.status == TargetProbeStatus::WritableCreate);

    if (creatingNewFile) {
        QFileInfo const fi(probe.targetPath);
        QString const dirPath = fi.absolutePath();
        bool const dirExistedBefore = QDir(dirPath).exists();
        if (!dirExistedBefore) {
            if (!makePrivateFolder(dirPath)) {
                setSaveState(QStringLiteral("error"), QStringLiteral("Unable to create config directory."), false);
                return;
            }
            ::chmod(QFile::encodeName(dirPath).constData(), 0700);
        }
        diskText = ConfigTomlEditor::defaultFileHeader();
    } else {
        existingPerms = QFile::permissions(probe.targetPath);
        ReadFileResult const fresh = readRegularFileUtf8(probe.targetPath, kMaxConfigFileBytes);
        if (fresh.status == ReadFileStatus::NotRegularFile || fresh.status == ReadFileStatus::TooLarge) {
            setSaveState(QStringLiteral("blocked"), fresh.error, false);
            return;
        }
        if (fresh.status != ReadFileStatus::Ok) {
            setSaveState(QStringLiteral("error"), fresh.error, false);
            return;
        }
        diskText = fresh.content;
    }

    bool editable = true;
    QString const newText = ConfigTomlEditor::apply(diskText, m_pendingEdits, &editable);
    if (!editable) {
        // The file changed on disk into something that isn't valid TOML since the last reload.
        setSaveState(QStringLiteral("blocked"), QStringLiteral("config.toml has a syntax error; fix it before saving."), false);
        return;
    }
    if (!creatingNewFile && newText == diskText) {
        m_pendingEdits.clear();
        setSaveState(QStringLiteral("saved"), {}, false);
        m_savedResetTimer.start();
        emit configSaved();
        return;
    }

    ConfigState validationScratch;
    QString validationErr;
    if (!applyConfigToml(validationScratch, newText, validationErr)) {
        std::cerr << "ravel-shell: refusing to write invalid config (" << validationErr.toStdString() << ")\n";
        setSaveState(QStringLiteral("error"), validationErr, false);
        return;
    }

    QByteArray const newBytes = newText.toUtf8();
    QSaveFile saveFile(probe.targetPath);
    saveFile.setDirectWriteFallback(false);
    if (!saveFile.open(QIODevice::WriteOnly)) {
        setSaveState(QStringLiteral("error"), saveFile.errorString(), false);
        return;
    }
    if (saveFile.write(newBytes) != newBytes.size()) {
        saveFile.cancelWriting();
        setSaveState(QStringLiteral("error"), saveFile.errorString(), false);
        return;
    }
    saveFile.setPermissions(
        creatingNewFile ? (QFileDevice::ReadOwner | QFileDevice::WriteOwner) : existingPerms);
    if (!saveFile.commit()) {
        setSaveState(QStringLiteral("error"), saveFile.errorString(), false);
        return;
    }

    if (creatingNewFile) {
        ::chmod(QFile::encodeName(probe.targetPath).constData(), 0600);
    } else {
        QFile::setPermissions(probe.targetPath, existingPerms);
    }

    m_appliedDigests[m_configPath] = sha256_bytes(newBytes);
    m_pendingEdits.clear();
    updateFileWatchers();
    setSaveState(QStringLiteral("saved"), {}, false);
    m_savedResetTimer.start();
    emit configSaved();
}

bool RavelConfig::openConfigFile()
{
    if (m_configPath.isEmpty())
        return false;
    if (!QFileInfo::exists(m_configPath)) {
        if (!m_persistenceEnabled)
            return false;
        QString const dirPath = QFileInfo(m_configPath).absolutePath();
        bool const dirExisted = QDir(dirPath).exists();
        if (!dirExisted) {
            if (!makePrivateFolder(dirPath))
                return false;
            ::chmod(QFile::encodeName(dirPath).constData(), 0700);
        }
        QByteArray const headerBytes = ConfigTomlEditor::defaultFileHeader().toUtf8();
        QSaveFile sf(m_configPath);
        sf.setDirectWriteFallback(false);
        if (!sf.open(QIODevice::WriteOnly) || sf.write(headerBytes) != headerBytes.size()) {
            sf.cancelWriting();
            return false;
        }
        sf.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (!sf.commit())
            return false;
        ::chmod(QFile::encodeName(m_configPath).constData(), 0600);
        m_appliedDigests[m_configPath] = sha256_bytes(headerBytes);
        updateFileWatchers();
    }
    if (m_desktopOpenSuppressed) {
        ++m_desktopOpenRequests;
        m_lastDesktopOpenTarget = m_configPath;
        return true;
    }
    return HostEnvironment::openUrl(QUrl::fromLocalFile(m_configPath));
}

bool RavelConfig::openConfigFolder()
{
    if (m_configPath.isEmpty())
        return false;
    QString const dirPath = QFileInfo(m_configPath).absolutePath();
    if (!QDir(dirPath).exists())
        return false;
    if (m_desktopOpenSuppressed) {
        ++m_desktopOpenRequests;
        m_lastDesktopOpenTarget = dirPath;
        return true;
    }
    return HostEnvironment::openUrl(QUrl::fromLocalFile(dirPath));
}

bool RavelConfig::openThemeFile()
{
    if (m_resolvedThemeFilePath.isEmpty() || !QFileInfo::exists(m_resolvedThemeFilePath))
        return false;
    return HostEnvironment::openUrl(QUrl::fromLocalFile(m_resolvedThemeFilePath));
}

QString RavelConfig::pendingTomlSnippet() const
{
    ConfigEditMap combined = m_sessionOverrides;
    for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
        combined.insert(it.key(), it.value());
    return ConfigTomlEditor::apply(QString(), combined);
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

void RavelConfig::setOsAnimationsEnabled(std::optional<bool> enabled)
{
    if (m_osAnimationsEnabled == enabled)
        return;
    m_osAnimationsEnabled = enabled;
    recomputeDerivedState(m_state);
    emit configChanged();
}

bool RavelConfig::isExternalPaletteProvider(QString const& provider)
{
    return provider == QStringLiteral("runic")
        || provider == QStringLiteral("walker")
        || provider == QStringLiteral("vicinae")
        || provider == QStringLiteral("fuzzel")
        || provider == QStringLiteral("rofi")
        || provider == QStringLiteral("wofi")
        || provider == QStringLiteral("krunner")
        || provider == QStringLiteral("tofi")
        || provider == QStringLiteral("anyrun");
}

bool RavelConfig::isValidPaletteProvider(QString const& provider)
{
    return provider == QStringLiteral("builtin")
        || provider == QStringLiteral("auto")
        || provider == QStringLiteral("none")
        || isExternalPaletteProvider(provider);
}

bool RavelConfig::isValidCredentialsProvider(QString const& provider)
{
    return provider == QStringLiteral("auto")
        || provider == QStringLiteral("1password")
        || provider == QStringLiteral("secret-service")
        || provider == QStringLiteral("bitwarden")
        || provider == QStringLiteral("keepassxc")
        || provider == QStringLiteral("pass")
        || provider == QStringLiteral("none");
}

void RavelConfig::setTopDetectedPaletteLauncher(QString const& launcherId)
{
    QString const normalized = isExternalPaletteProvider(launcherId) ? launcherId : QString();
    if (m_topDetectedPaletteLauncher == normalized)
        return;
    m_topDetectedPaletteLauncher = normalized;
    recomputeDerivedState(m_state);
    emit configChanged();
}

void RavelConfig::setChromeMode(QString const& mode)
{
    if (mode != QStringLiteral("sidebar") && mode != QStringLiteral("none"))
        return;
    if (m_state.chromeMode == mode)
        return;
    commitSetting(
        QStringLiteral("chrome"),
        QStringLiteral("mode"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.chromeMode = mode; });
}

void RavelConfig::setDensity(QString const& density)
{
    if (density != QStringLiteral("compact")
        && density != QStringLiteral("default")
        && density != QStringLiteral("comfortable")) {
        return;
    }
    if (m_state.density == density)
        return;
    // Deliberately does NOT alter runtime sidebarWidth.
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("density"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(density)),
        [density](ConfigState& s) { s.density = density; });
}

void RavelConfig::setThemeMode(QString const& mode)
{
    if (mode != QStringLiteral("system") && mode != QStringLiteral("dark") && mode != QStringLiteral("light"))
        return;
    if (m_state.themeMode == mode && m_state.themeModeExplicitInConfig)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("mode"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) {
            s.themeMode = mode;
            s.themeModeExplicitInConfig = true;
        });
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

void RavelConfig::setThemeAccent(QString const& accent)
{
    QString const trimmed = accent.trimmed();
    if (trimmed != QStringLiteral("system") && !is_valid_hex_rgb(trimmed))
        return;
    if (m_state.themeAccent == trimmed && m_state.themeAccentExplicitInConfig)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("accent"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) {
            s.themeAccent = trimmed;
            s.themeAccentExplicitInConfig = true;
        });
}

void RavelConfig::setThemeGlassTint(QString const& tint)
{
    QString const trimmed = tint.trimmed();
    if (!trimmed.isEmpty() && !is_valid_hex_rgb(trimmed))
        return;
    if (m_state.themeGlassTint == trimmed && m_state.themeGlassTintExplicitInConfig)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("glass_tint"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) {
            s.themeGlassTint = trimmed;
            s.themeGlassTintExplicitInConfig = true;
        });
}

void RavelConfig::setThemeGlassOpacity(qreal opacity)
{
    if (!std::isfinite(opacity) || opacity < 0.0 || opacity > 1.0)
        return;
    double const rounded = std::round(opacity * 100.0) / 100.0;
    if (m_state.themeGlassOpacity.has_value() && std::abs(*m_state.themeGlassOpacity - rounded) < 1e-6)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("glass_opacity"),
        ConfigTomlValue::fromLiteral(QString::number(rounded, 'f', 2)),
        [rounded](ConfigState& s) { s.themeGlassOpacity = rounded; });
}

void RavelConfig::setGlassMode(QString const& mode)
{
    if (mode != QStringLiteral("auto") && mode != QStringLiteral("on") && mode != QStringLiteral("off"))
        return;
    if (m_state.glassMode == mode)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("glass"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.glassMode = mode; });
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

void RavelConfig::setSidebarSide(QString const& side)
{
    if (side != QStringLiteral("left") && side != QStringLiteral("right"))
        return;
    if (m_state.sidebarSide == side)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("side"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(side)),
        [side](ConfigState& s) { s.sidebarSide = side; });
}

void RavelConfig::setNewTabPosition(QString const& position)
{
    if (position != QStringLiteral("bottom") && position != QStringLiteral("top"))
        return;
    if (m_state.newTabPosition == position)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("new_tab_position"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(position)),
        [position](ConfigState& s) { s.newTabPosition = position; });
}

void RavelConfig::setStackPopoverTrigger(QString const& trigger)
{
    if (trigger != QStringLiteral("click") && trigger != QStringLiteral("hover"))
        return;
    if (m_state.stackPopoverTrigger == trigger)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("stack_popover_trigger"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trigger)),
        [trigger](ConfigState& s) { s.stackPopoverTrigger = trigger; });
}

void RavelConfig::setCollapsedGroupShows(QString const& mode)
{
    if (mode != QStringLiteral("active-and-loaded")
        && mode != QStringLiteral("active")
        && mode != QStringLiteral("none")) {
        return;
    }
    if (m_state.collapsedGroupShows == mode)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("collapsed_group_shows"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.collapsedGroupShows = mode; });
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
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("archive_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.archiveAfter = value; });
}

void RavelConfig::setCloseButtonBehavior(QString const& value)
{
    if (value != QStringLiteral("unload-then-close") && value != QStringLiteral("close"))
        return;
    if (m_state.closeButtonBehavior == value)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("close_button_behavior"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.closeButtonBehavior = value; });
}

void RavelConfig::setShowCloseOnActive(bool show)
{
    if (m_state.showCloseOnActive == show)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("show_close_on_active"),
        ConfigTomlValue::fromLiteral(show ? QStringLiteral("true") : QStringLiteral("false")),
        [show](ConfigState& s) { s.showCloseOnActive = show; });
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
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("essential_glow"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.essentialGlow = mode; });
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
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("link_open_position"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(position)),
        [position](ConfigState& s) { s.linkOpenPosition = position; });
}

void RavelConfig::setInheritFolder(bool inherit)
{
    if (m_state.inheritFolder == inherit)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("inherit_folder"),
        ConfigTomlValue::fromLiteral(inherit ? QStringLiteral("true") : QStringLiteral("false")),
        [inherit](ConfigState& s) { s.inheritFolder = inherit; });
}

void RavelConfig::setTabHoverCards(bool enabled)
{
    if (m_state.tabHoverCards == enabled)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("hover_cards"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.tabHoverCards = enabled; });
}

QString RavelConfig::normalizeNewTabUrl(QString const& raw, QString* errorOut)
{
    auto failUrl = [&](QString const& msg) -> QString {
        if (errorOut)
            *errorOut = msg;
        return {};
    };
    if (errorOut)
        errorOut->clear();
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    for (QChar ch : trimmed) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f || ch.isSpace())
            return failUrl(QStringLiteral("Address cannot contain spaces or control characters."));
    }
    QString normalized;
    qsizetype const schemeSep = trimmed.indexOf(QStringLiteral("://"));
    if (schemeSep >= 0) {
        QString const scheme = trimmed.left(schemeSep).toLower();
        if (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
            return failUrl(QStringLiteral("Use an https:// or http:// website address."));
        normalized = trimmed;
    } else {
        qsizetype firstEnd = trimmed.size();
        for (char sep : { '/', '?', '#' }) {
            qsizetype const idx = trimmed.indexOf(QLatin1Char(sep));
            if (idx >= 0 && idx < firstEnd)
                firstEnd = idx;
        }
        QString const firstSeg = trimmed.left(firstEnd);
        qsizetype const segColon = firstSeg.indexOf(QLatin1Char(':'));
        if (segColon >= 0) {
            QString const hostPart = firstSeg.left(segColon);
            QString const portPart = firstSeg.mid(segColon + 1);
            bool const validHost = hostPart.contains(QLatin1Char('.'))
                || hostPart.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
            bool validPort = !portPart.isEmpty();
            for (QChar ch : portPart) {
                if (ch.unicode() < '0' || ch.unicode() > '9') {
                    validPort = false;
                    break;
                }
            }
            if (!validHost || !validPort)
                return failUrl(QStringLiteral("Use an https:// or http:// website address."));
        } else if (firstSeg.isEmpty()
            || (!firstSeg.contains(QLatin1Char('.'))
                && firstSeg.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) != 0)) {
            return failUrl(QStringLiteral("Enter a website address such as kagi.com or https://example.com."));
        }
        normalized = QStringLiteral("https://") + trimmed;
    }
    QString const lower = normalized.toLower();
    qsizetype const schemeLen = lower.startsWith(QStringLiteral("https://")) ? 8 : 7;
    QString const rest = normalized.mid(schemeLen);
    qsizetype authEnd = rest.size();
    for (char sep : { '/', '?', '#' }) {
        qsizetype const idx = rest.indexOf(QLatin1Char(sep));
        if (idx >= 0 && idx < authEnd)
            authEnd = idx;
    }
    QString const authority = rest.left(authEnd);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')))
        return failUrl(QStringLiteral("Enter a valid website host without credentials."));
    if (authority.startsWith(QLatin1Char('[')))
        return failUrl(QStringLiteral("Use a hostname or IPv4 address."));
    QString hostRaw = authority;
    qsizetype const colonIdx = authority.indexOf(QLatin1Char(':'));
    if (colonIdx >= 0) {
        hostRaw = authority.left(colonIdx);
        QString const portStr = authority.mid(colonIdx + 1);
        bool portOk = false;
        int const portNum = portStr.toInt(&portOk);
        if (!portOk || portNum <= 0 || portNum > 65535)
            return failUrl(QStringLiteral("Website port number is invalid."));
    }
    QString const host = hostRaw.toLower();
    if (host.isEmpty() || host.startsWith(QLatin1Char('.')) || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))) {
        return failUrl(QStringLiteral("Website hostname is invalid."));
    }
    for (QChar ch : host) {
        ushort const u = ch.unicode();
        bool const ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '.';
        if (!ok)
            return failUrl(QStringLiteral("Website hostname is invalid."));
    }
    return normalized;
}

void RavelConfig::setNewTabPage(QString const& page)
{
    if (page != QLatin1String("start-page")
        && page != QLatin1String("website")
        && page != QLatin1String("search-box")) {
        return;
    }
    if (m_state.newTabPage == page)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("new_tab_page"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(page)),
        [page](ConfigState& s) { s.newTabPage = page; });
}

bool RavelConfig::setNewTabUrl(QString const& url)
{
    QString err;
    QString const normalized = normalizeNewTabUrl(url, &err);
    if (!err.isEmpty())
        return false;
    if (m_state.newTabUrl == normalized)
        return true;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("new_tab_url"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(normalized)),
        [normalized](ConfigState& s) { s.newTabUrl = normalized; });
    return true;
}

bool RavelConfig::newTabUrlValid() const
{
    QString err;
    normalizeNewTabUrl(m_state.newTabUrl, &err);
    return err.isEmpty();
}

QString RavelConfig::newTabUrlError() const
{
    QString err;
    normalizeNewTabUrl(m_state.newTabUrl, &err);
    return err;
}

QString RavelConfig::validateNewTabUrl(QString const& url) const
{
    QString err;
    normalizeNewTabUrl(url, &err);
    return err;
}

void RavelConfig::setStartPageLayout(QString const& layout)
{
    if (layout != QLatin1String("search-only")
        && layout != QLatin1String("search-and-shortcuts")
        && layout != QLatin1String("full")) {
        return;
    }
    if (m_state.startPageLayout == layout)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_layout"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(layout)),
        [layout](ConfigState& s) { s.startPageLayout = layout; });
}

void RavelConfig::setStartPageShortcutLabels(bool show)
{
    if (m_state.startPageShortcutLabels == show)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_shortcut_labels"),
        ConfigTomlValue::fromLiteral(show ? QStringLiteral("true") : QStringLiteral("false")),
        [show](ConfigState& s) { s.startPageShortcutLabels = show; });
}

void RavelConfig::setStartPageShortcuts(QString const& shortcuts)
{
    if (shortcuts != QLatin1String("essentials")
        && shortcuts != QLatin1String("custom")
        && shortcuts != QLatin1String("both")) {
        return;
    }
    if (m_state.startPageShortcuts == shortcuts)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_shortcuts"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(shortcuts)),
        [shortcuts](ConfigState& s) { s.startPageShortcuts = shortcuts; });
}

void RavelConfig::setLifecycleEnabled(bool enabled)
{
    if (m_state.lifecycleEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.lifecycleEnabled = enabled; });
}

void RavelConfig::setLifecycleFreezeAfter(QString const& value)
{
    if (value != QStringLiteral("30s")
        && value != QStringLiteral("1m")
        && value != QStringLiteral("2m")
        && value != QStringLiteral("5m")
        && value != QStringLiteral("10m")
        && value != QStringLiteral("30m")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.lifecycleFreezeAfter == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("freeze_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.lifecycleFreezeAfter = value; });
}

void RavelConfig::setLifecycleDiscardAfter(QString const& value)
{
    if (value != QStringLiteral("5m")
        && value != QStringLiteral("15m")
        && value != QStringLiteral("30m")
        && value != QStringLiteral("1h")
        && value != QStringLiteral("2h")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.lifecycleDiscardAfter == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("discard_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) {
            s.lifecycleDiscardAfter = value;
            s.lifecycleDiscardAfterExplicit = true;
        });
}

void RavelConfig::setLifecyclePsiDiscard(bool enabled)
{
    if (m_state.lifecyclePsiDiscard == enabled)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_discard"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.lifecyclePsiDiscard = enabled; });
}

void RavelConfig::setLifecyclePsiLevel(QString const& level)
{
    if (level != QStringLiteral("some") && level != QStringLiteral("full"))
        return;
    if (m_state.lifecyclePsiLevel == level)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_level"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(level)),
        [level](ConfigState& s) { s.lifecyclePsiLevel = level; });
}

void RavelConfig::setLifecyclePsiStallMs(int stallMs)
{
    if (stallMs < 20 || stallMs > 500)
        return;
    if (m_state.lifecyclePsiStallMs == stallMs)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_stall_ms"),
        ConfigTomlValue::fromLiteral(QString::number(stallMs)),
        [stallMs](ConfigState& s) { s.lifecyclePsiStallMs = stallMs; });
}

void RavelConfig::setLifecycleExemptPinned(bool exempt)
{
    if (m_state.lifecycleExemptPinned == exempt)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("exempt_pinned"),
        ConfigTomlValue::fromLiteral(exempt ? QStringLiteral("true") : QStringLiteral("false")),
        [exempt](ConfigState& s) {
            s.lifecycleExemptPinned = exempt;
            s.lifecycleExemptPinnedExplicit = true;
        });
}

void RavelConfig::setLifecycleNotificationsDoze(bool doze)
{
    if (m_state.lifecycleNotificationsDoze == doze)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("notifications_doze"),
        ConfigTomlValue::fromLiteral(doze ? QStringLiteral("true") : QStringLiteral("false")),
        [doze](ConfigState& s) { s.lifecycleNotificationsDoze = doze; });
}

void RavelConfig::setLifecycleMemoryBudget(QString const& value)
{
    if (!isValidMemoryBudget(value))
        return;
    if (m_state.lifecycleMemoryBudget == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("memory_budget"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.lifecycleMemoryBudget = value; });
}

void RavelConfig::writeLifecycleKind(QString const& kind, QString const& level, QString const& unloadAfter)
{
    QString const section = QStringLiteral("lifecycle.") + kind;
    auto fields = [kind](ConfigState& s) -> std::pair<QString*, QString*> {
        if (kind == QStringLiteral("essentials"))
            return { &s.lifecycleEssentialsSleep, &s.lifecycleEssentialsUnloadAfter };
        if (kind == QStringLiteral("pinned"))
            return { &s.lifecyclePinnedSleep, &s.lifecyclePinnedUnloadAfter };
        return { &s.lifecycleTodaySleep, &s.lifecycleTodayUnloadAfter };
    };
    QString const keepUnload = level == QStringLiteral("unload") ? unloadAfter : QString();
    commitSetting(section, QStringLiteral("sleep"),
        level.isEmpty() ? ConfigTomlValue::remove() : ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(level)),
        [fields, level](ConfigState& s) { *fields(s).first = level; });
    commitSetting(section, QStringLiteral("unload_after"),
        keepUnload.isEmpty() ? ConfigTomlValue::remove() : ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(keepUnload)),
        [fields, keepUnload](ConfigState& s) { *fields(s).second = keepUnload; });
}

bool RavelConfig::migrateLegacyLifecycleKeys()
{
    bool changed = false;
    if (m_state.lifecycleExemptPinnedExplicit) {
        // exempt_pinned = true meant "keep pinned tabs and Essentials loaded": Freeze, never unload.
        if (m_state.lifecycleExemptPinned) {
            if (m_state.lifecycleEssentialsSleep.isEmpty())
                writeLifecycleKind(QStringLiteral("essentials"), QStringLiteral("freeze"), {});
            if (m_state.lifecyclePinnedSleep.isEmpty())
                writeLifecycleKind(QStringLiteral("pinned"), QStringLiteral("freeze"), {});
        }
        commitSetting(QStringLiteral("lifecycle"), QStringLiteral("exempt_pinned"), ConfigTomlValue::remove(),
            [](ConfigState& s) {
                s.lifecycleExemptPinned = true;
                s.lifecycleExemptPinnedExplicit = false;
            });
        changed = true;
    }
    if (m_state.lifecycleDiscardAfterExplicit) {
        // discard_after was the Today tabs' unload time; "never" kept them frozen.
        if (m_state.lifecycleTodaySleep.isEmpty()) {
            QString const v = m_state.lifecycleDiscardAfter;
            if (v == QStringLiteral("never"))
                writeLifecycleKind(QStringLiteral("today"), QStringLiteral("freeze"), {});
            else if (isValidSleepDuration(v))
                writeLifecycleKind(QStringLiteral("today"), QStringLiteral("unload"), v);
        }
        commitSetting(QStringLiteral("lifecycle"), QStringLiteral("discard_after"), ConfigTomlValue::remove(),
            [](ConfigState& s) {
                s.lifecycleDiscardAfter = QStringLiteral("15m");
                s.lifecycleDiscardAfterExplicit = false;
            });
        changed = true;
    }
    return changed;
}

bool RavelConfig::setLifecycleKindSleep(QString const& kind, QString const& level, QString const& unloadAfter)
{
    if (kind != QStringLiteral("essentials") && kind != QStringLiteral("pinned") && kind != QStringLiteral("today"))
        return false;
    if (!level.isEmpty() && !isValidSleepLevel(level))
        return false;
    if (!unloadAfter.isEmpty() && !isValidSleepDuration(unloadAfter))
        return false;
    QString const keepUnload = level == QStringLiteral("unload") ? unloadAfter : QString();
    // What this kind had of its own before the old keys were rewritten: "Use default" on a kind
    // that had nothing of its own is a no-op click on the checked row. It must only migrate, and
    // keep what the old keys meant (exempt_pinned = true stays Freeze, discard_after = "1h" stays
    // one hour) instead of clearing the table the migration just wrote.
    QString const before = lifecycleKindSleep(kind);
    bool const migrated = migrateLegacyLifecycleKeys();
    if (level.isEmpty() && before.isEmpty())
        return migrated;
    if (!migrated && lifecycleKindSleep(kind) == level && lifecycleKindUnloadAfter(kind) == keepUnload)
        return false;
    writeLifecycleKind(kind, level, keepUnload);
    return true;
}

void RavelConfig::setLifecycleExemptAudio(bool exempt)
{
    if (m_state.lifecycleExemptAudio == exempt)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("exempt_audio"),
        ConfigTomlValue::fromLiteral(exempt ? QStringLiteral("true") : QStringLiteral("false")),
        [exempt](ConfigState& s) { s.lifecycleExemptAudio = exempt; });
}

void RavelConfig::setPaletteEnabled(bool enabled)
{
    if (m_state.paletteEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.paletteEnabled = enabled; });
}

void RavelConfig::setPaletteProvider(QString const& provider)
{
    if (!isValidPaletteProvider(provider))
        return;
    if (m_state.paletteProvider == provider)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("provider"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(provider)),
        [provider](ConfigState& s) { s.paletteProvider = provider; });
}

void RavelConfig::setPaletteDisableBuiltinWhenExternal(bool disable)
{
    if (m_state.paletteDisableBuiltinWhenExternal == disable)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("disable_builtin_when_external"),
        ConfigTomlValue::fromLiteral(disable ? QStringLiteral("true") : QStringLiteral("false")),
        [disable](ConfigState& s) { s.paletteDisableBuiltinWhenExternal = disable; });
}

void RavelConfig::setPaletteShortcut(QString const& shortcut)
{
    QString const trimmed = shortcut.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return;
    if (m_state.paletteShortcut == trimmed)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("shortcut"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) { s.paletteShortcut = trimmed; });
}

void RavelConfig::setActionsEnabled(bool enabled)
{
    if (m_state.actionsEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("actions"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.actionsEnabled = enabled; });
}

bool RavelConfig::setActionDisabled(QString const& actionId, bool disabled)
{
    QString const trimmed = actionId.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return false;

    bool const currentlyDisabled = m_state.actionsDisabled.contains(trimmed);
    if (currentlyDisabled == disabled)
        return false;

    QStringList updated = m_state.actionsDisabled;
    if (disabled)
        updated.append(trimmed);
    else
        updated.removeAll(trimmed);

    commitSetting(
        QStringLiteral("actions"),
        QStringLiteral("disabled"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.actionsDisabled = updated; });
    return true;
}

bool RavelConfig::isActionDisabled(QString const& actionId) const
{
    QString const trimmed = actionId.trimmed();
    return !trimmed.isEmpty() && m_state.actionsDisabled.contains(trimmed);
}

void RavelConfig::setBoostsEnabled(bool enabled)
{
    if (m_state.boostsEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("boosts"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.boostsEnabled = enabled; });
}

void RavelConfig::setBoostsAllowJs(bool allowJs)
{
    if (m_state.boostsAllowJs == allowJs)
        return;
    commitSetting(
        QStringLiteral("boosts"),
        QStringLiteral("allow_js"),
        ConfigTomlValue::fromLiteral(allowJs ? QStringLiteral("true") : QStringLiteral("false")),
        [allowJs](ConfigState& s) { s.boostsAllowJs = allowJs; });
}

bool RavelConfig::setBoostDomainDisabled(QString const& domain, bool disabled)
{
    bool ok = false;
    QString const clean = normalizeBoostDomain(domain, &ok);
    if (!ok)
        return false;

    bool const currentlyDisabled = m_state.boostsDisabledDomains.contains(clean);
    if (currentlyDisabled == disabled)
        return false;

    QStringList updated = m_state.boostsDisabledDomains;
    if (disabled)
        updated.append(clean);
    else
        updated.removeAll(clean);

    commitSetting(
        QStringLiteral("boosts"),
        QStringLiteral("disabled_domains"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.boostsDisabledDomains = updated; });
    return true;
}

bool RavelConfig::isBoostDomainDisabled(QString const& domain) const
{
    bool ok = false;
    QString const clean = normalizeBoostDomain(domain, &ok);
    return ok && m_state.boostsDisabledDomains.contains(clean);
}

void RavelConfig::setPrivacyBlockAdsAndTrackers(bool enabled)
{
    if (m_state.privacyBlockAdsAndTrackers == enabled)
        return;
    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("block_ads_and_trackers"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.privacyBlockAdsAndTrackers = enabled; });
}

void RavelConfig::setPrivacyHideCookiePopups(bool enabled)
{
    if (m_state.privacyHideCookiePopups == enabled)
        return;
    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("hide_cookie_popups"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.privacyHideCookiePopups = enabled; });
}

void RavelConfig::setPrivacyUpdateListsDaily(bool enabled)
{
    if (m_state.privacyUpdateListsDaily == enabled)
        return;
    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("update_lists_daily"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.privacyUpdateListsDaily = enabled; });
}

bool RavelConfig::setPrivacySiteAllowed(QString const& site, bool allowed)
{
    bool ok = false;
    QString const clean = normalizePrivacySitePattern(site, &ok);
    if (!ok)
        return false;

    bool const currentlyAllowed = m_state.privacyAllowedSites.contains(clean);
    if (currentlyAllowed == allowed)
        return false;

    QStringList updated = m_state.privacyAllowedSites;
    if (allowed)
        updated.append(clean);
    else
        updated.removeAll(clean);

    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("allowed_sites"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.privacyAllowedSites = updated; });
    return true;
}

bool RavelConfig::isPrivacySiteAllowed(QString const& site) const
{
    bool ok = false;
    QString const clean = normalizePrivacySitePattern(site, &ok);
    return ok && m_state.privacyAllowedSites.contains(clean);
}

void RavelConfig::setVimEnabled(bool enabled)
{
    if (m_state.vimEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("vim"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.vimEnabled = enabled; });
}

bool RavelConfig::setVimHintChars(QString const& chars)
{
    bool ok = false;
    QString const clean = normalizeVimHintChars(chars, &ok);
    if (!ok)
        return false;
    if (m_state.vimHintChars == clean)
        return true;
    commitSetting(
        QStringLiteral("vim"),
        QStringLiteral("hint_chars"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.vimHintChars = clean; });
    return true;
}

void RavelConfig::setReaderTheme(QString const& theme)
{
    if (theme != QStringLiteral("match")
        && theme != QStringLiteral("light")
        && theme != QStringLiteral("dark")
        && theme != QStringLiteral("sepia")) {
        return;
    }
    if (m_state.readerTheme == theme)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("theme"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(theme)),
        [theme](ConfigState& s) { s.readerTheme = theme; });
}

void RavelConfig::setReaderFont(QString const& font)
{
    if (font != QStringLiteral("sans")
        && font != QStringLiteral("serif")
        && font != QStringLiteral("mono")) {
        return;
    }
    if (m_state.readerFont == font)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("font"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(font)),
        [font](ConfigState& s) { s.readerFont = font; });
}

void RavelConfig::setReaderFontSize(int size)
{
    if (size < 14 || size > 26)
        return;
    if (m_state.readerFontSize == size)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("font_size"),
        ConfigTomlValue::fromLiteral(QString::number(size)),
        [size](ConfigState& s) { s.readerFontSize = size; });
}

void RavelConfig::stepReaderFontSize(int delta)
{
    int const clamped = std::clamp(m_state.readerFontSize + delta, 14, 26);
    setReaderFontSize(clamped);
}

void RavelConfig::setReaderMaxWidth(int width)
{
    if (width < 560 || width > 840)
        return;
    if (m_state.readerMaxWidth == width)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("max_width"),
        ConfigTomlValue::fromLiteral(QString::number(width)),
        [width](ConfigState& s) { s.readerMaxWidth = width; });
}

void RavelConfig::setReaderLineHeight(qreal lineHeight)
{
    double const raw = static_cast<double>(lineHeight);
    if (!std::isfinite(raw) || raw < 1.4 || raw > 2.0)
        return;
    double const rounded = std::clamp(std::floor(raw * 100.0 + 0.5 + 1e-9) / 100.0, 1.4, 2.0);
    if (std::abs(m_state.readerLineHeight - rounded) < 1e-6)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("line_height"),
        ConfigTomlValue::fromLiteral(QString::number(rounded, 'f', 2)),
        [rounded](ConfigState& s) { s.readerLineHeight = rounded; });
}

void RavelConfig::setCredentialsEnabled(bool enabled)
{
    if (m_state.credentialsEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.credentialsEnabled = enabled; });
}

void RavelConfig::setCredentialsProvider(QString const& provider)
{
    if (!isValidCredentialsProvider(provider))
        return;
    if (m_state.credentialsProvider == provider)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("provider"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(provider)),
        [provider](ConfigState& s) { s.credentialsProvider = provider; });
}

void RavelConfig::setCredentialsInlinePopup(bool enabled)
{
    if (m_state.credentialsInlinePopup == enabled)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("inline_popup"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.credentialsInlinePopup = enabled; });
}

void RavelConfig::setCredentialsFillTotp(bool enabled)
{
    if (m_state.credentialsFillTotp == enabled)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("fill_totp"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.credentialsFillTotp = enabled; });
}

void RavelConfig::setWindowControls(QString const& controls)
{
    if (controls != QStringLiteral("auto")
        && controls != QStringLiteral("none")
        && controls != QStringLiteral("left")
        && controls != QStringLiteral("right")) {
        return;
    }
    if (m_state.windowControls == controls)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("controls"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(controls)),
        [controls](ConfigState& s) { s.windowControls = controls; });
}

void RavelConfig::ensureNormalTiledWindow(QWindow* window) const
{
    GlassBridge::ensureNormalTiledWindow(window);
}

void RavelConfig::setWindowInset(int inset)
{
    if (inset < 0 || inset > 32)
        return;
    if (m_state.windowInset == inset)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("inset"),
        ConfigTomlValue::fromLiteral(QString::number(inset)),
        [inset](ConfigState& s) { s.windowInset = inset; });
}

void RavelConfig::setWindowRadius(int radius)
{
    if (radius < 0 || radius > 32)
        return;
    if (m_state.windowRadius == radius)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("radius"),
        ConfigTomlValue::fromLiteral(QString::number(radius)),
        [radius](ConfigState& s) { s.windowRadius = radius; });
}

bool RavelConfig::isValidMotionMode(QString const& mode)
{
    return mode == QStringLiteral("system")
        || mode == QStringLiteral("full")
        || mode == QStringLiteral("reduced")
        || mode == QStringLiteral("off");
}

bool RavelConfig::isValidMotionBounce(QString const& bounce)
{
    return bounce == QStringLiteral("none")
        || bounce == QStringLiteral("subtle")
        || bounce == QStringLiteral("playful");
}

void RavelConfig::setMotionMode(QString const& mode)
{
    if (!isValidMotionMode(mode))
        return;
    if (m_state.motionMode == mode)
        return;
    commitSetting(
        QStringLiteral("motion"),
        QStringLiteral("mode"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.motionMode = mode; });
}

void RavelConfig::setMotionBounce(QString const& bounce)
{
    if (!isValidMotionBounce(bounce))
        return;
    if (m_state.motionBounce == bounce)
        return;
    commitSetting(
        QStringLiteral("motion"),
        QStringLiteral("bounce"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(bounce)),
        [bounce](ConfigState& s) { s.motionBounce = bounce; });
}

void RavelConfig::setScrollingSmooth(bool enabled)
{
    if (m_state.scrollingSmooth == enabled)
        return;
    commitSetting(
        QStringLiteral("scrolling"),
        QStringLiteral("smooth"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.scrollingSmooth = enabled; });
}

bool RavelConfig::isValidAppIcon(QString const& variant)
{
    return variant == QStringLiteral("carbon")
        || variant == QStringLiteral("vapor")
        || variant == QStringLiteral("slate")
        || variant == QStringLiteral("indigo");
}

QStringList RavelConfig::appIconVariants()
{
    return {
        QStringLiteral("carbon"),
        QStringLiteral("vapor"),
        QStringLiteral("slate"),
        QStringLiteral("indigo"),
    };
}

void RavelConfig::setAppIcon(QString const& variant)
{
    if (!isValidAppIcon(variant))
        return;
    if (m_state.appIcon == variant)
        return;
    commitSetting(
        QStringLiteral("appearance"),
        QStringLiteral("app_icon"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(variant)),
        [variant](ConfigState& s) { s.appIcon = variant; });
}

void RavelConfig::setAppIconDesktop(bool enabled)
{
    if (m_state.appIconDesktop == enabled)
        return;
    commitSetting(
        QStringLiteral("appearance"),
        QStringLiteral("app_icon_desktop"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.appIconDesktop = enabled; });
}

void RavelConfig::setMediaAutoPip(bool enabled)
{
    if (m_state.mediaAutoPip == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("auto_pip"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaAutoPip = enabled; });
}

void RavelConfig::setMediaMiniPlayer(bool enabled)
{
    if (m_state.mediaMiniPlayer == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("mini_player"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaMiniPlayer = enabled; });
}

bool RavelConfig::isValidMediaPlayingElsewhere(QString const& v)
{
    return v == QStringLiteral("follow") || v == QStringLiteral("stay") || v == QStringLiteral("pause");
}

bool RavelConfig::isValidMediaPausedElsewhere(QString const& v)
{
    return v == QStringLiteral("stay") || v == QStringLiteral("follow");
}

bool RavelConfig::isValidMediaLeftPaused(QString const& v)
{
    return v == QStringLiteral("show") || v == QStringLiteral("hide");
}

bool RavelConfig::isValidMediaKeepPaused(QString const& v)
{
    return v == QStringLiteral("dismissed") || v == QStringLiteral("1h") || v == QStringLiteral("1d")
        || v == QStringLiteral("off");
}

void RavelConfig::setMediaHideWhenWatching(bool enabled)
{
    if (m_state.mediaHideWhenWatching == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("hide_when_watching"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaHideWhenWatching = enabled; });
}

void RavelConfig::setMediaPlayingElsewhere(QString const& value)
{
    if (!isValidMediaPlayingElsewhere(value) || m_state.mediaPlayingElsewhere == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("playing_elsewhere"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaPlayingElsewhere = value; });
}

void RavelConfig::setMediaPausedElsewhere(QString const& value)
{
    if (!isValidMediaPausedElsewhere(value) || m_state.mediaPausedElsewhere == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("paused_elsewhere"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaPausedElsewhere = value; });
}

void RavelConfig::setMediaLeftPaused(QString const& value)
{
    if (!isValidMediaLeftPaused(value) || m_state.mediaLeftPaused == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("left_paused"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaLeftPaused = value; });
}

void RavelConfig::setMediaKeepPaused(QString const& value)
{
    if (!isValidMediaKeepPaused(value) || m_state.mediaKeepPaused == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("keep_paused"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaKeepPaused = value; });
}

void RavelConfig::setMediaMpris(bool enabled)
{
    if (m_state.mediaMpris == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("mpris"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaMpris = enabled; });
}

void RavelConfig::setPeekEnabled(bool enabled)
{
    if (m_state.peekEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekEnabled = enabled; });
}

void RavelConfig::setPeekOpenExternalLinks(bool enabled)
{
    if (m_state.peekOpenExternalLinks == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("open_external_links_in_peek"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekOpenExternalLinks = enabled; });
}

void RavelConfig::setPeekNewTabLinks(bool enabled)
{
    if (m_state.peekNewTabLinks == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("new_tab_links"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekNewTabLinks = enabled; });
}

void RavelConfig::setPeekPinnedLinks(QString const& target)
{
    QString const clean = target.trimmed().toLower();
    if (!isValidPeekLinkTarget(clean) || m_state.peekPinnedLinks == clean)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("pinned_links"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.peekPinnedLinks = clean; });
}

void RavelConfig::setPeekTabLinks(QString const& target)
{
    QString const clean = target.trimmed().toLower();
    if (!isValidPeekLinkTarget(clean) || m_state.peekTabLinks == clean)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("tab_links"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.peekTabLinks = clean; });
}

QVariantMap RavelConfig::peekSiteOverridesVariant() const
{
    QVariantMap map;
    for (auto it = m_state.peekSiteOverrides.constBegin(); it != m_state.peekSiteOverrides.constEnd(); ++it)
        map.insert(it.key(), it.value());
    return map;
}

QString RavelConfig::peekSiteKeyForUrl(QString const& urlStr) const
{
    QString const site = registrableDomainForUrl(urlStr);
    if (site.isEmpty())
        return {};
    bool ok = false;
    QString const normalized = normalizePeekSiteKey(site, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::peekSiteOverrideForUrl(QString const& urlStr) const
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (!host.isEmpty() && m_state.peekSiteOverrides.contains(host))
        return m_state.peekSiteOverrides.value(host);
    QString const key = peekSiteKeyForUrl(urlStr);
    if (!key.isEmpty() && m_state.peekSiteOverrides.contains(key))
        return m_state.peekSiteOverrides.value(key);
    return {};
}

bool RavelConfig::setPeekSiteOverrideForUrl(QString const& urlStr, QString const& target)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;
    QString exactHost = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (exactHost.endsWith(QLatin1Char('.')))
        exactHost.chop(1);
    QString const key = peekSiteKeyForUrl(urlStr);
    if (key.isEmpty())
        return false;
    QString const clean = target.trimmed().toLower();
    if (clean.isEmpty() || clean == QStringLiteral("default")) {
        bool const hasExact = !exactHost.isEmpty() && exactHost != key && m_state.peekSiteOverrides.contains(exactHost);
        bool const hasKey = m_state.peekSiteOverrides.contains(key);
        if (!hasExact && !hasKey)
            return true;
        if (hasExact) {
            commitSetting(
                QStringLiteral("peek.sites"),
                exactHost,
                ConfigTomlValue::remove(),
                [exactHost](ConfigState& s) { s.peekSiteOverrides.remove(exactHost); });
        }
        if (hasKey) {
            commitSetting(
                QStringLiteral("peek.sites"),
                key,
                ConfigTomlValue::remove(),
                [key](ConfigState& s) { s.peekSiteOverrides.remove(key); });
        }
        return true;
    }
    if (!isValidPeekLinkTarget(clean))
        return false;
    QString const writeKey = (!exactHost.isEmpty() && m_state.peekSiteOverrides.contains(exactHost)) ? exactHost : key;
    if (m_state.peekSiteOverrides.value(writeKey) == clean)
        return true;
    commitSetting(
        QStringLiteral("peek.sites"),
        writeKey,
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [writeKey, clean](ConfigState& s) { s.peekSiteOverrides.insert(writeKey, clean); });
    return true;
}

QString RavelConfig::effectiveCrossSiteLinkBehavior(QString const& sourceUrl, bool isPinnedOrEssential) const
{
    if (!m_state.peekEnabled)
        return QStringLiteral("normal");
    QString const siteOverride = peekSiteOverrideForUrl(sourceUrl);
    if (isValidPeekLinkTarget(siteOverride))
        return siteOverride;
    return isPinnedOrEssential ? m_state.peekPinnedLinks : m_state.peekTabLinks;
}

QString RavelConfig::effectiveNewTabLinkBehavior(QString const& sourceUrl) const
{
    if (!m_state.peekEnabled)
        return QStringLiteral("normal");
    QString const siteOverride = peekSiteOverrideForUrl(sourceUrl);
    if (isValidPeekLinkTarget(siteOverride))
        return siteOverride;
    return m_state.peekNewTabLinks ? QStringLiteral("peek") : QStringLiteral("normal");
}

bool RavelConfig::isValidSearchEngine(QString const& engine)
{
    return engine == QStringLiteral("duckduckgo")
        || engine == QStringLiteral("kagi")
        || engine == QStringLiteral("google")
        || engine == QStringLiteral("brave")
        || engine == QStringLiteral("startpage")
        || engine == QStringLiteral("perplexity")
        || engine == QStringLiteral("custom");
}

bool RavelConfig::isValidSearchCustomUrl(QString const& url, QString* outError)
{
    auto setErr = [&](QString const& msg) {
        if (outError)
            *outError = msg;
        return false;
    };

    QString const trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return setErr(QStringLiteral("Enter a search web address with %s"));

    if (TomlLite::hasAsciiControlChars(trimmed))
        return setErr(QStringLiteral("Remove spaces or invalid characters"));

    for (QChar const ch : trimmed) {
        if (ch.isSpace())
            return setErr(QStringLiteral("Remove spaces or invalid characters"));
    }

    if (!trimmed.contains(QStringLiteral("%s")))
        return setErr(QStringLiteral("Include %s where your search words go"));

    QString const lower = trimmed.toLower();
    bool isHttps = false;
    qsizetype schemeLen = 0;
    if (lower.startsWith(QStringLiteral("https://"))) {
        isHttps = true;
        schemeLen = 8;
    } else if (lower.startsWith(QStringLiteral("http://"))) {
        isHttps = false;
        schemeLen = 7;
    } else {
        return setErr(QStringLiteral("Start with https:// (or http://localhost)"));
    }

    QString const rest = trimmed.mid(schemeLen);
    qsizetype authEnd = rest.size();
    for (QChar const sep : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
        qsizetype const idx = rest.indexOf(sep);
        if (idx >= 0 && idx < authEnd)
            authEnd = idx;
    }
    QString const authority = rest.left(authEnd);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')) || authority.startsWith(QLatin1Char('[')))
        return setErr(QStringLiteral("Enter a valid website address"));

    QString hostRaw = authority;
    qsizetype const colonIdx = authority.indexOf(QLatin1Char(':'));
    if (colonIdx >= 0) {
        if (authority.indexOf(QLatin1Char(':'), colonIdx + 1) >= 0)
            return setErr(QStringLiteral("Enter a valid website address"));
        QString const portStr = authority.mid(colonIdx + 1);
        bool portOk = false;
        int const portNum = portStr.toInt(&portOk);
        if (!portOk || portNum < 1 || portNum > 65535)
            return setErr(QStringLiteral("Enter a valid port number"));
        hostRaw = authority.left(colonIdx);
    }

    QString const host = hostRaw.toLower();
    if (host.isEmpty()
        || host.startsWith(QLatin1Char('.'))
        || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))) {
        return setErr(QStringLiteral("Enter a valid website address"));
    }
    for (QChar const ch : host) {
        ushort const u = ch.unicode();
        bool const ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '.';
        if (!ok)
            return setErr(QStringLiteral("Enter a valid website address"));
    }

    if (!isHttps && host != QStringLiteral("localhost") && host != QStringLiteral("127.0.0.1"))
        return setErr(QStringLiteral("Start with https:// (or http://localhost)"));

    if (outError)
        outError->clear();
    return true;
}

QString RavelConfig::searchEngineDisplayNameFor(QString const& engine)
{
    if (engine == QStringLiteral("kagi"))
        return QStringLiteral("Kagi");
    if (engine == QStringLiteral("google"))
        return QStringLiteral("Google");
    if (engine == QStringLiteral("brave"))
        return QStringLiteral("Brave Search");
    if (engine == QStringLiteral("startpage"))
        return QStringLiteral("Startpage");
    if (engine == QStringLiteral("perplexity"))
        return QStringLiteral("Perplexity");
    if (engine == QStringLiteral("custom"))
        return QStringLiteral("Custom");
    return QStringLiteral("DuckDuckGo");
}

QString RavelConfig::searchTemplateForEngine(QString const& engine, QString const& customUrl)
{
    if (engine == QStringLiteral("kagi"))
        return QStringLiteral("https://kagi.com/search?q=%s");
    if (engine == QStringLiteral("google"))
        return QStringLiteral("https://www.google.com/search?q=%s");
    if (engine == QStringLiteral("brave"))
        return QStringLiteral("https://search.brave.com/search?q=%s");
    if (engine == QStringLiteral("startpage"))
        return QStringLiteral("https://www.startpage.com/sp/search?query=%s");
    if (engine == QStringLiteral("perplexity"))
        return QStringLiteral("https://www.perplexity.ai/search?q=%s");
    if (engine == QStringLiteral("custom")) {
        if (isValidSearchCustomUrl(customUrl))
            return customUrl.trimmed();
    }
    return QStringLiteral("https://duckduckgo.com/?q=%s");
}

namespace {

bool is_valid_port_number(QString const& portStr)
{
    if (portStr.isEmpty() || portStr.size() > 5)
        return false;
    for (QChar const ch : portStr) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return false;
    }
    bool ok = false;
    int const port = portStr.toInt(&ok);
    return ok && port >= 1 && port <= 65535;
}

bool is_ipv4_host(QString const& host)
{
    QStringList const parts = host.split(QLatin1Char('.'));
    if (parts.size() != 4)
        return false;
    for (QString const& part : parts) {
        if (part.isEmpty() || part.size() > 3)
            return false;
        for (QChar const ch : part) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
                return false;
        }
        bool ok = false;
        int const octet = part.toInt(&ok);
        if (!ok || octet < 0 || octet > 255)
            return false;
    }
    return true;
}

bool is_valid_domain_host(QString const& host)
{
    if (host.isEmpty()
        || host.size() > 253
        || host.startsWith(QLatin1Char('.'))
        || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))) {
        return false;
    }
    QStringList const labels = host.split(QLatin1Char('.'));
    if (labels.size() < 2)
        return false;
    for (QString const& label : labels) {
        if (label.isEmpty() || label.size() > 63
            || label.startsWith(QLatin1Char('-'))
            || label.endsWith(QLatin1Char('-'))) {
            return false;
        }
        for (QChar const ch : label) {
            ushort const u = ch.unicode();
            bool const ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-';
            if (!ok)
                return false;
        }
    }
    QString const& tld = labels.last();
    if (tld.startsWith(QStringLiteral("xn--")))
        return tld.size() >= 6;
    if (tld.size() < 2)
        return false;
    for (QChar const ch : tld) {
        ushort const u = ch.unicode();
        if (u < 'a' || u > 'z')
            return false;
    }
    return true;
}

QString format_search_query_url(QString const& query, QString const& searchTemplate)
{
    QString effectiveTemplate = RavelConfig::isValidSearchCustomUrl(searchTemplate)
        ? searchTemplate.trimmed()
        : QStringLiteral("https://duckduckgo.com/?q=%s");
    QString const encoded = QString::fromLatin1(QUrl::toPercentEncoding(query));
    return effectiveTemplate.replace(QStringLiteral("%s"), encoded);
}

bool is_valid_ipv6_host(QString const& ipv6Host)
{
    if (ipv6Host.isEmpty() || !ipv6Host.contains(QLatin1Char(':')))
        return false;
    for (QChar const ch : ipv6Host) {
        ushort const u = ch.unicode();
        bool const ok = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || u == ':' || u == '.';
        if (!ok)
            return false;
    }
    return true;
}

bool has_c0_or_c1_control(QString const& text)
{
    for (QChar const ch : text) {
        ushort const u = ch.unicode();
        if (u < 0x20 || (u >= 0x7f && u <= 0x9f))
            return true;
    }
    return false;
}

int count_unicode_code_points(QString const& text)
{
    int count = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        if (text.at(i).isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate())
            ++i;
        ++count;
    }
    return count;
}

QString take_unicode_code_points(QString const& text, int maxCodePoints)
{
    if (maxCodePoints <= 0 || text.isEmpty())
        return {};
    int count = 0;
    qsizetype endIdx = 0;
    while (endIdx < text.size() && count < maxCodePoints) {
        if (text.at(endIdx).isHighSurrogate() && endIdx + 1 < text.size() && text.at(endIdx + 1).isLowSurrogate())
            endIdx += 2;
        else
            ++endIdx;
        ++count;
    }
    return text.left(endIdx);
}

bool is_common_schemeless_web_tld(QString const& tld)
{
    static QSet<QString> const kCommonWebTlds = {
        QStringLiteral("com"), QStringLiteral("org"), QStringLiteral("net"), QStringLiteral("edu"),
        QStringLiteral("gov"), QStringLiteral("mil"), QStringLiteral("int"), QStringLiteral("info"),
        QStringLiteral("biz"), QStringLiteral("io"), QStringLiteral("dev"), QStringLiteral("app"),
        QStringLiteral("ai"), QStringLiteral("co"), QStringLiteral("me"), QStringLiteral("tv"),
        QStringLiteral("gg"), QStringLiteral("xyz"), QStringLiteral("site"), QStringLiteral("online"),
        QStringLiteral("tech"), QStringLiteral("cloud"), QStringLiteral("page"), QStringLiteral("news"),
        QStringLiteral("blog"), QStringLiteral("shop"), QStringLiteral("store"), QStringLiteral("wiki"),
        QStringLiteral("live"), QStringLiteral("social"), QStringLiteral("fm"), QStringLiteral("ly"),
        QStringLiteral("to"), QStringLiteral("pub"), QStringLiteral("fyi"), QStringLiteral("wtf"),
        QStringLiteral("design"), QStringLiteral("media"), QStringLiteral("studio"), QStringLiteral("world"),
        QStringLiteral("club"), QStringLiteral("space"), QStringLiteral("network"), QStringLiteral("digital"),
        QStringLiteral("software"), QStringLiteral("guide"), QStringLiteral("tools"), QStringLiteral("codes"),
        QStringLiteral("games"),
        QStringLiteral("uk"), QStringLiteral("ca"), QStringLiteral("de"), QStringLiteral("fr"),
        QStringLiteral("jp"), QStringLiteral("au"), QStringLiteral("nz"), QStringLiteral("nl"),
        QStringLiteral("se"), QStringLiteral("no"), QStringLiteral("fi"), QStringLiteral("dk"),
        QStringLiteral("ch"), QStringLiteral("at"), QStringLiteral("be"), QStringLiteral("es"),
        QStringLiteral("it"), QStringLiteral("pt"), QStringLiteral("ie"), QStringLiteral("eu"),
        QStringLiteral("us"), QStringLiteral("mx"), QStringLiteral("kr"), QStringLiteral("sg"),
        QStringLiteral("hk"), QStringLiteral("tw"), QStringLiteral("cz"), QStringLiteral("gr"),
        QStringLiteral("il"), QStringLiteral("za"), QStringLiteral("is"), QStringLiteral("ua"),
        QStringLiteral("ro"), QStringLiteral("hu"), QStringLiteral("sk"), QStringLiteral("si"),
        QStringLiteral("ee"), QStringLiteral("lv"), QStringLiteral("lt"),
    };
    return kCommonWebTlds.contains(tld);
}

bool is_schemeless_web_domain(QString const& host)
{
    if (!is_valid_domain_host(host))
        return false;
    QStringList const labels = host.split(QLatin1Char('.'));
    if (labels.size() >= 3 && labels.first() == QStringLiteral("www"))
        return true;
    return is_common_schemeless_web_tld(labels.last());
}

}

QString RavelConfig::normalizeSearchQuery(QString const& rawText, int maxChars)
{
    if (maxChars <= 0 || rawText.isEmpty())
        return {};

    QString out;
    out.reserve(std::min<qsizetype>(rawText.size(), maxChars));
    int count = 0;
    bool pendingSpace = false;

    for (qsizetype i = 0; i < rawText.size() && count < maxChars; ++i) {
        char32_t cp = rawText.at(i).unicode();
        qsizetype width = 1;
        if (rawText.at(i).isHighSurrogate() && i + 1 < rawText.size() && rawText.at(i + 1).isLowSurrogate()) {
            cp = QChar::surrogateToUcs4(rawText.at(i), rawText.at(i + 1));
            width = 2;
        } else if (rawText.at(i).isSurrogate()) {
            continue;
        }

        if (cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x2028 || cp == 0x2029 || QChar::isSpace(cp)) {
            if (!out.isEmpty())
                pendingSpace = true;
            i += width - 1;
            continue;
        }

        bool const control = cp < 0x20 || (cp >= 0x7f && cp <= 0x9f);
        bool const bidi = (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069) || cp == 0x200e
            || cp == 0x200f || cp == 0x061c;
        // Preserve ZWJ (U+200D) so multi-code-point emoji sequences remain intact.
        bool const invisible = cp == 0x200b || cp == 0x200c || (cp >= 0x2060 && cp <= 0x2064) || cp == 0xfeff
            || (cp >= 0xe0000 && cp <= 0xe007f) || cp == 0x00ad || (cp >= 0xfff9 && cp <= 0xfffb);
        if (control || bidi || invisible) {
            i += width - 1;
            continue;
        }

        if (pendingSpace) {
            if (count + 1 >= maxChars)
                break;
            out.append(QLatin1Char(' '));
            ++count;
            pendingSpace = false;
        }

        out.append(rawText.mid(i, width));
        ++count;
        i += width - 1;
    }

    return out.trimmed();
}

QString RavelConfig::shortenForLabel(QString const& rawText, int maxChars)
{
    if (maxChars <= 0)
        return {};
    QString const normalized = normalizeSearchQuery(rawText, std::max(maxChars + 16, 64));
    if (normalized.isEmpty())
        return {};
    if (count_unicode_code_points(normalized) <= maxChars)
        return normalized;
    int const limit = std::max(1, maxChars - 1);
    QString prefix = take_unicode_code_points(normalized, limit);
    bool const endsAtWordBoundary = prefix.endsWith(QLatin1Char(' '))
        || (prefix.size() < normalized.size() && normalized.at(prefix.size()) == QLatin1Char(' '));
    if (!endsAtWordBoundary) {
        qsizetype const lastSpace = prefix.lastIndexOf(QLatin1Char(' '));
        if (lastSpace > 0) {
            QString const atSpace = prefix.left(lastSpace);
            if (count_unicode_code_points(atSpace) >= std::max(1, limit / 2))
                prefix = atSpace;
        }
    }
    while (prefix.endsWith(QLatin1Char(' ')))
        prefix.chop(1);
    if (prefix.isEmpty())
        return {};
    prefix.append(QChar(0x2026));
    return prefix;
}

QString RavelConfig::searchUrlForQuery(QString const& rawQuery, QString const& searchTemplate)
{
    QString const clean = normalizeSearchQuery(rawQuery, 2048);
    if (clean.isEmpty())
        return {};
    return format_search_query_url(clean, searchTemplate);
}

QString RavelConfig::searchActionLabelFor(
    QString const& engine,
    QString const& customUrl,
    QString const& rawQuery,
    int maxQueryChars)
{
    QString const snippet = shortenForLabel(rawQuery, maxQueryChars);
    if (snippet.isEmpty())
        return {};
    QString engineLabel;
    QString const normEngine = engine.trimmed().toLower();
    if (normEngine == QStringLiteral("custom")) {
        if (isValidSearchCustomUrl(customUrl)) {
            engineLabel = display_host_for_url(customUrl);
            if (engineLabel.isEmpty())
                engineLabel = QStringLiteral("Search");
        } else {
            engineLabel = QStringLiteral("DuckDuckGo");
        }
    } else {
        engineLabel = searchEngineDisplayNameFor(normEngine);
    }
    return QStringLiteral("Search %1 for \u201C%2\u201D").arg(engineLabel, snippet);
}

QString RavelConfig::extractNavigableWebUrl(QString const& rawText)
{
    QString const trimmed = rawText.trimmed();
    if (trimmed.isEmpty() || has_c0_or_c1_control(trimmed))
        return {};

    for (QChar const ch : trimmed) {
        if (ch.isSpace() || ch.unicode() == 0x2028 || ch.unicode() == 0x2029)
            return {};
    }

    constexpr int kMaxNavigableUrlCodePoints = 2048;
    QString const clean = normalizeSearchQuery(trimmed, kMaxNavigableUrlCodePoints + 1);
    if (clean.isEmpty() || clean.contains(QLatin1Char(' '))
        || count_unicode_code_points(clean) > kMaxNavigableUrlCodePoints) {
        return {};
    }
    auto finalizeUrl = [](QString const& candidate) -> QString {
        return count_unicode_code_points(candidate) <= kMaxNavigableUrlCodePoints ? candidate : QString();
    };

    QString const lower = clean.toLower();
    bool const hasHttpScheme = lower.startsWith(QStringLiteral("http://"))
        || lower.startsWith(QStringLiteral("https://"));

    if (hasHttpScheme) {
        qsizetype const rawSchemeEnd = clean.indexOf(QStringLiteral("://"));
        if (rawSchemeEnd <= 0)
            return {};
        qsizetype const rawAuthStart = rawSchemeEnd + 3;
        qsizetype rawAuthEnd = clean.size();
        for (QChar const sep : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
            qsizetype const idx = clean.indexOf(sep, rawAuthStart);
            if (idx >= 0 && idx < rawAuthEnd)
                rawAuthEnd = idx;
        }
        QString const rawAuthority = clean.mid(rawAuthStart, rawAuthEnd - rawAuthStart);
        if (rawAuthority.isEmpty() || rawAuthority.contains(QLatin1Char('@')) || rawAuthority.contains(QLatin1Char('\\')))
            return {};

        QString const normalized = normalize_special_scheme_url(clean);
        qsizetype const schemeEnd = normalized.indexOf(QStringLiteral("://"));
        if (schemeEnd <= 0)
            return {};
        qsizetype const authStart = schemeEnd + 3;
        qsizetype authEnd = normalized.size();
        for (QChar const sep : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
            qsizetype const idx = normalized.indexOf(sep, authStart);
            if (idx >= 0 && idx < authEnd)
                authEnd = idx;
        }
        QString const authority = normalized.mid(authStart, authEnd - authStart);
        if (authority.isEmpty() || authority.contains(QLatin1Char('@')) || authority.contains(QLatin1Char('\\')))
            return {};

        QUrl const parsed(normalized, QUrl::TolerantMode);
        if (!parsed.isValid() || parsed.isRelative() || !parsed.userInfo().isEmpty())
            return {};
        QString const scheme = parsed.scheme().toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return {};
        int const port = parsed.port(-1);
        if (port != -1 && (port < 1 || port > 65535))
            return {};
        QString const host = parsed.host(QUrl::EncodeUnicode).toLower();
        if (host.isEmpty())
            return {};
        bool const validHost = (host == QStringLiteral("localhost"))
            || is_ipv4_host(host)
            || is_valid_ipv6_host(host)
            || is_valid_domain_host(host);
        return validHost ? finalizeUrl(normalized) : QString();
    }

    if (clean.contains(QStringLiteral("://")))
        return {};

    // Split authority before first '/', '?', or '#'.
    qsizetype authEnd = clean.size();
    for (QChar const sep : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
        qsizetype const idx = clean.indexOf(sep);
        if (idx >= 0 && idx < authEnd)
            authEnd = idx;
    }
    QString const authority = clean.left(authEnd);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')) || authority.contains(QLatin1Char('\\')))
        return {};

    // Bracketed IPv6 host, e.g. `[::1]:8080` or `[::1]/status`
    if (authority.startsWith(QLatin1Char('['))) {
        qsizetype const closeBracket = authority.indexOf(QLatin1Char(']'));
        if (closeBracket > 1) {
            QString const ipv6Host = authority.mid(1, closeBracket - 1).toLower();
            QString const afterBracket = authority.mid(closeBracket + 1);
            bool const validAfter = afterBracket.isEmpty()
                || (afterBracket.startsWith(QLatin1Char(':')) && is_valid_port_number(afterBracket.mid(1)));
            if (validAfter && is_valid_ipv6_host(ipv6Host)) {
                bool const isLoopback = (ipv6Host == QStringLiteral("::1")
                    || ipv6Host == QStringLiteral("0:0:0:0:0:0:0:1"));
                return finalizeUrl((isLoopback ? QStringLiteral("http://") : QStringLiteral("https://")) + clean);
            }
        }
        return {};
    }

    qsizetype const colonIdx = authority.indexOf(QLatin1Char(':'));
    QString hostRaw = authority;
    if (colonIdx >= 0) {
        if (authority.indexOf(QLatin1Char(':'), colonIdx + 1) >= 0)
            return {};
        if (!is_valid_port_number(authority.mid(colonIdx + 1)))
            return {};
        hostRaw = authority.left(colonIdx);
    }

    QString const host = hostRaw.toLower();
    if (host == QStringLiteral("localhost")) {
        if (colonIdx < 0 && authEnd >= clean.size())
            return {};
        return finalizeUrl(QStringLiteral("http://") + clean);
    }
    if (is_ipv4_host(host)) {
        bool const isLoopback = (host == QStringLiteral("127.0.0.1"));
        return finalizeUrl((isLoopback ? QStringLiteral("http://") : QStringLiteral("https://")) + clean);
    }
    if (is_schemeless_web_domain(host))
        return finalizeUrl(QStringLiteral("https://") + clean);
    return {};
}

namespace {

// "host:port/path?query" for a label: no scheme, "www.", default port or lone "/".
QString display_address(QUrl const& u, QString host)
{
    if (host.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && host.size() > 4)
        host = host.mid(4);
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');

    QString display = host;
    QString const scheme = u.scheme().toLower();
    int const port = u.port(-1);
    bool const isDefaultPort = (port == -1)
        || (scheme == QStringLiteral("http") && port == 80)
        || (scheme == QStringLiteral("https") && port == 443);
    if (!isDefaultPort)
        display += QLatin1Char(':') + QString::number(port);

    QString const path = u.path(QUrl::FullyEncoded);
    if (!path.isEmpty() && path != QStringLiteral("/"))
        display += path;
    if (u.hasQuery())
        display += QLatin1Char('?') + u.query(QUrl::FullyEncoded);
    if (u.hasFragment())
        display += QLatin1Char('#') + u.fragment(QUrl::FullyEncoded);
    return display;
}

}

QString RavelConfig::formatOpenAddressLabel(QString const& rawUrl, int maxChars)
{
    QString const navigable = extractNavigableWebUrl(rawUrl);
    if (navigable.isEmpty())
        return {};
    QUrl const u(navigable, QUrl::TolerantMode);
    if (!u.isValid())
        return {};
    QString const display = display_address(u, u.host(QUrl::EncodeUnicode));

    QString const shortened = shortenForLabel(display, maxChars);
    if (shortened.isEmpty())
        return {};
    return QStringLiteral("Open \u201C%1\u201D").arg(shortened);
}

namespace {

// A full IPv6 address, without brackets.
bool is_full_ipv6(QString const& text)
{
    in6_addr parsed {};
    return text.contains(QLatin1Char(':')) && ::inet_pton(AF_INET6, text.toLatin1().constData(), &parsed) == 1;
}

QString ipv6_scheme(QString const& address)
{
    in6_addr parsed {};
    ::inet_pton(AF_INET6, address.toLatin1().constData(), &parsed);
    return IN6_IS_ADDR_LOOPBACK(&parsed) ? QStringLiteral("http://") : QStringLiteral("https://");
}

// Whether a site name (lower case, plain spelling) ends the way real ones do: in the engine's list of
// public endings, or one kept for private networks and testing.
bool has_real_ending(QString const& host)
{
    static QSet<QString> const kPrivateEndings = {
        QStringLiteral("corp"), QStringLiteral("example"), QStringLiteral("home"), QStringLiteral("internal"),
        QStringLiteral("intranet"), QStringLiteral("lan"), QStringLiteral("local"), QStringLiteral("localdomain"),
        QStringLiteral("localhost"), QStringLiteral("onion"), QStringLiteral("private"), QStringLiteral("test"),
    };
    if (kPrivateEndings.contains(host.section(QLatin1Char('.'), -1)))
        return true;
    QByteArray const utf8 = host.toUtf8();
    return URL::PublicSuffixData::find_matching_public_suffix(
        AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size())),
        URL::PublicSuffixData::IncludeStarRule::No)
        .has_value();
}

// The plain (xn--) spelling of a site name in any alphabet, lower case; empty if it can't be one.
QString plain_host(QString const& host)
{
    bool const ascii = std::all_of(host.begin(), host.end(), [](QChar ch) { return ch.unicode() < 0x80; });
    return ascii ? host.toLower() : QString::fromLatin1(QUrl::toAce(host)).toLower();
}

}

RavelConfig::TypedText RavelConfig::judgeTypedText(QString const& rawInput)
{
    QString const trimmed = rawInput.trimmed();
    // `?query` always searches, even if the query looks like an address.
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('?')))
        return {};
    for (QChar const ch : trimmed) {
        if (ch.isSpace())
            return {};
    }
    auto address = [](QString const& url) { return TypedText { TypedTextKind::Address, url }; };
    auto internal = [](QString const& url) { return TypedText { TypedTextKind::InternalAddress, url }; };

    // Internal Ravel/about pages and written-out web/file/data addresses go there unchanged,
    // except about:settings (RAV-98 S3), which always maps to Ravel's own ravel://settings.
    QString const lower = trimmed.toLower();
    if (lower == QStringLiteral("about:settings")
        || lower.startsWith(QStringLiteral("about:settings/"))
        || lower.startsWith(QStringLiteral("about:settings?"))
        || lower.startsWith(QStringLiteral("about:settings#"))) {
        QString const suffix = trimmed.mid(QStringLiteral("about:settings").size());
        if (suffix.startsWith(QLatin1Char('?')))
            return internal(QStringLiteral("ravel://settings"));
        return internal(QStringLiteral("ravel://settings") + suffix);
    }
    for (QLatin1StringView const web : { QLatin1StringView("https://"), QLatin1StringView("http://") }) {
        if (lower.startsWith(web)) // A scheme with nothing behind it leads nowhere.
            return lower.size() > web.size() ? address(trimmed) : TypedText {};
    }
    if (lower.startsWith(QStringLiteral("ravel://"))
        || lower.startsWith(QStringLiteral("about:"))
        || lower.startsWith(QStringLiteral("chrome://settings"))
        || lower.startsWith(QStringLiteral("file://"))
        || lower.startsWith(QStringLiteral("data:"))) {
        return internal(trimmed);
    }

    // The site part ends at the first '/', '?', or '#'.
    qsizetype siteEnd = trimmed.size();
    for (QChar const sep : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
        qsizetype const idx = trimmed.indexOf(sep);
        if (idx >= 0 && idx < siteEnd)
            siteEnd = idx;
    }
    QString const site = trimmed.left(siteEnd);
    if (site.isEmpty() || site.contains(QLatin1Char('@')))
        return {};

    // IPv6, e.g. `[::1]:8080/status`, or on its own without brackets.
    if (site.startsWith(QLatin1Char('['))) {
        qsizetype const close = site.indexOf(QLatin1Char(']'));
        if (close < 0)
            return {};
        QString const ipv6 = site.mid(1, close - 1);
        QString const after = site.mid(close + 1);
        bool const afterOk = after.isEmpty() || (after.startsWith(QLatin1Char(':')) && is_valid_port_number(after.mid(1)));
        return afterOk && is_full_ipv6(ipv6) ? address(ipv6_scheme(ipv6) + trimmed) : TypedText {};
    }
    if (site.count(QLatin1Char(':')) > 1) {
        // `a::b` is a valid address too, but far more likely code. Real ones have digits.
        bool const hasDigit = std::any_of(site.begin(), site.end(), [](QChar ch) { return ch.isDigit(); });
        if (!hasDigit || !is_full_ipv6(site))
            return {};
        return address(ipv6_scheme(site) + QLatin1Char('[') + site + QLatin1Char(']') + trimmed.mid(siteEnd));
    }

    QString host = site;
    bool hasPort = false;
    if (qsizetype const colon = site.indexOf(QLatin1Char(':')); colon >= 0) {
        if (!is_valid_port_number(site.mid(colon + 1)))
            return {};
        hasPort = true;
        host = site.left(colon);
    }
    host = plain_host(host);
    if (host == QStringLiteral("localhost") || host == QStringLiteral("127.0.0.1"))
        return address(QStringLiteral("http://") + trimmed);
    QString const url = QStringLiteral("https://") + trimmed;
    if (is_ipv4_host(host))
        return address(url);
    if (!is_valid_domain_host(host))
        return {};
    // An unknown ending is an address only with something else that addresses have.
    bool const written = hasPort || trimmed.mid(siteEnd).startsWith(QLatin1Char('/'))
        || (host.startsWith(QStringLiteral("www.")) && host.count(QLatin1Char('.')) > 1);
    return written || has_real_ending(host) ? address(url) : TypedText { TypedTextKind::Unclear, url };
}

namespace {

// Shortens the address of a site and what follows it. The path goes first; a site name that is still too
// long loses its start, so "paypal.com.….evil.com" can't pass for paypal.com.
QString shorten_address(QString site, QString const& rest, int maxChars, QString* shownSite = nullptr)
{
    // Leaves room for the row to be narrower than the label.
    qsizetype const maxSite = site.size() + rest.size() <= maxChars ? maxChars : maxChars * 2 / 3;
    if (site.size() > maxSite) {
        site = site.right(maxSite - 1);
        if (site.front().isLowSurrogate())
            site.remove(0, 1);
        site.prepend(QChar(0x2026));
    }
    if (shownSite)
        *shownSite = site;
    QString out = site + rest;
    if (out.size() > maxChars) {
        out.truncate(maxChars - 1);
        if (out.back().isHighSurrogate())
            out.chop(1);
        out.append(QChar(0x2026));
    }
    return out;
}

struct AddressParts {
    QString plainSite; // as the engine writes it
    QString shownSite; // as it was typed, so a name in another alphabet stays readable
    QString port; // ":8080", unless it is the usual one
    QString rest; // the path, query and fragment
};

// Splits a web address where the engine does. QUrl refuses some names the engine goes to, such as
// "a_b.example.com" (RAV-244).
AddressParts split_address(QString const& url)
{
    AddressParts parts;
    QByteArray const utf8 = url.toUtf8();
    auto text = [](StringView view) {
        return QString::fromUtf8(view.characters_without_null_termination(), static_cast<qsizetype>(view.length()));
    };
    auto const page = URL::Parser::basic_parse(StringView { utf8.constData(), static_cast<size_t>(utf8.size()) });
    if (page.has_value() && !page->serialized_host().is_empty()) {
        parts.plainSite = parts.shownSite = text(page->serialized_host());
        if (parts.plainSite.contains(QStringLiteral("xn--")) && !url.contains(parts.plainSite, Qt::CaseInsensitive)) {
            QUrl readable;
            readable.setHost(parts.plainSite);
            if (QString const name = readable.host(QUrl::PrettyDecoded); !name.isEmpty())
                parts.shownSite = name;
        }
        if (page->port().has_value())
            parts.port = QLatin1Char(':') + QString::number(*page->port());
        if (QString const path = text(page->serialize_path()); path != QStringLiteral("/"))
            parts.rest = path;
        if (page->query().has_value())
            parts.rest += QLatin1Char('?') + text(*page->query());
        if (page->fragment().has_value())
            parts.rest += QLatin1Char('#') + text(*page->fragment());
        return parts;
    }
    // Not an address for the engine either. Still, only what stands where the site does is shown as one.
    qsizetype const scheme = url.indexOf(QStringLiteral("://"));
    qsizetype const start = scheme < 0 ? 0 : scheme + 3;
    qsizetype end = start;
    while (end < url.size() && !QStringLiteral("/\\?#").contains(url.at(end)))
        ++end;
    QString const site = url.mid(start, end - start);
    parts.plainSite = parts.shownSite = site.mid(site.lastIndexOf(QLatin1Char('@')) + 1);
    parts.rest = url.mid(end);
    return parts;
}

}

QString RavelConfig::goToAddressLabel(QString const& url, int maxChars, QString* plainName, QString* shownSite)
{
    AddressParts const parts = split_address(url);
    auto clean = [](QString const& text) { return normalizeSearchQuery(text, 4096); }; // drops invisible characters
    auto cleanSite = [&](QString const& site) {
        QString const out = clean(site);
        return out.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && out.size() > 4 ? out.mid(4) : out;
    };
    if (plainName)
        *plainName = parts.shownSite == parts.plainSite ? QString() : shorten_address(cleanSite(parts.plainSite), QString(), maxChars);
    return QStringLiteral("Go to %1").arg(shorten_address(cleanSite(parts.shownSite) + parts.port, clean(parts.rest), maxChars, shownSite));
}

QString RavelConfig::resolveAddressInput(QString const& rawInput, QString const& searchTemplate)
{
    TypedText const typed = judgeTypedText(rawInput);
    if (typed.kind == TypedTextKind::Address || typed.kind == TypedTextKind::InternalAddress)
        return typed.url;
    QString query = rawInput.trimmed();
    if (query.startsWith(QLatin1Char('?')))
        query = query.mid(1).trimmed();
    return query.isEmpty() ? QString() : format_search_query_url(query, searchTemplate);
}

void RavelConfig::setSearchEngine(QString const& engine)
{
    QString const normalized = engine.trimmed().toLower();
    if (!isValidSearchEngine(normalized))
        return;
    if (m_state.searchEngine == normalized)
        return;
    commitSetting(
        QStringLiteral("search"),
        QStringLiteral("engine"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(normalized)),
        [normalized](ConfigState& s) { s.searchEngine = normalized; });
}

bool RavelConfig::setSearchCustomUrl(QString const& url)
{
    QString const trimmed = url.trimmed();
    if (!trimmed.isEmpty() && !isValidSearchCustomUrl(trimmed))
        return false;
    if (m_state.searchCustomUrl == trimmed)
        return true;
    commitSetting(
        QStringLiteral("search"),
        QStringLiteral("custom_url"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) { s.searchCustomUrl = trimmed; });
    return true;
}

QString RavelConfig::searchEngineDisplayName() const
{
    return searchEngineDisplayNameFor(m_state.searchEngine);
}

QString RavelConfig::searchUrlTemplate() const
{
    return searchTemplateForEngine(m_state.searchEngine, m_state.searchCustomUrl);
}

bool RavelConfig::searchCustomUrlValid() const
{
    return isValidSearchCustomUrl(m_state.searchCustomUrl);
}

QString RavelConfig::searchCustomUrlError() const
{
    QString err;
    isValidSearchCustomUrl(m_state.searchCustomUrl, &err);
    return err;
}

QString RavelConfig::validateSearchCustomUrl(QString const& url) const
{
    QString err;
    isValidSearchCustomUrl(url, &err);
    return err;
}

QVariantList RavelConfig::searchEnginePresets() const
{
    return {
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("kagi") },
            { QStringLiteral("label"), QStringLiteral("Kagi") },
            { QStringLiteral("template"), QStringLiteral("https://kagi.com/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("duckduckgo") },
            { QStringLiteral("label"), QStringLiteral("DuckDuckGo") },
            { QStringLiteral("template"), QStringLiteral("https://duckduckgo.com/?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("google") },
            { QStringLiteral("label"), QStringLiteral("Google") },
            { QStringLiteral("template"), QStringLiteral("https://www.google.com/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("brave") },
            { QStringLiteral("label"), QStringLiteral("Brave Search") },
            { QStringLiteral("template"), QStringLiteral("https://search.brave.com/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("startpage") },
            { QStringLiteral("label"), QStringLiteral("Startpage") },
            { QStringLiteral("template"), QStringLiteral("https://www.startpage.com/sp/search?query=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("perplexity") },
            { QStringLiteral("label"), QStringLiteral("Perplexity") },
            { QStringLiteral("template"), QStringLiteral("https://www.perplexity.ai/search?q=%s") },
        },
        QVariantMap {
            { QStringLiteral("value"), QStringLiteral("custom") },
            { QStringLiteral("label"), QStringLiteral("Custom") },
            { QStringLiteral("template"), QString() },
        },
    };
}

QString RavelConfig::searchUrlForQuery(QString const& rawQuery) const
{
    return searchUrlForQuery(rawQuery, searchUrlTemplate());
}

QString RavelConfig::searchActionLabel(QString const& rawQuery, int maxQueryChars) const
{
    return searchActionLabelFor(m_state.searchEngine, m_state.searchCustomUrl, rawQuery, maxQueryChars);
}

QString RavelConfig::resolveAddressInput(QString const& rawInput) const
{
    return resolveAddressInput(rawInput, searchUrlTemplate());
}

QString RavelConfig::displayHostForUrl(QString const& rawUrl)
{
    return display_host_for_url(rawUrl);
}

QVariantMap RavelConfig::urlDisplayParts(QString const& rawUrl)
{
    return url_display_parts(rawUrl);
}

void RavelConfig::setFallbackBrowser(QString const& browser)
{
    QString const trimmed = browser.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return;
    if (m_state.fallbackBrowser == trimmed)
        return;
    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("browser"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) { s.fallbackBrowser = trimmed; });
}

void RavelConfig::setFallbackAutoRedirect(bool enabled)
{
    if (m_state.fallbackAutoRedirect == enabled)
        return;
    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("auto_redirect"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.fallbackAutoRedirect = enabled; });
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
        QStringList updated = m_state.fallbackDomains;
        updated.append(normalized);
        commitSetting(
            QStringLiteral("fallback"),
            QStringLiteral("domains"),
            ConfigTomlValue::fromStringArray(updated),
            [updated](ConfigState& s) { s.fallbackDomains = updated; });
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

    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("domains"),
        ConfigTomlValue::fromStringArray(kept),
        [kept](ConfigState& s) { s.fallbackDomains = kept; });
    return true;
}

bool RavelConfig::removeFallbackDomain(QString const& exactPattern)
{
    bool ok = false;
    QString const normalized = normalizeFallbackDomainPattern(exactPattern, &ok);
    QString const target = ok ? normalized : exactPattern.trimmed().toLower();
    if (target.isEmpty())
        return false;

    qsizetype const idx = m_state.fallbackDomains.indexOf(target);
    if (idx < 0)
        return false;

    QStringList updated = m_state.fallbackDomains;
    updated.removeAt(idx);
    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("domains"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.fallbackDomains = updated; });
    return true;
}

void RavelConfig::setAutomationEnabled(bool enabled)
{
    if (m_state.automationEnabled == enabled)
        return;
    // RAV-57 M1: while config.toml is broken automation stays off (fail closed); it can't be
    // switched on from Settings until the file reads again.
    if (enabled && !m_lastConfigFileValid)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.automationEnabled = enabled; });
}

void RavelConfig::setAutomationSpaceEnabled(bool enabled)
{
    if (m_state.automationSpaceEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("automation_space_enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.automationSpaceEnabled = enabled; });
}

void RavelConfig::setAutomationDefaultTrust(QString const& trust)
{
    if (!isValidAutomationTrust(trust))
        return;
    if (m_state.automationDefaultTrust == trust)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("default_trust"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trust)),
        [trust](ConfigState& s) { s.automationDefaultTrust = trust; });
}

QStringList RavelConfig::defaultAutomationUploadFolders()
{
    return {
        QStringLiteral("~/Pictures"),
        QStringLiteral("~/Downloads"),
    };
}

QString RavelConfig::normalizeAutomationUploadFolderPattern(QString const& raw, bool* ok)
{
    if (ok)
        *ok = false;
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 1024)
        return {};
    for (QChar const ch : trimmed) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f || u == '\\')
            return {};
    }

    bool homePrefix = false;
    QString rest;
    if (trimmed.startsWith(QStringLiteral("~/"))) {
        homePrefix = true;
        rest = trimmed.mid(2);
    } else if (trimmed.startsWith(QLatin1Char('/'))) {
        homePrefix = false;
        rest = trimmed.mid(1);
    } else {
        return {};
    }

    QStringList const rawSegments = rest.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (rawSegments.isEmpty())
        return {};

    for (QString const& seg : rawSegments) {
        if (seg == QStringLiteral(".") || seg == QStringLiteral("..") || seg.startsWith(QLatin1Char('.')))
            return {};
    }

    if (!homePrefix) {
        static QSet<QString> const kSystemRoots = {
            QStringLiteral("etc"),
            QStringLiteral("proc"),
            QStringLiteral("sys"),
            QStringLiteral("dev"),
            QStringLiteral("boot"),
            QStringLiteral("root"),
            QStringLiteral("usr"),
            QStringLiteral("bin"),
            QStringLiteral("sbin"),
            QStringLiteral("lib"),
            QStringLiteral("lib64"),
            QStringLiteral("var"),
            QStringLiteral("run"),
            QStringLiteral("snap"),
            QStringLiteral("nix"),
        };
        if (kSystemRoots.contains(rawSegments.first()))
            return {};
    }

    if (ok)
        *ok = true;
    QString const joined = rawSegments.join(QLatin1Char('/'));
    return homePrefix ? (QStringLiteral("~/") + joined) : (QStringLiteral("/") + joined);
}

QString RavelConfig::normalizeAutomationUploadFolder(QString const& raw) const
{
    bool ok = false;
    QString const norm = normalizeAutomationUploadFolderPattern(raw, &ok);
    return ok ? norm : QString();
}

bool RavelConfig::addAutomationUploadFolder(QString const& folder)
{
    bool ok = false;
    QString const norm = normalizeAutomationUploadFolderPattern(folder, &ok);
    if (!ok || norm.isEmpty())
        return false;
    if (m_state.automationUploadFolders.contains(norm))
        return false;
    QStringList next = m_state.automationUploadFolders;
    next.append(norm);
    setAutomationUploadFolders(next);
    return true;
}

bool RavelConfig::removeAutomationUploadFolder(QString const& folder)
{
    QString const trimmed = folder.trimmed();
    QStringList next = m_state.automationUploadFolders;
    qsizetype const removed = next.removeAll(trimmed);
    if (removed == 0) {
        bool ok = false;
        QString const norm = normalizeAutomationUploadFolderPattern(trimmed, &ok);
        if (ok && !norm.isEmpty())
            next.removeAll(norm);
    }
    if (next == m_state.automationUploadFolders)
        return false;
    setAutomationUploadFolders(next);
    return true;
}

void RavelConfig::setAutomationUploadFolders(QStringList const& folders)
{
    QStringList normalized;
    normalized.reserve(folders.size());
    for (QString const& raw : folders) {
        bool ok = false;
        QString const norm = normalizeAutomationUploadFolderPattern(raw, &ok);
        if (!ok || norm.isEmpty())
            continue;
        if (!normalized.contains(norm))
            normalized.append(norm);
    }
    if (normalized == m_state.automationUploadFolders)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("upload_folders"),
        ConfigTomlValue::fromStringArray(normalized),
        [normalized](ConfigState& s) { s.automationUploadFolders = normalized; });
}

std::optional<RavelConfig::SpaceAutomationPolicy> RavelConfig::rawSpaceAutomationPolicy(
    QString const& spaceKey,
    QString const& spaceName) const
{
    Q_UNUSED(spaceName);
    // Strict lookup by Space ID only (RAV-37 S6/S7): renaming a Space to another name
    // must NEVER inherit another Space's automation policy. Legacy hand-written name-keyed
    // [automation.spaces.<name>] entries are migrated cleanly to Space IDs by TabManager.
    bool ok = false;
    QString const exact = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (ok && m_state.automationSpaces.contains(exact))
        return m_state.automationSpaces.value(exact);

    return std::nullopt;
}

QString RavelConfig::spaceAutomationTrust(QString const& spaceKey, QString const& spaceName) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey, spaceName);
    if (policy.has_value() && policy->trust.has_value())
        return *policy->trust;
    return m_state.automationDefaultTrust;
}

bool RavelConfig::spaceAutomationAllowAuth(QString const& spaceKey, QString const& spaceName) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey, spaceName);
    return policy.has_value() ? policy->allowAgentAuth : false;
}

QString RavelConfig::spaceLoginsMode(QString const& spaceKey, QString const& spaceName) const
{
    // Which logins the Space's pages use: the person's ("shared") or a set apart from them ("sandboxed").
    // RAV-130: "own" is a set apart too, one that is also kept (see spaceKeepsLogins()).
    auto const policy = rawSpaceAutomationPolicy(spaceKey, spaceName);
    QString const configured = policy.has_value() ? policy->logins.value_or(QStringLiteral("shared")) : QStringLiteral("shared");
    if (configured != QStringLiteral("shared"))
        return QStringLiteral("sandboxed");
    // The Automation Space only ever uses the person's logins when they chose to share them.
    if (isAutomationSpaceKey(spaceKey) && !(policy.has_value() && policy->allowAgentAuth))
        return QStringLiteral("sandboxed");
    return QStringLiteral("shared");
}

bool RavelConfig::spaceKeepsLogins(QString const& spaceKey, QString const& spaceName) const
{
    if (!isAutomationSpaceKey(spaceKey) || spaceLoginsMode(spaceKey, spaceName) != QStringLiteral("sandboxed"))
        return false;
    auto const policy = rawSpaceAutomationPolicy(spaceKey, spaceName);
    return !policy.has_value() || policy->logins.value_or(QString()) != QStringLiteral("sandboxed");
}

QString RavelConfig::spaceEffectiveLoginsMode(QString const& spaceKey, QString const& spaceName) const
{
    if (spaceKeepsLogins(spaceKey, spaceName))
        return QStringLiteral("own");
    if (spaceLoginsMode(spaceKey, spaceName) == QStringLiteral("sandboxed"))
        return QStringLiteral("sandboxed");
    return spaceAutomationAllowAuth(spaceKey, spaceName)
        ? QStringLiteral("shared")
        : QStringLiteral("off");
}

QString RavelConfig::defaultMigrationStatePath()
{
    QString stateBase = QString::fromLocal8Bit(qgetenv("XDG_STATE_HOME")).trimmed();
    if (stateBase.isEmpty())
        stateBase = QDir(QDir::homePath()).filePath(QStringLiteral(".local/state"));
    return QDir(stateBase).filePath(QStringLiteral("ravel/migrations.json"));
}

bool RavelConfig::migrateAutomationSpaceLoginsOffOnce(QString const& migrationStatePath)
{
    static QString const kMigrationKey = QStringLiteral("automation_space_logins_off_v1");
    constexpr qint64 kMaxMigrationStateBytes = 16 * 1024;

    if (migrationStatePath.isEmpty() || !m_persistenceEnabled || !m_lastConfigFileValid)
        return false;
    if (QFileInfo(migrationStatePath).isSymLink())
        return false;

    QJsonObject obj;
    ReadFileResult const read = readRegularFileUtf8(migrationStatePath, kMaxMigrationStateBytes);
    if (read.status == ReadFileStatus::Ok) {
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject())
            return false;
        obj = doc.object();
        if (obj.value(kMigrationKey).toBool(false))
            return false;
    } else if (read.status != ReadFileStatus::NotFound) {
        return false;
    }

    // RAV-49: Only migrate the dedicated "automation" Space from shared logins to off;
    // leave Personal, Test, and every other Space untouched.
    auto const it = m_state.automationSpaces.constFind(QStringLiteral("automation"));
    bool const needsFlip = (it != m_state.automationSpaces.constEnd()
        && it->allowAgentAuth
        && it->logins.value_or(QStringLiteral("shared")) != QStringLiteral("sandboxed"));
    if (needsFlip) {
        TargetProbeResult const probe = probeWriteTarget();
        if (probe.status != TargetProbeStatus::WritableExisting
            && probe.status != TargetProbeStatus::WritableCreate) {
            return false;
        }
        setSpaceAutomationAllowAuth(QStringLiteral("automation"), false);
        flushPendingWrites();
        if (!m_pendingEdits.isEmpty() || m_saveState != QStringLiteral("saved"))
            return false;
    }

    if (QFileInfo(migrationStatePath).isSymLink())
        return false;
    QString const dirPath = QFileInfo(migrationStatePath).absolutePath();
    if (dirPath.isEmpty() || !makePrivateFolder(dirPath))
        return false;
    ::chmod(QFile::encodeName(dirPath).constData(), 0700);

    obj.insert(kMigrationKey, true);
    QByteArray const jsonBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n';

    QSaveFile sf(migrationStatePath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (sf.write(jsonBytes) != jsonBytes.size()) {
        sf.cancelWriting();
        return false;
    }
    if (!sf.commit())
        return false;
    ::chmod(QFile::encodeName(migrationStatePath).constData(), 0600);
    return needsFlip;
}

QString RavelConfig::spaceWebMode(QString const& spaceKey, QString const& spaceName) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey, spaceName);
    if (policy.has_value() && policy->web.has_value() && isValidWebMode(*policy->web))
        return *policy->web;
    return QStringLiteral("allowed-only");
}

bool RavelConfig::spacePublicWebEffective(QString const& spaceKey, QString const& spaceName) const
{
    if (!m_state.automationEnabled)
        return false;
    if (spaceAutomationTrust(spaceKey, spaceName) == QStringLiteral("off"))
        return false;
    return spaceWebMode(spaceKey, spaceName) == QStringLiteral("public");
}

QStringList RavelConfig::spaceAutomationAllowedDomains(QString const& spaceKey, QString const& spaceName) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey, spaceName);
    return policy.has_value() ? policy->allowedDomains : QStringList {};
}

bool RavelConfig::hostMatchesAutomationPattern(QString const& host, QString const& rawPattern)
{
    QString cleanHost = host.trimmed().toLower();
    while (cleanHost.endsWith(QLatin1Char('.')))
        cleanHost.chop(1);
    if (cleanHost.isEmpty())
        return false;

    bool ok = false;
    QString const cleanPattern = normalizeAutomationDomainPattern(rawPattern, &ok);
    if (!ok || cleanPattern.isEmpty())
        return false;

    if (cleanPattern == QStringLiteral("localhost") || cleanPattern == QStringLiteral("127.0.0.1"))
        return cleanHost == cleanPattern;

    return cleanHost == cleanPattern || cleanHost.endsWith(QLatin1Char('.') + cleanPattern);
}

QString RavelConfig::spaceAutomationMatchingDomain(QString const& spaceKey, QString const& rawUrl, QString const& spaceName) const
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl const parsed(trimmed);
    if (!parsed.isValid() || parsed.isRelative())
        return {};
    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString cleanHost = parsed.host().trimmed().toLower();
    while (cleanHost.endsWith(QLatin1Char('.')))
        cleanHost.chop(1);
    if (cleanHost.isEmpty())
        return {};

    QStringList const allowed = spaceAutomationAllowedDomains(spaceKey, spaceName);
    QString parentMatch;
    for (QString const& pattern : allowed) {
        if (!hostMatchesAutomationPattern(cleanHost, pattern))
            continue;
        bool ok = false;
        QString const cleanPattern = normalizeAutomationDomainPattern(pattern, &ok);
        if (ok && cleanPattern == cleanHost)
            return pattern;
        if (parentMatch.isEmpty())
            parentMatch = pattern;
    }
    return parentMatch;
}

bool RavelConfig::spaceAutomationEffectiveAuthAllowed(QString const& spaceKey, QString const& spaceName) const
{
    if (!m_state.automationEnabled)
        return false;
    QString const trust = spaceAutomationTrust(spaceKey, spaceName);
    if (trust == QStringLiteral("off"))
        return false;
    if (spaceLoginsMode(spaceKey, spaceName) == QStringLiteral("sandboxed"))
        return true;
    return spaceAutomationAllowAuth(spaceKey, spaceName);
}

void RavelConfig::setSpaceAutomationTrust(QString const& spaceKey, QString const& trust)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok || !isValidAutomationTrust(trust))
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (existing.trust.has_value() && *existing.trust == trust)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("trust"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trust)),
        [cleanKey, trust](ConfigState& s) { s.automationSpaces[cleanKey].trust = trust; });
}

void RavelConfig::setSpaceAutomationAllowAuth(QString const& spaceKey, bool allow)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok)
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (m_state.automationSpaces.contains(cleanKey) && existing.allowAgentAuth == allow)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allow_agent_auth"),
        ConfigTomlValue::fromLiteral(allow ? QStringLiteral("true") : QStringLiteral("false")),
        [cleanKey, allow](ConfigState& s) { s.automationSpaces[cleanKey].allowAgentAuth = allow; });
}

void RavelConfig::setSpaceLoginsMode(QString const& spaceKey, QString const& mode)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok || !isValidLoginsMode(mode))
        return;
    // RAV-130: only the Automation Space can keep logins of its own for now (RAV-128 brings the rest).
    if (mode == QStringLiteral("own") && !isAutomationSpaceKey(cleanKey))
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (existing.logins.has_value() && *existing.logins == mode)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("logins"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [cleanKey, mode](ConfigState& s) { s.automationSpaces[cleanKey].logins = mode; });
}

void RavelConfig::setSpaceWebMode(QString const& spaceKey, QString const& mode)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok || !isValidWebMode(mode))
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (m_state.automationSpaces.contains(cleanKey) && existing.web.value_or(QStringLiteral("allowed-only")) == mode)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("web"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [cleanKey, mode](ConfigState& s) { s.automationSpaces[cleanKey].web = mode; });
}

bool RavelConfig::addSpaceAutomationDomain(QString const& spaceKey, QString const& domain)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return false;

    bool domOk = false;
    QString const cleanDom = extractAutomationDomainFromUserInput(domain, &domOk);
    if (!domOk)
        return false;

    QStringList updated = m_state.automationSpaces.value(cleanKey).allowedDomains;
    if (updated.contains(cleanDom))
        return false;
    updated.append(cleanDom);

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allowed_domains"),
        ConfigTomlValue::fromStringArray(updated),
        [cleanKey, updated](ConfigState& s) { s.automationSpaces[cleanKey].allowedDomains = updated; });
    return true;
}

bool RavelConfig::removeSpaceAutomationDomain(QString const& spaceKey, QString const& domain)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return false;

    bool domOk = false;
    QString const cleanDom = normalizeAutomationDomainPattern(domain, &domOk);
    QString const target = domOk ? cleanDom : domain.trimmed().toLower();
    if (target.isEmpty())
        return false;

    QStringList updated = m_state.automationSpaces.value(cleanKey).allowedDomains;
    qsizetype const idx = updated.indexOf(target);
    if (idx < 0)
        return false;
    updated.removeAt(idx);

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allowed_domains"),
        ConfigTomlValue::fromStringArray(updated),
        [cleanKey, updated](ConfigState& s) { s.automationSpaces[cleanKey].allowedDomains = updated; });
    return true;
}

void RavelConfig::setSpaceAutomationAllowedDomains(QString const& spaceKey, QStringList const& domains)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return;

    QStringList normalized;
    normalized.reserve(domains.size());
    for (QString const& raw : domains) {
        bool domOk = false;
        QString const cleanDom = normalizeAutomationDomainPattern(raw, &domOk);
        if (!domOk)
            return;
        if (!normalized.contains(cleanDom))
            normalized.append(cleanDom);
    }

    if (m_state.automationSpaces.contains(cleanKey)
        && m_state.automationSpaces.value(cleanKey).allowedDomains == normalized) {
        return;
    }

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allowed_domains"),
        ConfigTomlValue::fromStringArray(normalized),
        [cleanKey, normalized](ConfigState& s) { s.automationSpaces[cleanKey].allowedDomains = normalized; });
}

void RavelConfig::configureAutomationSpaceDefaults(QString const& spaceKey)
{
    setSpaceAutomationAllowAuth(spaceKey, false);
    setSpaceAutomationTrust(spaceKey, QStringLiteral("read-only"));
}

bool RavelConfig::removeSpaceAutomationPolicy(QString const& spaceKey)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk || !m_state.automationSpaces.contains(cleanKey))
        return false;

    m_state.automationSpaces.remove(cleanKey);
    ++m_automationRevision;
    emit configChanged();

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    QList<ConfigEditKey> const keys = {
        { section, QStringLiteral("trust") },
        { section, QStringLiteral("allow_agent_auth") },
        { section, QStringLiteral("allowed_domains") },
        { section, QStringLiteral("logins") },
        { section, QStringLiteral("web") },
    };
    m_savedResetTimer.stop();
    for (auto const& pair : keys) {
        if (!m_persistenceEnabled)
            m_sessionOverrides.insert(pair, ConfigTomlValue::remove());
        else
            m_pendingEdits.insert(pair, ConfigTomlValue::remove());
    }
    if (!m_persistenceEnabled) {
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return true;
    }
    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return true;
    }
    setSaveState(QStringLiteral("pending"), {}, m_readOnlyConfig);
    m_saveTimer.start();
    if (!m_saveMaxWaitTimer.isActive())
        m_saveMaxWaitTimer.start();
    return true;
}

QVariantMap RavelConfig::automationRights(QString const& spaceKey) const
{
    QVariantMap rights {
        { QStringLiteral("on"), m_state.automationEnabled },
        { QStringLiteral("space"), m_state.automationSpaceEnabled },
    };
    if (auto const policy = rawSpaceAutomationPolicy(spaceKey)) {
        rights.insert(QStringLiteral("own"), true);
        if (policy->trust)
            rights.insert(QStringLiteral("trust"), *policy->trust);
        if (policy->web)
            rights.insert(QStringLiteral("web"), *policy->web);
    }
    return rights;
}

void RavelConfig::setAutomationRights(QString const& spaceKey, QVariantMap const& rights)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return;
    bool const on = rights.value(QStringLiteral("on")).toBool();
    if (!on)
        setAutomationEnabled(false);
    setAutomationSpaceEnabled(rights.value(QStringLiteral("space"), true).toBool());

    QString const trust = rights.value(QStringLiteral("trust")).toString();
    QString const web = rights.value(QStringLiteral("web")).toString();
    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    auto const now = rawSpaceAutomationPolicy(cleanKey);
    if (isValidAutomationTrust(trust))
        setSpaceAutomationTrust(cleanKey, trust);
    else if (now && now->trust)
        commitSetting(section, QStringLiteral("trust"), ConfigTomlValue::remove(), [cleanKey](ConfigState& s) { s.automationSpaces[cleanKey].trust.reset(); });
    if (isValidWebMode(web))
        setSpaceWebMode(cleanKey, web);
    else if (now && now->web)
        commitSetting(section, QStringLiteral("web"), ConfigTomlValue::remove(), [cleanKey](ConfigState& s) { s.automationSpaces[cleanKey].web.reset(); });
    // No entry of its own before, and nothing else in it now: Ravel's defaults apply again.
    if (!rights.value(QStringLiteral("own")).toBool() && rawSpaceAutomationPolicy(cleanKey) == SpaceAutomationPolicy {})
        removeSpaceAutomationPolicy(cleanKey);

    // Only now the switch that lets a helper in.
    if (on)
        setAutomationEnabled(true);
}

bool RavelConfig::migrateSpaceAutomationPolicy(QString const& fromSpaceKey, QString const& toSpaceKey)
{
    bool fromOk = false;
    bool toOk = false;
    QString const cleanFrom = normalizeSpaceAutomationKey(fromSpaceKey, &fromOk);
    QString const cleanTo = normalizeSpaceAutomationKey(toSpaceKey, &toOk);
    if (!fromOk || !toOk || cleanFrom == cleanTo)
        return false;
    if (!m_state.automationSpaces.contains(cleanFrom) || m_state.automationSpaces.contains(cleanTo))
        return false;

    SpaceAutomationPolicy policy = m_state.automationSpaces.take(cleanFrom);
    // RAV-130: another Space can't keep logins of its own yet; it stays apart from the person's.
    if (policy.logins == QStringLiteral("own") && !isAutomationSpaceKey(cleanTo))
        policy.logins = QStringLiteral("sandboxed");
    m_state.automationSpaces.insert(cleanTo, policy);
    ++m_automationRevision;
    emit configChanged();

    QString const fromSec = QStringLiteral("automation.spaces.") + cleanFrom;
    QString const toSec = QStringLiteral("automation.spaces.") + cleanTo;
    auto& targetMap = m_persistenceEnabled ? m_pendingEdits : m_sessionOverrides;
    targetMap.insert({ fromSec, QStringLiteral("trust") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("allow_agent_auth") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("allowed_domains") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("logins") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("web") }, ConfigTomlValue::remove());
    if (policy.trust.has_value())
        targetMap.insert({ toSec, QStringLiteral("trust") }, ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(*policy.trust)));
    if (policy.allowAgentAuth)
        targetMap.insert({ toSec, QStringLiteral("allow_agent_auth") }, ConfigTomlValue::fromLiteral(QStringLiteral("true")));
    if (!policy.allowedDomains.isEmpty())
        targetMap.insert({ toSec, QStringLiteral("allowed_domains") }, ConfigTomlValue::fromStringArray(policy.allowedDomains));
    if (policy.logins.has_value())
        targetMap.insert({ toSec, QStringLiteral("logins") }, ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(*policy.logins)));
    if (policy.web.has_value())
        targetMap.insert({ toSec, QStringLiteral("web") }, ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(*policy.web)));

    m_savedResetTimer.stop();
    if (!m_persistenceEnabled) {
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return true;
    }
    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return true;
    }
    setSaveState(QStringLiteral("pending"), {}, m_readOnlyConfig);
    m_saveTimer.start();
    if (!m_saveMaxWaitTimer.isActive())
        m_saveMaxWaitTimer.start();
    return true;
}

QStringList RavelConfig::configuredAutomationSpaceKeys() const
{
    return m_state.automationSpaces.keys();
}

bool RavelConfig::resetKeyInState(ConfigState& s, QString const& section, QString const& key)
{
    if (section == QStringLiteral("chrome") && key == QStringLiteral("mode")) {
        s.chromeMode = QStringLiteral("sidebar");
        return true;
    }
    if (section == QStringLiteral("sidebar")) {
        if (key == QStringLiteral("side")) {
            s.sidebarSide = QStringLiteral("left");
            return true;
        }
        if (key == QStringLiteral("density")) {
            s.density = QStringLiteral("default");
            return true;
        }
        if (key == QStringLiteral("new_tab_position")) {
            s.newTabPosition = QStringLiteral("bottom");
            return true;
        }
        if (key == QStringLiteral("stack_popover_trigger")) {
            s.stackPopoverTrigger = QStringLiteral("click");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("window")) {
        if (key == QStringLiteral("glass")) {
            s.glassMode = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("controls")) {
            s.windowControls = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("inset")) {
            s.windowInset = 6;
            return true;
        }
        if (key == QStringLiteral("radius")) {
            s.windowRadius = 10;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("theme")) {
        if (key == QStringLiteral("mode")) {
            s.themeMode = QStringLiteral("system");
            s.themeModeExplicitInConfig = false;
            return true;
        }
        if (key == QStringLiteral("accent")) {
            s.themeAccent = QStringLiteral("system");
            s.themeAccentExplicitInConfig = false;
            return true;
        }
        if (key == QStringLiteral("glass_opacity")) {
            s.themeGlassOpacity.reset();
            return true;
        }
        if (key == QStringLiteral("glass_tint")) {
            s.themeGlassTint.clear();
            s.themeGlassTintExplicitInConfig = false;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("appearance")) {
        if (key == QStringLiteral("app_icon")) {
            s.appIcon = QStringLiteral("carbon");
            return true;
        }
        if (key == QStringLiteral("app_icon_desktop")) {
            s.appIconDesktop = true;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("search")) {
        if (key == QStringLiteral("engine")) {
            s.searchEngine = QStringLiteral("duckduckgo");
            return true;
        }
        if (key == QStringLiteral("custom_url")) {
            s.searchCustomUrl.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("tabs")) {
        if (key == QStringLiteral("essential_glow")) {
            s.essentialGlow = QStringLiteral("favicon");
            return true;
        }
        if (key == QStringLiteral("close_button_behavior")) {
            s.closeButtonBehavior = QStringLiteral("unload-then-close");
            return true;
        }
        if (key == QStringLiteral("show_close_on_active")) {
            s.showCloseOnActive = false;
            return true;
        }
        if (key == QStringLiteral("link_open_position")) {
            s.linkOpenPosition = QStringLiteral("below-active");
            return true;
        }
        if (key == QStringLiteral("inherit_folder")) {
            s.inheritFolder = true;
            return true;
        }
        if (key == QStringLiteral("hover_cards")) {
            s.tabHoverCards = true;
            return true;
        }
        if (key == QStringLiteral("new_tab_page")) {
            s.newTabPage = QStringLiteral("start-page");
            return true;
        }
        if (key == QStringLiteral("new_tab_url")) {
            s.newTabUrl.clear();
            return true;
        }
        if (key == QStringLiteral("start_page_layout")) {
            s.startPageLayout = QStringLiteral("full");
            return true;
        }
        if (key == QStringLiteral("start_page_shortcut_labels")) {
            s.startPageShortcutLabels = false;
            return true;
        }
        if (key == QStringLiteral("start_page_shortcuts")) {
            s.startPageShortcuts = QStringLiteral("essentials");
            return true;
        }
        if (key == QStringLiteral("archive_after")) {
            s.archiveAfter = QStringLiteral("12h");
            return true;
        }
        if (key == QStringLiteral("collapsed_group_shows")) {
            s.collapsedGroupShows = QStringLiteral("active");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("lifecycle")) {
        if (key == QStringLiteral("enabled")) {
            s.lifecycleEnabled = true;
            return true;
        }
        if (key == QStringLiteral("freeze_after")) {
            s.lifecycleFreezeAfter = QStringLiteral("2m");
            return true;
        }
        if (key == QStringLiteral("discard_after")) {
            s.lifecycleDiscardAfter = QStringLiteral("15m");
            s.lifecycleDiscardAfterExplicit = false;
            return true;
        }
        if (key == QStringLiteral("psi_discard")) {
            s.lifecyclePsiDiscard = true;
            return true;
        }
        if (key == QStringLiteral("psi_level")) {
            s.lifecyclePsiLevel = QStringLiteral("some");
            return true;
        }
        if (key == QStringLiteral("psi_stall_ms")) {
            s.lifecyclePsiStallMs = 100;
            return true;
        }
        if (key == QStringLiteral("exempt_pinned")) {
            s.lifecycleExemptPinned = true;
            s.lifecycleExemptPinnedExplicit = false;
            return true;
        }
        if (key == QStringLiteral("notifications_doze")) {
            s.lifecycleNotificationsDoze = true;
            return true;
        }
        if (key == QStringLiteral("memory_budget")) {
            s.lifecycleMemoryBudget = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("exempt_audio")) {
            s.lifecycleExemptAudio = true;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("lifecycle.essentials") || section == QStringLiteral("lifecycle.pinned")
        || section == QStringLiteral("lifecycle.today")) {
        QString* sleepField = &s.lifecycleTodaySleep;
        QString* unloadField = &s.lifecycleTodayUnloadAfter;
        if (section == QStringLiteral("lifecycle.essentials")) {
            sleepField = &s.lifecycleEssentialsSleep;
            unloadField = &s.lifecycleEssentialsUnloadAfter;
        } else if (section == QStringLiteral("lifecycle.pinned")) {
            sleepField = &s.lifecyclePinnedSleep;
            unloadField = &s.lifecyclePinnedUnloadAfter;
        }
        if (key == QStringLiteral("sleep")) {
            sleepField->clear();
            return true;
        }
        if (key == QStringLiteral("unload_after")) {
            unloadField->clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("palette")) {
        if (key == QStringLiteral("enabled")) {
            s.paletteEnabled = true;
            return true;
        }
        if (key == QStringLiteral("provider")) {
            s.paletteProvider = QStringLiteral("builtin");
            return true;
        }
        if (key == QStringLiteral("disable_builtin_when_external")) {
            s.paletteDisableBuiltinWhenExternal = true;
            return true;
        }
        if (key == QStringLiteral("shortcut")) {
            s.paletteShortcut = QStringLiteral("Ctrl+K");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("actions")) {
        if (key == QStringLiteral("enabled")) {
            s.actionsEnabled = true;
            return true;
        }
        if (key == QStringLiteral("disabled")) {
            s.actionsDisabled.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("credentials")) {
        if (key == QStringLiteral("enabled")) {
            s.credentialsEnabled = true;
            return true;
        }
        if (key == QStringLiteral("provider")) {
            s.credentialsProvider = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("inline_popup")) {
            s.credentialsInlinePopup = true;
            return true;
        }
        if (key == QStringLiteral("fill_totp")) {
            s.credentialsFillTotp = true;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("motion") && key == QStringLiteral("mode")) {
        s.motionMode = QStringLiteral("system");
        return true;
    }
    if (section == QStringLiteral("motion") && key == QStringLiteral("bounce")) {
        s.motionBounce = QStringLiteral("subtle");
        return true;
    }
    if (section == QStringLiteral("scrolling") && key == QStringLiteral("smooth")) {
        s.scrollingSmooth = true;
        return true;
    }
    if (section == QStringLiteral("media")) {
        if (key == QStringLiteral("auto_pip")) {
            s.mediaAutoPip = true;
            return true;
        }
        if (key == QStringLiteral("mini_player")) {
            s.mediaMiniPlayer = true;
            return true;
        }
        if (key == QStringLiteral("mpris")) {
            s.mediaMpris = true;
            return true;
        }
        if (key == QStringLiteral("hide_when_watching")) {
            s.mediaHideWhenWatching = true;
            return true;
        }
        if (key == QStringLiteral("playing_elsewhere")) {
            s.mediaPlayingElsewhere = QStringLiteral("follow");
            return true;
        }
        if (key == QStringLiteral("paused_elsewhere")) {
            s.mediaPausedElsewhere = QStringLiteral("stay");
            return true;
        }
        if (key == QStringLiteral("left_paused")) {
            s.mediaLeftPaused = QStringLiteral("show");
            return true;
        }
        if (key == QStringLiteral("keep_paused")) {
            s.mediaKeepPaused = QStringLiteral("dismissed");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("peek")) {
        if (key == QStringLiteral("enabled")) {
            s.peekEnabled = true;
            return true;
        }
        if (key == QStringLiteral("open_external_links_in_peek")) {
            s.peekOpenExternalLinks = true;
            return true;
        }
        if (key == QStringLiteral("new_tab_links")) {
            s.peekNewTabLinks = true;
            return true;
        }
        if (key == QStringLiteral("pinned_links")) {
            s.peekPinnedLinks = QStringLiteral("peek");
            return true;
        }
        if (key == QStringLiteral("tab_links")) {
            s.peekTabLinks = QStringLiteral("normal");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("fallback")) {
        if (key == QStringLiteral("browser")) {
            s.fallbackBrowser = QStringLiteral("auto");
            return true;
        }
        if (key == QStringLiteral("auto_redirect")) {
            s.fallbackAutoRedirect = true;
            return true;
        }
        if (key == QStringLiteral("domains")) {
            s.fallbackDomains.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("boosts")) {
        if (key == QStringLiteral("enabled")) {
            s.boostsEnabled = true;
            return true;
        }
        if (key == QStringLiteral("allow_js")) {
            s.boostsAllowJs = false;
            return true;
        }
        if (key == QStringLiteral("disabled_domains")) {
            s.boostsDisabledDomains.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("vim")) {
        if (key == QStringLiteral("enabled")) {
            s.vimEnabled = true;
            return true;
        }
        if (key == QStringLiteral("hint_chars")) {
            s.vimHintChars = QStringLiteral("asdfghjkl");
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("reader")) {
        if (key == QStringLiteral("theme")) {
            s.readerTheme = QStringLiteral("match");
            return true;
        }
        if (key == QStringLiteral("font")) {
            s.readerFont = QStringLiteral("serif");
            return true;
        }
        if (key == QStringLiteral("font_size")) {
            s.readerFontSize = 18;
            return true;
        }
        if (key == QStringLiteral("max_width")) {
            s.readerMaxWidth = 680;
            return true;
        }
        if (key == QStringLiteral("line_height")) {
            s.readerLineHeight = 1.65;
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("privacy")) {
        if (key == QStringLiteral("block_ads_and_trackers")) {
            s.privacyBlockAdsAndTrackers = true;
            return true;
        }
        if (key == QStringLiteral("hide_cookie_popups")) {
            s.privacyHideCookiePopups = true;
            return true;
        }
        if (key == QStringLiteral("update_lists_daily")) {
            s.privacyUpdateListsDaily = false;
            return true;
        }
        if (key == QStringLiteral("allowed_sites")) {
            s.privacyAllowedSites.clear();
            return true;
        }
        return false;
    }
    if (section == QStringLiteral("automation")) {
        if (key == QStringLiteral("enabled")) {
            s.automationEnabled = false;
            return true;
        }
        if (key == QStringLiteral("automation_space_enabled")) {
            s.automationSpaceEnabled = true;
            return true;
        }
        if (key == QStringLiteral("default_trust")) {
            s.automationDefaultTrust = QStringLiteral("off");
            return true;
        }
        if (key == QStringLiteral("allow_agent_auth")) {
            s.automationAllowAgentAuth = false;
            return true;
        }
        if (key == QStringLiteral("upload_folders")) {
            s.automationUploadFolders = defaultAutomationUploadFolders();
            return true;
        }
        return false;
    }
    if (section.startsWith(QStringLiteral("automation.spaces."))) {
        QString const spaceKey = section.mid(QStringLiteral("automation.spaces.").size());
        if (!s.automationSpaces.contains(spaceKey))
            return false;
        if (key == QStringLiteral("trust")) {
            s.automationSpaces[spaceKey].trust.reset();
            return true;
        }
        if (key == QStringLiteral("allow_agent_auth")) {
            s.automationSpaces[spaceKey].allowAgentAuth = false;
            return true;
        }
        if (key == QStringLiteral("allowed_domains")) {
            s.automationSpaces[spaceKey].allowedDomains.clear();
            return true;
        }
        if (key == QStringLiteral("logins")) {
            s.automationSpaces[spaceKey].logins.reset();
            return true;
        }
        if (key == QStringLiteral("web")) {
            s.automationSpaces[spaceKey].web.reset();
            return true;
        }
        return false;
    }
    return false;
}

void RavelConfig::resetKey(QString const& section, QString const& key)
{
    ConfigState probe = m_state;
    if (!resetKeyInState(probe, section, key))
        return;

    commitSetting(section, key, ConfigTomlValue::remove(), [section, key](ConfigState& s) {
        resetKeyInState(s, section, key);
    });
}

void RavelConfig::resetCategory(QString const& category)
{
    QVector<ConfigEditKey> keys;
    if (category == QStringLiteral("appearance")) {
        keys = {
            { QStringLiteral("theme"), QStringLiteral("mode") },
            { QStringLiteral("theme"), QStringLiteral("accent") },
            { QStringLiteral("theme"), QStringLiteral("glass_opacity") },
            { QStringLiteral("theme"), QStringLiteral("glass_tint") },
            { QStringLiteral("window"), QStringLiteral("glass") },
            { QStringLiteral("window"), QStringLiteral("controls") },
            { QStringLiteral("window"), QStringLiteral("inset") },
            { QStringLiteral("window"), QStringLiteral("radius") },
            { QStringLiteral("chrome"), QStringLiteral("mode") },
            { QStringLiteral("sidebar"), QStringLiteral("side") },
            { QStringLiteral("sidebar"), QStringLiteral("density") },
            { QStringLiteral("motion"), QStringLiteral("mode") },
            { QStringLiteral("motion"), QStringLiteral("bounce") },
            { QStringLiteral("appearance"), QStringLiteral("app_icon") },
            { QStringLiteral("appearance"), QStringLiteral("app_icon_desktop") },
        };
    } else if (category == QStringLiteral("tabs")) {
        keys = {
            { QStringLiteral("search"), QStringLiteral("engine") },
            { QStringLiteral("search"), QStringLiteral("custom_url") },
            { QStringLiteral("tabs"), QStringLiteral("essential_glow") },
            { QStringLiteral("tabs"), QStringLiteral("close_button_behavior") },
            { QStringLiteral("tabs"), QStringLiteral("show_close_on_active") },
            { QStringLiteral("tabs"), QStringLiteral("link_open_position") },
            { QStringLiteral("tabs"), QStringLiteral("inherit_folder") },
            { QStringLiteral("tabs"), QStringLiteral("hover_cards") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_page") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_url") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_layout") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcut_labels") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcuts") },
            { QStringLiteral("sidebar"), QStringLiteral("new_tab_position") },
            { QStringLiteral("tabs"), QStringLiteral("archive_after") },
            { QStringLiteral("sidebar"), QStringLiteral("stack_popover_trigger") },
            { QStringLiteral("tabs"), QStringLiteral("collapsed_group_shows") },
            { QStringLiteral("lifecycle"), QStringLiteral("enabled") },
            { QStringLiteral("lifecycle"), QStringLiteral("freeze_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("discard_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_discard") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_level") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_stall_ms") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_pinned") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_audio") },
            { QStringLiteral("lifecycle"), QStringLiteral("memory_budget") },
        };
    } else if (category == QStringLiteral("search")) {
        keys = {
            { QStringLiteral("search"), QStringLiteral("engine") },
            { QStringLiteral("search"), QStringLiteral("custom_url") },
        };
    } else if (category == QStringLiteral("lifecycle")) {
        keys = {
            { QStringLiteral("lifecycle"), QStringLiteral("enabled") },
            { QStringLiteral("lifecycle"), QStringLiteral("freeze_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("discard_after") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_discard") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_level") },
            { QStringLiteral("lifecycle"), QStringLiteral("psi_stall_ms") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_pinned") },
            { QStringLiteral("lifecycle"), QStringLiteral("exempt_audio") },
            { QStringLiteral("lifecycle"), QStringLiteral("notifications_doze") },
            { QStringLiteral("lifecycle"), QStringLiteral("memory_budget") },
            { QStringLiteral("lifecycle.essentials"), QStringLiteral("sleep") },
            { QStringLiteral("lifecycle.essentials"), QStringLiteral("unload_after") },
            { QStringLiteral("lifecycle.pinned"), QStringLiteral("sleep") },
            { QStringLiteral("lifecycle.pinned"), QStringLiteral("unload_after") },
            { QStringLiteral("lifecycle.today"), QStringLiteral("sleep") },
            { QStringLiteral("lifecycle.today"), QStringLiteral("unload_after") },
        };
    } else if (category == QStringLiteral("media")) {
        keys = {
            { QStringLiteral("media"), QStringLiteral("auto_pip") },
            { QStringLiteral("media"), QStringLiteral("mini_player") },
            { QStringLiteral("media"), QStringLiteral("mpris") },
            { QStringLiteral("media"), QStringLiteral("hide_when_watching") },
            { QStringLiteral("media"), QStringLiteral("playing_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("paused_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("left_paused") },
            { QStringLiteral("media"), QStringLiteral("keep_paused") },
            { QStringLiteral("peek"), QStringLiteral("enabled") },
            { QStringLiteral("peek"), QStringLiteral("open_external_links_in_peek") },
            { QStringLiteral("peek"), QStringLiteral("new_tab_links") },
            { QStringLiteral("peek"), QStringLiteral("pinned_links") },
            { QStringLiteral("peek"), QStringLiteral("tab_links") },
        };
    } else if (category == QStringLiteral("fallback")) {
        keys = {
            { QStringLiteral("fallback"), QStringLiteral("browser") },
            { QStringLiteral("fallback"), QStringLiteral("auto_redirect") },
            { QStringLiteral("fallback"), QStringLiteral("domains") },
        };
    } else if (category == QStringLiteral("palette") || category == QStringLiteral("shortcuts")) {
        keys = {
            { QStringLiteral("palette"), QStringLiteral("enabled") },
            { QStringLiteral("palette"), QStringLiteral("provider") },
            { QStringLiteral("palette"), QStringLiteral("disable_builtin_when_external") },
            { QStringLiteral("palette"), QStringLiteral("shortcut") },
            { QStringLiteral("actions"), QStringLiteral("enabled") },
            { QStringLiteral("actions"), QStringLiteral("disabled") },
            { QStringLiteral("vim"), QStringLiteral("enabled") },
            { QStringLiteral("vim"), QStringLiteral("hint_chars") },
        };
    } else if (category == QStringLiteral("page:general")) {
        // RAV-51 General page: Search, Scrolling, Command Palette and Mini Ravel cards.
        keys = {
            { QStringLiteral("search"), QStringLiteral("engine") },
            { QStringLiteral("search"), QStringLiteral("custom_url") },
            { QStringLiteral("scrolling"), QStringLiteral("smooth") },
            { QStringLiteral("palette"), QStringLiteral("enabled") },
            { QStringLiteral("palette"), QStringLiteral("provider") },
            { QStringLiteral("palette"), QStringLiteral("disable_builtin_when_external") },
            { QStringLiteral("peek"), QStringLiteral("enabled") },
            { QStringLiteral("peek"), QStringLiteral("open_external_links_in_peek") },
            { QStringLiteral("peek"), QStringLiteral("new_tab_links") },
            { QStringLiteral("peek"), QStringLiteral("pinned_links") },
            { QStringLiteral("peek"), QStringLiteral("tab_links") },
        };
    } else if (category == QStringLiteral("scrolling")) {
        keys = {
            { QStringLiteral("scrolling"), QStringLiteral("smooth") },
        };
    } else if (category == QStringLiteral("page:tabs")) {
        keys = {
            { QStringLiteral("tabs"), QStringLiteral("essential_glow") },
            { QStringLiteral("tabs"), QStringLiteral("close_button_behavior") },
            { QStringLiteral("tabs"), QStringLiteral("show_close_on_active") },
            { QStringLiteral("tabs"), QStringLiteral("link_open_position") },
            { QStringLiteral("tabs"), QStringLiteral("inherit_folder") },
            { QStringLiteral("tabs"), QStringLiteral("hover_cards") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_page") },
            { QStringLiteral("tabs"), QStringLiteral("new_tab_url") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_layout") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcut_labels") },
            { QStringLiteral("tabs"), QStringLiteral("start_page_shortcuts") },
            { QStringLiteral("sidebar"), QStringLiteral("new_tab_position") },
            { QStringLiteral("tabs"), QStringLiteral("archive_after") },
            { QStringLiteral("sidebar"), QStringLiteral("stack_popover_trigger") },
            { QStringLiteral("tabs"), QStringLiteral("collapsed_group_shows") },
        };
    } else if (category == QStringLiteral("page:media")) {
        keys = {
            { QStringLiteral("media"), QStringLiteral("auto_pip") },
            { QStringLiteral("media"), QStringLiteral("mini_player") },
            { QStringLiteral("media"), QStringLiteral("mpris") },
            { QStringLiteral("media"), QStringLiteral("hide_when_watching") },
            { QStringLiteral("media"), QStringLiteral("playing_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("paused_elsewhere") },
            { QStringLiteral("media"), QStringLiteral("left_paused") },
            { QStringLiteral("media"), QStringLiteral("keep_paused") },
        };
    } else if (category == QStringLiteral("page:shortcuts")) {
        keys = {
            { QStringLiteral("palette"), QStringLiteral("shortcut") },
            { QStringLiteral("actions"), QStringLiteral("enabled") },
            { QStringLiteral("actions"), QStringLiteral("disabled") },
            { QStringLiteral("vim"), QStringLiteral("enabled") },
            { QStringLiteral("vim"), QStringLiteral("hint_chars") },
        };
    } else if (category == QStringLiteral("boosts")) {
        keys = {
            { QStringLiteral("boosts"), QStringLiteral("enabled") },
            { QStringLiteral("boosts"), QStringLiteral("allow_js") },
            { QStringLiteral("boosts"), QStringLiteral("disabled_domains") },
        };
    } else if (category == QStringLiteral("vim")) {
        keys = {
            { QStringLiteral("vim"), QStringLiteral("enabled") },
            { QStringLiteral("vim"), QStringLiteral("hint_chars") },
        };
    } else if (category == QStringLiteral("reader")) {
        keys = {
            { QStringLiteral("reader"), QStringLiteral("theme") },
            { QStringLiteral("reader"), QStringLiteral("font") },
            { QStringLiteral("reader"), QStringLiteral("font_size") },
            { QStringLiteral("reader"), QStringLiteral("max_width") },
            { QStringLiteral("reader"), QStringLiteral("line_height") },
        };
    } else if (category == QStringLiteral("actions")) {
        keys = {
            { QStringLiteral("actions"), QStringLiteral("enabled") },
            { QStringLiteral("actions"), QStringLiteral("disabled") },
        };
    } else if (category == QStringLiteral("passwords") || category == QStringLiteral("credentials")) {
        keys = {
            { QStringLiteral("credentials"), QStringLiteral("enabled") },
            { QStringLiteral("credentials"), QStringLiteral("provider") },
            { QStringLiteral("credentials"), QStringLiteral("inline_popup") },
            { QStringLiteral("credentials"), QStringLiteral("fill_totp") },
        };
    } else if (category == QStringLiteral("privacy") || category == QStringLiteral("page:privacy")) {
        keys = {
            { QStringLiteral("privacy"), QStringLiteral("block_ads_and_trackers") },
            { QStringLiteral("privacy"), QStringLiteral("hide_cookie_popups") },
            { QStringLiteral("privacy"), QStringLiteral("update_lists_daily") },
            { QStringLiteral("privacy"), QStringLiteral("allowed_sites") },
        };
    } else if (category == QStringLiteral("automation")) {
        keys = {
            { QStringLiteral("automation"), QStringLiteral("enabled") },
            { QStringLiteral("automation"), QStringLiteral("automation_space_enabled") },
            { QStringLiteral("automation"), QStringLiteral("default_trust") },
            { QStringLiteral("automation"), QStringLiteral("allow_agent_auth") },
            { QStringLiteral("automation"), QStringLiteral("upload_folders") },
        };
        for (QString const& spaceKey : m_state.automationSpaces.keys()) {
            QString const sec = QStringLiteral("automation.spaces.") + spaceKey;
            keys.append({ sec, QStringLiteral("trust") });
            keys.append({ sec, QStringLiteral("allow_agent_auth") });
            keys.append({ sec, QStringLiteral("allowed_domains") });
            keys.append({ sec, QStringLiteral("logins") });
            keys.append({ sec, QStringLiteral("web") });
        }
    } else {
        return;
    }

    bool const prevDark = m_state.darkMode;
    for (auto const& pair : keys)
        resetKeyInState(m_state, pair.first, pair.second);
    if (category == QStringLiteral("automation"))
        m_state.automationSpaces.clear();
    recomputeDerivedState(m_state);
    ++m_automationRevision;

    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();

    m_savedResetTimer.stop();
    for (auto const& pair : keys) {
        if (!m_persistenceEnabled)
            m_sessionOverrides.insert(pair, ConfigTomlValue::remove());
        else
            m_pendingEdits.insert(pair, ConfigTomlValue::remove());
    }

    if (!m_persistenceEnabled) {
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }
    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }

    setSaveState(QStringLiteral("pending"), {}, m_readOnlyConfig);
    m_saveTimer.start();
    if (!m_saveMaxWaitTimer.isActive())
        m_saveMaxWaitTimer.start();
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
                    if (!parse_quoted_toml_string(rawValue, v) || v.trimmed().isEmpty() || TomlLite::hasAsciiControlChars(v))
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
                    if (!parse_quoted_toml_string(rawValue, v))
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
                    if (ok && !argv.isEmpty() && argv.first().trimmed().isEmpty())
                        ok = false;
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
                QFileInfo const incInfo(includePath);
                QString const canonical = incInfo.exists() ? incInfo.canonicalFilePath() : incInfo.absoluteFilePath();
                if (!collectedIncludePaths.contains(includePath))
                    collectedIncludePaths.append(includePath);
                if (!canonical.isEmpty() && visitedCanonicalPaths.contains(canonical))
                    return;
                if (!canonical.isEmpty())
                    visitedCanonicalPaths.insert(canonical);
                ReadFileResult const incRead = readRegularFileUtf8(includePath, kMaxThemeFileBytes);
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
                auto parse_color = [&](QColor& dest, bool& flag, std::optional<QColor>* themeRecord = nullptr) {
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
                    if (themeRecord)
                        *themeRecord = c;
                };
                if (key == QStringLiteral("glass") || key == QStringLiteral("glass_tint")) {
                    parse_color(target.glassColor, target.hasCustomGlassColor, &target.themeFileGlassColor);
                } else if (key == QStringLiteral("glass_opacity")) {
                    double op = 0.0;
                    if (!parse_toml_double(rawValue, op) || op < 0.0 || op > 1.0) {
                        fail(QStringLiteral("theme glass_opacity must be between 0.0 and 1.0"));
                    } else {
                        target.glassOpacity = op;
                        target.hasCustomGlassOpacity = true;
                        target.themeFileGlassOpacity = op;
                    }
                } else if (key == QStringLiteral("elevated")) {
                    parse_color(target.elevatedColor, target.hasCustomElevatedColor);
                } else if (key == QStringLiteral("popover")) {
                    parse_color(target.popoverColor, target.hasCustomPopoverColor);
                } else if (key == QStringLiteral("accent")) {
                    parse_color(target.accent, target.hasCustomAccent, &target.themeFileAccent);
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
    // RAV-53 Q1: "system" follows the desktop; unknown desktop state means Full.
    if (target.motionMode == QStringLiteral("system"))
        target.effectiveMotionMode = m_osAnimationsEnabled.value_or(true) ? QStringLiteral("full") : QStringLiteral("reduced");
    else
        target.effectiveMotionMode = target.motionMode;

    target.effectiveSmoothScrolling = effective_smooth_scrolling(target.scrollingSmooth, target.effectiveMotionMode);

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
    } else if (target.themeFileGlassColor.has_value()) {
        target.glassColor = *target.themeFileGlassColor;
    } else {
        target.glassColor = target.darkMode ? QColor(QStringLiteral("#1E1D22")) : QColor(QStringLiteral("#F3F2F5"));
    }

    // Glass opacity precedence: [theme] glass_opacity > theme.toml [colors] glass_opacity > default.
    if (target.themeGlassOpacity.has_value())
        target.glassOpacity = std::clamp(*target.themeGlassOpacity, 0.0, 1.0);
    else if (target.themeFileGlassOpacity.has_value())
        target.glassOpacity = std::clamp(*target.themeFileGlassOpacity, 0.0, 1.0);
    else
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
    } else if (target.themeFileAccent.has_value()) {
        target.accent = *target.themeFileAccent;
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

    target.tilingDesktop = tiling;
    target.glassAvailable = GlassBridge::resolveGlassAvailable(target.glassMode, blurSupported, offscreen);
    target.effectiveWindowControls = GlassBridge::resolveWindowControls(target.windowControls, tiling);

    if (target.paletteProvider == QStringLiteral("auto")) {
        target.effectivePaletteProvider = !m_topDetectedPaletteLauncher.isEmpty()
            ? m_topDetectedPaletteLauncher
            : QStringLiteral("builtin");
    } else {
        target.effectivePaletteProvider = target.paletteProvider;
    }
    target.builtinPaletteActive = (target.effectivePaletteProvider == QStringLiteral("builtin"))
        || (target.effectivePaletteProvider != QStringLiteral("none") && !target.paletteDisableBuiltinWhenExternal);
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
