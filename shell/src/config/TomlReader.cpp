#include "config/TomlReader.h"

// toml++ is used header-only (no shared library in the closure) and without exceptions, so it
// behaves the same in every translation unit that might include it. Only this file includes it.
#define TOML_HEADER_ONLY 1
#define TOML_EXCEPTIONS 0
#define TOML_ENABLE_UNRELEASED_FEATURES 0
#define TOML_ENABLE_FORMATTERS 0
#include <toml++/toml.hpp>

#include <QStringDecoder>

#include <algorithm>
#include <string_view>

namespace Ravel::Toml {

namespace {

QString from_std(std::string_view s)
{
    // Not QString::fromUtf8: Qt 6 drops a leading U+FEFF, which would turn the key "\uFEFFtrust"
    // or the value "\uFEFFsandboxed" into the real word. Rust keeps it, and so must we.
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless | QStringDecoder::Flag::ConvertInitialBom);
    return decoder.decode(QByteArrayView(s.data(), static_cast<qsizetype>(s.size())));
}

void set_position(Value& out, toml::node const& node)
{
    toml::source_region const& region = node.source();
    out.line = static_cast<int>(region.begin.line);
    out.column = static_cast<int>(region.begin.column);
    out.endLine = static_cast<int>(region.end.line);
    out.endColumn = static_cast<int>(region.end.column);
}

Value convert(toml::node const& node, bool& tooDeep, int depth = 0)
{
    constexpr int kMaxDepth = 64;
    if (depth > kMaxDepth || tooDeep) {
        tooDeep = true;
        return {};
    }
    Value out;
    set_position(out, node);
    switch (node.type()) {
    case toml::node_type::string:
        out.type = Value::Type::String;
        out.string = from_std(node.as_string()->get());
        break;
    case toml::node_type::integer:
        out.type = Value::Type::Integer;
        out.integer = node.as_integer()->get();
        break;
    case toml::node_type::floating_point:
        out.type = Value::Type::Float;
        out.floating = node.as_floating_point()->get();
        break;
    case toml::node_type::boolean:
        out.type = Value::Type::Boolean;
        out.boolean = node.as_boolean()->get();
        break;
    case toml::node_type::date:
    case toml::node_type::time:
    case toml::node_type::date_time:
        out.type = Value::Type::DateTime;
        break;
    case toml::node_type::array: {
        out.type = Value::Type::Array;
        toml::array const& arr = *node.as_array();
        out.items.reserve(static_cast<qsizetype>(arr.size()));
        for (toml::node const& item : arr)
            out.items.append(convert(item, tooDeep, depth + 1));
        break;
    }
    case toml::node_type::table: {
        out.type = Value::Type::Table;
        toml::table const& tbl = *node.as_table();
        out.inlineTable = tbl.is_inline();
        out.entries.reserve(static_cast<qsizetype>(tbl.size()));
        for (auto const& [key, child] : tbl) {
            Value converted = convert(child, tooDeep, depth + 1);
            converted.keyLine = static_cast<int>(key.source().begin.line);
            converted.keyColumn = static_cast<int>(key.source().begin.column);
            out.entries.append({ from_std(key.str()), std::move(converted) });
        }
        // toml++ keeps keys sorted; callers expect file order (a theme's `include` applies where
        // it is written), so order by where each value starts.
        std::stable_sort(out.entries.begin(), out.entries.end(), [](auto const& a, auto const& b) {
            if (a.second.keyLine != b.second.keyLine)
                return a.second.keyLine < b.second.keyLine;
            return a.second.keyColumn < b.second.keyColumn;
        });
        break;
    }
    case toml::node_type::none:
        break;
    }
    return out;
}

// Absolute QString offsets for (line, code-point column) positions in a document.
class PositionMap {
public:
    explicit PositionMap(QString const& text)
        : m_text(text)
    {
        // QString::fromUtf8 and toml++ both skip the leading BOM.
        m_lineStarts.append(0);
        for (qsizetype i = 0; i < m_text.size(); ++i) {
            if (m_text.at(i) == QLatin1Char('\n'))
                m_lineStarts.append(i + 1);
        }
    }

