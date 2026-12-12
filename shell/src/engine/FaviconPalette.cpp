#include "engine/FaviconPalette.h"

#include <QByteArray>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace Ravel {

namespace {

constexpr double kPi = 3.14159265358979323846;

double srgb_to_linear(double c)
{
    return (c <= 0.03928) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

double hue_distance_degrees(double h1, double h2)
{
    double diff = std::fmod(std::abs(h1 - h2), 360.0);
    return diff > 180.0 ? (360.0 - diff) : diff;
}

QColor make_solid_fill(double hueDeg, double sat, double light)
{
    double const clampedH = std::fmod(hueDeg + 360.0, 360.0) / 360.0;
    double const clampedS = std::clamp(sat, 0.0, 0.65);
    double const clampedL = std::clamp(light, 0.45, 0.70);
    return QColor::fromHslF(
        static_cast<float>(clampedH),
        static_cast<float>(clampedS),
        static_cast<float>(clampedL),
        1.0f)
        .toRgb();
}

QColor make_ring_from_solid(QColor const& solid)
{
    float h = 0.0f;
    float s = 0.0f;
    float l = 0.0f;
    solid.getHslF(&h, &s, &l);
    if (h < 0.0f)
        h = 0.0f;
    float const ringL = std::min(l + 0.12f, 0.92f);
    return QColor::fromHslF(h, s, ringL, 1.0f).toRgb();
}

bool compute_average_opaque_luminance(QImage const& img, double& outLum)
{
    if (img.isNull() || img.width() <= 0 || img.height() <= 0)
        return false;

    double lumSum = 0.0;
    int count = 0;
    for (int y = 0; y < img.height(); ++y) {
        auto const* line = reinterpret_cast<QRgb const*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            QRgb const px = line[x];
            if (qAlpha(px) < 128)
                continue;
            lumSum += FaviconPalette::relativeLuminance(QColor::fromRgba(px));
            ++count;
        }
    }
    if (count == 0)
        return false;
    outLum = lumSum / static_cast<double>(count);
    return true;
}

}

QString FaviconPalette::PaletteResult::modeString() const
{
    switch (mode) {
    case Mode::Solid:
        return QStringLiteral("solid");
    case Mode::Gradient:
        return QStringLiteral("gradient");
    case Mode::None:
    default:
        return QStringLiteral("none");
    }
}

