#include "config/ExternalProtocolHandler.h"

#include "config/HostEnvironment.h"
#include "config/SafeFileRead.h"
#include "engine/RavelWebApplication.h"
#include "engine/StringUtils.h"
#include "model/UrlDisplayParts.h"

#include <LibURL/URL.h>
#include <LibWebView/Application.h>
#include <LibWebView/ExternalURLHandler.h>

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QMap>
#include <QMetaObject>
#include <QProcessEnvironment>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <unistd.h>
#include <utility>

namespace Ravel {

namespace {

class RavelExternalURLHandler final : public WebView::ExternalURLHandler {
public:
    RavelExternalURLHandler(String application_name, bool is_ladybird)
        : WebView::ExternalURLHandler(move(application_name), is_ladybird)
    {
    }

    void launch(URL::URL const& url, LaunchCallback callback) const override
    {
        QString const serialized = qstring_from_ak_string(url.serialize());
        bool const ok = ExternalProtocolHandler::instance()->launchUrl(serialized);
        if (callback)
            callback(ok);
    }
};

QSet<QString> const& deniedSchemes()
{
    static QSet<QString> const kDenied = {
        // Standard web & internal browser schemes (RAV-471 mandatory deny-list)
        QStringLiteral("http"),
        QStringLiteral("https"),
        QStringLiteral("about"),
        QStringLiteral("ravel"),
        QStringLiteral("javascript"),
        QStringLiteral("file"),
        QStringLiteral("data"),
        QStringLiteral("blob"),
        QStringLiteral("vbscript"),
        QStringLiteral("view-source"),
        QStringLiteral("chrome"),
        QStringLiteral("chrome-extension"),
        QStringLiteral("moz-extension"),
        QStringLiteral("ws"),
        QStringLiteral("wss"),
        QStringLiteral("ftp"),
        // Additional dangerous/legacy schemes blocked by upstream LibWebView
        QStringLiteral("afp"),
        QStringLiteral("disk"),
        QStringLiteral("disks"),
        QStringLiteral("hcp"),
        QStringLiteral("ie.http"),
        QStringLiteral("mk"),
        QStringLiteral("ms-help"),
        QStringLiteral("nntp"),
        QStringLiteral("res"),
        QStringLiteral("shell"),
        QStringLiteral("vnd.ms.radio"),
    };
    return kDenied;
}

QSet<QString> const& dispatcherBasenames()
{
    static QSet<QString> const kDispatchers = {
        QStringLiteral("xdg-open"),
        QStringLiteral("gio"),
        QStringLiteral("gtk-launch"),
        QStringLiteral("exo-open"),
        QStringLiteral("gnome-open"),
        QStringLiteral("gvfs-open"),
        QStringLiteral("kde-open"),
        QStringLiteral("kde-open5"),
        QStringLiteral("kde-open6"),
        QStringLiteral("kioclient"),
        QStringLiteral("kioclient5"),
        QStringLiteral("kioclient6"),
        QStringLiteral("handlr"),
        QStringLiteral("mimeo"),
        QStringLiteral("sensible-browser"),
        QStringLiteral("x-www-browser"),
        QStringLiteral("www-browser"),
    };
    return kDispatchers;
}

bool isRavelProgramBasename(QString const& base)
{
    QString const lower = base.trimmed().toLower();
    return lower == QStringLiteral("ravel")
        || lower == QStringLiteral("ravel-shell")
        || lower == QStringLiteral("raveld")
        || lower.startsWith(QStringLiteral("ravel-shell."));
}

QString normalizeDesktopId(QString id)
{
    id = id.trimmed().toLower();
    if (id.endsWith(QStringLiteral(".desktop")))
        id.chop(8);
    return id;
}

bool isSafeDesktopId(QString const& desktopId)
{
    if (desktopId.isEmpty() || desktopId.size() > 255)
        return false;
    if (ExternalProtocolHandler::hasAsciiControlChars(desktopId))
        return false;
    if (!desktopId.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive))
        return false;
    if (desktopId.startsWith(QLatin1Char('/'))
        || desktopId.contains(QLatin1Char('\\'))
        || desktopId.contains(QStringLiteral(".."))) {
        return false;
    }
    return true;
}

QString canonicalOrAbsolute(QString const& path)
{
    if (path.isEmpty())
        return {};
    QFileInfo const fi(path);
    QString const canon = fi.canonicalFilePath();
    return canon.isEmpty() ? fi.absoluteFilePath() : canon;
}

QString unescapeDesktopValue(QString const& raw)
{
    QString out;
    out.reserve(raw.size());
    for (qsizetype i = 0; i < raw.size(); ++i) {
        QChar const ch = raw.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < raw.size()) {
            QChar const next = raw.at(i + 1);
            switch (next.unicode()) {
            case 's':
                out.append(QLatin1Char(' '));
                ++i;
                continue;
            case 'n':
                out.append(QLatin1Char('\n'));
                ++i;
                continue;
            case 't':
                out.append(QLatin1Char('\t'));
                ++i;
                continue;
            case 'r':
                out.append(QLatin1Char('\r'));
                ++i;
                continue;
            case '\\':
                out.append(QLatin1Char('\\'));
                ++i;
                continue;
            default:
                break;
            }
        }
        out.append(ch);
    }
    return out;
}

