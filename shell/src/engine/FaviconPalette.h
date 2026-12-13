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

    // Pure sampling entry point (§2.5):
    // 1. Valid themeColor (0.12 <= L <= 0.92, S >= 0.20) wins -> Solid mode.
    // 2. Otherwise builds a 12-bin hue histogram ignoring pixels with A < 128, L < 0.12 or > 0.92, S < 0.20.
    //    - 2 qualifying bins (>= 15% weight) separated by >= 60° -> Gradient mode (c1 α0.22 -> c2 α0.22 fill, L=0.30 3px ring).
    //    - 1 qualifying hue cluster -> Solid mode (S <= 0.65, L in [0.45, 0.70], ring L+0.12, WCAG < 3.0 silhouette flag).
    //    - 0 qualifying bins -> None mode (fallbackAccent α0.85, ring L+0.12).
    static PaletteResult sampleImage(
        QImage const& image,
        QColor const& themeColor = QColor(),
        QColor const& fallbackAccent = QColor(QStringLiteral("#7AA2F7")));

    // Computes WCAG 2.1 relative luminance [0, 1] and contrast ratio [1, 21].
    static double relativeLuminance(QColor const& color);
    static double contrastRatio(double lumA, double lumB);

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
