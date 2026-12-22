// RAV-195: on a system without Inter, Ravel's own text used to come out in a typewriter font. This
// builds small systems, each with its own fonts (tests/fonts) and font rules, so the result doesn't
// depend on the machine, and checks Ravel's text on each:
//
//   typewriter-default  answers a font it doesn't have with a typewriter font, like a clean Arch
//                       install. Checks first that this system shows the bug.
//   text-default        answers with a normal text font, like most desktops.
//   one-font            has a single text font and no fixed-width one.
//   no-fonts            has no fonts at all.
//   this-machine        typewriter-default, but with this machine's own fonts and rules. Skipped on a
//                       machine that has none (the cloud builder).
//
// Without an argument it runs itself once for each: Qt reads the font setup only once.

#include "config/UiFont.h"

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QProcess>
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

QString const kText = QStringLiteral("Ravel Test Text");
QString const kSerif = QStringLiteral("Ravel Test Serif");
QString const kTypewriter = QStringLiteral("Ravel Test Typewriter");

QString prefer(char const* family, QString const& font)
{
    return QStringLiteral("<alias binding=\"same\"><family>%1</family><prefer><family>%2</family></prefer></alias>\n").arg(QLatin1StringView(family), font);
}

// The rule for a font the system doesn't have: like the last ones in a real setup, it adds a generic
// name to any request that has none.
QString defaultIs(char const* generic, char const* otherGeneric)
{
    return QStringLiteral(R"(<match target="pattern">
  <test name="family" compare="not_eq" qual="all"><string>%1</string></test>
  <test name="family" compare="not_eq" qual="all"><string>%2</string></test>
  <test name="family" compare="not_eq" qual="all"><string>serif</string></test>
  <edit name="family" mode="append" binding="strong"><string>%1</string></edit>
</match>
)").arg(QLatin1StringView(generic), QLatin1StringView(otherGeneric));
}

bool setUpSystem(QString const& system, QTemporaryDir const& tmp)
{
    QString const fonts = tmp.filePath(QStringLiteral("fonts"));
    QDir().mkdir(fonts);
    QStringList files { QStringLiteral("TestText"), QStringLiteral("TestSerif"), QStringLiteral("TestTypewriter") };
    if (system == QStringLiteral("one-font"))
        files = { QStringLiteral("TestText") };
    else if (system == QStringLiteral("no-fonts") || system == QStringLiteral("this-machine"))
        files.clear();
    for (QString const& file : files) {
        if (!QFile::copy(QStringLiteral(":/test-fonts/%1.ttf").arg(file), fonts + QStringLiteral("/%1.ttf").arg(file)))
            return false;
    }

    QString rules = prefer("A Known Typewriter", system == QStringLiteral("this-machine") ? QStringLiteral("monospace") : kTypewriter)
        + (system == QStringLiteral("text-default") ? defaultIs("sans-serif", "monospace") : defaultIs("monospace", "sans-serif"));
    if (system == QStringLiteral("this-machine")) {
        rules += QStringLiteral(R"(<include ignore_missing="yes">%1</include>
<selectfont><rejectfont>
  <glob>*/Inter*</glob>
  <pattern><patelt name="family"><string>Inter</string></patelt></pattern>
  <pattern><patelt name="family"><string>Inter Variable</string></patelt></pattern>
</rejectfont></selectfont>
)").arg(qEnvironmentVariable("FONTCONFIG_FILE", QStringLiteral("/etc/fonts/fonts.conf")));
    } else {
        rules += QStringLiteral("<dir>%1</dir>\n").arg(fonts) + prefer("sans-serif", kText) + prefer("serif", kSerif) + prefer("monospace", kTypewriter);
    }
    QString const conf = tmp.filePath(QStringLiteral("fonts.conf"));
    QFile f(conf);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QStringLiteral("<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n<fontconfig>\n%1<cachedir>%2</cachedir>\n</fontconfig>\n")
            .arg(rules, tmp.filePath(QStringLiteral("cache")))
            .toUtf8());
    qputenv("FONTCONFIG_FILE", QFile::encodeName(conf));
    return true;
}

// The app's default font as main.cpp sets it.
QFont appFont()
{
    QFont ui = font(QString::fromLatin1(kBundledUiFontFamily));
    ui.setStyleHint(QFont::SansSerif);
    return ui;
}

