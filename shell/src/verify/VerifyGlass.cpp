#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>

namespace Ravel {

namespace {

struct Rgb {
    double r { 0.0 };
    double g { 0.0 };
    double b { 0.0 };
};

Rgb rgbFromQColor(QColor const& c)
{
    return { c.redF(), c.greenF(), c.blueF() };
}

Rgb mixRgb(Rgb const& bg, Rgb const& fg, double alpha)
{
    double const a = std::clamp(alpha, 0.0, 1.0);
    return {
        bg.r * (1.0 - a) + fg.r * a,
        bg.g * (1.0 - a) + fg.g * a,
        bg.b * (1.0 - a) + fg.b * a,
    };
}

double srgbToLinear(double c)
{
    double const v = std::clamp(c, 0.0, 1.0);
    return (v <= 0.04045) ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
}

double relativeLuminance(Rgb const& c)
{
    return 0.2126 * srgbToLinear(c.r) + 0.7152 * srgbToLinear(c.g) + 0.0722 * srgbToLinear(c.b);
}

double shaderLuma(Rgb const& c)
{
    return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
}

double smoothstep(double edge0, double edge1, double x)
{
    double const t = std::clamp((x - edge0) / std::max(0.001, edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

double wcagContrast(Rgb const& a, Rgb const& b)
{
    double const la = relativeLuminance(a);
    double const lb = relativeLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

QString toHex(Rgb const& c)
{
    return QColor::fromRgbF(
               std::clamp(c.r, 0.0, 1.0),
               std::clamp(c.g, 0.0, 1.0),
               std::clamp(c.b, 0.0, 1.0))
        .name(QColor::HexRgb)
        .toUpper();
}

bool near(double a, double b, double eps = 0.01)
{
    return std::fabs(a - b) <= eps;
}

bool colorNear(QColor const& a, QColor const& b, double eps = 0.02)
{
    return near(a.redF(), b.redF(), eps)
        && near(a.greenF(), b.greenF(), eps)
        && near(a.blueF(), b.blueF(), eps)
        && near(a.alphaF(), b.alphaF(), eps);
}

// Mirrors frosted_backdrop.frag lines 48-68 + space tint.
Rgb compositeGlass(Rgb const& backdrop, Rgb const& tint, double tintA, Rgb const& space, double spaceA,
    bool guardOn, double guardA, double guardLo, double guardHi)
{
    double effA = tintA;
    if (guardOn && guardA > tintA + 0.0001) {
        double const lb = shaderLuma(backdrop);
        double const lt = shaderLuma(tint);
        double const k = smoothstep(guardLo, std::max(guardHi, guardLo + 0.001), std::fabs(lb - lt));
        effA = tintA + (std::clamp(guardA, tintA, 1.0) - tintA) * k;
    }
    Rgb const frosted = mixRgb(backdrop, tint, effA);
    return mixRgb(frosted, space, spaceA);
}

void collectSubtree(QObject* root, QList<QObject*>& out, QSet<QObject*>& visited, bool isRoot = true)
{
    if (!root || visited.contains(root))
        return;
    // Skip Qt attached objects (e.g. QQuickWindowAttached) so walks never escape into rootWindow.
    char const* const cls = root->metaObject()->className();
    if (cls && std::strstr(cls, "Attached") != nullptr)
        return;
    visited.insert(root);
    out.append(root);

    for (QObject* child : root->children())
        collectSubtree(child, out, visited, false);

    if (auto* item = qobject_cast<QQuickItem*>(root)) {
        for (QQuickItem* childItem : item->childItems())
            collectSubtree(childItem, out, visited, false);
    }

    for (char const* propName : { "background", "contentItem", "highlightItem", "item" }) {
        if (!isRoot && std::strcmp(propName, "contentItem") == 0 && root->inherits("QQuickWindow"))
            continue;
        QVariant const v = root->property(propName);
        if (v.isValid()) {
            if (auto* obj = v.value<QObject*>())
                collectSubtree(obj, out, visited, false);
        }
    }
}

QObject* findByName(QList<QObject*> const& all, QString const& name, bool prefix)
{
    for (QObject* obj : all) {
        QString const objName = obj->objectName();
        if (prefix ? objName.startsWith(name) : (objName == name))
            return obj;
    }
    return nullptr;
}

QQuickItem* findItemByName(QObject* root, QString const& name, bool prefix = false)
{
    QList<QObject*> all;
    QSet<QObject*> visited;
    collectSubtree(root, all, visited);
    for (QObject* obj : all) {
        if (auto* item = qobject_cast<QQuickItem*>(obj)) {
            QString const objName = item->objectName();
            if (prefix ? objName.startsWith(name) : (objName == name))
                return item;
        }
    }
    return nullptr;
}

struct SurfaceSpec {
    int num;
    char const* label;
    char const* objectName;
    bool prefix;
    char const* tier;       // "card" | "panel" | "tip"
    bool expectSolid;
    bool expectMedia;
    int expectedRowH;       // 0 = n/a
    bool peekWindow;
};

struct SurfaceReport {
    bool found { false };
    int glassBgCount { 0 };
    bool compliant { false };
    QString detail;
};

QColor readObjColor(QObject* obj, char const* prop)
{
    QVariant const v = obj->property(prop);
    return v.canConvert<QColor>() ? v.value<QColor>() : QColor();
}

double expectedRadiusForTier(QObject* theme, char const* tier)
{
    if (QString::fromLatin1(tier) == QLatin1String("panel"))
        return theme->property("glassRadiusPanel").toDouble();
    if (QString::fromLatin1(tier) == QLatin1String("tip"))
        return theme->property("glassRadiusTip").toDouble();
    return theme->property("glassRadius").toDouble();
}

SurfaceReport inspectSurface(QObject* surface, SurfaceSpec const& spec, QObject* theme)
{
    SurfaceReport r;
    if (!surface) {
        r.detail = QStringLiteral("not instantiated in current scene");
        return r;
    }
    r.found = true;

    QList<QObject*> sub;
    QSet<QObject*> visited;
    collectSubtree(surface, sub, visited);

    QList<QObject*> glassBgs;
    bool hasLegacyFrosted = false;
    bool hasLegacyShadow = false;
    bool hasGlassHighlight = false;
    double detectedRadius = -1.0;
    QString detectedShadow;
    QString detectedFill;
    QString detectedRim;

    for (QObject* obj : sub) {
        if (obj->property("isGlassBackground").toBool())
            glassBgs.append(obj);
        if (obj->property("isGlassHighlight").toBool())
            hasGlassHighlight = true;

        QString const oname = obj->objectName();
        QString const cls = QString::fromLatin1(obj->metaObject()->className());
        if (cls.startsWith(QLatin1String("FrostedBackdrop")) || oname.contains(QLatin1String("FrostedBackdrop"), Qt::CaseInsensitive) || oname.contains(QLatin1String("Backdrop"), Qt::CaseInsensitive)) {
            if (obj->property("tintColor").isValid()) {
                hasLegacyFrosted = true;
                if (detectedRadius < 0 && obj->property("radius").isValid())
                    detectedRadius = obj->property("radius").toDouble();
                if (detectedRim.isEmpty() && obj->property("borderColor").isValid())
                    detectedRim = readObjColor(obj, "borderColor").name(QColor::HexArgb);
                if (detectedFill.isEmpty())
                    detectedFill = QStringLiteral("FrostedBackdrop(%1)").arg(readObjColor(obj, "tintColor").name(QColor::HexArgb));
            }
        }
        if (cls.startsWith(QLatin1String("SoftShadow")) || oname.contains(QLatin1String("SoftShadow"), Qt::CaseInsensitive) || oname.endsWith(QLatin1String("Shadow"))) {
            if (obj->property("blurSigma").isValid()) {
                hasLegacyShadow = true;
                if (detectedShadow.isEmpty()) {
                    detectedShadow = QStringLiteral("%1/%2/%3")
                        .arg(obj->property("blurSigma").toDouble(), 0, 'f', 0)
                        .arg(obj->property("spread").toDouble(), 0, 'f', 0)
                        .arg(obj->property("offsetY").toDouble(), 0, 'f', 0);
                }
            }
        }
    }

    r.glassBgCount = glassBgs.size();
    QStringList issues;
    double const expRadius = expectedRadiusForTier(theme, spec.tier);
    QColor const expTint = spec.expectMedia
        ? theme->property("glassMediaTint").value<QColor>()
        : theme->property("glassTintColor").value<QColor>();
    QColor const expRim = spec.expectMedia
        ? theme->property("glassMediaRim").value<QColor>()
        : theme->property("glassRim").value<QColor>();

    if (r.glassBgCount == 1) {
        QObject* bg = glassBgs.first();
        double const gotR = bg->property("radius").toDouble();
        QColor const gotTint = readObjColor(bg, "tintColor");
        QColor const gotRim = readObjColor(bg, "rimColor");
        bool const gotSolid = bg->property("solid").toBool();
        QString const gotShadowTier = bg->property("effectiveShadowTier").toString();

        if (!near(gotR, expRadius, 0.5) && QString::fromLatin1(spec.label) != QLatin1String("Fullscreen toast"))
            issues << QStringLiteral("radius=%1 (want %2)").arg(gotR).arg(expRadius);
        if (!colorNear(gotTint, expTint))
            issues << QStringLiteral("tint=%1 (want %2)").arg(gotTint.name(QColor::HexArgb), expTint.name(QColor::HexArgb));
        if (!colorNear(gotRim, expRim))
            issues << QStringLiteral("rim=%1 (want %2)").arg(gotRim.name(QColor::HexArgb), expRim.name(QColor::HexArgb));
        if (gotSolid != spec.expectSolid)
            issues << QStringLiteral("solid=%1 (want %2)").arg(gotSolid ? "true" : "false").arg(spec.expectSolid ? "true" : "false");
        if (gotShadowTier != QString::fromLatin1(spec.tier))
            issues << QStringLiteral("shadowTier=%1 (want %2)").arg(gotShadowTier, QString::fromLatin1(spec.tier));

        r.compliant = issues.isEmpty();
        r.detail = QStringLiteral("GlassBackground=1 radius=%1 shadow=%2 solid=%3 highlight=%4%5")
            .arg(gotR)
            .arg(gotShadowTier)
            .arg(gotSolid ? "true" : "false")
            .arg(hasGlassHighlight ? "yes" : "no")
            .arg(issues.isEmpty() ? QString() : (QStringLiteral(" | drift: ") + issues.join(QStringLiteral(", "))));
    } else {
        issues << QStringLiteral("GlassBackground=%1 (want 1)").arg(r.glassBgCount);
        if (hasLegacyFrosted)
            issues << QStringLiteral("legacy ") + detectedFill;
        if (hasLegacyShadow)
            issues << QStringLiteral("shadow=%1").arg(detectedShadow);
        if (detectedRadius >= 0)
            issues << QStringLiteral("radius=%1 (tier want %2)").arg(detectedRadius).arg(expRadius);
        else if (surface->property("radius").isValid())
            issues << QStringLiteral("radius=%1 (tier want %2)").arg(surface->property("radius").toDouble()).arg(expRadius);
        if (!detectedRim.isEmpty())
            issues << QStringLiteral("rim=%1").arg(detectedRim);
        if (!hasLegacyFrosted && !hasLegacyShadow)
            issues << QStringLiteral("flat/unmigrated");
        r.compliant = false;
        r.detail = issues.join(QStringLiteral(", "));
    }

    if (spec.expectedRowH > 0) {
        for (QObject* obj : sub) {
            QString const oname = obj->objectName();
            if (oname.startsWith(QLatin1String("selectRow_"))
                || oname.startsWith(QLatin1String("autofillRow_"))
                || oname.startsWith(QLatin1String("historyRow_"))
                || oname.startsWith(QLatin1String("commandPaletteRow_"))) {
                double const h = obj->property("height").toDouble();
                r.detail += QStringLiteral(" | rowH=%1 (want %2)").arg(h).arg(spec.expectedRowH);
                break;
            }
        }
    }

    return r;
}

int runSourceLint(QString const& qmlRoot)
{
    QDir dir(qmlRoot);
    if (!dir.exists()) {
        std::cout << "ravel-shell: verify-glass [lint] SKIP — directory not found: "
                  << qmlRoot.toStdString() << '\n' << std::flush;
        return 0;
    }

    static QSet<QString> const kAllowedFiles = {
        QStringLiteral("GlassBackground.qml"),
        QStringLiteral("FrostedBackdrop.qml"),
        QStringLiteral("SoftShadow.qml"),
        QStringLiteral("Theme.qml"),
    };
    static QRegularExpression const kFrostedRe(QStringLiteral("\\bFrostedBackdrop\\s*\\{"));
    static QRegularExpression const kShadowRe(QStringLiteral("\\bSoftShadow\\s*\\{"));
    static QRegularExpression const kPopoverRe(QStringLiteral("\\bTheme\\.popover(?![A-Za-z0-9_])"));

    int warnings = 0;
    QStringList files;
    QDirIterator it(qmlRoot, { QStringLiteral("*.qml") }, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        files.append(it.next());
    files.sort();

    for (QString const& path : files) {
        QFileInfo const fi(path);
        if (kAllowedFiles.contains(fi.fileName()))
            continue;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
            continue;
        QString const rel = dir.relativeFilePath(path);
        QTextStream ts(&f);
        int lineNo = 0;
        while (!ts.atEnd()) {
            ++lineNo;
            QString const line = ts.readLine();
            QString const trimmed = line.trimmed();
            if (trimmed.startsWith(QLatin1String("//")) || trimmed.startsWith(QLatin1String("/*")) || trimmed.startsWith(QLatin1String("*")))
                continue;
            // Strip inline // comments before matching.
            int const commentIdx = trimmed.indexOf(QLatin1String("//"));
            QString const code = (commentIdx >= 0) ? trimmed.left(commentIdx) : trimmed;

            QString rule;
            if (kFrostedRe.match(code).hasMatch())
                rule = QStringLiteral("FrostedBackdrop {");
            else if (kShadowRe.match(code).hasMatch())
                rule = QStringLiteral("SoftShadow {");
            else if (kPopoverRe.match(code).hasMatch())
                rule = QStringLiteral("Theme.popover");

            if (!rule.isEmpty()) {
                ++warnings;
                std::cout << "ravel-shell: verify-glass WARN [lint] "
                          << rel.toStdString() << ':' << lineNo << ": "
                          << rule.toStdString() << " — "
                          << trimmed.left(120).toStdString() << '\n';
            }
        }
    }

    std::cout << "ravel-shell: verify-glass [lint] " << warnings
              << " warning(s) (warn-only mode, 0 failures)\n" << std::flush;
    return warnings;
}

} // namespace

bool runVerifyGlass(VerifyContext& ctx)
{
    QTimer::singleShot(100, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        QString const verifySandboxConfigPath = ctx.verifySandboxConfigPath;
        QString const verifySandboxThemePath = ctx.verifySandboxThemePath;

        int failures = 0;
        auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
            std::cout << "ravel-shell: verify-glass [" << name.toStdString() << "] "
                      << (ok ? "PASS" : "FAIL")
                      << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                      << std::flush;
            if (!ok)
                ++failures;
        };
        auto pumpMs = [&](int ms) {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < ms) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 12);
                QThread::msleep(8);
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 12);
        };
        auto pumpUntil = [&](auto&& pred, int timeoutMs) -> bool {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < timeoutMs) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 12);
                if (pred())
                    return true;
                QThread::msleep(10);
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 12);
            return pred();
        };

