#include "config/ExternalProtocolHandler.h"

#include "config/HostEnvironment.h"
#include "config/SafeFileRead.h"
#include "engine/RavelPageView.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "model/UrlDisplayParts.h"

#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/Application.h>
#include <LibWebView/ExternalURLHandler.h>

#include <QCoreApplication>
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
#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>
#include <utility>

namespace Ravel {

namespace {

QHash<WebView::ExternalURLHandler const*, ExternalProtocolHandler::DesktopHandlerInfo>& boundHandlerRegistry()
{
    static QHash<WebView::ExternalURLHandler const*, ExternalProtocolHandler::DesktopHandlerInfo> s_registry;
    return s_registry;
}

QHash<WebView::ExternalURLHandler const*, QString>& singleUseMailtoConfirmations()
{
    static QHash<WebView::ExternalURLHandler const*, QString> s_confirmed;
    return s_confirmed;
}

bool consumeSingleUseMailtoConfirmation(WebView::ExternalURLHandler const* handler, QString const& serializedUrl)
{
    auto& map = singleUseMailtoConfirmations();
    auto it = map.find(handler);
    if (it == map.end())
        return false;
    QString const expected = it.value();
    map.erase(it);
    return !expected.isEmpty() && expected == serializedUrl;
}

class RavelExternalURLHandler final : public WebView::ExternalURLHandler {
public:
    RavelExternalURLHandler(
        ExternalProtocolHandler::DesktopHandlerInfo info,
        bool is_ladybird,
        QPointer<RavelWebViewItem> requesterView = {},
        QString initiatorOrigin = {},
        quint64 requesterNavGen = 0,
        QString requesterSpaceId = {},
        bool requesterIsPrivate = false)
        : WebView::ExternalURLHandler(ak_string_from_qstring(info.appName), is_ladybird)
        , m_info(std::move(info))
        , m_requesterView(std::move(requesterView))
        , m_initiatorOrigin(std::move(initiatorOrigin))
        , m_requesterNavGen(requesterNavGen)
        , m_requesterSpaceId(std::move(requesterSpaceId))
        , m_requesterIsPrivate(requesterIsPrivate)
    {
        boundHandlerRegistry().insert(this, m_info);
    }

    ~RavelExternalURLHandler() override
    {
        boundHandlerRegistry().remove(this);
        singleUseMailtoConfirmations().remove(this);
    }