// The font that draws `text` when asked for `f`.
QString drawnWith(QString const& text, QFont const& f)
{
    QTextLayout layout(text, f);
    layout.beginLayout();
    layout.createLine().setLineWidth(1000);
    layout.endLayout();
    return layout.glyphRuns().isEmpty() ? QString() : layout.glyphRuns().constFirst().rawFont().familyName();
}

// The bundled font itself: the same on every system.
void checkBundledFont()
{
    QString const inter = QString::fromLatin1(kBundledUiFontFamily);
    expect(loadBundledUiFont(), QStringLiteral("the bundled font loads"));
    qsizetype const families = QFontDatabase::families().size();
    expect(loadBundledUiFont() && QFontDatabase::families().size() == families && QFontDatabase::applicationFontFamilies(6).isEmpty(),
        QStringLiteral("asking twice loads it once"));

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

    QResource const file(QStringLiteral(":/ravel/fonts/RavelInter-Regular.ttf"));
    expect(file.isValid() && file.compressionAlgorithm() == QResource::NoCompression,
        QStringLiteral("the font is stored uncompressed, so it isn't unpacked at start"));

    expect(resolveUiFontFamily({}) == inter, QStringLiteral("no font setting: Inter"));
    expect(resolveUiFontFamily(QStringLiteral("Inter")) == inter, QStringLiteral("font setting Inter, not installed: the bundled one"));
}

int checkSystem(QString const& system)
{
    QString const inter = QString::fromLatin1(kBundledUiFontFamily);
    QString const mono = QStringLiteral("monospace");
    QString const missing = QStringLiteral("A Font Nobody Has");
    bool const own = system != QStringLiteral("this-machine");
    if (!own && (!looksFixedWidth(mono) || looksFixedWidth(QStringLiteral("sans-serif")))) {
        std::cout << "SKIP: this machine has no usual font rules (monospace is " << familyOf(mono).toStdString() << ")\n";
        return 0;
    }
    expect(!QFontDatabase::hasFamily(QStringLiteral("Inter")), QStringLiteral("this system has no Inter"));
    QString const monoBefore = familyOf(mono);
    QString const sansBefore = familyOf(QStringLiteral("sans-serif"));
    QString const serifBefore = familyOf(QStringLiteral("serif"));
    QString const missingBefore = familyOf(missing);

    if (system == QStringLiteral("no-fonts")) {
        expect(missingBefore.isEmpty(), QStringLiteral("this system has no fonts"));
        checkBundledFont();
        expect(resolveUiFontFamily(missing) == inter, QStringLiteral("a font setting that isn't installed: Inter"));
        expect(drawnWith(QStringLiteral("Ctrl"), appFont()) == inter, QStringLiteral("Ravel's text is there all the same"));
        QFont code = appFont();
        code.setFamilies({ mono });
        expect(drawnWith(QStringLiteral("Ctrl"), code) == inter, QStringLiteral("so is fixed-width text, in Inter"));
        return g_failures ? 1 : 0;
    }

    if (system == QStringLiteral("one-font")) {
        expect(monoBefore == kText && missingBefore == kText, QStringLiteral("this system has one font for everything (%1)").arg(monoBefore));
        checkBundledFont();
        QFont code = appFont();
        code.setFamilies({ mono });
        QString const codeFont = drawnWith(QStringLiteral("Ctrl"), code);
        expect(codeFont == kText || codeFont == inter, QStringLiteral("fixed-width text is in a normal font (%1)").arg(codeFont));
        expect(drawnWith(QStringLiteral("\u05e9\u05dc\u05d5\u05dd"), appFont()) == kText, QStringLiteral("letters Inter doesn't have come from that font"));
        expect(resolveUiFontFamily(kText) == kText, QStringLiteral("a font setting that is installed wins"));
        return g_failures ? 1 : 0;
    }

    // Is it the system this test means?
    if (own)
        expect(sansBefore == kText && serifBefore == kSerif && monoBefore == kTypewriter, QStringLiteral("this system has a text, a serif and a typewriter font"));
    bool const typewriterDefault = system != QStringLiteral("text-default");
    if (typewriterDefault)
        expect(looksFixedWidth(QStringLiteral("Inter")),
            QStringLiteral("without the bundled font, asking for Inter gives a typewriter font (%1)").arg(familyOf(QStringLiteral("Inter"))));
    else
        expect(missingBefore == kText && !looksFixedWidth(missing), QStringLiteral("a font it doesn't have is shown as normal text (%1)").arg(missingBefore));

    checkBundledFont();

    if (typewriterDefault) {
        expect(resolveUiFontFamily(missing) == inter,
            QStringLiteral("a font setting that isn't installed: Inter, not a typewriter (%1)").arg(resolveUiFontFamily(missing)));
        expect(resolveUiFontFamily(QStringLiteral("system-ui")) == inter,
            QStringLiteral("font setting system-ui, which this system answers with a typewriter font: Inter"));
        QString const known = QStringLiteral("A Known Typewriter");
        expect(familyOf(resolveUiFontFamily(known)) == monoBefore,
            QStringLiteral("RAV-225: a typewriter font the system has a stand-in for: the stand-in, though it is also the default (%1)").arg(familyOf(resolveUiFontFamily(known))));
    } else {
        expect(resolveUiFontFamily(QStringLiteral("system-ui")) == sansBefore, QStringLiteral("font setting system-ui: the system's text font"));
        expect(resolveUiFontFamily(QStringLiteral("Verdana")) == missingBefore,
            QStringLiteral("RAV-225: font setting Verdana, not installed: the font the system shows for it (%1)").arg(resolveUiFontFamily(QStringLiteral("Verdana"))));
        for (char const* name : { "inter", "Inter Variable" })
            expect(resolveUiFontFamily(QString::fromLatin1(name)) == inter, QStringLiteral("RAV-225: font setting %1, not installed: the bundled one").arg(QLatin1StringView(name)));
    }
    for (auto const& [setting, before] : { std::pair { mono, monoBefore }, { QStringLiteral("Sans-Serif"), sansBefore },
             { QStringLiteral("serif"), serifBefore } }) {
        QString const now = resolveUiFontFamily(setting);
        expect(now == before && now != inter && familyOf(now) == now,
            QStringLiteral("font setting %1: the system's own font for it (%2)").arg(setting, now));
    }

    // Letters Inter lacks come from a normal font.
    QString const hebrew = drawnWith(QStringLiteral("\u05e9\u05dc\u05d5\u05dd"), appFont());
    expect(!hebrew.isEmpty() && hebrew != inter && (own ? hebrew == kText : !looksFixedWidth(hebrew)),
        QStringLiteral("letters Inter doesn't have are drawn in a normal font (%1)").arg(hebrew));
    QFont code = appFont();
    code.setFamilies({ mono });
    expect(QFontInfo(code).family() == monoBefore, QStringLiteral("fixed-width text keeps its font with that default"));
    expect(resolveUiFontFamily(monoBefore) == monoBefore && familyOf(monoBefore) == monoBefore,
        QStringLiteral("a font setting that is installed wins (%1)").arg(monoBefore));
    expect(familyOf(mono) == monoBefore && looksFixedWidth(mono),
        QStringLiteral("fixed-width text (addresses, shortcuts) stays fixed-width (%1)").arg(familyOf(mono)));
    return g_failures ? 1 : 0;
}

}

