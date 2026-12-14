#include "actions/ContextActionParser.h"

#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "config/TomlLite.h"
#include "engine/EmbeddedMetadata.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>

namespace Ravel {

namespace {

bool parseQuotedTomlString(QString const& raw, QString& out)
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

bool parseTomlBool(QString const& raw, bool& out)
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

bool parseTomlStringArray(QString const& raw, QStringList& out)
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
            if (quote == QLatin1Char('"')) {
                if (escaped) {
                    escaped = false;
                } else if (ch == QLatin1Char('\\')) {
                    escaped = true;
                } else if (ch == QLatin1Char('"')) {
                    ++i;
                    closed = true;
                    break;
                }
            } else if (ch == QLatin1Char('\'')) {
                ++i;
                closed = true;
                break;
            }
            ++i;
        }
        if (!closed)
            return false;

        QString parsed;
        if (!parseQuotedTomlString(inner.mid(start, i - start), parsed))
            return false;
        out.append(parsed);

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

bool containsNul(QString const& s)
{
    return s.contains(QChar(u'\0'));
}

struct DraftAction {
    bool hasAnyKey { false };
    bool fromArrayTable { false };
    bool hasExplicitKind { false };
    bool hasExplicitScopes { false };
    ContextAction action;
};

void finalizeDraft(
    DraftAction& draft,
    QString const& sourceFile,
    int tableIndex,
    QVector<ContextAction>& outActions,
    QStringList& outErrors)
{
    if (!draft.hasAnyKey)
        return;

    QString const tag = sourceFile.isEmpty()
        ? QStringLiteral("action#%1").arg(tableIndex)
        : QStringLiteral("%1#%2").arg(QFileInfo(sourceFile).fileName()).arg(tableIndex);

    ContextAction a = draft.action;
    a.sourceFile = sourceFile;

    if (a.id.isEmpty() && !draft.fromArrayTable && !sourceFile.isEmpty())
        a.id = QFileInfo(sourceFile).completeBaseName().trimmed();

    if (a.id.isEmpty() || TomlLite::hasAsciiControlChars(a.id) || containsNul(a.id)) {
        outErrors.append(QStringLiteral("%1: missing or invalid action id").arg(tag));
        return;
    }
    if (a.label.isEmpty() || TomlLite::hasAsciiControlChars(a.label) || containsNul(a.label)) {
        outErrors.append(QStringLiteral("%1 (%2): missing or invalid label").arg(tag, a.id));
        return;
    }

    if (!draft.hasExplicitKind) {
        if (!a.command.isEmpty())
            a.kind = QStringLiteral("command");
        else if (!a.socketPath.isEmpty())
            a.kind = QStringLiteral("socket");
        else if (!a.clipboardTemplate.isEmpty())
            a.kind = QStringLiteral("clipboard");
    }

    if (a.kind != QStringLiteral("command")
        && a.kind != QStringLiteral("clipboard")
        && a.kind != QStringLiteral("socket")) {
        outErrors.append(QStringLiteral("%1 (%2): unsupported kind '%3'").arg(tag, a.id, a.kind));
        return;
    }

    if (!draft.hasExplicitScopes)
        a.scopes = { QStringLiteral("page") };
    if (a.scopes.isEmpty()) {
        outErrors.append(QStringLiteral("%1 (%2): scopes must not be empty").arg(tag, a.id));
        return;
    }

    if (a.kind == QStringLiteral("command")) {
        if (a.command.isEmpty() || a.command.first().trimmed().isEmpty()) {
            outErrors.append(QStringLiteral("%1 (%2): command must be a non-empty argv array").arg(tag, a.id));
            return;
        }
        for (QString const& arg : a.command) {
            if (containsNul(arg)) {
                outErrors.append(QStringLiteral("%1 (%2): command contains NUL byte").arg(tag, a.id));
                return;
            }
        }
    } else if (a.kind == QStringLiteral("clipboard")) {
        if (a.clipboardTemplate.isEmpty() || containsNul(a.clipboardTemplate)) {
            outErrors.append(QStringLiteral("%1 (%2): clipboard action requires a non-empty template").arg(tag, a.id));
            return;
        }
    } else if (a.kind == QStringLiteral("socket")) {
        if (a.socketPath.trimmed().isEmpty()
            || TomlLite::hasAsciiControlChars(a.socketPath)
            || containsNul(a.socketPath)) {
            outErrors.append(QStringLiteral("%1 (%2): socket action requires a valid socket path").arg(tag, a.id));
            return;
        }
        a.socketPath = a.socketPath.trimmed();
    }

    outActions.append(std::move(a));
}

bool hostMatchesAny(QString const& host, QStringList const& patterns)
{
    if (host.isEmpty())
        return false;
    for (QString const& pattern : patterns) {
        if (FallbackLauncher::domainMatchesPattern(host, pattern))
            return true;
    }
    return false;
}

QString sanitizeMarkdownLinkLabel(QString const& raw)
{
    QString clean = ContextActionParser::sanitizeSingleLineText(raw, 240);
    clean.replace(QLatin1Char('['), QStringLiteral("\\["));
    clean.replace(QLatin1Char(']'), QStringLiteral("\\]"));
    return clean;
}

QString truncateUtf8ToChars(QString const& s, qsizetype maxChars)
{
    if (maxChars <= 0)
        return {};
    if (s.size() <= maxChars)
        return s;
    return s.left(maxChars);
}

}

