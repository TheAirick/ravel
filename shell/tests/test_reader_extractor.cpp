#include "reader/ReaderArticleModel.h"
#include "reader/ReaderExtractor.h"
#include "reader/ReaderText.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <iostream>
#include <random>

using Ravel::ReaderArticleModel;
using Ravel::ReaderBlock;
using Ravel::ReaderExtractor;
using Ravel::ReaderResult;
using Ravel::ReaderRun;

namespace {

int g_failures = 0;

void check(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

QString stripAllowedStyledTags(QString s)
{
    static QRegularExpression const kAllowed(
        QStringLiteral("</?(?:b|i)>|<a href=\"[0-9]+\">|</a>|<font color=\"#[0-9A-Fa-f]{6}\">|</font>|<br>"));
    return s.remove(kAllowed);
}

QJsonObject makePara(QString const& text)
{
    return QJsonObject {
        { QStringLiteral("t"), QStringLiteral("p") },
        { QStringLiteral("r"), QJsonArray { QJsonObject { { QStringLiteral("x"), text } } } },
    };
}

QString toCompactJson(QJsonObject const& obj)
{
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString longSentence(int repeats = 8)
{
    QString s;
    for (int i = 0; i < repeats; ++i)
        s += QStringLiteral("The quick brown fox jumps over the lazy dog in this clear prose sentence. ");
    return s.trimmed();
}

// 1. Valid minimal payload produces right blocks, kinds, level clamp, list depth clamp and numbering.
void testValidMinimalPayloadAndClamping()
{
    QJsonArray blocks;
    blocks.append(QJsonObject { { QStringLiteral("t"), QStringLiteral("hr") } }); // leading hr dropped
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("h") },
        { QStringLiteral("l"), 1 }, // clamped to 2
        { QStringLiteral("r"), QJsonArray { QJsonObject { { QStringLiteral("x"), QStringLiteral("Intro") } } } },
    });
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("h") },
        { QStringLiteral("l"), 9 }, // clamped to 4
        { QStringLiteral("r"), QJsonArray { QJsonObject { { QStringLiteral("x"), QStringLiteral("Deep") } } } },
    });
    blocks.append(makePara(longSentence(4)));
    blocks.append(makePara(longSentence(4)));
    blocks.append(makePara(longSentence(4)));
    blocks.append(QJsonObject { { QStringLiteral("t"), QStringLiteral("hr") } });
    blocks.append(QJsonObject { { QStringLiteral("t"), QStringLiteral("hr") } }); // consecutive hr collapsed
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("li") },
        { QStringLiteral("o"), 1 },
        { QStringLiteral("d"), 9 }, // clamped to 3
        { QStringLiteral("n"), 7 },
        { QStringLiteral("r"), QJsonArray { QJsonObject { { QStringLiteral("x"), QStringLiteral("Ordered item") } } } },
    });
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("pre") },
        { QStringLiteral("s"), QStringLiteral("line1\nline2") },
        { QStringLiteral("lang"), QStringLiteral("cpp") },
    });
    blocks.append(QJsonObject { { QStringLiteral("t"), QStringLiteral("hr") } }); // trailing hr dropped

    QJsonObject payload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("Sample Article") },
        { QStringLiteral("site"), QStringLiteral("Example News") },
        { QStringLiteral("blocks"), blocks },
    };

    ReaderResult const res = ReaderExtractor::parse(toCompactJson(payload), QStringLiteral("https://example.com/post"));
    check(res.ok, QStringLiteral("1. minimal payload parses ok"));
    check(res.article.title == QStringLiteral("Sample Article"), QStringLiteral("1. title preserved"));
    check(res.article.siteName == QStringLiteral("Example News"), QStringLiteral("1. siteName preserved"));
    check(res.article.host == QStringLiteral("example.com"), QStringLiteral("1. host derived from pageUrl"));
    check(res.article.blocks.size() == 8, QStringLiteral("1. expected 8 blocks (got %1)").arg(res.article.blocks.size()));
    check(res.article.blocks[0].kind == ReaderBlock::Kind::Heading && res.article.blocks[0].level == 2,
        QStringLiteral("1. heading level clamped low to 2"));
    check(res.article.blocks[1].kind == ReaderBlock::Kind::Heading && res.article.blocks[1].level == 4,
        QStringLiteral("1. heading level clamped high to 4"));
    check(res.article.blocks[5].kind == ReaderBlock::Kind::Rule, QStringLiteral("1. collapsed hr kept once"));
    check(res.article.blocks[6].kind == ReaderBlock::Kind::ListItem
            && res.article.blocks[6].ordered
            && res.article.blocks[6].depth == 3
            && res.article.blocks[6].number == 7,
        QStringLiteral("1. list item depth clamped to 3 and numbering preserved"));
    check(res.article.blocks[7].kind == ReaderBlock::Kind::Code
            && res.article.blocks[7].code == QStringLiteral("line1\nline2")
            && res.article.blocks[7].codeLang == QStringLiteral("cpp"),
        QStringLiteral("1. pre preserves newline and lang"));
}

