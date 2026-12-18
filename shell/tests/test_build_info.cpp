#include "config/BuildInfo.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QLocale>
#include <QString>

#include <iostream>

namespace {

int g_failures = 0;
int g_passes = 0;

void check(bool condition, char const* label)
{
    if (condition) {
        ++g_passes;
        std::cout << "PASS: " << label << "\n";
    } else {
        ++g_failures;
        std::cerr << "FAIL: " << label << "\n";
    }
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);

    // -------------------------------------------------------------------------
    // 1. Timestamp parsing: valid commit epochs vs missing / 1970 / Nix 1980 epochs
    // -------------------------------------------------------------------------
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("1797595921")) == 1797595921LL,
        "parseBuildTimestamp: valid epoch seconds");
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("  1797595921 \n")) == 1797595921LL,
        "parseBuildTimestamp: trims whitespace");
    check(Ravel::BuildInfo::parseBuildTimestamp(QString()) == 0,
        "parseBuildTimestamp: empty -> 0");
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("unknown")) == 0,
        "parseBuildTimestamp: non-numeric -> 0");
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("-5")) == 0,
        "parseBuildTimestamp: negative -> 0");
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("0")) == 0,
        "parseBuildTimestamp: 0 -> 0");
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("1")) == 0,
        "parseBuildTimestamp: 1970 epoch -> 0");
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("315532800")) == 0,
        "parseBuildTimestamp: Nix 1980 SOURCE_DATE_EPOCH (315532800) -> 0");
    check(Ravel::BuildInfo::parseBuildTimestamp(QStringLiteral("315532801")) == 0,
        "parseBuildTimestamp: Nix 1980 SOURCE_DATE_EPOCH + 1 (315532801) -> 0");

    // -------------------------------------------------------------------------
    // 2. Medium-length locale date formatting (no weekday, no time)
    // -------------------------------------------------------------------------
    // 2026-12-18 12:00:00 UTC falls on Dec 18 in UTC-11 through UTC+11.
    constexpr qint64 kDec18NoonUtc = 1797595200LL;
    QLocale const enUs(QLocale::English, QLocale::UnitedStates);
    QLocale const enGb(QLocale::English, QLocale::UnitedKingdom);
    QLocale const deDe(QLocale::German, QLocale::Germany);
    QLocale const jaJp(QLocale::Japanese, QLocale::Japan);

    check(Ravel::BuildInfo::formatBuildDate(0, enUs).isEmpty(),
        "formatBuildDate: 0 -> empty");
    check(Ravel::BuildInfo::formatBuildDate(1, enUs).isEmpty(),
        "formatBuildDate: 1970 -> empty");
    check(Ravel::BuildInfo::formatBuildDate(315532800LL, enUs).isEmpty(),
        "formatBuildDate: 1980 Nix epoch -> empty");

    QString const usDate = Ravel::BuildInfo::formatBuildDate(kDec18NoonUtc, enUs);
    check(usDate == QStringLiteral("Dec 18, 2026"),
        "formatBuildDate(en_US): exact medium date 'Dec 18, 2026'");

    QString const gbDate = Ravel::BuildInfo::formatBuildDate(kDec18NoonUtc, enGb);
    check(gbDate == QStringLiteral("18 Dec 2026"),
        "formatBuildDate(en_GB): exact medium date '18 Dec 2026'");

    QString const cDate = Ravel::BuildInfo::formatBuildDate(kDec18NoonUtc, QLocale::c());
    check(!cDate.isEmpty()
            && cDate.contains(QStringLiteral("Dec"))
            && cDate.contains(QStringLiteral("18"))
            && cDate.contains(QStringLiteral("2026"))
            && !cDate.contains(QStringLiteral("Friday"))
            && !cDate.contains(QLatin1Char(':')),
        "formatBuildDate(C): Dec 18 2026 without weekday or time");

    QString const deDate = Ravel::BuildInfo::formatBuildDate(kDec18NoonUtc, deDe);
    check(!deDate.isEmpty()
            && deDate.contains(QStringLiteral("18"))
            && deDate.contains(QStringLiteral("2026"))
            && !deDate.contains(QLatin1Char(':')),
        "formatBuildDate(de_DE): non-empty 2026 date without time");

    QString const jaDate = Ravel::BuildInfo::formatBuildDate(kDec18NoonUtc, jaJp);
    check(!jaDate.isEmpty()
            && jaDate.contains(QStringLiteral("18"))
            && jaDate.contains(QStringLiteral("2026"))
            && !jaDate.contains(QLatin1Char(':')),
        "formatBuildDate(ja_JP): non-empty 2026 date without time");

    // -------------------------------------------------------------------------
    // 3. About version line formatting: date present vs missing / 1980
    // -------------------------------------------------------------------------
    check(Ravel::BuildInfo::formatVersionLine(QStringLiteral("0.1.0"), kDec18NoonUtc, enUs)
            == QStringLiteral("Version 0.1.0 · built Dec 18, 2026"),
        "formatVersionLine: date present -> 'Version 0.1.0 · built Dec 18, 2026'");
    check(Ravel::BuildInfo::formatVersionLine(QStringLiteral("0.1.0"), 0, enUs)
            == QStringLiteral("Version 0.1.0"),
        "formatVersionLine: date missing -> plain 'Version 0.1.0'");
    check(Ravel::BuildInfo::formatVersionLine(QStringLiteral("0.1.0"), 315532800LL, enUs)
            == QStringLiteral("Version 0.1.0"),
        "formatVersionLine: 1980 Nix epoch -> plain 'Version 0.1.0'");

    // -------------------------------------------------------------------------
    // 4. Copyable version info header & CLI --version formatting (with hash)
    // -------------------------------------------------------------------------
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), kDec18NoonUtc, QStringLiteral("85e5f7e"))
            == QStringLiteral("Ravel 0.1.0 (Nightly · 85e5f7e · 2026-12-18)"),
        "formatVersionInfoHeader: channel + rev + date");
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), kDec18NoonUtc, QString())
            == QStringLiteral("Ravel 0.1.0 (Nightly · 2026-12-18)"),
        "formatVersionInfoHeader: channel + date without rev");
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), 0, QStringLiteral("85e5f7e"))
            == QStringLiteral("Ravel 0.1.0 (Nightly · 85e5f7e)"),
        "formatVersionInfoHeader: channel + rev without date");
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), 0, QString())
            == QStringLiteral("Ravel 0.1.0 (Nightly)"),
        "formatVersionInfoHeader: channel only when rev and date absent");

    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), kDec18NoonUtc, QStringLiteral("85e5f7e"))
            == QStringLiteral("0.1.0 (85e5f7e, 2026-12-18)"),
        "formatCliVersion: rev + date");
    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), kDec18NoonUtc, QString())
            == QStringLiteral("0.1.0 (2026-12-18)"),
        "formatCliVersion: date only");
    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), 0, QStringLiteral("85e5f7e"))
            == QStringLiteral("0.1.0 (85e5f7e)"),
        "formatCliVersion: rev only");
    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), 0, QString())
            == QStringLiteral("0.1.0"),
        "formatCliVersion: plain version when both absent");

    // -------------------------------------------------------------------------
    // 5. Compiled-in BuildInfo sanity check
    // -------------------------------------------------------------------------
    std::cout << "INFO: versionLine=" << Ravel::BuildInfo::versionLine().toStdString()
              << " cliVersion=" << Ravel::BuildInfo::cliVersion().toStdString() << "\n";

