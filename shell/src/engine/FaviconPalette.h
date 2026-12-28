#pragma once

#include <QColor>
#include <QHash>
#include <QImage>
#include <QString>

namespace Ravel {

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

    // Decodes a `data:image/...;base64,...` URI (as emitted by RavelWebViewItem) into a QImage.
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
