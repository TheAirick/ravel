#include "config/BuildInfo.h"
#include "config/HostEnvironment.h"
#include "config/ProblemReport.h"
#include "engine/CrashLogStore.h"
#include "RavelBuildStamp.h"

#include <QDate>
#include <QFile>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSGRendererInterface>
#include <QStringList>
#include <QStringView>
#include <QSysInfo>
#include <QTimeZone>
#include <QUrl>
#include <QtGlobal>

#ifndef RAVEL_SHELL_VERSION
#    define RAVEL_SHELL_VERSION "0.0.0"
#endif
#ifndef RAVEL_CHANNEL
#    define RAVEL_CHANNEL "Development"
#endif
#ifndef RAVEL_LADYBIRD_REV
#    define RAVEL_LADYBIRD_REV ""
#endif
#ifndef RAVEL_LADYBIRD_DATE
#    define RAVEL_LADYBIRD_DATE ""
#endif
#ifndef RAVEL_BUILT_WITH
#    define RAVEL_BUILT_WITH "CMake"
#endif
#ifndef RAVEL_BUILD_VERSION
#    define RAVEL_BUILD_VERSION ""
#endif
#ifndef RAVEL_BUILD_TIMESTAMP
#    define RAVEL_BUILD_TIMESTAMP ""
#endif
#ifndef RAVEL_BUILD_REV
#    define RAVEL_BUILD_REV ""
#endif

namespace Ravel {

namespace {

// 1980-01-02T00:00:00Z: rejects 0, 1970, and Nix synthetic SOURCE_DATE_EPOCH (1980-01-01, 315532800/315532801)
// in every timezone.
constexpr qint64 kMinValidBuildEpoch = 315619200LL;

bool is_date_separator(QChar c)
{
    return c == QLatin1Char(',') || c == QChar(0x060C) || c == QChar(0x3001) || c == QChar(0xFF0C);
}

struct RuntimeBuildStamp {
    bool hasVersion { false };
    QString rawVersion;
    bool hasTimestamp { false };
    QString rawTimestamp;
    bool hasRev { false };
    QString rawRev;
};

bool is_valid_semver_uint(QStringView part)
{
    if (part.isEmpty())
        return false;
    if (part.size() > 1 && part[0] == QLatin1Char('0'))
        return false;
    for (QChar ch : part) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return false;
    }
    return true;
}

bool is_valid_dot_ident(QStringView text)
{
    if (text.isEmpty())
        return false;
    qsizetype start = 0;
    while (true) {
        qsizetype const dot = text.indexOf(QLatin1Char('.'), start);
        QStringView const seg = dot < 0 ? text.mid(start) : text.mid(start, dot - start);
        if (seg.isEmpty())
            return false;
        for (QChar ch : seg) {
            ushort const u = ch.unicode();
            bool const ok = (u >= '0' && u <= '9')
                || (u >= 'a' && u <= 'z')
                || (u >= 'A' && u <= 'Z')
                || u == '-';
            if (!ok)
                return false;
        }
        if (dot < 0)
            break;
        start = dot + 1;
    }
    return true;
}

RuntimeBuildStamp& runtime_stamp()
{
    static RuntimeBuildStamp stamp;
    return stamp;
}

// Qt 6 QLocale::FormatType provides Long/Short/Narrow (no MediumFormat); derive a medium date pattern
// from the locale's LongFormat by omitting weekday tokens and shortening MMMM -> MMM.
QString medium_date_format_pattern(QLocale const& locale)
{
    QString const pattern = locale.dateFormat(QLocale::LongFormat);
    QString out;
    out.reserve(pattern.size());

    qsizetype i = 0;
    qsizetype const n = pattern.size();
    while (i < n) {
        if (pattern[i] == QLatin1Char('\'')) {
            out += pattern[i++];
            while (i < n) {
                QChar const ch = pattern[i++];
                out += ch;
                if (ch == QLatin1Char('\''))
                    break;
            }
            continue;
        }
        if (pattern[i] == QLatin1Char('d')) {
            qsizetype j = i;
            while (j < n && pattern[j] == QLatin1Char('d'))
                ++j;
            qsizetype const count = j - i;
            if (count >= 3) {
                if ((out.endsWith(QLatin1Char('(')) || out.endsWith(QChar(0xFF08)))
                    && j < n && (pattern[j] == QLatin1Char(')') || pattern[j] == QChar(0xFF09))) {
                    out.chop(1);
                    ++j;
                    while (!out.isEmpty() && out.back().isSpace())
                        out.chop(1);
                } else if (out.trimmed().isEmpty()) {
                    out.clear();
                    while (j < n && (pattern[j].isSpace() || is_date_separator(pattern[j])))
                        ++j;
                    // Thai LongFormat uses "ddddที่ d MMMM yyyy"; drop the weekday connector "ที่" too.
                    static QString const kThaiConnector = QStringLiteral("\u0E17\u0E35\u0E48");
                    if (QStringView(pattern).mid(j).startsWith(kThaiConnector)) {
                        j += kThaiConnector.size();
                        while (j < n && pattern[j].isSpace())
                            ++j;
                    }
                } else {
                    while (!out.isEmpty() && (out.back().isSpace() || is_date_separator(out.back())))
                        out.chop(1);
                }
            } else {
                out += pattern.mid(i, count);
            }
            i = j;
            continue;
        }
        if (pattern[i] == QLatin1Char('M')) {
            qsizetype j = i;
            while (j < n && pattern[j] == QLatin1Char('M'))
                ++j;
            qsizetype const count = j - i;
            if (count == 4)
                out += QStringLiteral("MMM");
            else
                out += pattern.mid(i, count);
            i = j;
            continue;
        }
        out += pattern[i++];
    }

    QString trimmed = out.trimmed();
    while (trimmed.startsWith(QLatin1Char(',')))
        trimmed = trimmed.mid(1).trimmed();
    while (trimmed.endsWith(QLatin1Char(','))) {
        trimmed.chop(1);
        trimmed = trimmed.trimmed();
    }
    return trimmed;
}

QString graphics_api_name()
{
    switch (QQuickWindow::graphicsApi()) {
    case QSGRendererInterface::OpenGL:
        return QStringLiteral("OpenGL");
    case QSGRendererInterface::Vulkan:
        return QStringLiteral("Vulkan");
    case QSGRendererInterface::Software:
        return QStringLiteral("Software");
    case QSGRendererInterface::Null:
        return QStringLiteral("Null");
    default:
        return QStringLiteral("Other");
    }
}

} // namespace

