#pragma once

#include "importer/ImportTypes.h"

#include <QString>

#include <optional>

namespace Ravel {

enum class UrlSanitizeStatus {
    Ok,
    Unsafe,
    Credentialed,
};

struct UrlSanitizeResult {
    UrlSanitizeStatus status { UrlSanitizeStatus::Unsafe };
    QString url;
};

// Strict http/https allow-list sanitizer (§3.2).
// Rejects non-http(s) schemes, backslash authority confusion, control/whitespace chars,
// credentialed userinfo, internal pages, and overlong URLs. Preserves fragments.
UrlSanitizeResult sanitizeImportUrl(QString const& raw);

// Convenience wrapper that updates ImportCounts::skippedUnsafe / skippedCredentialed.
std::optional<QString> sanitizeImportUrlCounting(QString const& raw, ImportCounts& counts);

// Canonical dedup key: lowercased scheme + ACE host, default port stripped,
// empty path -> "/", query and fragment preserved verbatim. http != https.
QString importDedupKey(QString const& url);

// Strips C0/C1, bidi overrides/isolates, zero-width, tag chars, and format chars;
// collapses whitespace; caps at maxCodePoints without splitting surrogate pairs.
QString sanitizeImportTitle(
    QString const& raw,
    QString const& fallbackUrl = QString(),
    int maxCodePoints = ImportLimits::kMaxTitleChars);

QString sanitizeFolderName(QString const& raw);

// Joins flattened subfolder path segments with " / " and caps at kMaxFolderNameChars
// with a leading ellipsis if overlong (surrogate-safe).
QString formatFlattenedFolderName(QStringList const& segments);

} // namespace Ravel
