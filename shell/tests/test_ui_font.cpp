// RAV-195: on a system without Inter, Ravel's own text used to come out in a typewriter font. This
// builds such a system (a font setup that hides Inter and, like a clean Arch install, answers a
// fixed-width font for a family it doesn't know), checks that it shows the bug, and that the
// bundled font fixes it.

#include "config/UiFont.h"

#include <QFile>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QRawFont>
#include <QResource>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QGlyphRun>

#include <iostream>

using namespace Ravel;

namespace {

int g_failures = 0;

void expect(bool ok, QString const& what)
{
    std::cout << (ok ? "PASS: " : "FAIL: ") << what.toStdString() << '\n';
    if (!ok)
        ++g_failures;
}

QFont font(QString const& family, int weight = QFont::Normal, bool italic = false)
{
    QFont f(QStringList { family });
    f.setPixelSize(13);
    f.setWeight(static_cast<QFont::Weight>(weight));
    f.setItalic(italic);
    return f;
}

QString familyOf(QString const& family) { return QFontInfo(font(family)).family(); }

// Are an "i" and an "m" equally wide? Then it looks like a typewriter.
bool looksFixedWidth(QString const& family)
{
    QFontMetricsF const m(font(family));
    return qAbs(m.horizontalAdvance(QLatin1Char('i')) - m.horizontalAdvance(QLatin1Char('m'))) < 0.01;
}

QImage drawn(QString const& family, int weight, bool italic)
{
    QImage image(160, 24, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter p(&image);
    p.setFont(font(family, weight, italic));
    p.drawText(4, 17, QStringLiteral("New Tab Settings"));
    return image;
}

}

int main(int argc, char** argv)
{
    QTemporaryDir tmp;
    QString const parentConf = qEnvironmentVariable("FONTCONFIG_FILE", QStringLiteral("/etc/fonts/fonts.conf"));
    QString const conf = tmp.filePath(QStringLiteral("fonts.conf"));
    {
        QFile f(conf);
        if (!f.open(QIODevice::WriteOnly))
            return 2;
        f.write(QStringLiteral(R"(<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<fontconfig>
  <match target="pattern">
    <test name="family" compare="not_eq" qual="all"><string>sans-serif</string></test>
    <test name="family" compare="not_eq" qual="all"><string>serif</string></test>
    <edit name="family" mode="append" binding="strong"><string>monospace</string></edit>
  </match>
  <include ignore_missing="yes">%1</include>
  <cachedir>%2</cachedir>
  <selectfont><rejectfont>
    <glob>*/Inter*</glob>
    <pattern><patelt name="family"><string>Inter</string></patelt></pattern>
    <pattern><patelt name="family"><string>Inter Variable</string></patelt></pattern>
  </rejectfont></selectfont>
</fontconfig>
)").arg(parentConf, tmp.filePath(QStringLiteral("cache"))).toUtf8());
    }
    qputenv("FONTCONFIG_FILE", QFile::encodeName(conf));
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("HOME", QFile::encodeName(tmp.path()));
    QGuiApplication app(argc, argv);

    QString const inter = QString::fromLatin1(kBundledUiFontFamily);
    QString const mono = QStringLiteral("monospace");
    QString const missing = QStringLiteral("A Font Nobody Has");
    bool const systemHasFonts = !QFontDatabase::families().isEmpty();
    if (systemHasFonts) {
        expect(!QFontDatabase::hasFamily(QStringLiteral("Inter")), QStringLiteral("the test system has no Inter"));
        expect(looksFixedWidth(QStringLiteral("Inter")),
            QStringLiteral("without the bundled font, asking for Inter gives a typewriter font (%1)").arg(familyOf(QStringLiteral("Inter"))));
    }
    QString const monoBefore = familyOf(mono);
    QString const sansBefore = familyOf(QStringLiteral("sans-serif"));
    QString const serifBefore = familyOf(QStringLiteral("serif"));

    expect(loadBundledUiFont(), QStringLiteral("the bundled font loads"));
    qsizetype const families = QFontDatabase::families().size();
    expect(loadBundledUiFont() && QFontDatabase::families().size() == families && QFontDatabase::applicationFontFamilies(6).isEmpty(),
        QStringLiteral("asking twice loads it once"));

    if (systemHasFonts)
        expect(!QFontDatabase::hasFamily(QStringLiteral("Inter")), QStringLiteral("no bundled file goes by the plain name Inter, so it can't mix with an installed one"));
    expect(familyOf(inter) == inter && !looksFixedWidth(inter), QStringLiteral("Ravel's text is drawn in Inter (%1)").arg(familyOf(inter)));
    QList<QImage> looks;
    for (int weight : { 400, 500, 600, 700 }) {
        for (bool italic : { false, true }) {
            if (italic && weight != 400 && weight != 700)
                continue;
            QFontInfo const info(font(inter, weight, italic));
            QImage const image = drawn(inter, weight, italic);
            expect(info.family() == inter && info.weight() == weight && info.italic() == italic && !looks.contains(image),
                QStringLiteral("Inter weight %1%2 is a real face (got %3%4)")
                    .arg(QString::number(weight), italic ? QStringLiteral(" italic") : QString(), QString::number(info.weight()),
                        info.italic() ? QStringLiteral(" italic") : QString()));
            looks.append(image);
        }
    }

    // The marks the interface writes as text; the other icons are drawings, not letters.
    QRawFont const raw = QRawFont::fromFont(font(inter));
    for (QChar const c : QStringLiteral("·…›×≈✓–—’“”"))
        expect(raw.supportsCharacter(c), QStringLiteral("Inter has the mark %1").arg(c));

    expect(resolveUiFontFamily({}) == inter, QStringLiteral("no font setting: Inter"));
    expect(resolveUiFontFamily(QStringLiteral("Inter")) == inter, QStringLiteral("font setting Inter, not installed: the bundled one"));
    expect(resolveUiFontFamily(missing) == inter,
        QStringLiteral("a font setting that isn't installed: Inter, not a typewriter (%1)").arg(resolveUiFontFamily(missing)));
    if (systemHasFonts) {
        for (auto const& [setting, before] : { std::pair { mono, monoBefore }, { QStringLiteral("Sans-Serif"), sansBefore },
                 { QStringLiteral("serif"), serifBefore } }) {
            QString const now = resolveUiFontFamily(setting);
            expect(now == before && now != inter && familyOf(now) == now,
                QStringLiteral("font setting %1: the system's own font for it (%2)").arg(setting, now));
        }
        expect(resolveUiFontFamily(QStringLiteral("system-ui")) == inter,
            QStringLiteral("font setting system-ui, which this system answers with a typewriter font: Inter"));

        // The app's default font as main.cpp sets it: letters Inter lacks come from a normal font.
        QFont ui = font(inter);
        ui.setStyleHint(QFont::SansSerif);
        QTextLayout layout(QStringLiteral("\u05e9\u05dc\u05d5\u05dd"), ui);
        layout.beginLayout();
        layout.createLine().setLineWidth(1000);
        layout.endLayout();
        QString const hebrew = layout.glyphRuns().isEmpty() ? QString() : layout.glyphRuns().constFirst().rawFont().familyName();
        expect(!hebrew.isEmpty() && hebrew != inter && !looksFixedWidth(hebrew),
            QStringLiteral("letters Inter doesn't have are drawn in a normal font (%1)").arg(hebrew));
        QFont code = ui;
        code.setFamilies({ mono });
        expect(QFontInfo(code).family() == monoBefore, QStringLiteral("fixed-width text keeps its font with that default"));
        QString const installed = monoBefore;
        expect(resolveUiFontFamily(installed) == installed && familyOf(installed) == installed,
            QStringLiteral("a font setting that is installed wins (%1)").arg(installed));
        expect(familyOf(mono) == monoBefore && looksFixedWidth(mono),
            QStringLiteral("fixed-width text (addresses, shortcuts) stays fixed-width (%1)").arg(familyOf(mono)));
    }

    QResource const file(QStringLiteral(":/ravel/fonts/RavelInter-Regular.ttf"));
    expect(file.isValid() && file.compressionAlgorithm() == QResource::NoCompression,
        QStringLiteral("the font is stored uncompressed, so it isn't unpacked at start"));

    std::cout << (g_failures ? "ravel-ui-font-tests: FAILED\n" : "ravel-ui-font-tests: all passed\n");
    return g_failures ? 1 : 0;
}