// 2. Eligibility thresholds.
void testEligibility()
{
    QJsonObject shortDoc {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("Short") },
        { QStringLiteral("blocks"), QJsonArray { makePara(QStringLiteral("Hello world.")), makePara(QStringLiteral("Second short line.")) } },
    };
    ReaderResult const r1 = ReaderExtractor::parse(toCompactJson(shortDoc), QStringLiteral("https://example.com/short"));
    check(!r1.ok && r1.reason == QStringLiteral("not-article"), QStringLiteral("2. 2 short paragraphs rejected as not-article"));

    QString const p180(180, QLatin1Char('a'));
    QJsonObject threeParas {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("blocks"), QJsonArray { makePara(p180), makePara(p180), makePara(p180) } },
    };
    ReaderResult const r2 = ReaderExtractor::parse(toCompactJson(threeParas), QStringLiteral("https://example.com/three"));
    check(r2.ok, QStringLiteral("2. 3 paragraphs >= 500 chars accepted"));

    QJsonArray listBlocks;
    for (int i = 0; i < 10; ++i) {
        listBlocks.append(QJsonObject {
            { QStringLiteral("t"), QStringLiteral("li") },
            { QStringLiteral("r"), QJsonArray { QJsonObject { { QStringLiteral("x"), QString(160, QLatin1Char('b')) } } } },
        });
    }
    QJsonObject titledList {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("Checklist") },
        { QStringLiteral("blocks"), listBlocks },
    };
    ReaderResult const r3 = ReaderExtractor::parse(toCompactJson(titledList), QStringLiteral("https://example.com/list"));
    check(r3.ok, QStringLiteral("2. title + >= 1500 chars in list items accepted"));
}

