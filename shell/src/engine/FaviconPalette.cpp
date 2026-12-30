#include "engine/FaviconPalette.h"

#include <QBuffer>
#include <QByteArray>
#include <QImageReader>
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

double wrap_hue_deg(double deg)
{
    double wrapped = std::fmod(deg, 360.0);
    if (wrapped < 0.0)
        wrapped += 360.0;
    return wrapped;
}

double hue_distance_degrees(double h1, double h2)
{
    double diff = std::fmod(std::abs(h1 - h2), 360.0);
    return diff > 180.0 ? (360.0 - diff) : diff;
}

QColor make_translucent_tint(double hueDeg, double sat, double light, float alpha)
{
    double const h = wrap_hue_deg(hueDeg) / 360.0;
    double const s = std::clamp(sat, 0.28, 0.65);
    double const l = std::clamp(light, 0.38, 0.58);
    return QColor::fromHslF(
        static_cast<float>(h),
        static_cast<float>(s),
        static_cast<float>(l),
        alpha)
        .toRgb();
}

QColor make_jewel_ring_color(double hueDeg, double sat, double light, float alpha)
{
    double const h = wrap_hue_deg(hueDeg) / 360.0;
    double const s = std::clamp(sat, 0.45, 0.88);
    double const l = std::clamp(light, 0.42, 0.62);
    return QColor::fromHslF(
        static_cast<float>(h),
        static_cast<float>(s),
        static_cast<float>(l),
        alpha)
        .toRgb();
}

void fill_refined_single_hue_corners(
    FaviconPalette::PaletteResult& result,
    double hueDeg,
    double sat,
    double light,
    float ringAlpha)
{
    double const refinedS = std::min(sat, 0.64);
    double const baseL = std::clamp(light, 0.42, 0.56);
    result.ringTL = make_jewel_ring_color(hueDeg - 10.0, refinedS, baseL + 0.04, ringAlpha);
    result.ringTR = make_jewel_ring_color(hueDeg + 10.0, refinedS * 0.95, baseL + 0.08, ringAlpha);
    result.ringBR = make_jewel_ring_color(hueDeg + 16.0, refinedS, baseL - 0.04, ringAlpha);
    result.ringBL = make_jewel_ring_color(hueDeg - 6.0, refinedS * 0.92, baseL + 0.01, ringAlpha);
    result.ringA = result.ringTL;
    result.ringB = result.ringBR;
}

struct QuadrantAccum {
    double weightSum { 0.0 };
    double cosSum { 0.0 };
    double sinSum { 0.0 };
    double satSum { 0.0 };
    double lightSum { 0.0 };

    bool valid() const { return weightSum > 0.0; }

    double meanHueDeg() const
    {
        return wrap_hue_deg(std::atan2(sinSum, cosSum) * 180.0 / kPi);
    }

    double meanSat() const { return weightSum > 0.0 ? (satSum / weightSum) : 0.0; }
    double meanLight() const { return weightSum > 0.0 ? (lightSum / weightSum) : 0.5; }
};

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

static QByteArray faviconBytes(QString const& source)
{
    auto bytes = boundedImageBytes(source, pngDataPrefix, 128 * 1024);
    if (!hasBoundedPngHeader(bytes, 256))
        return {};
    return bytes;
}

bool isValidFaviconDataUrl(QString const& source)
{
    if (source.startsWith(QStringLiteral("qrc:/")))
        return source.size() <= 4096 && QUrl(source, QUrl::StrictMode).isValid()
            && !source.startsWith(QStringLiteral("qrc://"));
    return !faviconBytes(source).isEmpty();
}