int main(int argc, char** argv)
{
    QStringList const systems { QStringLiteral("typewriter-default"), QStringLiteral("text-default"), QStringLiteral("one-font"),
        QStringLiteral("no-fonts"), QStringLiteral("this-machine") };
    if (argc < 2) {
        QStringList failed;
        for (QString const& system : systems) {
            std::cout << "== " << system.toStdString() << std::endl;
            QProcess run;
            run.setProcessChannelMode(QProcess::ForwardedChannels);
            run.start(QStringLiteral("/proc/self/exe"), { system });
            if (!run.waitForFinished(60000) || run.exitStatus() != QProcess::NormalExit || run.exitCode() != 0)
                failed << system;
        }
        if (failed.isEmpty())
            std::cout << "ravel-ui-font-tests: all passed\n";
        else
            std::cout << "FAIL: ravel-ui-font-tests: " << failed.join(QStringLiteral(", ")).toStdString() << '\n';
        return failed.isEmpty() ? 0 : 1;
    }

    QString const system = QString::fromLocal8Bit(argv[1]);
    QTemporaryDir tmp;
    if (!systems.contains(system) || !tmp.isValid() || !setUpSystem(system, tmp)) {
        std::cout << "FAIL: could not set up the system " << argv[1] << '\n';
        return 2;
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("HOME", QFile::encodeName(tmp.path()));
    QGuiApplication app(argc, argv);
    return checkSystem(system);
}
