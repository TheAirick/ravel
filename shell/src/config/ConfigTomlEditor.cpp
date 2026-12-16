#include "config/ConfigTomlEditor.h"

#include "config/TomlLite.h"

#include <QVector>

#include <algorithm>

namespace Ravel {

namespace {

struct KeySpan {
    QString section;
    QString key;
    qsizetype startLine { 0 };
    qsizetype endLine { 0 };
};

struct SectionSpan {
    QString name;
    qsizetype headerLine { 0 };
    qsizetype lastKeyEndLine { -1 };
};

struct ParsedLayout {
    QVector<SectionSpan> sections;
    QVector<KeySpan> keys;
};

ParsedLayout scanLayout(QStringList const& lines)
{
    ParsedLayout layout;
    QString currentSection;
    bool inArrayOfTables = false;
    qsizetype currentSectionIdx = -1;

    for (qsizetype i = 0; i < lines.size(); ++i) {
        QString const stripped = TomlLite::stripTomlComment(lines.at(i)).trimmed();
        if (stripped.isEmpty())
            continue;

        if (stripped.startsWith(QLatin1Char('['))) {
            if (stripped.startsWith(QStringLiteral("[[")) && stripped.endsWith(QStringLiteral("]]"))) {
                inArrayOfTables = true;
                currentSection.clear();
                currentSectionIdx = -1;
                continue;
            }
            if (stripped.endsWith(QLatin1Char(']'))) {
                inArrayOfTables = false;
                currentSection = stripped.mid(1, stripped.size() - 2).trimmed();
                if (!currentSection.isEmpty()) {
                    currentSectionIdx = layout.sections.size();
                    layout.sections.append(SectionSpan { currentSection, i, -1 });
                } else {
                    currentSectionIdx = -1;
                }
                continue;
            }
            continue;
        }

        if (inArrayOfTables || currentSection.isEmpty())
            continue;

        qsizetype const eqIdx = stripped.indexOf(QLatin1Char('='));
        if (eqIdx <= 0)
            continue;

        QString const key = stripped.left(eqIdx).trimmed();
        QString value = stripped.mid(eqIdx + 1).trimmed();
        qsizetype const startLine = i;
        qsizetype endLine = i;

        if (value.startsWith(QLatin1Char('[')) && !TomlLite::isBalancedTomlArray(value)) {
            while (endLine + 1 < lines.size() && !TomlLite::isBalancedTomlArray(value)) {
                ++endLine;
                QString const nextPart = TomlLite::stripTomlComment(lines.at(endLine)).trimmed();
                if (!nextPart.isEmpty())
                    value += QLatin1Char(' ') + nextPart;
            }
        }

        if (!key.isEmpty()) {
            layout.keys.append(KeySpan { currentSection, key, startLine, endLine });
            if (currentSectionIdx >= 0)
                layout.sections[currentSectionIdx].lastKeyEndLine = endLine;
        }
        i = endLine;
    }

    return layout;
}

QString leadingIndent(QString const& line)
{
    qsizetype i = 0;
    while (i < line.size() && (line.at(i) == QLatin1Char(' ') || line.at(i) == QLatin1Char('\t')))
        ++i;
    return line.left(i);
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

QStringList formatReplacementForExisting(
    QStringList const& lines,
    KeySpan const& span,
    ConfigTomlValue const& value)
{
    QString const& firstLine = lines.at(span.startLine);
    qsizetype const commentIdx = TomlLite::findTomlCommentStart(firstLine);
    QString const codePart = commentIdx >= 0 ? firstLine.left(commentIdx) : firstLine;
    qsizetype const eqIdx = codePart.indexOf(QLatin1Char('='));

    QString const indent = leadingIndent(firstLine);
    QString prefix;
    if (eqIdx >= 0) {
        qsizetype valStart = eqIdx + 1;
        while (valStart < codePart.size()
            && (codePart.at(valStart) == QLatin1Char(' ') || codePart.at(valStart) == QLatin1Char('\t'))) {
            ++valStart;
        }
        prefix = codePart.left(valStart);
    } else {
        prefix = indent + span.key + QStringLiteral(" = ");
    }

    // Keep trailing `# comment` on single-line values.
    QString trailingComment;
    if (span.startLine == span.endLine && commentIdx >= 0) {
        qsizetype wsStart = commentIdx;
        while (wsStart > 0
            && (firstLine.at(wsStart - 1) == QLatin1Char(' ') || firstLine.at(wsStart - 1) == QLatin1Char('\t'))) {
            --wsStart;
        }
        trailingComment = firstLine.mid(wsStart);
    }

    bool const wasMultiLine = (span.endLine > span.startLine);
    return formatValueLines(prefix, indent, trailingComment, value, wasMultiLine);
}

QStringList formatNewKeyLines(QString const& key, ConfigTomlValue const& value)
{
    QString const prefix = key + QStringLiteral(" = ");
    return formatValueLines(prefix, QString(), QString(), value, false);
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
        QStringLiteral("media"),
        QStringLiteral("peek"),
        QStringLiteral("fallback"),
        QStringLiteral("keys"),
        QStringLiteral("boosts"),
        QStringLiteral("vim"),
        QStringLiteral("reader"),
        QStringLiteral("automation"),
    };
    int const idx = static_cast<int>(kOrder.indexOf(section));
    if (idx >= 0)
        return idx;
    // RAV-48: [lifecycle.essentials|pinned|today] sit with [lifecycle] (then sorted by name).
    if (section.startsWith(QStringLiteral("lifecycle.")))
        return static_cast<int>(kOrder.indexOf(QStringLiteral("lifecycle")));
    if (section.startsWith(QStringLiteral("automation.spaces.")))
        return static_cast<int>(kOrder.size());
    return static_cast<int>(kOrder.size()) + 1;
}

QString ConfigTomlEditor::apply(QString const& original, ConfigEditMap const& edits)
{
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

    // Track keys that need to be inserted into brand-new sections.
    QMap<QString, QVector<QPair<QString, ConfigTomlValue>>> newSectionEdits;
    bool anyMutation = false;

    for (auto it = edits.constBegin(); it != edits.constEnd(); ++it) {
        QString const& section = it.key().first;
        QString const& key = it.key().second;
        ConfigTomlValue const& val = it.value();

        ParsedLayout const layout = scanLayout(lines);

        // Find all occurrences of (section, key).
        QVector<KeySpan> matches;
        for (KeySpan const& span : layout.keys) {
            if (span.section == section && span.key == key)
                matches.append(span);
        }

        if (val.kind == ConfigTomlValue::Kind::Remove) {
            if (matches.isEmpty())
                continue;
            // Remove from back to front so line indices stay valid.
            for (qsizetype m = matches.size() - 1; m >= 0; --m) {
                qsizetype const count = matches.at(m).endLine - matches.at(m).startLine + 1;
                lines.remove(matches.at(m).startLine, count);
            }
            // If all keys were removed from an [automation.spaces.*] or [lifecycle.*] table and no
            // comments remain inside it, remove the empty table header so deleted/migrated spaces and
            // tab-kind defaults set back to "Use default" leave no residue.
            if (section.startsWith(QStringLiteral("automation.spaces.")) || section.startsWith(QStringLiteral("lifecycle."))) {
                ParsedLayout const afterLayout = scanLayout(lines);
                for (qsizetype s = afterLayout.sections.size() - 1; s >= 0; --s) {
                    SectionSpan const& sec = afterLayout.sections.at(s);
                    if (sec.name != section || sec.lastKeyEndLine >= 0)
                        continue;
                    qsizetype const nextSectionStart = (s + 1 < afterLayout.sections.size())
                        ? afterLayout.sections.at(s + 1).headerLine
                        : lines.size();
                    bool hasComment = false;
                    for (qsizetype ln = sec.headerLine + 1; ln < nextSectionStart; ++ln) {
                        if (!lines.at(ln).trimmed().isEmpty()) {
                            hasComment = true;
                            break;
                        }
                    }
                    if (!hasComment) {
                        qsizetype removeStart = sec.headerLine;
                        qsizetype removeEnd = nextSectionStart - 1;
                        if (removeStart > 0 && lines.at(removeStart - 1).trimmed().isEmpty())
                            --removeStart;
                        lines.remove(removeStart, removeEnd - removeStart + 1);
                    }
                }
            }
            anyMutation = true;
            continue;
        }

        if (!matches.isEmpty()) {
            // Delete duplicate occurrences first (back to front).
            for (qsizetype m = matches.size() - 1; m >= 1; --m) {
                qsizetype const count = matches.at(m).endLine - matches.at(m).startLine + 1;
                lines.remove(matches.at(m).startLine, count);
                anyMutation = true;
            }
            // Replace the first occurrence in place.
            KeySpan const& first = matches.first();
            QStringList const replacement = formatReplacementForExisting(lines, first, val);
            qsizetype const oldCount = first.endLine - first.startLine + 1;
            bool identical = (oldCount == replacement.size());
            if (identical) {
                for (qsizetype k = 0; k < oldCount; ++k) {
                    if (lines.at(first.startLine + k) != replacement.at(k)) {
                        identical = false;
                        break;
                    }
                }
            }
            if (!identical) {
                lines.remove(first.startLine, oldCount);
                for (qsizetype k = 0; k < replacement.size(); ++k)
                    lines.insert(first.startLine + k, replacement.at(k));
                anyMutation = true;
            }
            continue;
        }

        // Key not found; check if section already exists (use the LAST header with that name).
        qsizetype lastSectionIdx = -1;
        for (qsizetype s = 0; s < layout.sections.size(); ++s) {
            if (layout.sections.at(s).name == section)
                lastSectionIdx = s;
        }

        if (lastSectionIdx >= 0) {
            SectionSpan const& sec = layout.sections.at(lastSectionIdx);
            qsizetype const insertAt = (sec.lastKeyEndLine >= 0 ? sec.lastKeyEndLine : sec.headerLine) + 1;
            QStringList const newLines = formatNewKeyLines(key, val);
            for (qsizetype k = 0; k < newLines.size(); ++k)
                lines.insert(insertAt + k, newLines.at(k));
            anyMutation = true;
            continue;
        }

        // Section does not exist yet — defer to canonical-ordered append pass.
        newSectionEdits[section].append({ key, val });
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
            lines.append(QStringLiteral("[%1]").arg(sec));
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
