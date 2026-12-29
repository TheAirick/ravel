#include "config/BuildInfo.h"
#include "config/ProblemReport.h"
#include "engine/CrashLogStore.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QLocale>
#include <QString>
#include <QTimeZone>
#include <QUrl>
#include <QUrlQuery>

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
    // 2. Medium-length locale date formatting (UTC date everywhere, no weekday, no time)
    // -------------------------------------------------------------------------
    // 2026-12-18 23:30:00 UTC: tests UTC consistency even in Pacific/Kiritimati (UTC+14)
    // and America/Los_Angeles (UTC-8).
    constexpr qint64 kDec18LateUtc = 1797636600LL;
    QLocale const enUs(QLocale::English, QLocale::UnitedStates);
    QLocale const enGb(QLocale::English, QLocale::UnitedKingdom);
    QLocale const deDe(QLocale::German, QLocale::Germany);
    QLocale const jaJp(QLocale::Japanese, QLocale::Japan);
    QLocale const thTh(QLocale::Thai, QLocale::Thailand);

    check(Ravel::BuildInfo::formatBuildDate(0, enUs).isEmpty(),
        "formatBuildDate: 0 -> empty");
    check(Ravel::BuildInfo::formatBuildDate(1, enUs).isEmpty(),
        "formatBuildDate: 1970 -> empty");
    check(Ravel::BuildInfo::formatBuildDate(315532800LL, enUs).isEmpty(),
        "formatBuildDate: 1980 Nix epoch -> empty");

    QString const usDate = Ravel::BuildInfo::formatBuildDate(kDec18LateUtc, enUs);
    check(usDate == QStringLiteral("Dec 18, 2026"),
        "formatBuildDate(en_US): late UTC epoch gives 'Dec 18, 2026' regardless of host TZ");

    QString const gbDate = Ravel::BuildInfo::formatBuildDate(kDec18LateUtc, enGb);
    check(gbDate == QStringLiteral("18 Dec 2026"),
        "formatBuildDate(en_GB): late UTC epoch gives '18 Dec 2026' regardless of host TZ");

    QString const cDate = Ravel::BuildInfo::formatBuildDate(kDec18LateUtc, QLocale::c());
    check(!cDate.isEmpty()
            && cDate.contains(QStringLiteral("Dec"))
            && cDate.contains(QStringLiteral("18"))
            && cDate.contains(QStringLiteral("2026"))
            && !cDate.contains(QStringLiteral("Friday"))
            && !cDate.contains(QLatin1Char(':')),
        "formatBuildDate(C): Dec 18 2026 without weekday or time");

    QString const deDate = Ravel::BuildInfo::formatBuildDate(kDec18LateUtc, deDe);
    check(!deDate.isEmpty()
            && deDate.contains(QStringLiteral("18"))
            && deDate.contains(QStringLiteral("2026"))
            && !deDate.contains(QLatin1Char(':')),
        "formatBuildDate(de_DE): non-empty 2026 date without time");

    QString const jaDate = Ravel::BuildInfo::formatBuildDate(kDec18LateUtc, jaJp);
    check(!jaDate.isEmpty()
            && jaDate.contains(QStringLiteral("18"))
            && jaDate.contains(QStringLiteral("2026"))
            && !jaDate.contains(QLatin1Char(':')),
        "formatBuildDate(ja_JP): non-empty 2026 date without time");

    QString const thDate = Ravel::BuildInfo::formatBuildDate(kDec18LateUtc, thTh);
    check(!thDate.isEmpty()
            && thDate.contains(QStringLiteral("18"))
            && !thDate.startsWith(QStringLiteral("\u0E17\u0E35\u0E48"))
            && !thDate.contains(QLatin1Char(':')),
        "formatBuildDate(th_TH): strips weekday connector 'ที่' and omits time");

    // -------------------------------------------------------------------------
    // 3. About version line formatting: date present vs missing / 1980
    // -------------------------------------------------------------------------
    check(Ravel::BuildInfo::formatVersionLine(QStringLiteral("0.1.0"), kDec18LateUtc, enUs)
            == QStringLiteral("Version 0.1.0 · built Dec 18, 2026"),
        "formatVersionLine: date present -> 'Version 0.1.0 · built Dec 18, 2026'");
    check(Ravel::BuildInfo::formatVersionLine(QStringLiteral("0.1.0"), 0, enUs)
            == QStringLiteral("Version 0.1.0"),
        "formatVersionLine: date missing -> plain 'Version 0.1.0'");
    check(Ravel::BuildInfo::formatVersionLine(QStringLiteral("0.1.0"), 315532800LL, enUs)
            == QStringLiteral("Version 0.1.0"),
        "formatVersionLine: 1980 Nix epoch -> plain 'Version 0.1.0'");

    // -------------------------------------------------------------------------
    // 4. Copyable version info header, CLI --version formatting, & rev sanitization
    // -------------------------------------------------------------------------
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), kDec18LateUtc, QStringLiteral("85e5f7e"))
            == QStringLiteral("Ravel 0.1.0 (Nightly · 85e5f7e · 2026-12-18)"),
        "formatVersionInfoHeader: channel + rev + UTC date");
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), kDec18LateUtc, QString())
            == QStringLiteral("Ravel 0.1.0 (Nightly · 2026-12-18)"),
        "formatVersionInfoHeader: channel + UTC date without rev");
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), 0, QStringLiteral("85e5f7e"))
            == QStringLiteral("Ravel 0.1.0 (Nightly · 85e5f7e)"),
        "formatVersionInfoHeader: channel + rev without date");
    check(Ravel::BuildInfo::formatVersionInfoHeader(
              QStringLiteral("0.1.0"), QStringLiteral("Nightly"), 0, QString())
            == QStringLiteral("Ravel 0.1.0 (Nightly)"),
        "formatVersionInfoHeader: channel only when rev and date absent");

    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), kDec18LateUtc, QStringLiteral("85e5f7e"))
            == QStringLiteral("0.1.0 (85e5f7e, 2026-12-18)"),
        "formatCliVersion: rev + UTC date");
    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), kDec18LateUtc, QString())
            == QStringLiteral("0.1.0 (2026-12-18)"),
        "formatCliVersion: UTC date only");
    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), 0, QStringLiteral("85e5f7e"))
            == QStringLiteral("0.1.0 (85e5f7e)"),
        "formatCliVersion: rev only");
    check(Ravel::BuildInfo::formatCliVersion(QStringLiteral("0.1.0"), 0, QString())
            == QStringLiteral("0.1.0"),
        "formatCliVersion: plain version when both absent");

    check(Ravel::BuildInfo::sanitizeBuildRev(QStringLiteral(" 9b4e10b-dirty ")) == QStringLiteral("9b4e10b-dirty"),
        "sanitizeBuildRev: accepts short hash and -dirty suffix");
    check(Ravel::BuildInfo::sanitizeBuildRev(QStringLiteral("abc\ndef")).isEmpty(),
        "sanitizeBuildRev: rejects embedded newline");
    check(Ravel::BuildInfo::sanitizeBuildRev(QStringLiteral("abc;rm")).isEmpty(),
        "sanitizeBuildRev: rejects shell metacharacters");

    for (char const* good : { "0.1.0", "0.1.0-nightly.6", "0.1.0-nightly.12+dev", "1.2.3-rc.1+build.4", "  0.1.0-nightly.5+dev \n" }) {
        QString const expected = QString::fromUtf8(good).trimmed();
        check(Ravel::BuildInfo::sanitizeBuildVersion(QString::fromUtf8(good)) == expected,
            "sanitizeBuildVersion: accepts valid version");
    }
    for (char const* bad : { "", "not-a-version", "0.1", "0.1.0-", "0.1.0+", "0.1.0-nightly..6", "0.1.0\nbad", "0.1.0;rm", "01.1.0", "0.1.0-nightly.12+dev..1" }) {
        check(Ravel::BuildInfo::sanitizeBuildVersion(QString::fromUtf8(bad)).isEmpty(),
            "sanitizeBuildVersion: rejects invalid version");
    }

    check(Ravel::BuildInfo::formatDisplayVersion(QStringLiteral("0.1.0-nightly.6"))
            == QStringLiteral("0.1.0-nightly.6"),
        "formatDisplayVersion: clean nightly unchanged");
    check(Ravel::BuildInfo::formatDisplayVersion(QStringLiteral("0.1.0-nightly.5+dev"))
            == QStringLiteral("0.1.0-nightly.5 (test build)"),
        "formatDisplayVersion: maps +dev to (test build)");
    check(Ravel::BuildInfo::formatDisplayVersion(QStringLiteral("0.1.0+dev"))
            == QStringLiteral("0.1.0 (test build)"),
        "formatDisplayVersion: maps base +dev to (test build)");

    // RAV-261: release notes open our own page, at a build only for exactly "X.Y.Z-nightly.N".
    QString const notesPage = QStringLiteral("https://ravelbrowser.com/release-notes/");
    for (char const* build : { "0.1.0-nightly.13", "1.20.3-nightly.6" }) {
        check(Ravel::BuildInfo::releaseNotesUrlForVersion(QString::fromUtf8(build))
                == notesPage + QLatin1Char('#') + QString::fromUtf8(build),
            "releaseNotesUrlForVersion: a nightly opens the page at that build");
    }
    for (char const* other : { "", "0.1.0", "0.1.0+dev", "0.1.0-nightly.13+dev", "0.1.0-nightly", "0.1.0-nightly.0",
             "0.1.0-nightly.013", "0.1.0-nightly.13.2", "0.1.0-rc.1", "0.1-nightly.13", "01.1.0-nightly.13",
             "v0.1.0-nightly.13", "0.1.0-nightly.13\n", " 0.1.0-nightly.13", "0.1.0-nightly.13#x", "0.1.0-nightly.13/../x" }) {
        check(Ravel::BuildInfo::releaseNotesUrlForVersion(QString::fromUtf8(other)) == notesPage,
            "releaseNotesUrlForVersion: anything else opens the page at the top");
    }
    check(Ravel::BuildInfo::repositoryUrl() == QStringLiteral("https://github.com/TheAirick/ravel")
            && Ravel::BuildInfo::reportProblemUrl().startsWith(QStringLiteral("https://github.com/TheAirick/ravel/issues/new?")),
        "links to the GitHub page itself stay as they are");

    // -------------------------------------------------------------------------
    // 5. Runtime wrapper env override + immediate unset (for Nix symlinkJoin)
    // -------------------------------------------------------------------------
    {
        QLocale const savedDefault;
        QLocale::setDefault(enUs);

        qputenv("RAVEL_BUILD_VERSION", "0.1.0-nightly.12");
        qputenv("RAVEL_BUILD_TIMESTAMP", "1797636600");
        qputenv("RAVEL_BUILD_REV", "abc1234");
        Ravel::BuildInfo::initFromEnvironment();

        check(!qEnvironmentVariableIsSet("RAVEL_BUILD_VERSION")
                && !qEnvironmentVariableIsSet("RAVEL_BUILD_TIMESTAMP")
                && !qEnvironmentVariableIsSet("RAVEL_BUILD_REV"),
            "initFromEnvironment: unsets RAVEL_BUILD_VERSION, RAVEL_BUILD_TIMESTAMP, and RAVEL_BUILD_REV");
        check(Ravel::BuildInfo::version() == QStringLiteral("0.1.0-nightly.12")
                && Ravel::BuildInfo::buildTimestamp() == 1797636600LL
                && Ravel::BuildInfo::buildDateIso() == QStringLiteral("2026-12-18")
                && Ravel::BuildInfo::buildDate().timeZone() == QTimeZone::utc()
                && Ravel::BuildInfo::buildRev() == QStringLiteral("abc1234"),
            "initFromEnvironment: exposes runtime version, UTC date, and short hash");
        check(Ravel::BuildInfo::releaseNotesUrl() == notesPage + QStringLiteral("#0.1.0-nightly.12"),
            "releaseNotesUrl: opens at the running build");
        check(Ravel::BuildInfo::versionLine() == QStringLiteral("Version 0.1.0-nightly.12 · built Dec 18, 2026")
                && !Ravel::BuildInfo::versionLine().contains(QStringLiteral("abc1234")),
            "initFromEnvironment: About line uses runtime nightly version and UTC date without hash");
        QString const copiedInfo = Ravel::BuildInfo::versionInfoText();
        QString const reportBody = QUrlQuery(QUrl(Ravel::BuildInfo::reportProblemUrl()))
                                       .queryItemValue(QStringLiteral("body"), QUrl::FullyDecoded);
        check(copiedInfo.startsWith(QStringLiteral("Ravel 0.1.0-nightly.12 ("))
                && copiedInfo.contains(QStringLiteral("abc1234"))
                && copiedInfo.contains(QStringLiteral("2026-12-18"))
                && reportBody.contains(QStringLiteral("Ravel 0.1.0-nightly.12"))
                && Ravel::BuildInfo::cliVersion() == QStringLiteral("0.1.0-nightly.12 (abc1234, 2026-12-18)"),
            "initFromEnvironment: copy text, report body, and cliVersion reflect runtime stamp");

        // +dev shows as "(test build)" in About only, while tooling/copy/report/CLI keep exact "+dev".
        qputenv("RAVEL_BUILD_VERSION", "0.1.0-nightly.12+dev");
        qputenv("RAVEL_BUILD_TIMESTAMP", "1797636600");
        qputenv("RAVEL_BUILD_REV", "abc1234");
        Ravel::BuildInfo::initFromEnvironment();
        QString const devCopiedInfo = Ravel::BuildInfo::versionInfoText();
        QString const devReportBody = QUrlQuery(QUrl(Ravel::BuildInfo::reportProblemUrl()))
                                          .queryItemValue(QStringLiteral("body"), QUrl::FullyDecoded);
        check(Ravel::BuildInfo::version() == QStringLiteral("0.1.0-nightly.12+dev")
                && Ravel::BuildInfo::versionLine() == QStringLiteral("Version 0.1.0-nightly.12 (test build) · built Dec 18, 2026")
                && !Ravel::BuildInfo::versionLine().contains(QStringLiteral("+dev"))
                && devCopiedInfo.startsWith(QStringLiteral("Ravel 0.1.0-nightly.12+dev ("))
                && devReportBody.contains(QStringLiteral("Ravel 0.1.0-nightly.12+dev"))
                && Ravel::BuildInfo::cliVersion().startsWith(QStringLiteral("0.1.0-nightly.12+dev")),
            "initFromEnvironment: About shows (test build) while copy/report/CLI keep +dev");
        check(Ravel::BuildInfo::releaseNotesUrl() == notesPage, "releaseNotesUrl: a developer build opens at the top");

        qputenv("XDG_SESSION_DESKTOP", "/home/alice/?code=secret");
        qputenv("XDG_CURRENT_DESKTOP", "alice#access_token=secret");
        Ravel::BuildInfo::instance()->setPresentationGpu(0x1002, 0x744c);
        QString const crashId = Ravel::CrashLogStore::instance()->recordCrash(QStringLiteral("ExceededMemoryLimit"),
            QStringLiteral("https://private.example/?code=secret"), { QString(1024, QChar(0x2603)), QStringLiteral("alice") }, false);
        QString const draft = Ravel::BuildInfo::reportProblemUrl(crashId);
        QUrlQuery const query { QUrl(draft) };
        QString const body = query.queryItemValue(QStringLiteral("body"), QUrl::FullyDecoded);
        check(Ravel::ProblemReport::isDraft(draft) && draft.toUtf8().size() <= 6000 && draft.contains(QStringLiteral("%2Bdev"))
                && query.queryItems().size() == 2 && body.contains(QStringLiteral("### What happened"))
                && body.contains(QStringLiteral("### Steps to reproduce")) && body.contains(QStringLiteral("### Ravel & system details"))
                && body.contains(QStringLiteral("Linux:")) && body.contains(QStringLiteral("Graphics:"))
                && body.contains(QStringLiteral("Graphics card: 1002:744c"))
                && body.contains(QStringLiteral("### Crash details\n\nPage ran out of memory"))
                && body.contains(QStringLiteral("use Copy")) && !devReportBody.contains(QStringLiteral("Crash details"))
                && !body.contains(QStringLiteral("alice")) && !body.contains(QStringLiteral("secret"))
                && !body.contains(QStringLiteral("private.example")),
            "GitHub draft encodes a structured, bounded report without raw log or desktop data");

        // Explicit invalid runtime values must fall back to plain version rather than leaking compiled-in stamp.
        qputenv("RAVEL_BUILD_VERSION", "bad\nver");
        qputenv("RAVEL_BUILD_TIMESTAMP", "315532800");
        qputenv("RAVEL_BUILD_REV", "bad rev\n");
        Ravel::BuildInfo::initFromEnvironment();
        check(Ravel::BuildInfo::version() == QStringLiteral("0.1.0")
                && Ravel::BuildInfo::buildTimestamp() == 0
                && Ravel::BuildInfo::buildRev().isEmpty()
                && Ravel::BuildInfo::versionLine() == QStringLiteral("Version 0.1.0"),
            "initFromEnvironment: rejects invalid version, 1980 epoch, and invalid rev without falling back");

        Ravel::BuildInfo::resetRuntimeBuildInfoForTesting();
        QLocale::setDefault(savedDefault);
    }

    // -------------------------------------------------------------------------
    // 6. Compiled-in BuildInfo sanity check (from RavelBuildStamp.h)
    // -------------------------------------------------------------------------
    std::cout << "INFO: versionLine=" << Ravel::BuildInfo::versionLine().toStdString()
              << " cliVersion=" << Ravel::BuildInfo::cliVersion().toStdString() << "\n";

    if (Ravel::BuildInfo::buildTimestamp() > 0) {
        check(Ravel::BuildInfo::buildTimestamp() > 315619200LL,
            "compiled BuildInfo::buildTimestamp is after 1980");
        check(Ravel::BuildInfo::buildDate().isValid()
                && Ravel::BuildInfo::buildDate().timeZone() == QTimeZone::utc()
                && Ravel::BuildInfo::buildDate().date().year() >= 2026,
            "compiled BuildInfo::buildDate is valid UTC >= 2026");
        check(!Ravel::BuildInfo::buildDateText().isEmpty()
                && !Ravel::BuildInfo::buildDateText().contains(QStringLiteral("1980")),
            "compiled BuildInfo::buildDateText is non-empty and not 1980");
        check(Ravel::BuildInfo::versionLine().startsWith(
                  QStringLiteral("Version ")
                  + Ravel::BuildInfo::formatDisplayVersion(Ravel::BuildInfo::version())
                  + QStringLiteral(" · built "))
                && !Ravel::BuildInfo::versionLine().contains(QStringLiteral("+dev")),
            "compiled BuildInfo::versionLine uses display version without +dev and includes built date");
        check(Ravel::BuildInfo::versionInfoText().contains(Ravel::BuildInfo::buildDateIso()),
            "compiled versionInfoText contains ISO build date");
    }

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
