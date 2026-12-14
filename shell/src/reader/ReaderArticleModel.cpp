#include "reader/ReaderArticleModel.h"

namespace Ravel {

namespace {

QString kindToString(ReaderBlock::Kind kind)
{
    switch (kind) {
    case ReaderBlock::Kind::Heading:
        return QStringLiteral("h");
    case ReaderBlock::Kind::Paragraph:
        return QStringLiteral("p");
    case ReaderBlock::Kind::Quote:
        return QStringLiteral("q");
    case ReaderBlock::Kind::ListItem:
        return QStringLiteral("li");
    case ReaderBlock::Kind::Code:
        return QStringLiteral("pre");
    case ReaderBlock::Kind::Rule:
        return QStringLiteral("hr");
    case ReaderBlock::Kind::Figure:
        return QStringLiteral("fig");
    case ReaderBlock::Kind::TableRow:
        return QStringLiteral("tr");
    }
    return QStringLiteral("p");
}

QVariantList buildRunMaps(QVector<ReaderRun> const& runs, QStringList& links, QString& plainOut)
{
    QVariantList out;
    out.reserve(runs.size());
    for (ReaderRun const& r : runs) {
        int linkIdx = -1;
        if (!r.href.isEmpty()) {
            linkIdx = static_cast<int>(links.indexOf(r.href));
            if (linkIdx < 0) {
                linkIdx = static_cast<int>(links.size());
                links.append(r.href);
            }
        }
        QVariantMap map;
        map.insert(QStringLiteral("x"), r.text);
        map.insert(QStringLiteral("b"), r.bold);
        map.insert(QStringLiteral("i"), r.italic);
        map.insert(QStringLiteral("c"), r.code);
        map.insert(QStringLiteral("li"), linkIdx);
        out.append(std::move(map));
        plainOut.append(r.text);
    }
    return out;
}

}

ReaderArticleModel::ReaderArticleModel(ReaderArticle article, QObject* parent)
    : QAbstractListModel(parent)
    , m_article(std::move(article))
{
    m_meta.insert(QStringLiteral("title"), m_article.title);
    m_meta.insert(QStringLiteral("byline"), m_article.byline);
    m_meta.insert(QStringLiteral("siteName"), m_article.siteName);
    m_meta.insert(QStringLiteral("published"), m_article.published);
    m_meta.insert(QStringLiteral("minutes"), m_article.readingMinutes);
    m_meta.insert(QStringLiteral("words"), m_article.wordCount);
    m_meta.insert(QStringLiteral("lang"), m_article.lang);
    m_meta.insert(QStringLiteral("rtl"), m_article.rtl);
    m_meta.insert(QStringLiteral("host"), m_article.host);
    m_meta.insert(QStringLiteral("sourceUrl"), m_article.sourceUrl);
    m_meta.insert(QStringLiteral("truncated"), m_article.truncated);
    m_meta.insert(QStringLiteral("hiddenFiltered"), m_article.hiddenFiltered);
    m_meta.insert(QStringLiteral("textChars"), m_article.textChars);

    m_rows.reserve(m_article.blocks.size());
    for (ReaderBlock const& blk : m_article.blocks) {
        CachedRow row;
        row.kind = kindToString(blk.kind);
        if (blk.kind == ReaderBlock::Kind::Code) {
            row.plain = blk.code;
        } else if (blk.kind == ReaderBlock::Kind::Figure) {
            row.plain = !blk.caption.isEmpty() ? blk.caption : blk.alt;
        } else if (blk.kind == ReaderBlock::Kind::TableRow) {
            row.cells.reserve(blk.cells.size());
            for (auto const& cell : blk.cells) {
                QString cellPlain;
                row.cells.append(QVariant::fromValue(buildRunMaps(cell, row.links, cellPlain)));
                if (!cellPlain.isEmpty()) {
                    if (!row.plain.isEmpty())
                        row.plain.append(QStringLiteral(" | "));
                    row.plain.append(cellPlain);
                }
            }
        } else if (!blk.runs.isEmpty()) {
            row.runs = buildRunMaps(blk.runs, row.links, row.plain);
        }
        m_rows.append(std::move(row));
    }
}

int ReaderArticleModel::rowCount(QModelIndex const& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(m_rows.size());
}

QVariant ReaderArticleModel::data(QModelIndex const& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};

    ReaderBlock const& blk = m_article.blocks.at(index.row());
    CachedRow const& row = m_rows.at(index.row());
    switch (role) {
    case KindRole:
        return row.kind;
    case LevelRole:
        return blk.level;
    case OrderedRole:
        return blk.ordered;
    case DepthRole:
        return blk.depth;
    case NumberRole:
        return blk.number;
    case HeaderRole:
        return blk.header;
    case RunsRole:
        return row.runs;
    case LinksRole:
        return row.links;
    case CellsRole:
        return row.cells;
    case PlainRole:
        return row.plain;
    case CodeLangRole:
        return blk.codeLang;
    case SrcRole:
        return blk.src;
    case AltRole:
        return blk.alt;
    case CaptionRole:
        return blk.caption;
    default:
        return {};
    }
}

QHash<int, QByteArray> ReaderArticleModel::roleNames() const
{
    return {
        { KindRole, QByteArrayLiteral("kind") },
        { LevelRole, QByteArrayLiteral("level") },
        { OrderedRole, QByteArrayLiteral("ordered") },
        { DepthRole, QByteArrayLiteral("depth") },
        { NumberRole, QByteArrayLiteral("number") },
        { HeaderRole, QByteArrayLiteral("header") },
        { RunsRole, QByteArrayLiteral("runs") },
        { LinksRole, QByteArrayLiteral("links") },
        { CellsRole, QByteArrayLiteral("cells") },
        { PlainRole, QByteArrayLiteral("plain") },
        { CodeLangRole, QByteArrayLiteral("codeLang") },
        { SrcRole, QByteArrayLiteral("src") },
        { AltRole, QByteArrayLiteral("alt") },
        { CaptionRole, QByteArrayLiteral("caption") },
    };
}

}
