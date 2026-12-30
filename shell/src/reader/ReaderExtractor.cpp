#include "reader/ReaderExtractor.h"

#include "engine/EmbeddedMetadata.h"
#include "engine/PageExtractScripts.h"
#include "model/UrlDisplayParts.h"

#include <QDate>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocale>
#include <QRegularExpression>
#include <QVariantMap>

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

bool isInvisibleCodeUnit(ushort u)
{
    return u == 0x061C || (u >= 0x200B && u <= 0x200F)
        || (u >= 0x202A && u <= 0x202E)
        || (u >= 0x2060 && u <= 0x2064)
        || (u >= 0x2066 && u <= 0x2069)
        || u == 0xFEFF
        || u == 0xFFFC;
}

bool isCjkCodePoint(uint cp)
{
    return (cp >= 0x3040 && cp <= 0x309F) // Hiragana
        || (cp >= 0x30A0 && cp <= 0x30FF) // Katakana
        || (cp >= 0x3400 && cp <= 0x4DBF) // CJK Extension A
        || (cp >= 0x4E00 && cp <= 0x9FFF) // CJK Unified Ideographs
        || (cp >= 0xAC00 && cp <= 0xD7AF) // Hangul Syllables
        || (cp >= 0xF900 && cp <= 0xFAFF) // CJK Compatibility Ideographs
        || (cp >= 0x20000 && cp <= 0x2FA1F); // CJK Extensions B..F
}

QString stripInvisiblesOnly(QString const& raw)
{
    QString out;
    out.reserve(raw.size());
    qsizetype const n = raw.size();
    for (qsizetype i = 0; i < n; ++i) {
        ushort const u = raw.at(i).unicode();
        // Tag characters U+E0000..U+E007F encoded as UTF-16 surrogate pair 0xDB40 + 0xDC00..0xDC7F.
        if (u == 0xDB40 && i + 1 < n) {
            ushort const lo = raw.at(i + 1).unicode();
            if (lo >= 0xDC00 && lo <= 0xDC7F) {
                ++i;
                continue;
            }
        }
        if (isInvisibleCodeUnit(u))
            continue;
        out.append(raw.at(i));
    }
    return out;
}

QString sanitizeText(QString const& raw, bool preserveNewlines, int maxChars, bool trimResult)
{
    if (maxChars <= 0 || raw.isEmpty())
        return {};

    QString out;
    out.reserve(std::min<qsizetype>(raw.size(), maxChars));
    bool prevSpace = false;
    qsizetype const n = raw.size();
    for (qsizetype i = 0; i < n && out.size() < maxChars; ++i) {
        QChar const ch = raw.at(i);
        ushort const u = ch.unicode();

        if (u == 0xDB40 && i + 1 < n) {
            ushort const lo = raw.at(i + 1).unicode();
            if (lo >= 0xDC00 && lo <= 0xDC7F) {
                ++i;
                continue;
            }
        }
        if (isInvisibleCodeUnit(u))
            continue;
        if (u >= 0x7F && u <= 0x9F)
            continue;

        if (preserveNewlines) {
            if (u == '\r') {
                if (i + 1 < n && raw.at(i + 1).unicode() == '\n')
                    continue;
                out.append(QLatin1Char('\n'));
                continue;
            }
            if (u == '\n' || u == '\t') {
                out.append(ch);
                continue;
            }
            if (u < 0x20)
                continue;
            // Avoid splitting a surrogate pair at the cap boundary.
            if (ch.isHighSurrogate() && out.size() + 1 >= maxChars)
                break;
            out.append(ch);
        } else {
            if (u < 0x20) {
                if (u == '\n' || u == '\r' || u == '\t') {
                    if (!prevSpace) {
                        out.append(QLatin1Char(' '));
                        prevSpace = true;
                    }
                }
                continue;
            }
            if (ch.isSpace()) {
                if (!prevSpace) {
                    out.append(QLatin1Char(' '));
                    prevSpace = true;
                }
            } else {
                if (ch.isHighSurrogate() && out.size() + 1 >= maxChars)
                    break;
                out.append(ch);
                prevSpace = false;
            }
        }
    }
    return trimResult ? out.trimmed() : out;
}

