#include "verify/VerifyGates.h"

#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadsManager.h"
#include "model/HistoryStore.h"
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
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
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
#include <QSGRendererInterface>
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

void collectSubtree(QObject* root, QList<QObject*>& out, QSet<QObject*>& visited, bool isRoot = true, bool stopAtNestedPopup = false)
{
    if (!root || visited.contains(root))
        return;
    // Skip Qt attached objects (e.g. QQuickWindowAttached) so walks never escape into rootWindow.
    char const* const cls = root->metaObject()->className();
    if (cls && std::strstr(cls, "Attached") != nullptr)
        return;
    if (!isRoot && stopAtNestedPopup && root->inherits("QQuickPopup"))
        return;
    visited.insert(root);
    out.append(root);

    for (QObject* child : root->children())
        collectSubtree(child, out, visited, false, stopAtNestedPopup);

    if (auto* item = qobject_cast<QQuickItem*>(root)) {
        for (QQuickItem* childItem : item->childItems())
            collectSubtree(childItem, out, visited, false, stopAtNestedPopup);
    }

    for (char const* propName : { "background", "contentItem", "highlightItem", "item" }) {
        if (!isRoot && std::strcmp(propName, "contentItem") == 0 && root->inherits("QQuickWindow"))
            continue;
        QVariant const v = root->property(propName);
        if (v.isValid()) {
            if (auto* obj = v.value<QObject*>())
                collectSubtree(obj, out, visited, false, stopAtNestedPopup);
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
    QObject* glassBg { nullptr };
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
    collectSubtree(surface, sub, visited, true, /*stopAtNestedPopup=*/true);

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
        r.glassBg = bg;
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
        if (!spec.expectSolid && !spec.expectMedia && theme->property("glassGuardEnabled").toBool()) {
            double const gotGuardA = bg->property("guardAlpha").toDouble();
            double const expGuardA = theme->property("glassGuardAlpha").toDouble();
            if (!near(gotGuardA, expGuardA, 0.01))
                issues << QStringLiteral("guardAlpha=%1 (want %2)").arg(gotGuardA, 0, 'f', 2).arg(expGuardA, 0, 'f', 2);
        }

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
                || oname.startsWith(QLatin1String("commandPaletteRow_"))
                || oname.startsWith(QLatin1String("menuRow_"))) {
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
            bool const guardOn = theme->property("glassGuardEnabled").toBool();
            double const guardA = theme->property("glassGuardAlpha").toDouble();
            double const guardLo = theme->property("glassGuardLo").toDouble();
            double const guardHi = theme->property("glassGuardHi").toDouble();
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
                && guardOn && near(guardA, 0.92) && near(guardLo, 0.15) && near(guardHi, 0.70)
                && rCard == rPopout && rPanel == rCard + 4 && rTip == 8
                && sCardOk && sPanelOk && sTipOk
                && motionOk && darkWashOk && lightWashOk;
            reportStep(QStringLiteral("tokens"), ok,
                QStringLiteral("tintA=%1 guardEnabled=%2 guardA=%3 guardLo=%4 guardHi=%5 radii=%6/%7/%8 shadows=%9/%10/%11 motion=%12 wash=0.14/0.10(%13/%14)")
                    .arg(tintA, 0, 'f', 2)
                    .arg(guardOn ? "true" : "false")
                    .arg(guardA, 0, 'f', 2)
                    .arg(guardLo, 0, 'f', 2)
                    .arg(guardHi, 0, 'f', 2)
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
    TextInput {
        id: outsideInput
        objectName: "probeOutsideInput"
        width: 80
        height: 20
    }

    GlassPopup {
        id: cancelPop
        objectName: "probeCancelPopup"
        wantsFocus: true
        property int showHits: 0
        property int openHits: 0
        property int focusDuringCancelHits: 0
        property int activeFocusDuringCancelHits: 0
        onPopupAboutToShow: showHits += 1
        onPopupOpened: openHits += 1
        onFocusChanged: if (_cancellingExit && focus) focusDuringCancelHits += 1
        onActiveFocusChanged: if (_cancellingExit && activeFocus) activeFocusDuringCancelHits += 1
        onVisibleChanged: if (_cancellingExit && (focus || activeFocus || cancelChildInput.activeFocus)) activeFocusDuringCancelHits += 1
        width: 140; height: 80
        contentItem: Item {
            focus: cancelPop.focus
            TextInput {
                id: cancelChildInput
                objectName: "probeCancelInput"
                focus: true
                onActiveFocusChanged: if (cancelPop._cancellingExit && activeFocus) cancelPop.activeFocusDuringCancelHits += 1
            }
        }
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
                auto* cancelPop = probe->findChild<QObject*>(QStringLiteral("probeCancelPopup"));

                auto* winSrc = rootWindow->property("popoverBackdropSource").value<QObject*>();
                bool spaceTintActiveOk = bgCard
                    && colorNear(bgCard->property("spaceTint").value<QColor>(), theme->property("glassSpaceTint").value<QColor>());
                bool spaceTintInactiveOk = false;
                if (bgCard && spaceTintActiveOk) {
                    bgCard->setProperty("active", false);
                    pumpMs(20);
                    spaceTintInactiveOk = bgCard->property("spaceTint").value<QColor>().alphaF() < 0.001;
                    bgCard->setProperty("active", true);
                    pumpMs(20);
                    spaceTintInactiveOk = spaceTintInactiveOk
                        && colorNear(bgCard->property("spaceTint").value<QColor>(), theme->property("glassSpaceTint").value<QColor>());
                }
                bool const bgCardOk = bgCard
                    && bgCard->property("isGlassBackground").toBool()
                    && !bgCard->property("solid").toBool()
                    && near(bgCard->property("guardAlpha").toDouble(), theme->property("glassGuardAlpha").toDouble())
                    && bgCard->property("resolvedSourceItem").value<QObject*>() == winSrc
                    && spaceTintActiveOk && spaceTintInactiveOk;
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
                    && colorNear(bgMedia->property("tintColor").value<QColor>(), theme->property("glassMediaTint").value<QColor>())
                    && near(bgMedia->property("guardAlpha").toDouble(), bgMedia->property("tintColor").value<QColor>().alphaF());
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

                bool cancelGuardOk = false;
                if (cancelPop) {
                    auto* outsideInput = probeItem->findChild<QQuickItem*>(QStringLiteral("probeOutsideInput"));
                    rootWindow->requestActivate();
                    pumpMs(20);
                    QMetaObject::invokeMethod(cancelPop, "open");
                    pumpUntil([&]() {
                        return cancelPop->property("visible").toBool()
                            && cancelPop->property("openHits").toInt() == 1;
                    }, 1000);
                    QMetaObject::invokeMethod(cancelPop, "close");
                    if (outsideInput)
                        outsideInput->forceActiveFocus();
                    pumpMs(10);
                    bool const outsideHadFocusBefore = outsideInput && outsideInput->hasActiveFocus();
                    QMetaObject::invokeMethod(cancelPop, "closeImmediately");
                    bool const outsideKeptFocus = outsideInput && outsideInput->hasActiveFocus();
                    cancelGuardOk = !cancelPop->property("visible").toBool()
                        && cancelPop->property("showHits").toInt() == 1
                        && cancelPop->property("openHits").toInt() == 1
                        && cancelPop->property("focusDuringCancelHits").toInt() == 0
                        && cancelPop->property("activeFocusDuringCancelHits").toInt() == 0
                        && cancelPop->property("focus").toBool()
                        && outsideHadFocusBefore
                        && outsideKeptFocus;
                }

                // Batch 3 nit: FullscreenToast keeps contrast guard off per §3.7.
                auto* fsToast = rootWindow->findChild<QObject*>(QStringLiteral("fullscreenExitToast"));
                auto* fsBackdrop = fsToast ? findItemByName(fsToast, QStringLiteral("fullscreenToastBackdrop")) : nullptr;
                bool const fsGuardOffOk = fsBackdrop
                    && near(fsBackdrop->property("guardAlpha").toDouble(),
                        readObjColor(fsBackdrop, "tintColor").alphaF(), 0.005);

                // Batch 3 nit: HistoryPopover focuses its search field when opened.
                // RAV-135: Ctrl+H opens AND closes HistoryPopover; Esc still closes it.
                bool historyFocusOk = false;
                bool historyToggleOk = false;
                auto* histPop = rootWindow->findChild<QObject*>(QStringLiteral("historyPopover"));
                if (histPop) {
                    QMetaObject::invokeMethod(rootWindow, "openHistoryPopover");
                    historyFocusOk = pumpUntil([&]() {
                        auto* hi = findItemByName(histPop, QStringLiteral("historySearchInput"));
                        return histPop->property("visible").toBool() && hi && hi->hasActiveFocus();
                    }, 1000);
                    QMetaObject::invokeMethod(rootWindow, "closeHistoryPopover");
                    pumpUntil([&]() { return !histPop->property("visible").toBool(); }, 1000);
                    pumpMs(40);

                    auto sendKeyToWin = [&](Qt::Key key, Qt::KeyboardModifiers mods, QString const& text = QString()) {
                        QKeyEvent press(QEvent::KeyPress, key, mods, text);
                        QKeyEvent rel(QEvent::KeyRelease, key, mods, text);
                        QCoreApplication::sendEvent(rootWindow, &press);
                        QCoreApplication::sendEvent(rootWindow, &rel);
                    };
                    rootWindow->requestActivate();
                    pumpMs(40);
                    sendKeyToWin(Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hOpened = pumpUntil([&]() {
                        auto* hi = findItemByName(histPop, QStringLiteral("historySearchInput"));
                        return histPop->property("isOpen").toBool() && hi && hi->hasActiveFocus();
                    }, 1000);
                    sendKeyToWin(Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hClosed = pumpUntil([&]() {
                        return !histPop->property("isOpen").toBool() && !histPop->property("visible").toBool();
                    }, 1000);
                    sendKeyToWin(Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hReopened = pumpUntil([&]() {
                        auto* hi = findItemByName(histPop, QStringLiteral("historySearchInput"));
                        return histPop->property("isOpen").toBool() && hi && hi->hasActiveFocus();
                    }, 1000);
                    sendKeyToWin(Qt::Key_Escape, Qt::NoModifier);
                    bool const hEscClosed = pumpUntil([&]() {
                        return !histPop->property("isOpen").toBool() && !histPop->property("visible").toBool();
                    }, 1000);
                    historyToggleOk = hOpened && hClosed && hReopened && hEscClosed;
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
                    && bgMediaOk && hlOk && popupOk && cancelGuardOk && fsGuardOffOk && historyFocusOk && historyToggleOk && reducedOk && offOk;
                reportStep(QStringLiteral("components"), ok,
                    QStringLiteral("card=%1 tintGate=%2 panel=%3 tipFrosted=%4 solid=%5 media=%6 highlight=%7 popup=%8 cancelGuard=%9 fsGuardOff=%10 historyFocus=%11 historyToggle=%12 reduced=%13 off=%14")
                        .arg(bgCardOk).arg(spaceTintInactiveOk).arg(bgPanelOk).arg(bgTipFrostedOk).arg(bgSolidOk)
                        .arg(bgMediaOk).arg(hlOk).arg(popupOk).arg(cancelGuardOk).arg(fsGuardOffOk).arg(historyFocusOk).arg(historyToggleOk).arg(reducedOk).arg(offOk));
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
            double const guardA = theme->property("glassGuardAlpha").toDouble();
            double const guardLo = theme->property("glassGuardLo").toDouble();
            double const guardHi = theme->property("glassGuardHi").toDouble();
            bool const guardEnabled = theme->property("glassGuardEnabled").toBool();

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

            bool allOk = guardEnabled;
            QStringList parts;
            for (ContrastCase const& c : cases) {
                Rgb const offBg = compositeGlass(c.backdrop, c.tint, c.tintA, c.space, c.spaceA, false, guardA, guardLo, guardHi);
                Rgb const onBg = compositeGlass(c.backdrop, c.tint, c.tintA, c.space, c.spaceA, guardEnabled, guardA, guardLo, guardHi);
                Rgb const offText = mixRgb(offBg, c.ink, c.textSecondaryA);
                Rgb const onText = mixRgb(onBg, c.ink, c.textSecondaryA);
                double const offCr = wcagContrast(offBg, offText);
                double const onCr = wcagContrast(onBg, onText);
                if (onCr < 4.5)
                    allOk = false;
                if ((std::strcmp(c.name, "dark/black") == 0 || std::strcmp(c.name, "light/white") == 0)
                    && (!near(offBg.r, onBg.r, 0.002) || !near(offBg.g, onBg.g, 0.002) || !near(offBg.b, onBg.b, 0.002))) {
                    allOk = false;
                }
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

            // Optional batch-4 live-glass before/after screenshots over pure white and black pages.
            QString const batch2ShotDir = qEnvironmentVariable("RAVEL_GLASS_SHOT_DIR");
            if (!batch2ShotDir.isEmpty()) {
                QDir().mkpath(batch2ShotDir);
                LoopbackVerifyHttpServer shotServer;
                shotServer.start();
                QString const shotUrl = shotServer.port() > 0
                    ? QStringLiteral("http://127.0.0.1:%1/glass-white").arg(shotServer.port())
                    : QStringLiteral("https://example.invalid/articles/glass-design");

                bool const gpuApi = rootWindow->rendererInterface()
                    && rootWindow->rendererInterface()->graphicsApi() != QSGRendererInterface::Software;
                config->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
                config->flushPendingWrites();
                std::cout << "ravel-shell: verify-glass [shots] graphicsApi="
                          << (rootWindow->rendererInterface() ? static_cast<int>(rootWindow->rendererInterface()->graphicsApi()) : -1)
                          << " gpuApi=" << gpuApi
                          << " glassAvailable=" << config->glassAvailable() << '\n' << std::flush;

                auto* historyStore = HistoryStore::instance();
                auto* downloadsMgr = DownloadsManager::instance();
                historyStore->setHistoryPathForTesting(verifyConfigSandboxDir->filePath(QStringLiteral("glass-shot-history.json")));
                historyStore->setPersistenceEnabled(false);
                historyStore->clearForTesting();
                qint64 const histNow = QDateTime::currentMSecsSinceEpoch();
                historyStore->recordVisit(QStringLiteral("https://ravelbrowser.com/docs"), QStringLiteral("Ravel Documentation"), QString(), QString(), histNow - 120000);
                historyStore->recordVisit(QStringLiteral("https://ladybird.org/"), QStringLiteral("Ladybird Browser"), QString(), QString(), histNow - 600000);
                historyStore->recordVisit(QStringLiteral("https://github.com/TheAirick/ravel"), QStringLiteral("TheAirick/ravel"), QString(), QString(), histNow - 1800000);
                historyStore->recordVisit(QStringLiteral("https://nixos.org/manual/"), QStringLiteral("NixOS Manual"), QString(), QString(), histNow - 3600000);

                auto* chromeHost = findItemByName(rootWindow->contentItem(), QStringLiteral("chromeHost"));
                if (chromeHost)
                    chromeHost->setProperty("windowActiveOverride", true);
                if (auto* toast = findItemByName(rootWindow->contentItem(), QStringLiteral("chromeToastBanner")))
                    QMetaObject::invokeMethod(toast, "dismiss");
                if (auto* tray = findItemByName(rootWindow->contentItem(), QStringLiteral("sidebarTray")))
                    QMetaObject::invokeMethod(tray, "dismissChromeError");

                int const shotTabId = tabMgr->createTab(shotUrl, true, -1, true);
                int const extraTabId = tabMgr->createTab(QStringLiteral("https://ladybird.org/"), false, -1, true);
                Q_UNUSED(extraTabId);
                tabMgr->activateTab(shotTabId);
                pumpUntil([&]() { return tabMgr->activeTabId() == shotTabId && tabMgr->activeWebView() != nullptr; }, 2000);
                pumpMs(300);

                auto shootPair = [&](QString const& name) {
                    config->setThemeMode(QStringLiteral("dark"));
                    config->flushPendingWrites();
                    pumpMs(240);
                    rootWindow->grabWindow().save(QDir(batch2ShotDir).filePath(name + QStringLiteral("-dark.png")));
                    config->setThemeMode(QStringLiteral("light"));
                    config->flushPendingWrites();
                    pumpMs(240);
                    rootWindow->grabWindow().save(QDir(batch2ShotDir).filePath(name + QStringLiteral("-light.png")));
                    config->setThemeMode(QStringLiteral("dark"));
                    config->flushPendingWrites();
                    pumpMs(140);
                };

                auto* sidebarList = findItemByName(rootWindow->contentItem(), QStringLiteral("sidebarList"));
                auto* topUtilityRow = findItemByName(rootWindow->contentItem(), QStringLiteral("topUtilityRow"));
                auto* bottomStrip = findItemByName(rootWindow->contentItem(), QStringLiteral("bottomStrip"));
                auto* webCanvasFrame = findItemByName(rootWindow->contentItem(), QStringLiteral("webCanvasFrame"));
                auto* zeroChromeBar = findItemByName(rootWindow->contentItem(), QStringLiteral("zeroChromeCommandBar"));
                auto* zeroChromeCard = findItemByName(rootWindow->contentItem(), QStringLiteral("zeroChromeCommandCard"));
                auto* tabHoverPopover = rootWindow->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                auto* tabContextMenu = sidebarList ? sidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu")) : nullptr;
                auto* appMenuPopover = rootWindow->findChild<QObject*>(QStringLiteral("appMenuPopover"));
                auto* commandPalette = rootWindow->findChild<QObject*>(QStringLiteral("commandPalette"));
                auto* commandPaletteCard = rootWindow->findChild<QQuickItem*>(QStringLiteral("commandPaletteCard"));
                auto* downloadsPopover = rootWindow->findChild<QObject*>(QStringLiteral("downloadsPopover"));
                auto* workspaceEditorPopover = rootWindow->findChild<QObject*>(QStringLiteral("workspaceEditorPopover"));
                auto* activeView = tabMgr->activeWebView();

                auto loadShotBackdrop = [&](QString const& path) {
                    if (shotServer.port() == 0)
                        return;
                    QString const url = QStringLiteral("http://127.0.0.1:%1%2").arg(shotServer.port()).arg(path);
                    tabMgr->navigateActive(url);
                    pumpMs(180);
                    pumpUntil([&]() {
                        activeView = tabMgr->activeWebView();
                        return activeView && !activeView->isLoading() && activeView->hasFrame()
                            && activeView->url().contains(path);
                    }, 8000);
                    pumpMs(420);
                };

                auto logBlurStatus = [&](QString const& tag, char const* label, QObject* surface) {
                    QObject* bg = surface ? surface->property("glassBackground").value<QObject*>() : nullptr;
                    QObject* frost = bg ? findItemByName(bg, QStringLiteral("glassBackgroundFrosted")) : nullptr;
                    if (!frost && surface)
                        frost = findItemByName(surface, QStringLiteral("FrostedBackdrop"), false);
                    std::cout << "ravel-shell: verify-glass [shots] " << tag.toStdString()
                              << ' ' << label
                              << " gpuBlurEnabled=" << (frost && frost->property("gpuBlurEnabled").toBool() ? 1 : 0)
                              << " usesLiveBlur=" << (bg && bg->property("usesLiveBlur").toBool() ? 1 : 0)
                              << '\n' << std::flush;
                };

                // Run all sidebar-resident scenes before toggling chromeMode("none"), because
                // switching to Zero-Chrome tears down and recreates sidebarLoader.item.
                for (auto const& backdrop : { std::pair { "white", "/glass-white" }, std::pair { "black", "/glass-black" } }) {
                    QString const tag = QString::fromLatin1(backdrop.first);
                    loadShotBackdrop(QString::fromLatin1(backdrop.second));
                    activeView = tabMgr->activeWebView();

                    // Probe live blur status on the reference pop-out.
                    if (tabHoverPopover && sidebarList) {
                        QVariant rowVar;
                        QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rowVar), Q_ARG(QVariant, shotTabId));
                        if (auto* rowItem = qobject_cast<QQuickItem*>(rowVar.value<QObject*>())) {
                            QMetaObject::invokeMethod(tabHoverPopover, "openForRow", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(rowItem))));
                            pumpUntil([&]() {
                                return tabHoverPopover->property("visible").toBool()
                                    && tabHoverPopover->property("opacity").toDouble() > 0.9;
                            }, 1500);
                            logBlurStatus(tag, "tab-hover-ref", tabHoverPopover);
                            QMetaObject::invokeMethod(tabHoverPopover, "dismiss", Q_ARG(bool, true));
                            pumpMs(160);
                        }
                    }

                    // 1. Right-click menu with submenu open over the web page
                    if (sidebarList && tabContextMenu && webCanvasFrame) {
                        QMetaObject::invokeMethod(sidebarList, "openTabContextMenu",
                            Q_ARG(QVariant, shotTabId),
                            Q_ARG(QVariant, false),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, 80.0),
                            Q_ARG(QVariant, 80.0),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(webCanvasFrame))));
                        pumpUntil([&]() {
                            return tabContextMenu->property("visible").toBool()
                                && tabContextMenu->property("opacity").toDouble() > 0.9;
                        }, 1500);
                        QVariant subRowVar;
                        QMetaObject::invokeMethod(tabContextMenu, "findRowById",
                            Q_RETURN_ARG(QVariant, subRowVar), Q_ARG(QVariant, QStringLiteral("move-space")));
                        if (QObject* subRow = subRowVar.value<QObject*>()) {
                            QQuickItem* anchorRow = subRow->property("anchorRow").value<QQuickItem*>();
                            if (anchorRow) {
                                QMetaObject::invokeMethod(tabContextMenu, "openSubmenuForRow",
                                    Q_ARG(QVariant, subRow->property("modelData")),
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(anchorRow))));
                            }
                        }
                        QObject* subPopup = tabContextMenu->property("submenuPopupItem").value<QObject*>();
                        pumpUntil([&]() {
                            return subPopup && subPopup->property("visible").toBool()
                                && subPopup->property("opacity").toDouble() > 0.9;
                        }, 1500);
                        pumpMs(120);
                        shootPair(QStringLiteral("b4-context-submenu-") + tag);
                        QMetaObject::invokeMethod(tabContextMenu, "closeInternally");
                        pumpMs(120);
                    }

                    // 2. ... app menu
                    if (topUtilityRow && appMenuPopover) {
                        QMetaObject::invokeMethod(topUtilityRow, "openAppMenu");
                        pumpUntil([&]() {
                            return appMenuPopover->property("visible").toBool()
                                && appMenuPopover->property("opacity").toDouble() > 0.9;
                        }, 1500);
                        pumpMs(80);
                        shootPair(QStringLiteral("b4-app-menu-") + tag);
                        QMetaObject::invokeMethod(topUtilityRow, "closeAppMenu");
                        pumpMs(180);
                    }

                    // 3. Command palette side by side with sidebar tab pop-out
                    if (commandPalette && tabHoverPopover && sidebarList) {
                        QMetaObject::invokeMethod(rootWindow, "openCommandPalette");
                        pumpUntil([&]() {
                            return commandPalette->property("visible").toBool()
                                && (!commandPaletteCard || commandPaletteCard->property("openOpacity").toDouble() > 0.9);
                        }, 1500);
                        QVariant rowVar;
                        QMetaObject::invokeMethod(sidebarList, "rowItemForTab", Q_RETURN_ARG(QVariant, rowVar), Q_ARG(QVariant, shotTabId));
                        if (auto* rowItem = qobject_cast<QQuickItem*>(rowVar.value<QObject*>())) {
                            // Bypass externalOverlayOpen suppression for this side-by-side comparison shot only
                            // (the sidebar is recreated below when Zero-Chrome toggles).
                            tabHoverPopover->setProperty("suppressed", false);
                            QMetaObject::invokeMethod(tabHoverPopover, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(rowItem))));
                            pumpUntil([&]() {
                                return tabHoverPopover->property("visible").toBool()
                                    && tabHoverPopover->property("opacity").toDouble() > 0.9;
                            }, 1500);
                            double const sideX = tabHoverPopover->property("x").toDouble()
                                + tabHoverPopover->property("width").toDouble() + 18.0;
                            double const palW = commandPalette->property("width").toDouble();
                            double const clampedPalX = std::min(sideX, rootWindow->width() - palW - 16.0);
                            commandPalette->setProperty("x", std::round(clampedPalX));
                            commandPalette->setProperty("y", 140.0);
                            pumpMs(140);
                        }
                        shootPair(QStringLiteral("b4-palette-vs-popout-") + tag);
                        QMetaObject::invokeMethod(tabHoverPopover, "dismiss", Q_ARG(bool, true));
                        QMetaObject::invokeMethod(commandPalette, "closePalette");
                        pumpMs(200);
                    }

                    // 5. BottomStrip downloads pop-up
                    if (bottomStrip && downloadsPopover) {
                        downloadsMgr->clearForTesting();
                        downloadsMgr->upsertDownloadForTesting(
                            QStringLiteral("shot-dl-1"),
                            QStringLiteral("ravel-design-notes.pdf"),
                            QStringLiteral("https://ravelbrowser.com/ravel-design-notes.pdf"),
                            verifyConfigSandboxDir->filePath(QStringLiteral("ravel-design-notes.pdf")),
                            1450000, 1450000, QStringLiteral("completed"));
                        downloadsMgr->upsertDownloadForTesting(
                            QStringLiteral("shot-dl-2"),
                            QStringLiteral("ladybird-nightly.tar.zst"),
                            QStringLiteral("https://ravelbrowser.com/ladybird-nightly.tar.zst"),
                            verifyConfigSandboxDir->filePath(QStringLiteral("ladybird-nightly.tar.zst")),
                            38200000, 62000000, QStringLiteral("downloading"));
                        pumpMs(80);
                        QMetaObject::invokeMethod(bottomStrip, "openDownloadsPopover");
                        pumpUntil([&]() {
                            return downloadsPopover->property("visible").toBool()
                                && downloadsPopover->property("opacity").toDouble() > 0.9;
                        }, 1500);
                        pumpMs(100);
                        shootPair(QStringLiteral("b4-downloads-") + tag);
                        QMetaObject::invokeMethod(downloadsPopover, "close");
                        downloadsMgr->clearForTesting();
                        pumpMs(180);
                    }

                    // 6. BottomStrip Edit Space pop-up
                    if (bottomStrip && workspaceEditorPopover) {
                        QVariant dotVar;
                        QString const wsId = createdWorkSpaceId.isEmpty() ? QStringLiteral("default") : createdWorkSpaceId;
                        QMetaObject::invokeMethod(bottomStrip, "spaceDotItemFor",
                            Q_RETURN_ARG(QVariant, dotVar), Q_ARG(QVariant, wsId));
                        QObject* dotAnchor = dotVar.value<QObject*>();
                        QMetaObject::invokeMethod(bottomStrip, "openEditWorkspacePopover",
                            Q_ARG(QVariant, wsId),
                            Q_ARG(QVariant, QStringLiteral("Work")),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, QStringLiteral("#9ECE6A")),
                            Q_ARG(QVariant, QVariant::fromValue(dotAnchor)));
                        pumpUntil([&]() {
                            return workspaceEditorPopover->property("visible").toBool()
                                && workspaceEditorPopover->property("opacity").toDouble() > 0.9;
                        }, 1500);
                        pumpMs(100);
                        shootPair(QStringLiteral("b4-edit-space-") + tag);
                        QMetaObject::invokeMethod(workspaceEditorPopover, "close");
                        pumpMs(180);
                    }
                }

                // Close sidebar popovers before toggling Zero-Chrome.
                if (tabContextMenu && tabContextMenu->property("visible").toBool())
                    QMetaObject::invokeMethod(tabContextMenu, "closeInternally");
                if (topUtilityRow)
                    QMetaObject::invokeMethod(topUtilityRow, "closeAppMenu");
                if (tabHoverPopover)
                    QMetaObject::invokeMethod(tabHoverPopover, "dismiss", Q_ARG(bool, true));
                if (commandPalette && commandPalette->property("visible").toBool())
                    QMetaObject::invokeMethod(commandPalette, "closePalette");
                if (downloadsPopover && downloadsPopover->property("visible").toBool())
                    QMetaObject::invokeMethod(downloadsPopover, "close");
                if (workspaceEditorPopover && workspaceEditorPopover->property("visible").toBool())
                    QMetaObject::invokeMethod(workspaceEditorPopover, "close");
                downloadsMgr->clearForTesting();

                // 4. Zero-Chrome command bar (run last because chromeMode("none") recreates sidebarLoader.item).
                if (zeroChromeBar) {
                    config->setChromeMode(QStringLiteral("none"));
                    config->flushPendingWrites();
                    pumpUntil([&]() { return config->chromeMode() == QStringLiteral("none"); }, 1000);
                    pumpMs(260);
                    for (auto const& backdrop : { std::pair { "white", "/glass-white" }, std::pair { "black", "/glass-black" } }) {
                        QString const tag = QString::fromLatin1(backdrop.first);
                        bool const wantWhite = (tag == QLatin1String("white"));
                        loadShotBackdrop(QString::fromLatin1(backdrop.second));
                        pumpUntil([&]() {
                            QImage const probe = rootWindow->grabWindow();
                            if (probe.isNull() || probe.width() <= 200 || probe.height() <= 200)
                                return false;
                            int const lum = probe.pixelColor(probe.width() - 80, probe.height() - 80).lightness();
                            return wantWhite ? (lum > 200) : (lum < 55);
                        }, 5000);
                        pumpMs(160);
                        QMetaObject::invokeMethod(zeroChromeBar, "openBar");
                        pumpUntil([&]() {
                            return zeroChromeBar->property("open").toBool()
                                && (!zeroChromeCard || zeroChromeCard->opacity() > 0.9);
                        }, 1500);
                        pumpMs(120);
                        shootPair(QStringLiteral("b4-zero-chrome-") + tag);
                        QMetaObject::invokeMethod(zeroChromeBar, "closeBar");
                        pumpMs(180);
                    }
                    std::cout << "ravel-shell: verify-glass [shots] zero-chrome done\n" << std::flush;
                    config->setChromeMode(QStringLiteral("sidebar"));
                    config->flushPendingWrites();
                    pumpUntil([&]() {
                        auto* sb = findItemByName(rootWindow->contentItem(), QStringLiteral("sidebar"));
                        return config->chromeMode() == QStringLiteral("sidebar") && sb && sb->isVisible();
                    }, 2000);
                    pumpMs(260);
                }

                config->refreshPlatformCapabilities();
                historyStore->clearForTesting();
                tabMgr->closeTab(extraTabId);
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
                { 24, "Mini Ravel Space picker",    "peekSpacePickerPopover",               false, "card",  false, false, rowH,  true  },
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
            QList<QPair<QString, QObject*>> compliantGlassBgs;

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
                else if (rep.compliant) {
                    ++compliantCount;
                    if (rep.glassBg)
                        compliantGlassBgs.append({ QString::fromLatin1(spec.objectName), rep.glassBg });
                } else
                    ++pendingCount;

                QString const tag = !rep.found ? QStringLiteral("MISSING")
                    : (rep.compliant ? QStringLiteral("COMPLIANT") : QStringLiteral("PENDING"));
                std::cout << "  #" << spec.num << ' ' << spec.label
                          << " [" << spec.objectName << "] "
                          << tag.toStdString() << " — "
                          << rep.detail.toStdString() << '\n';
            }

            if (auto* subMenu = findByName(mainObjects, QStringLiteral("webContextMenu_submenu"), false)) {
                SurfaceSpec const subSpec { 4, "PopoverCard submenu", "webContextMenu_submenu", false, "card", false, false, rowH, false };
                SurfaceReport const subRep = inspectSurface(subMenu, subSpec, theme);
                if (subRep.compliant && subRep.glassBg)
                    compliantGlassBgs.append({ QStringLiteral("webContextMenu_submenu"), subRep.glassBg });
                std::cout << "  #4b PopoverCard submenu [webContextMenu_submenu] "
                          << (subRep.compliant ? "COMPLIANT" : "PENDING") << " — "
                          << subRep.detail.toStdString() << '\n';
            }

            if (auto* wsEd = findByName(mainObjects, QStringLiteral("workspaceEditorPopover"), false)) {
                SurfaceSpec const wsSpec { 11, "Space editor", "workspaceEditorPopover", false, "card", false, false, 0, false };
                SurfaceReport const wsRep = inspectSurface(wsEd, wsSpec, theme);
                if (wsRep.compliant && wsRep.glassBg)
                    compliantGlassBgs.append({ QStringLiteral("workspaceEditorPopover"), wsRep.glassBg });
                std::cout << "  #11b Space editor [workspaceEditorPopover] "
                          << (wsRep.compliant ? "COMPLIANT" : "PENDING") << " — "
                          << wsRep.detail.toStdString() << '\n';
            }

            if (auto* peekMenu = findByName(peekObjects, QStringLiteral("peekWebContextMenu"), false)) {
                SurfaceSpec const pmSpec { 24, "Mini Ravel context menu", "peekWebContextMenu", false, "card", false, false, rowH, true };
                SurfaceReport const pmRep = inspectSurface(peekMenu, pmSpec, theme);
                if (pmRep.compliant && pmRep.glassBg)
                    compliantGlassBgs.append({ QStringLiteral("peekWebContextMenu"), pmRep.glassBg });
                std::cout << "  #24b Mini Ravel context menu [peekWebContextMenu] "
                          << (pmRep.compliant ? "COMPLIANT" : "PENDING") << " — "
                          << pmRep.detail.toStdString() << '\n';
            }

            if (auto* peekSub = findByName(peekObjects, QStringLiteral("peekWebContextMenu_submenu"), false)) {
                SurfaceSpec const psSpec { 24, "Mini Ravel context submenu", "peekWebContextMenu_submenu", false, "card", false, false, rowH, true };
                SurfaceReport const psRep = inspectSurface(peekSub, psSpec, theme);
                if (psRep.compliant && psRep.glassBg)
                    compliantGlassBgs.append({ QStringLiteral("peekWebContextMenu_submenu"), psRep.glassBg });
                std::cout << "  #24c Mini Ravel context submenu [peekWebContextMenu_submenu] "
                          << (psRep.compliant ? "COMPLIANT" : "PENDING") << " — "
                          << psRep.detail.toStdString() << '\n';
            }

            if (auto* peekSel = findByName(peekObjects, QStringLiteral("peekSelectPopup"), false)) {
                SurfaceSpec const pSelSpec { 24, "Mini Ravel <select> list", "peekSelectPopup", false, "card", false, false, rowH, true };
                SurfaceReport const pSelRep = inspectSurface(peekSel, pSelSpec, theme);
                if (pSelRep.compliant && pSelRep.glassBg)
                    compliantGlassBgs.append({ QStringLiteral("peekSelectPopup"), pSelRep.glassBg });
                std::cout << "  #24d Mini Ravel <select> list [peekSelectPopup] "
                          << (pSelRep.compliant ? "COMPLIANT" : "PENDING") << " — "
                          << pSelRep.detail.toStdString() << '\n';
            }

            std::cout << "ravel-shell: verify-glass [audit-summary] compliant=" << compliantCount
                      << "/31 pending=" << pendingCount
                      << "/31 missing=" << missingCount
                      << "/31 (reporting-only mode, 0 failures)\n" << std::flush;

            // Hard contrast gate for every compliant surface over white and black pages in dark and light mode.
            {
                bool const guardOn = theme->property("glassGuardEnabled").toBool();
                bool contrastOk = guardOn && compliantGlassBgs.size() >= 18;
                double minDarkWhite = 99.0;
                double minDarkBlack = 99.0;
                double minLightWhite = 99.0;
                double minLightBlack = 99.0;
                int checksRun = 0;
                QStringList contrastFails;
                Rgb const white { 1.0, 1.0, 1.0 };
                Rgb const black { 0.0, 0.0, 0.0 };

                for (char const* modeName : { "dark", "light" }) {
                    config->setThemeMode(QString::fromLatin1(modeName));
                    pumpMs(80);
                    QColor const secColor = theme->property("textSecondary").value<QColor>();
                    Rgb const secInk = rgbFromQColor(secColor);
                    double const secA = secColor.alphaF();
                    QColor const spaceCol = theme->property("workspaceAccent").value<QColor>();
                    Rgb const spaceRgb = rgbFromQColor(spaceCol);
                    double const spaceA = config->workspaceTintAlpha();
                    bool const isDark = (std::strcmp(modeName, "dark") == 0);

                    for (auto const& pair : compliantGlassBgs) {
                        QObject* bg = pair.second;
                        QColor const tintCol = readObjColor(bg, "tintColor");
                        Rgb const tintRgb = rgbFromQColor(tintCol);
                        double const tintA = tintCol.alphaF();
                        double const guardA = bg->property("guardAlpha").toDouble();
                        double const guardLo = bg->property("guardLo").toDouble();
                        double const guardHi = bg->property("guardHi").toDouble();

                        for (bool isWhiteBg : { true, false }) {
                            Rgb const backdrop = isWhiteBg ? white : black;
                            Rgb const comp = compositeGlass(backdrop, tintRgb, tintA, spaceRgb, spaceA, guardOn, guardA, guardLo, guardHi);
                            Rgb const textRgb = mixRgb(comp, secInk, secA);
                            double const cr = wcagContrast(comp, textRgb);
                            ++checksRun;
                            if (isDark && isWhiteBg)
                                minDarkWhite = std::min(minDarkWhite, cr);
                            else if (isDark && !isWhiteBg)
                                minDarkBlack = std::min(minDarkBlack, cr);
                            else if (!isDark && isWhiteBg)
                                minLightWhite = std::min(minLightWhite, cr);
                            else
                                minLightBlack = std::min(minLightBlack, cr);
                            if (cr < 4.5) {
                                contrastOk = false;
                                contrastFails << QStringLiteral("%1/%2/%3=%4:1")
                                    .arg(pair.first, QString::fromLatin1(modeName), isWhiteBg ? "white" : "black")
                                    .arg(cr, 0, 'f', 2);
                            }
                        }
                    }
                }
                config->setThemeMode(QStringLiteral("dark"));
                pumpMs(60);

                QString detail = QStringLiteral("surfaces=%1 checks=%2 min(dark:w/b=%3/%4 light:w/b=%5/%6)")
                    .arg(compliantGlassBgs.size())
                    .arg(checksRun)
                    .arg(minDarkWhite, 0, 'f', 2)
                    .arg(minDarkBlack, 0, 'f', 2)
                    .arg(minLightWhite, 0, 'f', 2)
                    .arg(minLightBlack, 0, 'f', 2);
                if (!contrastFails.isEmpty())
                    detail += QStringLiteral(" fails=") + contrastFails.join(QStringLiteral(","));
                reportStep(QStringLiteral("contrast-surfaces"), contrastOk, detail);
            }

            if (tipProbe) {
                if (auto* ti = qobject_cast<QQuickItem*>(tipProbe))
                    ti->setParentItem(nullptr);
                delete tipProbe;
                tipProbe = nullptr;
            }
            pumpMs(20);
        }

        // 6b. Hard gate: Mini Ravel secondary-window glass, backdrop source, parity & Escape (RAV-86)
        {
            auto* peekWin = qobject_cast<QQuickWindow*>(peekWinObj);
            auto* peekFrame = peekWinObj ? findItemByName(peekWinObj, QStringLiteral("peekWindowFrame")) : nullptr;
            auto* peekBackdrop = peekWinObj ? peekWinObj->property("popoverBackdropSource").value<QObject*>() : nullptr;
            auto* mainMenuObj = rootWindow->findChild<QObject*>(QStringLiteral("webContextMenu"));
            int const rowH = theme->property("glassRowH").toInt();

            auto isAncestorOfPopup = [](QObject* maybeAnc, QObject* popupObj) -> bool {
                auto* ancItem = qobject_cast<QQuickItem*>(maybeAnc);
                if (!ancItem || !popupObj)
                    return false;
                for (char const* prop : { "contentItem", "background" }) {
                    auto* cur = popupObj->property(prop).value<QQuickItem*>();
                    while (cur) {
                        if (cur == ancItem)
                            return true;
                        cur = cur->parentItem();
                    }
                }
                return false;
            };
            auto hasHighlightInSubtree = [](QObject* surface) -> bool {
                QList<QObject*> sub;
                QSet<QObject*> visited;
                collectSubtree(surface, sub, visited, true, /*stopAtNestedPopup=*/true);
                for (QObject* o : sub) {
                    if (o->property("isGlassHighlight").toBool())
                        return true;
                }
                return false;
            };

            QStringList issues;
            bool backdropOk = (peekWin != nullptr && peekFrame != nullptr && peekBackdrop != nullptr && peekBackdrop == peekFrame);
            if (!backdropOk) {
                issues << QStringLiteral("popoverBackdropSource=%1 (want peekWindowFrame)")
                    .arg(peekBackdrop ? peekBackdrop->objectName() : QStringLiteral("null"));
            }

            if (peekWinObj) {
                QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                    Q_ARG(QVariant, QStringLiteral("about:blank")),
                    Q_ARG(QVariant, false));
                pumpUntil([&]() { return peekWinObj->property("visible").toBool(); }, 1500);
                pumpMs(80);
            }

            // Space picker dropdown
            QObject* pickerObj = peekWinObj ? peekWinObj->findChild<QObject*>(QStringLiteral("peekSpacePickerPopover")) : nullptr;
            if (peekWinObj) {
                peekWinObj->setProperty("spacePickerOpen", true);
                pumpUntil([&]() {
                    if (!pickerObj)
                        return false;
                    if (!pickerObj->property("visible").toBool())
                        return false;
                    QVariant const openVar = pickerObj->property("isOpen");
                    return !openVar.isValid() || openVar.toBool();
                }, 1500);
                pumpMs(100);
            }

            SurfaceSpec const pickerSpec { 24, "Mini Ravel Space picker", "peekSpacePickerPopover", false, "card", false, false, rowH, true };
            SurfaceReport const pickerRep = inspectSurface(pickerObj, pickerSpec, theme);
            bool const pickerHasHl = pickerObj && hasHighlightInSubtree(pickerObj);
            QObject* pickerBg = pickerRep.glassBg;
            QObject* pickerSrc = pickerBg ? pickerBg->property("resolvedSourceItem").value<QObject*>() : nullptr;
            bool const pickerNoRecursion = pickerObj && !isAncestorOfPopup(peekBackdrop, pickerObj);
            bool pickerRowHOk = false;
            double pickerRowH = -1.0;
            if (pickerObj) {
                QList<QObject*> psub;
                QSet<QObject*> pvis;
                collectSubtree(pickerObj, psub, pvis, true, /*stopAtNestedPopup=*/true);
                for (QObject* o : psub) {
                    if (o->objectName().startsWith(QLatin1String("menuRow_peek-space:"))) {
                        pickerRowH = o->property("height").toDouble();
                        pickerRowHOk = near(pickerRowH, static_cast<double>(rowH), 0.5);
                        break;
                    }
                }
            }
            if (!pickerRep.compliant)
                issues << QStringLiteral("spacePicker:%1").arg(pickerRep.detail);
            if (!pickerHasHl)
                issues << QStringLiteral("spacePicker:no-GlassHighlight");
            if (!peekBackdrop || pickerSrc != peekBackdrop)
                issues << QStringLiteral("spacePicker:resolvedSourceItem=%1").arg(pickerSrc ? pickerSrc->objectName() : QStringLiteral("null"));
            if (!pickerNoRecursion)
                issues << QStringLiteral("spacePicker:backdrop-recursion");
            if (!pickerRowHOk)
                issues << QStringLiteral("spacePicker:rowH=%1(want %2)").arg(pickerRowH).arg(rowH);

            // Light/dark glass parity against main window's webContextMenu
            SurfaceSpec const mainMenuSpec { 4, "PopoverCard menus", "webContextMenu", false, "card", false, false, rowH, false };
            SurfaceReport const mainMenuRep = inspectSurface(mainMenuObj, mainMenuSpec, theme);
            bool parityOk = (pickerBg != nullptr && mainMenuRep.glassBg != nullptr);
            if (parityOk) {
                for (char const* modeName : { "dark", "light" }) {
                    config->setThemeMode(QString::fromLatin1(modeName));
                    pumpMs(60);
                    QObject* mb = mainMenuRep.glassBg;
                    bool const modeMatch = colorNear(readObjColor(pickerBg, "tintColor"), readObjColor(mb, "tintColor"))
                        && colorNear(readObjColor(pickerBg, "rimColor"), readObjColor(mb, "rimColor"))
                        && near(pickerBg->property("guardAlpha").toDouble(), mb->property("guardAlpha").toDouble(), 0.01)
                        && near(pickerBg->property("radius").toDouble(), mb->property("radius").toDouble(), 0.5)
                        && pickerBg->property("effectiveShadowTier").toString() == mb->property("effectiveShadowTier").toString();
                    if (!modeMatch) {
                        parityOk = false;
                        issues << QStringLiteral("parity(%1):mismatch").arg(QString::fromLatin1(modeName));
                    }
                }
                config->setThemeMode(QStringLiteral("dark"));
                pumpMs(60);
            } else {
                issues << QStringLiteral("parity:missing-glassBg");
            }

            // Escape closes Space picker without dismissing Mini Ravel
            bool escOk = false;
            if (peekWinObj && pickerObj) {
                QMetaObject::invokeMethod(peekWinObj, "handleEscapeAction");
                escOk = pumpUntil([&]() {
                    return !pickerObj->property("visible").toBool()
                        && !peekWinObj->property("spacePickerOpen").toBool()
                        && peekWinObj->property("visible").toBool();
                }, 1000);
            }
            if (!escOk)
                issues << QStringLiteral("spacePicker:escape-behavior");

            // Mini Ravel right-click menu & submenu
            QObject* peekMenuObj = peekWinObj ? peekWinObj->findChild<QObject*>(QStringLiteral("peekWebContextMenu")) : nullptr;
            QObject* peekSubObj = peekWinObj ? peekWinObj->findChild<QObject*>(QStringLiteral("peekWebContextMenu_submenu")) : nullptr;
            if (peekWinObj && peekFrame && peekMenuObj) {
                QVariantMap dummyCtx;
                dummyCtx.insert(QStringLiteral("x"), 60.0);
                dummyCtx.insert(QStringLiteral("y"), 60.0);
                dummyCtx.insert(QStringLiteral("pageUrl"), QStringLiteral("https://example.com/"));
                dummyCtx.insert(QStringLiteral("linkUrl"), QStringLiteral("https://example.com/next"));
                dummyCtx.insert(QStringLiteral("scopes"), QStringList { QStringLiteral("link"), QStringLiteral("page") });
                dummyCtx.insert(QStringLiteral("canGoBack"), false);
                dummyCtx.insert(QStringLiteral("canGoForward"), false);
                QMetaObject::invokeMethod(peekWinObj, "openPeekContextMenu",
                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(peekFrame))),
                    Q_ARG(QVariant, dummyCtx));
                pumpUntil([&]() { return peekMenuObj->property("visible").toBool(); }, 1000);
                pumpMs(60);
            }
            SurfaceSpec const pmSpec { 24, "Mini Ravel context menu", "peekWebContextMenu", false, "card", false, false, rowH, true };
            SurfaceReport const pmRep = inspectSurface(peekMenuObj, pmSpec, theme);
            bool const pmHasHl = peekMenuObj && hasHighlightInSubtree(peekMenuObj);
            QObject* pmSrc = pmRep.glassBg ? pmRep.glassBg->property("resolvedSourceItem").value<QObject*>() : nullptr;
            bool const pmNoRec = peekMenuObj && !isAncestorOfPopup(peekBackdrop, peekMenuObj);
            if (!pmRep.compliant)
                issues << QStringLiteral("contextMenu:%1").arg(pmRep.detail);
            if (!pmHasHl)
                issues << QStringLiteral("contextMenu:no-GlassHighlight");
            if (!peekBackdrop || pmSrc != peekBackdrop)
                issues << QStringLiteral("contextMenu:resolvedSourceItem=%1").arg(pmSrc ? pmSrc->objectName() : QStringLiteral("null"));
            if (!pmNoRec)
                issues << QStringLiteral("contextMenu:backdrop-recursion");

            SurfaceSpec const psSpec { 24, "Mini Ravel context submenu", "peekWebContextMenu_submenu", false, "card", false, false, rowH, true };
            SurfaceReport const psRep = inspectSurface(peekSubObj, psSpec, theme);
            QObject* psSrc = psRep.glassBg ? psRep.glassBg->property("resolvedSourceItem").value<QObject*>() : nullptr;
            if (!psRep.compliant)
                issues << QStringLiteral("contextSubmenu:%1").arg(psRep.detail);
            if (!peekBackdrop || psSrc != peekBackdrop)
                issues << QStringLiteral("contextSubmenu:resolvedSourceItem=%1").arg(psSrc ? psSrc->objectName() : QStringLiteral("null"));

            if (peekMenuObj) {
                QMetaObject::invokeMethod(peekMenuObj, "closeInternally");
                pumpMs(30);
            }

            // Mini Ravel <select> list popup
            QObject* peekSelObj = peekWinObj ? peekWinObj->findChild<QObject*>(QStringLiteral("peekSelectPopup")) : nullptr;
            if (peekWinObj && peekFrame && peekSelObj) {
                QVariantList selItems;
                selItems.append(QVariantMap {
                    { QStringLiteral("type"), QStringLiteral("option") },
                    { QStringLiteral("id"), 0 },
                    { QStringLiteral("label"), QStringLiteral("One") },
                    { QStringLiteral("selected"), true },
                });
                selItems.append(QVariantMap {
                    { QStringLiteral("type"), QStringLiteral("option") },
                    { QStringLiteral("id"), 1 },
                    { QStringLiteral("label"), QStringLiteral("Two") },
                    { QStringLiteral("selected"), false },
                });
                QVariantMap selReq;
                selReq.insert(QStringLiteral("requestId"), QStringLiteral("verify-glass-select"));
                selReq.insert(QStringLiteral("kind"), QStringLiteral("select"));
                selReq.insert(QStringLiteral("x"), 40.0);
                selReq.insert(QStringLiteral("y"), 60.0);
                selReq.insert(QStringLiteral("width"), 160.0);
                selReq.insert(QStringLiteral("height"), 28.0);
                selReq.insert(QStringLiteral("items"), selItems);
                QMetaObject::invokeMethod(peekSelObj, "openFor",
                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(peekFrame))),
                    Q_ARG(QVariant, selReq));
                pumpUntil([&]() { return peekSelObj->property("visible").toBool(); }, 1000);
                pumpMs(60);
            }
            SurfaceSpec const selSpec { 24, "Mini Ravel <select> list", "peekSelectPopup", false, "card", false, false, rowH, true };
            SurfaceReport const selRep = inspectSurface(peekSelObj, selSpec, theme);
            QObject* selSrc = selRep.glassBg ? selRep.glassBg->property("resolvedSourceItem").value<QObject*>() : nullptr;
            bool const selNoRec = peekSelObj && !isAncestorOfPopup(peekBackdrop, peekSelObj);
            if (!selRep.compliant)
                issues << QStringLiteral("selectPopup:%1").arg(selRep.detail);
            if (!peekBackdrop || selSrc != peekBackdrop)
                issues << QStringLiteral("selectPopup:resolvedSourceItem=%1").arg(selSrc ? selSrc->objectName() : QStringLiteral("null"));
            if (!selNoRec)
                issues << QStringLiteral("selectPopup:backdrop-recursion");

            if (peekSelObj) {
                QMetaObject::invokeMethod(peekSelObj, "closeQuietly");
                pumpMs(30);
            }

            bool dismissedOk = false;
            if (peekWinObj) {
                QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                dismissedOk = pumpUntil([&]() { return !peekWinObj->property("visible").toBool(); }, 1500);
            }
            if (!dismissedOk)
                issues << QStringLiteral("dismiss-failed");

            bool const miniGlassOk = issues.isEmpty();
            reportStep(QStringLiteral("mini-ravel-glass"), miniGlassOk,
                miniGlassOk
                    ? QStringLiteral("backdrop=peekWindowFrame spacePicker+menu+submenu+select compliant, dark/light parity=ok, esc=ok, no-recursion=ok")
                    : issues.join(QStringLiteral("; ")));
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
