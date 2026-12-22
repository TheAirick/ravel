#include "reader/ReaderText.h"

#include "engine/EmbeddedMetadata.h"
#include "model/UrlDisplayParts.h"
#include "reader/ReaderExtractor.h"

#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QJSEngine>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

double linearizeSrgbChannel(double c)
{
    return c <= 0.03928 ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

double relativeLuminance(QColor const& c)
{
    double const r = linearizeSrgbChannel(c.redF());
    double const g = linearizeSrgbChannel(c.greenF());
    double const b = linearizeSrgbChannel(c.blueF());
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

double contrastRatio(QColor const& a, QColor const& b)
{
    double const l1 = relativeLuminance(a);
    double const l2 = relativeLuminance(b);
    double const hi = std::max(l1, l2);
    double const lo = std::min(l1, l2);
    return (hi + 0.05) / (lo + 0.05);
}

QString resolvePreferredFamily(QStringList const& candidates, QString const& fallback)
{
    static QSet<QString> s_lowerFamilies;
    static QHash<QString, QString> s_exactByLower;
    static bool s_loaded = false;
    if (!s_loaded) {
        s_loaded = true;
        QStringList const all = QFontDatabase::families();
        for (QString const& fam : all) {
            QString const low = fam.toLower();
            if (!s_lowerFamilies.contains(low)) {
                s_lowerFamilies.insert(low);
                s_exactByLower.insert(low, fam);
            }
        }
    }
    for (QString const& cand : candidates) {
        QString const low = cand.toLower();
        if (s_lowerFamilies.contains(low))
            return s_exactByLower.value(low);
    }
    // As a real font name: the interface's default font asks for sans-serif when in doubt, which
    // would win over a bare "serif" (RAV-195).
    QString const system = QFontInfo(QFont(QStringList { fallback })).family();
    return system.isEmpty() ? fallback : system;
}

}

ReaderText::ReaderText(QObject* parent)
    : QObject(parent)
{
}

ReaderText* ReaderText::instance()
{
    static ReaderText* s_instance = new ReaderText();
    return s_instance;
}

ReaderText* ReaderText::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString ReaderText::markup(QVariantList const& runs, QString const& codeHex) const
{
    return ReaderExtractor::styledMarkupFromRunMaps(runs, codeHex);
}

QString ReaderText::resolveFamily(QString const& kind, QString const& uiFamily) const
{
    if (kind == QStringLiteral("sans"))
        return !uiFamily.trimmed().isEmpty() ? uiFamily.trimmed() : QStringLiteral("sans-serif");

    if (kind == QStringLiteral("serif")) {
        static QString s_serif;
        if (s_serif.isEmpty()) {
            s_serif = resolvePreferredFamily(
                {
                    QStringLiteral("Literata"),
                    QStringLiteral("Source Serif 4"),
                    QStringLiteral("Source Serif Pro"),
                    QStringLiteral("Noto Serif"),
                    QStringLiteral("Merriweather"),
                    QStringLiteral("DejaVu Serif"),
                },
                QStringLiteral("serif"));
        }
        return s_serif;
    }

    if (kind == QStringLiteral("mono")) {
        static QString s_mono;
        if (s_mono.isEmpty()) {
            s_mono = resolvePreferredFamily(
                {
                    QStringLiteral("JetBrains Mono"),
                    QStringLiteral("Fira Code"),
                    QStringLiteral("Source Code Pro"),
                    QStringLiteral("Noto Sans Mono"),
                    QStringLiteral("DejaVu Sans Mono"),
                },
                QStringLiteral("monospace"));
        }
        return s_mono;
    }

    return QStringLiteral("serif");
}

QColor ReaderText::readableInk(QColor const& accent, QColor const& bg) const
{
    QColor candidate = accent.isValid() ? accent.toRgb() : QColor(QStringLiteral("#3B82F6"));
    QColor const background = bg.isValid() ? bg.toRgb() : QColor(QStringLiteral("#FFFFFF"));
    candidate.setAlpha(255);

    if (contrastRatio(candidate, background) >= 4.5)
        return candidate;

    bool const darkBg = relativeLuminance(background) < 0.35;
    float h = 0.0f;
    float s = 0.0f;
    float l = 0.0f;
    float a = 1.0f;
    candidate.getHslF(&h, &s, &l, &a);
    if (h < 0.0f)
        h = 0.0f;

    float const step = darkBg ? 0.03f : -0.03f;
    for (int i = 0; i < 36; ++i) {
        l = std::clamp(l + step, 0.04f, 0.96f);
        QColor next = QColor::fromHslF(h, s, l, 1.0f).toRgb();
        if (contrastRatio(next, background) >= 4.5)
            return next;
    }
    return darkBg ? QColor(QStringLiteral("#A9C7FF")) : QColor(QStringLiteral("#1D4ED8"));
}

QString ReaderText::hostForUrl(QString const& url) const
{
    QString const safe = EmbeddedMetadata::sanitizeHttpUrl(url);
    if (safe.isEmpty())
        return {};
    return display_host_for_url(safe);
}

QString ReaderText::linkPreviewText(QString const& url) const
{
    QString const safe = EmbeddedMetadata::sanitizeHttpUrl(url);
    if (safe.isEmpty())
        return {};
    QString const host = display_host_for_url(safe);
    QUrl const u(safe, QUrl::TolerantMode);
    QString path = u.path();
    if (path == QStringLiteral("/"))
        path.clear();
    if (u.hasQuery())
        path += QLatin1Char('?') + u.query();
    if (path.size() > 72)
        path = path.left(71) + QChar(0x2026);
    return host + path;
}

QString ReaderText::safeLink(QString const& url) const
{
    return EmbeddedMetadata::sanitizeHttpUrl(url);
}

}