QString sanitizeUrlField(QString const& raw, QString const& pageUrl)
{
    if (raw.isEmpty())
        return {};
    QString const cleaned = stripInvisiblesOnly(raw);
    return EmbeddedMetadata::sanitizeHttpUrl(cleaned, pageUrl);
}

bool parseFlag(QJsonValue const& v)
{
    if (v.isBool())
        return v.toBool();
    if (v.isDouble())
        return v.toDouble() == 1.0;
    return false;
}

int parseIntField(QJsonValue const& v, int fallback)
{
    if (v.isDouble()) {
        double const d = v.toDouble();
        if (std::isfinite(d) && d >= -1000000.0 && d <= 1000000.0)
            return static_cast<int>(d);
    }
    return fallback;
}

bool isValidHexColor6(QString const& hex)
{
    if (hex.size() != 7 || hex.at(0) != QLatin1Char('#'))
        return false;
    for (qsizetype i = 1; i < 7; ++i) {
        ushort const c = hex.at(i).unicode();
        bool const ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok)
            return false;
    }
    return true;
}

bool isValidLangTag(QString const& tag)
{
    static QRegularExpression const kLangRe(QStringLiteral("^[A-Za-z]{2,3}(-[A-Za-z0-9]{1,8})*$"));
    return !tag.isEmpty() && tag.size() <= 35 && kLangRe.match(tag).hasMatch();
}

QString sanitizeCodeLang(QString const& raw)
{
    static QRegularExpression const kCodeLangRe(QStringLiteral("^[a-z0-9+#-]{1,20}$"));
    QString const clean = sanitizeText(raw, false, 20, true).toLower();
    return kCodeLangRe.match(clean).hasMatch() ? clean : QString();
}