        auto* rootObj = engine.rootObjects().first();
        auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
        auto* tabMgr = rootObj->findChild<TabManager*>(QStringLiteral("tabManager"));
        auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
        auto* theme = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("Theme"));
        auto* motion = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("Motion"));
        auto* tipStyle = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("RavelToolTipStyle"));

        if (!rootWindow || !tabMgr || !theme || !motion || !tipStyle || !verifyConfigSandboxDir) {
            std::cerr << "ravel-shell: verify-glass FAILED: missing core shell components\n";
            QCoreApplication::exit(1);
            return;
        }

        config->setThemeMode(QStringLiteral("dark"));
        config->setMotionMode(QStringLiteral("full"));
        config->flushPendingWrites();
        pumpMs(80);

        // 1. Token verification
        {
            double const tintA = theme->property("glassTintAlpha").toDouble();
            bool const guardOff = !theme->property("glassGuardEnabled").toBool();
            double const guardA = theme->property("glassGuardAlpha").toDouble();
            int const rCard = theme->property("glassRadius").toInt();
            int const rPopout = theme->property("popoutRadius").toInt();
            int const rPanel = theme->property("glassRadiusPanel").toInt();
            int const rTip = theme->property("glassRadiusTip").toInt();
            QVariantMap const sCard = theme->property("glassShadowCard").toMap();
            QVariantMap const sPanel = theme->property("glassShadowPanel").toMap();
            QVariantMap const sTip = theme->property("glassShadowTip").toMap();
            bool const sCardOk = near(sCard.value(QStringLiteral("sigma")).toDouble(), 12.0)
                && near(sCard.value(QStringLiteral("spread")).toDouble(), 28.0)
                && near(sCard.value(QStringLiteral("offsetY")).toDouble(), 6.0);
            bool const sPanelOk = near(sPanel.value(QStringLiteral("sigma")).toDouble(), 18.0)
                && near(sPanel.value(QStringLiteral("spread")).toDouble(), 40.0)
                && near(sPanel.value(QStringLiteral("offsetY")).toDouble(), 12.0);
            bool const sTipOk = near(sTip.value(QStringLiteral("sigma")).toDouble(), 7.0)
                && near(sTip.value(QStringLiteral("spread")).toDouble(), 14.0)
                && near(sTip.value(QStringLiteral("offsetY")).toDouble(), 3.0);
            bool const motionOk = motion->property("glassIn").toInt() == motion->property("quick").toInt()
                && motion->property("glassOut").toInt() == motion->property("fast").toInt()
                && near(motion->property("glassFromScale").toDouble(), 0.96)
                && near(motion->property("glassLeaveScale").toDouble(), 0.98);
            bool const darkWashOk = near(theme->property("spaceHeaderWashAlpha").toDouble(), 0.14);
            config->setThemeMode(QStringLiteral("light"));
            pumpMs(40);
            bool const lightWashOk = near(theme->property("spaceHeaderWashAlpha").toDouble(), 0.10);
            config->setThemeMode(QStringLiteral("dark"));
            pumpMs(40);

            bool const ok = colorNear(theme->property("glassTint").value<QColor>(), config->glassColor())
                && tintA >= 0.76 && tintA <= 0.86
                && guardOff && near(guardA, 0.92)
                && rCard == rPopout && rPanel == rCard + 4 && rTip == 8
                && sCardOk && sPanelOk && sTipOk
                && motionOk && darkWashOk && lightWashOk;
            reportStep(QStringLiteral("tokens"), ok,
                QStringLiteral("tintA=%1 guardEnabled=%2 guardA=%3 radii=%4/%5/%6 shadows=%7/%8/%9 motion=%10 wash=0.14/0.10(%11/%12)")
                    .arg(tintA, 0, 'f', 2)
                    .arg(guardOff ? "false" : "true")
                    .arg(guardA, 0, 'f', 2)
                    .arg(rCard).arg(rPanel).arg(rTip)
                    .arg(sCardOk ? "ok" : "bad").arg(sPanelOk ? "ok" : "bad").arg(sTipOk ? "ok" : "bad")
                    .arg(motionOk ? "ok" : "bad")
                    .arg(darkWashOk ? "ok" : "bad").arg(lightWashOk ? "ok" : "bad"));
        }

        // 2. Custom popover colour override in theme.toml still wins
        {
            QString const themeDir = QFileInfo(verifySandboxThemePath).absolutePath();
            QDir().mkpath(themeDir);
            QFile tf(verifySandboxThemePath);
            bool wrote = tf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
            if (wrote) {
                tf.write("[colors]\npopover = \"#332244\"\n");
                tf.close();
            }
            config->loadFromPaths(verifySandboxConfigPath, verifySandboxThemePath, /*watchFiles=*/true);
            pumpMs(60);
            bool const customActive = config->hasCustomPopoverColor()
                && colorNear(theme->property("glassTint").value<QColor>(), QColor(QStringLiteral("#332244")));
            QFile::remove(verifySandboxThemePath);
            config->loadFromPaths(verifySandboxConfigPath, verifySandboxThemePath, /*watchFiles=*/true);
            config->setThemeMode(QStringLiteral("dark"));
            pumpMs(60);
            bool const restored = !config->hasCustomPopoverColor()
                && colorNear(theme->property("glassTint").value<QColor>(), config->glassColor());
            reportStep(QStringLiteral("custom-popover-override"), wrote && customActive && restored,
                QStringLiteral("wrote=%1 customActive=%2 restored=%3")
                    .arg(wrote).arg(customActive).arg(restored));
        }

        // 3. Instantiate and verify GlassBackground, GlassPopup, and GlassHighlight
        {
            static char const* const kProbeQml = R"QML(
import QtQuick
import QtQuick.Controls
import Ravel.Shell

Item {
    id: probeRoot
    width: 400
    height: 300

    GlassBackground { id: bgCard; objectName: "probeBgCard"; width: 120; height: 60; size: "card"; active: true }
    GlassBackground { id: bgPanel; objectName: "probeBgPanel"; width: 120; height: 60; size: "panel"; active: true }
    GlassBackground { id: bgTip; objectName: "probeBgTip"; width: 120; height: 32; size: "tip"; active: true }
    GlassBackground { id: bgSolid; objectName: "probeBgSolid"; width: 120; height: 32; size: "tip"; solid: true; active: true }
    GlassBackground { id: bgMedia; objectName: "probeBgMedia"; width: 120; height: 32; variant: "media"; active: true }

    Item {
        id: rowHost
        width: 180
        height: 120
        Item { id: r0; y: 0; width: 180; height: 28 }
        Item { id: r1; y: 30; width: 180; height: 28 }
        GlassHighlight { id: hlItem; objectName: "probeHlItem"; targetItem: r0; size: "card" }
        GlassHighlight { id: hlIdx; objectName: "probeHlIdx"; targetIndex: 2; rowHeight: 44; size: "panel"; current: true; highlighted: true }
    }

    GlassPopup {
        id: hostPopup
        objectName: "probeHostPopup"
        x: 40; y: 50; width: 160; height: 100
    }
    GlassPopup {
        id: subPopup
        objectName: "probeSubPopup"
        hostPopupItem: hostPopup.contentItem
        x: 20; y: 12; width: 120; height: 60
    }

    function setHlRow(idx) {
        hlItem.targetItem = (idx === 0) ? r0 : r1
    }
}
)QML";
            QQmlComponent comp(&engine);
            comp.setData(kProbeQml, QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/verify_glass_probe.qml")));
            QObject* probe = comp.create();
            QQuickItem* probeItem = qobject_cast<QQuickItem*>(probe);
            if (!probe || !probeItem) {
                reportStep(QStringLiteral("components"), false, comp.errorString());
            } else {
                probeItem->setParentItem(rootWindow->contentItem());
                pumpMs(60);

                auto* bgCard = probeItem->findChild<QObject*>(QStringLiteral("probeBgCard"));
                auto* bgPanel = probeItem->findChild<QObject*>(QStringLiteral("probeBgPanel"));
                auto* bgTip = probeItem->findChild<QObject*>(QStringLiteral("probeBgTip"));
                auto* bgSolid = probeItem->findChild<QObject*>(QStringLiteral("probeBgSolid"));
                auto* bgMedia = probeItem->findChild<QObject*>(QStringLiteral("probeBgMedia"));
                auto* hlItem = probeItem->findChild<QObject*>(QStringLiteral("probeHlItem"));
                auto* hlIdx = probeItem->findChild<QObject*>(QStringLiteral("probeHlIdx"));
                auto* hostPop = probe->findChild<QObject*>(QStringLiteral("probeHostPopup"));
                auto* subPop = probe->findChild<QObject*>(QStringLiteral("probeSubPopup"));

                auto* winSrc = rootWindow->property("popoverBackdropSource").value<QObject*>();
                bool const bgCardOk = bgCard
                    && bgCard->property("isGlassBackground").toBool()
                    && !bgCard->property("solid").toBool()
                    && near(bgCard->property("guardAlpha").toDouble(), bgCard->property("tintColor").value<QColor>().alphaF())
                    && bgCard->property("resolvedSourceItem").value<QObject*>() == winSrc;
                bool const bgPanelOk = bgPanel
                    && near(bgPanel->property("radius").toDouble(), theme->property("glassRadiusPanel").toDouble())
                    && near(bgPanel->property("shadowSigma").toDouble(), 18.0);
                bool const bgTipFrostedOk = bgTip
                    && !bgTip->property("solid").toBool()
                    && near(bgTip->property("radius").toDouble(), 8.0)
                    && near(bgTip->property("shadowSigma").toDouble(), 7.0)
                    && findItemByName(bgTip, QStringLiteral("glassBackgroundFrosted")) != nullptr;
                bool const bgSolidOk = bgSolid
                    && bgSolid->property("solid").toBool()
                    && findItemByName(bgSolid, QStringLiteral("glassBackgroundFrosted")) == nullptr
                    && findItemByName(bgSolid, QStringLiteral("glassBackgroundSolid")) != nullptr
                    && findItemByName(bgSolid, QStringLiteral("glassBackgroundSolid"))->isVisible();
                bool const bgMediaOk = bgMedia
                    && bgMedia->property("isMedia").toBool()
                    && colorNear(bgMedia->property("tintColor").value<QColor>(), theme->property("glassMediaTint").value<QColor>());
                bool const hlOk = hlItem && hlIdx
                    && hlItem->property("isGlassHighlight").toBool()
                    && near(hlItem->property("radius").toDouble(), theme->property("glassRowRadius").toDouble())
                    && near(hlIdx->property("radius").toDouble(), theme->property("glassRowRadiusPanel").toDouble())
                    && colorNear(hlItem->property("color").value<QColor>(), theme->property("glassHover").value<QColor>())
                    && colorNear(hlIdx->property("color").value<QColor>(), theme->property("glassCurrentHover").value<QColor>());

                bool popupOk = false;
                if (hostPop && subPop) {
                    QMetaObject::invokeMethod(hostPop, "open");
                    QMetaObject::invokeMethod(subPop, "open");
                    pumpMs(180);
                    QMetaObject::invokeMethod(subPop, "syncBackdropOffset");
                    QMetaObject::invokeMethod(hostPop, "updateAnchorOrigin",
                        Q_ARG(QVariant, 40.0), Q_ARG(QVariant, 50.0), Q_ARG(QVariant, 40.0), Q_ARG(QVariant, 50.0));
                    double const offX = subPop->property("backdropOffsetX").toDouble();
                    double const offY = subPop->property("backdropOffsetY").toDouble();
                    bool const zOk = hostPop->property("zMenu").toInt() == 100
                        && hostPop->property("zSubmenu").toInt() == 105
                        && hostPop->property("zPanel").toInt() == 220
                        && hostPop->property("zTooltip").toInt() == 2000000;
                    popupOk = zOk && hostPop->property("isOpen").toBool()
                        && hostPop->property("transformOrigin").toInt() == QQuickItem::TopLeft
                        && offX > 0.0 && offY > 0.0;
                    QMetaObject::invokeMethod(subPop, "closeImmediately");
                    QMetaObject::invokeMethod(hostPop, "closeImmediately");
                    pumpMs(40);
                }

                // Reduced & Off mode checks on GlassPopup
                config->setMotionMode(QStringLiteral("reduced"));
                pumpMs(30);
                bool const reducedOk = hostPop && hostPop->property("enter").value<QObject*>() != nullptr;
                config->setMotionMode(QStringLiteral("off"));
                pumpMs(30);
                bool const offOk = hostPop && hostPop->property("enter").value<QObject*>() == nullptr
                    && hostPop->property("exit").value<QObject*>() == nullptr;
                config->setMotionMode(QStringLiteral("full"));
                pumpMs(30);

                probeItem->setParentItem(nullptr);
                delete probe;
                probe = nullptr;
                probeItem = nullptr;
                pumpMs(40);

                bool const ok = bgCardOk && bgPanelOk && bgTipFrostedOk && bgSolidOk
                    && bgMediaOk && hlOk && popupOk && reducedOk && offOk;
                reportStep(QStringLiteral("components"), ok,
                    QStringLiteral("card=%1 panel=%2 tipFrosted=%3 solid=%4 media=%5 highlight=%6 popup=%7 reduced=%8 off=%9")
                        .arg(bgCardOk).arg(bgPanelOk).arg(bgTipFrostedOk).arg(bgSolidOk)
                        .arg(bgMediaOk).arg(hlOk).arg(popupOk).arg(reducedOk).arg(offOk));
            }
        }

        // 4. Contrast guard math & WCAG 2.1 secondary text contrast >= 4.5:1 (§1, §3.2, §4)
        {
            struct ContrastCase {
                char const* name;
                Rgb backdrop;
                Rgb tint;
                double tintA;
                Rgb space;
                double spaceA;
                Rgb ink;
                double textSecondaryA;
            };
            Rgb const white { 1.0, 1.0, 1.0 };
            Rgb const black { 0.0, 0.0, 0.0 };
            double const guardA = 0.92;
            double const guardLo = 0.15;
            double const guardHi = 0.70;

            ContrastCase const cases[] = {
                { "dark/white", white, rgbFromQColor(QColor(QStringLiteral("#1E1D22"))), 0.80,
                    rgbFromQColor(QColor(QStringLiteral("#7AA2F7"))), 0.08, white, 0.62 },
                { "dark/black", black, rgbFromQColor(QColor(QStringLiteral("#1E1D22"))), 0.80,
                    rgbFromQColor(QColor(QStringLiteral("#7AA2F7"))), 0.08, white, 0.62 },
                { "light/white", white, rgbFromQColor(QColor(QStringLiteral("#F3F2F5"))), 0.82,
                    rgbFromQColor(QColor(QStringLiteral("#3D6FE0"))), 0.08, black, 0.60 },
                { "light/black", black, rgbFromQColor(QColor(QStringLiteral("#F3F2F5"))), 0.82,
                    rgbFromQColor(QColor(QStringLiteral("#3D6FE0"))), 0.08, black, 0.60 },
            };

            bool allOk = true;
            QStringList parts;
            for (ContrastCase const& c : cases) {
                Rgb const offBg = compositeGlass(c.backdrop, c.tint, c.tintA, c.space, c.spaceA, false, guardA, guardLo, guardHi);
                Rgb const onBg = compositeGlass(c.backdrop, c.tint, c.tintA, c.space, c.spaceA, true, guardA, guardLo, guardHi);
                Rgb const offText = mixRgb(offBg, c.ink, c.textSecondaryA);
                Rgb const onText = mixRgb(onBg, c.ink, c.textSecondaryA);
                double const offCr = wcagContrast(offBg, offText);
                double const onCr = wcagContrast(onBg, onText);
                if (onCr < 4.5)
                    allOk = false;
                parts << QStringLiteral("%1: off=%2(%3:1) on=%4(%5:1)")
                    .arg(QString::fromLatin1(c.name))
                    .arg(toHex(offBg)).arg(offCr, 0, 'f', 2)
                    .arg(toHex(onBg)).arg(onCr, 0, 'f', 2);
            }
            reportStep(QStringLiteral("contrast-guard"), allOk, parts.join(QStringLiteral(" | ")));
        }

        // 5. Settings -> Automation Space headers (and optional before/after screenshots)
        QString createdWorkSpaceId;
        QString createdAutoSpaceId;
        {
            config->setChromeMode(QStringLiteral("sidebar"));
            config->setAutomationEnabled(true);
            config->setAutomationSpaceEnabled(true);
            createdAutoSpaceId = tabMgr->ensureAutomationSpace();
            createdWorkSpaceId = tabMgr->createWorkspace(
                QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
            config->flushPendingWrites();

            tabMgr->openSettings(QStringLiteral("automation"));
            pumpUntil([&]() {
                return tabMgr->activeInternalPage() == QStringLiteral("settings")
                    && findItemByName(rootWindow->contentItem(), QStringLiteral("settingsAutomationPerSpaceList")) != nullptr;
            }, 1500);
            pumpMs(120);

            auto* settingsPage = findItemByName(rootWindow->contentItem(), QStringLiteral("settingsPage_"), true);
            auto* flick = settingsPage ? findItemByName(settingsPage, QStringLiteral("settingsContentFlickable")) : nullptr;
            auto* perSpaceTitle = settingsPage ? findItemByName(settingsPage, QStringLiteral("settingsAutomationPerSpaceTitle")) : nullptr;
            if (auto* toast = findItemByName(rootWindow->contentItem(), QStringLiteral("chromeToastBanner")))
                QMetaObject::invokeMethod(toast, "dismiss");
            if (auto* tray = findItemByName(rootWindow->contentItem(), QStringLiteral("sidebarTray")))
                QMetaObject::invokeMethod(tray, "dismissChromeError");

            if (flick && perSpaceTitle) {
                auto* contentItem = flick->property("contentItem").value<QQuickItem*>();
                if (contentItem) {
                    qreal const targetY = perSpaceTitle->mapToItem(contentItem, QPointF(0, 0)).y() - 18.0;
                    qreal const maxY = std::max(0.0, flick->property("contentHeight").toDouble() - flick->height());
                    flick->setProperty("contentY", std::clamp(targetY, 0.0, maxY));
                }
            }
            pumpMs(120);

            QString const shotDir = qEnvironmentVariable("RAVEL_GLASS_SHOT_DIR");
            if (!shotDir.isEmpty()) {
                QDir().mkpath(shotDir);
                config->setThemeMode(QStringLiteral("dark"));
                config->flushPendingWrites();
                pumpMs(220);
                rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-automation-dark.png")));
                config->setThemeMode(QStringLiteral("light"));
                config->flushPendingWrites();
                pumpMs(220);
                rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-automation-light.png")));
                config->setThemeMode(QStringLiteral("dark"));
                config->flushPendingWrites();
                pumpMs(120);
            }

            auto* defaultHeader = findItemByName(rootWindow->contentItem(), QStringLiteral("settingsAutomationSpaceHeader_default"));
            auto* washItem = defaultHeader ? findItemByName(defaultHeader, QStringLiteral("spaceTintHeaderWash")) : nullptr;
            auto* dotItem = defaultHeader ? findItemByName(defaultHeader, QStringLiteral("settingsAutomationSpaceDot_default")) : nullptr;
            if (washItem) {
                double const alphaDark = defaultHeader->property("washAlpha").toDouble();
                double const fadeStop = defaultHeader->property("washFadeStop").toDouble();
                QColor const spaceCol = defaultHeader->property("spaceColor").value<QColor>();

                Rgb const darkBase = mixRgb(rgbFromQColor(QColor(QStringLiteral("#111318"))), { 1, 1, 1 }, 0.045);
                Rgb const darkHdr = mixRgb(darkBase, { 1, 1, 1 }, 0.02);
                Rgb const darkWash = mixRgb(darkHdr, rgbFromQColor(spaceCol), alphaDark);
                double const darkCr = wcagContrast(darkWash, mixRgb(darkWash, { 1, 1, 1 }, 0.92));

                config->setThemeMode(QStringLiteral("light"));
                pumpMs(60);
                double const alphaLight = defaultHeader->property("washAlpha").toDouble();
                Rgb const lightBase = mixRgb(rgbFromQColor(QColor(QStringLiteral("#FFFFFF"))), { 0, 0, 0 }, 0.03);
                Rgb const lightHdr = mixRgb(lightBase, { 0, 0, 0 }, 0.018);
                Rgb const lightWash = mixRgb(lightHdr, rgbFromQColor(spaceCol), alphaLight);
                double const lightCr = wcagContrast(lightWash, mixRgb(lightWash, { 0, 0, 0 }, 0.88));
                config->setThemeMode(QStringLiteral("dark"));
                pumpMs(60);

                bool const ok = near(alphaDark, 0.14) && near(alphaLight, 0.10)
                    && near(fadeStop, 0.60) && dotItem != nullptr
                    && darkCr >= 4.5 && lightCr >= 4.5;
                reportStep(QStringLiteral("space-tint-header"), ok,
                    QStringLiteral("alpha=%1/%2 fadeStop=%3 dot=%4 contrast=%5:1/%6:1")
                        .arg(alphaDark, 0, 'f', 2).arg(alphaLight, 0, 'f', 2)
                        .arg(fadeStop, 0, 'f', 2)
                        .arg(dotItem ? "kept" : "missing")
                        .arg(darkCr, 0, 'f', 2).arg(lightCr, 0, 'f', 2));
            } else {
                std::cout << "ravel-shell: verify-glass [space-tint-header] INFO — pre-SpaceTintHeader baseline (no wash item yet)\n"
                          << std::flush;
            }
        }

        // 6. 31-surface audit (REPORTING-ONLY in batch 1)
        {
            // Bring up Settings -> General (for SettingsDropdown) and capture its subtree.
            tabMgr->openSettings(QStringLiteral("general"));
            pumpUntil([&]() {
                return findItemByName(rootWindow->contentItem(), QStringLiteral("settingsControl_search_engine")) != nullptr;
            }, 1200);
            pumpMs(60);
            QList<QObject*> settingsObjects;
            QSet<QObject*> settingsVisited;
            collectSubtree(rootWindow, settingsObjects, settingsVisited);

            // Also ensure a regular tab exists so WebCanvasFrame overlays are alive.
            int const probeTabId = tabMgr->createTab(QStringLiteral("about:blank"), true, -1, true);
            pumpUntil([&]() { return tabMgr->activeWebView() != nullptr; }, 1500);
            pumpMs(80);

            // Trigger PageProblemCard once so its Loader activates and stays alive for audit #8.
            if (auto* probeView = tabMgr->activeWebView()) {
                probeView->setCrashStateForTesting(true, false);
                pumpUntil([&]() {
                    return findItemByName(rootWindow->contentItem(), QStringLiteral("pageProblemCard_"), true) != nullptr;
                }, 1500);
                probeView->setCrashStateForTesting(false, false);
                pumpMs(60);
            }

            // Optional batch-2 before/after screenshots of all 9 reference surfaces (dark + light).
            QString const batch2ShotDir = qEnvironmentVariable("RAVEL_GLASS_SHOT_DIR");
            if (!batch2ShotDir.isEmpty()) {
                QDir().mkpath(batch2ShotDir);
                LoopbackVerifyHttpServer shotServer;
                shotServer.start();
                QString const shotUrl = shotServer.port() > 0
                    ? QStringLiteral("http://127.0.0.1:%1/glass-shot").arg(shotServer.port())
                    : QStringLiteral("https://example.invalid/articles/glass-design");

                auto* chromeHost = findItemByName(rootWindow->contentItem(), QStringLiteral("chromeHost"));
                if (chromeHost)
                    chromeHost->setProperty("windowActiveOverride", true);
                if (auto* toast = findItemByName(rootWindow->contentItem(), QStringLiteral("chromeToastBanner")))
                    QMetaObject::invokeMethod(toast, "dismiss");
                if (auto* tray = findItemByName(rootWindow->contentItem(), QStringLiteral("sidebarTray")))
                    QMetaObject::invokeMethod(tray, "dismissChromeError");

                int const shotTabId = tabMgr->createTab(shotUrl, true, -1, true);
                pumpUntil([&]() { return tabMgr->activeTabId() == shotTabId && tabMgr->activeWebView() != nullptr; }, 2000);
                pumpMs(300);

                auto shootPair = [&](QString const& name) {
                    config->setThemeMode(QStringLiteral("dark"));
                    config->flushPendingWrites();
                    pumpMs(200);
                    rootWindow->grabWindow().save(QDir(batch2ShotDir).filePath(name + QStringLiteral("-dark.png")));
                    config->setThemeMode(QStringLiteral("light"));
                    config->flushPendingWrites();
                    pumpMs(200);
                    rootWindow->grabWindow().save(QDir(batch2ShotDir).filePath(name + QStringLiteral("-light.png")));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->flushPendingWrites();
                    pumpMs(120);
                };

                auto* sidebar = findItemByName(rootWindow->contentItem(), QStringLiteral("sidebar"));
                auto* sidebarList = findItemByName(rootWindow->contentItem(), QStringLiteral("sidebarList"));
                auto* urlPill = findItemByName(rootWindow->contentItem(), QStringLiteral("urlPill"));
                auto* tabHoverPopover = rootWindow->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                auto* siteControlsPopover = rootWindow->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
                auto* stackPopover = rootWindow->findChild<QObject*>(QStringLiteral("stackPopover"));
                auto* selectPopup = rootWindow->findChild<QObject*>(QStringLiteral("selectPopup"));
                auto* autofillPopup = rootWindow->findChild<QObject*>(QStringLiteral("autofillPopup"));
                auto* actionToast = rootWindow->findChild<QObject*>(QStringLiteral("actionToastBanner"));
                auto* confirmCard = rootWindow->findChild<QObject*>(QStringLiteral("spaceMoveConfirmCard"));
                auto* archiveDrawer = findItemByName(rootWindow->contentItem(), QStringLiteral("archiveDrawer"));
                auto* activeView = tabMgr->activeWebView();

                auto rowForTab = [&](int tid) -> QQuickItem* {
                    if (!sidebarList)
                        return nullptr;
                    QVariant v;
                    QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tid));
                    return qobject_cast<QQuickItem*>(v.value<QObject*>());
                };

                // 1. TabHoverPopover
                if (tabHoverPopover) {
                    QQuickItem* row = rowForTab(shotTabId);
                    if (!row)
                        row = sidebarList;
                    if (row) {
                        QMetaObject::invokeMethod(tabHoverPopover, "openForRow",
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))));
                        pumpUntil([&]() {
                            return tabHoverPopover->property("visible").toBool()
                                && tabHoverPopover->property("opacity").toDouble() > 0.9;
                        }, 1500);
                        shootPair(QStringLiteral("tab-hover"));
                        QMetaObject::invokeMethod(tabHoverPopover, "dismiss", Q_ARG(bool, true));
                        pumpMs(80);
                    }
                }

                // 2. SiteControlPopover
                if (siteControlsPopover) {
                    QQuickItem* scAnchor = urlPill ? urlPill : sidebar;
                    QMetaObject::invokeMethod(siteControlsPopover, "openNear",
                        Q_ARG(QQuickItem*, scAnchor), Q_ARG(bool, false));
                    pumpUntil([&]() {
                        return siteControlsPopover->property("visible").toBool()
                            && siteControlsPopover->property("opacity").toDouble() > 0.9;
                    }, 1500);
                    shootPair(QStringLiteral("site-controls"));
                    QMetaObject::invokeMethod(siteControlsPopover, "close");
                    pumpMs(160);
                }

                // 3. StackPopover (default windowRadius=10 and windowRadius=24 proof)
                if (stackPopover) {
                    int const st1 = tabMgr->createTab(shotUrl, false, -1, true);
                    int const st2 = tabMgr->createTab(shotUrl, false, -1, true);
                    tabMgr->setTabPinned(st1, true);
                    tabMgr->setTabPinned(st2, true);
                    QString const stackId = tabMgr->stackTabs(st1, st2);
                    pumpMs(140);
                    QQuickItem* stAnchor = nullptr;
                    if (sidebarList && !stackId.isEmpty()) {
                        QVariant sv;
                        QMetaObject::invokeMethod(sidebarList, "rowItemForStack", Q_RETURN_ARG(QVariant, sv), Q_ARG(QVariant, stackId));
                        stAnchor = qobject_cast<QQuickItem*>(sv.value<QObject*>());
                    }
                    if (!stAnchor)
                        stAnchor = rowForTab(st1);
                    if (!stAnchor)
                        stAnchor = sidebarList;
                    if (!stackId.isEmpty() && stAnchor) {
                        int const origRadius = config->windowRadius();
                        config->setWindowRadius(10);
                        pumpMs(60);
                        QMetaObject::invokeMethod(stackPopover, "openForStack",
                            Q_ARG(QVariant, stackId),
                            Q_ARG(QVariant, QStringLiteral("Design")),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(stAnchor))),
                            Q_ARG(QVariant, false));
                        pumpUntil([&]() {
                            return stackPopover->property("visible").toBool()
                                && stackPopover->property("opacity").toDouble() > 0.9;
                        }, 1500);
                        shootPair(QStringLiteral("stack-popover"));

                        config->setWindowRadius(24);
                        pumpMs(120);
                        shootPair(QStringLiteral("stack-popover-r24"));
                        config->setWindowRadius(origRadius);
                        pumpMs(60);
                        QMetaObject::invokeMethod(stackPopover, "close");
                        pumpMs(160);
                    }
                    tabMgr->unstackTab(st2);
                    tabMgr->closeTab(st2);
                    tabMgr->closeTab(st1);
                    pumpMs(80);
                }

                tabMgr->activateTab(shotTabId);
                pumpUntil([&]() { return tabMgr->activeTabId() == shotTabId && tabMgr->activeWebView() != nullptr; }, 1500);
                activeView = tabMgr->activeWebView();

                // 4. SelectPopup
                if (selectPopup && activeView) {
                    QVariantList items;
                    items.append(QVariantMap { { QStringLiteral("type"), QStringLiteral("group") }, { QStringLiteral("label"), QStringLiteral("Appearance") } });
                    items.append(QVariantMap { { QStringLiteral("type"), QStringLiteral("option") }, { QStringLiteral("id"), 1 }, { QStringLiteral("label"), QStringLiteral("Dark") }, { QStringLiteral("grouped"), true }, { QStringLiteral("selected"), true }, { QStringLiteral("disabled"), false } });
                    items.append(QVariantMap { { QStringLiteral("type"), QStringLiteral("option") }, { QStringLiteral("id"), 2 }, { QStringLiteral("label"), QStringLiteral("Light") }, { QStringLiteral("grouped"), true }, { QStringLiteral("selected"), false }, { QStringLiteral("disabled"), false } });
                    items.append(QVariantMap { { QStringLiteral("type"), QStringLiteral("option") }, { QStringLiteral("id"), 3 }, { QStringLiteral("label"), QStringLiteral("System") }, { QStringLiteral("grouped"), true }, { QStringLiteral("selected"), false }, { QStringLiteral("disabled"), false } });
                    items.append(QVariantMap { { QStringLiteral("type"), QStringLiteral("separator") } });
                    items.append(QVariantMap { { QStringLiteral("type"), QStringLiteral("option") }, { QStringLiteral("id"), 4 }, { QStringLiteral("label"), QStringLiteral("Match desktop") }, { QStringLiteral("grouped"), false }, { QStringLiteral("selected"), false }, { QStringLiteral("disabled"), false } });
                    QVariantMap req {
                        { QStringLiteral("requestId"), QStringLiteral("glass-shot-select") },
                        { QStringLiteral("kind"), QStringLiteral("select") },
                        { QStringLiteral("x"), 160.0 },
                        { QStringLiteral("y"), 120.0 },
                        { QStringLiteral("width"), 200.0 },
                        { QStringLiteral("height"), 34.0 },
                        { QStringLiteral("items"), items },
                    };
                    QMetaObject::invokeMethod(selectPopup, "openFor",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                        Q_ARG(QVariant, req));
                    pumpUntil([&]() {
                        return selectPopup->property("visible").toBool()
                            && selectPopup->property("opacity").toDouble() > 0.9;
                    }, 1500);
                    shootPair(QStringLiteral("select-popup"));
                    QMetaObject::invokeMethod(selectPopup, "closeQuietly");
                    pumpMs(100);
                }

                // 5. AutofillPopup
                if (autofillPopup && activeView) {
                    QVariantList entries;
                    entries.append(QVariantMap {
                        { QStringLiteral("providerId"), QStringLiteral("1password") },
                        { QStringLiteral("itemId"), QStringLiteral("shot-1") },
                        { QStringLiteral("title"), QStringLiteral("GitHub") },
                        { QStringLiteral("username"), QStringLiteral("erik@ravelbrowser.com") },
                        { QStringLiteral("providerName"), QStringLiteral("1Password") },
                        { QStringLiteral("hasTotp"), true },
                    });
                    entries.append(QVariantMap {
                        { QStringLiteral("providerId"), QStringLiteral("ravault") },
                        { QStringLiteral("itemId"), QStringLiteral("shot-2") },
                        { QStringLiteral("title"), QStringLiteral("GitHub Work") },
                        { QStringLiteral("username"), QStringLiteral("dev@ravelbrowser.com") },
                        { QStringLiteral("providerName"), QStringLiteral("Ravault") },
                        { QStringLiteral("hasTotp"), false },
                    });
                    QVariantMap fieldRect {
                        { QStringLiteral("x"), 160.0 },
                        { QStringLiteral("y"), 120.0 },
                        { QStringLiteral("width"), 260.0 },
                        { QStringLiteral("height"), 34.0 },
                    };
                    QMetaObject::invokeMethod(autofillPopup, "openForField",
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(activeView))),
                        Q_ARG(QVariant, fieldRect),
                        Q_ARG(QVariant, QStringLiteral("https://github.com")),
                        Q_ARG(QVariant, QStringLiteral("github.com")),
                        Q_ARG(QVariant, entries),
                        Q_ARG(QVariant, QStringLiteral("username")),
                        Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, true));
                    pumpUntil([&]() {
                        return autofillPopup->property("visible").toBool()
                            && autofillPopup->property("opacity").toDouble() > 0.9;
                    }, 1500);
                    shootPair(QStringLiteral("autofill-popup"));
                    QMetaObject::invokeMethod(autofillPopup, "closeInternally");
                    pumpMs(100);
                }

                // 6. ToastBanner
                if (actionToast) {
                    QMetaObject::invokeMethod(actionToast, "showToast",
                        Q_ARG(QVariant, QStringLiteral("Link copied to clipboard")),
                        Q_ARG(QVariant, true),
                        Q_ARG(QVariant, QStringLiteral("Undo")),
                        Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, QStringLiteral("check")));
                    pumpMs(350);
                    shootPair(QStringLiteral("toast-banner"));
                    QMetaObject::invokeMethod(actionToast, "dismiss");
                    pumpMs(180);
                }

                // 7. PageProblemCard
                if (activeView) {
                    activeView->setCrashStateForTesting(true, false);
                    pumpUntil([&]() {
                        auto* card = findItemByName(rootWindow->contentItem(), QStringLiteral("pageProblemCard_"), true);
                        return card && card->isVisible() && card->opacity() > 0.95;
                    }, 1500);
                    pumpMs(260);
                    shootPair(QStringLiteral("page-problem"));
                    activeView->setCrashStateForTesting(false, false);
                    pumpMs(180);
                }

                // 8. SpaceMoveConfirmCard
                if (confirmCard) {
                    QString const sandboxWs = tabMgr->createWorkspace(
                        QStringLiteral("Research"), QString(), QColor(QStringLiteral("#F7768E")));
                    config->setSpaceLoginsMode(sandboxWs, QStringLiteral("sandboxed"));
                    config->flushPendingWrites();
                    pumpMs(60);
                    QQuickItem* moveAnchor = rowForTab(shotTabId);
                    if (!moveAnchor)
                        moveAnchor = urlPill ? urlPill : sidebar;
                    QMetaObject::invokeMethod(confirmCard, "openFor",
                        Q_ARG(QVariant, QStringLiteral("tab")),
                        Q_ARG(QVariant, QString::number(shotTabId)),
                        Q_ARG(QVariant, sandboxWs),
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(moveAnchor))),
                        Q_ARG(QVariant, QVariantMap()));
                    pumpUntil([&]() {
                        return confirmCard->property("visible").toBool()
                            && confirmCard->property("opacity").toDouble() > 0.9;
                    }, 1500);
                    shootPair(QStringLiteral("space-move-confirm"));
                    QMetaObject::invokeMethod(confirmCard, "cancelMove");
                    pumpMs(160);
                    tabMgr->deleteWorkspace(sandboxWs);
                    pumpMs(60);
                }

                // 9. ArchiveDrawer
                if (sidebar && archiveDrawer) {
                    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
                    int const ar1 = tabMgr->createTab(shotUrl, false, -1, true);
                    int const ar2 = tabMgr->createTab(shotUrl, false, -1, true);
                    tabMgr->setTabLastActiveMsForTesting(ar1, nowMs - 14LL * 3600LL * 1000LL);
                    tabMgr->setTabLastActiveMsForTesting(ar2, nowMs - 15LL * 3600LL * 1000LL);
                    tabMgr->runAutoArchivePass(nowMs);
                    pumpMs(80);
                    QMetaObject::invokeMethod(sidebar, "openArchiveDrawer");
                    pumpMs(350);
                    shootPair(QStringLiteral("archive-drawer"));
                    QMetaObject::invokeMethod(archiveDrawer, "closeDrawer");
                    pumpMs(260);
                    QVariantList const archived = tabMgr->archivedTabs();
                    for (QVariant const& av : archived) {
                        QString const aid = av.toMap().value(QStringLiteral("archiveId")).toString();
                        if (!aid.isEmpty())
                            tabMgr->forgetArchivedTab(aid);
                    }
                }

                tabMgr->closeTab(shotTabId);
                tabMgr->activateTab(probeTabId);
                if (chromeHost)
                    chromeHost->setProperty("windowActiveOverride", false);
                shotServer.stop();
                pumpMs(120);
            }

            // Instantiate tooltip background once to inspect #31.
            QObject* tipProbe = nullptr;
            auto* tipComp = tipStyle->property("backgroundComponent").value<QQmlComponent*>();
            if (tipComp) {
                tipProbe = tipComp->create();
                if (auto* tipItem = qobject_cast<QQuickItem*>(tipProbe))
                    tipItem->setParentItem(rootWindow->contentItem());
                pumpMs(30);
            }

            QList<QObject*> mainObjects;
            QSet<QObject*> mainVisited;
            collectSubtree(rootWindow, mainObjects, mainVisited);

            QList<QObject*> peekObjects;
            QSet<QObject*> peekVisited;
            if (peekWinObj)
                collectSubtree(peekWinObj, peekObjects, peekVisited);

            // Also ensure StartPage is alive if needed by checking once in resting state.
            QList<QObject*> startObjects;
            if (!findByName(mainObjects, QStringLiteral("startPageSuggestions"), false)) {
                tabMgr->closeTab(probeTabId);
                pumpMs(120);
                QSet<QObject*> sv;
                collectSubtree(rootWindow, startObjects, sv);
            }

            int const rowH = theme->property("glassRowH").toInt();
            int const rowH2 = theme->property("glassRowHTwoLine").toInt();
            static SurfaceSpec const kSurfaces[] = {
                { 1,  "Tab hover pop-out",          "tabHoverPopover",                      false, "card",  false, false, 0,     false },
                { 2,  "Site Controls",              "siteControlsPopover",                  false, "card",  false, false, 0,     false },
                { 3,  "Stack picker",               "stackPopover",                         false, "card",  false, false, rowH,  false },
                { 4,  "PopoverCard menus",          "webContextMenu",                       false, "card",  false, false, rowH,  false },
                { 5,  "Web <select> list",          "selectPopup",                          false, "card",  false, false, rowH,  false },
                { 6,  "Autofill popup",             "autofillPopup",                        false, "card",  false, false, rowH2, false },
                { 7,  "Toast banner",               "actionToastBanner",                    false, "card",  false, false, 0,     false },
                { 8,  "Page problem card",          "pageProblemCard_",                     true,  "card",  false, false, 0,     false },
                { 9,  "Space move confirm",         "spaceMoveConfirmCard",                 false, "card",  false, false, 0,     false },
                { 10, "Archived tabs drawer",       "archiveDrawer",                        false, "card",  false, false, 0,     false },
                { 11, "Downloads popover",          "downloadsPopover",                     false, "card",  false, false, 0,     false },
                { 12, "Zero-Chrome command bar",    "zeroChromeCommandBar",                 false, "card",  false, false, 0,     false },
                { 13, "Floating peek sidebar",      "sidebarPeekCard",                      false, "card",  false, false, 0,     false },
                { 14, "Fullscreen toast",           "fullscreenExitToast",                  false, "card",  false, true,  0,     false },
                { 15, "Command palette",            "commandPalette",                       false, "panel", false, false, rowH2, false },
                { 16, "History popover",            "historyPopover",                       false, "panel", false, false, rowH2, false },
                { 17, "Find bar",                   "findBar",                              false, "card",  false, false, 0,     false },
                { 18, "Onboarding wizard",          "onboardingWizard",                     false, "panel", false, false, 0,     false },
                { 19, "Settings dropdown",          "settingsControl_search_engine_popup",  false, "card",  false, false, rowH,  false },
                { 20, "Start page suggestions",     "startPageSuggestions",                 false, "card",  false, false, rowH2, false },
                { 21, "Start page add shortcut",    "startPageAddShortcutPopup",            false, "card",  false, false, 0,     false },
                { 22, "Permission prompt bar",      "pasteConfirmBar",                      false, "card",  false, false, 0,     false },
                { 23, "Auto-PiP menu",              "miniPlayerAutoPipPopup",               false, "card",  false, false, 0,     false },
                { 24, "Peek Space picker",          "peekSpacePickerPopover",               false, "card",  false, false, 0,     true  },
                { 25, "Link hover URL pill",        "hoverPreviewPill",                     false, "tip",   true,  false, 0,     false },
                { 26, "Agent control pill",         "agentControlPill_",                    true,  "tip",   true,  false, 0,     false },
                { 27, "Vim hint mode pill",         "vimHintStatusPill",                    false, "tip",   true,  false, 0,     false },
                { 28, "Drag ghost",                 "dragGhost",                            false, "card",  true,  false, 0,     false },
                { 29, "Travel ghost",               "travelGhost",                          false, "card",  true,  false, 0,     false },
                { 30, "Space-dot drop chip",        "spaceDotDropChip",                     false, "tip",   true,  false, 0,     false },
                { 31, "Tooltips",                   "ravelToolTipBackground",               false, "tip",   false, false, 0,     false },
            };

            int compliantCount = 0;
            int pendingCount = 0;
            int missingCount = 0;

            std::cout << "ravel-shell: verify-glass — 31-surface audit (reporting-only mode)\n";
            for (SurfaceSpec const& spec : kSurfaces) {
                QObject* obj = nullptr;
                QString const name = QString::fromLatin1(spec.objectName);
                if (spec.peekWindow) {
                    obj = findByName(peekObjects, name, spec.prefix);
                } else {
                    obj = findByName(mainObjects, name, spec.prefix);
                    if (!obj && !settingsObjects.isEmpty())
                        obj = findByName(settingsObjects, name, spec.prefix);
                    if (!obj && !startObjects.isEmpty())
                        obj = findByName(startObjects, name, spec.prefix);
                }
                SurfaceReport const rep = inspectSurface(obj, spec, theme);
                if (!rep.found)
                    ++missingCount;
                else if (rep.compliant)
                    ++compliantCount;
                else
                    ++pendingCount;

                QString const tag = !rep.found ? QStringLiteral("MISSING")
                    : (rep.compliant ? QStringLiteral("COMPLIANT") : QStringLiteral("PENDING"));
                std::cout << "  #" << spec.num << ' ' << spec.label
                          << " [" << spec.objectName << "] "
                          << tag.toStdString() << " — "
                          << rep.detail.toStdString() << '\n';
            }

            if (auto* wsEd = findByName(mainObjects, QStringLiteral("workspaceEditorPopover"), false)) {
                SurfaceSpec const wsSpec { 11, "Space editor", "workspaceEditorPopover", false, "card", false, false, 0, false };
                SurfaceReport const wsRep = inspectSurface(wsEd, wsSpec, theme);
                std::cout << "  #11b Space editor [workspaceEditorPopover] "
                          << (wsRep.compliant ? "COMPLIANT" : "PENDING") << " — "
                          << wsRep.detail.toStdString() << '\n';
            }

            std::cout << "ravel-shell: verify-glass [audit-summary] compliant=" << compliantCount
                      << "/31 pending=" << pendingCount
                      << "/31 missing=" << missingCount
                      << "/31 (reporting-only mode, 0 failures)\n" << std::flush;

            if (tipProbe) {
                if (auto* ti = qobject_cast<QQuickItem*>(tipProbe))
                    ti->setParentItem(nullptr);
                delete tipProbe;
                tipProbe = nullptr;
            }
            pumpMs(20);
        }

        // 7. Warn-only source lint
        QString qmlRoot = QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml");
        if (!QDir(qmlRoot).exists())
            qmlRoot = QDir::currentPath() + QStringLiteral("/shell/qml");
        runSourceLint(qmlRoot);

        // Clean up temporary Spaces
        if (!createdWorkSpaceId.isEmpty())
            tabMgr->deleteWorkspace(createdWorkSpaceId);
        if (!createdAutoSpaceId.isEmpty())
            tabMgr->deleteWorkspace(createdAutoSpaceId);
        config->resetCategory(QStringLiteral("automation"));
        config->flushPendingWrites();

        if (!qmlWarnings.isEmpty()) {
            std::cerr << "ravel-shell: verify-glass encountered " << qmlWarnings.size()
                      << " QML warning(s)\n";
            ++failures;
        }

        std::cout << "ravel-shell: verify-glass "
                  << (failures == 0 ? "PASS" : "FAIL")
                  << " (failures=" << failures << ")\n" << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
    });
    return true;
}

} // namespace Ravel