// 3. URL allow-list.
void testUrlAllowList()
{
    QStringList const unsafeUrls = {
        QStringLiteral("javascript:alert(1)"),
        QStringLiteral("JaVaScRiPt:alert(1)"),
        QStringLiteral("\tjavascript:alert(1)"),
        QStringLiteral("data:text/html,<script>alert(1)</script>"),
        QStringLiteral("file:///etc/passwd"),
        QStringLiteral("ravel://settings"),
        QStringLiteral("blob:https://example.com/uuid"),
        QStringLiteral("about:blank"),
        QStringLiteral("vbscript:msgbox(1)"),
        QStringLiteral("https://user:pw@x.com/path"),
        QStringLiteral("http://x.com/") + QChar(0x0000) + QStringLiteral("evil"),
    };

    QJsonArray runs;
    for (QString const& u : unsafeUrls) {
        runs.append(QJsonObject {
            { QStringLiteral("x"), QStringLiteral("bad ") },
            { QStringLiteral("h"), u },
        });
    }
    runs.append(QJsonObject {
        { QStringLiteral("x"), QStringLiteral("good1 ") },
        { QStringLiteral("h"), QStringLiteral("https://ok.example/a?b=1#c") },
    });
    runs.append(QJsonObject {
        { QStringLiteral("x"), QStringLiteral("good2") },
        { QStringLiteral("h"), QStringLiteral("/path") },
    });

    QJsonArray blocks;
    blocks.append(QJsonObject { { QStringLiteral("t"), QStringLiteral("p") }, { QStringLiteral("r"), runs } });
    blocks.append(makePara(longSentence(4)));
    blocks.append(makePara(longSentence(4)));
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("fig") },
        { QStringLiteral("src"), QStringLiteral("javascript:alert(1)") },
        { QStringLiteral("alt"), QStringLiteral("Bad image") },
    });
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("fig") },
        { QStringLiteral("src"), QStringLiteral("/img/hero.png") },
        { QStringLiteral("alt"), QStringLiteral("Good image") },
    });

    QJsonObject payload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("URL Test") },
        { QStringLiteral("blocks"), blocks },
    };

    ReaderResult const res = ReaderExtractor::parse(toCompactJson(payload), QStringLiteral("https://base.example/dir/article"));
    check(res.ok, QStringLiteral("3. url allow-list payload ok"));
    auto const& pRuns = res.article.blocks[0].runs;
    int keptLinks = 0;
    bool sawOk = false;
    bool sawRel = false;
    for (ReaderRun const& r : pRuns) {
        if (!r.href.isEmpty()) {
            ++keptLinks;
            check(r.href.startsWith(QStringLiteral("http://")) || r.href.startsWith(QStringLiteral("https://")),
                QStringLiteral("3. kept link must be http(s): %1").arg(r.href));
            if (r.href == QStringLiteral("https://ok.example/a?b=1#c"))
                sawOk = true;
            if (r.href == QStringLiteral("https://base.example/path"))
                sawRel = true;
        }
    }
    check(keptLinks == 2, QStringLiteral("3. exactly 2 safe links kept (got %1)").arg(keptLinks));
    check(sawOk, QStringLiteral("3. https://ok.example/a?b=1#c kept"));
    check(sawRel, QStringLiteral("3. relative /path resolved against pageUrl"));
    check(res.article.blocks[3].src.isEmpty(), QStringLiteral("3. unsafe figure src dropped"));
    check(res.article.blocks[4].src == QStringLiteral("https://base.example/img/hero.png"),
        QStringLiteral("3. relative figure src resolved"));
}

// 4. Escaping and 10k property test.
void testEscapingAndProperty()
{
    QVector<ReaderRun> runs = {
        { QStringLiteral("<img src=x onerror=alert(1)>"), false, false, false, {} },
        { QStringLiteral("</b><a href=\"javascript:x\">"), true, false, false, {} },
        { QStringLiteral("&lt;script&gt;"), false, true, false, {} },
        { QStringLiteral("\"'<font color=red>"), false, false, true, QStringLiteral("https://example.com/a") },
    };
    QString const markup = ReaderExtractor::styledMarkup(runs, QStringLiteral("#B4236A"));
    check(markup.contains(QStringLiteral("&lt;img src=x onerror=alert(1)&gt;")),
        QStringLiteral("4. img tag escaped"));
    check(markup.contains(QStringLiteral("&amp;lt;script&amp;gt;")),
        QStringLiteral("4. entity text double-escaped"));
    check(!markup.contains(QStringLiteral("<img")), QStringLiteral("4. no raw <img in markup"));
    check(!markup.contains(QStringLiteral("https://example.com/a")),
        QStringLiteral("4. raw href never written into markup"));
    check(markup.contains(QStringLiteral("<a href=\"0\">")), QStringLiteral("4. index-only href=\"0\" emitted"));
    check(!stripAllowedStyledTags(markup).contains(QLatin1Char('<')),
        QStringLiteral("4. no stray '<' after removing allowed tags"));

    // Invalid codeHex must not inject raw attributes.
    QString const badHexMarkup = ReaderExtractor::styledMarkup(runs, QStringLiteral("\"><img src=x>"));
    check(!stripAllowedStyledTags(badHexMarkup).contains(QLatin1Char('<')),
        QStringLiteral("4. hostile codeHex rejected cleanly"));

    // 10,000 random strings property test.
    std::mt19937 rng(0x52415634);
    QString const alphabet = QStringLiteral("<>&\"'/=aAbBcC0123 \n");
    std::uniform_int_distribution<int> lenDist(1, 32);
    std::uniform_int_distribution<int> chDist(0, static_cast<int>(alphabet.size()) - 1);
    std::uniform_int_distribution<int> flagDist(0, 1);

    for (int iter = 0; iter < 10000; ++iter) {
        QString s;
        int const len = lenDist(rng);
        s.reserve(len);
        for (int j = 0; j < len; ++j)
            s.append(alphabet.at(chDist(rng)));
        QVector<ReaderRun> r = {
            { s, flagDist(rng) != 0, flagDist(rng) != 0, flagDist(rng) != 0,
                flagDist(rng) ? QStringLiteral("https://ok.example/") : QString() }
        };
        QString const m = ReaderExtractor::styledMarkup(r, QStringLiteral("#123456"));
        if (stripAllowedStyledTags(m).contains(QLatin1Char('<'))) {
            check(false, QStringLiteral("4. property test failed on iter %1").arg(iter));
            break;
        }
    }
}