QVariantMap ContextAction::toVariantMap(bool effectivelyEnabled) const
{
    QVariantMap map;
    map.insert(QStringLiteral("id"), id);
    map.insert(QStringLiteral("label"), label);
    map.insert(QStringLiteral("kind"), kind);
    map.insert(QStringLiteral("scopes"), scopes);
    map.insert(QStringLiteral("domains"), domains);
    map.insert(QStringLiteral("command"), command);
    map.insert(QStringLiteral("stdinJson"), stdinJson);
    map.insert(QStringLiteral("socketPath"), socketPath);
    map.insert(QStringLiteral("enabled"), effectivelyEnabled);
    map.insert(QStringLiteral("tomlEnabled"), enabled);
    map.insert(QStringLiteral("isBuiltin"), isBuiltin);
    map.insert(QStringLiteral("sourceFile"), sourceFile);
    map.insert(QStringLiteral("resolvedProgram"), resolvedProgram);
    map.insert(QStringLiteral("workingDirectory"), workingDirectory);
    return map;
}

ContextActionPayload ContextActionPayload::fromVariantMap(QVariantMap const& map)
{
    ContextActionPayload p;
    p.url = map.value(QStringLiteral("url")).toString();
    if (p.url.isEmpty())
        p.url = map.value(QStringLiteral("pageUrl")).toString();
    p.title = map.value(QStringLiteral("title")).toString();
    if (p.title.isEmpty())
        p.title = map.value(QStringLiteral("pageTitle")).toString();
    p.linkUrl = map.value(QStringLiteral("link_url")).toString();
    if (p.linkUrl.isEmpty())
        p.linkUrl = map.value(QStringLiteral("linkUrl")).toString();
    p.linkText = map.value(QStringLiteral("link_text")).toString();
    if (p.linkText.isEmpty())
        p.linkText = map.value(QStringLiteral("linkText")).toString();
    p.selectionText = map.value(QStringLiteral("selection_text")).toString();
    if (p.selectionText.isEmpty())
        p.selectionText = map.value(QStringLiteral("selectedText")).toString();
    p.selectionMarkdown = map.value(QStringLiteral("selection_markdown")).toString();
    if (p.selectionMarkdown.isEmpty())
        p.selectionMarkdown = map.value(QStringLiteral("selectionMarkdown")).toString();
    p.pageMarkdown = map.value(QStringLiteral("page_markdown")).toString();
    if (p.pageMarkdown.isEmpty())
        p.pageMarkdown = map.value(QStringLiteral("pageMarkdown")).toString();
    p.imageUrl = map.value(QStringLiteral("image_url")).toString();
    if (p.imageUrl.isEmpty())
        p.imageUrl = map.value(QStringLiteral("imageUrl")).toString();
    p.mediaUrl = map.value(QStringLiteral("media_url")).toString();
    if (p.mediaUrl.isEmpty())
        p.mediaUrl = map.value(QStringLiteral("mediaUrl")).toString();
    p.space = map.value(QStringLiteral("space")).toString();
    p.scopes = map.value(QStringLiteral("scopes")).toStringList();
    if (p.scopes.isEmpty())
        p.scopes.append(QStringLiteral("page"));
    QVariant const rawEmbedded = map.value(QStringLiteral("embedded"));
    if (rawEmbedded.isValid() && !rawEmbedded.isNull()) {
        if (rawEmbedded.typeId() == QMetaType::QJsonObject) {
            p.embedded = rawEmbedded.toJsonObject();
        } else {
            QJsonValue const jv = QJsonValue::fromVariant(rawEmbedded);
            if (jv.isObject())
                p.embedded = jv.toObject();
        }
    }
    return p;
}

bool ContextActionParser::isValidScope(QString const& scope)
{
    return scope == QStringLiteral("page")
        || scope == QStringLiteral("link")
        || scope == QStringLiteral("selection")
        || scope == QStringLiteral("image")
        || scope == QStringLiteral("video");
}

