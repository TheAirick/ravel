#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QString>

// Shared by the RavelConfig*.cpp files only.
namespace Ravel::RavelConfigInternal {

constexpr qint64 kMaxConfigFileBytes = 1024 * 1024;
constexpr qint64 kMaxThemeFileBytes = 256 * 1024;

bool allowedThemePath(QString const& path);

inline bool is_valid_hex_rgb(QString const& value)
{
    if (value.size() != 7 || value.at(0) != QLatin1Char('#'))
        return false;
    for (qsizetype i = 1; i < 7; ++i) {
        char const c = value.at(i).toLatin1();
        bool const hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex)
            return false;
    }
    return true;
}

inline QString expand_include_path(QString const& includeRaw, QString const& baseDir)
{
    QString expanded = includeRaw.trimmed();
    if (expanded.startsWith(QStringLiteral("~/")))
        expanded = QDir::homePath() + expanded.mid(1);
    QFileInfo const info(expanded);
    if (info.isRelative() && !baseDir.isEmpty())
        return QDir(baseDir).filePath(expanded);
    return expanded;
}

inline QByteArray sha256_bytes(QByteArray const& data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

}