#ifdef RAVEL_BUILD_TIMESTAMP
    QString const rawCompiledTs = QStringLiteral(RAVEL_BUILD_TIMESTAMP).trimmed();
    if (!rawCompiledTs.isEmpty()) {
        check(Ravel::BuildInfo::buildTimestamp() > 315619200LL,
            "compiled BuildInfo::buildTimestamp is after 1980");
        check(Ravel::BuildInfo::buildDate().isValid()
                && Ravel::BuildInfo::buildDate().date().year() >= 2026,
            "compiled BuildInfo::buildDate is valid and >= 2026");
        check(!Ravel::BuildInfo::buildDateText().isEmpty()
                && !Ravel::BuildInfo::buildDateText().contains(QStringLiteral("1980")),
            "compiled BuildInfo::buildDateText is non-empty and not 1980");
        check(Ravel::BuildInfo::versionLine().startsWith(
                  QStringLiteral("Version ") + Ravel::BuildInfo::version() + QStringLiteral(" · built ")),
            "compiled BuildInfo::versionLine includes built date");
        check(Ravel::BuildInfo::versionInfoText().contains(Ravel::BuildInfo::buildDateIso()),
            "compiled versionInfoText contains ISO build date");
    }
#endif

    QString const compiledRev = Ravel::BuildInfo::buildRev();
    if (!compiledRev.isEmpty()) {
        check(!Ravel::BuildInfo::versionLine().contains(compiledRev),
            "compiled BuildInfo::versionLine omits short hash");
        check(Ravel::BuildInfo::versionInfoText().contains(compiledRev),
            "compiled BuildInfo::versionInfoText includes short hash");
        check(Ravel::BuildInfo::cliVersion().contains(compiledRev),
            "compiled BuildInfo::cliVersion includes short hash");
    }

    std::cout << "\nBuildInfo tests complete: " << g_passes << " passed, " << g_failures << " failed.\n";
    return g_failures == 0 ? 0 : 1;
}