BuildInfo::BuildInfo(bool, QObject* parent)
    : QObject(parent)
{
}

BuildInfo* BuildInfo::instance()
{
    static BuildInfo* s_instance = new BuildInfo(false, nullptr);
    return s_instance;
}

BuildInfo* BuildInfo::create(QQmlEngine*, QJSEngine*)
{
    BuildInfo* info = instance();
    QQmlEngine::setObjectOwnership(info, QQmlEngine::CppOwnership);
    return info;
}

QString BuildInfo::version()
{
    RuntimeBuildStamp const& stamp = runtime_stamp();
    QString const raw = stamp.hasVersion ? stamp.rawVersion : QStringLiteral(RAVEL_BUILD_VERSION);
    QString const clean = sanitizeBuildVersion(raw);
    return clean.isEmpty() ? QStringLiteral(RAVEL_SHELL_VERSION) : clean;
}

QString BuildInfo::channel()
{
    QString const c = QStringLiteral(RAVEL_CHANNEL).trimmed();
    return c.isEmpty() ? QStringLiteral("Development") : c;
}

qint64 BuildInfo::parseBuildTimestamp(QString const& raw)
{
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return 0;
    bool ok = false;
    qint64 const value = trimmed.toLongLong(&ok, 10);
    if (!ok || value <= kMinValidBuildEpoch)
        return 0;
    return value;
}

QString BuildInfo::formatBuildDate(qint64 epochSeconds, QLocale const& locale)
{
    if (epochSeconds <= kMinValidBuildEpoch)
        return {};
    QDate const date = QDateTime::fromSecsSinceEpoch(epochSeconds, QTimeZone::utc()).date();
    if (!date.isValid())
        return {};
    QString const pattern = medium_date_format_pattern(locale);
    QString formatted = pattern.isEmpty() ? QString() : locale.toString(date, pattern).trimmed();
    if (formatted.isEmpty())
        formatted = locale.toString(date, QLocale::ShortFormat).trimmed();
    return formatted;
}

QString BuildInfo::formatDisplayVersion(QString const& version)
{
    QString const trimmed = version.trimmed();
    static QString const kDevSuffix = QStringLiteral("+dev");
    if (trimmed.size() > kDevSuffix.size() && trimmed.endsWith(kDevSuffix))
        return tr("%1 (test build)").arg(trimmed.chopped(kDevSuffix.size()));
    return trimmed;
}

QString BuildInfo::formatVersionLine(QString const& version, qint64 epochSeconds, QLocale const& locale)
{
    QString const shownVersion = formatDisplayVersion(version);
    QString const dateText = formatBuildDate(epochSeconds, locale);
    if (dateText.isEmpty())
        return tr("Version %1").arg(shownVersion);
    return tr("Version %1 · built %2").arg(shownVersion, dateText);
}

