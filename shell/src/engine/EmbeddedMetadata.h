#pragma once

#include <QJsonObject>
#include <QString>

namespace Ravel {

// Single-source, strictly read-only embedded page metadata extractor & bounded sanitizer
// shared by RAV-37 (AuthReadService) and RAV-10 (Send-To-Anything push payloads).
//
// Extracts only passive document metadata:
// - canonical URL (<link rel="canonical">)
// - OpenGraph tags (<meta property="og:*">)
// - Standard & Twitter Card meta tags
// - Schema.org JSON-LD (<script type="application/ld+json">, strictly JSON.parse only)
// - Optional YouTube captionTracks metadata (when explicitly requested by RAV-37)
//
// Never clicks, never fetches network URLs, never reads form/password inputs, never executes
// JSON-LD, strips unsafe URL schemes (javascript:/file:/ravel:/data:/vbscript:/blob:/about:),
// and strictly bounds JSON-serialized size to <= kMaxEmbeddedBytes (32 KiB).
class EmbeddedMetadata {
public:
    static constexpr int kMaxEmbeddedBytes = 32 * 1024;
    static constexpr int kMaxJsonLdBlocks = 8;
    static constexpr int kMaxJsonLdNodesScanned = 32;
    static constexpr int kMaxRawJsonLdChars = 512 * 1024;
    static constexpr int kMaxDepth = 6;
    static constexpr int kMaxObjectKeys = 32;
    static constexpr int kMaxArrayItems = 32;
    static constexpr int kMaxStringChars = 1024;
    static constexpr int kMaxKeyChars = 128;
    static constexpr int kMaxUrlChars = 2048;
    static constexpr int kMaxCaptionTracks = 24;

    // Returns true iff rawUrl is a valid absolute http:// or https:// URL without control chars.
    static bool isHttpPageUrl(QString const& rawUrl);

    // Validates and normalizes an http:// or https:// URL (resolving relative URLs safely
    // against basePageUrl when basePageUrl is http:// or https://).
    // Rejects javascript:, file:, data:, ravel:, vbscript:, blob:, about:, userinfo, and
    // control characters. Returns empty QString if invalid or unsafe.
    static QString sanitizeHttpUrl(QString const& rawUrl, QString const& basePageUrl = {});

    // Returns the shared read-only JavaScript IIFE expression that evaluates to an embedded
    // metadata object (or `{}` on non-http(s) pages).
    static QString buildExtractExpression(bool includeCaptionTracks = false);

    // Sanitizes and bounds a raw embedded metadata JSON object on the C++ side:
    // - Returns empty QJsonObject on non-http(s) pageUrl.
    // - Strips unsafe URLs, control characters, excessive depth/keys/arrays/strings.
    // - Strictly caps compact UTF-8 JSON size to <= maxBytes (clamped to <= kMaxEmbeddedBytes).
    static QJsonObject sanitize(
        QJsonObject const& raw,
        QString const& pageUrl,
        int maxBytes = kMaxEmbeddedBytes,
        bool allowCaptionTracks = false);
};

}
