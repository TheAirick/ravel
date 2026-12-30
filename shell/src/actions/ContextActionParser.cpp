#include "config/PublicWebUrl.h"
#include "actions/ContextActionParser.h"

#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "config/TomlLite.h"
#include "config/TomlReader.h"
#include "engine/EmbeddedMetadata.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace Ravel {

namespace {

bool readTomlStringArray(Toml::Value const& value, QStringList& out)
{
    if (!value.isArray())
        return false;
    QStringList items;
    items.reserve(value.items.size());
    for (Toml::Value const& item : value.items) {
        if (!item.isString())
            return false;
        items.append(item.string);
    }
    out = std::move(items);
    return true;
}

bool isKnownActionField(QString const& key)
{
    return key == QStringLiteral("id")
        || key == QStringLiteral("label")
        || key == QStringLiteral("kind")
        || key == QStringLiteral("scopes")
        || key == QStringLiteral("domains")
        || key == QStringLiteral("command")
        || key == QStringLiteral("stdin_json")
        || key == QStringLiteral("enabled")
        || key == QStringLiteral("template")
        || key == QStringLiteral("socket")
        || key == QStringLiteral("toast");
}

bool isTableArray(Toml::Value const& value)
{
    if (!value.isArray() || value.items.isEmpty())
        return false;
    for (Toml::Value const& item : value.items) {
        if (!item.isTable() || item.inlineTable)
            return false;
    }
    return true;
}

int tomlEntryLine(Toml::Value const& value)
{
    return value.keyLine > 0 ? value.keyLine : value.line;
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

    if (a.id.isEmpty() || a.id.startsWith("builtin:") || TomlLite::hasAsciiControlChars(a.id) || containsNul(a.id)) {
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

void applyActionField(
    DraftAction& draft,
    QString const& key,
    Toml::Value const& value,
    QStringList& errors)
{
    int const line = tomlEntryLine(value);
    draft.hasAnyKey = true;

    if (key == QStringLiteral("id")) {
        if (value.isString())
            draft.action.id = value.string.trimmed();
        else
            errors.append(QStringLiteral("line %1: id must be a quoted string").arg(line));
    } else if (key == QStringLiteral("label")) {
        if (value.isString())
            draft.action.label = value.string.trimmed();
        else
            errors.append(QStringLiteral("line %1: label must be a quoted string").arg(line));
    } else if (key == QStringLiteral("kind")) {
        if (value.isString()) {
            draft.action.kind = value.string.trimmed().toLower();
            draft.hasExplicitKind = true;
        } else {
            errors.append(QStringLiteral("line %1: kind must be a quoted string").arg(line));
        }
    } else if (key == QStringLiteral("scopes")) {
        QStringList rawScopes;
        if (!readTomlStringArray(value, rawScopes)) {
            errors.append(QStringLiteral("line %1: scopes must be a string array").arg(line));
        } else {
            QStringList valid;
            for (QString const& s : rawScopes) {
                QString const clean = s.trimmed().toLower();
                if (!ContextActionParser::isValidScope(clean)) {
                    errors.append(QStringLiteral("line %1: unknown scope '%2'").arg(line).arg(s));
                } else if (!valid.contains(clean)) {
                    valid.append(clean);
                }
            }
            draft.action.scopes = valid;
            draft.hasExplicitScopes = true;
        }
    } else if (key == QStringLiteral("domains")) {
        QStringList rawDomains;
        if (!readTomlStringArray(value, rawDomains)) {
            errors.append(QStringLiteral("line %1: domains must be a string array").arg(line));
        } else {
            QStringList normalized;
            for (QString const& d : rawDomains) {
                bool ok = false;
                QString const clean = RavelConfig::normalizeFallbackDomainPattern(d, &ok);
                if (!ok) {
                    errors.append(QStringLiteral("line %1: invalid domain pattern '%2'").arg(line).arg(d));
                } else if (!normalized.contains(clean)) {
                    normalized.append(clean);
                }
            }
            draft.action.domains = normalized;
        }
    } else if (key == QStringLiteral("command")) {
        QStringList argv;
        if (!readTomlStringArray(value, argv))
            errors.append(QStringLiteral("line %1: command must be a string array").arg(line));
        else
            draft.action.command = argv;
    } else if (key == QStringLiteral("stdin_json")) {
        if (value.type != Toml::Value::Type::Boolean)
            errors.append(QStringLiteral("line %1: stdin_json must be a boolean").arg(line));
        else
            draft.action.stdinJson = value.boolean;
    } else if (key == QStringLiteral("enabled")) {
        if (value.type != Toml::Value::Type::Boolean)
            errors.append(QStringLiteral("line %1: enabled must be a boolean").arg(line));
        else
            draft.action.enabled = value.boolean;
    } else if (key == QStringLiteral("template")) {
        if (value.isString())
            draft.action.clipboardTemplate = value.string;
        else
            errors.append(QStringLiteral("line %1: template must be a quoted string").arg(line));
    } else if (key == QStringLiteral("socket")) {
        if (value.isString())
            draft.action.socketPath = value.string.trimmed();
        else
            errors.append(QStringLiteral("line %1: socket must be a quoted string").arg(line));
    } else if (key == QStringLiteral("toast")) {
        if (value.isString())
            draft.action.toastMessage = ContextActionParser::sanitizeSingleLineText(value.string, 160);
        else
            errors.append(QStringLiteral("line %1: toast must be a quoted string").arg(line));
    } else {
        errors.append(QStringLiteral("line %1: unknown field '%2'").arg(line).arg(key));
    }
}

void parseActionTable(
    Toml::Value const& table,
    bool fromArrayTable,
    QString const& sourceFile,
    int& tableIndex,
    QVector<ContextAction>& outActions,
    QStringList& outErrors)
{
    DraftAction draft;
    draft.fromArrayTable = fromArrayTable;

    for (auto const& [key, value] : table.entries) {
        if (!isKnownActionField(key)) {
            if (value.isTable() && !value.inlineTable) {
                outErrors.append(QStringLiteral("unsupported section '[action.%1]'").arg(key));
                continue;
            }
            if (isTableArray(value)) {
                outErrors.append(QStringLiteral("unsupported table array '[[action.%1]]'").arg(key));
                continue;
            }
        }
        applyActionField(draft, key, value, outErrors);
    }

    if (draft.hasAnyKey) {
        ++tableIndex;
        finalizeDraft(draft, sourceFile, tableIndex, outActions, outErrors);
    }
}

enum class TemplateMode {
    Argv,
    Clipboard,
};

QRegularExpression const& placeholderRegex()
{
    static QRegularExpression const kPlaceholderRe(QStringLiteral("\\{([a-z_]+)\\}"));
    return kPlaceholderRe;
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

struct PlaceholderContext {
    TemplateMode mode { TemplateMode::Argv };

    QString safePageUrl;
    bool hasSafePageUrl { false };
    QString safeLinkUrl;
    bool hasSafeLinkUrl { false };
    QString safeImageUrl;
    bool hasSafeImageUrl { false };
    QString safeMediaUrl;
    bool hasSafeMediaUrl { false };
    QString safeTargetUrl;

    QString title;
    QString pageTitle;
    QString linkText;
    QString selection;
    QString selectionMarkdown;
    QString pageMarkdown;
    QString space;

    static PlaceholderContext build(
        ContextActionPayload const& payload,
        QStringList const& actionScopes,
        TemplateMode mode)
    {
        PlaceholderContext ctx;
        ctx.mode = mode;
        ctx.hasSafePageUrl = ContextActionParser::isSafeHttpUrl(payload.url, ctx.safePageUrl);
        ctx.hasSafeLinkUrl = ContextActionParser::isSafeHttpUrl(payload.linkUrl, ctx.safeLinkUrl);
        ctx.hasSafeImageUrl = ContextActionParser::isSafeHttpUrl(payload.imageUrl, ctx.safeImageUrl);
        ctx.hasSafeMediaUrl = ContextActionParser::isSafeHttpUrl(payload.mediaUrl, ctx.safeMediaUrl);
        ctx.safeTargetUrl = ContextActionParser::resolveTargetUrl(payload, actionScopes);

        int const singleLineLimit = (mode == TemplateMode::Clipboard) ? 240 : 512;
        int const selectionLimit = (mode == TemplateMode::Clipboard) ? 65536 : 32768;

        ctx.pageTitle = ContextActionParser::sanitizeSingleLineText(payload.title, singleLineLimit);
        ctx.linkText = ContextActionParser::sanitizeSingleLineText(payload.linkText, singleLineLimit);
        if (mode == TemplateMode::Clipboard) {
            QString const effectiveTitle = (ctx.hasSafeLinkUrl && !ctx.linkText.isEmpty())
                ? ctx.linkText
                : (!ctx.pageTitle.isEmpty() ? ctx.pageTitle : ctx.safeTargetUrl);
            ctx.title = sanitizeMarkdownLinkLabel(effectiveTitle);
            ctx.pageMarkdown = ContextActionParser::sanitizeMultilineText(payload.pageMarkdown, 131072);
        } else {
            ctx.title = ctx.pageTitle;
        }

        ctx.selection = ContextActionParser::sanitizeMultilineText(payload.selectionText, selectionLimit);
        ctx.selectionMarkdown = ContextActionParser::sanitizeMultilineText(
            payload.selectionMarkdown.isEmpty() ? payload.selectionText : payload.selectionMarkdown,
            selectionLimit);
        if (mode == TemplateMode::Argv) {
            ctx.selection = ContextActionParser::sanitizeSingleLineText(ctx.selection, selectionLimit);
            ctx.selectionMarkdown = ContextActionParser::sanitizeSingleLineText(ctx.selectionMarkdown, selectionLimit);
        } else {
            ctx.safeTargetUrl.replace("(", "%28").replace(")", "%29");
        }
        ctx.space = ContextActionParser::sanitizeSingleLineText(payload.space, 128);
        return ctx;
    }

    bool expandString(QString const& tmpl, QString& out, QString& errorOut) const
    {
        bool const isClipboard = (mode == TemplateMode::Clipboard);
        auto requireUrl = [&](bool ok, QString const& value, QString const& argvErr, QString const& clipErr) -> bool {
            if (ok) {
                out.append(value);
                return true;
            }
            out.clear();
            errorOut = isClipboard ? clipErr : argvErr;
            return false;
        };

        out.clear();
        qsizetype lastPos = 0;
        auto it = placeholderRegex().globalMatch(tmpl);
        while (it.hasNext()) {
            auto const match = it.next();
            out.append(tmpl.mid(lastPos, match.capturedStart() - lastPos));
            QString const key = match.captured(1);

            if (key == QStringLiteral("url")) {
                if (!requireUrl(hasSafePageUrl, safePageUrl,
                        QStringLiteral("Blocked unsafe or missing page URL for {url}."),
                        QStringLiteral("No valid web URL available to copy.")))
                    return false;
            } else if (key == QStringLiteral("link_url")) {
                if (!requireUrl(hasSafeLinkUrl, safeLinkUrl,
                        QStringLiteral("Blocked unsafe or missing link URL for {link_url}."),
                        QStringLiteral("No valid link URL available to copy.")))
                    return false;
            } else if (key == QStringLiteral("image_url")) {
                if (!requireUrl(hasSafeImageUrl, safeImageUrl,
                        QStringLiteral("Blocked unsafe or missing image URL for {image_url}."),
                        QStringLiteral("No valid image URL available to copy.")))
                    return false;
            } else if (key == QStringLiteral("media_url")) {
                if (!requireUrl(hasSafeMediaUrl, safeMediaUrl,
                        QStringLiteral("Blocked unsafe or missing media URL for {media_url}."),
                        QStringLiteral("No valid media URL available to copy.")))
                    return false;
            } else if (key == QStringLiteral("target_url")) {
                if (!requireUrl(!safeTargetUrl.isEmpty(), safeTargetUrl,
                        QStringLiteral("Blocked unsafe or missing target URL for {target_url}."),
                        QStringLiteral("No valid URL available to copy.")))
                    return false;
            } else if (key == QStringLiteral("title")) {
                out.append(title);
            } else if (isClipboard && key == QStringLiteral("page_title")) {
                out.append(pageTitle);
            } else if (key == QStringLiteral("link_text")) {
                out.append(linkText);
            } else if (key == QStringLiteral("selection")) {
                out.append(selection);
            } else if (key == QStringLiteral("selection_markdown")) {
                out.append(selectionMarkdown);
            } else if (isClipboard && key == QStringLiteral("page_markdown")) {
                out.append(pageMarkdown);
            } else if (key == QStringLiteral("space")) {
                out.append(space);
            } else {
                out.append(match.captured(0));
            }
            lastPos = match.capturedEnd();
        }
        out.append(tmpl.mid(lastPos));
        return true;
    }
};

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
    p.isPrivate = map.value("isPrivate").toBool() || map.value("isSandboxed").toBool();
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
    if (!FallbackLauncher::isLaunchableHttpUrl(rawUrl, outNormalized))
        return false;
#if RAVEL_BUILD_TESTS
    if (allowLoopbackForTesting && QUrl(outNormalized).host() == "127.0.0.1")
        return true;
#endif
    QString normalized, host, error;
    if (PublicWebUrl::checkPublicWebUrl(outNormalized, normalized, host, error) != PublicWebCheck::Ok) {
        outNormalized.clear();
        return false;
    }
    return true;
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

    Toml::ParseResult const parsed = Toml::parse(content);
    if (!parsed.ok) {
        result.errors.append(parsed.error);
        return result;
    }

    DraftAction topLevel;
    int tableIndex = 0;

    auto flushTopLevel = [&]() {
        if (topLevel.hasAnyKey) {
            ++tableIndex;
            finalizeDraft(topLevel, sourceFile, tableIndex, result.actions, result.errors);
        }
        topLevel = DraftAction {};
    };

    for (auto const& [key, value] : parsed.root.entries) {
        if (key == QStringLiteral("action")) {
            flushTopLevel();
            if (value.isTable()) {
                parseActionTable(value, false, sourceFile, tableIndex, result.actions, result.errors);
            } else if (value.isArray()) {
                for (Toml::Value const& item : value.items) {
                    if (!item.isTable()) {
                        int const line = item.line > 0 ? item.line : tomlEntryLine(value);
                        result.errors.append(QStringLiteral("line %1: action entry must be a table").arg(line));
                        continue;
                    }
                    parseActionTable(item, true, sourceFile, tableIndex, result.actions, result.errors);
                }
            } else {
                result.errors.append(
                    QStringLiteral("line %1: action must be a table or array of tables").arg(tomlEntryLine(value)));
            }
            continue;
        }

        if (!isKnownActionField(key)) {
            if (value.isTable() && !value.inlineTable) {
                result.errors.append(QStringLiteral("unsupported section '[%1]'").arg(key));
                continue;
            }
            if (isTableArray(value)) {
                result.errors.append(QStringLiteral("unsupported table array '[[%1]]'").arg(key));
                continue;
            }
        }

        applyActionField(topLevel, key, value, result.errors);
    }

    flushTopLevel();
    return result;
}

bool ContextActionParser::matchesContext(ContextAction const& action, ContextActionPayload const& payload)
{
    if (!action.enabled || (payload.isPrivate && action.kind != "clipboard"))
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
            && hostMatchesAny(pageHost, action.domains);
        if (!domainOk)
            return false;
    }

    if (!action.linkDomains.isEmpty() && !hostMatchesAny(targetHost, action.linkDomains))
        return false;

    return true;
}

QString ContextActionParser::resolveTargetUrl(ContextActionPayload const& payload, QStringList const& actionScopes)
{
    QString norm;
    if (actionScopes.contains(QStringLiteral("video")) && !payload.mediaUrl.isEmpty())
        return isSafeHttpUrl(payload.mediaUrl, norm) ? norm : QString();
    if (actionScopes.contains(QStringLiteral("link")) && !payload.linkUrl.isEmpty())
        return isSafeHttpUrl(payload.linkUrl, norm) ? norm : QString();
    if (actionScopes.contains(QStringLiteral("image")) && !payload.imageUrl.isEmpty())
        return isSafeHttpUrl(payload.imageUrl, norm) ? norm : QString();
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

    PlaceholderContext const ctx = PlaceholderContext::build(payload, actionScopes, TemplateMode::Argv);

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
        if (idx == 0 && placeholderRegex().match(rawElem).hasMatch()) {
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
        if (auto const firstMatch = placeholderRegex().match(rawElem);
            firstMatch.hasMatch() && firstMatch.capturedStart() == 0
            && isUntrustedTextPlaceholder(firstMatch.captured(1))) {
            startsWithUntrustedTextPlaceholder = true;
        }

        QString expanded;
        if (!ctx.expandString(rawElem, expanded, errorOut)) {
            outArgv.clear();
            return false;
        }
        if (containsNul(expanded)) {
            errorOut = QStringLiteral("Expanded argument contains NUL byte.");
            outArgv.clear();
            return false;
        }
        if (startsWithUntrustedTextPlaceholder && !seenOptionTerminator && expanded.trimmed().startsWith(QLatin1Char('-'))) {
            errorOut = QStringLiteral("Blocked option-like argument starting with '-' from page text (use '--' or a flag prefix).");
            outArgv.clear();
            return false;
        }
        outArgv.append(std::move(expanded));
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

    PlaceholderContext const ctx = PlaceholderContext::build(payload, actionScopes, TemplateMode::Clipboard);
    return ctx.expandString(tmpl, outText, errorOut);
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