QString BuildInfo::formatVersionInfoHeader(
    QString const& version,
    QString const& channel,
    qint64 epochSeconds,
    QString const& buildRev)
{
    QString const cleanChannel = channel.trimmed().isEmpty() ? QStringLiteral("Development") : channel.trimmed();
    QStringList meta { cleanChannel };
    QString const rev = sanitizeBuildRev(buildRev);
    if (!rev.isEmpty())
        meta << rev;
    if (epochSeconds > kMinValidBuildEpoch) {
        QDate const date = QDateTime::fromSecsSinceEpoch(epochSeconds, QTimeZone::utc()).date();
        if (date.isValid())
            meta << date.toString(Qt::ISODate);
    }
    return QStringLiteral("Ravel %1 (%2)").arg(version, meta.join(QStringLiteral(" · ")));
}

QString BuildInfo::formatCliVersion(QString const& version, qint64 epochSeconds, QString const& buildRev)
{
    QStringList meta;
    QString const rev = sanitizeBuildRev(buildRev);
    if (!rev.isEmpty())
        meta << rev;
    if (epochSeconds > kMinValidBuildEpoch) {
        QDate const date = QDateTime::fromSecsSinceEpoch(epochSeconds, QTimeZone::utc()).date();
        if (date.isValid())
            meta << date.toString(Qt::ISODate);
    }
    if (meta.isEmpty())
        return version;
    return QStringLiteral("%1 (%2)").arg(version, meta.join(QStringLiteral(", ")));
}

QString BuildInfo::sanitizeBuildVersion(QString const& raw)
{
    QString const s = raw.trimmed();
    if (s.isEmpty() || s.size() > 64)
        return {};

    QStringView coreAndPre = s;
    qsizetype const plusIdx = s.indexOf(QLatin1Char('+'));
    if (plusIdx >= 0) {
        QStringView const buildMeta = QStringView(s).mid(plusIdx + 1);
        if (buildMeta.contains(QLatin1Char('+')) || !is_valid_dot_ident(buildMeta))
            return {};
        coreAndPre = QStringView(s).left(plusIdx);
    }

    QStringView core = coreAndPre;
    qsizetype const dashIdx = coreAndPre.indexOf(QLatin1Char('-'));
    if (dashIdx >= 0) {
        QStringView const pre = coreAndPre.mid(dashIdx + 1);
        if (!is_valid_dot_ident(pre))
            return {};
        core = coreAndPre.left(dashIdx);
    }

    qsizetype const dot1 = core.indexOf(QLatin1Char('.'));
    if (dot1 < 0)
        return {};
    qsizetype const dot2 = core.indexOf(QLatin1Char('.'), dot1 + 1);
    if (dot2 < 0 || core.indexOf(QLatin1Char('.'), dot2 + 1) >= 0)
        return {};
    if (!is_valid_semver_uint(core.left(dot1))
        || !is_valid_semver_uint(core.mid(dot1 + 1, dot2 - dot1 - 1))
        || !is_valid_semver_uint(core.mid(dot2 + 1))) {
        return {};
    }
    return s;
}

QString BuildInfo::sanitizeBuildRev(QString const& raw)
{
    QString const s = raw.trimmed();
    if (s.isEmpty())
        return {};
    for (QChar ch : s) {
        ushort const u = ch.unicode();
        bool const ok = (u >= '0' && u <= '9')
            || (u >= 'a' && u <= 'z')
            || (u >= 'A' && u <= 'Z')
            || u == '.' || u == '_' || u == '-';
        if (!ok)
            return {};
    }
    return s;
}

void BuildInfo::initFromEnvironment()
{
    RuntimeBuildStamp& stamp = runtime_stamp();
    QString const ver = QString::fromUtf8(HostEnvironment::takeForRavel("RAVEL_BUILD_VERSION")).trimmed();
    if (!ver.isEmpty()) {
        stamp.hasVersion = true;
        stamp.rawVersion = ver;
    }
    QString const ts = QString::fromUtf8(HostEnvironment::takeForRavel("RAVEL_BUILD_TIMESTAMP")).trimmed();
    if (!ts.isEmpty()) {
        stamp.hasTimestamp = true;
        stamp.rawTimestamp = ts;
    }
    QString const rev = QString::fromUtf8(HostEnvironment::takeForRavel("RAVEL_BUILD_REV")).trimmed();
    if (!rev.isEmpty()) {
        stamp.hasRev = true;
        stamp.rawRev = rev;
    }
}