QStringList splitDesktopExecTokens(QString const& rawExec)
{
    QString const unescaped = unescapeDesktopValue(rawExec).trimmed();
    if (unescaped.isEmpty() || ExternalProtocolHandler::hasAsciiControlChars(unescaped))
        return {};

    QStringList tokens;
    QString current;
    bool inToken = false;
    bool inQuotes = false;

    for (qsizetype i = 0; i < unescaped.size(); ++i) {
        QChar const ch = unescaped.at(i);
        if (inQuotes) {
            if (ch == QLatin1Char('"')) {
                inQuotes = false;
                continue;
            }
            if (ch == QLatin1Char('\\') && i + 1 < unescaped.size()) {
                current.append(unescaped.at(++i));
                continue;
            }
            current.append(ch);
            continue;
        }
        if (ch.isSpace()) {
            if (inToken) {
                tokens.append(current);
                current.clear();
                inToken = false;
            }
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inQuotes = true;
            inToken = true;
            continue;
        }
        inToken = true;
        current.append(ch);
    }
    if (inQuotes)
        return {};
    if (inToken)
        tokens.append(current);
    return tokens;
}

QString extractEffectiveExecProgram(QString const& rawExec)
{
    QStringList const tokens = splitDesktopExecTokens(rawExec);
    if (tokens.isEmpty())
        return {};

    QString prog = tokens.first();
    QString const base = QFileInfo(prog).fileName().toLower();
    if (base == QStringLiteral("env")) {
        for (qsizetype i = 1; i < tokens.size(); ++i) {
            QString const& tok = tokens.at(i);
            if (tok.startsWith(QLatin1Char('-')))
                continue;
            if (tok.contains(QLatin1Char('=')) && !tok.contains(QLatin1Char('/')))
                continue;
            prog = tok;
            break;
        }
    }
    return prog;
}

QMap<QString, QString> parseDesktopEntrySection(QString const& content)
{
    QMap<QString, QString> fields;
    bool inDesktopEntry = false;
    QStringList const lines = content.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        QString const trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
            continue;
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            inDesktopEntry = (trimmed == QStringLiteral("[Desktop Entry]"));
            continue;
        }
        if (!inDesktopEntry)
            continue;
        qsizetype const eq = trimmed.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        QString const key = trimmed.left(eq).trimmed();
        QString const val = trimmed.mid(eq + 1).trimmed();
        if (!fields.contains(key))
            fields.insert(key, val);
    }
    return fields;
}

bool desktopFieldsDeclareMime(QMap<QString, QString> const& fields, QString const& targetMimeLower)
{
    QString const mimeRaw = fields.value(QStringLiteral("MimeType"));
    if (mimeRaw.isEmpty())
        return false;
    for (QString const& part : mimeRaw.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        if (part.trimmed().toLower() == targetMimeLower)
            return true;
    }
    return false;
}

QString findDesktopFileInEnv(QString const& desktopId, ExternalProtocolHandler::LookupEnv const& env)
{
    if (!isSafeDesktopId(desktopId))
        return {};
    for (QString const& dataDir : env.dataDirs) {
        if (dataDir.isEmpty())
            continue;
        QString const appsDir = QDir(dataDir).filePath(QStringLiteral("applications"));
        QString const direct = QDir(appsDir).filePath(desktopId);
        if (QFileInfo::exists(direct))
            return direct;
        // Desktop Entry spec: hyphenated IDs may map to nested subdirectories (`sub-app.desktop` -> `sub/app.desktop`).
        qsizetype const dashIdx = desktopId.indexOf(QLatin1Char('-'));
        if (dashIdx > 0) {
            QString const nested = QDir(appsDir).filePath(
                desktopId.left(dashIdx) + QLatin1Char('/') + desktopId.mid(dashIdx + 1));
            if (QFileInfo::exists(nested))
                return nested;
        }
    }
    return {};
}

struct MimeAppsEntries {
    QStringList defaults;
    QStringList added;
    QSet<QString> removed;
};

void scanMimeAppsFile(QString const& filePath, QString const& targetMimeLower, MimeAppsEntries& out)
{
    ReadFileResult const read = readRegularFileUtf8(filePath, ExternalProtocolHandler::kMaxMimeFileBytes);
    if (read.status != ReadFileStatus::Ok)
        return;

    enum class Section { None, Default, Added, Removed };
    Section section = Section::None;
    QStringList const lines = read.content.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        QString const trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
            continue;
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            if (trimmed == QStringLiteral("[Default Applications]"))
                section = Section::Default;
            else if (trimmed == QStringLiteral("[Added Associations]"))
                section = Section::Added;
            else if (trimmed == QStringLiteral("[Removed Associations]"))
                section = Section::Removed;
            else
                section = Section::None;
            continue;
        }
        if (section == Section::None)
            continue;
        qsizetype const eq = trimmed.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        QString const key = trimmed.left(eq).trimmed().toLower();
        if (key != targetMimeLower)
            continue;
        QString const val = trimmed.mid(eq + 1).trimmed();
        for (QString const& rawItem : val.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            QString const id = rawItem.trimmed();
            if (!isSafeDesktopId(id))
                continue;
            switch (section) {
            case Section::Default:
                if (!out.defaults.contains(id))
                    out.defaults.append(id);
                break;
            case Section::Added:
                if (!out.removed.contains(id) && !out.added.contains(id))
                    out.added.append(id);
                break;
            case Section::Removed:
                out.removed.insert(id);
                break;
            case Section::None:
                break;
            }
        }
    }
}

