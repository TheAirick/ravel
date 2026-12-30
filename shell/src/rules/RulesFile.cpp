#include <QUrl>
#include <QRegularExpression>
#include "rules/RulesFile.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonValue>
#include <QStringDecoder>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <string>
#include <unistd.h>

// Keep this file and crates/ravel-ipc/src/rules.rs in step: same order of checks, same messages.

namespace Ravel::Rules {

namespace {

using U32 = std::u32string;

QString const kSkipped = QStringLiteral(" That setting was skipped; the rule still applies.");

QStringList const& knownRuleKeys()
{
    static QStringList const keys {
        QStringLiteral("name"),
        QStringLiteral("host"),
        QStringLiteral("url"),
        QStringLiteral("folder"),
        QStringLiteral("space"),
        QStringLiteral("kind"),
        QStringLiteral("download"),
        QStringLiteral("sleep"),
        QStringLiteral("unload_after"),
        QStringLiteral("open_in_space"),
        QStringLiteral("rewrite"),
        QStringLiteral("download_to"),
        QStringLiteral("run"),
        QStringLiteral("on"),
    };
    return keys;
}

QStringList const& matchKeys()
{
    static QStringList const keys {
        QStringLiteral("host"),
        QStringLiteral("url"),
        QStringLiteral("folder"),
        QStringLiteral("space"),
        QStringLiteral("kind"),
        QStringLiteral("download"),
    };
    return keys;
}

QStringList const& sleepLevels()
{
    static QStringList const levels {
        QStringLiteral("always-awake"),
        QStringLiteral("doze"),
        QStringLiteral("freeze"),
        QStringLiteral("unload"),
    };
    return levels;
}

QStringList const& tabKinds()
{
    static QStringList const kinds { QStringLiteral("essential"), QStringLiteral("pinned"), QStringLiteral("today") };
    return kinds;
}

QStringList const& rewritePlaceholders()
{
    static QStringList const names {
        QStringLiteral("scheme"),
        QStringLiteral("host"),
        QStringLiteral("path"),
        QStringLiteral("query"),
        QStringLiteral("fragment"),
        QStringLiteral("url"),
    };
    return names;
}

QString asciiLower(QString const& s)
{
    QString out = s;
    for (QChar& ch : out) {
        ushort const u = ch.unicode();
        if (u >= 'A' && u <= 'Z')
            ch = QChar(u + 32);
    }
    return out;
}

bool isControl(char32_t c)
{
    return c < 0x20 || c == 0x7f;
}

bool hasControl(QString const& s, bool allowTab = false)
{
    for (char32_t c : s.toStdU32String()) {
        if (allowTab && c == '\t')
            continue;
        if (isControl(c))
            return true;
    }
    return false;
}

bool hasWhitespaceOrControl(QString const& s)
{
    for (QChar const ch : s) {
        if (ch.isSpace() || isControl(ch.unicode()))
            return true;
    }
    return false;
}

int charCount(QString const& s)
{
    return static_cast<int>(s.toStdU32String().size());
}

bool isBareKeyChar(char32_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool isAsciiDigit(char32_t c)
{
    return c >= '0' && c <= '9';
}

bool isAsciiAlpha(char32_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

// UTF-32 to QString without any BOM handling: QString::fromUcs4 and fromStdU32String drop a
// leading U+FEFF, which Rust keeps.
QString u32ToQString(char32_t const* p, size_t n)
{
    QString out;
    out.reserve(static_cast<qsizetype>(n));
    for (size_t k = 0; k < n; ++k) {
        char32_t const c = p[k];
        if (c > 0xFFFF) {
            out.append(QChar(QChar::highSurrogate(c)));
            out.append(QChar(QChar::lowSurrogate(c)));
        } else {
            out.append(QChar(char16_t(c)));
        }
    }
    return out;
}

QString fromU32(U32 const& s, size_t from, size_t to)
{
    if (to <= from)
        return {};
    return u32ToQString(s.data() + from, to - from);
}

// Per-character lower case with no context (no Greek final-sigma rule), the same as Rust's
// chars().flat_map(char::to_lowercase): both apply Unicode's full lower-case mapping one
// character at a time. The review's differential harness checked Σ/ς, Turkish İ, ß/ẞ and the
// Kelvin sign over thousands of files; keep the shared case-folding fixture passing if this
// changes.
bool equalsIgnoreCase(QString const& a, QString const& b)
{
    return a.toLower() == b.toLower();
}

// Control characters in text echoed back in a message are written as escapes (ESC becomes backslash-u001b), so a message can't
// repaint a terminal.
QString escapeControls(QString const& s)
{
    bool any = false;
    for (QChar const ch : s) {
        ushort const u = ch.unicode();
        if (u < 0x20 || (u >= 0x7f && u <= 0x9f)) {
            any = true;
            break;
        }
    }
    if (!any)
        return s;
    QString out;
    out.reserve(s.size() + 16);
    for (QChar const ch : s) {
        ushort const u = ch.unicode();
        if (u < 0x20 || (u >= 0x7f && u <= 0x9f))
            out += QStringLiteral("\\u%1").arg(u, 4, 16, QLatin1Char('0'));
        else
            out += ch;
    }
    return out;
}

QString didYouMean(QString const& word, QStringList const& choices)
{
    QString const s = suggest(word, choices);
    return s.isEmpty() ? QString() : QStringLiteral(" Did you mean \"%1\"?").arg(s);
}

// Strict UTF-8 check (same rules as Rust's std::str::from_utf8). Returns the byte offset of the
// first bad sequence, or -1.
qsizetype firstInvalidUtf8(QByteArray const& bytes)
{
    auto const* p = reinterpret_cast<unsigned char const*>(bytes.constData());
    qsizetype const n = bytes.size();
    qsizetype i = 0;
    auto cont = [&](qsizetype at, unsigned char lo, unsigned char hi) {
        return at < n && p[at] >= lo && p[at] <= hi;
    };
    while (i < n) {
        unsigned char const b = p[i];
        if (b < 0x80) {
            ++i;
        } else if (b >= 0xC2 && b <= 0xDF) {
            if (!cont(i + 1, 0x80, 0xBF))
                return i;
            i += 2;
        } else if (b >= 0xE0 && b <= 0xEF) {
            unsigned char lo = 0x80, hi = 0xBF;
            if (b == 0xE0)
                lo = 0xA0;
            else if (b == 0xED)
                hi = 0x9F;
            if (!cont(i + 1, lo, hi) || !cont(i + 2, 0x80, 0xBF))
                return i;
            i += 3;
        } else if (b >= 0xF0 && b <= 0xF4) {
            unsigned char lo = 0x80, hi = 0xBF;
            if (b == 0xF0)
                lo = 0x90;
            else if (b == 0xF4)
                hi = 0x8F;
            if (!cont(i + 1, lo, hi) || !cont(i + 2, 0x80, 0xBF) || !cont(i + 3, 0x80, 0xBF))
                return i;
            i += 4;
        } else {
            return i;
        }
    }
    return -1;
}

struct Value {
    enum class Kind { Str, Int, Bool, Arr };
    Kind kind { Kind::Str };
    QString s;
    qint64 i { 0 };
    bool b { false };
    QVector<Value> arr;
};

struct Entry {
    QString key;
    Value value;
    int line { 0 };
};

struct Dupe {
    QString key;
    int line { 0 };
    int firstLine { 0 };
};

struct RawRule {
    int line { 0 };
    int index { 0 };
    QVector<Entry> entries;
    QVector<Dupe> dupes;
    QHash<QString, qsizetype> byKey; // key -> index in entries

    Entry const* find(QString const& key) const
    {
        auto const it = byKey.constFind(key);
        return it == byKey.constEnd() ? nullptr : &entries.at(*it);
    }
};

// ---- URL normalization (shared by targets and `url` patterns) ----

QString stripFragment(QString const& s)
{
    qsizetype const hash = s.indexOf(QLatin1Char('#'));
    return hash >= 0 ? s.left(hash) : s;
}

QString stripAsciiTabOrNewline(QString const& s)
{
    QString out;
    out.reserve(s.size());
    for (QChar const ch : s) {
        if (ch != QLatin1Char('\t') && ch != QLatin1Char('\r') && ch != QLatin1Char('\n'))
            out.append(ch);
    }
    return out;
}

bool isSpecialScheme(QString const& scheme)
{
    return scheme == QLatin1String("http")
        || scheme == QLatin1String("https")
        || scheme == QLatin1String("ws")
        || scheme == QLatin1String("wss")
        || scheme == QLatin1String("ftp");
}

QString normalizeNumericPort(QString const& port)
{
    if (port.isEmpty())
        return {};
    for (QChar const c : port) {
        if (!isAsciiDigit(c.unicode()))
            return port;
    }
    qsizetype i = 0;
    while (i + 1 < port.size() && port.at(i) == QLatin1Char('0'))
        ++i;
    return port.mid(i);
}

QString normalizeUrlImpl(QString const& url, bool pattern, QString* hostOut)
{
    if (hostOut)
        hostOut->clear();
    QString const t = (pattern ? url : stripAsciiTabOrNewline(url)).trimmed();
    if (t.isEmpty() || !isAsciiAlpha(t.at(0).unicode()))
        return t;
    qsizetype j = 1;
    while (j < t.size()) {
        ushort const u = t.at(j).unicode();
        if (isAsciiAlpha(u) || isAsciiDigit(u) || u == '+' || u == '-' || u == '.')
            ++j;
        else
            break;
    }
    if (j >= t.size() || t.at(j) != QLatin1Char(':'))
        return t;
    QString const scheme = asciiLower(t.left(j));
    QString rest = t.mid(j + 1);
    // WHATWG special-scheme backslash normalization (DIFF-01 / RULES-04):
    // convert backslashes before '?' or '#' into '/' so `https://evil.com\@bank.com/`
    // normalizes to `https://evil.com/@bank.com/`, matching Ladybird's URL::Parser.
    if (isSpecialScheme(scheme) && rest.size() >= 2
        && (rest.at(0) == QLatin1Char('/') || rest.at(0) == QLatin1Char('\\'))
        && (rest.at(1) == QLatin1Char('/') || rest.at(1) == QLatin1Char('\\'))) {
        qsizetype endIdx = rest.size();
        for (qsizetype k = 0; k < rest.size(); ++k) {
            if (rest.at(k) == QLatin1Char('?') || rest.at(k) == QLatin1Char('#')) {
                endIdx = k;
                break;
            }
        }
        for (qsizetype k = 0; k < endIdx; ++k) {
            if (rest.at(k) == QLatin1Char('\\'))
                rest[k] = QLatin1Char('/');
        }
    }
    if (!rest.startsWith(QStringLiteral("//")))
        return scheme + QLatin1Char(':') + stripFragment(rest);

    qsizetype authEnd = rest.size();
    for (qsizetype k = 2; k < rest.size(); ++k) {
        QChar const c = rest.at(k);
        if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
            authEnd = k;
            break;
        }
    }
    QString authority = rest.mid(2, authEnd - 2);
    QString tail = stripFragment(rest.mid(authEnd));

    qsizetype const at = authority.lastIndexOf(QLatin1Char('@'));
    if (at >= 0)
        authority = authority.mid(at + 1);

    if (!pattern || !authority.contains('*')) {
        // Preserve glob syntax only in patterns. QUrl handles ACE, numeric
        // IPv4, compressed IPv6 and port parsing on concrete authorities.
        while (authority.endsWith('.'))
            authority.chop(1);
        auto const colon = authority.lastIndexOf(':');
        if (colon >= 0 && colon > authority.lastIndexOf(']')) {
            while (authority.lastIndexOf(':') > 0 && authority.at(authority.lastIndexOf(':') - 1) == '.')
                authority.remove(authority.lastIndexOf(':') - 1, 1);
        }
        QUrl parsed(scheme + "://" + authority + (pattern ? QString() : tail), QUrl::StrictMode);
        if (!parsed.isValid() || parsed.host().isEmpty() || parsed.port() == 0)
            return {};
        if (((scheme == "http" || scheme == "ws") && parsed.port() == 80)
            || ((scheme == "https" || scheme == "wss") && parsed.port() == 443))
            parsed.setPort(-1);
        if (hostOut) {
            *hostOut = parsed.host(QUrl::EncodeUnicode);
            if (hostOut->contains(':'))
                *hostOut = "[" + *hostOut + "]";
        }
        if (pattern)
            return parsed.toString(QUrl::FullyEncoded) + ((tail.isEmpty() || tail.startsWith('?')) ? "/" + tail : tail);
        if (parsed.path().isEmpty())
            parsed.setPath("/");
        return parsed.adjusted(QUrl::NormalizePathSegments).toString(QUrl::FullyEncoded);
    }

    QString host;
    QString port;
    if (authority.startsWith(QLatin1Char('['))) {
        qsizetype const close = authority.indexOf(QLatin1Char(']'));
        if (close < 0) {
            host = authority;
        } else {
            host = authority.left(close + 1);
            QString const after = authority.mid(close + 1);
            if (after.startsWith(QLatin1Char(':')))
                port = after.mid(1);
        }
    } else {
        qsizetype const colon = authority.indexOf(QLatin1Char(':'));
        host = colon >= 0 ? authority.left(colon) : authority;
        port = colon >= 0 ? authority.mid(colon + 1) : QString();
    }
    host = asciiLower(host);
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    port = normalizeNumericPort(port);

    bool const defaultPort = port.isEmpty()
        || ((scheme == QLatin1String("http") || scheme == QLatin1String("ws")) && port == QLatin1String("80"))
        || ((scheme == QLatin1String("https") || scheme == QLatin1String("wss")) && port == QLatin1String("443"));
    bool const wildAuthority = pattern && authority.contains(QLatin1Char('*'));
    if (!wildAuthority && (tail.isEmpty() || tail.startsWith(QLatin1Char('?'))))
        tail.prepend(QLatin1Char('/'));

    if (hostOut)
        *hostOut = host;
    QString out = scheme + QStringLiteral("://") + host;
    if (!defaultPort)
        out += QLatin1Char(':') + port;
    return out + tail;
}

// ---- Match-key value checks. Each returns the normalized value, or sets `error`. ----

QString checkHost(QString const& item, QString const& ruleRefCap, QString& error)
{
    QString const trimmed = item.trimmed();
    QString const t = asciiLower(trimmed);
    if (t == QLatin1String("*"))
        return t;
    if (t.contains(QStringLiteral("://")) || t.contains(QLatin1Char('/'))) {
        error = QStringLiteral("host \"%1\" isn't a host name. Use url for full addresses, or write just the host, like \"slack.com\". %2 skipped.")
                    .arg(trimmed, ruleRefCap);
        return {};
    }
    bool const star = t.startsWith(QStringLiteral("*."));
    QString base = star ? t.mid(2) : t;
    if (base.endsWith(QLatin1Char('.')))
        base.chop(1);
    bool ok = !base.isEmpty() && !base.startsWith(QLatin1Char('.')) && !base.endsWith(QLatin1Char('.'))
        && !base.contains(QStringLiteral(".."));
    for (char32_t c : base.toStdU32String()) {
        if (!ok)
            break;
        bool const allowed = (c >= 'a' && c <= 'z') || isAsciiDigit(c) || c == '-' || c == '_' || c == '.' || c > 0x7f;
        if (!allowed)
            ok = false;
    }
    if (!ok) {
        error = QStringLiteral("host \"%1\" isn't a valid host name. %2 skipped.").arg(trimmed, ruleRefCap);
        return {};
    }
    return (star ? QStringLiteral("*.") : QString()) + base;
}

QString checkUrlPattern(QString const& item, QString const& ruleRefCap, QString& error)
{
    QString const t = item.trimmed();
    bool ok = !t.isEmpty() && !hasWhitespaceOrControl(t);
    if (ok && t.at(0) != QLatin1Char('*')) {
        // A scheme first: a letter, then letters, digits, + - ., then ':'.
        ok = isAsciiAlpha(t.at(0).unicode());
        qsizetype j = 1;
        while (ok && j < t.size()) {
            ushort const u = t.at(j).unicode();
            if (isAsciiAlpha(u) || isAsciiDigit(u) || u == '+' || u == '-' || u == '.')
                ++j;
            else
                break;
        }
        ok = ok && j < t.size() && t.at(j) == QLatin1Char(':');
    }
    if (ok) {
        int depth = 0;
        for (QChar const c : t) {
            if (c == QLatin1Char('[')) {
                if (depth > 0) {
                    ok = false;
                    break;
                }
                ++depth;
            } else if (c == QLatin1Char(']')) {
                if (depth == 0) {
                    ok = false;
                    break;
                }
                --depth;
            }
        }
        ok = ok && depth == 0;
    }
    if (!ok) {
        error = QStringLiteral("url \"%1\" isn't a valid pattern. %2 skipped.").arg(t, ruleRefCap);
        return {};
    }
    return normalizeUrlImpl(t, /*pattern=*/true, nullptr);
}

QString checkName(QString const& key, QString const& item, QString const& ruleRefCap, QString& error)
{
    QString const t = item.trimmed();
    if (t.isEmpty()) {
        error = QStringLiteral("%1 can't be empty. %2 skipped.").arg(key, ruleRefCap);
        return {};
    }
    if (hasControl(t)) {
        error = QStringLiteral("%1 \"%2\" isn't a valid name. %3 skipped.").arg(key, t, ruleRefCap);
        return {};
    }
    return t;
}

QString checkKind(QString const& item, QString const& ruleRefCap, QString& error)
{
    QString const trimmed = item.trimmed();
    QString const t = asciiLower(trimmed);
    if (tabKinds().contains(t))
        return t;
    error = QStringLiteral("kind \"%1\" isn't a tab kind. Use essential, pinned or today. %2 skipped.").arg(trimmed, ruleRefCap)
        + didYouMean(trimmed, tabKinds());
    return {};
}

bool isMimeChar(char32_t c)
{
    return (c >= 'a' && c <= 'z') || isAsciiDigit(c) || c == '!' || c == '#' || c == '$' || c == '&' || c == '^'
        || c == '_' || c == '.' || c == '+' || c == '-';
}

QString checkDownload(QString const& item, QString const& ruleRefCap, QString& error)
{
    QString const trimmed = item.trimmed();
    QString t = asciiLower(trimmed);
    bool ok = false;
    qsizetype const slash = t.indexOf(QLatin1Char('/'));
    if (slash >= 0) {
        QString const type = t.left(slash);
        QString const sub = t.mid(slash + 1);
        ok = !type.isEmpty() && !sub.isEmpty() && !sub.contains(QLatin1Char('/'));
        for (char32_t c : (type + sub).toStdU32String()) {
            if (!isMimeChar(c))
                ok = false;
        }
    } else {
        if (t.startsWith(QLatin1Char('.')))
            t = t.mid(1);
        ok = !t.isEmpty() && t.size() <= 16;
        for (char32_t c : t.toStdU32String()) {
            if (!((c >= 'a' && c <= 'z') || isAsciiDigit(c)))
                ok = false;
        }
    }
    if (!ok) {
        error = QStringLiteral("download \"%1\" isn't a file extension or type, like \"pdf\" or \"application/epub+zip\". %2 skipped.")
                    .arg(trimmed, ruleRefCap);
        return {};
    }
    return t;
}

QString rewriteProblem(Value const& v)
{
    QString const base = QStringLiteral("rewrite must be an address that starts with https:// or http://.") + kSkipped;
    if (v.kind != Value::Kind::Str)
        return base;
    QString const t = v.s.trimmed();
    if (t.isEmpty() || hasWhitespaceOrControl(t))
        return base;
    QString const lower = asciiLower(t);
    if (!lower.startsWith(QStringLiteral("https://")) && !lower.startsWith(QStringLiteral("http://")))
        return base;
    auto const authority = t.mid(t.indexOf("://") + 3).section(QRegularExpression("[/?#]"), 0, 0);
    if (authority.isEmpty() || authority.contains('@') || t.contains('\\'))
        return base;
    qsizetype i = 0;
    while (i < t.size()) {
        if (t.at(i) == QLatin1Char('{')) {
            qsizetype const close = t.indexOf(QLatin1Char('}'), i + 1);
            if (close < 0)
                return QStringLiteral("rewrite has a \"{\" that isn't closed.") + kSkipped;
            QString const name = t.mid(i + 1, close - i - 1);
            if (name.contains(QLatin1Char('{')))
                return QStringLiteral("rewrite has a \"{\" that isn't closed.") + kSkipped;
            if (!rewritePlaceholders().contains(name)) {
                return QStringLiteral("rewrite uses \"{%1}\", which isn't a placeholder. Use {scheme}, {host}, {path}, {query}, {fragment} or {url}.")
                           .arg(name)
                    + kSkipped;
            }
            i = close + 1;
        } else {
            ++i;
        }
    }
    return {};
}

bool downloadToValid(QString const& t)
{
    if (t.isEmpty() || hasControl(t) || t.contains(QLatin1Char('\\')))
        return false;
    // PREFIX-06 / RULES-04: Confine `download_to` strictly to ~/Downloads or ~/Documents
    // (or non-hidden subdirectories within them). Never allow arbitrary absolute paths
    // (/etc/cron.d, /tmp), bare ~, ~/bin, or dot-prefixed segments (.., .config, .ssh).
    bool const inAllowedRoot = (t == QLatin1String("~/Downloads")
        || t.startsWith(QStringLiteral("~/Downloads/"))
        || t == QLatin1String("~/Documents")
        || t.startsWith(QStringLiteral("~/Documents/")));
    if (!inAllowedRoot)
        return false;
    for (QString const& comp : t.split(QLatin1Char('/'))) {
        if (comp.startsWith(QLatin1Char('.')))
            return false;
    }
    return true;
}

bool parseDurationMs(QString const& t, qint64& ms, bool& formatOk)
{
    formatOk = false;
    ms = 0;
    if (t.size() < 2 || t.size() > 7)
        return false;
    QChar const unit = t.back();
    if (unit != QLatin1Char('m') && unit != QLatin1Char('h') && unit != QLatin1Char('d'))
        return false;
    qint64 n = 0;
    for (qsizetype k = 0; k + 1 < t.size(); ++k) {
        ushort const u = t.at(k).unicode();
        if (!isAsciiDigit(u))
            return false;
        n = n * 10 + (u - '0');
    }
    formatOk = true;
    qint64 const unitMs = unit == QLatin1Char('m') ? 60LL * 1000 : unit == QLatin1Char('h') ? 3600LL * 1000 : 86400LL * 1000;
    ms = n * unitMs;
    return ms >= 60LL * 1000 && ms <= 7LL * 86400 * 1000;
}

bool allAsciiDigits(QString const& t)
{
    if (t.isEmpty())
        return false;
    for (QChar const c : t) {
        if (!isAsciiDigit(c.unicode()))
            return false;
    }
    return true;
}

// ---- The parser ----

class Parser {
public:
    Parser(QVector<U32> lines, QString file, QString homeDir)
        : m_lines(std::move(lines))
        , m_file(std::move(file))
        , m_homeDir(std::move(homeDir))
    {
    }

    FileResult run()
    {
        FileResult out;
        out.file = m_file;
        parseAll();
        if (m_error) {
            out.ok = false;
            out.error = *m_error;
            return out;
        }
        out.version = m_version;
        out.rules = std::move(m_rules);
        out.problems = std::move(m_problems);
        std::stable_sort(out.problems.begin(), out.problems.end(), [](Problem const& a, Problem const& b) {
            return a.line < b.line;
        });
        if (out.problems.size() > kMaxProblemsPerFile) {
            qsizetype const more = out.problems.size() - kMaxProblemsPerFile;
            int const line = out.problems.at(kMaxProblemsPerFile).line;
            out.problems.resize(kMaxProblemsPerFile);
            out.problems.append(Problem { m_file, line, Severity::Warning,
                QStringLiteral("...and %1 more problems in this file.").arg(more) });
        }
        return out;
    }

    void addProblem(int line, Severity severity, QString message)
    {
        m_problems.append(Problem { m_file, line, severity, escapeControls(message) });
    }

private:
    enum class State { Top, Rule, Ignore };

    bool atEol() const { return m_ci >= m_lines[m_li].size(); }
    char32_t cur() const { return m_lines[m_li][m_ci]; }
    void skipWs()
    {
        while (!atEol() && (cur() == ' ' || cur() == '\t'))
            ++m_ci;
    }
    bool fail(QString message)
    {
        return failAt(m_li + 1, static_cast<int>(m_ci) + 1, std::move(message));
    }
    bool failAt(int line, int column, QString message)
    {
        if (!m_error)
            m_error = SyntaxError { line, column, escapeControls(message) };
        return false;
    }

    // At a '#': the rest of the line is a comment. TOML allows tab but no other control
    // characters there (a lone CR included). False, with the error set, at the first one.
    bool checkComment()
    {
        U32 const& line = m_lines[m_li];
        for (size_t k = m_ci + 1; k < line.size(); ++k) {
            if (isControl(line[k]) && line[k] != '\t') {
                m_ci = k;
                return fail(QStringLiteral("control characters aren't allowed in comments"));
            }
        }
        return true;
    }

    // Inside a list: skip spaces, comments and line ends. False at the end of the file.
    // An error inside a comment sets m_error; callers check it first.
    bool skipListGap()
    {
        for (;;) {
            skipWs();
            if (!atEol() && cur() != '#')
                return true;
            if (!atEol() && !checkComment())
                return false;
            if (m_li + 1 >= m_lines.size())
                return false;
            ++m_li;
            m_ci = 0;
        }
    }

    bool parseBasicString(Value& out)
    {
        size_t const open = m_ci;
        U32 const& line = m_lines[m_li];
        ++m_ci;
        if (m_ci + 1 < line.size() && line[m_ci] == '"' && line[m_ci + 1] == '"') {
            m_ci = open;
            return fail(QStringLiteral("multi-line text (\"\"\") isn't supported in rules.toml"));
        }
        U32 acc;
        for (;;) {
            if (atEol()) {
                m_ci = open;
                return fail(QStringLiteral("this text isn't closed; add a \" before the end of the line"));
            }
            char32_t const c = cur();
            if (c == '"') {
                ++m_ci;
                break;
            }
            if (c == '\\') {
                size_t const escStart = m_ci;
                ++m_ci;
                if (atEol()) {
                    m_ci = open;
                    return fail(QStringLiteral("this text isn't closed; add a \" before the end of the line"));
                }
                char32_t const e = cur();
                switch (e) {
                case 'b':
                    acc.push_back(8);
                    ++m_ci;
                    continue;
                case 't':
                    acc.push_back(9);
                    ++m_ci;
                    continue;
                case 'n':
                    acc.push_back(10);
                    ++m_ci;
                    continue;
                case 'f':
                    acc.push_back(12);
                    ++m_ci;
                    continue;
                case 'r':
                    acc.push_back(13);
                    ++m_ci;
                    continue;
                case '"':
                    acc.push_back('"');
                    ++m_ci;
                    continue;
                case '\\':
                    acc.push_back('\\');
                    ++m_ci;
                    continue;
                case 'u':
                case 'U': {
                    int const digits = e == 'u' ? 4 : 8;
                    ++m_ci;
                    quint32 code = 0;
                    for (int k = 0; k < digits; ++k) {
                        if (atEol()) {
                            m_ci = escStart;
                            return fail(e == 'u' ? QStringLiteral("\\u needs 4 hex digits") : QStringLiteral("\\U needs 8 hex digits"));
                        }
                        char32_t const h = cur();
                        int v = -1;
                        if (h >= '0' && h <= '9')
                            v = int(h - '0');
                        else if (h >= 'a' && h <= 'f')
                            v = int(h - 'a') + 10;
                        else if (h >= 'A' && h <= 'F')
                            v = int(h - 'A') + 10;
                        if (v < 0) {
                            m_ci = escStart;
                            return fail(e == 'u' ? QStringLiteral("\\u needs 4 hex digits") : QStringLiteral("\\U needs 8 hex digits"));
                        }
                        code = code * 16 + quint32(v);
                        ++m_ci;
                    }
                    if (code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
                        m_ci = escStart;
                        return fail(QStringLiteral("this escape isn't a valid character"));
                    }
                    acc.push_back(char32_t(code));
                    continue;
                }
                default:
                    m_ci = escStart;
                    return fail(QStringLiteral("\"\\%1\" isn't a valid escape").arg(u32ToQString(&e, 1)));
                }
            }
            if (isControl(c) && c != '\t')
                return fail(QStringLiteral("control characters aren't allowed in text"));
            acc.push_back(c);
            ++m_ci;
        }
        out.kind = Value::Kind::Str;
        out.s = u32ToQString(acc.data(), acc.size());
        return true;
    }

    bool parseLiteralString(Value& out)
    {
        size_t const open = m_ci;
        U32 const& line = m_lines[m_li];
        ++m_ci;
        if (m_ci + 1 < line.size() && line[m_ci] == '\'' && line[m_ci + 1] == '\'') {
            m_ci = open;
            return fail(QStringLiteral("multi-line text (''') isn't supported in rules.toml"));
        }
        size_t const start = m_ci;
        for (;;) {
            if (atEol()) {
                m_ci = open;
                return fail(QStringLiteral("this text isn't closed; add a ' before the end of the line"));
            }
            char32_t const c = cur();
            if (c == '\'')
                break;
            if (isControl(c) && c != '\t')
                return fail(QStringLiteral("control characters aren't allowed in text"));
            ++m_ci;
        }
        out.kind = Value::Kind::Str;
        out.s = fromU32(line, start, m_ci);
        ++m_ci;
        return true;
    }

    bool parseList(Value& out)
    {
        int const openLine = m_li + 1;
        int const openCol = static_cast<int>(m_ci) + 1;
        m_listOpenLine = openLine;
        m_listOpenCol = openCol;
        QString const notClosed = QStringLiteral("this list isn't closed; add a ]");
        ++m_ci;
        out.kind = Value::Kind::Arr;
        if (!skipListGap())
            return failAt(openLine, openCol, notClosed);
        if (cur() == ']') {
            ++m_ci;
            return true;
        }
        for (;;) {
            Value item;
            if (!parseValue(item, /*inList=*/true))
                return false;
            out.arr.append(std::move(item));
            if (!skipListGap())
                return failAt(openLine, openCol, notClosed);
            if (cur() == ',') {
                ++m_ci;
                if (!skipListGap())
                    return failAt(openLine, openCol, notClosed);
                if (cur() == ']') {
                    ++m_ci;
                    return true;
                }
                continue;
            }
            if (cur() == ']') {
                ++m_ci;
                return true;
            }
            return fail(QStringLiteral("expected , or ] in the list"));
        }
    }

    bool parseToken(Value& out, bool inList)
    {
        U32 const& line = m_lines[m_li];
        size_t const start = m_ci;
        while (!atEol()) {
            char32_t const c = cur();
            if (c == ' ' || c == '\t' || c == ',' || c == ']' || c == '#')
                break;
            ++m_ci;
        }
        QString const tok = fromU32(line, start, m_ci);
        size_t const end = m_ci;
        m_ci = start;
        if (inList) {
            // `key = ...` inside a list: the list above was never closed.
            size_t k = end;
            while (k < line.size() && (line[k] == ' ' || line[k] == '\t'))
                ++k;
            if (k < line.size() && line[k] == '=')
                return failAt(m_listOpenLine, m_listOpenCol, QStringLiteral("this list isn't closed; add a ]"));
        }
        if (tok.isEmpty())
            return fail(QStringLiteral("expected a value"));
        if (tok == QLatin1String("true") || tok == QLatin1String("false")) {
            out.kind = Value::Kind::Bool;
            out.b = tok == QLatin1String("true");
            m_ci = end;
            return true;
        }
        QString const unsigned_ = (tok.startsWith(QLatin1Char('+')) || tok.startsWith(QLatin1Char('-'))) ? tok.mid(1) : tok;
        bool digitsOnly = !unsigned_.isEmpty();
        for (QChar const c : unsigned_) {
            if (!(isAsciiDigit(c.unicode()) || c == QLatin1Char('_')))
                digitsOnly = false;
        }
        if (digitsOnly) {
            // TOML: 0, or 1-9 then digits with single underscores between digits.
            bool grammar = isAsciiDigit(unsigned_.at(0).unicode()) && !unsigned_.endsWith(QLatin1Char('_'))
                && !unsigned_.contains(QStringLiteral("__"));
            if (grammar && unsigned_.size() > 1 && unsigned_.at(0) == QLatin1Char('0'))
                grammar = false;
            if (!grammar)
                return fail(QStringLiteral("\"%1\" isn't a valid whole number").arg(tok));
            bool const negative = tok.startsWith(QLatin1Char('-'));
            quint64 const limit = negative ? quint64(1) << 63 : (quint64(1) << 63) - 1;
            quint64 n = 0;
            for (QChar const c : unsigned_) {
                if (c == QLatin1Char('_'))
                    continue;
                quint64 const d = quint64(c.unicode() - '0');
                if (n > (limit - d) / 10)
                    return fail(QStringLiteral("this number is too large"));
                n = n * 10 + d;
            }
            out.kind = Value::Kind::Int;
            out.i = negative ? (n == (quint64(1) << 63) ? std::numeric_limits<qint64>::min() : -qint64(n)) : qint64(n);
            m_ci = end;
            return true;
        }
        if ((!unsigned_.isEmpty() && isAsciiDigit(unsigned_.at(0).unicode())) || unsigned_ == QLatin1String("inf")
            || unsigned_ == QLatin1String("nan"))
            return fail(QStringLiteral("only whole numbers like 1 or 90 are supported in rules.toml"));
        bool bare = true;
        for (char32_t c : tok.toStdU32String()) {
            if (!isBareKeyChar(c))
                bare = false;
        }
        if (bare)
            return fail(QStringLiteral("text needs quotes, like \"%1\"").arg(tok));
        return fail(QStringLiteral("expected a value: text in quotes, a whole number, true, false or a [list]"));
    }

    bool parseValue(Value& out, bool inList)
    {
        if (atEol())
            return fail(QStringLiteral("expected a value"));
        char32_t const c = cur();
        if (c == '"')
            return parseBasicString(out);
        if (c == '\'')
            return parseLiteralString(out);
        if (c == '[') {
            if (inList)
                return fail(QStringLiteral("lists inside lists aren't supported in rules.toml"));
            return parseList(out);
        }
        if (c == '{')
            return fail(QStringLiteral("inline tables ({ ... }) aren't supported in rules.toml"));
        return parseToken(out, inList);
    }

    bool parseHeader()
    {
        U32 const& line = m_lines[m_li];
        int const lineNo = m_li + 1;
        bool const arrayTable = m_ci + 1 < line.size() && line[m_ci + 1] == '[';
        QString const closeMsg = arrayTable ? QStringLiteral("expected \"]]\" to close the table header")
                                            : QStringLiteral("expected \"]\" to close the table header");
        m_ci += arrayTable ? 2 : 1;
        size_t const nameStart = m_ci;
        while (!atEol() && cur() != ']')
            ++m_ci;
        if (atEol())
            return fail(closeMsg);
        size_t a = nameStart;
        size_t b = m_ci;
        while (a < b && (line[a] == ' ' || line[a] == '\t'))
            ++a;
        while (b > a && (line[b - 1] == ' ' || line[b - 1] == '\t'))
            --b;
        QString const name = fromU32(line, a, b);
        ++m_ci;
        if (arrayTable) {
            if (atEol() || cur() != ']')
                return fail(closeMsg);
            ++m_ci;
        }
        skipWs();
        if (!atEol() && cur() != '#')
            return fail(QStringLiteral("expected the end of the line after the table header"));
        if (!atEol() && !checkComment())
            return false;
        int const nameCol = static_cast<int>(nameStart) + 1;
        if (name.isEmpty())
            return failAt(lineNo, nameCol, QStringLiteral("a table name is missing"));
        if (name.contains(QLatin1Char('"')) || name.contains(QLatin1Char('\'')) || name.contains(QLatin1Char('.')))
            return failAt(lineNo, nameCol, QStringLiteral("quoted or dotted table names aren't supported in rules.toml"));
        for (char32_t c : name.toStdU32String()) {
            if (!isBareKeyChar(c))
                return failAt(lineNo, nameCol, QStringLiteral("table names can only use letters, digits, _ and -"));
        }

        finishRule();
        if (arrayTable && name == QLatin1String("rule")) {
            ++m_ruleCounter;
            if (m_ruleCounter > kMaxRules) {
                if (!m_limitWarned) {
                    addProblem(lineNo, Severity::Warning, QStringLiteral("more than 1000 rules; the rest are skipped."));
                    m_limitWarned = true;
                }
                m_state = State::Ignore;
                return true;
            }
            m_state = State::Rule;
            m_raw = RawRule {};
            m_raw.line = lineNo;
            m_raw.index = m_ruleCounter;
            return true;
        }
        m_state = State::Ignore;
        if (arrayTable)
            addProblem(lineNo, Severity::Warning, QStringLiteral("unknown table \"[[%1]]\", skipped.").arg(name));
        else if (name == QLatin1String("rule"))
            addProblem(lineNo, Severity::Warning, QStringLiteral("[rule] needs two brackets: [[rule]]. Skipped."));
        else if (name == QLatin1String("rules"))
            addProblem(lineNo, Severity::Warning, QStringLiteral("[rules] settings belong in config.toml, not in the rules file. Skipped."));
        else
            addProblem(lineNo, Severity::Warning, QStringLiteral("unknown table \"[%1]\", skipped.").arg(name));
        return true;
    }

    void parseAll()
    {
        while (m_li < m_lines.size()) {
            m_ci = 0;
            skipWs();
            if (atEol() || cur() == '#') {
                if (!atEol() && !checkComment())
                    return;
                ++m_li;
                continue;
            }
            int const lineNo = m_li + 1;
            if (cur() == '[') {
                if (!parseHeader())
                    return;
                ++m_li;
                continue;
            }
            if (cur() == '"' || cur() == '\'') {
                fail(QStringLiteral("quoted keys aren't supported in rules.toml"));
                return;
            }
            size_t const keyStart = m_ci;
            while (!atEol() && isBareKeyChar(cur()))
                ++m_ci;
            if (m_ci == keyStart) {
                fail(QStringLiteral("expected a key, like sleep = \"doze\""));
                return;
            }
            QString const key = fromU32(m_lines[m_li], keyStart, m_ci);
            skipWs();
            if (!atEol() && cur() == '.') {
                fail(QStringLiteral("dotted keys (a.b = ...) aren't supported in rules.toml"));
                return;
            }
            if (atEol() || cur() != '=') {
                fail(QStringLiteral("expected \"=\" after the key"));
                return;
            }
            ++m_ci;
            skipWs();
            Value value;
            if (!parseValue(value, /*inList=*/false))
                return;
            skipWs();
            if (!atEol() && cur() != '#') {
                fail(QStringLiteral("expected the end of the line after the value"));
                return;
            }
            if (!atEol() && !checkComment())
                return;
            handleEntry(key, std::move(value), lineNo);
            ++m_li;
        }
        finishRule();
    }

    void handleEntry(QString const& key, Value value, int line)
    {
        switch (m_state) {
        case State::Ignore:
            return;
        case State::Rule:
            if (Entry const* first = m_raw.find(key)) {
                m_raw.dupes.append(Dupe { key, line, first->line });
                return;
            }
            m_raw.byKey.insert(key, m_raw.entries.size());
            m_raw.entries.append(Entry { key, std::move(value), line });
            return;
        case State::Top:
            break;
        }
        if (key == QLatin1String("version")) {
            if (m_versionLine > 0) {
                addProblem(line, Severity::Warning,
                    QStringLiteral("\"version\" is set twice; the first one (line %1) is used.").arg(m_versionLine));
                return;
            }
            m_versionLine = line;
            if (value.kind != Value::Kind::Int || value.i < 1 || value.i > 1000) {
                addProblem(line, Severity::Warning, QStringLiteral("version must be a whole number from 1 to 1000. Read as version 1."));
            } else if (value.i > kKnownVersion) {
                m_version = static_cast<int>(value.i);
                addProblem(line, Severity::Warning,
                    QStringLiteral("this file says version %1; this Ravel knows version %2. Unknown parts are skipped.")
                        .arg(value.i)
                        .arg(kKnownVersion));
            }
            return;
        }
        if (knownRuleKeys().contains(key)) {
            addProblem(line, Severity::Warning, QStringLiteral("%1 must be inside a [[rule]] table, skipped.").arg(key));
            return;
        }
        addProblem(line, Severity::Warning,
            QStringLiteral("unknown setting \"%1\", skipped.").arg(key) + didYouMean(key, { QStringLiteral("version") }));
    }

    // Returns the strings of a match key, or sets `error`.
    QStringList matchStrings(Entry const& e, QString const& refCap, QString& error)
    {
        QStringList out;
        if (e.value.kind == Value::Kind::Str) {
            out.append(e.value.s);
        } else if (e.value.kind == Value::Kind::Arr) {
            if (e.value.arr.isEmpty()) {
                error = QStringLiteral("%1 is an empty list. %2 skipped.").arg(e.key, refCap);
                return {};
            }
            for (Value const& v : e.value.arr) {
                if (v.kind != Value::Kind::Str) {
                    error = QStringLiteral("%1 must be text or a list of text. %2 skipped.").arg(e.key, refCap);
                    return {};
                }
                out.append(v.s);
            }
        } else {
            error = QStringLiteral("%1 must be text or a list of text. %2 skipped.").arg(e.key, refCap);
            return {};
        }
        return out;
    }

    void finishRule()
    {
        if (m_state != State::Rule)
            return;
        m_state = State::Ignore;
        RawRule const& raw = m_raw;
        Rule rule;
        rule.file = m_file;
        rule.line = raw.line;
        rule.index = raw.index;

        if (Entry const* e = raw.find(QStringLiteral("name"))) {
            if (e->value.kind == Value::Kind::Str && !e->value.s.trimmed().isEmpty() && !hasControl(e->value.s.trimmed()))
                rule.name = e->value.s.trimmed();
            else
                addProblem(e->line, Severity::Warning, QStringLiteral("name must be plain text in quotes; ignored."));
        }
        QString const ref = rule.name ? QStringLiteral("rule \"%1\"").arg(*rule.name) : QStringLiteral("rule %1").arg(rule.index);
        QString const refCap = rule.name ? QStringLiteral("Rule \"%1\"").arg(*rule.name) : QStringLiteral("Rule %1").arg(rule.index);

        for (Entry const& e : raw.entries) {
            if (!knownRuleKeys().contains(e.key)) {
                addProblem(e.line, Severity::Warning,
                    QStringLiteral("unknown key \"%1\" in %2, skipped.").arg(e.key, ref) + didYouMean(e.key, knownRuleKeys()));
            }
        }
        for (Dupe const& d : raw.dupes) {
            addProblem(d.line, Severity::Warning,
                QStringLiteral("\"%1\" is set twice in %2; the first one (line %3) is used.").arg(d.key, ref, QString::number(d.firstLine)));
        }

        // Match keys: a bad value skips the whole rule.
        bool anyMatch = false;
        for (QString const& key : matchKeys()) {
            Entry const* e = raw.find(key);
            if (!e)
                continue;
            anyMatch = true;
            QString error;
            QStringList items = matchStrings(*e, refCap, error);
            if (!error.isEmpty()) {
                addProblem(e->line, Severity::Error, error);
                return;
            }
            if (items.size() > kMaxPatternsPerKey) {
                addProblem(e->line, Severity::Warning,
                    QStringLiteral("%1 has more than %2 patterns; the rest are skipped.").arg(key).arg(kMaxPatternsPerKey));
                items.resize(kMaxPatternsPerKey);
            }
            QStringList clean;
            for (QString const& item : items) {
                if (charCount(item) > kMaxPatternChars) {
                    addProblem(e->line, Severity::Warning,
                        QStringLiteral("a %1 pattern is longer than %2 characters and was skipped.").arg(key).arg(kMaxPatternChars));
                    continue;
                }
                QString value;
                if (key == QLatin1String("host"))
                    value = checkHost(item, refCap, error);
                else if (key == QLatin1String("url"))
                    value = checkUrlPattern(item, refCap, error);
                else if (key == QLatin1String("folder") || key == QLatin1String("space"))
                    value = checkName(key, item, refCap, error);
                else if (key == QLatin1String("kind"))
                    value = checkKind(item, refCap, error);
                else
                    value = checkDownload(item, refCap, error);
                if (!error.isEmpty()) {
                    addProblem(e->line, Severity::Error, error);
                    return;
                }
                clean.append(value);
            }
            if (clean.isEmpty()) {
                addProblem(e->line, Severity::Error, QStringLiteral("%1 has no usable patterns. %2 skipped.").arg(key, refCap));
                return;
            }
            if (key == QLatin1String("host"))
                rule.host = clean;
            else if (key == QLatin1String("url"))
                rule.url = clean;
            else if (key == QLatin1String("folder"))
                rule.folder = clean;
            else if (key == QLatin1String("space"))
                rule.space = clean;
            else if (key == QLatin1String("kind"))
                rule.kind = clean;
            else
                rule.download = clean;
        }
        if (!anyMatch) {
            addProblem(rule.line, Severity::Error,
                QStringLiteral("%1 matches every tab; add host, url, folder, space or kind, or write host = \"*\" if you mean everything. Skipped.")
                    .arg(refCap));
            return;
        }

        // Action keys: a bad value skips only that key.
        enum class St { Absent, Valid, Invalid };
        St sleepSt = St::Absent;
        if (Entry const* e = raw.find(QStringLiteral("sleep"))) {
            if (e->value.kind != Value::Kind::Str) {
                sleepSt = St::Invalid;
                addProblem(e->line, Severity::Warning, QStringLiteral("sleep must be text in quotes, like \"doze\".") + kSkipped);
            } else {
                QString const t = asciiLower(e->value.s.trimmed());
                if (sleepLevels().contains(t)) {
                    sleepSt = St::Valid;
                    rule.sleep = t;
                } else {
                    sleepSt = St::Invalid;
                    addProblem(e->line, Severity::Warning,
                        QStringLiteral("sleep = \"%1\" isn't a level. Use always-awake, doze, freeze or unload.").arg(e->value.s.trimmed())
                            + kSkipped + didYouMean(e->value.s.trimmed(), sleepLevels()));
                }
            }
        }
        if (Entry const* e = raw.find(QStringLiteral("unload_after"))) {
            QString problem;
            qint64 ms = 0;
            if (e->value.kind == Value::Kind::Int) {
                problem = QStringLiteral("unload_after = %1 needs a unit, like \"%1m\".").arg(e->value.i);
            } else if (e->value.kind == Value::Kind::Str) {
                QString const t = e->value.s.trimmed();
                bool formatOk = false;
                if (allAsciiDigits(t))
                    problem = QStringLiteral("unload_after = \"%1\" needs a unit, like \"%1m\".").arg(t);
                else if (!parseDurationMs(t, ms, formatOk))
                    problem = formatOk
                        ? QStringLiteral("unload_after = \"%1\" is out of range. Use 1 minute to 7 days.").arg(t)
                        : QStringLiteral("unload_after = \"%1\" isn't a time. Use a number and m, h or d, like \"15m\", \"2h\" or \"1d\".").arg(t);
            } else {
                problem = QStringLiteral("unload_after must be text like \"15m\", \"2h\" or \"1d\".");
            }
            if (!problem.isEmpty()) {
                addProblem(e->line, Severity::Warning, problem + kSkipped);
            } else if (sleepSt == St::Valid && rule.sleep == QLatin1String("unload")) {
                rule.unloadAfter = e->value.s.trimmed();
                rule.unloadAfterMs = ms;
            } else if (sleepSt == St::Valid) {
                addProblem(e->line, Severity::Warning, QStringLiteral("unload_after only works with sleep = \"unload\"; ignored."));
            } else if (sleepSt == St::Absent) {
                addProblem(e->line, Severity::Warning,
                    QStringLiteral("unload_after only works with sleep = \"unload\" in the same rule; ignored."));
            }
        }
        if (Entry const* e = raw.find(QStringLiteral("open_in_space"))) {
            QString const t = e->value.kind == Value::Kind::Str ? e->value.s.trimmed() : QString();
            if (t.isEmpty() || hasControl(t))
                addProblem(e->line, Severity::Warning, QStringLiteral("open_in_space must be a Space name in quotes.") + kSkipped);
            else
                rule.openInSpace = t;
        }
        if (Entry const* e = raw.find(QStringLiteral("rewrite"))) {
            QString const problem = rewriteProblem(e->value);
            if (!problem.isEmpty())
                addProblem(e->line, Severity::Warning, problem);
            else
                rule.rewrite = e->value.s.trimmed();
        }
        if (Entry const* e = raw.find(QStringLiteral("download_to"))) {
            QString const t = e->value.kind == Value::Kind::Str ? e->value.s.trimmed() : QString();
            if (!downloadToValid(t)) {
                addProblem(e->line, Severity::Warning,
                    QStringLiteral("download_to must be a folder in your home, like \"~/Documents/Papers\".") + kSkipped);
            } else if (m_homeDir.isEmpty()) {
                addProblem(e->line, Severity::Warning,
                    QStringLiteral("download_to couldn't be verified because your home folder isn't set.") + kSkipped);
            } else if (!downloadToDirectorySafe(t, m_homeDir)) {
                addProblem(e->line, Severity::Warning,
                    QStringLiteral("download_to must not point through a symbolic link or non-folder.") + kSkipped);
            } else {
                rule.downloadTo = t;
            }
        }
        St onSt = St::Absent;
        QString onValue;
        Entry const* onEntry = raw.find(QStringLiteral("on"));
        if (onEntry) {
            if (onEntry->value.kind != Value::Kind::Str) {
                onSt = St::Invalid;
                addProblem(onEntry->line, Severity::Warning, QStringLiteral("on must be text in quotes, like \"download-finished\".") + kSkipped);
            } else {
                QString const t = asciiLower(onEntry->value.s.trimmed());
                if (runEvents().contains(t)) {
                    onSt = St::Valid;
                    onValue = t;
                } else {
                    onSt = St::Invalid;
                    addProblem(onEntry->line, Severity::Warning,
                        QStringLiteral("on = \"%1\" isn't an event. Use page-loaded, tab-opened, tab-slept, tab-woke or download-finished.")
                                .arg(onEntry->value.s.trimmed())
                            + kSkipped + didYouMean(onEntry->value.s.trimmed(), runEvents()));
                }
            }
        }
        St runSt = St::Absent;
        QStringList argv;
        if (Entry const* e = raw.find(QStringLiteral("run"))) {
            bool ok = e->value.kind == Value::Kind::Arr && !e->value.arr.isEmpty() && e->value.arr.size() <= kMaxPatternsPerKey;
            if (ok) {
                for (Value const& v : e->value.arr) {
                    if (v.kind != Value::Kind::Str || hasControl(v.s) || charCount(v.s) > kMaxPatternChars) {
                        ok = false;
                        break;
                    }
                    argv.append(v.s);
                }
            }
            if (ok) {
                static QRegularExpression const allowed(QStringLiteral("\\{(url|host|title|file|space|folder|kind)\\}"));
                for (auto arg : std::as_const(argv)) {
                    arg.remove(allowed);
                    if (arg.contains('{') || arg.contains('}'))
                        ok = false;
                }
                static QStringList const interpreters { "sh", "bash", "dash", "zsh", "fish", "python", "python3", "env" };
                auto const program = argv.first().trimmed();
                if (program.isEmpty() || program.contains('{') || interpreters.contains(program.section('/', -1)))
                    ok = false;
            }
            if (!ok) {
                runSt = St::Invalid;
                addProblem(e->line, Severity::Warning,
                    QStringLiteral("run must be a list of words, like [\"notify-send\", \"Saved\", \"{file}\"].") + kSkipped);
            } else {
                runSt = St::Valid;
                argv[0] = argv.first().trimmed();
                if (onSt == St::Valid) {
                    rule.run = argv;
                    rule.on = onValue;
                } else if (onSt == St::Absent) {
                    addProblem(e->line, Severity::Warning,
                        QStringLiteral("run needs on = \"...\" in the same rule: page-loaded, tab-opened, tab-slept, tab-woke or download-finished.")
                            + kSkipped);
                }
            }
        }
        if (onSt == St::Valid && runSt == St::Absent)
            addProblem(onEntry->line, Severity::Warning, QStringLiteral("on only works with run in the same rule; ignored."));

        bool anyAction = false;
        for (QString const& key : { QStringLiteral("sleep"), QStringLiteral("unload_after"), QStringLiteral("open_in_space"),
                 QStringLiteral("rewrite"), QStringLiteral("download_to"), QStringLiteral("run"), QStringLiteral("on") }) {
            if (raw.find(key))
                anyAction = true;
        }
        if (!anyAction) {
            addProblem(rule.line, Severity::Warning,
                QStringLiteral("%1 doesn't do anything: add sleep, open_in_space, rewrite, download_to or run.").arg(refCap));
        }
        m_rules.append(std::move(rule));
    }

    QVector<U32> m_lines;
    QString m_file;
    QString m_homeDir;
    int m_li { 0 };
    size_t m_ci { 0 };
    int m_listOpenLine { 0 };
    int m_listOpenCol { 0 };
    std::optional<SyntaxError> m_error;
    State m_state { State::Top };
    RawRule m_raw;
    int m_ruleCounter { 0 };
    bool m_limitWarned { false };
    int m_version { kKnownVersion };
    int m_versionLine { 0 };
    QVector<Rule> m_rules;
    QVector<Problem> m_problems;
};

// ---- never-applies detection ----

QString stripStar(QString const& host)
{
    return host.startsWith(QStringLiteral("*.")) ? host.mid(2) : host;
}

template<typename Fn>
bool keyCovers(std::optional<QStringList> const& e, std::optional<QStringList> const& r, Fn covers)
{
    if (!e)
        return true;
    if (!r)
        return false;
    for (QString const& rv : *r) {
        bool any = false;
        for (QString const& ev : *e) {
            if (covers(ev, rv)) {
                any = true;
                break;
            }
        }
        if (!any)
            return false;
    }
    return true;
}

// Best effort: does every target `r` matches also match `e`?
bool covers(Rule const& e, Rule const& r)
{
    bool const hostOk = (e.host && e.host->contains(QStringLiteral("*")))
        || keyCovers(e.host, r.host, [](QString const& ev, QString const& rv) {
               if (ev == QLatin1String("*"))
                   return true;
               if (rv == QLatin1String("*"))
                   return false;
               QString const eb = stripStar(ev);
               QString const rb = stripStar(rv);
               return rb == eb || rb.endsWith(QLatin1Char('.') + eb);
           });
    if (!hostOk)
        return false;
    if (!keyCovers(e.url, r.url, [](QString const& ev, QString const& rv) { return globMatch(ev, rv); }))
        return false;
    if (!keyCovers(e.folder, r.folder, [](QString const& ev, QString const& rv) {
            return ev == QLatin1String("*") || equalsIgnoreCase(ev, rv);
        }))
        return false;
    if (!keyCovers(e.space, r.space, [](QString const& ev, QString const& rv) { return equalsIgnoreCase(ev, rv); }))
        return false;
    if (!keyCovers(e.kind, r.kind, [](QString const& ev, QString const& rv) { return ev == rv; }))
        return false;
    return keyCovers(e.download, r.download, [](QString const& ev, QString const& rv) { return ev == rv; });
}

struct ActionRef {
    QString key;
    QString event;
};

QVector<ActionRef> actionsOf(Rule const& r)
{
    QVector<ActionRef> out;
    if (!r.sleep.isEmpty())
        out.append({ QStringLiteral("sleep"), {} });
    if (!r.openInSpace.isEmpty())
        out.append({ QStringLiteral("open_in_space"), {} });
    if (!r.rewrite.isEmpty())
        out.append({ QStringLiteral("rewrite"), {} });
    if (!r.downloadTo.isEmpty())
        out.append({ QStringLiteral("download_to"), {} });
    if (r.hasRun())
        out.append({ QStringLiteral("run"), r.on });
    return out;
}

void computeNeverApplies(QVector<Rule>& rules)
{
    for (qsizetype i = 0; i < rules.size(); ++i) {
        Rule& r = rules[i];
        r.neverApplies.clear();
        for (ActionRef const& a : actionsOf(r)) {
            for (qsizetype j = 0; j < i; ++j) {
                Rule const& e = rules.at(j);
                if (e.setsKey(a.key, a.event) && covers(e, r)) {
                    r.neverApplies.append(NeverApplies { a.key, a.event, e.label(), e.file, e.line });
                    break;
                }
            }
        }
    }
}

bool matchesNormalized(Rule const& rule, QString const& nurl, QString const& host, Target const& target)
{
    if (rule.download) {
        QString const ext = asciiLower(target.downloadExt.trimmed());
        QString const mime = asciiLower(target.downloadMime.trimmed());
        if (ext.isEmpty() && mime.isEmpty())
            return false;
        bool any = false;
        for (QString const& d : *rule.download) {
            if ((!ext.isEmpty() && d == ext) || (!mime.isEmpty() && d == mime))
                any = true;
        }
        if (!any)
            return false;
    }
    if (rule.host) {
        if (host.isEmpty())
            return false;
        bool any = false;
        for (QString const& p : *rule.host) {
            if (hostMatches(p, host))
                any = true;
        }
        if (!any)
            return false;
    }
    if (rule.url) {
        if (nurl.isEmpty())
            return false;
        bool any = false;
        for (QString const& p : *rule.url) {
            if (globMatch(p, nurl))
                any = true;
        }
        if (!any)
            return false;
    }
    if (rule.folder) {
        if (target.folders.isEmpty())
            return false;
        bool any = false;
        for (QString const& p : *rule.folder) {
            if (p == QLatin1String("*")) {
                any = true;
                continue;
            }
            for (QString const& f : target.folders) {
                if (equalsIgnoreCase(p, f))
                    any = true;
            }
        }
        if (!any)
            return false;
    }
    if (rule.space) {
        if (target.spaceName.isEmpty() && target.spaceId.isEmpty())
            return false;
        bool any = false;
        for (QString const& p : *rule.space) {
            if ((!target.spaceName.isEmpty() && equalsIgnoreCase(p, target.spaceName))
                || (!target.spaceId.isEmpty() && equalsIgnoreCase(p, target.spaceId)))
                any = true;
        }
        if (!any)
            return false;
    }
    if (rule.kind) {
        QString const k = asciiLower(target.kind.trimmed());
        if (k.isEmpty() || !rule.kind->contains(k))
            return false;
    }
    return true;
}

Decision decide(Rule const& r, qsizetype index, QString const& key, QString const& event)
{
    Decision d;
    d.key = key;
    d.event = event;
    d.matched = true;
    d.later = isLaterKey(key);
    d.ruleLabel = r.label();
    d.ruleFile = r.file;
    d.ruleLine = r.line;
    d.ruleIndex = static_cast<int>(index);
    if (key == QLatin1String("sleep")) {
        d.value = r.sleep;
        d.unloadAfter = r.unloadAfter;
        d.unloadAfterMs = r.unloadAfterMs;
    } else if (key == QLatin1String("open_in_space")) {
        d.value = r.openInSpace;
    } else if (key == QLatin1String("rewrite")) {
        d.value = r.rewrite;
    } else if (key == QLatin1String("download_to")) {
        d.value = r.downloadTo;
    } else if (key == QLatin1String("run")) {
        d.value = r.run.value(0);
    }
    return d;
}

QJsonArray toArray(QStringList const& list)
{
    QJsonArray out;
    for (QString const& s : list)
        out.append(s);
    return out;
}

}

// ---- Rule ----

QString Rule::label() const
{
    return name ? *name : QStringLiteral("Rule %1").arg(index);
}

QStringList Rule::laterActions() const
{
    QStringList out;
    if (!openInSpace.isEmpty())
        out.append(QStringLiteral("open_in_space"));
    if (!rewrite.isEmpty())
        out.append(QStringLiteral("rewrite"));
    if (!downloadTo.isEmpty())
        out.append(QStringLiteral("download_to"));
    if (hasRun())
        out.append(QStringLiteral("run"));
    return out;
}

bool Rule::setsKey(QString const& key, QString const& event) const
{
    if (key == QLatin1String("sleep"))
        return !sleep.isEmpty();
    if (key == QLatin1String("open_in_space"))
        return !openInSpace.isEmpty();
    if (key == QLatin1String("rewrite"))
        return !rewrite.isEmpty();
    if (key == QLatin1String("download_to"))
        return !downloadTo.isEmpty();
    if (key == QLatin1String("run"))
        return hasRun() && (event.isEmpty() || on == event);
    return false;
}

// ---- public helpers ----

QStringList actionKeys()
{
    return { QStringLiteral("sleep"), QStringLiteral("open_in_space"), QStringLiteral("rewrite"), QStringLiteral("download_to"),
        QStringLiteral("run") };
}

QStringList runEvents()
{
    return { QStringLiteral("page-loaded"), QStringLiteral("tab-opened"), QStringLiteral("tab-slept"), QStringLiteral("tab-woke"),
        QStringLiteral("download-finished") };
}

bool isLaterKey(QString const& key)
{
    return key != QLatin1String("sleep");
}

QString severityToString(Severity severity)
{
    return severity == Severity::Error ? QStringLiteral("error") : QStringLiteral("warning");
}

QString normalizeUrl(QString const& url, QString* hostOut)
{
    return normalizeUrlImpl(url, /*pattern=*/false, hostOut);
}

namespace {

bool rawGlobMatch(QString const& pattern, QString const& text)
{
    qsizetype p = 0;
    qsizetype t = 0;
    qsizetype star = -1;
    qsizetype mark = 0;
    qsizetype const pn = pattern.size();
    qsizetype const tn = text.size();
    while (t < tn) {
        if (p < pn && pattern.at(p) == QLatin1Char('*')) {
            star = p++;
            mark = t;
        } else if (p < pn && pattern.at(p) == text.at(t)) {
            ++p;
            ++t;
        } else if (star >= 0) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pn && pattern.at(p) == QLatin1Char('*'))
        ++p;
    return p == pn;
}

void splitUrlForGlob(QString const& s, qsizetype sepIdx, QString& scheme, QString& authority, QString& tail)
{
    scheme = s.left(sepIdx);
    qsizetype const authStart = sepIdx + 3;
    qsizetype authEnd = s.size();
    for (qsizetype k = authStart; k < s.size(); ++k) {
        QChar const c = s.at(k);
        if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
            authEnd = k;
            break;
        }
    }
    authority = s.mid(authStart, authEnd - authStart);
    tail = s.mid(authEnd);
}

void splitAuthorityHostPort(QString const& auth, QString& host, QString& port)
{
    host.clear();
    port.clear();
    if (auth.startsWith(QLatin1Char('['))) {
        qsizetype const close = auth.indexOf(QLatin1Char(']'));
        if (close < 0) {
            host = auth;
            return;
        }
        host = auth.left(close + 1);
        QString const after = auth.mid(close + 1);
        if (after.startsWith(QLatin1Char(':')))
            port = after.mid(1);
        return;
    }
    qsizetype const colon = auth.indexOf(QLatin1Char(':'));
    if (colon >= 0) {
        host = auth.left(colon);
        port = auth.mid(colon + 1);
    } else {
        host = auth;
    }
}

bool matchHostGlob(QString const& pHost, QString const& tHost)
{
    if (tHost.isEmpty())
        return false;
    if (pHost == QLatin1String("*"))
        return true;
    // Trailing `*` on a host pattern (e.g. `bank.test*` or `*.bank.test*`) must NEVER
    // allow suffix-extended domain labels such as `bank.test.evil.test`.
    // Explicit single-TLD wildcards (`bank.*`) match one label without crossing `.`.
    if (pHost.endsWith(QLatin1Char('*'))) {
        QString const prefix = pHost.left(pHost.size() - 1);
        if (prefix.isEmpty())
            return true;
        if (prefix.endsWith(QLatin1Char('.'))) {
            qsizetype const lastDot = tHost.lastIndexOf(QLatin1Char('.'));
            if (lastDot < 0 || lastDot + 1 >= tHost.size())
                return false;
            return rawGlobMatch(prefix, tHost.left(lastDot + 1));
        }
        return rawGlobMatch(prefix, tHost);
    }
    return rawGlobMatch(pHost, tHost);
}

}

bool globMatch(QString const& pattern, QString const& text)
{
    // PREFIX-03: Structured (scheme, host, port, tail) URL glob matching.
    // Host and port are parsed and matched independently so `*` in a host pattern can NEVER
    // cross '/', '?', '#', ':', or '@', and a trailing host `*` (e.g. `https://bank.test*`)
    // never matches a suffix-extended domain like `https://bank.test.evil.test/`.
    qsizetype const pSep = pattern.indexOf(QStringLiteral("://"));
    if (pSep < 0)
        return rawGlobMatch(pattern, text);
    qsizetype const tSep = text.indexOf(QStringLiteral("://"));
    if (tSep < 0)
        return false;

    QString pScheme, pAuth, pTail;
    QString tScheme, tAuth, tTail;
    splitUrlForGlob(pattern, pSep, pScheme, pAuth, pTail);
    splitUrlForGlob(text, tSep, tScheme, tAuth, tTail);

    if (!rawGlobMatch(pScheme, tScheme))
        return false;
    if (tAuth.isEmpty())
        return false;
    if (tAuth.contains(QLatin1Char('@')) && !pAuth.contains(QLatin1Char('@')))
        return false;

    QString pHost, pPort;
    QString tHost, tPort;
    splitAuthorityHostPort(pAuth, pHost, pPort);
    splitAuthorityHostPort(tAuth, tHost, tPort);

    if (!matchHostGlob(pHost, tHost))
        return false;

    bool const terminalHostWild = pPort.isEmpty() && pTail.isEmpty() && pHost.endsWith(QLatin1Char('*'));
    if (terminalHostWild) {
        // e.g. `https://*` or `https://bank.test*` (with no explicit port or path) covers
        // any port and any path on the matched host.
        return true;
    }

    if (pPort.isEmpty()) {
        if (!tPort.isEmpty())
            return false;
    } else if (!rawGlobMatch(pPort, tPort)) {
        return false;
    }

    if (pTail.isEmpty() && pPort.endsWith(QLatin1Char('*')))
        return true;
    return rawGlobMatch(pTail, tTail);
}

bool downloadToDirectorySafe(QString const& downloadTo, QString const& homeDir)
{
    QString const t = downloadTo.trimmed();
    if (!downloadToValid(t) || homeDir.isEmpty())
        return false;
    QString const rel = t.mid(2); // strip leading "~/"
    QByteArray const homeBytes = QFile::encodeName(homeDir);
    int curFd = ::open(homeBytes.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (curFd < 0)
        return errno == ENOENT;

    for (QString const& comp : rel.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        QByteArray const compBytes = QFile::encodeName(comp);
        int const nextFd = ::openat(curFd, compBytes.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (nextFd < 0) {
            int const err = errno;
            ::close(curFd);
            return err == ENOENT;
        }
        ::close(curFd);
        curFd = nextFd;
    }
    ::close(curFd);
    return true;
}

bool hostMatches(QString const& pattern, QString const& host)
{
    QString h = asciiLower(host);
    while (h.endsWith(QLatin1Char('.')))
        h.chop(1);
    if (h.isEmpty())
        return false;
    if (pattern == QLatin1String("*"))
        return true;
    QString const base = stripStar(pattern);
    return h == base || h.endsWith(QLatin1Char('.') + base);
}

int editDistance(QString const& a, QString const& b)
{
    U32 const x = a.toStdU32String();
    U32 const y = b.toStdU32String();
    QVector<int> prev(static_cast<qsizetype>(y.size() + 1));
    QVector<int> curr(static_cast<qsizetype>(y.size() + 1));
    for (size_t j = 0; j <= y.size(); ++j)
        prev[j] = static_cast<int>(j);
    for (size_t i = 1; i <= x.size(); ++i) {
        curr[0] = static_cast<int>(i);
        for (size_t j = 1; j <= y.size(); ++j) {
            int const cost = x[i - 1] == y[j - 1] ? 0 : 1;
            curr[j] = std::min({ prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + cost });
        }
        std::swap(prev, curr);
    }
    return prev[static_cast<qsizetype>(y.size())];
}

QString suggest(QString const& word, QStringList const& choices)
{
    QString const lw = asciiLower(word);
    int best = std::numeric_limits<int>::max();
    QString bestChoice;
    for (QString const& c : choices) {
        int const d = editDistance(lw, c);
        if (d < best) {
            best = d;
            bestChoice = c;
        }
    }
    if (bestChoice.isEmpty() || best > 2 || best * 2 > charCount(word) || bestChoice == word)
        return {};
    return bestChoice;
}

// ---- parse / combine / evaluate ----

FileResult parseFile(QByteArray const& rawBytes, QString const& fileName, QString const& homeDir)
{
    QByteArray bytes = rawBytes;
    bool truncated = false;
    if (bytes.size() > kMaxFileBytes) {
        qsizetype const cut = bytes.lastIndexOf('\n', kMaxFileBytes - 1);
        bytes = cut >= 0 ? bytes.left(cut + 1) : bytes.left(kMaxFileBytes);
        truncated = true;
    }
    qsizetype const bad = firstInvalidUtf8(bytes);
    if (bad >= 0) {
        int line = 1;
        qsizetype lineStart = 0;
        for (qsizetype k = 0; k < bad; ++k) {
            if (bytes.at(k) == '\n') {
                ++line;
                lineStart = k + 1;
            }
        }
        int column = 1;
        for (qsizetype k = lineStart; k < bad; ++k) {
            if ((static_cast<unsigned char>(bytes.at(k)) & 0xC0) != 0x80)
                ++column;
        }
        FileResult out;
        out.file = fileName;
        out.ok = false;
        out.error = SyntaxError { line, column, QStringLiteral("this file isn't UTF-8 text") };
        return out;
    }
    // ConvertInitialBom keeps a leading U+FEFF in the text; the one strip below matches Rust's
    // strip_prefix('\u{feff}'), so a second BOM stays and is an error in both.
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom);
    QString text = decoder.decode(bytes);
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    QVector<U32> lines;
    for (QString line : text.split(QLatin1Char('\n'))) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        lines.append(line.toStdU32String());
    }
    QString resolvedHome = homeDir;
    if (resolvedHome.isEmpty()) {
        QByteArray const envHome = qgetenv("HOME");
        resolvedHome = !envHome.isEmpty() ? QFile::decodeName(envHome) : QDir::homePath();
    }
    Parser parser(std::move(lines), fileName, std::move(resolvedHome));
    if (truncated)
        parser.addProblem(0, Severity::Warning, QStringLiteral("this file is larger than 256 KiB; only the first 256 KiB were read."));
    return parser.run();
}

RuleSet combine(QVector<FileResult> files)
{
    RuleSet out;
    bool capped = false;
    for (FileResult const& f : files) {
        for (Problem const& p : f.problems)
            out.problems.append(p);
    }
    for (FileResult const& f : files) {
        for (Rule const& r : f.rules) {
            if (out.rules.size() >= kMaxRules) {
                if (!capped) {
                    out.problems.append(Problem { r.file, r.line, Severity::Warning,
                        QStringLiteral("more than 1000 rules in all; the rest are skipped.") });
                    capped = true;
                }
                continue;
            }
            out.rules.append(r);
        }
    }
    computeNeverApplies(out.rules);
    out.files = std::move(files);
    return out;
}

bool ruleMatches(Rule const& rule, Target const& target)
{
    QString host;
    QString const nurl = normalizeUrl(target.url, &host);
    return matchesNormalized(rule, nurl, host, target);
}

QVector<Decision> evaluate(QVector<Rule> const& rules, Target const& target)
{
    QString host;
    QString const nurl = normalizeUrl(target.url, &host);
    QVector<Decision> out;
    for (QString const& key : actionKeys()) {
        if (key == QLatin1String("run"))
            continue;
        Decision d;
        d.key = key;
        d.later = isLaterKey(key);
        for (qsizetype i = 0; i < rules.size(); ++i) {
            Rule const& r = rules.at(i);
            if (r.setsKey(key) && matchesNormalized(r, nurl, host, target)) {
                d = decide(r, i, key, {});
                break;
            }
        }
        out.append(d);
    }
    bool anyRun = false;
    for (QString const& event : runEvents()) {
        for (qsizetype i = 0; i < rules.size(); ++i) {
            Rule const& r = rules.at(i);
            if (r.hasRun() && r.on == event && matchesNormalized(r, nurl, host, target)) {
                out.append(decide(r, i, QStringLiteral("run"), event));
                anyRun = true;
                break;
            }
        }
    }
    if (!anyRun) {
        Decision d;
        d.key = QStringLiteral("run");
        d.later = true;
        out.append(d);
    }
    return out;
}

// ---- JSON ----

QJsonObject ruleToJson(Rule const& r)
{
    QJsonObject o;
    o.insert(QStringLiteral("file"), r.file);
    o.insert(QStringLiteral("line"), r.line);
    o.insert(QStringLiteral("index"), r.index);
    o.insert(QStringLiteral("name"), r.name ? QJsonValue(*r.name) : QJsonValue(QJsonValue::Null));
    o.insert(QStringLiteral("label"), r.label());
    QJsonObject match;
    auto put = [&](char const* key, std::optional<QStringList> const& v) {
        if (v)
            match.insert(QLatin1String(key), toArray(*v));
    };
    put("host", r.host);
    put("url", r.url);
    put("folder", r.folder);
    put("space", r.space);
    put("kind", r.kind);
    put("download", r.download);
    o.insert(QStringLiteral("match"), match);
    QJsonObject actions;
    if (!r.sleep.isEmpty())
        actions.insert(QStringLiteral("sleep"), r.sleep);
    if (!r.unloadAfter.isEmpty()) {
        actions.insert(QStringLiteral("unload_after"), r.unloadAfter);
        actions.insert(QStringLiteral("unload_after_ms"), r.unloadAfterMs);
    }
    if (!r.openInSpace.isEmpty())
        actions.insert(QStringLiteral("open_in_space"), r.openInSpace);
    if (!r.rewrite.isEmpty())
        actions.insert(QStringLiteral("rewrite"), r.rewrite);
    if (!r.downloadTo.isEmpty())
        actions.insert(QStringLiteral("download_to"), r.downloadTo);
    if (r.hasRun()) {
        actions.insert(QStringLiteral("run"), toArray(r.run));
        actions.insert(QStringLiteral("on"), r.on);
    }
    o.insert(QStringLiteral("actions"), actions);
    o.insert(QStringLiteral("later"), toArray(r.laterActions()));
    QJsonArray never;
    for (NeverApplies const& n : r.neverApplies) {
        QJsonObject e;
        e.insert(QStringLiteral("key"), n.key);
        if (!n.event.isEmpty())
            e.insert(QStringLiteral("event"), n.event);
        e.insert(QStringLiteral("winner"), n.winnerLabel);
        e.insert(QStringLiteral("winner_file"), n.winnerFile);
        e.insert(QStringLiteral("winner_line"), n.winnerLine);
        never.append(e);
    }
    o.insert(QStringLiteral("never_applies"), never);
    return o;
}

QJsonObject toJson(RuleSet const& set)
{
    QJsonArray files;
    for (FileResult const& f : set.files) {
        QJsonObject o;
        o.insert(QStringLiteral("file"), f.file);
        o.insert(QStringLiteral("ok"), f.ok);
        o.insert(QStringLiteral("version"), f.version);
        o.insert(QStringLiteral("rules"), f.rules.size());
        if (f.ok) {
            o.insert(QStringLiteral("error"), QJsonValue(QJsonValue::Null));
        } else {
            QJsonObject e;
            e.insert(QStringLiteral("line"), f.error.line);
            e.insert(QStringLiteral("column"), f.error.column);
            e.insert(QStringLiteral("message"), f.error.message);
            o.insert(QStringLiteral("error"), e);
        }
        files.append(o);
    }
    QJsonArray rules;
    for (Rule const& r : set.rules)
        rules.append(ruleToJson(r));
    QJsonArray problems;
    for (Problem const& p : set.problems) {
        QJsonObject o;
        o.insert(QStringLiteral("file"), p.file);
        o.insert(QStringLiteral("line"), p.line);
        o.insert(QStringLiteral("severity"), severityToString(p.severity));
        o.insert(QStringLiteral("message"), p.message);
        problems.append(o);
    }
    QJsonObject out;
    out.insert(QStringLiteral("files"), files);
    out.insert(QStringLiteral("rules"), rules);
    out.insert(QStringLiteral("problems"), problems);
    return out;
}

QJsonObject evaluationToJson(QVector<Decision> const& decisions)
{
    QJsonArray list;
    for (Decision const& d : decisions) {
        QJsonObject o;
        o.insert(QStringLiteral("key"), d.key);
        if (!d.event.isEmpty())
            o.insert(QStringLiteral("event"), d.event);
        o.insert(QStringLiteral("matched"), d.matched);
        o.insert(QStringLiteral("later"), d.later);
        if (d.matched) {
            o.insert(QStringLiteral("value"), d.value);
            if (!d.unloadAfter.isEmpty()) {
                o.insert(QStringLiteral("unload_after"), d.unloadAfter);
                o.insert(QStringLiteral("unload_after_ms"), d.unloadAfterMs);
            }
            o.insert(QStringLiteral("rule"), d.ruleLabel);
            o.insert(QStringLiteral("file"), d.ruleFile);
            o.insert(QStringLiteral("line"), d.ruleLine);
        }
        list.append(o);
    }
    QJsonObject out;
    out.insert(QStringLiteral("decisions"), list);
    return out;
}

}