bool ContextActionParser::isBlockedInternalPageUrl(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return true;
    QString const lower = trimmed.toLower();
    if (lower.startsWith(QStringLiteral("ravel:"))
        || lower.startsWith(QStringLiteral("about:"))
        || lower.startsWith(QStringLiteral("javascript:"))
        || lower.startsWith(QStringLiteral("file:"))
        || lower.startsWith(QStringLiteral("data:"))) {
        return true;
    }
    QString normalized;
    return !isSafeHttpUrl(trimmed, normalized);
}

bool ContextActionParser::isSafeHttpUrl(QString const& rawUrl, QString& outNormalized)
{
    outNormalized.clear();
    if (rawUrl.isEmpty() || containsNul(rawUrl))
        return false;
    return FallbackLauncher::isLaunchableHttpUrl(rawUrl, outNormalized);
}

QString ContextActionParser::sanitizeSingleLineText(QString const& raw, int maxChars)
{
    QString out;
    out.reserve(std::min<qsizetype>(raw.size(), maxChars));
    bool prevSpace = false;
    for (QChar const ch : raw) {
        ushort const u = ch.unicode();
        if (u == 0)
            continue;
        if (u < 0x20 || u == 0x7f) {
            if (u == '\n' || u == '\r' || u == '\t') {
                if (!out.isEmpty() && !prevSpace) {
                    out.append(QLatin1Char(' '));
                    prevSpace = true;
                }
            }
            continue;
        }
        if (ch.isSpace()) {
            if (!out.isEmpty() && !prevSpace) {
                out.append(QLatin1Char(' '));
                prevSpace = true;
            }
        } else {
            out.append(ch);
            prevSpace = false;
        }
        if (out.size() >= maxChars)
            break;
    }
    return out.trimmed();
}

QString ContextActionParser::sanitizeMultilineText(QString const& raw, int maxChars)
{
    QString out;
    out.reserve(std::min<qsizetype>(raw.size(), maxChars));
    for (QChar const ch : raw) {
        ushort const u = ch.unicode();
        if (u == 0 || u == 0x7f)
            continue;
        if (u < 0x20 && u != '\n' && u != '\t')
            continue;
        out.append(ch);
        if (out.size() >= maxChars)
            break;
    }
    return out.trimmed();
}