    qsizetype offset(int line, int column) const
    {
        if (line < 1)
            return 0;
        if (line > m_lineStarts.size())
            return m_text.size();
        qsizetype idx = m_lineStarts.at(line - 1);
        for (int c = 1; c < column && idx < m_text.size() && m_text.at(idx) != QLatin1Char('\n'); ++c) {
            if (m_text.at(idx).isHighSurrogate() && idx + 1 < m_text.size() && m_text.at(idx + 1).isLowSurrogate())
                idx += 2;
            else
                idx += 1;
        }
        return idx;
    }

    QString const& text() const { return m_text; }

private:
    QString const& m_text;
    QList<qsizetype> m_lineStarts;
};

// Value spans inside an inline table: its own scalars, arrays and nested inline tables (dotted
// keys inside it are walked through).
void collectInlineValueSpans(Value const& table, PositionMap const& map, QList<QPair<qsizetype, qsizetype>>& spans)
{
    for (auto const& [key, value] : table.entries) {
        Q_UNUSED(key);
        if (value.isTable() && !value.inlineTable) {
            collectInlineValueSpans(value, map, spans);
            continue;
        }
        spans.append({ map.offset(value.line, value.column), map.offset(value.endLine, value.endColumn) });
    }
}

// TOML 1.0 inline tables are one line, with no trailing comma and no comments; toml++ 3.x always
// accepts TOML 1.1's looser form. Rust's `toml` 0.8 (raveld, the CLI) doesn't, so neither may we.
bool checkInlineTablesStrict(Value const& node, PositionMap const& map, QString& error, int& line, int& column)
{
    if (node.isTable() && node.inlineTable) {
        qsizetype const open = map.offset(node.line, node.column);
        qsizetype const close = map.offset(node.endLine, node.endColumn) - 1; // the '}'
        QList<QPair<qsizetype, qsizetype>> spans;
        collectInlineValueSpans(node, map, spans);
        std::sort(spans.begin(), spans.end());
        QString const& text = map.text();
        auto fail = [&](QString const& what) {
            error = what;
            line = node.line;
            column = node.column;
            return false;
        };
        qsizetype pos = open + 1;
        for (qsizetype s = 0; s <= spans.size(); ++s) {
            qsizetype const gapEnd = s < spans.size() ? spans.at(s).first : close;
            // The gap holds keys, '=', ',' and blanks only: no line break, no comment.
            QChar quote;
            for (qsizetype i = pos; i < gapEnd && i < text.size(); ++i) {
                QChar const ch = text.at(i);
                if (!quote.isNull()) {
                    if (quote == QLatin1Char('"') && ch == QLatin1Char('\\'))
                        ++i;
                    else if (ch == quote)
                        quote = QChar();
                    continue;
                }
                if (ch == QLatin1Char('"') || ch == QLatin1Char('\''))
                    quote = ch;
                else if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r'))
                    return fail(QStringLiteral("inline tables must be on one line"));
                else if (ch == QLatin1Char('#'))
                    return fail(QStringLiteral("inline tables can't hold comments"));
            }
            if (s == spans.size() && !spans.isEmpty()) {
                if (text.mid(pos, gapEnd - pos).contains(QLatin1Char(',')))
                    return fail(QStringLiteral("inline tables can't end with a comma"));
            }
            if (s < spans.size())
                pos = std::max(pos, spans.at(s).second);
        }
    }
    for (auto const& [key, value] : node.entries) {
        Q_UNUSED(key);
        if (!checkInlineTablesStrict(value, map, error, line, column))
            return false;
    }
    for (Value const& item : node.items) {
        if (!checkInlineTablesStrict(item, map, error, line, column))
            return false;
    }
    return true;
}

}

