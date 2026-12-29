#include "engine/EmbeddedMetadata.h"

#include "automation/AuthReadPolicy.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

bool hasControlOrNul(QString const& s)
{
    for (QChar const ch : s) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
    }
    return false;
}

QString sanitizeSingleLine(QString const& raw, int maxChars)
{
    if (maxChars <= 0)
        return {};
    QString out;
    out.reserve(std::min<qsizetype>(raw.size(), maxChars));
    bool prevSpace = false;
    for (QChar const ch : AuthReadPolicy::stripControlChars(raw, true)) {
        ushort const u = ch.unicode();
        if (u == 0 || (u >= 0x7f && u <= 0x9f))
            continue;
        if (u < 0x20) {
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

bool hasDangerousSchemePrefix(QString const& s)
{
    QString const lower = s.trimmed().toLower();
    return lower.startsWith(QStringLiteral("javascript:"))
        || lower.startsWith(QStringLiteral("file:"))
        || lower.startsWith(QStringLiteral("data:"))
        || lower.startsWith(QStringLiteral("ravel:"))
        || lower.startsWith(QStringLiteral("vbscript:"))
        || lower.startsWith(QStringLiteral("blob:"))
        || lower.startsWith(QStringLiteral("about:"));
}

bool hasBareDangerousUriPrefix(QString const& s)
{
    QString const lower = s.trimmed().toLower();
    static QString const kPrefixes[] = {
        QStringLiteral("javascript:"),
        QStringLiteral("vbscript:"),
        QStringLiteral("data:"),
        QStringLiteral("file:"),
        QStringLiteral("ravel:"),
        QStringLiteral("blob:"),
    };
    for (QString const& prefix : kPrefixes) {
        if (lower.startsWith(prefix) && lower.size() > prefix.size() && !lower.at(prefix.size()).isSpace())
            return true;
    }
    return false;
}

bool isDangerousKeyName(QString const& key)
{
    return key.isEmpty()
        || key == QStringLiteral("__proto__")
        || key == QStringLiteral("constructor")
        || key == QStringLiteral("prototype");
}

bool isOgUrlKey(QString const& lowerKey)
{
    static QSet<QString> const kKeys = {
        QStringLiteral("og:url"),
        QStringLiteral("og:image"),
        QStringLiteral("og:image:url"),
        QStringLiteral("og:image:secure_url"),
        QStringLiteral("og:video"),
        QStringLiteral("og:video:url"),
        QStringLiteral("og:video:secure_url"),
        QStringLiteral("og:audio"),
        QStringLiteral("og:audio:url"),
        QStringLiteral("og:audio:secure_url"),
    };
    return kKeys.contains(lowerKey);
}

bool isAllowedMetaKey(QString const& lowerKey)
{
    static QSet<QString> const kKeys = {
        QStringLiteral("description"),
        QStringLiteral("author"),
        QStringLiteral("keywords"),
        QStringLiteral("twitter:card"),
        QStringLiteral("twitter:title"),
        QStringLiteral("twitter:description"),
        QStringLiteral("twitter:image"),
        QStringLiteral("twitter:image:src"),
        QStringLiteral("twitter:site"),
        QStringLiteral("twitter:creator"),
        QStringLiteral("twitter:url"),
    };
    return kKeys.contains(lowerKey);
}

bool isMetaUrlKey(QString const& lowerKey)
{
    return lowerKey == QStringLiteral("twitter:image")
        || lowerKey == QStringLiteral("twitter:image:src")
        || lowerKey == QStringLiteral("twitter:url");
}

bool isJsonLdUrlKey(QString const& key)
{
    QString const lower = key.toLower();
    static QSet<QString> const kKeys = {
        QStringLiteral("@id"),
        QStringLiteral("url"),
        QStringLiteral("image"),
        QStringLiteral("logo"),
        QStringLiteral("thumbnailurl"),
        QStringLiteral("contenturl"),
        QStringLiteral("embedurl"),
        QStringLiteral("sameas"),
        QStringLiteral("mainentityofpage"),
        QStringLiteral("target"),
        QStringLiteral("urltemplate"),
        QStringLiteral("license"),
        QStringLiteral("hasmap"),
    };
    if (kKeys.contains(lower))
        return true;
    return lower.endsWith(QStringLiteral("url"))
        || lower.endsWith(QStringLiteral("uri"))
        || lower.endsWith(QStringLiteral("href"))
        || lower.endsWith(QStringLiteral("src"));
}

bool isCoreSchemaOrgKey(QString const& key)
{
    static QSet<QString> const kCore = {
        QStringLiteral("@context"),
        QStringLiteral("@type"),
        QStringLiteral("@id"),
        QStringLiteral("@graph"),
        QStringLiteral("name"),
        QStringLiteral("headline"),
        QStringLiteral("title"),
        QStringLiteral("description"),
        QStringLiteral("url"),
        QStringLiteral("image"),
        QStringLiteral("author"),
        QStringLiteral("creator"),
        QStringLiteral("director"),
        QStringLiteral("datepublished"),
        QStringLiteral("aggregaterating"),
        QStringLiteral("ratingvalue"),
        QStringLiteral("ratingcount"),
        QStringLiteral("offers"),
        QStringLiteral("price"),
        QStringLiteral("pricecurrency"),
        QStringLiteral("availability"),
        QStringLiteral("brand"),
        QStringLiteral("sku"),
        QStringLiteral("servescuisine"),
        QStringLiteral("pricerange"),
        QStringLiteral("address"),
        QStringLiteral("telephone"),
        QStringLiteral("genre"),
        QStringLiteral("duration"),
    };
    return kCore.contains(key.toLower());
}

struct LdSanitizeLimits {
    int maxDepth { EmbeddedMetadata::kMaxDepth };
    int maxKeys { EmbeddedMetadata::kMaxObjectKeys };
    int maxArray { EmbeddedMetadata::kMaxArrayItems };
    int maxString { EmbeddedMetadata::kMaxStringChars };
    bool coreKeysOnlyAtRoot { false };
};

QJsonValue sanitizeJsonLdValue(
    QJsonValue const& val,
    QString const& pageUrl,
    LdSanitizeLimits const& limits,
    int depth,
    bool isUrlField)
{
    if (val.isUndefined() || val.isNull() || depth > limits.maxDepth)
        return QJsonValue::Undefined;

    if (val.isBool())
        return val;

    if (val.isDouble()) {
        double const d = val.toDouble();
        return std::isfinite(d) ? val : QJsonValue::Undefined;
    }

    if (val.isString()) {
        QString const rawStr = val.toString();
        if (isUrlField) {
            QString const safe = EmbeddedMetadata::sanitizeHttpUrl(rawStr, pageUrl);
            return safe.isEmpty() ? QJsonValue::Undefined : QJsonValue(safe);
        }
        QString const clean = sanitizeSingleLine(rawStr, limits.maxString);
        if (clean.isEmpty() || hasBareDangerousUriPrefix(clean))
            return QJsonValue::Undefined;
        return QJsonValue(clean);
    }

    if (val.isArray()) {
        if (depth >= limits.maxDepth)
            return QJsonValue::Undefined;
        QJsonArray const src = val.toArray();
        QJsonArray out;
        for (QJsonValue const& elem : src) {
            if (out.size() >= limits.maxArray)
                break;
            QJsonValue const cleaned = sanitizeJsonLdValue(elem, pageUrl, limits, depth + 1, isUrlField);
            if (!cleaned.isUndefined())
                out.append(cleaned);
        }
        return out.isEmpty() ? QJsonValue::Undefined : QJsonValue(out);
    }

    if (val.isObject()) {
        if (depth >= limits.maxDepth)
            return QJsonValue::Undefined;
        QJsonObject const src = val.toObject();
        QJsonObject out;
        int count = 0;

        auto processKey = [&](QString const& rawKey, QJsonValue const& rawVal) {
            if (count >= limits.maxKeys)
                return;
            QString const key = sanitizeSingleLine(rawKey, EmbeddedMetadata::kMaxKeyChars);
            if (isDangerousKeyName(key) || out.contains(key))
                return;
            bool const childIsUrl = isJsonLdUrlKey(key);
            QJsonValue const cleaned = sanitizeJsonLdValue(rawVal, pageUrl, limits, depth + 1, childIsUrl);
            if (!cleaned.isUndefined()) {
                out.insert(key, cleaned);
                ++count;
            }
        };

        // Always process high-value Schema.org core keys first so verbose alphabetical keys
        // (e.g. a..m custom properties) cannot crowd out `name`, `url`, `offers`, etc.
        for (auto it = src.constBegin(); it != src.constEnd() && count < limits.maxKeys; ++it) {
            if (isCoreSchemaOrgKey(it.key()))
                processKey(it.key(), it.value());
        }
        if (!limits.coreKeysOnlyAtRoot || depth > 1) {
            for (auto it = src.constBegin(); it != src.constEnd() && count < limits.maxKeys; ++it) {
                if (!isCoreSchemaOrgKey(it.key()))
                    processKey(it.key(), it.value());
            }
        }
        return out.isEmpty() ? QJsonValue::Undefined : QJsonValue(out);
    }

    return QJsonValue::Undefined;
}

QJsonArray sanitizeJsonLdArray(
    QJsonArray const& rawArray,
    QString const& pageUrl,
    LdSanitizeLimits const& limits,
    int maxBlocks = EmbeddedMetadata::kMaxJsonLdBlocks)
{
    QJsonArray out;
    for (QJsonValue const& item : rawArray) {
        if (out.size() >= maxBlocks)
            break;
        if (!item.isObject() && !item.isArray())
            continue;
        QJsonValue const cleaned = sanitizeJsonLdValue(item, pageUrl, limits, 0, false);
        if (!cleaned.isUndefined())
            out.append(cleaned);
    }
    return out;
}

int compactJsonSize(QJsonObject const& obj)
{
    return static_cast<int>(QJsonDocument(obj).toJson(QJsonDocument::Compact).size());
}

void shrinkStringMapField(QJsonObject& parent, QString const& fieldName, int maxValChars, QSet<QString> const* keepOnlyKeys = nullptr)
{
    if (!parent.contains(fieldName) || !parent.value(fieldName).isObject())
        return;
    QJsonObject const src = parent.value(fieldName).toObject();
    QJsonObject shrunk;
    for (auto it = src.constBegin(); it != src.constEnd(); ++it) {
        QString const key = it.key();
        if (keepOnlyKeys && !keepOnlyKeys->contains(key))
            continue;
        QString const val = it.value().toString();
        bool const isUrl = (fieldName == QStringLiteral("open_graph") && isOgUrlKey(key))
            || (fieldName == QStringLiteral("meta") && isMetaUrlKey(key));
        if (isUrl) {
            // Never truncate URLs mid-string; keep intact if reasonable.
            if (val.size() <= 512)
                shrunk.insert(key, val);
        } else {
            QString const cut = val.left(maxValChars).trimmed();
            if (!cut.isEmpty())
                shrunk.insert(key, cut);
        }
    }
    if (shrunk.isEmpty())
        parent.remove(fieldName);
    else
        parent.insert(fieldName, shrunk);
}

// Shared read-only JS function body executed inside the page document.
// Accepts one boolean argument: INCLUDE_CAPTION_TRACKS.
inline constexpr char kExtractFunctionTemplate[] = R"RAVEL_JS(
((INCLUDE_CAPTION_TRACKS) => {
    const MAX_STRING = 1024;
    const MAX_URL = 2048;
    const MAX_KEY = 128;
    const MAX_DEPTH = 6;
    const MAX_KEYS = 32;
    const MAX_ARRAY = 32;
    const MAX_LD_BLOCKS = 8;
    const MAX_LD_NODES = 32;
    const MAX_RAW_LD = 524288;
    const MAX_OG = 32;

    function stripCtrl(str) {
        return ravelStripInvisible(String(str == null ? '' : str), false);
    }

    function hasDangerousScheme(s) {
        return /^(?:javascript|file|data|ravel|vbscript|blob|about):/i.test(s);
    }

    function hasBareDangerousUri(s) {
        return /^(?:javascript|vbscript|data|file|ravel|blob):\S/i.test(s);
    }

    function safeHttpUrl(raw) {
        const s = String(raw == null ? '' : raw).trim();
        if (!s || s.length > MAX_URL || /[\u0000-\u001F\u007F-\u009F]/.test(s) || hasDangerousScheme(s)) return '';
        try {
            const u = new URL(s, location.href);
            if (u.protocol !== 'http:' && u.protocol !== 'https:') return '';
            if (u.username || u.password) return '';
            if (!u.hostname || u.hostname.startsWith('-') || u.href.length > MAX_URL) return '';
            return u.href;
        } catch (_) {
            return '';
        }
    }

    const OG_URL_KEYS = new Set([
        'og:url',
        'og:image',
        'og:image:url',
        'og:image:secure_url',
        'og:video',
        'og:video:url',
        'og:video:secure_url',
        'og:audio',
        'og:audio:url',
        'og:audio:secure_url'
    ]);

    const META_KEEP = new Set([
        'description',
        'author',
        'keywords',
        'twitter:card',
        'twitter:title',
        'twitter:description',
        'twitter:image',
        'twitter:image:src',
        'twitter:site',
        'twitter:creator',
        'twitter:url'
    ]);

    const META_URL_KEYS = new Set([
        'twitter:image',
        'twitter:image:src',
        'twitter:url'
    ]);

    const LD_URL_KEYS = new Set([
        '@id',
        'url',
        'image',
        'logo',
        'thumbnailurl',
        'contenturl',
        'embedurl',
        'sameas',
        'mainentityofpage',
        'target',
        'urltemplate',
        'license',
        'hasmap'
    ]);

    function isLdUrlKey(key) {
        const lower = key.toLowerCase();
        return LD_URL_KEYS.has(lower)
            || lower.endsWith('url')
            || lower.endsWith('uri')
            || lower.endsWith('href')
            || lower.endsWith('src');
    }

    const LD_CORE_KEYS = new Set([
        '@context', '@type', '@id', '@graph', 'name', 'headline', 'title', 'description',
        'url', 'image', 'author', 'creator', 'director', 'datepublished', 'aggregaterating',
        'ratingvalue', 'ratingcount', 'offers', 'price', 'pricecurrency', 'availability',
        'brand', 'sku', 'servescuisine', 'pricerange', 'address', 'telephone', 'genre', 'duration'
    ]);

    function sanitizeLd(val, depth, isUrlField) {
        if (val == null || depth > MAX_DEPTH) return undefined;
        const t = typeof val;
        if (t === 'boolean') return val;
        if (t === 'number') return Number.isFinite(val) ? val : undefined;
        if (t === 'string') {
            if (isUrlField) {
                const u = safeHttpUrl(val);
                return u || undefined;
            }
            const s = stripCtrl(val);
            if (!s || hasBareDangerousUri(s)) return undefined;
            return s.slice(0, MAX_STRING);
        }
        if (Array.isArray(val)) {
            if (depth >= MAX_DEPTH) return undefined;
            const out = [];
            for (let i = 0; i < val.length && out.length < MAX_ARRAY; i++) {
                const item = sanitizeLd(val[i], depth + 1, isUrlField);
                if (item !== undefined) out.push(item);
            }
            return out.length > 0 ? out : undefined;
        }
        if (t === 'object') {
            if (depth >= MAX_DEPTH) return undefined;
            const out = {};
            let count = 0;
            const allKeys = Object.keys(val);
            const orderedKeys = [];
            for (const k of allKeys) {
                if (LD_CORE_KEYS.has(k.toLowerCase())) orderedKeys.push(k);
            }
            for (const k of allKeys) {
                if (!LD_CORE_KEYS.has(k.toLowerCase())) orderedKeys.push(k);
            }
            for (const rawKey of orderedKeys) {
                if (count >= MAX_KEYS) break;
                const key = stripCtrl(rawKey).slice(0, MAX_KEY);
                if (!key || key === '__proto__' || key === 'constructor' || key === 'prototype') continue;
                if (Object.prototype.hasOwnProperty.call(out, key)) continue;
                const childIsUrl = isLdUrlKey(key);
                const child = sanitizeLd(val[rawKey], depth + 1, childIsUrl);
                if (child !== undefined) {
                    out[key] = child;
                    count++;
                }
            }
            return count > 0 ? out : undefined;
        }
        return undefined;
    }

    const embedded = {};

    try {
        const proto = (typeof location === 'object' && location && typeof location.protocol === 'string')
            ? location.protocol.toLowerCase()
            : '';
        if (proto !== 'http:' && proto !== 'https:') return embedded;
    } catch (_) {
        return embedded;
    }

    try {
        for (const link of Array.from(__S.call(document,'querySelectorAll','link[rel][href]'))) {
            const rels = stripCtrl(__S.call(link,'getAttribute','rel') || '').toLowerCase().split(/\s+/);
            if (!rels.includes('canonical')) continue;
            const href = safeHttpUrl(__S.call(link,'getAttribute','href') || '');
            if (href) {
                embedded.canonical = href;
                break;
            }
        }
    } catch (_) {}

    try {
        const og = {};
        let ogCount = 0;
        for (const m of Array.from(__S.call(document,'querySelectorAll','meta[property], meta[name]'))) {
            if (ogCount >= MAX_OG) break;
            const rawProp = stripCtrl(__S.call(m,'getAttribute','property') || __S.call(m,'getAttribute','name') || '');
            if (!rawProp) continue;
            const prop = rawProp.toLowerCase();
            if (!prop.startsWith('og:') || prop.length > MAX_KEY) continue;
            if (Object.prototype.hasOwnProperty.call(og, prop)) continue;
            const rawContent = __S.call(m,'getAttribute','content') || '';
            let val = '';
            if (OG_URL_KEYS.has(prop)) {
                val = safeHttpUrl(rawContent);
            } else {
                const s = stripCtrl(rawContent);
                val = hasBareDangerousUri(s) ? '' : s.slice(0, MAX_STRING);
            }
            if (val) {
                og[prop] = val;
                ogCount++;
            }
        }
        if (ogCount > 0) embedded.open_graph = og;
    } catch (_) {}

    try {
        const meta = {};
        for (const m of Array.from(__S.call(document,'querySelectorAll','meta[name], meta[property]'))) {
            const name = stripCtrl(__S.call(m,'getAttribute','name') || __S.call(m,'getAttribute','property') || '').toLowerCase();
            if (!META_KEEP.has(name) || Object.prototype.hasOwnProperty.call(meta, name)) continue;
            const rawContent = __S.call(m,'getAttribute','content') || '';
            let val = '';
            if (META_URL_KEYS.has(name)) {
                val = safeHttpUrl(rawContent);
            } else {
                const s = stripCtrl(rawContent);
                val = hasBareDangerousUri(s) ? '' : s.slice(0, MAX_STRING);
            }
            if (val) meta[name] = val;
        }
        if (Object.keys(meta).length > 0) embedded.meta = meta;
    } catch (_) {}

    try {
        const ldItems = [];
        let scanned = 0;
        for (const node of Array.from(__S.call(document,'querySelectorAll','script[type]'))) {
            if (ldItems.length >= MAX_LD_BLOCKS || scanned >= MAX_LD_NODES) break;
            const mime = stripCtrl(__S.call(node,'getAttribute','type') || '').toLowerCase().split(';')[0].trim();
            if (mime !== 'application/ld+json') continue;
            scanned++;
            const raw = (__S.get(node,'textContent') || '').trim();
            if (!raw || raw.length > MAX_RAW_LD) continue;
            try {
                const parsed = JSON.parse(raw);
                if (!parsed || typeof parsed !== 'object') continue;
                const clean = sanitizeLd(parsed, 0, false);
                if (clean !== undefined) ldItems.push(clean);
            } catch (_) {}
        }
        if (ldItems.length > 0) embedded.json_ld = ldItems;
    } catch (_) {}

    if (INCLUDE_CAPTION_TRACKS) {
        try {
            // An isolated script cannot see page variables. Read the initial player
            // data as a bounded literal only. Never evaluate any inline script.
            let tracks;
            let budget = 2097152;
            for (const script of __S.call(document,'querySelectorAll','script:not([src])')) {
                if (budget <= 0) break;
                const source = __S.get(script,'textContent') || '';
                budget -= source.length + 1;
                if (budget < 0) break;
                const key = 'ytInitialPlayerResponse';
                let start = -1;
                for (let at = source.indexOf(key); at >= 0; at = source.indexOf(key, at + key.length)) {
                    const prefix = source.endsWith('window.', at) ? at - 7 : at;
                    if (prefix && !/\s/.test(source[prefix - 1])) continue;
                    let i = at + key.length;
                    while (/\s/.test(source[i])) ++i;
                    if (source[i++] !== '=') continue;
                    while (/\s/.test(source[i])) ++i;
                    if (source[i] === '{') { start = i; break; }
                }
                if (start < 0) continue;
                // Trim each tail once. A non-matching suffix must not cause backtracking.
                let object = source.slice(start).trimEnd();
                if (object.endsWith(';')) object = object.slice(0, -1).trimEnd();
                if (!object.endsWith('}')) continue;
                try {
                    // Some players omit quotes on identifier keys. Skip strings verbatim.
                    const literal = object.replace(/"(?:[^"\\]|\\.)*"|([{,])\s*([a-zA-Z_$][\w$]*)\s*:/g,
                        (token, delimiter, key) => key ? delimiter + JSON.stringify(key) + ':' : token);
                    tracks = JSON.parse(literal)?.captions?.playerCaptionsTracklistRenderer?.captionTracks;
                    if (Array.isArray(tracks)) break;
                } catch (_) {}
            }
            if (Array.isArray(tracks) && tracks.length > 0) {
                const outTracks = [];
                for (const t of tracks.slice(0, 24)) {
                    if (!t || typeof t !== 'object') continue;
                    let name = '';
                    if (t.name) {
                        if (typeof t.name.simpleText === 'string') name = t.name.simpleText;
                        else if (Array.isArray(t.name.runs)) name = t.name.runs.map(r => r && r.text ? r.text : '').join('');
                        else if (typeof t.name === 'string') name = t.name;
                    }
                    outTracks.push({
                        language_code: stripCtrl(t.languageCode || '').slice(0, 64),
                        name: stripCtrl(name).slice(0, 256),
                        base_url: safeHttpUrl(t.baseUrl || ''),
                        kind: stripCtrl(t.kind || '').slice(0, 64),
                        is_translatable: Boolean(t.isTranslatable)
                    });
                }
                if (outTracks.length > 0) embedded.caption_tracks = outTracks;
            }
        } catch (_) {}
    }

    return embedded;
})
)RAVEL_JS";

}