ParseActionsResult ContextActionParser::parseToml(QString const& content, QString const& sourceFile)
{
    ParseActionsResult result;
    QStringList const lines = content.split(QLatin1Char('\n'));

    DraftAction current;
    bool inUnknownTable = false;
    int tableIndex = 0;

    auto flushCurrent = [&]() {
        if (current.hasAnyKey) {
            ++tableIndex;
            finalizeDraft(current, sourceFile, tableIndex, result.actions, result.errors);
        }
        current = DraftAction {};
    };

    for (qsizetype i = 0; i < lines.size(); ++i) {
        QString const line = TomlLite::stripTomlComment(lines.at(i)).trimmed();
        if (line.isEmpty())
            continue;

        if (line.startsWith(QStringLiteral("[[")) && line.endsWith(QStringLiteral("]]"))) {
            flushCurrent();
            QString const sec = line.mid(2, line.size() - 4).trimmed();
            if (sec == QStringLiteral("action")) {
                inUnknownTable = false;
                current.fromArrayTable = true;
            } else {
                inUnknownTable = true;
                result.errors.append(QStringLiteral("unsupported table array '[[%1]]'").arg(sec));
            }
            continue;
        }

        if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
            flushCurrent();
            QString const sec = line.mid(1, line.size() - 2).trimmed();
            if (sec == QStringLiteral("action")) {
                inUnknownTable = false;
            } else {
                inUnknownTable = true;
                result.errors.append(QStringLiteral("unsupported section '[%1]'").arg(sec));
            }
            continue;
        }

        if (inUnknownTable)
            continue;

        qsizetype const eqIdx = line.indexOf(QLatin1Char('='));
        if (eqIdx <= 0) {
            result.errors.append(QStringLiteral("malformed TOML line %1").arg(i + 1));
            continue;
        }

        QString const key = line.left(eqIdx).trimmed();
        QString rawValue = line.mid(eqIdx + 1).trimmed();

        if (rawValue.startsWith(QLatin1Char('[')) && !TomlLite::isBalancedTomlArray(rawValue)) {
            while (i + 1 < lines.size() && !TomlLite::isBalancedTomlArray(rawValue)) {
                ++i;
                QString const nextPart = TomlLite::stripTomlComment(lines.at(i)).trimmed();
                if (!nextPart.isEmpty())
                    rawValue += QLatin1Char(' ') + nextPart;
            }
        }

        current.hasAnyKey = true;

        if (key == QStringLiteral("id")) {
            QString v;
            if (parseQuotedTomlString(rawValue, v))
                current.action.id = v.trimmed();
            else
                result.errors.append(QStringLiteral("line %1: id must be a quoted string").arg(i + 1));
        } else if (key == QStringLiteral("label")) {
            QString v;
            if (parseQuotedTomlString(rawValue, v))
                current.action.label = v.trimmed();
            else
                result.errors.append(QStringLiteral("line %1: label must be a quoted string").arg(i + 1));
        } else if (key == QStringLiteral("kind")) {
            QString v;
            if (parseQuotedTomlString(rawValue, v)) {
                current.action.kind = v.trimmed().toLower();
                current.hasExplicitKind = true;
            } else {
                result.errors.append(QStringLiteral("line %1: kind must be a quoted string").arg(i + 1));
            }
        } else if (key == QStringLiteral("scopes")) {
            QStringList rawScopes;
            if (!parseTomlStringArray(rawValue, rawScopes)) {
                result.errors.append(QStringLiteral("line %1: scopes must be a string array").arg(i + 1));
            } else {
                QStringList valid;
                for (QString const& s : rawScopes) {
                    QString const clean = s.trimmed().toLower();
                    if (!isValidScope(clean)) {
                        result.errors.append(QStringLiteral("line %1: unknown scope '%2'").arg(i + 1).arg(s));
                    } else if (!valid.contains(clean)) {
                        valid.append(clean);
                    }
                }
                current.action.scopes = valid;
                current.hasExplicitScopes = true;
            }
        } else if (key == QStringLiteral("domains")) {
            QStringList rawDomains;
            if (!parseTomlStringArray(rawValue, rawDomains)) {
                result.errors.append(QStringLiteral("line %1: domains must be a string array").arg(i + 1));
            } else {
                QStringList normalized;
                for (QString const& d : rawDomains) {
                    bool ok = false;
                    QString const clean = RavelConfig::normalizeFallbackDomainPattern(d, &ok);
                    if (!ok) {
                        result.errors.append(QStringLiteral("line %1: invalid domain pattern '%2'").arg(i + 1).arg(d));
                    } else if (!normalized.contains(clean)) {
                        normalized.append(clean);
                    }
                }
                current.action.domains = normalized;
            }
        } else if (key == QStringLiteral("command")) {
            QStringList argv;
            if (!parseTomlStringArray(rawValue, argv))
                result.errors.append(QStringLiteral("line %1: command must be a string array").arg(i + 1));
            else
                current.action.command = argv;
        } else if (key == QStringLiteral("stdin_json")) {
            bool b = true;
            if (!parseTomlBool(rawValue, b))
                result.errors.append(QStringLiteral("line %1: stdin_json must be a boolean").arg(i + 1));
            else
                current.action.stdinJson = b;
        } else if (key == QStringLiteral("enabled")) {
            bool b = true;
            if (!parseTomlBool(rawValue, b))
                result.errors.append(QStringLiteral("line %1: enabled must be a boolean").arg(i + 1));
            else
                current.action.enabled = b;
        } else if (key == QStringLiteral("template")) {
            QString v;
            if (parseQuotedTomlString(rawValue, v))
                current.action.clipboardTemplate = v;
            else
                result.errors.append(QStringLiteral("line %1: template must be a quoted string").arg(i + 1));
        } else if (key == QStringLiteral("socket")) {
            QString v;
            if (parseQuotedTomlString(rawValue, v))
                current.action.socketPath = v.trimmed();
            else
                result.errors.append(QStringLiteral("line %1: socket must be a quoted string").arg(i + 1));
        } else if (key == QStringLiteral("toast")) {
            QString v;
            if (parseQuotedTomlString(rawValue, v))
                current.action.toastMessage = sanitizeSingleLineText(v, 160);
            else
                result.errors.append(QStringLiteral("line %1: toast must be a quoted string").arg(i + 1));
        } else {
            result.errors.append(QStringLiteral("line %1: unknown field '%2'").arg(i + 1).arg(key));
        }
    }

    flushCurrent();
    return result;
}