void scanMimeInfoCacheFile(
    QString const& filePath,
    QString const& targetMimeLower,
    QSet<QString> const& removed,
    QStringList& outIds)
{
    ReadFileResult const read = readRegularFileUtf8(filePath, ExternalProtocolHandler::kMaxMimeFileBytes);
    if (read.status != ReadFileStatus::Ok)
        return;

    bool inCache = false;
    QStringList const lines = read.content.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        QString const trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
            continue;
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            inCache = (trimmed == QStringLiteral("[MIME Cache]"));
            continue;
        }
        if (!inCache)
            continue;
        qsizetype const eq = trimmed.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        if (trimmed.left(eq).trimmed().toLower() != targetMimeLower)
            continue;
        QString const val = trimmed.mid(eq + 1).trimmed();
        for (QString const& rawItem : val.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            QString const id = rawItem.trimmed();
            if (isSafeDesktopId(id) && !removed.contains(id) && !outIds.contains(id))
                outIds.append(id);
        }
    }
}

bool isSelfRavelDesktop(
    QString const& desktopId,
    QString const& filePath,
    QString const& execProgram,
    ExternalProtocolHandler::LookupEnv const& env)
{
    QString const normId = normalizeDesktopId(desktopId);
    if (!env.selfDesktopId.isEmpty() && normId == normalizeDesktopId(env.selfDesktopId))
        return true;
    if (normId.startsWith(QStringLiteral("ravel")))
        return true;
    for (QString const& seg : normId.split(QLatin1Char('.'), Qt::SkipEmptyParts)) {
        if (seg == QStringLiteral("ravel") || seg == QStringLiteral("ravel-shell"))
            return true;
    }
    if (!env.selfDesktopFile.isEmpty() && !filePath.isEmpty()) {
        if (canonicalOrAbsolute(filePath) == canonicalOrAbsolute(env.selfDesktopFile))
            return true;
    }
    if (!execProgram.isEmpty()) {
        QString const base = QFileInfo(execProgram).fileName();
        if (isRavelProgramBasename(base))
            return true;
    }
    return false;
}

} // namespace

ExternalProtocolHandler::ExternalProtocolHandler(QObject* parent)
    : QObject(parent)
{
}

ExternalProtocolHandler::~ExternalProtocolHandler()
{
    detachFromWebApplication();
}

ExternalProtocolHandler* ExternalProtocolHandler::instance()
{
    static ExternalProtocolHandler* s_instance = new ExternalProtocolHandler();
    return s_instance;
}

ExternalProtocolHandler* ExternalProtocolHandler::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QQmlEngine::setObjectOwnership(inst, QQmlEngine::CppOwnership);
    return inst;
}

void ExternalProtocolHandler::setTabManager(QObject* manager)
{
    if (m_tabManager == manager)
        return;
    if (m_tabManager)
        disconnect(m_tabManager, nullptr, this, nullptr);
    m_tabManager = manager;
    if (m_tabManager)
        connect(m_tabManager, SIGNAL(privateSessionReset()), this, SLOT(onPrivateSessionReset()));
    emit tabManagerChanged();
}

void ExternalProtocolHandler::setSitePrefsStore(QObject* store)
{
    if (m_sitePrefsStore == store)
        return;
    m_sitePrefsStore = store;
    emit sitePrefsStoreChanged();
    ++m_permissionsRevision;
    emit permissionsChanged();
}

void ExternalProtocolHandler::attachToWebApplication()
{
    if (!WebView::Application::is_initialized())
        return;
    QPointer<ExternalProtocolHandler> safeThis(this);
    RavelWebApplication::the().set_external_url_handler_resolver(
        [safeThis](URL::URL const& url, WebView::ExternalURLHandlerCallback callback) {
            if (!callback)
                return;
            if (!safeThis) {
                callback(nullptr);
                return;
            }
            QString const serialized = qstring_from_ak_string(url.serialize());
            DesktopHandlerInfo const info = safeThis->resolveForUrl(serialized);
            if (info.refusedLoopback && info.isSelfRavel) {
                callback(adopt_ref(*new RavelExternalURLHandler(ak_string_from_qstring(info.appName), /*is_ladybird=*/true)));
                return;
            }
            if (!info.found || info.refusedLoopback) {
                callback(nullptr);
                return;
            }
            callback(adopt_ref(*new RavelExternalURLHandler(ak_string_from_qstring(info.appName), /*is_ladybird=*/false)));
        });
}

void ExternalProtocolHandler::detachFromWebApplication()
{
    if (WebView::Application::is_initialized())
        RavelWebApplication::the().set_external_url_handler_resolver({});
}

bool ExternalProtocolHandler::hasAsciiControlChars(QString const& text)
{
    for (QChar const ch : text) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7F)
            return true;
    }
    return false;
}

bool ExternalProtocolHandler::isValidSchemeSyntax(QString const& scheme)
{
    if (scheme.isEmpty() || scheme.size() > kMaxSchemeLength)
        return false;
    ushort const first = scheme.at(0).unicode();
    if (first < 'a' || first > 'z')
        return false;
    for (qsizetype i = 1; i < scheme.size(); ++i) {
        ushort const u = scheme.at(i).unicode();
        bool const ok = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '+'
            || u == '.'
            || u == '-';
        if (!ok)
            return false;
    }
    return true;
}