QString formatPublishedDate(QString const& raw)
{
    QString const clean = sanitizeText(raw, false, ReaderExtractor::kMaxDateChars, true);
    if (clean.isEmpty())
        return {};
    // Try full ISO-8601 datetime first.
    QDateTime dt = QDateTime::fromString(clean, Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(clean, Qt::ISODate);
    if (dt.isValid() && dt.date().isValid())
        return QLocale().toString(dt.date(), QLocale::LongFormat);
    // Date-only ISO-8601 (YYYY-MM-DD).
    QDate const date = QDate::fromString(clean, Qt::ISODate);
    if (date.isValid())
        return QLocale().toString(date, QLocale::LongFormat);
    return {};
}

QString extractJsonLdField(QJsonArray const& ldArray, QString const& fieldName, bool allowAuthorObject)
{
    auto scanObj = [&](QJsonObject const& obj, auto&& self, int depth) -> QString {
        if (depth > 4)
            return {};
        QJsonValue const direct = obj.value(fieldName);
        if (direct.isString()) {
            QString const s = direct.toString().trimmed();
            if (!s.isEmpty())
                return s;
        }
        if (allowAuthorObject) {
            if (direct.isObject()) {
                QString const name = direct.toObject().value(QStringLiteral("name")).toString().trimmed();
                if (!name.isEmpty())
                    return name;
            } else if (direct.isArray()) {
                for (QJsonValue const& elem : direct.toArray()) {
                    if (elem.isString() && !elem.toString().trimmed().isEmpty())
                        return elem.toString().trimmed();
                    if (elem.isObject()) {
                        QString const name = elem.toObject().value(QStringLiteral("name")).toString().trimmed();
                        if (!name.isEmpty())
                            return name;
                    }
                }
            }
        }
        QJsonValue const graph = obj.value(QStringLiteral("@graph"));
        if (graph.isArray()) {
            for (QJsonValue const& g : graph.toArray()) {
                if (g.isObject()) {
                    QString const found = self(g.toObject(), self, depth + 1);
                    if (!found.isEmpty())
                        return found;
                }
            }
        }
        return {};
    };

    for (QJsonValue const& item : ldArray) {
        if (item.isObject()) {
            QString const found = scanObj(item.toObject(), scanObj, 0);
            if (!found.isEmpty())
                return found;
        }
    }
    return {};
}

QVector<ReaderRun> parseRunsArray(QJsonValue const& val, QString const& pageUrl, int maxBlockChars, int& blockCharsOut)
{
    blockCharsOut = 0;
    if (!val.isArray())
        return {};
    QJsonArray const arr = val.toArray();
    QVector<ReaderRun> runs;
    runs.reserve(std::min<qsizetype>(arr.size(), ReaderExtractor::kMaxRunsPerBlock));

    for (QJsonValue const& item : arr) {
        if (runs.size() >= ReaderExtractor::kMaxRunsPerBlock || blockCharsOut >= maxBlockChars)
            break;
        if (!item.isObject())
            continue;
        QJsonObject const obj = item.toObject();
        QJsonValue const xVal = obj.value(QStringLiteral("x"));
        if (!xVal.isString())
            continue;
        QString const rawText = xVal.toString();
        if (rawText == QStringLiteral("\n")) {
            if (!runs.isEmpty() && runs.last().text != QStringLiteral("\n")) {
                ReaderRun br;
                br.text = QStringLiteral("\n");
                runs.append(std::move(br));
            }
            continue;
        }
        int const remaining = maxBlockChars - blockCharsOut;
        QString const clean = sanitizeText(rawText, false, remaining, false);
        if (clean.isEmpty())
            continue;

        ReaderRun run;
        run.text = clean;
        run.bold = parseFlag(obj.value(QStringLiteral("b")));
        run.italic = parseFlag(obj.value(QStringLiteral("i")));
        run.code = parseFlag(obj.value(QStringLiteral("c")));
        QJsonValue const hVal = obj.value(QStringLiteral("h"));
        if (hVal.isString())
            run.href = sanitizeUrlField(hVal.toString(), pageUrl);

        blockCharsOut += static_cast<int>(run.text.size());
        runs.append(std::move(run));
    }

    // Trim leading whitespace/newlines.
    while (!runs.isEmpty()) {
        if (runs.first().text == QStringLiteral("\n")) {
            runs.removeFirst();
            continue;
        }
        QString& first = runs.first().text;
        qsizetype lead = 0;
        while (lead < first.size() && first.at(lead).isSpace())
            ++lead;
        if (lead > 0) {
            first.remove(0, lead);
            blockCharsOut = std::max(0, blockCharsOut - static_cast<int>(lead));
        }
        if (first.isEmpty())
            runs.removeFirst();
        else
            break;
    }

    // Trim trailing whitespace/newlines.
    while (!runs.isEmpty()) {
        if (runs.last().text == QStringLiteral("\n")) {
            runs.removeLast();
            continue;
        }
        QString& last = runs.last().text;
        qsizetype tail = last.size();
        while (tail > 0 && last.at(tail - 1).isSpace())
            --tail;
        if (tail < last.size()) {
            qsizetype const removed = last.size() - tail;
            last.truncate(tail);
            blockCharsOut = std::max(0, blockCharsOut - static_cast<int>(removed));
        }
        if (last.isEmpty())
            runs.removeLast();
        else
            break;
    }

    return runs;
}

void countWordsAndCjk(QString const& text, int& wordsOut, int& cjkOut)
{
    bool inToken = false;
    bool tokenHasWordChar = false;
    qsizetype const n = text.size();
    for (qsizetype i = 0; i < n; ++i) {
        QChar const ch = text.at(i);
        uint cp = ch.unicode();
        if (ch.isHighSurrogate() && i + 1 < n && text.at(i + 1).isLowSurrogate()) {
            cp = QChar::surrogateToUcs4(ch, text.at(i + 1));
            ++i;
        }
        if (isCjkCodePoint(cp)) {
            ++cjkOut;
            if (inToken && tokenHasWordChar) {
                ++wordsOut;
            }
            inToken = false;
            tokenHasWordChar = false;
            continue;
        }
        if (QChar::isSpace(cp)) {
            if (inToken && tokenHasWordChar)
                ++wordsOut;
            inToken = false;
            tokenHasWordChar = false;
        } else {
            inToken = true;
            if (QChar::isLetterOrNumber(cp))
                tokenHasWordChar = true;
        }
    }
    if (inToken && tokenHasWordChar)
        ++wordsOut;
}

void countRunsWordsAndCjk(QVector<ReaderRun> const& runs, int& wordsOut, int& cjkOut)
{
    for (ReaderRun const& r : runs) {
        if (r.text != QStringLiteral("\n"))
            countWordsAndCjk(r.text, wordsOut, cjkOut);
    }
}

QString formatStyledChunk(QString const& text, bool bold, bool italic, bool code, int linkIdx, QString const& validCodeHex)
{
    if (text == QStringLiteral("\n"))
        return QStringLiteral("<br>");
    QString chunk = ReaderExtractor::escapeStyled(text);
    if (chunk.isEmpty())
        return {};
    if (code && !validCodeHex.isEmpty())
        chunk = QStringLiteral("<font color=\"%1\">%2</font>").arg(validCodeHex, chunk);
    if (italic)
        chunk = QStringLiteral("<i>%1</i>").arg(chunk);
    if (bold)
        chunk = QStringLiteral("<b>%1</b>").arg(chunk);
    if (linkIdx >= 0)
        chunk = QStringLiteral("<a href=\"%1\">%2</a>").arg(linkIdx).arg(chunk);
    return chunk;
}

}