bool ContextActionParser::matchesContext(ContextAction const& action, ContextActionPayload const& payload)
{
    if (!action.enabled)
        return false;
    if (isBlockedInternalPageUrl(payload.url))
        return false;

    bool scopeMatched = false;
    for (QString const& ctxScope : payload.scopes) {
        if (action.scopes.contains(ctxScope)) {
            scopeMatched = true;
            break;
        }
    }
    if (!scopeMatched)
        return false;

    QString const targetUrl = resolveTargetUrl(payload, action.scopes);
    QString const targetHost = FallbackLauncher::extractHttpHost(targetUrl);
    QString const pageHost = FallbackLauncher::extractHttpHost(payload.url);

    if (!action.domains.isEmpty()) {
        bool const domainOk = hostMatchesAny(targetHost, action.domains)
            || hostMatchesAny(pageHost, action.domains);
        if (!domainOk)
            return false;
    }

    if (!action.linkDomains.isEmpty()) {
        // Built-in media tools (mpv / yt-dlp) always show on an actual <video> element,
        // and show on links/pages only when targeting a known video host.
        if (!payload.scopes.contains(QStringLiteral("video"))) {
            QString const linkHost = FallbackLauncher::extractHttpHost(payload.linkUrl);
            bool const matchesLinkHost = hostMatchesAny(linkHost, action.linkDomains);
            bool const matchesPageVideoHost = action.scopes.contains(QStringLiteral("page"))
                && hostMatchesAny(pageHost, action.linkDomains);
            if (!matchesLinkHost && !matchesPageVideoHost)
                return false;
        }
    }

    return true;
}

QString ContextActionParser::resolveTargetUrl(ContextActionPayload const& payload, QStringList const& actionScopes)
{
    QString norm;
    if (actionScopes.contains(QStringLiteral("video")) && isSafeHttpUrl(payload.mediaUrl, norm))
        return norm;
    if (actionScopes.contains(QStringLiteral("link")) && isSafeHttpUrl(payload.linkUrl, norm))
        return norm;
    if (actionScopes.contains(QStringLiteral("image")) && isSafeHttpUrl(payload.imageUrl, norm))
        return norm;
    if (isSafeHttpUrl(payload.linkUrl, norm))
        return norm;
    if (isSafeHttpUrl(payload.mediaUrl, norm))
        return norm;
    if (isSafeHttpUrl(payload.imageUrl, norm))
        return norm;
    if (isSafeHttpUrl(payload.url, norm))
        return norm;
    return {};
}

