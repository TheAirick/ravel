#pragma once

#include "model/UrlDisplayParts.h"

#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include <algorithm>
#include <limits>

namespace Ravel {

// RAV-223: how typed text matches a title or a site name, shared by the command palette and the
// History suggestions of the address box and start page. A match is one of:
//   - an unbroken piece of the text ("thub" in "GitHub");
//   - every typed word somewhere in it, in any order ("repo git");
//   - starts of its words, in order ("nt" and "newt" for "New Tab"). Little words such as "of" may be
//     left out, and at most one other word between two pieces.
// Letters scattered through the text are not a match, and an address never matches by word starts:
// long ones have so many that almost anything would fit.

namespace TextMatchDetail {

struct Word {
    qsizetype start { 0 };
    qsizetype end { 0 };
    bool little { false };
};

inline bool is_word_char(QChar ch)
{
    return ch.isLetterOrNumber() || ch.isMark() || ch.isSurrogate();
}

inline bool is_word_start(QString const& text, qsizetype idx)
{
    if (idx <= 0)
        return true;
    QChar const prev = text.at(idx - 1);
    QChar const cur = text.at(idx);
    if (!is_word_char(prev)) {
        // "don't" is one word.
        bool const apostrophe = prev == QLatin1Char('\'') || prev == QChar(0x2019);
        return !(apostrophe && idx >= 2 && is_word_char(text.at(idx - 2)));
    }
    if (!cur.isUpper())
        return false;
    // "GitHub" and "HTMLParser" each hold two words.
    return prev.isLower() || (prev.isUpper() && idx + 1 < text.size() && text.at(idx + 1).isLower());
}

inline bool is_little_word(QStringView word)
{
    static QStringList const kLittleWords = {
        QStringLiteral("a"), QStringLiteral("an"), QStringLiteral("and"), QStringLiteral("at"),
        QStringLiteral("by"), QStringLiteral("for"), QStringLiteral("from"), QStringLiteral("in"),
        QStringLiteral("into"), QStringLiteral("of"), QStringLiteral("on"), QStringLiteral("or"),
        QStringLiteral("the"), QStringLiteral("to"), QStringLiteral("with"),
    };
    for (QString const& little : kLittleWords) {
        if (word.compare(little, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

inline QVector<Word> words_of(QString const& text)
{
    constexpr int kMaxWords = 40;
    QVector<Word> out;
    qsizetype i = 0;
    while (i < text.size() && out.size() < kMaxWords) {
        if (!is_word_char(text.at(i))) {
            ++i;
            continue;
        }
        Word word { .start = i, .end = i + 1 };
        while (word.end < text.size() && !is_word_start(text, word.end)
            && (is_word_char(text.at(word.end)) || text.at(word.end) == QLatin1Char('\'') || text.at(word.end) == QChar(0x2019)))
            ++word.end;
        word.little = is_little_word(QStringView(text).mid(word.start, word.end - word.start));
        i = word.end;
        out.append(word);
    }
    return out;
}

// Cheapest way to spell `query` with starts of words, as a cost; -1 when there is none.
inline int word_starts_cost(QString const& query, QString const& text, QString const& lower)
{
    constexpr int kMaxQuery = 24;
    constexpr int kNever = std::numeric_limits<int>::max() / 2;
    if (query.size() < 2 || query.size() > kMaxQuery)
        return -1;
    for (QChar const ch : query) {
        if (!ch.isLetterOrNumber())
            return -1;
    }
    QVector<Word> const words = words_of(text);
    int const n = static_cast<int>(words.size());
    int const m = static_cast<int>(query.size());
    if (n < 2)
        return -1;

    // best[q][w]: cost of spelling query[q..] when the next piece must begin at word w.
    QVector<int> best((m + 1) * n, kNever);
    auto at = [&](int q, int w) -> int& { return best[q * n + w]; };
    for (int q = m - 1; q >= 0; --q) {
        for (int w = n - 1; w >= 0; --w) {
            Word const& word = words.at(w);
            int cost = kNever;
            for (int len = 1; q + len <= m && word.start + len <= word.end
                 && lower.at(word.start + len - 1) == query.at(q + len - 1);
                 ++len) {
                if (q + len == m) {
                    cost = 0;
                    break;
                }
                int skipped = 0;
                for (int next = w + 1; next < n; ++next) {
                    int const rest = at(q + len, next);
                    if (rest < kNever)
                        cost = std::min(cost, rest + skipped * 20);
                    if (!words.at(next).little && ++skipped > 1)
                        break;
                }
            }
            at(q, w) = cost;
        }
    }
    int cheapest = kNever;
    for (int w = 0; w < n; ++w)
        cheapest = std::min(cheapest, at(0, w) + std::min(48, w * 6));
    return cheapest < kNever ? cheapest : -1;
}

// Drops the scheme and "www." of an address, and everything from its first ? or #.
inline QString trimmed_address(QString const& address)
{
    QString out = address;
    if (qsizetype const scheme = out.indexOf(QStringLiteral("://")); scheme >= 0)
        out = out.mid(scheme + 3);
    if (out.startsWith(QStringLiteral("www."), Qt::CaseInsensitive))
        out = out.mid(4);
    for (qsizetype i = 0; i < out.size(); ++i) {
        if (out.at(i) == QLatin1Char('?') || out.at(i) == QLatin1Char('#'))
            return out.left(i);
    }
    return out;
}

// `text` as it is matched: addresses in it (often the whole title of an untitled page) are cut
// down by trimmed_address(). `isAddress` is set when the whole text is one.
inline QString matchable_text(QString const& text, bool& isAddress)
{
    isAddress = false;
    QString const clean = text.trimmed();
    bool const hasScheme = clean.contains(QLatin1StringView("://"));
    bool const hasSpace = std::any_of(clean.cbegin(), clean.cend(), [](QChar ch) { return ch.isSpace(); });
    if (!hasSpace) {
        qsizetype const dot = clean.indexOf(QLatin1Char('.'));
        qsizetype const slash = clean.indexOf(QLatin1Char('/'));
        isAddress = hasScheme || (dot > 0 && slash > dot);
        return isAddress ? trimmed_address(clean) : clean;
    }
    if (!hasScheme)
        return clean;
    QStringList parts = clean.simplified().split(QLatin1Char(' '));
    for (QString& part : parts) {
        if (part.contains(QStringLiteral("://")))
            part = trimmed_address(part);
    }
    return parts.join(QLatin1Char(' '));
}

inline QChar lower_char(QChar ch)
{
    ushort const u = ch.unicode();
    if (u < 0x80)
        return (u >= 'A' && u <= 'Z') ? QChar(static_cast<char16_t>(u + 32)) : ch;
    // Its lower case is two characters long ("i" and a dot), which QChar can't give.
    if (u == 0x0130)
        return QLatin1Char('i');
    return ch.toLower();
}

// How both the typed text and what it is compared with are lowered, so they always agree.
inline QString lower_same_length(QString const& text)
{
    QString out = text;
    for (QChar& ch : out)
        ch = lower_char(ch);
    return out;
}

// Every kind of match needs the letters of each typed word in order, so most of a long History is
// ruled out by this alone.
inline bool holds_letters_in_order(QString const& queryLower, QString const& text)
{
    qsizetype i = 0;
    for (QChar const wanted : queryLower) {
        if (wanted.isSpace()) {
            i = 0; // the next word may be anywhere
            continue;
        }
        while (i < text.size() && lower_char(text.at(i)) != wanted)
            ++i;
        if (i++ >= text.size())
            return false;
    }
    return true;
}

}

// 0 when `queryLower` (trimmed, lowered by lower_same_length()) doesn't match, else higher for a better match:
// whole text > its start > start of a word > every typed word > inside a word > word starts.
inline int score_text_match(QString const& queryLower, QString const& candidate)
{
    using namespace TextMatchDetail;
    if (queryLower.isEmpty() || candidate.isEmpty())
        return 0;
    if (!holds_letters_in_order(queryLower, candidate))
        return 0;

    bool isAddress = false;
    QString const text = matchable_text(candidate, isAddress);
    QString const lower = lower_same_length(text);
    if (lower == queryLower)
        return 1200;
    if (lower.startsWith(queryLower))
        return 920 - static_cast<int>(std::min<qsizetype>(80, lower.size() - queryLower.size()));

    qsizetype const first = lower.indexOf(queryLower);
    for (qsizetype at = first; at >= 0; at = lower.indexOf(queryLower, at + 1)) {
        if (is_word_start(text, at))
            return 740 - static_cast<int>(std::min<qsizetype>(60, at));
    }
    if (first >= 0)
        return 560 - static_cast<int>(std::min<qsizetype>(80, first));

    QStringList const typedWords = queryLower.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (typedWords.size() > 1) {
        bool allFound = true;
        bool allAtStarts = true;
        for (QString const& typed : typedWords) {
            qsizetype at = lower.indexOf(typed);
            if (at < 0) {
                allFound = false;
                break;
            }
            while (at >= 0 && !is_word_start(text, at))
                at = lower.indexOf(typed, at + 1);
            allAtStarts = allAtStarts && at >= 0;
        }
        if (allFound)
            return allAtStarts ? 620 : 480;
    }

    if (isAddress)
        return 0;
    int const cost = word_starts_cost(typedWords.join(QString()), text, lower);
    return cost < 0 ? 0 : std::max(300, 460 - cost);
}

// An address as people think of it, for comparing two of them: "theverge.com/tech". Without scheme,
// "www.", a default port and the last slash; `withQuery` keeps ?query and #fragment. Empty for
// anything but http(s).
inline QString address_key(QString const& url, bool withQuery)
{
    QUrl const parsed(normalize_special_scheme_url(url.trimmed()), QUrl::TolerantMode);
    QString const scheme = parsed.scheme().toLower();
    bool const isHttp = scheme == QStringLiteral("http");
    if (!parsed.isValid() || (!isHttp && scheme != QStringLiteral("https")))
        return {};
    QString key = parsed.host(QUrl::EncodeUnicode).toLower();
    if (key.isEmpty())
        return {};
    if (key.startsWith(QStringLiteral("www.")) && key.size() > 4)
        key = key.mid(4);
    if (key.contains(QLatin1Char(':')))
        key = QLatin1Char('[') + key + QLatin1Char(']');
    if (int const port = parsed.port(-1); port != -1 && port != (isHttp ? 80 : 443))
        key += QLatin1Char(':') + QString::number(port);
    key += parsed.path(QUrl::FullyEncoded);
    while (key.endsWith(QLatin1Char('/')))
        key.chop(1);
    if (withQuery) {
        if (parsed.hasQuery())
            key += QLatin1Char('?') + parsed.query(QUrl::FullyEncoded);
        if (parsed.hasFragment())
            key += QLatin1Char('#') + parsed.fragment(QUrl::FullyEncoded);
    }
    return key;
}

// What was typed, ready to compare with many titles and addresses. `typedUrl` is where the text
// leads when it is an address (RavelConfig::judgeTypedText), else empty.
class TypedMatcher {
public:
    static constexpr int kSameAddress = 1300;

    TypedMatcher(QString const& typed, QString const& typedUrl)
        : m_text(TextMatchDetail::lower_same_length(typed.trimmed()))
    {
        m_exactKey = address_key(typedUrl, /*withQuery=*/true);
        if (m_exactKey.isEmpty())
            return;
        m_key = address_key(typedUrl, /*withQuery=*/false).toLower();
        m_site = m_key.section(QLatin1Char('/'), 0, 0);
        if (typed.contains(QStringLiteral("://")))
            m_scheme = QUrl(typedUrl).scheme().toLower();
        // Titles and site names never hold the scheme or the query.
        m_text = TextMatchDetail::trimmed_address(m_text);
        while (m_text.endsWith(QLatin1Char('/')))
            m_text.chop(1);
    }

    bool isEmpty() const { return m_text.isEmpty(); }

    // Same page as the typed address. A scheme only counts when it was typed.
    bool isSameAddress(QString const& url) const
    {
        if (m_exactKey.isEmpty() || !mightBeOnSite(url))
            return false;
        return address_key(url, /*withQuery=*/true) == m_exactKey
            && (m_scheme.isEmpty() || QUrl(url).scheme().toLower() == m_scheme);
    }

    int scoreText(QString const& text) const { return score_text_match(m_text, text); }

    // How well a page's own address fits a typed address; 0 when no address was typed.
    int scoreAddress(QString const& url) const
    {
        if (m_exactKey.isEmpty() || !mightBeOnSite(url))
            return 0;
        if (isSameAddress(url))
            return kSameAddress;
        QString const key = address_key(url, /*withQuery=*/false).toLower();
        return key.startsWith(m_key)
            ? 960 - static_cast<int>(std::min<qsizetype>(80, key.size() - m_key.size()))
            : 0;
    }

private:
    // Cheap test before parsing: History can hold thousands of addresses.
    bool mightBeOnSite(QString const& url) const
    {
        if (url.contains(m_site, Qt::CaseInsensitive))
            return true;
        // A name in another alphabet can also be written out in it.
        return m_site.contains(QStringLiteral("xn--"))
            && std::any_of(url.cbegin(), url.cend(), [](QChar ch) { return ch.unicode() >= 0x80; });
    }

    QString m_text;
    QString m_key;
    QString m_exactKey;
    QString m_site;
    QString m_scheme;
};

}