void BuildInfo::resetRuntimeBuildInfoForTesting()
{
    runtime_stamp() = RuntimeBuildStamp {};
}

qint64 BuildInfo::buildTimestamp()
{
    RuntimeBuildStamp const& stamp = runtime_stamp();
    QString const& raw = stamp.hasTimestamp ? stamp.rawTimestamp : QStringLiteral(RAVEL_BUILD_TIMESTAMP);
    return parseBuildTimestamp(raw);
}

QDateTime BuildInfo::buildDate()
{
    qint64 const ts = buildTimestamp();
    return ts > 0 ? QDateTime::fromSecsSinceEpoch(ts, QTimeZone::utc()) : QDateTime();
}

QString BuildInfo::buildDateText()
{
    return formatBuildDate(buildTimestamp());
}

QString BuildInfo::buildDateIso()
{
    QDateTime const dt = buildDate();
    return dt.isValid() ? dt.date().toString(Qt::ISODate) : QString();
}

QString BuildInfo::buildRev()
{
    RuntimeBuildStamp const& stamp = runtime_stamp();
    QString const& raw = stamp.hasRev ? stamp.rawRev : QStringLiteral(RAVEL_BUILD_REV);
    return sanitizeBuildRev(raw);
}

QString BuildInfo::versionLine()
{
    return formatVersionLine(version(), buildTimestamp());
}

QString BuildInfo::cliVersion()
{
    return formatCliVersion(version(), buildTimestamp(), buildRev());
}

QString BuildInfo::engineRevFull() { return QStringLiteral(RAVEL_LADYBIRD_REV).trimmed(); }

QString BuildInfo::engineRev() { return engineRevFull().left(7); }

QString BuildInfo::engineDate()
{
    // "2026-12-12T08:24:04Z" -> "2026-12-12"
    return QStringLiteral(RAVEL_LADYBIRD_DATE).trimmed().left(10);
}

QString BuildInfo::qtVersion() { return QString::fromLatin1(qVersion()); }

QString BuildInfo::builtWith()
{
    return QStringLiteral("%1 · %2-linux")
        .arg(QStringLiteral(RAVEL_BUILT_WITH), QSysInfo::buildCpuArchitecture());
}

QString BuildInfo::releaseNotesUrl() { return releaseNotesUrlForVersion(version()); }

QString BuildInfo::releaseNotesUrlForVersion(QString const& version)
{
    static QRegularExpression const kNightlyVersion(
        QStringLiteral("\\A(?:(?:0|[1-9][0-9]*)\\.){2}(?:0|[1-9][0-9]*)-nightly\\.[1-9][0-9]*\\z"));
    QString const page = websiteUrl() + QStringLiteral("/release-notes/");
    return kNightlyVersion.match(version).hasMatch() ? page + QLatin1Char('#') + version : page;
}

QString BuildInfo::repositoryUrl() { return QStringLiteral("https://github.com/TheAirick/ravel"); }

QString BuildInfo::websiteUrl() { return QStringLiteral("https://ravelbrowser.com"); }

void BuildInfo::setPresentationGpu(quint32 vendor, quint32 device)
{
    // Model numbers only. A device name from a driver or a cache can contain arbitrary text.
    m_gpuModel = QStringLiteral("%1:%2").arg(vendor, 4, 16, QLatin1Char('0')).arg(device, 4, 16, QLatin1Char('0'));
}

QString BuildInfo::versionInfoText()
{
    return systemDetails(false);
}