QString Value::display() const
{
    switch (type) {
    case Type::String:
        return string;
    case Type::Integer:
        return QString::number(integer);
    case Type::Float:
        return QString::number(floating);
    case Type::Boolean:
        return boolean ? QStringLiteral("true") : QStringLiteral("false");
    case Type::DateTime:
        return QStringLiteral("<date-time>");
    case Type::Array:
        return QStringLiteral("[...]");
    case Type::Table:
        return QStringLiteral("{...}");
    case Type::None:
        break;
    }
    return QString();
}

QString Value::typeName() const
{
    switch (type) {
    case Type::String:
        return QStringLiteral("string");
    case Type::Integer:
        return QStringLiteral("integer");
    case Type::Float:
        return QStringLiteral("float");
    case Type::Boolean:
        return QStringLiteral("boolean");
    case Type::DateTime:
        return QStringLiteral("date-time");
    case Type::Array:
        return QStringLiteral("array");
    case Type::Table:
        return QStringLiteral("table");
    case Type::None:
        break;
    }
    return QStringLiteral("nothing");
}

bool isValidUtf8(QByteArray const& bytes)
{
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    QString const decoded = decoder.decode(bytes);
    Q_UNUSED(decoded);
    return !decoder.hasError();
}

ParseResult parse(QByteArray const& utf8)
{
    ParseResult result;
    if (!isValidUtf8(utf8)) {
        result.error = QStringLiteral("the file is not valid UTF-8");
        return result;
    }
    std::string_view const doc(utf8.constData(), static_cast<size_t>(utf8.size()));
    toml::parse_result parsed = toml::parse(doc);
    if (!parsed) {
        toml::parse_error const& err = parsed.error();
        result.line = static_cast<int>(err.source().begin.line);
        result.column = static_cast<int>(err.source().begin.column);
        result.error = QStringLiteral("line %1, column %2: %3")
                           .arg(result.line)
                           .arg(result.column)
                           .arg(from_std(err.description()));
        return result;
    }
    bool tooDeep = false;
    result.root = convert(parsed.table(), tooDeep);
    if (tooDeep) {
        result.root = {};
        result.error = QStringLiteral("TOML nesting exceeds 64 levels");
        return result;
    }
    QString const text = QString::fromUtf8(utf8);
    PositionMap const map(text);
    QString strictError;
    if (!checkInlineTablesStrict(result.root, map, strictError, result.line, result.column)) {
        result.root = Value {};
        result.error = QStringLiteral("line %1, column %2: %3").arg(result.line).arg(result.column).arg(strictError);
        return result;
    }
    result.ok = true;
    return result;
}

ParseResult parse(QString const& text)
{
    return parse(text.toUtf8());
}

bool splitKey(QString const& raw, QStringList& components)
{
    components.clear();
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QLatin1Char('\n')) || trimmed.contains(QLatin1Char('\r')))
        return false;
    // Let the parser do the unescaping, so keys mean exactly what they mean when the file is read.
    ParseResult const r = parse(QString(trimmed + QStringLiteral(" = 0\n")).toUtf8());
    if (!r.ok)
        return false;
    Value const* node = &r.root;
    while (node->isTable()) {
        if (node->entries.size() != 1)
            return false;
        components.append(node->entries.first().first);
        node = &node->entries.first().second;
    }
    return node->type == Value::Type::Integer && !components.isEmpty();
}

QString formatKeyComponent(QString const& component)
{
    bool bare = !component.isEmpty();
    for (QChar const ch : component) {
        ushort const u = ch.unicode();
        bool const ok = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_' || u == '-';
        if (!ok) {
            bare = false;
            break;
        }
    }
    if (bare)
        return component;
    QString out = QStringLiteral("\"");
    for (QChar const ch : component) {
        ushort const u = ch.unicode();
        if (u == '"' || u == '\\') {
            out.append(QLatin1Char('\\'));
            out.append(ch);
        } else if (u < 0x20 || u == 0x7f) {
            out.append(QStringLiteral("\\u%1").arg(static_cast<uint>(u), 4, 16, QLatin1Char('0')));
        } else {
            out.append(ch);
        }
    }
    out.append(QLatin1Char('"'));
    return out;
}

}
