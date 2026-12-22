#include "config/UiFont.h"

#include <QByteArray>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QHash>
#include <QResource>
#include <QStringList>

#include <iostream>

namespace Ravel {

namespace {

// What the system answers for a family. No style hint, so it is the system's own choice.
QString systemAnswer(QString const& family)
{
    return QFontInfo(QFont(QStringList { family })).family();
}

QString madeUpFamily()
{
    return QStringLiteral("Ravel No Such Font");
}

// "sans-serif" and the like, as real family names. Looked up before the bundled font is added, so
// that it can't be the answer: someone who asks for their system's font means that one. Empty: the
// system has no font for it.
QHash<QString, QString>& genericFamilies()
{
    static QHash<QString, QString> s_families;
    return s_families;
}

void lookUpGenericFamilies()
{
    QString const noSuchFont = systemAnswer(madeUpFamily());
    for (char const* name : { "sans-serif", "sans serif", "sans", "system-ui", "ui-sans-serif", "serif", "monospace", "mono" }) {
        QString const generic = QString::fromLatin1(name);
        QString const answer = systemAnswer(generic);
        // On a clean Arch install "system-ui" gets the same fixed-width font as any unknown name.
        bool const fixedWidthWanted = generic.startsWith(QStringLiteral("mono"));
        genericFamilies().insert(generic, answer == noSuchFont && QFontInfo(QFont(QStringList { answer })).fixedPitch() && !fixedWidthWanted ? QString() : answer);
    }
}

}

bool loadBundledUiFont()
{
    static bool const loaded = [] {
        lookUpGenericFamilies();
        bool ok = true;
        // The weights Theme.qml and the components use, and the slanted ones Reader Mode needs.
        for (char const* face : { "Regular", "Medium", "SemiBold", "Bold", "Italic", "BoldItalic" }) {
            // Stored uncompressed (see CMakeLists.txt), so the font is read straight from the
            // program file: nothing to unpack at start, and no second copy in memory.
            QResource const file(QStringLiteral(":/ravel/fonts/RavelInter-%1.ttf").arg(QLatin1StringView(face)));
            QByteArray const bytes = file.compressionAlgorithm() == QResource::NoCompression
                ? QByteArray::fromRawData(reinterpret_cast<char const*>(file.data()), file.size())
                : file.uncompressedData();
            if (!file.isValid() || QFontDatabase::addApplicationFontFromData(bytes) < 0) {
                std::cerr << "ravel-shell: warning: the bundled Inter " << face << " font could not be loaded\n";
                ok = false;
            }
        }
        return ok;
    }();
    return loaded;
}

QString resolveUiFontFamily(QString const& configured)
{
    QString const family = configured.trimmed();
    QString const bundled = QString::fromLatin1(kBundledUiFontFamily);
    if (family.isEmpty())
        return bundled;
    if (auto const it = genericFamilies().constFind(family.toLower()); it != genericFamilies().constEnd())
        return it->isEmpty() ? bundled : *it;
    if (QFontDatabase::hasFamily(family))
        return family;

    for (char const* ours : { "Inter", "Inter Variable" }) {
        if (family.compare(QLatin1StringView(ours), Qt::CaseInsensitive) == 0)
            return bundled;
    }

    // Not installed, so the system shows another font in its place: one it names as a stand-in, or
    // simply its default. Which of the two can't be told from the answer, and needn't be, unless
    // that default is a typewriter font (a clean Arch install). Then ask again for "this font, else
    // normal text": a real stand-in ("Courier New" is Liberation Mono there) stays, a default changes.
    QString const answer = systemAnswer(family);
    if (answer.isEmpty())
        return bundled;
    if (answer == systemAnswer(madeUpFamily()) && QFontInfo(QFont(QStringList { answer })).fixedPitch()) {
        QFont elseNormalText(QStringList { family });
        elseNormalText.setStyleHint(QFont::SansSerif);
        if (QFontInfo(elseNormalText).family() != answer)
            return bundled;
    }
    return answer;
}

}