// 5. Hrefs only as indices in ReaderArticleModel.
void testModelLinksRoleAndIndices()
{
    QJsonArray blocks;
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("p") },
        { QStringLiteral("r"), QJsonArray {
            QJsonObject { { QStringLiteral("x"), QStringLiteral("First ") }, { QStringLiteral("h"), QStringLiteral("https://one.example/") } },
            QJsonObject { { QStringLiteral("x"), QStringLiteral("Second") }, { QStringLiteral("h"), QStringLiteral("https://two.example/x") } },
        } },
    });
    blocks.append(makePara(longSentence(4)));
    blocks.append(makePara(longSentence(4)));
    QJsonObject payload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("Links Model") },
        { QStringLiteral("blocks"), blocks },
    };
    ReaderResult res = ReaderExtractor::parse(toCompactJson(payload), QStringLiteral("https://base.example/"));
    check(res.ok, QStringLiteral("5. model links payload ok"));

    ReaderArticleModel model(std::move(res.article));
    QModelIndex const idx0 = model.index(0, 0);
    QStringList const links = model.data(idx0, ReaderArticleModel::LinksRole).toStringList();
    QVariantList const runMaps = model.data(idx0, ReaderArticleModel::RunsRole).toList();
    check(links == QStringList({ QStringLiteral("https://one.example/"), QStringLiteral("https://two.example/x") }),
        QStringLiteral("5. links role holds sanitized URLs in order"));
    QString const markup = ReaderExtractor::styledMarkupFromRunMaps(runMaps, QStringLiteral("#B4236A"));
    check(markup.contains(QStringLiteral("<a href=\"0\">")) && markup.contains(QStringLiteral("<a href=\"1\">")),
        QStringLiteral("5. markup uses index-only hrefs"));
    check(!markup.contains(QStringLiteral("one.example")) && !markup.contains(QStringLiteral("two.example")),
        QStringLiteral("5. markup never embeds URLs"));
}

// 6. Text hygiene.
void testTextHygiene()
{
    QString const dirty = QStringLiteral("He") + QChar(0x202E) + QStringLiteral("ll")
        + QChar(0x200B) + QChar(0xFEFF)
        + QChar(0xDB40) + QChar(0xDC41) // U+E0041 tag char
        + QChar(0x0007) + QChar(0x0085)
        + QStringLiteral("o\nworld");

    QJsonArray blocks;
    blocks.append(makePara(dirty + QStringLiteral(" ") + longSentence(4)));
    blocks.append(makePara(longSentence(4)));
    blocks.append(makePara(longSentence(4)));
    blocks.append(QJsonObject {
        { QStringLiteral("t"), QStringLiteral("pre") },
        { QStringLiteral("s"), dirty },
    });
    QJsonObject payload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), dirty },
        { QStringLiteral("blocks"), blocks },
    };
    ReaderResult const res = ReaderExtractor::parse(toCompactJson(payload), QStringLiteral("https://example.com/"));
    check(res.ok, QStringLiteral("6. text hygiene payload ok"));
    check(res.article.title == QStringLiteral("Hello world"),
        QStringLiteral("6. title invisibles/bidi/tags/C0/C1/newline sanitized (got '%1')").arg(res.article.title));
    check(res.article.blocks[0].runs[0].text.startsWith(QStringLiteral("Hello world")),
        QStringLiteral("6. paragraph newline collapsed and invisibles stripped"));
    check(res.article.blocks[3].code == QStringLiteral("Hello\nworld"),
        QStringLiteral("6. pre keeps newline while stripping invisibles/C0/C1 (got '%1')").arg(res.article.blocks[3].code));
}

