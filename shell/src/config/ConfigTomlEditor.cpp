#include "config/ConfigTomlEditor.h"

#include "config/TomlLite.h"
#include "config/TomlReader.h"

#include <QVector>

#include <algorithm>
#include <limits>

namespace Ravel {

namespace {

// RAV-57: the editor finds keys with the real TOML parser (config/TomlReader), so quoted keys
// (`"trust" = "off"`), dotted keys (`spaces.x.trust = "off"`), inline tables and multi-line strings
// are edited where they are instead of getting a second, conflicting copy appended (which a real
// TOML parser rejects as a duplicate key). Comments, blank lines, order and the formatting of every
// other key stay byte-identical.

using Toml::Value;

struct Pos {
    int line { 0 }; // 1-based
    int column { 0 }; // 1-based, Unicode code points
};

// QString index of a 1-based code-point column in `line` (clamped to the line's end).
qsizetype indexForColumn(QString const& line, int column)
{
    qsizetype idx = 0;
    for (int c = 1; c < column && idx < line.size(); ++c) {
        if (line.at(idx).isHighSurrogate() && idx + 1 < line.size() && line.at(idx + 1).isLowSurrogate())
            idx += 2;
        else
            idx += 1;
    }
    return idx;
}

QString lineAt(QStringList const& lines, int line)
{
    if (line < 1 || line > lines.size())
        return QString();
    return lines.at(line - 1);
}

// Replaces the text between two positions (end exclusive) with `text` (which may hold newlines).
void replaceRange(QStringList& lines, Pos begin, Pos end, QString const& text)
{
    if (begin.line < 1 || begin.line > lines.size())
        return;
    int const endLine = std::clamp(end.line, begin.line, static_cast<int>(lines.size()));
    QString const first = lines.at(begin.line - 1);
    QString const last = lines.at(endLine - 1);
    QString const prefix = first.left(indexForColumn(first, begin.column));
    QString const suffix = last.mid(indexForColumn(last, end.line > lines.size() ? std::numeric_limits<int>::max() : end.column));
    QStringList const replacement = QString(prefix + text + suffix).split(QLatin1Char('\n'));
    lines.remove(begin.line - 1, endLine - begin.line + 1);
    for (qsizetype k = 0; k < replacement.size(); ++k)
        lines.insert(begin.line - 1 + k, replacement.at(k));
}

QString sliceText(QStringList const& lines, Pos begin, Pos end)
{
    if (begin.line == end.line) {
        QString const line = lineAt(lines, begin.line);
        qsizetype const a = indexForColumn(line, begin.column);
        return line.mid(a, indexForColumn(line, end.column) - a);
    }
    QStringList parts;
    QString const first = lineAt(lines, begin.line);
    parts.append(first.mid(indexForColumn(first, begin.column)));
    for (int l = begin.line + 1; l < end.line; ++l)
        parts.append(lineAt(lines, l));
    QString const last = lineAt(lines, end.line);
    parts.append(last.left(indexForColumn(last, end.column)));
    return parts.join(QLatin1Char('\n'));
}

Value const* childOf(Value const& table, QString const& key)
{
    if (!table.isTable())
        return nullptr;
    for (auto const& [k, v] : table.entries) {
        if (k == key)
            return &v;
    }
    return nullptr;
}

QStringList splitSection(QString const& section)
{
    QStringList comps;
    if (!Toml::splitKey(section, comps))
        comps = section.split(QLatin1Char('.'));
    return comps;
}

QString formatKeyPath(QStringList const& comps)
{
    QStringList out;
    out.reserve(comps.size());
    for (QString const& c : comps)
        out.append(Toml::formatKeyComponent(c));
    return out.join(QLatin1Char('.'));
}

// True when `table` was opened by a `[header]` naming exactly `path` (not an implicit parent of a
// deeper header, and not a table made by dotted keys).
bool hasOwnHeader(QStringList const& lines, Value const& table, QStringList const& path)
{
    if (table.inlineTable || table.line < 1)
        return false;
    QString const line = lineAt(lines, table.line);
    qsizetype const idx = indexForColumn(line, table.column);
    if (idx >= line.size() || line.at(idx) != QLatin1Char('['))
        return false;
    QString const header = TomlLite::stripTomlComment(line.mid(idx)).trimmed();
    if (header.startsWith(QStringLiteral("[[")) || !header.endsWith(QLatin1Char(']')))
        return false;
    QStringList comps;
    return Toml::splitKey(header.mid(1, header.size() - 2), comps) && comps == path;
}

// True when the table was made by a dotted key (its position is a key, not a `[`).
bool isDottedTable(QStringList const& lines, Value const& table)
{
    if (table.inlineTable || table.line < 1)
        return false;
    QString const line = lineAt(lines, table.line);
    qsizetype const idx = indexForColumn(line, table.column);
    return idx < line.size() && line.at(idx) != QLatin1Char('[');
}

// Every line that starts a `[header]` or `[[header]]`, with the path of each `[header]`.
void collectHeaders(QStringList const& lines, Value const& table, QStringList& path, QMap<int, QStringList>& headers)
{
    for (auto const& [key, value] : table.entries) {
        path.append(key);
        if (value.isTable() && !value.inlineTable) {
            if (!isDottedTable(lines, value) && value.line >= 1)
                headers.insert(value.line, hasOwnHeader(lines, value, path) ? path : QStringList());
            collectHeaders(lines, value, path, headers);
        } else if (value.isArray()) {
            for (Value const& item : value.items) {
                if (item.isTable() && !item.inlineTable) {
                    if (item.line >= 1)
                        headers.insert(item.line, QStringList());
                    collectHeaders(lines, item, path, headers);
                }
            }
        }
        path.removeLast();
    }
}

// The last line used by any key/value (scalar, array or inline table) whose key sits strictly
// between lines `after` and `before`. Tables opened by headers or dotted keys are walked into.
int lastValueLineIn(Value const& table, int after, int before)
{
    int last = 0;
    for (auto const& [key, value] : table.entries) {
        Q_UNUSED(key);
        if (value.isTable() && !value.inlineTable) {
            last = std::max(last, lastValueLineIn(value, after, before));
            continue;
        }
        bool arrayOfTables = value.isArray() && !value.items.isEmpty();
        for (Value const& item : value.items)
            arrayOfTables = arrayOfTables && item.isTable() && !item.inlineTable;
        if (arrayOfTables) {
            for (Value const& item : value.items)
                last = std::max(last, lastValueLineIn(item, after, before));
            continue;
        }
        if (value.keyLine > after && value.keyLine < before)
            last = std::max(last, value.endLine);
    }
    return last;
}

QString leadingIndent(QString const& line)
{
    qsizetype i = 0;
    while (i < line.size() && (line.at(i) == QLatin1Char(' ') || line.at(i) == QLatin1Char('\t')))
        ++i;
    return line.left(i);
}

QString formatLiteral(ConfigTomlValue const& value)
{
    if (value.kind == ConfigTomlValue::Kind::StringArray)
        return TomlLite::formatTomlSingleLineArray(value.arrayValues);
    return value.literal;
}

QStringList formatValueLines(
    QString const& prefix,
    QString const& baseIndent,
    QString const& trailingComment,
    ConfigTomlValue const& value,
    bool existingWasMultiLine)
{
    if (value.kind == ConfigTomlValue::Kind::StringArray) {
        if (value.arrayValues.isEmpty())
            return { prefix + QStringLiteral("[]") + trailingComment };

        QString const singleLine = TomlLite::formatTomlSingleLineArray(value.arrayValues);
        QString const candidate = prefix + singleLine + trailingComment;
        if (!existingWasMultiLine && candidate.size() <= 80)
            return { candidate };

        QStringList multi = TomlLite::formatTomlMultiLineArrayLines(prefix, baseIndent, value.arrayValues);
        if (!trailingComment.isEmpty() && !multi.isEmpty())
            multi.last() += trailingComment;
        return multi;
    }

    return { prefix + value.literal + trailingComment };
}

QStringList formatNewKeyLines(QString const& key, ConfigTomlValue const& value)
{
    QString const prefix = Toml::formatKeyComponent(key) + QStringLiteral(" = ");
    return formatValueLines(prefix, QString(), QString(), value, false);
}

// The text before `value` on its line, when that is only `key =` (the key/value owns its lines:
// a plain `key = value`, possibly dotted or quoted, not an entry inside an inline table).
bool ownsItsLines(QStringList const& lines, Value const& value, QString* prefixOut, QString* trailingOut)
{
    if (value.line < 1 || value.line != value.keyLine)
        return false;
    QString const first = lineAt(lines, value.line);
    QString const prefix = first.left(indexForColumn(first, value.column));
    QString const beforeEq = prefix.trimmed();
    if (!beforeEq.endsWith(QLatin1Char('=')))
        return false;
    QStringList comps;
    if (!Toml::splitKey(beforeEq.left(beforeEq.size() - 1), comps))
        return false;
    QString const last = lineAt(lines, value.endLine);
    QString const tail = last.mid(indexForColumn(last, value.endColumn));
    QString const tailTrimmed = tail.trimmed();
    if (!tailTrimmed.isEmpty() && !tailTrimmed.startsWith(QLatin1Char('#')))
        return false;
    if (prefixOut)
        *prefixOut = prefix;
    if (trailingOut)
        *trailingOut = tailTrimmed.isEmpty() ? QString() : tail;
    return true;
}

enum class InlineOp {
    Set,
    Remove,
};

// Renders an inline table again with one key set or removed (`rel` is the key path below it).
// Values that aren't touched keep their exact source text; inline tables can't hold comments.
QString renderInline(QStringList const& lines, Value const* table, QStringList const& rel, InlineOp op, QString const& literal)
{
    QStringList parts;
    bool handled = false;
    if (table) {
        for (auto const& [key, value] : table->entries) {
            QString const keyText = Toml::formatKeyComponent(key);
            if (!rel.isEmpty() && key == rel.first()) {
                handled = true;
                if (rel.size() == 1) {
                    if (op == InlineOp::Set)
                        parts.append(keyText + QStringLiteral(" = ") + literal);
                    continue;
                }
                QString const nested = renderInline(lines, value.isTable() ? &value : nullptr, rel.mid(1), op, literal);
                if (!nested.isEmpty())
                    parts.append(keyText + QStringLiteral(" = ") + nested);
                continue;
            }
            if (value.isTable() && !value.inlineTable)
                parts.append(keyText + QStringLiteral(" = ") + renderInline(lines, &value, {}, op, literal));
            else
                parts.append(keyText + QStringLiteral(" = ")
                    + sliceText(lines, Pos { value.line, value.column }, Pos { value.endLine, value.endColumn }));
        }
    }
    if (!handled && op == InlineOp::Set && !rel.isEmpty()) {
        QString const keyText = Toml::formatKeyComponent(rel.first());
        parts.append(keyText + QStringLiteral(" = ")
            + (rel.size() == 1 ? literal : renderInline(lines, nullptr, rel.mid(1), op, literal)));
    }
    if (parts.isEmpty())
        return op == InlineOp::Remove ? QString() : QStringLiteral("{}");
    return QStringLiteral("{ ") + parts.join(QStringLiteral(", ")) + QStringLiteral(" }");
}

// The outermost inline table on `path` (and its own path), if any.
Value const* outermostInline(Value const& root, QStringList const& path, QStringList& inlinePath)
{
    Value const* node = &root;
    inlinePath.clear();
    for (QString const& comp : path) {
        node = childOf(*node, comp);
        if (!node)
            return nullptr;
        inlinePath.append(comp);
        if (node->isTable() && node->inlineTable)
            return node;
    }
    return nullptr;
}

enum class EditResult {
    Done,
    Unchanged,
    NeedsNewSection,
};

EditResult applyOne(QStringList& lines, Value const& root, QStringList const& sectionPath, QString const& key, ConfigTomlValue const& val)
{
    QStringList const fullPath = sectionPath + QStringList { key };
    bool const remove = val.kind == ConfigTomlValue::Kind::Remove;

    // Inside an inline table: render that table again.
    Value const* existingAnywhere = &root;
    for (QString const& comp : fullPath)
        existingAnywhere = existingAnywhere ? childOf(*existingAnywhere, comp) : nullptr;
    if (remove && !existingAnywhere)
        return EditResult::Unchanged;

    QStringList inlinePath;
    if (Value const* inl = outermostInline(root, fullPath, inlinePath)) {
        QStringList const rel = fullPath.mid(inlinePath.size());
        if (rel.isEmpty() && remove)
            return EditResult::Unchanged; // the key holds an inline table; a setting never does
        if (rel.isEmpty()) {
            replaceRange(lines, Pos { inl->line, inl->column }, Pos { inl->endLine, inl->endColumn }, formatLiteral(val));
            return EditResult::Done;
        }
        QString const rendered = renderInline(lines, inl, rel, remove ? InlineOp::Remove : InlineOp::Set, formatLiteral(val));
        QString const current = sliceText(lines, Pos { inl->line, inl->column }, Pos { inl->endLine, inl->endColumn });
        if (remove && rendered.isEmpty()) {
            if (!ownsItsLines(lines, *inl, nullptr, nullptr))
                return EditResult::Unchanged;
            lines.remove(inl->keyLine - 1, inl->endLine - inl->keyLine + 1);
            return EditResult::Done;
        }
        if (rendered == current)
            return EditResult::Unchanged;
        replaceRange(lines, Pos { inl->line, inl->column }, Pos { inl->endLine, inl->endColumn }, rendered);
        return EditResult::Done;
    }

    Value const* table = &root;
    for (QString const& comp : sectionPath) {
        table = table ? childOf(*table, comp) : nullptr;
        if (table && !table->isTable())
            table = nullptr;
    }
    Value const* existing = table ? childOf(*table, key) : nullptr;

    if (existing) {
        QString prefix;
        QString trailing;
        if (!ownsItsLines(lines, *existing, &prefix, &trailing))
            return EditResult::Unchanged; // not a plain key line (shouldn't happen outside inline tables)
        int const first = existing->keyLine;
        int const last = existing->endLine;
        if (remove) {
            lines.remove(first - 1, last - first + 1);
            return EditResult::Done;
        }
        QStringList const replacement = formatValueLines(
            prefix, leadingIndent(lineAt(lines, first)), trailing, val, last > first);
        bool identical = replacement.size() == last - first + 1;
        for (qsizetype k = 0; identical && k < replacement.size(); ++k)
            identical = lines.at(first - 1 + k) == replacement.at(k);
        if (identical)
            return EditResult::Unchanged;
        lines.remove(first - 1, last - first + 1);
        for (qsizetype k = 0; k < replacement.size(); ++k)
            lines.insert(first - 1 + k, replacement.at(k));
        return EditResult::Done;
    }

    if (remove)
        return EditResult::Unchanged;

    if (!table)
        return EditResult::NeedsNewSection;

    QMap<int, QStringList> headers;
    QStringList scratch;
    collectHeaders(lines, root, scratch, headers);

    if (hasOwnHeader(lines, *table, sectionPath)) {
        int const headerLine = table->line;
        auto next = headers.upperBound(headerLine);
        int const before = next == headers.end() ? static_cast<int>(lines.size()) + 1 : next.key();
        int const after = std::max(headerLine, lastValueLineIn(root, headerLine, before));
        QStringList const newLines = formatNewKeyLines(key, val);
        for (qsizetype k = 0; k < newLines.size(); ++k)
            lines.insert(after + k, newLines.at(k));
        return EditResult::Done;
    }

    if (isDottedTable(lines, *table)) {
        // Made by dotted keys under some [header] (or at the top): add one more dotted key there.
        QStringList headerPath;
        int headerLine = 0;
        for (auto it = headers.constBegin(); it != headers.constEnd() && it.key() <= table->keyLine; ++it) {
            headerLine = it.key();
            headerPath = it.value();
        }
        if (headerLine > 0 && headerPath.isEmpty())
            return EditResult::NeedsNewSection; // under a [[array]] entry: leave it alone
        if (sectionPath.mid(0, headerPath.size()) != headerPath)
            return EditResult::NeedsNewSection;
        auto next = headers.upperBound(headerLine);
        int const before = next == headers.end() ? static_cast<int>(lines.size()) + 1 : next.key();
        int const after = std::max(headerLine, lastValueLineIn(*table, headerLine, before));
        QString const keyPath = formatKeyPath(sectionPath.mid(headerPath.size()) + QStringList { key });
        QStringList const newLines = formatValueLines(
            keyPath + QStringLiteral(" = "), leadingIndent(lineAt(lines, after)), QString(), val, false);
        for (qsizetype k = 0; k < newLines.size(); ++k)
            lines.insert(after + k, newLines.at(k));
        return EditResult::Done;
    }

    // Only implied by deeper [headers]: TOML lets the table get its own [header] later on.
    return EditResult::NeedsNewSection;
}

// After a removal: drop an [automation.spaces.*] / [lifecycle.*] / [peek.sites] header left with no keys and no
// comments, so deleted Spaces and kinds set back to "Use default" leave no residue.
void removeEmptyHeader(QStringList& lines, QString const& section)
{
    if (!section.startsWith(QStringLiteral("automation.spaces.")) && !section.startsWith(QStringLiteral("lifecycle."))
        && section != QStringLiteral("peek.sites"))
        return;
    Toml::ParseResult const parsed = Toml::parse(lines.join(QLatin1Char('\n')));
    if (!parsed.ok)
        return;
    QStringList const path = splitSection(section);
    Value const* table = &parsed.root;
    for (QString const& comp : path) {
        table = childOf(*table, comp);
        if (!table)
            return;
    }
    if (!table->isTable() || !table->entries.isEmpty() || !hasOwnHeader(lines, *table, path))
        return;
    QMap<int, QStringList> headers;
    QStringList scratch;
    collectHeaders(lines, parsed.root, scratch, headers);
    int const headerLine = table->line;
    auto next = headers.upperBound(headerLine);
    int const nextStart = next == headers.end() ? static_cast<int>(lines.size()) + 1 : next.key();
    for (int ln = headerLine + 1; ln < nextStart; ++ln) {
        if (!lineAt(lines, ln).trimmed().isEmpty())
            return;
    }
    int removeStart = headerLine;
    if (removeStart > 1 && lineAt(lines, removeStart - 1).trimmed().isEmpty())
        --removeStart;
    lines.remove(removeStart - 1, nextStart - removeStart);
}

}

QString ConfigTomlEditor::defaultFileHeader()
{
    return QStringLiteral(
        "# Ravel settings. Ravel's Settings page (Ctrl+,) edits this file, and so can you.\n"
        "# Comments and order are kept.\n");
}

int ConfigTomlEditor::canonicalSectionRank(QString const& section)
{
    static const QStringList kOrder = {
        QStringLiteral("chrome"),
        QStringLiteral("zero_chrome"),
        QStringLiteral("sidebar"),
        QStringLiteral("window"),
        QStringLiteral("theme"),
        QStringLiteral("appearance"),
        QStringLiteral("search"),
        QStringLiteral("tabs"),
        QStringLiteral("lifecycle"),
        QStringLiteral("palette"),
        QStringLiteral("actions"),
        QStringLiteral("credentials"),
        QStringLiteral("motion"),
        QStringLiteral("scrolling"),
        QStringLiteral("media"),
        QStringLiteral("peek"),
        QStringLiteral("fallback"),
        QStringLiteral("keys"),
        QStringLiteral("boosts"),
        QStringLiteral("vim"),
        QStringLiteral("reader"),
        QStringLiteral("rules"),
        QStringLiteral("privacy"),
        QStringLiteral("automation"),
    };
    int const idx = static_cast<int>(kOrder.indexOf(section));
    if (idx >= 0)
        return idx;
    // RAV-48: [lifecycle.essentials|pinned|today] sit with [lifecycle] (then sorted by name).
    if (section.startsWith(QStringLiteral("lifecycle.")))
        return static_cast<int>(kOrder.indexOf(QStringLiteral("lifecycle")));
    if (section == QStringLiteral("peek.sites"))
        return static_cast<int>(kOrder.indexOf(QStringLiteral("peek")));
    if (section.startsWith(QStringLiteral("automation.spaces.")))
        return static_cast<int>(kOrder.size());
    return static_cast<int>(kOrder.size()) + 1;
}

QString ConfigTomlEditor::apply(QString const& original, ConfigEditMap const& edits, bool* okOut)
{
    if (okOut)
        *okOut = true;
    if (edits.isEmpty())
        return original;

    bool const useCrlf = original.contains(QStringLiteral("\r\n"));
    QString const eol = useCrlf ? QStringLiteral("\r\n") : QStringLiteral("\n");
    bool const wasEmpty = original.isEmpty();
    bool const hadTrailingNewline = !wasEmpty && original.endsWith(QLatin1Char('\n'));

    QString normalized = original;
    if (useCrlf)
        normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

    QStringList lines;
    if (!wasEmpty) {
        lines = normalized.split(QLatin1Char('\n'));
        if (hadTrailingNewline && !lines.isEmpty() && lines.last().isEmpty())
            lines.removeLast();
    }

    // Keys that need brand-new [sections], appended in canonical order at the end.
    QMap<QString, QVector<QPair<QString, ConfigTomlValue>>> newSectionEdits;
    bool anyMutation = false;

    for (auto it = edits.constBegin(); it != edits.constEnd(); ++it) {
        QString const& section = it.key().first;
        QString const& key = it.key().second;
        ConfigTomlValue const& val = it.value();

        // Re-read after every edit: positions move.
        Toml::ParseResult const parsed = Toml::parse(lines.join(QLatin1Char('\n')));
        if (!parsed.ok) {
            // Never guess at a file we can't read; the caller keeps the original.
            if (okOut)
                *okOut = false;
            return original;
        }

        EditResult const result = applyOne(lines, parsed.root, splitSection(section), key, val);
        if (result == EditResult::NeedsNewSection) {
            newSectionEdits[section].append({ key, val });
            continue;
        }
        if (result == EditResult::Done) {
            anyMutation = true;
            if (val.kind == ConfigTomlValue::Kind::Remove)
                removeEmptyHeader(lines, section);
        }
    }

    if (!newSectionEdits.isEmpty()) {
        QStringList newSections = newSectionEdits.keys();
        std::stable_sort(newSections.begin(), newSections.end(), [](QString const& a, QString const& b) {
            int const ra = canonicalSectionRank(a);
            int const rb = canonicalSectionRank(b);
            if (ra != rb)
                return ra < rb;
            return a < b;
        });

        for (QString const& sec : newSections) {
            if (!lines.isEmpty() && !lines.last().trimmed().isEmpty())
                lines.append(QString());
            lines.append(QStringLiteral("[%1]").arg(formatKeyPath(splitSection(sec))));
            auto const& entries = newSectionEdits.value(sec);
            for (auto const& pair : entries) {
                QStringList const newLines = formatNewKeyLines(pair.first, pair.second);
                for (QString const& l : newLines)
                    lines.append(l);
            }
            anyMutation = true;
        }
    }

    if (!anyMutation)
        return original;

    QString result = lines.join(eol);
    if (wasEmpty || hadTrailingNewline)
        result += eol;
    return result;
}

}