bool ExternalProtocolHandler::isDeniedScheme(QString const& scheme)
{
    if (!isValidSchemeSyntax(scheme))
        return true;
    if (scheme.size() == 1)
        return true;
    return deniedSchemes().contains(scheme);
}

QString ExternalProtocolHandler::extractScheme(QString const& rawUrl)
{
    if (rawUrl.isEmpty() || hasAsciiControlChars(rawUrl))
        return {};
    qsizetype const colon = rawUrl.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return {};
    QString const scheme = rawUrl.left(colon);
    if (!isValidSchemeSyntax(scheme))
        return {};
    return scheme;
}

ExternalProtocolHandler::UrlClassification ExternalProtocolHandler::classifyUrl(QString const& rawUrl)
{
    if (rawUrl.isEmpty() || hasAsciiControlChars(rawUrl))
        return UrlClassification::Invalid;
    qsizetype const colon = rawUrl.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return UrlClassification::Invalid;
    QString const scheme = rawUrl.left(colon);
    if (!isValidSchemeSyntax(scheme))
        return UrlClassification::Invalid;
    if (isDeniedScheme(scheme))
        return UrlClassification::Denied;
    return UrlClassification::Allowed;
}

bool ExternalProtocolHandler::isAllowedExternalUrl(QString const& rawUrl)
{
    return classifyUrl(rawUrl) == UrlClassification::Allowed;
}

ExternalProtocolHandler::LookupEnv ExternalProtocolHandler::systemLookupEnv()
{
    LookupEnv env;
    QProcessEnvironment const hostEnv = HostEnvironment::changed()
        ? HostEnvironment::forHostPrograms()
        : QProcessEnvironment::systemEnvironment();

    auto readEnv = [&hostEnv](QString const& name) {
        return hostEnv.value(name).trimmed();
    };

    QString const xdgConfigHome = readEnv(QStringLiteral("XDG_CONFIG_HOME"));
    QString const configHome = xdgConfigHome.isEmpty()
        ? (QDir::homePath() + QStringLiteral("/.config"))
        : xdgConfigHome;
    env.configDirs.append(configHome);

    QString const xdgConfigDirs = readEnv(QStringLiteral("XDG_CONFIG_DIRS"));
    QString const effectiveConfigDirs = xdgConfigDirs.isEmpty()
        ? QStringLiteral("/etc/xdg")
        : xdgConfigDirs;
    for (QString const& d : effectiveConfigDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (!d.isEmpty() && !env.configDirs.contains(d))
            env.configDirs.append(d);
    }

    QString const xdgDataHome = readEnv(QStringLiteral("XDG_DATA_HOME"));
    QString const dataHome = xdgDataHome.isEmpty()
        ? (QDir::homePath() + QStringLiteral("/.local/share"))
        : xdgDataHome;
    env.dataDirs.append(dataHome);

    QString const xdgDataDirs = readEnv(QStringLiteral("XDG_DATA_DIRS"));
    QString const effectiveDataDirs = xdgDataDirs.isEmpty()
        ? QStringLiteral("/usr/local/share:/usr/share")
        : xdgDataDirs;
    for (QString const& d : effectiveDataDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (!d.isEmpty() && !env.dataDirs.contains(d))
            env.dataDirs.append(d);
    }

    QString const currentDesktop = readEnv(QStringLiteral("XDG_CURRENT_DESKTOP"));
    for (QString const& d : currentDesktop.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        QString const clean = d.trimmed().toLower();
        if (!clean.isEmpty() && !env.currentDesktops.contains(clean))
            env.currentDesktops.append(clean);
    }

    env.locale = QLocale::system().name();
    env.selfDesktopId = QGuiApplication::desktopFileName().trimmed();
    if (env.selfDesktopId.isEmpty())
        env.selfDesktopId = QStringLiteral("com.ravelbrowser.ravel.desktop");
    else if (!env.selfDesktopId.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive))
        env.selfDesktopId += QStringLiteral(".desktop");

    QString const launchedFile = readEnv(QStringLiteral("GIO_LAUNCHED_DESKTOP_FILE"));
    QString const launchedPidStr = readEnv(QStringLiteral("GIO_LAUNCHED_DESKTOP_FILE_PID"));
    bool pidOk = false;
    qint64 const launchedPid = launchedPidStr.toLongLong(&pidOk);
    if (!launchedFile.isEmpty() && pidOk && launchedPid == static_cast<qint64>(::getpid()))
        env.selfDesktopFile = launchedFile;

    return env;
}

bool ExternalProtocolHandler::isLoopbackDesktopId(QString const& desktopId, QString const& selfDesktopId)
{
    QString const norm = normalizeDesktopId(desktopId);
    if (norm.isEmpty())
        return false;
    if (!selfDesktopId.isEmpty() && norm == normalizeDesktopId(selfDesktopId))
        return true;
    if (norm.startsWith(QStringLiteral("ravel")))
        return true;
    for (QString const& seg : norm.split(QLatin1Char('.'), Qt::SkipEmptyParts)) {
        if (seg == QStringLiteral("ravel") || seg == QStringLiteral("ravel-shell"))
            return true;
    }
    if (dispatcherBasenames().contains(norm))
        return true;
    qsizetype const lastDot = norm.lastIndexOf(QLatin1Char('.'));
    if (lastDot >= 0 && dispatcherBasenames().contains(norm.mid(lastDot + 1)))
        return true;
    return false;
}