bool EmbeddedMetadata::isHttpPageUrl(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > kMaxUrlChars || hasControlOrNul(trimmed))
        return false;
    if (hasDangerousSchemePrefix(trimmed))
        return false;

    QUrl const parsed(trimmed, QUrl::TolerantMode);
    if (!parsed.isValid() || parsed.isRelative())
        return false;

    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString const host = parsed.host().trimmed();
    return !host.isEmpty() && !host.startsWith(QLatin1Char('-')) && !hasControlOrNul(host);
}

QString EmbeddedMetadata::sanitizeHttpUrl(QString const& rawUrl, QString const& basePageUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > kMaxUrlChars || hasControlOrNul(trimmed))
        return {};
    if (hasDangerousSchemePrefix(trimmed))
        return {};

    QUrl parsed(trimmed, QUrl::TolerantMode);
    if (!parsed.isValid())
        return {};

    if (parsed.isRelative()) {
        if (!isHttpPageUrl(basePageUrl))
            return {};
        QUrl const base(basePageUrl.trimmed(), QUrl::TolerantMode);
        parsed = base.resolved(parsed);
        if (!parsed.isValid() || parsed.isRelative())
            return {};
    }

    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};

    if (!parsed.userName().isEmpty() || !parsed.password().isEmpty()
        || parsed.authority().contains(QLatin1Char('@'))) {
        return {};
    }

    QString const host = parsed.host().trimmed();
    if (host.isEmpty() || host.startsWith(QLatin1Char('-')) || hasControlOrNul(host))
        return {};

    QString const encoded = parsed.toString(QUrl::FullyEncoded);
    if (encoded.isEmpty() || encoded.size() > kMaxUrlChars
        || encoded.startsWith(QLatin1Char('-')) || hasControlOrNul(encoded)) {
        return {};
    }

    return encoded;
}