bool ContextActionParser::expandArgvTemplate(
    QStringList const& commandTemplate,
    ContextActionPayload const& payload,
    QStringList const& actionScopes,
    QStringList& outArgv,
    QString& errorOut)
{
    outArgv.clear();
    errorOut.clear();

    if (commandTemplate.isEmpty() || commandTemplate.first().trimmed().isEmpty()) {
        errorOut = QStringLiteral("Action command is empty.");
        return false;
    }

    QString safePageUrl;
    bool const hasSafePageUrl = isSafeHttpUrl(payload.url, safePageUrl);
    QString safeLinkUrl;
    bool const hasSafeLinkUrl = isSafeHttpUrl(payload.linkUrl, safeLinkUrl);
    QString safeImageUrl;
    bool const hasSafeImageUrl = isSafeHttpUrl(payload.imageUrl, safeImageUrl);
    QString safeMediaUrl;
    bool const hasSafeMediaUrl = isSafeHttpUrl(payload.mediaUrl, safeMediaUrl);
    QString const safeTargetUrl = resolveTargetUrl(payload, actionScopes);

    QString const cleanTitle = sanitizeSingleLineText(payload.title, 512);
    QString const cleanLinkText = sanitizeSingleLineText(payload.linkText, 512);
    QString const cleanSelection = sanitizeMultilineText(payload.selectionText, 32768);
    QString const cleanSelectionMd = sanitizeMultilineText(
        payload.selectionMarkdown.isEmpty() ? payload.selectionText : payload.selectionMarkdown,
        32768);
    QString const cleanSpace = sanitizeSingleLineText(payload.space, 128);

    static QRegularExpression const kPlaceholderRe(QStringLiteral("\\{([a-z_]+)\\}"));
    auto isUntrustedTextPlaceholder = [](QString const& key) {
        return key == QStringLiteral("title")
            || key == QStringLiteral("link_text")
            || key == QStringLiteral("selection")
            || key == QStringLiteral("selection_markdown")
            || key == QStringLiteral("space");
    };

    bool seenOptionTerminator = false;
    outArgv.reserve(commandTemplate.size());
    for (qsizetype idx = 0; idx < commandTemplate.size(); ++idx) {
        QString const& rawElem = commandTemplate.at(idx);
        if (containsNul(rawElem)) {
            errorOut = QStringLiteral("Action command contains NUL byte.");
            outArgv.clear();
            return false;
        }
        // Never allow untrusted page placeholders inside argv[0] (the executable itself).
        if (idx == 0 && kPlaceholderRe.match(rawElem).hasMatch()) {
            errorOut = QStringLiteral("Executable path (argv[0]) cannot contain placeholders.");
            outArgv.clear();
            return false;
        }

        if (idx > 0 && rawElem == QStringLiteral("--")) {
            seenOptionTerminator = true;
            outArgv.append(rawElem);
            continue;
        }

        bool startsWithUntrustedTextPlaceholder = false;
        if (auto const firstMatch = kPlaceholderRe.match(rawElem);
            firstMatch.hasMatch() && firstMatch.capturedStart() == 0
            && isUntrustedTextPlaceholder(firstMatch.captured(1))) {
            startsWithUntrustedTextPlaceholder = true;
        }

        QString expanded;
        qsizetype lastPos = 0;
        auto it = kPlaceholderRe.globalMatch(rawElem);
        while (it.hasNext()) {
            auto const match = it.next();
            expanded.append(rawElem.mid(lastPos, match.capturedStart() - lastPos));
            QString const key = match.captured(1);

            if (key == QStringLiteral("url")) {
                if (!hasSafePageUrl) {
                    errorOut = QStringLiteral("Blocked unsafe or missing page URL for {url}.");
                    outArgv.clear();
                    return false;
                }
                expanded.append(safePageUrl);
            } else if (key == QStringLiteral("link_url")) {
                if (!hasSafeLinkUrl) {
                    errorOut = QStringLiteral("Blocked unsafe or missing link URL for {link_url}.");
                    outArgv.clear();
                    return false;
                }
                expanded.append(safeLinkUrl);
            } else if (key == QStringLiteral("image_url")) {
                if (!hasSafeImageUrl) {
                    errorOut = QStringLiteral("Blocked unsafe or missing image URL for {image_url}.");
                    outArgv.clear();
                    return false;
                }
                expanded.append(safeImageUrl);
            } else if (key == QStringLiteral("media_url")) {
                if (!hasSafeMediaUrl) {
                    errorOut = QStringLiteral("Blocked unsafe or missing media URL for {media_url}.");
                    outArgv.clear();
                    return false;
                }
                expanded.append(safeMediaUrl);
            } else if (key == QStringLiteral("target_url")) {
                if (safeTargetUrl.isEmpty()) {
                    errorOut = QStringLiteral("Blocked unsafe or missing target URL for {target_url}.");
                    outArgv.clear();
                    return false;
                }
                expanded.append(safeTargetUrl);
            } else if (key == QStringLiteral("title")) {
                expanded.append(cleanTitle);
            } else if (key == QStringLiteral("link_text")) {
                expanded.append(cleanLinkText);
            } else if (key == QStringLiteral("selection")) {
                expanded.append(cleanSelection);
            } else if (key == QStringLiteral("selection_markdown")) {
                expanded.append(cleanSelectionMd);
            } else if (key == QStringLiteral("space")) {
                expanded.append(cleanSpace);
            } else {
                expanded.append(match.captured(0));
            }
            lastPos = match.capturedEnd();
        }
        expanded.append(rawElem.mid(lastPos));
        if (containsNul(expanded)) {
            errorOut = QStringLiteral("Expanded argument contains NUL byte.");
            outArgv.clear();
            return false;
        }
        if (startsWithUntrustedTextPlaceholder && !seenOptionTerminator && expanded.startsWith(QLatin1Char('-'))) {
            errorOut = QStringLiteral("Blocked option-like argument starting with '-' from page text (use '--' or a flag prefix).");
            outArgv.clear();
            return false;
        }
        outArgv.append(expanded);
    }

    return true;
}

