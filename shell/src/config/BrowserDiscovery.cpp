#include "config/BrowserDiscovery.h"

#include "config/SafeFileRead.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMap>
#include <QProcess>
#include <QSet>

#include <algorithm>

namespace Ravel {

namespace {

struct PriorityBrowserSpec {
    QStringList aliases;
    QString displayName;
    bool autoEligible { true };
};

QVector<PriorityBrowserSpec> const& priorityBrowserTable()
{
    static QVector<PriorityBrowserSpec> const kTable = {
        { { QStringLiteral("firefox") }, QStringLiteral("Firefox"), true },
        { { QStringLiteral("zen-browser"), QStringLiteral("zen") }, QStringLiteral("Zen Browser"), true },
        { { QStringLiteral("librewolf") }, QStringLiteral("LibreWolf"), true },
        { { QStringLiteral("floorp") }, QStringLiteral("Floorp"), true },
        { { QStringLiteral("waterfox") }, QStringLiteral("Waterfox"), true },
        { { QStringLiteral("brave"), QStringLiteral("brave-browser") }, QStringLiteral("Brave"), true },
        { { QStringLiteral("chromium"), QStringLiteral("chromium-browser") }, QStringLiteral("Chromium"), true },
        { { QStringLiteral("google-chrome-stable"), QStringLiteral("google-chrome") }, QStringLiteral("Google Chrome"), true },
        { { QStringLiteral("vivaldi"), QStringLiteral("vivaldi-stable") }, QStringLiteral("Vivaldi"), true },
        { { QStringLiteral("microsoft-edge-stable"), QStringLiteral("microsoft-edge") }, QStringLiteral("Microsoft Edge"), true },
        { { QStringLiteral("helium") }, QStringLiteral("Helium"), true },
        { { QStringLiteral("thorium-browser") }, QStringLiteral("Thorium"), true },
        { { QStringLiteral("mullvad-browser") }, QStringLiteral("Mullvad Browser"), true },
        { { QStringLiteral("epiphany") }, QStringLiteral("GNOME Web"), true },
        { { QStringLiteral("falkon") }, QStringLiteral("Falkon"), true },
        { { QStringLiteral("qutebrowser") }, QStringLiteral("qutebrowser"), true },
        { { QStringLiteral("ladybird") }, QStringLiteral("Ladybird"), false },
    };
    return kTable;
}

// Known PATH binaries that are NOT browser launchers (Spec §3.9).
// On Linux setups with Ardia's CLI installed, `~/.local/bin/ardia` is a control CLI
// (`usage: ardia [-h] ... <command>`), NOT a browser launcher — Ardia must come from `ardia.desktop`.
QSet<QString> const& knownNonLaunchers()
{
    static QSet<QString> const kKnownNonLaunchers = {
        QStringLiteral("ardia"),
    };
    return kKnownNonLaunchers;
}

QSet<QString> const& dispatcherBasenames()
{
    static QSet<QString> const kDispatchers = {
        QStringLiteral("xdg-open"),
        QStringLiteral("gio"),
        QStringLiteral("gtk-launch"),
        QStringLiteral("exo-open"),
        QStringLiteral("kde-open"),
        QStringLiteral("kde-open5"),
        QStringLiteral("kioclient"),
        QStringLiteral("kioclient5"),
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
        QStringLiteral("busybox"),
    };
    return kShells;
}

bool hasControlChars(QString const& value)
{
    for (QChar const ch : value) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
    }
    return false;
}

bool isRavelBasename(QString const& fileName)
{
    QString const lower = fileName.trimmed().toLower();
    return lower == QStringLiteral("ravel")
        || lower == QStringLiteral("ravel-shell")
        || lower == QStringLiteral("raveld")
        || lower.startsWith(QStringLiteral("ravel-shell."));
}

QString canonicalOrAbsolute(QString const& path)
{
    if (path.isEmpty())
        return {};
    QFileInfo const fi(path);
    QString const canon = fi.canonicalFilePath();
    return canon.isEmpty() ? fi.absoluteFilePath() : canon;
}

QString findExecutableInDirs(QString const& name, QStringList const& pathDirs)
{
    if (name.isEmpty() || hasControlChars(name))
        return {};

    // Preserve the non-canonical absolute path so multi-call symlinks (NixOS `env` -> `coreutils`,
    // `appimage-run` -> `...-appimage-run-bwrap`, Snap `/snap/bin/firefox` -> `/usr/bin/snap`)
    // keep their expected argv[0], basename checks, and clean previews while remaining resilient
    // across nixos-rebuild + GC. Use canonicalOrAbsolute() strictly for dedup & self-exclusion.
    if (name.contains(QLatin1Char('/'))) {
        QFileInfo const info(name);
        if (!info.exists() || !info.isFile() || !info.isExecutable())
            return {};
        return QDir::cleanPath(info.absoluteFilePath());
    }

    for (QString const& dir : pathDirs) {
        if (dir.isEmpty())
            continue;
        QString const candidate = QDir(dir).filePath(name);
        QFileInfo const info(candidate);
        if (info.exists() && info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
}

bool isEnvWrappingShell(QString const& resolvedProgram, QStringList const& args, QStringList const& pathDirs)
{
    QString const base = QFileInfo(resolvedProgram).fileName().toLower();
    QString const canonBase = QFileInfo(canonicalOrAbsolute(resolvedProgram)).fileName().toLower();
    if (base != QStringLiteral("env") && canonBase != QStringLiteral("env"))
        return false;
    for (QString const& tok : args) {
        if (tok.startsWith(QLatin1Char('-')))
            continue;
        if (tok.contains(QLatin1Char('=')) && !tok.contains(QLatin1Char('/')))
            continue;
        if (BrowserDiscovery::isShellProgram(tok))
            return true;
        QString const resolvedWrapped = findExecutableInDirs(tok, pathDirs);
        if (!resolvedWrapped.isEmpty() && BrowserDiscovery::isShellProgram(resolvedWrapped))
            return true;
        return false;
    }
    return false;
}

QString desktopIdStem(QString const& desktopId)
{
    QString s = desktopId.trimmed().toLower();
    if (s.endsWith(QStringLiteral(".desktop")))
        s.chop(8);
    qsizetype const lastDot = s.lastIndexOf(QLatin1Char('.'));
    return lastDot >= 0 ? s.mid(lastDot + 1) : s;
}

bool desktopIdIsRavel(QString const& desktopId)
{
    QString s = desktopId.trimmed().toLower();
    if (s.endsWith(QStringLiteral(".desktop")))
        s.chop(8);
    if (s.startsWith(QStringLiteral("ravel")))
        return true;
    QStringList const parts = s.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    for (QString const& part : parts) {
        if (part == QStringLiteral("ravel") || part == QStringLiteral("ravel-shell"))
            return true;
    }
    return false;
}

bool tokenIsFieldCode(QString const& tok)
{
    return tok.size() == 2 && tok.at(0) == QLatin1Char('%') && tok.at(1).isLetter();
}

bool argMentionsRavel(QString const& arg)
{
    if (tokenIsFieldCode(arg))
        return false;
    QString const lower = arg.toLower();
    QStringList const slashParts = lower.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (QString const& sp : slashParts) {
        QStringList const dotParts = sp.split(QLatin1Char('.'), Qt::SkipEmptyParts);
        for (QString const& dp : dotParts) {
            if (dp == QStringLiteral("ravel") || dp == QStringLiteral("ravel-shell"))
                return true;
        }
    }
    return false;
}

bool candidateIsLadybird(QString const& desktopId, QString const& program, QStringList const& args)
{
    if (!desktopId.isEmpty() && desktopIdStem(desktopId) == QStringLiteral("ladybird"))
        return true;
    QString const base = QFileInfo(program).fileName().toLower();
    if (base == QStringLiteral("ladybird"))
        return true;
    QString const canonBase = QFileInfo(canonicalOrAbsolute(program)).fileName().toLower();
    if (canonBase == QStringLiteral("ladybird"))
        return true;
    for (QString const& arg : args) {
        if (tokenIsFieldCode(arg))
            continue;
        QString const lower = arg.toLower();
        QStringList const slashParts = lower.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (QString const& sp : slashParts) {
            QStringList const dotParts = sp.split(QLatin1Char('.'), Qt::SkipEmptyParts);
            for (QString const& dp : dotParts) {
                if (dp == QStringLiteral("ladybird"))
                    return true;
            }
        }
    }
    return false;
}

QString shortPathLabel(QString const& path)
{
    QString const home = QDir::homePath();
    if (!home.isEmpty() && path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

QString shortDetailPath(QString const& programPath)
{
    // Avoid exposing raw 32-char /nix/store/<hash>-<pkg> hashes in dropdown detail lines.
    static QString const kNixStorePrefix = QStringLiteral("/nix/store/");
    if (programPath.startsWith(kNixStorePrefix)) {
        QString const rest = programPath.mid(kNixStorePrefix.size());
        qsizetype const slashIdx = rest.indexOf(QLatin1Char('/'));
        QString const storeEntry = slashIdx >= 0 ? rest.left(slashIdx) : rest;
        if (storeEntry.size() > 33 && storeEntry.at(32) == QLatin1Char('-')) {
            bool hashOk = true;
            for (int i = 0; i < 32; ++i) {
                QChar const ch = storeEntry.at(i);
                if (!ch.isLetterOrNumber()) {
                    hashOk = false;
                    break;
                }
            }
            if (hashOk) {
                QString const pkgName = storeEntry.mid(33);
                if (!pkgName.isEmpty())
                    return QStringLiteral("nix/") + pkgName;
            }
        }
    }

    QString const dirPath = QFileInfo(programPath).path();
    if (dirPath.isEmpty() || dirPath == QStringLiteral("."))
        return shortPathLabel(programPath);
    return shortPathLabel(dirPath);
}

QString detailForCandidate(QString const& program, QStringList const& argTemplate)
{
    QString const base = QFileInfo(program).fileName().toLower();
    if (base == QStringLiteral("flatpak"))
        return QStringLiteral("Flatpak");
    if (base == QStringLiteral("appimage-run"))
        return QStringLiteral("AppImage");
    for (QString const& arg : argTemplate) {
        if (arg.toLower().endsWith(QStringLiteral(".appimage")))
            return QStringLiteral("AppImage");
    }
    return shortDetailPath(program);
}

QString disambiguatorSuffix(BrowserCandidate const& cand)
{
    QString const base = QFileInfo(cand.program).fileName().toLower();
    if (base == QStringLiteral("flatpak"))
        return QStringLiteral(" (Flatpak)");
    if (base == QStringLiteral("appimage-run"))
        return QStringLiteral(" (AppImage)");
    for (QString const& arg : cand.argTemplate) {
        if (arg.toLower().endsWith(QStringLiteral(".appimage")))
            return QStringLiteral(" (AppImage)");
    }
    QString const dirName = QFileInfo(cand.program).dir().dirName();
    return dirName.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(dirName);
}

// Desktop Entry spec string unescaping: \s \n \t \r \\ (Step 1 of Exec parsing).
QString unescapeDesktopString(QString const& raw)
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

// Desktop Entry spec Exec tokenizer (Step 2 of Exec parsing, §3.9).
// Rejects unquoted reserved characters, unclosed quotes, and field codes inside quotes.
bool parseDesktopExec(QString const& rawExec, QStringList& outTokens)
{
    outTokens.clear();
    QString const unescaped = unescapeDesktopString(rawExec).trimmed();
    if (unescaped.isEmpty() || hasControlChars(unescaped))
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
                if (next.isLetter()) {
                    // Spec §3.9: field code inside a quoted token -> reject entry.
                    return false;
                }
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

QStringList nonFieldCodeArgsForIdentity(QStringList const& argTemplate)
{
    QStringList out;
    for (QString const& tok : argTemplate) {
        if (tok == QStringLiteral("%u") || tok == QStringLiteral("%U")
            || tok == QStringLiteral("%f") || tok == QStringLiteral("%F")
            || tok == QStringLiteral("%i") || tok == QStringLiteral("%c")
            || tok == QStringLiteral("%k") || tok == QStringLiteral("%d")
            || tok == QStringLiteral("%D") || tok == QStringLiteral("%n")
            || tok == QStringLiteral("%N") || tok == QStringLiteral("%v")
            || tok == QStringLiteral("%m")) {
            continue;
        }
        out.append(tok);
    }
    return out;
}

QStringList expandDesktopArgTemplate(
    QStringList const& argTemplate,
    QString const& url,
    QString const& appName,
    QString const& desktopFilePath)
{
    QStringList out;
    bool urlInserted = false;

    for (QString const& tok : argTemplate) {
        if (tok == QStringLiteral("%u") || tok == QStringLiteral("%U")
            || tok == QStringLiteral("%f") || tok == QStringLiteral("%F")) {
            out.append(url);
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

        // Handle embedded field codes (e.g. --app=%u) and %% -> %.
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
                    expanded.append(url);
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
        out.append(url);
    return out;
}

struct ParsedDesktopEntry {
    bool valid { false };
    bool hidden { false };
    BrowserCandidate candidate;
};

ParsedDesktopEntry parseDesktopEntry(
    QString const& content,
    QString const& filePath,
    QString const& desktopId,
    DiscoveryEnv const& env)
{
    ParsedDesktopEntry res;

    bool inDesktopEntry = false;
    QMap<QString, QString> fields;
    QStringList const lines = content.split(QLatin1Char('\n'));
    for (QString rawLine : lines) {
        if (rawLine.endsWith(QLatin1Char('\r')))
            rawLine.chop(1);
        QString const trimmed = rawLine.trimmed();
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

    if (fields.value(QStringLiteral("Hidden")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) {
        res.hidden = true;
        return res;
    }

    if (fields.value(QStringLiteral("Type")) != QStringLiteral("Application"))
        return res;
    if (fields.value(QStringLiteral("NoDisplay")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
        return res;
    if (fields.value(QStringLiteral("Terminal")).compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
        return res;

    QString const mimeRaw = fields.value(QStringLiteral("MimeType"));
    bool handlesHttp = false;
    for (QString const& part : mimeRaw.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        QString const m = part.trimmed().toLower();
        if (m == QStringLiteral("x-scheme-handler/https") || m == QStringLiteral("x-scheme-handler/http")) {
            handlesHttp = true;
            break;
        }
    }
    if (!handlesHttp)
        return res;

    QString const tryExec = fields.value(QStringLiteral("TryExec")).trimmed();
    if (!tryExec.isEmpty() && findExecutableInDirs(tryExec, env.pathDirs).isEmpty())
        return res;

    QString const rawExec = fields.value(QStringLiteral("Exec"));
    QStringList execTokens;
    if (!parseDesktopExec(rawExec, execTokens))
        return res;

    QString const rawProg = execTokens.first();
    QStringList const argTemplate = execTokens.mid(1);
    QString const resolvedProg = findExecutableInDirs(rawProg, env.pathDirs);
    if (resolvedProg.isEmpty())
        return res;

    if (BrowserDiscovery::isShellProgram(resolvedProg)
        || isEnvWrappingShell(resolvedProg, argTemplate, env.pathDirs)) {
        return res;
    }

    // Self & loop exclusion (§3.9)
    if (desktopIdIsRavel(desktopId))
        return res;
    if (BrowserDiscovery::isSelfOrDispatcherProgram(resolvedProg, env.selfExecutable))
        return res;
    for (QString const& arg : argTemplate) {
        if (argMentionsRavel(arg))
            return res;
    }

    // Localized Name lookup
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
    name = unescapeDesktopString(name).trimmed();
    if (name.isEmpty())
        name = BrowserDiscovery::displayNameForProgram(resolvedProg);

    BrowserCandidate cand;
    cand.id = desktopId;
    cand.name = name;
    cand.configValue = desktopId;
    cand.program = resolvedProg;
    cand.desktopFilePath = filePath;
    cand.argTemplate = argTemplate;
    cand.kind = QStringLiteral("desktop");
    cand.detail = detailForCandidate(resolvedProg, argTemplate);
    cand.autoEligible = !candidateIsLadybird(desktopId, resolvedProg, argTemplate);

    res.valid = true;
    res.candidate = std::move(cand);
    return res;
}

ParsedDesktopEntry parseDesktopFile(QString const& filePath, QString const& desktopId, DiscoveryEnv const& env)
{
    ReadFileResult const read = readRegularFileUtf8(filePath, BrowserDiscovery::kMaxDesktopFileBytes);
    if (read.status != ReadFileStatus::Ok)
        return {};
    return parseDesktopEntry(read.content, filePath, desktopId, env);
}

QStringList readDefaultHttpsHandlers(DiscoveryEnv const& env)
{
    QStringList searchDirs;
    for (QString const& d : env.configDirs) {
        if (!d.isEmpty() && !searchDirs.contains(d))
            searchDirs.append(d);
    }
    for (QString const& d : env.dataDirs) {
        if (d.isEmpty())
            continue;
        QString const appDir = QDir(d).filePath(QStringLiteral("applications"));
        if (!searchDirs.contains(appDir))
            searchDirs.append(appDir);
    }

    QStringList candidateIds;
    auto scanFile = [&](QString const& filePath) {
        ReadFileResult const read = readRegularFileUtf8(filePath, BrowserDiscovery::kMaxMimeappsFileBytes);
        if (read.status != ReadFileStatus::Ok)
            return;
        bool inDefaultApps = false;
        QStringList const lines = read.content.split(QLatin1Char('\n'));
        for (QString line : lines) {
            if (line.endsWith(QLatin1Char('\r')))
                line.chop(1);
            QString const trimmed = line.trimmed();
            if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')))
                continue;
            if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
                inDefaultApps = (trimmed == QStringLiteral("[Default Applications]"));
                continue;
            }
            if (!inDefaultApps)
                continue;
            qsizetype const eq = trimmed.indexOf(QLatin1Char('='));
            if (eq <= 0)
                continue;
            QString const key = trimmed.left(eq).trimmed().toLower();
            if (key == QStringLiteral("x-scheme-handler/https")) {
                QString const val = trimmed.mid(eq + 1).trimmed();
                for (QString const& item : val.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                    QString const id = item.trimmed();
                    if (!id.isEmpty() && !candidateIds.contains(id))
                        candidateIds.append(id);
                }
            }
        }
    };

    for (QString const& dirPath : searchDirs) {
        QDir const dir(dirPath);
        if (!dir.exists())
            continue;
        for (QString const& desktop : env.currentDesktops) {
            QString const cleanDesk = desktop.trimmed().toLower();
            if (!cleanDesk.isEmpty())
                scanFile(dir.filePath(cleanDesk + QStringLiteral("-mimeapps.list")));
        }
        scanFile(dir.filePath(QStringLiteral("mimeapps.list")));
    }

    return candidateIds;
}

int priorityRankForCandidate(BrowserCandidate const& cand)
{
    auto const& table = priorityBrowserTable();
    QString const stem = (cand.kind == QStringLiteral("desktop"))
        ? desktopIdStem(cand.id)
        : cand.configValue.trimmed().toLower();
    QString const progBase = QFileInfo(cand.program).fileName().toLower();

    for (int i = 0; i < table.size(); ++i) {
        for (QString const& alias : table.at(i).aliases) {
            if (stem == alias || progBase == alias)
                return i;
        }
    }
    return static_cast<int>(table.size());
}

std::optional<BrowserCandidate> lookupSingleDesktopId(QString const& desktopId, DiscoveryEnv const& env)
{
    for (QString const& dataDir : env.dataDirs) {
        if (dataDir.isEmpty())
            continue;
        QString const appsDir = QDir(dataDir).filePath(QStringLiteral("applications"));
        QString const direct = QDir(appsDir).filePath(desktopId);
        if (QFileInfo::exists(direct)) {
            ParsedDesktopEntry parsed = parseDesktopFile(direct, desktopId, env);
            if (parsed.hidden)
                return std::nullopt;
            if (parsed.valid)
                return parsed.candidate;
            return std::nullopt;
        }
        // Also check one-level subdir ID form (`sub-name.desktop` -> `sub/name.desktop`).
        qsizetype const dashIdx = desktopId.indexOf(QLatin1Char('-'));
        if (dashIdx > 0) {
            QString const subPath = QDir(appsDir).filePath(
                desktopId.left(dashIdx) + QLatin1Char('/') + desktopId.mid(dashIdx + 1));
            if (QFileInfo::exists(subPath)) {
                ParsedDesktopEntry parsed = parseDesktopFile(subPath, desktopId, env);
                if (parsed.hidden)
                    return std::nullopt;
                if (parsed.valid)
                    return parsed.candidate;
                return std::nullopt;
            }
        }
    }
    return std::nullopt;
}

}

DiscoveryEnv BrowserDiscovery::systemDiscoveryEnv()
{
    DiscoveryEnv env;

    QString const xdgDataHome = QString::fromLocal8Bit(qgetenv("XDG_DATA_HOME")).trimmed();
    QString const dataHome = xdgDataHome.isEmpty()
        ? (QDir::homePath() + QStringLiteral("/.local/share"))
        : xdgDataHome;
    env.dataDirs.append(dataHome);

    QString const xdgDataDirsRaw = QString::fromLocal8Bit(qgetenv("XDG_DATA_DIRS")).trimmed();
    QString const xdgDataDirs = xdgDataDirsRaw.isEmpty()
        ? QStringLiteral("/usr/local/share:/usr/share")
        : xdgDataDirsRaw;
    for (QString const& d : xdgDataDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (!env.dataDirs.contains(d))
            env.dataDirs.append(d);
    }

    QString const xdgConfigHome = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    QString const configHome = xdgConfigHome.isEmpty()
        ? (QDir::homePath() + QStringLiteral("/.config"))
        : xdgConfigHome;
    env.configDirs.append(configHome);

    QString const xdgConfigDirsRaw = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_DIRS")).trimmed();
    QString const xdgConfigDirs = xdgConfigDirsRaw.isEmpty()
        ? QStringLiteral("/etc/xdg")
        : xdgConfigDirsRaw;
    for (QString const& d : xdgConfigDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (!env.configDirs.contains(d))
            env.configDirs.append(d);
    }

    QString const pathRaw = QString::fromLocal8Bit(qgetenv("PATH"));
    for (QString const& p : pathRaw.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        if (!env.pathDirs.contains(p))
            env.pathDirs.append(p);
    }

    QString const desktopRaw = QString::fromLocal8Bit(qgetenv("XDG_CURRENT_DESKTOP"));
    for (QString const& d : desktopRaw.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        QString const clean = d.trimmed();
        if (!clean.isEmpty())
            env.currentDesktops.append(clean);
    }

    if (QCoreApplication::instance())
        env.selfExecutable = QCoreApplication::applicationFilePath();
    env.locale = QLocale::system().name();
    return env;
}

bool BrowserDiscovery::isKnownNonLauncher(QString const& bareName)
{
    return knownNonLaunchers().contains(bareName.trimmed().toLower());
}

bool BrowserDiscovery::isShellProgram(QString const& programPath)
{
    QFileInfo const fi(programPath);
    QString const base = fi.fileName().toLower();
    if (shellBasenames().contains(base))
        return true;
    QString const canon = fi.canonicalFilePath();
    if (!canon.isEmpty() && shellBasenames().contains(QFileInfo(canon).fileName().toLower()))
        return true;
    return false;
}

bool BrowserDiscovery::isSelfOrDispatcherProgram(QString const& programPath, QString const& selfExecutable)
{
    if (programPath.trimmed().isEmpty())
        return false;
    QFileInfo const info(programPath);
    QString const base = info.fileName().toLower();
    if (isRavelBasename(base) || dispatcherBasenames().contains(base))
        return true;

    QString const canonical = info.canonicalFilePath();
    if (!canonical.isEmpty()) {
        QString const canonBase = QFileInfo(canonical).fileName().toLower();
        if (isRavelBasename(canonBase) || dispatcherBasenames().contains(canonBase))
            return true;
    }

    if (!selfExecutable.isEmpty()) {
        QString const selfCanon = canonicalOrAbsolute(selfExecutable);
        QString const progCanon = canonicalOrAbsolute(programPath);
        if (!selfCanon.isEmpty() && selfCanon == progCanon)
            return true;
    }
    return false;
}

QString BrowserDiscovery::displayNameForProgram(QString const& programPath)
{
    QString const base = QFileInfo(programPath).fileName().toLower();
    for (auto const& spec : priorityBrowserTable()) {
        for (QString const& alias : spec.aliases) {
            if (base == alias || base.startsWith(alias + QLatin1Char('-')))
                return spec.displayName;
        }
    }
    return QFileInfo(programPath).fileName();
}

QString BrowserDiscovery::formatCommandPreview(QString const& program, QStringList const& argTemplate)
{
    QStringList parts;
    QString const base = QFileInfo(program).fileName();
    parts.append(base.isEmpty() ? program : base);
    for (QString const& arg : argTemplate) {
        if (tokenIsFieldCode(arg) || arg == QStringLiteral("@@u") || arg == QStringLiteral("@@"))
            continue;
        parts.append(shortPathLabel(arg));
    }
    return parts.join(QLatin1Char(' '));
}

QVector<BrowserCandidate> BrowserDiscovery::discoverBrowsers(DiscoveryEnv const& env)
{
    QVector<BrowserCandidate> desktopCandidates;
    QSet<QString> seenDesktopIds;
    int filesScanned = 0;

    auto processDesktopFile = [&](QString const& filePath, QString const& desktopId) {
        if (filesScanned >= kMaxDesktopFiles)
            return;
        ++filesScanned;

        if (seenDesktopIds.contains(desktopId))
            return;

        // Mark ID as seen as soon as this higher-precedence file exists & is a regular file
        // (including Hidden=true entries so they hide lower-precedence dirs).
        ReadFileResult const probe = readRegularFileUtf8(filePath, kMaxDesktopFileBytes);
        if (probe.status != ReadFileStatus::Ok)
            return;
        seenDesktopIds.insert(desktopId);

        ParsedDesktopEntry parsed = parseDesktopEntry(probe.content, filePath, desktopId, env);
        if (parsed.valid)
            desktopCandidates.append(std::move(parsed.candidate));
    };

    // 1. Desktop entry scan across dataDirs (recurse 1 subdir level, max 4000 files).
    for (QString const& dataDir : env.dataDirs) {
        if (filesScanned >= kMaxDesktopFiles)
            break;
        if (dataDir.isEmpty())
            continue;
        QDir const appsDir(QDir(dataDir).filePath(QStringLiteral("applications")));
        if (!appsDir.exists())
            continue;

        QFileInfoList const topEntries = appsDir.entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
            QDir::Name);
        for (QFileInfo const& fi : topEntries) {
            if (filesScanned >= kMaxDesktopFiles)
                break;
            if (fi.isDir()) {
                QString const subName = fi.fileName();
                QDir const subDir(fi.filePath());
                QFileInfoList const subEntries = subDir.entryInfoList(
                    QDir::Files | QDir::NoDotAndDotDot | QDir::Readable,
                    QDir::Name);
                for (QFileInfo const& sfi : subEntries) {
                    if (filesScanned >= kMaxDesktopFiles)
                        break;
                    if (!sfi.fileName().endsWith(QStringLiteral(".desktop")))
                        continue;
                    QString const id = subName + QLatin1Char('-') + sfi.fileName();
                    processDesktopFile(sfi.filePath(), id);
                }
            } else if (fi.fileName().endsWith(QStringLiteral(".desktop"))) {
                processDesktopFile(fi.filePath(), fi.fileName());
            }
        }
    }

    // 2. Dedup desktop candidates by full launch identity: canonical(program) + non-field-code args.
    auto identityKey = [](BrowserCandidate const& c) -> QString {
        QStringList const idArgs = nonFieldCodeArgsForIdentity(c.argTemplate);
        return canonicalOrAbsolute(c.program) + QLatin1Char('\x1f') + idArgs.join(QLatin1Char('\x1f'));
    };

    QVector<BrowserCandidate> deduped;
    QSet<QString> seenIdentities;
    QSet<QString> desktopCanonicalPrograms;
    QSet<QString> desktopIdStems;

    for (auto const& cand : desktopCandidates) {
        QString const key = identityKey(cand);
        if (seenIdentities.contains(key))
            continue;
        seenIdentities.insert(key);
        desktopCanonicalPrograms.insert(canonicalOrAbsolute(cand.program));
        desktopIdStems.insert(desktopIdStem(cand.id));
        deduped.append(cand);
    }

    // 3. PATH probe (backup) — in priority order, skipping known non-launchers (e.g. `ardia` CLI)
    //    and dropping any PATH candidate shadowed by a desktop candidate's program OR ID stem alias.
    for (auto const& spec : priorityBrowserTable()) {
        bool shadowedByDesktopStem = false;
        for (QString const& alias : spec.aliases) {
            if (desktopIdStems.contains(alias)) {
                shadowedByDesktopStem = true;
                break;
            }
        }
        if (shadowedByDesktopStem)
            continue;

        for (QString const& alias : spec.aliases) {
            if (isKnownNonLauncher(alias))
                continue;
            QString const found = findExecutableInDirs(alias, env.pathDirs);
            if (found.isEmpty())
                continue;
            if (isSelfOrDispatcherProgram(found, env.selfExecutable) || isShellProgram(found))
                continue;
            QString const canon = canonicalOrAbsolute(found);
            if (desktopCanonicalPrograms.contains(canon))
                break;

            BrowserCandidate cand;
            cand.id = QStringLiteral("path:") + alias;
            cand.name = spec.displayName;
            cand.configValue = alias;
            cand.program = found;
            cand.kind = QStringLiteral("path");
            cand.detail = shortDetailPath(found);
            cand.autoEligible = spec.autoEligible;

            QString const key = identityKey(cand);
            if (!seenIdentities.contains(key)) {
                seenIdentities.insert(key);
                deduped.append(std::move(cand));
            }
            break;
        }
    }

    // 4. Disambiguate duplicate display names (§3.9 dedup step 4).
    QMap<QString, int> nameCounts;
    for (auto const& c : deduped)
        nameCounts[c.name.toLower()] += 1;
    for (auto& c : deduped) {
        if (nameCounts.value(c.name.toLower()) > 1)
            c.name += disambiguatorSuffix(c);
    }

    // 5. Mark system default https handler from mimeapps.list (zero xdg-mime subprocess).
    QStringList const defaultIds = readDefaultHttpsHandlers(env);
    for (QString const& defId : defaultIds) {
        bool matched = false;
        for (auto& c : deduped) {
            if (c.kind == QStringLiteral("desktop")
                && c.autoEligible
                && c.id.compare(defId, Qt::CaseInsensitive) == 0) {
                c.isSystemDefault = true;
                matched = true;
                break;
            }
        }
        if (matched)
            break;
    }

    // 6. Stable user-friendly order: system default first, then autoEligible (alphabetical), then non-autoEligible (Ladybird).
    std::stable_sort(deduped.begin(), deduped.end(), [](BrowserCandidate const& a, BrowserCandidate const& b) {
        if (a.isSystemDefault != b.isSystemDefault)
            return a.isSystemDefault;
        if (a.autoEligible != b.autoEligible)
            return a.autoEligible;
        int const cmp = a.name.compare(b.name, Qt::CaseInsensitive);
        if (cmp != 0)
            return cmp < 0;
        return a.id < b.id;
    });

    return deduped;
}

std::optional<BrowserCandidate> BrowserDiscovery::resolveAuto(QVector<BrowserCandidate> const& candidates)
{
    // 1. System default https handler (when autoEligible).
    for (auto const& c : candidates) {
        if (c.isSystemDefault && c.autoEligible)
            return c;
    }

    // 2. Priority list order (desktop entries matched by ID stem, or PATH entries), then alphabetical.
    int bestIdx = -1;
    int bestRank = 1'000'000;
    for (int i = 0; i < candidates.size(); ++i) {
        auto const& c = candidates.at(i);
        if (!c.autoEligible)
            continue;
        int const rank = priorityRankForCandidate(c);
        if (bestIdx < 0 || rank < bestRank
            || (rank == bestRank && c.name.compare(candidates.at(bestIdx).name, Qt::CaseInsensitive) < 0)) {
            bestIdx = i;
            bestRank = rank;
        }
    }
    if (bestIdx >= 0)
        return candidates.at(bestIdx);
    return std::nullopt;
}

std::optional<LaunchSpec> BrowserDiscovery::resolveLaunch(
    QString const& configValue,
    QString const& url,
    QVector<BrowserCandidate> const& cachedCandidates,
    DiscoveryEnv const& env)
{
    QString const val = configValue.trimmed();
    if (hasControlChars(val))
        return std::nullopt;

    auto makeCandidateLaunch = [&](BrowserCandidate const& cand) -> LaunchSpec {
        LaunchSpec spec;
        spec.program = cand.program;
        spec.args = (cand.kind == QStringLiteral("desktop"))
            ? expandDesktopArgTemplate(cand.argTemplate, url, cand.name, cand.desktopFilePath)
            : QStringList { url };
        spec.displayName = cand.name;
        spec.commandPreview = formatCommandPreview(cand.program, cand.argTemplate);
        return spec;
    };

    // Form 1: "auto" or ""
    if (val.isEmpty() || val == QStringLiteral("auto")) {
        QVector<BrowserCandidate> const effective = cachedCandidates.isEmpty()
            ? discoverBrowsers(env)
            : cachedCandidates;
        auto chosen = resolveAuto(effective);
        if (!chosen.has_value())
            return std::nullopt;
        return makeCandidateLaunch(*chosen);
    }

    // Form 2: Desktop entry ID (ends with .desktop and has no '/')
    if (val.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive) && !val.contains(QLatin1Char('/'))) {
        for (auto const& c : cachedCandidates) {
            if (c.kind == QStringLiteral("desktop") && c.id.compare(val, Qt::CaseInsensitive) == 0)
                return makeCandidateLaunch(c);
        }
        auto single = lookupSingleDesktopId(val, env);
        if (single.has_value())
            return makeCandidateLaunch(*single);
        return std::nullopt;
    }

    // Form 3: Existing executable path (spaces allowed!)
    {
        QFileInfo const directInfo(val);
        if (val.contains(QLatin1Char('/')) && directInfo.exists() && directInfo.isFile() && directInfo.isExecutable()) {
            QString const resolvedPath = QDir::cleanPath(directInfo.absoluteFilePath());
            if (isSelfOrDispatcherProgram(resolvedPath, env.selfExecutable) || isShellProgram(resolvedPath))
                return std::nullopt;
            LaunchSpec spec;
            spec.program = resolvedPath;
            spec.args = { url };
            spec.displayName = displayNameForProgram(resolvedPath);
            spec.commandPreview = formatCommandPreview(resolvedPath, {});
            return spec;
        }
    }

    // Form 4: Multi-token command line (contains whitespace)
    bool hasWhitespace = false;
    for (QChar const ch : val) {
        if (ch.isSpace()) {
            hasWhitespace = true;
            break;
        }
    }
    if (hasWhitespace) {
        QStringList const tokens = QProcess::splitCommand(val);
        if (tokens.isEmpty())
            return std::nullopt;
        QString const prog = findExecutableInDirs(tokens.first(), env.pathDirs);
        if (prog.isEmpty()
            || isSelfOrDispatcherProgram(prog, env.selfExecutable)
            || isShellProgram(prog)
            || isEnvWrappingShell(prog, tokens.mid(1), env.pathDirs)) {
            return std::nullopt;
        }
        QStringList const rawArgs = tokens.mid(1);
        for (QString const& arg : rawArgs) {
            if (argMentionsRavel(arg))
                return std::nullopt;
        }
        QStringList finalArgs;
        bool replacedUrl = false;
        for (QString const& arg : rawArgs) {
            if (arg == QStringLiteral("%u") || arg == QStringLiteral("%U")) {
                finalArgs.append(url);
                replacedUrl = true;
            } else if (arg.contains(QStringLiteral("%u"))) {
                QString copy = arg;
                copy.replace(QStringLiteral("%u"), url);
                finalArgs.append(copy);
                replacedUrl = true;
            } else if (arg.contains(QStringLiteral("%U"))) {
                QString copy = arg;
                copy.replace(QStringLiteral("%U"), url);
                finalArgs.append(copy);
                replacedUrl = true;
            } else {
                finalArgs.append(arg);
            }
        }
        if (!replacedUrl)
            finalArgs.append(url);

        LaunchSpec spec;
        spec.program = prog;
        spec.args = finalArgs;
        spec.displayName = displayNameForProgram(prog);
        spec.commandPreview = formatCommandPreview(prog, rawArgs);
        return spec;
    }

    // Form 5: Bare executable name resolved on pathDirs
    if (isKnownNonLauncher(val))
        return std::nullopt;
    QString const found = findExecutableInDirs(val, env.pathDirs);
    if (found.isEmpty() || isSelfOrDispatcherProgram(found, env.selfExecutable) || isShellProgram(found))
        return std::nullopt;

    LaunchSpec spec;
    spec.program = found;
    spec.args = { url };
    spec.displayName = displayNameForProgram(found);
    spec.commandPreview = formatCommandPreview(found, {});
    return spec;
}

}