double FaviconPalette::relativeLuminance(QColor const& color)
{
    QColor const rgb = color.toRgb();
    double const r = srgb_to_linear(rgb.redF());
    double const g = srgb_to_linear(rgb.greenF());
    double const b = srgb_to_linear(rgb.blueF());
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

double FaviconPalette::contrastRatio(double lumA, double lumB)
{
    double const hi = std::max(lumA, lumB);
    double const lo = std::min(lumA, lumB);
    return (hi + 0.05) / (lo + 0.05);
}

QImage FaviconPalette::decodeFaviconDataUrl(QString const& faviconSource)
{
    if (!faviconSource.startsWith(QStringLiteral("data:image/"), Qt::CaseInsensitive))
        return {};
    qsizetype const commaIdx = faviconSource.indexOf(QLatin1Char(','));
    if (commaIdx < 0)
        return {};
    QString const header = faviconSource.left(commaIdx);
    if (!header.contains(QStringLiteral(";base64"), Qt::CaseInsensitive))
        return {};
    QByteArray const decoded = QByteArray::fromBase64(faviconSource.mid(commaIdx + 1).toLatin1());
    if (decoded.isEmpty())
        return {};
    QImage img;
    if (!img.loadFromData(decoded))
        return {};
    return img;
}

QString FaviconPalette::originKeyForUrl(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl const url = QUrl::fromUserInput(trimmed);
    if (!url.isValid())
        return {};
    if (!url.host().isEmpty()) {
        QString key = url.scheme().toLower() + QStringLiteral("://") + url.host().toLower();
        if (url.port() > 0)
            key += QStringLiteral(":%1").arg(url.port());
        return key;
    }
    return trimmed;
}

FaviconPalette::PaletteResult FaviconPalette::sampleImage(
    QImage const& image,
    QColor const& themeColor,
    QColor const& fallbackAccent)
{
    QImage normalized;
    if (!image.isNull() && image.width() > 0 && image.height() > 0) {
        QImage scaled = (image.width() > 48 || image.height() > 48)
            ? image.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation)
            : image;
        normalized = (scaled.format() == QImage::Format_ARGB32)
            ? scaled
            : scaled.convertToFormat(QImage::Format_ARGB32);
    }

    double avgFaviconLum = 0.5;
    bool const hasAvgFaviconLum = compute_average_opaque_luminance(normalized, avgFaviconLum);

    // 1. Page <meta name="theme-color"> beats favicon when valid and chromatic (§2.5).
    if (themeColor.isValid() && themeColor.alpha() >= 128) {
        float h = 0.0f;
        float s = 0.0f;
        float l = 0.0f;
        themeColor.toRgb().getHslF(&h, &s, &l);
        if (h >= 0.0f && l >= 0.12f && l <= 0.92f && s >= 0.20f) {
            PaletteResult result;
            result.mode = Mode::Solid;
            QColor const c1 = make_solid_fill(static_cast<double>(h) * 360.0, s, l);
            result.fillA = c1;
            result.fillB = c1;
            result.ringA = make_ring_from_solid(c1);
            result.ringB = result.ringA;
            if (hasAvgFaviconLum)
                result.lightSilhouette = contrastRatio(avgFaviconLum, relativeLuminance(c1)) < 3.0;
            return result;
        }
    }

    // 2. 12-bin hue histogram over favicon pixels (§2.5).
    struct HueBin {
        int count { 0 };
        double cosSum { 0.0 };
        double sinSum { 0.0 };
        double satSum { 0.0 };
        double lightSum { 0.0 };
    };
    std::array<HueBin, 12> bins {};
    int totalQualifying = 0;

    if (!normalized.isNull()) {
        for (int y = 0; y < normalized.height(); ++y) {
            auto const* line = reinterpret_cast<QRgb const*>(normalized.constScanLine(y));
            for (int x = 0; x < normalized.width(); ++x) {
                QRgb const px = line[x];
                if (qAlpha(px) < 128)
                    continue;
                QColor const c = QColor::fromRgba(px);
                float h = 0.0f;
                float s = 0.0f;
                float l = 0.0f;
                c.getHslF(&h, &s, &l);
                if (h < 0.0f || l < 0.12f || l > 0.92f || s < 0.20f)
                    continue;

                double const hueDeg = std::fmod(static_cast<double>(h) * 360.0 + 360.0, 360.0);
                int const binIdx = std::clamp(static_cast<int>(hueDeg / 30.0), 0, 11);
                double const rad = hueDeg * kPi / 180.0;
                auto& bin = bins[static_cast<size_t>(binIdx)];
                ++bin.count;
                bin.cosSum += std::cos(rad);
                bin.sinSum += std::sin(rad);
                bin.satSum += static_cast<double>(s);
                bin.lightSum += static_cast<double>(l);
                ++totalQualifying;
            }
        }
    }

    struct QualifyingBin {
        int index;
        int count;
        double hueDeg;
        double sat;
        double light;
    };

    std::vector<QualifyingBin> qualifying;
    if (totalQualifying > 0) {
        double const threshold = static_cast<double>(totalQualifying) * 0.15;
        for (int i = 0; i < 12; ++i) {
            auto const& b = bins[static_cast<size_t>(i)];
            if (b.count > 0 && static_cast<double>(b.count) >= threshold) {
                double meanHue = std::atan2(b.sinSum, b.cosSum) * 180.0 / kPi;
                if (meanHue < 0.0)
                    meanHue += 360.0;
                qualifying.push_back({
                    .index = i,
                    .count = b.count,
                    .hueDeg = meanHue,
                    .sat = b.satSum / static_cast<double>(b.count),
                    .light = b.lightSum / static_cast<double>(b.count),
                });
            }
        }
        std::sort(qualifying.begin(), qualifying.end(), [](QualifyingBin const& a, QualifyingBin const& b) {
            if (a.count != b.count)
                return a.count > b.count;
            return a.index < b.index;
        });
    }

    if (!qualifying.empty()) {
        auto const& primary = qualifying.front();
        // Look for a strong secondary hue separated by at least 60° (e.g. Gmail red -> green).
        QualifyingBin const* secondary = nullptr;
        for (size_t i = 1; i < qualifying.size(); ++i) {
            if (hue_distance_degrees(primary.hueDeg, qualifying[i].hueDeg) >= 60.0) {
                secondary = &qualifying[i];
                break;
            }
        }

        if (secondary != nullptr) {
            PaletteResult result;
            result.mode = Mode::Gradient;

            auto make_grad_fill = [](QualifyingBin const& b) -> QColor {
                double const h = std::fmod(b.hueDeg + 360.0, 360.0) / 360.0;
                double const s = std::clamp(b.sat, 0.35, 0.85);
                double const l = std::clamp(b.light, 0.45, 0.65);
                return QColor::fromHslF(static_cast<float>(h), static_cast<float>(s), static_cast<float>(l), 0.22f).toRgb();
            };
            auto make_grad_ring = [](QualifyingBin const& b) -> QColor {
                double const h = std::fmod(b.hueDeg + 360.0, 360.0) / 360.0;
                double const s = std::clamp(b.sat, 0.45, 0.90);
                return QColor::fromHslF(static_cast<float>(h), static_cast<float>(s), 0.30f, 1.0f).toRgb();
            };

            result.fillA = make_grad_fill(primary);
            result.fillB = make_grad_fill(*secondary);
            result.ringA = make_grad_ring(primary);
            result.ringB = make_grad_ring(*secondary);
            result.lightSilhouette = false;
            return result;
        }

        // Single dominant hue -> Solid mode (§2.5, e.g. NullBee gold).
        PaletteResult result;
        result.mode = Mode::Solid;
        QColor const c1 = make_solid_fill(primary.hueDeg, primary.sat, primary.light);
        result.fillA = c1;
        result.fillB = c1;
        result.ringA = make_ring_from_solid(c1);
        result.ringB = result.ringA;
        if (hasAvgFaviconLum)
            result.lightSilhouette = contrastRatio(avgFaviconLum, relativeLuminance(c1)) < 3.0;
        return result;
    }

    // 3. Fallback None mode: workspaceAccent α0.85 + ring L+0.12.
    PaletteResult fallback;
    fallback.mode = Mode::None;
    QColor const accent = fallbackAccent.isValid() ? fallbackAccent.toRgb() : QColor(QStringLiteral("#7AA2F7"));
    QColor fill = accent;
    fill.setAlphaF(0.85f);
    fallback.fillA = fill;
    fallback.fillB = fill;
    fallback.ringA = make_ring_from_solid(accent);
    fallback.ringB = fallback.ringA;
    fallback.lightSilhouette = false;
    return fallback;
}

FaviconPalette::PaletteResult FaviconPalette::sampleForOrigin(
    QString const& originKey,
    QString const& faviconSource,
    QColor const& themeColor,
    QColor const& fallbackAccent)
{
    QColor const resolvedAccent = fallbackAccent.isValid() ? fallbackAccent : QColor(QStringLiteral("#7AA2F7"));

    if (!originKey.isEmpty()) {
        auto it = m_cache.constFind(originKey);
        if (it != m_cache.constEnd()
            && it->faviconSource == faviconSource
            && it->themeColor == themeColor
            && it->fallbackAccent == resolvedAccent) {
            ++m_cacheHits;
            return it->result;
        }
    }

    ++m_cacheMisses;
    QImage const decoded = decodeFaviconDataUrl(faviconSource);
    PaletteResult const computed = sampleImage(decoded, themeColor, resolvedAccent);

    if (!originKey.isEmpty()) {
        m_cache.insert(originKey, CacheEntry {
            .faviconSource = faviconSource,
            .themeColor = themeColor,
            .fallbackAccent = resolvedAccent,
            .result = computed,
        });
    }
    return computed;
}

void FaviconPalette::clearCache()
{
    m_cache.clear();
    m_cacheHits = 0;
    m_cacheMisses = 0;
}

}
