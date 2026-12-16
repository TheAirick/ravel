#pragma once

#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>

namespace Ravel {

struct ConfigTomlValue {
    enum class Kind {
        Remove,
        Literal,
        StringArray,
    };

    Kind kind { Kind::Remove };
    QString literal;
    QStringList arrayValues;

    static ConfigTomlValue remove()
    {
        return ConfigTomlValue { Kind::Remove, {}, {} };
    }

    static ConfigTomlValue fromLiteral(QString lit)
    {
        return ConfigTomlValue { Kind::Literal, std::move(lit), {} };
    }

    static ConfigTomlValue fromStringArray(QStringList values)
    {
        return ConfigTomlValue { Kind::StringArray, {}, std::move(values) };
    }

    bool operator==(ConfigTomlValue const& other) const = default;
};

using ConfigEditKey = QPair<QString, QString>;
using ConfigEditMap = QMap<ConfigEditKey, ConfigTomlValue>;

// Surgical, comment- and order-preserving TOML editor for Ravel's config.toml.
// Pure string transform: never touches comments, blank lines, formatting of
// unedited keys, or [[...]] tables. Keys are found with the real TOML parser, so
// quoted keys, dotted keys and inline tables are edited in place (RAV-57).
// `original` must be valid TOML; if it isn't, `*ok` is set to false and the
// original comes back unchanged.
class ConfigTomlEditor {
public:
    static QString defaultFileHeader();
    static QString apply(QString const& original, ConfigEditMap const& edits, bool* ok = nullptr);
    static int canonicalSectionRank(QString const& section);
};

}