    void launch(URL::URL const& url, LaunchCallback callback) const override
    {
        QString const serialized = qstring_from_ak_string(url.serialize());
        // FIX-04 (L4-01 / L4-51): Ensure exactly ONE confirmation for every mailto: request across
        // both Ladybird ExternalURLHandler paths:
        //  - ExternalURLAction::Prompt already confirmed once via on_request_external_url_confirmation
        //    with Ladybird's verified initiator_origin and granted a single-use token here.
        //  - ExternalURLAction::Launch bypassed on_request_external_url_confirmation, so require
        //    an explicit verified requester + origin and prompt once via requestMailtoLaunch().
        if (ExternalProtocolHandler::extractScheme(serialized) == QStringLiteral("mailto")) {
            if (consumeSingleUseMailtoConfirmation(this, serialized)) {
                bool const ok = ExternalProtocolHandler::instance()->launchBoundHandler(m_info, serialized);
                if (callback)
                    callback(ok);
                return;
            }
            auto cbPtr = std::make_shared<LaunchCallback>(move(callback));
            auto finish = [cbPtr](bool ok) {
                if (cbPtr && *cbPtr)
                    (*cbPtr)(ok);
            };
            RavelWebViewItem* requester = m_requesterView.data();
            if (!requester
                || m_initiatorOrigin.trimmed().isEmpty()
                || requester->navigationGeneration() != m_requesterNavGen
                || requester->workspaceId().trimmed() != m_requesterSpaceId
                || requester->isPageViewPrivate() != m_requesterIsPrivate) {
                finish(false);
                return;
            }
            ExternalProtocolHandler::instance()->requestMailtoLaunch(
                m_info, serialized, requester, m_initiatorOrigin, std::move(finish));
            return;
        }
        bool const ok = ExternalProtocolHandler::instance()->launchBoundHandler(m_info, serialized);
        if (callback)
            callback(ok);
    }

private:
    ExternalProtocolHandler::DesktopHandlerInfo m_info;
    QPointer<RavelWebViewItem> m_requesterView;
    QString m_initiatorOrigin;
    quint64 m_requesterNavGen { 0 };
    QString m_requesterSpaceId;
    bool m_requesterIsPrivate { false };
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
        QStringLiteral("filesystem"),
        QStringLiteral("devtools"),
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
        QStringLiteral("xdg-email"),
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

QSet<QString> const& shellBasenames()
{
    static QSet<QString> const kShells = {
        QStringLiteral("sh"),
        QStringLiteral("bash"),
        QStringLiteral("dash"),
        QStringLiteral("zsh"),
        QStringLiteral("fish"),
        QStringLiteral("ksh"),
        QStringLiteral("csh"),
        QStringLiteral("tcsh"),
        QStringLiteral("ash"),
        QStringLiteral("busybox"),
    };
    return kShells;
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
    if (ExternalProtocolHandler::hasControlChars(desktopId))
        return false;
    if (!desktopId.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive))
        return false;
    // Reject all path separators and traversal segments in desktop IDs.
    if (desktopId.contains(QLatin1Char('/'))
        || desktopId.contains(QLatin1Char('\\'))
        || desktopId.contains(QStringLiteral(".."))) {
        return false;
    }
    return true;
}

QString canonicalExistingFile(QString const& path)
{
    if (path.isEmpty())
        return {};
    QFileInfo const fi(path);
    if (!fi.exists() || !fi.isFile())
        return {};
    return fi.canonicalFilePath();
}

// Resolves an executable strictly via absolute path or explicit host PATH directories (NEVER CWD).
QString resolveExecutableInPathDirs(QString const& name, QStringList const& pathDirs)
{
    if (name.isEmpty() || ExternalProtocolHandler::hasControlChars(name))
        return {};

    if (name.contains(QLatin1Char('/'))) {
        if (!name.startsWith(QLatin1Char('/')))
            return {}; // Refuse relative paths resolved against CWD.
        QFileInfo const info(name);
        if (!info.exists() || !info.isFile() || !info.isExecutable())
            return {};
        return QDir::cleanPath(info.absoluteFilePath());
    }

    for (QString const& dir : pathDirs) {
        if (dir.isEmpty() || !dir.startsWith(QLatin1Char('/')))
            continue;
        QString const candidate = QDir(dir).filePath(name);
        QFileInfo const info(candidate);
        if (info.exists() && info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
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

bool isUnquotedExecReserved(QChar ch)
{
    switch (ch.unicode()) {
    case '\'':
    case '\\':
    case '>':
    case '<':
    case '~':
    case '|':
    case '&':
    case ';':
    case '$':
    case '*':
    case '?':
    case '#':
    case '(':
    case ')':
    case '`':
        return true;
    default:
        return false;
    }
}

// Desktop Entry spec Exec tokenizer (aligned with BrowserDiscovery.cpp).
// Rejects unquoted reserved characters, unclosed quotes, and field codes inside quotes.
bool parseDesktopExecTokens(QString const& rawExec, QStringList& outTokens)
{
    outTokens.clear();
    QString const unescaped = unescapeDesktopValue(rawExec).trimmed();
    if (unescaped.isEmpty() || ExternalProtocolHandler::hasControlChars(unescaped))
        return false;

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
            if (ch == QLatin1Char('\\')) {
                if (i + 1 >= unescaped.size())
                    return false;
                QChar const next = unescaped.at(i + 1);
                if (next == QLatin1Char('"') || next == QLatin1Char('`')
                    || next == QLatin1Char('$') || next == QLatin1Char('\\')) {
                    current.append(next);
                    ++i;
                    continue;
                }
                return false;
            }
            if (ch == QLatin1Char('%') && i + 1 < unescaped.size()) {
                QChar const next = unescaped.at(i + 1);
                if (next == QLatin1Char('%')) {
                    current.append(QStringLiteral("%%"));
                    ++i;
                    continue;
                }
                if (next.isLetter())
                    return false; // Field code inside quoted token -> reject.
            }
            current.append(ch);
            continue;
        }

        if (ch.isSpace()) {
            if (inToken) {
                outTokens.append(current);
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

        if (isUnquotedExecReserved(ch))
            return false;

        inToken = true;
        current.append(ch);
    }

    if (inQuotes)
        return false;
    if (inToken)
        outTokens.append(current);
    return !outTokens.isEmpty();
}

bool isEnvBasename(QString const& programPath, QString const& canonicalPath)
{
    QString const base = QFileInfo(programPath).fileName().toLower();
    QString const canonBase = QFileInfo(canonicalPath).fileName().toLower();
    return base == QStringLiteral("env") || canonBase == QStringLiteral("env");
}

// Parses strictly supported `env` wrapper options into an explicit child-environment plan
// (`-i`, `-`, `--ignore-environment`, `-u VAR`, `--unset=VAR`, `--`, and `NAME=VAL`) and
// extracts the final wrapped command token plus its remaining arguments.
// Rejects `-C`/`--chdir`, `-S`/`--split-string`, unknown flags, and missing command operands
// so Ravel can launch the canonical absolute target executable directly with zero second PATH lookup.
bool parseEnvWrapperPlan(
    QStringList const& args,
    ExternalProtocolHandler::EnvPlan& outPlan,
    QString& outCommandToken,
    QStringList& outRemainingArgs)
{
    outPlan = {};
    outPlan.active = true;
    outCommandToken.clear();
    outRemainingArgs.clear();

    bool endOfOptions = false;
    for (qsizetype i = 0; i < args.size(); ++i) {
        QString const& tok = args.at(i);
        if (!endOfOptions) {
            if (tok == QStringLiteral("--")) {
                endOfOptions = true;
                continue;
            }
            if (tok == QStringLiteral("-i") || tok == QStringLiteral("-")
                || tok == QStringLiteral("--ignore-environment")) {
                outPlan.clearEnvironment = true;
                outPlan.unsetVars.clear();
                outPlan.setVars.clear();
                continue;
            }
            if (tok == QStringLiteral("-u") || tok == QStringLiteral("--unset")) {
                if (i + 1 >= args.size())
                    return false;
                QString const var = args.at(++i);
                if (var.isEmpty() || var.contains(QLatin1Char('=')))
                    return false;
                outPlan.unsetVars.append(var);
                continue;
            }
            if (tok.startsWith(QStringLiteral("--unset="))) {
                QString const var = tok.mid(8);
                if (var.isEmpty() || var.contains(QLatin1Char('=')))
                    return false;
                outPlan.unsetVars.append(var);
                continue;
            }
            if (tok.startsWith(QStringLiteral("-u")) && tok.size() > 2) {
                QString const var = tok.mid(2);
                if (var.contains(QLatin1Char('=')))
                    return false;
                outPlan.unsetVars.append(var);
                continue;
            }
            // Refuse -S/--split-string, -C/--chdir, signal flags, and any unknown flag.
            if (tok.startsWith(QLatin1Char('-')))
                return false;
        }
        // `NAME=VALUE` assignment: valid POSIX env var name before `=`, no `/` before `=`.
        qsizetype const eq = tok.indexOf(QLatin1Char('='));
        if (eq > 0 && !tok.left(eq).contains(QLatin1Char('/'))) {
            bool validVar = true;
            for (qsizetype k = 0; k < eq; ++k) {
                ushort const u = tok.at(k).unicode();
                bool const ok = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')
                    || u == '_' || (k > 0 && u >= '0' && u <= '9');
                if (!ok) {
                    validVar = false;
                    break;
                }
            }
            if (validVar) {
                outPlan.setVars.append({ tok.left(eq), tok.mid(eq + 1) });
                continue;
            }
        }
        outCommandToken = tok;
        outRemainingArgs = args.mid(i + 1);
        return !outCommandToken.isEmpty();
    }
    return false;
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
                if (!out.removed.contains(id) && !out.defaults.contains(id))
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

void scanDefaultsListFile(
    QString const& filePath,
    QString const& targetMimeLower,
    QSet<QString> const& removed,
    QStringList& outIds)
{
    ReadFileResult const read = readRegularFileUtf8(filePath, ExternalProtocolHandler::kMaxMimeFileBytes);
    if (read.status != ReadFileStatus::Ok)
        return;

    bool inDefaults = false;
    QStringList const lines = read.content.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        QString const trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
            continue;
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            inDefaults = (trimmed == QStringLiteral("[Default Applications]"));
            continue;
        }
        if (!inDefaults)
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

bool isRavelDesktopNormId(QString const& normId)
{
    if (normId == QStringLiteral("ravel")
        || normId == QStringLiteral("ravel-shell")
        || normId.startsWith(QStringLiteral("ravel-"))) {
        return true;
    }
    for (QString const& seg : normId.split(QLatin1Char('.'), Qt::SkipEmptyParts)) {
        if (seg == QStringLiteral("ravel") || seg == QStringLiteral("ravel-shell"))
            return true;
    }
    return false;
}

bool isSelfRavelDesktop(
    QString const& desktopId,
    QString const& filePath,
    QString const& execProgram,
    QString const& canonicalExec,
    ExternalProtocolHandler::LookupEnv const& env)
{
    QString const normId = normalizeDesktopId(desktopId);
    if (!env.selfDesktopId.isEmpty() && normId == normalizeDesktopId(env.selfDesktopId))
        return true;
    if (isRavelDesktopNormId(normId))
        return true;
    if (!env.selfDesktopFile.isEmpty() && !filePath.isEmpty()) {
        QString const a = canonicalExistingFile(filePath);
        QString const b = canonicalExistingFile(env.selfDesktopFile);
        if (!a.isEmpty() && a == b)
            return true;
    }
    if (!env.selfExecutable.isEmpty() && !canonicalExec.isEmpty()) {
        QString const selfCanon = canonicalExistingFile(env.selfExecutable);
        if (!selfCanon.isEmpty() && canonicalExec == selfCanon)
            return true;
    }
    for (QString const& p : { execProgram, canonicalExec }) {
        if (p.isEmpty())
            continue;
        if (isRavelProgramBasename(QFileInfo(p).fileName()))
            return true;
    }
    return false;
}

bool hasRawWhitespace(QString const& text)
{
    for (QChar const ch : text) {
        if (ch.isSpace())
            return true;
    }
    return false;
}

bool isAsciiHexDigit(ushort u)
{
    return (u >= '0' && u <= '9')
        || (u >= 'a' && u <= 'f')
        || (u >= 'A' && u <= 'F');
}

bool isRfc3986UnreservedOrSubDelim(ushort u)
{
    if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9'))
        return true;
    switch (u) {
    case '-':
    case '.':
    case '_':
    case '~':
    case '!':
    case '$':
    case '&':
    case '\'':
    case '(':
    case ')':
    case '*':
    case '+':
    case ',':
    case ';':
    case '=':
        return true;
    default:
        return false;
    }
}

bool isRfc3986IpLiteralBody(QStringView body)
{
    if (body.isEmpty())
        return false;
    // IPvFuture: v<HEXDIG>+.<unreserved|sub-delims|:>+
    if (body.at(0) == QLatin1Char('v') || body.at(0) == QLatin1Char('V')) {
        qsizetype const dot = body.indexOf(QLatin1Char('.'));
        if (dot <= 1 || dot + 1 >= body.size())
            return false;
        for (qsizetype i = 1; i < dot; ++i) {
            if (!isAsciiHexDigit(body.at(i).unicode()))
                return false;
        }
        for (qsizetype i = dot + 1; i < body.size(); ++i) {
            ushort const u = body.at(i).unicode();
            if (!isRfc3986UnreservedOrSubDelim(u) && u != ':')
                return false;
        }
        return true;
    }
    // Strict RFC 3986 / RFC 4291 IPv6 address validation via POSIX inet_pton(AF_INET6).
    // Rejects malformed group counts (e.g. [1:2]), non-ASCII characters, and zone IDs.
    if (body.size() > 64)
        return false;
    QByteArray ascii;
    ascii.reserve(body.size());
    for (QChar const ch : body) {
        ushort const u = ch.unicode();
        if (!isAsciiHexDigit(u) && u != ':' && u != '.')
            return false;
        ascii.append(static_cast<char>(u));
    }
    in6_addr addr6 {};
    return ::inet_pton(AF_INET6, ascii.constData(), &addr6) == 1;
}

// Strict RFC 3986 URI remainder check (zero tolerant mutation): validates percent-encoding,
// allowed URI character classes, authority host (allowing RFC 3986 reg-name like `discord://-/...`
// while strictly checking IP-literals `[...]` and numeric ports), and non-empty target.
bool isValidStrictRfc3986Remainder(QString const& rawUrl, qsizetype colonPos)
{
    QStringView const rest = QStringView(rawUrl).mid(colonPos + 1);
    if (rest.isEmpty())
        return false;

    qsizetype pos = 0;
    if (rest.startsWith(QStringLiteral("//"))) {
        pos = 2;
        qsizetype authEnd = pos;
        while (authEnd < rest.size()) {
            QChar const ch = rest.at(authEnd);
            if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char('#'))
                break;
            ++authEnd;
        }
        QStringView const authority = rest.mid(pos, authEnd - pos);
        QStringView const afterAuth = rest.mid(authEnd);
        if (authority.isEmpty() && afterAuth.isEmpty())
            return false;

        qsizetype const atPos = authority.indexOf(QLatin1Char('@'));
        QStringView const userinfo = atPos >= 0 ? authority.left(atPos) : QStringView {};
        QStringView const hostPort = atPos >= 0 ? authority.mid(atPos + 1) : authority;

        for (qsizetype i = 0; i < userinfo.size(); ++i) {
            ushort const u = userinfo.at(i).unicode();
            if (u == '%') {
                if (i + 2 >= userinfo.size()
                    || !isAsciiHexDigit(userinfo.at(i + 1).unicode())
                    || !isAsciiHexDigit(userinfo.at(i + 2).unicode())) {
                    return false;
                }
                i += 2;
            } else if (!isRfc3986UnreservedOrSubDelim(u) && u != ':') {
                return false;
            }
        }

        QStringView host = hostPort;
        QStringView port;
        if (hostPort.startsWith(QLatin1Char('['))) {
            qsizetype const closeBracket = hostPort.indexOf(QLatin1Char(']'));
            if (closeBracket <= 1)
                return false;
            if (!isRfc3986IpLiteralBody(hostPort.mid(1, closeBracket - 1)))
                return false;
            QStringView const tail = hostPort.mid(closeBracket + 1);
            if (!tail.isEmpty()) {
                if (!tail.startsWith(QLatin1Char(':')))
                    return false;
                port = tail.mid(1);
            }
            host = {};
        } else {
            qsizetype const portColon = hostPort.lastIndexOf(QLatin1Char(':'));
            if (portColon >= 0) {
                host = hostPort.left(portColon);
                port = hostPort.mid(portColon + 1);
            }
            for (qsizetype i = 0; i < host.size(); ++i) {
                ushort const u = host.at(i).unicode();
                if (u == '%') {
                    if (i + 2 >= host.size()
                        || !isAsciiHexDigit(host.at(i + 1).unicode())
                        || !isAsciiHexDigit(host.at(i + 2).unicode())) {
                        return false;
                    }
                    i += 2;
                } else if (!isRfc3986UnreservedOrSubDelim(u)) {
                    return false;
                }
            }
        }

        if (!port.isEmpty()) {
            if (port.size() > 5)
                return false;
            int portVal = 0;
            for (QChar const ch : port) {
                ushort const u = ch.unicode();
                if (u < '0' || u > '9')
                    return false;
                portVal = portVal * 10 + (u - '0');
            }
            if (portVal > 65535)
                return false;
        }
        pos = authEnd;
    }

    // Validate path, query, and fragment characters strictly per RFC 3986 (no raw brackets,
    // spaces, bad % escapes, or duplicate raw `#` fragment delimiters).
    bool seenFragmentDelimiter = false;
    for (qsizetype i = pos; i < rest.size(); ++i) {
        ushort const u = rest.at(i).unicode();
        if (u == '%') {
            if (i + 2 >= rest.size()
                || !isAsciiHexDigit(rest.at(i + 1).unicode())
                || !isAsciiHexDigit(rest.at(i + 2).unicode())) {
                return false;
            }
            i += 2;
            continue;
        }
        if (u == '#') {
            if (seenFragmentDelimiter)
                return false;
            seenFragmentDelimiter = true;
            continue;
        }
        if (isRfc3986UnreservedOrSubDelim(u)
            || u == ':' || u == '@' || u == '/' || u == '?') {
            continue;
        }
        return false;
    }
    return true;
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
    if (m_tabManager) {
        if (m_tabManager->metaObject()->indexOfSignal("privateSessionReset()") >= 0)
            connect(m_tabManager, SIGNAL(privateSessionReset()), this, SLOT(onPrivateSessionReset()));
        if (m_tabManager->metaObject()->indexOfSignal("workspaceDeleted(QString)") >= 0)
            connect(m_tabManager, SIGNAL(workspaceDeleted(QString)), this, SLOT(onWorkspaceDeleted(QString)));
        if (m_tabManager->metaObject()->indexOfSignal("workspaceLeftSandbox(QString)") >= 0)
            connect(m_tabManager, SIGNAL(workspaceLeftSandbox(QString)), this, SLOT(onWorkspaceDeleted(QString)));
    }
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
                callback(adopt_ref(*new RavelExternalURLHandler(info, /*is_ladybird=*/true)));
                return;
            }
            if (!info.found || info.refusedLoopback || info.refusedShell || info.refusedMissingBinary) {
                callback(nullptr);
                return;
            }
            QPointer<RavelWebViewItem> requesterView;
            QString initiatorOrigin;
            quint64 requesterNavGen = 0;
            QString requesterSpaceId;
            bool requesterIsPrivate = false;
            if (ExternalProtocolHandler::extractScheme(serialized) == QStringLiteral("mailto")) {
                if (auto req = RavelPageView::findResolvingExternalUrlRequester(); req.has_value() && req->view) {
                    requesterView = req->view;
                    initiatorOrigin = req->initiatorOrigin;
                    requesterNavGen = req->view->navigationGeneration();
                    requesterSpaceId = req->view->workspaceId().trimmed();
                    requesterIsPrivate = req->view->isPageViewPrivate();
                }
            }
            callback(adopt_ref(*new RavelExternalURLHandler(
                info,
                /*is_ladybird=*/false,
                requesterView,
                initiatorOrigin,
                requesterNavGen,
                requesterSpaceId,
                requesterIsPrivate)));
        });
}

void ExternalProtocolHandler::grantSingleUseMailtoConfirmation(
    WebView::ExternalURLHandler const* handler,
    QString const& serializedUrl)
{
    if (!handler || serializedUrl.trimmed().isEmpty())
        return;
    singleUseMailtoConfirmations().insert(handler, serializedUrl);
}

#ifdef RAVEL_UNIT_TESTS
void ExternalProtocolHandler::exerciseMailtoEnginePathForTesting(
    DesktopHandlerInfo const& boundHandler,
    QString const& rawUrl,
    bool usePromptPath,
    RavelWebViewItem* requesterView,
    QString const& initiatorOrigin,
    std::function<void(bool)> callback) const
{
    auto cbHolder = std::make_shared<std::function<void(bool)>>(std::move(callback));
    auto finish = [cbHolder](bool ok) {
        if (cbHolder && *cbHolder)
            (*cbHolder)(ok);
    };
    QByteArray const urlUtf8 = rawUrl.toUtf8();
    auto parsedUrl = URL::Parser::basic_parse(AK::StringView { urlUtf8.constData(), static_cast<size_t>(urlUtf8.size()) });
    if (!parsedUrl.has_value()) {
        finish(false);
        return;
    }

    QPointer<RavelWebViewItem> safeReq(requesterView);
    quint64 const navGen = requesterView ? requesterView->navigationGeneration() : 0;
    QString const spaceId = requesterView ? requesterView->workspaceId().trimmed() : QString();
    bool const isPrivate = requesterView ? requesterView->isPageViewPrivate() : false;
    auto handler = adopt_ref(*new RavelExternalURLHandler(
        boundHandler,
        /*is_ladybird=*/false,
        safeReq,
        initiatorOrigin,
        navGen,
        spaceId,
        isPrivate));

    if (!usePromptPath) {
        handler->launch(*parsedUrl, [finish](bool ok) { finish(ok); });
        return;
    }

    if (!requesterView) {
        finish(false);
        return;
    }
    URL::Origin origin = URL::Origin::create_opaque();
    QByteArray const origUtf8 = initiatorOrigin.trimmed().toUtf8();
    if (auto parsedOrig = URL::Parser::basic_parse(AK::StringView { origUtf8.constData(), static_cast<size_t>(origUtf8.size()) });
        parsedOrig.has_value()) {
        origin = parsedOrig->origin();
    }
    URL::URL urlCopy = *parsedUrl;
    WebView::ExternalURLHandler const& handlerRef = *handler;
    requesterView->handleExternalUrlConfirmationRequestForTesting(
        *parsedUrl,
        origin,
        handlerRef,
        [handler = move(handler), urlCopy = move(urlCopy), finish](bool accepted) mutable {
            if (!accepted) {
                finish(false);
                return;
            }
            handler->launch(urlCopy, [finish](bool ok) { finish(ok); });
        });
}
#endif

bool ExternalProtocolHandler::requestMailtoLaunch(
    DesktopHandlerInfo const& boundHandler,
    QString const& rawUrl,
    RavelWebViewItem* requesterView,
    QString const& initiatorOrigin,
    std::function<void(bool)> callback) const
{
    auto finish = [&callback](bool ok) {
        if (callback)
            callback(ok);
    };
    if (extractScheme(rawUrl) != QStringLiteral("mailto")
        || !isAllowedExternalUrl(rawUrl)
        || initiatorOrigin.trimmed().isEmpty()
        || !boundHandler.found
        || boundHandler.refusedLoopback
        || boundHandler.refusedShell
        || boundHandler.refusedMissingBinary
        || !requesterView
        || !requesterView->isEligibleForegroundPromptSurface()) {
        finish(false);
        return false;
    }

    // Copy stable prompt metadata BEFORE moving boundHandler into the reply lambda (never pass
    // references to members of an object moved in the same full-expression).
    QString const appName = boundHandler.appName;
    QString const handlerId = boundHandler.handlerId;
    DesktopHandlerInfo infoCopy = boundHandler;
    QPointer<RavelWebViewItem> safeRequester(requesterView);
    quint64 const snapNavGen = requesterView->navigationGeneration();
    QString const snapSpace = requesterView->workspaceId().trimmed();
    bool const snapPrivate = requesterView->isPageViewPrivate();
    QString const urlCopy = rawUrl;
    auto cbHolder = std::make_shared<std::function<void(bool)>>(std::move(callback));

    requesterView->requestExternalAppConfirmation(
        urlCopy,
        initiatorOrigin,
        appName,
        handlerId,
        [safeRequester, snapNavGen, snapSpace, snapPrivate,
            infoCopy = std::move(infoCopy), urlCopy, cbHolder = std::move(cbHolder)](bool allowed) mutable {
            bool ok = false;
            if (allowed
                && safeRequester
                && safeRequester->isEligibleForegroundPromptSurface()
                && safeRequester->navigationGeneration() == snapNavGen
                && safeRequester->workspaceId().trimmed() == snapSpace
                && safeRequester->isPageViewPrivate() == snapPrivate) {
                ok = ExternalProtocolHandler::instance()->launchBoundHandler(infoCopy, urlCopy);
            }
            if (cbHolder && *cbHolder)
                (*cbHolder)(ok);
        });
    return true;
}

void ExternalProtocolHandler::detachFromWebApplication()
{
    if (WebView::Application::is_initialized())
        RavelWebApplication::the().set_external_url_handler_resolver({});
}

bool ExternalProtocolHandler::hasControlChars(QString const& text)
{
    for (QChar const ch : text) {
        ushort const u = ch.unicode();
        // Block all C0 (0x00..0x1F), DEL (0x7F), and C1 (0x80..0x9F) control characters.
        if (u < 0x20 || (u >= 0x7F && u <= 0x9F))
            return true;
    }
    return false;
}

bool ExternalProtocolHandler::isValidSchemeSyntax(QString const& scheme)
{
    if (scheme.isEmpty() || scheme.size() > kMaxSchemeLength)
        return false;
    ushort const first = scheme.at(0).unicode();
    bool const firstAlpha = (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z');
    if (!firstAlpha)
        return false;
    for (qsizetype i = 1; i < scheme.size(); ++i) {
        ushort const u = scheme.at(i).unicode();
        bool const ok = (u >= 'a' && u <= 'z')
            || (u >= 'A' && u <= 'Z')
            || (u >= '0' && u <= '9')
            || u == '+'
            || u == '.'
            || u == '-';
        if (!ok)
            return false;
    }
    return true;
}

QString ExternalProtocolHandler::normalizeScheme(QString const& rawScheme)
{
    if (!isValidSchemeSyntax(rawScheme))
        return {};
    return rawScheme.toLower();
}

bool ExternalProtocolHandler::isSingleLetterScheme(QString const& normalizedScheme)
{
    return normalizedScheme.size() == 1;
}

bool ExternalProtocolHandler::isDeniedScheme(QString const& rawScheme)
{
    QString const norm = normalizeScheme(rawScheme);
    if (norm.isEmpty())
        return true;
    if (isSingleLetterScheme(norm))
        return true;
    return deniedSchemes().contains(norm);
}

QString ExternalProtocolHandler::extractScheme(QString const& rawUrl)
{
    if (rawUrl.isEmpty() || rawUrl.size() > kMaxUrlLength || hasControlChars(rawUrl))
        return {};
    qsizetype const colon = rawUrl.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return {};
    return normalizeScheme(rawUrl.left(colon));
}

ExternalProtocolHandler::UrlClassification ExternalProtocolHandler::classifyUrl(QString const& rawUrl)
{
    if (rawUrl.isEmpty() || rawUrl.size() > kMaxUrlLength)
        return UrlClassification::Invalid;
    QByteArray const utf8 = rawUrl.toUtf8();
    if (utf8.size() > kMaxUrlLength)
        return UrlClassification::Invalid;
    if (hasControlChars(rawUrl) || hasRawWhitespace(rawUrl))
        return UrlClassification::Invalid;

    qsizetype const colon = rawUrl.indexOf(QLatin1Char(':'));
    if (colon <= 0 || colon + 1 >= rawUrl.size())
        return UrlClassification::Invalid;

    QString const scheme = normalizeScheme(rawUrl.left(colon));
    if (scheme.isEmpty())
        return UrlClassification::Invalid;

    if (isDeniedScheme(scheme))
        return UrlClassification::Denied;

    // Strict RFC 3986 URI check on the complete bounded input (no tolerant fallback or mutation).
    if (!isValidStrictRfc3986Remainder(rawUrl, colon))
        return UrlClassification::Invalid;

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

    QString const pathRaw = readEnv(QStringLiteral("PATH"));
    QString const effectivePath = pathRaw.isEmpty()
        ? QStringLiteral("/usr/local/bin:/usr/bin:/bin")
        : pathRaw;
    for (QString const& d : effectivePath.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (d.startsWith(QLatin1Char('/')) && !env.pathDirs.contains(d))
            env.pathDirs.append(d);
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

    env.selfExecutable = QCoreApplication::applicationFilePath();

    QString const launchedFile = readEnv(QStringLiteral("GIO_LAUNCHED_DESKTOP_FILE"));
    QString const launchedPidStr = readEnv(QStringLiteral("GIO_LAUNCHED_DESKTOP_FILE_PID"));
    bool pidOk = false;
    qint64 const launchedPid = launchedPidStr.toLongLong(&pidOk);
    if (!launchedFile.isEmpty() && pidOk && launchedPid == static_cast<qint64>(::getpid()))
        env.selfDesktopFile = launchedFile;

    return env;
}

bool ExternalProtocolHandler::isShellProgram(QString const& programToken)
{
    QString const trimmed = programToken.trimmed();
    if (trimmed.isEmpty())
        return false;
    QString const base = QFileInfo(trimmed).fileName().toLower();
    if (shellBasenames().contains(base))
        return true;
    if (trimmed.startsWith(QLatin1Char('/'))) {
        QString const canon = canonicalExistingFile(trimmed);
        if (!canon.isEmpty() && shellBasenames().contains(QFileInfo(canon).fileName().toLower()))
            return true;
    }
    return false;
}

bool ExternalProtocolHandler::isLoopbackDesktopId(QString const& desktopId, QString const& selfDesktopId)
{
    QString const norm = normalizeDesktopId(desktopId);
    if (norm.isEmpty())
        return false;
    if (!selfDesktopId.isEmpty() && norm == normalizeDesktopId(selfDesktopId))
        return true;
    if (isRavelDesktopNormId(norm))
        return true;
    if (dispatcherBasenames().contains(norm))
        return true;
    qsizetype const lastDot = norm.lastIndexOf(QLatin1Char('.'));
    if (lastDot >= 0 && dispatcherBasenames().contains(norm.mid(lastDot + 1)))
        return true;
    return false;
}

bool ExternalProtocolHandler::isLoopbackOrDispatcherProgram(QString const& programToken, QString const& selfExecutable)
{
    QString const trimmed = programToken.trimmed();
    if (trimmed.isEmpty())
        return false;
    QString const base = QFileInfo(trimmed).fileName().toLower();
    if (isRavelProgramBasename(base) || dispatcherBasenames().contains(base))
        return true;
    if (trimmed.startsWith(QLatin1Char('/'))) {
        QString const canon = canonicalExistingFile(trimmed);
        if (!canon.isEmpty()) {
            QString const canonBase = QFileInfo(canon).fileName().toLower();
            if (isRavelProgramBasename(canonBase) || dispatcherBasenames().contains(canonBase))
                return true;
            if (!selfExecutable.isEmpty()) {
                QString const selfCanon = canonicalExistingFile(selfExecutable);
                if (!selfCanon.isEmpty() && canon == selfCanon)
                    return true;
            }
        }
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
        // Strip bidi control overrides (including U+061C ALM) so an adversarial .desktop Name= cannot spoof UI text.
        if ((u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069)
            || u == 0x200E || u == 0x200F || u == 0x061C)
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
    QString const fallback = normalizeScheme(fallbackScheme.trimmed());
    return !fallback.isEmpty() ? fallback : QStringLiteral("external app");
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

QString ExternalProtocolHandler::makeHandlerId(QString const& desktopId, QString const& canonicalExecutable)
{
    if (desktopId.isEmpty() || canonicalExecutable.isEmpty())
        return {};
    return QStringLiteral("desktop:") + desktopId.trimmed() + QLatin1Char(':') + canonicalExecutable;
}

int ExternalProtocolHandler::countUrlPlaceholders(QStringList const& argTemplate)
{
    int count = 0;
    for (QString const& tok : argTemplate) {
        if (tok == QStringLiteral("%u") || tok == QStringLiteral("%U")
            || tok == QStringLiteral("%f") || tok == QStringLiteral("%F")) {
            ++count;
            continue;
        }
        for (qsizetype i = 0; i < tok.size(); ++i) {
            if (tok.at(i) == QLatin1Char('%') && i + 1 < tok.size()) {
                QChar const code = tok.at(i + 1);
                if (code == QLatin1Char('%')) {
                    ++i;
                    continue;
                }
                if (code == QLatin1Char('u') || code == QLatin1Char('U')
                    || code == QLatin1Char('f') || code == QLatin1Char('F')) {
                    ++count;
                    ++i;
                }
            }
        }
    }
    return count;
}

QStringList ExternalProtocolHandler::expandDesktopArgTemplate(
    QStringList const& argTemplate,
    QString const& exactUrl,
    QString const& appName,
    QString const& desktopFilePath,
    bool* okOut)
{
    if (countUrlPlaceholders(argTemplate) > 1) {
        if (okOut)
            *okOut = false;
        return {};
    }
    if (okOut)
        *okOut = true;

    QStringList out;
    bool urlInserted = false;

    for (QString const& tok : argTemplate) {
        if (tok == QStringLiteral("%u") || tok == QStringLiteral("%U")
            || tok == QStringLiteral("%f") || tok == QStringLiteral("%F")) {
            out.append(exactUrl);
            urlInserted = true;
            continue;
        }
        if (tok == QStringLiteral("%i")
            || tok == QStringLiteral("%d") || tok == QStringLiteral("%D")
            || tok == QStringLiteral("%n") || tok == QStringLiteral("%N")
            || tok == QStringLiteral("%v") || tok == QStringLiteral("%m")) {
            continue;
        }
        if (tok == QStringLiteral("%c")) {
            if (!appName.isEmpty())
                out.append(appName);
            continue;
        }
        if (tok == QStringLiteral("%k")) {
            if (!desktopFilePath.isEmpty())
                out.append(desktopFilePath);
            continue;
        }

        QString expanded;
        expanded.reserve(tok.size());
        for (qsizetype i = 0; i < tok.size(); ++i) {
            QChar const ch = tok.at(i);
            if (ch == QLatin1Char('%') && i + 1 < tok.size()) {
                QChar const code = tok.at(i + 1);
                if (code == QLatin1Char('%')) {
                    expanded.append(QLatin1Char('%'));
                    ++i;
                    continue;
                }
                if (code == QLatin1Char('u') || code == QLatin1Char('U')
                    || code == QLatin1Char('f') || code == QLatin1Char('F')) {
                    expanded.append(exactUrl);
                    urlInserted = true;
                    ++i;
                    continue;
                }
                if (code == QLatin1Char('c')) {
                    expanded.append(appName);
                    ++i;
                    continue;
                }
                if (code == QLatin1Char('k')) {
                    expanded.append(desktopFilePath);
                    ++i;
                    continue;
                }
                if (code == QLatin1Char('i') || code == QLatin1Char('d') || code == QLatin1Char('D')
                    || code == QLatin1Char('n') || code == QLatin1Char('N')
                    || code == QLatin1Char('v') || code == QLatin1Char('m')) {
                    ++i;
                    continue;
                }
            }
            expanded.append(ch);
        }
        out.append(expanded);
    }

    if (!urlInserted)
        out.append(exactUrl);
    return out;
}

ExternalProtocolHandler::DesktopHandlerInfo ExternalProtocolHandler::parseDesktopContent(
    QString const& content,
    QString const& filePath,
    QString const& desktopId,
    QString const& scheme,
    LookupEnv const& env)
{
    DesktopHandlerInfo info;
    info.scheme = normalizeScheme(scheme);
    info.desktopId = desktopId;
    info.desktopFilePath = filePath;

    QMap<QString, QString> const fields = parseDesktopEntrySection(content);
    if (fields.value(QStringLiteral("Hidden")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
        return info;
    if (fields.value(QStringLiteral("Type")) != QStringLiteral("Application"))
        return info;
    if (fields.value(QStringLiteral("Terminal")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
        return info;

    // Resolve human-friendly display name first (used for self/error metadata too).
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
    info.appName = sanitizeDisplayName(unescapeDesktopValue(name), info.scheme);

    // TryExec availability check against explicit host PATH (never CWD).
    QString const tryExec = fields.value(QStringLiteral("TryExec")).trimmed();
    if (!tryExec.isEmpty() && resolveExecutableInPathDirs(tryExec, env.pathDirs).isEmpty()) {
        info.refusedMissingBinary = true;
        return info;
    }

    QStringList execTokens;
    if (!parseDesktopExecTokens(fields.value(QStringLiteral("Exec")), execTokens))
        return info;

    // Count URL placeholders across the ENTIRE Exec= token list before peeling any wrapper
    // operands so entries like `env LABEL=%u app %U` are rejected up front.
    if (countUrlPlaceholders(execTokens) > 1) {
        info.refusedDuplicateUrlPlaceholder = true;
        return info;
    }

    QString const rawProgram = execTokens.first();
    QStringList const argTemplate = execTokens.mid(1);
    QString const resolvedProgram = resolveExecutableInPathDirs(rawProgram, env.pathDirs);
    if (resolvedProgram.isEmpty()) {
        info.refusedMissingBinary = true;
        return info;
    }
    QString const canonicalProgram = canonicalExistingFile(resolvedProgram);
    if (canonicalProgram.isEmpty()) {
        info.refusedMissingBinary = true;
        return info;
    }

    QString suppliedProgram = resolvedProgram;
    QString effectiveCanonical = canonicalProgram;
    QStringList effectiveArgs = argTemplate;
    EnvPlan envPlan;

    // For `env` wrappers: peel only explicitly supported env options into an explicit child
    // environment plan, reject URL field codes inside wrapper operands, refuse nested wrappers,
    // resolve the wrapped binary ONCE to its canonical absolute path, and validate BOTH the
    // supplied command name (before symlink deref) AND the canonical target against refusal lists!
    if (isEnvBasename(resolvedProgram, canonicalProgram)) {
        QString wrappedToken;
        QStringList remainingArgs;
        if (!parseEnvWrapperPlan(argTemplate, envPlan, wrappedToken, remainingArgs)) {
            info.refusedShell = true;
            return info;
        }
        // Reject URL placeholders anywhere inside env wrapper operands or the command token itself.
        QStringList wrapperOperands { wrappedToken };
        for (QString const& u : envPlan.unsetVars)
            wrapperOperands.append(u);
        for (auto const& kv : envPlan.setVars) {
            wrapperOperands.append(kv.first);
            wrapperOperands.append(kv.second);
        }
        if (countUrlPlaceholders(wrapperOperands) > 0) {
            info.refusedDuplicateUrlPlaceholder = true;
            return info;
        }
        QString const resolvedWrapped = resolveExecutableInPathDirs(wrappedToken, env.pathDirs);
        if (resolvedWrapped.isEmpty()) {
            info.refusedMissingBinary = true;
            return info;
        }
        QString const canonicalWrapped = canonicalExistingFile(resolvedWrapped);
        if (canonicalWrapped.isEmpty()) {
            info.refusedMissingBinary = true;
            return info;
        }
        // Refuse nested `env env ...` wrappers.
        if (isEnvBasename(resolvedWrapped, canonicalWrapped)) {
            info.refusedShell = true;
            return info;
        }
        suppliedProgram = resolvedWrapped;
        effectiveCanonical = canonicalWrapped;
        effectiveArgs = remainingArgs;
    }

    if (isShellProgram(suppliedProgram) || isShellProgram(effectiveCanonical)) {
        info.refusedShell = true;
        return info;
    }

    bool const selfRavel = isSelfRavelDesktop(desktopId, filePath, suppliedProgram, effectiveCanonical, env);
    if (selfRavel
        || isLoopbackDesktopId(desktopId, env.selfDesktopId)
        || isLoopbackOrDispatcherProgram(suppliedProgram, env.selfExecutable)
        || isLoopbackOrDispatcherProgram(effectiveCanonical, env.selfExecutable)) {
        info.refusedLoopback = true;
        info.isSelfRavel = selfRavel;
        return info;
    }

    // Keep suppliedProgram (to detect TOCTOU symlink swaps and preserve supplied basename checks)
    // alongside canonicalExecutable, while launchBoundHandler spawns canonicalExecutable directly.
    info.execProgram = suppliedProgram;
    info.canonicalExecutable = effectiveCanonical;
    info.argTemplate = effectiveArgs;
    info.envPlan = envPlan;

    // Bind identity to the desktop ID AND the effective canonical executable so a wrapper
    // symlink/default swap cannot silently transfer approval to a different binary.
    info.handlerId = makeHandlerId(desktopId, effectiveCanonical);
    info.found = true;
    return info;
}

ExternalProtocolHandler::DesktopHandlerInfo ExternalProtocolHandler::resolveHandlerInEnv(
    QString const& rawScheme,
    LookupEnv const& env)
{
    QString const scheme = normalizeScheme(rawScheme);
    if (scheme.isEmpty() || isDeniedScheme(scheme))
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
            refused.isSelfRavel = isSelfRavelDesktop(desktopId, {}, {}, {}, env);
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

    bool sawMissingBinary = false;
    auto noteCandidate = [&](DesktopHandlerInfo const& res) {
        if (res.refusedMissingBinary)
            sawMissingBinary = true;
    };

    // 1. Explicit [Default Applications] from mimeapps.list (respecting higher-priority removals).
    for (QString const& id : entries.defaults) {
        if (entries.removed.contains(id))
            continue;
        DesktopHandlerInfo res = tryDesktopId(id);
        noteCandidate(res);
        if (res.found || res.refusedLoopback || res.refusedShell || res.refusedDuplicateUrlPlaceholder)
            return res;
    }

    // 2. Legacy/distro defaults.list in $dataDir/applications/defaults.list.
    QStringList defaultsListIds;
    for (QString const& dataDir : env.dataDirs) {
        if (dataDir.isEmpty())
            continue;
        scanDefaultsListFile(
            QDir(dataDir).filePath(QStringLiteral("applications/defaults.list")),
            targetMime,
            entries.removed,
            defaultsListIds);
    }
    for (QString const& id : defaultsListIds) {
        DesktopHandlerInfo res = tryDesktopId(id);
        noteCandidate(res);
        if (res.found || res.refusedLoopback || res.refusedShell || res.refusedDuplicateUrlPlaceholder)
            return res;
    }

    // 3. [Added Associations] from mimeapps.list.
    for (QString const& id : entries.added) {
        if (entries.removed.contains(id))
            continue;
        DesktopHandlerInfo res = tryDesktopId(id);
        noteCandidate(res);
        if (res.found || res.refusedLoopback || res.refusedShell || res.refusedDuplicateUrlPlaceholder)
            return res;
    }

    // 4. applications/mimeinfo.cache ([MIME Cache]).
    QStringList cachedIds;
    for (QString const& dataDir : env.dataDirs) {
        if (dataDir.isEmpty())
            continue;
        QString const cacheFile = QDir(dataDir).filePath(QStringLiteral("applications/mimeinfo.cache"));
        scanMimeInfoCacheFile(cacheFile, targetMime, entries.removed, cachedIds);
    }
    for (QString const& id : cachedIds) {
        DesktopHandlerInfo res = tryDesktopId(id);
        noteCandidate(res);
        if (res.found || res.refusedLoopback || res.refusedShell || res.refusedDuplicateUrlPlaceholder)
            return res;
    }

    // 5. Fallback scan of .desktop files in $dataDir/applications/ declaring MimeType=x-scheme-handler/<scheme>.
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
            noteCandidate(res);
            if (res.found || res.refusedLoopback || res.refusedShell || res.refusedDuplicateUrlPlaceholder)
                return res;
        }
    }

    if (sawMissingBinary) {
        DesktopHandlerInfo missing;
        missing.scheme = scheme;
        missing.refusedMissingBinary = true;
        return missing;
    }
    return {};
}

ExternalProtocolHandler::DesktopHandlerInfo ExternalProtocolHandler::resolveForUrl(QString const& rawUrl) const
{
    auto observe = [&](QString const& scheme, ResolutionOutcome outcome) {
        if (m_resolutionObserverForTesting)
            m_resolutionObserverForTesting(scheme, outcome);
    };
    auto observeInfo = [&](QString const& scheme, DesktopHandlerInfo const& info) {
        if (info.found)
            observe(scheme, ResolutionOutcome::Resolved);
        else if (info.refusedLoopback)
            observe(scheme, ResolutionOutcome::RefusedLoopback);
        else if (info.refusedShell)
            observe(scheme, ResolutionOutcome::RefusedShell);
        else if (info.refusedDuplicateUrlPlaceholder)
            observe(scheme, ResolutionOutcome::RefusedDuplicatePlaceholder);
        else if (info.refusedMissingBinary)
            observe(scheme, ResolutionOutcome::RefusedMissingBinary);
        else
            observe(scheme, ResolutionOutcome::NoHandler);
    };

    UrlClassification const cls = classifyUrl(rawUrl);
    if (cls != UrlClassification::Allowed) {
        observe(extractScheme(rawUrl), cls == UrlClassification::Denied ? ResolutionOutcome::Denied : ResolutionOutcome::Invalid);
        return {};
    }
    QString const scheme = extractScheme(rawUrl);
    if (scheme.isEmpty()) {
        observe(QString(), ResolutionOutcome::Invalid);
        return {};
    }

    LookupEnv const env = m_lookupEnvOverrideForTesting.has_value()
        ? *m_lookupEnvOverrideForTesting
        : systemLookupEnv();

    if (m_lookupHookForTesting) {
        DesktopHandlerInfo info = m_lookupHookForTesting(scheme);
        info.scheme = scheme;
        if (!info.found && !info.refusedLoopback && !info.refusedShell) {
            observeInfo(scheme, info);
            return {};
        }
        if (info.canonicalExecutable.isEmpty() && !info.execProgram.isEmpty())
            info.canonicalExecutable = canonicalExistingFile(info.execProgram);
        if (isShellProgram(info.execProgram) || isShellProgram(info.canonicalExecutable)) {
            info.found = false;
            info.refusedShell = true;
            observeInfo(scheme, info);
            return info;
        }
        bool const selfRavel = info.isSelfRavel
            || isSelfRavelDesktop(info.desktopId, info.desktopFilePath, info.execProgram, info.canonicalExecutable, env);
        if (info.refusedLoopback
            || selfRavel
            || isLoopbackDesktopId(info.desktopId, env.selfDesktopId)
            || isLoopbackOrDispatcherProgram(info.execProgram, env.selfExecutable)
            || isLoopbackOrDispatcherProgram(info.canonicalExecutable, env.selfExecutable)) {
            info.found = false;
            info.refusedLoopback = true;
            info.isSelfRavel = selfRavel;
            observeInfo(scheme, info);
            return info;
        }
        if (info.handlerId.isEmpty()) {
            QString const idTarget = !info.canonicalExecutable.isEmpty() ? info.canonicalExecutable : info.execProgram;
            info.handlerId = makeHandlerId(info.desktopId, idTarget);
        }
        info.appName = sanitizeDisplayName(info.appName, scheme);
        observeInfo(scheme, info);
        return info;
    }

    DesktopHandlerInfo const res = resolveHandlerInEnv(scheme, env);
    observeInfo(scheme, res);
    return res;
}

bool ExternalProtocolHandler::launchBoundHandler(DesktopHandlerInfo const& boundHandler, QString const& rawUrl) const
{
    ++m_launchAttemptCountForTesting;
    if (!isAllowedExternalUrl(rawUrl))
        return false;
    if (!boundHandler.found || boundHandler.refusedLoopback || boundHandler.refusedShell
        || boundHandler.refusedMissingBinary || boundHandler.refusedDuplicateUrlPlaceholder) {
        return false;
    }
    if (boundHandler.execProgram.isEmpty() || boundHandler.canonicalExecutable.isEmpty()
        || boundHandler.handlerId.isEmpty()) {
        return false;
    }

    // Bind the launch URL's normalized scheme strictly to the validated non-empty handler scheme.
    QString const urlScheme = extractScheme(rawUrl);
    QString const handlerScheme = normalizeScheme(boundHandler.scheme);
    if (urlScheme.isEmpty() || handlerScheme.isEmpty() || isDeniedScheme(handlerScheme) || urlScheme != handlerScheme)
        return false;

    LookupEnv const env = m_lookupEnvOverrideForTesting.has_value()
        ? *m_lookupEnvOverrideForTesting
        : systemLookupEnv();

    // Re-verify the bound executable right before spawn (prevents TOCTOU symlink/binary swap).
    QFileInfo const execInfo(boundHandler.execProgram);
    if (!execInfo.exists() || !execInfo.isFile() || !execInfo.isExecutable())
        return false;
    QString const currentCanonical = execInfo.canonicalFilePath();
    if (currentCanonical.isEmpty() || currentCanonical != boundHandler.canonicalExecutable)
        return false;

    // Never execute `env` as a launch wrapper; wrapped handlers always resolve directly to
    // their canonical absolute target executable with an explicit child environment.
    if (isEnvBasename(boundHandler.execProgram, currentCanonical)
        || isShellProgram(boundHandler.execProgram)
        || isShellProgram(currentCanonical)) {
        return false;
    }
    if (isSelfRavelDesktop(boundHandler.desktopId, boundHandler.desktopFilePath, boundHandler.execProgram, currentCanonical, env)
        || isLoopbackDesktopId(boundHandler.desktopId, env.selfDesktopId)
        || isLoopbackOrDispatcherProgram(boundHandler.execProgram, env.selfExecutable)
        || isLoopbackOrDispatcherProgram(currentCanonical, env.selfExecutable)) {
        return false;
    }
    if (makeHandlerId(boundHandler.desktopId, currentCanonical) != boundHandler.handlerId)
        return false;

    // Pass the exact validated URL as a single argv token (reject duplicate placeholders).
    bool argsOk = false;
    QStringList const expandedArgs = expandDesktopArgTemplate(
        boundHandler.argTemplate,
        rawUrl,
        boundHandler.appName,
        boundHandler.desktopFilePath,
        &argsOk);
    if (!argsOk)
        return false;

    if (m_launchHookForTesting)
        return m_launchHookForTesting(currentCanonical, expandedArgs);

    if (boundHandler.envPlan.active) {
        QProcessEnvironment childEnv = boundHandler.envPlan.clearEnvironment
            ? QProcessEnvironment()
            : (HostEnvironment::changed() ? HostEnvironment::forHostPrograms() : QProcessEnvironment::systemEnvironment());
        for (QString const& var : boundHandler.envPlan.unsetVars)
            childEnv.remove(var);
        for (auto const& kv : boundHandler.envPlan.setVars)
            childEnv.insert(kv.first, kv.second);
        return HostEnvironment::startDetachedExternalApp(currentCanonical, expandedArgs, QString(), &childEnv);
    }

    return HostEnvironment::startDetachedExternalApp(currentCanonical, expandedArgs);
}

ExternalProtocolHandler::DesktopHandlerInfo ExternalProtocolHandler::handlerInfoFromEngineHandler(
    WebView::ExternalURLHandler const& handler,
    QString const& fallbackScheme)
{
    auto it = boundHandlerRegistry().constFind(&handler);
    if (it != boundHandlerRegistry().constEnd())
        return it.value();

    DesktopHandlerInfo fallback;
    fallback.scheme = normalizeScheme(fallbackScheme);
    fallback.appName = sanitizeDisplayName(qstring_from_ak_string(handler.application_name()), fallback.scheme);
    return fallback;
}

QString ExternalProtocolHandler::normalizeOriginKey(QString const& rawOriginOrUrl)
{
    QString const trimmed = rawOriginOrUrl.trimmed();
    if (trimmed.isEmpty() || hasControlChars(trimmed) || hasRawWhitespace(trimmed))
        return {};
    QUrl const url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    // Preserve exact serialized host (including trailing dots and `www.`) so distinct origins
    // never collide in permission storage or display.
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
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

QString ExternalProtocolHandler::displayOriginForPrompt(QString const& rawOriginOrUrl)
{
    // Shows unambiguous scheme://host[:port] (preserving http vs https, www., and non-default
    // ports) with zero path, query, fragment, or userinfo.
    return normalizeOriginKey(rawOriginOrUrl);
}

QString ExternalProtocolHandler::normalizeSiteBucket(QString const& rawHostOrUrl)
{
    QString candidate = rawHostOrUrl.trimmed();
    if (candidate.isEmpty() || hasControlChars(candidate))
        return {};
    if (candidate.contains(QStringLiteral("://"))) {
        QUrl const u(candidate, QUrl::StrictMode);
        if (!u.isValid())
            return {};
        candidate = u.host(QUrl::FullyEncoded);
    }
    QString host = candidate.trimmed().toLower();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() > 2)
        host = host.mid(1, host.size() - 2);
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty())
        return {};
    if (!host.contains(QLatin1Char(':'))) {
        QByteArray const ace = QUrl::toAce(host);
        if (!ace.isEmpty())
            host = QString::fromLatin1(ace).toLower();
    }
    if (host.startsWith(QStringLiteral("www.")) && host.size() > 4)
        host = host.mid(4);
    return host;
}

QString ExternalProtocolHandler::siteBucketForOrigin(QString const& normalizedOrigin)
{
    return normalizeSiteBucket(normalizedOrigin);
}

QString ExternalProtocolHandler::permissionPrefKey(QString const& normalizedOrigin, QString const& scheme)
{
    return QString::fromLatin1(kPermissionPrefix) + normalizedOrigin + QLatin1Char('|') + scheme;
}

QString ExternalProtocolHandler::formatPromptText(
    QString const& originOrUrl,
    QString const& appName,
    QString const& scheme)
{
    QString const origin = displayOriginForPrompt(originOrUrl);
    QString const cleanApp = sanitizeDisplayName(appName, scheme);
    QString const normScheme = normalizeScheme(scheme.trimmed());
    QString const target = !normScheme.isEmpty()
        ? QStringLiteral("%1 (%2://)").arg(cleanApp, normScheme)
        : cleanApp;
    if (origin.isEmpty())
        return QStringLiteral("This page wants to open %1").arg(target);
    return QStringLiteral("%1 wants to open %2").arg(origin, target);
}

QString ExternalProtocolHandler::formatPrimaryButtonText(QString const& appName)
{
    return QStringLiteral("Open %1").arg(sanitizeDisplayName(appName));
}

QString ExternalProtocolHandler::formatAlwaysAllowText(
    QString const& originOrUrl,
    QString const& appName,
    QString const& scheme)
{
    QString const origin = displayOriginForPrompt(originOrUrl);
    if (origin.isEmpty())
        return {};
    QString const cleanApp = sanitizeDisplayName(appName, scheme);
    QString const normScheme = normalizeScheme(scheme.trimmed());
    QString const target = !normScheme.isEmpty()
        ? QStringLiteral("%1 (%2://)").arg(cleanApp, normScheme)
        : cleanApp;
    return QStringLiteral("Always allow %1 to open %2").arg(origin, target);
}

QString ExternalProtocolHandler::redactUrlForLog(QString const& rawUrl)
{
    QString const scheme = extractScheme(rawUrl);
    if (scheme.isEmpty())
        return QStringLiteral("<invalid-url>");
    return scheme + QStringLiteral("://<redacted>");
}

QString ExternalProtocolHandler::privatePermissionKey(
    QString const& spaceId,
    QString const& normalizedOrigin,
    QString const& scheme) const
{
    return spaceId + QLatin1Char('|') + normalizedOrigin + QLatin1Char('|') + scheme;
}

QString ExternalProtocolHandler::normalMemoryPermissionKey(
    QString const& normalizedOrigin,
    QString const& scheme) const
{
    return normalizedOrigin + QLatin1Char('|') + scheme;
}

bool ExternalProtocolHandler::isAlwaysAllowed(
    QString const& originOrUrl,
    QString const& scheme,
    QString const& handlerId,
    bool isPrivate,
    QString const& spaceId) const
{
    ++m_permissionLookupCountForTesting;
    QString const origin = normalizeOriginKey(originOrUrl);
    QString const cleanScheme = normalizeScheme(scheme.trimmed());
    QString const cleanHandler = handlerId.trimmed();
    if (origin.isEmpty() || cleanScheme.isEmpty() || isDeniedScheme(cleanScheme)
        || cleanScheme == QStringLiteral("mailto") || cleanHandler.isEmpty()) {
        return false;
    }

    if (isPrivate) {
        QString const cleanSpace = spaceId.trimmed();
        if (cleanSpace.isEmpty())
            return false; // Fail closed: never share private grants without a Space scope.
        return m_privateAllowed.value(privatePermissionKey(cleanSpace, origin, cleanScheme)) == cleanHandler;
    }

    if (!m_sitePrefsStore)
        return m_memoryAllowed.value(normalMemoryPermissionKey(origin, cleanScheme)) == cleanHandler;

    QString const bucket = siteBucketForOrigin(origin);
    if (bucket.isEmpty())
        return false;
    QVariant value;
    QMetaObject::invokeMethod(m_sitePrefsStore.data(), "sitePref", Qt::DirectConnection,
        Q_RETURN_ARG(QVariant, value),
        Q_ARG(QString, bucket),
        Q_ARG(QString, permissionPrefKey(origin, cleanScheme)),
        Q_ARG(QVariant, QVariant()));
    return value.toString() == cleanHandler;
}

void ExternalProtocolHandler::setAlwaysAllowed(
    QString const& originOrUrl,
    QString const& scheme,
    QString const& handlerId,
    bool isPrivate,
    QString const& spaceId,
    bool allowed)
{
    QString const origin = normalizeOriginKey(originOrUrl);
    QString const cleanScheme = normalizeScheme(scheme.trimmed());
    QString const cleanHandler = handlerId.trimmed();
    if (origin.isEmpty() || cleanScheme.isEmpty() || isDeniedScheme(cleanScheme)
        || cleanScheme == QStringLiteral("mailto")) {
        return;
    }
    if (allowed && cleanHandler.isEmpty())
        return;

    if (isPrivate) {
        QString const cleanSpace = spaceId.trimmed();
        if (cleanSpace.isEmpty())
            return; // Fail closed: refuse unscoped private grants.
        QString const key = privatePermissionKey(cleanSpace, origin, cleanScheme);
        if (allowed) {
            if (m_privateAllowed.value(key) == cleanHandler)
                return;
            m_privateAllowed.insert(key, cleanHandler);
        } else {
            if (m_privateAllowed.remove(key) == 0)
                return;
        }
        ++m_permissionsRevision;
        emit permissionsChanged();
        return;
    }

    if (!m_sitePrefsStore) {
        QString const key = normalMemoryPermissionKey(origin, cleanScheme);
        if (allowed) {
            if (m_memoryAllowed.value(key) == cleanHandler)
                return;
            m_memoryAllowed.insert(key, cleanHandler);
        } else {
            if (m_memoryAllowed.remove(key) == 0)
                return;
        }
        ++m_permissionsRevision;
        emit permissionsChanged();
        return;
    }

    QString const bucket = siteBucketForOrigin(origin);
    if (bucket.isEmpty())
        return;
    QString const prefKey = permissionPrefKey(origin, cleanScheme);
    if (allowed) {
        if (isAlwaysAllowed(origin, cleanScheme, cleanHandler, false, QString()))
            return;
        QMetaObject::invokeMethod(m_sitePrefsStore.data(), "setSitePref", Qt::DirectConnection,
            Q_ARG(QString, bucket),
            Q_ARG(QString, prefKey),
            Q_ARG(QVariant, QVariant(cleanHandler)));
    } else {
        QMetaObject::invokeMethod(m_sitePrefsStore.data(), "removeSitePref", Qt::DirectConnection,
            Q_ARG(QString, bucket),
            Q_ARG(QString, prefKey));
    }

    ++m_permissionsRevision;
    emit permissionsChanged();
}

bool ExternalProtocolHandler::resetSitePermissions(
    QString const& siteKey,
    bool isPrivate,
    QString const& spaceId)
{
    QString const bucket = normalizeSiteBucket(siteKey);
    if (bucket.isEmpty())
        return true;

    if (isPrivate) {
        QString const cleanSpace = spaceId.trimmed();
        if (cleanSpace.isEmpty())
            return true; // Fail closed: never wipe other Private Spaces' grants.
        QString const prefix = cleanSpace + QLatin1Char('|');
        for (auto it = m_privateAllowed.begin(); it != m_privateAllowed.end();) {
            if (it.key().startsWith(prefix)) {
                QString const rest = it.key().mid(prefix.size());
                qsizetype const sep = rest.indexOf(QLatin1Char('|'));
                QString const origin = sep > 0 ? rest.left(sep) : QString();
                if (siteBucketForOrigin(origin) == bucket) {
                    it = m_privateAllowed.erase(it);
                    continue;
                }
            }
            ++it;
        }
        ++m_permissionsRevision;
        emit permissionsChanged();
        return true;
    }

    if (!m_sitePrefsStore) {
        for (auto it = m_memoryAllowed.begin(); it != m_memoryAllowed.end();) {
            qsizetype const sep = it.key().indexOf(QLatin1Char('|'));
            QString const origin = sep > 0 ? it.key().left(sep) : QString();
            if (siteBucketForOrigin(origin) == bucket)
                it = m_memoryAllowed.erase(it);
            else
                ++it;
        }
        ++m_permissionsRevision;
        emit permissionsChanged();
        return true;
    }

    QStringList keys;
    QMetaObject::invokeMethod(m_sitePrefsStore.data(), "sitePrefKeys", Qt::DirectConnection,
        Q_RETURN_ARG(QStringList, keys),
        Q_ARG(QString, bucket));
    bool removedAny = false;
    for (QString const& prefKey : keys) {
        if (prefKey.startsWith(QString::fromLatin1(kPermissionPrefix))) {
            QMetaObject::invokeMethod(m_sitePrefsStore.data(), "removeSitePref", Qt::DirectConnection,
                Q_ARG(QString, bucket),
                Q_ARG(QString, prefKey));
            removedAny = true;
        }
    }

    ++m_permissionsRevision;
    emit permissionsChanged();

    // Flush durably to disk when persistence is enabled, surfacing any save failure.
    bool const persistenceOn = m_sitePrefsStore->property("persistenceEnabled").toBool();
    if (removedAny && persistenceOn) {
        bool saved = false;
        QMetaObject::invokeMethod(m_sitePrefsStore.data(), "saveNow", Qt::DirectConnection,
            Q_RETURN_ARG(bool, saved));
        if (!saved) {
            emit revocationSaveFailed(QStringLiteral("Couldn't save the updated app permissions to disk."));
            return false;
        }
    }
    return true;
}

void ExternalProtocolHandler::clearPrivatePermissionsForSpace(QString const& spaceId)
{
    QString const cleanSpace = spaceId.trimmed();
    if (cleanSpace.isEmpty() || m_privateAllowed.isEmpty())
        return;
    QString const prefix = cleanSpace + QLatin1Char('|');
    bool changed = false;
    for (auto it = m_privateAllowed.begin(); it != m_privateAllowed.end();) {
        if (it.key().startsWith(prefix)) {
            it = m_privateAllowed.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) {
        ++m_permissionsRevision;
        emit permissionsChanged();
    }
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

void ExternalProtocolHandler::onWorkspaceDeleted(QString const& workspaceId)
{
    clearPrivatePermissionsForSpace(workspaceId);
}

void ExternalProtocolHandler::setLookupEnvOverrideForTesting(std::optional<LookupEnv> env)
{
    m_lookupEnvOverrideForTesting = std::move(env);
}

void ExternalProtocolHandler::setHandlerLookupHookForTesting(HandlerLookupHook hook)
{
    m_lookupHookForTesting = std::move(hook);
}

void ExternalProtocolHandler::setProcessLaunchHookForTesting(ProcessLaunchHook hook)
{
    m_launchHookForTesting = std::move(hook);
}

void ExternalProtocolHandler::setResolutionObserverForTesting(ResolutionObserverHook hook)
{
    m_resolutionObserverForTesting = std::move(hook);
}

void ExternalProtocolHandler::resetForTesting()
{
    m_privateAllowed.clear();
    m_memoryAllowed.clear();
    m_lookupEnvOverrideForTesting.reset();
    m_lookupHookForTesting = {};
    m_launchHookForTesting = {};
    m_resolutionObserverForTesting = {};
    m_launchAttemptCountForTesting = 0;
    m_permissionLookupCountForTesting = 0;
    ++m_permissionsRevision;
    emit permissionsChanged();
}

} // namespace Ravel