QString BuildInfo::systemDetails(bool forReport)
{
    // Environment variables can contain account names, socket paths, or even
    // arbitrary shell text. Only use their presence or known desktop names.
    auto desktopName = [](char const* key) {
        QString const value = qEnvironmentVariable(key);
        auto const names = value.split(QLatin1Char(':'));
        for (auto const* name : { "GNOME", "KDE", "Plasma", "Hyprland", "Sway", "niri", "Xfce", "Cinnamon",
                 "MATE", "LXQt", "COSMIC", "Weston", "Unity", "Budgie", "labwc" }) {
            if (names.contains(QString::fromLatin1(name), Qt::CaseInsensitive))
                return QString::fromLatin1(name);
        }
        return QStringLiteral("unknown");
    };
    QString compositor = desktopName("XDG_SESSION_DESKTOP");
    if (!qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
        compositor = QStringLiteral("Hyprland");
    else if (!qEnvironmentVariableIsEmpty("SWAYSOCK"))
        compositor = QStringLiteral("Sway");
    else if (!qEnvironmentVariableIsEmpty("NIRI_SOCKET"))
        compositor = QStringLiteral("niri");
    QString const platform = QGuiApplication::platformName();
    QString const display = platform.startsWith(QStringLiteral("wayland")) ? QStringLiteral("Wayland")
        : platform == QStringLiteral("xcb") ? QStringLiteral("X11") : QStringLiteral("unknown");

    QString rev = buildRev();
    QString release = version();
    if (forReport) {
        // Wrapper overrides are less constrained than the stamps Ravel publishes.
        static QRegularExpression const hash(QStringLiteral(R"(\A[0-9a-fA-F]{7,40}(-dirty)?\z)"));
        static QRegularExpression const published(QStringLiteral(R"(\A\d+\.\d+\.\d+(-nightly\.\d+)?(\+dev)?\z)"));
        if (!hash.match(rev).hasMatch())
            rev.clear();
        if (!published.match(release).hasMatch())
            release = QStringLiteral(RAVEL_SHELL_VERSION);
    }
    QStringList lines;
    lines << formatVersionInfoHeader(release, channel(), buildTimestamp(), rev);
    lines << QStringLiteral("Web engine: Ladybird %1%2")
                 .arg(engineRev().isEmpty() ? QStringLiteral("unknown") : engineRev(),
                     engineDate().isEmpty() ? QString() : (QStringLiteral(" · ") + engineDate()));
    lines << QStringLiteral("Qt: %1").arg(qtVersion());
    lines << QStringLiteral("Built with: %1").arg(builtWith());
    // A custom kernel's local suffix may contain a user or host name.
    static QRegularExpression const kernel(QStringLiteral(R"(^\d+\.\d+(\.\d+)?)"));
    auto distroField = [](QString const& value) {
        static QRegularExpression const field(QStringLiteral(R"(\A[A-Za-z0-9._-]{1,40}\z)"));
        return field.match(value).hasMatch() ? value : QStringLiteral("unknown");
    };
    lines << QStringLiteral("Linux: %1 %2 (kernel %3)").arg(distroField(QSysInfo::productType()), distroField(QSysInfo::productVersion()),
        kernel.match(QSysInfo::kernelVersion()).captured());
    lines << QStringLiteral("Compositor: %1 (%2)").arg(compositor, display);
    lines << QStringLiteral("Desktop: %1").arg(desktopName("XDG_CURRENT_DESKTOP"));
    lines << QStringLiteral("Graphics: %1").arg(graphics_api_name());
    if (!instance()->m_gpuModel.isEmpty())
        lines << QStringLiteral("Graphics card: %1").arg(instance()->m_gpuModel);
    return lines.join(QLatin1Char('\n'));
}

QString BuildInfo::reportProblemUrl(QString const& crashId, bool crashed)
{
    bool const includeCrash = crashed || !crashId.isEmpty();
    QString const title = includeCrash ? QStringLiteral("A page crashed") : QStringLiteral("Problem with Ravel");
    QString body = QStringLiteral("### What happened\n\nDescribe what went wrong and what you expected.\n\n"
                                  "### Steps to reproduce\n\n1. \n\n### Ravel & system details\n\n- ")
        + systemDetails(true).replace(QLatin1Char('\n'), QStringLiteral("\n- "));
    if (includeCrash)
        body += QStringLiteral("\n\n### Crash details\n\n") + CrashLogStore::instance()->reportSummary(crashId);

    // Encode values individually. QUrlQuery leaves e.g. '+' literal, which
    // GitHub would decode as a space in a development build's version.
    QByteArray const prefix = repositoryUrl().toLatin1() + "/issues/new?title=" + QUrl::toPercentEncoding(title) + "&body=";
    QByteArray const encoded = prefix + QUrl::toPercentEncoding(body);
    if (encoded.size() <= ProblemReport::maxUrlBytes)
        return QString::fromLatin1(encoded);
    // Defensive fallback for unusual build metadata. Never split encoded bytes.
    return QString::fromLatin1(prefix + QUrl::toPercentEncoding(QStringLiteral(
        "### What happened\n\n### Steps to reproduce\n\n### Ravel & system details\n\n"
        "Details shortened. Use Copy version info in Settings > About and check it before sharing.")));
}

QString BuildInfo::licenseText(QString const& key)
{
    static QStringList const known {
        QStringLiteral("ladybird"),
        QStringLiteral("qt"),
        QStringLiteral("inter"),
        QStringLiteral("lucide"),
        QStringLiteral("tomlplusplus"),
        QStringLiteral("easylist"),
    };
    if (!known.contains(key))
        return {};
    QFile f(QStringLiteral(":/qt/qml/Ravel/Shell/licenses/%1.txt").arg(key));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

} // namespace Ravel
