#pragma once

#include <QColor>
#include <QHash>
#include <QImage>
#include <QString>
#include <QtEndian>

namespace Ravel {

// Inspect only the signature and the first 16 bytes of the IHDR chunk. In
// particular, forwarding clipboard bytes must never inflate the image.
inline bool hasBoundedPngHeader(QByteArrayView bytes, quint32 maxSide)
{
    if (bytes.size() < 24 || !bytes.startsWith(QByteArrayView("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)))
        return false;
    auto const width = qFromBigEndian<quint32>(bytes.data() + 16);
    auto const height = qFromBigEndian<quint32>(bytes.data() + 20);
    return width && height && width <= maxSide && height <= maxSide;
}

inline QByteArray boundedImageBytes(QStringView url, QLatin1StringView prefix, qsizetype maxBytes)
{
    if (!url.startsWith(prefix))
        return {};
    auto const body = url.sliced(prefix.size());
    if (body.isEmpty() || body.size() > 4 * ((maxBytes + 2) / 3) || body.size() % 4)
        return {};
    auto bytes = QByteArray::fromBase64(body.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (bytes.size() > maxBytes)
        return {};
    return bytes;
}

inline constexpr QLatin1StringView pngDataPrefix("data:image/png;base64,");

bool isValidFaviconDataUrl(QString const& source);

// Samples dominant site colors and 4-quadrant jewel ring hues from a favicon image
// or page <meta name="theme-color"> for translucent frosted Essential tiles (§2.5, RAV-32).
class FaviconPalette {
public:
    enum class Mode {
        None,
        Solid,
        Gradient,
    };

    struct PaletteResult {
        Mode mode { Mode::None };
        QColor fillA;
        QColor fillB;
        QColor ringA;
        QColor ringB;
        QColor ringTL;
        QColor ringTR;
        QColor ringBR;
        QColor ringBL;
        bool lightSilhouette { false };

        QString modeString() const;
        bool operator==(PaletteResult const& other) const = default;
    };

    FaviconPalette() = default;

    // Decodes a bounded PNG data URI (as emitted by RavelWebViewItem) into a QImage.
    static QImage decodeFaviconDataUrl(QString const& faviconSource);

    // Extracts a stable origin cache key (scheme + host + port) from a tab URL.
    static QString originKeyForUrl(QString const& rawUrl);

    // Distinct quadrant hues take priority. Otherwise use the page's theme color,
    // then the dominant favicon hues, falling back to the workspace accent.
    static PaletteResult sampleImage(
        QImage const& image,
        QColor const& themeColor = QColor(),
        QColor const& fallbackAccent = QColor(QStringLiteral("#7AA2F7")));

    // Computes WCAG 2.1 relative luminance [0, 1].
    static double relativeLuminance(QColor const& color);

    // Per-origin cached sampling for steady-state EssentialsModel rendering.
    PaletteResult sampleForOrigin(
        QString const& originKey,
        QString const& faviconSource,
        QColor const& themeColor,
        QColor const& fallbackAccent);

    void clearCache();
    int cacheSize() const { return static_cast<int>(m_cache.size()); }
    int cacheHitCount() const { return m_cacheHits; }
    int cacheMissCount() const { return m_cacheMisses; }

private:
    struct CacheEntry {
        QString faviconSource;
        QColor themeColor;
        QColor fallbackAccent;
        PaletteResult result;
    };

    QHash<QString, CacheEntry> m_cache;
    int m_cacheHits { 0 };
    int m_cacheMisses { 0 };
};

}