bool ExternalProtocolHandler::isLoopbackOrDispatcherProgram(QString const& programToken)
{
    QString const trimmed = programToken.trimmed();
    if (trimmed.isEmpty())
        return false;
    QString const base = QFileInfo(trimmed).fileName().toLower();
    if (isRavelProgramBasename(base) || dispatcherBasenames().contains(base))
        return true;
    QString const canon = canonicalOrAbsolute(trimmed);
    if (!canon.isEmpty()) {
        QString const canonBase = QFileInfo(canon).fileName().toLower();
        if (isRavelProgramBasename(canonBase) || dispatcherBasenames().contains(canonBase))
            return true;
    }
    return false;
}

QString ExternalProtocolHandler::sanitizeDisplayName(QString const& rawName, QString const& fallbackScheme)
{
    QString out;
    out.reserve(std::min<qsizetype>(rawName.size(), kMaxDisplayNameLength));
    bool pendingSpace = false;
    for (QChar const ch : rawName) {
        ushort const u = ch.unicode();
        if (u < 0x20 || (u >= 0x7F && u <= 0x9F))
            continue;
        // Strip bidi control overrides so an adversarial .desktop Name= cannot spoof UI text.
        if ((u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069) || u == 0x200E || u == 0x200F)
            continue;
        if (ch.isSpace()) {
            if (!out.isEmpty())
                pendingSpace = true;
            continue;
        }
        if (pendingSpace) {
            if (out.size() + 1 >= kMaxDisplayNameLength)
                break;
            out.append(QLatin1Char(' '));
            pendingSpace = false;
        }
        if (out.size() >= kMaxDisplayNameLength)
            break;
        out.append(ch);
    }
    out = out.trimmed();
    if (!out.isEmpty())
        return out;
    QString const fallback = fallbackScheme.trimmed().toLower();
    return isValidSchemeSyntax(fallback) ? fallback : QStringLiteral("external app");
}

QString ExternalProtocolHandler::parseDesktopName(QString const& content, QString const& locale)
{
    QMap<QString, QString> const fields = parseDesktopEntrySection(content);
    QString name;
    if (!locale.isEmpty()) {
        name = fields.value(QStringLiteral("Name[%1]").arg(locale));
        if (name.isEmpty()) {
            qsizetype const sep = locale.indexOf(QLatin1Char('_'));
            if (sep > 0)
                name = fields.value(QStringLiteral("Name[%1]").arg(locale.left(sep)));
        }
    }
    if (name.isEmpty())
        name = fields.value(QStringLiteral("Name"));
    return unescapeDesktopValue(name).trimmed();
}