// 7. Caps.
void testCaps()
{
    // 5,000 blocks -> 3,000 kept and truncated.
    QJsonArray manyBlocks;
    for (int i = 0; i < 5000; ++i)
        manyBlocks.append(makePara(QStringLiteral("Short block number %1 with enough words to count.").arg(i)));
    QJsonObject manyPayload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QString(450, QLatin1Char('T')) },
        { QStringLiteral("blocks"), manyBlocks },
    };
    ReaderResult const rMany = ReaderExtractor::parse(toCompactJson(manyPayload), QStringLiteral("https://example.com/many"));
    check(rMany.ok, QStringLiteral("7. 5000 blocks payload ok"));
    check(rMany.article.blocks.size() == ReaderExtractor::kMaxBlocks,
        QStringLiteral("7. capped at 3000 blocks (got %1)").arg(rMany.article.blocks.size()));
    check(rMany.article.truncated, QStringLiteral("7. truncated flag set"));
    check(rMany.article.title.size() == ReaderExtractor::kMaxTitleChars,
        QStringLiteral("7. title capped at 300 chars (got %1)").arg(rMany.article.title.size()));

    // 30k para -> 20k, 50k code -> 40k.
    QJsonArray bigBlocks;
    bigBlocks.append(makePara(QString(30000, QLatin1Char('p'))));
    bigBlocks.append(makePara(longSentence(4)));
    bigBlocks.append(makePara(longSentence(4)));
    bigBlocks.append(QJsonObject { { QStringLiteral("t"), QStringLiteral("pre") }, { QStringLiteral("s"), QString(50000, QLatin1Char('c')) } });
    QJsonObject bigPayload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("Big") },
        { QStringLiteral("blocks"), bigBlocks },
    };
    ReaderResult const rBig = ReaderExtractor::parse(toCompactJson(bigPayload), QStringLiteral("https://example.com/big"));
    check(rBig.ok, QStringLiteral("7. big blocks payload ok"));
    check(rBig.article.blocks[0].runs[0].text.size() == ReaderExtractor::kMaxBlockChars,
        QStringLiteral("7. paragraph capped at 20k (got %1)").arg(rBig.article.blocks[0].runs[0].text.size()));
    check(rBig.article.blocks[3].code.size() == ReaderExtractor::kMaxCodeChars,
        QStringLiteral("7. code capped at 40k (got %1)").arg(rBig.article.blocks[3].code.size()));

    // 3 MB raw payload -> too-large.
    QString const hugeRaw(3 * 1024 * 1024, QLatin1Char('x'));
    ReaderResult const rHuge = ReaderExtractor::parse(hugeRaw, QStringLiteral("https://example.com/huge"));
    check(!rHuge.ok && rHuge.reason == QStringLiteral("too-large"),
        QStringLiteral("7. 3 MB raw payload rejected as too-large"));
}

