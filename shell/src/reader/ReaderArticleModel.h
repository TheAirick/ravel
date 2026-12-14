#pragma once

#include "reader/ReaderExtractor.h"

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

namespace Ravel {

class ReaderArticleModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Created by TabManager")

    Q_PROPERTY(QVariantMap meta READ meta CONSTANT)
    Q_PROPERTY(int blockCount READ rowCount CONSTANT)

public:
    enum Roles {
        KindRole = Qt::UserRole + 1,
        LevelRole,
        OrderedRole,
        DepthRole,
        NumberRole,
        HeaderRole,
        RunsRole,
        LinksRole,
        CellsRole,
        PlainRole,
        CodeLangRole,
        SrcRole,
        AltRole,
        CaptionRole,
    };

    explicit ReaderArticleModel(ReaderArticle article, QObject* parent = nullptr);
    ~ReaderArticleModel() override = default;

    int rowCount(QModelIndex const& parent = QModelIndex()) const override;
    QVariant data(QModelIndex const& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    QVariantMap meta() const { return m_meta; }
    ReaderArticle const& article() const { return m_article; }

private:
    struct CachedRow {
        QString kind;
        QVariantList runs;
        QStringList links;
        QVariantList cells;
        QString plain;
    };

    ReaderArticle m_article;
    QVariantMap m_meta;
    QVector<CachedRow> m_rows;
};

}
