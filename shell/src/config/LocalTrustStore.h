#pragma once

#include "config/SafeFileRead.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QVariantList>

namespace Ravel {

// All commits use the same pinned directory, including starter files which
// must never replace a file created by another program.
namespace SafeStateFile {
bool write(QString const& path, QByteArray const& bytes, bool exclusive = false);
bool remove(QString const& path);
}

class LocalTrustStore {
public:
    static QString path();
    static QByteArray digest(QByteArray const& bytes);
    static ReadFileResult read(QString const& path, qint64 limit, QString const& root);
    static bool approved(QString const& group, QString const& key, QString const& file, QByteArray const& hash);
    static bool approve(QString const& group, QString const& key, QString const& file, QByteArray const& hash);
    static bool check(QString const& group, QString const& key, QString const& file, QByteArray const& hash, QString const& explanation);
    static void retainConfigReviews(QStringList const& keys);
    static QVariantList pending();
    static bool accept(QString const& token);
    static bool load(QJsonObject& root);
    static bool setRules(QJsonArray const& rules);
};

}