QString EmbeddedMetadata::buildExtractExpression(bool includeCaptionTracks)
{
    QString expr = QString::fromUtf8(kExtractFunctionTemplate);
    expr.append(includeCaptionTracks ? QStringLiteral("(true)") : QStringLiteral("(false)"));
    return expr;
}

QJsonObject EmbeddedMetadata::sanitize(
    QJsonObject const& raw,
    QString const& pageUrl,
    int maxBytes,
    bool allowCaptionTracks)
{
    if (raw.isEmpty() || !isHttpPageUrl(pageUrl))
        return {};

    int const effectiveCap = std::clamp(maxBytes > 0 ? maxBytes : kMaxEmbeddedBytes, 0, kMaxEmbeddedBytes);
    if (effectiveCap < 16)
        return {};

    QJsonObject out;

    // 1. Canonical URL
    if (raw.value(QStringLiteral("canonical")).isString()) {
        QString const canon = sanitizeHttpUrl(raw.value(QStringLiteral("canonical")).toString(), pageUrl);
        if (!canon.isEmpty())
            out.insert(QStringLiteral("canonical"), canon);
    }

    // 2. OpenGraph tags
    if (raw.value(QStringLiteral("open_graph")).isObject()) {
        QJsonObject const srcOg = raw.value(QStringLiteral("open_graph")).toObject();
        QJsonObject cleanOg;
        int ogCount = 0;
        for (auto it = srcOg.constBegin(); it != srcOg.constEnd(); ++it) {
            if (ogCount >= kMaxObjectKeys)
                break;
            if (!it.value().isString())
                continue;
            QString const prop = sanitizeSingleLine(it.key(), kMaxKeyChars).toLower();
            if (!prop.startsWith(QStringLiteral("og:")) || isDangerousKeyName(prop))
                continue;
            if (cleanOg.contains(prop))
                continue;
            QString val;
            if (isOgUrlKey(prop)) {
                val = sanitizeHttpUrl(it.value().toString(), pageUrl);
            } else {
                QString const s = sanitizeSingleLine(it.value().toString(), kMaxStringChars);
                if (!hasBareDangerousUriPrefix(s))
                    val = s;
            }
            if (!val.isEmpty()) {
                cleanOg.insert(prop, val);
                ++ogCount;
            }
        }
        if (!cleanOg.isEmpty())
            out.insert(QStringLiteral("open_graph"), cleanOg);
    }

    // 3. Standard & Twitter card meta tags
    if (raw.value(QStringLiteral("meta")).isObject()) {
        QJsonObject const srcMeta = raw.value(QStringLiteral("meta")).toObject();
        QJsonObject cleanMeta;
        for (auto it = srcMeta.constBegin(); it != srcMeta.constEnd(); ++it) {
            if (!it.value().isString())
                continue;
            QString const name = sanitizeSingleLine(it.key(), kMaxKeyChars).toLower();
            if (!isAllowedMetaKey(name) || cleanMeta.contains(name))
                continue;
            QString val;
            if (isMetaUrlKey(name)) {
                val = sanitizeHttpUrl(it.value().toString(), pageUrl);
            } else {
                QString const s = sanitizeSingleLine(it.value().toString(), kMaxStringChars);
                if (!hasBareDangerousUriPrefix(s))
                    val = s;
            }
            if (!val.isEmpty())
                cleanMeta.insert(name, val);
        }
        if (!cleanMeta.isEmpty())
            out.insert(QStringLiteral("meta"), cleanMeta);
    }

    // 4. Schema.org JSON-LD array
    QJsonArray const rawLd = raw.value(QStringLiteral("json_ld")).isArray()
        ? raw.value(QStringLiteral("json_ld")).toArray()
        : QJsonArray {};
    if (!rawLd.isEmpty()) {
        QJsonArray const cleanLd = sanitizeJsonLdArray(rawLd, pageUrl, LdSanitizeLimits {});
        if (!cleanLd.isEmpty())
            out.insert(QStringLiteral("json_ld"), cleanLd);
    }

    // 5. Optional YouTube caption_tracks (RAV-37 only)
    if (allowCaptionTracks && raw.value(QStringLiteral("caption_tracks")).isArray()) {
        QJsonArray const srcTracks = raw.value(QStringLiteral("caption_tracks")).toArray();
        QJsonArray cleanTracks;
        for (QJsonValue const& tv : srcTracks) {
            if (cleanTracks.size() >= kMaxCaptionTracks)
                break;
            if (!tv.isObject())
                continue;
            QJsonObject const t = tv.toObject();
            QJsonObject cleanTrack;
            cleanTrack.insert(QStringLiteral("language_code"), sanitizeSingleLine(t.value(QStringLiteral("language_code")).toString(), 64));
            cleanTrack.insert(QStringLiteral("name"), sanitizeSingleLine(t.value(QStringLiteral("name")).toString(), 256));
            cleanTrack.insert(QStringLiteral("base_url"), sanitizeHttpUrl(t.value(QStringLiteral("base_url")).toString(), pageUrl));
            cleanTrack.insert(QStringLiteral("kind"), sanitizeSingleLine(t.value(QStringLiteral("kind")).toString(), 64));
            cleanTrack.insert(QStringLiteral("is_translatable"), t.value(QStringLiteral("is_translatable")).toBool(false));
            cleanTracks.append(cleanTrack);
        }
        if (!cleanTracks.isEmpty())
            out.insert(QStringLiteral("caption_tracks"), cleanTracks);
    }

    if (out.isEmpty() || compactJsonSize(out) <= effectiveCap)
        return out;

    // Progressive bounding so compact high-value metadata (canonical, open_graph, meta,
    // core JSON-LD) survives intact within <= effectiveCap (default 32 KiB).
    if (out.contains(QStringLiteral("json_ld"))) {
        static constexpr LdSanitizeLimits kTiers[] = {
            { 4, 16, 12, 256, false },
            { 3, 10, 6, 128, false },
            { 3, 10, 4, 96, true },
            { 1, 8, 2, 96, true },
        };
        for (LdSanitizeLimits const& tier : kTiers) {
            QJsonArray shrunk = sanitizeJsonLdArray(rawLd, pageUrl, tier);
            if (shrunk.isEmpty()) {
                out.remove(QStringLiteral("json_ld"));
                break;
            }
            out.insert(QStringLiteral("json_ld"), shrunk);
            if (compactJsonSize(out) <= effectiveCap)
                return out;
            while (shrunk.size() > 1 && compactJsonSize(out) > effectiveCap) {
                shrunk.removeLast();
                out.insert(QStringLiteral("json_ld"), shrunk);
            }
            if (compactJsonSize(out) <= effectiveCap)
                return out;
        }
        if (compactJsonSize(out) > effectiveCap)
            out.remove(QStringLiteral("json_ld"));
        if (compactJsonSize(out) <= effectiveCap)
            return out;
    }

    if (out.contains(QStringLiteral("caption_tracks"))) {
        QJsonArray tracks = out.value(QStringLiteral("caption_tracks")).toArray();
        while (!tracks.isEmpty() && compactJsonSize(out) > effectiveCap) {
            tracks.removeLast();
            if (tracks.isEmpty())
                out.remove(QStringLiteral("caption_tracks"));
            else
                out.insert(QStringLiteral("caption_tracks"), tracks);
        }
        if (compactJsonSize(out) <= effectiveCap)
            return out;
    }

    if (out.contains(QStringLiteral("meta"))) {
        shrinkStringMapField(out, QStringLiteral("meta"), 160);
        if (compactJsonSize(out) > effectiveCap)
            out.remove(QStringLiteral("meta"));
        if (compactJsonSize(out) <= effectiveCap)
            return out;
    }

    if (out.contains(QStringLiteral("open_graph"))) {
        shrinkStringMapField(out, QStringLiteral("open_graph"), 160);
        if (compactJsonSize(out) > effectiveCap) {
            static QSet<QString> const kCoreOg = {
                QStringLiteral("og:title"),
                QStringLiteral("og:type"),
                QStringLiteral("og:url"),
                QStringLiteral("og:image"),
                QStringLiteral("og:site_name"),
                QStringLiteral("og:description"),
            };
            shrinkStringMapField(out, QStringLiteral("open_graph"), 128, &kCoreOg);
        }
        if (compactJsonSize(out) > effectiveCap)
            out.remove(QStringLiteral("open_graph"));
        if (compactJsonSize(out) <= effectiveCap)
            return out;
    }

    if (compactJsonSize(out) > effectiveCap)
        out.remove(QStringLiteral("canonical"));

    if (compactJsonSize(out) > effectiveCap)
        return {};

    return out;
}

}