ExternalProtocolHandler::DesktopHandlerInfo ExternalProtocolHandler::parseDesktopContent(
    QString const& content,
    QString const& filePath,
    QString const& desktopId,
    QString const& scheme,
    LookupEnv const& env)
{
    DesktopHandlerInfo info;
    info.scheme = scheme;
    info.desktopId = desktopId;
    info.desktopFilePath = filePath;

    QMap<QString, QString> const fields = parseDesktopEntrySection(content);
    if (fields.value(QStringLiteral("Hidden")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
        return info;
    if (fields.value(QStringLiteral("Type")) != QStringLiteral("Application"))
        return info;

    QString const rawExec = fields.value(QStringLiteral("Exec"));
    QString const execProgram = extractEffectiveExecProgram(rawExec);
    if (execProgram.isEmpty())
        return info;

    info.execProgram = execProgram;

    QString name;
    if (!env.locale.isEmpty()) {
        name = fields.value(QStringLiteral("Name[%1]").arg(env.locale));
        if (name.isEmpty()) {
            qsizetype const sep = env.locale.indexOf(QLatin1Char('_'));
            if (sep > 0)
                name = fields.value(QStringLiteral("Name[%1]").arg(env.locale.left(sep)));
        }
    }
    if (name.isEmpty())
        name = fields.value(QStringLiteral("Name"));
    info.appName = sanitizeDisplayName(unescapeDesktopValue(name), scheme);

    bool const selfRavel = isSelfRavelDesktop(desktopId, filePath, execProgram, env);
    if (selfRavel
        || isLoopbackDesktopId(desktopId, env.selfDesktopId)
        || isLoopbackOrDispatcherProgram(execProgram)) {
        info.refusedLoopback = true;
        info.isSelfRavel = selfRavel;
        return info;
    }

    info.found = true;
    return info;
}

ExternalProtocolHandler::DesktopHandlerInfo ExternalProtocolHandler::resolveHandlerInEnv(
    QString const& scheme,
    LookupEnv const& env)
{
    if (isDeniedScheme(scheme))
        return {};

    QString const targetMime = QStringLiteral("x-scheme-handler/") + scheme;

    QStringList mimeSearchDirs;
    for (QString const& d : env.configDirs) {
        if (!d.isEmpty() && !mimeSearchDirs.contains(d))
            mimeSearchDirs.append(d);
    }
    for (QString const& d : env.dataDirs) {
        if (d.isEmpty())
            continue;
        QString const appDir = QDir(d).filePath(QStringLiteral("applications"));
        if (!mimeSearchDirs.contains(appDir))
            mimeSearchDirs.append(appDir);
    }

    MimeAppsEntries entries;
    for (QString const& dirPath : mimeSearchDirs) {
        QDir const dir(dirPath);
        if (!dir.exists())
            continue;
        for (QString const& desktop : env.currentDesktops) {
            QString const clean = desktop.trimmed().toLower();
            if (!clean.isEmpty())
                scanMimeAppsFile(dir.filePath(clean + QStringLiteral("-mimeapps.list")), targetMime, entries);
        }
        scanMimeAppsFile(dir.filePath(QStringLiteral("mimeapps.list")), targetMime, entries);
    }

    auto tryDesktopId = [&](QString const& desktopId) -> DesktopHandlerInfo {
        if (!isSafeDesktopId(desktopId))
            return {};
        if (isLoopbackDesktopId(desktopId, env.selfDesktopId)) {
            DesktopHandlerInfo refused;
            refused.scheme = scheme;
            refused.desktopId = desktopId;
            refused.refusedLoopback = true;
            refused.isSelfRavel = isSelfRavelDesktop(desktopId, {}, {}, env);
            refused.appName = sanitizeDisplayName({}, scheme);
            return refused;
        }
        QString const filePath = findDesktopFileInEnv(desktopId, env);
        if (filePath.isEmpty())
            return {};
        ReadFileResult const read = readRegularFileUtf8(filePath, kMaxDesktopFileBytes);
        if (read.status != ReadFileStatus::Ok)
            return {};
        return parseDesktopContent(read.content, filePath, desktopId, scheme, env);
    };

    // 1. Explicit [Default Applications]
    for (QString const& id : entries.defaults) {
        DesktopHandlerInfo res = tryDesktopId(id);
        if (res.found || res.refusedLoopback)
            return res;
    }

    // 2. [Added Associations]
    for (QString const& id : entries.added) {
        if (entries.removed.contains(id))
            continue;
        DesktopHandlerInfo res = tryDesktopId(id);
        if (res.found || res.refusedLoopback)
            return res;
    }

    // 3. applications/mimeinfo.cache ([MIME Cache])
    QStringList cachedIds;
    for (QString const& dataDir : env.dataDirs) {
        if (dataDir.isEmpty())
            continue;
        QString const cacheFile = QDir(dataDir).filePath(QStringLiteral("applications/mimeinfo.cache"));
        scanMimeInfoCacheFile(cacheFile, targetMime, entries.removed, cachedIds);
    }
    for (QString const& id : cachedIds) {
        DesktopHandlerInfo res = tryDesktopId(id);
        if (res.found || res.refusedLoopback)
            return res;
    }

    // 4. Fallback scan of .desktop files in $dataDir/applications/ declaring MimeType=x-scheme-handler/<scheme>
    QSet<QString> seenIds;
    int filesScanned = 0;
    constexpr int kMaxDesktopFilesScanned = 512;
    for (QString const& dataDir : env.dataDirs) {
        if (dataDir.isEmpty() || filesScanned >= kMaxDesktopFilesScanned)
            continue;
        QDir const appsDir(QDir(dataDir).filePath(QStringLiteral("applications")));
        if (!appsDir.exists())
            continue;
        QStringList const desktopFiles = appsDir.entryList({ QStringLiteral("*.desktop") }, QDir::Files, QDir::Name);
        for (QString const& fileName : desktopFiles) {
            if (filesScanned >= kMaxDesktopFilesScanned)
                break;
            if (seenIds.contains(fileName) || entries.removed.contains(fileName))
                continue;
            seenIds.insert(fileName);
            ++filesScanned;
            QString const fullPath = appsDir.filePath(fileName);
            ReadFileResult const read = readRegularFileUtf8(fullPath, kMaxDesktopFileBytes);
            if (read.status != ReadFileStatus::Ok)
                continue;
            QMap<QString, QString> const fields = parseDesktopEntrySection(read.content);
            if (!desktopFieldsDeclareMime(fields, targetMime))
                continue;
            DesktopHandlerInfo res = parseDesktopContent(read.content, fullPath, fileName, scheme, env);
            if (res.found || res.refusedLoopback)
                return res;
        }
    }

    return {};
}

ExternalProtocolHandler::DesktopHandlerInfo ExternalProtocolHandler::resolveForUrl(QString const& rawUrl) const
{
    if (classifyUrl(rawUrl) != UrlClassification::Allowed)
        return {};
    QString const scheme = extractScheme(rawUrl);
    if (scheme.isEmpty())
        return {};

    if (m_lookupHookForTesting) {
        DesktopHandlerInfo info = m_lookupHookForTesting(scheme);
        info.scheme = scheme;
        if (!info.found && !info.refusedLoopback)
            return {};
        LookupEnv const env = systemLookupEnv();
        bool const selfRavel = info.isSelfRavel
            || isSelfRavelDesktop(info.desktopId, info.desktopFilePath, info.execProgram, env);
        if (info.refusedLoopback
            || selfRavel
            || isLoopbackDesktopId(info.desktopId, env.selfDesktopId)
            || isLoopbackOrDispatcherProgram(info.execProgram)) {
            info.found = false;
            info.refusedLoopback = true;
            info.isSelfRavel = selfRavel;
            return info;
        }
        info.appName = sanitizeDisplayName(info.appName, scheme);
        return info;
    }

    return resolveHandlerInEnv(scheme, systemLookupEnv());
}

bool ExternalProtocolHandler::launchUrl(QString const& rawUrl) const
{
    if (!isAllowedExternalUrl(rawUrl))
        return false;

    if (m_launchHookForTesting)
        return m_launchHookForTesting(rawUrl);

    QUrl parsed = QUrl::fromEncoded(rawUrl.toUtf8(), QUrl::StrictMode);
    if (!parsed.isValid() || parsed.isRelative())
        parsed = QUrl(rawUrl, QUrl::TolerantMode);
    if (!parsed.isValid() || parsed.isRelative())
        return false;

    return HostEnvironment::openUrl(parsed);
}

QString ExternalProtocolHandler::normalizeOriginKey(QString const& rawOriginOrUrl)
{
    QString const trimmed = rawOriginOrUrl.trimmed();
    if (trimmed.isEmpty() || hasAsciiControlChars(trimmed))
        return {};
    QUrl const url(trimmed, QUrl::StrictMode);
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
    int const port = url.port(-1);
    bool const isDefaultPort = (port == -1)
        || (scheme == QStringLiteral("http") && port == 80)
        || (scheme == QStringLiteral("https") && port == 443);
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    if (isDefaultPort)
        return scheme + QStringLiteral("://") + host;
    return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
}

QString ExternalProtocolHandler::displayHostForOrigin(QString const& rawOriginOrUrl)
{
    QString const origin = normalizeOriginKey(rawOriginOrUrl);
    if (origin.isEmpty())
        return {};
    return display_host_for_url(origin);
}

QString ExternalProtocolHandler::siteBucketForOrigin(QString const& normalizedOrigin)
{
    QUrl const url(normalizedOrigin, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.startsWith(QStringLiteral("www.")) && host.size() > 4)
        host = host.mid(4);
    return host;
}

QString ExternalProtocolHandler::permissionPrefKey(QString const& normalizedOrigin, QString const& scheme)
{
    return QString::fromLatin1(kPermissionPrefix) + normalizedOrigin + QLatin1Char('|') + scheme;
}

QString ExternalProtocolHandler::formatPromptText(QString const& originOrUrl, QString const& appName)
{
    QString const site = displayHostForOrigin(originOrUrl);
    QString const cleanApp = sanitizeDisplayName(appName);
    if (site.isEmpty())
        return QStringLiteral("This page wants to open %1").arg(cleanApp);
    return QStringLiteral("%1 wants to open %2").arg(site, cleanApp);
}

QString ExternalProtocolHandler::formatPrimaryButtonText(QString const& appName)
{
    return QStringLiteral("Open %1").arg(sanitizeDisplayName(appName));
}

QString ExternalProtocolHandler::formatAlwaysAllowText(QString const& originOrUrl, QString const& appName)
{
    QString const site = displayHostForOrigin(originOrUrl);
    if (site.isEmpty())
        return {};
    return QStringLiteral("Always allow %1 to open %2").arg(site, sanitizeDisplayName(appName));
}

QString ExternalProtocolHandler::redactUrlForLog(QString const& rawUrl)
{
    QString const scheme = extractScheme(rawUrl);
    if (scheme.isEmpty())
        return QStringLiteral("<invalid-url>");
    return scheme + QStringLiteral("://<redacted>");
}

QString ExternalProtocolHandler::memoryPermissionKey(QString const& normalizedOrigin, QString const& scheme) const
{
    return normalizedOrigin + QLatin1Char('|') + scheme;
}

bool ExternalProtocolHandler::isAlwaysAllowed(QString const& originOrUrl, QString const& scheme, bool isPrivate) const
{
    QString const origin = normalizeOriginKey(originOrUrl);
    QString const cleanScheme = scheme.trimmed().toLower();
    if (origin.isEmpty() || isDeniedScheme(cleanScheme))
        return false;

    if (isPrivate)
        return m_privateAllowed.contains(memoryPermissionKey(origin, cleanScheme));

    if (!m_sitePrefsStore)
        return m_memoryAllowed.contains(memoryPermissionKey(origin, cleanScheme));

    QString const bucket = siteBucketForOrigin(origin);
    if (bucket.isEmpty())
        return false;
    QVariant value;
    QMetaObject::invokeMethod(m_sitePrefsStore.data(), "sitePref", Qt::DirectConnection,
        Q_RETURN_ARG(QVariant, value),
        Q_ARG(QString, bucket),
        Q_ARG(QString, permissionPrefKey(origin, cleanScheme)),
        Q_ARG(QVariant, QVariant()));
    return value.toString() == QStringLiteral("allow");
}

void ExternalProtocolHandler::setAlwaysAllowed(QString const& originOrUrl, QString const& scheme, bool isPrivate, bool allowed)
{
    QString const origin = normalizeOriginKey(originOrUrl);
    QString const cleanScheme = scheme.trimmed().toLower();
    if (origin.isEmpty() || isDeniedScheme(cleanScheme))
        return;

    if (isAlwaysAllowed(origin, cleanScheme, isPrivate) == allowed)
        return;

    if (isPrivate) {
        if (allowed)
            m_privateAllowed.insert(memoryPermissionKey(origin, cleanScheme));
        else
            m_privateAllowed.remove(memoryPermissionKey(origin, cleanScheme));
    } else if (!m_sitePrefsStore) {
        if (allowed)
            m_memoryAllowed.insert(memoryPermissionKey(origin, cleanScheme));
        else
            m_memoryAllowed.remove(memoryPermissionKey(origin, cleanScheme));
    } else {
        QString const bucket = siteBucketForOrigin(origin);
        if (bucket.isEmpty())
            return;
        QString const prefKey = permissionPrefKey(origin, cleanScheme);
        if (allowed) {
            QMetaObject::invokeMethod(m_sitePrefsStore.data(), "setSitePref", Qt::DirectConnection,
                Q_ARG(QString, bucket),
                Q_ARG(QString, prefKey),
                Q_ARG(QVariant, QVariant(QStringLiteral("allow"))));
        } else {
            QMetaObject::invokeMethod(m_sitePrefsStore.data(), "removeSitePref", Qt::DirectConnection,
                Q_ARG(QString, bucket),
                Q_ARG(QString, prefKey));
        }
    }

    ++m_permissionsRevision;
    emit permissionsChanged();
}

void ExternalProtocolHandler::resetSitePermissions(QString const& siteKey, bool isPrivate)
{
    QString bucket = siteKey.trimmed().toLower();
    if (bucket.startsWith(QStringLiteral("www.")) && bucket.size() > 4)
        bucket = bucket.mid(4);
    if (bucket.isEmpty())
        return;

    auto removeMatching = [&bucket](QSet<QString>& set) {
        for (auto it = set.begin(); it != set.end();) {
            qsizetype const sep = it->indexOf(QLatin1Char('|'));
            QString const origin = sep > 0 ? it->left(sep) : QString();
            if (siteBucketForOrigin(origin) == bucket)
                it = set.erase(it);
            else
                ++it;
        }
    };

    if (isPrivate) {
        removeMatching(m_privateAllowed);
    } else if (!m_sitePrefsStore) {
        removeMatching(m_memoryAllowed);
    } else {
        QStringList keys;
        QMetaObject::invokeMethod(m_sitePrefsStore.data(), "sitePrefKeys", Qt::DirectConnection,
            Q_RETURN_ARG(QStringList, keys),
            Q_ARG(QString, bucket));
        for (QString const& prefKey : keys) {
            if (prefKey.startsWith(QString::fromLatin1(kPermissionPrefix))) {
                QMetaObject::invokeMethod(m_sitePrefsStore.data(), "removeSitePref", Qt::DirectConnection,
                    Q_ARG(QString, bucket),
                    Q_ARG(QString, prefKey));
            }
        }
    }

    ++m_permissionsRevision;
    emit permissionsChanged();
}

void ExternalProtocolHandler::clearPrivatePermissions()
{
    if (m_privateAllowed.isEmpty())
        return;
    m_privateAllowed.clear();
    ++m_permissionsRevision;
    emit permissionsChanged();
}

void ExternalProtocolHandler::onPrivateSessionReset()
{
    clearPrivatePermissions();
}

ExternalProtocolHandler::RequestOutcome ExternalProtocolHandler::evaluateRequest(
    QString const& targetUrl,
    QString const& initiatorOrigin,
    bool isPrivate,
    PendingPrompt& promptOut) const
{
    promptOut = PendingPrompt {};
    if (classifyUrl(targetUrl) != UrlClassification::Allowed)
        return RequestOutcome::Blocked;

    DesktopHandlerInfo const handler = resolveForUrl(targetUrl);
    if (handler.refusedLoopback)
        return RequestOutcome::RefusedLoopback;
    if (!handler.found)
        return RequestOutcome::NoHandler;

    QString const originKey = normalizeOriginKey(initiatorOrigin);
    if (!originKey.isEmpty() && isAlwaysAllowed(originKey, handler.scheme, isPrivate)) {
        launchUrl(targetUrl);
        return RequestOutcome::AutoLaunched;
    }

    promptOut.pending = true;
    promptOut.targetUrl = targetUrl;
    promptOut.originKey = originKey;
    promptOut.siteDisplay = displayHostForOrigin(originKey);
    promptOut.appName = handler.appName;
    promptOut.scheme = handler.scheme;
    promptOut.isPrivate = isPrivate;
    promptOut.canAlwaysAllow = !originKey.isEmpty();
    promptOut.promptText = formatPromptText(originKey, handler.appName);
    promptOut.primaryButtonText = formatPrimaryButtonText(handler.appName);
    promptOut.alwaysAllowText = formatAlwaysAllowText(originKey, handler.appName);
    return RequestOutcome::PromptPending;
}

bool ExternalProtocolHandler::completePrompt(PendingPrompt& prompt, bool allow, bool alwaysAllow)
{
    if (!prompt.pending)
        return false;
    PendingPrompt const active = std::exchange(prompt, PendingPrompt {});
    if (!allow)
        return false;
    if (alwaysAllow && active.canAlwaysAllow && !active.originKey.isEmpty() && !active.scheme.isEmpty())
        setAlwaysAllowed(active.originKey, active.scheme, active.isPrivate, true);
    return launchUrl(active.targetUrl);
}

void ExternalProtocolHandler::setHandlerLookupHookForTesting(HandlerLookupHook hook)
{
    m_lookupHookForTesting = std::move(hook);
}

void ExternalProtocolHandler::setUrlLaunchHookForTesting(UrlLaunchHook hook)
{
    m_launchHookForTesting = std::move(hook);
}

void ExternalProtocolHandler::resetForTesting()
{
    m_privateAllowed.clear();
    m_memoryAllowed.clear();
    m_lookupHookForTesting = {};
    m_launchHookForTesting = {};
    ++m_permissionsRevision;
    emit permissionsChanged();
}

} // namespace Ravel