bool ReaderExtractor::isEligibleUrl(QString const& url)
{
    return EmbeddedMetadata::isHttpPageUrl(url);
}

QString ReaderExtractor::buildExtractScript(QString const& expectedOrigin)
{
    QString const originJson = QString::fromUtf8(
        QJsonDocument(QJsonArray { expectedOrigin }).toJson(QJsonDocument::Compact));
    // Extract the single quoted JSON string element from the 1-element array, e.g. `"https://example.com"`.
    QString originLiteral = QStringLiteral("\"\"");
    if (originJson.size() >= 2 && originJson.startsWith(QLatin1Char('[')) && originJson.endsWith(QLatin1Char(']')))
        originLiteral = originJson.mid(1, originJson.size() - 2);

    QString const embeddedExpr = EmbeddedMetadata::buildExtractExpression(/*includeCaptionTracks=*/false);

    QString script = QString::fromUtf8(
        kReaderExtractScriptTemplate.data(),
        static_cast<qsizetype>(kReaderExtractScriptTemplate.size()));
    script.replace(QStringLiteral("%EXPECTED_ORIGIN%"), originLiteral);
    script.replace(QStringLiteral("%EMB%"), embeddedExpr);
    return script;
}

QString ReaderExtractor::escapeStyled(QString const& s)
{
    QString out;
    out.reserve(s.size() + 16);
    for (QChar const ch : s) {
        switch (ch.unicode()) {
        case '&':
            out.append(QStringLiteral("&amp;"));
            break;
        case '<':
            out.append(QStringLiteral("&lt;"));
            break;
        case '>':
            out.append(QStringLiteral("&gt;"));
            break;
        case '"':
            out.append(QStringLiteral("&quot;"));
            break;
        case '\'':
            out.append(QStringLiteral("&#39;"));
            break;
        case '\n':
            out.append(QStringLiteral("<br>"));
            break;
        default:
            out.append(ch);
            break;
        }
    }
    return out;
}

QString ReaderExtractor::styledMarkup(QVector<ReaderRun> const& runs, QString const& codeHex)
{
    QString const validHex = isValidHexColor6(codeHex) ? codeHex : QString();
    QStringList links;
    QString out;
    for (ReaderRun const& r : runs) {
        int linkIdx = -1;
        if (!r.href.isEmpty()) {
            linkIdx = static_cast<int>(links.indexOf(r.href));
            if (linkIdx < 0) {
                linkIdx = static_cast<int>(links.size());
                links.append(r.href);
            }
        }
        out.append(formatStyledChunk(r.text, r.bold, r.italic, r.code, linkIdx, validHex));
    }
    return out;
}

QString ReaderExtractor::styledMarkupFromRunMaps(QVariantList const& runs, QString const& codeHex)
{
    QString const validHex = isValidHexColor6(codeHex) ? codeHex : QString();
    QString out;
    for (QVariant const& v : runs) {
        QVariantMap const m = v.toMap();
        QString const text = m.value(QStringLiteral("x")).toString();
        if (text.isEmpty())
            continue;
        bool const bold = m.value(QStringLiteral("b")).toBool();
        bool const italic = m.value(QStringLiteral("i")).toBool();
        bool const code = m.value(QStringLiteral("c")).toBool();
        int const linkIdx = m.value(QStringLiteral("li"), -1).toInt();
        out.append(formatStyledChunk(text, bold, italic, code, linkIdx >= 0 ? linkIdx : -1, validHex));
    }
    return out;
}

