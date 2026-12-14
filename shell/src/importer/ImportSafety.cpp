#include "importer/ImportSafety.h"

#include "model/UrlDisplayParts.h"

#include <QChar>
#include <QUrl>

namespace Ravel {

namespace {

bool isControlOrSpaceForUrl(QChar ch)
{
    ushort const u = ch.unicode();
    if (u <= 0x1F || (u >= 0x7F && u <= 0x9F))
        return true;
    return ch.isSpace();
}

bool isStrippedTitleCodePoint(char32_t cp)
{
    if (cp <= 0x1F)
        return true;
    if (cp >= 0x7F && cp <= 0x9F)
        return true;
    if (cp == 0x061C)
        return true;
    if (cp >= 0x200B && cp <= 0x200F)
        return true;
    if (cp == 0x2028 || cp == 0x2029)
        return true;
    if (cp >= 0x202A && cp <= 0x202E)
        return true;
    if (cp >= 0x2060 && cp <= 0x2064)
        return true;
    if (cp >= 0x2066 && cp <= 0x2069)
        return true;
    if (cp == 0xFEFF)
        return true;
    if (cp >= 0xE0000 && cp <= 0xE007F)
        return true;
    if (QChar::category(cp) == QChar::Other_Format)
        return true;
    return false;
}

void appendCodePoint(QString& out, char32_t cp)
{
    if (cp <= 0xFFFF) {
        out.append(QChar(static_cast<ushort>(cp)));
    } else {
        out.append(QChar::highSurrogate(cp));
        out.append(QChar::lowSurrogate(cp));
    }
}

QVector<char32_t> cleanTitleCodePoints(QString const& raw)
{
    QVector<char32_t> cps;
    cps.reserve(raw.size());

    bool prevWasSpace = true; // trims leading spaces automatically
    qsizetype const n = raw.size();
    for (qsizetype i = 0; i < n; ++i) {
        char32_t cp = raw.at(i).unicode();
        if (QChar::isHighSurrogate(cp) && i + 1 < n && QChar::isLowSurrogate(raw.at(i + 1).unicode())) {
            cp = QChar::surrogateToUcs4(static_cast<ushort>(cp), raw.at(i + 1).unicode());
            ++i;
        } else if (QChar::isHighSurrogate(cp) || QChar::isLowSurrogate(cp)) {
            // Unpaired surrogate: drop safely.
            continue;
        }

        if (cp == '\t' || cp == '\r' || cp == '\n' || cp == ' ' || QChar::isSpace(cp)) {
            if (!prevWasSpace) {
                cps.append(' ');
                prevWasSpace = true;
            }
            continue;
        }

        if (isStrippedTitleCodePoint(cp))
            continue;

        cps.append(cp);
        prevWasSpace = false;
    }

    while (!cps.isEmpty() && cps.last() == ' ')
        cps.removeLast();

    return cps;
}

QString truncateCodePointsTrailingEllipsis(QVector<char32_t> const& cps, int maxCodePoints)
{
    if (maxCodePoints <= 0 || cps.isEmpty())
        return {};
    if (cps.size() <= maxCodePoints) {
        QString out;
        out.reserve(cps.size());
        for (char32_t cp : cps)
            appendCodePoint(out, cp);
        return out;
    }

    int keep = maxCodePoints - 1;
    while (keep > 0 && cps.at(keep - 1) == ' ')
        --keep;

    QString out;
    out.reserve(keep + 1);
    for (int i = 0; i < keep; ++i)
        appendCodePoint(out, cps.at(i));
    out.append(QChar(0x2026));
    return out;
}

QString truncateCodePointsLeadingEllipsis(QVector<char32_t> const& cps, int maxCodePoints)
{
    if (maxCodePoints <= 0 || cps.isEmpty())
        return {};
    if (cps.size() <= maxCodePoints) {
        QString out;
        out.reserve(cps.size());
        for (char32_t cp : cps)
            appendCodePoint(out, cp);
        return out;
    }

    int start = static_cast<int>(cps.size()) - (maxCodePoints - 1);
    while (start < cps.size() && cps.at(start) == ' ')
        ++start;

    QString out;
    out.reserve(maxCodePoints);
    out.append(QChar(0x2026));
    for (int i = start; i < cps.size(); ++i)
        appendCodePoint(out, cps.at(i));
    return out;
}

} // namespace

UrlSanitizeResult sanitizeImportUrl(QString const& raw)
{
    UrlSanitizeResult res;
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > ImportLimits::kMaxUrlChars) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }

    for (QChar const ch : trimmed) {
        if (isControlOrSpaceForUrl(ch)) {
            res.status = UrlSanitizeStatus::Unsafe;
            return res;
        }
    }

    // Reject backslash authority confusion (e.g. https://evil.test\@bank.test or https:\\evil.test)
    // before normalizing special-scheme separators.
    qsizetype const colonIdx = trimmed.indexOf(QLatin1Char(':'));
    if (colonIdx <= 0) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }
    QString const rawScheme = trimmed.left(colonIdx).toLower();
    if (rawScheme != QStringLiteral("http") && rawScheme != QStringLiteral("https")) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }
    if (!trimmed.mid(colonIdx).startsWith(QStringLiteral("://"))) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }

    // Inspect raw authority (between "://" and first '/', '?', or '#').
    qsizetype const authStart = colonIdx + 3;
    qsizetype authEnd = trimmed.size();
    for (qsizetype i = authStart; i < trimmed.size(); ++i) {
        QChar const c = trimmed.at(i);
        if (c == QLatin1Char('/') || c == QLatin1Char('?') || c == QLatin1Char('#')) {
            authEnd = i;
            break;
        }
    }
    QString const rawAuthority = trimmed.mid(authStart, authEnd - authStart);
    if (rawAuthority.contains(QLatin1Char('\\'))) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }

    QString const normalized = normalize_special_scheme_url(trimmed);
    QUrl u(normalized, QUrl::StrictMode);
    if (!u.isValid() || u.isRelative()) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }

    QString const scheme = u.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }

    if (!internal_page_for_url(normalized).isEmpty()) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }

    // Credentials check: reject any userinfo (including bare '@').
    if (!u.userName().isEmpty() || !u.password().isEmpty() || !u.userInfo().isEmpty()
        || rawAuthority.contains(QLatin1Char('@'))) {
        res.status = UrlSanitizeStatus::Credentialed;
        return res;
    }

    QString const hostDecoded = u.host(QUrl::FullyDecoded);
    if (hostDecoded.isEmpty()) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }
    for (QChar const ch : hostDecoded) {
        if (ch.isSpace() || ch == QLatin1Char('%') || ch == QLatin1Char('\\') || isControlOrSpaceForUrl(ch)) {
            res.status = UrlSanitizeStatus::Unsafe;
            return res;
        }
    }
    // IPv6 literals contain ':' and are validated by QUrl::StrictMode; non-IPv6 hosts must pass IDN ACE encoding.
    if (!hostDecoded.contains(QLatin1Char(':'))) {
        QByteArray const aceHost = QUrl::toAce(hostDecoded);
        if (aceHost.isEmpty()) {
            res.status = UrlSanitizeStatus::Unsafe;
            return res;
        }
    }

    u.setScheme(scheme);
    u.setHost(hostDecoded.toLower());

    QString const encoded = u.toString(QUrl::FullyEncoded);
    if (encoded.isEmpty() || encoded.size() > ImportLimits::kMaxUrlChars) {
        res.status = UrlSanitizeStatus::Unsafe;
        return res;
    }

    res.status = UrlSanitizeStatus::Ok;
    res.url = encoded;
    return res;
}