bool ContextActionParser::expandClipboardTemplate(
    QString const& tmpl,
    ContextActionPayload const& payload,
    QStringList const& actionScopes,
    QString& outText,
    QString& errorOut)
{
    outText.clear();
    errorOut.clear();

    if (tmpl.isEmpty()) {
        errorOut = QStringLiteral("Clipboard action template is empty.");
        return false;
    }

    QString safePageUrl;
    bool const hasSafePageUrl = isSafeHttpUrl(payload.url, safePageUrl);
    QString safeLinkUrl;
    bool const hasSafeLinkUrl = isSafeHttpUrl(payload.linkUrl, safeLinkUrl);
    QString safeImageUrl;
    bool const hasSafeImageUrl = isSafeHttpUrl(payload.imageUrl, safeImageUrl);
    QString safeMediaUrl;
    bool const hasSafeMediaUrl = isSafeHttpUrl(payload.mediaUrl, safeMediaUrl);
    QString const safeTargetUrl = resolveTargetUrl(payload, actionScopes);

    QString const cleanPageTitle = sanitizeSingleLineText(payload.title, 240);
    QString const cleanLinkText = sanitizeSingleLineText(payload.linkText, 240);
    QString const effectiveTitle = (hasSafeLinkUrl && !cleanLinkText.isEmpty())
        ? cleanLinkText
        : (!cleanPageTitle.isEmpty() ? cleanPageTitle : safeTargetUrl);
    QString const markdownLabel = sanitizeMarkdownLinkLabel(effectiveTitle);

    QString const cleanSelection = sanitizeMultilineText(payload.selectionText, 65536);
    QString const cleanSelectionMd = sanitizeMultilineText(
        payload.selectionMarkdown.isEmpty() ? payload.selectionText : payload.selectionMarkdown,
        65536);
    QString const cleanPageMd = sanitizeMultilineText(payload.pageMarkdown, 131072);
    QString const cleanSpace = sanitizeSingleLineText(payload.space, 128);

    static QRegularExpression const kPlaceholderRe(QStringLiteral("\\{([a-z_]+)\\}"));
    QString expanded;
    qsizetype lastPos = 0;
    auto it = kPlaceholderRe.globalMatch(tmpl);
    while (it.hasNext()) {
        auto const match = it.next();
        expanded.append(tmpl.mid(lastPos, match.capturedStart() - lastPos));
        QString const key = match.captured(1);

        if (key == QStringLiteral("url")) {
            if (!hasSafePageUrl) {
                errorOut = QStringLiteral("No valid web URL available to copy.");
                return false;
            }
            expanded.append(safePageUrl);
        } else if (key == QStringLiteral("link_url")) {
            if (!hasSafeLinkUrl) {
                errorOut = QStringLiteral("No valid link URL available to copy.");
                return false;
            }
            expanded.append(safeLinkUrl);
        } else if (key == QStringLiteral("image_url")) {
            if (!hasSafeImageUrl) {
                errorOut = QStringLiteral("No valid image URL available to copy.");
                return false;
            }
            expanded.append(safeImageUrl);
        } else if (key == QStringLiteral("media_url")) {
            if (!hasSafeMediaUrl) {
                errorOut = QStringLiteral("No valid media URL available to copy.");
                return false;
            }
            expanded.append(safeMediaUrl);
        } else if (key == QStringLiteral("target_url")) {
            if (safeTargetUrl.isEmpty()) {
                errorOut = QStringLiteral("No valid URL available to copy.");
                return false;
            }
            expanded.append(safeTargetUrl);
        } else if (key == QStringLiteral("title")) {
            expanded.append(markdownLabel);
        } else if (key == QStringLiteral("page_title")) {
            expanded.append(cleanPageTitle);
        } else if (key == QStringLiteral("link_text")) {
            expanded.append(cleanLinkText);
        } else if (key == QStringLiteral("selection")) {
            expanded.append(cleanSelection);
        } else if (key == QStringLiteral("selection_markdown")) {
            expanded.append(cleanSelectionMd);
        } else if (key == QStringLiteral("page_markdown")) {
            expanded.append(cleanPageMd);
        } else if (key == QStringLiteral("space")) {
            expanded.append(cleanSpace);
        } else {
            expanded.append(match.captured(0));
        }
        lastPos = match.capturedEnd();
    }
    expanded.append(tmpl.mid(lastPos));
    outText = expanded;
    return true;
}

