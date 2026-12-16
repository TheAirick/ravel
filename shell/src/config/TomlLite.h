#pragma once

#include <QString>
#include <QStringList>

namespace Ravel::TomlLite {

// Returns the index of the first `#` comment marker outside single/double quotes, or -1 if none.
inline qsizetype findTomlCommentStart(QString const& line)
{
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (qsizetype i = 0; i < line.size(); ++i) {
        QChar const ch = line.at(i);
        if (escaped) {
            escaped = false;
            continue;
        }
        if (inDouble && ch == QLatin1Char('\\')) {
            escaped = true;
            continue;
        }
        if (!inSingle && ch == QLatin1Char('"')) {
            inDouble = !inDouble;
            continue;
        }
        if (!inDouble && ch == QLatin1Char('\'')) {
            inSingle = !inSingle;
            continue;
        }
        if (!inDouble && !inSingle && ch == QLatin1Char('#'))
            return i;
    }
    return -1;
}

// Strips a TOML `# ...` comment outside single/double quotes.
inline QString stripTomlComment(QString const& line)
{
    qsizetype const idx = findTomlCommentStart(line);
    return idx >= 0 ? line.left(idx) : line;
}

inline bool isBalancedTomlArray(QString const& raw)
{
    int depth = 0;
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (qsizetype i = 0; i < raw.size(); ++i) {
        QChar const ch = raw.at(i);
        if (escaped) {
            escaped = false;
            continue;
        }
        if (inDouble && ch == QLatin1Char('\\')) {
            escaped = true;
            continue;
        }
        if (!inSingle && ch == QLatin1Char('"')) {
            inDouble = !inDouble;
            continue;
        }
        if (!inDouble && ch == QLatin1Char('\'')) {
            inSingle = !inSingle;
            continue;
        }
        if (!inDouble && !inSingle) {
            if (ch == QLatin1Char('['))
                ++depth;
            else if (ch == QLatin1Char(']'))
                --depth;
        }
    }
    return depth <= 0 && !inDouble && !inSingle;
}

inline bool hasAsciiControlChars(QString const& value)
{
    for (QChar const ch : value) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
    }
    return false;
}

inline QString formatTomlString(QString const& value)
{
    QString out;
    out.reserve(value.size() + 2);
    out.append(QLatin1Char('"'));
    for (QChar const ch : value) {
        switch (ch.unicode()) {
        case '\\':
            out.append(QStringLiteral("\\\\"));
            break;
        case '"':
            out.append(QStringLiteral("\\\""));
            break;
        case '\n':
            out.append(QStringLiteral("\\n"));
            break;
        case '\r':
            out.append(QStringLiteral("\\r"));
            break;
        case '\t':
            out.append(QStringLiteral("\\t"));
            break;
        default:
            // Any other control character is invalid raw in a TOML string (RAV-57: the shell now
            // reads config.toml with a real parser, which refuses them).
            if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
                out.append(QStringLiteral("\\u%1").arg(static_cast<uint>(ch.unicode()), 4, 16, QLatin1Char('0')));
            else
                out.append(ch);
            break;
        }
    }
    out.append(QLatin1Char('"'));
    return out;
}

inline QString formatTomlSingleLineArray(QStringList const& values)
{
    if (values.isEmpty())
        return QStringLiteral("[]");
    QStringList formatted;
    formatted.reserve(values.size());
    for (QString const& v : values)
        formatted.append(formatTomlString(v));
    return QStringLiteral("[") + formatted.join(QStringLiteral(", ")) + QStringLiteral("]");
}

inline QStringList formatTomlMultiLineArrayLines(
    QString const& prefix,
    QString const& baseIndent,
    QStringList const& values)
{
    QStringList lines;
    lines.reserve(values.size() + 2);
    lines.append(prefix + QStringLiteral("["));
    QString const itemIndent = baseIndent + QStringLiteral("    ");
    for (QString const& v : values)
        lines.append(itemIndent + formatTomlString(v) + QStringLiteral(","));
    lines.append(baseIndent + QStringLiteral("]"));
    return lines;
}

}
