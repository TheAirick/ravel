#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QXmlStreamReader>

#include <algorithm>
#include <iostream>
#include <map>
#include <vector>

namespace {

int failures = 0;

void check(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << '\n';
        ++failures;
    }
}

QStringList splitSubpaths(QString const& d)
{
    QString cleaned = d.simplified();
    if (cleaned.isEmpty())
        return {};
    static QRegularExpression const splitRe(QStringLiteral("(?=[Mm])"));
    QStringList raw = cleaned.split(splitRe, Qt::SkipEmptyParts);
    QStringList out;
    out.reserve(raw.size());
    for (QString const& part : raw) {
        QString trimmed = part.trimmed();
        if (!trimmed.isEmpty())
            out.append(trimmed);
    }
    return out;
}

struct SvgLayers {
    QStringList fillNZ;
    QStringList fillEO;
    QStringList stroke;
    bool ok = false;
};

SvgLayers parseSvgLayers(QString const& path)
{
    SvgLayers layers;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return layers;

    QString rootStroke;
    QString rootFill;
    QXmlStreamReader xml(&file);
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement() && xml.name() == QLatin1String("svg")) {
            auto const attrs = xml.attributes();
            rootStroke = attrs.value(QLatin1String("stroke")).toString().trimmed();
            rootFill = attrs.value(QLatin1String("fill")).toString().trimmed();
        } else if (xml.isStartElement() && xml.name() == QLatin1String("path")) {
            auto const attrs = xml.attributes();
            QString const d = attrs.value(QLatin1String("d")).toString().trimmed();
            if (d.isEmpty())
                continue;
            QStringList const subpaths = splitSubpaths(d);
            if (subpaths.isEmpty())
                continue;

            QString const stroke = attrs.hasAttribute(QLatin1String("stroke"))
                ? attrs.value(QLatin1String("stroke")).toString().trimmed()
                : rootStroke;
            QString const fill = attrs.hasAttribute(QLatin1String("fill"))
                ? attrs.value(QLatin1String("fill")).toString().trimmed()
                : rootFill;
            QString const fillRule = attrs.value(QLatin1String("fill-rule")).toString().trimmed().toLower();

            bool const hasStroke = !stroke.isEmpty() && stroke.compare(QLatin1String("none"), Qt::CaseInsensitive) != 0;
            bool const hasFill = !fill.isEmpty() && fill.compare(QLatin1String("none"), Qt::CaseInsensitive) != 0;

            if (hasStroke && !hasFill) {
                layers.stroke.append(subpaths);
            } else if (fillRule == QLatin1String("evenodd")) {
                layers.fillEO.append(subpaths);
            } else {
                layers.fillNZ.append(subpaths);
            }
        }
    }
    layers.ok = !xml.hasError();
    return layers;
}

