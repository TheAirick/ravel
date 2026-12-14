#pragma once

#include <QString>
#include <QVariantList>
#include <QVector>

namespace Ravel {

struct ReaderRun {
    QString text;
    bool bold = false;
    bool italic = false;
    bool code = false;
    QString href;
};

struct ReaderBlock {
    enum class Kind : quint8 {
        Heading,
        Paragraph,
        Quote,
        ListItem,
        Code,
        Rule,
        Figure,
        TableRow,
    };

    Kind kind {};
    int level = 0; // Heading 2..4
    bool ordered = false;
    int depth = 0;
    int number = 0; // ListItem
    bool header = false; // TableRow
    QVector<ReaderRun> runs;
    QVector<QVector<ReaderRun>> cells;
    QString code;
    QString codeLang; // Code
    QString src;
    QString alt;
    QString caption; // Figure (src: validated http(s) or empty)
};

struct ReaderArticle {
    QString title;
    QString byline;
    QString siteName;
    QString published;
    QString lang;
    QString sourceUrl;
    QString host;
    bool rtl = false;
    bool truncated = false;
    int wordCount = 0;
    int readingMinutes = 0;
    int textChars = 0;
    int hiddenFiltered = 0;
    QVector<ReaderBlock> blocks;
};

struct ReaderResult {
    bool ok = false;
    QString reason;
    ReaderArticle article;
};

// Pure, stateless C++ sanitizer and StyledText builder for Native Reader Mode (RAV-45).
// Depends only on QtCore + EmbeddedMetadata + UrlDisplayParts. Treats every byte from JS as hostile.
class ReaderExtractor {
public:
    static constexpr int kMaxRawBytes = 2 * 1024 * 1024;
    static constexpr int kMaxBlocks = 3000;
    static constexpr int kMaxRunsPerBlock = 200;
    static constexpr int kMaxBlockChars = 20000;
    static constexpr int kMaxCodeChars = 40000;
    static constexpr int kMaxTotalChars = 400000;
    static constexpr int kMaxTitleChars = 300;
    static constexpr int kMaxBylineChars = 200;
    static constexpr int kMaxSiteChars = 120;
    static constexpr int kMaxDateChars = 64;
    static constexpr int kMaxListDepth = 3;
    static constexpr int kMaxTableRows = 60;
    static constexpr int kMaxTableCells = 8;
    static constexpr int kMinArticleChars = 500;
    static constexpr int kMinParagraphs = 3;
    static constexpr int kMinCharsWithTitle = 1500;

    static bool isEligibleUrl(QString const& url);
    static QString buildExtractScript(QString const& expectedOrigin);
    static ReaderResult parse(QString const& rawJson, QString const& pageUrl);
    static QString escapeStyled(QString const& s);
    static QString styledMarkup(QVector<ReaderRun> const& runs, QString const& codeHex);
    static QString styledMarkupFromRunMaps(QVariantList const& runs, QString const& codeHex);
    static int readingMinutes(int words, int cjkChars);
};

}