// 8. Hostile shapes.
void testHostileShapes()
{
    check(!ReaderExtractor::parse(QStringLiteral("not json"), QStringLiteral("https://example.com/")).ok,
        QStringLiteral("8. invalid JSON rejected"));
    check(ReaderExtractor::parse(QStringLiteral("[1,2,3]"), QStringLiteral("https://example.com/")).reason == QStringLiteral("error"),
        QStringLiteral("8. non-object JSON returns error"));
    check(ReaderExtractor::parse(QStringLiteral("{\"v\":2,\"ok\":true}"), QStringLiteral("https://example.com/")).reason == QStringLiteral("error"),
        QStringLiteral("8. v:2 returns error"));
    check(ReaderExtractor::parse(QStringLiteral("{\"v\":1,\"ok\":false,\"reason\":\"custom-inject\"}"), QStringLiteral("https://example.com/")).reason == QStringLiteral("error"),
        QStringLiteral("8. unknown reason normalized to error"));
    check(ReaderExtractor::parse(QStringLiteral("{\"v\":1,\"ok\":false,\"reason\":\"timeout\"}"), QStringLiteral("https://example.com/")).reason == QStringLiteral("timeout"),
        QStringLiteral("8. allow-listed reason timeout preserved"));

    QString const hostileTypes = QStringLiteral(
        "{\"v\":1,\"ok\":true,\"blocks\":\"x\",\"title\":123,\"lang\":false}");
    ReaderResult const r1 = ReaderExtractor::parse(hostileTypes, QStringLiteral("https://example.com/"));
    check(!r1.ok, QStringLiteral("8. blocks:\"x\" handled safely"));

    QString const weirdBlocks = QStringLiteral(
        "{\"v\":1,\"ok\":true,\"blocks\":["
        "{\"t\":\"h\",\"l\":\"9\",\"r\":5},"
        "{\"t\":\"li\",\"d\":-4,\"n\":\"abc\",\"r\":[{\"x\":\"ok\"}]},"
        "{\"t\":\"unknown\",\"r\":[{\"x\":\"ignored\"}]}"
        "]}");
    ReaderResult const r2 = ReaderExtractor::parse(weirdBlocks, QStringLiteral("https://example.com/"));
    check(!r2.ok && r2.reason == QStringLiteral("not-article"), QStringLiteral("8. weird block field types survive cleanly"));

    // 1,000-deep nested array should fail cleanly (Qt's JSON parser rejects excessive depth) without crashing.
    QString nested = QStringLiteral("{\"v\":1,\"ok\":true,\"blocks\":");
    nested += QString(1000, QLatin1Char('['));
    nested += QString(1000, QLatin1Char(']'));
    nested += QLatin1Char('}');
    ReaderResult const r3 = ReaderExtractor::parse(nested, QStringLiteral("https://example.com/"));
    check(!r3.ok, QStringLiteral("8. 1000-deep nested array does not crash"));
}

// 9. Metadata: og fallbacks, invalid ISO date dropped, lang regex, rtl.
void testMetadata()
{
    QJsonObject embedded {
        { QStringLiteral("open_graph"), QJsonObject {
            { QStringLiteral("og:title"), QStringLiteral("OG Fallback Title") },
            { QStringLiteral("og:site_name"), QStringLiteral("OG Site") },
        } },
        { QStringLiteral("meta"), QJsonObject {
            { QStringLiteral("author"), QStringLiteral("Meta Author") },
        } },
        { QStringLiteral("json_ld"), QJsonArray {
            QJsonObject { { QStringLiteral("datePublished"), QStringLiteral("2026-12-14T10:30:00Z") } },
        } },
    };
    QJsonObject payload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("published"), QStringLiteral("yesterday afternoon") }, // invalid -> fallback to JSON-LD
        { QStringLiteral("lang"), QStringLiteral("ar-EG") },
        { QStringLiteral("dir"), QStringLiteral("rtl") },
        { QStringLiteral("embedded"), embedded },
        { QStringLiteral("blocks"), QJsonArray { makePara(longSentence(4)), makePara(longSentence(4)), makePara(longSentence(4)) } },
    };
    ReaderResult const res = ReaderExtractor::parse(toCompactJson(payload), QStringLiteral("https://news.example/ar"));
    check(res.ok, QStringLiteral("9. metadata payload ok"));
    check(res.article.title == QStringLiteral("OG Fallback Title"), QStringLiteral("9. og:title fallback"));
    check(res.article.siteName == QStringLiteral("OG Site"), QStringLiteral("9. og:site_name fallback"));
    check(res.article.byline == QStringLiteral("Meta Author"), QStringLiteral("9. meta author fallback"));
    check(!res.article.published.isEmpty(), QStringLiteral("9. ISO JSON-LD datePublished formatted"));
    check(res.article.lang == QStringLiteral("ar-EG"), QStringLiteral("9. valid lang kept"));
    check(res.article.rtl, QStringLiteral("9. rtl flag set"));

    // Invalid lang and invalid date dropped.
    QJsonObject badMeta {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("Meta Bad") },
        { QStringLiteral("published"), QStringLiteral("not-a-date") },
        { QStringLiteral("lang"), QStringLiteral("english<script>") },
        { QStringLiteral("blocks"), QJsonArray { makePara(longSentence(4)), makePara(longSentence(4)), makePara(longSentence(4)) } },
    };
    ReaderResult const res2 = ReaderExtractor::parse(toCompactJson(badMeta), QStringLiteral("https://news.example/en"));
    check(res2.ok, QStringLiteral("9. bad meta payload ok"));
    check(res2.article.published.isEmpty(), QStringLiteral("9. non-ISO date dropped"));
    check(res2.article.lang.isEmpty(), QStringLiteral("9. invalid lang dropped"));
}