QString joinOrEmpty(QStringList const& list)
{
    return list.isEmpty() ? QStringLiteral("M0 0") : list.join(QString());
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QString const shellDir = QStringLiteral(RAVEL_SHELL_SOURCE_DIR);
    QString const wonderDir = shellDir + QStringLiteral("/qml/icons/wonder");

    // 1. Verify LICENSE-LUCIDE.txt exists with ISC/MIT attribution.
    {
        QFile licFile(wonderDir + QStringLiteral("/LICENSE-LUCIDE.txt"));
        check(licFile.open(QIODevice::ReadOnly), QStringLiteral("LICENSE-LUCIDE.txt exists and is readable"));
        if (licFile.isOpen()) {
            QString const text = QString::fromUtf8(licFile.readAll());
            check(text.contains(QStringLiteral("ISC License")), QStringLiteral("LICENSE-LUCIDE.txt contains ISC License"));
            check(text.contains(QStringLiteral("MIT License")), QStringLiteral("LICENSE-LUCIDE.txt contains MIT License"));
            check(text.contains(QStringLiteral("lucide-icons/lucide")),
                QStringLiteral("LICENSE-LUCIDE.txt references upstream lucide-icons/lucide"));
        }
    }

    // 2. Verify zero forbidden references (chios, /home/, absolute paths) under qml/icons and qml/components.
    {
        static QRegularExpression const forbiddenRe(
            QStringLiteral("chios|/home/chi|/Users/"),
            QRegularExpression::CaseInsensitiveOption);
        for (QString const& sub : { QStringLiteral("/qml/icons"), QStringLiteral("/qml/components") }) {
            QDirIterator it(shellDir + sub, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                QString const filePath = it.next();
                QFile f(filePath);
                if (!f.open(QIODevice::ReadOnly))
                    continue;
                QString const content = QString::fromUtf8(f.readAll());
                auto const match = forbiddenRe.match(content);
                check(!match.hasMatch(),
                    QStringLiteral("No forbidden reference in %1 (matched: %2)")
                        .arg(filePath, match.captured(0)));
            }
        }
    }

    // 3. Load WonderPaths.js in QJSEngine (strip `.pragma library` directive for standalone evaluation).
    QString jsPath = wonderDir + QStringLiteral("/WonderPaths.js");
    QFile jsFile(jsPath);
    check(jsFile.open(QIODevice::ReadOnly), QStringLiteral("WonderPaths.js exists and is readable"));
    if (!jsFile.isOpen())
        return 1;

    QString jsSource = QString::fromUtf8(jsFile.readAll());
    check(jsSource.startsWith(QStringLiteral(".pragma library")),
        QStringLiteral("WonderPaths.js starts with .pragma library"));
    QString evalSource = jsSource;
    evalSource.replace(QStringLiteral(".pragma library"), QStringLiteral("// .pragma library"));

    QJSEngine engine;
    QJSValue const evalRes = engine.evaluate(evalSource, jsPath);
    check(!evalRes.isError(),
        QStringLiteral("WonderPaths.js evaluates cleanly: %1").arg(evalRes.toString()));

    QJSValue const emptyVal = engine.globalObject().property(QStringLiteral("EMPTY"));
    QJSValue const viewboxVal = engine.globalObject().property(QStringLiteral("VIEWBOX"));
    QJSValue const namesVal = engine.globalObject().property(QStringLiteral("names"));
    QJSValue const lookupFn = engine.globalObject().property(QStringLiteral("lookup"));
    check(emptyVal.toString() == QStringLiteral("M0 0"), QStringLiteral("EMPTY sentinel is M0 0"));
    check(viewboxVal.toInt() == 24, QStringLiteral("VIEWBOX is 24"));
    check(namesVal.isArray(), QStringLiteral("WonderPaths.names is an array"));
    check(lookupFn.isCallable(), QStringLiteral("WonderPaths.lookup is callable"));

    QStringList jsNames;
    int const jsNamesLen = namesVal.property(QStringLiteral("length")).toInt();
    for (int i = 0; i < jsNamesLen; ++i)
        jsNames.append(namesVal.property(i).toString());

    // 4. Collect all 24x24 Lucide SVGs in lucide/ and verify 1:1 parity with WonderPaths.js.
    std::map<QString, QString> svgFiles;
    {
        QDir dir(wonderDir + QStringLiteral("/lucide"));
        check(dir.exists(), QStringLiteral("Directory exists: %1").arg(dir.path()));
        for (QFileInfo const& info : dir.entryInfoList({ QStringLiteral("*.svg") }, QDir::Files, QDir::Name)) {
            QString const name = info.completeBaseName();
            svgFiles[name] = info.absoluteFilePath();
        }
    }

    QStringList diskNames;
    for (auto const& [name, _] : svgFiles)
        diskNames.append(name);
    std::sort(diskNames.begin(), diskNames.end());

    check(diskNames.size() == 67, QStringLiteral("Expected 67 Lucide SVGs, found %1").arg(diskNames.size()));
    check(jsNames == diskNames,
        QStringLiteral("WonderPaths.names (%1) matches on-disk SVG set (%2)")
            .arg(jsNames.size())
            .arg(diskNames.size()));

    for (auto const& [name, svgPath] : svgFiles) {
        SvgLayers const parsed = parseSvgLayers(svgPath);
        check(parsed.ok, QStringLiteral("SVG parses cleanly: %1").arg(svgPath));

        QString const expectedNZ = joinOrEmpty(parsed.fillNZ);
        QString const expectedEO = joinOrEmpty(parsed.fillEO);
        QString const expectedStroke = joinOrEmpty(parsed.stroke);

        for (int size : { 15, 16, 18, 20, 24 }) {
            QJSValue const entry = lookupFn.call({ name, size, QString() });
            check(entry.isObject(), QStringLiteral("lookup(%1, %2) returns object").arg(name).arg(size));
            if (!entry.isObject())
                continue;

            QString const actualNZ = entry.property(QStringLiteral("fillNZ")).toString();
            QString const actualEO = entry.property(QStringLiteral("fillEO")).toString();
            QString const actualStroke = entry.property(QStringLiteral("stroke")).toString();

            check(actualNZ == expectedNZ, QStringLiteral("%1[%2].fillNZ matches SVG").arg(name).arg(size));
            check(actualEO == expectedEO, QStringLiteral("%1[%2].fillEO matches SVG").arg(name).arg(size));
            check(actualStroke == expectedStroke, QStringLiteral("%1[%2].stroke matches SVG").arg(name).arg(size));

            bool const hasAnyGeometry =
                actualNZ != QLatin1String("M0 0")
                || actualEO != QLatin1String("M0 0")
                || actualStroke != QLatin1String("M0 0");
            check(hasAnyGeometry, QStringLiteral("%1[%2] has non-empty path geometry").arg(name).arg(size));
        }
    }

    // 5. Explicit single-centerline stroke & solid-fill classification checks.
    {
        QJSValue const plus = lookupFn.call({ QStringLiteral("plus"), 18, QString() });
        check(plus.property(QStringLiteral("stroke")).toString() == QLatin1String("M5 12H19M12 5V19"),
            QStringLiteral("plus uses crisp single-centerline Lucide stroke M5 12H19M12 5V19"));
        check(plus.property(QStringLiteral("fillNZ")).toString() == QLatin1String("M0 0"),
            QStringLiteral("plus leaves fillNZ as EMPTY (no double-edge outline polygon)"));

        QJSValue const settings = lookupFn.call({ QStringLiteral("settings"), 18, QString() });
        check(settings.property(QStringLiteral("stroke")).toString() != QLatin1String("M0 0"),
            QStringLiteral("settings maps Lucide gear into stroke layer"));
        check(settings.property(QStringLiteral("fillNZ")).toString() == QLatin1String("M0 0"),
            QStringLiteral("settings leaves fillNZ as EMPTY"));

        QJSValue const bolt = lookupFn.call({ QStringLiteral("lightning-bolt"), 18, QString() });
        check(bolt.property(QStringLiteral("stroke")).toString() != QLatin1String("M0 0"),
            QStringLiteral("lightning-bolt maps into stroke layer"));
        check(bolt.property(QStringLiteral("fillNZ")).toString() == QLatin1String("M0 0"),
            QStringLiteral("lightning-bolt leaves fillNZ as EMPTY"));

        for (QString const& solidName : { QStringLiteral("play-solid"), QStringLiteral("pause-solid"), QStringLiteral("more") }) {
            QJSValue const solid = lookupFn.call({ solidName, 18, QString() });
            check(solid.property(QStringLiteral("fillNZ")).toString() != QLatin1String("M0 0"),
                QStringLiteral("%1 uses solid fillNZ").arg(solidName));
            check(solid.property(QStringLiteral("stroke")).toString() == QLatin1String("M0 0"),
                QStringLiteral("%1 leaves stroke as EMPTY").arg(solidName));
        }

        for (QString const& mixedName : { QStringLiteral("theme-system"), QStringLiteral("warning") }) {
            QJSValue const mixed = lookupFn.call({ mixedName, 18, QString() });
            check(mixed.property(QStringLiteral("stroke")).toString() != QLatin1String("M0 0")
                    && mixed.property(QStringLiteral("fillNZ")).toString() != QLatin1String("M0 0"),
                QStringLiteral("%1 combines stroked outline and solid fillNZ").arg(mixedName));
        }
    }

    // 6. Verify parts.json entries resolve cleanly at 16, 18, and 20 px.
    {
        QFile partsFile(wonderDir + QStringLiteral("/parts.json"));
        check(partsFile.open(QIODevice::ReadOnly), QStringLiteral("parts.json exists and is readable"));
        if (partsFile.isOpen()) {
            QJsonParseError err;
            QJsonDocument const doc = QJsonDocument::fromJson(partsFile.readAll(), &err);
            check(err.error == QJsonParseError::NoError && doc.isObject(),
                QStringLiteral("parts.json parses as JSON object"));
            QJsonObject const root = doc.object();
            for (auto it = root.begin(); it != root.end(); ++it) {
                QString const glyphName = it.key();
                QJsonObject const partMap = it.value().toObject();
                for (auto pit = partMap.begin(); pit != partMap.end(); ++pit) {
                    QString const partName = pit.key();
                    for (int size : { 16, 18, 20 }) {
                        QJSValue const pEntry = lookupFn.call({ glyphName, size, partName });
                        check(pEntry.isObject(),
                            QStringLiteral("lookup(%1, %2, %3) returns part object").arg(glyphName).arg(size).arg(partName));
                        if (!pEntry.isObject())
                            continue;
                        bool const nonEmpty =
                            pEntry.property(QStringLiteral("fillNZ")).toString() != QLatin1String("M0 0")
                            || pEntry.property(QStringLiteral("fillEO")).toString() != QLatin1String("M0 0")
                            || pEntry.property(QStringLiteral("stroke")).toString() != QLatin1String("M0 0");
                        check(nonEmpty,
                            QStringLiteral("part %1[%2].%3 has geometry").arg(glyphName).arg(size).arg(partName));
                    }
                }
            }
        }
    }

    // 7. Verify invalid lookups return null without throwing.
    check(lookupFn.call({ QString(), 18, QString() }).isNull(), QStringLiteral("lookup empty name returns null"));
    check(lookupFn.call({ QStringLiteral("nonexistent-glyph"), 18, QString() }).isNull(),
        QStringLiteral("lookup unknown glyph returns null"));
    check(lookupFn.call({ QStringLiteral("refresh"), 99, QString() }).isNull(),
        QStringLiteral("lookup unsupported size returns null"));
    check(lookupFn.call({ QStringLiteral("refresh"), 0, QString() }).isNull(),
        QStringLiteral("lookup zero size returns null"));
    check(lookupFn.call({ QStringLiteral("refresh"), 18, QStringLiteral("bogus-part") }).isNull(),
        QStringLiteral("lookup unknown part returns null"));

    if (failures > 0) {
        std::cerr << failures << " Lucide Icons test(s) failed\n";
        return 1;
    }

    std::cout << "OK: all Lucide Icons parity & integrity checks passed ("
              << diskNames.size() << " single-centerline 24x24 glyphs)\n";
    return 0;
}