std::optional<QString> sanitizeImportUrlCounting(QString const& raw, ImportCounts& counts)
{
    UrlSanitizeResult const res = sanitizeImportUrl(raw);
    if (res.status == UrlSanitizeStatus::Ok)
        return res.url;
    if (res.status == UrlSanitizeStatus::Credentialed)
        ++counts.skippedCredentialed;
    else
        ++counts.skippedUnsafe;
    return std::nullopt;
}

QString importDedupKey(QString const& url)
{
    QString const trimmed = url.trimmed();
    QUrl const u(trimmed, QUrl::StrictMode);
    if (!u.isValid())
        return trimmed;

    QString const scheme = u.scheme().toLower();
    QByteArray const ace = QUrl::toAce(u.host(QUrl::FullyDecoded)).toLower();
    QString const host = ace.isEmpty() ? u.host().toLower() : QString::fromLatin1(ace);

    int port = u.port(-1);
    if ((scheme == QStringLiteral("http") && port == 80)
        || (scheme == QStringLiteral("https") && port == 443)) {
        port = -1;
    }

    QString path = u.path(QUrl::FullyEncoded);
    if (path.isEmpty())
        path = QStringLiteral("/");

    QString key;
    key.reserve(trimmed.size() + 8);
    key.append(scheme);
    key.append(QStringLiteral("://"));
    // IPv6 literals need brackets in authority.
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))) {
        key.append(QLatin1Char('['));
        key.append(host);
        key.append(QLatin1Char(']'));
    } else {
        key.append(host);
    }
    if (port >= 0) {
        key.append(QLatin1Char(':'));
        key.append(QString::number(port));
    }
    key.append(path);
    if (u.hasQuery()) {
        key.append(QLatin1Char('?'));
        key.append(u.query(QUrl::FullyEncoded));
    }
    if (u.hasFragment()) {
        key.append(QLatin1Char('#'));
        key.append(u.fragment(QUrl::FullyEncoded));
    }
    return key;
}

QString sanitizeImportTitle(QString const& raw, QString const& fallbackUrl, int maxCodePoints)
{
    QVector<char32_t> cps = cleanTitleCodePoints(raw);
    if (!cps.isEmpty())
        return truncateCodePointsTrailingEllipsis(cps, maxCodePoints);

    if (!fallbackUrl.isEmpty()) {
        QString const host = display_host_for_url(fallbackUrl);
        QVector<char32_t> hostCps = cleanTitleCodePoints(host.isEmpty() ? fallbackUrl : host);
        if (!hostCps.isEmpty())
            return truncateCodePointsTrailingEllipsis(hostCps, maxCodePoints);
    }

    return QStringLiteral("Untitled");
}

QString sanitizeFolderName(QString const& raw)
{
    QVector<char32_t> cps = cleanTitleCodePoints(raw);
    if (cps.isEmpty())
        return QStringLiteral("Untitled Folder");
    return truncateCodePointsTrailingEllipsis(cps, ImportLimits::kMaxFolderNameChars);
}

QString formatFlattenedFolderName(QStringList const& segments)
{
    QStringList cleaned;
    cleaned.reserve(segments.size());
    for (QString const& seg : segments) {
        QVector<char32_t> cps = cleanTitleCodePoints(seg);
        if (!cps.isEmpty())
            cleaned.append(truncateCodePointsTrailingEllipsis(cps, ImportLimits::kMaxFolderNameChars));
    }
    if (cleaned.isEmpty())
        return QStringLiteral("Untitled Folder");

    QString const joined = cleaned.join(QStringLiteral(" / "));
    QVector<char32_t> joinedCps = cleanTitleCodePoints(joined);
    return truncateCodePointsLeadingEllipsis(joinedCps, ImportLimits::kMaxFolderNameChars);
}

} // namespace Ravel