// 10. Reading minutes.
void testReadingMinutes()
{
    check(ReaderExtractor::readingMinutes(230, 0) == 1, QStringLiteral("10. 230 words -> 1 min"));
    check(ReaderExtractor::readingMinutes(2300, 0) == 10, QStringLiteral("10. 2300 words -> 10 min"));
    check(ReaderExtractor::readingMinutes(0, 0) == 1, QStringLiteral("10. 0 words -> 1 min"));
    check(ReaderExtractor::readingMinutes(0, 1000) == 2, QStringLiteral("10. 1000 CJK chars -> 2 min"));
}

// 11. Performance: 3,000-paragraph synthetic payload (~600 KB) parses in < 50 ms.
void testPerformance()
{
    QString const paraText = QStringLiteral(
        "This is a realistic synthetic paragraph of approximately two hundred characters used to benchmark the C++ ReaderExtractor sanitizer on long-form feature articles with clean prose.");
    QJsonArray blocks;
    for (int i = 0; i < 3000; ++i)
        blocks.append(makePara(paraText));
    QJsonObject payload {
        { QStringLiteral("v"), 1 },
        { QStringLiteral("ok"), true },
        { QStringLiteral("title"), QStringLiteral("Long Feature Benchmark") },
        { QStringLiteral("blocks"), blocks },
    };
    QString const raw = toCompactJson(payload);

    QElapsedTimer timer;
    timer.start();
    ReaderResult const res = ReaderExtractor::parse(raw, QStringLiteral("https://bench.example/long"));
    qint64 const elapsedMs = timer.elapsed();
    check(res.ok, QStringLiteral("11. 3000-paragraph benchmark payload ok"));
    std::cout << "Benchmark 3000-paragraph parse: rawBytes=" << raw.toUtf8().size()
              << " blocks=" << res.article.blocks.size()
              << " elapsedMs=" << elapsedMs << "\n";
#ifdef NDEBUG
    check(elapsedMs < 50, QStringLiteral("11. Release parse took %1 ms (budget < 50 ms)").arg(elapsedMs));
#else
    if (elapsedMs >= 50)
        std::cerr << "WARN: Debug 3000-paragraph parse took " << elapsedMs << " ms (soft budget 50 ms)\n";
#endif
}

// 12. isEligibleUrl.
void testIsEligibleUrl()
{
    check(ReaderExtractor::isEligibleUrl(QStringLiteral("https://example.com/article")), QStringLiteral("12. https eligible"));
    check(ReaderExtractor::isEligibleUrl(QStringLiteral("http://127.0.0.1:8080/post")), QStringLiteral("12. http eligible"));
    check(!ReaderExtractor::isEligibleUrl(QStringLiteral("ravel://settings")), QStringLiteral("12. ravel:// rejected"));
    check(!ReaderExtractor::isEligibleUrl(QStringLiteral("file:///tmp/a.html")), QStringLiteral("12. file:// rejected"));
    check(!ReaderExtractor::isEligibleUrl(QStringLiteral("about:blank")), QStringLiteral("12. about: rejected"));
    check(!ReaderExtractor::isEligibleUrl(QStringLiteral("data:text/html,hi")), QStringLiteral("12. data: rejected"));
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-reader-tests"));

    testValidMinimalPayloadAndClamping();
    testEligibility();
    testUrlAllowList();
    testEscapingAndProperty();
    testModelLinksRoleAndIndices();
    auto const preview = Ravel::ReaderText().linkPreviewText(QStringLiteral("https://evil.test/%E2%80%AEcod.sh?x=%D8%9C"));
    check(preview.startsWith(QStringLiteral("evil.test/")) && !preview.contains(QChar(0x202e)) && !preview.contains(QChar(0x061c)),
        QStringLiteral("RAV-521 reader link previews keep encoded direction controls inert"));
    testTextHygiene();
    testCaps();
    testHostileShapes();
    testMetadata();
    testReadingMinutes();
    testPerformance();
    testIsEligibleUrl();

    if (g_failures > 0) {
        std::cerr << g_failures << " reader extractor test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-reader-tests passed!\n";
    return 0;
}