QByteArray ContextActionParser::buildJsonPayload(ContextActionPayload const& payload, int maxBytes)
{
    int const cap = std::max(512, maxBytes);

    QString safePageUrl;
    if (!isSafeHttpUrl(payload.url, safePageUrl)) {
        // Allow legitimate http(s) page URLs with unencoded query characters (e.g. { } | ^)
        // by percent-encoding through EmbeddedMetadata::sanitizeHttpUrl before strict validation.
        QString const encodedPageUrl = EmbeddedMetadata::sanitizeHttpUrl(payload.url);
        if (!encodedPageUrl.isEmpty())
            (void)isSafeHttpUrl(encodedPageUrl, safePageUrl);
    }
    QString safeLinkUrl;
    (void)isSafeHttpUrl(payload.linkUrl, safeLinkUrl);
    QString safeImageUrl;
    (void)isSafeHttpUrl(payload.imageUrl, safeImageUrl);
    QString safeMediaUrl;
    (void)isSafeHttpUrl(payload.mediaUrl, safeMediaUrl);

    QString const cleanTitle = sanitizeSingleLineText(payload.title, 512);
    QString const cleanLinkText = sanitizeSingleLineText(payload.linkText, 512);
    QString const cleanSpace = sanitizeSingleLineText(payload.space, 128);
    QString selText = sanitizeMultilineText(payload.selectionText, 65536);
    QString selMd = sanitizeMultilineText(
        payload.selectionMarkdown.isEmpty() ? payload.selectionText : payload.selectionMarkdown,
        65536);
    QString pageMd = sanitizeMultilineText(payload.pageMarkdown, 200000);

    bool const allowEmbedded = !safePageUrl.isEmpty()
        && !isBlockedInternalPageUrl(safePageUrl)
        && !payload.embedded.isEmpty();
    QJsonObject embeddedObj = allowEmbedded
        ? EmbeddedMetadata::sanitize(
            payload.embedded,
            safePageUrl,
            EmbeddedMetadata::kMaxEmbeddedBytes,
            /*allowCaptionTracks=*/false)
        : QJsonObject {};

    auto serialize = [&]() -> QByteArray {
        QJsonObject obj;
        obj.insert(QStringLiteral("url"), safePageUrl);
        obj.insert(QStringLiteral("title"), cleanTitle);
        obj.insert(QStringLiteral("link_url"), safeLinkUrl);
        obj.insert(QStringLiteral("link_text"), cleanLinkText);
        obj.insert(QStringLiteral("selection_text"), selText);
        obj.insert(QStringLiteral("selection_markdown"), selMd);
        obj.insert(QStringLiteral("page_markdown"), pageMd);
        obj.insert(QStringLiteral("image_url"), safeImageUrl);
        obj.insert(QStringLiteral("media_url"), safeMediaUrl);
        obj.insert(QStringLiteral("space"), cleanSpace);
        if (!embeddedObj.isEmpty())
            obj.insert(QStringLiteral("embedded"), embeddedObj);
        return QJsonDocument(obj).toJson(QJsonDocument::Compact);
    };

    QByteArray encoded = serialize();
    if (encoded.size() <= cap)
        return encoded;

    // Progressively shrink large text bodies FIRST so compact high-value `embedded` metadata
    // survives intact inside <= maxBytes. Only shrink/drop `embedded` as a last resort.
    auto shrinkField = [&](QString& field) {
        if (encoded.size() <= cap || field.isEmpty())
            return;
        qsizetype lo = 0;
        qsizetype hi = field.size();
        QString const original = field;
        while (lo < hi) {
            qsizetype const mid = lo + (hi - lo + 1) / 2;
            field = truncateUtf8ToChars(original, mid);
            if (serialize().size() <= cap)
                lo = mid;
            else
                hi = mid - 1;
        }
        field = truncateUtf8ToChars(original, lo);
        encoded = serialize();
    };

    // Progressive truncation order:
    // 1. Shrink `page_markdown` first so user selections and compact `embedded` survive intact.
    // 2. On tight caps (e.g. 16 KiB Unix sockets):
    //    - If keeping both `selection_text` and `selection_markdown` intact leaves room for
    //      `embedded`, bound `embedded` to fit alongside the intact selection.
    //    - Otherwise (e.g. a huge CJK selection whose `selection_text` + `selection_markdown`
    //      alone exceeds the cap), shrink `selection_markdown` before dropping `embedded` while
    //      keeping `selection_text` intact ahead of `embedded`.
    // 3. Only shrink `selection_text` if the payload still exceeds cap with `embedded` dropped.
    shrinkField(pageMd);

    if (encoded.size() > cap && !embeddedObj.isEmpty()) {
        embeddedObj = QJsonObject {};
        QByteArray const baseWithBothSelections = serialize();
        int const remainingWithBoth = cap - static_cast<int>(baseWithBothSelections.size()) - 12; // ,"embedded":
        if (remainingWithBoth >= 64) {
            embeddedObj = EmbeddedMetadata::sanitize(
                payload.embedded,
                safePageUrl,
                remainingWithBoth,
                /*allowCaptionTracks=*/false);
            encoded = serialize();
            if (encoded.size() > cap) {
                embeddedObj = QJsonObject {};
                encoded = baseWithBothSelections;
            }
        } else {
            // Keep `selection_text` intact, see if shrinking `selection_markdown` leaves room for `embedded`.
            QString const savedSelMd = selMd;
            selMd.clear();
            QByteArray const baseWithSelTextOnly = serialize();
            int const remainingWithSelText = cap - static_cast<int>(baseWithSelTextOnly.size()) - 12;
            if (remainingWithSelText >= 64) {
                embeddedObj = EmbeddedMetadata::sanitize(
                    payload.embedded,
                    safePageUrl,
                    remainingWithSelText,
                    /*allowCaptionTracks=*/false);
                encoded = serialize();
                if (encoded.size() > cap) {
                    embeddedObj = QJsonObject {};
                    encoded = baseWithSelTextOnly;
                }
                selMd = savedSelMd;
                encoded = serialize();
                shrinkField(selMd);
            } else {
                selMd = savedSelMd;
                encoded = baseWithBothSelections;
            }
        }
    }

    shrinkField(selMd);
    shrinkField(selText);

    if (encoded.size() > cap)
        return {};
    return encoded;
}

}