QImage FaviconPalette::decodeFaviconDataUrl(QString const& faviconSource)
{
    QByteArray bytes = faviconBytes(faviconSource);
    QBuffer buf(&bytes);
    if (bytes.isEmpty() || !buf.open(QIODevice::ReadOnly))
        return {};
    QImageReader reader(&buf, "png");
    reader.setDecideFormatFromContent(false);
    reader.setAutoDetectImageFormat(false);
    reader.setAutoTransform(false);
    QSize const size = reader.size();
    if (size.isEmpty() || size.width() > 256 || size.height() > 256)
        return {};
    return reader.read();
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

    // 1. Sample 4 spatial quadrants (0: TL, 1: TR, 2: BR, 3: BL) + global 12-bin hue histogram.
    std::array<QuadrantAccum, 4> quads {};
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
        int const w = normalized.width();
        int const hImg = normalized.height();
        int const midX = std::max(1, w / 2);
        int const midY = std::max(1, hImg / 2);

        for (int y = 0; y < hImg; ++y) {
            auto const* line = reinterpret_cast<QRgb const*>(normalized.constScanLine(y));
            for (int x = 0; x < w; ++x) {
                QRgb const px = line[x];
                int const alpha = qAlpha(px);
                if (alpha < 128)
                    continue;
                QColor const c = QColor::fromRgba(px);
                float h = 0.0f;
                float s = 0.0f;
                float l = 0.0f;
                c.getHslF(&h, &s, &l);
                if (h < 0.0f || l < 0.10f || l > 0.92f || s < 0.18f)
                    continue;

                double const hueDeg = wrap_hue_deg(static_cast<double>(h) * 360.0);
                double const rad = hueDeg * kPi / 180.0;
                double const weight = (static_cast<double>(alpha) / 255.0) * (0.35 + static_cast<double>(s));

                int quadIdx = 0;
                if (y < midY)
                    quadIdx = (x < midX) ? 0 : 1; // TL, TR
                else
                    quadIdx = (x < midX) ? 3 : 2; // BL, BR

                auto& qa = quads[static_cast<size_t>(quadIdx)];
                qa.weightSum += weight;
                qa.cosSum += std::cos(rad) * weight;
                qa.sinSum += std::sin(rad) * weight;
                qa.satSum += static_cast<double>(s) * weight;
                qa.lightSum += static_cast<double>(l) * weight;

                int const binIdx = std::clamp(static_cast<int>(hueDeg / 30.0), 0, 11);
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

    // Check if the favicon itself has distinct multi-hue quadrants (e.g. Gmail red/yellow/green/blue).
    int validQuadCount = 0;
    double maxQuadHueSpread = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (!quads[static_cast<size_t>(i)].valid())
            continue;
        ++validQuadCount;
        for (int j = i + 1; j < 4; ++j) {
            if (!quads[static_cast<size_t>(j)].valid())
                continue;
            maxQuadHueSpread = std::max(
                maxQuadHueSpread,
                hue_distance_degrees(
                    quads[static_cast<size_t>(i)].meanHueDeg(),
                    quads[static_cast<size_t>(j)].meanHueDeg()));
        }
    }

    if (validQuadCount >= 2 && maxQuadHueSpread >= 35.0) {
        // Multi-color favicon -> 4-quadrant jewel ring preserving every quadrant's real hue!
        // Fill any missing quadrant from its nearest clockwise/counter-clockwise populated neighbor.
        std::array<QuadrantAccum, 4> resolved = quads;
        for (int i = 0; i < 4; ++i) {
            if (resolved[static_cast<size_t>(i)].valid())
                continue;
            for (int step : { 1, 3, 2 }) {
                int const neighbor = (i + step) % 4;
                if (quads[static_cast<size_t>(neighbor)].valid()) {
                    resolved[static_cast<size_t>(i)] = quads[static_cast<size_t>(neighbor)];
                    break;
                }
            }
        }

        PaletteResult result;
        result.mode = Mode::Gradient;
        result.ringTL = make_jewel_ring_color(resolved[0].meanHueDeg(), resolved[0].meanSat() * 1.12, resolved[0].meanLight(), 0.92f);
        result.ringTR = make_jewel_ring_color(resolved[1].meanHueDeg(), resolved[1].meanSat() * 1.12, resolved[1].meanLight(), 0.92f);
        result.ringBR = make_jewel_ring_color(resolved[2].meanHueDeg(), resolved[2].meanSat() * 1.12, resolved[2].meanLight(), 0.92f);
        result.ringBL = make_jewel_ring_color(resolved[3].meanHueDeg(), resolved[3].meanSat() * 1.12, resolved[3].meanLight(), 0.92f);
        result.ringA = result.ringTL;
        result.ringB = result.ringBR;
        result.fillA = make_translucent_tint(resolved[0].meanHueDeg(), resolved[0].meanSat(), resolved[0].meanLight(), 0.22f);
        result.fillB = make_translucent_tint(resolved[2].meanHueDeg(), resolved[2].meanSat(), resolved[2].meanLight(), 0.22f);
        result.lightSilhouette = false;
        return result;
    }

    // 2. Valid chromatic <meta name="theme-color"> for non-multicolor icons -> refined translucent jewel.
    if (themeColor.isValid() && themeColor.alpha() >= 128) {
        float h = 0.0f;
        float s = 0.0f;
        float l = 0.0f;
        themeColor.toRgb().getHslF(&h, &s, &l);
        if (h >= 0.0f && l >= 0.12f && l <= 0.92f && s >= 0.20f) {
            double const hueDeg = wrap_hue_deg(static_cast<double>(h) * 360.0);
            PaletteResult result;
            result.mode = Mode::Solid;
            result.fillA = make_translucent_tint(hueDeg, s, l, 0.20f);
            result.fillB = make_translucent_tint(hueDeg + 12.0, s * 0.95, l, 0.20f);
            fill_refined_single_hue_corners(result, hueDeg, s, l, 0.90f);
            result.lightSilhouette = false;
            return result;
        }
    }

    // 3. Single dominant chromatic hue from favicon histogram (e.g. YouTube, NullBee, Discord).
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
                double const meanHue = wrap_hue_deg(std::atan2(b.sinSum, b.cosSum) * 180.0 / kPi);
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
            result.ringTL = make_jewel_ring_color(primary.hueDeg, primary.sat * 1.1, primary.light, 0.92f);
            result.ringTR = make_jewel_ring_color(secondary->hueDeg, secondary->sat * 1.1, secondary->light, 0.92f);
            result.ringBR = make_jewel_ring_color(secondary->hueDeg + 10.0, secondary->sat, std::max(0.40, secondary->light - 0.04), 0.92f);
            result.ringBL = make_jewel_ring_color(primary.hueDeg - 8.0, primary.sat, std::min(0.62, primary.light + 0.04), 0.92f);
            result.ringA = result.ringTL;
            result.ringB = result.ringBR;
            result.fillA = make_translucent_tint(primary.hueDeg, primary.sat, primary.light, 0.22f);
            result.fillB = make_translucent_tint(secondary->hueDeg, secondary->sat, secondary->light, 0.22f);
            result.lightSilhouette = false;
            return result;
        }

        PaletteResult result;
        result.mode = Mode::Solid;
        result.fillA = make_translucent_tint(primary.hueDeg, primary.sat, primary.light, 0.20f);
        result.fillB = make_translucent_tint(primary.hueDeg + 12.0, primary.sat * 0.95, primary.light, 0.20f);
        fill_refined_single_hue_corners(result, primary.hueDeg, primary.sat, primary.light, 0.90f);
        result.lightSilhouette = false;
        return result;
    }

    // 4. Monochrome / fallback None mode: refined subtle jewel gradient around workspace accent.
    PaletteResult fallback;
    fallback.mode = Mode::None;
    QColor const accent = fallbackAccent.isValid() ? fallbackAccent.toRgb() : QColor(QStringLiteral("#7AA2F7"));
    float ah = 0.0f;
    float as = 0.0f;
    float al = 0.0f;
    accent.getHslF(&ah, &as, &al);
    double const accentHue = ah >= 0.0f ? wrap_hue_deg(static_cast<double>(ah) * 360.0) : 220.0;
    double const accentSat = std::clamp(static_cast<double>(as), 0.35, 0.65);
    double const accentLight = std::clamp(static_cast<double>(al), 0.46, 0.60);
    fallback.fillA = make_translucent_tint(accentHue, accentSat, accentLight, 0.18f);
    fallback.fillB = make_translucent_tint(accentHue + 10.0, accentSat * 0.9, accentLight, 0.18f);
    fill_refined_single_hue_corners(fallback, accentHue, accentSat, accentLight, 0.88f);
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