int ReaderExtractor::readingMinutes(int words, int cjkChars)
{
    int const safeWords = std::max(0, words);
    int const safeCjk = std::max(0, cjkChars);
    double const raw = static_cast<double>(safeWords) / 230.0 + static_cast<double>(safeCjk) / 500.0;
    return std::max(1, static_cast<int>(std::lround(raw)));
}

ReaderResult ReaderExtractor::parse(QString const& rawJson, QString const& pageUrl)
{
    ReaderResult res;
    if (rawJson.isEmpty()) {
        res.reason = QStringLiteral("error");
        return res;
    }

    QByteArray const utf8 = rawJson.toUtf8();
    if (utf8.size() > kMaxRawBytes) {
        res.reason = QStringLiteral("too-large");
        return res;
    }

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(utf8, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        res.reason = QStringLiteral("error");
        return res;
    }

    QJsonObject const root = doc.object();
    QJsonValue const verVal = root.value(QStringLiteral("v"));
    if (!verVal.isDouble() || verVal.toDouble() != 1.0) {
        res.reason = QStringLiteral("error");
        return res;
    }

    if (!root.value(QStringLiteral("ok")).toBool(false)) {
        QString const rawReason = root.value(QStringLiteral("reason")).toString();
        if (rawReason == QStringLiteral("not-web")
            || rawReason == QStringLiteral("not-article")
            || rawReason == QStringLiteral("timeout")
            || rawReason == QStringLiteral("error")) {
            res.reason = rawReason;
        } else {
            res.reason = QStringLiteral("error");
        }
        return res;
    }

    QJsonObject embedded;
    if (root.value(QStringLiteral("embedded")).isObject()) {
        embedded = EmbeddedMetadata::sanitize(
            root.value(QStringLiteral("embedded")).toObject(),
            pageUrl,
            EmbeddedMetadata::kMaxEmbeddedBytes,
            /*allowCaptionTracks=*/false);
    }
    QJsonObject const og = embedded.value(QStringLiteral("open_graph")).toObject();
    QJsonObject const meta = embedded.value(QStringLiteral("meta")).toObject();
    QJsonArray const ld = embedded.value(QStringLiteral("json_ld")).toArray();

    ReaderArticle art;
    art.sourceUrl = pageUrl;
    art.host = display_host_for_url(pageUrl);

    QString title = sanitizeText(root.value(QStringLiteral("title")).toString(), false, kMaxTitleChars, true);
    if (title.isEmpty())
        title = sanitizeText(og.value(QStringLiteral("og:title")).toString(), false, kMaxTitleChars, true);
    if (title.isEmpty())
        title = sanitizeText(meta.value(QStringLiteral("twitter:title")).toString(), false, kMaxTitleChars, true);
    bool const hasRealTitle = !title.isEmpty();
    art.title = hasRealTitle ? title : QStringLiteral("Untitled");

    QString byline = sanitizeText(root.value(QStringLiteral("byline")).toString(), false, kMaxBylineChars, true);
    if (byline.isEmpty())
        byline = sanitizeText(meta.value(QStringLiteral("author")).toString(), false, kMaxBylineChars, true);
    if (byline.isEmpty())
        byline = sanitizeText(extractJsonLdField(ld, QStringLiteral("author"), true), false, kMaxBylineChars, true);
    art.byline = byline;

    QString siteName = sanitizeText(root.value(QStringLiteral("site")).toString(), false, kMaxSiteChars, true);
    if (siteName.isEmpty())
        siteName = sanitizeText(og.value(QStringLiteral("og:site_name")).toString(), false, kMaxSiteChars, true);
    if (siteName.isEmpty())
        siteName = art.host;
    art.siteName = siteName;

    QString published = formatPublishedDate(root.value(QStringLiteral("published")).toString());
    if (published.isEmpty())
        published = formatPublishedDate(extractJsonLdField(ld, QStringLiteral("datePublished"), false));
    art.published = published;

    QString const rawLang = sanitizeText(root.value(QStringLiteral("lang")).toString(), false, 35, true);
    if (isValidLangTag(rawLang))
        art.lang = rawLang;

    QString const dir = sanitizeText(root.value(QStringLiteral("dir")).toString(), false, 16, true).toLower();
    art.rtl = (dir == QStringLiteral("rtl"));

    if (root.value(QStringLiteral("stats")).isObject()) {
        QJsonObject const stats = root.value(QStringLiteral("stats")).toObject();
        art.hiddenFiltered = std::clamp(parseIntField(stats.value(QStringLiteral("hidden")), 0), 0, 1000000);
        if (stats.value(QStringLiteral("truncated")).toBool(false))
            art.truncated = true;
    }

    QJsonValue const blocksVal = root.value(QStringLiteral("blocks"));
    if (!blocksVal.isArray()) {
        res.reason = QStringLiteral("not-article");
        return res;
    }

    QJsonArray const rawBlocks = blocksVal.toArray();
    art.blocks.reserve(std::min<qsizetype>(rawBlocks.size(), kMaxBlocks));

    int totalChars = 0;
    int tableRowsContiguous = 0;
    for (qsizetype i = 0; i < rawBlocks.size(); ++i) {
        if (art.blocks.size() >= kMaxBlocks || totalChars >= kMaxTotalChars) {
            art.truncated = true;
            break;
        }
        QJsonValue const bv = rawBlocks.at(i);
        if (!bv.isObject())
            continue;
        QJsonObject const bObj = bv.toObject();
        QString const t = bObj.value(QStringLiteral("t")).toString();

        if (t != QStringLiteral("tr"))
            tableRowsContiguous = 0;

        int const remainingTotal = kMaxTotalChars - totalChars;
        if (t == QStringLiteral("h")) {
            int chars = 0;
            QVector<ReaderRun> runs = parseRunsArray(
                bObj.value(QStringLiteral("r")),
                pageUrl,
                std::min(kMaxBlockChars, remainingTotal),
                chars);
            if (runs.isEmpty() || chars <= 0)
                continue;
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::Heading;
            blk.level = std::clamp(parseIntField(bObj.value(QStringLiteral("l")), 2), 2, 4);
            blk.runs = std::move(runs);
            totalChars += chars;
            art.blocks.append(std::move(blk));
        } else if (t == QStringLiteral("p")) {
            int chars = 0;
            QVector<ReaderRun> runs = parseRunsArray(
                bObj.value(QStringLiteral("r")),
                pageUrl,
                std::min(kMaxBlockChars, remainingTotal),
                chars);
            if (runs.isEmpty() || chars <= 0)
                continue;
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::Paragraph;
            blk.runs = std::move(runs);
            totalChars += chars;
            art.blocks.append(std::move(blk));
        } else if (t == QStringLiteral("q")) {
            int chars = 0;
            QVector<ReaderRun> runs = parseRunsArray(
                bObj.value(QStringLiteral("r")),
                pageUrl,
                std::min(kMaxBlockChars, remainingTotal),
                chars);
            if (runs.isEmpty() || chars <= 0)
                continue;
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::Quote;
            blk.runs = std::move(runs);
            totalChars += chars;
            art.blocks.append(std::move(blk));
        } else if (t == QStringLiteral("li")) {
            int chars = 0;
            QVector<ReaderRun> runs = parseRunsArray(
                bObj.value(QStringLiteral("r")),
                pageUrl,
                std::min(kMaxBlockChars, remainingTotal),
                chars);
            if (runs.isEmpty() || chars <= 0)
                continue;
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::ListItem;
            blk.ordered = parseFlag(bObj.value(QStringLiteral("o")));
            blk.depth = std::clamp(parseIntField(bObj.value(QStringLiteral("d")), 0), 0, kMaxListDepth);
            blk.number = std::clamp(parseIntField(bObj.value(QStringLiteral("n")), 1), 1, 100000);
            blk.runs = std::move(runs);
            totalChars += chars;
            art.blocks.append(std::move(blk));
        } else if (t == QStringLiteral("pre")) {
            int const cap = std::min(kMaxCodeChars, remainingTotal);
            QString const code = sanitizeText(bObj.value(QStringLiteral("s")).toString(), true, cap, false);
            if (code.trimmed().isEmpty())
                continue;
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::Code;
            blk.code = code;
            blk.codeLang = sanitizeCodeLang(bObj.value(QStringLiteral("lang")).toString());
            totalChars += static_cast<int>(blk.code.size());
            art.blocks.append(std::move(blk));
        } else if (t == QStringLiteral("hr")) {
            if (!art.blocks.isEmpty() && art.blocks.last().kind == ReaderBlock::Kind::Rule)
                continue;
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::Rule;
            art.blocks.append(std::move(blk));
        } else if (t == QStringLiteral("fig")) {
            QString const src = sanitizeUrlField(bObj.value(QStringLiteral("src")).toString(), pageUrl);
            QString const alt = sanitizeText(bObj.value(QStringLiteral("alt")).toString(), false, 1000, true);
            QString const cap = sanitizeText(bObj.value(QStringLiteral("cap")).toString(), false, 1000, true);
            if (src.isEmpty() && alt.isEmpty() && cap.isEmpty())
                continue;
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::Figure;
            blk.src = src;
            blk.alt = alt;
            blk.caption = cap;
            totalChars += static_cast<int>(alt.size() + cap.size());
            art.blocks.append(std::move(blk));
        } else if (t == QStringLiteral("tr")) {
            if (tableRowsContiguous >= kMaxTableRows)
                continue;
            QJsonValue const cellsVal = bObj.value(QStringLiteral("c"));
            if (!cellsVal.isArray())
                continue;
            QJsonArray const rawCells = cellsVal.toArray();
            ReaderBlock blk;
            blk.kind = ReaderBlock::Kind::TableRow;
            blk.header = parseFlag(bObj.value(QStringLiteral("hd")));
            int rowChars = 0;
            for (qsizetype c = 0; c < rawCells.size() && c < kMaxTableCells; ++c) {
                int cellChars = 0;
                int const cellCap = std::min(kMaxBlockChars, std::max(0, remainingTotal - rowChars));
                QVector<ReaderRun> cellRuns = parseRunsArray(rawCells.at(c), pageUrl, cellCap, cellChars);
                rowChars += cellChars;
                blk.cells.append(std::move(cellRuns));
            }
            if (blk.cells.isEmpty() || rowChars <= 0)
                continue;
            ++tableRowsContiguous;
            totalChars += rowChars;
            art.blocks.append(std::move(blk));
        }
    }

    // Drop leading and trailing horizontal rules.
    while (!art.blocks.isEmpty() && art.blocks.first().kind == ReaderBlock::Kind::Rule)
        art.blocks.removeFirst();
    while (!art.blocks.isEmpty() && art.blocks.last().kind == ReaderBlock::Kind::Rule)
        art.blocks.removeLast();

    int articleChars = 0;
    int paragraphs = 0;
    int words = 0;
    int cjk = 0;

    for (ReaderBlock const& blk : art.blocks) {
        switch (blk.kind) {
        case ReaderBlock::Kind::Heading:
            countRunsWordsAndCjk(blk.runs, words, cjk);
            break;
        case ReaderBlock::Kind::Paragraph:
            ++paragraphs;
            for (ReaderRun const& r : blk.runs) {
                if (r.text != QStringLiteral("\n"))
                    articleChars += static_cast<int>(r.text.size());
            }
            countRunsWordsAndCjk(blk.runs, words, cjk);
            break;
        case ReaderBlock::Kind::Quote:
        case ReaderBlock::Kind::ListItem:
            for (ReaderRun const& r : blk.runs) {
                if (r.text != QStringLiteral("\n"))
                    articleChars += static_cast<int>(r.text.size());
            }
            countRunsWordsAndCjk(blk.runs, words, cjk);
            break;
        case ReaderBlock::Kind::Figure:
            countWordsAndCjk(blk.caption, words, cjk);
            break;
        case ReaderBlock::Kind::TableRow:
            for (auto const& cell : blk.cells)
                countRunsWordsAndCjk(cell, words, cjk);
            break;
        case ReaderBlock::Kind::Code:
        case ReaderBlock::Kind::Rule:
            break;
        }
    }

    bool const eligible = (articleChars >= kMinArticleChars && paragraphs >= kMinParagraphs)
        || (hasRealTitle && articleChars >= kMinCharsWithTitle);
    if (!eligible) {
        res.reason = QStringLiteral("not-article");
        return res;
    }

    art.textChars = articleChars;
    art.wordCount = words;
    art.readingMinutes = readingMinutes(words, cjk);

    res.ok = true;
    res.article = std::move(art);
    return res;
}

}
